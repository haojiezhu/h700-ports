#include "starlet/ios/ios.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace starlet;

namespace {

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "IOS: %s\n", what);
        std::abort();
    }
}

constexpr std::uint32_t kMemory = 0x100000;
constexpr std::uint64_t kTitleId = 0x0001000053545354ull;   // "STST"

std::uint32_t be32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
}

// Guest memory, a console clock and the reply side of Hollywood.
class FakeHost final : public ios::Host {
public:
    std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(kMemory);
    std::multimap<std::uint64_t, std::function<void()>> events;
    std::uint64_t now = 0;
    std::vector<std::uint32_t> replies;
    std::vector<std::string> lines;
    std::array<ios::Remote, 4> pads = {};
    std::array<unsigned, 4> polls = {};
    unsigned writes = 0;

    std::uint8_t* memory(std::uint32_t physical, std::uint32_t size) override {
        return physical <= kMemory && size <= kMemory - physical ? &ram[physical] : nullptr;
    }
    void before_write(std::uint32_t, std::uint32_t) override { ++writes; }
    void schedule(std::uint64_t delay_ns, std::function<void()> run) override { events.emplace(now + delay_ns, std::move(run)); }
    void reply(std::uint32_t request) override {
        ios::write_reply(request);
        replies.push_back(request);
    }
    ios::Remote remote(int index) override {
        check(index >= 0 && index < 4, "a Wii Remote slot");
        ++polls[index];
        return pads[index];
    }
    void log(const char* line) override { lines.emplace_back(line); }

    bool step() {
        if (events.empty()) return false;
        auto it = events.begin();
        now = it->first;
        auto run = std::move(it->second);
        events.erase(it);
        run();
        return true;
    }
    bool replied(std::uint32_t request) const {
        return std::find(replies.begin(), replies.end(), request) != replies.end();
    }
    void advance(std::uint64_t ns) {
        const auto end = now + ns;
        while (!events.empty() && events.begin()->first <= end) step();
        now = end;
    }
    // Runs console time until the request is answered, at most limit_ns from now.
    bool wait(std::uint32_t request, std::uint64_t limit_ns = 3000000000ull) {
        const std::uint64_t end = now + limit_ns;
        while (!replied(request)) {
            if (events.empty() || events.begin()->first > end) return false;
            step();
        }
        return true;
    }
    void forget(std::uint32_t request) { replies.erase(std::remove(replies.begin(), replies.end(), request), replies.end()); }

    void put32(std::uint32_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) ram[at + i] = std::uint8_t(v >> (24 - 8 * i));
    }
    std::uint32_t get32(std::uint32_t at) const { return be32(&ram[at]); }
    void put(std::uint32_t at, const void* data, std::size_t size) { std::memcpy(&ram[at], data, size); }
    void put(std::uint32_t at, const char* text) { put(at, text, std::strlen(text) + 1); }
};

FakeHost host;
std::uint32_t next_request = 0x1000;

// Sends a request and runs until its reply, which must carry the command back.
std::int32_t call(std::uint32_t command, std::int32_t fd, std::initializer_list<std::uint32_t> args) {
    const std::uint32_t at = next_request;
    next_request = next_request + 0x40 < 0x6000 ? next_request + 0x40 : 0x1000;
    std::memset(&host.ram[at], 0, 0x40);
    host.put32(at, command);
    host.put32(at + 8, static_cast<std::uint32_t>(fd));
    int i = 0;
    for (std::uint32_t a : args) host.put32(at + 12 + 4 * i++, a);
    host.forget(at);
    ios::submit(at);
    check(host.wait(at), "request answered");
    check(host.get32(at) == 8 && host.get32(at + 8) == command, "reply layout");
    return static_cast<std::int32_t>(host.get32(at + 4));
}

std::int32_t open(const char* path, std::uint32_t mode = 0) {
    host.put(0x9000, path);
    return call(1, 0, {0x9000, mode});
}

using Vectors = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// ioctlv with its vectors at 0xA000: in first, then io.
std::int32_t ioctlv(std::int32_t fd, std::uint32_t number, const Vectors& in, const Vectors& io) {
    std::uint32_t at = 0xA000;
    for (const Vectors* list : {&in, &io})
        for (const auto& v : *list) {
            host.put32(at, v.first);
            host.put32(at + 4, v.second);
            at += 8;
        }
    return call(7, fd, {number, static_cast<std::uint32_t>(in.size()), static_cast<std::uint32_t>(io.size()), 0xA000});
}

// A disc of 1 MiB whose byte at n is n & 0xFF, but for its game ID.
class FakeDisc final : public disc::DiscImage {
public:
    std::uint64_t size() const noexcept override { return 0x100000; }
    void read(std::uint64_t offset, void* output, std::size_t size) override {
        if (offset > 0x100000 || size > 0x100000 - offset) throw disc::DiscError("read past the disc");
        static constexpr char id[] = "STSTST";
        auto* out = static_cast<std::uint8_t*>(output);
        for (std::size_t i = 0; i < size; ++i) out[i] = offset + i < 6 ? std::uint8_t(id[offset + i]) : std::uint8_t(offset + i);
    }
};

