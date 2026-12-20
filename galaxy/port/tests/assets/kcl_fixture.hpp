#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
namespace collision_fixture {
using Buffer = std::vector<std::uint8_t>;
inline void put16(Buffer &b, unsigned at, unsigned n) {
    b.at(at) = n >> 8;
    b.at(at + 1) = n;
}
inline void put32(Buffer &b, unsigned at, std::uint32_t n) {
    put16(b, at, n >> 16);
    put16(b, at + 2, n);
}
inline void put_float(Buffer &b, unsigned at, float n) {
    std::uint32_t bits;
    std::memcpy(&bits, &n, 4);
    put32(b, at, bits);
}
inline Buffer fixture() {
    Buffer b(142);
    put32(b, 0, 56);
    put32(b, 4, 68);
    put32(b, 8, 100);
    put32(b, 12, 132);
    put_float(b, 16, 40);
    for (unsigned i = 0; i < 3; ++i) {
        put_float(b, 20 + i * 4, -8);
        put32(b, 32 + i * 4, 0xffffffe0u);
    }
    put32(b, 44, 5);
    const float normals[12] = {0, 0, 1, -1, 0, 0, 0, -1, 0, float(std::sqrt(.5)), float(std::sqrt(.5)), 0};
    for (unsigned i = 0; i < 12; ++i)
        put_float(b, 68 + i * 4, normals[i]);
    put_float(b, 116, float(std::sqrt(8.0)));
    put16(b, 124, 1);
    put16(b, 126, 2);
    put16(b, 128, 3);
    put32(b, 132, 0x80000004u);
    put16(b, 138, 1);
    return b;
}
inline Buffer branch_fixture() {
    auto b = fixture();
    b.resize(178);
    put32(b, 132, 4);
    for (unsigned i = 0; i < 8; ++i)
        put32(b, 136 + i * 4, 0x80000026u);
    put32(b, 136, 0x80000020u);
    put16(b, 170, 1);
    return b;
}

}
