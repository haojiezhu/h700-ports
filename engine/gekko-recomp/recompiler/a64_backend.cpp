// Direct AArch64 backend. Each guest function becomes one host function
// `void f(gc_ctx*)` with the same synchronisation contract as the C emitter: guest registers
// live in host registers or frame slots, and at calls and returns exactly the EABI-visible
// state is written back to and reloaded from the gc_ctx (tail branches and indirect jumps
// also synchronise the scratch condition fields and XER[CA]). Direct calls between translated
// functions hand arguments and results over in host registers instead (Summary); arguments
// that are not results are then undefined after the call, as under the EABI.
//
// Per program: a fixed point chooses each function's register convention. Per function:
// decode, record each instruction's register uses and definitions by running the code
// generator in analysis mode, solve liveness, assign host registers by weighted use, then
// generate code. Slow paths (device registers, safepoints, quantized formats) go after the
// function body, followed by its literal pool and jump tables. The host code of body and slow
// paths is then scheduled for the Cortex-A53 (a64_sched.cpp).
#include "a64_backend.hpp"

#include "a64_asm.hpp"
#include "a64_sched.hpp"
#include "gcbe/blob.h"
#include "gcrt/recomp.h"
#include "ppc.hpp"
#include "program.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace gcbe {

const gcbe_export* Options::dol_function(std::uint32_t address) const {
    if (!dol_count) return nullptr;
    const auto* end = dol_functions + dol_count;
    const auto* f = std::lower_bound(dol_functions, end, address,
                                     [](const gcbe_export& f, std::uint32_t a) { return f.start < a; });
    return f != end && f->start == address ? f : nullptr;
}

namespace {

using a64::Cond;
using gcr::Insn;
using gcr::Op;

// Integer class: r0-r31, CR bits 0-31, LR, CTR, XER CA/SO/OV. FP class: f0-f31 (ps0), ps1 0-31.
enum : unsigned { V_R = 0, V_CR = 32, V_LR = 64, V_CTR = 65, V_CA = 66, V_SO = 67, V_OV = 68, NI = 69 };
constexpr unsigned V_F = 0, V_P = 32, NF = 64;

struct VSet {
    std::uint64_t a = 0, b = 0, f = 0;
    void add_i(unsigned v) { if (v < 64) a |= 1ull << v; else b |= 1ull << (v - 64); }
    bool has_i(unsigned v) const { return v < 64 ? (a >> v) & 1 : (b >> (v - 64)) & 1; }
    void add_f(unsigned v) { f |= 1ull << v; }
    bool has_f(unsigned v) const { return (f >> v) & 1; }
    VSet& operator|=(const VSet& o) { a |= o.a; b |= o.b; f |= o.f; return *this; }
    VSet operator|(const VSet& o) const { VSet r = *this; r |= o; return r; }
    VSet operator&(const VSet& o) const { VSet r; r.a = a & o.a; r.b = b & o.b; r.f = f & o.f; return r; }
    VSet operator-(const VSet& o) const { VSet r; r.a = a & ~o.a; r.b = b & ~o.b; r.f = f & ~o.f; return r; }
    bool operator==(const VSet& o) const { return a == o.a && b == o.b && f == o.f; }
    bool operator!=(const VSet& o) const { return !(*this == o); }
    static VSet all() { VSet s; s.a = ~0ull; s.b = 0x1F; s.f = ~0ull; return s; }
};

// EABI volatile state, as in emit.cpp: r0, r3-r12 plus shared r1, r2, r13; f0-f13 (both halves);
// CR fields 0, 1, 5, 6, 7; LR, CTR and XER.
constexpr std::uint32_t kVolatileGpr = 0x00001FF9u, kSharedGpr = 0x00002006u, kVolatileFpr = 0x00003FFFu;
constexpr std::uint32_t kVolatileCr = 0xFFF000FFu;
// At calls: CR0, CR5-CR7 and XER[CA] are scratch under the EABI (no argument travels in
// them); CR1 stays, it flags floating-point arguments to varargs calls. At returns the
// caller can read only the results (r3/r4, f1/f2) and the shared r1, r2 and r13.
constexpr std::uint32_t kAbiCr = 0x000000F0u;
constexpr std::uint32_t kRetGpr = 0x0000201Eu, kRetFpr = 0x00000006u;
enum class Sync { full, call, ret };
// Direct calls between translated functions hand r1, r3-r10 and f1-f8 (both halves) over in host
// registers when the callee reads them, and the callee hands r1, r3, r4, f1 and f2 back in the same
// registers when it may have changed them (Summary); everything else goes through the context.
constexpr std::uint32_t kPassGpr = 0x000007FAu, kPassFpr = 0x000001FEu;
constexpr std::uint32_t kPassRetGpr = 0x0000001Au, kPassRetFpr = 0x00000006u;

VSet sync_mask(bool exact, Sync kind = Sync::full) {
    if (exact) return VSet::all();
    VSet s;
    if (kind == Sync::ret) {
        s.a = kRetGpr;
        s.b = 0x18u;   // SO, OV
        s.f = kRetFpr | (std::uint64_t(kRetFpr) << 32);
        return s;
    }
    s.a = (kVolatileGpr | kSharedGpr) | (std::uint64_t(kind == Sync::call ? kAbiCr : kVolatileCr) << 32);
    s.b = kind == Sync::call ? 0x1Bu : 0x1Fu;   // LR, CTR, CA, SO, OV
    s.f = kVolatileFpr | (std::uint64_t(kVolatileFpr) << 32);
    return s;
}

// What a function called through a pointer reads: arguments, r1, r2, r13, CR1 and XER[SO, OV].
VSet pointer_set() {
    VSet s;
    s.a = 0x000027FEu & ~1u;
    s.a |= std::uint64_t(kAbiCr) << 32;
    s.b = 0x18u;
    s.f = kPassFpr | (std::uint64_t(kPassFpr) << 32);
    return s;
}

VSet pass_set(bool ret) {
    VSet s;
    s.a = ret ? kPassRetGpr : kPassGpr;
    std::uint32_t f = ret ? kPassRetFpr : kPassFpr;
    s.f = f | (std::uint64_t(f) << 32);
    return s;
}

VSet r1_set() {
    VSet s;
    s.add_i(V_R + 1);
    return s;
}

// Host register of a passed value: r3-r10 in w0-w7, r1 in w8; f1-f8 in d0-d7, their ps1 in d16-d23.
int arg_reg_i(unsigned v) {
    if (v == V_R + 1) return 8;
    return v >= V_R + 3 && v <= V_R + 10 ? static_cast<int>(v - V_R - 3) : -1;
}
int arg_reg_f(unsigned v) {
    if (v >= V_F + 1 && v <= V_F + 8) return static_cast<int>(v - V_F - 1);
    return v >= V_P + 1 && v <= V_P + 8 ? static_cast<int>(16 + v - V_P - 1) : -1;
}

unsigned ctx_off_i(unsigned v) {
    if (v < V_CR) return offsetof(gc_ctx, r) + 4 * v;
    if (v < V_LR) return offsetof(gc_ctx, cr) + (v - V_CR);
    switch (v) {
    case V_LR: return offsetof(gc_ctx, lr);
    case V_CTR: return offsetof(gc_ctx, ctr);
    case V_CA: return offsetof(gc_ctx, ca);
    case V_SO: return offsetof(gc_ctx, so);
    default: return offsetof(gc_ctx, ov);
    }
}
bool ctx_word_i(unsigned v) { return v < V_CR || v == V_LR || v == V_CTR; }
unsigned ctx_off_f(unsigned v) { return v < V_P ? offsetof(gc_ctx, f) + 8 * v : offsetof(gc_ctx, ps1) + 8 * (v - V_P); }

constexpr unsigned kXC = 27, kXM = 28;      // gc_ctx*, guest memory base or &gc_hot (callee-saved)
// Translated functions call each other at their internal entry with x27/x28 already set and
// never change them; the external entry (host callers, the function table) sets them first and
// moves the passed registers between the context and their host registers around the body.
constexpr unsigned kT0 = 16, kT1 = 17;      // temporaries
constexpr unsigned kScrI[4] = {12, 13, 14, 15};
constexpr unsigned kScrF[4] = {28, 29, 30, 31};
const std::vector<unsigned> kCallerI = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
const std::vector<unsigned> kCalleeI = {19, 20, 21, 22, 23, 24, 25, 26};
const std::vector<unsigned> kCallerF = {0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
const std::vector<unsigned> kCalleeF = {8, 9, 10, 11, 12, 13, 14, 15};
bool caller_i(int r) { return r >= 0 && r <= 11; }
bool caller_f(int r) { return (r >= 0 && r <= 7) || (r >= 16 && r <= 27); }

enum Import : unsigned {
    I_MEM, I_ATTN, I_STEPS, I_DEADLINE, I_MSR, I_SR, I_SAFEPOINT, I_SPIN, I_CALL, I_JUMP, I_MTMSR, I_MFSPR, I_MTSPR,
    I_MFTB, I_SC, I_RFI, I_TRAP, I_ILLEGAL, I_SETJMP, I_RESUME_SLOT, I_MTFSF, I_FCTIW, I_IO_R8, I_IO_R16, I_IO_R32,
    I_IO_R64, I_IO_W8, I_IO_W16, I_IO_W32, I_IO_W64, I_PSQ_L, I_PSQ_ST, I_CALL_SITE, I_CALL_R1, I_HOT, I_COUNT
};
const char* const kImportNames[I_COUNT] = {
    "gc_mem", "gc_attn", "gc_steps", "gc_step_deadline", "gc_msr", "gc_sr", "gc_safepoint", "gc_spin", "gc_call",
    "gc_jump", "gc_mtmsr", "gc_mfspr", "gc_mtspr", "gc_mftb", "gc_sc", "gc_rfi", "gc_trap", "gc_illegal",
    "gcrt_setjmp", "gc_resume_slot", "gc_mtfsf", "gc_fctiw", "gc_io_read8", "gc_io_read16", "gc_io_read32",
    "gcbe_io_read64", "gc_io_write8", "gc_io_write16", "gc_io_write32", "gc_io_write64", "gcbe_psq_l", "gcbe_psq_st",
    "gc_call_site", "gc_call_r1", "gc_hot",
};

// Register convention of a function's internal entry: values passed in host registers (`in`) and
// values returned in host registers (`out`). Fixed: runtime replacements and exact functions, which
// keep both empty. writes_sda: bit 0 r2, bit 1 r13 written by the function or its callees.
struct Summary {
    VSet in, out;
    // Values whose context copy the function, or anything it calls, may read before writing.
    VSet reads = VSet::all();
    std::uint8_t writes_sda = 3;
    bool fixed = false;
};

// A direct call or tail branch: the callee, the passable values modified before it, and the
// results demanded after it.
struct Site {
    std::size_t callee;
    VSet modified, demanded;
    bool operator==(const Site& o) const { return callee == o.callee && modified == o.modified && demanded == o.demanded; }
    bool operator!=(const Site& o) const { return !(*this == o); }
};

// A pool slot holds either a runtime import by name or a tagged DOL binding.
using Literal = std::pair<std::string, std::uint32_t>;

struct FunctionCode {
    std::vector<std::uint32_t> code;
    std::vector<std::uint32_t> entries;   // C entry stubs, including the original of a wrapped function
    std::vector<std::pair<std::uint32_t, Literal>> relocs;   // byte offset, pool slot
    std::vector<std::pair<std::uint32_t, std::uint32_t>> calls;  // word index of b/bl, guest target
    std::vector<std::pair<std::uint32_t, std::uint32_t>> external_calls;   // the same, to the external entry
    std::uint32_t entry = 0;   // word index of the internal entry
    std::size_t spilled = 0, instructions = 0, invalid = 0, spin_loops = 0, body = 0;
};

enum PathFlags : unsigned { P_FLUSH = 1, P_FLUSH_ALL = 2, P_RELOAD = 4, P_RELOAD_ALL = 8, P_LR_IMM = 16, P_ABI = 32, P_RET = 64,
                            P_POINTER = 128,   // through a pointer: the callee reads only arguments (Options::eabi)
                            P_R1 = 256,        // this edge passes and returns r1 in w8
                            P_NO_LR = 512,     // DOL callee does not read its return address
                            P_TAIL_LR = 1024 }; // DOL tail target observes this function's incoming LR
constexpr int kFall = -2, kExit = -1;

struct Path {
    int target = kFall;   // instruction index, kFall (next instruction) or kExit
    unsigned flags = 0;
    VSet uses, defs;
    int callee = -1;      // direct call or tail branch to this function (its internal entry)
};

struct Info {
    VSet uses, defs;
    VSet flush;   // values stored to the context by this instruction's call, return or exit
    VSet flush_live;   // passed values also stored at a direct call when live after it
    VSet seen_after;   // at a direct call: values whose context copy may be read after it returns
    VSet from_context;   // passed values that only the context holds: loaded from it into their registers
    VSet context_after;   // values that a later from_context reads
    bool store_lr = true;   // at a direct call: whether the return address goes to the context
    VSet so_copies;   // CR bits set from XER[SO]: SO is used only while one of them is live
    bool from_flags = false;   // compare or record: only live CR bits get written
    bool saves = false;        // runtime call on the main or slow path
    bool falls = true;
    std::vector<Path> paths;
    VSet live_in, after;
    unsigned weight = 1;
};

class Compiler {
public:
    Compiler(const gcr::Program& p, const gcr::Function& f, const Options& o, const std::vector<Summary>& sums)
        : p_(p), f_(f), opt_(o), sums_(sums), in_(sums[p.by_start.at(f.start)].in), out_regs_(sums[p.by_start.at(f.start)].out),
          eabi_(o.eabi && !f.exact) {}
    FunctionCode run(std::uint32_t start, std::map<std::string, std::uint32_t>& pool);
    // Given everyone's current conventions: the passable values live at the entry (in), the
    // results modified on every path to every exit (out), and for each direct call or tail
    // branch the callee and the passable values modified there.
    Summary summarize(std::vector<Site>& sites);

private:
    void decode();
    void trim();
    void schedule();
    void analyze();
    void liveness();
    void compute_fp_rep();
    void allocate();
    void layout_frame();
    void generate();
    bool finish();   // false: a TBNZ is out of range
    void schedule_code();
    void place_literals(std::uint32_t start, std::map<std::string, std::uint32_t>& pool);

    int new_label() { label_pos_.push_back(-1); return static_cast<int>(label_pos_.size() - 1); }
    void bind(int l) { label_pos_[l] = static_cast<int>(a_.pos()); }
    enum FixKind { F_IMM26, F_IMM19, F_IMM14, F_ADR, F_WORD };
    struct Fix { std::size_t at; int label; FixKind kind; std::size_t base; };
    void fix(int label, FixKind k, std::size_t base = 0) { fixes_.push_back({a_.pos(), label, k, base}); }
    void jmp(int l) { fix(l, F_IMM26); a_.b(0); }
    void jcc(Cond c, int l) { fix(l, F_IMM19); a_.bcond(c, 0); }
    void jz(unsigned r, int l, bool nz) { fix(l, F_IMM19); a_.cbz(r, 0, nz); }
    int guest_label(std::uint32_t pc) { return labels_.at(pc); }

    void load_import(unsigned xd, const std::string& name, std::uint32_t binding = 0);
    void load_dol(const gcbe_export& f) {
        load_import(kT0, "", GCBE_RELOC_DOL | (f.abi.r1_offset ? GCBE_RELOC_R1 : 0) | (f.start >> 2));
    }
    void load_import(unsigned xd, Import i) { load_import(xd, kImportNames[i]); }
    void call_import(const std::string& name) { load_import(kT0, name); a_.blr(kT0); }
    void call_import(Import i) { call_import(kImportNames[i]); }

    unsigned ri(unsigned v, int into = -1);
    unsigned wi(unsigned v, int into = -1);
    void ci(unsigned v, unsigned r);
    unsigned rf(unsigned v, int into = -1);
    unsigned rf_d(unsigned v, int into = -1);
    unsigned wf(unsigned v, int into = -1);
    void cf(unsigned v, unsigned r);
    bool is_s(unsigned f) const { return !analyzing_ && rep_in_[k_][f] == REP_S; }
    void widen_home(unsigned f);
    void widen_for(std::size_t target);
    void widen_after_call();
    void set_i(unsigned v, unsigned src) {
        if (!analyzing_ && v < 32 && pend_[v]) {
            if (cold_mode_) to_raw(src, pend_[v]);   // the hot path continues with the loaded bytes
            else pend_[v] = 0;
        }
        unsigned d = wi(v, static_cast<int>(src));
        if (d != src) a_.mov(d, src);
        ci(v, d);
    }
    // Deferred byte swaps: a GPR loaded from guest memory keeps the bytes as loaded until its
    // first use, so the swap does not stall on the load. 1: rev, 2: rev16, 3: rev16 + sxth.
    // Labels, calls, flushes and every instruction other than pure ones and loads/stores
    // materialise them first; cold paths see the state of their hot instruction and swap
    // into a scratch register.
    std::uint8_t pend_[32] = {};
    bool cold_mode_ = false;
    void swap_value(unsigned rd, unsigned rn, unsigned kind) {
        if (kind == 1) a_.rev(rd, rn);
        else { a_.rev16(rd, rn); if (kind == 3) a_.sxth(rd, rd); }
    }
    void to_raw(unsigned r, unsigned kind) {
        if (kind == 1) { a_.rev(r, r); return; }
        a_.ubfx(r, r, 0, 16);
        a_.rev16(r, r);
    }
    void resolve(unsigned n) {
        if (!pend_[n]) return;
        unsigned r = static_cast<unsigned>(ireg_[V_R + n]);
        swap_value(r, r, pend_[n]);
        pend_[n] = 0;
    }
    // Before instruction k_: values dead from here on are dropped without a swap.
    void resolve_all() {
        for (unsigned n = 0; n < 32; ++n) {
            if (!pend_[n]) continue;
            if (info_[k_].live_in.has_i(V_R + n)) resolve(n);
            else pend_[n] = 0;
        }
    }
    bool keeps_pending(Op op, Insn i) const;
    void set_f(unsigned v, unsigned src) { unsigned d = wf(v, static_cast<int>(src)); a_.fmov(d, src); cf(v, d); }
    void note_use_i(unsigned v) { if (analyzing_ && !cur().defs.has_i(v)) cur().uses.add_i(v); }
    void note_def_i(unsigned v) { if (analyzing_) cur().defs.add_i(v); }
    void note_use_f(unsigned v) { if (analyzing_ && !cur().defs.has_f(v)) cur().uses.add_f(v); }
    Info& cur() { return info_[k_]; }
    [[noreturn]] void fail(const char* what) const {
        char b[160];
        std::size_t k = std::min(k_, n_ ? n_ - 1 : 0);
        std::snprintf(b, sizeof b, "%s at %08X (%s)", what, f_.start + 4 * static_cast<unsigned>(k),
                      n_ ? gcr::op_name(ops_[k]) : "-");
        throw std::runtime_error(b);
    }
    // Scratch registers for spilled values, handed out once per instruction phase.
    unsigned scratch_i() {
        if (iscr_ >= 4) fail("out of integer scratch registers");
        return kScrI[iscr_++];
    }
    unsigned scratch_f() {
        if (fscr_ >= 4) fail("out of floating-point scratch registers");
        return kScrF[fscr_++];
    }

    void home_to_reg_i(unsigned v, unsigned r);
    void reg_to_home_i(unsigned v, unsigned r);

    const VSet& flush_here() const { return info_[k_].flush; }
    void flush(const VSet& s, bool lr_imm = false, std::uint32_t lr_value = 0);
    void reload(const VSet& s);
    VSet keep_set();              // caller-saved homes that must survive a runtime call here
    VSet caller_saved(const Info& in) const;
    void transfer_saved(const VSet& keep, bool load);
    void save(const VSet& keep);
    void restore(const VSet& keep);
    void external_entry();
    void prologue();
    void epilogue();
    void path(int target, unsigned flags, VSet uses = {}, VSet defs = {}, int callee = -1);
    std::vector<VSet> observed(bool callers, bool callee_reads) const;
    VSet sync(const Path& p) const { return (p.flags & P_RET) ? ret_ : (p.flags & P_ABI) ? abi_ : mask_; }
    // What a call may overwrite: r2 and r13 stay live across calls whose callee cannot write them.
    VSet clobbers(const Path& p) const {
        VSet s = sync(p);
        if (f_.exact || !(p.flags & P_ABI)) return s;
        const std::uint8_t w = p.callee >= 0 ? sums_[static_cast<std::size_t>(p.callee)].writes_sda : (eabi_ ? 0u : 3u);
        if (!(w & 1)) s.a &= ~(1ull << (V_R + 2));
        if (!(w & 2)) s.a &= ~(1ull << (V_R + 13));
        return s;
    }
    // The part of it that this path stores: what the callee or the caller may read.
    VSet stored(const Path& p) const { return eabi_ && (p.flags & P_POINTER) ? sync(p) & pointer_set() : sync(p); }
    // Values worth reloading after the call at k_: under the EABI a scratch register holds nothing
    // then, unless an instruction reads it all the same.
    VSet reloaded() const {
        if (!eabi_) return VSet::all();
        VSet scratch;
        scratch.a = 0x00001FE1u;
        scratch.f = 0x00003FF9u | (std::uint64_t(0x00003FF9u) << 32);
        return demand_[k_ + 1] | (VSet::all() - scratch);
    }
    // Index of the translated function starting at target (-1: none).
    int callee_at(std::uint32_t target) const {
        auto it = p_.by_start.find(target);
        return it == p_.by_start.end() ? -1 : static_cast<int>(it->second);
    }
    // Moves passed values between their homes and their host registers (to_regs: homes to
    // registers, before calls and returns; otherwise after entries and calls).
    void arg_moves(const VSet& s, bool to_regs);
    // Before a direct call or tail branch: the callee's passed values into their registers.
    void pass(const VSet& in) {
        arg_moves(in - info_[k_].from_context, true);
        load_context(info_[k_].from_context, arg_reg_i, arg_reg_f);
    }
    // Loads values from the context into the registers that reg_i and reg_f give them.
    template <class I, class F> void load_context(const VSet& s, I reg_i, F reg_f);
    // Context accesses in ascending order; neighbours become one load or store pair.
    struct ContextRun { int reg = -1; unsigned off = 0; unsigned size = 0; bool load = false, fp = false; } run_;
    void context_access(bool load, bool fp, unsigned reg, unsigned off);
    void context_end();
    // After a call whose callee returns `got` in registers, this function returns `out_regs_`:
    // moves the difference through the context, then returns.
    void return_after_call(const VSet& got);

    void add_imm32(unsigned rd, unsigned rn, std::int32_t v);
    unsigned ea_d(unsigned ra, std::int32_t d, bool copy);
    unsigned ea_x(unsigned ra, unsigned rb, bool copy);
    // Stack and small-data bases never address hardware; neither do known RAM addresses.
    bool needs_io_check(unsigned ra, bool indexed, std::int32_t d = 0, unsigned rb = 0) const {
        if (site_) return false;   // another module's data
        if (indexed) return !opt_.io_faults || ((io_regs_ >> ra | io_regs_ >> rb) & 1);
        if (ra == 1 || ra == 2 || ra == 13) return false;
        std::uint32_t base;
        if (!constant(ra, base)) return !opt_.io_faults || ((io_regs_ >> ra) & 1);
        return gc_is_io(base + static_cast<std::uint32_t>(d));
    }
    // Registers this function points at hardware registers (lis 0xCC00 and what it computes from
    // it), or stores through twice in a row at one offset (the gather pipe, passed as a pointer).
    // They keep the check: a fault is for the rare pointer that comes from elsewhere.
    std::uint32_t io_regs_ = 0;
    // Whether a store is followed by another to the same address with no read of it in between.
    bool refills(std::size_t k) const;
    void find_io_regs();
    // A guest access: [xm_, Wea, UXTW], or an offset from the host address of a guest base.
    // unknown: unchecked, and the pointer could be a hardware register's.
    struct Ref { unsigned reg; bool host; std::int32_t off; bool unknown; };
    Ref ref_d(unsigned ra, std::int32_t d, unsigned size, bool update, bool check);
    Ref ref_x(unsigned ra, unsigned rb, bool update, bool check) { return {ea_x(ra, rb, update), opt_.zero_mem, 0, !check}; }
    void access(const Ref& r, unsigned code, bool load, bool fp, unsigned rt);
    std::vector<std::pair<std::size_t, std::uint8_t>> refs_;   // positions and a64::RefKind of such accesses
    // Known register values (lis/addi/ori chains), reset at labels and calls. The same
    // tracking runs during analysis, so recorded uses match the generated code.
    struct Known { bool known = false; std::uint32_t value = 0; };
    Known known_[32];
    bool known_reg(unsigned r, std::uint32_t& v) const {
        if (!known_[r].known) return false;
        v = known_[r].value;
        return true;
    }
    bool constant(unsigned ra, std::uint32_t& v) const {
        if (ra == 0) { v = 0; return true; }
        return known_reg(ra, v);
    }
    void forget_all() { for (auto& k : known_) k.known = false; }
    void track(std::size_t k);
    bool pure(Op op, Insn i) const;
    // Left out when all its results are dead: pure instructions, and the loads that restore registers.
    bool droppable(Op op, Insn i) const { return pure(op, i) || ((op == Op::lmw || op == Op::psq_l) && i.ra() == 1); }
    bool dropped(std::size_t k) const {
        return (info_[k].defs & info_[k].after) == VSet{} && droppable(ops_[k], insns_[k]);
    }
    // TBZ/TBNZ reach 32 KiB. Regenerate with longer branches on overflow.
    bool short_branches_ = true;
    bool keeps_lr() const;
    void io_check(unsigned ea, int cold, unsigned tmp = kT1) {
        // Valid addresses have bit 27 set only in the EFB and register window (gc_is_io).
        if (short_branches_) {
            fix(cold, F_IMM14);
            a_.tbz(ea, 27, 0, true);
            return;
        }
        a_.lsr_imm(tmp, ea, 27);
        a_.cmp_imm(tmp, 25);
        jcc(a64::EQ, cold);
    }
    void cold(std::function<void()> fn);
    void logic_imm32(unsigned opc, unsigned rd, unsigned rn, std::uint32_t imm);

    struct Flags { std::size_t branch = 0; unsigned bit = 32; Cond cond = a64::EQ; };
    unsigned branch_bit(std::size_t k) const;
    void set_field_from_flags(unsigned field, Cond lt, Cond gt, Cond eq, bool fp);
    void record(unsigned reg);
    bool test_mask(unsigned src, unsigned dst, std::uint32_t mask, unsigned rotate);
    // XER[SO] |= XER[OV]; reads come before the write so analysis sees SO as used.
    void sticky_overflow() {
        unsigned so = ri(V_SO), ov = ri(V_OV);
        unsigned sd = wi(V_SO);
        a_.orr(sd, so, ov);
        ci(V_SO, sd);
    }
    void record_fp();
    bool only_eq(unsigned field) const;

    void emit_insn(std::uint32_t pc, Insn i, Op op);
    void emit_load(Insn i, Op op);
    void emit_store(Insn i, Op op);
    void emit_lmw(std::uint32_t pc, Insn i, bool load);
    void emit_string(Insn i, bool load);
    void emit_fload(Insn i, Op op);
    bool stacked_double(std::int32_t d, unsigned& hi, unsigned& lo) const;
    void emit_fstore(Insn i, Op op);
    void emit_psq(Insn i, Op op);
    void gather_append(unsigned size, const std::function<void(unsigned at)>& store, int other, int cont);
    void gather_inline(unsigned size, const std::function<void(unsigned at)>& store);
    // A D-form access whose address is known to be the write-gather pipe.
    bool fifo_address(unsigned ra, std::int32_t d) const {
        std::uint32_t base;
        return !site_ && ra != 0 && constant(ra, base) && base + static_cast<std::uint32_t>(d) == 0xCC008000u;
    }
    void emit_arith(Insn i, Op op);
    void emit_rotate(Insn i, Op op);
    void emit_fp(std::uint32_t pc, Insn i, Op op);
    void emit_ps(Insn i, Op op);
    void emit_cr(Insn i, Op op);
    void emit_spr(std::uint32_t pc, Insn i, Op op);
    void emit_branch(std::uint32_t pc, Insn i, Op op);
    void emit_trap(std::uint32_t pc, Insn i, Op op);
    void emit_runtime_call(Import fn, std::uint32_t pc, std::uint32_t word);
    bool site(std::uint32_t pc) const { return std::binary_search(opt_.sites.begin(), opt_.sites.end(), pc); }
    void emit_site(std::uint32_t pc, Insn i);
    bool site_ = false;   // in emit_site: the displacement is in kT1
    void finish_carry(unsigned v, unsigned r, bool rc);

    void branch_if(bool when_taken, unsigned bo, unsigned bi, bool decrement, int label);
    void decrement_ctr();
    void backedge(std::uint32_t pc, std::uint32_t target);
    bool is_spin_loop(std::uint32_t target, std::uint32_t branch) const;
    void guest_call(std::uint32_t pc, std::uint32_t target);
    const gcbe_export* dol_target(std::uint32_t pc, std::uint32_t target) const;
    void reload_external(bool r1);
    void guest_tail(std::uint32_t target, std::uint32_t from = 0);
    void guest_return();
    void indirect_call(std::uint32_t pc, unsigned target_value);
    void emit_switch(std::uint32_t pc);

    const gcr::Program& p_;
    const gcr::Function& f_;
    const Options& opt_;
    const std::vector<Summary>& sums_;
    const VSet in_, out_regs_;   // this function's own convention
    const bool eabi_;
    VSet crossing_;              // values live across a call without a reload: never in caller-saved registers
    // For a bcctr: the register mtctr copied its target from just before (-1: CTR itself), and
    // whether it is a virtual function's tail call rather than a switch.
    std::vector<std::int8_t> jump_;
    std::vector<char> tail_;
    bool virtual_tail(std::size_t k) const;
    void forward_jumps();
    VSet ret_must_;              // results modified on every path to every return and tail branch
    bool exits_ = false;         // whether any return or tail branch constrains ret_must_
    std::vector<Site> sites_;
    std::vector<VSet> demand_;   // live values not counting flushes (analyze)
    VSet reads_;                 // Summary::reads of this function alone (summarize)
    bool want_reads_ = false;
    a64::Asm a_;
    FunctionCode out_;
    bool analyzing_ = false;
    // Leaf functions (no guest calls, everything in caller-saved registers) have no frame;
    // slow paths push one around their runtime calls.
    bool leaf_ = false;
    unsigned xc_ = kXC, xm_ = kXM;

    std::vector<Insn> insns_;
    std::vector<Op> ops_;
    std::vector<std::uint32_t> pcs_;   // guest address of the instruction at each position
    std::size_t n_ = 0, k_ = 0;
    std::map<std::uint32_t, int> labels_;
    std::set<std::uint32_t> label_pcs_;
    std::vector<Info> info_;
    VSet mask_, abi_, ret_, written_, used_, end_uses_;
    bool ended_ = false, has_calls_ = false;
    // Representation of f0-f31 (ps0) at each instruction: undef, binary32 in sN, or binary64 in dN.
    enum Rep : std::uint8_t { REP_U = 0, REP_S = 1, REP_D = 2 };
    std::vector<std::array<std::uint8_t, 32>> rep_in_, rep_out_;
    std::uint32_t widened_ = 0;   // FPRs already widened in place before a branch at k_
    std::size_t packed_store_ = 0;   // a following psq_st can use both lanes of the ps0 register

    int ireg_[NI], islot_[NI], freg_[NF], fslot_[NF];
    unsigned save_offset_ = 0;
    std::vector<unsigned> callee_i_, callee_f_;
    unsigned frame_ = 0;
    unsigned iscr_ = 0, fscr_ = 0;

    std::vector<int> label_pos_;
    std::vector<Fix> fixes_;
    std::vector<std::function<void()>> cold_;
    std::map<Literal, std::vector<std::uint32_t>> loads_;   // scheduled LDR literal sites, in words
    struct Table { int label; int fallback; std::vector<int> entries; };
    std::vector<Table> tables_;
    Flags flags_;
};

// Load scheduling for the in-order A53 (3-cycle load-to-use): within a basic block, each
// load moves above earlier instructions it does not depend on, so its value (and its
// deferred byte swap) is ready when used. Positions, labels and branches stay; only which
// instruction sits at a position changes. Anything not decoded below is a barrier.
namespace {
struct Effects {
    std::uint32_t gr = 0, gw = 0, fr = 0, fw = 0;   // GPRs and FPRs (both halves) read/written
    int mem = 0;                                    // 1 load, 2 store
    bool barrier = false, dform = false;
    unsigned base = 0, size = 0;
    std::int32_t disp = 0;
};
Effects effects(Op op, Insn i) {
    Effects e;
    auto g = [](unsigned r) { return 1u << r; };
    auto ga = [&] { return i.ra() ? g(i.ra()) : 0u; };
    auto mem = [&](int kind, unsigned size, bool indexed) {
        e.mem = kind;
        e.gr |= ga() | (indexed ? g(i.rb()) : 0u);
        e.dform = !indexed;
        e.base = i.ra();
        e.disp = i.simm();
        e.size = size;
    };
    switch (op) {
    case Op::addi: case Op::addis: e.gr = ga(); e.gw = g(i.rd()); break;
    case Op::addic: case Op::addic_rc: case Op::subfic: case Op::mulli: e.gr = g(i.ra()); e.gw = g(i.rd()); break;
    case Op::ori: case Op::oris: case Op::xori: case Op::xoris: case Op::andi_rc: case Op::andis_rc: case Op::rlwinm:
    case Op::srawi: case Op::extsb: case Op::extsh: case Op::cntlzw:
        e.gr = g(i.rs()); e.gw = g(i.ra()); break;
    case Op::rlwimi: e.gr = g(i.rs()) | g(i.ra()); e.gw = g(i.ra()); break;
    case Op::rlwnm: case Op::and_: case Op::andc: case Op::or_: case Op::orc: case Op::xor_: case Op::nand: case Op::nor:
    case Op::eqv: case Op::slw: case Op::srw: case Op::sraw:
        e.gr = g(i.rs()) | g(i.rb()); e.gw = g(i.ra()); break;
    case Op::cmpi: case Op::cmpli: e.gr = g(i.ra()); break;
    case Op::cmp: case Op::cmpl: e.gr = g(i.ra()) | g(i.rb()); break;
    case Op::add: case Op::addc: case Op::adde: case Op::subf: case Op::subfc: case Op::subfe: case Op::mullw:
    case Op::mulhw: case Op::mulhwu: case Op::divw: case Op::divwu:
        e.gr = g(i.ra()) | g(i.rb()); e.gw = g(i.rd()); break;
    case Op::addze: case Op::addme: case Op::subfze: case Op::subfme: case Op::neg: e.gr = g(i.ra()); e.gw = g(i.rd()); break;
    case Op::mfcr: e.gw = g(i.rd()); break;
    case Op::mtcrf: e.gr = g(i.rs()); break;
    case Op::mcrf: case Op::crand: case Op::crandc: case Op::cror: case Op::crorc: case Op::crxor: case Op::crnand:
    case Op::crnor: case Op::creqv:
        break;
    case Op::mfspr: if (i.spr() == 8 || i.spr() == 9) e.gw = g(i.rd()); else e.barrier = true; break;
    case Op::mtspr: if (i.spr() == 8 || i.spr() == 9) e.gr = g(i.rs()); else e.barrier = true; break;
    case Op::lwz: mem(1, 4, false); e.gw = g(i.rd()); break;
    case Op::lhz: case Op::lha: mem(1, 2, false); e.gw = g(i.rd()); break;
    case Op::lbz: mem(1, 1, false); e.gw = g(i.rd()); break;
    case Op::lwzx: case Op::lhzx: case Op::lhax: case Op::lbzx: mem(1, 4, true); e.gw = g(i.rd()); break;
    case Op::lfs: mem(1, 4, false); e.fw = g(i.rd()); break;
    case Op::lfd: mem(1, 8, false); e.fw = g(i.rd()); break;
    case Op::lfsx: case Op::lfdx: mem(1, 8, true); e.fw = g(i.rd()); break;
    case Op::stw: mem(2, 4, false); e.gr |= g(i.rs()); break;
    case Op::sth: mem(2, 2, false); e.gr |= g(i.rs()); break;
    case Op::stb: mem(2, 1, false); e.gr |= g(i.rs()); break;
    case Op::stwx: case Op::sthx: case Op::stbx: mem(2, 4, true); e.gr |= g(i.rs()); break;
    case Op::stfs: mem(2, 4, false); e.fr = g(i.rs()); break;
    case Op::stfd: mem(2, 8, false); e.fr = g(i.rs()); break;
    case Op::stfsx: case Op::stfdx: case Op::stfiwx: mem(2, 8, true); e.fr = g(i.rs()); break;
    case Op::fcmpu: case Op::fcmpo: case Op::ps_cmpu0: case Op::ps_cmpo0: case Op::ps_cmpu1: case Op::ps_cmpo1:
        e.fr = g(i.ra()) | g(i.rb()); break;
    case Op::fdivs: case Op::fsubs: case Op::fadds: case Op::fres: case Op::fmuls: case Op::fmsubs: case Op::fmadds:
    case Op::fnmsubs: case Op::fnmadds: case Op::fdiv: case Op::fsub: case Op::fadd: case Op::fsel: case Op::fmul:
    case Op::frsqrte: case Op::fmsub: case Op::fmadd: case Op::fnmsub: case Op::fnmadd: case Op::frsp: case Op::fctiwz:
    case Op::fneg: case Op::fmr: case Op::fnabs: case Op::fabs:
    case Op::ps_sum0: case Op::ps_sum1: case Op::ps_muls0: case Op::ps_muls1: case Op::ps_madds0: case Op::ps_madds1:
    case Op::ps_div: case Op::ps_sub: case Op::ps_add: case Op::ps_sel: case Op::ps_res: case Op::ps_mul:
    case Op::ps_rsqrte: case Op::ps_msub: case Op::ps_madd: case Op::ps_nmsub: case Op::ps_nmadd: case Op::ps_neg:
    case Op::ps_mr: case Op::ps_nabs: case Op::ps_abs: case Op::ps_merge00: case Op::ps_merge01: case Op::ps_merge10:
    case Op::ps_merge11:
        e.fr = g(i.ra()) | g(i.rb()) | g(i.rc()); e.fw = g(i.rd()); break;
    default: e.barrier = true; break;
    }
    return e;
}
// Bases that never address hardware registers (needs_io_check).
bool plain_base(const Effects& e) { return e.dform && (e.base == 1 || e.base == 2 || e.base == 13); }
// Whether load x (below) may move above y.
bool may_pass(const Effects& x, const Effects& y) {
    if (y.barrier) return false;
    if ((y.gw & x.gr) || (y.fw & x.fr) || (x.gw & (y.gr | y.gw)) || (x.fw & (y.fr | y.fw))) return false;
    if (y.mem == 2) {
        if (!(x.dform && y.dform && x.base == 1 && y.base == 1)) return false;
        return x.disp + static_cast<std::int32_t>(x.size) <= y.disp || y.disp + static_cast<std::int32_t>(y.size) <= x.disp;
    }
    if (y.mem == 1) return plain_base(x) || plain_base(y);
    return true;
}
} // namespace

void Compiler::decode() {
    n_ = (f_.end - f_.start) / 4;
    insns_.resize(n_);
    ops_.resize(n_);
    pcs_.resize(n_);
    for (std::size_t k = 0; k < n_; ++k) {
        pcs_[k] = f_.start + 4 * static_cast<std::uint32_t>(k);
        insns_[k].w = p_.image->read32(pcs_[k]);
        ops_[k] = gcr::decode(insns_[k]);
        // Not decoded further: no pass may rely on its immediate (emit_site).
        if (ops_[k] != Op::b && site(pcs_[k])) ops_[k] = Op::invalid;
    }
    // Labels: branch targets inside the function and indirect-jump candidates (emit.cpp body()).
    for (std::size_t k = 0; k < n_; ++k) {
        std::uint32_t pc = f_.start + 4 * static_cast<std::uint32_t>(k);
        Insn i = insns_[k];
        Op op = ops_[k];
        auto inside = [&](std::uint32_t t) { return t >= f_.start && t < f_.end; };
        if (op == Op::b && !i.lk()) {
            std::uint32_t t = i.aa() ? static_cast<std::uint32_t>(i.li()) : pc + i.li();
            if (inside(t)) label_pcs_.insert(t);
        } else if (op == Op::bc && !i.lk()) {
            std::uint32_t t = i.aa() ? static_cast<std::uint32_t>(i.bd()) : pc + i.bd();
            if (inside(t)) label_pcs_.insert(t);
        }
    }
    jump_.assign(n_, -1);
    tail_.assign(n_, 0);
    for (std::size_t k = 0; k < n_; ++k) {
        if (ops_[k] != Op::bcctr || insns_[k].lk()) continue;
        tail_[k] = eabi_ && virtual_tail(k);
        if (tail_[k]) continue;
        auto lo = std::lower_bound(p_.code_pointers.begin(), p_.code_pointers.end(), f_.start);
        for (auto it = lo; it != p_.code_pointers.end() && *it < f_.end; ++it)
            if (*it != f_.start) label_pcs_.insert(*it);
    }
    label_pcs_.insert(f_.start);
    if (n_) {
        Insn i = insns_[n_ - 1];
        Op op = ops_[n_ - 1];
        ended_ = (op == Op::b && !i.lk()) ||
                 ((op == Op::bc || op == Op::bclr || op == Op::bcctr) && !i.lk() && (i.bo() & 0x14) == 0x14) || op == Op::rfi;
    }
    find_io_regs();
}

// lwz r12, offset(object's table); mtctr r12; bctr: a virtual function called in place of the return.
// A switch loads its target by index.
bool Compiler::virtual_tail(std::size_t k) const {
    bool moved = false;
    for (std::size_t j = k; j-- > 0;) {
        if (label_pcs_.count(pcs_[j + 1])) return false;
        const Op op = ops_[j];
        const Insn i = insns_[j];
        if (op == Op::mtspr && i.spr() == 9) {
            if (moved || i.rs() != 12) return false;
            moved = true;
            continue;
        }
        if (moved && op == Op::lwz && i.rd() == 12) return i.ra() != 0;
        const Effects e = effects(op, i);
        if (e.barrier || ((e.gw >> 12) & 1)) return false;
    }
    return false;
}

// mtctr rN; bctr or bctrl: the jump takes its target from rN. CTR holds nothing after a call, nor in
// a switch's cases.
void Compiler::forward_jumps() {
    if (!eabi_) return;
    for (std::size_t k = 0; k < n_; ++k) {
        if (ops_[k] != Op::bcctr) continue;
        std::uint32_t written = 0;
        for (std::size_t j = k; j-- > 0;) {
            if (label_pcs_.count(pcs_[j + 1])) break;
            const Op op = ops_[j];
            const Insn i = insns_[j];
            if (op == Op::mtspr && i.spr() == 9) {
                if ((written >> i.rs()) & 1) break;
                jump_[k] = static_cast<std::int8_t>(i.rs());
                insns_[j].w = 0x60000000u;
                ops_[j] = Op::ori;
                break;
            }
            const Effects e = effects(op, i);
            if (e.barrier || (op == Op::mfspr && i.spr() == 9)) break;
            written |= e.gw;
        }
    }
}

void Compiler::path(int target, unsigned flags, VSet uses, VSet defs, int callee) {
    if (!analyzing_) return;
    Path p;
    p.target = target;
    p.flags = flags;
    p.uses = uses;
    p.defs = defs;
    if (eabi_ && (flags & P_POINTER) && ((flags & P_RELOAD) || tail_[k_])) p.flags |= P_R1;
    if (p.flags & P_R1) {
        p.uses.add_i(V_R + 1);
        if (flags & P_RELOAD) p.defs.add_i(V_R + 1);
    }
    p.callee = callee;
    cur().paths.push_back(p);
}

// Values whose context copy may be read from each instruction on before being written: by
// instructions, by callees (their passed values, and with callee_reads their Summary::reads), at
// exits the backend cannot see through, and with callers by this function's callers, which see
// the return set after it returns. A direct call writes only the results it returns in registers.
std::vector<VSet> Compiler::observed(bool callers, bool callee_reads) const {
    auto callee = [&](int c) {
        const Summary& s = sums_[static_cast<std::size_t>(c)];
        return callee_reads ? (s.in | s.reads) : s.in;
    };
    const VSet ret = callers ? (out_regs_ | ret_) : out_regs_;
    std::vector<VSet> o(n_ + 1);
    if (!ended_) {
        const int next = callee_at(f_.end);
        o[n_] = next >= 0 ? (callee(next) | ret) : VSet::all();
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t k = n_; k-- > 0;) {
            const Info& in = info_[k];
            VSet l;
            if (in.falls) l |= o[k + 1];
            for (auto& p : in.paths) {
                VSet t;
                if (p.target == kFall) t = o[k + 1];
                else if (p.target >= 0) t = o[static_cast<std::size_t>(p.target)];
                VSet u = p.uses, d = p.defs;
                if (p.callee >= 0) {
                    u |= callee(p.callee);
                    if (p.flags & P_RELOAD) d |= sums_[static_cast<std::size_t>(p.callee)].out;
                    else u |= ret;
                } else if (p.flags & P_RET) {
                    u |= ret;
                } else if (p.flags & (P_FLUSH | P_FLUSH_ALL)) {
                    u = VSet::all();
                    if (eabi_ && (p.flags & P_POINTER)) u = u - (mask_ - pointer_set());
                    // A linked call sets LR itself. A tail into a DOL hook may need
                    // the incoming LR, including through a one-instruction thunk.
                    if (eabi_ && ((p.flags & P_LR_IMM) || (p.target == kExit && !(p.flags & P_TAIL_LR)))) {
                        VSet lr;
                        lr.add_i(V_LR);
                        u = u - lr;
                    }
                }
                l |= u | (t - d);
            }
            VSet live = in.uses | (l - in.defs);
            if ((l & in.so_copies) != VSet{}) live.add_i(V_SO);
            if (live != o[k]) { o[k] = live; changed = true; }
        }
    }
    return o;
}

void Compiler::analyze() {
    analyzing_ = true;
    forget_all();
    info_.assign(n_ + 1, Info{});
    mask_ = sync_mask(f_.exact);
    abi_ = sync_mask(f_.exact, Sync::call);
    ret_ = sync_mask(f_.exact, Sync::ret);
    for (std::size_t k = 0; k < n_; ++k) {
        k_ = k;
        iscr_ = fscr_ = 0;
        std::uint32_t pc = f_.start + 4 * static_cast<std::uint32_t>(k);
        if (label_pcs_.count(pc)) forget_all();
        emit_insn(pcs_[k], insns_[k], ops_[k]);
        for (auto& fn : cold_) fn();
        cold_.clear();
        track(k);
    }
    written_ = used_ = VSet{};
    for (std::size_t k = 0; k < n_; ++k) {
        written_ |= info_[k].defs;
        used_ |= info_[k].uses | info_[k].defs;
        for (auto& p : info_[k].paths) {
            written_ |= p.defs;
            used_ |= p.uses | p.defs;
            if (p.callee >= 0 && (p.flags & P_RELOAD)) written_ |= sums_[static_cast<std::size_t>(p.callee)].out;
        }
    }
    // Values passed in registers are not in the context: they count as written at the entry.
    written_ |= in_;
    // Demand: values read by instructions, passed to callees or returned in registers, but not
    // the ones only stored by flushes. A result a callee returns in a register stays in one only
    // where it is demanded after the call; elsewhere it is stored to the context there.
    const int next = ended_ ? -1 : callee_at(f_.end);
    demand_.assign(n_ + 1, VSet{});
    if (next >= 0) demand_[n_] = sums_[static_cast<std::size_t>(next)].in;
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t k = n_; k-- > 0;) {
            const Info& in = info_[k];
            VSet l;
            if (in.falls) l |= demand_[k + 1];
            for (auto& p : in.paths) {
                VSet t;
                if (p.target == kFall) t = demand_[k + 1];
                else if (p.target >= 0) t = demand_[static_cast<std::size_t>(p.target)];
                VSet u = p.uses, d = p.defs;
                if (p.callee >= 0) u |= sums_[static_cast<std::size_t>(p.callee)].in;
                if (p.flags & P_RET) u |= out_regs_;
                if (p.flags & P_RELOAD) d |= clobbers(p);
                if (p.flags & P_RELOAD_ALL) d |= VSet::all();
                l |= u | (t - d);
            }
            VSet live = in.uses | (l - in.defs);
            if ((l & in.so_copies) != VSet{}) live.add_i(V_SO);
            if (live != demand_[k]) { demand_[k] = live; changed = true; }
        }
    }
    auto returned = [&](std::size_t k, const Path& p) {
        if (p.flags & P_R1) return r1_set();
        if (p.callee < 0) return VSet{};
        const VSet& t = p.target == kFall ? demand_[k + 1] : demand_[static_cast<std::size_t>(p.target)];
        return sums_[static_cast<std::size_t>(p.callee)].out & t;
    };
    // Values modified since the last synchronisation with the context ("dirty"). A flush
    // stores only those: the context already holds every other value, so storing it again
    // would change nothing (the C path stores all written values).
    std::vector<VSet> dirty(n_ + 1);
    dirty[0] = in_;
    for (bool changed = true; changed;) {
        changed = false;
        auto send = [&](std::size_t t, const VSet& v) {
            VSet m = dirty[t] | v;
            if (m != dirty[t]) { dirty[t] = m; changed = true; }
        };
        for (std::size_t k = 0; k < n_; ++k) {
            VSet out = dirty[k] | info_[k].defs;
            if (info_[k].falls) send(k + 1, out);
            for (auto& p : info_[k].paths) {
                VSet po = out;
                if (p.flags & P_RELOAD) {
                    po = out - sync(p);
                    po |= returned(k, p);
                }
                if (p.flags & P_RELOAD_ALL) { po = VSet{}; po.add_i(V_R + 3); }
                if (p.target == kFall) send(k + 1, po);
                else if (p.target >= 0) send(static_cast<std::size_t>(p.target), po);
            }
        }
    }
    // Values modified on every path since the entry or the last synchronisation. Results that
    // hold this at every return and tail branch are returned in registers (Summary::out).
    std::vector<VSet> must(n_ + 1);
    std::vector<char> reached(n_ + 1, 0);
    must[0] = in_;
    reached[0] = 1;
    for (bool changed = true; changed;) {
        changed = false;
        auto meet = [&](std::size_t t, const VSet& v) {
            VSet m = reached[t] ? (must[t] & v) : v;
            if (!reached[t] || m != must[t]) { must[t] = m; reached[t] = 1; changed = true; }
        };
        for (std::size_t k = 0; k < n_; ++k) {
            if (!reached[k]) continue;
            VSet out = must[k] | info_[k].defs;
            if (info_[k].falls) meet(k + 1, out);
            for (auto& p : info_[k].paths) {
                VSet po = out;
                if (p.flags & P_RELOAD) {
                    po = out - sync(p);
                    po |= returned(k, p);
                }
                if (p.flags & P_RELOAD_ALL) { po = VSet{}; po.add_i(V_R + 3); }
                if (p.target == kFall) meet(k + 1, po);
                else if (p.target >= 0) meet(static_cast<std::size_t>(p.target), po);
            }
        }
    }
    VSet lr;
    lr.add_i(V_LR);
    if (want_reads_) reads_ = observed(false, false)[0];
    const std::vector<VSet> seen = f_.exact ? std::vector<VSet>() : observed(true, true);
    const VSet pass = pass_set(false);
    ret_must_ = pass_set(true);
    exits_ = false;
    sites_.clear();
    for (std::size_t k = 0; k < n_; ++k) {
        VSet out = dirty[k] | info_[k].defs;
        for (auto& p : info_[k].paths) {
            VSet f;
            if (p.flags & P_FLUSH) f |= written_ & stored(p) & out;
            if (p.flags & P_FLUSH_ALL) f |= written_ & out;
            if (p.flags & P_R1) f = f - r1_set();
            if (p.flags & P_NO_LR) info_[k].store_lr = seen[k + 1].has_i(V_LR);
            if (p.callee >= 0) {
                // Values the callee reads travel in registers; the context copy is needed only
                // when this function reloads the value after the call. Exact functions store all.
                const Summary& s = sums_[static_cast<std::size_t>(p.callee)];
                const VSet wanted = (p.flags & P_RELOAD) ? demand_[k + 1] : out_regs_;
                sites_.push_back({static_cast<std::size_t>(p.callee), out & written_ & pass, wanted & pass_set(true)});
                if (!f_.exact) {
                    if (p.flags & P_RELOAD) {
                        // A value neither the callee nor anything after the call reads stays where it is.
                        const VSet keep = s.reads | s.in | seen[k + 1];
                        f = f & keep;
                        info_[k].flush_live = f & s.in - s.out;
                        info_[k].seen_after = seen[k + 1];
                        info_[k].store_lr = keep.has_i(V_LR);
                    } else if (eabi_) {
                        // A tail branch: the callee reads its own, our caller the results.
                        f = f & (s.reads | s.in | ret_ | out_regs_);
                    }
                    f = f - s.in;
                }
                // A passed value that is not modified here since the last call is in the context. The
                // conventions (summarize) still count it as read here, so a wrapper's arguments keep
                // travelling in registers.
                if (!f_.exact && !want_reads_) {
                    info_[k].from_context = s.in - out;
                    p.uses |= s.in & out;
                } else {
                    p.uses |= s.in;
                }
                if (!(p.flags & P_RELOAD) && reached[k]) {   // tail branch: its results are ours
                    ret_must_ = ret_must_ & s.out;
                    exits_ = true;
                }
            }
            if (p.flags & P_RET) {
                if (reached[k]) {
                    ret_must_ = ret_must_ & (must[k] | info_[k].defs);
                    exits_ = true;
                }
                f = f - out_regs_;
                p.uses |= out_regs_;
            }
            if (p.flags & (P_FLUSH | P_FLUSH_ALL)) info_[k].flush = f;
            if (p.flags & P_LR_IMM) f = f - lr;   // LR is stored as the return address
            p.uses |= f;
            if (p.flags & P_RELOAD) p.defs |= clobbers(p);
            if (p.flags & P_RELOAD_ALL) p.defs |= VSet::all();
        }
    }
    for (bool changed = !f_.exact && !want_reads_; changed;) {
        changed = false;
        for (std::size_t k = n_; k-- > 0;) {
            Info& in = info_[k];
            VSet l;
            auto after = [&](std::size_t t) { if (t < n_) l |= info_[t].from_context | (info_[t].context_after - info_[t].defs); };
            if (in.falls) after(k + 1);
            for (auto& p : in.paths)
                if (p.target != kExit) after(p.target == kFall ? k + 1 : static_cast<std::size_t>(p.target));
            if (l != in.context_after) { in.context_after = l; changed = true; }
        }
    }
    // Falling off the end continues in the next function.
    info_[n_].flush = ended_ ? VSet{} : (written_ & mask_ & dirty[n_]);
    end_uses_ = info_[n_].flush;
    if (next >= 0) {
        const Summary& s = sums_[static_cast<std::size_t>(next)];
        sites_.push_back({static_cast<std::size_t>(next), dirty[n_] & written_ & pass, out_regs_});
        if (!f_.exact) info_[n_].flush = info_[n_].flush - s.in;
        end_uses_ = info_[n_].flush | s.in;
        if (reached[n_]) {
            ret_must_ = ret_must_ & s.out;
            exits_ = true;
        }
    }
    used_ |= end_uses_;
    std::vector<unsigned> depth(n_, 0);
    for (std::size_t k = 0; k < n_; ++k) {
        Op op = ops_[k];
        Insn i = insns_[k];
        std::uint32_t pc = f_.start + 4 * static_cast<std::uint32_t>(k);
        std::uint32_t t = 0;
        if (op == Op::b && !i.lk()) t = i.aa() ? static_cast<std::uint32_t>(i.li()) : pc + i.li();
        else if (op == Op::bc && !i.lk()) t = i.aa() ? static_cast<std::uint32_t>(i.bd()) : pc + i.bd();
        else continue;
        if (t < f_.start || t > pc) continue;
        for (std::size_t j = (t - f_.start) / 4; j <= k; ++j) ++depth[j];
    }
    for (std::size_t k = 0; k < n_; ++k) info_[k].weight = 1u << (3 * std::min(depth[k], 3u));
    analyzing_ = false;
}

