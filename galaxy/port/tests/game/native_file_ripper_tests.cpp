#include "assets/yaz0.hpp"
#include "compat/native_heap.hpp"
#include "platform/native_dvd.hpp"
#include "game/native_file_ripper.hpp"
#include <Game/System/FileRipper.hpp>
#include <Game/Util/FileUtil.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRMemArchive.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

void JUTException::panic_f(const char*, int, const char*, ...) { std::abort(); }
namespace {
using Buffer = std::vector<u8>;
void require(bool value, const char* reason) {
    if (!value) {
        std::fprintf(stderr, "FileRipper test failed: %s\n", reason);
        std::abort();
    }
}
template <class F> void until(F condition, const char* reason) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!condition()) {
        require(std::chrono::steady_clock::now() < deadline, reason);
        std::this_thread::yield();
    }
}
void put16(Buffer& b, std::size_t at, u16 v) {
    b.at(at) = v >> 8;
    b.at(at + 1) = v;
}
void put32(Buffer& b, std::size_t at, u32 v) {
    for (unsigned i = 0; i < 4; ++i)
        b.at(at + i) = v >> (24 - 8 * i);
}
Buffer yaz(u32 size, Buffer payload) {
    Buffer b(16);
    std::memcpy(b.data(), "Yaz0", 4);
    put32(b, 4, size);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}
