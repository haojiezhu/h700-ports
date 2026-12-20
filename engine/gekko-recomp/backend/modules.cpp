#include "gcbe/modules.hpp"

#include "a64_translate.hpp"
#include "gcbe/blob.h"
#include "gcbe/loader.h"
#include "gcrt/runtime.hpp"
#include "gcrt/sampler.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <sys/stat.h>

namespace gcbe {

namespace {

std::uint32_t be32(const std::uint8_t* p) { return std::uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

void put32(std::uint8_t* p, std::uint32_t v) {
    p[0] = std::uint8_t(v >> 24);
    p[1] = std::uint8_t(v >> 16);
    p[2] = std::uint8_t(v >> 8);
    p[3] = std::uint8_t(v);
}

bool read32(const GuestBytes& guest, std::uint32_t address, std::uint32_t& value) {
    const std::uint8_t* p = guest(address, 4);
    if (p) value = be32(p);
    return p != nullptr;
}

void fnv(std::uint64_t& h, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        h ^= (v >> shift) & 0xFF;
        h *= 1099511628211ull;
    }
}

// Relocation types (OSRel.h).
constexpr std::uint8_t kAddr24 = 2, kAddr16 = 3, kAddr16Ha = 6, kRel24 = 10;
constexpr std::uint8_t kNop = 201, kSection = 202, kEnd = 203;

// Sites of the relocations against modules that are not linked. One against a linked module is
// resolved: translated as it stands, and again if that module ever moves (module_code_key).
void read_sites(const GuestBytes& guest, const std::uint8_t* h, const std::uint8_t* sections, std::uint32_t count,
                Module& module) {
    const std::uint32_t table = be32(h + 0x28), size = be32(h + 0x2C);
    const std::uint8_t* imports = size % 8 == 0 && size <= 8 * 4096 ? guest(table, size) : nullptr;
    if (!imports) return;
    std::set<std::uint32_t> resolved{0, module.id};
    for (std::uint32_t m : module_list(guest))
        if (std::uint32_t id = 0; read32(guest, m, id)) resolved.insert(id);
    for (std::uint32_t i = 0; i < size; i += 8) {
        const std::uint32_t other = be32(imports + i);
        if (resolved.count(other)) continue;
        std::uint32_t base = 0, end = 0, pos = 0;
        bool exec = false;
        std::uint32_t at = be32(imports + i + 4);
        for (const std::uint8_t* r; (r = guest(at, 8)) && r[2] != kEnd; at += 8) {
            if (r[2] == kSection) {
                exec = false;
                pos = 0;
                if (r[3] < count) {
                    const std::uint32_t offset = be32(sections + 8 * r[3]);
                    exec = offset & 1;
                    base = offset & ~1u;
                    end = base + be32(sections + 8 * r[3] + 4);
                }
                continue;
            }
            pos += std::uint32_t(r[0]) << 8 | r[1];
            const std::uint32_t site = (base + pos) & ~3u;
            if (r[2] == kNop || !exec || site + 4 > end) continue;
            if (r[2] == kRel24 || r[2] == kAddr24) module.sites.push_back({site, true});
            else if (r[2] >= kAddr16 && r[2] <= kAddr16Ha) module.sites.push_back({site, false});
        }
    }
    merge_sites(module, {});
}

// An executable section's bytes with each site as site_word.
void code_bytes(const GuestBytes& guest, const Module& module, const ModuleSection& s, std::vector<std::uint8_t>& out) {
    const std::uint8_t* bytes = guest(s.address, s.size);
    out.assign(bytes, bytes + s.size);
    auto site = std::lower_bound(module.sites.begin(), module.sites.end(), s.address,
                                 [](const RelocSite& x, std::uint32_t a) { return x.address < a; });
    for (; site != module.sites.end() && site->address + 4 <= s.address + s.size; ++site)
        put32(&out[site->address - s.address], site_word(*site, be32(&out[site->address - s.address])));
}

} // namespace

std::uint32_t site_word(const RelocSite& site, std::uint32_t word) {
    return site.branch ? (word & 0xFC000001u) | 2u : word & 0xFFFF0000u;
}

void merge_sites(Module& module, const std::vector<RelocSite>& extra) {
    auto& s = module.sites;
    s.insert(s.end(), extra.begin(), extra.end());
    std::stable_sort(s.begin(), s.end(), [](const RelocSite& a, const RelocSite& b) { return a.address < b.address; });
    s.erase(std::unique(s.begin(), s.end(), [](const RelocSite& a, const RelocSite& b) { return a.address == b.address; }),
            s.end());
}

std::vector<std::uint32_t> module_list(const GuestBytes& guest) {
    std::vector<std::uint32_t> list;
    std::uint32_t m = 0;
    if (!read32(guest, kModuleList, m)) return list;
    while (m && list.size() < 4096 && guest(m, 0x20)) {
        list.push_back(m);
        read32(guest, m + 4, m);
    }
    return list;
}

bool read_linked_module(const GuestBytes& guest, std::uint32_t info, Module& module, std::string& error) {
    const std::uint8_t* h = guest(info, 0x40);
    if (!h) {
        error = "module header outside memory";
        return false;
    }
    module = Module{};
    module.info = info;
    module.id = be32(h);
    module.version = be32(h + 0x1C);
    const std::uint32_t count = be32(h + 0x0C), table = be32(h + 0x10);
    if (module.version < 1 || module.version > 3 || count > 256) {
        error = "not a linked module (version " + std::to_string(module.version) + ")";
        return false;
    }
    const std::uint8_t* sections = guest(table, count * 8);
    if (!sections) {
        error = "section table outside memory";
        return false;
    }
    const unsigned bss_section = h[0x33];
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t offset = be32(sections + 8 * i), size = be32(sections + 8 * i + 4);
        ModuleSection s;
        s.address = offset & ~1u;
        s.size = size;
        s.exec = offset & 1;
        s.bss = i == bss_section && !s.exec;
        if (!s.address || !s.size) continue;
        if (!guest(s.address, s.size) || (s.exec && (s.address & 3))) {
            error = "section " + std::to_string(i) + " outside memory";
            return false;
        }
        module.sections.push_back(s);
    }
    module.prolog = h[0x30] ? be32(h + 0x34) : 0;
    module.epilog = h[0x31] ? be32(h + 0x38) : 0;
    module.unresolved = h[0x32] ? be32(h + 0x3C) : 0;
    read_sites(guest, h, sections, count, module);
    return true;
}