ios::Title test_title() {
    ios::Title t;
    t.id = kTitleId;
    t.group = 0x3031;
    t.partition = 0x50000;
    t.ticket.assign(0x2A4, 0);
    t.tmd.assign(0x1E4 + 36, 0);
    for (int i = 0; i < 8; ++i) t.tmd[0x18C + i] = std::uint8_t(kTitleId >> (56 - 8 * i));
    t.tmd[0x18B] = 53;   // IOS53
    t.tmd[0x1DF] = 1;    // one content
    return t;
}

struct Folder {
    char path[64] = "/tmp/starlet-ios-XXXXXX";
    Folder() { check(mkdtemp(path) != nullptr, "fixture folder"); }
    std::string at(const char* name) const { return std::string(path) + "/" + name; }
    static void remove(const std::string& p) {
        struct stat st {};
        if (lstat(p.c_str(), &st) != 0) return;
        if (!S_ISDIR(st.st_mode)) {
            unlink(p.c_str());
            return;
        }
        if (DIR* d = opendir(p.c_str())) {
            while (dirent* e = readdir(d))
                if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) remove(p + "/" + e->d_name);
            closedir(d);
        }
        rmdir(p.c_str());
    }
    ~Folder() { remove(path); }
};

bool exists(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0;
}

void kernel_and_es() {
    check(open("/dev/none") == -6, "an unknown device is missing");
    const std::int32_t es = open("/dev/es");
    check(es >= 0, "open /dev/es");
    check(ioctlv(es, 0x20, {}, {{0xB000, 8}}) == 0, "GetTitleID");
    check(host.get32(0xB000) == 0x00010000 && host.get32(0xB004) == 0x53545354, "the running title's ID");
    host.put32(0xB100, 0x00010000);
    host.put32(0xB104, 0x53545354);
    check(ioctlv(es, 0x1D, {{0xB100, 8}}, {{0xB200, 30}}) == 0, "GetDataDir");
    check(!std::strcmp(reinterpret_cast<const char*>(&host.ram[0xB200]), "/title/00010000/53545354/data"), "data folder name");
    check(ioctlv(es, 0x10, {{0xB100, 8}}, {{0xB300, 4}}) == 0 && host.get32(0xB300) == 1, "contents count");
    check(ioctlv(es, 0x7F, {}, {}) == -1017, "unknown es ioctlv");
    check(call(7, es, {0x20, 0xFFFFFFFF, 2, 0xA000}) == -4, "ioctlv vector counts that wrap");
    check(call(7, es, {0x20, 40, 30, 0xA000}) == -4, "more than 64 ioctlv vectors");
    check(call(2, es, {}) == 0, "close");
    check(call(3, es, {0xB000, 4}) == -4, "a closed descriptor");
    check(host.writes > 0, "replies are announced as writes");

    std::vector<std::int32_t> held;
    for (std::int32_t fd; (fd = open("/dev/es")) >= 0;) held.push_back(fd);
    check(held.size() == 24, "descriptor limit");
    check(open("/dev/es") == -5, "no descriptor left");
    for (std::int32_t fd : held) call(2, fd, {});
    const std::string long_path = "/dev/es" + std::string(64, 'x');
    check(open(long_path.c_str()) == -4, "a path with no end in 64 bytes");
}

void check_pairings(const std::uint8_t* file) {
    const int count = (file[4] << 8) | file[5];
    check(count < 0x2000 - 4, "SYSCONF offset table fits");
    for (int i = 0; i < count; ++i) {
        const int offset = (file[6 + 2 * i] << 8) | file[7 + 2 * i];
        check(offset + 10 <= 0x4000, "SYSCONF item fits");
        const auto* item = file + offset;
        if (std::memcmp(item + 1, "BT.DINF", 7)) continue;
        check(item[0] == 0x26 && item[8] == 4 && item[9] == 0x60 && offset + 10 + 0x461 <= 0x4000,
              "BT.DINF is a big array of 0x461 bytes");
        const auto* data = item + 10;
        check(data[0] == 4, "four paired Wii Remotes");
        for (int slot = 0; slot < 16; ++slot) {
            std::uint8_t expected[0x46] = {};
            if (slot < 4 || (slot >= 10 && slot < 14)) {
                std::memcpy(expected, ios::kRemoteAddress, 6);
                expected[5] += slot % 10;
                std::memcpy(expected + 6, "Nintendo RVL-CNT-01", 20);
            }
            check(!std::memcmp(data + 1 + slot * 0x46, expected, sizeof expected), "registered and active slots in BT.DINF");
        }
        return;
    }
    check(false, "SYSCONF contains BT.DINF");
}

