// gcdiscover: finds the functions of a GameCube DOL without a symbol list.
//
//   gcdiscover (--dol main.dol | --disc game.iso/.rvz/.wia) [--out symbols.txt] [--compare symbols.txt]
//
// --out writes the list in dtk symbols.txt form; --compare checks it against a reference
// list and prints every start missing from either side.
#include "discover.hpp"
#include "image.hpp"
#include "module_entries.hpp"
#include "starlet/disc/image.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

using namespace gcr;

namespace {

[[noreturn]] void die(const std::string& message) {
    std::fprintf(stderr, "gcdiscover: %s\n", message.c_str());
    std::exit(1);
}

} // namespace

int main(int argc, char** argv) {
    std::string dol, disc, out, compare;
    for (int n = 1; n < argc; ++n) {
        std::string a = argv[n];
        auto value = [&]() -> std::string {
            if (n + 1 >= argc) die("missing value for " + a);
            return argv[++n];
        };
        if (a == "--dol") dol = value();
        else if (a == "--disc") disc = value();
        else if (a == "--out") out = value();
        else if (a == "--compare") compare = value();
        else die("unknown argument " + a);
    }
    if (dol.empty() == disc.empty()) die("usage: gcdiscover (--dol DOL | --disc IMAGE) [--out FILE] [--compare SYMBOLS]");

    std::string error;
    Image image;
    std::vector<ModuleEntry> modules;
    if (disc.empty()) {
        if (!image.load_dol(dol, error)) die(error);
    } else {
        try {
            auto volume_image = starlet::disc::open_disc_image(disc);
            starlet::disc::GameVolume volume(*volume_image);
            if (!image.load_dol_bytes(volume.main_dol(), error)) die(error);
            modules = module_entries(volume);
        } catch (const starlet::disc::DiscError& e) {
            die(disc + ": " + e.what());
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    DiscoveryStats stats;
    auto found = discover_functions(image, &stats, modules);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    std::map<Found, unsigned> by_source;
    for (const auto& f : found) ++by_source[f.found];
    std::printf("functions %zu in %.1f ms, %u rounds, jump tables %u, unresolved jumps %u, rejected %u, demoted %u\n",
                found.size(), ms, stats.rounds, stats.jump_tables, stats.unresolved_jumps, stats.rejected,
                stats.demoted);
    for (const auto& [source, count] : by_source) std::printf("  %-8s %u\n", found_name(source), count);

    if (!out.empty()) {
        std::FILE* f = std::fopen(out.c_str(), "w");
        if (!f) die("cannot write " + out);
        for (const auto& s : discovered_symbols(found))
            std::fprintf(f, "%s = .text:0x%08X; // type:function size:0x%X\n", s.name.c_str(), s.address, s.size);
        if (std::fclose(f) != 0) die("cannot write " + out);
    }

    if (!compare.empty()) {
        std::vector<FunctionSymbol> reference;
        if (!load_dtk_symbols(compare, reference, error)) die(error);
        std::map<std::uint32_t, const FunctionSymbol*> ref;
        for (const auto& s : reference)
            if (s.size && image.in_text(s.address)) ref[s.address] = &s;
        std::map<std::uint32_t, const Discovered*> mine;
        for (const auto& f : found) mine[f.start] = &f;
        unsigned hits = 0, same_end = 0;
        for (const auto& [a, s] : ref) {
            auto it = mine.find(a);
            if (it == mine.end()) {
                auto after = mine.upper_bound(a);
                const Discovered* in = after == mine.begin() ? nullptr : std::prev(after)->second;
                if (in && a < in->end)
                    std::printf("miss  %08X %-40s size %5X  inside %08X-%08X (%s)\n", a, s->name.c_str(), s->size, in->start,
                                in->end, found_name(in->found));
                else
                    std::printf("miss  %08X %-40s size %5X  not covered\n", a, s->name.c_str(), s->size);
                continue;
            }
            ++hits;
            if (it->second->end == a + s->size) ++same_end;
        }
        unsigned extras = 0;
        for (const auto& [a, f] : mine) {
            if (ref.count(a)) continue;
            ++extras;
            auto after = ref.upper_bound(a);
            const FunctionSymbol* in = after == ref.begin() ? nullptr : std::prev(after)->second;
            if (in && a < in->address + in->size)
                std::printf("extra %08X %-8s end %08X  inside %s +0x%X\n", a, found_name(f->found), f->end, in->name.c_str(),
                            a - in->address);
            else
                std::printf("extra %08X %-8s end %08X  outside any reference function\n", a, found_name(f->found), f->end);
        }
        std::printf("reference %zu: hits %u (same end %u), misses %zu, extras %u\n", ref.size(), hits, same_end,
                    ref.size() - hits, extras);
    }
    return 0;
}
