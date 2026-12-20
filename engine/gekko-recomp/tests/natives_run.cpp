// Compares the runtime's replacements of SDK functions with the translated guest code they
// replace, bit for bit, over random and special-value inputs.
#include "../recompiler/natives.hpp"
#include "gcrt/runtime.hpp"
#include "gcbe/loader.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <utility>

namespace {

std::mt19937 rng(12345);

float pick_float() {
    static const float special[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 3.0f, std::numeric_limits<float>::infinity(),
                                    -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(),
                                    std::numeric_limits<float>::min(), std::numeric_limits<float>::denorm_min(), 1e-30f, 3e38f};
    switch (rng() % 10) {
    case 0: return special[rng() % (sizeof special / sizeof special[0])];
    case 1: {   // NaNs, quiet and signalling, with payloads
        std::uint32_t bits = 0x7F800000u | (rng() & 0x807FFFFFu);
        if (!(bits & 0x7FFFFF)) bits |= 1;
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 2: {   // any bit pattern
        std::uint32_t bits = rng();
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    default: return std::ldexp(static_cast<float>(static_cast<std::int32_t>(rng() % 2000001) - 1000000) / 1e6f,
                               static_cast<int>(rng() % 40) - 20);
    }
}
void fill(std::uint32_t at, unsigned words) {
    for (unsigned k = 0; k < words; ++k) {
        float f = pick_float();
        std::uint32_t bits;
        std::memcpy(&bits, &f, 4);
        gcrt::write32(at + 4 * k, bits);
    }
}
std::uint64_t bits(double d) {
    std::uint64_t u;
    std::memcpy(&u, &d, 8);
    return u;
}
// As the differential fuzz: any two NaNs are equal (neither the translated code nor the
// host compiler follows Gekko's NaN propagation, and the compiler may swap commutative
// operands, which picks a different NaN).
bool same_double(double a, double b) { return bits(a) == bits(b) || (std::isnan(a) && std::isnan(b)); }
bool same_words(const std::uint8_t* a, const std::uint8_t* b, std::uint32_t size) {
    for (std::uint32_t o = 0; o < size; o += 4) {
        if (!std::memcmp(a + o, b + o, 4)) continue;
        std::uint32_t x, y;
        std::memcpy(&x, a + o, 4);
        std::memcpy(&y, b + o, 4);
        x = __builtin_bswap32(x);
        y = __builtin_bswap32(y);
        const bool nan_x = (x & 0x7F800000u) == 0x7F800000u && (x & 0x7FFFFF), nan_y = (y & 0x7F800000u) == 0x7F800000u && (y & 0x7FFFFF);
        if (!(nan_x && nan_y)) return false;
    }
    return true;
}

constexpr std::uint32_t kArea = 0x80300000u, kA = 0x80300000u, kB = 0x80300100u,
                        kOut = 0x80300200u, kTable = 0x80301000u, kName = 0x80302000u, kData = 0x80303000u,
                        kSda2 = 0x80310000u, kStack = 0x80380000u;
constexpr std::uint32_t kAreaSize = 0x10000;   // arguments, tables, records and small-data constants
constexpr std::uint32_t kFifo = 0xCC008000u;

void put_float(std::uint32_t at, float f) {
    std::uint32_t w;
    std::memcpy(&w, &f, 4);
    gcrt::write32(at, w);
}
void put_double(std::uint32_t at, double d) {
    std::uint64_t w;
    std::memcpy(&w, &d, 8);
    gcrt::write32(at, static_cast<std::uint32_t>(w >> 32));
    gcrt::write32(at + 4, static_cast<std::uint32_t>(w));
}
// The guest's name hash, written from its description, to plant matching entries.
std::uint32_t name_hash(const char* s) {
    std::uint32_t h = 0;
    for (; *s; ++s) {
        h = (h << 8) + static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(*s)));
        h %= 33554393u;
    }
    return h;
}
// A name set: set[1] -> table {+4 count, +8 data base, +12 record size, entries from +16:
// +0 hash, +4 mask, +8 field offset (16 bits), +10 shift}, and a NUL-terminated name.
void lookup_case(gc_ctx& g, unsigned run) {
    gcrt::write32(kA + 4, kTable);
    const std::int32_t count = run % 17 == 0 ? -static_cast<std::int32_t>(rng() % 3) : static_cast<std::int32_t>(rng() % 41);
    gcrt::write32(kTable + 4, static_cast<std::uint32_t>(count));
    gcrt::write32(kTable + 8, kData - kTable);
    gcrt::write32(kTable + 12, 4 * (1 + rng() % 8));
    // Half the runs keep the previous name at the same address (the natives cache its hash),
    // the others write a new one there.
    static char name[16] = {};
    if (run % 2 == 0) {
        const unsigned length = rng() % 12;
        for (unsigned k = 0; k < length; ++k) name[k] = static_cast<char>(rng() % 255 + 1);
        name[length] = 0;
    }
    for (unsigned k = 0; k <= std::strlen(name); ++k) gcrt::write8(kName + k, static_cast<std::uint8_t>(name[k]));
    const std::uint32_t h = name_hash(name);
    for (std::int32_t i = 0; i < 40; ++i) {
        const std::uint32_t e = kTable + 16 + 12 * static_cast<std::uint32_t>(i);
        gcrt::write32(e, rng() % 4 ? rng() : h ^ 1);
        gcrt::write32(e + 4, rng() % 3 ? rng() : 0xFFFFFFFFu);
        gcrt::write16(e + 8, (rng() % 64) * 4);
        gcrt::write8(e + 10, rng() % 40);
    }
    if (count > 0 && run % 4) gcrt::write32(kTable + 16 + 12 * (rng() % count), h);
    for (unsigned k = 0; k < 0x800; k += 4) gcrt::write32(kData + k, rng());
    g.r[3] = kA;
    g.r[4] = kName;
}
// FindEntryByKey's world: r13 + 0xD00 -> an object whose word 2 is the table base; 128
// 16-byte entries from base + 4 {+0 object, +4 type}; objects hold their key at +0x808.
void entry_case(gc_ctx& g, unsigned run) {
    constexpr std::uint32_t kSda = 0x80308000u, kHolder = 0x80304000u, kBase = 0x80305000u, kObjects = 0x80309000u;
    g.r[13] = kSda;
    gcrt::write32(kSda + 0xD00, kHolder);
    gcrt::write32(kHolder + 8, kBase);
    const std::uint32_t key = rng() % 6;
    for (std::uint32_t i = 0; i < 128; ++i) {
        const std::uint32_t e = kBase + 4 + 16 * i, object = kObjects + 0x10 * (i % 32);
        gcrt::write32(e, rng() % 5 ? object : 0);
        gcrt::write32(e + 4, run % 7 ? rng() % 4 : 1);
        gcrt::write32(e + 8, rng());
        gcrt::write32(e + 12, rng());
    }
    for (std::uint32_t k = 0; k < 32; ++k) gcrt::write32(kObjects + 0x10 * k + 0x808, rng() % 8);
    g.r[3] = key;
}
// ReverbHiExp's world: bufferUpdate {L, R, S} of 96 samples each, the bus input and output
// blocks it may name, and the state's 24 delay lines of 64 singles, which some runs overlap.
void reverb_case(gc_ctx& g, unsigned run) {
    constexpr std::uint32_t kUpdate = 0x80300000u, kBusIn = 0x80300010u, kBusOut = 0x80300020u,
                            kSamples = 0x80300100u, kState = 0x80301000u, kLines = 0x80302000u;
    for (std::uint32_t k = 0; k < 9 * 96; ++k)
        gcrt::write32(kSamples + 4 * k, run % 3 == 0 ? rng() : static_cast<std::uint32_t>(static_cast<std::int32_t>(rng() % 65536) - 32768));
    for (std::uint32_t k = 0; k < 3; ++k) {
        gcrt::write32(kUpdate + 4 * k, kSamples + k * 0x180);
        gcrt::write32(kBusIn + 4 * k, kSamples + (3 + k) * 0x180);
        gcrt::write32(kBusOut + 4 * k, kSamples + (6 + k) * 0x180);
    }
    fill(kState, 84);
    fill(kLines, 25 * 64);
    const std::uint32_t lines[] = {0, 4, 8, 44, 48, 52, 68, 72, 76, 80, 84, 88, 92, 96, 100, 152, 156, 160, 164, 168, 172, 200, 204, 208};
    const bool overlap = run % 5 == 0;
    for (unsigned k = 0; k < 24; ++k)
        gcrt::write32(kState + lines[k], kLines + (overlap ? (rng() % 24) * 0x100 + (rng() % 4) * 4 : k * 0x100));
    const auto limit = [] { return rng() % 8 ? 1 + rng() % 64 : rng() % 2; };
    for (std::uint32_t at : {24u, 116u, 120u, 124u, 184u, 188u, 224u, 228u, 232u}) gcrt::write32(kState + at, limit());
    gcrt::write32(kState + 60, run % 4 ? limit() : 0);
    // Most runs keep every index inside its line, as the game does; the rest may start past the end.
    const std::pair<std::uint32_t, std::uint32_t> indices[] = {{12, 24}, {16, 24}, {20, 24}, {56, 60}, {104, 116}, {108, 120},
                                                                {112, 124}, {176, 184}, {180, 188}, {212, 224}, {216, 228}, {220, 232}};
    for (const auto& [at, length] : indices) {
        const std::uint32_t n = gcrt::read32(kState + length);
        gcrt::write32(kState + at, run % 4 == 3 || n == 0 ? rng() % 64 : rng() % n);
    }
    gcrt::write32(kState + 268, run % 11 == 0 ? rng() : 0);
    gcrt::write32(kState + 312, run % 2 ? kBusIn : 0);
    gcrt::write32(kState + 316, run % 3 == 1 ? kBusOut : 0);
    put_float(kSda2 - 20804, run % 7 ? 0.0f : pick_float());
    put_float(kSda2 - 20800, run % 2 ? 1.0f : pick_float());
    put_float(kSda2 - 20796, pick_float());
    put_float(kSda2 - 20792, pick_float());
    gcrt::write32(kSda2 - 20784, 0x43300000u);
    gcrt::write32(kSda2 - 20780, run % 13 ? 0x80000000u : rng());
    g.lr = 0x80001234u;
    g.r[3] = kUpdate;
    g.r[4] = kState;
    for (unsigned k = 13; k < 32; ++k) g.r[k] = rng();
}
} // namespace

