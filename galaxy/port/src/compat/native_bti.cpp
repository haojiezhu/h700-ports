#include "compat/native_bti.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <JSystem/JUtility/JUTTexture.hpp>
#undef gx
#include "graphics/native_gx_sdk.hpp"
#include <algorithm>
#include <cstring>
#include <vector>

namespace galaxy::compat {
namespace {
using assets::ByteView;
using assets::AssetError;
void require(bool value, const char* message) { if (!value) throw AssetError(message); }
struct BtiResource : JKRDisposer {
    std::vector<u64> words;
    gx::NativeSource image_source, palette_source;
    explicit BtiResource(ByteView bytes) {
        HostAllocationScope payload;
        bytes.check(0, 32);
        require(bytes.size() <= native_archive_byte_limit, "BTI resource exceeds native bound");
        const auto format = bytes.u8(0);
        require(format <= 6 || (format >= 8 && format <= 10) || format == 14, "unsupported BTI image format");
        const auto width = bytes.be16(2), height = bytes.be16(4), palette_count = bytes.be16(10);
        require(width && height && width <= 1024 && height <= 1024, "invalid BTI dimensions");
        require(bytes.u8(6) <= 2 && bytes.u8(7) <= 2 && bytes.u8(20) <= 5 && bytes.u8(21) <= 1 &&
                bytes.u8(19) <= 2, "invalid BTI sampler");
        for (auto at : {16u, 17u, 18u}) require(bytes.u8(at) <= 1, "invalid BTI boolean");
        const auto levels = bytes.u8(24);
        unsigned maximum_levels = 1;
        for (auto size = std::max(width, height); size > 1; size >>= 1) ++maximum_levels;
        require(levels && levels <= maximum_levels && bytes.u8(22) <= bytes.u8(23) &&
                bytes.u8(23) <= (levels - 1) * 8, "invalid BTI mip levels");
        const auto image = bytes.be32(28);
        const auto image_bytes = GXGetTexBufferSize(width, height, format, levels > 1, levels);
        require(image >= 32 && image % 32 == 0, "invalid BTI image offset");
        bytes.check(image, image_bytes);
        const bool indexed = format >= 8 && format <= 10;
        require(indexed == bool(palette_count), "BTI indexed format/palette mismatch");
        auto palette = bytes.be32(12);
        const auto palette_bytes = std::size_t(palette_count) * 2;
        if (indexed) {
            require(palette_count <= (format == 8 ? 16 : format == 9 ? 256 : 16384) && bytes.u8(9) <= 2,
                    "invalid BTI palette");
            require(palette >= 32 && palette % 32 == 0, "invalid BTI palette offset");
            bytes.check(palette, palette_bytes);
            require(palette + palette_bytes <= image || image + image_bytes <= palette, "overlapping BTI image/palette");
        }
        // Petari's default TLUT regions load 256 or 16384 entries, even for smaller palettes.
        const auto native_palette = (bytes.size() + 31) & ~std::size_t(31);
        const auto palette_capacity = indexed ? (palette_count > 256 ? 32768u : 512u) : 0u;
        words.resize(((indexed ? native_palette + palette_capacity : bytes.size()) + 7) / 8);
        auto* data = reinterpret_cast<u8*>(words.data());
        std::memcpy(data, bytes.data(), bytes.size());
        for (auto at : {2u, 4u, 10u, 26u}) { const auto value = bytes.be16(at); std::memcpy(data + at, &value, 2); }
        for (auto at : {12u, 28u}) { const auto value = bytes.be32(at); std::memcpy(data + at, &value, 4); }
        image_source = gx::register_bound_source(data + image, image_bytes, gx::SourceEncoding::canonical_big_endian);
        if (!image_source) throw AssetError("cannot register native BTI image");
        if (indexed) {
            std::memcpy(data + native_palette, bytes.data() + palette, palette_bytes);
            palette = static_cast<u32>(native_palette);
            std::memcpy(data + 12, &palette, 4);
            palette_source = gx::register_bound_source(data + palette, palette_capacity, gx::SourceEncoding::canonical_big_endian);
            if (!palette_source) throw AssetError("cannot register native BTI palette");
        }
    }
};
}
const ResTIMG* load_native_bti(ByteView bytes, JKRHeap* heap) {
    if (!heap) throw AssetError("native BTI requires a live game heap");
    HeapAllocationScope anchor(heap);
    auto* resource = new BtiResource(bytes);
    return reinterpret_cast<const ResTIMG*>(resource->words.data());
}
const ResTIMG* load_native_bti(const void* resource) {
    const auto bytes = resolve_native_resource_size(resource);
    if (!bytes) throw AssetError("native BTI requires a bounded resource");
    return load_native_bti(ByteView(resource, bytes), JKRHeap::getCurrentHeap());
}
}
