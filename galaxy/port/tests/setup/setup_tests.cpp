#include "setup/prepare.hpp"
#include "starlet/disc/sha1.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace galaxy::setup;
namespace disc = starlet::disc;

namespace {
void require(bool value, const char* why) {
    if (!value) { std::fprintf(stderr, "setup: %s\n", why); std::exit(1); }
}
using Bytes = std::vector<std::uint8_t>;
void put32(Bytes& b, std::size_t at, std::uint32_t v) { for (unsigned i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (24 - 8 * i)); }
void put64(Bytes& b, std::size_t at, std::uint64_t v) { put32(b, at, static_cast<std::uint32_t>(v >> 32)); put32(b, at + 4, static_cast<std::uint32_t>(v)); }
void append32(Bytes& b, std::uint32_t v) { b.resize(b.size() + 4); put32(b, b.size() - 4, v); }
std::array<std::uint8_t, 20> digest(const std::uint8_t* data, std::size_t size) { disc::Sha1 h; h.update(data, size); return h.finish(); }
std::string hex(const Bytes& b) { return disc::sha1_hex(b.data(), b.size()); }
Bytes pattern(std::size_t size, unsigned salt) {
    Bytes b(size);
    for (std::size_t i = 0; i < size; ++i) b[i] = static_cast<std::uint8_t>((i * 31 + salt) ^ (i >> 7));
    return b;
}
Bytes read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
std::string read_text(const std::string& path) {
    const auto bytes = read_file(path);
    return std::string(bytes.begin(), bytes.end());
}
bool exists(const std::string& path) { struct stat info {}; return ::lstat(path.c_str(), &info) == 0; }

// Synthetic Wii RVZ (compression NONE, 32 KiB chunks): raw disc header area with a
// partition table, a raw partition header, and eight partition data sectors.
struct Disc {
    static constexpr std::uint32_t partition = 0x50000, data = partition + 0x20000, sectors = 8;
    Bytes raw = Bytes(partition + 0x20000), part = Bytes(sectors * 0x7c00);
    Bytes file_a = pattern(0x1234, 1), file_b = pattern(0x9000, 2), file_c = pattern(0x100, 3), table_bytes;

    explicit Disc(const char* id = "RMGE01") {
        std::memcpy(raw.data(), id, 6);
        put32(raw, 0x18, 0x5d1c9ea3);
        put32(raw, 0x40000, 1); put32(raw, 0x40004, 0x40020 >> 2);
        put32(raw, 0x40020, partition >> 2); put32(raw, 0x40024, 0);
        put32(raw, partition + 0x2b8, 0x20000 >> 2);
        std::memcpy(part.data(), id, 6);
        put32(part, 0x420, 0x2440 >> 2); put32(part, 0x424, 0x3000 >> 2);
        // main.dol: one section of 0x40 bytes at 0x80004000.
        put32(part, 0x2440, 0x100); put32(part, 0x2440 + 0x48, 0x80004000); put32(part, 0x2440 + 0x90, 0x40);
        for (unsigned i = 0; i < 0x40; ++i) part[0x2540 + i] = static_cast<std::uint8_t>(i + 1);
        // Root, "Data" directory holding b.arc, then a.bin and c.bin at the root.
        const char names[] = "Data\0b.arc\0a.bin\0c.bin";
        const std::uint32_t entries = 5, table = entries * 12;
        Bytes fst(table + sizeof names);
        const auto entry = [&](unsigned i, std::uint8_t type, std::uint32_t name, std::uint32_t a, std::uint32_t b) {
            fst[i * 12] = type; fst[i * 12 + 1] = static_cast<std::uint8_t>(name >> 16);
            fst[i * 12 + 2] = static_cast<std::uint8_t>(name >> 8); fst[i * 12 + 3] = static_cast<std::uint8_t>(name);
            put32(fst, i * 12 + 4, a); put32(fst, i * 12 + 8, b);
        };
        entry(0, 1, 0, 0, entries);
        entry(1, 1, 0, 0, 3);
        entry(2, 0, 5, 0x8000 >> 2, static_cast<std::uint32_t>(file_b.size()));
        entry(3, 0, 11, 0x4000 >> 2, static_cast<std::uint32_t>(file_a.size()));
        entry(4, 0, 17, (5 * 0x7c00) >> 2, static_cast<std::uint32_t>(file_c.size()));
        std::memcpy(fst.data() + table, names, sizeof names);
        fst.resize((fst.size() + 3) & ~std::size_t{3});
        put32(part, 0x428, static_cast<std::uint32_t>(fst.size() >> 2));
        std::copy(fst.begin(), fst.end(), part.begin() + 0x3000);
        table_bytes = fst;
        std::copy(file_a.begin(), file_a.end(), part.begin() + 0x4000);
        std::copy(file_b.begin(), file_b.end(), part.begin() + 0x8000);
        std::copy(file_c.begin(), file_c.end(), part.begin() + 5 * 0x7c00);
    }
    const Bytes& fst() const { return table_bytes; }
    Bytes dol() const { return Bytes(part.begin() + 0x2440, part.begin() + 0x2580); }
    Bytes dol_section(std::size_t at, std::size_t size) const { return Bytes(part.begin() + 0x2540 + at, part.begin() + 0x2540 + at + size); }

