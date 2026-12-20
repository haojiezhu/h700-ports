// REL modules (OSLink): read the modules the game has linked from guest memory, and translate
// them when the module list changes. Layout from the SDK's OSModule.h (OSModuleInfo,
// OSModuleHeader, OSSectionInfo).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct gcbe_program;

namespace gcbe {

// Guest address to host pointer, or null outside guest memory.
using GuestBytes = std::function<const std::uint8_t*(std::uint32_t address, std::uint32_t size)>;

struct ModuleSection {
    std::uint32_t address = 0, size = 0;
    bool exec = false, bss = false;
};

// An instruction that a relocation against another module rewrites: OSLink patches it when
// that module links and restores it when it unlinks.
struct RelocSite {
    std::uint32_t address = 0;
    bool branch = false;   // R_PPC_REL24 or R_PPC_ADDR24; otherwise its low half (ADDR16 forms)
};

struct Module {
    std::uint32_t info = 0;   // guest address of its OSModuleInfo
    std::uint32_t id = 0, version = 0;
    std::vector<ModuleSection> sections;   // nonempty sections, in section order
    std::uint32_t prolog = 0, epilog = 0, unresolved = 0;
    // In executable sections, relocated against modules that are not linked, by address. Other
    // relocation types against them are not sites: they change the code key.
    std::vector<RelocSite> sites;
};

// __OSModuleInfoList: head and tail at 0x800030C8.
constexpr std::uint32_t kModuleList = 0x800030C8u;

// Modules in list order. Stops at a link outside memory or after 4096 entries.
std::vector<std::uint32_t> module_list(const GuestBytes&);

// A module as OSLink leaves it: section offsets are addresses, the bss section has its buffer,
// and the import table still holds the relocations against modules not linked yet.
bool read_linked_module(const GuestBytes&, std::uint32_t info, Module&, std::string& error);

// The word translated in place of a site's: a branch to address 0 (outside every module) or a
// zero immediate. Translated code reads the site's current word each time (gc_call_site).
std::uint32_t site_word(const RelocSite&, std::uint32_t word);

// Sites of `extra` missing from `module`, added in address order.
void merge_sites(Module& module, const std::vector<RelocSite>& extra);

// DOL image of the module at its linked addresses: executable sections as text, the others
// as data, the bss section as the DOL's bss, the prolog as entry. Sites hold site_word.
bool module_dol(const GuestBytes&, const Module&, std::vector<std::uint8_t>& dol, std::string& error);

// Identifies the module's code: its id, section layout, sites and executable bytes, with each
// site as site_word. Data changes at run time; code changes only when a later link or unlink
// patches it outside its sites.
std::uint64_t module_code_key(const GuestBytes&, const Module&);

// The image stored at path while it was made from this source (gcbe_cache_valid), otherwise the one
// translate makes now, stored there for the next start. A damaged file is replaced; an image that
// cannot be stored (a full card) still runs. Null with a message in error.
gcbe_program* stored_program(const std::string& path, const std::uint8_t source_sha1[20], std::uint32_t flags, const gcbe_program* dol,
                             const std::function<bool(std::vector<std::uint8_t>& image, std::string& error)>& translate, std::string& error);

// Translates linked modules into dir (created if needed) and makes their functions callable,
// whenever the game links or unlinks one. Translated code that a guest stack may still
// return into stays mapped. The optional main DOL remains mapped for the session.
void enable_module_translation(const std::string& dir, const gcbe_program* dol = nullptr);

} // namespace gcbe