bool module_dol(const GuestBytes& guest, const Module& module, std::vector<std::uint8_t>& dol, std::string& error) {
    dol.assign(0x100, 0);
    unsigned text = 0, data = 0;
    std::vector<std::uint8_t> code;
    for (const auto& s : module.sections) {
        if (s.bss) {
            put32(&dol[0xD8], s.address);
            put32(&dol[0xDC], s.size);
            continue;
        }
        if (s.exec ? text == 7 : data == 11) {
            error = "module " + std::to_string(module.id) + " has more sections than a DOL holds";
            return false;
        }
        const unsigned slot = s.exec ? text++ : 7 + data++;
        const std::uint8_t* bytes = guest(s.address, s.size);
        if (s.exec) {
            code_bytes(guest, module, s, code);
            bytes = code.data();
        }
        put32(&dol[slot * 4], static_cast<std::uint32_t>(dol.size()));
        put32(&dol[0x48 + slot * 4], s.address);
        put32(&dol[0x90 + slot * 4], s.size);
        dol.insert(dol.end(), bytes, bytes + s.size);
    }
    put32(&dol[0xE0], module.prolog);
    return true;
}

std::uint64_t module_code_key(const GuestBytes& guest, const Module& module) {
    std::uint64_t h = 1469598103934665603ull;
    fnv(h, module.id);
    fnv(h, module.prolog);
    fnv(h, module.epilog);
    fnv(h, module.unresolved);
    for (const auto& site : module.sites) fnv(h, site.address | site.branch);
    std::vector<std::uint8_t> code;
    for (const auto& s : module.sections) {
        fnv(h, s.address);
        fnv(h, s.size);
        fnv(h, s.exec | s.bss << 1);
        if (!s.exec) continue;
        code_bytes(guest, module, s, code);
        for (std::uint8_t b : code) {
            h ^= b;
            h *= 1099511628211ull;
        }
    }
    return h;
}

