// Function discovery on a small DOL: calls, tail calls, a jump table, code addresses,
// unreferenced functions, a call into the middle of a function, a data word pointing into
// a function, dead words after a loop, the EABI register save helpers, and a function only a
// REL module calls, which the code before it jumps past into its shared tail. Also the
// readers of REL modules and their LZ compression.
#include "discover.hpp"
#include "module_entries.hpp"
#include "ppc_tests.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace ppct;

namespace {

constexpr W kText = 0x80003100u;

struct Asm {
    std::vector<W> code;
    std::map<std::string, W> labels;
    struct Fixup { std::size_t at; std::string to; W lk; bool conditional; };
    std::vector<Fixup> fixups;

    W here() const { return kText + static_cast<W>(code.size() * 4); }
    void label(const std::string& name) { labels[name] = here(); }
    void op(W w) { code.push_back(w); }
    void b(const std::string& to, W lk = 0) { fixups.push_back({code.size(), to, lk, false}); code.push_back(0); }
    void bc(W bo, W bi, const std::string& to) {
        fixups.push_back({code.size(), to, bo << 21 | bi << 16, true});
        code.push_back(0);
    }
    W at(const std::string& name) const { return labels.at(name); }
    void resolve() {
        for (const auto& f : fixups) {
            auto offset = static_cast<std::int32_t>(at(f.to) - (kText + static_cast<W>(f.at * 4)));
            code[f.at] = f.conditional ? (16u << 26) | f.lk | (W(offset) & 0xFFFC) : ppct::b(offset, f.lk);
        }
    }
};

void put32(std::vector<std::uint8_t>& v, std::size_t at, W x) {
    v[at] = x >> 24; v[at + 1] = x >> 16; v[at + 2] = x >> 8; v[at + 3] = x;
}

bool check_found(const Asm& a, const std::vector<gcr::Discovered>& found,
                 const std::vector<std::pair<std::string, std::string>>& expected, const char* what) {
    bool ok = found.size() == expected.size();
    for (std::size_t n = 0; ok && n < expected.size(); ++n)
        ok = found[n].start == a.at(expected[n].first) && found[n].end == a.at(expected[n].second);
    if (ok) return true;
    std::printf("FAIL %s: expected", what);
    for (const auto& [s, e] : expected) std::printf(" %08X-%08X", a.at(s), a.at(e));
    std::printf("\n             found   ");
    for (const auto& f : found) std::printf(" %08X-%08X(%s)", f.start, f.end, gcr::found_name(f.found));
    std::printf("\n");
    return false;
}

bool check_lz() {
    const std::vector<std::uint8_t> lz11 = {0x11, 9, 0, 0, 0x10, 'A', 'B', 'C', 0x50, 0x02};
    const std::vector<std::uint8_t> lz10 = {0x10, 9, 0, 0, 0x10, 'A', 'B', 'C', 0x30, 0x02};
    const std::vector<std::uint8_t> lz11_long = {0x11, 0x21, 0, 0, 0x40, 'A', 0x00, 0xF0, 0x00};
    const std::vector<std::uint8_t> bad = {0x11, 9, 0, 0, 0x10, 'A', 'B', 'C', 0x50, 0x09};
    std::vector<std::uint8_t> out;
    if (!gcr::lz_decompress(lz11.data(), lz11.size(), out) || std::string(out.begin(), out.end()) != "ABCABCABC") {
        std::printf("FAIL lz11 short reference\n");
        return false;
    }
    if (!gcr::lz_decompress(lz10.data(), lz10.size(), out) || std::string(out.begin(), out.end()) != "ABCABCABC") {
        std::printf("FAIL lz10\n");
        return false;
    }
    if (!gcr::lz_decompress(lz11_long.data(), lz11_long.size(), out) || out != std::vector<std::uint8_t>(0x21, 'A')) {
        std::printf("FAIL lz11 long reference\n");
        return false;
    }
    if (gcr::lz_decompress(bad.data(), bad.size(), out)) {
        std::printf("FAIL lz11 reference before the start\n");
        return false;
    }
    std::vector<std::uint8_t> huge = {0x11, 0, 0, 0, 0x01, 0x00, 0x00, 0x02, 0x00, 'A'};   // 32 MiB + 1
    huge.resize(0x1000);   // enough input for that size
    const std::vector<std::uint8_t> ratio = {0x11, 0, 0, 0, 0x00, 0x10, 0x00, 0x01, 0x00, 'A'};   // 16 MiB from 10 bytes
    std::vector<std::uint8_t> truncated = lz11_long;
    truncated.pop_back();
    if (gcr::lz_decompress(huge.data(), huge.size(), out) || gcr::lz_decompress(ratio.data(), ratio.size(), out)) {
        std::printf("FAIL lz size beyond the limits accepted\n");
        return false;
    }
    if (gcr::lz_decompress(truncated.data(), truncated.size(), out) || gcr::lz_decompress(lz11.data(), 3, out)) {
        std::printf("FAIL truncated lz accepted\n");
        return false;
    }
    return true;
}

bool check_rel() {
    std::vector<std::uint8_t> rel(0xB0, 0);
    put32(rel, 0x00, 2);       // id
    put32(rel, 0x0C, 1);       // sections
    put32(rel, 0x1C, 3);       // version
    put32(rel, 0x28, 0x40);    // imports
    put32(rel, 0x2C, 16);
    put32(rel, 0x40, 2);       // against itself: not the DOL
    put32(rel, 0x44, 0x50);
    put32(rel, 0x48, 0);       // against the DOL
    put32(rel, 0x4C, 0x60);
    auto reloc = [&](std::size_t at, std::uint8_t type, W addend) {
        rel[at + 2] = type;
        put32(rel, at + 4, addend);
    };
    reloc(0x50, 10, 0x80009000);
    reloc(0x58, 203, 0);
    reloc(0x60, 202, 0);            // section start
    reloc(0x68, 10, 0x80001000);    // bl
    reloc(0x70, 1, 0x80002000);     // address word
    reloc(0x78, 6, 0x80003000);     // lis @ha
    reloc(0x80, 11, 0x80004000);    // conditional branch: not between modules
    reloc(0x88, 203, 0);
    reloc(0x90, 10, 0x80005000);    // after the end
    std::vector<gcr::ModuleEntry> out;
    const bool read = gcr::rel_module_entries(rel.data(), rel.size(), out);
    const std::vector<std::pair<W, bool>> expected = {{0x80001000, true}, {0x80002000, false}, {0x80003000, false}};
    bool ok = read && out.size() == expected.size();
    for (std::size_t n = 0; ok && n < out.size(); ++n)
        ok = out[n].address == expected[n].first && out[n].call == expected[n].second;
    if (!ok) {
        std::printf("FAIL rel relocations against the DOL:");
        for (const auto& e : out) std::printf(" %08X%s", e.address, e.call ? "(call)" : "");
        std::printf("\n");
        return false;
    }
    put32(rel, 0x1C, 0);
    if (gcr::rel_module_entries(rel.data(), rel.size(), out)) {
        std::printf("FAIL rel version 0 accepted\n");
        return false;
    }
    // 100000 imports sharing one list, the last two starting inside it: each relocation read once.
    constexpr std::size_t kImports = 100000, kList = 0x40 + 8 * kImports;
    std::vector<std::uint8_t> shared(kList + 0x20, 0);
    put32(shared, 0x0C, 1);
    put32(shared, 0x1C, 3);
    put32(shared, 0x28, 0x40);
    put32(shared, 0x2C, 8 * kImports);
    for (std::size_t i = 0; i < kImports; ++i) put32(shared, 0x44 + 8 * i, i + 2 < kImports ? kList : kList + 8);
    shared[kList + 2] = 10;
    put32(shared, kList + 4, 0x80001000);
    shared[kList + 10] = 1;
    put32(shared, kList + 12, 0x80002000);
    shared[kList + 18] = 203;
    out.clear();
    if (!gcr::rel_module_entries(shared.data(), shared.size(), out) || out.size() != 2) {
        std::printf("FAIL rel shared relocation list: %zu entries\n", out.size());
        return false;
    }
    return true;
}

} // namespace

