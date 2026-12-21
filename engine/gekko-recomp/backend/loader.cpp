// Loader for translated code images: maps the code executable, binds runtime imports and
// builds the guest function table. Also provides the out-of-line helpers the translated
// code calls for rare paths.
#include "gcbe/loader.h"

#include "gcbe/blob.h"
#include "gcrt/runtime.hpp"
#include "gcrt/sampler.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

extern "C" {

uint64_t gcbe_io_read64(uint32_t ea) { return (uint64_t(gc_io_read32(ea)) << 32) | gc_io_read32(ea + 4); }

struct gcbe_pair { double ps0, ps1; };

gcbe_pair gcbe_psq_l(gc_ctx* c, uint32_t ea, uint32_t w, uint32_t i) {
    gcbe_pair r;
    gc_psq_l(c, gc_mem, ea, w, i, &r.ps0, &r.ps1);
    return r;
}

void gcbe_psq_st(gc_ctx* c, uint32_t ea, uint32_t w, uint32_t i, double ps0, double ps1) {
    gc_psq_st(c, gc_mem, ea, w, i, ps0, ps1);
}

// Registers of translated code at a replaced access, as gcbe_io_stub saves them.
struct gcbe_registers {
    std::uint64_t x[32];            // x[31]: the condition flags
    std::uint64_t v[32][2];
};
void gcbe_io_stub();
void gc_call_r1();   // translated callers only, see below
// Performs the access instruction *word, whose address is a hardware register, for that code.
void gcbe_io_access(gcbe_registers* r, const std::uint32_t* word);

} // extern "C"

struct gcbe_program {
    std::uint8_t dol_sha1[20] = {};
    std::uint8_t* code = nullptr;
    std::size_t mapped = 0;
    std::uint32_t flags = 0;
    std::uint64_t dol_hash = 0;
    std::vector<gc_func_entry> functions;
    std::vector<gcbe_export> info;
    std::vector<gcbe_module_wrap> wraps;
};