void Compiler::liveness() {
    info_[n_].live_in = end_uses_;
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t k = n_; k-- > 0;) {
            Info& in = info_[k];
            VSet l;
            if (in.falls) l |= info_[k + 1].live_in;
            for (auto& p : in.paths) {
                VSet t;
                if (p.target == kFall) t = info_[k + 1].live_in;
                else if (p.target >= 0) t = info_[p.target].live_in;
                l |= p.uses | (t - p.defs);
            }
            VSet live = in.uses | (l - in.defs);
            if ((l & in.so_copies) != VSet{}) live.add_i(V_SO);
            if ((l & in.defs) == VSet{} && droppable(ops_[k], insns_[k])) live = l;   // dropped (generate)
            if (live != in.live_in || l != in.after) {
                in.live_in = live;
                in.after = l;
                changed = true;
            }
        }
    }
}

void Compiler::compute_fp_rep() {
    rep_in_.assign(n_ + 1, {});
    rep_out_.assign(n_, {});
    std::vector<char> reached(n_ + 1, 0);
    reached[0] = 1;
    for (unsigned f = 0; f < 32; ++f)
        if (info_[0].live_in.has_f(V_F + f)) rep_in_[0][f] = REP_D;
    auto send = [&](std::size_t t, const std::array<std::uint8_t, 32>& state, bool& changed) {
        if (!reached[t]) { reached[t] = 1; changed = true; }
        const VSet& live = info_[t].live_in;
        for (unsigned f = 0; f < 32; ++f) {
            if (!live.has_f(V_F + f)) continue;
            std::uint8_t v = state[f] ? state[f] : static_cast<std::uint8_t>(REP_D);
            if (v > rep_in_[t][f]) { rep_in_[t][f] = v; changed = true; }
        }
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t k = 0; k < n_; ++k) {
            if (!reached[k]) continue;
            const Info& in = info_[k];
            const Insn i = insns_[k];
            const Op op = site(pcs_[k]) ? gcr::decode(i) : ops_[k];
            std::array<std::uint8_t, 32> out = rep_in_[k];
            if (!dropped(k)) {
                const unsigned d = i.rd();
                switch (op) {
                case Op::lfs: case Op::lfsu: case Op::lfsx: case Op::lfsux:
                case Op::fadds: case Op::fsubs: case Op::fmuls: case Op::fdivs:
                case Op::fres: case Op::frsp:
                case Op::fmadds: case Op::fmsubs: case Op::fnmadds: case Op::fnmsubs:
                    if (in.defs.has_f(V_F + d)) out[d] = REP_S;
                    break;
                case Op::psq_l: case Op::psq_lu: case Op::psq_lx: case Op::psq_lux: {
                    bool idx = op == Op::psq_lx || op == Op::psq_lux;
                    unsigned w = idx ? i.psqx_w() : i.psq_w();
                    if (in.defs.has_f(V_F + d)) out[d] = (w || !in.after.has_f(V_P + d)) ? REP_S : REP_D;
                    break;
                }
                case Op::fneg: case Op::fabs: case Op::fnabs: case Op::fmr:
                    if (in.defs.has_f(V_F + d)) out[d] = rep_in_[k][i.rb()] == REP_S ? REP_S : REP_D;
                    break;
                case Op::fsel:
                    if (in.defs.has_f(V_F + d))
                        out[d] = (rep_in_[k][i.rb()] == REP_S && rep_in_[k][i.rc()] == REP_S) ? REP_S : REP_D;
                    break;
                default:
                    for (unsigned f = 0; f < 32; ++f)
                        if (in.defs.has_f(V_F + f)) out[f] = REP_D;
                    break;
                }
            }
            rep_out_[k] = out;
            if (in.falls) send(k + 1, out, changed);
            for (const Path& p : in.paths) {
                if (p.target == kExit) continue;
                std::size_t t = p.target == kFall ? k + 1 : static_cast<std::size_t>(p.target);
                std::array<std::uint8_t, 32> po = out;
                if (p.flags & P_RELOAD_ALL) {
                    po.fill(REP_D);
                } else if (p.flags & P_RELOAD) {
                    VSet clob = p.defs;
                    if (p.callee >= 0) clob |= sums_[static_cast<std::size_t>(p.callee)].out;
                    for (unsigned f = 0; f < 32; ++f)
                        if (clob.has_f(V_F + f)) po[f] = REP_D;
                } else if (op == Op::bcctr && !i.lk()) {
                    po.fill(REP_D);
                }
                send(t, po, changed);
            }
        }
    }
}

