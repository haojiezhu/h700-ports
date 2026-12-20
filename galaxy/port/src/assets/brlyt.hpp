#pragma once
#include "assets/byte_view.hpp"
#include "compat/native_text.h"
#include <array>
#include <optional>
#include <string>

namespace galaxy::assets {
struct LayoutTexture { std::uint16_t index; std::uint8_t wrap_s_filter, wrap_t_filter; };
using LayoutSrt = std::array<float, 5>;
using LayoutBytes4 = std::array<std::uint8_t, 4>;
struct LayoutMaterial {
    std::string name;
    std::array<std::array<std::int16_t, 4>, 3> tev_colors{};
    std::array<LayoutBytes4, 4> konst_colors{};
    std::uint32_t flags = 0;
    std::vector<LayoutTexture> textures;
    std::vector<LayoutSrt> srts, indirect_srts;
    std::vector<LayoutBytes4> texgens, indirect_stages;
    std::vector<std::array<std::uint8_t, 16>> tev_stages;
    std::optional<LayoutBytes4> channel, material_color, swaps, alpha, blend;
};
struct LayoutWindowFrame { std::uint16_t material; std::uint8_t texture_flip; };
struct LayoutPane {
    std::uint32_t kind = 0;
    std::optional<std::size_t> parent;
    std::uint8_t flags = 0, base_position = 0, alpha = 0;
    std::string name, user_data;
    std::array<float, 3> translate{}, rotate{};
    std::array<float, 2> scale{}, size{};
    std::array<std::uint32_t, 4> colors{};
    std::uint16_t material = 0, font = 0, text_buffer_bytes = 0;
    std::uint8_t text_position = 0, text_alignment = 0;
    std::vector<std::array<float, 8>> coordinates;
    std::vector<PetariChar16> text;
    std::array<float, 2> font_size{};
    float char_space = 0, line_space = 0;
    std::array<float, 4> inflation{};
    std::vector<LayoutWindowFrame> frames;
};
struct LayoutGroup {
    std::string name;
    std::vector<std::string> panes;
};
class Brlyt {
public:
    explicit Brlyt(ByteView source);
    std::array<float, 2> size{};
    bool centered = false;
    std::vector<std::string> textures, fonts;
    std::vector<LayoutMaterial> materials;
    std::vector<LayoutPane> panes;
    std::vector<LayoutGroup> groups;
};
} // namespace galaxy::assets
