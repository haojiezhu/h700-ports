// REL modules: two modules laid out in guest memory as OSLink leaves them, read back, turned
// into DOL images, searched for functions and translated. A third, with relocations against a
// module not linked yet, is translated once and run before and after its sites change.
// Usage: gc-rel-modules-test WORKDIR
#include "a64_translate.hpp"
#include "discover.hpp"
#include "gcbe/blob.h"
#include "gcbe/loader.h"
#include "gcbe/modules.hpp"
#include "gcrt/program.hpp"
#include "gcrt/runtime.hpp"
#include "gcrt/sampler.hpp"
#include "image.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern "C" void hle_OSLoadContext(gc_ctx*);

extern "C" void wrap_TestBody(gc_ctx* c, gc_func original) {
    if (c->r[3]) original(c);
    c->r[3] += 17;
}

extern "C" void hle_TestLink(gc_ctx* c) {
    gc_st32(gc_mem, c->r[10] + 8, c->lr);
    gc_st32(gc_mem, c->r[10] + 12, c->r[1]);
    c->r[3] += 11;
}

namespace {

constexpr std::uint32_t kBase = 0x80000000u, kSize = 0x40000;
std::vector<std::uint8_t> ram(kSize);
int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

const std::uint8_t* guest(std::uint32_t address, std::uint32_t size) {
    if (address < kBase || address - kBase > kSize || size > kSize - (address - kBase)) return nullptr;
    return ram.data() + (address - kBase);
}

void put32(std::uint32_t address, std::uint32_t v) {
    std::uint8_t* p = ram.data() + (address - kBase);
    p[0] = std::uint8_t(v >> 24);
    p[1] = std::uint8_t(v >> 16);
    p[2] = std::uint8_t(v >> 8);
    p[3] = std::uint8_t(v);
}

std::uint32_t bl(std::uint32_t from, std::uint32_t to) { return 0x48000001u | ((to - from) & 0x03FFFFFCu); }

// OSModuleInfo and OSModuleHeader (version 3) with absolute offsets, as after OSLink.
void header(std::uint32_t info, std::uint32_t id, std::uint32_t next, std::uint32_t prev, std::uint32_t sections,
            std::uint32_t count, std::uint32_t version, std::uint8_t bss_section, std::uint32_t prolog,
            std::uint32_t epilog, std::uint32_t unresolved) {
    put32(info, id);
    put32(info + 4, next);
    put32(info + 8, prev);
    put32(info + 0x0C, count);
    put32(info + 0x10, sections);
    put32(info + 0x1C, version);
    ram[info - kBase + 0x30] = 1;
    ram[info - kBase + 0x31] = 1;
    ram[info - kBase + 0x32] = 1;
    ram[info - kBase + 0x33] = bss_section;
    put32(info + 0x34, prolog);
    put32(info + 0x38, epilog);
    put32(info + 0x3C, unresolved);
}

void put_guest32(std::uint32_t address, std::uint32_t v) {
    std::uint8_t* p = gcrt::host(address);
    p[0] = std::uint8_t(v >> 24);
    p[1] = std::uint8_t(v >> 16);
    p[2] = std::uint8_t(v >> 8);
    p[3] = std::uint8_t(v);
}

std::uint32_t get_guest32(std::uint32_t address) {
    const std::uint8_t* p = gcrt::host(address);
    return std::uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

const std::uint8_t* guest_mem1(std::uint32_t address, std::uint32_t size) {
    if (address < kBase || address - kBase > gcrt::kRamSize || size > gcrt::kRamSize - (address - kBase)) return nullptr;
    return gcrt::host(address);
}

// One relocation entry: offset from the previous one, type, section, addend.
void reloc(std::uint32_t& at, std::uint16_t offset, std::uint8_t type, std::uint8_t section) {
    put_guest32(at, std::uint32_t(offset) << 16 | std::uint32_t(type) << 8 | section);
    put_guest32(at + 4, 0);
    at += 8;
}

// OSLink of module 6, as far as module 5 sees it: its sites get the callee and data addresses.
void link_other(std::uint32_t text, std::uint32_t callee, std::uint32_t load, std::uint32_t store) {
    put_guest32(text + 0x0C, bl(text + 0x0C, callee));
    put_guest32(text + 0x10, 0x3C600000u | ((load + 0x8000) >> 16));   // lis r3, load@ha
    put_guest32(text + 0x14, 0x38630000u | (load & 0xFFFF));            // addi r3, r3, load@l
    put_guest32(text + 0x1C, 0x3CC00000u | ((store + 0x8000) >> 16));  // lis r6, store@ha
    put_guest32(text + 0x20, 0x90860000u | (store & 0xFFFF));           // stw r4, store@l(r6)
    put_guest32(text + 0x78, 0x3FE00000u | ((load + 0x8000) >> 16));   // lis r31, load@ha
    put_guest32(text + 0x7C, 0x83FF0000u | (load & 0xFFFF));            // lwz r31, load@l(r31)
    put_guest32(text + 0x80, 0x3C800000u | ((load + 0x8000) >> 16));   // lis r4, load@ha
    put_guest32(text + 0x84, 0xC3E40000u | (load & 0xFFFF));            // lfs f31, load@l(r4)
    put_guest32(text + 0x88, 0x3CC00000u | ((store + 0x8000) >> 16));  // lis r6, store@ha
    put_guest32(text + 0x8C, 0x93C60000u | (store & 0xFFFF));           // stw r30, store@l(r6)
}

gcbe::Request test_image(const std::string& path, std::uint32_t text, const std::vector<std::uint32_t>& code) {
    for (std::size_t n = 0; n < code.size(); ++n) put_guest32(text + 4 * n, code[n]);
    gcbe::Module m;
    m.prolog = text;
    m.sections.push_back({text, static_cast<std::uint32_t>(4 * code.size()), true});
    gcbe::Request r;
    r.out = path;
    std::string error;
    check(gcbe::module_dol(guest_mem1, m, r.dol_bytes, error), "test image as a DOL");
    return r;
}

gcbe_program* translate_test(const gcbe::Request& r, const gcbe_program* dol = nullptr) {
    gcbe::Stats stats;
    std::string error;
    if (!gcbe::translate_files(r, stats, {}, error)) {
        check(false, error.c_str());
        return nullptr;
    }
    char message[256] = "";
    auto* p = gcbe_load_module(r.out.c_str(), dol, message, sizeof message);
    check(p != nullptr, message);
    return p;
}

void run_helpers(const std::string& dir) {
    constexpr std::uint32_t dol = 0x80020000, rel = 0x80150000, stack = 0x80160000;
    // Four runs, r29..r31. Enter at r30, including entries never called by the DOL.
    auto main = test_image(dir + "/helpers.gcbe", dol, {
        0x93ABFFF4, 0x93CBFFF8, 0x93EBFFFC, 0x4E800020,    // stw
        0x83ABFFF4, 0x83CBFFF8, 0x83EBFFFC, 0x4E800020,    // lwz
        0xDBABFFE8, 0xDBCBFFF0, 0xDBEBFFF8, 0x4E800020,    // stfd
        0xCBABFFE8, 0xCBCBFFF0, 0xCBEBFFF8, 0x4E800020,    // lfd
        0x93CBFFF4, 0x93EBFFFC, 0x4E800020,                // wrong displacement
    });
    main.module_entries.push_back({dol + 64, true});
    auto* p = translate_test(main);
    if (!p) return;
    gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
    auto r = test_image(dir + "/helper-caller.gcbe", rel, {
        0x9421FFE0, 0x7C0802A6, 0x90010024,     // frame, save LR
        0x39610020, bl(rel + 16, dol + 4),      // save gprs at stack - 8
        0x39610018, bl(rel + 24, dol + 36),     // save fprs at stack - 24
        0x38630017,                            // addi r3,r3,23
        0x39610018, bl(rel + 36, dol + 52),
        0x39610020, bl(rel + 44, dol + 20),
        0x80010024, 0x7C0803A6, 0x38210020, 0x4E800020,
    });
    auto run = [&](bool trimmed) -> unsigned {
        auto* caller = translate_test(r);
        if (!caller) return 0;
        gc_ctx c{};
        c.mem = gc_mem;
        c.lr = 0x12345678;
        c.r[1] = stack;
        c.r[3] = 19;
        c.r[31] = 0x1234;
        c.f[31] = 1.0;
        std::memset(gcrt::host(stack - 32), 0, 40);
        gcbe_functions(caller)[0].func(&c);
        check(c.r[1] == stack && c.r[3] == 42 && c.r[31] == 0x1234 && c.f[31] == 1.0, "helper call results");
        check(get_guest32(stack - 4) == (trimmed ? 0u : 0x1234u) &&
              get_guest32(stack - 16) == (trimmed ? 0u : 0x3ff00000u), "only verified EABI calls trimmed");
        if (r.exact) check(c.lr == 0x12345678 && get_guest32(stack + 4) == c.lr, "exact helper caller LR");
        return gcbe_function_info(caller)[0].code_size;
    };
    const unsigned before = run(false);
    r.options.dol_functions = gcbe_function_info(p);
    r.options.dol_count = gcbe_function_count(p);
    unsigned helpers = 0;
    for (unsigned i = 0; i < r.options.dol_count; ++i)
        helpers += (r.options.dol_functions[i].abi.flags & GCBE_REGISTER_HELPER) != 0;
    check(helpers == 12, "only the four verified DOL helper runs exported");
    const unsigned after = run(true);
    check(after < before, "trimming DOL helpers shrinks the REL caller");
    std::printf("DOL helpers: %u entries, REL caller %u -> %u bytes\n", helpers, before, after);
    r.exact = true;
    run(false);
    r.exact = false;
    r.options.eabi = false;
    run(false);
}

// Link a one-section REL through the real module sync path.
void link_code(gc_ctx& c, std::uint32_t text, unsigned id, const std::vector<std::uint32_t>& code) {
    const std::uint32_t info = text - 0x200, sections = info + 0x100;
    std::memset(gcrt::host(info), 0, 0x200);
    put_guest32(info, id);
    put_guest32(info + 12, 2);
    put_guest32(info + 16, sections);
    put_guest32(info + 0x1C, 3);
    gcrt::host(info + 0x30)[0] = 1;
    put_guest32(info + 0x34, text);
    put_guest32(sections + 8, text | 1);
    put_guest32(sections + 12, 4 * code.size());
    for (std::size_t n = 0; n < code.size(); ++n) put_guest32(text + 4 * n, code[n]);
    put_guest32(gcbe::kModuleList, info);
    hle_OSNotifyLink(&c);
}

void unlink_code(gc_ctx& c) {
    put_guest32(gcbe::kModuleList, 0);
    hle_OSNotifyUnlink(&c);
}

void run_pair_copies(const std::string& dir) {
    constexpr std::uint32_t data = 0x80190000, dest = data + 32;
    auto r = test_image(dir + "/pair-copies.gcbe", 0x80042000, {
        0xE0630000, 0xF0640000,   // psq_l f3,0(r3) / psq_st f3,0(r4)
        0xE0230008, 0xF0240008,   // f1 is also a return value
        0xF0640010,               // store the earlier f3 again
        0xE0A30000, 0xF0A40018,   // neither half of f5 is used again
        0x4E800020,
    });
    auto* p = translate_test(r);
    if (!p) return;
    gc_ctx c{};
    c.mem = gc_mem;
    c.r[3] = data;
    c.r[4] = dest;
    put_guest32(data, 0x80000000);        // negative zero
    put_guest32(data + 4, 0x7F800000);    // positive infinity
    put_guest32(data + 8, 0x3FA00000);
    put_guest32(data + 12, 0xC0200000);
    gcbe_functions(p)[0].func(&c);
    for (unsigned off : {0u, 16u, 24u})
        check(get_guest32(dest + off) == 0x80000000 && get_guest32(dest + off + 4) == 0x7F800000, "paired copy");
    check(c.f[1] == 1.25 && c.ps1[1] == -2.5 && get_guest32(dest + 8) == 0x3FA00000 &&
          get_guest32(dest + 12) == 0xC0200000, "both paired lanes survive the store");
}

void run_shared_state(const std::string& dir, bool timed) {
    constexpr std::uint32_t entry = 0x80043000;
    auto r = test_image(dir + (timed ? "/shared-state.gcbe" : "/shared-state-rt.gcbe"), entry, {
        0x7CA000A6, 0x7C600124, 0x7C8000A6,   // mfmsr r5 / mtmsr r3 / mfmsr r4
        0x3CC0CC01, 0x90A68000,               // stw r5 to 0xcc008000
        0x38600003, 0x7C6903A6,               // li r3,3 / mtctr r3
        0x38630001, 0x4200FFFC, 0x4E800020,   // addi r3,r3,1 / bdnz / blr
    });
    r.options.count_calls = r.options.virtual_time = timed;
    auto* p = translate_test(r);
    if (!p) return;
    gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
    gc_ctx c{};
    c.mem = gc_mem;
    c.r[1] = 0x801A0000;
    c.r[3] = 0x2032;
    const auto saved = gc_hot;
    gc_msr = 0xA032;
    gc_gp.fill = 0;
    gc_step_deadline = ~0ull;
    gc_call(&c, entry);
    check(c.r[3] == 6 && c.r[4] == 0x2032 && gc_msr == 0x2032, "MSR write with EE cleared");
    check(gc_gp.fill == 4 && gc_gp.bytes[0] == 0 && gc_gp.bytes[1] == 0 &&
          gc_gp.bytes[2] == 0xA0 && gc_gp.bytes[3] == 0x32, "big-endian gather after MSR read");
    if (!timed) {
        check(!(gcbe_flags(p) & (GCBE_FLAG_VIRTUAL_TIME | GCBE_FLAG_COUNT_CALLS)), "untimed image flags");
        check(gc_steps == saved.steps && gcbe_calls == saved.calls, "no backedge or entry counts in real time");
        gc_hot = saved;
        return;
    }
    check(gc_steps - saved.steps == 2 && gcbe_calls - saved.calls == 1, "two taken backedges and one entry");
    // Isolate each reason for the safepoint. The callback records which
    // taken branch delivered it, before the next iteration starts.
    for (bool attention : {false, true}) {
        const auto before = gc_steps;
        std::uint64_t delivered = 0;
        auto event = gcrt::schedule_at(0, [&] { delivered = gc_steps - before; });
        c.r[3] = 0x2032;
        c.attn = attention;
        gc_step_deadline = attention ? ~0ull : before + 2;
        gc_call(&c, entry);
        gcrt::cancel(event);
        check(delivered == (attention ? 1u : 2u) && gc_steps - before == 2,
              "attention at first backedge or deadline at second");
    }
    gc_hot = saved;
}

// Non-exact functions let the translator discard the temporary GPR and CR bits.
void run_branches(const std::string& dir) {
    constexpr std::uint32_t bits = 0x80044000, le = bits + 28, ge = le + 28, data = 0x80190000;
    auto r = test_image(dir + "/branches.gcbe", bits, {
        0x80630000, 0x54604FFF, 0x4082000C,   // lwz r3,0(r3) / rlwinm. r0,r3,9,31,31 / bne
        0x38600000, 0x4E800020, 0x38600001, 0x4E800020,
        0xFC011000, 0x4C401382, 0x4182000C,   // fcmpu cr0,f1,f2 / cror 2,0,2 / bt 2
        0x38600000, 0x4E800020, 0x38600001, 0x4E800020,
        0xFC011000, 0x4C220B82, 0x4081000C,   // fcmpu cr0,f1,f2 / cror 1,2,1 / bf 1
        0x38600001, 0x4E800020, 0x38600000, 0x4E800020,
    });
    r.module_entries = {{le, true}, {ge, true}};
    auto* p = translate_test(r);
    if (!p) return;
    gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
    gc_ctx c{};
    c.mem = gc_mem;
    for (auto value : {0u, 0x00800000u, 0xFF7FFFFFu, 0xFFFFFFFFu}) {
        put_guest32(data, value);
        c.r[3] = data;
        gc_call(&c, bits);
        check(c.r[3] == ((value >> 23) & 1), "rotated mask on big-endian word");
    }
    for (double value : {-1.0, -0.0, 1.0, std::numeric_limits<double>::quiet_NaN()}) {
        c.f[1] = value;
        c.f[2] = 0.0;
        gc_call(&c, le);
        check(c.r[3] == (value <= 0.0), "ordered less or equal");
        gc_call(&c, ge);
        check(c.r[3] == (value >= 0.0), "ordered greater or equal");
    }
}

void run_dispatch(const std::string& dir) {
    constexpr std::uint32_t call = 0x80040200, tail = call + 44, target = 0x80180000;
    constexpr std::uint32_t data = 0x80190000, stack = 0x801A0000;
    auto r = test_image(dir + "/pointers.gcbe", call, {
        0x9421FFF0, 0x7C0802A6, 0x90010014,
        0x818A0000, 0x7D8903A6, 0x4E800421,  // lwz r12,0(r10) / mtctr / bctrl
        0x902A0008, 0x80010014, 0x7C0803A6, 0x38210010, 0x4E800020,
        0x818A0000, 0x7D8903A6, 0x4E800420,  // virtual tail
    });
    r.module_entries.push_back({tail, true});
    auto* p = translate_test(r);
    if (!p) return;
    gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
    gcbe::enable_module_translation(dir, p);
    check(gcbe_functions(p)[0].r1_offset != 0, "r1 body is exported separately from the C entry");
    gc_ctx c{};
    c.mem = gc_mem;
    put_guest32(data, target);
    auto run = [&](std::uint32_t from, unsigned result, bool event = false) {
        c.r[1] = stack;
        c.r[3] = 7;
        c.r[10] = data;
        c.attn = event;
        put_guest32(data + 4, 0);
        put_guest32(data + 8, 0);
        gc_call(&c, from);
        const auto sp = from == call ? stack - 16 : stack;
        check(c.r[3] == result && c.r[1] == stack && get_guest32(data + 4) == sp &&
              (from == tail || get_guest32(data + 8) == sp), "pointer or virtual tail result and stack");
    };
    // A counted loop takes one safepoint with the caller's adjusted stack.
    link_code(c, target, 31, {0x38000002, 0x7C0903A6, 0x38630003, 0x4200FFFC, 0x902A0004, 0x4E800020});
    // Same dispatch set, different convention. Hit both ways from both
    // lookup() and translated code, then invalidate a resident entry.
    static const gc_func_entry alias{target + 0x8000, target + 0x8004, [](gc_ctx* ctx) {
        put_guest32(ctx->r[10] + 4, ctx->r[1]);
        ctx->r[3] += 17;
    }, 0};
    gcrt::register_functions(&alias, 1);
    run(call, 13);
    const auto translated = gcrt::lookup(target);
    put_guest32(data, alias.start);
    run(call, 24);
    put_guest32(data, target);
    run(tail, 13);
    check(translated && gcrt::lookup(target) == translated && gcrt::lookup(alias.start) == alias.func,
          "colliding entries retain the correct C function");
    gcrt::unregister_functions(alias.start, alias.end);
    check(!gcrt::lookup(alias.start) && gcrt::lookup(target) == translated, "invalidate colliding entries");
    run(call, 13);
    // An actual decrementer exception resumes the translated loop via OSLoadContext.
    constexpr std::uint32_t os_context = 0x801B0000, handler = 0x80070000;
    static const gc_func_entry exception{handler, handler + 4, [](gc_ctx* ctx) {
        check(ctx->r[3] == 8 && ctx->r[4] == os_context, "decrementer exception context");
        put_guest32(data + 12, ctx->r[1]);
        ctx->r[3] = ctx->r[4];
        hle_OSLoadContext(ctx);
    }, 0};
    gcrt::register_functions(&exception, 1);
    put_guest32(0x800000C0, os_context);
    put_guest32(0x80003000 + 8 * 4, handler);
    put_guest32(data + 12, 0);
    const auto msr = gc_msr;
    gc_msr |= gcrt::MSR_EE;
    gc_mtspr(&c, 22, 0xFFFFFFFF);
    run(call, 13, true);
    check(get_guest32(os_context + 4) == stack - 16 && get_guest32(data + 12) == stack - 16 &&
          (gc_msr & gcrt::MSR_EE), "interrupt sees current r1 and resumes the call");
    gc_msr = msr;
    bool taken = false;
    gcrt::schedule_at(0, [&] {
        taken = true;
        check(c.r[1] == stack - 16, "safepoint sees r1 inside indirect callee");
        unlink_code(c);
        check(!gcrt::lookup(target), "unlinked target gone even though it is still executing");
        link_code(c, target, 32, {0x3863000B, 0x902A0004, 0x4E800020});
    });
    run(call, 13, true);
    check(taken, "scheduled event ran in callee");
    run(tail, 18);
    run(call, 18);
    unlink_code(c);
    static const gc_func_entry native{target, target + 4, [](gc_ctx* ctx) {
        put_guest32(ctx->r[10] + 4, ctx->r[1]);
        ctx->r[3] += 29;
    }, 0};
    gcrt::register_functions(&native, 1);
    run(call, 36);
    run(tail, 36);
    check(gcrt::lookup(target) == native.func, "native replacement remains callable as C");
    // Replace a warm adapter without a preceding unregister as well.
    link_code(c, target, 32, {0x3863000B, 0x902A0004, 0x4E800020});
    run(tail, 18);
    unlink_code(c);
    // Deliberately return a different stack pointer to expose a stale context reload.
    link_code(c, target, 33, {0x38210008, 0x4E800020});
    for (auto from : {call, tail}) {
        c.r[1] = stack;
        gc_call(&c, from);
        check(c.r[1] == stack + 8, "returned w8 survives a call or tail");
    }
    unlink_code(c);
}

std::vector<std::uint32_t> dol_bindings(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    gcbe_header h{};
    file.read(reinterpret_cast<char*>(&h), sizeof h);
    file.seekg(h.relocs_offset);
    std::vector<std::uint32_t> result;
    for (unsigned i = 0; i < h.reloc_count; ++i) {
        gcbe_reloc r{};
        file.read(reinterpret_cast<char*>(&r), sizeof r);
        if (r.import & GCBE_RELOC_DOL) result.push_back(r.import);
    }
    check(file.good(), "read module relocations");
    std::sort(result.begin(), result.end());
    return result;
}

void run_constants(const std::string& dir) {
    constexpr std::uint32_t fast = 0x80060000, mixed = fast + 16, voter = fast + 32, native = fast + 48;
    constexpr std::uint32_t save = native + 4, load = native + 8, exact = native + 12, switches = native + 20;
    constexpr std::uint32_t link = switches + 8;
    constexpr std::uint32_t rel = 0x801C0000, context = 0x801D0000, data = 0x801E0000, stack = 0x801F0000;
    auto main = test_image(dir + "/exports.gcbe", fast, {
        0x38630005, 0x902A0000, 0x4E800020, 0,   // r3 += 5, store r1 at data
        0x38630007, 0x902A0004, 0x4E800020, 0,   // r3 += 7, store r1 at data+4
        0x38600001, bl(voter + 4, mixed), 0x38630001, 0x4E800020,   // vote for r3 in/out
        0x4E800020, 0x4E800020, 0x4E800020,     // three native replacements
        0x38630001, 0x4E800020,                 // exact
        bl(switches, save), 0x4E800020,         // callers must keep the LR in their frame
        0x7C0802A6, 0x900A0010, 0x4E800020,     // mflr r0, stw r0,16(r10)
    });
    for (auto at : {mixed, voter, native, save, load, exact, switches, link}) main.module_entries.push_back({at, true});
    main.config = dir + "/exports.cfg";
    std::ofstream(main.config) << std::hex << "hle " << native << " TestLink\nhle " << save << " OSSaveContext\n"
                               << "save_context " << save << "\nhle " << load << " OSLoadContext\nexact " << exact << "\n";
    auto* p = translate_test(main);
    if (!p) return;
    gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
    const gcbe_export* exports = gcbe_function_info(p);
    gcrt::sampler_add_functions(gcbe_functions(p), gcbe_function_count(p));
    const auto* entry = gcbe_functions(p);
    auto* start = reinterpret_cast<std::uint8_t*>(entry->func);
    check(entry->r1_offset && gcrt::lookup(fast) == entry->func &&
          gcrt::guest_function(start) == fast && gcrt::guest_function(start + entry->r1_offset) == fast,
          "external entry, r1 body and runtime lookup agree");
    auto bind = [&](gcbe::Request& r) {
        r.options.dol_functions = exports;
        r.options.dol_count = gcbe_function_count(p);
    };
    const std::vector<std::uint32_t> calls{
        0x9421FFF0, 0x7C0802A6, 0x90010014,
        bl(rel + 12, fast), bl(rel + 16, mixed), bl(rel + 20, native), bl(rel + 24, exact),
        0x80010014, 0x7C0803A6, 0x38210010, bl(rel + 40, fast) & ~1u,   // r1-only tail
        bl(rel + 44, mixed) & ~1u,                                      // other convention
    };
    auto r = test_image(dir + "/constants.gcbe", rel, calls);
    r.module_entries.push_back({rel + 44, true});
    gc_ctx c{};
    c.mem = gc_mem;
    auto run = [&](std::uint32_t entry, unsigned result) {
        std::memset(gcrt::host(data), 0, 16);
        c.r[1] = stack;
        c.r[3] = 7;
        c.r[10] = data;
        c.lr = 0xABCDEF10;
        gc_call(&c, entry);
        check(c.r[1] == stack && c.r[3] == result, "REL to DOL result and stack");
        if (entry == rel) {
            check(get_guest32(data) == stack && get_guest32(data + 4) == stack - 16, "both DOL conventions see r1");
            check(get_guest32(data + 8) == rel + 24 && get_guest32(data + 12) == stack - 16, "native sees LR and r1");
        }
    };
    auto caller = [&](unsigned result) -> unsigned {
        auto* m = translate_test(r, p);
        if (!m) return 0;
        gcrt::register_functions(gcbe_functions(m), gcbe_function_count(m));
        run(rel, result);
        run(rel + 44, 14);
        return gcbe_function_info(m)[0].code_size;
    };
    const unsigned before = caller(36);
    check(dol_bindings(r.out).empty(), "no bindings without DOL metadata");
    bind(r);
    const unsigned after = caller(36);
    const auto internal = GCBE_RELOC_DOL | GCBE_RELOC_R1 | (fast >> 2), external = GCBE_RELOC_DOL | (mixed >> 2);
    check(dol_bindings(r.out) == std::vector<std::uint32_t>{external, external, internal},
          "two external slots and one shared r1 slot, no native or exact binding");
    check(after < before, "constant DOL bindings shrink the REL caller");
    std::printf("DOL calls: REL caller %u -> %u bytes\n", before, after);
    char error[256]{};
    check(!gcbe_load(r.out.c_str(), error, sizeof error), "bindings require the main DOL");
    auto other = main;
    other.out = dir + "/exports-exact.gcbe";
    other.exact = true;
    auto* other_dol = translate_test(other);
    if (!other_dol) return;
    check(!gcbe_load_module(r.out.c_str(), other_dol, error, sizeof error), "incompatible DOL bindings rejected");
    r.exact = true;
    caller(36);
    check(dol_bindings(r.out).empty(), "exact caller retains normal dispatch");
    r.exact = false;
    r.options.sites = {rel + 12};
    put_guest32(rel + 12, bl(rel + 12, mixed));
    caller(38);
    put_guest32(rel + 12, bl(rel + 12, fast));
    run(rel, 36);

    // A module calls OSSaveContext in the DOL, then OSLoadContext resumes that
    // same translated call. No direct binding may bypass the resume slot.
    r = test_image(dir + "/resume.gcbe", rel, {
        0x3C60801D, bl(rel + 4, save), 0x2C030000, 0x4082000C,
        0x3C60801D, bl(rel + 20, load), 0x38630029, 0x4E800020,
    });
    bind(r);
    auto* resume = translate_test(r, p);
    if (!resume) return;
    check(dol_bindings(r.out).empty(), "context switches retain runtime calls");
    gcbe_functions(resume)[0].func(&c);
    check(c.r[3] == 42 && get_guest32(context + 0x84) == rel + 8, "module returns twice from DOL save_context");

    r = test_image(dir + "/frame.gcbe", rel, {
        0x9421FFF0, 0x7C0802A6, 0x90010014, 0x3C60801D, bl(rel + 16, switches),
        0x80010014, 0x7C0803A6, 0x38210010, 0x4E800020,
    });
    bind(r);
    auto* frame = translate_test(r, p);
    if (!frame) return;
    put_guest32(stack + 4, 0);
    c.lr = 0x2468ACE0;
    gcbe_functions(frame)[0].func(&c);
    check(get_guest32(stack + 4) == 0x2468ACE0, "DOL context switch keeps the REL caller's LR save");

    r = test_image(dir + "/link.gcbe", rel, {
        bl(rel, link), bl(rel + 4, rel + 12), 0x4E800020, bl(rel + 12, native) & ~1u,
    });
    bind(r);
    auto* thunk = translate_test(r, p);
    if (!thunk) return;
    c.r[10] = data;
    gcbe_functions(thunk)[0].func(&c);
    check(get_guest32(data + 16) == rel + 4 && get_guest32(data + 8) == rel + 8,
          "translated DOL reader and native tail thunk see their own link addresses");

    // Identical module bytes and guest addresses across boots. The second boot can
    // reuse the file but needs new pointers. The third has a different exported ABI.
    auto* again = gcbe_load(main.out.c_str(), error, sizeof error);
    check(again && gcbe_functions(again)[0].func != entry->func, "remap the DOL for another boot");
    if (!again) return;
    for (auto* dol : {p, again, other_dol}) {
        gcrt::cpu_init({gcbe_functions(dol), gcbe_function_count(dol), gcbe_dol_hash(dol)});
        gcbe::enable_module_translation(dir, dol);
        link_code(c, rel, 42, calls);
        run(rel, 36);
        unlink_code(c);
    }
}

void run_sites(const std::string& dir) {
    gcrt::cpu_init(gcrt::Program{});
    const std::uint32_t c = 0x80100000u, sections = c + 0x100, imports = c + 0x140, text = c + 0x200;
    const std::uint32_t f = text, g = text + 0x40, h = text + 0x50, unresolved = text + 0x60, called = 0x80140000u;
    const std::uint32_t code[] = {
        0x7C0802A6u, 0x90010004u, 0x9421FFF0u,
        bl(text + 0x0C, unresolved),   // site: bl into module 6
        0x3C600000u, 0x38630000u,      // sites: lis/addi r3 of module 6's data
        0x80830000u,                   // lwz r4, 0(r3)
        0x3CC00000u, 0x90860000u,      // sites: lis r6 and stw r4 into module 6's data
        0x80010014u, 0x38210010u, 0x7C0803A6u, 0x4E800020u,
        0, 0, 0,
        0x38A00055u, 0x3CE08014u, 0x90A70000u, 0x4E800020u,   // g: stores 0x55 at `called`
        0x38A00066u, 0x3CE08014u, 0x90A70000u, 0x4E800020u,   // h: stores 0x66 there
        0x4E800020u,                   // unresolved
        // saved: sites that write and read registers its callers keep
        0x9421FFE0u, 0x93E1001Cu, 0x93C10018u, 0xDBE10010u, 0x7C7E1B78u,   // frame, r30 = r3
        0x3FE00000u, 0x83FF0000u,      // sites: lis/lwz r31 from module 6's data
        0x3C800000u, 0xC3E40000u,      // sites: lis r4 and lfs f31 from there
        0x3CC00000u, 0x93C60000u,      // sites: lis r6 and stw r30 into it
        0x7C7FF214u, 0xFC20F890u,      // add r3, r31, r30; fmr f1, f31
        0xCBE10010u, 0x83C10018u, 0x83E1001Cu, 0x38210020u, 0x4E800020u,
    };
    const std::uint32_t saved = text + 0x64;
    for (std::uint32_t k = 0; k < sizeof code / 4; ++k) put_guest32(text + 4 * k, code[k]);
    put_guest32(sections, 0);
    put_guest32(sections + 4, 0);
    put_guest32(sections + 8, text | 1);
    put_guest32(sections + 12, sizeof code);
    // Imports: the DOL and module 5 itself are resolved; module 6 is not linked yet.
    std::uint32_t rel = c + 0x180;
    put_guest32(imports, 0);
    put_guest32(imports + 4, rel);
    reloc(rel, 0, 203, 0);
    put_guest32(imports + 8, 6);
    put_guest32(imports + 12, rel);
    reloc(rel, 0, 202, 1);
    reloc(rel, 0x0C, 10, 0);
    reloc(rel, 0x06, 6, 0);
    reloc(rel, 0x04, 4, 0);
    reloc(rel, 0x08, 6, 0);
    reloc(rel, 0x04, 4, 0);
    reloc(rel, 0x58, 6, 0);
    reloc(rel, 0x04, 4, 0);
    reloc(rel, 0x04, 6, 0);
    reloc(rel, 0x04, 4, 0);
    reloc(rel, 0x04, 6, 0);
    reloc(rel, 0x04, 4, 0);
    reloc(rel, 0, 203, 0);
    put_guest32(c, 5);
    put_guest32(c + 0x0C, 2);
    put_guest32(c + 0x10, sections);
    put_guest32(c + 0x1C, 3);
    put_guest32(c + 0x28, imports);
    put_guest32(c + 0x2C, 16);
    gcrt::host(c + 0x30)[0] = 1;
    gcrt::host(c + 0x32)[0] = 1;
    put_guest32(c + 0x34, f);
    put_guest32(c + 0x3C, unresolved);

    gcbe::Module m;
    std::string error;
    check(gcbe::read_linked_module(guest_mem1, c, m, error), "read module 5");
    std::vector<std::uint32_t> at;
    for (const auto& s : m.sites) at.push_back(s.address);
    check(at == std::vector<std::uint32_t>{text + 0x0C, text + 0x10, text + 0x14, text + 0x1C, text + 0x20, text + 0x78,
                                           text + 0x7C, text + 0x80, text + 0x84, text + 0x88, text + 0x8C} &&
              m.sites[0].branch && !m.sites[1].branch,
          "sites of the relocations against module 6 only");
    const std::uint32_t other = 0x80118000u;
    put_guest32(other, 6);
    put_guest32(other + 4, 0);
    put_guest32(gcbe::kModuleList, other);
    gcbe::Module resolved;
    check(gcbe::read_linked_module(guest_mem1, c, resolved, error) && resolved.sites.empty(),
          "no sites against a module that is linked");
    put_guest32(gcbe::kModuleList, 0);

    const std::uint64_t key = gcbe::module_code_key(guest_mem1, m);
    std::vector<std::uint8_t> dol;
    check(gcbe::module_dol(guest_mem1, m, dol, error), "module 5 as a DOL");
    const std::uint32_t d0 = 0x80120000u, d1 = 0x80128000u, out0 = 0x80121000u, out1 = 0x80129000u;
    link_other(text, g, d0, out0);
    check(gcbe::module_code_key(guest_mem1, m) == key, "linking module 6 keeps the code key");
    std::vector<std::uint8_t> linked_dol;
    gcbe::module_dol(guest_mem1, m, linked_dol, error);
    check(linked_dol == dol, "linking module 6 keeps the DOL image");
    put_guest32(text + 0x18, 0x80830004u);
    check(gcbe::module_code_key(guest_mem1, m) != key, "a change outside the sites changes the code key");
    put_guest32(text + 0x18, code[6]);

    gcbe::Request request;
    request.dol_bytes = dol;
    request.out = dir + "/sites.gcbe";
    for (const auto& s : m.sites) request.options.sites.push_back(s.address);
    request.module_entries = {{g, true}, {h, true}, {unresolved, true}, {saved, true}};
    gcbe::Stats stats;
    check(gcbe::translate_files(request, stats, [](std::size_t, std::size_t) {}, error), "translate module 5");
    char message[256] = "";
    gcbe_program* program = gcbe_load(request.out.c_str(), message, sizeof message);
    check(program != nullptr, "load module 5's code");
    if (!program) return;
    gcrt::register_functions(gcbe_functions(program), gcbe_function_count(program));
    check(gcrt::lookup(f) && gcrt::lookup(g) && gcrt::lookup(h), "module 5's functions callable");
    if (!gcrt::lookup(f)) return;

    put_guest32(d0, 0x11111111u);
    put_guest32(d1, 0x22222222u);
    auto run = [&](std::uint32_t data, std::uint32_t value, std::uint32_t out, std::uint32_t callee, const char* what) {
        gc_ctx ctx{};
        ctx.mem = gc_mem;
        ctx.r[1] = 0x80130000u;
        put_guest32(called, 0);
        gcrt::lookup(f)(&ctx);
        check(ctx.r[3] == data && ctx.r[4] == value && get_guest32(out) == value && get_guest32(called) == callee, what);
        ctx.r[3] = 5;
        ctx.r[30] = 0x1234;
        ctx.r[31] = 0x5678;
        ctx.f[31] = 2.5;
        gcrt::lookup(saved)(&ctx);
        check(ctx.r[3] == value + 5 && get_guest32(out) == 5 && ctx.r[30] == 0x1234 && ctx.r[31] == 0x5678 && ctx.f[31] == 2.5 &&
                  ctx.f[1] == static_cast<double>(gc_u2f(value)), "sites of registers the callers keep");
    };
    run(d0, 0x11111111u, out0, 0x55, "sites as module 6 first links");
    link_other(text, h, d1, out1);
    run(d1, 0x22222222u, out1, 0x66, "the same code after module 6 links elsewhere");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: gc-rel-modules-test WORKDIR\n");
        return 2;
    }
    const std::uint32_t a = 0x80010000u, a_sections = a + 0x100, text = a + 0x200, ctors = a + 0x400,
                        data = a + 0x420, bss = 0x80020000u;
    // Module A: prolog (calls internal), epilog, unresolved, a function reached only through
    // .ctors, one reached by the prolog's bl, one called through a vtable in .data.
    const std::uint32_t prolog = text, epilog = text + 0x20, unresolved = text + 0x24, by_ctor = text + 0x28,
                        internal = text + 0x30, by_vtable = text + 0x38;
    const std::uint32_t code[] = {
        0x9421FFF0u, 0x7C0802A6u, 0x90010014u, bl(text + 0x0C, internal), 0x80010014u, 0x7C0803A6u, 0x38210010u,
        0x4E800020u,                // prolog
        0x4E800020u,                // epilog
        0x4E800020u,                // unresolved
        0x38600001u, 0x4E800020u,   // by_ctor
        0x38600002u, 0x4E800020u,   // internal
        0x38600003u, 0x4E800020u,   // by_vtable
    };
    for (std::uint32_t k = 0; k < sizeof code / 4; ++k) put32(text + 4 * k, code[k]);
    put32(ctors, by_ctor);
    put32(data + 4, by_vtable);
    // Sections: null, .text (exec bit), .ctors, .data, .bss.
    const std::uint32_t a_table[][2] = {
        {0, 0}, {text | 1, sizeof code}, {ctors, 8}, {data, 0x10}, {bss, 0x40}};
    for (std::uint32_t i = 0; i < 5; ++i) {
        put32(a_sections + 8 * i, a_table[i][0]);
        put32(a_sections + 8 * i + 4, a_table[i][1]);
    }
    // Module B: version 2, one text section, after A in the list.
    const std::uint32_t b = 0x80030000u, b_sections = b + 0x100, b_text = b + 0x200;
    put32(b_text, 0x4E800020u);
    put32(b_sections, 0);
    put32(b_sections + 4, 0);
    put32(b_sections + 8, b_text | 1);
    put32(b_sections + 12, 4);
    header(a, 7, b, 0, a_sections, 5, 3, 4, prolog, epilog, unresolved);
    header(b, 9, 0, a, b_sections, 2, 2, 0, b_text, b_text, b_text);
    put32(gcbe::kModuleList, a);
    put32(gcbe::kModuleList + 4, b);

    const auto list = gcbe::module_list(guest);
    check(list == std::vector<std::uint32_t>{a, b}, "module list order");

    gcbe::Module m;
    std::string error;
    check(gcbe::read_linked_module(guest, a, m, error), "read module A");
    check(m.id == 7 && m.version == 3 && m.prolog == prolog && m.epilog == epilog && m.unresolved == unresolved,
          "module A header");
    check(m.sections.size() == 4, "module A: the null section is left out");
    check(m.sections.size() == 4 && m.sections[0].exec && m.sections[0].address == text && !m.sections[1].exec &&
              m.sections[3].bss && m.sections[3].address == bss,
          "module A sections");

    std::vector<std::uint8_t> dol;
    check(gcbe::module_dol(guest, m, dol, error), "module A as a DOL");
    gcr::Image image;
    check(image.load_dol_bytes(dol, error), "DOL image parses");
    check(image.entry() == prolog && image.in_text(by_vtable) && !image.in_text(ctors), "DOL entry and text");
    check(image.read32(data + 4) == by_vtable && image.read32(text) == code[0], "DOL bytes");

    std::set<std::uint32_t> starts;
    for (const auto& f : gcr::discover_functions(image)) starts.insert(f.start);
    for (std::uint32_t f : {prolog, epilog, unresolved, by_ctor, internal, by_vtable})
        if (!starts.count(f)) {
            std::fprintf(stderr, "FAIL: function %08x not found\n", f);
            ++failures;
        }

    const std::uint64_t key = gcbe::module_code_key(guest, m);
    put32(data, 0x12345678u);
    check(gcbe::module_code_key(guest, m) == key, "a data write keeps the code key");
    put32(internal, 0x38600004u);
    check(gcbe::module_code_key(guest, m) != key, "a code change changes the code key");
    put32(internal, code[12]);

    // Build an explicit zero-based blob before this process reserves guest memory, then verify in
    // a forked child with GCRT_NO_ZERO_MEM=1 that it is rejected and that automatic layout probing
    // retranslates for the base-register layout without caller changes.
    {
        gcbe::Request zreq;
        zreq.dol_bytes = dol;
        zreq.out = std::string(argv[1]) + "/module-zero.gcbe";
        zreq.options.zero_mem = true;
        zreq.explicit_layout = true;
        gcbe::Stats zstats;
        check(gcbe::translate_files(zreq, zstats, [](std::size_t, std::size_t) {}, error), "translate explicit zero-mem module");
        std::uint8_t sha[20];
        gcbe::sha1(dol.data(), dol.size(), sha);
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            setenv("GCRT_NO_ZERO_MEM", "1", 1);
            int cfail = 0;
            char cmsg[256] = "";
            if (gcbe_cache_valid(zreq.out.c_str(), sha, GCBE_FLAG_DISCOVERED)) ++cfail;
            if (gcbe_load(zreq.out.c_str(), cmsg, sizeof cmsg) != nullptr) ++cfail;
            gcbe::Request breq;
            breq.dol_bytes = dol;
            breq.out = std::string(argv[1]) + "/module-base-auto.gcbe";
            gcbe::Stats bstats;
            std::string berr;
            if (!gcbe::translate_files(breq, bstats, [](std::size_t, std::size_t) {}, berr)) ++cfail;
            if (!gcbe_cache_valid(breq.out.c_str(), sha, GCBE_FLAG_DISCOVERED)) ++cfail;
            gcbe_program* bp = gcbe_load(breq.out.c_str(), cmsg, sizeof cmsg);
            if (!bp || (gcbe_flags(bp) & GCBE_FLAG_ZERO_MEM) != 0) ++cfail;
            _exit(cfail ? 1 : 0);
        }
        int status = 0;
        waitpid(child, &status, 0);
        check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "base-register child rejects zero-mem blob and auto-retranslates");
    }

    gcbe::Request request;
    request.dol_bytes = dol;
    request.out = std::string(argv[1]) + "/module.gcbe";
    gcbe::Stats stats;
    check(gcbe::translate_files(request, stats, [](std::size_t, std::size_t) {}, error), "translate module A");
    char message[256] = "";
    gcbe_program* program = gcbe_load(request.out.c_str(), message, sizeof message);
    check(program != nullptr, "load module A's code");
    if (program) {
        std::set<std::uint32_t> translated;
        for (unsigned n = 0; n < gcbe_function_count(program); ++n) translated.insert(gcbe_functions(program)[n].start);
        check(translated == starts, "every discovered function translated");
        std::uint8_t sha[20];
        gcbe_dol_sha1(program, sha);
        check(gcbe_cache_valid(request.out.c_str(), sha, gcbe_flags(program)), "the image is a valid cache");
        // A blob compiled for the opposite memory layout must be refused by both cache validation and loader.
        gcbe::Request wrong;
        wrong.dol_bytes = dol;
        wrong.out = std::string(argv[1]) + "/module-wrong-layout.gcbe";
        wrong.options.zero_mem = !gcrt::memory_zero_based();
        wrong.explicit_layout = true;
        gcbe::Stats wstats;
        check(gcbe::translate_files(wrong, wstats, [](std::size_t, std::size_t) {}, error), "translate mismatched layout module");
        check(!gcbe_cache_valid(wrong.out.c_str(), sha, GCBE_FLAG_DISCOVERED), "mismatched layout cache is invalid");
        check(gcbe_load(wrong.out.c_str(), message, sizeof message) == nullptr, "loader refuses mismatched layout blob");
        // A build with other natives: the image names a symbol this executable lacks.
        std::ifstream in(request.out, std::ios::binary);
        std::vector<char> image((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        gcbe_header h;
        std::memcpy(&h, image.data(), sizeof h);
        check(h.import_count > 0, "the image has imports");
        image[h.imports_offset] = 'X';
        const std::string other = std::string(argv[1]) + "/module-other.gcbe";
        std::ofstream(other, std::ios::binary).write(image.data(), static_cast<std::streamsize>(image.size()));
        check(!gcbe_cache_valid(other.c_str(), sha, gcbe_flags(program)), "an image with a missing import is stale");
        // A power cut can leave a file of the right size with other contents: it is translated again and replaced.
        image[h.imports_offset] ^= 'X' ^ std::ifstream(request.out, std::ios::binary).seekg(h.imports_offset).get();
        image[h.code_offset + 4] ^= 1;
        const std::string damaged = std::string(argv[1]) + "/module-damaged.gcbe";
        std::ofstream(damaged, std::ios::binary).write(image.data(), static_cast<std::streamsize>(image.size()));
        check(gcbe_cache_valid(damaged.c_str(), sha, gcbe_flags(program)), "the header of a damaged file looks right");
        check(!gcbe_load(damaged.c_str(), message, sizeof message), "a damaged file is not loaded");
        int translations = 0;
        const auto translate = [&](std::vector<std::uint8_t>& out, std::string& failure) {
            ++translations;
            gcbe::Stats again;
            return gcbe::translate_image(request, out, again, [](std::size_t, std::size_t) {}, failure);
        };
        const auto stored = [&](const std::string& path) {
            return gcbe::stored_program(path, sha, gcbe_flags(program), nullptr, translate, error);
        };
        check(stored(damaged) && translations == 1, "a damaged file is translated again");
        check(stored(damaged) && translations == 1, "and replaced");
        h.dol_hash ^= 1;
        std::fstream(damaged, std::ios::binary | std::ios::in | std::ios::out).write(reinterpret_cast<const char*>(&h), sizeof h);
        check(stored(damaged) && translations == 2, "a damaged header is found too");
        check(stored(std::string(argv[1]) + "/no such folder/module.gcbe") && translations == 3, "an image that cannot be stored runs");
    }

    check(gcbe::read_linked_module(guest, b, m, error) && m.version == 2 && m.sections.size() == 1, "module B");
    put32(b + 0x1C, 7);
    check(!gcbe::read_linked_module(guest, b, m, error), "unknown version rejected");
    put32(b + 0x1C, 2);
    put32(b_sections + 12, 0x01000000u);
    check(!gcbe::read_linked_module(guest, b, m, error), "section outside memory rejected");

    if (!gcrt::memory_init()) return 1;
    {
        gcbe::Request wrapped = request;
        wrapped.options.count_calls = true;
        wrapped.config = std::string(argv[1]) + "/wrapped.cfg";
        wrapped.out = std::string(argv[1]) + "/wrapped.gcbe";
        std::ofstream(wrapped.config) << "wrap " << std::hex << internal << " TestBody\nwrap_rel 42 8 TestBody\n"
                                      << "trace_wrap " << prolog << " TestTrace\ntrace_wrap_rel 41 8 TestTrace\n";
        gcr::Config cfg;
        check(gcr::load_config(wrapped.config, cfg, error, true) && cfg.wrap.count(prolog) &&
                  cfg.rel_wrap.count({41, 8}), "virtual time enables trace wrappers");
        wrapped.options.virtual_time = false;
        check(gcbe::translate_files(wrapped, stats, {}, error), "translate with a wrapper");
        const auto* p = gcbe_load(wrapped.out.c_str(), message, sizeof message);
        check(p != nullptr, "load with a wrapper");
        if (p) {
            gc_ctx c{};
            c.mem = gc_mem;
            c.r[1] = kBase + kSize - 32;
            c.r[3] = 1;
            const auto before = gcbe_calls;
            gcbe_functions(p)[0].func(&c);
            check(gcbe_calls - before == 2, "count wrapper entry once and include its caller");
            check(c.r[3] == 19, "direct call through the wrapper and its C callable original");
            c.r[3] = 0;
            gcbe_functions(p)[0].func(&c);
            check(c.r[3] == 17, "wrapper may skip its original");
            gcrt::cpu_init({gcbe_functions(p), gcbe_function_count(p), gcbe_dol_hash(p)});
            gcbe::enable_module_translation(argv[1], p);
            for (unsigned id : {42, 41, 42}) {
                const auto start = id == 41 ? 0x80160000u : 0x80170000u;
                link_code(c, start, id, {bl(start, start + 8), 0x4E800020, 0x38600002, 0x4E800020});
                c.r[3] = 1;
                gc_call(&c, start + 8);
                check(c.r[3] == (id == 42 ? 19u : 2u), "module wrapper follows the ID and text offset");
                unlink_code(c);
            }
        }
    }
    run_sites(argv[1]);
    run_helpers(argv[1]);
    run_pair_copies(argv[1]);
    run_shared_state(argv[1], false);
    run_shared_state(argv[1], true);
    run_branches(argv[1]);
    run_dispatch(argv[1]);
    run_constants(argv[1]);

    if (failures) return 1;
    std::printf("rel modules: ok\n");
    return 0;
}