void Compiler::allocate() {
    std::vector<std::uint64_t> wi(NI, 0), wf(NF, 0);
    VSet need = end_uses_;
    auto live_defs = [](const Info& in) {
        VSet defs = in.defs;
        // set_field_from_flags skips dead bits. Reserving four homes at every
        // compare can otherwise force an unrelated GPR into the stack frame.
        if (in.from_flags) defs.a &= 0xFFFFFFFFull | in.after.a;
        // Dead ps1 writes are skipped in generate(); they need no register or interference.
        defs.f &= 0xFFFFFFFFull | (in.after.f & ~0xFFFFFFFFull);
        return defs;
    };
    for (std::size_t k = 0; k < n_; ++k) {
        const Info& in = info_[k];
        if (dropped(k)) continue;
        VSet touched = in.uses | live_defs(in);
        need |= touched | in.live_in;
        for (unsigned v = 0; v < NI; ++v)
            if (touched.has_i(v)) wi[v] += in.weight * 4;
        for (unsigned v = 0; v < NF; ++v)
            if (touched.has_f(v)) wf[v] += in.weight * 4;
        for (auto& p : in.paths) {
            VSet s = p.uses | (p.defs & in.after);
            need |= s;
            for (unsigned v = 0; v < NI; ++v)
                if (s.has_i(v)) wi[v] += in.weight;
            for (unsigned v = 0; v < NF; ++v)
                if (s.has_f(v)) wf[v] += in.weight;
        }
    }
    need |= info_[n_].live_in;
    for (unsigned v = 0; v < NI; ++v) ireg_[v] = islot_[v] = -1;
    for (unsigned v = 0; v < NF; ++v) freg_[v] = fslot_[v] = -1;
    // Values that are live, or written, at the same instruction need different registers; others can
    // share one. An instruction's results count together with everything it reads, as emitters write
    // some results before their last read.
    std::vector<VSet> near(NI), near_f(NF);
    VSet last;
    auto together = [&](const VSet& s) {
        if (s == last) return;
        last = s;
        for (unsigned v = 0; v < NI; ++v) if (s.has_i(v)) near[v] |= s;
        for (unsigned v = 0; v < NF; ++v) if (s.has_f(v)) near_f[v] |= s;
    };
    for (std::size_t k = 0; k < n_; ++k) {
        const Info& in = info_[k];
        together(dropped(k) ? in.after : in.live_in | live_defs(in) | in.after);
    }
    together(info_[n_].live_in);
    // Values live across calls need callee-saved registers; everything else prefers caller-saved ones.
    auto run = [&](unsigned count, auto has, auto apart, auto crossing, int (*pref)(unsigned), const std::vector<std::uint64_t>& w,
                   const std::vector<unsigned>& caller, const std::vector<unsigned>& callee, int* reg, int* slot) {
        std::vector<unsigned> order;
        for (unsigned v = 0; v < count; ++v)
            if (has(v)) order.push_back(v);
        std::stable_sort(order.begin(), order.end(), [&](unsigned x, unsigned y) { return w[x] > w[y]; });
        std::vector<unsigned> held[32];
        auto take = [&](unsigned v, unsigned r) {
            for (unsigned o : held[r]) if (apart(v, o)) return false;
            held[r].push_back(v);
            reg[v] = static_cast<int>(r);
            return true;
        };
        auto spill = [&](unsigned v) {
            slot[v] = 0;   // frame offset assigned in layout_frame
            ++out_.spilled;
        };
        for (unsigned v : order)
            if (crossing(v) && std::none_of(callee.begin(), callee.end(), [&](unsigned r) { return take(v, r); })) spill(v);
        // Passed values take the register they travel in when it is free; the others take
        // registers no passed value of this function wants first.
        bool wanted[32] = {}, pooled[32] = {};
        for (unsigned r : caller) pooled[r] = true;
        for (unsigned v : order)
            if (pref(v) >= 0 && !crossing(v)) wanted[pref(v)] = true;
        for (unsigned v : order)
            if (const int p = pref(v); !crossing(v) && p >= 0 && pooled[p]) take(v, static_cast<unsigned>(p));
        std::vector<unsigned> pool;
        for (unsigned r : caller) if (!wanted[r]) pool.push_back(r);
        for (unsigned r : caller) if (wanted[r]) pool.push_back(r);
        pool.insert(pool.end(), callee.begin(), callee.end());
        for (unsigned v : order)
            if (!crossing(v) && reg[v] < 0 && std::none_of(pool.begin(), pool.end(), [&](unsigned r) { return take(v, r); })) spill(v);
    };
    auto all = [&](const std::vector<unsigned>& caller_i, const std::vector<unsigned>& callee_i, const std::vector<unsigned>& callee_f) {
        run(NI, [&](unsigned v) { return need.has_i(v); }, [&](unsigned v, unsigned o) { return near[v].has_i(o); },
            [&](unsigned v) { return has_calls_ && crossing_.has_i(v); }, arg_reg_i, wi, caller_i, callee_i, ireg_, islot_);
        run(NF, [&](unsigned v) { return need.has_f(v); }, [&](unsigned v, unsigned o) { return near_f[v].has_f(o); },
            [&](unsigned v) { return has_calls_ && crossing_.has_f(v); }, arg_reg_f, wf, kCallerF, callee_f, freg_, fslot_);
    };
    const std::size_t spilled = out_.spilled;
    if (leaf_) {
        all(kCallerI, {}, {});
        if (out_.spilled == spilled) return;
        leaf_ = false;
        out_.spilled = spilled;
        for (unsigned v = 0; v < NI; ++v) ireg_[v] = islot_[v] = -1;
        for (unsigned v = 0; v < NF; ++v) freg_[v] = fslot_[v] = -1;
    }
    all(kCallerI, kCalleeI, kCalleeF);
}

void Compiler::layout_frame() {
    std::set<unsigned> ci, cf;
    for (unsigned v = 0; v < NI; ++v)
        if (ireg_[v] >= 19) ci.insert(static_cast<unsigned>(ireg_[v]));
    for (unsigned v = 0; v < NF; ++v)
        if (freg_[v] >= 8 && freg_[v] <= 15) cf.insert(static_cast<unsigned>(freg_[v]));
    callee_i_.assign(ci.begin(), ci.end());
    callee_f_.assign(cf.begin(), cf.end());
    xc_ = kXC;
    xm_ = kXM;
    unsigned off = 16;   // FP/LR only. The C entry owns the save of x27/x28.
    off += 8 * static_cast<unsigned>((callee_i_.size() + 1) & ~std::size_t(1));
    off += 8 * static_cast<unsigned>((callee_f_.size() + 1) & ~std::size_t(1));
    for (unsigned v = 0; v < NF; ++v)
        if (fslot_[v] >= 0) { fslot_[v] = static_cast<int>(off); off += 8; }
    for (unsigned v = 0; v < NI; ++v)
        if (islot_[v] >= 0) { islot_[v] = static_cast<int>(off); off += 4; }
    // Save/restore pairs never nest within one translated frame. Lay out each
    // call's live registers consecutively in the same area, doubles first.
    save_offset_ = (off + 7) & ~7u;
    for (const Info& in : info_) {
        if (!in.saves) continue;
        const VSet s = caller_saved(in);
        const unsigned bytes = 8 * __builtin_popcountll(s.f) + 4 * (__builtin_popcountll(s.a) + __builtin_popcountll(s.b));
        off = std::max(off, save_offset_ + bytes);
    }
    frame_ = (off + 15) & ~15u;
}

unsigned Compiler::ri(unsigned v, int into) {
    if (analyzing_) {
        note_use_i(v);
        return into >= 0 ? static_cast<unsigned>(into) : 0;
    }
    if (v < 32 && pend_[v]) {
        if (!cold_mode_) {
            resolve(v);
        } else {
            unsigned r = into >= 0 ? static_cast<unsigned>(into) : scratch_i();
            swap_value(r, static_cast<unsigned>(ireg_[v]), pend_[v]);
            return r;
        }
    }
    if (ireg_[v] >= 0) return static_cast<unsigned>(ireg_[v]);
    unsigned r = into >= 0 ? static_cast<unsigned>(into) : scratch_i();
    a_.ldrw(r, a64::SP, static_cast<unsigned>(islot_[v]));
    return r;
}

unsigned Compiler::wi(unsigned v, int into) {
    if (analyzing_) {
        cur().defs.add_i(v);
        return 1;
    }
    if (v < 32 && pend_[v] && !cold_mode_) resolve(v);   // the emitter may still read it
    if (ireg_[v] >= 0) return static_cast<unsigned>(ireg_[v]);
    return into >= 0 ? static_cast<unsigned>(into) : scratch_i();
}

void Compiler::ci(unsigned v, unsigned r) {
    if (analyzing_) return;
    if (ireg_[v] < 0) a_.strw(r, a64::SP, static_cast<unsigned>(islot_[v]));
}

unsigned Compiler::rf(unsigned v, int into) {
    if (analyzing_) {
        note_use_f(v);
        return into >= 0 ? static_cast<unsigned>(into) : 0;
    }
    if (freg_[v] >= 0) return static_cast<unsigned>(freg_[v]);
    unsigned r = into >= 0 ? static_cast<unsigned>(into) : scratch_f();
    a_.ldrd(r, a64::SP, static_cast<unsigned>(fslot_[v]));
    return r;
}

unsigned Compiler::rf_d(unsigned v, int into) {
    unsigned r = rf(v, into);
    if (!analyzing_ && v < V_P && rep_in_[k_][v] == REP_S) {
        unsigned dst = freg_[v] < 0 ? r : (into >= 0 ? static_cast<unsigned>(into) : scratch_f());
        a_.fcvt_ds(dst, r);
        return dst;
    }
    return r;
}

void Compiler::widen_home(unsigned f) {
    if (freg_[V_F + f] >= 0) {
        unsigned r = static_cast<unsigned>(freg_[V_F + f]);
        a_.fcvt_ds(r, r);
    } else if (fslot_[V_F + f] >= 0) {
        a_.ldrd(31, a64::SP, static_cast<unsigned>(fslot_[V_F + f]));
        a_.fcvt_ds(31, 31);
        a_.strd(31, a64::SP, static_cast<unsigned>(fslot_[V_F + f]));
    }
}

void Compiler::widen_for(std::size_t target) {
    for (unsigned f = 0; f < 32; ++f)
        if (rep_out_[k_][f] == REP_S && rep_in_[target][f] == REP_D && !((widened_ >> f) & 1)) widen_home(f);
}

void Compiler::widen_after_call() {
    VSet clob;
    for (const Path& p : info_[k_].paths) {
        if (p.flags & P_RELOAD_ALL) { clob = VSet::all(); break; }
        if (p.flags & P_RELOAD) {
            clob |= p.defs;
            if (p.callee >= 0) clob |= sums_[static_cast<std::size_t>(p.callee)].out;
        }
    }
    for (unsigned f = 0; f < 32; ++f)
        if (!clob.has_f(V_F + f) && rep_out_[k_][f] == REP_S && rep_in_[k_ + 1][f] == REP_D && !((widened_ >> f) & 1))
            widen_home(f);
}

unsigned Compiler::wf(unsigned v, int into) {
    if (analyzing_) {
        cur().defs.add_f(v);
        return 1;
    }
    if (freg_[v] >= 0) return static_cast<unsigned>(freg_[v]);
    return into >= 0 ? static_cast<unsigned>(into) : scratch_f();
}

void Compiler::cf(unsigned v, unsigned r) {
    if (analyzing_) return;
    if (freg_[v] < 0) a_.strd(r, a64::SP, static_cast<unsigned>(fslot_[v]));
}

void Compiler::home_to_reg_i(unsigned v, unsigned r) {
    if (v < 32 && pend_[v]) {
        if (cold_mode_) throw std::runtime_error("deferred swap read in a cold path");
        resolve(v);
    }
    if (ireg_[v] >= 0) { if (static_cast<unsigned>(ireg_[v]) != r) a_.mov(r, static_cast<unsigned>(ireg_[v])); }
    else a_.ldrw(r, a64::SP, static_cast<unsigned>(islot_[v]));
}
void Compiler::reg_to_home_i(unsigned v, unsigned r) {
    if (ireg_[v] >= 0) { if (static_cast<unsigned>(ireg_[v]) != r) a_.mov(static_cast<unsigned>(ireg_[v]), r); }
    else a_.strw(r, a64::SP, static_cast<unsigned>(islot_[v]));
}

void Compiler::load_import(unsigned xd, const std::string& name, std::uint32_t binding) {
    if (!analyzing_) loads_[{name, binding}].push_back(static_cast<std::uint32_t>(a_.pos()));
    a_.ldr_lit(xd, 0);
}

void Compiler::context_end() {
    const ContextRun r = run_;
    run_.reg = -1;
    if (r.reg < 0) return;
    if (r.fp) r.load ? a_.ldrd(static_cast<unsigned>(r.reg), xc_, r.off) : a_.strd(static_cast<unsigned>(r.reg), xc_, r.off);
    else r.load ? a_.ldrw(static_cast<unsigned>(r.reg), xc_, r.off) : a_.strw(static_cast<unsigned>(r.reg), xc_, r.off);
}

void Compiler::context_access(bool load, bool fp, unsigned reg, unsigned off) {
    const unsigned size = fp ? 3 : 2;
    if (run_.reg >= 0 && run_.load == load && run_.fp == fp && run_.off + (1u << size) == off && run_.off < (64u << size) &&
        !(load && static_cast<unsigned>(run_.reg) == reg)) {
        a_.ldstp(size, load, fp, 2, static_cast<unsigned>(run_.reg), reg, xc_, static_cast<int>(run_.off));
        run_.reg = -1;
        return;
    }
    context_end();
    run_ = {static_cast<int>(reg), off, size, load, fp};
}

template <class I, class F> void Compiler::load_context(const VSet& s, I reg_i, F reg_f) {
    for (unsigned v = 0; v < NI; ++v)
        if (s.has_i(v)) context_access(true, false, static_cast<unsigned>(reg_i(v)), ctx_off_i(v));
    for (unsigned v = 0; v < NF; ++v)
        if (s.has_f(v)) context_access(true, true, static_cast<unsigned>(reg_f(v)), ctx_off_f(v));
    context_end();
}

void Compiler::flush(const VSet& s, bool lr_imm, std::uint32_t lr_value) {
    if (analyzing_) return;
    for (unsigned v = 0; v < NI; ++v) {
        if (!s.has_i(v)) continue;
        unsigned off = ctx_off_i(v);
        unsigned r;
        if (v == V_LR && lr_imm) {
            a_.mov32(kT1, lr_value);
            r = kT1;
        } else if (v < 32 && pend_[v] && cold_mode_) {
            swap_value(kT1, static_cast<unsigned>(ireg_[v]), pend_[v]);
            r = kT1;
        } else if (ireg_[v] >= 0) {
            if (v < 32) resolve(v);
            r = static_cast<unsigned>(ireg_[v]);
            if (ctx_word_i(v)) { context_access(false, false, r, off); continue; }
        } else {
            a_.ldrw(kT1, a64::SP, static_cast<unsigned>(islot_[v]));
            r = kT1;
        }
        if (ctx_word_i(v)) a_.strw(r, xc_, off);
        else a_.strb(r, xc_, off);
    }
    context_end();
    for (unsigned v = 0; v < NF; ++v) {
        if (!s.has_f(v)) continue;
        if (v < V_P && rep_in_[k_][v] == REP_S && !((widened_ >> v) & 1)) {
            const unsigned tmp = run_.reg == 31 ? 30u : 31u;
            if (freg_[v] >= 0) {
                a_.fcvt_ds(tmp, static_cast<unsigned>(freg_[v]));
            } else {
                a_.ldrd(tmp, a64::SP, static_cast<unsigned>(fslot_[v]));
                a_.fcvt_ds(tmp, tmp);
            }
            context_access(false, true, tmp, ctx_off_f(v));
        } else if (freg_[v] >= 0) {
            context_access(false, true, static_cast<unsigned>(freg_[v]), ctx_off_f(v));
        } else {
            a_.ldrx(kT1, a64::SP, static_cast<unsigned>(fslot_[v]));
            a_.strx(kT1, xc_, ctx_off_f(v));
        }
    }
    context_end();
}

void Compiler::reload(const VSet& s) {
    if (analyzing_) return;
    for (unsigned v = 0; v < NI; ++v) {
        if (!s.has_i(v)) continue;
        unsigned off = ctx_off_i(v);
        unsigned r = ireg_[v] >= 0 ? static_cast<unsigned>(ireg_[v]) : kT1;
        if (ireg_[v] < 0 && islot_[v] < 0) continue;
        if (v < 32) pend_[v] = 0;
        if (ireg_[v] >= 0 && ctx_word_i(v)) { context_access(true, false, r, off); continue; }
        if (ctx_word_i(v)) a_.ldrw(r, xc_, off);
        else a_.ldrb(r, xc_, off);
        if (ireg_[v] < 0) a_.strw(r, a64::SP, static_cast<unsigned>(islot_[v]));
    }
    context_end();
    for (unsigned v = 0; v < NF; ++v) {
        if (!s.has_f(v)) continue;
        if (freg_[v] >= 0) {
            context_access(true, true, static_cast<unsigned>(freg_[v]), ctx_off_f(v));
        } else if (fslot_[v] >= 0) {
            a_.ldrx(kT1, xc_, ctx_off_f(v));
            a_.strx(kT1, a64::SP, static_cast<unsigned>(fslot_[v]));
        }
    }
    context_end();
}

void Compiler::arg_moves(const VSet& s, bool to_regs) {
    if (analyzing_) return;
    struct Move { unsigned dst, src; };
    std::vector<Move> mi, mf;
    std::vector<std::pair<unsigned, unsigned>> si, sf;   // host register, frame offset
    for (unsigned v = 0; v < NI; ++v) {
        if (!s.has_i(v)) continue;
        if (v >= 32) throw std::runtime_error("passed value is not a GPR");
        unsigned a = static_cast<unsigned>(arg_reg_i(v));
        if (to_regs) resolve(v);
        else pend_[v] = 0;
        if (ireg_[v] >= 0) mi.push_back(to_regs ? Move{a, static_cast<unsigned>(ireg_[v])} : Move{static_cast<unsigned>(ireg_[v]), a});
        else if (islot_[v] >= 0) si.push_back({a, static_cast<unsigned>(islot_[v])});
        else if (to_regs) throw std::runtime_error("passed value without a home");
    }
    for (unsigned v = 0; v < NF; ++v) {
        if (!s.has_f(v)) continue;
        unsigned a = static_cast<unsigned>(arg_reg_f(v));
        if (freg_[v] >= 0) mf.push_back(to_regs ? Move{a, static_cast<unsigned>(freg_[v])} : Move{static_cast<unsigned>(freg_[v]), a});
        else if (fslot_[v] >= 0) sf.push_back({a, static_cast<unsigned>(fslot_[v])});
        else if (to_regs) throw std::runtime_error("passed value without a home");
    }
    // Registers into frame slots first, frame slots into registers last; register moves in
    // between, in an order that reads each source before it is overwritten.
    if (!to_regs) {
        for (auto& [r, off] : si) a_.strw(r, a64::SP, off);
        for (auto& [r, off] : sf) a_.strd(r, a64::SP, off);
    }
    auto parallel = [&](std::vector<Move>& moves, bool fp, unsigned tmp) {
        auto mov = [&](unsigned d, unsigned r) { if (fp) a_.fmov(d, r); else a_.mov(d, r); };
        moves.erase(std::remove_if(moves.begin(), moves.end(), [](const Move& m) { return m.dst == m.src; }), moves.end());
        while (!moves.empty()) {
            auto free = std::find_if(moves.begin(), moves.end(), [&](const Move& m) {
                return std::none_of(moves.begin(), moves.end(), [&](const Move& o) { return o.src == m.dst; });
            });
            if (free != moves.end()) {
                mov(free->dst, free->src);
                moves.erase(free);
                continue;
            }
            unsigned from = moves.front().src;   // a cycle: one source moves to the temporary
            mov(tmp, from);
            for (auto& m : moves)
                if (m.src == from) m.src = tmp;
        }
    };
    parallel(mi, false, kT1);
    parallel(mf, true, kScrF[3]);
    if (to_regs) {
        for (auto& [r, off] : si) a_.ldrw(r, a64::SP, off);
        for (auto& [r, off] : sf) a_.ldrd(r, a64::SP, off);
        for (unsigned v = 0; v < V_P; ++v)
            if (s.has_f(v) && rep_in_[k_][v] == REP_S && !((widened_ >> v) & 1)) {
                unsigned a = static_cast<unsigned>(arg_reg_f(v));
                a_.fcvt_ds(a, a);
            }
    }
}

void Compiler::return_after_call(const VSet& got) {
    for (unsigned v = 0; v < NI; ++v) {
        if (out_regs_.has_i(v) && !got.has_i(v)) a_.ldrw(static_cast<unsigned>(arg_reg_i(v)), xc_, ctx_off_i(v));
        if (got.has_i(v) && !out_regs_.has_i(v)) a_.strw(static_cast<unsigned>(arg_reg_i(v)), xc_, ctx_off_i(v));
    }
    for (unsigned v = 0; v < NF; ++v) {
        if (out_regs_.has_f(v) && !got.has_f(v)) a_.ldrd(static_cast<unsigned>(arg_reg_f(v)), xc_, ctx_off_f(v));
        if (got.has_f(v) && !out_regs_.has_f(v)) a_.strd(static_cast<unsigned>(arg_reg_f(v)), xc_, ctx_off_f(v));
    }
    if (leaf_) a_.ldstp(3, true, false, 1, a64::FP, a64::LR, a64::SP, 16);
    else epilogue();
    a_.ret();
}

VSet Compiler::keep_set() {
    if (analyzing_) { cur().saves = true; return {}; }
    if (!info_[k_].saves) throw std::runtime_error("unanalysed runtime save");
    return caller_saved(info_[k_]);
}

VSet Compiler::caller_saved(const Info& in) const {
    VSet live = in.live_in | in.after;
    VSet keep;
    for (unsigned v = 0; v < NI; ++v)
        if (live.has_i(v) && caller_i(ireg_[v])) keep.add_i(v);
    for (unsigned v = 0; v < NF; ++v)
        if (live.has_f(v) && caller_f(freg_[v])) keep.add_f(v);
    return keep;
}

void Compiler::transfer_saved(const VSet& keep, bool load) {
    // The integer homes all contain 32-bit guest values, including LR/CTR.
    // Full-width host callee saves are handled separately in the prologue.
    unsigned off = save_offset_;
    unsigned regs[NI], count = 0;
    auto transfer = [&](bool fp) {
        const unsigned code = fp ? 3 : 2, size = 1u << code;
        for (unsigned i = 0; i < count;) {
            if (i + 1 < count && off < 64 * size) {
                a_.ldstp(code, load, fp, 2, regs[i], regs[i + 1], a64::SP, static_cast<int>(off));
                i += 2;
                off += 2 * size;
            } else {
                a_.ldst_uimm(code, load, fp, regs[i++], a64::SP, off);
                off += size;
            }
        }
        count = 0;
    };
    for (unsigned v = 0; v < NF; ++v)
        if (keep.has_f(v)) regs[count++] = static_cast<unsigned>(freg_[v]);
    transfer(true);
    for (unsigned v = 0; v < NI; ++v)
        if (keep.has_i(v)) regs[count++] = static_cast<unsigned>(ireg_[v]);
    transfer(false);
}

void Compiler::save(const VSet& keep) {
    if (leaf_) {
        a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -static_cast<int>(frame_));
        a_.add_imm(a64::FP, a64::SP, 0, true);
    }
    transfer_saved(keep, false);
}

void Compiler::restore(const VSet& keep) {
    transfer_saved(keep, true);
    if (leaf_) a_.ldstp(3, true, false, 1, a64::FP, a64::LR, a64::SP, static_cast<int>(frame_));
}

void Compiler::prologue() {
    if (leaf_) return;
    if (frame_ <= 504) {
        a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -static_cast<int>(frame_));
    } else {
        unsigned f = frame_;
        if (f >= 4096) { a_.addsub_imm(true, true, false, a64::SP, a64::SP, f >> 12, true); f &= 0xFFF; }
        if (f) a_.sub_imm(a64::SP, a64::SP, f, true);
        a_.ldstp(3, false, false, 2, a64::FP, a64::LR, a64::SP, 0);
    }
    a_.add_imm(a64::FP, a64::SP, 0, true);
    unsigned off = 16;
    for (std::size_t n = 0; n < callee_i_.size(); n += 2, off += 16) {
        if (n + 1 < callee_i_.size()) a_.ldstp(3, false, false, 2, callee_i_[n], callee_i_[n + 1], a64::SP, static_cast<int>(off));
        else a_.strx(callee_i_[n], a64::SP, off);
    }
    for (std::size_t n = 0; n < callee_f_.size(); n += 2, off += 16) {
        if (n + 1 < callee_f_.size()) a_.ldstp(3, false, true, 2, callee_f_[n], callee_f_[n + 1], a64::SP, static_cast<int>(off));
        else a_.strd(callee_f_[n], a64::SP, off);
    }
}

void Compiler::epilogue() {
    if (leaf_) return;
    unsigned off = 16;
    for (std::size_t n = 0; n < callee_i_.size(); n += 2, off += 16) {
        if (n + 1 < callee_i_.size()) a_.ldstp(3, true, false, 2, callee_i_[n], callee_i_[n + 1], a64::SP, static_cast<int>(off));
        else a_.ldrx(callee_i_[n], a64::SP, off);
    }
    for (std::size_t n = 0; n < callee_f_.size(); n += 2, off += 16) {
        if (n + 1 < callee_f_.size()) a_.ldstp(3, true, true, 2, callee_f_[n], callee_f_[n + 1], a64::SP, static_cast<int>(off));
        else a_.ldrd(callee_f_[n], a64::SP, off);
    }
    if (frame_ <= 504) {
        a_.ldstp(3, true, false, 1, a64::FP, a64::LR, a64::SP, static_cast<int>(frame_));
    } else {
        a_.ldstp(3, true, false, 2, a64::FP, a64::LR, a64::SP, 0);
        unsigned f = frame_;
        if (f >= 4096) { a_.addsub_imm(true, false, false, a64::SP, a64::SP, f >> 12, true); f &= 0xFFF; }
        if (f) a_.add_imm(a64::SP, a64::SP, f, true);
    }
}

void Compiler::cold(std::function<void()> fn) {
    std::array<std::uint8_t, 32> state;
    std::memcpy(state.data(), pend_, sizeof pend_);
    cold_.push_back([this, state, fn = std::move(fn)] {
        std::memcpy(pend_, state.data(), sizeof pend_);
        cold_mode_ = true;
        widened_ = 0;
        fn();
        cold_mode_ = false;
        std::memset(pend_, 0, sizeof pend_);
    });
}

void Compiler::add_imm32(unsigned rd, unsigned rn, std::int32_t v) {
    std::uint32_t u = static_cast<std::uint32_t>(v);
    std::uint32_t m = static_cast<std::uint32_t>(-static_cast<std::int64_t>(v));
    if (v == 0) { if (rd != rn) a_.mov(rd, rn); }
    else if (v > 0 && u < 4096) a_.add_imm(rd, rn, u);
    else if (v < 0 && m < 4096) a_.sub_imm(rd, rn, m);
    else if (v > 0 && !(u & 0xFFF) && (u >> 12) < 4096) a_.addsub_imm(false, false, false, rd, rn, u >> 12, true);
    else if (v < 0 && !(m & 0xFFF) && (m >> 12) < 4096) a_.addsub_imm(false, true, false, rd, rn, m >> 12, true);
    else { a_.mov32(kT1, u); a_.add(rd, rn, kT1); }
}

void Compiler::logic_imm32(unsigned opc, unsigned rd, unsigned rn, std::uint32_t imm) {
    if (a_.logic_imm(false, opc, rd, rn, imm)) return;
    a_.mov32(kT1, imm);
    a_.logic_reg(false, opc, false, rd, rn, kT1);
}

unsigned Compiler::ea_d(unsigned ra, std::int32_t d, bool copy) {
    std::uint32_t value;
    if (constant(ra, value)) {
        a_.mov32(kT0, value + static_cast<std::uint32_t>(d));
        return kT0;
    }
    unsigned base = ri(V_R + ra);
    if (d == 0 && !copy) return base;
    add_imm32(kT0, base, d);
    return kT0;
}

bool Compiler::refills(std::size_t k) const {
    const Insn store = insns_[k];
    const unsigned base = store.ra();
    auto offset = [&](std::size_t at) { return ops_[at] == Op::psq_st ? insns_[at].psq_d() : insns_[at].simm(); };
    for (std::size_t at = k + 1; at < n_; ++at) {
        const Insn i = insns_[at];
        switch (ops_[at]) {
        case Op::stb: case Op::sth: case Op::stw: case Op::stfs: case Op::stfd: case Op::psq_st:
            if (i.ra() == base && offset(at) == offset(k)) return true;
            break;
        case Op::lbz: case Op::lhz: case Op::lha: case Op::lwz:
            if (i.rd() == base) return false;
            [[fallthrough]];
        case Op::lfs: case Op::lfd: case Op::psq_l: case Op::lfsu: case Op::lfdu: case Op::psq_lu:
            if (i.ra() == base) return false;
            break;
        default:
            if (i.opcd() != 4 && i.opcd() != 59 && i.opcd() != 63) return false;   // not floating point
        }
    }
    return false;
}

void Compiler::find_io_regs() {
    if (!opt_.io_faults) return;
    for (std::size_t k = 0; k < n_; ++k) {
        const unsigned base = insns_[k].ra();
        switch (ops_[k]) {
        case Op::stb: case Op::sth: case Op::stw: case Op::stfs: case Op::stfd: case Op::psq_st:
            if (base && base != 1 && base != 2 && base != 13 && refills(k)) io_regs_ |= 1u << base;
            break;
        default: break;
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t k = 0; k < n_; ++k) {
            const Insn i = insns_[k];
            auto has = [&](unsigned r) { return ((io_regs_ >> r) & 1) != 0; };
            unsigned dst = 0;
            switch (ops_[k]) {
            case Op::addis:
                if (i.ra() == 0 ? ((i.w & 0xF800) == 0xC800) : has(i.ra())) dst = i.rd();
                break;
            case Op::addi: case Op::addic: if (i.ra() && has(i.ra())) dst = i.rd(); break;
            case Op::add: if (has(i.ra()) || has(i.rb())) dst = i.rd(); break;
            case Op::ori: case Op::oris: if (has(i.rs())) dst = i.ra(); break;
            case Op::or_: if (has(i.rs()) || has(i.rb())) dst = i.ra(); break;
            default: break;
            }
            if (dst && !has(dst)) { io_regs_ |= 1u << dst; changed = true; }
        }
    }
}

Compiler::Ref Compiler::ref_d(unsigned ra, std::int32_t d, unsigned size, bool update, bool check) {
    if (site_) {
        if (ra) a_.add(kT0, ri(V_R + ra), kT1);
        else a_.mov(kT0, kT1);
        return {kT0, opt_.zero_mem, 0, true};
    }
    std::uint32_t value;
    if (opt_.zero_mem) {
        const bool is_const = constant(ra, value);
        const bool unknown = !check && !is_const && ra != 1 && ra != 2 && ra != 13;
        if (!opt_.io_faults || is_const || update || check || d == 0)
            return {ea_d(ra, d, update), true, 0, unknown};
        const unsigned base = ri(V_R + ra);
        if (d >= 0 && d < 4096 * static_cast<std::int32_t>(size) && d % static_cast<std::int32_t>(size) == 0)
            return {base, true, d, unknown};
        if (d >= -256 && d < 256) return {base, true, d, unknown};
        if (d % static_cast<std::int32_t>(size) == 0) {
            const std::int32_t lo = d & 0xFFF;
            const std::int32_t hi = d - lo;
            a_.addsub_imm(true, hi < 0, false, kT0, base, static_cast<unsigned>(std::abs(hi)) >> 12, true);
            return {kT0, true, lo, unknown};
        }
        if (d > 0 && d < 4096) {
            a_.add_imm(kT0, base, static_cast<unsigned>(d), true);
            return {kT0, true, 0, unknown};
        }
        if (d < 0 && -d < 4096) {
            a_.sub_imm(kT0, base, static_cast<unsigned>(-d), true);
            return {kT0, true, 0, unknown};
        }
        const std::int32_t lo = d & 0xFFF;
        if (lo < 256) {
            const std::int32_t hi = d - lo;
            a_.addsub_imm(true, hi < 0, false, kT0, base, static_cast<unsigned>(std::abs(hi)) >> 12, true);
            return {kT0, true, lo, unknown};
        }
        if (lo >= 4096 - 256) {
            const std::int32_t slo = lo - 4096;
            const std::int32_t hi = d - slo;
            a_.addsub_imm(true, hi < 0, false, kT0, base, static_cast<unsigned>(std::abs(hi)) >> 12, true);
            return {kT0, true, slo, unknown};
        }
        const std::int32_t hi = d - lo;
        a_.addsub_imm(true, hi < 0, false, kT0, base, static_cast<unsigned>(std::abs(hi)) >> 12, true);
        a_.add_imm(kT0, kT0, static_cast<unsigned>(lo), true);
        return {kT0, true, 0, unknown};
    }
    if (!opt_.io_faults || constant(ra, value)) return {ea_d(ra, d, update), false, 0, false};
    const bool unknown = !check && ra != 1 && ra != 2 && ra != 13;
    if (update || check || d == 0) return {ea_d(ra, d, update), false, 0, unknown};
    const unsigned base = ri(V_R + ra);
    a_.add_uxtw(kT0, xm_, base);
    if (d >= -256 && d < 256) return {kT0, true, d, unknown};
    if (d >= 0 && d < 4096 * static_cast<std::int32_t>(size) && d % static_cast<std::int32_t>(size) == 0)
        return {kT0, true, d, unknown};
    const std::int32_t lo = d % static_cast<std::int32_t>(size) == 0 ? d & 0xFFF : 0;
    if (!lo && (d & 0xFFF)) {   // unaligned far offsets: rare
        a_.code.pop_back();
        add_imm32(kT0, base, d);
        return {kT0, false, 0, unknown};
    }
    const std::int32_t hi = d - lo;
    if (hi) a_.addsub_imm(true, hi < 0, false, kT0, kT0, static_cast<unsigned>(std::abs(hi)) >> 12, true);
    return {kT0, true, lo, unknown};
}

