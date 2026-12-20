#include "discover.hpp"

#include "ppc.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <set>

namespace gcr {

const char* found_name(Found f) {
    switch (f) {
    case Found::entry: return "entry";
    case Found::call: return "call";
    case Found::tail: return "tail";
    case Found::pointer: return "pointer";
    case Found::code_ref: return "code_ref";
    case Found::gap: return "gap";
    }
    return "?";
}

std::vector<FunctionSymbol> discovered_symbols(const std::vector<Discovered>& functions) {
    std::vector<FunctionSymbol> out;
    out.reserve(functions.size());
    for (const auto& f : functions) {
        char name[16];
        std::snprintf(name, sizeof name, "fn_%08X", f.start);
        out.push_back({f.start, f.end - f.start, name});
    }
    return out;
}

namespace {

constexpr std::uint32_t kNop = 0x60000000u, kBlr = 0x4E800020u, kMflrR0 = 0x7C0802A6u;
constexpr unsigned kCtr = 9;
constexpr unsigned kMaxCases = 4096;

bool is_padding(std::uint32_t w) { return w == 0 || w == kNop; }
bool always(Insn i) { return (i.bo() & 0x14) == 0x14; }
bool strong(Found f) { return f == Found::entry || f == Found::call || f == Found::tail; }

// stwu r1,-N(r1) or mflr r0: how compiled functions set up their frame.
bool is_prologue(std::uint32_t w) { return (w & 0xFFFF8000u) == 0x94218000u || w == kMflrR0; }

bool is_call(std::uint32_t w) {
    Insn i{w};
    return decode(i) == Op::b && i.lk();
}

// Execution never continues from this word to the next.
bool ends_flow(std::uint32_t w) {
    Insn i{w};
    switch (decode(i)) {
    case Op::b: return !i.lk();
    case Op::bc:
    case Op::bclr:
    case Op::bcctr: return !i.lk() && always(i);
    case Op::rfi: return true;
    default: return is_padding(w);
    }
}

std::uint32_t branch_target(Insn i, Op op, std::uint32_t pc) {
    if (op == Op::b) return i.aa() ? static_cast<std::uint32_t>(i.li()) : pc + i.li();
    return i.aa() ? static_cast<std::uint32_t>(i.bd()) : pc + i.bd();
}

// What a GPR holds as far as jump tables and code addresses are concerned.
struct Value {
    enum Kind : std::uint8_t { unknown, constant, indexed, loaded } kind = unknown;
    std::uint32_t v = 0;   // constant; base of an indexed address; table of a loaded entry
};

class Discovery {
public:
    explicit Discovery(const Image& image);
    std::vector<Discovered> run(DiscoveryStats& stats);
    void add_module_entries(const std::vector<ModuleEntry>& entries) {
        for (const auto& e : entries) {
            if (e.call) module_calls_.push_back(e.address);
            else if (!(e.address & 3) && image_.in_text(e.address)) pointers_.push_back({0, e.address});   // held in a module, no data word
        }
    }

private:
    struct Extent {
        std::uint32_t end = 0;
        bool valid = true;      // no invalid instruction reached
        bool complete = true;   // every indirect jump inside a stack frame resolved
        bool cond_return = false;
        std::size_t found_from = 0, found_to = 0;   // what the analysis found, in found_
    };
    struct Regs {
        std::array<Value, 32> gpr{};
        Value ctr;
        int bound = -1;   // last cmplwi immediate: the jump table's highest index
        bool frame = false;
    };

    static void clobber(Regs& r) {
        for (unsigned n : {0u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u}) r.gpr[n] = {};
        r.ctr = {};
    }

    Extent analyze(std::uint32_t start);
    void walk(std::uint32_t pc, Regs r);
    void track(Insn i, Op op, Regs& r);
    void branch(std::uint32_t target, const Regs& r);
    void leave(std::uint32_t target, bool frame);
    bool beyond_end_is_tail(std::uint32_t target) const;
    bool jump_table(const Regs& r);
    void code_ref(std::uint32_t address);

    bool add(std::uint32_t address, Found found);
    bool follows_end(std::uint32_t address) const;
    std::uint32_t section_end(std::uint32_t address) const;
    bool seen(std::uint32_t pc) const { return stamp_[(pc - text_lo_) / 4] == epoch_; }
    void mark(std::uint32_t pc) { stamp_[(pc - text_lo_) / 4] = epoch_; }
    std::uint32_t word(std::uint32_t a) const { return image_.read32(a); }

