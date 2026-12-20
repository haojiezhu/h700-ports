#include "assets/jpac.hpp"
#include "jpac_fixture.hpp"
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace galaxy::assets;
namespace {
using particle_fixture::Buffer;
using particle_fixture::fixture;
using particle_fixture::put16;
using particle_fixture::put32;
void require(bool value, const char *text) {
    if (!value)
        throw std::runtime_error(text);
}
void rejected(const Buffer &bytes) {
    bool failed = false;
    try {
        Jpac data({bytes.data(), bytes.size()});
    } catch (const AssetError &) {
        failed = true;
    }
    require(failed, "malformed particle archive accepted");
}
void synthetic() {
    auto bytes = fixture();
    const auto original = bytes;
    Jpac data({bytes.data(), bytes.size()});
    require(data.resources.size() == 1 && data.resources[0].id == 7 && data.textures.size() == 1 &&
                data.textures[0].name == "particle",
            "bounded JPAC header/resources/textures");
    const auto dynamics = data.resources[0].blocks[0].native_words();
    float rate = 0;
    std::int16_t frames = 0;
    std::memcpy(&rate, reinterpret_cast<const char *>(dynamics.data()) + 0x4c, 4);
    std::memcpy(&frames, reinterpret_cast<const char *>(dynamics.data()) + 0x6e, 2);
    require(rate == 2.5f && frames == -2, "native float and signed halfword conversion");
    const auto shape = data.resources[0].blocks[1].native_words();
    const auto *raw = reinterpret_cast<const unsigned char *>(shape.data());
    require(!std::memcmp(raw + 38, "\x12\x34\x56\x78", 4) && shape[4] == 0x3f800000,
            "byte colors stay ordered beside native floats");
    {
        auto curve = bytes;
        const unsigned shape_at = 24 + 124, old_end = shape_at + 52;
        curve.insert(curve.begin() + old_end, 12, 0);
        put32(curve, 12, ByteView(bytes.data(), bytes.size()).be32(12) + 12);
        put32(curve, shape_at + 4, 64);
        curve[shape_at + 33] = 8;
        curve[shape_at + 35] = 2;
        put16(curve, shape_at + 14, 52);
        put16(curve, shape_at + 36, 2);
        put16(curve, old_end, 1);
        put16(curve, old_end + 6, 8);
        Jpac held({curve.data(), curve.size()});
        auto native = held.resources[0].blocks[1].native_words();
        std::uint16_t first = 0, last = 0;
        std::memcpy(&first, reinterpret_cast<const char *>(native.data()) + 52, 2);
        std::memcpy(&last, reinterpret_cast<const char *>(native.data()) + 58, 2);
        require(first == 1 && last == 8,
                "valid color keys may start late or extend beyond the sampled animation");
        put16(curve, old_end + 6, 0);
        rejected(curve);
    }
    require(bytes == original, "particle reader/normalizer mutated original data");
    for (std::size_t size = 0; size < bytes.size(); ++size)
        rejected(Buffer(bytes.begin(), bytes.begin() + size));
    for (unsigned kind = 0; kind < 7; ++kind) {
        auto bad = bytes;
        if (kind == 0)
            put32(bad, 12, UINT32_MAX);
        if (kind == 1)
            put16(bad, 18, 65535);
        if (kind == 2)
            put32(bad, 28, UINT32_MAX);
        if (kind == 3)
            bad[24] = 'X';
        if (kind == 4)
            bad[20] = 1;
        if (kind == 5)
            put16(bad, 24 + 124 + 52 + 8, 1);
        if (kind == 6)
            put32(bad, 24 + 124 + 8, 15);
        rejected(bad);
    }
}
void corpus(const char *path) {
    std::ifstream in(path, std::ios::binary);
    require(bool(in), "open original JPAC");
    Buffer bytes(std::istreambuf_iterator<char>(in), {});
    const auto original = bytes;
    Jpac data({bytes.data(), bytes.size()});
    std::size_t blocks = 0, normalized = 0;
    for (const auto &resource : data.resources)
        for (const auto &block : resource.blocks) {
            auto words = block.native_words();
            require(words[1] == block.source.size(), "native block extent");
            normalized += words.size() * 4;
            ++blocks;
        }
    require(bytes == original, "original particle corpus changed");
    std::cout << "JPAC original resources=" << data.resources.size() << " textures=" << data.textures.size()
              << " blocks=" << blocks << " normalized_bytes=" << normalized
              << "; immutable input and bounded conversion passed\n";
}
}
int main(int argc, char **argv) {
    try {
        synthetic();
        for (int i = 1; i < argc; ++i)
            corpus(argv[i]);
        std::cout << "JPAC tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
