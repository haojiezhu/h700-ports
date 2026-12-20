// Adds the programs of program lists recorded on devices (smg/shadercache/programs.list)
// to the shipped list. Entries are planned as the game's shader builder plans them, so
// two entries that generate the same shaders count once and entries this build cannot
// plan are left out. The shipped list keeps its entries and order; new ones follow.
// Usage: galaxy_merge_program_lists SHIPPED_LIST RECORDED_LIST...
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/program_list.hpp"

#include <cstdio>
#include <exception>
#include <set>
#include <string>
#include <vector>

using namespace starlet::gx;

namespace {
// The vertex and fragment sources the entry builds; empty when it cannot be planned.
std::string program_sources(std::vector<std::uint32_t> words) {
    std::uint32_t options = 0;
    if (words.size() == 103 && words[101] == batched_program_word && words[102] && !(words[102] & ~batched_options_mask)) {
        options = words.back();
        words.pop_back();
    }
    const bool batched = words.size() == 102 && words.back() == batched_program_word;
    const bool instanced = words.size() == 102 && words.back() == instanced_program_word;
    if (batched || instanced) words.pop_back();
    if (words.empty()) return {};
    // Devices record their own fetch mode; the game substitutes its own when building.
    words[0] &= ~0xf0000u;
    try {
        State state;
        VertexLayout layout;
        std::uint8_t latched = 0;
        if (!direct_program_state(words, state, layout, &latched)) return {};
        const auto planned = plan_direct_program(state, layout, FramebufferFetch::none, DirectShading::fast, batched,
                                                 batched ? 0 : latched, instanced, options);
        if (!planned) return {};
        return planned.program->vertex + '\0' + planned.program->fragment;
    } catch (const std::exception&) {
        return {};
    }
}

void write_entry(std::FILE* out, const std::vector<std::uint32_t>& words) {
    for (std::size_t i = 0; i < words.size(); ++i) std::fprintf(out, i ? " %x" : "%x", words[i]);
    std::fputc('\n', out);
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s SHIPPED_LIST RECORDED_LIST...\n", argv[0]);
        return 2;
    }
    const std::string shipped_path = argv[1];
    const auto shipped = read_program_list(shipped_path);
    if (shipped.empty()) {
        std::fprintf(stderr, "%s: no program list entries\n", shipped_path.c_str());
        return 1;
    }
    std::set<std::string> programs;
    std::size_t shipped_unusable = 0;
    for (const auto& words : shipped) {
        const auto sources = program_sources(words);
        if (sources.empty()) ++shipped_unusable;
        else programs.insert(sources);
    }
    const std::size_t before = programs.size();

    std::vector<std::vector<std::uint32_t>> added;
    for (int i = 2; i < argc; ++i) {
        const auto recorded = read_program_list(argv[i]);
        std::size_t unusable = 0, fresh = 0;
        for (const auto& words : recorded) {
            const auto sources = program_sources(words);
            if (sources.empty()) { ++unusable; continue; }
            if (!programs.insert(sources).second) continue;
            added.push_back(words);
            ++fresh;
        }
        std::printf("%s: %zu entries, %zu unusable, %zu new programs\n", argv[i], recorded.size(), unusable, fresh);
        if (recorded.empty()) std::fprintf(stderr, "%s: no program list entries (wrong file or header?)\n", argv[i]);
    }

    const std::string temporary = shipped_path + ".new";
    std::FILE* out = std::fopen(temporary.c_str(), "w");
    if (!out) { std::perror(temporary.c_str()); return 1; }
    std::fputs("# galaxy program list 1\n", out);
    for (const auto& words : shipped) write_entry(out, words);
    for (const auto& words : added) write_entry(out, words);
    if (std::fclose(out) != 0 || std::rename(temporary.c_str(), shipped_path.c_str()) != 0) {
        std::perror(shipped_path.c_str());
        return 1;
    }
    std::printf("%s: %zu programs before, %zu after (%zu added)", shipped_path.c_str(), before, programs.size(), added.size());
    if (shipped_unusable) std::printf("; %zu shipped entries this build cannot plan", shipped_unusable);
    std::printf("\n");
    return 0;
}