extern "C" {
void hle_PSMTXConcat(gc_ctx*);
void hle_PSVECAdd(gc_ctx*);
void hle_PSVECSubtract(gc_ctx*);
void hle_PSVECScale(gc_ctx*);
void hle_PSVECNormalize(gc_ctx*);
void hle_PSVECSquareMag(gc_ctx*);
void hle_PSVECCrossProduct(gc_ctx*);
void hle_PSVECMag(gc_ctx*);
void hle_WriteMTXPS4x3(gc_ctx*);
void hle_WriteMTXPS3x3from3x4(gc_ctx*);
void hle_VecNormalizeSafe(gc_ctx*);
void hle_NameHashFind(gc_ctx*);
void hle_NameParamGet(gc_ctx*);
void hle_FindEntryByKey(gc_ctx*);
void hle_sinf(gc_ctx*);
void hle_cosf(gc_ctx*);
void hle_ReverbHiExp(gc_ctx*);
void hle_ReverbJoin(gc_ctx*, uint32_t);
void hle_AuxFxEnter(gc_ctx*, uint32_t);
}

namespace {
#ifdef GCBE_NATIVES_SMS_DOL
// Super Mario Sunshine's data sections, for its natives' constants and tables (r2 = its SDA2
// base, set by __init_registers).
constexpr std::uint32_t kSunshineSda2 = 0x80416BA0u;
bool load_sunshine_data() {
    std::FILE* f = std::fopen(GCBE_NATIVES_SMS_DOL, "rb");
    if (!f) return false;
    std::vector<std::uint8_t> dol;
    for (int ch; (ch = std::fgetc(f)) != EOF;) dol.push_back(static_cast<std::uint8_t>(ch));
    std::fclose(f);
    const auto be = [&](std::size_t at) {
        return std::uint32_t(dol[at]) << 24 | std::uint32_t(dol[at + 1]) << 16 | std::uint32_t(dol[at + 2]) << 8 | dol[at + 3];
    };
    for (int section = 7; section < 18; ++section) {
        const std::uint32_t offset = be(section * 4), address = be(0x48 + section * 4), size = be(0x90 + section * 4);
        for (std::uint32_t k = 0; k + 4 <= size; k += 4) gcrt::write32(address + k, be(offset + k));
    }
    return true;
}
#endif
// Arguments for sinf and cosf: the angles games pass (radians up to a few turns, degrees
// converted, accumulated phases), then extremes and arbitrary bit patterns.
float pick_angle(unsigned run) {
    switch (run % 8) {
    case 0: return pick_float();
    case 1: {
        std::uint32_t bits = rng();
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 2: return static_cast<float>(static_cast<std::int32_t>(rng() % 2000001) - 1000000) * 1e-3f;   // +-1000
    case 3: return static_cast<float>(static_cast<std::int32_t>(rng() % 65536) - 32768) * (3.14159265f / 32768.0f);
    default: return static_cast<float>(static_cast<std::int32_t>(rng() % 2000001) - 1000000) * 1e-5f;  // +-10
    }
}
} // namespace

#ifdef GCBE_NATIVES_WII
// ReverbHiExp deferred to its join (GCRT_REVERB=defer): two calls on one reverb as the last FX of
// a bus, then the join, leave what two translated calls leave; a deferred call changes nothing
// before the join, and only the last FX of a bus with no bus send, called through
// FxReverbHi::UpdateBuffer from AuxCallbackFunc, is deferred.
unsigned reverb_order() {
    constexpr std::uint32_t kReverbHiExp = 0x801A3880u, kAuxFunc = 0x8030C000u, kManager = 0x80320000u,
                            kState = 0x80301000u, kLink = kState - 64;
    gcrt::write32(kAuxFunc + 0x1FC, 0x3F000000u | kManager >> 16);   // lis r24, 0x8032
    gcrt::write32(kAuxFunc + 0x200, 0x3B180000u);                    // addi r24, r24, 0
    gcrt::write32(kAuxFunc + 0x338, 0x4E800421u);                    // bctrl
    hle_AuxFxEnter(nullptr, kAuxFunc);
    unsigned failures = 0, deferred = 0;
    const unsigned runs = 5000;
    static std::uint8_t start[kAreaSize], translated[kAreaSize];
    for (unsigned r = 0; r < runs; ++r) {
        gc_ctx guest{};
        guest.mem = gc_mem;
        guest.r[1] = kStack;
        guest.r[2] = kSda2;
        reverb_case(guest, r);
        // UpdateBuffer's frame: the update buffers at +8 (r3), its return address at +36.
        for (unsigned k = 0; k < 3; ++k) gcrt::write32(kStack + 8 + 4 * k, gcrt::read32(guest.r[3] + 4 * k));
        guest.r[3] = kStack + 8;
        const bool from_aux = r % 8 != 2;
        gcrt::write32(kStack + 36, from_aux ? kAuxFunc + 0x33C : kAuxFunc + 0x340);
        const std::uint32_t end = kManager + 184 + 12 * (r % 3);
        const bool last = r % 4 != 1 && from_aux;
        gcrt::write32(kLink, r % 4 != 1 ? end : end + 4);
        std::memcpy(start, gcrt::host(kArea), kAreaSize);
        gc_ctx a = guest, b = guest;
        gc_call(&a, kReverbHiExp);
        a.r[3] = guest.r[3];
        a.r[4] = guest.r[4];
        a.r[1] = guest.r[1];
        gc_call(&a, kReverbHiExp);
        std::memcpy(translated, gcrt::host(kArea), kAreaSize);
        std::memcpy(gcrt::host(kArea), start, kAreaSize);
        hle_ReverbHiExp(&b);
        const bool held = std::memcmp(start, gcrt::host(kArea), kAreaSize) == 0;
        const bool bus = gcrt::read32(kState + 312) || gcrt::read32(kState + 316), busy = gcrt::read32(kState + 268);
        deferred += held;
        b.r[3] = guest.r[3];
        b.r[4] = guest.r[4];
        b.r[1] = guest.r[1];
        hle_ReverbHiExp(&b);
        hle_ReverbJoin(nullptr, 0);
        bool same = same_words(translated, gcrt::host(kArea), kAreaSize) && !(held && !busy && (!last || bus));
        for (unsigned k = 13; k < 32; ++k) same = same && a.r[k] == b.r[k];
        if (!same && ++failures <= 3) std::printf("ReverbHiExp order mismatch, run %u (held %d, last %d, bus %d)\n", r, held, last, bus);
    }
    if (!deferred) ++failures;
    std::printf("ReverbHiExp order: %u runs, %u deferred, %u mismatches\n", runs, deferred, failures);
    return failures;
}
#endif

int main() {
    // Only reverb_order's calls qualify; the others run as the guest orders them.
    setenv("GCRT_REVERB", "defer", 1);
    if (!gcrt::memory_init()) return 1;
    char error[256];
    gcbe_program* p = gcbe_load(GCBE_NATIVES_BLOB, error, sizeof error);
    if (!p) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
    gcrt::write32(0x804D7EC0u, 0);
    gcrt::write32(0x804D7EC4u, 0x3F800000u);
    const std::map<std::string, void (*)(gc_ctx*)> impl = {
        {"PSMTXConcat", hle_PSMTXConcat}, {"PSVECAdd", hle_PSVECAdd}, {"PSVECSubtract", hle_PSVECSubtract},
        {"PSVECScale", hle_PSVECScale}, {"PSVECNormalize", hle_PSVECNormalize}, {"PSVECSquareMag", hle_PSVECSquareMag},
        {"PSVECCrossProduct", hle_PSVECCrossProduct}, {"PSVECMag", hle_PSVECMag}, {"WriteMTXPS4x3", hle_WriteMTXPS4x3},
        {"WriteMTXPS3x3from3x4", hle_WriteMTXPS3x3from3x4}, {"VecNormalizeSafe", hle_VecNormalizeSafe},
        {"NameHashFind", hle_NameHashFind}, {"NameParamGet", hle_NameParamGet}, {"FindEntryByKey", hle_FindEntryByKey},
        {"sinf", hle_sinf}, {"cosf", hle_cosf}, {"ReverbHiExp", hle_ReverbHiExp}};
#ifdef GCBE_NATIVES_SMS_DOL
    if (!load_sunshine_data()) {
        std::fprintf(stderr, "cannot read %s\n", GCBE_NATIVES_SMS_DOL);
        return 1;
    }
    const bool sunshine = true;
#else
    const bool sunshine = false;
#endif
#ifdef GCBE_NATIVES_WII
    const bool wii = true;
#else
    const bool wii = false;
#endif
    unsigned total_failures = 0;
    for (const auto& n : gcr::natives()) {
        if (!n.address || n.support || (n.sunshine && !sunshine) || (n.wii && !wii)) continue;
        const std::uint32_t address = n.address;
        auto it = impl.find(n.name);
        if (it == impl.end()) {
            std::printf("%s: no implementation in this test\n", n.name);
            ++total_failures;
            continue;
        }
        const std::string name = n.name;
        const bool lookup = name == "NameHashFind" || name == "NameParamGet";
        const bool writer = name.rfind("WriteMTXPS", 0) == 0;
        const bool entries = name == "FindEntryByKey";
        const bool trig = name == "sinf" || name == "cosf";
        const bool reverb = name == "ReverbHiExp";
        unsigned failures = 0;
        const unsigned runs = 20000;
        for (unsigned r = 0; r < runs; ++r) {
            gc_ctx guest{};
            guest.mem = gc_mem;
            guest.r[1] = kStack;
            guest.r[2] = kSda2;
            if (trig) {
#ifdef GCBE_NATIVES_SMS_DOL
                guest.r[2] = kSunshineSda2;
#endif
                guest.lr = 0x80001234u + 4 * (r % 16);
                guest.f[1] = guest.ps1[1] = pick_angle(r);
            } else if (entries) {
                entry_case(guest, r);
            } else if (reverb) {
                reverb_case(guest, r);
            } else if (lookup) {
                lookup_case(guest, r);
                if (name == "NameParamGet") {
                    guest.r[5] = guest.r[4];
                    guest.r[4] = rng() % 16;
                    guest.r[6] = kOut;
                }
            } else {
                fill(kA, 12);
                fill(kB, 12);
                fill(kOut, 12);
                fill(kSda2 - 0x8000, 0x2000);
                if (r % 2) {
                    // The games' constants: PSVECNormalize's 0.5 and 3.0, PSVECMag's 0, 0.5 and 3.0
                    // (doubles), VecNormalizeSafe's threshold, zero and one.
                    gcrt::write32(kSda2 - 16728, 0x3F000000u);
                    gcrt::write32(kSda2 - 16724, 0x40400000u);
                    put_float(kSda2 - 16752, 0.0f);
                    put_double(kSda2 - 16744, 0.5);
                    put_double(kSda2 - 16736, 3.0);
                    put_float(kSda2 - 28548, r % 4 == 1 ? 1e-6f : 1.0f);
                    put_float(kSda2 - 28544, 0.0f);
                    put_float(kSda2 - 28540, 1.0f);
                }
                const unsigned alias = r % 3;   // output separate, aliasing the first or the second input
                guest.r[3] = kA;
                guest.r[4] = alias == 2 ? kA : kB;
                guest.r[5] = alias == 0 ? kOut : alias == 1 ? kA : kB;
                if (writer) guest.r[4] = r % 4 ? kFifo : kOut;
                float scale = pick_float();
                guest.f[1] = guest.ps1[1] = scale;
            }
            const std::uint32_t fill_at = (rng() % 25) * 8 + rng() % 8;   // leaves room for 48 bytes
            static std::uint8_t saved[kAreaSize], translated[kAreaSize];
            std::memcpy(saved, gcrt::host(kArea), kAreaSize);
            gc_ctx native = guest;
            gc_gp.fill = fill_at;
            std::memset(gc_gp.bytes, 0, sizeof gc_gp.bytes);
            gcrt::write32(kStack + 4, 0);
            gc_call(&guest, address);
            const std::uint32_t lr_translated = gcrt::read32(kStack + 4);
            gcrt::write32(kStack + 4, 0);
            gc_gather fifo_translated = gc_gp;
            std::memcpy(translated, gcrt::host(kArea), kAreaSize);
            std::memcpy(gcrt::host(kArea), saved, kAreaSize);
            gc_gp.fill = fill_at;
            std::memset(gc_gp.bytes, 0, sizeof gc_gp.bytes);
            it->second(&native);
            const bool fifo_same = fifo_translated.fill == gc_gp.fill &&
                                   same_words(fifo_translated.bytes, gc_gp.bytes, (gc_gp.fill + 3) & ~3u);
            // The aux callbacks' callers observe memory and the saved registers.
            bool saved_same = guest.r[1] == native.r[1];
            for (unsigned k = 13; k < 32; ++k) saved_same = saved_same && guest.r[k] == native.r[k];
            const bool same = reverb ? saved_same && same_words(translated, gcrt::host(kArea), kAreaSize)
                            : trig ? same_double(guest.f[1], native.f[1]) && same_double(guest.ps1[1], native.ps1[1]) &&
                                         lr_translated == native.lr && gcrt::read32(kStack + 4) == native.lr &&
                                         same_words(translated, gcrt::host(kArea), kAreaSize)
                                   : same_words(translated, gcrt::host(kArea), kAreaSize) && fifo_same &&
                              guest.r[3] == native.r[3] && guest.r[4] == native.r[4] && guest.r[1] == native.r[1] &&
                              same_double(guest.f[1], native.f[1]) && same_double(guest.ps1[1], native.ps1[1]) &&
                              same_double(guest.f[2], native.f[2]) && same_double(guest.ps1[2], native.ps1[2]);
            if (!same && ++failures <= 3) {
                std::printf("%s mismatch, run %u\n", n.name, r);
                for (std::uint32_t o = 0; o < kAreaSize; o += 4)
                    if (std::memcmp(translated + o, gcrt::host(kArea) + o, 4)) {
                        std::uint32_t t, h;
                        std::memcpy(&t, translated + o, 4);
                        std::memcpy(&h, gcrt::host(kArea) + o, 4);
                        std::printf("  %08x: translated %08x native %08x\n", kArea + o, __builtin_bswap32(t), __builtin_bswap32(h));
                    }
                if (!fifo_same) {
                    std::printf("  FIFO fill %u / %u from %u:", fifo_translated.fill, gc_gp.fill, fill_at);
                    for (std::uint32_t k = 0; k < gc_gp.fill; ++k)
                        if (fifo_translated.bytes[k] != gc_gp.bytes[k]) std::printf(" [%u] %02x/%02x", k, fifo_translated.bytes[k], gc_gp.bytes[k]);
                    std::printf("\n");
                }
                std::printf("  r3 %08x/%08x r4 %08x/%08x\n", guest.r[3], native.r[3], guest.r[4], native.r[4]);
                std::printf("  f1 %016llx/%016llx ps1 %016llx/%016llx  f2 %016llx/%016llx ps1 %016llx/%016llx (translated/native)\n",
                            static_cast<unsigned long long>(bits(guest.f[1])), static_cast<unsigned long long>(bits(native.f[1])),
                            static_cast<unsigned long long>(bits(guest.ps1[1])), static_cast<unsigned long long>(bits(native.ps1[1])),
                            static_cast<unsigned long long>(bits(guest.f[2])), static_cast<unsigned long long>(bits(native.f[2])),
                            static_cast<unsigned long long>(bits(guest.ps1[2])), static_cast<unsigned long long>(bits(native.ps1[2])));
            }
        }
        std::printf("%s: %u runs, %u mismatches\n", n.name, runs, failures);
        total_failures += failures;
    }
#ifdef GCBE_NATIVES_WII
    total_failures += reverb_order();
#endif
    return total_failures ? 1 : 0;
}
