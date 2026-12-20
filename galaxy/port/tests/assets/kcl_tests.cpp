#include "assets/kcl.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include "kcl_fixture.hpp"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
using namespace galaxy::assets;
namespace {
using collision_fixture::Buffer;
void require(bool value, const char *reason) {
    if (!value)
        throw std::runtime_error(reason);
}
void reject(const Buffer &b) {
    bool rejected = false;
    try {
        Kcl parsed({b.data(), b.size()});
    } catch (const AssetError &) {
        rejected = true;
    }
    require(rejected, "malformed KCL accepted");
}
void synthetic() {
    auto b = collision_fixture::fixture();
    const auto original = b;
    Kcl mesh({b.data(), b.size()});
    require(mesh.positions == 1 && mesh.normals == 4 && mesh.triangles == 1, "KCL table dimensions");
    auto native = mesh.native_words();
    const auto *bytes = reinterpret_cast<const unsigned char *>(native.data());
    float n;
    std::uint16_t index;
    std::memcpy(&n, bytes + 104, 4);
    std::memcpy(&index, bytes + 124, 2);
    require(n == float(std::sqrt(.5)) && index == 1, "KCL native float and prism index");
    auto leaf = native[132 / 4] & 0x7fffffffu;
    std::uint16_t prism;
    std::memcpy(&prism, bytes + 132 + leaf + 2, 2);
    require(prism == 1, "native leaf list relocation");
    collision_fixture::put32(b, 132, 0x80000000u);
    Kcl empty({b.data(), b.size()});
    native = empty.native_words();
    bytes = reinterpret_cast<const unsigned char *>(native.data());
    leaf = native[132 / 4] & 0x7fffffffu;
    std::memcpy(&prism, bytes + 132 + leaf + 2, 2);
    require(prism == 0, "overlapping empty leaf remains empty");
    const auto branch = collision_fixture::branch_fixture();
    Kcl branched({branch.data(), branch.size()});
    require(branched.native_words().size() * 4 > branch.size(), "subdivided octree normalizes");
    require(original == collision_fixture::fixture(), "fixture stability");
    for (std::size_t size = 0; size < original.size(); ++size)
        reject(Buffer(original.begin(), original.begin() + size));
    for (unsigned failure = 0; failure < 9; ++failure) {
        b = original;
        switch (failure) {
        case 0:
            collision_fixture::put32(b, 0, UINT32_MAX);
            break;
        case 1:
            collision_fixture::put32(b, 8, 101);
            break;
        case 2:
            collision_fixture::put16(b, 120, 1);
            break;
        case 3:
            collision_fixture::put16(b, 122, 4);
            break;
        case 4:
            collision_fixture::put32(b, 132, 0);
            break;
        case 5:
            collision_fixture::put32(b, 132, 0x80000005);
            break;
        case 6:
            collision_fixture::put16(b, 138, 2);
            break;
        case 7:
            collision_fixture::put32(b, 44, 32);
            break;
        case 8:
            collision_fixture::put32(b, 56, 0x7fc00000);
            break;
        }
        reject(b);
    }
}
void corpus(const char *folder) {
    std::size_t count = 0, triangles = 0, source = 0, native = 0;
    for (const auto &file : std::filesystem::directory_iterator(folder)) {
        if (file.path().extension() != ".arc")
            continue;
        std::ifstream in(file.path(), std::ios::binary);
        Buffer raw(std::istreambuf_iterator<char>(in), {});
        Bytes bytes(std::move(raw));
        if (is_yaz0(bytes))
            bytes = decompress_yaz0(bytes, 32 * 1024 * 1024);
        RarcArchive archive(std::move(bytes));
        for (std::size_t i = 0; i < archive.entries().size(); ++i) {
            if (archive.entries()[i].is_directory() ||
                std::filesystem::path(archive.entry_name(i)).extension() != ".kcl")
                continue;
            const auto b = archive.file(i);
            Buffer original(b.data(), b.data() + b.size());
            try {
                Kcl mesh{ByteView(b)};
                auto words = mesh.native_words();
                source += b.size();
                native += words.size() * 4;
                triangles += mesh.triangles;
            } catch (const AssetError &e) {
                throw AssetError(file.path().filename().string() + "/" + std::string(archive.entry_name(i)) +
                                 ": " + e.what());
            }
            require(!std::memcmp(b.data(), original.data(), b.size()), "KCL original changed");
            ++count;
        }
    }
    require(count, "original KCL corpus empty");
    std::cout << "original KCL files=" << count << " triangles=" << triangles << " source_bytes=" << source
              << " native_bytes=" << native << '\n';
}
}
int main(int argc, char **argv) {
    try {
        synthetic();
        if (argc == 2)
            corpus(argv[1]);
        else
            require(argc == 1, "usage: kcl_tests [ObjectData]");
        std::cout << "KCL tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