struct Sample {
    std::string name;
    Buffer input, expected;
    bool valid = true;
};
Sample boundary(unsigned literals, unsigned distance, unsigned run) {
    Sample s{"boundary" + std::to_string(literals), {}, {}};
    Buffer payload;
    for (unsigned first = 0; first <= literals; first += 8) {
        const auto group_at = payload.size();
        payload.push_back(0);
        for (unsigned i = first; i < first + 8 && i <= literals; ++i) {
            if (i < literals) {
                payload[group_at] |= 0x80 >> (i - first);
                payload.push_back(u8(i));
                s.expected.push_back(u8(i));
            } else {
                const auto offset = distance - 1;
                if (run >= 18) {
                    payload.push_back(offset >> 8);
                    payload.push_back(offset);
                    payload.push_back(run - 18);
                } else {
                    payload.push_back(((run - 2) << 4) | (offset >> 8));
                    payload.push_back(offset);
                }
                for (unsigned n = 0; n < run; ++n)
                    s.expected.push_back(s.expected[s.expected.size() - distance]);
            }
        }
    }
    s.input = yaz(s.expected.size(), std::move(payload));
    return s;
}
Buffer repeat(u32 size) {
    Buffer payload;
    u32 written = 0;
    while (written < size) {
        const auto group = payload.size();
        payload.push_back(0);
        for (unsigned i = 0; i < 8 && written < size; ++i) {
            if (!written) {
                payload[group] |= 0x80 >> i;
                payload.push_back('x');
                ++written;
            } else {
                payload.insert(payload.end(), {0, 0, 255});
                written += std::min<u32>(273, size - written);
            }
        }
    }
    return yaz(size, std::move(payload));
}
struct Fixture {
    std::string path;
    std::vector<Sample> samples;
    Buffer fst;
    Fixture() {
        char temp[] = "/tmp/galaxy-ripper-XXXXXX";
        auto* name = mkdtemp(temp);
        require(name, "fixture directory");
        path = name;
        samples.push_back({"raw", {1, 2, 3, 4, 5}, {1, 2, 3, 4, 5}});
        samples.push_back({"short", {'Y', 'a', 'z'}, {'Y', 'a', 'z'}});
        samples.push_back({"empty", {}, {}});
        samples.push_back({"yazempty", yaz(0, {}), {}});
        samples.push_back({"smallz", yaz(3, {0xe0, 'a', 'b', 'c'}), {'a', 'b', 'c'}});
        for (unsigned i = 1; i <= 64; ++i)
            samples.push_back(boundary(i, std::min<unsigned>(i, 3), 273));
        samples.push_back(boundary(4096, 4096, 17));
        for (unsigned i = 100000; i < 131072; ++i) {
            const auto token = 16 + (i / 8) * 9 + 1 + i % 8;
            if (token == 131071) {
                samples.push_back(boundary(i, 4096, 273));
                break;
            }
        }
        samples.push_back({"cancel", repeat(64 * 1024 * 1024), {}, false});
        samples.push_back({"badref", yaz(3, {0, 0x10, 0}), {}, false});
        samples.push_back({"truncated", yaz(3, {0xe0, 'a', 'b'}), {}, false});
        samples.push_back({"badlong", yaz(274, {0x80, 'x', 0, 0}), {}, false});
        samples.push_back({"oversize", yaz(0xffffffff, {}), {}, false});
        samples.push_back({"shortheader", {'Y', 'a', 'z', '0', 0, 0, 0, 1}, {}, false});
        samples.push_back({"yay", {'Y', 'a', 'y', '0', 0, 0, 0, 1}, {}, false});
        samples.push_back({"io", {9, 8, 7}, {9, 8, 7}});
        samples.push_back({"midio", Buffer(2 * 1024 * 1024, 0x5a), Buffer(2 * 1024 * 1024, 0x5a)});
        fst.resize((samples.size() + 1) * 12);
        put32(fst, 0, 0x01000000);
        put32(fst, 8, samples.size() + 1);
        Buffer names{0};
        for (std::size_t i = 0; i < samples.size(); ++i) {
            put32(fst, (i + 1) * 12, names.size());
            put32(fst, (i + 1) * 12 + 8, samples[i].input.size());
            names.insert(names.end(), samples[i].name.begin(), samples[i].name.end());
            names.push_back(0);
            std::ofstream output(path + "/" + samples[i].name, std::ios::binary);
            if (!samples[i].input.empty())
                output.write(reinterpret_cast<const char*>(samples[i].input.data()), samples[i].input.size());
            require(bool(output), "fixture file");
        }
        fst.insert(fst.end(), names.begin(), names.end());
    }
    ~Fixture() {
        for (const auto& s : samples)
            unlink((path + "/" + s.name).c_str());
        rmdir(path.c_str());
    }
};
void* load(const std::string& path, JKRHeap* heap, bool decompress = true,
           FileRipper::AllocDirection direction = FileRipper::UNK_0) {
    return FileRipper::loadToMainRAM(path.c_str(), nullptr, decompress, heap, direction);
}
void content_and_bounds(Fixture& fixture, JKRExpHeap* heap, bool small_buffer) {
    const auto before = heap->getTotalFreeSize();
    for (const auto& s : fixture.samples) {
        if (s.name == "cancel" || (small_buffer && s.input.size() > 10000))
            continue;
        void* decoded = load("/" + s.name, heap);
        if (!s.valid) {
            require(!decoded, "malformed stream rejected");
        } else {
            require(decoded && (s.expected.empty() || !std::memcmp(decoded, s.expected.data(), s.expected.size())),
                    "decoded original bytes");
            require(reinterpret_cast<std::uintptr_t>(decoded) % 64 == 0, "native destination alignment");
            if (!galaxy::assets::is_yaz0(galaxy::assets::ByteView(s.input.data(), s.input.size()))) {
                const auto rounded = (s.expected.size() + 31) & ~std::size_t(31);
                for (auto i = s.expected.size(); i < rounded; ++i)
                    require(static_cast<u8*>(decoded)[i] == 0, "raw output padding");
            }
            JKRHeap::free(decoded, heap);
        }
        void* raw = load("/" + s.name, heap, false, FileRipper::UNK_1);
        require(raw && (s.input.empty() || !std::memcmp(raw, s.input.data(), s.input.size())),
                "decompress=false retains raw compressed bytes");
        JKRHeap::free(raw, heap);
        require(heap->getTotalFreeSize() == before && heap->check(), "per-load heap restoration");
    }
    require(!load("/missing", heap), "missing path fails");
    auto* provided = static_cast<u8*>(heap->alloc(128, 64));
    std::memset(provided, 0xa5, 128);
    require(FileRipper::loadToMainRAM("/raw", provided, true, heap, FileRipper::UNK_0) == provided,
            "exact known allocation output");
    require(!FileRipper::loadToMainRAM("/raw", provided + 1, true, heap, FileRipper::UNK_0),
            "interior pointer has no guessed capacity");
    std::array<u8, 34> local;
    local.fill(0xa5);
    require(!FileRipper::loadToMainRAM("/raw", local.data() + 1, true, heap, FileRipper::UNK_0),
            "unknown output rejected");
    require(!FileRipper::loadToMainRAM("/raw", local.data() + 1, 31, true, heap, FileRipper::UNK_0),
            "raw capacity includes aligned padding");
    require(FileRipper::loadToMainRAM("/raw", local.data() + 1, 32, true, heap, FileRipper::UNK_0) ==
                    local.data() + 1 &&
                local.front() == 0xa5 && local.back() == 0xa5,
            "explicit unaligned span and canaries");
    require(!FileRipper::loadToMainRAM("/truncated", provided, true, heap, FileRipper::UNK_0),
            "partial failure is not published");
    require(JKRHeap::getSize(provided, heap) >= 128, "failed provided destination remains owned by caller");
    heap->free(provided);
    require(heap->getTotalFreeSize() == before, "provided output restoration");
    auto* direction_heap = JKRExpHeap::create(4096, heap, false);
    require(direction_heap, "direction test heap");
    auto* forward = static_cast<u8*>(load("/raw", direction_heap, true, FileRipper::UNK_0));
    auto* reverse = static_cast<u8*>(load("/raw", direction_heap, true, FileRipper::UNK_2));
    require(forward && reverse && forward < reverse && reverse - forward > 2048,
            "forward and reverse allocation directions");
    direction_heap->destroy();
    require(heap->getTotalFreeSize() == before, "direction heap restoration");
}
struct Thread {
    OSThread record{};
    std::array<u8, 8192> stack{};
    std::function<void*()> function;
    explicit Thread(std::function<void*()> fn) : function(std::move(fn)) {
        require(OSCreateThread(
                    &record, [](void* p) { return static_cast<Thread*>(p)->function(); }, this,
                    stack.data() + stack.size(), stack.size(), 16, 0),
                "create native worker");
    }
    void resume() { OSResumeThread(&record); }
    void* join() {
        void* result = nullptr;
        require(OSJoinThread(&record, &result), "join native worker");
        return result;
    }
    ~Thread() {
        OSCancelThread(&record);
        OSJoinThread(&record, nullptr);
    }
};
void concurrency(JKRExpHeap* heap) {
    const auto before = heap->getTotalFreeSize();
    std::atomic<unsigned> completed{0};
    std::array<std::thread, 4> threads;
    for (auto& thread : threads)
        thread = std::thread([&] {
            for (unsigned i = 0; i < 20; ++i) {
                auto* p = static_cast<u8*>(load("/boundary64", heap));
                require(p && p[0] == 0 && p[63] == 63 && p[64] == 61,
                        "parallel callers retain independent stream state");
                heap->free(p);
                ++completed;
            }
        });
    for (auto& thread : threads)
        thread.join();
    require(completed == 80 && heap->getTotalFreeSize() == before, "parallel calls restore heap");
    DVDPause();
    std::atomic<bool> first_returned{false}, second_entered{false}, second_returned{false};
    Thread first([&] {
        auto* p = load("/raw", heap);
        first_returned = true;
        return p;
    });
    first.resume();
    until(
        [&] {
            const auto old = OSDisableInterrupts();
            bool value = first.record.queue != nullptr;
            OSRestoreInterrupts(old);
            return value;
        },
        "first load waits on paused DVD");
    Thread second([&] {
        second_entered = true;
        auto* p = load("/raw", heap);
        second_returned = true;
        return p;
    });
    second.resume();
    until([&] { return second_entered.load(); }, "second load starts");
    until(
        [&] {
            const auto old = OSDisableInterrupts();
            const bool value = second.record.state == OS_THREAD_STATE_WAITING;
            OSRestoreInterrupts(old);
            return value;
        },
        "second load reaches contended mutex wait");
    OSCancelThread(&second.record);
    require(!second_returned && second.join() == reinterpret_cast<void*>(UINTPTR_MAX),
            "mutex waiter cancellation propagates");
    DVDResume();
    void* result = first.join();
    require(result && first_returned, "mutex owner survives canceled waiter");
    heap->free(result);
    require(heap->getTotalFreeSize() == before, "canceled waiter cleanup");
    std::atomic<bool> published{false};
    Thread decoding([&] {
        void* result = load("/cancel", heap);
        published = true;
        return result;
    });
    decoding.resume();
    until([&] { return before - heap->getTotalFreeSize() >= 64 * 1024 * 1024; }, "long decoder owns destination");
    OSCancelThread(&decoding.record);
    require(!published && decoding.join() == reinterpret_cast<void*>(UINTPTR_MAX),
            "decoder cancellation rethrows through FileRipper");
    require(heap->getTotalFreeSize() == before && heap->check(), "canceled decoder frees owned output and unlocks");
    result = load("/raw", heap);
    require(result, "read after cancellation");
    heap->free(result);
}
Buffer rarc(const std::vector<Sample>& samples) {
    Buffer strings{'r', 'o', 'o', 't', 0};
    std::vector<u32> names, offsets;
    std::size_t payload = 0;
    for (const auto& s : samples) {
        names.push_back(strings.size());
        strings.insert(strings.end(), s.name.begin(), s.name.end());
        strings.push_back(0);
        offsets.push_back(payload);
        payload += (s.input.size() + 31) & ~std::size_t(31);
    }
    const std::size_t table = 0x50u, strings_at = table + samples.size() * 20,
                      data_at = (strings_at + strings.size() + 31) & ~std::size_t(31);
    Buffer b(data_at + payload);
    std::memcpy(b.data(), "RARC", 4);
    put32(b, 4, b.size());
    put32(b, 8, 0x20);
    put32(b, 12, data_at - 0x20);
    put32(b, 16, payload);
    put32(b, 20, payload);
    put32(b, 0x20, 1);
    put32(b, 0x24, 0x20);
    put32(b, 0x28, samples.size());
    put32(b, 0x2c, table - 0x20);
    put32(b, 0x30, strings.size());
    put32(b, 0x34, strings_at - 0x20);
    put32(b, 0x40, 0x524f4f54);
    put16(b, 0x48, 4526);
    put16(b, 0x4a, samples.size());
    std::memcpy(b.data() + strings_at, strings.data(), strings.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto p = table + i * 20;
        u16 hash = 0;
        for (signed char c : samples[i].name)
            hash = 3 * hash + c;
        put16(b, p, i);
        put16(b, p + 2, hash);
        put32(b, p + 4, 0x11000000 | names[i]);
        put32(b, p + 8, offsets[i]);
        put32(b, p + 12, samples[i].input.size());
        if (!samples[i].input.empty())
            std::memcpy(b.data() + data_at + offsets[i], samples[i].input.data(), samples[i].input.size());
    }
    return b;
}
void archive_helper(JKRExpHeap* heap) {
    const std::vector<Sample> samples = {
        {"raw", {'a', 'b'}, {'a', 'b'}},
        {"yaz", yaz(7, {0xe0, 'a', 'b', 'c', 0x20, 2}), {'a', 'b', 'c', 'a', 'b', 'c', 'a'}},
        {"shortheader", {'Y', 'a', 'z', '0'}, {}, false},
        {"truncated", yaz(3, {0xe0, 'a', 'b'}), {}, false},
        {"yay", {'Y', 'a', 'y', '0'}, {}, false},
        {"dest", Buffer(64, 0xa5), Buffer(64, 0xa5)},
        {"empty", {}, {}}};
    auto bytes = rarc(samples);
    const auto before = heap->getTotalFreeSize();
    auto* archive = new (heap, 0) JKRMemArchive;
    require(archive->mountFixed(bytes.data(), bytes.size(), JKR_MEM_BREAK_FLAG_0), "archive helper fixture");
    for (const auto& s : samples) {
        auto* result = MR::decompressFileFromArchive(archive, s.name.c_str(), heap, -32);
        require(bool(result) == s.valid, "actual FileUtil bounded archive result");
        if (result) {
            require(s.expected.empty() || !std::memcmp(result, s.expected.data(), s.expected.size()),
                    "archive helper content");
            delete[] static_cast<u8*>(result);
        }
    }
    require(!MR::decompressFileFromArchive(archive, "missing", heap, 32), "missing archive member");
    auto* destination = static_cast<u8*>(archive->getResource("dest"));
    require(FileRipper::loadToMainRAM("/raw", destination, true, heap, FileRipper::UNK_0) == destination &&
                destination[32] == 0xa5,
            "exact archive member extent is accepted without ownership transfer");
    require(!FileRipper::loadToMainRAM("/raw", static_cast<u8*>(archive->getResource("raw")), true, heap,
                                       FileRipper::UNK_0),
            "member byte extent takes precedence over larger cache allocation");
    require(!FileRipper::loadToMainRAM("/smallz", static_cast<u8*>(archive->getResource("empty")), true, heap,
                                       FileRipper::UNK_0),
            "empty resource cannot widen to rounded allocation capacity");
    archive->unmount();
    require(heap->getTotalFreeSize() == before && heap->check(), "archive decode failure cleanup");
}
Buffer read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    require(bool(f) && f.tellg() >= 0, "open corpus file");
    Buffer b(static_cast<std::size_t>(f.tellg()));
    f.seekg(0);
    require(bool(f.read(reinterpret_cast<char*>(b.data()), b.size())), "read corpus file");
    return b;
}
void corpus(JKRExpHeap* heap, int argc, char** argv, bool references) {
    galaxy::platform::DiscFilesystem filesystem(galaxy::assets::Bytes(read_file(argv[2])), argv[3]);
    galaxy::platform::start_native_dvd(filesystem);
    FileRipper::setup(128 * 1024, heap);
    const auto before = heap->getTotalFreeSize();
    for (int i = references ? 5 : 4; i < argc; ++i) {
        auto raw = read_file(std::string(argv[3]) + argv[i]);
        galaxy::assets::Bytes expected(raw);
        if (references) {
            std::string name(argv[i] + 1);
            std::replace(name.begin(), name.end(), '/', '_');
            expected = galaxy::assets::Bytes(read_file(std::string(argv[4]) + "/" + name));
        } else if (galaxy::assets::is_yaz0(expected))
            expected = galaxy::assets::decompress_yaz0(expected, 64 * 1024 * 1024);
        void* actual = load(argv[i], heap);
        require(actual && !std::memcmp(actual, expected.data(), expected.size()),
                "original stream output equals bounded memory decode/raw bytes");
        heap->free(actual);
        require(heap->getTotalFreeSize() == before, "original corpus heap restoration");
        std::printf("ripper corpus %s input=%zu output=%zu\n", argv[i], raw.size(), expected.size());
    }
    FileRipper::shutdown();
    galaxy::platform::stop_native_dvd();
}
} // namespace
int main(int argc, char** argv) {
    alignas(64) static std::array<u8, 96 * 1024 * 1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(), arena.size()), "heap arena");
    auto* heap = JKRExpHeap::createRoot(arena.size(), false);
    require(heap, "root heap");
    JKRFileLoader::initializeVolumeList();
    if ((argc >= 5 && !std::strcmp(argv[1], "--corpus")) || (argc >= 6 && !std::strcmp(argv[1], "--corpus-reference"))) {
        corpus(heap, argc, argv, !std::strcmp(argv[1], "--corpus-reference"));
        heap->destroy();
        return 0;
    }
    require(argc == 1, "usage: ripper test [--corpus FST FILES /paths...] or [--corpus-reference FST FILES REFERENCES /paths...]");
    Fixture fixture;
    galaxy::platform::DiscFilesystem filesystem(galaxy::assets::Bytes(fixture.fst), fixture.path.c_str());
    galaxy::platform::start_native_dvd(filesystem);
    const auto before = heap->getTotalFreeSize();
    require(!load("/raw", heap), "uninitialized ripper fails");
    bool rejected = false;
    try {
        FileRipper::setup(31, heap);
    } catch (const galaxy::assets::AssetError&) {
        rejected = true;
    }
    require(rejected, "bad setup size rejected");
    FileRipper::setup(32, heap);
    rejected = false;
    try {
        FileRipper::setup(32, heap);
    } catch (const galaxy::assets::AssetError&) {
        rejected = true;
    }
    require(rejected, "live setup cannot leak or replace buffer");
    content_and_bounds(fixture, heap, true);
    FileRipper::shutdown();
    require(heap->getTotalFreeSize() == before, "small buffer shutdown");
    FileRipper::setup(128 * 1024, heap);
    content_and_bounds(fixture, heap, false);
    archive_helper(heap);
    concurrency(heap);
    FileRipper::shutdown();
    FileRipper::setup(32, heap);
    const auto before_io = heap->getTotalFreeSize();
    Thread midio([&] { return load("/midio", heap); });
    midio.resume();
    until([&] { return before_io - heap->getTotalFreeSize() >= 2 * 1024 * 1024; }, "mid-read destination allocated");
    require(!unlink((fixture.path + "/midio").c_str()), "remove fixture after first chunk");
    require(!midio.join() && heap->getTotalFreeSize() == before_io, "mid-stream I/O error frees owned destination");
    require(!unlink((fixture.path + "/io").c_str()), "remove fixture file to induce I/O failure");
    const auto with_buffer = heap->getTotalFreeSize();
    require(!load("/io", heap), "I/O failure returns without retry loop");
    require(heap->getTotalFreeSize() == with_buffer, "I/O failure cleanup");
    FileRipper::shutdown();
    FileRipper::shutdown();
    galaxy::platform::stop_native_dvd();
    require(heap->getTotalFreeSize() == before && heap->check(), "shutdown restores owned buffer");
    heap->destroy();
    std::puts(
        "Native FileRipper stream, EOF, actual FileUtil/archive, heap, concurrency and cancellation tests passed");
}
