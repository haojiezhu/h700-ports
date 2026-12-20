// Function discovery for a DOL without a symbol list.
#pragma once

#include "image.hpp"

#include <cstdint>
#include <vector>

namespace gcr {

// The first evidence that an address starts a function.
enum class Found : std::uint8_t {
    entry,      // DOL entry point or the start of a text section
    call,       // bl target
    tail,       // branch target outside the branching function
    pointer,    // data word pointing into text (vtables, callback tables)
    code_ref,   // lis/addi or lis/ori pair in code pointing into text
    gap,        // code after a function's end that nothing reaches
};
const char* found_name(Found);

struct Discovered {
    std::uint32_t start = 0, end = 0;
    Found found = Found::entry;
};

struct DiscoveryStats {
    unsigned rounds = 0;
    unsigned jump_tables = 0;
    unsigned unresolved_jumps = 0;   // bctr inside a stack frame with no jump table found
    unsigned rejected = 0;           // candidates that reach invalid code or do not follow a function end
    unsigned demoted = 0;            // pointer or gap starts later found to be jump table cases
};

// An address in the DOL's text that REL modules reach: a branch target (call) or an address
// they take (a pointer). The DOL alone cannot show a function that only modules call.
struct ModuleEntry {
    std::uint32_t address = 0;
    bool call = false;
};

// Function starts and extents in the DOL's text, sorted by start, without overlaps.
std::vector<Discovered> discover_functions(const Image&, DiscoveryStats* stats = nullptr,
                                           const std::vector<ModuleEntry>& module_entries = {});

// Entries of the EABI register save and restore helpers (_savegpr_N, _restfpr_N...): each
// instruction of a run of stw/lwz/stfd/lfd rN..r31 off r11 ending in blr, with the run's end.
// A REL module may call one that the DOL itself never calls.
struct Entry {
    std::uint32_t address = 0, end = 0;
};
std::vector<Entry> register_save_entries(const Image&);

// As dtk symbols: fn_ADDR names, sizes from the extents.
std::vector<FunctionSymbol> discovered_symbols(const std::vector<Discovered>&);

} // namespace gcr