    std::string write(const std::string& path) const {
        Bytes file(0x48 + 0xdc), groups, payload;
        const std::uint32_t raw_groups = static_cast<std::uint32_t>(raw.size() / 0x8000);
        const auto group = [&](const Bytes& bytes) {
            append32(groups, static_cast<std::uint32_t>((0x1000 + payload.size()) / 4));
            append32(groups, static_cast<std::uint32_t>(bytes.size()));
            append32(groups, 0);
            payload.insert(payload.end(), bytes.begin(), bytes.end());
        };
        for (std::uint32_t g = 0; g < raw_groups; ++g) group(Bytes(raw.begin() + g * 0x8000, raw.begin() + (g + 1) * 0x8000));
        for (std::uint32_t s = 0; s < sectors; ++s) {
            Bytes bytes = {0, 0, 0, 0}; // empty exception list, padded to 4 bytes
            bytes.insert(bytes.end(), part.begin() + s * 0x7c00, part.begin() + (s + 1) * 0x7c00);
            group(bytes);
        }
        Bytes parts(0x30), raws(2 * 0x18);
        put32(parts, 0x10, data / 0x8000); put32(parts, 0x14, sectors); put32(parts, 0x18, raw_groups); put32(parts, 0x1c, sectors);
        put32(parts, 0x20, data / 0x8000 + sectors);
        put64(raws, 0, 0x80); put64(raws, 8, partition - 0x80); put32(raws, 16, 0); put32(raws, 20, partition / 0x8000);
        put64(raws, 0x18, partition); put64(raws, 0x20, 0x20000); put32(raws, 0x28, partition / 0x8000); put32(raws, 0x2c, 4);
        const std::uint64_t parts_at = 0x200, raws_at = 0x300, groups_at = 0x400;
        const std::size_t d = 0x48;
        put32(file, d, 2); put32(file, d + 4, 0); put32(file, d + 0x0c, 0x8000);
        std::memcpy(file.data() + d + 0x10, raw.data(), 0x80);
        put32(file, d + 0x90, 1); put32(file, d + 0x94, 0x30); put64(file, d + 0x98, parts_at);
        const auto parts_hash = digest(parts.data(), parts.size());
        std::copy(parts_hash.begin(), parts_hash.end(), file.begin() + d + 0xa0);
        put32(file, d + 0xb4, 2); put64(file, d + 0xb8, raws_at); put32(file, d + 0xc0, static_cast<std::uint32_t>(raws.size()));
        put32(file, d + 0xc4, static_cast<std::uint32_t>(groups.size() / 12)); put64(file, d + 0xc8, groups_at);
        put32(file, d + 0xd0, static_cast<std::uint32_t>(groups.size()));
        file.resize(0x1000);
        std::copy(parts.begin(), parts.end(), file.begin() + parts_at);
        std::copy(raws.begin(), raws.end(), file.begin() + raws_at);
        require(groups.size() <= 0xc00, "group table fits its slot");
        std::copy(groups.begin(), groups.end(), file.begin() + groups_at);
        file.insert(file.end(), payload.begin(), payload.end());
        std::memcpy(file.data(), "RVZ\x01", 4);
        put32(file, 4, 0x01000000); put32(file, 8, 0x00030000); put32(file, 0x0c, 0xdc);
        const auto disc_hash = digest(file.data() + 0x48, 0xdc);
        std::copy(disc_hash.begin(), disc_hash.end(), file.begin() + 0x10);
        put64(file, 0x24, data + std::uint64_t{sectors} * 0x8000); put64(file, 0x2c, file.size());
        const auto head_hash = digest(file.data(), 0x34);
        std::copy(head_hash.begin(), head_hash.end(), file.begin() + 0x34);
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        return path;
    }
};

template <class F> std::string failure(F&& f) {
    try { f(); } catch (const disc::DiscError& e) { return e.what(); }
    return {};
}

void image_search(const std::string& dir) {
    const auto folder = dir + "/gamefiles";
    const auto title = supported_game(nullptr).title;
    const auto search = [&] { return failure([&] { disc::find_disc_image(folder, image_formats, title); }); };
    const auto touch = [&](const char* name) { std::ofstream(folder + "/" + name) << "x"; };
    require(search() == folder + " is missing", "a missing folder is named");
    require(::mkdir(folder.c_str(), 0755) == 0, "gamefiles folder");
    touch("README.txt");
    touch("._game.rvz");
    const auto ask = "copy your Super Mario Galaxy (USA or Europe) disc image (RVZ or WIA) to " + folder;
    require(search() == ask + ", then launch the game again", "the README and hidden files don't count");
    touch("Galaxy.7z");
    require(search() == ask + "; Galaxy.7z is not a disc image", "an archive is named");
    touch("Galaxy.ISO");
    require(search() == "Galaxy.ISO: only RVZ or WIA disc images are supported", "an ISO is named");
    touch("Galaxy.RVZ");
    require(disc::find_disc_image(folder, image_formats, title) == folder + "/Galaxy.RVZ", "extensions ignore case");
    touch("other.wia");
    require(search() == "put only one disc image in " + folder, "two images rejected");
}

void markers(const std::string& dir) {
    disc::Manifest manifest;
    const auto game = supported_game(&manifest);
    require(game.discs.size() == 2 && game.discs[0].id == "RMGE01" && game.discs[0].manifest == &manifest &&
            game.discs[1].id == "RMGP01" && !game.discs[1].manifest, "the manifest applies to the USA disc only");
    const auto port = dir + "/marked";
    require(::mkdir(port.c_str(), 0755) == 0 && ::mkdir((port + "/gamedata").c_str(), 0755) == 0, "marked port");
    const auto marked = [&](const char* text) {
        std::ofstream(port + "/gamedata/.prepared", std::ios::binary) << text;
        return disc::is_prepared(port, game);
    };
    require(marked("RMGE01 revision 0, setup 1\n") && marked("RMGP01 revision 0, setup 1\n") &&
            !marked("RMGJ01 revision 0, setup 1\n"), "installed copies of both discs stay prepared");
}

void install(const std::string& dir) {
    const Disc usa;
    const auto dol_hash = hex(usa.dol());
    const SupportedDisc discs[] = {
        {"RMGE01", dol_hash.c_str(), true, {{"one.bin", 0x80004000, 0x10}, {"two.bin", 0x80004010, 0x8}, {"three.bin", 0x80004038, 0x8}}},
        {"RMGP01", dol_hash.c_str(), false, {{"one.bin", 0x80004000, 0x10}, {"two.bin", 0x80004010, 0x8}, {"three.bin", 0x80004038, 0x8}}},
    };
    disc::Manifest manifest{{"sys/fst.bin", hex(usa.fst())}, {"files/Data/b.arc", hex(usa.file_b)},
                            {"files/a.bin", hex(usa.file_a)}, {"files/c.bin", hex(usa.file_c)}};
    const auto options = setup_options(discs, 2);
    const auto port = dir + "/port";
    require(::mkdir(port.c_str(), 0755) == 0, "port folder");

    disc::WiaImage image(usa.write(dir + "/usa.rvz"));
    require(failure([&] { disc::install(image, port, supported_game(&manifest), setup_options()); }) ==
            "main.dol of RMGE01 revision 0 is not a supported release (SHA-1 " + dol_hash + ")", "an unknown main.dol is named");
    require(!exists(port + "/.setup-work") && !exists(port + "/gamedata"), "main.dol is checked before anything is written");

    std::uint64_t reported = 0;
    auto counted = options;
    counted.progress = [&](std::uint64_t done, std::uint64_t) { reported = done; };
    const auto result = disc::install(image, port, supported_game(&manifest, discs, 2), counted);
    require(result.disc.id == "RMGE01" && result.files == 3, "the USA disc is installed");
    require(read_text(port + "/gamedata/.prepared") == "RMGE01 revision 0, setup 1\n", "the marker the launcher accepts");
    require(read_file(port + "/gamedata/sys/fst.bin") == usa.fst() && !exists(port + "/gamedata/sys/boot.bin") &&
            !exists(port + "/gamedata/sys/main.dol"), "the FST is the only system file");
    require(read_file(port + "/gamedata/files/Data/b.arc") == usa.file_b && read_file(port + "/gamedata/files/a.bin") == usa.file_a &&
            read_file(port + "/gamedata/files/c.bin") == usa.file_c, "the FST tree is extracted");
    require(read_file(port + "/embedded/one.bin") == usa.dol_section(0, 0x10) && read_file(port + "/embedded/two.bin") == usa.dol_section(0x10, 8) &&
            read_file(port + "/embedded/three.bin") == usa.dol_section(0x38, 8), "embedded spans are carved from main.dol");
    require(reported == usa.fst().size() + usa.file_a.size() + usa.file_b.size() + usa.file_c.size(), "progress covers every written byte");

    manifest["files/a.bin"] = std::string(40, '0');
    require(failure([&] { disc::install(image, port, supported_game(&manifest, discs, 2), options); }) ==
            "extracted file does not match the reference: files/a.bin", "a manifest mismatch is rejected");
    require(read_text(port + "/gamedata/.prepared") == "RMGE01 revision 0, setup 1\n" && exists(port + "/embedded/one.bin") &&
            !exists(port + "/.setup-work"), "a failed run keeps the prepared data");

    const Disc europe("RMGP01");
    disc::WiaImage pal(europe.write(dir + "/europe.rvz"));
    require(disc::install(pal, port, supported_game(&manifest, discs, 2), options).disc.id == "RMGP01" &&
            read_text(port + "/gamedata/.prepared") == "RMGP01 revision 0, setup 1\n", "the PAL disc is accepted without the USA file list");
    require(read_file(port + "/embedded/one.bin") == europe.dol_section(0, 0x10), "PAL embedded span carved");

    const Disc japan("RMGJ01");
    disc::WiaImage other(japan.write(dir + "/japan.rvz"));
    require(failure([&] { disc::install(other, port, supported_game(nullptr, discs, 2), options); }) ==
            "this is not Super Mario Galaxy (USA or Europe): found RMGJ01 revision 0", "other discs are named and rejected");
}
}

int main() {
    char dir[] = "/tmp/galaxy-setup-XXXXXX";
    require(::mkdtemp(dir) != nullptr, "temporary directory");
    image_search(dir);
    markers(dir);
    install(dir);
    std::string cleanup = std::string("rm -rf '") + dir + "'";
    std::system(cleanup.c_str());
    std::puts("setup tests passed");
    return 0;
}