namespace {

struct Linked {
    std::uint64_t key = 0;
    std::vector<ModuleSection> code;
    // Every site seen: one resolved by a later link stays a site.
    std::vector<RelocSite> sites;
};

std::string cache_dir;
const gcbe_program* main_dol = nullptr;
std::vector<std::uint8_t> main_key;
std::map<std::uint32_t, Linked> linked;           // by OSModuleInfo address
std::map<std::uint64_t, gcbe_program*> mapped;    // by code key; never unmapped

// Any process linking gcbe_modules translates for the guest memory layout it actually reserved.
struct LayoutProbeInit {
    LayoutProbeInit() {
        set_layout_probe([] {
            gcrt::memory_reserve();
            return gcrt::memory_zero_based();
        });
    }
} layout_probe_init;

const std::uint8_t* guest_ram(std::uint32_t address, std::uint32_t size) {
    const auto within = [&](std::uint32_t from, std::uint32_t bytes) {
        return address >= from && address - from <= bytes && size <= bytes - (address - from);
    };
    // A game may read a module into MEM2 and move only its sections, so its tables can be there.
    if (within(0x80000000u, gcrt::kRamSize) || (gcrt::wii() && within(0x90000000u, gcrt::kMem2Size))) return gcrt::host(address);
    return nullptr;
}

gcbe_program* translate_module(const Module& module, std::uint64_t key) {
    if (auto it = mapped.find(key); it != mapped.end()) return it->second;
    std::string error;
    std::vector<std::uint8_t> dol;
    if (!module_dol(guest_ram, module, dol, error)) gcrt::fatal("%s", error.c_str());
    std::uint8_t sha[20];
    source_sha1(dol, main_key, sha);
    char name[64];
    std::snprintf(name, sizeof name, "/module-%u-%016llx.gcbe", module.id, static_cast<unsigned long long>(key));
    const std::string path = cache_dir + name;
    const bool count_calls = main_dol && (gcbe_flags(main_dol) & GCBE_FLAG_COUNT_CALLS);
    const std::uint32_t flags = GCBE_FLAG_DISCOVERED | (count_calls ? GCBE_FLAG_COUNT_CALLS : 0) |
                                (gcrt::virtual_time ? GCBE_FLAG_VIRTUAL_TIME : 0) |
                                (gcrt::memory_zero_based() ? GCBE_FLAG_ZERO_MEM : 0);
    const auto translate = [&](std::vector<std::uint8_t>& image, std::string& failure) {
        Request request;
        request.dol_bytes = std::move(dol);
        if (main_dol) {
            request.options.dol_functions = gcbe_function_info(main_dol);
            request.options.dol_count = gcbe_function_count(main_dol);
            request.module_key = main_key;
            std::size_t count;
            const auto* wraps = gcbe_module_wraps(main_dol, &count);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& w = wraps[i];
                if (w.id != module.id) continue;
                const auto text = std::find_if(module.sections.begin(), module.sections.end(),
                                               [](const ModuleSection& s) { return s.exec; });
                if (text == module.sections.end() || w.offset >= text->size)
                    gcrt::fatal("module %u: wrapper %s outside first text section", module.id, w.name);
                const auto address = text->address + w.offset;
                request.module_entries.push_back({address, true});
                request.wraps[address] = w.name;
            }
        }
        request.options.virtual_time = gcrt::virtual_time;
        request.options.count_calls = count_calls;
        request.options.zero_mem = gcrt::memory_zero_based();
        request.explicit_layout = true;
        for (const auto& site : module.sites) request.options.sites.push_back(site.address);
        // Reached only through sites once they are translated as such.
        for (std::uint32_t entry : {module.epilog, module.unresolved})
            if (entry) request.module_entries.push_back({entry, true});
        Stats stats;
        const auto start = std::chrono::steady_clock::now();
        if (!translate_image(request, image, stats, [](std::size_t, std::size_t) {}, failure)) return false;
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
        gcrt::log("gcbe: module %u at %08x: translated %zu functions in %.2f s, %zu open references\n", module.id, module.info,
                  stats.functions, took.count(), module.sites.size());
        return true;
    };
    gcbe_program* program = stored_program(path, sha, flags, main_dol, translate, error);
    if (!program) gcrt::fatal("module %u at %08x: %s", module.id, module.info, error.c_str());
    gcrt::sampler_add_functions(gcbe_functions(program), gcbe_function_count(program));
    mapped[key] = program;
    return program;
}

