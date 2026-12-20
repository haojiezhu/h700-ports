#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace font_fixture {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using Buffer = std::vector<u8>;
inline void put16(Buffer& b, std::size_t p, u16 v) {
    b.at(p) = v >> 8;
    b.at(p + 1) = v;
}
inline void put32(Buffer& b, std::size_t p, u32 v) {
    for (unsigned i = 0; i < 4; ++i)
        b.at(p + i) = v >> (24 - 8 * i);
}
inline u16 read16(const u8* b) { return (u16(b[0]) << 8) | b[1]; }
inline u32 read32(const u8* b) { return (u32(read16(b)) << 16) | read16(b + 2); }
inline void block(Buffer& b, std::size_t p, const char* type, u32 size) {
    std::memcpy(b.data() + p, type, 4);
    put32(b, p + 4, size);
}
inline Buffer fixture() {
    Buffer b(284);
    block(b, 0, "RFNT", 0xfeff0104);
    put32(b, 8, b.size());
    put16(b, 12, 16);
    put16(b, 14, 6);
    block(b, 16, "FINF", 32);
    b[24] = 1;
    b[25] = 8;
    put16(b, 26, 2);
    b[28] = 0;
    b[29] = 3;
    b[30] = 5;
    b[31] = 1;
    put32(b, 32, 56);
    put32(b, 36, 168);
    put32(b, 40, 204);
    b[44] = 4;
    b[45] = 3;
    b[46] = 3;
    block(b, 48, "TGLP", 112);
    b[56] = 3;
    b[57] = 3;
    b[58] = 2;
    b[59] = 3;
    put32(b, 60, 32);
    put16(b, 64, 2);
    put16(b, 66, 0);
    put16(b, 68, 2);
    put16(b, 70, 2);
    put16(b, 72, 8);
    put16(b, 74, 8);
    put32(b, 76, 96);
    for (unsigned i = 96; i < 160; ++i)
        b[i] = i;
    block(b, 160, "CWDH", 36);
    put16(b, 168, 0);
    put16(b, 170, 5);
    const u8 widths[] = {255, 2, 3, 0, 3, 4, 254, 2, 2, 1, 2, 3, 0, 3, 3, 0, 1, 2};
    std::memcpy(b.data() + 176, widths, sizeof(widths));
    block(b, 196, "CMAP", 24);
    put16(b, 204, 'A');
    put16(b, 206, 'B');
    put16(b, 208, 0);
    put32(b, 212, 228);
    put16(b, 216, 0);
    block(b, 220, "CMAP", 28);
    put16(b, 228, 'C');
    put16(b, 230, 'E');
    put16(b, 232, 1);
    put32(b, 236, 256);
    put16(b, 240, 4);
    put16(b, 242, 0xffff);
    put16(b, 244, 5);
    block(b, 248, "CMAP", 36);
    put16(b, 256, '?');
    put16(b, 258, 0xffff);
    put16(b, 260, 2);
    put16(b, 268, 3);
    put16(b, 270, '?');
    put16(b, 272, 2);
    put16(b, 274, 0x100);
    put16(b, 276, 3);
    put16(b, 278, 0xffff);
    put16(b, 280, 7);
    return b;
}
} // namespace font_fixture