void fs(const Folder& nand) {
    check(exists(nand.at("data")) && exists(nand.at("tmp")), "data/ and tmp/ as starlet::nand keeps them");
    check(exists(nand.at("sys/SYSCONF")), "/shared2 at the top, as starlet::nand maps it");
    check(exists(nand.at("title/00000001/00000002/data/setting.txt")), "other titles mirror the NAND tree");

    const std::int32_t dev = open("/dev/fs");
    check(dev >= 0, "open /dev/fs");
    std::uint8_t attr[0x4A] = {};
    std::strcpy(reinterpret_cast<char*>(attr + 6), "/title/00010000/53545354/data/save.bin");
    host.put(0xC000, attr, sizeof attr);
    check(call(6, dev, {0x09, 0xC000, sizeof attr, 0, 0}) == 0, "CreateFile");
    check(call(6, dev, {0x09, 0xC000, sizeof attr, 0, 0}) == -105, "CreateFile keeps an existing file");
    check(exists(nand.at("data/save.bin")), "the title's data folder is data/");

    const std::int32_t file = open("/title/00010000/53545354/data/save.bin", 3);
    check(file >= 0, "open a file for reading and writing");
    host.put(0xC100, "saved", 5);
    check(call(4, file, {0xC100, 5}) == 5, "write");
    check(call(5, file, {1, 0}) == 1, "seek from the start");
    check(call(3, file, {0xC200, 16}) == 4 && !std::memcmp(&host.ram[0xC200], "aved", 4), "read to the end");
    check(call(5, file, {6, 0}) == -101, "seek past the end");
    check(call(6, file, {0x0B, 0, 0, 0xC300, 8}) == 0 && host.get32(0xC300) == 5 && host.get32(0xC304) == 5,
          "GetFileStats");
    check(call(2, file, {}) == 0, "close the file");

    std::strcpy(reinterpret_cast<char*>(attr + 6), "/tmp/scratch");
    host.put(0xC000, attr, sizeof attr);
    check(call(6, dev, {0x09, 0xC000, sizeof attr, 0, 0}) == 0 && exists(nand.at("tmp/scratch")), "/tmp is tmp/");
    host.put(0xC400, "/tmp/scratch");
    check(call(6, dev, {0x07, 0xC400, 64, 0, 0}) == 0 && !exists(nand.at("tmp/scratch")), "Delete");

    check(open("/title/00010000/53545354/data/missing", 1) == -106, "a missing file");
    check(open("/title/00010000/53545354/data", 1) == -102, "a folder is not a file");
    check(open("/title/../../etc/passwd", 1) == -101, "no way out of the NAND");
    check(open("relative", 1) == -101, "paths are absolute");

    for (const char* top : {"/", "/shared2", "/tmp", "//"}) {
        host.put(0xC400, top);
        check(call(6, dev, {0x07, 0xC400, 64, 0, 0}) == -101, "Delete of a folder the NAND folder maps to");
        host.put(0xC440, "/moved");
        check(call(6, dev, {0x08, 0xC400, 128, 0, 0}) == -101, "Rename of a folder the NAND folder maps to");
    }
    check(exists(nand.at("data/save.bin")) && exists(nand.at("sys/SYSCONF")) && exists(nand.at("tmp")),
          "the NAND folder survives");
    std::strcpy(reinterpret_cast<char*>(attr + 6), "/");
    host.put(0xC000, attr, sizeof attr);
    check(call(6, dev, {0x03, 0xC000, sizeof attr, 0, 0}) == -101, "CreateDirectory of the top");
    const std::string long_path = "/tmp/" + std::string(70, 'x');
    host.put(0xC400, long_path.c_str());
    check(call(6, dev, {0x07, 0xC400, 64, 0, 0}) == -101, "a path past 64 bytes is refused, not cut");

    const std::int32_t big = open("/shared2/sys/SYSCONF", 1);
    check(call(3, big, {0xC700, 0x200000}) == -101, "a read larger than memory");
    check(call(3, big, {0xFFFFFF00, 0x200}) == -101, "a read past the end of memory");
    call(2, big, {});

    host.put(0xC500, "/title/00010000/53545354/data");
    host.put32(0xC580, 8);
    check(ioctlv(dev, 0x04, {{0xC500, 64}, {0xC580, 4}}, {{0xC600, 64}, {0xC680, 4}}) == 0, "ReadDirectory");
    check(host.get32(0xC680) == 1 && !std::strcmp(reinterpret_cast<const char*>(&host.ram[0xC600]), "save.bin"),
          "the folder lists its file");

    const std::int32_t sysconf = open("/shared2/sys/SYSCONF", 1);
    check(sysconf >= 0 && call(3, sysconf, {0xC700, 0x4000}) == 0x4000 && !std::memcmp(&host.ram[0xC700], "SCv0", 4),
          "SYSCONF is generated");
    check_pairings(&host.ram[0xC700]);
    call(2, sysconf, {});
    call(2, dev, {});
}

