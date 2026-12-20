#pragma once
#include "assets/byte_view.hpp"
#include <string>

namespace galaxy::assets {
struct LayoutHermiteKey { float frame, value, slope; };
struct LayoutStepKey { float frame; std::uint16_t value; };
struct LayoutAnimationTarget {
    std::uint8_t id = 0, target = 0;
    std::vector<LayoutHermiteKey> hermite;
    std::vector<LayoutStepKey> steps;
};
struct LayoutAnimationInfo {
    std::uint32_t kind = 0;
    std::vector<LayoutAnimationTarget> targets;
};
struct LayoutAnimationContent {
    std::string name;
    bool material = false;
    std::vector<LayoutAnimationInfo> infos;
};
class Brlan {
public:
    explicit Brlan(ByteView source);
    ByteView source;
    std::size_t animation_offset = 0;
    std::uint16_t frames = 0;
    bool loop = false;
    std::vector<LayoutAnimationContent> contents;
    std::vector<std::string> files;
};
} // namespace galaxy::assets