void Compiler::access(const Ref& r, unsigned code, bool load, bool fp, unsigned rt) {
    if (!analyzing_ && (r.host || r.unknown))
        refs_.push_back({a_.pos(), static_cast<std::uint8_t>((r.host ? a64::kHostRef : 0) | (r.unknown ? a64::kUnknownRef : 0))});
    if (!r.host) { a_.ldst_uxtw(code, load, fp, rt, xm_, r.reg); return; }
    if (r.off >= 0 && (r.off & ((1 << code) - 1)) == 0) a_.ldst_uimm(code, load, fp, rt, r.reg, static_cast<unsigned>(r.off));
    else a_.ldst_simm9(code, load, fp, rt, r.reg, r.off);
}

unsigned Compiler::ea_x(unsigned ra, unsigned rb, bool copy) {
    if (ra == 0) {
        unsigned b = ri(V_R + rb);
        if (!copy) return b;
        a_.mov(kT0, b);
        return kT0;
    }
    unsigned a = ri(V_R + ra), b = ri(V_R + rb);
    a_.add(kT0, a, b);
    return kT0;
}

// A CR-only branch with no other way in can use the preceding NZCV directly.
unsigned Compiler::branch_bit(std::size_t k) const {
    if (k >= n_ || label_pcs_.count(f_.start + 4 * static_cast<std::uint32_t>(k))) return 32;
    Op op = ops_[k];
    Insn i = insns_[k];
    if ((op == Op::bc || op == Op::bclr || op == Op::bcctr) && (i.bo() & 4) && !(i.bo() & 16))
        return i.bi();
    return 32;
}

void Compiler::set_field_from_flags(unsigned field, Cond lt, Cond gt, Cond eq, bool fp) {
    if (analyzing_) cur().from_flags = true;
    Cond c[3] = {lt, gt, eq};
    flags_ = {};
    unsigned skip = 0;
    if (!analyzing_) {
        const unsigned tested = branch_bit(k_ + 1);
        if (tested / 4 == field && tested % 4 < 3) {
            flags_ = {k_ + 1, tested, c[tested % 4]};
            if (!info_[k_ + 1].after.has_i(V_CR + tested)) skip = 1u << (tested % 4);
        } else if (fp && k_ + 2 < n_ && ops_[k_ + 1] == Op::cror &&
                   !label_pcs_.count(f_.start + 4 * static_cast<std::uint32_t>(k_ + 1))) {
            // fcmp / cror / branch for ordered <= or >=. FCMP sets C=V=1,
            // N=Z=0 on unordered, so LS and GE both exclude NaNs.
            const Insn o = insns_[k_ + 1];
            const unsigned a = o.ra(), b = o.rb(), d = o.rd();
            const unsigned bits = (1u << (a % 4)) | (1u << (b % 4));
            const VSet& after = info_[k_ + 2].after;
            if (a / 4 == field && b / 4 == field && (bits == 5 || bits == 6) && branch_bit(k_ + 2) == d &&
                !after.has_i(V_CR + a) && !after.has_i(V_CR + b) && !after.has_i(V_CR + d)) {
                flags_ = {k_ + 2, d, bits == 5 ? a64::LS : a64::GE};
                skip = bits;
            }
        }
    }
    for (unsigned b = 0; b < 4; ++b) {
        iscr_ = 0;   // compare operands are consumed; each bit is committed before the next
        unsigned v = V_CR + field * 4 + b;
        if (!analyzing_ && ((skip & (1u << b)) || !info_[k_ + 1].live_in.has_i(v))) continue;
        if (b < 3) {
            unsigned r = wi(v);
            a_.cset(r, c[b]);
            ci(v, r);
        } else if (fp) {
            unsigned r = wi(v);
            a_.cset(r, a64::VS);
            ci(v, r);
        } else if (analyzing_) {
            wi(v);
            cur().so_copies.add_i(v);
        } else {
            unsigned s = ri(V_SO);
            set_i(v, s);
        }
    }
}

void Compiler::record(unsigned reg) {
    a_.cmp_imm(reg, 0);
    set_field_from_flags(0, a64::LT, a64::GT, a64::EQ, false);
}

// With the integer result dead and just equality (and possibly SO) observed,
// test the selected bits where they were before the rotate. For a pending
// word load the mask can also absorb the byte swap.
bool Compiler::test_mask(unsigned src, unsigned dst, std::uint32_t mask, unsigned rotate) {
    if (analyzing_ || info_[k_].after.has_i(V_R + dst) || !only_eq(0)) return false;
    if (rotate) mask = (mask >> rotate) | (mask << (32 - rotate));
    const bool raw = pend_[src] == 1 && a_.logic_imm(false, 3, a64::ZR, static_cast<unsigned>(ireg_[V_R + src]),
                                                     __builtin_bswap32(mask));
    if (!raw) {
        const unsigned r = ri(V_R + src);
        if (mask == 0xFFFFFFFFu) a_.cmp_imm(r, 0);
        else logic_imm32(3, a64::ZR, r, mask);
    }
    set_field_from_flags(0, a64::LT, a64::GT, a64::EQ, false);
    return true;
}

void Compiler::record_fp() {
    a_.ldrw(kT1, xc_, offsetof(gc_ctx, fpscr));
    for (unsigned b = 0; b < 4; ++b) {
        unsigned v = V_CR + 4 + b;
        unsigned r = wi(v);
        a_.ubfx(r, kT1, 31 - b, 1);
        ci(v, r);
    }
}

bool Compiler::only_eq(unsigned field) const {
    if (analyzing_) return false;
    const unsigned bit = branch_bit(k_ + 1);
    if (bit / 4 == field && bit % 4 < 2) return false;
    const VSet& live = info_[k_ + 1].live_in;
    return !live.has_i(V_CR + field * 4) && !live.has_i(V_CR + field * 4 + 1);
}

// The rest of addic(.) once its sum is in r and the carry in the flags.
void Compiler::finish_carry(unsigned v, unsigned r, bool rc) {
    const unsigned c = wi(V_CA);
    a_.cset(c, a64::HS);
    ci(V_CA, c);
    ci(v, r);
    if (!rc) return;
    iscr_ = 0;
    record(ri(v));
}

// An instruction a later link rewrites: translated as usual, except that its immediate is read
// from guest memory each time.
void Compiler::emit_site(std::uint32_t pc, Insn i) {
    const Op op = gcr::decode(i);
    const unsigned d = i.rd(), a = i.ra();
    a_.mov32(kT1, pc + 2);
    access({kT1, opt_.zero_mem, 0, false}, 1, true, false, kT1);
    a_.rev16(kT1, kT1);
    if (op != Op::ori) a_.sxth(kT1, kT1);
    site_ = true;
    switch (op) {
    case Op::addi: case Op::addis: {
        const unsigned x = a ? ri(V_R + a) : unsigned(a64::ZR), r = wi(V_R + d);
        a_.addsub_reg(false, false, false, r, x, kT1, 0, op == Op::addis ? 16 : 0);
        ci(V_R + d, r);
        break;
    }
    case Op::addic: case Op::addic_rc: {
        const unsigned x = ri(V_R + a), r = wi(V_R + d);
        a_.adds(r, x, kT1);
        finish_carry(V_R + d, r, op == Op::addic_rc);
        break;
    }
    case Op::ori: case Op::oris: {
        const unsigned x = ri(V_R + i.rs()), r = wi(V_R + a);
        a_.orr(r, x, kT1, 0, op == Op::oris ? 16 : 0);
        ci(V_R + a, r);
        break;
    }
    case Op::lwz: case Op::lwzu: case Op::lbz: case Op::lbzu: case Op::lhz: case Op::lhzu: case Op::lha: case Op::lhau:
        emit_load(i, op);
        break;
    case Op::stw: case Op::stwu: case Op::stb: case Op::stbu: case Op::sth: case Op::sthu: emit_store(i, op); break;
    case Op::lfs: case Op::lfsu: case Op::lfd: case Op::lfdu: emit_fload(i, op); break;
    case Op::stfs: case Op::stfsu: case Op::stfd: case Op::stfdu: emit_fstore(i, op); break;
    default: emit_runtime_call(I_ILLEGAL, pc, i.w); break;
    }
    site_ = false;
}

void Compiler::emit_runtime_call(Import fn, std::uint32_t pc, std::uint32_t word) {
    VSet keep = keep_set();
    save(keep);
    a_.movx(0, xc_);
    a_.mov32(1, pc);
    a_.mov32(2, word);
    call_import(fn);
    restore(keep);
}

void Compiler::emit_load(Insn i, Op op) {
    unsigned size = 4;
    bool sign = false, brev = false, update = false, indexed = false;
    switch (op) {
    case Op::lwz: break;
    case Op::lwzu: update = true; break;
    case Op::lwzx: case Op::lwarx: indexed = true; break;
    case Op::lwzux: indexed = update = true; break;
    case Op::lbz: size = 1; break;
    case Op::lbzu: size = 1; update = true; break;
    case Op::lbzx: size = 1; indexed = true; break;
    case Op::lbzux: size = 1; indexed = update = true; break;
    case Op::lhz: size = 2; break;
    case Op::lhzu: size = 2; update = true; break;
    case Op::lhzx: size = 2; indexed = true; break;
    case Op::lhzux: size = 2; indexed = update = true; break;
    case Op::lha: size = 2; sign = true; break;
    case Op::lhau: size = 2; sign = update = true; break;
    case Op::lhax: size = 2; sign = indexed = true; break;
    case Op::lhaux: size = 2; sign = indexed = update = true; break;
    case Op::lwbrx: brev = indexed = true; break;
    case Op::lhbrx: size = 2; brev = indexed = true; break;
    default: break;
    }
    unsigned d = i.rd(), a = i.ra();
    bool check = needs_io_check(a, indexed, i.simm(), i.rb());
    const Ref at = indexed ? ref_x(a, i.rb(), update, check) : ref_d(a, i.simm(), size, update, check);
    const unsigned ea = at.reg;
    int cold_label = new_label(), cont = new_label();
    if (check) io_check(ea, cold_label);
    unsigned code = size == 4 ? 2 : size == 2 ? 1 : 0;
    unsigned dst = wi(V_R + d);
    access(at, code, true, false, dst);
    const bool defer = !analyzing_ && !brev && size >= 2 && ireg_[V_R + d] >= 0 && !(update && a == d);
    if (defer) {
        pend_[d] = size == 4 ? 1 : sign ? 3 : 2;
    } else {
        if (size == 4 && !brev) a_.rev(dst, dst);
        if (size == 2) {
            if (!brev) a_.rev16(dst, dst);
            if (sign) a_.sxth(dst, dst);
        }
    }
    ci(V_R + d, dst);
    if (update) set_i(V_R + a, ea);
    bind(cont);
    if (!check) return;
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        bind(cold_label);
        if (ea != kT0) a_.mov(kT0, ea);
        if (update) set_i(V_R + a, kT0);
        VSet keep = keep_set();
        save(keep);
        a_.mov(0, kT0);
        call_import(size == 4 ? I_IO_R32 : size == 2 ? I_IO_R16 : I_IO_R8);
        a_.mov(kT1, 0);
        restore(keep);
        if (size == 2) a_.ubfx(kT1, kT1, 0, 16);
        if (size == 1) a_.ubfx(kT1, kT1, 0, 8);
        if (brev && size == 4) a_.rev(kT1, kT1);
        if (brev && size == 2) a_.rev16(kT1, kT1);
        if (sign) a_.sxth(kT1, kT1);
        if (!(update && a == d)) set_i(V_R + d, kT1);
        jmp(cont);
    });
}

void Compiler::emit_store(Insn i, Op op) {
    unsigned size = 4;
    bool brev = false, update = false, indexed = false;
    switch (op) {
    case Op::stw: break;
    case Op::stwu: update = true; break;
    case Op::stwx: case Op::stwcx: indexed = true; break;
    case Op::stwux: indexed = update = true; break;
    case Op::stb: size = 1; break;
    case Op::stbu: size = 1; update = true; break;
    case Op::stbx: size = 1; indexed = true; break;
    case Op::stbux: size = 1; indexed = update = true; break;
    case Op::sth: size = 2; break;
    case Op::sthu: size = 2; update = true; break;
    case Op::sthx: size = 2; indexed = true; break;
    case Op::sthux: size = 2; indexed = update = true; break;
    case Op::stwbrx: brev = indexed = true; break;
    case Op::sthbrx: size = 2; brev = indexed = true; break;
    default: break;
    }
    unsigned s = i.rs(), a = i.ra();
    std::uint32_t kv = 0;
    const bool zero = known_reg(s, kv) && (size == 4 ? kv == 0 : size == 2 ? (kv & 0xFFFFu) == 0 : (kv & 0xFFu) == 0);
    if (!indexed && !update && !brev && op != Op::stwcx && fifo_address(a, i.simm())) {
        const unsigned kind = analyzing_ || zero ? 0u : pend_[s];
        const bool raw = !zero && ((size == 4 && kind == 1) || (size == 2 && kind >= 2));
        unsigned val = zero ? a64::ZR : raw ? static_cast<unsigned>(ireg_[V_R + s]) : ri(V_R + s);
        if (analyzing_) { cur().saves = true; return; }   // gather_inline can call gc_gather_burst
        if (!zero) a_.mov(kT1, val);
        gather_inline(size, [this, size, raw, zero](unsigned at) {
            if (zero) {
                a_.ldst_uimm(size == 4 ? 2 : size == 2 ? 1 : 0, false, false, a64::ZR, at, 0);
                return;
            }
            const unsigned v = kScrI[3];
            if (size == 4) { if (raw) a_.strw(kT1, at, 0); else { a_.rev(v, kT1); a_.strw(v, at, 0); } }
            else if (size == 2) { if (!raw) a_.rev16(kT1, kT1); a_.ldst_uimm(1, false, false, kT1, at, 0); }
            else a_.ldst_uimm(0, false, false, kT1, at, 0);
        });
        return;
    }
    bool check = needs_io_check(a, indexed, i.simm(), i.rb());
    const Ref at = indexed ? ref_x(a, i.rb(), update, check) : ref_d(a, i.simm(), size, update, check);
    const unsigned ea = at.reg;
    // A value still holding the bytes as loaded is stored as it is (both swaps cancel).
    const unsigned kind = analyzing_ || zero || brev || op == Op::stwcx ? 0u : pend_[s];
    const bool raw = !zero && ((size == 4 && kind == 1) || (size == 2 && kind >= 2));
    unsigned val = zero ? a64::ZR : raw ? static_cast<unsigned>(ireg_[V_R + s]) : ri(V_R + s);
    int cold_label = new_label(), cont = new_label();
    if (check) io_check(ea, cold_label);
    unsigned out = val;
    if (!zero && size == 4 && !brev && !raw) { a_.rev(kT1, val); out = kT1; }
    if (!zero && size == 2 && !brev && !raw) { a_.rev16(kT1, val); out = kT1; }
    unsigned code = size == 4 ? 2 : size == 2 ? 1 : 0;
    access(at, code, false, false, out);
    if (update) set_i(V_R + a, ea);
    bind(cont);
    if (op == Op::stwcx) {
        for (unsigned b = 0; b < 3; ++b) {
            iscr_ = 0;
            unsigned v = V_CR + b;
            unsigned r = wi(v);
            a_.movz(r, b == 2 ? 1 : 0);
            ci(v, r);
        }
        iscr_ = 0;
        set_i(V_CR + 3, ri(V_SO));
    }
    if (!check) return;
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        bind(cold_label);
        if (zero) {
            a_.movz(kT1, 0);
        } else {
            a_.mov(kT1, val);
            if (raw) { if (size == 4) a_.rev(kT1, kT1); else a_.rev16(kT1, kT1); }
            if (brev && size == 4) a_.rev(kT1, kT1);
            if (brev && size == 2) a_.rev16(kT1, kT1);
            if (size == 2) a_.ubfx(kT1, kT1, 0, 16);
            if (size == 1) a_.ubfx(kT1, kT1, 0, 8);
        }
        if (ea != kT0) a_.mov(kT0, ea);
        if (update) set_i(V_R + a, kT0);
        int io = new_label();
        gather_append(size, [this, size](unsigned at) {
            const unsigned v = kScrI[3];
            if (size == 4) { a_.rev(v, kT1); a_.strw(v, at, 0); }
            else if (size == 2) { a_.rev16(v, kT1); a_.ldst_uimm(1, false, false, v, at, 0); }
            else a_.ldst_uimm(0, false, false, kT1, at, 0);
        }, io, cont);
        bind(io);
        VSet keep = keep_set();
        save(keep);
        a_.mov(0, kT0);
        a_.mov(1, kT1);
        call_import(size == 4 ? I_IO_W32 : size == 2 ? I_IO_W16 : I_IO_W8);
        restore(keep);
        jmp(cont);
    });
}

// lmw/stmw: stack and small-data bases never address hardware registers; other bases are
// checked once and a hardware address is reported as an illegal access.
void Compiler::emit_lmw(std::uint32_t pc, Insn i, bool load) {
    unsigned d = i.rd(), a = i.ra();
    unsigned ea = ea_d(a, i.simm(), true);
    int bad = new_label();
    bool check = needs_io_check(a, false, i.simm());
    if (check) io_check(ea, bad);
    if (!opt_.zero_mem) a_.add_uxtw(kT0, xm_, ea);
    const std::uint8_t rk = static_cast<std::uint8_t>(a64::kHostRef | (!check && a != 1 && a != 2 && a != 13 ? a64::kUnknownRef : 0));
    auto note_lmw = [&] {
        if (opt_.zero_mem && !analyzing_) refs_.push_back({a_.pos(), rk});
    };
    for (unsigned r = d; r < 32; r += 2) {
        iscr_ = 0;
        unsigned off = (r - d) * 4;
        bool pair = r + 1 < 32;
        if (load) {
            unsigned x = wi(V_R + r);
            unsigned y = pair ? wi(V_R + r + 1) : 0;
            if (pair && x != y) { note_lmw(); a_.ldstp(2, true, false, 2, x, y, kT0, static_cast<int>(off)); }
            else { note_lmw(); a_.ldrw(x, kT0, off); if (pair) { note_lmw(); a_.ldrw(y, kT0, off + 4); } }
            a_.rev(x, x);
            ci(V_R + r, x);
            if (pair) { a_.rev(y, y); ci(V_R + r + 1, y); }
        } else {
            unsigned x = ri(V_R + r);
            a_.rev(kT1, x);
            if (pair) {
                unsigned y = ri(V_R + r + 1);
                a_.rev(14, y);
                note_lmw();
                a_.ldstp(2, false, false, 2, kT1, 14, kT0, static_cast<int>(off));
            } else {
                note_lmw();
                a_.strw(kT1, kT0, off);
            }
        }
    }
    if (!check) return;
    std::size_t k = k_;
    std::uint32_t word = i.w;
    cold([=] {
        k_ = k;
        bind(bad);
        emit_runtime_call(I_ILLEGAL, pc, word);
    });
}

void Compiler::emit_string(Insn i, bool load) {
    unsigned d = i.rd(), a = i.ra(), nb = i.rb() ? i.rb() : 32;
    // Byte by byte (rare instructions); the base stays in kT0 and is re-read after calls.
    auto base = [&] {
        if (a) a_.mov(kT0, ri(V_R + a));
        else a_.movz(kT0, 0);
    };
    base();
    for (unsigned k = 0; k < nb; ++k) {
        unsigned r = (d + k / 4) % 32, shift = 24 - 8 * (k % 4);
        iscr_ = 0;
        int cold_label = new_label(), cont = new_label();
        if (!load) a_.lsr_imm(15, ri(V_R + r), shift);
        add_imm32(kT1, kT0, static_cast<std::int32_t>(k));
        io_check(kT1, cold_label, 14);
        if (opt_.zero_mem) {
            if (!analyzing_) refs_.push_back({a_.pos(), a64::kHostRef});
            a_.ldst_uimm(0, load, false, 15, kT1, 0);
        } else {
            a_.ldst_uxtw(0, load, false, 15, xm_, kT1);
        }
        bind(cont);
        if (load) {
            iscr_ = 0;
            unsigned dst = wi(V_R + r);
            if (k % 4 == 0) {
                a_.lsl_imm(dst, 15, shift);
            } else {
                unsigned prev = ri(V_R + r);
                a_.orr(dst, prev, 15, 0, shift);
            }
            ci(V_R + r, dst);
        }
        std::size_t kk = k_;
        cold([=] {
            k_ = kk;
            iscr_ = 0;
            bind(cold_label);
            VSet keep = keep_set();
            save(keep);
            a_.mov(0, kT1);
            if (load) {
                call_import(I_IO_R8);
                a_.ubfx(15, 0, 0, 8);
            } else {
                a_.ubfx(1, 15, 0, 8);
                call_import(I_IO_W8);
            }
            restore(keep);
            if (a) a_.mov(kT0, ri(V_R + a));
            else a_.movz(kT0, 0);
            jmp(cont);
        });
    }
}

// An lfd from a stack slot that the two latest word stores in its block filled, with both
// stored registers unchanged since (CodeWarrior's int-to-float conversion stores
// 0x43300000:x and loads them as a double; the Cortex-A53 cannot forward two word stores to
// one doubleword load). Between them only pure instructions, loads, and stack stores outside
// the slot. Scans the scheduled order; labels are positions.
bool Compiler::stacked_double(std::int32_t d, unsigned& hi, unsigned& lo) const {
    auto label = [this](std::size_t at) { return label_pcs_.count(f_.start + 4 * static_cast<std::uint32_t>(at)) != 0; };
    if (label(k_)) return false;
    bool have_hi = false, have_lo = false;
    VSet changed;
    for (std::size_t j = k_; j-- > 0 && k_ - j <= 24;) {
        const Op op = ops_[j];
        const Insn x = insns_[j];
        unsigned size = 0;
        switch (op) {
        case Op::stw: case Op::stfs: size = 4; break;
        case Op::sth: size = 2; break;
        case Op::stb: size = 1; break;
        case Op::stfd: size = 8; break;
        default: break;
        }
        bool loads = false;
        switch (op) {
        case Op::lwz: case Op::lwzx: case Op::lbz: case Op::lbzx: case Op::lhz: case Op::lhzx: case Op::lha: case Op::lhax:
        case Op::lfs: case Op::lfsx: case Op::lfd: case Op::lfdx:
            loads = true;
            break;
        default: break;
        }
        if (size && x.ra() == 1) {
            const std::int32_t at = x.simm();
            if (op == Op::stw && (at == d || at == d + 4)) {
                bool& have = at == d ? have_hi : have_lo;
                if (!have) {
                    if (changed.has_i(V_R + x.rs())) return false;
                    (at == d ? hi : lo) = x.rs();
                    have = true;
                }
            } else if (at < d + 8 && at + static_cast<std::int32_t>(size) > d) {
                return false;
            }
        } else if (!loads && !pure(op, x)) {
            return false;
        }
        changed = changed | info_[j].defs;
        if (changed.has_i(V_R + 1)) return false;
        if (have_hi && have_lo) return true;
        if (label(j)) return false;
    }
    return false;
}

void Compiler::emit_fload(Insn i, Op op) {
    if (op == Op::lfd) {
        unsigned hi = 0, lo = 0;
        if (!site_ && i.ra() == 1 && stacked_double(i.simm(), hi, lo)) {
            const unsigned h = ri(V_R + hi, kT0), l = ri(V_R + lo, kT1);
            unsigned fd = wf(V_F + i.rd(), 31);
            if (analyzing_) return;
            a_.mov(kT1, l);
            a_.logic_reg(true, 1, false, kT1, kT1, h, 0, 32);
            a_.fmov_to_d(fd, kT1);
            cf(V_F + i.rd(), fd);
            return;
        }
    }
    bool indexed = op == Op::lfsx || op == Op::lfsux || op == Op::lfdx || op == Op::lfdux;
    bool update = op == Op::lfsu || op == Op::lfsux || op == Op::lfdu || op == Op::lfdux;
    bool single = op == Op::lfs || op == Op::lfsu || op == Op::lfsx || op == Op::lfsux;
    unsigned d = i.rd(), a = i.ra();
    bool check = needs_io_check(a, indexed, i.simm(), i.rb());
    const Ref at = indexed ? ref_x(a, i.rb(), update, check) : ref_d(a, i.simm(), single ? 4 : 8, update, check);
    const unsigned ea = at.reg;
    int cold_label = new_label(), conv = new_label();
    if (check) io_check(ea, cold_label);
    if (single) {
        unsigned fd = wf(V_F + d, 31);
        access(at, 2, true, true, fd);
        a_.rev32_8b(fd, fd);
        cf(V_F + d, fd);
        if (analyzing_ || info_[k_].after.has_f(V_P + d)) {
            unsigned pd = wf(V_P + d, 30);
            a_.fcvt_ds(pd, fd);
            cf(V_P + d, pd);
        }
        if (update) set_i(V_R + a, ea);
        bind(conv);
    } else {
        unsigned fd = wf(V_F + d, 31);
        access(at, 3, true, true, fd);
        a_.rev64_8b(fd, fd);
        cf(V_F + d, fd);
        if (update) set_i(V_R + a, ea);
        bind(conv);
    }
    if (!check) return;
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        iscr_ = fscr_ = 0;
        bind(cold_label);
        if (ea != kT0) a_.mov(kT0, ea);
        if (update) set_i(V_R + a, kT0);
        VSet keep = keep_set();
        save(keep);
        a_.mov(0, kT0);
        call_import(single ? I_IO_R32 : I_IO_R64);
        a_.movx(kT1, 0);
        restore(keep);
        if (single) {
            a_.fmov_to_s(31, kT1);
            set_f(V_F + d, 31);
            if (analyzing_ || info_[k_].after.has_f(V_P + d)) {
                a_.fcvt_ds(30, 31);
                set_f(V_P + d, 30);
            }
        } else {
            a_.fmov_to_d(31, kT1);
            set_f(V_F + d, 31);
        }
        jmp(conv);
    });
}

void Compiler::emit_fstore(Insn i, Op op) {
    bool indexed = op == Op::stfsx || op == Op::stfsux || op == Op::stfdx || op == Op::stfdux || op == Op::stfiwx;
    bool update = op == Op::stfsu || op == Op::stfsux || op == Op::stfdu || op == Op::stfdux;
    bool single = op == Op::stfs || op == Op::stfsu || op == Op::stfsx || op == Op::stfsux;
    bool word = single || op == Op::stfiwx;
    unsigned s = i.rs(), a = i.ra();
    if (!indexed && !update && op != Op::stfiwx && fifo_address(a, i.simm())) {
        unsigned fs = single ? rf(V_F + s) : rf_d(V_F + s, 31);
        if (analyzing_) { cur().saves = true; return; }   // gather_inline can call gc_gather_burst
        if (single) {
            if (is_s(s)) {
                a_.rev32_8b(31, fs);
            } else {
                a_.fcvt_sd(31, fs);
                a_.rev32_8b(31, 31);
            }
        } else {
            a_.rev64_8b(31, fs);
        }
        gather_inline(single ? 4 : 8, [this, single](unsigned at) {
            a_.ldst_uimm(single ? 2 : 3, false, true, 31, at, 0);
        });
        return;
    }
    bool check = needs_io_check(a, indexed, i.simm(), i.rb());
    const Ref at = indexed ? ref_x(a, i.rb(), update, check) : ref_d(a, i.simm(), word ? 4 : 8, update, check);
    const unsigned ea = at.reg;
    int cold_label = new_label(), cont = new_label();
    if (check) io_check(ea, cold_label);
    if (single) {
        unsigned fs = rf(V_F + s);
        if (is_s(s)) {
            a_.rev32_8b(31, fs);
        } else {
            a_.fcvt_sd(31, fs);
            a_.rev32_8b(31, 31);
        }
        access(at, 2, false, true, 31);
    } else if (word) {
        unsigned fs = rf_d(V_F + s, 31);
        a_.rev32_8b(31, fs);
        access(at, 2, false, true, 31);
    } else {
        unsigned fs = rf_d(V_F + s, 31);
        a_.rev64_8b(31, fs);
        access(at, 3, false, true, 31);
    }
    if (update) set_i(V_R + a, ea);
    bind(cont);
    if (!check) return;
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        iscr_ = fscr_ = 0;
        bind(cold_label);
        if (ea != kT0) a_.mov(kT0, ea);
        if (update) set_i(V_R + a, kT0);
        if (single) {
            unsigned x = rf(V_F + s, 31);
            if (!is_s(s)) { a_.fcvt_sd(31, x); x = 31; }
            a_.fmov_from_s(kT1, x);
        } else {
            unsigned x = rf_d(V_F + s, 31);
            a_.fmov_from_d(kT1, x);
            if (op == Op::stfiwx) a_.mov(kT1, kT1);
        }
        int io = new_label();
        gather_append(word ? 4 : 8, [this, word](unsigned at) {
            const unsigned v = kScrI[3];
            if (word) { a_.rev(v, kT1); a_.strw(v, at, 0); }
            else { a_.rev64(v, kT1); a_.ldst_uimm(3, false, false, v, at, 0); }
        }, io, cont);
        bind(io);
        VSet keep = keep_set();
        save(keep);
        a_.mov(0, kT0);
        a_.movx(1, kT1);
        call_import(word ? I_IO_W32 : I_IO_W64);
        restore(keep);
        jmp(cont);
    });
}

