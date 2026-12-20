#include "assets/brfnt.hpp"
#include <algorithm>

namespace galaxy::assets {
namespace {
constexpr std::uint32_t finf = 0x46494e46, tglp = 0x54474c50;
constexpr std::uint32_t cwdh = 0x43574448, cmap = 0x434d4150;
struct Block {
    std::uint32_t type;
    std::size_t body, end;
};
void require(bool condition, const char* reason) {
    if (!condition)
        throw AssetError(reason);
}
std::int8_t signed_byte(std::uint8_t value) {
    return static_cast<std::int8_t>(value < 128 ? int(value) : int(value) - 256);
}
BrfntWidths read_width(ByteView bytes, std::size_t at) {
    return {signed_byte(bytes.u8(at)), bytes.u8(at + 1), signed_byte(bytes.u8(at + 2))};
}
std::size_t aligned4(std::size_t value) { return checked_add(value, 3) & ~std::size_t(3); }
void exact_body(const Block& block, std::size_t bytes) {
    require(block.end - block.body == aligned4(bytes), "BRFNT section shape");
}
} // namespace

BrfntView::BrfntView(ByteView source) {
    source.check(0, 16);
    require(source.be32(0) == 0x52464e54 && source.be16(4) == 0xfeff, "BRFNT signature or byte order");
    require(source.be16(6) == 0x0104, "unsupported BRFNT version");
    require(source.be16(12) == 16, "BRFNT header size");
    const auto file_size = source.be32(8);
    require(file_size >= 16, "BRFNT file size");
    const auto bytes = source.subview(0, file_size);
    const auto block_count = bytes.be16(14);
    require(block_count >= 2 && block_count <= (file_size - 16) / 8, "BRFNT section count");
    std::vector<Block> blocks;
    blocks.reserve(block_count);
    std::size_t cursor = 16;
    for (unsigned i = 0; i < block_count; ++i) {
        bytes.check(cursor, 8);
        const auto type = bytes.be32(cursor), size = bytes.be32(cursor + 4);
        require(size >= 8 && size % 4 == 0, "BRFNT section size");
        bytes.check(cursor, size);
        require(type == finf || type == tglp || type == cwdh || type == cmap, "unsupported BRFNT section");
        blocks.push_back({type, cursor + 8, cursor + size});
        cursor += size;
    }
    require(cursor == file_size, "BRFNT trailing section bytes");
    const auto find = [&](std::size_t offset, std::uint32_t type) -> const Block& {
        const auto it = std::lower_bound(blocks.begin(), blocks.end(), offset,
                                         [](const auto& block, std::size_t at) { return block.body < at; });
        require(it != blocks.end() && it->body == offset && it->type == type, "BRFNT link is not a section body");
        return *it;
    };
    const auto unique = [&](std::uint32_t type) -> const Block& {
        const auto count = std::count_if(blocks.begin(), blocks.end(), [&](const auto& b) { return b.type == type; });
        require(count == 1, "BRFNT requires one FINF and TGLP");
        return *std::find_if(blocks.begin(), blocks.end(), [&](const auto& b) { return b.type == type; });
    };
    const auto& info = unique(finf);
    exact_body(info, 24);
    const auto at = info.body;
    font_type = bytes.u8(at);
    linefeed = signed_byte(bytes.u8(at + 1));
    alternate = bytes.be16(at + 2);
    default_widths = read_width(bytes, at + 4);
    encoding = bytes.u8(at + 7);
    height = bytes.u8(at + 20);
    width = bytes.u8(at + 21);
    ascent = bytes.u8(at + 22);
    require(font_type == 1 && encoding < 4 && height && width, "BRFNT font type, encoding or metrics");
    const auto& glyph = unique(tglp);
    require(&find(bytes.be32(at + 8), tglp) == &glyph, "BRFNT glyph link");
    require(glyph.end - glyph.body >= 24, "BRFNT TGLP header");
    const auto g = glyph.body;
    glyphs.cell_width = bytes.u8(g);
    glyphs.cell_height = bytes.u8(g + 1);
    glyphs.baseline = signed_byte(bytes.u8(g + 2));
    glyphs.max_width = bytes.u8(g + 3);
    glyphs.sheet_size = bytes.be32(g + 4);
    glyphs.sheet_count = bytes.be16(g + 8);
    glyphs.format = bytes.be16(g + 10);
    glyphs.columns = bytes.be16(g + 12);
    glyphs.rows = bytes.be16(g + 14);
    glyphs.width = bytes.be16(g + 16);
    glyphs.height = bytes.be16(g + 18);
    require(glyphs.cell_width && glyphs.cell_height && glyphs.columns && glyphs.rows && glyphs.sheet_count,
            "BRFNT empty glyph grid");
    require(std::size_t(glyphs.columns) * (glyphs.cell_width + 1) <= glyphs.width &&
                std::size_t(glyphs.rows) * (glyphs.cell_height + 1) <= glyphs.height,
            "BRFNT cells exceed sheet");
    unsigned tile_width = 0, tile_height = 0;
    switch (glyphs.format) {
    case 0:
        tile_width = 8;
        tile_height = 8;
        break; // GX_TF_I4
    case 2:
        tile_width = 8;
        tile_height = 4;
        break; // GX_TF_IA4
    case 5:
        tile_width = 4;
        tile_height = 4;
        break; // GX_TF_RGB5A3
    default:
        throw AssetError("unsupported BRFNT sheet format");
    }
    const auto sheet_bytes = std::size_t((glyphs.width + tile_width - 1) / tile_width) *
                             ((glyphs.height + tile_height - 1) / tile_height) * 32;
    require(glyphs.sheet_size == sheet_bytes, "BRFNT sheet byte extent");
    const auto images = bytes.be32(g + 20);
    const auto all_sheets = checked_multiply(glyphs.sheet_count, glyphs.sheet_size);
    require(images >= glyph.body + 24 && images <= glyph.end && all_sheets == glyph.end - images,
            "BRFNT sheet payload outside TGLP");
    glyphs.sheets = bytes.subview(images, all_sheets);
    require(default_widths.glyph_width <= glyphs.width - ((glyphs.columns - 1) * (glyphs.cell_width + 1) + 1),
            "BRFNT default glyph width exceeds sheet");
    const auto capacity = checked_multiply(checked_multiply(glyphs.columns, glyphs.rows), glyphs.sheet_count);
    const auto check_index = [&](std::size_t index, bool allow_missing) {
        require((allow_missing && index == 0xffff) || (index < capacity && index < 0xffff),
                "BRFNT glyph index outside sheet grid");
    };
    check_index(alternate, false);
    const auto chain = [&](std::uint32_t offset, std::uint32_t type, const auto& decode) {
        std::vector<bool> seen(blocks.size());
        std::size_t count = 0;
        while (offset) {
            const auto& block = find(offset, type);
            const auto index = std::size_t(&block - blocks.data());
            require(!seen[index], "BRFNT cyclic section chain");
            seen[index] = true;
            ++count;
            offset = decode(block);
        }
        require(count == std::size_t(std::count_if(blocks.begin(), blocks.end(),
                                                   [&](const auto& b) { return b.type == type; })),
                "BRFNT unlinked section");
    };
    chain(bytes.be32(at + 12), cwdh, [&](const Block& block) {
        require(block.end - block.body >= 8, "BRFNT CWDH header");
        const auto p = block.body;
        const auto begin = bytes.be16(p), end = bytes.be16(p + 2);
        require(begin <= end, "BRFNT reversed width range");
        check_index(end, false);
        const auto count = std::size_t(end) - begin + 1;
        exact_body(block, 8 + count * 3);
        BrfntWidthRange range{begin, end, {}};
        range.widths.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto value = read_width(bytes, p + 8 + i * 3);
            const auto x = ((begin + i) % glyphs.columns) * (glyphs.cell_width + 1) + 1;
            require(value.glyph_width <= glyphs.width - x, "BRFNT glyph width exceeds sheet");
            range.widths.push_back(value);
        }
        widths.push_back(std::move(range));
        return bytes.be32(p + 4);
    });
    chain(bytes.be32(at + 16), cmap, [&](const Block& block) {
        require(block.end - block.body >= 14, "BRFNT CMAP header");
        const auto p = block.body;
        const auto begin = bytes.be16(p), end = bytes.be16(p + 2), method = bytes.be16(p + 4);
        require(begin <= end && bytes.be16(p + 6) == 0, "BRFNT code map range or reserved field");
        std::size_t count = 0;
        switch (method) {
        case 0:
            count = 1;
            break;
        case 1:
            count = std::size_t(end) - begin + 1;
            break;
        case 2:
            count = 1 + std::size_t(bytes.be16(p + 12)) * 2;
            break;
        default:
            throw AssetError("unsupported BRFNT map method");
        }
        exact_body(block, 12 + count * 2);
        BrfntCodeMap map{begin, end, method, {}};
        map.words.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
            map.words.push_back(bytes.be16(p + 12 + i * 2));
        if (method == 0)
            check_index(std::size_t(map.words[0]) + end - begin, false);
        else if (method == 1) {
            for (auto index : map.words)
                check_index(index, true);
        } else {
            for (std::size_t i = 0; i < map.words[0]; ++i) {
                const auto code = map.words[1 + i * 2];
                require(code >= begin && code <= end && (!i || map.words[1 + (i - 1) * 2] < code),
                        "BRFNT unsorted scan map");
                check_index(map.words[2 + i * 2], true);
            }
        }
        maps.push_back(std::move(map));
        return bytes.be32(p + 8);
    });
}
} // namespace galaxy::assets
