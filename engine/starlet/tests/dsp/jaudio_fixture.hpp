#pragma once

// A synthetic JAudio workload: voices of every source type with filters, ramps, stops and an
// effect line, over tables and samples from a fixed pseudo-random sequence. It holds no game
// data; jaudio_tests.cpp checks the main memory it leaves against a hash.

#include <cstdint>
#include <vector>

namespace jaudio_fixture {

constexpr std::uint32_t kMainBytes = 0x400000;
constexpr std::uint32_t kVoices = 12, kFrames = 6, kBlocks = 4;
constexpr std::uint32_t kVoiceTable = 0x100000, kTables = 0x110000, kAdpcm = 0x112000, kEffects = 0x113000;
constexpr std::uint32_t kLeft = 0x200000, kRight = 0x210000, kRing = 0x300000, kStream = 0x320000;

struct Random {
    std::uint32_t state;
    std::uint32_t next() {
        state = state * 1664525u + 1013904223u;
        return state >> 8;
    }
    std::uint16_t word() { return static_cast<std::uint16_t>(next()); }
    // A signed value in [-range, range).
    std::int16_t around(int range) { return static_cast<std::int16_t>(int(next() % (2 * range)) - range); }
};

inline void put16(std::uint8_t* p, std::uint32_t address, std::uint16_t v) {
    p[address] = static_cast<std::uint8_t>(v >> 8);
    p[address + 1] = static_cast<std::uint8_t>(v);
}
inline void put32(std::uint8_t* p, std::uint32_t address, std::uint32_t v) {
    put16(p, address, static_cast<std::uint16_t>(v >> 16));
    put16(p, address + 2, static_cast<std::uint16_t>(v));
}

// Voice block word offsets (the microcode's 0x400 + n).
enum : std::uint32_t {
    ENABLED = 0x00, PITCH = 0x02, RESET = 0x04, DELAY_COUNT = 0x07, SENDS = 0x08, PAN = 0x28, FX = 0x29,
    AM_CURRENT = 0x2A, AM_TARGET = 0x2B, AUTO_MIXER = 0x2C, PHASE = 0x30, POSITION = 0x34, REMAINING = 0x3A,
    TYPE = 0x80, LOOP = 0x81, FILTER = 0x84, STOP = 0x85, LOOP_START = 0x88, END = 0x8A, BASE = 0x8C,
    FIR_COEFS = 0x90, IIR_COEFS = 0xA4, DIST_COEF = 0xA8,
};

// Fills main memory (kMainBytes) and ARAM (at least 1 MiB).
inline void build(std::uint8_t* main, std::uint8_t* aram, bool early) {
    Random r{early ? 0x1234u : 0x5678u};
    for (std::uint32_t i = 0; i < 0x100000; ++i) aram[i] = static_cast<std::uint8_t>(r.next());
    for (std::uint32_t i = 0; i < 0x280; ++i) put16(main, kTables + i * 2, static_cast<std::uint16_t>(r.around(0x2000)));
    for (std::uint32_t i = 0; i < 0x20; ++i) put16(main, kAdpcm + i * 2, static_cast<std::uint16_t>(r.around(0x1000)));
    for (std::uint32_t i = 0; i < 0x8000; ++i) put16(main, kStream + i * 2, static_cast<std::uint16_t>(r.around(0x4000)));

    // Effect line 0: a 4-block ring, sent to the fronts through an 8-tap FIR.
    const std::uint32_t fx = kEffects;
    put16(main, fx + 0, 1);
    put16(main, fx + 2, 4);
    put32(main, fx + 4, kRing);
    put16(main, fx + 8, 0x0D00);
    put16(main, fx + 10, 0x2000);
    put16(main, fx + 12, 0x0D60);
    put16(main, fx + 14, 0x2000);
    for (std::uint32_t i = 0; i < 8; ++i) put16(main, fx + 16 + i * 2, static_cast<std::uint16_t>(r.around(0x1000)));

    static const std::uint16_t types[] = {0x08, 0x09, 0x10, 0x20, 0x21, 0x05, 0x00, 0x01, 0x02, 0x03, 0x04, 0x0B};
    static const std::uint16_t buses[] = {0x0D00, 0x0D60, 0x0F40, 0x0CA0, 0x0DC0, 0x09A0, 0x0FA0, 0x0E80};
    for (std::uint32_t v = 0; v < kVoices; ++v) {
        const std::uint32_t at = kVoiceTable + v * 0x180;
        auto set = [&](std::uint32_t word, std::uint16_t value) { put16(main, at + word * 2, value); };
        auto set32 = [&](std::uint32_t word, std::uint32_t value) { put32(main, at + word * 2, value); };
        const std::uint16_t type = types[v % (sizeof types / sizeof types[0])];
        set(ENABLED, 1);
        set(RESET, 1);
        set(PITCH, static_cast<std::uint16_t>(0x0600 + r.next() % 0x1C00));
        set(TYPE, type);
        set(LOOP, v % 3 != 2);
        set32(LOOP_START, 0x40 + r.next() % 0x40);
        set32(END, 0x800 + r.next() % 0x400);
        set32(BASE, type == 0x20 || type == 0x21 ? kStream : (v * 0x10000u) & 0xFFFE0u);
        if (type == 0x20 || type == 0x21) set(END, 0x4000);
        set32(REMAINING, 0x10000 + r.next() % 0x10000);
        set(DELAY_COUNT, static_cast<std::uint16_t>(v % 4));
        for (std::uint32_t k = 0; k < 6; ++k) {
            set(SENDS + k * 4, k < 4 ? buses[(v + k) % 8] : 0);
            set(SENDS + k * 4 + 1, static_cast<std::uint16_t>(r.around(0x6000)));
            set(SENDS + k * 4 + 2, static_cast<std::uint16_t>(r.around(0x6000)));
            set(SENDS + k * 4 + 3, static_cast<std::uint16_t>((v % 3) << 8));
        }
        if (v % 2) {
            set(FILTER, static_cast<std::uint16_t>((v % 4 == 1 ? 8 : 0) | 0x20));
            for (std::uint32_t i = 0; i < 20; ++i) set(FIR_COEFS + i, static_cast<std::uint16_t>(r.around(0x1800)));
            for (std::uint32_t i = 0; i < 4; ++i) set(IIR_COEFS + i, static_cast<std::uint16_t>(r.around(0x3000)));
        }
        if (v % 5 == 3) set(DIST_COEF, static_cast<std::uint16_t>(r.around(0x80)));
        if (v == kVoices - 1) set(STOP, 1);
        if (!early && v % 4 == 2) {
            set(AUTO_MIXER, 1);
            set(PAN, static_cast<std::uint16_t>(r.word() & 0x7F7F));
            set(FX, static_cast<std::uint16_t>(r.word() & 0x7F));
            set(AM_CURRENT, static_cast<std::uint16_t>(r.word() & 0x7FFF));
            set(AM_TARGET, static_cast<std::uint16_t>(r.word() & 0x7FFF));
        }
    }
}

// The CPU's mails for setup and kFrames frames of kBlocks blocks.
inline std::vector<std::uint32_t> mails(bool early) {
    std::vector<std::uint32_t> m;
    if (early) {
        m.insert(m.end(), {0x81000000u | kVoices, kVoiceTable, kTables, kAdpcm, kEffects});
        for (std::uint32_t f = 0; f < kFrames; ++f) {
            m.insert(m.end(), {0x82000000u | (kBlocks << 16) | 0x1000, kLeft + f * 0x400, kRight + f * 0x400});
            for (std::uint32_t b = 0; b < kBlocks; ++b) m.push_back(0);
        }
        return m;
    }
    const std::uint32_t mask_high = ~0u << (32 - kVoices);
    m.insert(m.end(), {5, 0x81000000u | kVoices, kVoiceTable, kTables, kAdpcm, kEffects});
    for (std::uint32_t f = 0; f < kFrames; ++f) {
        m.insert(m.end(), {3, 0x82000000u | (kBlocks << 16) | 0x1000, kLeft + f * 0x400, kRight + f * 0x400});
        for (std::uint32_t b = 0; b < kBlocks; ++b) m.insert(m.end(), {0, mask_high, 0});
        m.push_back(0xCDD10003u);
    }
    return m;
}

inline std::uint32_t hash(const std::uint8_t* p, std::uint32_t n) {
    std::uint32_t h = 2166136261u;
    for (std::uint32_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

} // namespace jaudio_fixture