// In a cold hardware-register path with the address in kT0: a store to the write-gather
// pipe (0xCC008000) appends its bytes to gc_gp; store writes the size bytes at the address
// in its register. A full batch goes to gc_gather_burst, which keeps the bytes past its
// last complete burst. Other addresses continue at other.
void Compiler::gather_append(unsigned size, const std::function<void(unsigned at)>& store, int other, int cont) {
    const unsigned gp = opt_.zero_mem ? kXM : kScrI[0], fill = kScrI[1], at = kScrI[2];
    a_.movz(fill, 0x8000);
    a_.movk(fill, 0xCC00, 1);
    a_.cmp(kT0, fill);
    jcc(a64::NE, other);
    if (!opt_.zero_mem) load_import(gp, "gc_gp");
    a_.ldrw(fill, gp, offsetof(gc_gather, fill));
    a_.add_uxtw(at, gp, fill);
    store(at);
    a_.add_imm(fill, fill, size);
    a_.strw(fill, gp, offsetof(gc_gather, fill));
    a_.cmp_imm(fill, GC_GATHER_BATCH);
    jcc(a64::LO, cont);
    VSet keep = keep_set();
    save(keep);
    call_import("gc_gather_burst");
    restore(keep);
    jmp(cont);
}

// A store whose address is known to be the write-gather pipe appends in line; store writes
// the size bytes at the address in its register (any of kScrI[3], kT0, kT1 hold the value).
void Compiler::gather_inline(unsigned size, const std::function<void(unsigned at)>& store) {
    const unsigned gp = opt_.zero_mem ? kXM : kScrI[0], fill = kScrI[1], at = kScrI[2];
    if (!opt_.zero_mem) load_import(gp, "gc_gp");
    a_.ldrw(fill, gp, offsetof(gc_gather, fill));
    a_.add_uxtw(at, gp, fill);
    store(at);
    a_.add_imm(fill, fill, size);
    a_.strw(fill, gp, offsetof(gc_gather, fill));
    a_.cmp_imm(fill, GC_GATHER_BATCH);
    int burst = new_label(), cont = new_label();
    jcc(a64::HS, burst);
    bind(cont);
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        bind(burst);
        VSet keep = keep_set();
        save(keep);
        call_import("gc_gather_burst");
        restore(keep);
        jmp(cont);
    });
}

void Compiler::emit_psq(Insn i, Op op) {
    bool load = op == Op::psq_l || op == Op::psq_lu || op == Op::psq_lx || op == Op::psq_lux;
    bool indexed = op == Op::psq_lx || op == Op::psq_lux || op == Op::psq_stx || op == Op::psq_stux;
    bool update = op == Op::psq_lu || op == Op::psq_lux || op == Op::psq_stu || op == Op::psq_stux;
    unsigned w = indexed ? i.psqx_w() : i.psq_w(), q = indexed ? i.psqx_i() : i.psq_i();
    unsigned d = i.rd(), a = i.ra();
    bool check = needs_io_check(a, indexed, indexed ? 0 : i.psq_d(), i.rb());
    const bool packed = !analyzing_ && k_ && k_ == packed_store_;
    unsigned f0 = 0, f1 = 0;
    if (!load) {
        f0 = w ? rf(V_F + d, 30) : rf_d(V_F + d, 30);
        if (!w && !packed) f1 = rf(V_P + d, 31);
    }
    const Ref at = indexed ? ref_x(a, i.rb(), update, check) : ref_d(a, i.psq_d(), w ? 4 : 8, update, check);
    int generic = new_label(), cont = new_label();
    // Only the float format is handled inline; others go through the runtime's helper.
    // GQR0 always holds it (mtspr GQR0 checks).
    if (q != 0) {
        a_.ldrw(kT1, xc_, offsetof(gc_ctx, gqr) + 4 * q);
        a_.tst_imm(kT1, load ? 0x70000u : 0x7u);
        jcc(a64::NE, generic);
    }
    if (check) io_check(at.reg, generic);
    if (update) set_i(V_R + a, at.reg);
    // Both halves move as one 64-bit vector: byte swap per word, then convert per lane.
    if (load) {
        if (w) {
            unsigned fd = wf(V_F + d, 30);
            access(at, 2, true, true, fd);
            a_.rev32_8b(fd, fd);
            cf(V_F + d, fd);
            if (analyzing_ || info_[k_].after.has_f(V_P + d)) {
                unsigned pd = wf(V_P + d, 31);
                a_.fmov_imm(pd, 0x70);
                cf(V_P + d, pd);
            }
        } else {
            if (analyzing_ || info_[k_].after.has_f(V_P + d)) {
                unsigned fd = wf(V_F + d, 30);
                access(at, 3, true, true, fd);
                a_.rev32_8b(fd, fd);
                a_.fcvtl_2d(fd, fd);
                // An adjacent store can use the converted pair as-is. Require
                // a register home, a single incoming path and no helper on
                // either access. Keep both conversions even for a plain copy.
                bool split = true;
                if (!analyzing_ && !site_ && op == Op::psq_l && !q && !check && freg_[V_F + d] >= 0 &&
                    k_ + 1 < n_ && ops_[k_ + 1] == Op::psq_st && !site(pcs_[k_ + 1]) &&
                    !label_pcs_.count(f_.start + 4 * static_cast<std::uint32_t>(k_ + 1))) {
                    const Insn next = insns_[k_ + 1];
                    if (next.rs() == d && !next.psq_w() && !next.psq_i() &&
                        !needs_io_check(next.ra(), false, next.psq_d())) {
                        packed_store_ = k_ + 1;
                        split = info_[k_ + 1].after.has_f(V_P + d);
                    }
                }
                if (split) {
                    unsigned pd = wf(V_P + d, 31);
                    a_.dup_d1(pd, fd);
                    cf(V_P + d, pd);
                }
                cf(V_F + d, fd);
            } else {
                unsigned fd = wf(V_F + d, 30);
                access(at, 3, true, true, fd);
                a_.rev32_8b(fd, fd);
                cf(V_F + d, fd);
            }
        }
    } else if (w) {
        if (is_s(d)) {
            a_.rev32_8b(29, f0);
        } else {
            a_.fcvt_sd(29, f0);
            a_.rev32_8b(29, 29);
        }
        access(at, 2, false, true, 29);
    } else {
        if (!packed) a_.zip1_2d(29, f0, f1);
        a_.fcvtn_2s(29, packed ? f0 : 29);
        a_.rev32_8b(29, 29);
        access(at, 3, false, true, 29);
    }
    if (!q && !check) return;   // neither test above can reach the generic path
    bind(cont);
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        iscr_ = fscr_ = 0;
        bind(generic);
        if (!indexed && (at.off || (at.host && !opt_.zero_mem))) {
            if (a) add_imm32(kT0, ri(V_R + a), i.psq_d());
            else a_.mov32(kT0, static_cast<std::uint32_t>(i.psq_d()));
        } else if (at.reg != kT0) {
            a_.mov(kT0, at.reg);
        }
        if (update) set_i(V_R + a, kT0);
        VSet keep = keep_set();
        if (!load) {
            unsigned x0 = rf_d(V_F + d, 30);
            a_.fmov(30, x0);
            if (!w) { unsigned x1 = rf(V_P + d, 31); a_.fmov(31, x1); }
            // Float quantization to the write-gather pipe (GX matrix and vertex uploads).
            int io = new_label();
            a_.ldrw(kScrI[3], xc_, offsetof(gc_ctx, gqr) + 4 * q);
            a_.tst_imm(kScrI[3], 0x7u);
            jcc(a64::NE, io);
            gather_append(w ? 4 : 8, [this, w](unsigned at) {
                const unsigned v = kScrI[3];
                a_.fcvt_sd(29, 30);
                a_.fmov_from_s(v, 29);
                a_.rev(v, v);
                a_.strw(v, at, 0);
                if (!w) {
                    a_.fcvt_sd(29, 31);
                    a_.fmov_from_s(v, 29);
                    a_.rev(v, v);
                    a_.strw(v, at, 4);
                }
            }, io, cont);
            bind(io);
        }
        save(keep);
        a_.mov(1, kT0);
        a_.movx(0, xc_);
        a_.movz(2, w);
        a_.movz(3, q);
        if (load) {
            call_import(I_PSQ_L);
            if (w || !info_[k_].after.has_f(V_P + d)) a_.fcvt_sd(30, 0);
            else a_.fmov(30, 0);
            a_.fmov(31, 1);
            restore(keep);
            set_f(V_F + d, 30);
            if (analyzing_ || info_[k_].after.has_f(V_P + d)) set_f(V_P + d, 31);
        } else {
            a_.fmov(0, 30);
            a_.fmov(1, w ? 30 : 31);
            call_import(I_PSQ_ST);
            restore(keep);
        }
        jmp(cont);
    });
}

void Compiler::emit_arith(Insn i, Op op) {
    unsigned d = i.rd(), a = i.ra(), b = i.rb();
    bool oe = i.oe();
    // Sets C from XER[CA] (C = CA because CA is 0 or 1).
    auto carry_in = [&] { unsigned c = ri(V_CA); a_.cmp_imm(c, 1); };
    auto carry_out = [&] { unsigned c = wi(V_CA); a_.cset(c, a64::HS); ci(V_CA, c); };
    auto overflow = [&] {
        unsigned o = wi(V_OV);
        a_.cset(o, a64::VS);
        ci(V_OV, o);
        sticky_overflow();
    };
    auto minus_one = [&] { a_.movn(kT1, 0); return kT1; };
    switch (op) {
    case Op::add: case Op::addc: case Op::adde: case Op::addze: case Op::addme:
    case Op::subf: case Op::subfc: case Op::subfe: case Op::subfze: case Op::subfme: {
        bool sets_ca = op != Op::add && op != Op::subf;
        bool flags = sets_ca || oe;
        unsigned x = ri(V_R + a);
        unsigned y = 0;
        bool uses_b = op == Op::add || op == Op::addc || op == Op::adde || op == Op::subf || op == Op::subfc || op == Op::subfe;
        if (uses_b) y = ri(V_R + b);
        if (op == Op::adde || op == Op::addze || op == Op::addme || op == Op::subfe || op == Op::subfze || op == Op::subfme)
            carry_in();
        unsigned r = wi(V_R + d);
        switch (op) {
        case Op::add: a_.addsub_reg(false, false, flags, r, x, y); break;
        case Op::addc: a_.addsub_reg(false, false, true, r, x, y); break;
        case Op::adde: a_.adc(r, x, y, true); break;
        case Op::addze: a_.adc(r, x, a64::ZR, true); break;
        case Op::addme: a_.adc(r, x, minus_one(), true); break;
        case Op::subf: a_.addsub_reg(false, true, flags, r, y, x); break;
        case Op::subfc: a_.addsub_reg(false, true, true, r, y, x); break;
        case Op::subfe: a_.sbc(r, y, x, true); break;
        case Op::subfze: a_.sbc(r, a64::ZR, x, true); break;
        case Op::subfme: a_.sbc(r, minus_one(), x, true); break;
        default: break;
        }
        // The write-back does not change NZCV; CA and OV are read from the flags after it.
        ci(V_R + d, r);
        iscr_ = 0;
        if (sets_ca) carry_out();
        iscr_ = 0;
        if (oe) overflow();
        break;
    }
    case Op::neg: {
        unsigned x = ri(V_R + a);
        if (oe) {
            a_.mov32(kT1, 0x80000000u);
            a_.cmp(x, kT1);
            a_.cset(kT0, a64::EQ);
        }
        a_.neg(kT1, x);
        set_i(V_R + d, kT1);
        if (oe) { iscr_ = 0; set_i(V_OV, kT0); sticky_overflow(); }
        break;
    }
    case Op::mullw: {
        unsigned x = ri(V_R + a), y = ri(V_R + b);
        if (oe) {
            a_.smull(kT1, x, y);
            a_.cmp_sxtw(kT1, kT1);
            a_.cset(kT0, a64::NE);
            a_.mul(kT1, x, y);
            set_i(V_R + d, kT1);
            iscr_ = 0;
            set_i(V_OV, kT0);
            sticky_overflow();
            break;
        }
        unsigned r = wi(V_R + d);
        a_.mul(r, x, y);
        ci(V_R + d, r);
        break;
    }
    case Op::mulhw: case Op::mulhwu: {
        unsigned x = ri(V_R + a), y = ri(V_R + b);
        unsigned r = wi(V_R + d);
        if (op == Op::mulhw) a_.smull(r, x, y);
        else a_.umull(r, x, y);
        a_.lsr_imm(r, r, 32, true);
        ci(V_R + d, r);
        break;
    }
    case Op::divw: {
        unsigned x = ri(V_R + a), y = ri(V_R + b);
        // gc_divw: division by zero and INT_MIN / -1 give x < 0 ? -1 : 0.
        int special = new_label(), done = new_label();
        if (oe) {
            a_.mov32(kT1, 0x80000000u);
            a_.cmp(x, kT1);
            a_.ccmn_imm(y, 1, 0, a64::EQ);
            a_.cset(kT0, a64::EQ);
            a_.cmp_imm(y, 0);
            a_.csinc(kT0, kT0, a64::ZR, a64::NE);
        }
        jz(y, special, false);
        a_.mov32(kT1, 0x80000000u);
        a_.cmp(x, kT1);
        a_.ccmn_imm(y, 1, 0, a64::EQ);
        jcc(a64::EQ, special);
        a_.sdiv(kT1, x, y);
        jmp(done);
        bind(special);
        a_.asr_imm(kT1, x, 31);
        bind(done);
        set_i(V_R + d, kT1);
        if (oe) { iscr_ = 0; set_i(V_OV, kT0); sticky_overflow(); }
        break;
    }
    case Op::divwu: {
        unsigned x = ri(V_R + a), y = ri(V_R + b);
        if (oe) {
            a_.cmp_imm(y, 0);
            a_.cset(kT0, a64::EQ);
        }
        a_.udiv(kT1, x, y);
        set_i(V_R + d, kT1);
        if (oe) { iscr_ = 0; set_i(V_OV, kT0); sticky_overflow(); }
        break;
    }
    default: break;
    }
    if (i.rcbit()) { iscr_ = 0; record(ri(V_R + d)); }
}

void Compiler::emit_rotate(Insn i, Op op) {
    unsigned s = i.rs(), a = i.ra(), sh = i.sh(), mb = i.mb(), me = i.me();
    std::uint32_t m = gcr::rotate_mask(mb, me);
    bool full = m == 0xFFFFFFFFu;
    bool flags = false;
    if (op == Op::rlwinm) {
        if (i.rcbit() && test_mask(s, a, m, sh)) return;
        unsigned x = ri(V_R + s);
        unsigned r = wi(V_R + a);
        unsigned p = 31 - me, width = me - mb + 1;      // mask as a bit run [p, p + width)
        unsigned src = (p + 32 - sh) % 32;              // source bit that lands at p
        if (full) {
            if (sh) a_.ror_imm(r, x, (32 - sh) % 32);
            else if (r != x) a_.mov(r, x);
        } else if (!sh) {
            // One run of bits, including a wrapping mask, fits an A64 immediate.
            flags = i.rcbit();
            a_.logic_imm(false, flags ? 3 : 0, r, x, m);
        } else if (mb <= me && src + width <= 32 && p == 0) {
            a_.ubfx(r, x, src, width);
        } else if (mb <= me && src == 0) {
            a_.ubfiz(r, x, p, width);
        } else {
            a_.ror_imm(r, x, (32 - sh) % 32);
            flags = i.rcbit();
            a_.logic_imm(false, flags ? 3 : 0, r, r, m);
        }
        ci(V_R + a, r);
    } else if (op == Op::rlwimi) {
        unsigned x = ri(V_R + s);
        unsigned old = ri(V_R + a);
        if (full) {
            if (sh) a_.ror_imm(kT1, x, (32 - sh) % 32);
            else a_.mov(kT1, x);
            set_i(V_R + a, kT1);
        } else if (mb <= me) {
            unsigned p = 31 - me, width = me - mb + 1;
            unsigned src = (p + 32 - sh) % 32;
            unsigned from = x;
            if (src) { a_.ror_imm(kT1, x, src); from = kT1; }
            unsigned r = wi(V_R + a);
            if (r != old) a_.mov(r, old);
            a_.bfi(r, from, p, width);
            ci(V_R + a, r);
        } else {
            if (sh) a_.ror_imm(kT1, x, (32 - sh) % 32);
            else a_.mov(kT1, x);
            a_.logic_imm(false, 0, kT1, kT1, m);
            a_.logic_imm(false, 0, kT0, old, ~m);
            unsigned r = wi(V_R + a);
            a_.orr(r, kT0, kT1);
            ci(V_R + a, r);
        }
    } else {   // rlwnm
        unsigned x = ri(V_R + s), n = ri(V_R + i.rb());
        a_.neg(kT1, n);
        unsigned r = wi(V_R + a);
        a_.rorv(r, x, kT1);
        flags = !full && i.rcbit();
        if (!full) a_.logic_imm(false, flags ? 3 : 0, r, r, m);
        ci(V_R + a, r);
    }
    // ANDS clears V, so its signed conditions match comparing the result to zero.
    if (flags) set_field_from_flags(0, a64::LT, a64::GT, a64::EQ, false);
    else if (i.rcbit()) { iscr_ = 0; record(ri(V_R + a)); }
}

void Compiler::emit_fp(std::uint32_t pc, Insn i, Op op) {
    unsigned d = i.rd(), a = i.ra(), b = i.rb(), c = i.rc();
    auto A_d = [&] { return rf_d(V_F + a, 28); };
    auto B_d = [&] { return rf_d(V_F + b, 29); };
    auto C_d = [&] { return rf_d(V_F + c, 30); };
    auto A_s = [&] { return rf(V_F + a, 28); };
    auto B_s = [&] { return rf(V_F + b, 29); };
    auto C_s = [&] { return rf(V_F + c, 30); };
    auto dst = [&] { return wf(V_F + d, 31); };
    auto single_done_s = [&](unsigned r) {
        cf(V_F + d, r);
        if (analyzing_ || info_[k_].after.has_f(V_P + d)) {
            unsigned p = wf(V_P + d, 30);
            a_.fcvt_ds(p, r);
            cf(V_P + d, p);
        }
    };
    auto one = [&](unsigned reg) { a_.fmov_imm(reg, 0x70); };
    switch (op) {
    case Op::fdivs: case Op::fsubs: case Op::fadds: {
        if (is_s(a) && is_s(b)) {
            unsigned x = A_s(), y = B_s(), r = dst();
            if (op == Op::fdivs) a_.fdiv_s(r, x, y);
            else if (op == Op::fsubs) a_.fsub_s(r, x, y);
            else a_.fadd_s(r, x, y);
            single_done_s(r);
        } else {
            unsigned x = A_d(), y = B_d(), r = dst();
            if (op == Op::fdivs) a_.fdiv(31, x, y);
            else if (op == Op::fsubs) a_.fsub(31, x, y);
            else a_.fadd(31, x, y);
            a_.fcvt_sd(r, 31);
            single_done_s(r);
        }
        break;
    }
    case Op::fdiv: case Op::fsub: case Op::fadd: {
        unsigned x = A_d(), y = B_d(), r = dst();
        if (op == Op::fdiv) a_.fdiv(r, x, y);
        else if (op == Op::fsub) a_.fsub(r, x, y);
        else a_.fadd(r, x, y);
        cf(V_F + d, r);
        break;
    }
    case Op::fmuls: {
        if (is_s(a) && is_s(c)) {
            unsigned x = A_s(), z = C_s(), r = dst();
            a_.fmul_s(r, x, z);
            single_done_s(r);
        } else {
            unsigned x = A_d(), z = C_d(), r = dst();
            a_.fmul(31, x, z);
            a_.fcvt_sd(r, 31);
            single_done_s(r);
        }
        break;
    }
    case Op::fmul: {
        unsigned x = A_d(), z = C_d(), r = dst();
        a_.fmul(r, x, z);
        cf(V_F + d, r);
        break;
    }
    case Op::fres: {
        if (is_s(b)) {
            unsigned y = B_s();
            a_.fmov_imm_s(28, 0x70);
            unsigned r = dst();
            a_.fdiv_s(r, 28, y);
            single_done_s(r);
        } else {
            unsigned y = B_d();
            one(28);
            unsigned r = dst();
            a_.fdiv(31, 28, y);
            a_.fcvt_sd(r, 31);
            single_done_s(r);
        }
        break;
    }
    case Op::frsqrte: {
        unsigned y = B_d();
        a_.fsqrt(29, y);
        one(28);
        unsigned r = dst();
        a_.fdiv(r, 28, 29);
        cf(V_F + d, r);
        break;
    }
    case Op::fmadds: case Op::fmsubs: case Op::fnmadds: case Op::fnmsubs: {
        if (opt_.single_fma && !f_.exact && is_s(a) && is_s(b) && is_s(c)) {
            unsigned x = A_s(), y = B_s(), z = C_s(), r = dst();
            switch (op) {
            case Op::fmadds: a_.fmadd_s(r, x, z, y); break;
            case Op::fmsubs: a_.fnmsub_s(r, x, z, y); break;              // a*c - b
            case Op::fnmadds: a_.fmadd_s(r, x, z, y); a_.fneg_s(r, r); break;
            case Op::fnmsubs: a_.fnmsub_s(r, x, z, y); a_.fneg_s(r, r); break;
            default: break;
            }
            single_done_s(r);
        } else {
            unsigned x = A_d(), y = B_d(), z = C_d(), r = dst();
            switch (op) {
            case Op::fmadds: a_.fmadd(31, x, z, y); break;
            case Op::fmsubs: a_.fnmsub(31, x, z, y); break;
            case Op::fnmadds: a_.fmadd(31, x, z, y); a_.fneg(31, 31); break;
            case Op::fnmsubs: a_.fnmsub(31, x, z, y); a_.fneg(31, 31); break;
            default: break;
            }
            a_.fcvt_sd(r, 31);
            single_done_s(r);
        }
        break;
    }
    case Op::fmadd: case Op::fmsub: case Op::fnmadd: case Op::fnmsub: {
        unsigned x = A_d(), y = B_d(), z = C_d(), r = dst();
        switch (op) {
        case Op::fmadd: a_.fmadd(r, x, z, y); break;
        case Op::fmsub: a_.fnmsub(r, x, z, y); break;                     // a*c - b
        // The result is negated, not the operands as FNMADD and FMSUB do: an exact zero becomes -0.
        case Op::fnmadd: a_.fmadd(r, x, z, y); a_.fneg(r, r); break;
        case Op::fnmsub: a_.fnmsub(r, x, z, y); a_.fneg(r, r); break;
        default: break;
        }
        cf(V_F + d, r);
        break;
    }
    case Op::fsel: {
        bool sa = is_s(a);
        unsigned x = sa ? A_s() : A_d();
        if (is_s(b) && is_s(c)) {
            unsigned y = B_s(), z = C_s(), r = dst();
            if (sa) a_.fcmp_zero_s(x); else a_.fcmp_zero(x);
            a_.fcsel_s(r, z, y, a64::GE);
            cf(V_F + d, r);
        } else {
            unsigned y = B_d(), z = C_d(), r = dst();
            if (sa) a_.fcmp_zero_s(x); else a_.fcmp_zero(x);
            a_.fcsel(r, z, y, a64::GE);
            cf(V_F + d, r);
        }
        break;
    }
    case Op::fneg: case Op::fabs: case Op::fnabs: case Op::fmr: {
        if (is_s(b)) {
            unsigned y = B_s(), r = dst();
            if (op == Op::fneg) a_.fneg_s(r, y);
            else if (op == Op::fabs) a_.fabs_s(r, y);
            else if (op == Op::fnabs) { a_.fabs_s(r, y); a_.fneg_s(r, r); }
            else a_.fmov_s(r, y);
            cf(V_F + d, r);
        } else {
            unsigned y = B_d(), r = dst();
            if (op == Op::fneg) a_.fneg(r, y);
            else if (op == Op::fabs) a_.fabs(r, y);
            else if (op == Op::fnabs) { a_.fabs(r, y); a_.fneg(r, r); }
            else a_.fmov(r, y);
            cf(V_F + d, r);
        }
        break;
    }
    case Op::frsp: {
        if (is_s(b)) {
            unsigned y = B_s(), r = dst();
            a_.fmov_s(r, y);
            single_done_s(r);
        } else {
            unsigned y = B_d(), r = dst();
            a_.fcvt_sd(r, y);
            single_done_s(r);
        }
        break;
    }
    case Op::fctiwz: {
        if (is_s(b)) {
            unsigned y = B_s();
            a_.fcvtzs_ws(kT1, y);
            a_.fcmp_s(y, y);
        } else {
            unsigned y = B_d();
            a_.fcvtzs_wd(kT1, y);
            a_.fcmp(y, y);
        }
        a_.mov32(kT0, 0x80000000u);
        a_.csel(kT1, kT0, kT1, a64::VS);
        a_.movz(kT0, 0xFFF8, 3, true);
        a_.logic_reg(true, 1, false, kT1, kT0, kT1);
        unsigned r = dst();
        a_.fmov_to_d(r, kT1);
        cf(V_F + d, r);
        break;
    }
    case Op::fctiw: {
        unsigned y = B_d();
        a_.fmov(31, y);
        VSet keep = keep_set();
        save(keep);
        a_.fmov(0, 31);
        a_.movx(0, xc_);
        call_import(I_FCTIW);
        a_.fmov(31, 0);
        restore(keep);
        set_f(V_F + d, 31);
        break;
    }
    case Op::fcmpu: case Op::fcmpo: {
        if (is_s(a) && is_s(b)) {
            unsigned x = A_s(), y = B_s();
            a_.fcmp_s(x, y);
        } else {
            unsigned x = A_d(), y = B_d();
            a_.fcmp(x, y);
        }
        set_field_from_flags(i.crfd(), a64::MI, a64::GT, a64::EQ, true);
        return;
    }
    case Op::mffs: {
        a_.ldrw(kT1, xc_, offsetof(gc_ctx, fpscr));
        a_.movz(kT0, 0xFFF8, 3, true);
        a_.logic_reg(true, 1, false, kT1, kT0, kT1);
        unsigned r = dst();
        a_.fmov_to_d(r, kT1);
        cf(V_F + d, r);
        break;
    }
    case Op::mtfsf: {
        unsigned y = B_d();
        a_.fmov_from_d(kT1, y);
        VSet keep = keep_set();
        save(keep);
        a_.mov(2, kT1);
        a_.movz(1, i.fm());
        a_.movx(0, xc_);
        call_import(I_MTFSF);
        restore(keep);
        break;
    }
    case Op::mtfsfi: {
        unsigned n = i.crfd(), imm = (i.w >> 12) & 15, sh = 28 - 4 * n;
        a_.ldrw(kT1, xc_, offsetof(gc_ctx, fpscr));
        a_.logic_imm(false, 0, kT1, kT1, ~(0xFu << sh));
        if (imm) {
            a_.mov32(kT0, imm << sh);
            a_.orr(kT1, kT1, kT0);
        }
        a_.strw(kT1, xc_, offsetof(gc_ctx, fpscr));
        break;
    }
    case Op::mtfsb0: case Op::mtfsb1: {
        a_.ldrw(kT1, xc_, offsetof(gc_ctx, fpscr));
        std::uint32_t bit = 1u << (31 - d);
        a_.logic_imm(false, op == Op::mtfsb1 ? 1 : 0, kT1, kT1, op == Op::mtfsb1 ? bit : ~bit);
        a_.strw(kT1, xc_, offsetof(gc_ctx, fpscr));
        break;
    }
    case Op::mcrfs: {
        unsigned n = i.crfd(), s = i.crfs();
        a_.ldrw(kT1, xc_, offsetof(gc_ctx, fpscr));
        a_.ubfx(kT1, kT1, 28 - 4 * s, 4);
        for (unsigned b = 0; b < 4; ++b) {
            unsigned v = V_CR + n * 4 + b;
            unsigned r = wi(v);
            a_.ubfx(r, kT1, 3 - b, 1);
            ci(v, r);
        }
        break;
    }
    default:
        emit_runtime_call(I_ILLEGAL, pc, i.w);
        return;
    }
    if (i.rcbit()) record_fp();
}

void Compiler::emit_ps(Insn i, Op op) {
    unsigned d = i.rd(), a = i.ra(), b = i.rb(), c = i.rc();
    // Lane 0 into d31, lane 1 into d30; operands loaded into d28/d29/d30 when spilled.
    enum Kind { ADD, SUB, MUL, DIV, MADD, MSUB, NMADD, NMSUB, RES, RSQRTE, SEL, COPY_RS, NEG, ABS, NABS, COPY };
    auto exact = [](Kind k) { return k == NEG || k == ABS || k == NABS || k == COPY; };
    auto lane = [&](unsigned out, Kind kind, unsigned xa, unsigned xb, unsigned xc) {
        switch (kind) {
        case ADD: a_.fadd(out, xa, xb); break;
        case SUB: a_.fsub(out, xa, xb); break;
        case MUL: a_.fmul(out, xa, xc); break;
        case DIV: a_.fdiv(out, xa, xb); break;
        case MADD: a_.fmadd(out, xa, xc, xb); break;
        case MSUB: a_.fnmsub(out, xa, xc, xb); break;
        case NMADD: a_.fmadd(out, xa, xc, xb); a_.fneg(out, out); break;
        case NMSUB: a_.fnmsub(out, xa, xc, xb); a_.fneg(out, out); break;
        case RES: a_.fmov_imm(28, 0x70); a_.fdiv(out, 28, xb); break;
        case RSQRTE: a_.fsqrt(out, xb); a_.fmov_imm(28, 0x70); a_.fdiv(out, 28, out); break;
        case SEL: a_.fcmp_zero(xa); a_.fcsel(out, xc, xb, a64::GE); break;
        case COPY_RS: case COPY: a_.fmov(out, xb); break;
        case NEG: a_.fneg(out, xb); break;
        case ABS: a_.fabs(out, xb); break;
        case NABS: a_.fabs(out, xb); a_.fneg(out, out); break;
        }
        // Rounded results stay single in the scratch; finish() widens them into the home.
        if (!exact(kind)) a_.fcvt_sd(out, out);
    };
    auto uses_a = [](Kind k) { return k != RES && k != RSQRTE && k != COPY_RS && k != COPY && k != NEG && k != ABS && k != NABS; };
    auto uses_b = [](Kind k) { return k != MUL; };
    auto uses_c = [](Kind k) { return k == MUL || k == MADD || k == MSUB || k == NMADD || k == NMSUB || k == SEL; };
    struct Lane { Kind kind; unsigned va, vb, vc; };
    auto run = [&](Lane l0, Lane l1) {
        auto one = [&](unsigned out, Lane l) {
            unsigned xa = uses_a(l.kind) ? rf_d(l.va, 28) : 28;
            unsigned xb = uses_b(l.kind) ? rf_d(l.vb, 29) : 29;
            unsigned xc = uses_c(l.kind) ? rf_d(l.vc, 30) : 30;
            lane(out, l.kind, xa, xb, xc);
        };
        const bool need_p = analyzing_ || info_[k_].after.has_f(V_P + d);
        one(31, l0);
        if (need_p) one(30, l1);
        auto finish = [&](unsigned v, unsigned out, Kind k) {
            unsigned h = wf(v, static_cast<int>(out));
            if (exact(k)) a_.fmov(h, out);
            else a_.fcvt_ds(h, out);
            cf(v, h);
        };
        finish(V_F + d, 31, l0.kind);
        if (need_p) finish(V_P + d, 30, l1.kind);
    };
    unsigned fa = V_F + a, pa = V_P + a, fb = V_F + b, pb = V_P + b, fc = V_F + c, pc = V_P + c;
    switch (op) {
    case Op::ps_add: run({ADD, fa, fb, 0}, {ADD, pa, pb, 0}); break;
    case Op::ps_sub: run({SUB, fa, fb, 0}, {SUB, pa, pb, 0}); break;
    case Op::ps_mul: run({MUL, fa, 0, fc}, {MUL, pa, 0, pc}); break;
    case Op::ps_div: run({DIV, fa, fb, 0}, {DIV, pa, pb, 0}); break;
    case Op::ps_madd: run({MADD, fa, fb, fc}, {MADD, pa, pb, pc}); break;
    case Op::ps_msub: run({MSUB, fa, fb, fc}, {MSUB, pa, pb, pc}); break;
    case Op::ps_nmadd: run({NMADD, fa, fb, fc}, {NMADD, pa, pb, pc}); break;
    case Op::ps_nmsub: run({NMSUB, fa, fb, fc}, {NMSUB, pa, pb, pc}); break;
    case Op::ps_madds0: run({MADD, fa, fb, fc}, {MADD, pa, pb, fc}); break;
    case Op::ps_madds1: run({MADD, fa, fb, pc}, {MADD, pa, pb, pc}); break;
    case Op::ps_muls0: run({MUL, fa, 0, fc}, {MUL, pa, 0, fc}); break;
    case Op::ps_muls1: run({MUL, fa, 0, pc}, {MUL, pa, 0, pc}); break;
    case Op::ps_sum0: run({ADD, fa, pb, 0}, {COPY_RS, 0, pc, 0}); break;
    case Op::ps_sum1: run({COPY_RS, 0, fc, 0}, {ADD, fa, pb, 0}); break;
    case Op::ps_res: run({RES, 0, fb, 0}, {RES, 0, pb, 0}); break;
    case Op::ps_rsqrte: run({RSQRTE, 0, fb, 0}, {RSQRTE, 0, pb, 0}); break;
    case Op::ps_sel: run({SEL, fa, fb, fc}, {SEL, pa, pb, pc}); break;
    case Op::ps_neg: run({NEG, 0, fb, 0}, {NEG, 0, pb, 0}); break;
    case Op::ps_abs: run({ABS, 0, fb, 0}, {ABS, 0, pb, 0}); break;
    case Op::ps_nabs: run({NABS, 0, fb, 0}, {NABS, 0, pb, 0}); break;
    case Op::ps_mr: run({COPY, 0, fb, 0}, {COPY, 0, pb, 0}); break;
    case Op::ps_merge00: run({COPY, 0, fa, 0}, {COPY, 0, fb, 0}); break;
    case Op::ps_merge01: run({COPY, 0, fa, 0}, {COPY, 0, pb, 0}); break;
    case Op::ps_merge10: run({COPY, 0, pa, 0}, {COPY, 0, fb, 0}); break;
    case Op::ps_merge11: run({COPY, 0, pa, 0}, {COPY, 0, pb, 0}); break;
    case Op::ps_cmpu0: case Op::ps_cmpo0: case Op::ps_cmpu1: case Op::ps_cmpo1: {
        bool one = op == Op::ps_cmpu1 || op == Op::ps_cmpo1;
        unsigned x = rf_d(one ? pa : fa, 28), y = rf_d(one ? pb : fb, 29);
        a_.fcmp(x, y);
        set_field_from_flags(i.crfd(), a64::MI, a64::GT, a64::EQ, true);
        return;
    }
    default: break;
    }
    if (i.rcbit()) record_fp();
}

