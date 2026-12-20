#pragma once
#include "assets/byte_view.hpp"
#include <array>

namespace galaxy::assets {
class RflBundle {
  public:
    struct Archive { std::uint16_t count, largest; std::uint32_t offset; };
    explicit RflBundle(ByteView);
    ByteView file(unsigned archive, unsigned index) const;
    std::uint16_t version = 0;
    std::array<Archive, 18> archives{};
  private:
    ByteView source_;
};
// Metadata and vertex scalars become native; texture pixels and primitive bytes stay canonical.
void native_rfl_resource(ByteView, unsigned archive, void* destination, std::size_t capacity);
}
