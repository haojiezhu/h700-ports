// Runs the differential test program through the C path (linked) and the AArch64 backend
// (loaded from the image given on the command line) and compares the results.
// Usage: gc-gcbe-fuzz IMAGE SEED [STATES]
#include "gcbe_fuzz.hpp"

#include "gcbe/loader.h"
#include "gcrt/runtime.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace {

std::mt19937_64 rng(20261110);

double fp_value() {
    static const std::uint64_t specials[] = {
        0x0000000000000000ull, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull,
        0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull, 0xFFF8000000000001ull,
        0x7FF0000000000001ull, 0x0000000000000001ull, 0x47EFFFFFE0000000ull, 0x3FE0000000000000ull,
        0x41DFFFFFFFC00000ull, 0xC1E0000000000000ull, 0x41E0000000000000ull, 0x380FFFFFFFFFFFFFull,
    };
    std::uint64_t bits;
    switch (rng() % 6) {
    case 0: bits = specials[rng() % (sizeof specials / sizeof specials[0])]; break;
    case 1: { double d = static_cast<double>(static_cast<int>(rng() % 64) - 32); std::memcpy(&bits, &d, 8); break; }
    case 2: { std::uint32_t f = static_cast<std::uint32_t>(rng()); float x; std::memcpy(&x, &f, 4); double d = x; std::memcpy(&bits, &d, 8); break; }
    case 3: { double d = static_cast<double>(static_cast<float>((rng() % 2000000) / 1000.0 - 1000.0)); std::memcpy(&bits, &d, 8); break; }
    default: bits = rng(); break;
    }
    double d;
    std::memcpy(&d, &bits, 8);
    return d;
}

std::uint32_t int_value() {
    switch (rng() % 5) {
    case 0: return static_cast<std::uint32_t>(rng() % 64);
    case 1: { static const std::uint32_t s[] = {0, 1, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0xFFFF, 0x10000, 31, 32, 33, 63}; return s[rng() % 11]; }
    default: return static_cast<std::uint32_t>(rng());
    }
}

std::uint32_t gqr_value() {
    static const std::uint32_t types[] = {0, 4, 5, 6, 7};
    std::uint32_t ld = types[rng() % 5], st = types[rng() % 5];
    return (static_cast<std::uint32_t>(rng() % 64) << 24) | (ld << 16) | (static_cast<std::uint32_t>(rng() % 64) << 8) | st;
}

struct Region { std::uint32_t at, size; };
const Region kRegions[] = {{gcbef::kData, 0x10000}, {gcbef::kStackLow, 0x1100}};

void randomize_memory() {
    static const std::uint32_t fspecials[] = {
        0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x3F000000u, 0x3FC00000u,
        0x3F800001u, 0xC0200000u, 0x1E3CE508u, 0x60AD78ECu, 0x00000001u, 0x00400000u,
        0x007FFFFFu, 0x00800000u, 0x80000001u, 0x7F7FFFFFu, 0x4F000000u, 0xCF000000u,
    };
    auto put_be32 = [](std::uint8_t* p, std::uint32_t x) {
        p[0] = static_cast<std::uint8_t>(x >> 24);
        p[1] = static_cast<std::uint8_t>(x >> 16);
        p[2] = static_cast<std::uint8_t>(x >> 8);
        p[3] = static_cast<std::uint8_t>(x);
    };
    for (auto& r : kRegions)
        for (std::uint32_t o = 0; o < r.size; o += 8) {
            std::uint64_t mode = rng() % 5;
            if (mode == 0) {
                std::uint64_t v = 0;
                std::memcpy(gcrt::host(r.at + o), &v, 8);
            } else if (mode == 1) {
                put_be32(gcrt::host(r.at + o), fspecials[rng() % (sizeof fspecials / sizeof fspecials[0])]);
                put_be32(gcrt::host(r.at + o + 4), fspecials[rng() % (sizeof fspecials / sizeof fspecials[0])]);
            } else {
                std::uint64_t v = rng();
                std::memcpy(gcrt::host(r.at + o), &v, 8);
            }
        }
}

