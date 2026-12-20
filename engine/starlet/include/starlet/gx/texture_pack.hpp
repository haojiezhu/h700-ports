#pragma once

#include "starlet/gx/texture.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace starlet::gx {

// GLES 3.0+ sized internal formats used to upload GX textures.
// Values index GlesDirectStats::texture_upload_bytes directly.
enum class GlesTextureFormat : std::uint8_t {
    rgba8 = 0,    // GL_RGBA8,                        4 B/texel,   swizzle r,g,b,a
    r8 = 1,       // GL_R8,                           1 B/texel,   swizzle r,r,r,r
    rg8 = 2,      // GL_RG8,                          2 B/texel,   swizzle r,r,r,g
    rgb565 = 3,   // GL_RGB565,                       2 B/texel,   swizzle r,g,b,a
    rgb5_a1 = 4,  // GL_RGB5_A1,                      2 B/texel,   swizzle r,g,b,a
    astc_4x4 = 5, // GL_COMPRESSED_RGBA_ASTC_4x4_KHR, 16 B/4x4 blk (8 bpp), direct CMPR transcode
};
inline constexpr std::size_t gles_texture_format_count = 6;

constexpr std::size_t gles_texture_bytes_per_texel(GlesTextureFormat format) {
    switch (format) {
    case GlesTextureFormat::r8: return 1;
    case GlesTextureFormat::rg8:
    case GlesTextureFormat::rgb565:
    case GlesTextureFormat::rgb5_a1: return 2;
    case GlesTextureFormat::astc_4x4: return 1;
    case GlesTextureFormat::rgba8: return 4;
    }
    return 4;
}

constexpr std::size_t astc_4x4_level_bytes(unsigned width, unsigned height) {
    return std::size_t{(width + 3u) / 4u} * ((height + 3u) / 4u) * 16u;
}

// Total compressed bytes for the first levels mip levels of an ASTC 4x4 texture.
std::size_t astc_4x4_texture_bytes(const TextureDescriptor&, unsigned levels);

// Transcodes one big-endian 8-byte GX CMPR (DXT1) 4x4 sub-block into one 16-byte
// ASTC 4x4 LDR block without decoding texels to RGBA8.
// Guarantees <= 2/255 max RGB channel error across all RGB565 endpoint pairs for opaque
// blocks (<= 1/255 for green on high-contrast blocks and all c0 <= c1 blocks) and exact
// 0/255 alpha for transparent blocks.
// The transcoders return false if the model is unspecified or an S3TC block needs
// transparent black outside its RGB endpoint line. Discard the output and use RGBA8.
bool transcode_cmpr_block_to_astc_4x4(const std::uint8_t* cmpr_block, std::uint8_t* astc_block,
                                      TextureCmprModel);

// Transcodes one GX CMPR mip level (8x8 GX tiles of four 4x4 DXT1 sub-blocks) of arbitrary
// dimensions (including non-multiple-of-4 and 1x1/2x2/4x4 mips) into row-major ASTC 4x4
// blocks in out (which must hold at least astc_4x4_level_bytes(width, height) bytes).
bool transcode_cmpr_to_astc_4x4(const std::uint8_t* source, unsigned width, unsigned height,
                                TextureCmprModel, std::uint8_t* out);

// Transcodes base-level GX CMPR rows [y, min(y + height, d.height)) directly from the base
// level's GX source bytes into out (astc_4x4_level_bytes(d.width, actual_rows) bytes).
// y must be a multiple of the 8-texel CMPR tile height.
bool transcode_cmpr_rows_to_astc_4x4(const TextureDescriptor&, TextureCmprModel, const std::uint8_t* source,
                                     unsigned y, unsigned height, std::uint8_t* out);

struct TexturePackOptions {
    bool compact_textures = true;
    bool force_rgba8 = false;
};

struct PackedTexture {
    GlesTextureFormat format = GlesTextureFormat::rgba8;
    // Bytes written to the caller's packed buffer (0 when format == rgba8, since callers
    // upload TextureLevel::rgba directly without copying).
    std::size_t bytes = 0;
    std::array<std::size_t, 11> level_offsets{};
};

// Upper bound on packed bytes pack_texture_levels may write to out (0 when the texture
// stays RGBA8 regardless of its decoded texels, including CMPR which uses ASTC directly).
std::size_t max_packed_texture_bytes(const TextureDescriptor&, TexturePackOptions, std::size_t total_texels);

// Picks the smallest allowed uncompressed GLES format from the GX descriptor and decoded
// RGBA8 levels and packs every mip level into out (which must hold at least
// max_packed_texture_bytes). When the chosen format is rgba8, bytes is 0 and callers upload
// level.rgba directly.
// RGB5A3 (direct or palette) selects rgb5_a1 only when every texel of every level has
// 5-bit-exact RGB ((c & 7) == (c >> 5)) and alpha 0 or 255; GLES expands 5-bit and 6-bit
// channels as c/31 and c/63, which differs from bit-replicated 8-bit values by at most
// 21/31 (~0.68/255) for 5-bit (c in {3,7,24,28} round off by 1/255) and 45/63 (~0.71/255)
// for 6-bit (c in {11..15,48..52} round off by 1/255).
PackedTexture pack_texture_levels(const TextureDescriptor&, const std::vector<TextureLevel>&, TexturePackOptions,
                                  std::uint8_t* out);

// Packs decoded base-level rows into an existing uncompressed GLES texture's format (for
// in-place partial uploads). Returns false when a texel does not fit target_format so the
// caller can widen and re-upload the whole texture. Writes nothing and returns true for rgba8.
bool pack_texture_rows(TextureFormat gx_format, GlesTextureFormat target_format, const std::uint8_t* rgba,
                       std::size_t texel_count, std::uint8_t* out);

} // namespace starlet::gx