void Compiler::emit_cr(Insn i, Op op) {
    if (op == Op::cror && !analyzing_ && flags_.branch == k_ + 1) return;   // folded into the branch
    unsigned d = i.rd(), a = i.ra(), b = i.rb();
    switch (op) {
    case Op::mcrf: {
        unsigned n = i.crfd(), s = i.crfs();
        if (n == s) return;
        for (unsigned k = 0; k < 4; ++k) {
            iscr_ = 0;
            set_i(V_CR + n * 4 + k, ri(V_CR + s * 4 + k));
        }
        return;
    }
    case Op::crxor:
        if (a == b && a == d) { unsigned r = wi(V_CR + d); a_.movz(r, 0); ci(V_CR + d, r); return; }
        break;
    case Op::creqv:
        if (a == b && a == d) { unsigned r = wi(V_CR + d); a_.movz(r, 1); ci(V_CR + d, r); return; }
        break;
    case Op::mfcr: {
        for (unsigned n = 0; n < 32; ++n) {
            iscr_ = 0;
            unsigned bit = ri(V_CR + n);
            if (n == 0) a_.lsl_imm(kT0, bit, 31);
            else a_.orr(kT0, kT0, bit, 0, 31 - n);
        }
        iscr_ = 0;
        set_i(V_R + d, kT0);
        return;
    }
    case Op::mtcrf: {
        unsigned s = ri(V_R + d, kT0);
        if (s != kT0) { a_.mov(kT0, s); }
        for (unsigned f = 0; f < 8; ++f) {
            if (!(i.crm() >> (7 - f) & 1)) continue;
            for (unsigned k = 0; k < 4; ++k) {
                iscr_ = 0;
                unsigned n = f * 4 + k;
                unsigned r = wi(V_CR + n);
                a_.ubfx(r, kT0, 31 - n, 1);
                ci(V_CR + n, r);
            }
        }
        return;
    }
    case Op::mcrxr: {
        unsigned n = i.crfd();
        set_i(V_CR + n * 4, ri(V_SO));
        iscr_ = 0;
        set_i(V_CR + n * 4 + 1, ri(V_OV));
        iscr_ = 0;
        set_i(V_CR + n * 4 + 2, ri(V_CA));
        iscr_ = 0;
        unsigned r = wi(V_CR + n * 4 + 3);
        a_.movz(r, 0);
        ci(V_CR + n * 4 + 3, r);
        for (unsigned v : {V_SO, V_OV, V_CA}) {
            iscr_ = 0;
            unsigned z = wi(v);
            a_.movz(z, 0);
            ci(v, z);
        }
        return;
    }
    default: break;
    }
    unsigned x = ri(V_CR + a), y = ri(V_CR + b);
    switch (op) {
    case Op::crand: a_.and_(kT1, x, y); break;
    case Op::crandc: a_.bic(kT1, x, y); break;
    case Op::cror: a_.orr(kT1, x, y); break;
    case Op::crorc: a_.logic_imm(false, 2, kT1, y, 1); a_.orr(kT1, x, kT1); break;
    case Op::crxor: a_.eor(kT1, x, y); break;
    case Op::crnand: a_.and_(kT1, x, y); a_.logic_imm(false, 2, kT1, kT1, 1); break;
    case Op::crnor: a_.orr(kT1, x, y); a_.logic_imm(false, 2, kT1, kT1, 1); break;
    case Op::creqv: a_.eor(kT1, x, y); a_.logic_imm(false, 2, kT1, kT1, 1); break;
    default: break;
    }
    set_i(V_CR + d, kT1);
}

void Compiler::emit_spr(std::uint32_t, Insn i, Op op) {
    unsigned d = i.rd();
    auto store_r1 = [&] {
        unsigned r1 = ri(V_R + 1, kT1);
        a_.strw(r1, xc_, offsetof(gc_ctx, r) + 4);
    };
    switch (op) {
    case Op::mfspr: {
        unsigned spr = i.spr();
        if (spr == 1) {
            a_.ldrb(kT1, xc_, offsetof(gc_ctx, bc));
            a_.orr(kT1, kT1, ri(V_SO), 0, 31);
            a_.orr(kT1, kT1, ri(V_OV), 0, 30);
            a_.orr(kT1, kT1, ri(V_CA), 0, 29);
            iscr_ = 0;
            set_i(V_R + d, kT1);
        } else if (spr == 8 || spr == 9) {
            unsigned s = ri(spr == 8 ? V_LR : V_CTR);
            set_i(V_R + d, s);
        } else if (spr >= 912 && spr <= 919) {
            a_.ldrw(kT1, xc_, offsetof(gc_ctx, gqr) + 4 * (spr - 912));
            set_i(V_R + d, kT1);
        } else {
            VSet keep = keep_set();
            save(keep);
            a_.movx(0, xc_);
            a_.mov32(1, spr);
            call_import(I_MFSPR);
            a_.mov(kT1, 0);
            restore(keep);
            set_i(V_R + d, kT1);
        }
        return;
    }
    case Op::mtspr: {
        unsigned spr = i.spr();
        if (spr == 1) {
            unsigned s = ri(V_R + d, kT0);
            if (s != kT0) a_.mov(kT0, s);
            const unsigned bits[3][2] = {{V_SO, 31}, {V_OV, 30}, {V_CA, 29}};
            for (auto& [v, bit] : bits) {
                iscr_ = 0;
                unsigned r = wi(v);
                a_.ubfx(r, kT0, bit, 1);
                ci(v, r);
            }
            a_.logic_imm(false, 0, kT1, kT0, 0x7F);
            a_.strb(kT1, xc_, offsetof(gc_ctx, bc));
        } else if (spr == 8 || spr == 9) {
            set_i(spr == 8 ? V_LR : V_CTR, ri(V_R + d));
        } else if (spr == 912) {
            // psq with GQR0 assume the float format (the EABI keeps GQR0 zero); anything else
            // stops in the runtime.
            unsigned v = ri(V_R + d);
            int bad = new_label(), cont = new_label();
            a_.tst_imm(v, 0x00070007u);
            jcc(a64::NE, bad);
            a_.strw(v, xc_, offsetof(gc_ctx, gqr));
            bind(cont);
            std::size_t k = k_;
            cold([=] {
                k_ = k;
                bind(bad);
                VSet keep = keep_set();
                save(keep);
                a_.mov(2, v);
                a_.movx(0, xc_);
                a_.movz(1, 912);
                call_import(I_MTSPR);   // stops
                restore(keep);
                jmp(cont);
            });
        } else if (spr >= 913 && spr <= 919) {
            a_.strw(ri(V_R + d), xc_, offsetof(gc_ctx, gqr) + 4 * (spr - 912));
        } else {
            unsigned s = ri(V_R + d);
            a_.mov(kT0, s);
            store_r1();
            VSet keep = keep_set();
            save(keep);
            a_.mov(2, kT0);
            a_.mov32(1, spr);
            a_.movx(0, xc_);
            call_import(I_MTSPR);
            restore(keep);
        }
        return;
    }
    case Op::mftb: {
        VSet keep = keep_set();
        save(keep);
        a_.mov32(0, i.spr());
        call_import(I_MFTB);
        a_.mov(kT1, 0);
        restore(keep);
        set_i(V_R + d, kT1);
        return;
    }
    case Op::mfmsr:
        if (opt_.zero_mem) a_.ldrw(kT1, kXM, offsetof(gc_hot_state, msr));
        else {
            load_import(kT1, I_MSR);
            a_.ldrw(kT1, kT1, 0);
        }
        set_i(V_R + d, kT1);
        return;
    case Op::mtmsr: {
        unsigned s = ri(V_R + d);
        a_.mov(kT0, s);
        store_r1();
        auto write_msr = [this] {
            const VSet keep = keep_set();
            save(keep);
            a_.mov(1, kT0);
            a_.movx(0, xc_);
            call_import(I_MTMSR);
            restore(keep);
        };
        if (!opt_.zero_mem || !short_branches_) {
            write_msr();
            return;
        }
        // gc_mtmsr only delivers events on a rising MSR[EE]. A write
        // with EE clear cannot do so, regardless of the previous value.
        const int enable = new_label(), cont = new_label();
        fix(enable, F_IMM14);
        a_.tbz(kT0, 15, 0, true);
        a_.strw(kT0, kXM, offsetof(gc_hot_state, msr));
        bind(cont);
        const auto k = k_;
        cold([=] {
            k_ = k;
            bind(enable);
            write_msr();
            jmp(cont);
        });
        return;
    }
    case Op::mfsr:
        load_import(kT1, I_SR);
        a_.ldrw(kT1, kT1, 4 * i.sr());
        set_i(V_R + d, kT1);
        return;
    case Op::mtsr:
        load_import(kT1, I_SR);
        a_.strw(ri(V_R + d), kT1, 4 * i.sr());
        return;
    case Op::mfsrin: case Op::mtsrin: {
        unsigned rb = ri(V_R + i.rb());
        a_.lsr_imm(kT0, rb, 28);
        load_import(kT1, I_SR);
        a_.addsub_reg(true, false, false, kT1, kT1, kT0, 0, 2);
        if (op == Op::mfsrin) {
            a_.ldrw(kT1, kT1, 0);
            set_i(V_R + d, kT1);
        } else {
            a_.strw(ri(V_R + d), kT1, 0);
        }
        return;
    }
    default: return;
    }
}

void Compiler::emit_trap(std::uint32_t pc, Insn i, Op op) {
    unsigned to = i.rd();
    if (!to) return;
    unsigned x = ri(V_R + i.ra());
    if (op == Op::tw) {
        a_.cmp(x, ri(V_R + i.rb()));
    } else {
        std::int32_t v = i.simm();
        if (v >= 0 && v < 4096) a_.cmp_imm(x, static_cast<unsigned>(v));
        else if (v < 0 && -v < 4096) a_.cmn_imm(x, static_cast<unsigned>(-v));
        else { a_.mov32(kT1, static_cast<std::uint32_t>(v)); a_.cmp(x, kT1); }
    }
    path(kExit, P_FLUSH_ALL);
    int trap = new_label(), cont = new_label();
    if (to & 16) jcc(a64::LT, trap);
    if (to & 8) jcc(a64::GT, trap);
    if (to & 4) jcc(a64::EQ, trap);
    if (to & 2) jcc(a64::LO, trap);
    if (to & 1) jcc(a64::HI, trap);
    bind(cont);
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        bind(trap);
        flush(flush_here());
        VSet keep = keep_set();
        save(keep);
        a_.movx(0, xc_);
        a_.mov32(1, pc);
        call_import(I_TRAP);
        restore(keep);
        jmp(cont);
    });
}

void Compiler::decrement_ctr() {
    unsigned c = ri(V_CTR);
    unsigned r = wi(V_CTR);
    a_.sub_imm(r, c, 1);
    ci(V_CTR, r);
}

void Compiler::branch_if(bool when_taken, unsigned bo, unsigned bi, bool test_ctr, int label) {
    test_ctr = test_ctr && !(bo & 4);
    bool test_cr = !(bo & 16);
    auto ctr_test = [&](bool goto_if_ok, int l) {
        unsigned c = ri(V_CTR);
        bool ok_when_zero = bo & 2;
        jz(c, l, ok_when_zero != goto_if_ok);
    };
    auto cr_test = [&](bool goto_if_ok, int l) {
        bool branch_when_set = ((bo & 8) != 0) == goto_if_ok;
        if (!analyzing_ && flags_.branch == k_ && flags_.bit == bi) {
            const Cond c = flags_.cond;
            // Only the immediately preceding compare can be removed. Any
            // CSETs for other live bits, spill code or swaps keep the old path.
            if (c == a64::EQ && a_.pos()) {
                const auto w = a_.code.back();
                const unsigned reg = (w >> 5) & 31;
                if ((w & 0xFFFFFC1Fu) == 0x7100001Fu && reg != a64::SP) {   // CMP Wn, #0
                    a_.code.pop_back();
                    jz(reg, l, !branch_when_set);
                    return;
                }
                if (short_branches_ && (w & 0xFFE0FC1Fu) == 0x7200001Fu) {   // TST Wn, #one_bit
                    a_.code.pop_back();
                    fix(l, F_IMM14);
                    const unsigned immr = (w >> 16) & 31;
                    a_.tbz(reg, (32 - immr) & 31, 0, !branch_when_set);
                    return;
                }
            }
            jcc(branch_when_set ? c : a64::invert(c), l);
            return;
        }
        unsigned r = ri(V_CR + bi);
        jz(r, l, branch_when_set);
    };
    if (when_taken) {
        if (test_ctr && test_cr) {
            int skip = new_label();
            ctr_test(false, skip);
            cr_test(true, label);
            bind(skip);
        } else if (test_ctr) {
            ctr_test(true, label);
        } else if (test_cr) {
            cr_test(true, label);
        } else {
            jmp(label);
        }
    } else {
        if (test_ctr) ctr_test(false, label);
        if (test_cr) cr_test(false, label);
    }
}

// A loop that only rereads memory through unchanged address registers (emit.cpp).
bool Compiler::is_spin_loop(std::uint32_t target, std::uint32_t branch) const {
    if (branch - target > 12 * 4) return false;
    std::uint32_t loaded = 0, addressing = 0;
    for (std::uint32_t a = target; a <= branch; a += 4) {
        if (site(a)) return false;
        Insn i{p_.image->read32(a)};
        Op op = gcr::decode(i);
        switch (op) {
        case Op::lwz: case Op::lhz: case Op::lha: case Op::lbz:
            if (i.ra()) addressing |= 1u << i.ra();
            loaded |= 1u << i.rd();
            break;
        case Op::cmpi: case Op::cmpli: case Op::cmp: case Op::cmpl:
            break;
        case Op::andi_rc: case Op::andis_rc:
            loaded |= 1u << i.ra();
            break;
        case Op::rlwinm:
            loaded |= 1u << i.ra();
            break;
        case Op::bc:
            if (!(i.bo() & 4)) return false;
            break;
        case Op::b:
            if (i.lk()) return false;
            break;
        default:
            return false;
        }
    }
    return (loaded & addressing) == 0;
}

void Compiler::backedge(std::uint32_t pc, std::uint32_t target) {
    note_use_i(V_R + 1);
    if (is_spin_loop(target, pc)) {
        if (!analyzing_) ++out_.spin_loops;
        VSet keep = keep_set();
        save(keep);
        unsigned r1 = ri(V_R + 1, kT1);
        a_.strw(r1, xc_, offsetof(gc_ctx, r) + 4);
        a_.movx(0, xc_);
        call_import(I_SPIN);
        restore(keep);
        if (!analyzing_) jmp(guest_label(target));
        return;
    }
    int slow = new_label();
    if (opt_.virtual_time) {
        // The running context's attention flag is independent of the guest
        // clock. Start both reads before waiting for either result.
        const unsigned attention = kScrI[3];
        // Only the guest thread writes the deadline. No callback can
        // intervene between incrementing the count and testing the deadline.
        if (opt_.zero_mem) {
            constexpr unsigned steps = offsetof(gc_hot_state, steps);
            static_assert(steps + 8 == offsetof(gc_hot_state, step_deadline) && steps <= 504);
            a_.ldstp(3, true, false, 2, kT1, kT0, kXM, steps);
            a_.ldrw(attention, xc_, offsetof(gc_ctx, attn));
            a_.add_imm(kT1, kT1, 1, true);
            a_.strx(kT1, kXM, steps);
        } else {
            load_import(kT0, I_STEPS);
            a_.ldrx(kT1, kT0, 0);
            a_.ldrw(attention, xc_, offsetof(gc_ctx, attn));
            a_.add_imm(kT1, kT1, 1, true);
            a_.strx(kT1, kT0, 0);
            load_import(kT0, I_DEADLINE);
            a_.ldrx(kT0, kT0, 0);
        }
        // Continue only when steps < deadline AND attn == 0. At or past
        // the deadline CCMP supplies Z=0, forcing the same safepoint.
        a_.cmp(kT1, kT0, true);
        a_.ccmp_imm(attention, 0, 0, a64::LO);
        if (!analyzing_) jcc(a64::EQ, guest_label(target));
    } else {
        a_.ldrw(kT0, xc_, offsetof(gc_ctx, attn));
        if (!analyzing_) jz(kT0, guest_label(target), false);
    }
    jmp(slow);
    std::size_t k = k_;
    cold([=] {
        k_ = k;
        bind(slow);
        VSet keep = keep_set();
        save(keep);
        unsigned r1 = ri(V_R + 1, kT1);
        a_.strw(r1, xc_, offsetof(gc_ctx, r) + 4);
        a_.movx(0, xc_);
        call_import(I_SAFEPOINT);
        restore(keep);
        if (!analyzing_) jmp(guest_label(target));
    });
}

// Only explicit immutable branches to ordinary main-image functions can bypass
// dispatch. In particular, never bind another module via the current lookup table.
const gcbe_export* Compiler::dol_target(std::uint32_t pc, std::uint32_t target) const {
    if (!eabi_ || !pc || !opt_.dol_count || site(pc) || p_.image->in_text(target)) return nullptr;
    const auto* f = opt_.dol_function(target);
    return f && (f->abi.flags & GCBE_LINKABLE) ? f : nullptr;
}

void Compiler::reload_external(bool r1) {
    VSet rel = abi_ & info_[k_ + 1].live_in & reloaded();
    if (eabi_) rel.a &= ~((1ull << (V_R + 2)) | (1ull << (V_R + 13)));
    if (r1) {
        if (rel.has_i(V_R + 1)) reg_to_home_i(V_R + 1, 8);
        rel = rel - r1_set();
    }
    reload(rel);
}

void Compiler::guest_call(std::uint32_t pc, std::uint32_t target) {
    VSet lr;
    lr.add_i(V_LR);
    if (!site(pc) && p_.save_context.count(target)) {
        // Returns once now and again, with r3 from gcrt_longjmp, when the saved context is loaded.
        VSet r3;
        r3.add_i(V_R + 3);
        path(kFall, P_FLUSH_ALL | P_RELOAD_ALL | P_LR_IMM, r3, lr | r3);
        if (analyzing_) { ri(V_R + 3); return; }
        flush(flush_here() | lr, true, pc + 4);
        home_to_reg_i(V_R + 3, 1);
        a_.movx(0, xc_);
        call_import(I_RESUME_SLOT);
        call_import(I_SETJMP);
        int resumed = new_label(), done = new_label();
        jz(0, resumed, true);
        a_.movx(0, xc_);
        if (p_.function_at(target)) {
            out_.external_calls.push_back({static_cast<std::uint32_t>(a_.pos()), target});
            a_.bl(0);
        } else {
            a_.mov32(1, target);
            call_import(I_CALL);
        }
        VSet after = info_[k_ + 1].live_in;
        reload(after);
        jmp(done);
        bind(resumed);
        a_.strw(0, xc_, ctx_off_i(V_R + 3));
        reload(after);
        bind(done);
        return;
    }
    const int callee = site(pc) ? -1 : callee_at(target);
    const auto* dol = callee < 0 ? dol_target(pc, target) : nullptr;
    const bool r1 = dol && dol->abi.r1_offset;
    unsigned flags = P_FLUSH | P_RELOAD | P_LR_IMM | P_ABI;
    if (r1) flags |= P_R1;
    if (dol && !(dol->abi.flags & (GCBE_READS_LR | GCBE_KEEP_FRAME))) flags |= P_NO_LR;
    path(kFall, flags, {}, lr, callee);
    if (analyzing_) return;
    VSet after = info_[k_ + 1].live_in;
    flush((flush_here() | (info_[k_].flush_live & (after | info_[k_].context_after))) - lr, false);
    if (info_[k_].store_lr) {
        a_.mov32(kT1, pc + 4);
        a_.strw(kT1, xc_, offsetof(gc_ctx, lr));
    }
    if (callee >= 0) {
        const Summary& s = sums_[static_cast<std::size_t>(callee)];
        pass(s.in);
        out_.calls.push_back({static_cast<std::uint32_t>(a_.pos()), target});
        a_.bl(0);
        // Results this function does not use, where their context copy may still be read.
        const VSet stored = (s.out - demand_[k_ + 1]) & (f_.exact ? VSet::all() : info_[k_].seen_after);
        for (unsigned v = 0; v < NI; ++v)
            if (stored.has_i(v)) a_.strw(static_cast<unsigned>(arg_reg_i(v)), xc_, ctx_off_i(v));
        for (unsigned v = 0; v < NF; ++v)
            if (stored.has_f(v)) a_.strd(static_cast<unsigned>(arg_reg_f(v)), xc_, ctx_off_f(v));
        arg_moves(s.out & after, false);
        VSet rel = abi_;
        if (!f_.exact) {
            if (!(s.writes_sda & 1)) rel.a &= ~(1ull << (V_R + 2));
            if (!(s.writes_sda & 2)) rel.a &= ~(1ull << (V_R + 13));
        }
        reload((rel & after & reloaded()) - s.out);
    } else {
        if (r1) home_to_reg_i(V_R + 1, 8);
        else a_.movx(0, xc_);
        if (dol) {
            load_dol(*dol);
            a_.blr(kT0);
        } else {
            a_.mov32(1, site(pc) ? pc : target);
            call_import(site(pc) ? I_CALL_SITE : I_CALL);
        }
        reload_external(r1);
    }
    widen_after_call();
}

// A tail branch whose target returns other registers than this function becomes a call
// followed by this function's return.
void Compiler::guest_tail(std::uint32_t target, std::uint32_t from) {
    const bool at_site = from && site(from);
    const int callee = at_site ? -1 : callee_at(target);
    const auto* dol = callee < 0 ? dol_target(from, target) : nullptr;
    const bool r1 = dol && dol->abi.r1_offset;
    unsigned flags = P_FLUSH;
    if (r1) flags |= P_R1;
    if (analyzing_ && callee < 0 && !at_site) {
        const auto* f = dol ? dol : opt_.dol_function(target);
        if (f && (f->abi.flags & GCBE_READS_LR)) flags |= P_TAIL_LR;
    }
    path(kExit, flags, {}, {}, callee);
    if (analyzing_) return;
    flush(flush_here());
    if (callee >= 0) {
        const Summary& s = sums_[static_cast<std::size_t>(callee)];
        pass(s.in);
        if (s.out == out_regs_) {
            epilogue();
            out_.calls.push_back({static_cast<std::uint32_t>(a_.pos()), target});
            a_.b(0);
            return;
        }
        if (leaf_) a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -16);
        out_.calls.push_back({static_cast<std::uint32_t>(a_.pos()), target});
        a_.bl(0);
        return_after_call(s.out);
        return;
    }
    if (r1) home_to_reg_i(V_R + 1, 8);
    else a_.movx(0, xc_);
    if (!dol) a_.mov32(1, at_site ? from : target);
    const VSet got = r1 ? r1_set() : VSet{};
    if (out_regs_ == got) epilogue();
    else if (leaf_) a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -16);
    if (dol) load_dol(*dol);
    else load_import(kT0, at_site ? I_CALL_SITE : I_CALL);
    if (out_regs_ == got) a_.br(kT0);
    else {
        a_.blr(kT0);
        return_after_call(got);
    }
}

void Compiler::guest_return() {
    if (analyzing_) return;
    flush(flush_here());
    arg_moves(out_regs_, true);
    epilogue();
    a_.ret();
}

void Compiler::indirect_call(std::uint32_t pc, unsigned target_value) {
    if (analyzing_) return;
    VSet lr;
    lr.add_i(V_LR);
    flush(flush_here() - lr, false);
    if (!eabi_ || !f_.entry.empty()) {   // its callees' frames hold the address for a native (Native::reads_frame)
        a_.mov32(kT1, pc + 4);
        a_.strw(kT1, xc_, offsetof(gc_ctx, lr));
    }
    if (eabi_) {
        a_.mov(kT1, target_value);
        home_to_reg_i(V_R + 1, 8);
        call_import(I_CALL_R1);
    } else {
        a_.mov(1, target_value);
        a_.movx(0, xc_);
        call_import(I_CALL);
    }
    reload_external(eabi_);
    widen_after_call();
}

void Compiler::emit_switch(std::uint32_t pc) {
    auto lo_it = std::lower_bound(p_.code_pointers.begin(), p_.code_pointers.end(), f_.start);
    std::vector<std::uint32_t> cases;
    for (auto it = lo_it; !tail_[k_] && it != p_.code_pointers.end() && *it < f_.end; ++it)
        if (*it != f_.start) cases.push_back(*it);
    const unsigned jump = jump_[k_] >= 0 ? V_R + static_cast<unsigned>(jump_[k_]) : V_CTR;
    VSet ctr;
    ctr.add_i(jump);
    for (auto c : cases) path(static_cast<int>((c - f_.start) / 4), 0);
    path(kExit, P_FLUSH | P_POINTER, ctr);
    unsigned tv = ri(jump);
    if (analyzing_) return;
    if (!cases.empty()) {
        std::uint32_t need_s = 0;
        for (auto c : cases) {
            const VSet& clive = info_[static_cast<std::size_t>((c - f_.start) / 4)].live_in;
            for (unsigned f = 0; f < 32; ++f)
                if (rep_out_[k_][f] == REP_S && clive.has_f(V_F + f)) need_s |= 1u << f;
        }
        for (unsigned f = 0; f < 32; ++f)
            if ((need_s >> f) & 1) { widen_home(f); widened_ |= 1u << f; }
        std::uint32_t lo = cases.front(), hi = cases.back();
        std::uint32_t count = (hi - lo) / 4 + 1;
        if (cases.size() <= 4 || count > 4 * cases.size() + 64) {
            for (auto c : cases) {
                a_.mov32(kT1, c);
                a_.cmp(tv, kT1);
                jcc(a64::EQ, guest_label(c));
            }
        } else {
            int table = new_label(), fallback = new_label();
            a_.mov32(kT1, lo);
            a_.sub(kT0, tv, kT1);
            a_.ror_imm(kT0, kT0, 2);
            a_.mov32(kT1, count);
            a_.cmp(kT0, kT1);
            jcc(a64::HS, fallback);
            fix(table, F_ADR);
            a_.adr(kT1, 0);
            a_.ldrsw_lsl2(kT0, kT1, kT0);
            a_.addsub_reg(true, false, false, kT1, kT1, kT0);
            a_.br(kT1);
            bind(fallback);
            std::set<std::uint32_t> present(cases.begin(), cases.end());
            Table t;
            t.label = table;
            t.fallback = fallback;
            for (std::uint32_t n = 0; n < count; ++n) {
                std::uint32_t a = lo + 4 * n;
                t.entries.push_back(present.count(a) ? guest_label(a) : fallback);
            }
            tables_.push_back(t);
        }
    }
    flush(flush_here());
    const bool tail = tail_[k_];
    if (tail) {
        a_.mov(kT1, tv);
        home_to_reg_i(V_R + 1, 8);
    } else {
        a_.mov(1, tv);
        a_.mov32(2, pc);
        a_.movx(0, xc_);
    }
    const Import leave = tail ? I_CALL_R1 : I_JUMP;
    const VSet got = tail ? r1_set() : VSet{};
    if (out_regs_ == got) {
        epilogue();
        load_import(kT0, leave);
        a_.br(kT0);
        return;
    }
    if (leaf_) a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -16);
    call_import(leave);
    return_after_call(got);
}