std::vector<std::uint8_t> snapshot() {
    std::vector<std::uint8_t> s;
    for (auto& r : kRegions) s.insert(s.end(), gcrt::host(r.at), gcrt::host(r.at) + r.size);
    return s;
}

void restore(const std::vector<std::uint8_t>& s) {
    std::size_t o = 0;
    for (auto& r : kRegions) {
        std::memcpy(gcrt::host(r.at), s.data() + o, r.size);
        o += r.size;
    }
}

// NaN sign and payload depend on how the C compiler folded the expression (it may turn
// fma(1.0, c, -b) into c - b); they are not compared.
bool is_nan64(std::uint64_t v) { return (v & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (v & 0xFFFFFFFFFFFFFull); }
bool is_nan32(std::uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu); }
bool same_fp(double x, double y) {
    std::uint64_t a = gc_d2u(x), b = gc_d2u(y);
    return a == b || (is_nan64(a) && is_nan64(b));
}
// After a return, callers see only the return set of the volatile values (r1-r4, r13, f1, f2,
// SO, OV). The C path also stores volatile values at its calls, where the backend stores only
// those that something may read. Exact mode synchronises everything and compares them too.
void contract_view(gc_ctx& backend, const gc_ctx& c) {
#ifndef GCBE_FUZZ_EXACT
    backend.r[0] = c.r[0];
    for (unsigned n = 5; n <= 12; ++n) backend.r[n] = c.r[n];
    for (unsigned n = 0; n <= 13; ++n) {
        if (n == 1 || n == 2) continue;
        backend.f[n] = c.f[n];
        backend.ps1[n] = c.ps1[n];
    }
    for (unsigned n = 0; n < 32; ++n)
        if (n < 8 || n >= 20) backend.cr[n] = c.cr[n];
    backend.lr = c.lr;
    backend.ctr = c.ctr;
    backend.ca = c.ca;
#else
    (void)backend;
    (void)c;
#endif
}

bool same_ctx(const gc_ctx& a, const gc_ctx& b) {
    gc_ctx x = a, y = b;
    contract_view(y, x);
    for (unsigned n = 0; n < 32; ++n) {
        if (same_fp(x.f[n], y.f[n])) y.f[n] = x.f[n];
        if (same_fp(x.ps1[n], y.ps1[n])) y.ps1[n] = x.ps1[n];
        if (is_nan32(x.r[n]) && is_nan32(y.r[n])) y.r[n] = x.r[n];   // a stored NaN, read back
    }
    return std::memcmp(&x, &y, sizeof x) == 0;
}
bool same_memory(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, std::size_t& mismatch) {
    for (std::size_t o = 0; o + 8 <= a.size(); o += 4) {
        if (!std::memcmp(&a[o], &b[o], 4)) continue;
        auto be32 = [](const std::uint8_t* p) { return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3]; };
        auto be64 = [&](const std::vector<std::uint8_t>& m, std::size_t at) {
            return (std::uint64_t(be32(&m[at])) << 32) | be32(&m[at + 4]);
        };
        std::uint32_t x = be32(&a[o]), y = be32(&b[o]);
        if (is_nan32(x) && is_nan32(y)) continue;
        // Double NaNs: the differing word is either half of an 8-byte value.
        auto nan64_at = [&](const std::vector<std::uint8_t>& m, std::size_t at) {
            return is_nan64((std::uint64_t(be32(&m[at])) << 32) | be32(&m[at + 4]));
        };
        if (nan64_at(a, o) && nan64_at(b, o)) { o += 4; continue; }
        if (o >= 4 && nan64_at(a, o - 4) && nan64_at(b, o - 4)) continue;
        mismatch = o;
        return false;
    }
    return true;
}