void drive() {
    const std::int32_t di = open("/dev/di");
    check(di >= 0, "open /dev/di");
    host.put32(0xD000, 0x70000000);
    check(call(6, di, {0x70, 0xD000, 0x20, 0xD100, 0x20}) == 1, "ReadDiskID");
    check(!std::memcmp(&host.ram[0xD100], "STSTST", 6), "the disc's game ID");
    host.put32(0xD000, 0x8D000000);
    host.put32(0xD004, 0x40);
    host.put32(0xD008, 0x1000 >> 2);
    check(call(6, di, {0x8D, 0xD000, 0x20, 0xD200, 0x40}) == 1, "UnencryptedRead");
    check(host.ram[0xD200] == 0x00 && host.ram[0xD23F] == 0x3F, "disc bytes at the offset");
    host.put32(0xD000, 0x71000000);
    check(call(6, di, {0x71, 0xD000, 0x20, 0xD200, 0x40}) == 2, "Read without a volume fails");
    host.put32(0xD000, 0xE0000000);
    check(call(6, di, {0xE0, 0xD000, 0x20, 0xD300, 4}) == 1 && host.get32(0xD300) == 0x052100, "RequestError");

    host.put32(0xD000, 0x8D000000);
    host.put32(0xD004, 0x08000000);
    check(call(6, di, {0x8D, 0xD000, 0x20, 0xD200, 0x08000000}) == 0x20, "a read larger than memory");
    host.put32(0xD004, 0x40);
    check(call(6, di, {0x8D, 0xD000, 0x20, 0xD200, 0x20}) == 0x20, "a read larger than its buffer");
    host.put32(0xD000, 0x55000000);
    check(call(6, di, {0x55, 0xD000, 0x20, 0, 0}) == 2, "an unknown command fails");
    host.put32(0xD000, 0xE0000000);
    check(call(6, di, {0xE0, 0xD000, 0x20, 0xD300, 4}) == 1 && host.get32(0xD300) == 0x052000, "as an invalid command");

    host.put32(0xD400, 0x8B000000);
    host.put32(0xD404, 0x50000 >> 2);
    check(ioctlv(di, 0x8B, {{0xD400, 0x20}}, {{0x20000, 0x100}, {0xD600, 0x20}}) == 0x20, "a TMD buffer too small");
    check(ioctlv(di, 0x8B, {{0xD400, 0x20}}, {{0x20000, 0x49E4}, {0xD600, 0x20}}) == 1, "OpenPartition");
    check(host.get32(0x20000 + 0x18C) == 0x00010000 && host.get32(0xD600) == 0, "the DATA partition's TMD");
    host.put32(0xD404, 0x60000 >> 2);
    check(ioctlv(di, 0x8B, {{0xD400, 0x20}}, {{0x20000, 0x49E4}, {0xD600, 0x20}}) == 2, "another partition");
    call(2, di, {});
}

void power() {
    const std::int32_t hook = open("/dev/stm/eventhook");
    const std::int32_t immediate = open("/dev/stm/immediate");
    check(hook >= 0 && immediate >= 0, "open /dev/stm");
    const std::uint32_t at = 0x7F00;
    std::memset(&host.ram[at], 0, 0x40);
    host.put32(at, 6);
    host.put32(at + 8, static_cast<std::uint32_t>(hook));
    host.put32(at + 12, 0x1000);
    host.forget(at);
    ios::submit(at);
    check(!host.wait(at, 1000000000), "the event hook waits for a button");
    check(call(6, immediate, {0x3002, 0, 0, 0, 0}) == 0, "release the hook");
    check(host.wait(at) && host.get32(at + 4) == 0, "the hook returns once released");
    check(call(6, immediate, {0x2001, 0, 0, 0, 0}) == -4, "HotReset is not served");
    check(call(6, hook, {0x1234, 0, 0, 0, 0}) == -4, "an unknown event hook ioctl");
    call(2, hook, {});
    call(2, immediate, {});
}

using Bytes = std::vector<std::uint8_t>;

std::uint16_t le16(const Bytes& p, std::size_t at) {
    check(p.size() >= at + 2, "word fits in the packet");
    return std::uint16_t(p[at] | p[at + 1] << 8);
}

Bytes wire_address(int index) {
    Bytes address(ios::kRemoteAddress, ios::kRemoteAddress + 6);
    address.back() += index;
    std::reverse(address.begin(), address.end());
    return address;
}

bool has_address(const Bytes& packet, std::size_t at, int index) {
    const Bytes address = wire_address(index);
    return packet.size() >= at + 6 && std::equal(address.begin(), address.end(), packet.begin() + at);
}

// Bluetooth as the SDK's stack drives it: HCI commands on the control endpoint, events from
// endpoint 0x81, ACL in from 0x82 and out to 0x02.
class Stack {
public:
    explicit Stack(std::int32_t fd, int index = 0) : fd_(fd), handle_(0x0100 + index) {}