int main() {
    Asm a;
    const W stwu = d(37, 1, 1, -16), pop = addi(1, 1, 16);
    a.label("E");
    a.op(stwu); a.op(mflr(0)); a.op(stw(0, 1, 20));
    a.b("A", 1); a.b("S2", 1); a.b("F", 1);
    a.op(0); a.op(0);   // lis/addi of C, patched below
    a.op(lwz(0, 1, 20)); a.op(mtlr(0)); a.op(pop);
    a.b("T");
    a.label("A");   // switch on r3 through a table in data
    a.op(cmplwi(0, 3, 2)); a.bc(12, 1, "A_default");
    a.op(addis(4, 0, kData >> 16)); a.op(rlwinm(0, 3, 2, 0, 29)); a.op(addi(4, 4, kData & 0xFFFF));
    a.op(x(0, 4, 0, 23)); a.op(mtctr(0)); a.op(bctr);
    a.label("A_default");
    a.op(li(3, -1)); a.op(blr);
    for (int n = 0; n < 3; ++n) {
        a.label("A_" + std::to_string(n));
        a.op(li(3, 10 + n)); a.op(blr);
    }
    a.label("S");   // reached only at S2, which code runs into
    a.op(stw(3, 4, 0));
    a.label("S2");
    a.op(li(3, 1)); a.op(blr);
    a.label("T");
    a.op(li(3, 0)); a.op(blr);
    a.label("C");
    a.op(blr);
    a.label("F");   // a data word points at F_dead, which a branch from inside the frame jumps over
    a.op(stwu); a.op(cmpwi(0, 3, 0)); a.bc(12, 2, "F_live"); a.b("F_out");
    a.label("F_dead");
    a.op(li(3, 5));
    a.label("F_live");
    a.op(li(3, 6));
    a.label("F_out");
    a.op(pop); a.op(blr);
    a.label("G");   // referenced by nothing; MWCC's dead branch and blr after the loop
    a.op(stwu);
    a.label("G_loop");
    a.op(addi(3, 3, 1)); a.op(cmpwi(0, 3, 10)); a.bc(12, 0, "G_loop"); a.op(pop); a.op(blr);
    a.b("G_loop"); a.op(blr);
    a.label("H");   // _savegpr_29: entered at every store
    a.op(stw(29, 11, -12)); a.op(stw(30, 11, -8)); a.op(stw(31, 11, -4)); a.op(blr);
    a.label("L");   // the same shape off r4 is a context load, not a helper
    a.op(d(50, 30, 4, -16)); a.op(d(50, 31, 4, -8)); a.op(blr);
    a.label("M");   // ends by jumping into N's tail, past N, which only a module calls
    a.op(cmpwi(0, 3, 0)); a.bc(12, 2, "M_out"); a.b("N_tail");
    a.label("M_out");
    a.op(blr);
    a.label("N");
    a.op(cmpwi(0, 3, 0)); a.bc(12, 2, "N_tail"); a.op(li(4, 0)); a.op(blr);
    a.label("N_tail");
    a.op(stw(4, 3, 0)); a.op(blr);
    a.label("end");
    a.resolve();
    const W c = a.at("C");
    a.code[6] = addis(3, 0, c >> 16);
    a.code[7] = addi(3, 3, c & 0xFFFF);

    const std::vector<W> data = {a.at("A_0"), a.at("A_1"), a.at("A_2"), a.at("S"), a.at("F_dead")};
    std::vector<std::uint8_t> dol(0x100 + a.code.size() * 4 + data.size() * 4, 0);
    put32(dol, 0x00, 0x100);
    put32(dol, 0x48, kText);
    put32(dol, 0x90, static_cast<W>(a.code.size() * 4));
    put32(dol, 0x1C, static_cast<W>(0x100 + a.code.size() * 4));
    put32(dol, 0x64, kData);
    put32(dol, 0xAC, static_cast<W>(data.size() * 4));
    put32(dol, 0xE0, kText);
    for (std::size_t i = 0; i < a.code.size(); ++i) put32(dol, 0x100 + i * 4, a.code[i]);
    for (std::size_t i = 0; i < data.size(); ++i) put32(dol, 0x100 + a.code.size() * 4 + i * 4, data[i]);

    gcr::Image image;
    std::string error;
    if (!image.load_dol_bytes(dol, error)) {
        std::printf("FAIL load: %s\n", error.c_str());
        return 1;
    }
    const auto found = gcr::discover_functions(image);
    if (!check_found(a, found, {{"E", "A"}, {"A", "S"}, {"S", "T"}, {"T", "C"}, {"C", "F"}, {"F", "G"}, {"G", "H"},
                                {"H", "L"}, {"L", "M"}, {"M", "end"}}, "discover"))
        return 1;
    const auto with_modules = gcr::discover_functions(image, nullptr, {{a.at("N"), true}});
    if (!check_found(a, with_modules, {{"E", "A"}, {"A", "S"}, {"S", "T"}, {"T", "C"}, {"C", "F"}, {"F", "G"},
                                       {"G", "H"}, {"H", "L"}, {"L", "M"}, {"M", "N"}, {"N", "N_tail"},
                                       {"N_tail", "end"}}, "discover with a module call"))
        return 1;
    if (!check_lz() || !check_rel()) return 1;
    const auto entries = gcr::register_save_entries(image);
    const W h = a.at("H");
    bool ok = entries.size() == 3;
    for (std::size_t n = 0; ok && n < entries.size(); ++n)
        ok = entries[n].address == h + 4 * static_cast<W>(n) && entries[n].end == a.at("L");
    if (!ok) {
        std::printf("FAIL register save entries: expected %08X-%08X at each store, found", h, a.at("L"));
        for (const auto& e : entries) std::printf(" %08X-%08X", e.address, e.end);
        std::printf("\n");
        return 1;
    }
    std::printf("discover: %zu functions, %zu register save entries\n", found.size(), entries.size());
    return 0;
}
