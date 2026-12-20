#include "assets/tpl.hpp"
#include "assets/layout_reader.hpp"
#include <algorithm>

namespace galaxy::assets {
using namespace layout_reader;
Tpl::Tpl(ByteView b) : source(b) {
    b.check(0, 12); require(b.be32(0) == 0x0020af30, "invalid TPL signature");
    auto count = b.be32(4), table = b.be32(8);
    require(count && table >= 12, "invalid TPL descriptor table"); b.check(table, checked_multiply(count, 8));
    textures.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto at = b.be32(table + 8*i), pal = b.be32(table + 8*i + 4);
        require(at >= table + std::size_t(count)*8, "TPL image header overlaps descriptors"); b.check(at, 36);
        TplTexture t; t.height = b.be16(at); t.width = b.be16(at + 2); t.format = b.be32(at + 4);
        require(t.width && t.height && t.width <= 1024 && t.height <= 1024, "invalid TPL dimensions");
        require(b.be32(at + 12) <= 2 && b.be32(at + 16) <= 2 && b.be32(at + 20) <= 5 && b.be32(at + 24) <= 1,
                "invalid TPL sampler");
        (void)real(b, at + 28);
        require(b.u8(at + 32) <= 1 && b.u8(at + 35) == 0, "TPL unpacked/edge flag unsupported");
        auto min_lod = b.u8(at + 33), max_lod = b.u8(at + 34);
        require(min_lod <= max_lod, "invalid TPL LOD range");
        unsigned tile_w, tile_h, tile_bytes = 32;
        switch (t.format) {
        case 0: case 8: tile_w=8; tile_h=8; break;
        case 1: case 2: case 9: tile_w=8; tile_h=4; break;
        case 3: case 4: case 5: case 10: tile_w=4; tile_h=4; break;
        case 6: tile_w=4; tile_h=4; tile_bytes=64; break;
        case 14: tile_w=8; tile_h=8; break;
        default: throw AssetError("unsupported TPL texture format");
        }
        std::size_t extent = 0; unsigned w=t.width, h=t.height;
        unsigned maximum = 0;
        for (auto dimension=std::max(w,h); dimension>1; dimension>>=1) ++maximum;
        require(max_lod <= maximum, "TPL LOD exceeds image dimensions");
        for (unsigned level=0; level<=max_lod; ++level) {
            extent = checked_add(extent, checked_multiply(checked_multiply((w+tile_w-1)/tile_w, (h+tile_h-1)/tile_h), tile_bytes));
            w=std::max(1u,w/2); h=std::max(1u,h/2);
        }
        auto image = b.be32(at + 8); require(image >= at + 36 && image % 32 == 0, "invalid TPL image offset");
        t.image = b.subview(image, extent);
        if (pal) {
            require(pal >= table + std::size_t(count)*8, "TPL palette header overlaps descriptors"); b.check(pal, 12);
            t.palette_entries = b.be16(pal); t.palette_format = b.be32(pal + 4);
            require(t.palette_entries && t.palette_entries <= 16384 && t.palette_format <= 2 && b.u8(pal + 2) == 0,
                    "invalid TPL palette header");
            auto data = b.be32(pal + 8); require(data >= pal + 12 && data % 32 == 0, "invalid TPL palette offset");
            t.palette = b.subview(data, std::size_t(t.palette_entries)*2);
        }
        const bool indexed = t.format == 8 || t.format == 9 || t.format == 10;
        require(indexed == bool(pal), "TPL indexed format/palette mismatch");
        textures.push_back(t);
    }
}
} // namespace galaxy::assets
