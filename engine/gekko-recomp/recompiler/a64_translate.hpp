// On-device translation entry point: DOL (or disc image), function list and game
// configuration in, translated code image (gcbe/blob.h) out. Without a function list the
// functions are found in the DOL.
#pragma once

#include "a64_backend.hpp"
#include "discover.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace gcbe {

struct Request {
    std::string dol, disc, symbols, config, out;
    std::vector<std::uint8_t> dol_bytes;   // used instead of dol/disc when not empty
    std::vector<gcr::ModuleEntry> module_entries;   // for discovery (module_entries.hpp)
    std::vector<std::uint8_t> module_key;            // gcr::module_key of the disc's modules
    std::map<std::uint32_t, std::string> wraps;      // wrappers resolved when linking a module
    Options options;
    bool exact = false;           // every function synchronises all registers (gekko-recomp --exact)
    bool natives = true;          // false: translate recognised SDK functions too (gcbe --no-natives)
    bool explicit_layout = false; // false: follow the active runtime layout probe when registered
};

// Registers a callback returning whether the running process uses zero-based guest memory.
void set_layout_probe(bool (*probe)());

// Include the files a translation depends on, its directives and its function list, in both the
// frontend cache lookup and the generated image. An empty path adds nothing.
bool append_file_key(const std::string& path, std::vector<std::uint8_t>& key, std::string& error);

// The blob's source key (gcbe_cache_valid): SHA-1 of the DOL followed by the module key, so a
// disc without modules keeps the DOL's own hash and a launch need not read the modules to check it.
void source_sha1(const std::vector<std::uint8_t>& dol, const std::vector<std::uint8_t>& module_key, std::uint8_t out[20]);

// The translated image in memory; request.out is not used.
bool translate_image(const Request& request, std::vector<std::uint8_t>& image, Stats& stats, const Progress& progress, std::string& error);

// Writes an image atomically: a temporary file, on the card before it takes the name.
bool store_image(const std::string& path, const std::vector<std::uint8_t>& image, std::string& error);

// Both: the image goes to request.out.
bool translate_files(const Request& request, Stats& stats, const Progress& progress, std::string& error);

} // namespace gcbe
