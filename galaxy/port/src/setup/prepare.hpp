#pragma once

#include "setup/embedded_contract.hpp"
#include "starlet/disc/install.hpp"

#include <iterator>

namespace galaxy::setup {

// A Wii disc as ISO keeps its game partition encrypted.
constexpr unsigned image_formats = starlet::disc::formats::rvz | starlet::disc::formats::wia;

// Super Mario Galaxy's USA and European discs, known by their main.dol. When manifest is given,
// the files extracted from a disc whose contract has one must match it.
starlet::disc::Game supported_game(const starlet::disc::Manifest* manifest, const SupportedDisc* discs = supported_discs,
                                   std::size_t count = std::size(supported_discs));

// gamedata/sys/fst.bin with the FST tree, and embedded/ holding the matched disc's spans
// carved from main.dol. discs must be the table given to supported_game().
starlet::disc::SetupOptions setup_options(const SupportedDisc* discs = supported_discs,
                                          std::size_t count = std::size(supported_discs));

} // namespace galaxy::setup