namespace {

struct Symbol {
    const char* name;
    const void* address;
};

const Symbol kRuntime[] = {
    {"gcbe_calls", &gcbe_calls}, {"gc_hot", &gc_hot},
    {"gc_mem", &gc_mem}, {"gc_attn", (const void*)&gc_attn}, {"gc_steps", &gc_steps},
    {"gc_step_deadline", &gc_step_deadline}, {"gc_msr", &gc_msr}, {"gc_sr", gc_sr},
    {"gc_safepoint", (const void*)&gc_safepoint}, {"gc_spin", (const void*)&gc_spin}, {"gc_call", (const void*)&gc_call},
    {"gc_jump", (const void*)&gc_jump}, {"gc_mtmsr", (const void*)&gc_mtmsr}, {"gc_mfspr", (const void*)&gc_mfspr},
    {"gc_mtspr", (const void*)&gc_mtspr}, {"gc_mftb", (const void*)&gc_mftb}, {"gc_sc", (const void*)&gc_sc},
    {"gc_rfi", (const void*)&gc_rfi}, {"gc_trap", (const void*)&gc_trap}, {"gc_illegal", (const void*)&gc_illegal},
    {"gcrt_setjmp", (const void*)&gcrt_setjmp}, {"gc_resume_slot", (const void*)&gc_resume_slot},
    {"gc_mtfsf", (const void*)&gc_mtfsf}, {"gc_fctiw", (const void*)&gc_fctiw},
    {"gc_io_read8", (const void*)&gc_io_read8}, {"gc_io_read16", (const void*)&gc_io_read16},
    {"gc_io_read32", (const void*)&gc_io_read32}, {"gcbe_io_read64", (const void*)&gcbe_io_read64},
    {"gc_io_write8", (const void*)&gc_io_write8}, {"gc_io_write16", (const void*)&gc_io_write16},
    {"gc_io_write32", (const void*)&gc_io_write32}, {"gc_io_write64", (const void*)&gc_io_write64},
    {"gcbe_psq_l", (const void*)&gcbe_psq_l}, {"gcbe_psq_st", (const void*)&gcbe_psq_st},
    {"gc_call_site", (const void*)&gc_call_site},
    {"gc_call_r1", (const void*)&gc_call_r1},
    {"gc_gp", (const void*)&gc_gp}, {"gc_gather_burst", (const void*)&gc_gather_burst},
    {"hle_Nop", (const void*)&hle_Nop}, {"hle_PSMTXConcat", (const void*)&hle_PSMTXConcat},
    {"hle_PSVECAdd", (const void*)&hle_PSVECAdd}, {"hle_PSVECSubtract", (const void*)&hle_PSVECSubtract}, {"hle_PSVECScale", (const void*)&hle_PSVECScale}, {"hle_PSVECNormalize", (const void*)&hle_PSVECNormalize}, {"hle_PSVECSquareMag", (const void*)&hle_PSVECSquareMag}, {"hle_PSVECCrossProduct", (const void*)&hle_PSVECCrossProduct},
    {"hle_PSVECMag", (const void*)&hle_PSVECMag}, {"hle_sinf", (const void*)&hle_sinf}, {"hle_cosf", (const void*)&hle_cosf}, {"hle_WriteMTXPS4x3", (const void*)&hle_WriteMTXPS4x3},
    {"hle_WriteMTXPS3x3from3x4", (const void*)&hle_WriteMTXPS3x3from3x4}, {"hle_VecNormalizeSafe", (const void*)&hle_VecNormalizeSafe},
    {"hle_NameHashFind", (const void*)&hle_NameHashFind}, {"hle_NameParamGet", (const void*)&hle_NameParamGet}, {"hle_FindEntryByKey", (const void*)&hle_FindEntryByKey},
    {"hle_OSNotifyLink", (const void*)&hle_OSNotifyLink}, {"hle_OSNotifyUnlink", (const void*)&hle_OSNotifyUnlink},
    {"hle_DrawPass", (const void*)&hle_DrawPass}, {"hle_MapCapture", (const void*)&hle_MapCapture},
    {"hle_LightMaps", (const void*)&hle_LightMaps}, {"hle_ReverbHiExpBrawl", (const void*)&hle_ReverbHiExpBrawl},
};

// Accesses that reach a hardware register without a check (Options::io_faults) fault; on_fault
// replaces the instruction with a branch to a stub that calls gcbe_io_access:
//   str x30, [sp, #-16]!; ldr x30, 1f; blr x30; ldr x30, [sp], #16; b next; .word access; 1: .quad gcbe_io_stub
constexpr std::size_t kStub = 32, kStubs = 8192;
struct Region { std::uint8_t* code; std::size_t size; std::uint8_t* stubs; std::size_t room, used; Region* next; };
std::atomic<Region*> regions{nullptr};   // images are never unmapped

struct Access { bool load, vector; unsigned size, rt; std::uint8_t* at; std::uint32_t ea; };
// Decodes a guest access: [x28, Wm, UXTW] or an offset from a host address.
bool decode_access(std::uint32_t w, const std::uint64_t* x, Access& a) {
    const unsigned rn = (w >> 5) & 31, opc = (w >> 22) & 3;
    const unsigned bytes = 1u << (w >> 30);
    if (opc > 1 || rn == 31) return false;
    std::uint64_t at;
    if ((w & 0x3B20FC00u) == 0x38204800u) at = x[rn] + static_cast<std::uint32_t>(x[(w >> 16) & 31]);
    else if ((w & 0x3B000000u) == 0x39000000u) at = x[rn] + std::uint64_t((w >> 10) & 0xFFF) * bytes;
    else if ((w & 0x3B200C00u) == 0x38000000u) at = x[rn] + static_cast<std::int64_t>(static_cast<std::int32_t>(w << 11) >> 23);
    else return false;
    const std::uint64_t ea = at - reinterpret_cast<std::uint64_t>(gc_mem);
    a = {opc == 1, ((w >> 26) & 1) != 0, bytes, w & 31, reinterpret_cast<std::uint8_t*>(at), static_cast<std::uint32_t>(ea)};
    return ea < 0x100000000ull && gc_is_io(a.ea);
}

bool patch_access(std::uint8_t* pc, const std::uint64_t* x) {
    Region* region = nullptr;
    for (Region* r = regions.load(std::memory_order_acquire); r && !region; r = r->next)
        if (pc >= r->code && pc < r->code + r->size) region = r;
    std::uint32_t word;
    Access access;
    if (!region) return false;
    std::memcpy(&word, pc, 4);
    if (!decode_access(word, x, access)) return false;
    const bool full = region->used == region->room;
    static const bool log = std::getenv("GCBE_IO_LOG") != nullptr;
    if (log || full) {
        char line[128];
        std::snprintf(line, sizeof line, "gcbe: %s hardware register %08x in function %08x without a check%s\n",
                      access.load ? "reads" : "writes", access.ea, gcrt::guest_function(pc), full ? "; no room for its stub" : "");
        write(2, line, std::strlen(line));
    }
    if (full) return false;
    std::uint8_t* stub = region->stubs + region->used++ * kStub;
    const auto jump = [](const std::uint8_t* from, const std::uint8_t* to) { return 0x14000000u | (static_cast<std::uint32_t>((to - from) >> 2) & 0x03FFFFFFu); };
    const std::uint32_t words[6] = {0xF81F0FFEu, 0x580000BEu, 0xD63F03C0u, 0xF84107FEu, jump(stub + 16, pc + 4), word};
    const auto call = reinterpret_cast<std::uint64_t>(&gcbe_io_stub);
    const std::uint32_t branch = jump(pc, stub);
    auto store = [&] {
        std::memcpy(stub, words, sizeof words);
        std::memcpy(stub + sizeof words, &call, 8);
        std::memcpy(pc, &branch, 4);
    };
#ifdef __APPLE__
    pthread_jit_write_protect_np(0);
    store();
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(stub, kStub);
    sys_icache_invalidate(pc, 4);
#else
    const std::uintptr_t page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
    auto protect = [&](std::uint8_t* at, int protection) {
        return mprotect(reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(at) & ~(page - 1)), page, protection) == 0;
    };
    if (!protect(stub, PROT_READ | PROT_WRITE) || !protect(pc, PROT_READ | PROT_WRITE)) return false;
    store();
    protect(stub, PROT_READ | PROT_EXEC);
    protect(pc, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(reinterpret_cast<char*>(stub), reinterpret_cast<char*>(stub + kStub));
    __builtin___clear_cache(reinterpret_cast<char*>(pc), reinterpret_cast<char*>(pc + 4));
#endif
    return true;
}

bool on_fault(void* context) {
    auto* uc = static_cast<ucontext_t*>(context);
#ifdef __APPLE__
    const std::uint64_t* x = uc->uc_mcontext->__ss.__x;
    const std::uint64_t pc = uc->uc_mcontext->__ss.__pc;
#else
    const auto* x = reinterpret_cast<const std::uint64_t*>(uc->uc_mcontext.regs);
    const std::uint64_t pc = uc->uc_mcontext.pc;
#endif
    return patch_access(reinterpret_cast<std::uint8_t*>(pc), x);
}

std::size_t stub_room(std::size_t code_size) { return std::min(kStubs, code_size / 4); }

void watch_accesses(std::uint8_t* code, std::size_t size, std::uint8_t* stubs) {
    gcrt::access_fault = on_fault;
    gcrt::install_fault_handler();
    regions.store(new Region{code, size, stubs, stub_room(size), 0, regions.load(std::memory_order_relaxed)}, std::memory_order_release);
}

const void* resolve(const std::string& name) {
    for (const auto& s : kRuntime)
        if (name == s.name) return s.address;
    // hle_ and wrap_ replacements live in the runtime or the port's own sources.
    return dlsym(RTLD_DEFAULT, name.c_str());
}

const void* resolve_dol(const gcbe_program* dol, std::uint32_t binding) {
    if (!dol) return nullptr;
    const auto target = binding << 2;
    const auto it = std::lower_bound(dol->info.begin(), dol->info.end(), target,
                                     [](const gcbe_export& f, std::uint32_t a) { return f.start < a; });
    if (it == dol->info.end() || it->start != target || !(it->abi.flags & GCBE_LINKABLE) ||
        bool(binding & GCBE_RELOC_R1) != bool(it->abi.r1_offset)) return nullptr;
    const auto entry = dol->functions[it - dol->info.begin()].func;
    return reinterpret_cast<const std::uint8_t*>(entry) + it->abi.r1_offset;
}

void fail(char* error, std::size_t size, const std::string& message) {
    if (error && size) std::snprintf(error, size, "%s", message.c_str());
}

} // namespace