void report(const gc_ctx& a, const gc_ctx& backend) {
    gc_ctx b = backend;
    contract_view(b, a);
    for (unsigned n = 0; n < 32; ++n)
        if (a.r[n] != b.r[n]) std::printf("    r%u: c %08x backend %08x\n", n, a.r[n], b.r[n]);
    for (unsigned n = 0; n < 32; ++n)
        if (std::memcmp(&a.f[n], &b.f[n], 8)) std::printf("    f%u: c %016llx backend %016llx\n", n, (unsigned long long)gc_d2u(a.f[n]), (unsigned long long)gc_d2u(b.f[n]));
    for (unsigned n = 0; n < 32; ++n)
        if (std::memcmp(&a.ps1[n], &b.ps1[n], 8)) std::printf("    ps1_%u: c %016llx backend %016llx\n", n, (unsigned long long)gc_d2u(a.ps1[n]), (unsigned long long)gc_d2u(b.ps1[n]));
    for (unsigned n = 0; n < 32; ++n)
        if (a.cr[n] != b.cr[n]) std::printf("    cr bit %u: c %u backend %u\n", n, a.cr[n], b.cr[n]);
    if (a.lr != b.lr) std::printf("    lr: c %08x backend %08x\n", a.lr, b.lr);
    if (a.ctr != b.ctr) std::printf("    ctr: c %08x backend %08x\n", a.ctr, b.ctr);
    if (a.ca != b.ca || a.so != b.so || a.ov != b.ov || a.bc != b.bc)
        std::printf("    xer: c ca %u so %u ov %u bc %u, backend ca %u so %u ov %u bc %u\n", a.ca, a.so, a.ov, a.bc, b.ca, b.so, b.ov, b.bc);
    if (a.fpscr != b.fpscr) std::printf("    fpscr: c %08x backend %08x\n", a.fpscr, b.fpscr);
    for (unsigned n = 0; n < 8; ++n)
        if (a.gqr[n] != b.gqr[n]) std::printf("    gqr%u: c %08x backend %08x\n", n, a.gqr[n], b.gqr[n]);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s IMAGE SEED [STATES]\n", argv[0]);
        return 2;
    }
    unsigned states = argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 8;
    if (!gcrt::memory_init()) return 1;
    gcrt::cpu_init(gcrt::linked_program());
#ifdef GCBE_FUZZ_EABI
    constexpr bool eabi = true;
#else
    constexpr bool eabi = false;
#endif
    auto fns = gcbef::program(static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 0)), eabi);
    char error[256];
    gcbe_program* p = gcbe_load(argv[1], error, sizeof error);
    if (!p) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    std::map<std::uint32_t, gc_func> c_funcs, b_funcs;
    for (unsigned i = 0; i < gc_func_count; ++i) c_funcs[gc_func_table[i].start] = gc_func_table[i].func;
    unsigned r1_entries = 0;
    for (unsigned i = 0; i < gcbe_function_count(p); ++i) {
        const auto& f = gcbe_functions(p)[i];
        b_funcs[f.start] = f.func;
        r1_entries += f.r1_offset != 0;
    }
    if (eabi ? (!r1_entries || r1_entries == gcbe_function_count(p)) : r1_entries != 0) {
        std::fprintf(stderr, "unexpected number of r1-only entries: %u\n", r1_entries);
        return 1;
    }
    unsigned failures = 0, runs = 0;
#ifdef GCBE_FUZZ_EXACT
    // Compare backend builds bit for bit, including NaN signs and payloads
    // which may legitimately differ from the C compiler's result.
    std::uint64_t digest = 14695981039346656037ull;
    auto record = [&](const void* data, std::size_t bytes) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < bytes; ++i)
            digest = (digest ^ p[i]) * 1099511628211ull;
    };
