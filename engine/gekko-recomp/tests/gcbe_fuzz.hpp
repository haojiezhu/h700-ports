// Differential test of the AArch64 backend against the C path: deterministic random Gekko
// functions (straight-line code, forward branches, counted loops, conditional returns and
// calls between functions) run with random register and memory states through both
// translations; the resulting gc_ctx and memory must match bit for bit (outside exact mode,
// the context's r5-r10 and f3-f8 after the outermost return are not compared).
//
// Register discipline: r1 stack, r10 data base, r11 small index; r9 is set from r10 at
// function entry and after calls, and only moved by update-form accesses. Other registers are
// random, except that after a call r5-r8 and f3-f8 are written before they are read: a callee
// may change them without returning them (EABI), and translated calls leave them undefined.
//
// The eabi program is for Options::eabi: functions save the callee-saved registers they write and LR
// in their frame, write them and the scratch registers before they read them, and some call through
// a pointer or end in a call. What the frames save (kSaveSize) is not compared.
#pragma once

#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace gcbef {

using W = std::uint32_t;

constexpr W kText = 0x80003100u;
constexpr W kData = 0x80100000u;      // r10 = kData + 0x1000
constexpr W kDataSize = 0x4000u;
constexpr W kStack = 0x80180000u;     // r1
constexpr W kStackLow = kStack - 0x1000u;
// lmw/stmw r14,8(r1) can reach byte 79. Keep those locals disjoint from
// callee saves, even when the backend removes all save/restore instructions.
constexpr std::int32_t kLocals = 8 + 18 * 4;
constexpr std::int32_t kFprSaves = kLocals + 18 * 4;
constexpr W kSaveSize = 18 * 4 + 4 * 16;

struct Function {
    W address = 0;
    bool leaf = true;
    std::vector<W> code;
};

class Gen {
public:
    explicit Gen(std::uint32_t seed, bool eabi = false) : rng_(seed), eabi_(eabi) {}

    std::vector<Function> program(unsigned leaves, unsigned others) {
        std::vector<Function> fns;
        W at = kText;
        for (unsigned n = 0; n < leaves + others; ++n) {
            Function f;
            f.address = at;
            f.leaf = n < leaves;
            leaf_addresses_.clear();
            for (unsigned k = 0; k < std::min(n, leaves); ++k) leaf_addresses_.push_back(fns[k].address);
            f.code = f.leaf ? leaf() : nonleaf(at);
            at += static_cast<W>(f.code.size() * 4);
            fns.push_back(f);
        }
        // Keep the random corpus above stable. One leaf is reached only by pointer
        // (r1 in/out), another gets register arguments/results by a direct call vote.
        auto append = [&](std::vector<W> code, bool leaf) {
            const W start = at;
            at += static_cast<W>(code.size() * 4);
            fns.push_back({start, leaf, std::move(code)});
            return start;
        };
        const W sp_only = append({d(36, 1, 10, 16), d(14, 3, 3, simm()), d(32, 4, 1, 0), 0x4E800020}, true);
        const W mixed = append({d(36, 1, 10, 20), d(14, 3, 3, simm()), 0x4E800020}, true);
        const W frame = 192;
        for (unsigned n = 0; n < 12; ++n) {
            std::vector<W> c{d(37, 1, 1, -static_cast<int>(frame)), spr(339, 0, 8), d(36, 0, 1, frame + 4)};
            auto target = [&](W addr) {
                c.push_back(d(15, 12, 0, static_cast<std::int16_t>(addr >> 16)));
                c.push_back(d(24, 12, 12, static_cast<std::int16_t>(addr)));
            };
            c.push_back(d(14, 3, 3, simm()));
            if (n == 0) {
                c.push_back(0x48000001u | ((mixed - at - static_cast<W>(4 * c.size())) & 0x03FFFFFC));
            } else {
                for (unsigned j = 0; j < 3; ++j) {
                    target(j == 1 && (n & 2) ? mixed : sp_only);
                    const bool lr = (n + j) & 1;
                    c.push_back(spr(467, 12, lr ? 8 : 9));
                    if (j == 1) c.push_back(d(11, 0, 3, 0));   // conditional call on one arm
                    c.push_back((j == 1 ? 0x4D800001u : 0x4E800001u) | (lr ? 0x20u : 0x420u));
                    c.push_back(d(36, 1, 10, 24 + 4 * j));
                }
            }
            c.push_back(d(14, 3, 3, simm()));
            c.push_back(d(32, 0, 1, frame + 4));
            c.push_back(spr(467, 0, 8));
            c.push_back(d(14, 1, 1, frame));
            if (n >= 4) {
                target(n & 1 ? mixed : sp_only);
                c.push_back(d(36, 12, 10, 40));
                c.push_back(d(32, 12, 10, 40));
                c.push_back(spr(467, 12, 9));
                c.push_back(0x4E800420);   // lwz r12,... / mtctr r12 / bctr
            } else c.push_back(0x4E800020);
            append(std::move(c), false);
        }
        return fns;
    }

private:
    std::mt19937 rng_;
    bool eabi_;
    std::vector<W> leaf_addresses_;

