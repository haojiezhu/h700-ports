#include "setup/prepare.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <sys/stat.h>

namespace galaxy::setup {
namespace disc = starlet::disc;
namespace {
std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t{p[0]} << 24 | std::uint32_t{p[1]} << 16 | std::uint32_t{p[2]} << 8 | p[3];
}

void carve_embedded(disc::DiscImage& image, const SupportedDisc& contract, const std::string& work) {
    const auto dol = disc::GameVolume(image).main_dol();
    const auto directory = work + "/embedded";
    if (::mkdir(directory.c_str(), 0755)) throw disc::DiscError("cannot create " + directory + ": " + std::strerror(errno));
    for (const auto& span : contract.spans) {
        // Seven text and eleven data sections: file offsets at 0x00, load addresses at 0x48, sizes at 0x90.
        const std::uint8_t* found = nullptr;
        for (unsigned s = 0; s < 18; ++s) {
            const auto offset = be32(dol.data() + s * 4), address = be32(dol.data() + 0x48 + s * 4), size = be32(dol.data() + 0x90 + s * 4);
            if (size && span.address >= address && std::uint64_t{span.address} + span.size <= std::uint64_t{address} + size) {
                if (found) throw disc::DiscError("ambiguous embedded asset span");
                found = dol.data() + offset + (span.address - address);
            }
        }
        if (!found) throw disc::DiscError("embedded asset outside main.dol sections");
        const auto path = directory + "/" + span.name;
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(found), span.size);
        out.close();
        if (!out) throw disc::DiscError("cannot write " + path + " (is the card full?)");
    }
}
}

disc::Game supported_game(const disc::Manifest* manifest, const SupportedDisc* discs, std::size_t count) {
    disc::Game game{"Super Mario Galaxy (USA or Europe)", {}};
    for (std::size_t i = 0; i < count; ++i)
        game.discs.push_back({discs[i].id, 0, 0, discs[i].dol_sha1, discs[i].has_manifest ? manifest : nullptr});
    return game;
}

disc::SetupOptions setup_options(const SupportedDisc* discs, std::size_t count) {
    disc::SetupOptions options;
    options.system_files = disc::sys_files::fst;
    options.outputs = {"embedded"};
    options.hook = [discs, count](disc::DiscImage& image, const disc::SupportedDisc& matched, const std::string& work) {
        const auto contract = std::find_if(discs, discs + count, [&](const SupportedDisc& d) { return matched.id == d.id; });
        if (contract == discs + count) throw std::logic_error("no embedded contract for " + matched.id);
        carve_embedded(image, *contract, work);
    };
    return options;
}

} // namespace galaxy::setup
