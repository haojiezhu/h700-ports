// Addresses in main.dol that the disc's REL modules reach, from their relocations against the
// DOL (module 0), for discovery. Modules are files named *.rel, or *.rel.LZ compressed with
// LZ10 or LZ11.
#pragma once

#include "discover.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace starlet::disc {
class GameVolume;
}

namespace gcr {

// Larger module files, and LZ data that claims to unpack to more, are skipped.
constexpr std::size_t kMaxModuleBytes = 32u << 20;

struct ModuleFile {
    std::string path;
    std::uint64_t offset = 0;
    std::uint32_t length = 0;
    bool packed = false;   // *.rel.LZ
};

// The disc's module files, from its file table only.
std::vector<ModuleFile> module_files(starlet::disc::GameVolume& volume);
// Their paths, offsets and lengths as bytes, for the translation cache's key; empty without modules.
std::vector<std::uint8_t> module_key(const std::vector<ModuleFile>& files);

// Sorted and without repeats; empty when the disc has no modules. A file that cannot be read
// or is not a REL is skipped with a line on stderr.
std::vector<ModuleEntry> module_entries(starlet::disc::GameVolume& volume, const std::vector<ModuleFile>& files);
std::vector<ModuleEntry> module_entries(starlet::disc::GameVolume& volume);

// The relocations of one REL module against module 0 (R_PPC_REL24 targets as calls, ADDR32 and
// ADDR16 targets as pointers); false when it is not a REL.
bool rel_module_entries(const std::uint8_t* rel, std::size_t size, std::vector<ModuleEntry>& out);

// LZ10 or LZ11 (first byte 0x10 or 0x11, then the 24-bit size); false when malformed, or when
// the size is beyond kMaxModuleBytes or what `size` bytes can unpack to.
bool lz_decompress(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out);

} // namespace gcr