#ifdef __APPLE__
#define GCBE_NAME(x) "_" #x
#else
#define GCBE_NAME(x) #x
#endif

// Translated EABI call or tail branch: w17 = guest address, w8 = r1 in/out,
// x27/x28 = context/memory. On a hit, jump straight to the scheduled entry without
// touching the stack or changing LR. The cache is the same one that lookup() uses.
asm(".text\n.p2align 6\n.globl " GCBE_NAME(gc_call_r1) "\n" GCBE_NAME(gc_call_r1) ":\n"
#ifdef __APPLE__
    "adrp x16, _gc_recent@PAGE\n"
    "ubfx w0, w17, #2, #12\n"
    "add x16, x16, _gc_recent@PAGEOFF\n"
#else
    "adrp x16, gc_recent\n"
    "ubfx w0, w17, #2, #12\n"
    "add x16, x16, :lo12:gc_recent\n"
#endif
    "add x16, x16, x0, lsl #5\n"
    "ldp x0, x1, [x16]\n"
    "cmp w0, w17\n"
    "b.ne 4f\n"
    "1: tst x0, #0xffffffff00000000\n"   // r1_offset in the upper word
    "add x16, x1, x0, lsr #32\n"
    "b.eq 3f\n"
    "br x16\n"
    // The second entry is in the line just fetched. Check its full tag too.
    "4: ldp x0, x1, [x16, #16]\n"
    "cmp w0, w17\n"
    "b.eq 1b\n"
    // Miss. Preserve the caller's frame chain and w8 across the C lookup.
    "2: stp x29, x30, [sp, #-32]!\n"
    "mov x29, sp\n"
    "str w8, [sp, #16]\n"
    "mov x0, x27\n"
    "mov w1, w17\n"
    "bl " GCBE_NAME(gc_fill_call) "\n"
    "ldr w8, [sp, #16]\n"
    "ldp x29, x30, [sp], #32\n"
    "b 1b\n"
    // Other conventions, native hooks and C functions use the external entry.
    "3: cbz x1, 2b\n"   // zero target matching an empty slot
    "stp x29, x30, [sp, #-16]!\n"
    "mov x29, sp\n"
    "mov x0, x27\n"
    "str w8, [x27, #4]\n"
    "blr x1\n"
    "ldr w8, [x27, #4]\n"
    "ldp x29, x30, [sp], #16\n"
    "ret\n");

