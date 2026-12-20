#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
namespace particle_fixture {
using Buffer = std::vector<std::uint8_t>;
inline void put16(Buffer &b, std::size_t p, unsigned v) {
    b[p] = v >> 8;
    b[p + 1] = v;
}
inline void put32(Buffer &b, std::size_t p, std::uint32_t v) {
    b[p] = v >> 24;
    b[p + 1] = v >> 16;
    b[p + 2] = v >> 8;
    b[p + 3] = v;
}
inline void block(Buffer &b, std::size_t at, const char *name, unsigned size) {
    std::memcpy(b.data() + at, name, 4);
    put32(b, at + 4, size);
}
inline Buffer fixture() {
    const unsigned dynamics = 24, shape = dynamics + 124, table = shape + 52, texture = table + 12;
    Buffer b(texture + 96);
    std::memcpy(b.data(), "JPAC2-10", 8);
    put16(b, 8, 1);
    put16(b, 10, 1);
    put32(b, 12, texture);
    put16(b, 16, 7);
    put16(b, 18, 3);
    b[22] = 1;
    block(b, dynamics, "BEM1", 124);
    put32(b, dynamics + 8, 4u << 8);
    put32(b, dynamics + 0x4c, 0x40200000);
    put16(b, dynamics + 0x6e, 0xfffe);
    block(b, shape, "BSP1", 52);
    put32(b, shape + 8, 2);
    put32(b, shape + 16, 0x3f800000);
    put32(b, shape + 20, 0x40000000);
    put16(b, shape + 24, 1u | (6u << 2) | (7u << 6));
    b[shape + 38] = 0x12;
    b[shape + 39] = 0x34;
    b[shape + 40] = 0x56;
    b[shape + 41] = 0x78;
    block(b, table, "TDB1", 12);
    block(b, texture, "TEX1", 96);
    std::memcpy(b.data() + texture + 12, "particle", 9);
    auto p = texture + 32;
    b[p] = 0;
    put16(b, p + 2, 8);
    put16(b, p + 4, 8);
    b[p + 20] = 1;
    b[p + 21] = 1;
    b[p + 24] = 1;
    put32(b, p + 28, 32);
    return b;
}
}
