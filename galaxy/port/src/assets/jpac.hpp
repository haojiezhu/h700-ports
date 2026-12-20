#pragma once

#include "assets/byte_view.hpp"
#include <vector>

namespace galaxy::assets {
struct JpacBlock {
    std::uint32_t kind;
    ByteView source;
    std::vector<std::uint32_t> native_words() const;
};
struct JpacResource {
    std::uint16_t id;
    std::uint8_t fields, keys, textures;
    std::vector<JpacBlock> blocks;
};
struct JpacTexture {
    ByteView source;
    std::string_view name;
};
// Original bytes remain immutable and live until all borrowed views are released.
class Jpac {
  public:
    explicit Jpac(ByteView);
    std::vector<JpacResource> resources;
    std::vector<JpacTexture> textures;
};
}