    void command(std::uint16_t opcode, std::vector<std::uint8_t> params = {}) {
        std::vector<std::uint8_t> c = {std::uint8_t(opcode), std::uint8_t(opcode >> 8), std::uint8_t(params.size())};
        c.insert(c.end(), params.begin(), params.end());
        host.put(0xE000, c.data(), c.size());
        const Vectors in(6, {0xE800, 1});
        check(ioctlv(fd_, 0, in, {{0xE000, std::uint32_t(c.size())}}) == std::int32_t(c.size()), "HCI command");
    }
    Bytes event() { return read(0x81); }
    Bytes acl() {
        Bytes p = read(0x82);
        check(le16(p, 0) == (0x2000 | handle_), "ACL on the expected link");
        return p;
    }
    void send_signal(std::uint8_t code, std::uint8_t ident, const std::vector<std::uint8_t>& data) {
        std::vector<std::uint8_t> s = {code, ident, std::uint8_t(data.size()), 0};
        s.insert(s.end(), data.begin(), data.end());
        send(0x0001, s);
    }
    void send(std::uint16_t cid, const std::vector<std::uint8_t>& payload) {
        Bytes b = {std::uint8_t(handle_), std::uint8_t(0x20 | (handle_ >> 8)), std::uint8_t(payload.size() + 4), 0,
                   std::uint8_t(payload.size()), 0, std::uint8_t(cid), std::uint8_t(cid >> 8)};
        b.insert(b.end(), payload.begin(), payload.end());
        host.put(0xE300, b.data(), b.size());
        host.ram[0xE800] = 0x02;
        check(ioctlv(fd_, 2, {{0xE800, 1}}, {{0xE300, std::uint32_t(b.size())}}) == std::int32_t(b.size()), "ACL out");
        const Bytes e = event();
        check(e.size() == 7 && e[0] == 0x13 && e[2] == 1 && le16(e, 3) == handle_ && le16(e, 5) == 1,
              "Number_Of_Completed_Packets credits the sender");
    }

private:
    // A transfer left pending until the controller has a packet.
    std::vector<std::uint8_t> read(std::uint8_t endpoint) {
        const std::uint32_t at = post(endpoint), buffer = endpoint == 0x81 ? 0xEC00 : 0xE200;
        check(host.wait(at), "a Bluetooth read is answered");
        const std::int32_t n = static_cast<std::int32_t>(host.get32(at + 4));
        check(n > 0, "a Bluetooth read returns data");
        return std::vector<std::uint8_t>(host.ram.begin() + buffer, host.ram.begin() + buffer + n);
    }

public:
    std::uint32_t post(std::uint8_t endpoint) {
        const bool events = endpoint == 0x81;
        const std::uint32_t at = events ? 0x7E00 : 0x7E80, vectors = events ? 0xE900 : 0xEA00, buffer = events ? 0xEC00 : 0xE200;
        host.ram[vectors + 0x40] = endpoint;
        host.put32(vectors, vectors + 0x40);
        host.put32(vectors + 4, 1);
        host.put32(vectors + 8, buffer);
        host.put32(vectors + 12, events ? 0x101 : 0x100);
        std::memset(&host.ram[at], 0, 0x40);
        host.put32(at, 7);
        host.put32(at + 8, static_cast<std::uint32_t>(fd_));
        host.put32(at + 12, events ? 1 : 2);
        host.put32(at + 16, 1);
        host.put32(at + 20, 1);
        host.put32(at + 24, vectors);
        host.forget(at);
        ios::submit(at);
        return at;
    }

private:
    std::int32_t fd_;
    std::uint16_t handle_;
};

// Answers the remote's L2CAP connection to psm with our channel `ours`; both sides configure.
void accept_channel(Stack& stack, std::uint16_t psm, std::uint16_t ours, Bytes p = {}) {
    if (p.empty()) p = stack.acl();
    check(p.size() >= 16 && le16(p, 6) == 1 && p[8] == 0x02 && le16(p, 12) == psm, "the remote opens a channel");
    const std::uint16_t theirs = le16(p, 14);
    const std::uint8_t o0 = std::uint8_t(ours), o1 = std::uint8_t(ours >> 8);
    const std::uint8_t t0 = std::uint8_t(theirs), t1 = std::uint8_t(theirs >> 8);
    stack.send_signal(0x03, p[9], {o0, o1, t0, t1, 0, 0, 0, 0});
    p = stack.acl();
    check(p.size() >= 14 && p[8] == 0x04 && le16(p, 12) == ours, "the remote configures the channel");
    stack.send_signal(0x05, p[9], {t0, t1, 0, 0, 0, 0});
    stack.send_signal(0x04, 0x40, {t0, t1, 0, 0});
    p = stack.acl();
    check(p.size() >= 18 && p[8] == 0x05 && le16(p, 12) == ours && le16(p, 16) == 0, "the remote accepts our configuration");
}