void unregister(const Linked& l) {
    for (const auto& s : l.code) gcrt::unregister_functions(s.address, s.address + s.size);
}

void sync() {
    const std::vector<std::uint32_t> list = module_list(guest_ram);
    const std::set<std::uint32_t> present(list.begin(), list.end());
    // Unlinked modules first: a module linked now may sit where one of them was.
    for (auto it = linked.begin(); it != linked.end();) {
        if (present.count(it->first)) {
            ++it;
            continue;
        }
        unregister(it->second);
        it = linked.erase(it);
    }
    for (std::uint32_t info : list) {
        Module module;
        std::string error;
        if (!read_linked_module(guest_ram, info, module, error)) gcrt::fatal("module at %08x: %s", info, error.c_str());
        auto it = linked.find(info);
        if (it != linked.end()) merge_sites(module, it->second.sites);
        const std::uint64_t key = module_code_key(guest_ram, module);
        if (it != linked.end() && it->second.key == key) continue;
        if (it != linked.end()) unregister(it->second);
        gcbe_program* program = translate_module(module, key);
        gcrt::register_functions(gcbe_functions(program), gcbe_function_count(program));
        Linked& l = linked[info];
        l.key = key;
        l.sites = module.sites;
        l.code.clear();
        for (const auto& s : module.sections)
            if (s.exec) l.code.push_back(s);
    }
}

} // namespace

gcbe_program* stored_program(const std::string& path, const std::uint8_t sha[20], std::uint32_t flags, const gcbe_program* dol,
                             const std::function<bool(std::vector<std::uint8_t>&, std::string&)>& translate, std::string& error) {
    char message[256];
    if (gcbe_cache_valid(path.c_str(), sha, flags)) {
        if (gcbe_program* program = gcbe_load_module(path.c_str(), dol, message, sizeof message)) return program;
        gcrt::log("gcbe: %s: %s; translating again\n", path.c_str(), message);
        std::remove(path.c_str());
    }
    std::vector<std::uint8_t> image;
    if (!translate(image, error)) return nullptr;
    std::string failure;
    if (!store_image(path, image, failure)) gcrt::log("gcbe: %s; the next start translates again\n", failure.c_str());
    gcbe_program* program = gcbe_load_image(image.data(), image.size(), dol, message, sizeof message);
    if (!program) error = message;
    return program;
}

void enable_module_translation(const std::string& dir, const gcbe_program* dol) {
    // Without it modules are translated at every start.
    if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) gcrt::log("gcbe: cannot create %s: %s\n", dir.c_str(), std::strerror(errno));
    cache_dir = dir;
    // A new boot can map even the same DOL elsewhere. Do not reuse an earlier boot's
    // bindings. On disk the module depends on both the DOL source and its exported ABI.
    mapped.clear();
    linked.clear();
    main_dol = dol;
    main_key.clear();
    if (dol) {
        main_key.resize(40);
        gcbe_dol_sha1(dol, main_key.data());
        sha1(reinterpret_cast<const std::uint8_t*>(gcbe_function_info(dol)),
             sizeof(gcbe_export) * gcbe_function_count(dol), main_key.data() + 20);
    }
    gcrt::set_module_sync(sync);
}

} // namespace gcbe