asm(".text\n.p2align 2\n.globl " GCBE_NAME(gcbe_io_stub) "\n" GCBE_NAME(gcbe_io_stub) ":\n"
    "sub sp, sp, #768\n"
#define GCBE_PAIRS(op) \
    op " x0, x1, [sp, #0]\n" op " x2, x3, [sp, #16]\n" op " x4, x5, [sp, #32]\n" op " x6, x7, [sp, #48]\n" \
    op " x8, x9, [sp, #64]\n" op " x10, x11, [sp, #80]\n" op " x12, x13, [sp, #96]\n" op " x14, x15, [sp, #112]\n" \
    op " x16, x17, [sp, #128]\n" op " x18, x19, [sp, #144]\n" op " x20, x21, [sp, #160]\n" op " x22, x23, [sp, #176]\n" \
    op " x24, x25, [sp, #192]\n" op " x26, x27, [sp, #208]\n" op " x28, x29, [sp, #224]\n" \
    op " q0, q1, [sp, #256]\n" op " q2, q3, [sp, #288]\n" op " q4, q5, [sp, #320]\n" op " q6, q7, [sp, #352]\n" \
    op " q8, q9, [sp, #384]\n" op " q10, q11, [sp, #416]\n" op " q12, q13, [sp, #448]\n" op " q14, q15, [sp, #480]\n" \
    op " q16, q17, [sp, #512]\n" op " q18, q19, [sp, #544]\n" op " q20, q21, [sp, #576]\n" op " q22, q23, [sp, #608]\n" \
    op " q24, q25, [sp, #640]\n" op " q26, q27, [sp, #672]\n" op " q28, q29, [sp, #704]\n" op " q30, q31, [sp, #736]\n"
    GCBE_PAIRS("stp")
    "mrs x1, nzcv\n"
    "stp x30, x1, [sp, #240]\n"
    "add x1, x30, #8\n"            // the replaced instruction, after the stub's return branch
    "ldr x2, [sp, #768]\n"         // the code's own x30, below which it has x29
    "stp x29, x2, [sp, #-16]!\n"   // a frame record, so that a stack walk finds the function
    "mov x29, sp\n"
    "add x0, sp, #16\n"
    "bl " GCBE_NAME(gcbe_io_access) "\n"
    "add sp, sp, #16\n"
    "ldp x30, x1, [sp, #240]\n"
    "msr nzcv, x1\n"
    GCBE_PAIRS("ldp")
    "add sp, sp, #768\n"
    "ret\n");