void Compiler::emit_branch(std::uint32_t pc, Insn i, Op op) {
    auto inside = [&](std::uint32_t t) { return t >= f_.start && t < f_.end; };
    auto index = [&](std::uint32_t t) { return static_cast<int>((t - f_.start) / 4); };
    auto widen_before_cond_call = [&] {
        if (analyzing_ || !info_[k_].falls) return;
        for (unsigned f = 0; f < 32; ++f)
            if (rep_out_[k_][f] == REP_S && rep_in_[k_ + 1][f] == REP_D) {
                widen_home(f);
                widened_ |= 1u << f;
            }
    };
    VSet r1;
    r1.add_i(V_R + 1);
    if (op == Op::b) {
        std::uint32_t target = i.aa() ? static_cast<std::uint32_t>(i.li()) : pc + i.li();
        if (i.lk()) {
            if (target == pc + 4) {
                unsigned r = wi(V_LR);
                a_.mov32(r, pc + 4);
                ci(V_LR, r);
            } else {
                if (analyzing_) cur().falls = false;
                guest_call(pc, target);
            }
            return;
        }
        if (analyzing_) cur().falls = false;
        if (inside(target)) {
            path(index(target), 0, target <= pc ? r1 : VSet{});
            if (!analyzing_) widen_for(static_cast<std::size_t>(index(target)));
            if (target <= pc) backedge(pc, target);   // ends with the branch to target
            else if (!analyzing_) jmp(guest_label(target));
            return;
        }
        guest_tail(target, pc);
        return;
    }
    unsigned bo = i.bo(), bi = i.bi();
    bool uncond = (bo & 0x14) == 0x14;
    if (analyzing_ && uncond) cur().falls = false;
    if (op == Op::bc) {
        std::uint32_t target = i.aa() ? static_cast<std::uint32_t>(i.bd()) : pc + i.bd();
        if (!(bo & 4)) decrement_ctr();
        if (i.lk()) {
            int skip = new_label();
            widen_before_cond_call();
            branch_if(false, bo, bi, true, skip);
            guest_call(pc, target);
            bind(skip);
        } else if (inside(target)) {
            const std::size_t ti = static_cast<std::size_t>(index(target));
            path(index(target), 0, target <= pc ? r1 : VSet{});
            if (target <= pc) {
                int skip = new_label();
                branch_if(false, bo, bi, true, skip);
                if (!analyzing_) widen_for(ti);
                backedge(pc, target);
                bind(skip);
            } else if (!analyzing_) {
                const VSet& tlive = info_[ti].live_in;
                for (unsigned n = 0; n < 32; ++n)
                    if (pend_[n] && tlive.has_i(V_R + n)) resolve(n);
                std::uint32_t need_t = 0;
                bool can_before = !info_[k_].falls;
                for (unsigned f = 0; f < 32; ++f)
                    if (rep_out_[k_][f] == REP_S && rep_in_[ti][f] == REP_D) need_t |= 1u << f;
                if (need_t && !can_before) {
                    can_before = true;
                    for (unsigned f = 0; f < 32; ++f)
                        if (((need_t >> f) & 1) && rep_in_[k_ + 1][f] == REP_S) can_before = false;
                }
                if (!need_t) {
                    branch_if(true, bo, bi, true, guest_label(target));
                } else if (can_before) {
                    for (unsigned f = 0; f < 32; ++f)
                        if ((need_t >> f) & 1) { widen_home(f); widened_ |= 1u << f; }
                    branch_if(true, bo, bi, true, guest_label(target));
                } else {
                    int skip = new_label();
                    branch_if(false, bo, bi, true, skip);
                    widen_for(ti);
                    jmp(guest_label(target));
                    bind(skip);
                }
            } else {
                branch_if(true, bo, bi, true, new_label());
            }
        } else {
            int skip = new_label();
            branch_if(false, bo, bi, true, skip);
            guest_tail(target, pc);
            bind(skip);
        }
        return;
    }
    if (op == Op::bclr) {
        if (!(bo & 4)) decrement_ctr();
        int skip = new_label();
        if (i.lk()) {
            VSet lr;
            lr.add_i(V_LR);
            path(kFall, P_FLUSH | P_RELOAD | P_LR_IMM | P_ABI | P_POINTER, lr, lr);
            widen_before_cond_call();
            branch_if(false, bo, bi, true, skip);
            unsigned t = ri(V_LR);
            indirect_call(pc, t);
        } else {
            path(kExit, P_FLUSH | P_RET);
            branch_if(false, bo, bi, true, skip);
            guest_return();
        }
        bind(skip);
        return;
    }
    if (op == Op::bcctr) {
        int skip = new_label();
        if (i.lk()) {
            VSet ctr, lr;
            const unsigned jump = jump_[k_] >= 0 ? V_R + static_cast<unsigned>(jump_[k_]) : V_CTR;
            ctr.add_i(jump);
            lr.add_i(V_LR);
            path(kFall, P_FLUSH | P_RELOAD | P_LR_IMM | P_ABI | P_POINTER, ctr, lr);
            widen_before_cond_call();
            branch_if(false, bo, bi, false, skip);
            unsigned t = ri(jump);
            indirect_call(pc, t);
        } else {
            const std::uint32_t saved_w = widened_;
            branch_if(false, bo, bi, false, skip);
            emit_switch(pc);
            widened_ = saved_w;
        }
        bind(skip);
    }
}

void Compiler::emit_insn(std::uint32_t pc, Insn i, Op op) {
    unsigned d = i.rd(), a = i.ra(), b = i.rb();
    switch (op) {
    case Op::invalid:
        if (site(pc)) return emit_site(pc, i);
        if (!analyzing_) ++out_.invalid;
        emit_runtime_call(I_ILLEGAL, pc, i.w);
        return;
    case Op::addi:
    case Op::addis: {
        std::uint32_t imm = op == Op::addi ? static_cast<std::uint32_t>(i.simm())
                                           : static_cast<std::uint32_t>(i.simm()) << 16;
        if (a && a == d && !imm) return;
        std::uint32_t x = 0;
        if (constant(a, x)) {
            unsigned r = wi(V_R + d);
            a_.mov32(r, x + imm);
            ci(V_R + d, r);
        } else {
            unsigned s = ri(V_R + a);
            unsigned r = wi(V_R + d);
            add_imm32(r, s, static_cast<std::int32_t>(imm));
            ci(V_R + d, r);
        }
        return;
    }
    case Op::addic: case Op::addic_rc: {
        std::int32_t v = i.simm();
        unsigned x = ri(V_R + a);
        unsigned r = wi(V_R + d);
        if (v >= 0 && v < 4096) a_.addsub_imm(false, false, true, r, x, static_cast<unsigned>(v));
        else if (v < 0 && -v < 4096) a_.addsub_imm(false, true, true, r, x, static_cast<unsigned>(-v));
        else { a_.mov32(kT1, static_cast<std::uint32_t>(v)); a_.adds(r, x, kT1); }
        finish_carry(V_R + d, r, op == Op::addic_rc);
        return;
    }
    case Op::subfic: {
        unsigned x = ri(V_R + a);
        a_.mov32(kT1, static_cast<std::uint32_t>(i.simm()));
        unsigned r = wi(V_R + d);
        a_.subs(r, kT1, x);
        unsigned c = wi(V_CA);
        a_.cset(c, a64::HS);
        ci(V_CA, c);
        ci(V_R + d, r);
        return;
    }
    case Op::mulli: {
        unsigned x = ri(V_R + a);
        a_.mov32(kT1, static_cast<std::uint32_t>(i.simm()));
        unsigned r = wi(V_R + d);
        a_.mul(r, x, kT1);
        ci(V_R + d, r);
        return;
    }
    case Op::cmpi: {
        std::int32_t v = i.simm();
        const bool raw = !analyzing_ && v == 0 && pend_[a] && only_eq(i.crfd());
        unsigned x = raw ? static_cast<unsigned>(ireg_[V_R + a]) : ri(V_R + a);
        if (v >= 0 && v < 4096) a_.cmp_imm(x, static_cast<unsigned>(v));
        else if (v < 0 && -v < 4096) a_.cmn_imm(x, static_cast<unsigned>(-v));
        else { a_.mov32(kT1, static_cast<std::uint32_t>(v)); a_.cmp(x, kT1); }
        set_field_from_flags(i.crfd(), a64::LT, a64::GT, a64::EQ, false);
        return;
    }
    case Op::cmpli: {
        std::uint32_t v = i.uimm();
        const bool raw = !analyzing_ && v == 0 && pend_[a] && only_eq(i.crfd());
        unsigned x = raw ? static_cast<unsigned>(ireg_[V_R + a]) : ri(V_R + a);
        if (v < 4096) a_.cmp_imm(x, v);
        else { a_.mov32(kT1, v); a_.cmp(x, kT1); }
        set_field_from_flags(i.crfd(), a64::LO, a64::HI, a64::EQ, false);
        return;
    }
    case Op::cmp: case Op::cmpl: {
        std::uint32_t bv = 0;
        if (known_reg(b, bv) && bv == 0) {
            const bool raw = !analyzing_ && pend_[a] && only_eq(i.crfd());
            unsigned x = raw ? static_cast<unsigned>(ireg_[V_R + a]) : ri(V_R + a);
            a_.cmp_imm(x, 0);
        } else {
            unsigned x = ri(V_R + a), y = ri(V_R + b);
            a_.cmp(x, y);
        }
        if (op == Op::cmp) set_field_from_flags(i.crfd(), a64::LT, a64::GT, a64::EQ, false);
        else set_field_from_flags(i.crfd(), a64::LO, a64::HI, a64::EQ, false);
        return;
    }
    case Op::andi_rc: case Op::andis_rc: {
        std::uint32_t m = op == Op::andi_rc ? i.uimm() : i.uimm() << 16;
        if (test_mask(d, a, m, 0)) return;
        unsigned x = ri(V_R + d);
        unsigned r = wi(V_R + a);
        if (m) logic_imm32(3, r, x, m);
        else a_.ands(r, x, a64::ZR);
        ci(V_R + a, r);
        set_field_from_flags(0, a64::LT, a64::GT, a64::EQ, false);
        return;
    }
    case Op::ori: case Op::oris: case Op::xori: case Op::xoris: {
        std::uint32_t m = (op == Op::ori || op == Op::xori) ? i.uimm() : i.uimm() << 16;
        if (!m && d == a) return;
        std::uint32_t x = 0;
        if (known_reg(d, x)) {
            unsigned r = wi(V_R + a);
            a_.mov32(r, (op == Op::ori || op == Op::oris) ? (x | m) : (x ^ m));
            ci(V_R + a, r);
            return;
        }
        unsigned s = ri(V_R + d);
        unsigned r = wi(V_R + a);
        if (m) logic_imm32((op == Op::ori || op == Op::oris) ? 1 : 2, r, s, m);
        else if (r != s) a_.mov(r, s);
        ci(V_R + a, r);
        return;
    }
    case Op::rlwinm: case Op::rlwimi: case Op::rlwnm:
        emit_rotate(i, op);
        return;
    case Op::and_: case Op::andc: case Op::or_: case Op::orc: case Op::xor_: case Op::nand: case Op::nor: case Op::eqv: {
        const bool move = b == d && (op == Op::or_ || op == Op::and_);
        if (move && d == a && i.rcbit() && !analyzing_ && pend_[d] && only_eq(0)) {
            a_.cmp_imm(static_cast<unsigned>(ireg_[V_R + d]), 0);
            set_field_from_flags(0, a64::LT, a64::GT, a64::EQ, false);
            return;
        }
        unsigned x = ri(V_R + d), y = b == d ? x : ri(V_R + b);
        unsigned r = wi(V_R + a, move ? static_cast<int>(x) : -1);
        if (i.rcbit() && (op == Op::and_ || op == Op::andc)) {
            a_.logic_reg(false, 3, op == Op::andc, r, x, y);
            ci(V_R + a, r);
            set_field_from_flags(0, a64::LT, a64::GT, a64::EQ, false);
            return;
        }
        switch (op) {
        case Op::and_: if (x == y) { if (r != x) a_.mov(r, x); } else a_.and_(r, x, y); break;
        case Op::andc: a_.bic(r, x, y); break;
        case Op::or_: if (x == y) { if (r != x) a_.mov(r, x); } else a_.orr(r, x, y); break;
        case Op::orc: a_.orn(r, x, y); break;
        case Op::xor_: a_.eor(r, x, y); break;
        case Op::nand: a_.and_(r, x, y); a_.mvn(r, r); break;
        case Op::nor: a_.orr(r, x, y); a_.mvn(r, r); break;
        default: a_.eon(r, x, y); break;
        }
        ci(V_R + a, r);
        if (i.rcbit()) { iscr_ = 0; record(ri(V_R + a)); }
        return;
    }
    case Op::extsb: case Op::extsh: case Op::cntlzw: {
        unsigned x = ri(V_R + d);
        unsigned r = wi(V_R + a);
        if (op == Op::extsb) a_.sxtb(r, x);
        else if (op == Op::extsh) a_.sxth(r, x);
        else a_.clz(r, x);
        ci(V_R + a, r);
        if (i.rcbit()) { iscr_ = 0; record(ri(V_R + a)); }
        return;
    }
    case Op::slw: case Op::srw: {
        unsigned x = ri(V_R + d), y = ri(V_R + b);
        if (op == Op::slw) {
            a_.lslv(kT1, x, y, true);
            set_i(V_R + a, kT1);
        } else {
            unsigned r = wi(V_R + a);
            a_.lsrv(r, x, y, true);
            ci(V_R + a, r);
        }
        if (i.rcbit()) { iscr_ = 0; record(ri(V_R + a)); }
        return;
    }
    case Op::srawi: {
        unsigned sh = i.sh();
        unsigned x = ri(V_R + d);
        if (sh == 0) {
            set_i(V_R + a, x);
            unsigned c = wi(V_CA);
            a_.movz(c, 0);
            ci(V_CA, c);
        } else {
            a_.tst_imm(x, (1u << sh) - 1);
            a_.cset(kT1, a64::NE);
            a_.logic_reg(false, 0, false, kT1, kT1, x, 1, 31);   // & (x >> 31)
            unsigned c = wi(V_CA);
            a_.mov(c, kT1);
            ci(V_CA, c);
            unsigned r = wi(V_R + a);
            a_.asr_imm(r, x, sh);
            ci(V_R + a, r);
        }
        if (i.rcbit()) { iscr_ = 0; record(ri(V_R + a)); }
        return;
    }
    case Op::sraw: {
        unsigned x = ri(V_R + d), y = ri(V_R + b);
        a_.sxtw(kT0, x);
        a_.asrv(kT1, kT0, y, true);
        a_.lslv(15, kT1, y, true);
        a_.cmp(15, kT0, true);
        a_.cset(15, a64::NE);
        a_.logic_reg(false, 0, false, 15, 15, x, 1, 31);
        unsigned c = wi(V_CA);
        a_.mov(c, 15);
        ci(V_CA, c);
        set_i(V_R + a, kT1);
        if (i.rcbit()) { iscr_ = 0; record(ri(V_R + a)); }
        return;
    }
    case Op::add: case Op::addc: case Op::adde: case Op::addze: case Op::addme: case Op::subf: case Op::subfc:
    case Op::subfe: case Op::subfze: case Op::subfme: case Op::neg: case Op::mullw: case Op::mulhw: case Op::mulhwu:
    case Op::divw: case Op::divwu:
        emit_arith(i, op);
        return;
    case Op::lwz: case Op::lwzu: case Op::lwzx: case Op::lwzux: case Op::lbz: case Op::lbzu: case Op::lbzx: case Op::lbzux:
    case Op::lhz: case Op::lhzu: case Op::lhzx: case Op::lhzux: case Op::lha: case Op::lhau: case Op::lhax: case Op::lhaux:
    case Op::lwbrx: case Op::lhbrx: case Op::lwarx:
        emit_load(i, op);
        return;
    case Op::stw: case Op::stwu: case Op::stwx: case Op::stwux: case Op::stb: case Op::stbu: case Op::stbx: case Op::stbux:
    case Op::sth: case Op::sthu: case Op::sthx: case Op::sthux: case Op::stwbrx: case Op::sthbrx: case Op::stwcx:
        emit_store(i, op);
        return;
    case Op::lmw: emit_lmw(pc, i, true); return;
    case Op::stmw: emit_lmw(pc, i, false); return;
    case Op::lswi: emit_string(i, true); return;
    case Op::stswi: emit_string(i, false); return;
    case Op::lfs: case Op::lfsu: case Op::lfsx: case Op::lfsux: case Op::lfd: case Op::lfdu: case Op::lfdx: case Op::lfdux:
        emit_fload(i, op);
        return;
    case Op::stfs: case Op::stfsu: case Op::stfsx: case Op::stfsux: case Op::stfd: case Op::stfdu: case Op::stfdx:
    case Op::stfdux: case Op::stfiwx:
        emit_fstore(i, op);
        return;
    case Op::psq_l: case Op::psq_lu: case Op::psq_lx: case Op::psq_lux:
    case Op::psq_st: case Op::psq_stu: case Op::psq_stx: case Op::psq_stux:
        emit_psq(i, op);
        return;
    case Op::b: case Op::bc: case Op::bclr: case Op::bcctr:
        emit_branch(pc, i, op);
        return;
    case Op::mcrf: case Op::crand: case Op::crandc: case Op::cror: case Op::crorc: case Op::crxor: case Op::crnand:
    case Op::crnor: case Op::creqv: case Op::mfcr: case Op::mtcrf: case Op::mcrxr:
        emit_cr(i, op);
        return;
    case Op::mfspr: case Op::mtspr: case Op::mftb: case Op::mfmsr: case Op::mtmsr: case Op::mfsr: case Op::mtsr:
    case Op::mfsrin: case Op::mtsrin:
        emit_spr(pc, i, op);
        return;
    case Op::sync: case Op::isync: case Op::eieio: case Op::dcbst: case Op::dcbf: case Op::dcbt: case Op::dcbtst:
    case Op::dcbi: case Op::icbi: case Op::tlbie: case Op::tlbsync:
        return;
    case Op::dcbz: case Op::dcbz_l: {
        unsigned ea = ea_x(a, b, false);
        int skip = new_label();
        a_.logic_imm(false, 0, kT0, ea, ~31u);
        io_check(kT0, skip);
        if (!opt_.zero_mem) a_.add_uxtw(kT0, xm_, kT0);
        if (opt_.zero_mem && !analyzing_) refs_.push_back({a_.pos(), a64::kHostRef});
        a_.ldstp(3, false, false, 2, a64::ZR, a64::ZR, kT0, 0);
        if (opt_.zero_mem && !analyzing_) refs_.push_back({a_.pos(), a64::kHostRef});
        a_.ldstp(3, false, false, 2, a64::ZR, a64::ZR, kT0, 16);
        bind(skip);
        return;
    }
    case Op::sc: {
        VSet keep = keep_set();
        save(keep);
        a_.movx(0, xc_);
        call_import(I_SC);
        restore(keep);
        return;
    }
    case Op::rfi:
        if (analyzing_) { cur().falls = false; path(kExit, P_FLUSH_ALL); return; }
        flush(flush_here());
        a_.movx(0, xc_);
        a_.mov32(1, pc);
        epilogue();
        load_import(kT0, I_RFI);
        a_.br(kT0);
        return;
    case Op::tw: case Op::twi:
        emit_trap(pc, i, op);
        return;
    case Op::eciwx: case Op::ecowx: case Op::lswx: case Op::stswx:
        if (!analyzing_) ++out_.invalid;
        emit_runtime_call(I_ILLEGAL, pc, i.w);
        return;
    default:
        break;
    }
    if (op >= Op::fdivs && op <= Op::mtfsf) {
        emit_fp(pc, i, op);
        return;
    }
    if (op >= Op::ps_sum0 && op <= Op::ps_merge11) {
        emit_ps(i, op);
        return;
    }
    if (!analyzing_) ++out_.invalid;
    emit_runtime_call(I_ILLEGAL, pc, i.w);
}

void Compiler::track(std::size_t k) {
    Insn i = insns_[k];
    Op op = ops_[k];
    bool have = false;
    unsigned dst = 0;
    std::uint32_t value = 0, x = 0;
    switch (op) {
    case Op::addi:
    case Op::addis:
        dst = i.rd();
        if (constant(i.ra(), x)) {
            have = true;
            value = x + (op == Op::addi ? static_cast<std::uint32_t>(i.simm()) : static_cast<std::uint32_t>(i.simm()) << 16);
        }
        break;
    case Op::ori: case Op::oris: case Op::xori: case Op::xoris:
        dst = i.ra();
        if (known_reg(i.rs(), x)) {
            have = true;
            std::uint32_t imm = (op == Op::ori || op == Op::xori) ? i.uimm() : i.uimm() << 16;
            value = (op == Op::ori || op == Op::oris) ? (x | imm) : (x ^ imm);
        }
        break;
    case Op::rlwinm:
        dst = i.ra();
        if (known_reg(i.rs(), x)) {
            have = true;
            value = GC_ROTL(x, i.sh()) & gcr::rotate_mask(i.mb(), i.me());
        }
        break;
    case Op::or_:
        dst = i.ra();
        if (i.rs() == i.rb() && known_reg(i.rs(), x)) {
            have = true;
            value = x;
        }
        break;
    default:
        break;
    }
    const Info& in = info_[k];
    if (!in.paths.empty()) forget_all();
    for (unsigned r = 0; r < 32; ++r)
        if (in.defs.has_i(V_R + r)) known_[r].known = false;
    if (have) known_[dst] = {true, value};
}

bool Compiler::keeps_pending(Op op, Insn i) const {
    switch (op) {
    case Op::lwz: case Op::lwzu: case Op::lwzx: case Op::lwzux: case Op::lbz: case Op::lbzu: case Op::lbzx: case Op::lbzux:
    case Op::lhz: case Op::lhzu: case Op::lhzx: case Op::lhzux: case Op::lha: case Op::lhau: case Op::lhax: case Op::lhaux:
    case Op::lwbrx: case Op::lhbrx: case Op::lwarx:
    case Op::stw: case Op::stwu: case Op::stwx: case Op::stwux: case Op::stb: case Op::stbu: case Op::stbx: case Op::stbux:
    case Op::sth: case Op::sthu: case Op::sthx: case Op::sthux: case Op::stwbrx: case Op::sthbrx: case Op::stwcx:
    case Op::lfs: case Op::lfsu: case Op::lfsx: case Op::lfsux: case Op::lfd: case Op::lfdu: case Op::lfdx: case Op::lfdux:
    case Op::stfs: case Op::stfsu: case Op::stfsx: case Op::stfsux: case Op::stfd: case Op::stfdu: case Op::stfdx:
    case Op::stfdux: case Op::stfiwx:
    case Op::psq_l: case Op::psq_lu: case Op::psq_lx: case Op::psq_lux:
    case Op::psq_st: case Op::psq_stu: case Op::psq_stx: case Op::psq_stux:
        return true;
    case Op::bc:
        if (!i.lk() && (i.bo() & 0x14) != 0x14) {
            std::uint32_t t = i.aa() ? static_cast<std::uint32_t>(i.bd()) : pcs_[k_] + i.bd();
            return t > pcs_[k_] && t < f_.end;
        }
        return false;
    default:
        return pure(op, i);
    }
}

bool Compiler::pure(Op op, Insn i) const {
    switch (op) {
    case Op::addi: case Op::addis: case Op::addic: case Op::addic_rc: case Op::subfic: case Op::mulli:
    case Op::cmpi: case Op::cmpli: case Op::cmp: case Op::cmpl: case Op::andi_rc: case Op::andis_rc:
    case Op::ori: case Op::oris: case Op::xori: case Op::xoris: case Op::rlwinm: case Op::rlwimi: case Op::rlwnm:
    case Op::and_: case Op::andc: case Op::or_: case Op::orc: case Op::xor_: case Op::nand: case Op::nor: case Op::eqv:
    case Op::extsb: case Op::extsh: case Op::cntlzw: case Op::slw: case Op::srw: case Op::sraw: case Op::srawi:
    case Op::add: case Op::addc: case Op::adde: case Op::addze: case Op::addme: case Op::subf: case Op::subfc:
    case Op::subfe: case Op::subfze: case Op::subfme: case Op::neg: case Op::mullw: case Op::mulhw: case Op::mulhwu:
    case Op::divw: case Op::divwu:
    case Op::mcrf: case Op::crand: case Op::crandc: case Op::cror: case Op::crorc: case Op::crxor: case Op::crnand:
    case Op::crnor: case Op::creqv: case Op::mfcr: case Op::mtcrf:
    case Op::fdivs: case Op::fsubs: case Op::fadds: case Op::fres: case Op::fmuls: case Op::fmsubs: case Op::fmadds:
    case Op::fnmsubs: case Op::fnmadds: case Op::fdiv: case Op::fsub: case Op::fadd: case Op::fsel: case Op::fmul:
    case Op::frsqrte: case Op::fmsub: case Op::fmadd: case Op::fnmsub: case Op::fnmadd: case Op::fcmpu: case Op::frsp:
    case Op::fctiwz: case Op::fcmpo: case Op::fneg: case Op::fmr: case Op::fnabs: case Op::fabs: case Op::mffs:
    case Op::ps_sum0: case Op::ps_sum1: case Op::ps_muls0: case Op::ps_muls1: case Op::ps_madds0: case Op::ps_madds1:
    case Op::ps_div: case Op::ps_sub: case Op::ps_add: case Op::ps_sel: case Op::ps_res: case Op::ps_mul:
    case Op::ps_rsqrte: case Op::ps_msub: case Op::ps_madd: case Op::ps_nmsub: case Op::ps_nmadd: case Op::ps_cmpu0:
    case Op::ps_cmpo0: case Op::ps_neg: case Op::ps_cmpu1: case Op::ps_mr: case Op::ps_cmpo1: case Op::ps_nabs:
    case Op::ps_abs: case Op::ps_merge00: case Op::ps_merge01: case Op::ps_merge10: case Op::ps_merge11:
        return true;
    case Op::mfspr:
        return i.spr() == 1 || i.spr() == 8 || i.spr() == 9 || (i.spr() >= 912 && i.spr() <= 919);
    case Op::mtspr:
        return i.spr() == 8 || i.spr() == 9;
    // Loads through the stack and small-data bases never reach hardware registers.
    case Op::lwz: case Op::lhz: case Op::lha: case Op::lbz: case Op::lfs: case Op::lfd:
        return i.ra() == 1 || i.ra() == 2 || i.ra() == 13;
    default:
        return false;
    }
}

void Compiler::external_entry() {
    // Keep the C address and the call to the body here, so a stack walk still identifies
    // the function. The two other branches are linked to shared adapters at image layout.
    out_.entries.push_back(static_cast<std::uint32_t>(a_.pos()));
    a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -32);
    a_.bl(0);   // set x27/x28 and load arguments
    a_.bl(8);   // internal entry
    a_.b(0);    // store results and return to C
}

void Compiler::generate() {
    a_.code.clear();
    label_pos_.clear();
    fixes_.clear();
    loads_.clear();
    tables_.clear();
    cold_.clear();
    refs_.clear();
    labels_.clear();
    for (auto pc : label_pcs_) labels_[pc] = new_label();
    external_entry();
    out_.entry = static_cast<std::uint32_t>(a_.pos());
    if (opt_.count_calls) {
        const unsigned base = opt_.zero_mem ? kXM : kT0;
        const unsigned off = opt_.zero_mem ? offsetof(gc_hot_state, calls) : 0;
        if (!opt_.zero_mem) load_import(base, "gcbe_calls");
        a_.ldrx(kT1, base, off);
        a_.add_imm(kT1, kT1, 1, true);
        a_.strx(kT1, base, off);
    }
    if (!f_.wrap.empty()) {
        // The wrapper can call the original from arbitrary C code. Give it a
        // separate C entry that establishes x27/x28 and bypasses the wrapper.
        const int original = new_label();
        a_.movx(0, kXC);
        fix(original, F_ADR);
        a_.adr(1, 0);
        load_import(kT0, "wrap_" + f_.wrap);
        a_.br(kT0);
        bind(original);
        external_entry();
    }
    if (!f_.hle.empty()) {
        a_.movx(0, kXC);
        load_import(kT0, "hle_" + f_.hle);
        a_.br(kT0);
        return;
    }
    if (!f_.entry.empty()) {
        // Fixed convention: every guest value is in the context, so only the return address is live.
        a_.ldstp(3, false, false, 3, a64::FP, a64::LR, a64::SP, -16);
        a_.movx(0, kXC);
        a_.mov32(1, f_.start);
        call_import("hle_" + f_.entry);
        a_.ldstp(3, true, false, 1, a64::FP, a64::LR, a64::SP, 16);
        if (f_.gate) {
            const int run = new_label();
            jz(0, run, false);
            a_.ret();
            bind(run);
        }
    }
    prologue();
    std::memset(pend_, 0, sizeof pend_);
    arg_moves(in_ & info_[0].live_in, false);
    reload(info_[0].live_in - in_);
    flags_ = {};
    packed_store_ = 0;
    for (std::size_t k = 0; k < n_; ++k) {
        k_ = k;
        iscr_ = fscr_ = 0;
        widened_ = 0;
        std::uint32_t pc = f_.start + 4 * static_cast<std::uint32_t>(k);
        if (label_pcs_.count(pc)) {
            resolve_all();
            bind(labels_[pc]);
            forget_all();
        }
        // Its register may hold another value from here on.
        for (unsigned v = 0; v < 32; ++v)
            if (pend_[v] && !info_[k].live_in.has_i(V_R + v)) pend_[v] = 0;
        // Pure instructions whose results are all dead are dropped.
        const Info& in = info_[k];
        const bool dead = dropped(k);
        if (!dead && !keeps_pending(ops_[k], insns_[k])) resolve_all();
        if (!dead) emit_insn(pcs_[k], insns_[k], ops_[k]);
        if (in.falls) {
            for (unsigned f = 0; f < 32; ++f)
                if (rep_out_[k][f] == REP_S && rep_in_[k + 1][f] == REP_D && !((widened_ >> f) & 1))
                    widen_home(f);
        }
        track(k);
    }
    if (!ended_) {
        k_ = n_;
        widened_ = 0;
        guest_tail(f_.end);
    }
}

bool Compiler::finish() {
    out_.body = a_.pos();
    for (std::size_t c = 0; c < cold_.size(); ++c) {
        iscr_ = fscr_ = 0;
        auto fn = cold_[c];
        fn();
    }
    schedule_code();
    for (auto& t : tables_) {
        bind(t.label);
        std::size_t base = a_.pos();
        for (int e : t.entries) {
            fixes_.push_back({a_.pos(), e, F_WORD, base});
            a_.emit(0);
        }
    }
    for (auto& fx : fixes_) {
        int target = label_pos_[static_cast<std::size_t>(fx.label)];
        if (target < 0) throw std::runtime_error("unbound label");
        std::int64_t off = (static_cast<std::int64_t>(target) - static_cast<std::int64_t>(fx.at)) * 4;
        std::uint32_t w = a_.code[fx.at];
        switch (fx.kind) {
        case F_IMM26:
            w |= static_cast<std::uint32_t>(off >> 2) & 0x03FFFFFFu;
            break;
        case F_IMM19:
            if (off < -(1 << 20) || off >= (1 << 20)) throw std::runtime_error("branch out of range");
            w |= (static_cast<std::uint32_t>(off >> 2) & 0x7FFFFu) << 5;
            break;
        case F_IMM14:
            if (off < -(1 << 15) || off >= (1 << 15)) return false;
            w |= (static_cast<std::uint32_t>(off >> 2) & 0x3FFFu) << 5;
            break;
        case F_ADR: {
            std::uint32_t imm = static_cast<std::uint32_t>(off) & 0x1FFFFFu;
            w |= ((imm & 3) << 29) | ((imm >> 2) << 5);
            break;
        }
        case F_WORD:
            w = static_cast<std::uint32_t>(static_cast<std::int32_t>((static_cast<std::int64_t>(target) -
                                                                      static_cast<std::int64_t>(fx.base)) * 4));
            break;
        }
        a_.code[fx.at] = w;
    }
    return true;
}

