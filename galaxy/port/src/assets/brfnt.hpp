#pragma once

#include "assets/byte_view.hpp"
#include <cstdint>
#include <vector>

namespace galaxy::assets {

struct BrfntWidths {
    std::int8_t left;
    std::uint8_t glyph_width;
    std::int8_t advance;
};
struct BrfntWidthRange {
    std::uint16_t begin, end;
    std::vector<BrfntWidths> widths;
};
struct BrfntCodeMap {
    std::uint16_t begin, end, method;
    std::vector<std::uint16_t> words;
};
struct BrfntGlyphs {
    std::uint8_t cell_width, cell_height, max_width;
    std::int8_t baseline;
    std::uint32_t sheet_size;
    std::uint16_t sheet_count, format, columns, rows, width, height;
    ByteView sheets;
};

// Metadata is decoded; sheet bytes remain borrowed and must outlive the font.
class BrfntView {
  public:
    explicit BrfntView(ByteView resource);
    std::uint8_t font_type, encoding, height, width, ascent;
    std::int8_t linefeed;
    std::uint16_t alternate;
    BrfntWidths default_widths;
    BrfntGlyphs glyphs;
    std::vector<BrfntWidthRange> widths;
    std::vector<BrfntCodeMap> maps;
};

} // namespace galaxy::assets