void check_buttons(Stack& stack, std::uint16_t buttons) {
    const Bytes p = stack.acl();
    check(p.size() == 12 && le16(p, 6) == 0x51 && p[8] == 0xA1 && p[9] == 0x30, "core buttons on HID interrupt");
    check((p[10] << 8 | p[11]) == buttons, "the buttons belong to this remote");
}

void accept_link(Stack& stack, int index) {
    Bytes accept = wire_address(index);
    accept.push_back(0);
    stack.command(0x0409, accept);
    check(stack.event() == Bytes({0x0F, 4, 0, 1, 9, 4}), "the stack accepts this remote");
    Bytes e = stack.event();
    check(e.size() == 10 && e[0] == 0x12 && has_address(e, 3, index) && e[9] == 0, "role change for the accepted address");
    e = stack.event();
    check(e.size() == 13 && e[0] == 0x03 && e[2] == 0 && le16(e, 3) == 0x100 + index && has_address(e, 5, index),
          "connection complete matches the address to its handle");
}

void connect_group(std::int32_t fd, int first, int end) {
    const auto start = host.now;
    for (int i = first; i < end; ++i) {
        const Bytes e = Stack(fd).event();
        check(e[0] == 0x04 && has_address(e, 2, i), "a request for each remote in slot order");
        check(host.now <= start + 1001000000, "a new remote pages within a second");
    }

    // Answer in reverse order so the controller must match addresses, not queue positions.
    for (int i = end - 1; i >= first; --i) {
        Stack stack(fd, i);
        accept_link(stack, i);
    }

    // All control requests arrive before the first configuration response. CIDs are local to a link.
    std::array<Bytes, 4> controls;
    for (int i = end - 1; i >= first; --i) controls[i] = Stack(fd, i).acl();
    for (int i = end - 1; i >= first; --i) {
        Stack stack(fd, i);
        accept_channel(stack, 0x11, 0x50, controls[i]);
        accept_channel(stack, 0x13, 0x51);
    }
    for (int i = end - 1; i >= first; --i) {
        Stack stack(fd, i);
        check_buttons(stack, host.pads[i].buttons);
    }
}

void link_commands(Stack& stack, int index) {
    const std::uint8_t low = std::uint8_t(index);
    const std::uint16_t handle = 0x100 + index;
    Bytes address = wire_address(index);
    Bytes name = address;
    name.insert(name.end(), {1, 0, 0, 0});
    stack.command(0x0419, name);
    check(stack.event()[0] == 0x0F, "name request status");
    Bytes e = stack.event();
    check(e.size() == 257 && e[0] == 7 && has_address(e, 3, index) && !std::memcmp(&e[9], "Nintendo RVL-CNT-01", 20),
          "the requested remote's name");

    stack.command(0x0411, {low, 1});
    check(stack.event()[0] == 0x0F, "authentication status");
    e = stack.event();
    check(e[0] == 0x17 && has_address(e, 2, index), "link key request for the handle's address");
    Bytes key = address;
    key.resize(22);
    stack.command(0x040B, key);
    e = stack.event();
    check(e[0] == 0x0E && has_address(e, 6, index), "link key reply names the same remote");
    e = stack.event();
    check(e[0] == 6 && le16(e, 3) == handle, "authentication complete for the same handle");

    stack.command(0x080D, {low, 1, 5, 0});
    e = stack.event();
    check(e[0] == 0x0E && le16(e, 6) == handle, "link policy for this handle");
    stack.command(0x041B, {low, 1});
    check(stack.event()[0] == 0x0F, "features status");
    e = stack.event();
    check(e[0] == 0x0B && le16(e, 3) == handle, "features for this handle");

    stack.command(0x0809, {low, 1});
    e = stack.event();
    check(e.size() == 9 && e[0] == 0x0E && le16(e, 6) == handle && e[8] == 0, "each link starts in the requested role");
    Bytes role = address;
    role.push_back(1);
    stack.command(0x080B, role);
    check(stack.event()[0] == 0x0F, "switch role status");
    e = stack.event();
    check(e.size() == 10 && e[0] == 0x12 && has_address(e, 3, index) && e[9] == 1, "role change by address");
    stack.command(0x0809, {low, 1});
    e = stack.event();
    check(e.size() == 9 && le16(e, 6) == handle && e[8] == 1, "the new role can be read by handle");

    address.push_back(0);
    stack.command(0x0C0D, address);
    e = stack.event();
    check(e[0] == 0x15 && e[2] == 1 && has_address(e, 3, index), "return one stored link key by address");
    check(le16(stack.event(), 8) == 1, "one key read");
}