extern "C" void gcbe_io_access(gcbe_registers* r, const std::uint32_t* word) {
    Access a;
    if (!decode_access(*word, r->x, a)) {
        // The same instruction reaches memory as well: the pointer varies.
        std::uint64_t* value = a.vector ? r->v[a.rt] : &r->x[a.rt];
        std::uint64_t zero = 0;
        if (!a.vector && a.rt == 31) value = &zero;
        if (a.load) { std::uint64_t v = 0; std::memcpy(&v, a.at, a.size); *value = v; if (a.vector) r->v[a.rt][1] = 0; }
        else std::memcpy(a.at, value, a.size);
        return;
    }
    // Translated code holds the bytes as they lie in guest memory.
    if (a.load) {
        std::uint64_t v = a.size == 8 ? __builtin_bswap64(gcbe_io_read64(a.ea)) : a.size == 4 ? __builtin_bswap32(gc_io_read32(a.ea))
                        : a.size == 2 ? __builtin_bswap16(gc_io_read16(a.ea)) : gc_io_read8(a.ea);
        if (a.vector) { r->v[a.rt][0] = v; r->v[a.rt][1] = 0; }
        else if (a.rt != 31) r->x[a.rt] = v;
        return;
    }
    const std::uint64_t v = a.vector ? r->v[a.rt][0] : a.rt == 31 ? 0 : r->x[a.rt];
    if (a.size == 8) gc_st64(gc_mem, a.ea, __builtin_bswap64(v));
    else if (a.size == 4) gc_st32(gc_mem, a.ea, __builtin_bswap32(static_cast<std::uint32_t>(v)));
    else if (a.size == 2) gc_st16(gc_mem, a.ea, __builtin_bswap16(static_cast<std::uint16_t>(v)));
    else gc_st8(gc_mem, a.ea, static_cast<std::uint32_t>(v) & 0xFF);
}

