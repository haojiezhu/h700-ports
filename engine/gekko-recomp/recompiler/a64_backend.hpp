// Direct AArch64 backend: translates a Program into one relocatable code image (gcbe/blob.h)
// that the runtime maps at run time. Same guest semantics and register write-back rules as
// the C emitter (emit.cpp), except that direct calls pass arguments and results in host
// registers (a64_backend.cpp).
#pragma once

#include "emit.hpp"
#include "gcbe/blob.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gcbe {

struct Options {
    bool virtual_time = false;   // count loop back-edges as guest time (GC_VIRTUAL_TIME)
    bool count_calls = false;    // increment gcbe_calls at the shared internal entry
    // Guest accesses go unchecked: one that reaches a hardware register faults, and the loader
    // replaces it with a call (gcbe_io_access). Off: a check before every access that could.
    bool io_faults = true;
    bool discovered = false;     // functions found in the DOL (GCBE_FLAG_DISCOVERED)
    // Compiled code follows the EABI: no one reads the callee-saved registers or the return address a
    // function saves in its frame, scratch registers after a call, or other than the argument
    // registers in a function called through a pointer. Off for tests that compare every value.
    bool eabi = true;
    // Single-precision fused multiply-add in S registers (single rounding, matching Gekko);
    // disabled in exact mode and with --no-single-fma.
    bool single_fma = true;
    // Guest address equals host address (gc_mem == nullptr; GCBE_FLAG_ZERO_MEM). Off: add
    // guest base register x28 (base-register fallback layout).
    bool zero_mem = true;
    // Sorted addresses of REL module sites (gcbe::RelocSite): their current word is executed
    // from guest memory, so the translation holds whatever a later link writes there.
    std::vector<std::uint32_t> sites;
    // REL translation only. Sorted metadata from the loaded main DOL, valid for the translation.
    const gcbe_export* dol_functions = nullptr;
    std::size_t dol_count = 0;
    const gcbe_export* dol_function(std::uint32_t address) const;
};

struct Stats {
    std::size_t functions = 0, instructions = 0, code_bytes = 0, spilled_values = 0, invalid = 0, spin_loops = 0;
    std::vector<std::uint32_t> body;   // per function: bytes before its slow paths, literals and tables
};

// Called after each translated function: (functions done, total).
using Progress = std::function<void(std::size_t done, std::size_t total)>;

bool translate(const gcr::Program& program, const Options& options, std::vector<std::uint8_t>& blob, Stats& stats,
               const Progress& progress, std::string& error);

// SHA-1 (FIPS 180-4) of a byte string.
void sha1(const std::uint8_t* data, std::size_t size, std::uint8_t out[20]);

} // namespace gcbe