void multiple_remotes(int count, bool late) {
    const std::int32_t fd = open("/dev/usb/oh1/57e/305");
    Stack stack(fd);
    host.pads = {};
    host.polls = {};
    const int initial = late ? count - 1 : count;
    for (int i = 0; i < initial; ++i) host.pads[i] = {true, std::uint16_t(1 << i)};

    stack.command(0x0C0D, {0, 0, 0, 0, 0, 0, 1});
    Bytes e = stack.event();
    check(e.size() == 3 + 4 * 22 && e[0] == 0x15 && e[2] == 4, "all paired devices have keys");
    for (int i = 0; i < 4; ++i) check(has_address(e, 3 + i * 22, i), "key in pairing order");
    check(le16(stack.event(), 8) == 4, "four keys read");
    stack.command(0x0C1A, {2});
    check(stack.event()[0] == 0x0E, "page scan enabled");
    connect_group(fd, 0, initial);
    for (int i = initial; i < 4; ++i) check(host.polls[i] == 1, "an idle remote is checked once per scan");
    if (late) {
        host.pads[initial] = {true, ios::remote::kPlus};
        connect_group(fd, initial, count);
    }

    for (int i = 0; i < count; ++i) {
        Stack link(fd, i);
        link_commands(link, i);
        host.pads[i].buttons = std::uint16_t(0x100 << i);
        check_buttons(link, host.pads[i].buttons);
    }

    Stack second(fd, 1);
    second.send(0x41, {0xA2, 0x11, 0x20});
    Bytes write = {0xA2, 0x16, 0, 0, 0, 0x60, 1, 0xBA};
    write.resize(23);
    second.send(0x41, write);
    const Bytes ack = second.acl();
    check(ack.size() == 14 && ack[9] == 0x22 && ack[12] == 0x16 && ack[13] == 0, "EEPROM write acknowledged");
    for (int i = 0; i < count; ++i) {
        Stack link(fd, i);
        link.send(0x41, {0xA2, 0x15});
        Bytes status = link.acl();
        check(status.size() == 16 && status[9] == 0x20 && status[12] == (i == 1 ? 0x20 : 0), "each remote has its own LEDs");
        link.send(0x41, {0xA2, 0x17, 0, 0, 0, 0x60, 0, 1});
        Bytes data = link.acl();
        check(data.size() == 31 && data[9] == 0x21 && data[15] == (i == 1 ? 0xBA : 0), "each remote has its own EEPROM");
    }

    second.send(0x41, {0xA2, 0x12, 0, 0x31});
    const Bytes motion = second.acl();
    check(motion.size() == 15 && motion[9] == 0x31 && motion[14] == 0x9A, "the second remote reports acceleration");
    // Non-continuous mode must send tilt changes and the return to level,
    // without needing a new button. Check the two packed low bits as well.
    auto tilt_to = [&](int target, int reports, int final_y, int final_z) {
        host.pads[1].tilt = target;
        int y = 0, z = 0;
        for (int i = 0; i < reports; ++i) {
            const Bytes data = second.acl();
            check(data.size() == 15 && data[9] == 0x31, "tilt report on remote two");
            if (data.size() != 15) return;
            y = data[13] * 4 + ((data[11] >> 4) & 2) - 512;
            z = data[14] * 4 + ((data[11] >> 5) & 2) - 512;
            check(y*y+z*z >= 100*100 && y*y+z*z <= 106*106, "tilt preserves one g");
        }
        check(y == final_y && z == final_z, "tilt reached target and level");
    };
    tilt_to(100, 10, 90, 52);
    tilt_to(-100, 20, -90, 52);
    tilt_to(0, 10, 0, 104);
    host.pads[0].buttons = ios::remote::kA;
    check_buttons(stack, ios::remote::kA);
    second.send(0x41, {0xA2, 0x12, 0, 0x30});
    check_buttons(second, host.pads[1].buttons);

    host.pads[1].connected = false;
    check_buttons(second, 0);
    host.advance(2000000000);
    host.pads[1].connected = true;
    check_buttons(second, host.pads[1].buttons);
    const auto off = host.now;
    host.pads[1].connected = false;
    check_buttons(second, 0);
    host.advance(2900000000);
    host.pads[0].buttons = ios::remote::kHome;
    check_buttons(stack, ios::remote::kHome);
    e = stack.event();
    check(e == Bytes({5, 4, 0, 1, 1, 0x15}), "only the missing remote powers off");
    check(host.now >= off + 2995000000 && host.now <= off + 3005000000, "three seconds of continuous absence");
    host.pads[1] = {true, ios::remote::kB};
    connect_group(fd, 1, 2);
    second.send(0x41, {0xA2, 0x17, 0, 0, 0, 0x60, 0, 1});
    const Bytes saved = second.acl();
    check(saved.size() == 31 && saved[15] == 0xBA, "EEPROM survives a power cycle");
    host.pads[0].buttons = ios::remote::kMinus;
    check_buttons(stack, ios::remote::kMinus);

    stack.command(0x0C1A, {0});
    check(stack.event()[0] == 0x0E, "page scan disabled");
    stack.command(0x0406, {1, 1, 0x16});
    check(stack.event()[0] == 0x0F && stack.event() == Bytes({5, 4, 0, 1, 1, 0x16}), "disconnect by handle");
    const auto polls = host.polls[1];
    host.advance(1500000000);
    check(host.polls[1] == polls, "no scans or reports for the disconnected link with page scan off");
    stack.command(0x0C1A, {2});
    check(stack.event()[0] == 0x0E, "page scan enabled again");
    e = stack.event();
    check(e[0] == 4 && has_address(e, 2, 1), "the remote can page again");
    accept_link(second, 1);
    host.pads[1].connected = false;
    host.advance(3100000000);
    check(stack.event() == Bytes({5, 4, 0, 1, 1, 0x15}), "a remote can power off before HID opens");
    host.pads[0].buttons = ios::remote::kOne;
    check_buttons(stack, ios::remote::kOne);
    call(2, fd, {});
}