    const Image& image_;
    std::uint32_t text_lo_ = 0xFFFFFFFFu, text_hi_ = 0;
    std::map<std::uint32_t, Found> starts_;
    std::set<std::uint32_t> rejected_, labels_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> pointers_;   // data word, text address it holds
    std::vector<std::uint32_t> module_calls_;

    // Per round.
    std::set<std::uint32_t> table_words_;
    std::vector<std::pair<std::uint32_t, Found>> found_;
    std::vector<std::uint32_t> new_labels_, new_table_words_, crossed_;
    DiscoveryStats round_;

    // Per analysis.
    std::uint32_t start_ = 0, limit_ = 0, epoch_ = 0;
    Extent cur_;
    std::vector<std::uint32_t> stamp_;
    std::vector<std::pair<std::uint32_t, Regs>> work_;
    std::vector<std::uint32_t> later_;
};

Discovery::Discovery(const Image& image) : image_(image) {
    for (const auto& s : image.sections())
        if (s.text && s.size) {
            text_lo_ = std::min(text_lo_, s.address);
            text_hi_ = std::max(text_hi_, s.address + s.size);
        }
    if (text_hi_ > text_lo_) stamp_.assign((text_hi_ - text_lo_) / 4, 0);
    for (const auto& s : image.sections()) {
        if (s.text) continue;
        for (std::uint32_t a = s.address; a + 4 <= s.address + s.size; a += 4) {
            std::uint32_t v = image.read32(a);
            if (!(v & 3) && image.in_text(v)) pointers_.push_back({a, v});
        }
    }
}

std::uint32_t Discovery::section_end(std::uint32_t address) const {
    for (const auto& s : image_.sections())
        if (s.text && address >= s.address && address < s.address + s.size) return s.address + (s.size & ~3u);
    return address;
}

bool Discovery::follows_end(std::uint32_t address) const {
    for (const auto& s : image_.sections())
        if (s.text && s.address == address) return true;
    return ends_flow(word(address - 4));
}

bool Discovery::add(std::uint32_t address, Found found) {
    if ((address & 3) || !image_.in_text(address) || rejected_.count(address)) return false;
    auto it = starts_.find(address);
    if (it != starts_.end()) {
        if (strong(found) && !strong(it->second)) it->second = found;
        return false;
    }
    // Code runs into it: a secondary entry for build_program, unless a noreturn call precedes it.
    if (strong(found) && found != Found::entry && !follows_end(address) && !is_call(word(address - 4)))
        return false;
    if (!strong(found) && (labels_.count(address) || !follows_end(address))) return false;
    starts_[address] = found;
    return true;
}

void Discovery::code_ref(std::uint32_t address) {
    if (!(address & 3) && image_.in_text(address)) found_.push_back({address, Found::code_ref});
}

void Discovery::track(Insn i, Op op, Regs& r) {
    auto& g = r.gpr;
    auto constant = [](std::uint32_t v) { return Value{Value::constant, v}; };
    switch (op) {
    case Op::addis:
        if (i.ra() == 0) g[i.rd()] = constant(i.uimm() << 16);
        else g[i.rd()] = g[i.ra()].kind == Value::constant ? constant(g[i.ra()].v + (i.uimm() << 16)) : Value{};
        return;
    case Op::addi:
        if (i.rd() == 1 && i.ra() == 1 && i.simm() > 0) r.frame = false;
        if (i.ra() == 0) {
            g[i.rd()] = constant(static_cast<std::uint32_t>(i.simm()));
        } else if (g[i.ra()].kind == Value::constant) {
            g[i.rd()] = constant(g[i.ra()].v + i.simm());
            code_ref(g[i.rd()].v);
        } else {
            g[i.rd()] = {};
        }
        return;
    case Op::ori:
        if (g[i.rs()].kind == Value::constant) {
            g[i.ra()] = constant(g[i.rs()].v | i.uimm());
            code_ref(g[i.ra()].v);
        } else {
            g[i.ra()] = {};
        }
        return;
    case Op::add: {
        Value a = g[i.ra()], b = g[i.rb()];
        if (a.kind == Value::constant && b.kind != Value::constant) g[i.rd()] = {Value::indexed, a.v};
        else if (b.kind == Value::constant && a.kind != Value::constant) g[i.rd()] = {Value::indexed, b.v};
        else g[i.rd()] = {};
        return;
    }
    case Op::lwzx: {
        Value a = g[i.ra()], b = g[i.rb()];
        if (a.kind == Value::constant && b.kind != Value::constant) g[i.rd()] = {Value::loaded, a.v};
        else if (b.kind == Value::constant && a.kind != Value::constant) g[i.rd()] = {Value::loaded, b.v};
        else g[i.rd()] = {};
        return;
    }
    case Op::lwz:
        if (i.rd() == 1) r.frame = false;
        g[i.rd()] = g[i.ra()].kind == Value::indexed ? Value{Value::loaded, g[i.ra()].v + i.simm()} : Value{};
        return;
    case Op::or_:
        if (i.ra() == 1) r.frame = false;
        g[i.ra()] = i.rs() == i.rb() ? g[i.rs()] : Value{};
        return;
    case Op::stwu:
        if (i.rs() == 1 && i.ra() == 1 && i.simm() < 0) r.frame = true;
        return;
    case Op::stwux:
        if (i.rs() == 1 && i.ra() == 1) r.frame = true;
        return;
    case Op::mtspr:
        if (i.spr() == kCtr) r.ctr = g[i.rs()];
        return;
    case Op::cmpli:
        if (!(i.w & 0x00200000u)) r.bound = static_cast<int>(i.uimm());
        return;
    default:
        // Conservative: whichever of the two fields is the destination loses its value.
        g[i.rd()] = {};
        g[i.ra()] = {};
        return;
    }
}

// Register values follow the first path that reaches a block: MWCC loads a jump table's
// base into a saved register once, often blocks away from the bctr.
void Discovery::walk(std::uint32_t pc, Regs r) {
    for (;; pc += 4) {
        if (pc >= limit_ || seen(pc)) return;
        mark(pc);
        cur_.end = std::max(cur_.end, pc + 4);
        Insn i{word(pc)};
        Op op = decode(i);
        if (i.w == 0 || op == Op::invalid) {
            cur_.valid = false;
            return;
        }
        switch (op) {
        case Op::b:
        case Op::bc: {
            std::uint32_t t = branch_target(i, op, pc);
            if (i.lk()) {
                if (t != pc + 4 && image_.in_text(t)) found_.push_back({t, Found::call});
                clobber(r);
                continue;
            }
            if (op == Op::bc && !always(i)) {
                if (t == start_ || (t > start_ && t < limit_)) work_.push_back({t, r});
                else leave(t, r.frame);
                continue;
            }
            if (t != pc) branch(t, r);
            return;
        }
        case Op::bclr:
            if (i.lk()) {
                clobber(r);
                continue;
            }
            if (always(i)) return;
            cur_.cond_return = true;
            continue;
        case Op::bcctr:
            if (i.lk()) {
                clobber(r);
                continue;
            }
            if (jump_table(r)) {
                if (always(i)) return;
                continue;
            }
            if (r.frame) {
                // A jump that leaves its stack frame behind stays in the function.
                ++round_.unresolved_jumps;
                cur_.complete = false;
                continue;
            }
            if (always(i)) return;
            continue;
        case Op::rfi:
            return;
        default:
            track(i, op, r);
            continue;
        }
    }
}

void Discovery::branch(std::uint32_t t, const Regs& r) {
    if (!image_.in_text(t)) return;
    if (t < start_ || t >= limit_) {
        leave(t, r.frame);
        return;
    }
    if (t == start_ || r.frame || t < cur_.end || seen(t)) work_.push_back({t, r});
    else later_.push_back(t);
}

// No tail call jumps past weak starts to no start, or from inside a stack frame: those are labels,
// unless it goes to a frame setup.
void Discovery::leave(std::uint32_t t, bool frame) {
    if (!image_.in_text(t)) return;
    if (t >= limit_ && (frame || !starts_.count(t)) && !is_prologue(word(t))) {
        auto first = starts_.find(limit_), last = starts_.upper_bound(t);
        // No label sets up a stack frame, and data that points behind a function's end points to a
        // function (jump tables are known by then).
        const auto certain = [this](const auto& s) {
            return strong(s.second) || is_prologue(word(s.first)) || (s.second == Found::pointer && word(s.first - 4) == kBlr);
        };
        if (first != starts_.end() && std::none_of(first, last, certain)) {
            for (auto it = first; it != last; ++it) crossed_.push_back(it->first);
            return;
        }
    }
    found_.push_back({t, Found::tail});
}

// A frameless branch past the end is a tail call across zero padding or to a frame setup.
bool Discovery::beyond_end_is_tail(std::uint32_t t) const {
    if (is_prologue(word(t))) return true;
    for (std::uint32_t a = cur_.end; a < t; a += 4) {
        std::uint32_t w = word(a);
        if (w == 0 || (w & 0xFFFF8000u) == 0x94218000u) return true;
    }
    return false;
}

bool Discovery::jump_table(const Regs& r) {
    if (r.ctr.kind != Value::loaded) return false;
    const std::uint32_t table = r.ctr.v;
    const int bound = r.bound;
    if (!image_.contains(table) || image_.in_text(table)) return false;
    const std::uint32_t end = section_end(start_);
    const unsigned count = bound >= 0 && bound < static_cast<int>(kMaxCases) ? static_cast<unsigned>(bound) + 1 : 0;
    std::vector<std::uint32_t> cases;
    for (unsigned n = 0; n < (count ? count : kMaxCases); ++n) {
        std::uint32_t a = table + 4 * n;
        if (!image_.contains(a)) break;
        std::uint32_t t = word(a);
        bool inside = !(t & 3) && t >= start_ && t < (count ? end : limit_);
        if (!inside) {
            if (count) return false;
            break;
        }
        cases.push_back(t);
    }
    if (cases.empty()) return false;
    ++round_.jump_tables;
    for (std::size_t n = 0; n < cases.size(); ++n) {
        new_table_words_.push_back(table + 4 * static_cast<std::uint32_t>(n));
        new_labels_.push_back(cases[n]);
        // Cases past a later start show that start to be one of this function's labels.
        if (cases[n] < limit_) work_.push_back({cases[n], r});
    }
    return true;
}

Discovery::Extent Discovery::analyze(std::uint32_t start) {
    start_ = start;
    auto self = starts_.find(start);
    auto next = std::next(self);
    limit_ = section_end(start);
    if (next != starts_.end()) limit_ = std::min(limit_, next->first);
    cur_ = {};
    cur_.end = start;
    if (++epoch_ == 0) {
        std::fill(stamp_.begin(), stamp_.end(), 0);
        epoch_ = 1;
    }
    work_.assign(1, {start, Regs{}});
    later_.clear();
    for (;;) {
        while (!work_.empty()) {
            auto [pc, regs] = work_.back();
            work_.pop_back();
            walk(pc, regs);
        }
        auto nearest = later_.end();
        for (auto it = later_.begin(); it != later_.end(); ++it)
            if (!seen(*it) && (nearest == later_.end() || *it < *nearest)) nearest = it;
        if (nearest == later_.end()) break;
        std::uint32_t t = *nearest;
        later_.erase(nearest);
        if (t >= cur_.end && beyond_end_is_tail(t)) found_.push_back({t, Found::tail});
        else work_.push_back({t, Regs{}});
    }
    // MWCC can leave unreachable words at a function's end: a nop after rfi, a branch back
    // into the function, and a blr after a conditional return or such a branch.
    auto back = [&](std::uint32_t a) {
        Insn i{word(a)};
        if (decode(i) != Op::b || i.lk() || i.aa()) return false;
        std::uint32_t t = branch_target(i, Op::b, a);
        return t > start_ && t < a;
    };
    while (cur_.end < limit_) {
        const std::uint32_t a = cur_.end, w = word(a);
        const bool blr = w == kBlr && word(a - 4) != kBlr && (cur_.cond_return || back(a - 4));
        const bool nop = w == kNop && decode(Insn{word(a - 4)}) == Op::rfi;
        if (!blr && !nop && !back(a)) break;
        cur_.end += 4;
        if (blr) break;
    }
    if (!cur_.complete) {
        cur_.end = limit_;
        while (cur_.end > start + 4 && is_padding(word(cur_.end - 4))) cur_.end -= 4;
    }
    return cur_;
}

std::vector<Discovered> Discovery::run(DiscoveryStats& stats) {
    stats = {};
    if (stamp_.empty()) return {};
    add(image_.entry(), Found::entry);
    for (const auto& s : image_.sections())
        if (s.text && s.size) add(s.address, Found::entry);
    for (std::uint32_t a : module_calls_) add(a, Found::call);

    // Pointers wait for the jump tables: a table entry taken for a start splits its function.
    bool with_pointers = false;
    std::map<std::uint32_t, Extent> extents;
    for (;;) {
        ++stats.rounds;
        round_ = {};
        extents.clear();
        table_words_.clear();
        found_.clear();
        crossed_.clear();
        std::set<std::uint32_t> labels;
        for (const auto& [s, how] : starts_) {
            const std::size_t found_mark = found_.size();
            new_labels_.clear();
            new_table_words_.clear();
            Extent e = analyze(s);
            if (!strong(how) && !e.valid) found_.resize(found_mark);
            e.found_from = found_mark;
            e.found_to = found_.size();
            extents[s] = e;
            if (!e.valid && !strong(how)) continue;
            labels.insert(new_labels_.begin(), new_labels_.end());
            table_words_.insert(new_table_words_.begin(), new_table_words_.end());
        }
        labels.insert(crossed_.begin(), crossed_.end());

        // What a removed start and its predecessor found waits for their reanalysis.
        std::vector<std::uint32_t> removed;
        std::set<std::uint32_t> suspect;
        for (auto it = starts_.begin(); it != starts_.end(); ++it) {
            if (strong(it->second)) continue;
            if (!extents[it->first].valid) {
                rejected_.insert(it->first);
                ++stats.rejected;
            } else if (labels.count(it->first)) {
                ++stats.demoted;
            } else {
                continue;
            }
            removed.push_back(it->first);
            suspect.insert(it->first);
            if (it != starts_.begin()) suspect.insert(std::prev(it)->first);
        }
        for (std::uint32_t a : removed) {
            starts_.erase(a);
            extents.erase(a);
        }
        labels_.insert(labels.begin(), labels.end());

        bool changed = !removed.empty();
        for (const auto& [s, e] : extents)
            if (!suspect.count(s))
                for (std::size_t n = e.found_from; n < e.found_to; ++n) changed |= add(found_[n].first, found_[n].second);
        if (with_pointers && removed.empty())
            for (const auto& [w, t] : pointers_)
                if (!table_words_.count(w)) changed |= add(t, Found::pointer);
        // Unreached code after a function, else the next frame setup after a flow end; analysed
        // at once so the loop continues into the gap after it.
        for (auto it = extents.begin(); it != extents.end(); ++it) {
            const Extent& e = it->second;
            if (!e.complete || !e.valid || suspect.count(it->first)) continue;
            auto next = std::next(it);
            std::uint32_t limit = section_end(it->first);
            if (next != extents.end()) limit = std::min(limit, next->first);
            std::uint32_t a = e.end;
            while (a < limit && is_padding(word(a))) a += 4;
            if (a >= limit) continue;
            if (rejected_.count(a)) {
                for (a += 4; a < limit; a += 4)
                    if (is_prologue(word(a)) && ends_flow(word(a - 4)) && !rejected_.count(a) && !starts_.count(a)) break;
                if (a >= limit) continue;
            }
            if (!add(a, Found::gap)) continue;
            changed = true;
            extents[a] = analyze(a);
        }
        if (changed) continue;
        if (with_pointers) break;
        with_pointers = true;
    }
    stats.jump_tables = round_.jump_tables;
    stats.unresolved_jumps = round_.unresolved_jumps;

    std::vector<Discovered> out;
    out.reserve(starts_.size());
    for (const auto& [s, how] : starts_) out.push_back({s, std::max(extents[s].end, s + 4), how});
    return out;
}

} // namespace

std::vector<Entry> register_save_entries(const Image& image) {
    constexpr unsigned kR11 = 11;
    auto size_of = [](Op op) { return op == Op::stfd || op == Op::lfd ? 8 : op == Op::stw || op == Op::lwz ? 4 : 0; };
    std::vector<Entry> out;
    for (const auto& s : image.sections()) {
        if (!s.text) continue;
        for (std::uint32_t a = s.address + 4; a + 4 <= s.address + s.size; a += 4) {
            if (image.read32(a) != kBlr) continue;
            Insn last{image.read32(a - 4)};
            const Op op = decode(last);
            const int size = size_of(op);
            if (!size || last.rd() != 31 || last.ra() != kR11 || last.simm() != -size) continue;
            std::uint32_t first = a - 4;
            for (unsigned reg = 30; reg >= 14 && first - 4 >= s.address; --reg) {
                Insn i{image.read32(first - 4)};
                if (decode(i) != op || i.rd() != reg || i.ra() != kR11 || i.simm() != -size * static_cast<int>(32 - reg)) break;
                first -= 4;
            }
            if (first == a - 4) continue;
            for (std::uint32_t e = first; e < a; e += 4) out.push_back({e, a + 4});
        }
    }
    return out;
}

std::vector<Discovered> discover_functions(const Image& image, DiscoveryStats* stats,
                                           const std::vector<ModuleEntry>& module_entries) {
    DiscoveryStats local;
    Discovery discovery(image);
    discovery.add_module_entries(module_entries);
    return discovery.run(stats ? *stats : local);
}

} // namespace gcr