extern "C" {

gcbe_program* gcbe_load(const char* path, char* error, size_t error_size) {
    return gcbe_load_module(path, nullptr, error, error_size);
}

gcbe_program* gcbe_load_module(const char* path, const gcbe_program* dol, char* error, size_t error_size) {
    std::FILE* f = std::fopen(path, "rb");
    if (!f) {
        fail(error, error_size, std::string("cannot open ") + path);
        return nullptr;
    }
    std::vector<std::uint8_t> file;
    std::uint8_t chunk[1 << 16];
    for (std::size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;) file.insert(file.end(), chunk, chunk + n);
    std::fclose(f);
    return gcbe_load_image(file.data(), file.size(), dol, error, error_size);
}

gcbe_program* gcbe_load_image(const uint8_t* image, size_t size, const gcbe_program* dol, char* error, size_t error_size) {
    gcbe_header h;
    if (size < sizeof h) {
        fail(error, error_size, "translated code: file too small");
        return nullptr;
    }
    std::memcpy(&h, image, sizeof h);
    if (h.magic != GCBE_MAGIC || h.version != GCBE_VERSION || h.translator != GCBE_TRANSLATOR || h.file_size != size ||
        std::uint64_t(h.code_offset) + h.code_size + std::uint64_t(h.module_wrap_count) * sizeof(gcbe_module_wrap) != size ||
        (h.functions_offset & 3) || h.functions_offset < sizeof h ||
        h.functions_offset + std::uint64_t(h.function_count) * (sizeof(gcbe_function) + sizeof(gcbe_abi)) > h.imports_offset ||
        h.imports_offset > h.relocs_offset || (h.relocs_offset & 3) ||
        h.relocs_offset + std::uint64_t(h.reloc_count) * sizeof(gcbe_reloc) > h.code_offset) {
        fail(error, error_size, "translated code: bad header or version");
        return nullptr;
    }
    if (gcbe_image_hash(image, size) != h.content_hash) {
        fail(error, error_size, "translated code: the file is damaged");
        return nullptr;
    }
    std::vector<gcbe_module_wrap> wraps(h.module_wrap_count);
    if (!wraps.empty()) {
        std::memcpy(wraps.data(), image + h.code_offset + h.code_size, wraps.size() * sizeof(gcbe_module_wrap));
        for (const auto& w : wraps)
            if (!w.id || (w.offset & 3) || !w.name[0] || !std::memchr(w.name, 0, sizeof w.name)) {
                fail(error, error_size, "translated code: bad module wrapper");
                return nullptr;
            }
    }
    if (!gcrt::memory_reserve()) {
        fail(error, error_size, "translated code: cannot reserve guest address space");
        return nullptr;
    }
    const bool blob_zero = (h.flags & GCBE_FLAG_ZERO_MEM) != 0;
    if (blob_zero != gcrt::memory_zero_based()) {
        fail(error, error_size, blob_zero
             ? "translated code expects zero-based guest memory, which is not active"
             : "translated code expects base-register guest memory, but zero-based memory is active");
        return nullptr;
    }
    const auto* fns = reinterpret_cast<const gcbe_function*>(image + h.functions_offset);
    const auto* abi = reinterpret_cast<const gcbe_abi*>(fns + h.function_count);
    for (std::uint32_t n = 0; n < h.function_count; ++n) {
        const auto& fn = fns[n];
        if ((n && fn.start <= fns[n - 1].start) || (fn.code_offset & 3) || !fn.code_size ||
            std::uint64_t(fn.code_offset) + fn.code_size > h.code_size ||
            (abi[n].r1_offset & 3) || abi[n].r1_offset >= fn.code_size) {
            fail(error, error_size, "translated code: bad function table");
            return nullptr;
        }
    }
    std::vector<const void*> imports;
    const char* names = reinterpret_cast<const char*>(image + h.imports_offset);
    for (std::uint32_t i = 0; i < h.import_count; ++i) {
        const char* end = reinterpret_cast<const char*>(image + h.relocs_offset);
        if (!std::memchr(names, 0, end - names)) {
            fail(error, error_size, "translated code: bad import table");
            return nullptr;
        }
        std::string name = names;
        names += name.size() + 1;
        const void* a = resolve(name);
        if (!a) {
            fail(error, error_size, "translated code needs " + name + ", which this executable does not export");
            return nullptr;
        }
        imports.push_back(a);
    }
    std::size_t page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    const std::size_t code_pages = (h.code_size + page - 1) / page * page;
    const std::size_t mapped = code_pages + stub_room(h.code_size) * kStub;
#ifdef __APPLE__
    void* mem = mmap(nullptr, mapped, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#else
    void* mem = mmap(nullptr, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
    if (mem == MAP_FAILED) {
        fail(error, error_size, "cannot map memory for translated code");
        return nullptr;
    }
    auto* code = static_cast<std::uint8_t*>(mem);
#ifdef __APPLE__
    pthread_jit_write_protect_np(0);
#endif
    std::memcpy(code, image + h.code_offset, h.code_size);
    const auto* relocs = reinterpret_cast<const gcbe_reloc*>(image + h.relocs_offset);
    for (std::uint32_t r = 0; r < h.reloc_count; ++r) {
        const auto binding = relocs[r].import;
        const bool from_dol = binding & GCBE_RELOC_DOL;
        const void* address = from_dol ? resolve_dol(dol, binding)
                                      : binding < imports.size() ? imports[binding] : nullptr;
        if (!address || std::uint64_t(relocs[r].offset) + 8 > h.code_size) {
#ifdef __APPLE__
            pthread_jit_write_protect_np(1);
#endif
            fail(error, error_size, from_dol ? "translated code: invalid DOL binding" : "translated code: bad relocation");
            munmap(mem, mapped);
            return nullptr;
        }
        auto value = reinterpret_cast<std::uint64_t>(address);
        std::memcpy(code + relocs[r].offset, &value, 8);
    }
#ifdef __APPLE__
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(code, h.code_size);
#else
    if (mprotect(mem, mapped, PROT_READ | PROT_EXEC) != 0) {
        fail(error, error_size, "cannot make translated code executable");
        munmap(mem, mapped);
        return nullptr;
    }
    __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + h.code_size));
#endif
    watch_accesses(code, h.code_size, code + code_pages);
    auto* p = new gcbe_program;
    p->wraps = std::move(wraps);
    p->code = code;
    p->mapped = mapped;
    p->flags = h.flags;
    p->dol_hash = h.dol_hash;
    std::memcpy(p->dol_sha1, h.dol_sha1, 20);
    p->info.reserve(h.function_count);
    p->functions.reserve(h.function_count);
    for (std::uint32_t n = 0; n < h.function_count; ++n) {
        gc_func_entry e;
        e.start = fns[n].start;
        e.end = fns[n].end;
        e.func = reinterpret_cast<gc_func>(code + fns[n].code_offset);
        e.r1_offset = abi[n].r1_offset;
        p->functions.push_back(e);
        p->info.push_back({e.start, fns[n].code_size, abi[n]});
    }
    return p;
}

unsigned gcbe_function_count(const gcbe_program* p) { return static_cast<unsigned>(p->functions.size()); }
const gc_func_entry* gcbe_functions(const gcbe_program* p) { return p->functions.data(); }
const gcbe_export* gcbe_function_info(const gcbe_program* p) { return p->info.data(); }
const gcbe_module_wrap* gcbe_module_wraps(const gcbe_program* p, size_t* count) {
    *count = p->wraps.size();
    return p->wraps.data();
}
uint64_t gcbe_dol_hash(const gcbe_program* p) { return p->dol_hash; }
uint32_t gcbe_flags(const gcbe_program* p) { return p->flags; }
void gcbe_dol_sha1(const gcbe_program* p, uint8_t out[20]) { std::memcpy(out, p->dol_sha1, 20); }

int gcbe_cache_valid(const char* path, const uint8_t dol_sha1[20], uint32_t flags) {
    if (!gcrt::memory_reserve()) return 0;
    const std::uint32_t expected_flags =
        (flags & ~GCBE_FLAG_ZERO_MEM) | (gcrt::memory_zero_based() ? GCBE_FLAG_ZERO_MEM : 0u);
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return 0;
    gcbe_header h;
    bool ok = std::fread(&h, sizeof h, 1, f) == 1;
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    ok = ok && h.magic == GCBE_MAGIC && h.version == GCBE_VERSION && h.translator == GCBE_TRANSLATOR &&
         h.flags == expected_flags && size == static_cast<long>(h.file_size) && std::memcmp(h.dol_sha1, dol_sha1, 20) == 0 &&
         h.imports_offset <= h.relocs_offset && h.relocs_offset <= h.file_size;
    // An image from a build with other natives may need a symbol this executable lacks.
    std::vector<char> names(ok ? h.relocs_offset - h.imports_offset : 0);
    ok = ok && std::fseek(f, static_cast<long>(h.imports_offset), SEEK_SET) == 0 &&
         std::fread(names.data(), 1, names.size(), f) == names.size();
    std::fclose(f);
    std::size_t at = 0;
    for (std::uint32_t i = 0; ok && i < h.import_count; ++i) {
        const void* end = at < names.size() ? std::memchr(names.data() + at, 0, names.size() - at) : nullptr;
        ok = end && resolve(names.data() + at);
        if (ok) at = static_cast<const char*>(end) - names.data() + 1;
    }
    return ok;
}

void gcbe_write_perf_map(const gcbe_program* p) {
    char path[64];
    std::snprintf(path, sizeof path, "/tmp/perf-%d.map", static_cast<int>(getpid()));
    std::FILE* f = std::fopen(path, "w");
    if (!f) return;
    for (std::size_t n = 0; n < p->functions.size(); ++n)
        std::fprintf(f, "%llx %x f_%08X\n", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(p->functions[n].func)),
                     p->info[n].code_size, p->functions[n].start);
    std::fclose(f);
}

} // extern "C"