// Share a runtime address until the last LDR in a function would be out of
// range. DOL bindings stay local to each function as before. All distances are
// relative to the code section, so a cached image needs no host addresses.
void Compiler::place_literals(std::uint32_t start, std::map<std::string, std::uint32_t>& pool) {
    for (const auto& [literal, words] : loads_) {
        const auto& [name, binding] = literal;
        auto it = pool.find(name);
        const auto last = *std::max_element(words.begin(), words.end());
        std::uint32_t slot;
        if (!binding && it != pool.end() && start + 4 * last - it->second <= (1u << 20)) {
            slot = it->second;
        } else {
            if (a_.pos() & 1) a_.emit(0xD503201Fu);   // 8-byte alignment
            const auto byte = static_cast<std::uint32_t>(a_.pos() * 4);
            slot = start + byte;
            out_.relocs.push_back({byte, literal});
            a_.emit(0);
            a_.emit(0);
            if (!binding) pool[name] = slot;
        }
        for (auto word : words) {
            const std::int64_t off = std::int64_t(slot) - start - 4 * std::int64_t(word);
            if (off < -(1 << 20) || off >= (1 << 20)) throw std::runtime_error("literal out of range");
            a_.code[word] |= (static_cast<std::uint32_t>(off >> 2) & 0x7FFFFu) << 5;
        }
    }
}

// Host instruction scheduling (a64_sched.cpp) of the body and slow paths, before the tables and
// literals: blocks start where labels that branches, tables or entries use are bound. Patch sites
// move with their instructions.
void Compiler::schedule_code() {
    std::size_t end = a_.pos();
    std::vector<bool> leader;
    std::vector<std::uint8_t> refs;
    std::vector<int> target;
    auto flow = [&] {
        leader.assign(end + 1, false);
        target.assign(end, -1);
        refs.assign(end, 0);
        leader[0] = true;
        leader[std::min<std::size_t>(out_.entry, end)] = true;
        auto mark = [&](int label) {
            const int p = label_pos_[static_cast<std::size_t>(label)];
            if (p >= 0 && static_cast<std::size_t>(p) <= end) leader[static_cast<std::size_t>(p)] = true;
        };
        for (const auto& fx : fixes_) {
            mark(fx.label);
            const int p = label_pos_[static_cast<std::size_t>(fx.label)];
            if (fx.at < end && p >= 0 && (fx.kind == F_IMM26 || fx.kind == F_IMM19 || fx.kind == F_IMM14)) target[fx.at] = p;
        }
        for (const auto& t : tables_) {
            mark(t.fallback);
            for (int e : t.entries) mark(e);
        }
        for (const auto& a : refs_) refs[a.first] = a.second;
    };
    auto move = [&](const std::vector<std::uint32_t>& moved) {
        for (auto& fx : fixes_)
            if (fx.at < moved.size()) fx.at = moved[fx.at];
        for (auto& c : out_.calls) c.first = moved[c.first];
        for (auto& c : out_.external_calls) c.first = moved[c.first];
        for (auto& e : out_.entries) e = moved[e];
        for (auto& item : loads_)
            for (auto& word : item.second) word = moved[word];
        for (auto& a : refs_) a.first = moved[a.first];
    };
    flow();
    if (end > 4) {
        const std::vector<std::uint32_t> moved = a64::compact_a53(a_.code, leader, target, opt_.zero_mem);
        if (a_.code.size() != end) {
            move(moved);
            for (int& p : label_pos_)
                if (p >= 0) p = static_cast<int>(moved[static_cast<std::size_t>(p)]);
            out_.entry = moved[out_.entry];
            out_.body = moved[out_.body];
            end = a_.pos();
            flow();
        }
    }
    move(a64::schedule_a53(a_.code, end, leader, target, refs, opt_.zero_mem));
}

// Callers' r14-r31 and f14-f31 stay in host registers, and returns use the host's return address.
// So the value a function saves from one of them before its first write to it is not its caller's,
// and saving and restoring it, or LR, does nothing: those instructions become no-ops. The loads that
// restore registers then have dead results and are dropped (generate).
void Compiler::trim() {
    if (!eabi_) return;
    forward_jumps();
    auto nop = [&](std::size_t k) { insns_[k].w = 0x60000000u; ops_[k] = Op::ori; };
    auto label = [&](std::size_t k) { return label_pcs_.count(pcs_[k]) != 0; };
    auto target = [&](std::size_t k) { return insns_[k].aa() ? static_cast<std::uint32_t>(insns_[k].li()) : pcs_[k] + insns_[k].li(); };
    // _savegpr_N, _restgpr_N, _savefpr_N, _restfpr_N: one store or load after another through r11, then blr.
    auto saves = [&](std::uint32_t at) {
        if (!p_.image->in_text(at)) {
            const auto* f = opt_.dol_function(at);
            return f && (f->abi.flags & GCBE_REGISTER_HELPER);
        }
        const int callee = callee_at(at);
        if ((callee >= 0 && sums_[callee].fixed) || p_.save_context.count(at)) return false;
        unsigned last = 0;
        Op kind = Op::invalid;
        for (unsigned n = 0; n < 20; ++n, at += 4) {
            if (!p_.image->in_text(at) || site(at)) return false;
            const Insn i{p_.image->read32(at)};
            const Op op = gcr::decode(i);
            if (op == Op::bclr) return n && last == 31 && i.w == 0x4E800020u;
            if ((op != Op::stw && op != Op::lwz && op != Op::stfd && op != Op::lfd) || (n && op != kind) || i.ra() != 11) return false;
            if (n ? i.rd() != last + 1 : i.rd() < 14) return false;
            const int bytes = op == Op::stw || op == Op::lwz ? 4 : 8;
            if (i.simm() != -bytes * static_cast<int>(32 - i.rd())) return false;
            kind = op;
            last = i.rd();
        }
        return false;
    };
    bool leading = true, returns = !keeps_lr();
    std::uint32_t gw = 0, fw = 0;   // written so far
    int lr = -1;                     // the register mflr read LR into
    std::vector<std::size_t> reads;   // mflr
    for (std::size_t k = 0; k < n_; ++k) {
        if (k && label(k)) leading = false;
        const Op op = ops_[k];
        const Insn i = insns_[k];
        if (op == Op::b) {
            if (i.lk() && !site(pcs_[k]) && saves(target(k))) nop(k);
            else leading = false;
            continue;
        }
        if (!leading) continue;
        const bool entry_g = i.rd() >= 14 && !((gw >> i.rd()) & 1), entry_f = i.rd() >= 14 && !((fw >> i.rd()) & 1);
        if (i.ra() == 1) {
            if (op == Op::stw && (entry_g || (returns && static_cast<int>(i.rs()) == lr))) { nop(k); continue; }
            if (op == Op::stmw && i.rd() >= 14 && !(gw >> i.rd())) { nop(k); continue; }
            if ((op == Op::stfd || op == Op::psq_st) && entry_f) { nop(k); continue; }
            if (op == Op::stwu && i.rs() == 1) { gw |= 2u; continue; }
        }
        const Effects e = effects(op, i);
        if (e.barrier) { leading = false; continue; }
        gw |= e.gw;
        fw |= e.fw;
        if (op == Op::mfspr && i.spr() == 8) { lr = static_cast<int>(i.rd()); reads.push_back(k); }
        else if (lr >= 0 && ((e.gw >> lr) & 1)) lr = -1;
    }
    if (!returns) return;
    // mflr whose result nothing reads any more: it would count as a read of LR by this function.
    for (const std::size_t at : reads) {
        const unsigned r = insns_[at].rd();
        std::vector<char> seen(n_ + 1, 0);
        std::vector<std::size_t> work{at + 1};
        bool used = false;
        while (!work.empty() && !used) {
            std::size_t k = work.back();
            work.pop_back();
            for (; k < n_ && !seen[k]; ++k) {
                seen[k] = 1;
                const Op op = ops_[k];
                const Insn i = insns_[k];
                if (i.w == 0x60000000u) continue;
                if (op == Op::b) {
                    if (!i.lk() && target(k) >= f_.start && target(k) < f_.end) work.push_back((target(k) - f_.start) / 4);
                    break;   // a call or a tail branch: r is volatile
                }
                if (op == Op::bc) {
                    const std::uint32_t t = i.aa() ? static_cast<std::uint32_t>(i.bd()) : pcs_[k] + i.bd();
                    if (i.lk()) break;
                    if (t >= f_.start && t < f_.end) work.push_back((t - f_.start) / 4);
                    if ((i.bo() & 0x14) == 0x14) break;
                    continue;
                }
                if (op == Op::bclr || op == Op::bcctr) {
                    if (i.lk()) break;
                    if (op == Op::bcctr) used = true;   // a switch: every case would have to be followed
                    if ((i.bo() & 0x14) == 0x14) break;
                    continue;
                }
                const Effects e = effects(op, i);
                if (e.barrier ? (i.rd() == r || i.ra() == r || i.rb() == r || op == Op::stmw || op == Op::lmw) : ((e.gr >> r) & 1) != 0) {
                    used = true;
                    break;
                }
                if (!e.barrier && ((e.gw >> r) & 1)) break;
            }
        }
        if (!used && r != 1 && r < 14) nop(at);
    }
    // mtlr before a return.
    for (std::size_t k = 0; k < n_; ++k) {
        if (ops_[k] != Op::mtspr || insns_[k].spr() != 8) continue;
        for (std::size_t j = k + 1; j < n_ && !label(j); ++j) {
            const Op op = ops_[j];
            const Insn i = insns_[j];
            if (op == Op::bclr && i.w == 0x4E800020u) { nop(k); break; }
            if (op == Op::b && !i.lk() && (target(j) < f_.start || target(j) >= f_.end)) { nop(k); break; }
            if (op == Op::b || op == Op::bc || op == Op::bclr || op == Op::bcctr || (op == Op::mfspr && i.spr() == 8) ||
                (op != Op::lwzu && op != Op::psq_l && op != Op::lmw && effects(op, i).barrier)) break;
        }
    }
}

// Whether a native that this function calls reads the return address in its frame.
bool Compiler::keeps_lr() const {
    for (std::size_t k = 0; k < n_; ++k) {
        if (ops_[k] != Op::b && ops_[k] != Op::bc) continue;
        const Insn i = insns_[k];
        const auto target = (i.aa() ? 0 : pcs_[k]) + (ops_[k] == Op::b ? i.li() : i.bd());
        const int c = callee_at(target);
        if (c < 0) {
            const auto* f = opt_.dol_function(target);
            if (f && ((f->abi.flags & GCBE_KEEP_FRAME) || (!i.lk() && (f->abi.flags & GCBE_READS_LR)))) return true;
            continue;
        }
        const gcr::Function& callee = p_.functions[static_cast<std::size_t>(c)];
        if (callee.reads_frame || callee.switches) return true;
    }
    return false;
}

void Compiler::schedule() {
    std::size_t block = 0;
    for (std::size_t k = 0; k < n_; ++k) {
        if (label_pcs_.count(f_.start + 4 * static_cast<std::uint32_t>(k))) block = k;
        const Effects x = effects(ops_[k], insns_[k]);
        if (x.barrier) { block = k + 1; continue; }
        if (x.mem != 1) continue;
        std::size_t j = k;
        while (j > block && may_pass(x, effects(ops_[j - 1], insns_[j - 1]))) {
            std::swap(insns_[j], insns_[j - 1]);
            std::swap(ops_[j], ops_[j - 1]);
            std::swap(pcs_[j], pcs_[j - 1]);
            --j;
        }
    }
}

FunctionCode Compiler::run(std::uint32_t start, std::map<std::string, std::uint32_t>& pool) {
    decode();
    if (f_.hle.empty()) {
        trim();
        schedule();
        analyze();
        for (std::size_t k = 0; k < n_; ++k)
            for (auto& p : info_[k].paths)
                if (p.flags & (P_RELOAD | P_RELOAD_ALL)) has_calls_ = true;
        liveness();
        compute_fp_rep();
        crossing_ = VSet{};
        for (std::size_t k = 0; k < n_; ++k)
            for (auto& p : info_[k].paths) {
                if (!(p.flags & P_RELOAD) || p.target == kExit) continue;
                const VSet& t = p.target == kFall ? info_[k + 1].live_in : info_[static_cast<std::size_t>(p.target)].live_in;
                crossing_ |= t - p.defs;
            }
        leaf_ = !has_calls_;
        allocate();
        layout_frame();
    }
    const FunctionCode counts = out_;
    generate();
    if (!finish()) {
        short_branches_ = false;
        out_ = counts;
        generate();
        if (!finish()) throw std::runtime_error("branch out of range");
    }
    place_literals(start, pool);
    out_.code = std::move(a_.code);
    out_.instructions = n_;
    return std::move(out_);
}

Summary Compiler::summarize(std::vector<Site>& sites) {
    want_reads_ = true;
    decode();
    trim();
    schedule();
    analyze();
    liveness();
    sites = std::move(sites_);
    Summary s;
    s.in = info_[0].live_in & pass_set(false);
    if (exits_) s.out = ret_must_;
    s.reads = reads_;
    std::uint8_t sda = (written_.has_i(V_R + 2) ? 1u : 0u) | (written_.has_i(V_R + 13) ? 2u : 0u);
    for (std::size_t k = 0; k < n_; ++k)
        for (const Path& p : info_[k].paths) {
            if (p.flags & (P_RELOAD_ALL | P_FLUSH_ALL)) sda |= 3u;
            else if (p.callee < 0) {
                if (p.flags & P_ABI) { if (!eabi_) sda |= 3u; }
                else if (p.flags & P_RELOAD) sda |= 3u;
                else if (p.target == kExit && (p.flags & P_FLUSH) && !(p.flags & P_RET) && !eabi_) sda |= 3u;
            }
        }
    if (!ended_ && callee_at(f_.end) < 0 && !eabi_) sda |= 3u;
    s.writes_sda = sda;
    return s;
}

} // namespace

void sha1(const std::uint8_t* data, std::size_t size, std::uint8_t out[20]) {
    std::uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    auto rotl = [](std::uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); };
    auto block = [&](const std::uint8_t* p) {
        std::uint32_t w[80];
        for (unsigned t = 0; t < 16; ++t)
            w[t] = (std::uint32_t(p[4 * t]) << 24) | (std::uint32_t(p[4 * t + 1]) << 16) | (std::uint32_t(p[4 * t + 2]) << 8) | p[4 * t + 3];
        for (unsigned t = 16; t < 80; ++t) w[t] = rotl(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (unsigned t = 0; t < 80; ++t) {
            std::uint32_t f, k;
            if (t < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
            else if (t < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (t < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            std::uint32_t temp = rotl(a, 5) + f + e + k + w[t];
            e = d; d = c; c = rotl(b, 30); b = a; a = temp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    };
    std::size_t full = size / 64 * 64;
    for (std::size_t o = 0; o < full; o += 64) block(data + o);
    std::uint8_t tail[128] = {};
    std::size_t rest = size - full;
    std::memcpy(tail, data + full, rest);
    tail[rest] = 0x80;
    std::size_t len = rest + 1 + 8 <= 64 ? 64 : 128;
    std::uint64_t bits = std::uint64_t(size) * 8;
    for (unsigned n = 0; n < 8; ++n) tail[len - 1 - n] = static_cast<std::uint8_t>(bits >> (8 * n));
    for (std::size_t o = 0; o < len; o += 64) block(tail + o);
    for (unsigned n = 0; n < 5; ++n)
        for (unsigned b = 0; b < 4; ++b) out[4 * n + b] = static_cast<std::uint8_t>(h[n] >> (24 - 8 * b));
}

namespace {

void function_error(const gcr::Function& f, const std::exception& e, std::string& error) {
    char b[96];
    std::snprintf(b, sizeof b, "function %08X: ", f.start);
    error = b + std::string(e.what());
}

// Register conventions of the internal entries, a fixed point over direct calls and tail
// branches starting from empty sets. A function takes a passable value in its register when
// the value is live at its entry and modified before half or more of its call sites (those
// callers hold it in a register anyway; values most callers leave alone, like the unused
// argument registers a varargs prologue saves, stay in the context). It returns a result in its
// register when the result is modified on every path to every exit and half or more of the
// call sites use it. A function is analysed again when a convention it uses, or its own,
// changes; everything only grows, so this ends. Any convention is valid as long as callers and
// callee use the same one.
bool summarize_all(const gcr::Program& program, const Options& options, std::vector<Summary>& sums,
                   const Progress& progress, std::size_t total, std::string& error) {
    const auto& functions = program.functions;
    const std::size_t count = functions.size();
    sums.assign(count, Summary{});
    for (std::size_t n = 0; n < count; ++n)
    {
        sums[n].fixed = !functions[n].hle.empty() || !functions[n].wrap.empty() || !functions[n].entry.empty() || functions[n].exact;
        if (options.eabi && !functions[n].hle.empty() && functions[n].plain && functions[n].wrap.empty()) {
            sums[n].reads = pointer_set();
            sums[n].writes_sda = 0;
        }
    }
    std::vector<Summary> own(count);   // live passable values at the entry; results modified at every exit
    std::vector<std::vector<Site>> sites(count);
    std::vector<std::vector<std::size_t>> users(count);   // functions with call sites of each function
    std::vector<char> queued(count, 0);
    std::deque<std::size_t> work;
    auto requeue = [&](std::size_t n) {
        if (!queued[n]) { work.push_back(n); queued[n] = 1; }
    };
    auto vote = [&](std::size_t h) {
        Summary r;
        unsigned total = 0, in_i[32] = {}, in_f[NF] = {}, out_i[32] = {}, out_f[NF] = {};
        for (std::size_t g : users[h])
            for (const Site& site : sites[g]) {
                if (site.callee != h) continue;
                ++total;
                for (unsigned v = 0; v < 32; ++v) {
                    in_i[v] += site.modified.has_i(v);
                    out_i[v] += site.demanded.has_i(v);
                }
                for (unsigned v = 0; v < NF; ++v) {
                    in_f[v] += site.modified.has_f(v);
                    out_f[v] += site.demanded.has_f(v);
                }
            }
        if (!total) return r;
        for (unsigned v = 0; v < 32; ++v) {
            if (own[h].in.has_i(v) && 2 * in_i[v] >= total) r.in.add_i(v);
            if (own[h].out.has_i(v) && 2 * out_i[v] >= total) r.out.add_i(v);
        }
        for (unsigned v = 0; v < NF; ++v) {
            if (own[h].in.has_f(v) && 2 * in_f[v] >= total) r.in.add_f(v);
            if (own[h].out.has_f(v) && 2 * out_f[v] >= total) r.out.add_f(v);
        }
        return r;
    };
    auto update = [&](std::size_t n) {
        if (sums[n].fixed) return;
        Summary v = vote(n);
        VSet i = sums[n].in | v.in, o = sums[n].out | v.out;
        if (i == sums[n].in && o == sums[n].out) return;
        sums[n].in = i;
        sums[n].out = o;
        requeue(n);
        for (std::size_t u : users[n]) requeue(u);
    };
    // r1 always travels in its register: nearly every function uses the stack pointer.
    VSet r1;
    r1.add_i(V_R + 1);
    for (std::size_t n = 0; n < count; ++n)
        if (!sums[n].fixed) sums[n].in = sums[n].out = r1;
    // Analyses n; true when its call sites changed.
    std::vector<std::size_t> callees;
    auto analyse = [&](std::size_t n, bool& moved) {
        Summary s;
        std::vector<Site> here;
        try {
            Compiler c(program, functions[n], options, sums);
            s = c.summarize(here);
        } catch (const std::exception& e) {
            function_error(functions[n], e, error);
            return false;
        }
        callees.clear();
        for (const Site& site : here) callees.push_back(site.callee);
        std::sort(callees.begin(), callees.end());
        callees.erase(std::unique(callees.begin(), callees.end()), callees.end());
        own[n].in = own[n].in | s.in;
        own[n].out = own[n].out | s.out;
        own[n].reads = s.reads;
        own[n].writes_sda = s.writes_sda;
        moved = here != sites[n];
        sites[n] = std::move(here);
        return true;
    };
    // Every call site is recorded before the first vote: a vote over part of them could admit
    // a value that the complete vote rejects, and conventions never shrink.
    bool moved = false;
    std::size_t first = 0;
    for (std::size_t n = 0; n < count; ++n) {
        if (sums[n].fixed) continue;
        if (!analyse(n, moved)) return false;
        for (std::size_t c : callees) users[c].push_back(n);
        if (progress) progress(++first, total);
    }
    for (std::size_t n = 0; n < count; ++n) update(n);
    while (!work.empty()) {
        std::size_t n = work.front();
        work.pop_front();
        queued[n] = 0;
        if (!analyse(n, moved)) return false;
        update(n);
        if (moved)
            for (std::size_t c : callees) update(c);
    }
    // What a function reads includes what its callees read. Each function's last analysis
    // saw the final conventions: a change to one requeues the function and its callers.
    for (std::size_t n = 0; n < count; ++n)
        if (!sums[n].fixed) {
            sums[n].reads = own[n].reads;
            sums[n].writes_sda = own[n].writes_sda;
        }
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t n = 0; n < count; ++n) {
            if (sums[n].fixed) continue;
            VSet r = sums[n].reads;
            std::uint8_t w = sums[n].writes_sda;
            for (const Site& site : sites[n]) {
                r |= sums[site.callee].reads;
                w |= sums[site.callee].writes_sda;
            }
            if (r != sums[n].reads || w != sums[n].writes_sda) {
                sums[n].reads = r;
                sums[n].writes_sda = w;
                changed = true;
            }
        }
    }
    return true;
}

// The C stubs save FP/LR before calling the argument adapter. It returns to the
// stub with the internal register convention set up. The result adapter undoes
// the frame and returns to the original C caller. Only the GPR/FPR masks vary.
struct Adapters {
    explicit Adapters(bool zero) : zero_mem(zero) {}
    bool zero_mem;
    std::vector<std::uint32_t> hot_slots;
    a64::Asm a;
    using Key = std::pair<std::uint64_t, std::uint64_t>;
    std::map<Key, std::uint32_t> inputs, outputs;

    std::uint32_t get(const VSet& s, bool load) {
        auto& index = load ? inputs : outputs;
        auto [it, fresh] = index.try_emplace(Key{s.a, s.f}, static_cast<std::uint32_t>(4 * a.pos()));
        if (!fresh) return it->second;
        if (load) {
            // The C entry establishes the data base once for the entire
            // translated call chain. Keep a literal in range of each adapter.
            if (zero_mem && (hot_slots.empty() || 4 * a.pos() + 12 - hot_slots.back() > (1u << 20))) {
                if (a.pos() & 1) a.emit(0);
                hot_slots.push_back(static_cast<std::uint32_t>(4 * a.pos()));
                a.emit(0);
                a.emit(0);
                it->second = static_cast<std::uint32_t>(4 * a.pos());
            }
            a.add_imm(a64::FP, a64::SP, 0, true);
            a.ldstp(3, false, false, 2, kXC, kXM, a64::SP, 16);
            a.movx(kXC, 0);
            if (zero_mem) a.ldr_lit(kXM, -static_cast<std::int32_t>(4 * a.pos() - hot_slots.back()));
            else a.ldrx(kXM, kXC, offsetof(gc_ctx, mem));
        }
        for (unsigned v = 0; v < 32; ++v)
            if (s.has_i(v)) a.ldst_uimm(2, load, false, static_cast<unsigned>(arg_reg_i(v)), kXC, ctx_off_i(v));
        for (unsigned v = 0; v < NF; ++v)
            if (s.has_f(v)) a.ldst_uimm(3, load, true, static_cast<unsigned>(arg_reg_f(v)), kXC, ctx_off_f(v));
        if (!load) {
            a.ldstp(3, true, false, 2, kXC, kXM, a64::SP, 16);
            a.ldstp(3, true, false, 1, a64::FP, a64::LR, a64::SP, 32);
        }
        a.ret();
        return it->second;
    }
};

} // namespace

bool translate(const gcr::Program& program, const Options& options, std::vector<std::uint8_t>& blob, Stats& stats,
               const Progress& progress, std::string& error) {
    const auto& functions = program.functions;
    std::vector<Summary> sums;
    std::size_t first = 0;
    for (auto& f : functions) first += f.hle.empty() && f.wrap.empty() && f.entry.empty() && !f.exact;
    if (!summarize_all(program, options, sums, progress, first + functions.size(), error)) return false;
    static_assert(offsetof(gc_hot_state, gp) == 0);
    Adapters adapters(options.zero_mem);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> stubs;
    stubs.reserve(sums.size());
    for (const Summary& s : sums) stubs.push_back({adapters.get(s.in, true), adapters.get(s.out, false)});
    std::map<std::string, std::uint32_t> pool;
    std::vector<std::uint32_t> offset(functions.size());
    auto at = static_cast<std::uint32_t>(4 * adapters.a.pos());
    std::vector<FunctionCode> code(functions.size());
    for (std::size_t n = 0; n < functions.size(); ++n) {
        at = (at + 7) & ~7u;
        offset[n] = at;
        try {
            Compiler c(program, functions[n], options, sums);
            code[n] = c.run(at, pool);
            at += static_cast<std::uint32_t>(code[n].code.size() * 4);
        } catch (const std::exception& e) {
            function_error(functions[n], e, error);
            return false;
        }
        if (progress) progress(first + n + 1, first + functions.size());
    }
    std::uint32_t code_size = (at + 15) & ~15u;
    std::vector<std::uint8_t> text(code_size, 0);
    if (adapters.a.pos()) std::memcpy(text.data(), adapters.a.code.data(), 4 * adapters.a.pos());
    std::vector<std::string> imports;
    std::map<std::string, std::uint32_t> import_index;
    for (unsigned i = 0; i < I_COUNT; ++i) {
        import_index[kImportNames[i]] = i;
        imports.push_back(kImportNames[i]);
    }
    std::vector<gcbe_reloc> relocs;
    for (auto off : adapters.hot_slots) relocs.push_back({off, I_HOT});
    stats = Stats{};
    for (std::size_t n = 0; n < functions.size(); ++n) {
        auto& fc = code[n];
        auto branch = [&](std::uint32_t word, std::int64_t dest) {
            const auto off = dest - (offset[n] + std::int64_t(word) * 4);
            if (off < -(1ll << 27) || off >= (1ll << 27)) { error = "code image exceeds the branch range"; return false; }
            fc.code[word] |= static_cast<std::uint32_t>(off >> 2) & 0x03FFFFFFu;
            return true;
        };
        for (auto word : fc.entries) {
            if (!branch(word + 1, stubs[n].first) || !branch(word + 3, stubs[n].second)) return false;
        }
        // Direct calls enter at the callee's internal entry; resume points at its external entry.
        for (int external = 0; external < 2; ++external)
            for (auto& [word, target] : external ? fc.external_calls : fc.calls) {
                auto it = program.by_start.find(target);
                if (it == program.by_start.end()) { error = "call to a missing function"; return false; }
                std::int64_t entry = external ? 0 : 4 * std::int64_t(code[it->second].entry);
                if (!branch(word, offset[it->second] + entry)) return false;
            }
        for (auto& [byte, literal] : fc.relocs) {
            const auto& [name, binding] = literal;
            if (binding) {
                relocs.push_back({offset[n] + byte, binding});
                continue;
            }
            auto it = import_index.find(name);
            std::uint32_t index;
            if (it == import_index.end()) {
                index = static_cast<std::uint32_t>(imports.size());
                import_index[name] = index;
                imports.push_back(name);
            } else {
                index = it->second;
            }
            relocs.push_back({offset[n] + byte, index});
        }
        std::memcpy(text.data() + offset[n], fc.code.data(), fc.code.size() * 4);
        stats.instructions += fc.instructions;
        stats.spilled_values += fc.spilled;
        stats.body.push_back(static_cast<std::uint32_t>(4 * fc.body));
        stats.invalid += fc.invalid;
        stats.spin_loops += fc.spin_loops;
    }
    stats.functions = functions.size();

    stats.code_bytes = code_size;

    std::vector<std::uint8_t> names;
    for (auto& s : imports) {
        names.insert(names.end(), s.begin(), s.end());
        names.push_back(0);
    }
    while (names.size() % 8) names.push_back(0);
    gcbe_header h{};
    h.magic = GCBE_MAGIC;
    h.version = GCBE_VERSION;
    h.flags = (options.virtual_time ? GCBE_FLAG_VIRTUAL_TIME : 0) |
              (options.count_calls ? GCBE_FLAG_COUNT_CALLS : 0) |
              (options.discovered ? GCBE_FLAG_DISCOVERED : 0) |
              (options.zero_mem ? GCBE_FLAG_ZERO_MEM : 0);
    h.translator = GCBE_TRANSLATOR;
    h.dol_hash = gcr::fnv1a(program.image->bytes());
    sha1(program.image->bytes().data(), program.image->bytes().size(), h.dol_sha1);
    h.function_count = static_cast<std::uint32_t>(functions.size());
    h.import_count = static_cast<std::uint32_t>(imports.size());
    h.reloc_count = static_cast<std::uint32_t>(relocs.size());
    h.code_size = code_size;
    std::uint32_t pos = (sizeof h + 15) & ~15u;
    h.functions_offset = pos;
    pos += h.function_count * sizeof(gcbe_function);
    const std::uint32_t abi_offset = pos;
    pos += h.function_count * sizeof(gcbe_abi);
    h.imports_offset = pos;
    pos += static_cast<std::uint32_t>(names.size());
    h.relocs_offset = pos;
    pos += h.reloc_count * sizeof(gcbe_reloc);
    pos = (pos + 4095) & ~4095u;
    h.code_offset = pos;
    pos += code_size;
    h.file_size = pos;
    blob.assign(pos, 0);
    std::memcpy(blob.data(), &h, sizeof h);
    for (std::size_t n = 0; n < functions.size(); ++n) {
        gcbe_function f{functions[n].start, functions[n].end, offset[n],
                        static_cast<std::uint32_t>(code[n].code.size() * 4)};
        gcbe_abi abi{};
        if (functions[n].reads_frame || functions[n].switches) abi.flags |= GCBE_KEEP_FRAME;
        if (sums[n].reads.has_i(V_LR)) abi.flags |= GCBE_READS_LR;
        if (program.save_context.count(f.start)) abi.flags |= GCBE_SAVE_CONTEXT;
        else if (options.eabi && !sums[n].fixed) {
            abi.flags |= GCBE_LINKABLE;
            if (functions[n].register_helper) abi.flags |= GCBE_REGISTER_HELPER;
            if (sums[n].in == r1_set() && sums[n].out == r1_set() && code[n].entry <= UINT16_MAX / 4)
                abi.r1_offset = static_cast<std::uint16_t>(code[n].entry * 4);
        }
        std::memcpy(blob.data() + h.functions_offset + n * sizeof f, &f, sizeof f);
        std::memcpy(blob.data() + abi_offset + n * sizeof abi, &abi, sizeof abi);
    }
    std::memcpy(blob.data() + h.imports_offset, names.data(), names.size());
    std::memcpy(blob.data() + h.relocs_offset, relocs.data(), relocs.size() * sizeof(gcbe_reloc));
    std::memcpy(blob.data() + h.code_offset, text.data(), text.size());
    return true;
}

} // namespace gcbe
