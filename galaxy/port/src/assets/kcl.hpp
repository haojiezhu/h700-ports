#pragma once
#include "assets/byte_view.hpp"
#include <array>
#include <vector>

namespace galaxy::assets {
// Borrows immutable input through parsing and normalization.
class Kcl {
  public:
    explicit Kcl(ByteView);
    std::vector<std::uint32_t> native_words() const;
    std::array<std::size_t, 4> offsets{};
    std::size_t positions = 0, normals = 0, triangles = 0;
    float thickness = 0;
    std::array<float, 3> minimum{};
    std::array<std::uint32_t, 3> masks{};
    std::array<std::int32_t, 3> shifts{};

  private:
    ByteView source_;
    std::vector<std::size_t> nodes_;
};
}