void bluetooth() {
    const std::int32_t closing = open("/dev/usb/oh1/57e/305");
    const std::uint32_t pending = Stack(closing).post(0x82);
    check(!host.wait(pending, 100000000), "an ACL read waits for a packet");
    call(2, closing, {});
    check(host.wait(pending) && host.get32(pending + 4) == std::uint32_t(-4), "close answers the reads left");

    const std::int32_t fd = open("/dev/usb/oh1/57e/305");
    check(fd >= 0, "open the Bluetooth controller");
    Stack stack(fd);
    stack.command(0x1009);
    for (int i = 0; i < 300; ++i) stack.command(0x0C03);
    std::vector<std::uint8_t> e = stack.event();
    check(e[0] == 0x0E && le16(e, 3) == 0x0C03, "unread events past the limit drop the oldest");
    for (int i = 1; i < 256; ++i) stack.event();
    stack.command(0x0C99);
    e = stack.event();
    check(e[0] == 0x0E && le16(e, 3) == 0x0C99 && e[5] == 0x01, "an unknown HCI command fails");
    stack.command(0x0C03);
    e = stack.event();
    check(e[0] == 0x0E && le16(e, 3) == 0x0C03 && e[5] == 0, "Reset completes");
    stack.command(0x1009);
    e = stack.event();
    check(e[0] == 0x0E && e.size() == 12 && le16(e, 3) == 0x1009, "Read_BD_ADDR");

    host.pads[0] = {true};
    const auto start = host.now;
    stack.command(0x0C1A, {0x02});
    check(stack.event()[0] == 0x0E, "page scan on");
    e = stack.event();
    check(e[0] == 0x04 && e.size() == 12, "the paired remote asks to connect");
    check(host.now == start + 1000000000 + 20000, "one second to page and one IPC reply");
    check(has_address(e, 2, 0), "under its paired address");
    const auto accepted = host.now;
    accept_link(stack, 0);
    stack.send_signal(0x06, 0x41, {});
    std::vector<std::uint8_t> reject = stack.acl();
    check(reject.size() >= 10 && reject[8] == 0x01 && reject[9] == 0x41, "a signal too short for its code is rejected");

    const Bytes control = stack.acl();
    check(host.now == accepted + 200000000 + 20000, "the remote opens HID control after 200 ms");
    accept_channel(stack, 0x11, 0x0050, control);
    accept_channel(stack, 0x13, 0x0051);

    host.pads[0] = {true, ios::remote::kA | ios::remote::kTwo, false};
    std::vector<std::uint8_t> report = stack.acl();
    check(report.size() == 12 && le16(report, 6) == 0x0051 && report[8] == 0xA1 && report[9] == 0x30,
          "core buttons on the interrupt channel");
    check(report[10] == 0x00 && report[11] == 0x09, "A and 2 held");
    const auto first = host.now;
    host.pads[0].buttons = ios::remote::kUp;
    report = stack.acl();
    check(host.now == first + 5000000, "the next report follows after 5 ms");
    check(report[10] == 0x08 && report[11] == 0x00, "a new report when the buttons change");
    call(2, fd, {});
}

} // namespace

int main() {
    bool refused = false;
    try {
        ios::Config bad;
        bad.nand = "/nonexistent/starlet-ios";
        bad.title = test_title();
        ios::start(host, bad);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused, "a missing NAND folder is refused");
    check(test_title().ios() == 53, "the title's IOS");

    Folder nand;
    FakeDisc disc;
    for (int run = 0; run < 2; ++run) {
        ios::Config config;
        config.nand = nand.path;
        config.title = test_title();
        config.disc = &disc;
        ios::start(host, config);
        kernel_and_es();
        fs(nand);
        drive();
        power();
        bluetooth();
        ios::stop();
        while (host.step()) {
        }
        host.replies.clear();
        std::remove(nand.at("data/save.bin").c_str());
    }
    for (int count : {2, 4}) {
        for (bool late : {false, true}) {
            ios::Config config;
            config.nand = nand.path;
            config.title = test_title();
            ios::start(host, config);
            multiple_remotes(count, late);
            ios::stop();
            while (host.step()) {
            }
            host.replies.clear();
        }
    }
    check(host.lines.size() < 64, "few log lines");
    std::puts("IOS: ok");
    return 0;
}