#endif
    // GCBE_FUZZ_ONLY=N[:S] runs one function (and state) and prints its input state.
    long only = -1, only_state = -1;
    if (const char* o = std::getenv("GCBE_FUZZ_ONLY")) {
        only = std::strtol(o, nullptr, 0);
        if (const char* colon = std::strchr(o, ':')) only_state = std::strtol(colon + 1, nullptr, 0);
    }
    for (std::size_t n = 0; n < fns.size(); ++n) {
        gc_func cf = c_funcs[fns[n].address], bf = b_funcs[fns[n].address];
        if (!cf || !bf) {
            std::printf("function %zu (%08x) missing\n", n, fns[n].address);
            return 1;
        }
        for (unsigned s = 0; s < states; ++s) {
            gc_ctx init{};
            init.mem = gc_mem;
            for (unsigned r = 0; r < 32; ++r) init.r[r] = int_value();
            init.r[1] = gcbef::kStack;
            init.r[10] = gcbef::kData + 0x1000;
            init.r[11] = static_cast<std::uint32_t>(rng() % 0x40) * 4;
            for (unsigned r = 0; r < 32; ++r) {
                init.f[r] = fp_value();
                init.ps1[r] = rng() % 4 ? fp_value() : init.f[r];
                init.cr[r] = rng() & 1;
            }
            init.lr = int_value();
            init.ctr = int_value();
            init.ca = rng() & 1;
            init.so = rng() & 1;
            init.ov = rng() & 1;
            init.bc = rng() & 0x7F;
            init.fpscr = static_cast<std::uint32_t>(rng());
            for (unsigned g = 1; g < 8; ++g) init.gqr[g] = gqr_value();   // GQR0 stays zero (EABI)
            randomize_memory();
            if (only >= 0 && (static_cast<long>(n) != only || (only_state >= 0 && static_cast<long>(s) != only_state))) continue;
            if (only >= 0) {
                std::printf("state %u:\n", s);
                for (unsigned r = 0; r < 32; ++r)
                    std::printf("  r%u %08x f%u %016llx ps1_%u %016llx cr%u %u\n", r, init.r[r], r,
                                (unsigned long long)gc_d2u(init.f[r]), r, (unsigned long long)gc_d2u(init.ps1[r]), r, init.cr[r]);
                std::printf("  lr %08x ctr %08x ca %u so %u ov %u fpscr %08x\n", init.lr, init.ctr, init.ca, init.so, init.ov, init.fpscr);
                for (unsigned g = 0; g < 8; ++g) std::printf("  gqr%u %08x\n", g, init.gqr[g]);
            }
            auto before = snapshot();
            gc_ctx a = init, b = init;
            cf(&a);
            auto mem_c = snapshot();
            restore(before);
            // Pointer calls must exercise the loaded backend too. The C reference
            // uses its own table, including for exact-mode computed jumps.
            if (!fns[n].leaf) gcrt::register_functions(gcbe_functions(p), gcbe_function_count(p));
            bf(&b);
            if (!fns[n].leaf) gcrt::register_functions(gc_func_table, gc_func_count);
            auto mem_b = snapshot();
#ifdef GCBE_FUZZ_EXACT
            record(&b, offsetof(gc_ctx, mem));   // guest registers only
            record(mem_b.data(), mem_b.size());
#endif
            if (eabi && !fns[n].leaf) {   // the saved registers of its frame
                const std::size_t top = kRegions[0].size + (gcbef::kStack - kRegions[1].at);
                std::copy(&mem_c[top - gcbef::kSaveSize], &mem_c[top + 8], &mem_b[top - gcbef::kSaveSize]);
            }
            ++runs;
            std::size_t o = 0;
            bool ctx_ok = same_ctx(a, b), mem_ok = same_memory(mem_c, mem_b, o);
            if (ctx_ok && mem_ok) continue;
            if (++failures <= 12) {
                std::printf("MISMATCH function %zu at %08x, state %u%s\n", n, fns[n].address, s, mem_ok ? "" : " (memory)");
                report(a, b);
                if (!mem_ok) {
                    std::uint32_t at = o < kRegions[0].size ? kRegions[0].at + o : kRegions[1].at + (o - kRegions[0].size);
                    std::printf("    mem %08x: c %02x%02x%02x%02x backend %02x%02x%02x%02x\n", at, mem_c[o], mem_c[o + 1],
                                mem_c[o + 2], mem_c[o + 3], mem_b[o], mem_b[o + 1], mem_b[o + 2], mem_b[o + 3]);
                }
            }
        }
    }
#ifdef GCBE_FUZZ_EXACT
    std::printf("exact backend register and memory digest %016llx\n", (unsigned long long)digest);
#endif
    std::printf("%u runs over %zu functions, %u mismatches (%s)\n", runs, fns.size(), failures,
                gcrt::memory_zero_based() ? "zero-based" : "base-register");
    return failures ? 1 : 0;
}