    unsigned pick(unsigned n) { return static_cast<unsigned>(rng_() % n); }
    bool chance(unsigned percent) { return pick(100) < percent; }
    W dreg() {
        static const W regs[] = {0, 2, 3, 4, 5, 6, 7, 8, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
        static const W eabi_regs[] = {0, 3, 4, 5, 6, 7, 8, 12, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
        return eabi_ ? eabi_regs[pick(sizeof eabi_regs / sizeof eabi_regs[0])] : regs[pick(sizeof regs / sizeof regs[0])];
    }
    W sreg() { return chance(10) ? 11 : (eabi_ && chance(10) ? (chance(50) ? 2 : 13) : dreg()); }
    W freg() { return pick(32); }
    W crb() { return pick(32); }
    std::int32_t simm() {
        switch (pick(4)) {
        case 0: return static_cast<std::int32_t>(pick(16)) - 8;
        case 1: return static_cast<std::int16_t>(rng_());
        case 2: return chance(50) ? 0x7FFF : -0x8000;
        default: return static_cast<std::int32_t>(pick(4096));
        }
    }

    static W d(W op, W rt, W ra, std::int32_t imm) { return (op << 26) | (rt << 21) | (ra << 16) | (W(imm) & 0xFFFF); }
    static W x(W rs, W ra, W rb, W xo, W rc = 0) { return (31u << 26) | (rs << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc; }
    static W xo(W rt, W ra, W rb, W xo, W oe, W rc) { return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (oe << 10) | (xo << 1) | rc; }
    static W m(W op, W rs, W ra, W sh, W mb, W me, W rc) { return (op << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc; }
    static W a(W op, W d, W fa, W fb, W fc, W xo, W rc = 0) { return (op << 26) | (d << 21) | (fa << 16) | (fb << 11) | (fc << 6) | (xo << 1) | rc; }
    static W xl(W bt, W ba, W bb, W xo) { return (19u << 26) | (bt << 21) | (ba << 16) | (bb << 11) | (xo << 1); }
    static W bc(W bo, W bi, std::int32_t off, W lk = 0) { return (16u << 26) | (bo << 21) | (bi << 16) | (W(off) & 0xFFFC) | lk; }
    static W spr(W op, W rs, W n) { return x(rs, n & 31, n >> 5, op); }

    // A memory operand (base, displacement) inside the data buffer or the stack area.
    void mem(W& base, std::int32_t& disp, unsigned align, bool leaf_stack) {
        unsigned which = pick(3);
        if (which == 0) { base = 10; disp = static_cast<std::int32_t>(pick(0x400) & ~(align - 1)) - 0x200; }
        else if (which == 1) { base = 9; disp = static_cast<std::int32_t>(pick(0x100) & ~(align - 1)) - 0x80; }
        else { base = 1; disp = leaf_stack ? -below() - static_cast<std::int32_t>(8 + (pick(0x80) & ~(align - 1))) : static_cast<std::int32_t>(8 + (pick(0x30) & ~(align - 1))); }
    }

    // A leaf's stack accesses stay clear of what a function that ends in a call to it saved there.
    std::int32_t below() const { return eabi_ ? 0x100 : 0; }

    W one(bool leaf) {
        W rd = dreg(), ra = sreg(), rb = sreg(), rc = chance(30);
        W oe = chance(20);
        W base;
        std::int32_t disp;
        switch (pick(48)) {
        case 0: return d(14, rd, ra, simm());                        // addi
        case 1: return d(15, rd, ra, simm());                        // addis
        case 2: return d(12 + pick(2), rd, ra, simm());              // addic(.)
        case 3: return d(8, rd, ra, simm());                         // subfic
        case 4: return d(7, rd, ra, simm());                         // mulli
        case 5: return d(11, pick(8) << 2, ra, simm());              // cmpwi
        case 6: return d(10, pick(8) << 2, ra, simm() & 0xFFFF);     // cmplwi
        case 7: return x(pick(8) << 2, ra, rb, chance(50) ? 0 : 32); // cmpw/cmplw
        case 8: return d(24 + pick(6), ra, dreg(), simm());          // ori oris xori xoris andi. andis.
        case 9: return m(21, ra, dreg(), pick(32), pick(32), pick(32), rc);   // rlwinm
        case 10: return m(20, ra, dreg(), pick(32), pick(32), pick(32), rc);  // rlwimi
        case 11: return m(23, ra, dreg(), rb, pick(32), pick(32), rc);        // rlwnm
        case 12: {
            static const W ops[] = {28, 60, 444, 412, 316, 476, 124, 284, 954, 922, 26, 24, 536, 792};
            // One source twice: mr and its and_ form.
            return x(ra, dreg(), chance(25) ? ra : rb, ops[pick(sizeof ops / sizeof ops[0])], rc);
        }
        case 13: return x(ra, dreg(), pick(32), 824, rc);            // srawi
        case 14: {
            static const W ops[] = {266, 10, 138, 202, 234, 40, 8, 136, 200, 232, 104, 235, 75, 11, 491, 459};
            W op = ops[pick(sizeof ops / sizeof ops[0])];
            bool no_oe = op == 75 || op == 11;
            return xo(rd, ra, rb, op, no_oe ? 0 : oe, rc);
        }
        case 15: case 16: case 17: {                                  // integer loads/stores, D-form
            static const W ops[] = {32, 33, 34, 35, 40, 41, 42, 43, 36, 37, 38, 39, 44, 45};
            W op = ops[pick(sizeof ops / sizeof ops[0])];
            bool update = op & 1;
            mem(base, disp, op == 32 || op == 33 || op == 36 || op == 37 ? 4 : 2, leaf);
            if (update) base = 9;
            if (update) disp = static_cast<std::int32_t>(pick(0x40) & ~3u) - 0x20;
            W r = (op >= 36 && op <= 39) || op >= 44 ? sreg() : rd;
            return d(op, r, base, disp);
        }
        case 18: case 19: {                                           // indexed loads/stores off r10 + r11
            static const W ops[] = {23, 87, 279, 343, 151, 215, 407, 534, 662, 790, 918, 55, 119, 311, 375, 183, 247, 439};
            W op = ops[pick(sizeof ops / sizeof ops[0])];
            bool update = op == 55 || op == 119 || op == 311 || op == 375 || op == 183 || op == 247 || op == 439;
            bool store = op == 151 || op == 215 || op == 407 || op == 662 || op == 918 || op == 183 || op == 247 || op == 439;
            return x(store ? sreg() : rd, update ? 9 : 10, 11, op);
        }
        case 20: {                                                    // lmw/stmw
            mem(base, disp, 4, leaf);
            W r = base == 1 && !leaf ? 18 + pick(14) : 14 + pick(18);
            if (base == 1 && !leaf) disp = 8;
            if (base == 1 && leaf) disp = -below() - 0x100;
            return d(chance(50) ? 46 : 47, r, base, disp);
        }
        case 21: {                                                    // lswi/stswi
            W nb = 1 + pick(12);
            bool load = chance(50);
            W start = (eabi_ && load) || chance(50) ? 14 + pick(10) : 12;
            return x(start, 10, nb, load ? 597 : 725);
        }
        case 22: return xl(pick(8) << 2, pick(8) << 2, 0, 0);         // mcrf
        case 23: {
            static const W ops[] = {257, 129, 449, 417, 193, 225, 33, 289};
            return xl(crb(), crb(), crb(), ops[pick(8)]);
        }
        case 24: return x(rd, 0, 0, 19);                               // mfcr
        case 25: return (31u << 26) | (sreg() << 21) | (pick(256) << 12) | (144u << 1);   // mtcrf
        case 26: return x(pick(8) << 2, 0, 0, 512);                    // mcrxr
        case 27: {                                                     // mfspr/mtspr XER LR CTR GQR
            static const W sprs[] = {1, 8, 9, 913, 914, 915, 916, 917, 918, 919};
            W n = sprs[pick(sizeof sprs / sizeof sprs[0])];
            if (n == 8 && eabi_) n = 1;   // only frames read LR
            if (chance(50)) return spr(339, rd, n);
            if (n == 9 || (n == 8 && !leaf)) return spr(339, rd, n);   // CTR counts the loops
            return spr(467, sreg(), n);
        }
        case 28: case 29: case 30: {                                   // fp arithmetic
            static const W ops[] = {18, 20, 21, 25, 28, 29, 30, 31, 23, 26};
            W op = ops[pick(sizeof ops / sizeof ops[0])];
            W prim = op == 23 || op == 26 ? 63 : (chance(50) ? 59 : 63);
            if (op == 26) return a(63, freg(), 0, freg(), 0, 26, rc);
            return a(prim, freg(), freg(), freg(), freg(), op, rc);
        }
        case 31: return a(59, freg(), 0, freg(), 0, 24, rc);           // fres
        case 32: {                                                     // fneg fabs fnabs fmr frsp fctiw fctiwz
            static const W ops[] = {40, 264, 136, 72, 12, 14, 15};
            return x(freg(), 0, freg(), ops[pick(7)], rc) | (63u << 26 ^ 31u << 26);
        }
        case 33: return (63u << 26) | ((pick(8) << 2) << 21) | (freg() << 16) | (freg() << 11) | ((chance(50) ? 0 : 32) << 1);   // fcmpu/fcmpo
        case 34: {                                                     // fpscr ops
            switch (pick(5)) {
            case 0: return (63u << 26) | (freg() << 21) | (583u << 1);                     // mffs
            case 1: return (63u << 26) | (pick(256) << 17) | (freg() << 11) | (711u << 1);  // mtfsf
            case 2: return (63u << 26) | ((pick(8) << 2) << 21) | (pick(16) << 12) | (134u << 1);   // mtfsfi
            case 3: return (63u << 26) | ((1 + pick(30)) << 21) | ((chance(50) ? 70u : 38u) << 1);  // mtfsb0/1
            default: return (63u << 26) | ((pick(8) << 2) << 21) | ((pick(8) << 2) << 16) | (64u << 1);   // mcrfs
            }
        }
        case 35: case 36: {                                            // fp loads/stores
            static const W ops[] = {48, 49, 50, 51, 52, 53, 54, 55};
            W op = ops[pick(8)];
            bool update = op & 1;
            mem(base, disp, op >= 50 && op <= 51 ? 8 : (op >= 54 ? 8 : 4), leaf);
            if (update) { base = 9; disp = static_cast<std::int32_t>(pick(0x40) & ~7u) - 0x20; }
            return d(op, freg(), base, disp);
        }
        case 37: {                                                     // fp indexed
            static const W ops[] = {535, 567, 599, 631, 663, 695, 727, 759, 983};
            W op = ops[pick(9)];
            bool update = op == 567 || op == 631 || op == 695 || op == 759;
            return x(freg(), update ? 9 : 10, 11, op);
        }
        case 38: case 39: case 40: {                                   // paired singles (A-form)
            static const W ops[] = {10, 11, 12, 13, 14, 15, 18, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31};
            return a(4, freg(), freg(), freg(), freg(), ops[pick(sizeof ops / sizeof ops[0])], rc);
        }
        case 41: {                                                     // paired singles (X-form)
            static const W ops[] = {0, 32, 40, 64, 72, 96, 136, 264, 528, 560, 592, 624};
            W op = ops[pick(sizeof ops / sizeof ops[0])];
            if (op == 0 || op == 32 || op == 64 || op == 96) return (4u << 26) | ((pick(8) << 2) << 21) | (freg() << 16) | (freg() << 11) | (op << 1);
            return (4u << 26) | (freg() << 21) | (freg() << 16) | (freg() << 11) | (op << 1) | rc;
        }
        case 42: case 43: {                                            // psq_l/psq_st (+u)
            W op = 56 + pick(2) + (chance(50) ? 4 : 0);
            bool update = op == 57 || op == 61;
            W b = update ? 9 : 10;
            std::int32_t o = static_cast<std::int32_t>(pick(0x100) & ~7u) - 0x80;
            return (op << 26) | (freg() << 21) | (b << 16) | (pick(2) << 15) | (pick(8) << 12) | (W(o) & 0xFFF);
        }
        case 44: {                                                     // psq_lx/stx (+ux)
            static const W ops[] = {6, 7, 38, 39};
            W op = ops[pick(4)];
            bool update = op >= 38;
            return (4u << 26) | (freg() << 21) | ((update ? 9u : 10u) << 16) | (11u << 11) | (pick(2) << 10) | (pick(8) << 7) | (op << 1);
        }
        case 45: return x(0, 10, 11, 1014);                             // dcbz
        case 46: return chance(50) ? x(rd, 10, 11, 20) : x(sreg(), 10, 11, 150, 1);   // lwarx / stwcx.
        default: return x(0, 0, 0, 598);                                // sync
        }
    }

    // Values for the registers a caller may not rely on: at an entry all scratch ones but the
    // arguments, and after a call.
    void scratch(std::vector<W>& c) {
        const W from = 14 + pick(18);
        c.push_back(d(12, 0, from, simm()));                                     // addic r0: XER[CA]
        c.push_back(d(14, 12, 0, simm()));
        c.push_back((31u << 26) | (from << 21) | (0xC7u << 12) | (144u << 1));   // mtcrf 0, 1, 5, 6, 7
        c.push_back(spr(467, from, 9));
        static const W fp[] = {0, 9, 10, 11, 12, 13};
        for (W f : fp) c.push_back((4u << 26) | (f << 21) | ((14 + pick(18)) << 11) | (72u << 1));   // ps_mr
    }
    void nonvolatile(std::vector<W>& c) {
        for (W r = 14; r < 32; ++r) c.push_back(d(32, r, 10, static_cast<std::int32_t>(pick(0x200) & ~3u)));
        for (W f = 14; f < 32; ++f) c.push_back((56u << 26) | (f << 21) | (10u << 16) | (pick(0x200) & ~7u));   // psq_l
    }

    // One exact single-precision op consuming fa/fb/fc and writing fd.
    // Fused ops stay in one() and ppc_tests.hpp: single_fma differs by 1 ULP from C's double-rounded fma.
    W single_op(W fd, W fa, W fb, W fc) {
        switch (pick(10)) {
        case 0: return a(59, fd, fa, fb, 0, 21);                         // fadds
        case 1: return a(59, fd, fa, fb, 0, 20);                         // fsubs
        case 2: return a(59, fd, fa, 0, fc, 25);                         // fmuls
        case 3: return a(59, fd, fa, fb, 0, 18);                         // fdivs
        case 4: return a(59, fd, 0, fb, 0, 24);                          // fres
        case 5: return a(63, fd, fa, fb, fc, 23);                        // fsel
        case 6: return (63u << 26) | (fd << 21) | (fb << 11) | (40u << 1);   // fneg
        case 7: return (63u << 26) | (fd << 21) | (fb << 11) | (264u << 1);  // fabs
        case 8: return (63u << 26) | (fd << 21) | (fb << 11) | (136u << 1);  // fnabs
        default: return (63u << 26) | (fd << 21) | (fb << 11) | ((chance(50) ? 72u : 12u) << 1);   // fmr / frsp
        }
    }

    void fp_consume(std::vector<W>& c, W f, W other, bool leaf) {
        W base;
        std::int32_t disp;
        mem(base, disp, 8, leaf);
        switch (pick(7)) {
        case 0: c.push_back(d(52, f, base, disp)); break;                // stfs
        case 1: c.push_back(d(54, f, base, disp)); break;                // stfd
        case 2: c.push_back((63u << 26) | ((pick(8) << 2) << 21) | (f << 16) | (other << 11)); break;   // fcmpu
        case 3: c.push_back((63u << 26) | (freg() << 21) | (f << 11) | (15u << 1)); break;              // fctiwz
        case 4: c.push_back(a(63, freg(), f, other, 0, 21)); break;      // fadd (double consumer)
        case 5: c.push_back(a(4, freg(), f, other, 0, 21)); break;       // ps_add (reads ps1)
        default: {
            unsigned q = pick(3);
            if (q == 0) c.push_back((4u << 26) | (freg() << 21) | (f << 16) | (other << 11) | ((chance(50) ? 560u : 624u) << 1));   // ps_merge01/11
            else c.push_back((60u << 26) | (f << 21) | (10u << 16) | ((q == 1 ? 0u : 1u) << 15) | (W(disp) & 0xFFF));               // psq_st w=0/1
            break;
        }
        }
    }

    // Straight-line block with optional structure (branches, loops, conditional returns, calls).
    void body(std::vector<W>& c, bool leaf, unsigned length) {
        for (unsigned n = 0; n < length; ++n) {
            unsigned kind = pick(100);
            if (kind < 8) {                    // compare + branch over 1-2 instructions
                W crf = pick(8);
                c.push_back(d(11, crf << 2, sreg(), simm()));
                unsigned skip = 1 + pick(2);
                c.push_back(bc(chance(50) ? 12 : 4, crf * 4 + pick(3), static_cast<std::int32_t>(4 * (skip + 1))));
                for (unsigned k = 0; k < skip; ++k) c.push_back(one(leaf));
            } else if (kind < 11) {            // branch on a random CR bit / always
                unsigned skip = 1 + pick(2);
                static const W bos[] = {12, 4, 20};
                c.push_back(bc(bos[pick(3)], crb(), static_cast<std::int32_t>(4 * (skip + 1))));
                for (unsigned k = 0; k < skip; ++k) c.push_back(one(leaf));
            } else if (kind < 14) {            // counted loop
                W r = eabi_ ? (chance(50) ? 12 : 14) : (12 + pick(3));
                c.push_back(d(14, r, 0, static_cast<std::int32_t>(1 + pick(4))));
                c.push_back(spr(467, r, 9));
                unsigned len = 1 + pick(3);
                for (unsigned k = 0; k < len; ++k) c.push_back(one(leaf));
                c.push_back(bc(16, 0, -static_cast<std::int32_t>(4 * len)));
            } else if (kind < 16 && leaf) {    // conditional return
                c.push_back(xl(chance(50) ? 12 : 4, crb(), 0, 16));
            } else if (kind < 22 && !leaf && !leaf_addresses_.empty()) {   // call a leaf
                W target = leaf_addresses_[pick(static_cast<unsigned>(leaf_addresses_.size()))];
                if (eabi_ && chance(50)) {          // through a pointer
                    c.push_back(d(15, 12, 0, static_cast<std::int16_t>(target >> 16)));
                    c.push_back(d(24, 12, 12, static_cast<std::int16_t>(target)));
                    c.push_back(spr(467, 12, 9));
                    c.push_back(d(14, 3 + pick(6), 0, simm()));
                    c.push_back(0x4E800421u);
                } else {
                    W here = call_base_ + static_cast<W>(c.size() * 4);
                    c.push_back((18u << 26) | ((target - here) & 0x03FFFFFC) | 1);
                }
                if (eabi_) scratch(c);
                c.push_back(d(14, 9, 10, 0x800));
                for (W r = 5; r <= 8; ++r) c.push_back(d(14, r, 0, simm()));
                for (W f = 3; f <= 8; ++f) c.push_back((4u << 26) | (f << 21) | ((14 + pick(18)) << 11) | (72u << 1));   // ps_mr
            } else if (kind < 27) {            // store, then a load at or next to its address
                W base;
                std::int32_t disp;
                mem(base, disp, 8, leaf);
                std::int32_t near = disp + static_cast<std::int32_t>(pick(9)) - 4;
                if (chance(70)) {
                    static const W stores[] = {36, 44, 38}, loads[] = {32, 40, 42, 34};   // stw sth stb / lwz lhz lha lbz
                    c.push_back(d(stores[pick(3)], sreg(), base, disp));
                    c.push_back(one(leaf));
                    c.push_back(d(loads[pick(4)], dreg(), base, near));
                } else {
                    bool dbl = chance(50);
                    c.push_back(d(dbl ? 54 : 52, freg(), base, disp));                          // stfs / stfd
                    c.push_back(one(leaf));
                    c.push_back(d(dbl ? 50 : 48, freg(), base, near & (dbl ? ~7 : ~3)));        // lfs / lfd
                }
            } else if (kind < 32) {            // single-precision chain (S registers, dead/live ps1)
                W fa = freg(), fb = freg(), fc = freg();
                W base;
                std::int32_t disp;
                mem(base, disp, 8, leaf);
                c.push_back(chance(30) ? ((56u << 26) | (fa << 21) | (10u << 16) | ((chance(50) ? 1u : 0u) << 15) | (W(disp) & 0xFFF))   // psq_l w=0/1
                                       : d(48, fa, base, disp));                                                                         // lfs
                c.push_back(d(48, fb, base, disp + 4));
                c.push_back(d(48, fc, base, disp));
                unsigned steps = 2 + pick(4);
                for (unsigned k = 0; k < steps; ++k) {
                    W dst = k + 1 == steps && chance(30) ? (1 + pick(2)) : (chance(50) ? fa : fb);
                    c.push_back(single_op(dst, fa, fb, fc));
                    if (dst != fa && dst != fb) fa = dst;
                }
                fp_consume(c, fa, fb, leaf);
            } else if (kind < 36) {            // S/D diamond or conditional merge
                W fa = freg(), fb = freg();
                W base;
                std::int32_t disp;
                mem(base, disp, 8, leaf);
                bool diamond = chance(60);
                if (diamond) {
                    c.push_back(bc(chance(50) ? 12 : 4, crb(), 12));                    // -> else (2 insns)
                    c.push_back(d(chance(70) ? 48 : 50, fa, base, disp));               // then: lfs or lfd
                    c.push_back((18u << 26) | 8u);                                      // b join
                    bool s2 = chance(50);
                    c.push_back(d(s2 ? 48 : 50, fa, base, s2 ? disp + 4 : disp));       // else: lfs or lfd
                } else {
                    c.push_back(d(48, fa, base, disp));                                 // lfs (S)
                    c.push_back(bc(chance(50) ? 12 : 4, crb(), 8));                     // -> join
                    c.push_back(chance(50) ? d(50, fa, base, disp) : a(63, fa, fa, fb, 0, 21));   // widen to D on one arm
                }
                c.push_back(single_op(fa, fa, fb, fa));
                fp_consume(c, fa, fb, leaf);
            } else if (kind < 39) {            // counted loop carrying S across backedge (or widening inside)
                W fa = freg(), fb = freg(), r = eabi_ ? (chance(50) ? 12 : 14) : (12 + pick(3));
                W base;
                std::int32_t disp;
                mem(base, disp, 8, leaf);
                c.push_back(d(48, fa, base, disp));                                     // lfs fa (S)
                c.push_back(d(48, fb, base, disp + 4));                                 // lfs fb (S)
                c.push_back(d(14, r, 0, static_cast<std::int32_t>(1 + pick(4))));
                c.push_back(spr(467, r, 9));
                c.push_back(chance(40) ? a(63, fa, fa, fb, 0, 21) : single_op(fa, fa, fb, fa));   // fadd (D) or single (S)
                c.push_back(bc(16, 0, -4));                                             // bdnz -4
                fp_consume(c, fa, fb, leaf);
            } else if (kind < 42 && !leaf && !leaf_addresses_.empty()) {   // S live across a call (d8-d15) + f1/f2 ABI
                W cs = 14 + pick(13);                                                   // callee-saved f14-f26
                W base;
                std::int32_t disp;
                mem(base, disp, 8, leaf);
                c.push_back(d(48, cs, base, disp));                                     // lfs cs (S)
                c.push_back(d(48, 1, base, disp + 4));                                  // lfs f1 (S -> arg)
                c.push_back(d(48, 2, base, disp));                                      // lfs f2 (S -> arg)
                W target = leaf_addresses_[pick(static_cast<unsigned>(leaf_addresses_.size()))];
                if (eabi_ && chance(30)) {                                              // indirect call with S live across it
                    c.push_back(d(15, 12, 0, static_cast<std::int16_t>(target >> 16)));
                    c.push_back(d(24, 12, 12, static_cast<std::int16_t>(target)));
                    c.push_back(spr(467, 12, 9));
                    c.push_back(0x4E800421u);
                } else {
                    W here = call_base_ + static_cast<W>(c.size() * 4);
                    c.push_back((18u << 26) | ((target - here) & 0x03FFFFFC) | 1);
                }
                if (eabi_) scratch(c);
                c.push_back(d(14, 9, 10, 0x800));
                for (W r = 5; r <= 8; ++r) c.push_back(d(14, r, 0, simm()));
                for (W f = 3; f <= 8; ++f) c.push_back((4u << 26) | (f << 21) | ((14 + pick(18)) << 11) | (72u << 1));
                c.push_back(single_op(cs, cs, 1, 2));
                fp_consume(c, cs, 1, leaf);
            } else {
                c.push_back(one(leaf));
            }
        }
    }

    std::vector<W> leaf() {
        std::vector<W> c;
        c.push_back(d(14, 9, 10, 0x800));      // r9 = r10 + 0x800
        if (eabi_) { nonvolatile(c); scratch(c); }
        body(c, true, 6 + pick(20));
        c.push_back(0x4E800020u);              // blr
        return c;
    }

    W call_base_ = 0;

    std::vector<W> nonleaf(W at) {
        std::vector<W> c;
        call_base_ = at;
        if (eabi_) return frame(c);
        c.push_back(spr(339, 0, 8));           // mflr r0
        c.push_back(d(36, 0, 1, 4));           // stw r0, 4(r1)
        c.push_back(d(37, 1, 1, -64));         // stwu r1, -64(r1)
        c.push_back(d(14, 9, 10, 0x800));
        body(c, false, 8 + pick(24));
        c.push_back(d(32, 0, 1, 68));          // lwz r0, 68(r1)
        c.push_back(d(14, 1, 1, 64));          // addi r1, r1, 64
        c.push_back(spr(467, 0, 8));           // mtlr r0
        c.push_back(0x4E800020u);
        return c;
    }

    // A function as compilers write them.
    std::vector<W> frame(std::vector<W>& c) {
        const std::int32_t size = kLocals + static_cast<std::int32_t>(kSaveSize);
        const W gpr = 14 + pick(18);
        c.push_back(d(37, 1, 1, -size));       // stwu r1, -size(r1)
        c.push_back(spr(339, 0, 8));           // mflr r0
        c.push_back(d(36, 0, 1, size + 4));    // stw r0, size + 4(r1)
        auto slot = [](W r) { return kLocals + 4 * static_cast<std::int32_t>(r - 14); };
        if (chance(30)) c.push_back(d(47, gpr, 1, slot(gpr)));                                        // stmw
        else for (W r = gpr; r < 32; ++r) c.push_back(d(36, r, 1, slot(r)));
        for (W f = 28; f < 32; ++f) {
            const std::int32_t at = kFprSaves + 16 * static_cast<std::int32_t>(f - 28);
            c.push_back(d(54, f, 1, at));                                                             // stfd
            c.push_back((60u << 26) | (f << 21) | (1u << 16) | static_cast<W>(at + 8));               // psq_st
        }
        c.push_back(d(14, 9, 10, 0x800));
        nonvolatile(c);
        scratch(c);
        body(c, false, 8 + pick(24));
        for (W f = 28; f < 32; ++f) {
            const std::int32_t at = kFprSaves + 16 * static_cast<std::int32_t>(f - 28);
            c.push_back((56u << 26) | (f << 21) | (1u << 16) | static_cast<W>(at + 8));               // psq_l
            c.push_back(d(50, f, 1, at));                                                             // lfd
        }
        for (W r = gpr; r < 32; ++r) c.push_back(d(32, r, 1, slot(r)));
        c.push_back(d(32, 0, 1, size + 4));
        c.push_back(spr(467, 0, 8));           // mtlr r0
        c.push_back(d(14, 1, 1, size));
        if (chance(30)) {                      // a tail call
            const W target = leaf_addresses_[pick(static_cast<unsigned>(leaf_addresses_.size()))];
            c.push_back((18u << 26) | ((target - call_base_ - static_cast<W>(c.size() * 4)) & 0x03FFFFFC));
        } else {
            c.push_back(0x4E800020u);
        }
        return c;
    }
};

inline std::vector<Function> program(std::uint32_t seed, bool eabi = false) { return Gen(seed, eabi).program(120, 280); }

} // namespace gcbef
