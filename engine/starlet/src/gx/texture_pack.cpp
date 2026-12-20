#include "starlet/gx/texture_pack.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>
#if defined(__ARM_NEON) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#include <arm_neon.h>
#define STARLET_TEXTURE_PACK_NEON 1
#else
#define STARLET_TEXTURE_PACK_NEON 0
#endif

namespace starlet::gx {
namespace {

bool indexed(TextureFormat format) {
    return format == TextureFormat::ci4 || format == TextureFormat::ci8 || format == TextureFormat::ci14x2;
}

std::uint8_t e5(unsigned c) { return static_cast<std::uint8_t>((c << 3) | (c >> 2)); }
std::uint8_t e6(unsigned c) { return static_cast<std::uint8_t>((c << 2) | (c >> 4)); }
std::uint8_t u63(unsigned c) { return static_cast<std::uint8_t>((c << 2) | (c >> 4)); }
std::uint8_t u127(unsigned c) { return static_cast<std::uint8_t>((c << 1) | (c >> 6)); }

#if STARLET_TEXTURE_PACK_NEON
bool any_nonzero(uint8x16_t v) {
#if defined(__aarch64__)
    return vmaxvq_u8(v) != 0;
#else
    const uint64x2_t q = vreinterpretq_u64_u8(v);
    return (vgetq_lane_u64(q, 0) | vgetq_lane_u64(q, 1)) != 0;
#endif
}
#endif

void pack_r8_scalar(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) out[i] = rgba[i * 4];
}

void pack_r8(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    std::size_t i = 0;
#if STARLET_TEXTURE_PACK_NEON
    for (; i + 16 <= count; i += 16) {
        const uint8x16x4_t px = vld4q_u8(rgba + i * 4);
        vst1q_u8(out + i, px.val[0]);
    }
#endif
    pack_r8_scalar(rgba + i * 4, out + i, count - i);
}

bool pack_r8_if_intensity_scalar(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t r = rgba[i * 4 + 0], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
        if ((r ^ g) | (r ^ b) | (r ^ a)) return false;
        out[i] = r;
    }
    return true;
}

bool pack_r8_if_intensity(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    std::size_t i = 0;
#if STARLET_TEXTURE_PACK_NEON
    for (; i + 16 <= count; i += 16) {
        const uint8x16x4_t px = vld4q_u8(rgba + i * 4);
        const uint8x16_t diff = vorrq_u8(vorrq_u8(veorq_u8(px.val[0], px.val[1]), veorq_u8(px.val[0], px.val[2])),
                                         veorq_u8(px.val[0], px.val[3]));
        if (any_nonzero(diff)) return false;
        vst1q_u8(out + i, px.val[0]);
    }
#endif
    return pack_r8_if_intensity_scalar(rgba + i * 4, out + i, count - i);
}

void pack_rg8_scalar(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        out[i * 2 + 0] = rgba[i * 4 + 0];
        out[i * 2 + 1] = rgba[i * 4 + 3];
    }
}

void pack_rg8(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    std::size_t i = 0;
#if STARLET_TEXTURE_PACK_NEON
    for (; i + 16 <= count; i += 16) {
        const uint8x16x4_t px = vld4q_u8(rgba + i * 4);
        uint8x16x2_t rg;
        rg.val[0] = px.val[0];
        rg.val[1] = px.val[3];
        vst2q_u8(out + i * 2, rg);
    }
#endif
    pack_rg8_scalar(rgba + i * 4, out + i * 2, count - i);
}

// Exact bit-replicated 5-6-5 texels: the top 5/6/5 bits recover the exact GX channel codes.
void pack_rgb565_exact_scalar(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned r = rgba[i * 4 + 0], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2];
        const std::uint16_t v = static_cast<std::uint16_t>(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
        std::memcpy(out + i * 2, &v, 2);
    }
}

void pack_rgb565_exact(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    std::size_t i = 0;
#if STARLET_TEXTURE_PACK_NEON
    auto pack8 = [](uint8x8_t r, uint8x8_t g, uint8x8_t b) {
        uint16x8_t v = vshll_n_u8(r, 8);
        v = vsriq_n_u16(v, vshll_n_u8(g, 8), 5);
        return vsriq_n_u16(v, vshll_n_u8(b, 8), 11);
    };
    for (; i + 16 <= count; i += 16) {
        const uint8x16x4_t px = vld4q_u8(rgba + i * 4);
        const uint16x8_t lo = pack8(vget_low_u8(px.val[0]), vget_low_u8(px.val[1]), vget_low_u8(px.val[2]));
        const uint16x8_t hi = pack8(vget_high_u8(px.val[0]), vget_high_u8(px.val[1]), vget_high_u8(px.val[2]));
        vst1q_u8(out + i * 2, vreinterpretq_u8_u16(lo));
        vst1q_u8(out + i * 2 + 16, vreinterpretq_u8_u16(hi));
    }
#endif
    pack_rgb565_exact_scalar(rgba + i * 4, out + i * 2, count - i);
}

// Checks by decoded bytes that every texel is 5-bit-exact RGB ((c & 7) == (c >> 5), rejecting
// 4-4-4 RGB5A3 texels including opaque 0x7xxx) with 1-bit alpha (0 or 255), and packs into
// GL_UNSIGNED_SHORT_5_5_5_1 in the same pass.
bool pack_rgb5_a1_exact_scalar(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t r = rgba[i * 4 + 0], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
        const unsigned bad = ((r & 7u) ^ (r >> 5)) | ((g & 7u) ^ (g >> 5)) | ((b & 7u) ^ (b >> 5)) |
                             (static_cast<std::uint8_t>(a + 1u) & 0xfeu);
        if (bad) return false;
        const std::uint16_t v = static_cast<std::uint16_t>(
            ((unsigned{r} & 0xf8u) << 8) | ((unsigned{g} & 0xf8u) << 3) | ((unsigned{b} & 0xf8u) >> 2) | (a >> 7));
        std::memcpy(out + i * 2, &v, 2);
    }
    return true;
}

bool pack_rgb5_a1_exact(const std::uint8_t* rgba, std::uint8_t* out, std::size_t count) {
    std::size_t i = 0;
#if STARLET_TEXTURE_PACK_NEON
    const uint8x16_t c7 = vdupq_n_u8(7), c1 = vdupq_n_u8(1), cfe = vdupq_n_u8(0xfe);
    auto pack8 = [](uint8x8_t r, uint8x8_t g, uint8x8_t b, uint8x8_t a) {
        uint16x8_t v = vshll_n_u8(r, 8);
        v = vsriq_n_u16(v, vshll_n_u8(g, 8), 5);
        v = vsriq_n_u16(v, vshll_n_u8(b, 8), 10);
        return vsriq_n_u16(v, vshll_n_u8(a, 8), 15);
    };
    for (; i + 16 <= count; i += 16) {
        const uint8x16x4_t px = vld4q_u8(rgba + i * 4);
        const uint8x16_t br = veorq_u8(vandq_u8(px.val[0], c7), vshrq_n_u8(px.val[0], 5));
        const uint8x16_t bg = veorq_u8(vandq_u8(px.val[1], c7), vshrq_n_u8(px.val[1], 5));
        const uint8x16_t bb = veorq_u8(vandq_u8(px.val[2], c7), vshrq_n_u8(px.val[2], 5));
        const uint8x16_t ba = vandq_u8(vaddq_u8(px.val[3], c1), cfe);
        if (any_nonzero(vorrq_u8(vorrq_u8(br, bg), vorrq_u8(bb, ba)))) return false;
        const uint16x8_t lo = pack8(vget_low_u8(px.val[0]), vget_low_u8(px.val[1]), vget_low_u8(px.val[2]), vget_low_u8(px.val[3]));
        const uint16x8_t hi = pack8(vget_high_u8(px.val[0]), vget_high_u8(px.val[1]), vget_high_u8(px.val[2]), vget_high_u8(px.val[3]));
        vst1q_u8(out + i * 2, vreinterpretq_u8_u16(lo));
        vst1q_u8(out + i * 2 + 16, vreinterpretq_u8_u16(hi));
    }
#endif
    return pack_rgb5_a1_exact_scalar(rgba + i * 4, out + i * 2, count - i);
}

template <class Pack>
PackedTexture pack_fixed(GlesTextureFormat format, const std::vector<TextureLevel>& levels, std::uint8_t* out, Pack pack) {
    PackedTexture result;
    result.format = format;
    const std::size_t bpp = gles_texture_bytes_per_texel(format);
    std::size_t offset = 0;
    for (std::size_t lod = 0; lod < levels.size(); ++lod) {
        const auto& level = levels[lod];
        const std::size_t texels = std::size_t{level.width} * level.height;
        result.level_offsets[lod] = offset;
        pack(level.rgba.data(), out + offset, texels);
        offset += texels * bpp;
    }
    result.bytes = offset;
    return result;
}

template <class TryPack>
bool try_pack_all(GlesTextureFormat format, const std::vector<TextureLevel>& levels, std::uint8_t* out, TryPack try_pack,
                  PackedTexture& result) {
    result = {};
    result.format = format;
    const std::size_t bpp = gles_texture_bytes_per_texel(format);
    std::size_t offset = 0;
    for (std::size_t lod = 0; lod < levels.size(); ++lod) {
        const auto& level = levels[lod];
        const std::size_t texels = std::size_t{level.width} * level.height;
        result.level_offsets[lod] = offset;
        if (!try_pack(level.rgba.data(), out + offset, texels)) {
            result = {};
            return false;
        }
        offset += texels * bpp;
    }
    result.bytes = offset;
    return true;
}

// --- Direct GX CMPR (DXT1) -> ASTC 4x4 LDR transcoding ---
// Five 1-partition 4x4 ASTC block modes, all using pure-binary color endpoints (zero endpoint
// trits) and pre-reversed L1-resident weight tables (~9.8 KB total):
//   1) GX c0 > c1, max channel diff <= 80 (or no interpolated selectors):
//      bm 0x043 (D=0,H=0,R=6 -> maxW=5, 1t+1b, 42w bits, W={0,25,39,64}), CEM 8, 8-bit endpoints.
//      Exact endpoints (0/255 error), <= 2/255 on interpolated colors.
//   2) GX c0 > c1, high contrast (max diff > 80 with interpolated selectors):
//      bm 0x243 (D=0,H=1,R=6 -> maxW=23, 1t+3b, 74w bits, exact W={0,24,40,64} with all trits 0),
//      CEM 8, 6-bit binary endpoints (exact 6-bit green: <= 1/255; R/B <= 2/255 across all pairs).
//   3) S3TC c0 > c1 (1/3 and 2/3):
//      bm 0x042 (D=0,H=0,R=4 -> maxW=3, 2b, 32w bits, W={0,21,43,64}), CEM 8, 8-bit endpoints (<= 2/255).
//   4) Opaque c0 <= c1 (no selector 3):
//      bm 0x051 (D=0,H=0,R=3 -> maxW=2, 1t, 26w bits, exact W={0,32,64}), CEM 8, 8-bit endpoints (<= 1/255).
//   5) Transparent c0 <= c1 (has selector 3):
//      bm 0x451 (D=1,H=0,R=3 -> dual-plane maxW=2, 1t, 52w bits, CCS=3 Alpha), CEM 12,
//      7-bit binary endpoints (RGB <= 1/255 for GX, exact 0/255 alpha).

std::uint32_t bit_reverse(std::uint32_t value, unsigned bits) {
    std::uint32_t r = 0;
    for (unsigned i = 0; i < bits; ++i)
        if ((value >> i) & 1u) r |= 1u << (bits - 1u - i);
    return r;
}

// Khronos ASTC spec C.2.12: unpack 8-bit trit block T into 5 trits (t0..t4).
void decode_trit_block(unsigned T, unsigned t[5]) {
    unsigned C = 0;
    if (((T >> 2) & 7u) == 7u) {
        C = (((T >> 5) & 7u) << 2) | (T & 3u);
        t[4] = 2;
        t[3] = 2;
    } else {
        C = T & 31u;
        if (((T >> 5) & 3u) == 3u) {
            t[4] = 2;
            t[3] = (T >> 7) & 1u;
        } else {
            t[4] = (T >> 7) & 1u;
            t[3] = (T >> 5) & 3u;
        }
    }
    if ((C & 3u) == 3u) {
        t[2] = 2;
        t[1] = (C >> 4) & 1u;
        const unsigned c3 = (C >> 3) & 1u, c2 = (C >> 2) & 1u;
        t[0] = (c3 << 1) | (c2 & (1u ^ c3));
    } else if (((C >> 2) & 3u) == 3u) {
        t[2] = 2;
        t[1] = 2;
        t[0] = C & 3u;
    } else {
        t[2] = (C >> 4) & 1u;
        t[1] = (C >> 2) & 3u;
        const unsigned c1 = (C >> 1) & 1u, c0 = C & 1u;
        t[0] = (c1 << 1) | (c0 & (1u ^ c1));
    }
}

struct AstcTables {
    // Reverses GX CMPR row byte [p0 p1 p2 p3] (MSB first) to LSB-first [p3 p2 p1 p0].
    std::array<std::uint8_t, 256> rev_row{};
    // Base-3 index (t0 + 3*t1 + 9*t2 + 27*t3 + 81*t4) -> 8-bit trit block T.
    std::array<std::uint8_t, 243> trit_enc{};
    // Pre-reversed ISE weight tables keyed by 5 pixels (10 bits) or 4 pixels (8 bits):
    std::array<std::uint16_t, 1024> tbl5{};  // 13 bits (maxW=5, 1t+1b)
    std::array<std::uint8_t, 4> tail5{};     // 3 bits
    std::array<std::uint32_t, 1024> tbl23{}; // 23 bits (maxW=23, 1t+3b, all trits 0)
    std::array<std::uint8_t, 4> tail23{};    // 5 bits
    std::array<std::uint8_t, 256> tbl3{};    // 8 bits (maxW=3, 2b, S3TC)
    std::array<std::uint8_t, 1024> tbl2{};   // 8 bits (maxW=2, 1t)
    std::array<std::uint8_t, 4> tail2{};     // 2 bits
    std::array<std::uint16_t, 1024> tbl2d{}; // 16 bits (dual-plane maxW=2, 10 trits)
    std::array<std::uint8_t, 4> tail2d{};    // 4 bits
    // Nearest 6-bit and 7-bit endpoint quantizers for 5-bit and 6-bit GX RGB565 channels:
    std::array<std::uint8_t, 32> q6_of_5{};
    std::array<std::uint8_t, 32> q7_of_5{};
    std::array<std::uint8_t, 64> q7_of_6{};

    AstcTables() {
        for (unsigned b = 0; b < 256; ++b)
            rev_row[b] = static_cast<std::uint8_t>(((b & 0xc0u) >> 6) | ((b & 0x30u) >> 2) |
                                                   ((b & 0x0cu) << 2) | ((b & 0x03u) << 6));
        trit_enc.fill(0xff);
        for (unsigned T = 0; T < 256; ++T) {
            unsigned t[5];
            decode_trit_block(T, t);
            if (t[0] < 3 && t[1] < 3 && t[2] < 3 && t[3] < 3 && t[4] < 3) {
                const unsigned idx = t[0] + t[1] * 3u + t[2] * 9u + t[3] * 27u + t[4] * 81u;
                if (trit_enc[idx] == 0xff) trit_enc[idx] = static_cast<std::uint8_t>(T);
            }
        }
        auto enc5 = [this](unsigned t0, unsigned t1, unsigned t2, unsigned t3, unsigned t4) -> unsigned {
            return trit_enc[t0 + t1 * 3u + t2 * 9u + t3 * 27u + t4 * 81u];
        };

        // maxW=5 (1t+1b): sel 0->(t=0,m=0,W=0), 1->(0,1,W=64), 2->(2,0,W=25), 3->(2,1,W=39)
        static constexpr unsigned sel5_t[4] = {0, 0, 2, 2};
        static constexpr unsigned sel5_m[4] = {0, 1, 0, 1};
        for (unsigned k = 0; k < 1024; ++k) {
            const unsigned s0 = k & 3u, s1 = (k >> 2) & 3u, s2 = (k >> 4) & 3u, s3 = (k >> 6) & 3u, s4 = (k >> 8) & 3u;
            const unsigned T = enc5(sel5_t[s0], sel5_t[s1], sel5_t[s2], sel5_t[s3], sel5_t[s4]);
            const std::uint32_t bits13 = sel5_m[s0]
                                       | ((T & 3u) << 1) | (sel5_m[s1] << 3)
                                       | (((T >> 2) & 3u) << 4) | (sel5_m[s2] << 6)
                                       | (((T >> 4) & 1u) << 7) | (sel5_m[s3] << 8)
                                       | (((T >> 5) & 3u) << 9) | (sel5_m[s4] << 11)
                                       | (((T >> 7) & 1u) << 12);
            tbl5[k] = static_cast<std::uint16_t>(bit_reverse(bits13, 13));
        }
        for (unsigned s = 0; s < 4; ++s)
            tail5[s] = static_cast<std::uint8_t>(bit_reverse(sel5_m[s] | (sel5_t[s] << 1), 3));

        // maxW=23 (1t+3b): sel 0->(t=0,m=0,W=0), 1->(0,1,W=64), 2->(0,6,W=24), 3->(0,7,W=40). All T=0!
        static constexpr unsigned sel23_m[4] = {0, 1, 6, 7};
        for (unsigned k = 0; k < 1024; ++k) {
            const unsigned s0 = k & 3u, s1 = (k >> 2) & 3u, s2 = (k >> 4) & 3u, s3 = (k >> 6) & 3u, s4 = (k >> 8) & 3u;
            const std::uint32_t bits23 = sel23_m[s0] | (sel23_m[s1] << 5) | (sel23_m[s2] << 10) |
                                         (sel23_m[s3] << 14) | (sel23_m[s4] << 19);
            tbl23[k] = bit_reverse(bits23, 23);
        }
        for (unsigned s = 0; s < 4; ++s)
            tail23[s] = static_cast<std::uint8_t>(bit_reverse(sel23_m[s], 5));

        // maxW=3 (2b, S3TC): sel 0->0 (W=0), 1->3 (W=64), 2->1 (W=21), 3->2 (W=43)
        static constexpr unsigned sel3_m[4] = {0, 3, 1, 2};
        for (unsigned k = 0; k < 256; ++k) {
            const unsigned bits8 = sel3_m[k & 3u] | (sel3_m[(k >> 2) & 3u] << 2) |
                                   (sel3_m[(k >> 4) & 3u] << 4) | (sel3_m[(k >> 6) & 3u] << 6);
            tbl3[k] = static_cast<std::uint8_t>(bit_reverse(bits8, 8));
        }

        // maxW=2 (1t, opaque c0 <= c1): sel 0->0 (W=0), 1->2 (W=64), 2->1 (W=32), 3->1
        static constexpr unsigned sel2_t[4] = {0, 2, 1, 1};
        for (unsigned k = 0; k < 1024; ++k) {
            const unsigned T = enc5(sel2_t[k & 3u], sel2_t[(k >> 2) & 3u], sel2_t[(k >> 4) & 3u],
                                    sel2_t[(k >> 6) & 3u], sel2_t[(k >> 8) & 3u]);
            tbl2[k] = static_cast<std::uint8_t>(bit_reverse(T, 8));
        }
        for (unsigned s = 0; s < 4; ++s)
            tail2[s] = static_cast<std::uint8_t>(bit_reverse(sel2_t[s], 2));

        // Dual-plane maxW=2 (1t, transparent c0 <= c1): interleaved (rgb_trit, alpha_trit).
        // sel 0->(0,0), 1->(2,0), 2->(1,0), 3->(1,2)
        static constexpr unsigned sel2d_rgb[4] = {0, 2, 1, 1};
        static constexpr unsigned sel2d_a[4] = {0, 0, 0, 2};
        for (unsigned k = 0; k < 1024; ++k) {
            unsigned trits[10];
            for (unsigned i = 0; i < 5; ++i) {
                const unsigned s = (k >> (2u * i)) & 3u;
                trits[2 * i] = sel2d_rgb[s];
                trits[2 * i + 1] = sel2d_a[s];
            }
            const unsigned T0 = enc5(trits[0], trits[1], trits[2], trits[3], trits[4]);
            const unsigned T1 = enc5(trits[5], trits[6], trits[7], trits[8], trits[9]);
            tbl2d[k] = static_cast<std::uint16_t>(bit_reverse(T0 | (T1 << 8), 16));
        }
        for (unsigned s = 0; s < 4; ++s)
            tail2d[s] = static_cast<std::uint8_t>(bit_reverse(sel2d_rgb[s] | (sel2d_a[s] << 2), 4));

        for (unsigned c = 0; c < 32; ++c) {
            const int target = e5(c);
            unsigned best6 = 0, best7 = 0;
            int err6 = 256, err7 = 256;
            for (unsigned q = 0; q < 64; ++q) {
                const int d = std::abs(int(u63(q)) - target);
                if (d < err6) { err6 = d; best6 = q; }
            }
            for (unsigned q = 0; q < 128; ++q) {
                const int d = std::abs(int(u127(q)) - target);
                if (d < err7) { err7 = d; best7 = q; }
            }
            q6_of_5[c] = static_cast<std::uint8_t>(best6);
            q7_of_5[c] = static_cast<std::uint8_t>(best7);
        }
        for (unsigned c = 0; c < 64; ++c) {
            const int target = e6(c);
            unsigned best7 = 0;
            int err7 = 256;
            for (unsigned q = 0; q < 128; ++q) {
                const int d = std::abs(int(u127(q)) - target);
                if (d < err7) { err7 = d; best7 = q; }
            }
            q7_of_6[c] = static_cast<std::uint8_t>(best7);
        }
    }
};

const AstcTables& astc_tables() {
    static const AstcTables tables;
    return tables;
}

inline void store_astc_block(std::uint8_t* out, std::uint64_t lo, std::uint64_t hi) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    std::memcpy(out, &lo, 8);
    std::memcpy(out + 8, &hi, 8);
#else
    for (unsigned i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>(lo >> (i * 8));
        out[8 + i] = static_cast<std::uint8_t>(hi >> (i * 8));
    }
#endif
}

inline bool transcode_cmpr_block(const AstcTables& t, const std::uint8_t* block, std::uint8_t* out, bool gx_model) {
    const unsigned a = (unsigned{block[0]} << 8) | block[1];
    const unsigned b = (unsigned{block[2]} << 8) | block[3];
    const unsigned r0_5 = a >> 11, g0_6 = (a >> 5) & 63u, b0_5 = a & 31u;
    const unsigned r1_5 = b >> 11, g1_6 = (b >> 5) & 63u, b1_5 = b & 31u;
    std::uint32_t sel = std::uint32_t{t.rev_row[block[4]]}
                      | (std::uint32_t{t.rev_row[block[5]]} << 8)
                      | (std::uint32_t{t.rev_row[block[6]]} << 16)
                      | (std::uint32_t{t.rev_row[block[7]]} << 24);

    std::uint64_t lo = 0, hi = 0;
    if (a > b) {
        unsigned r0 = e5(r0_5), g0 = e6(g0_6), b0 = e5(b0_5);
        unsigned r1 = e5(r1_5), g1 = e6(g1_6), b1 = e5(b1_5);
        if (!gx_model) {
            // S3TC opaque (1/3, 2/3): maxW=3, 8-bit endpoints.
            if (r1 + g1 + b1 < r0 + g0 + b0) {
                std::swap(r0, r1); std::swap(g0, g1); std::swap(b0, b1);
                sel ^= 0x55555555u;
            }
            lo = 0x10042ull | (std::uint64_t{r0} << 17) | (std::uint64_t{r1} << 25) |
                 (std::uint64_t{g0} << 33) | (std::uint64_t{g1} << 41) |
                 (std::uint64_t{b0} << 49) | (std::uint64_t{b1 & 0x7fu} << 57);
            hi = std::uint64_t{b1 >> 7}
               | (std::uint64_t{t.tbl3[sel & 255u]} << 56)
               | (std::uint64_t{t.tbl3[(sel >> 8) & 255u]} << 48)
               | (std::uint64_t{t.tbl3[(sel >> 16) & 255u]} << 40)
               | (std::uint64_t{t.tbl3[sel >> 24]} << 32);
        } else {
            const int dr = std::abs(int(r0) - int(r1));
            const int dg = std::abs(int(g0) - int(g1));
            const int db = std::abs(int(b0) - int(b1));
            if (std::max(dr, std::max(dg, db)) <= 80 || (sel & 0xaaaaaaaau) == 0) {
                // GX opaque low/moderate contrast or endpoints only: maxW=5, exact 8-bit endpoints.
                if (r1 + g1 + b1 < r0 + g0 + b0) {
                    std::swap(r0, r1); std::swap(g0, g1); std::swap(b0, b1);
                    sel ^= 0x55555555u;
                }
                lo = 0x10043ull | (std::uint64_t{r0} << 17) | (std::uint64_t{r1} << 25) |
                     (std::uint64_t{g0} << 33) | (std::uint64_t{g1} << 41) |
                     (std::uint64_t{b0} << 49) | (std::uint64_t{b1 & 0x7fu} << 57);
                hi = std::uint64_t{b1 >> 7}
                   | (std::uint64_t{t.tbl5[sel & 1023u]} << 51)
                   | (std::uint64_t{t.tbl5[(sel >> 10) & 1023u]} << 38)
                   | (std::uint64_t{t.tbl5[(sel >> 20) & 1023u]} << 25)
                   | (std::uint64_t{t.tail5[sel >> 30]} << 22);
            } else {
                // GX opaque high contrast: maxW=23, exact 3/8 & 5/8 weights, 6-bit binary endpoints.
                unsigned qr0 = t.q6_of_5[r0_5], qg0 = g0_6, qb0 = t.q6_of_5[b0_5];
                unsigned qr1 = t.q6_of_5[r1_5], qg1 = g1_6, qb1 = t.q6_of_5[b1_5];
                if (unsigned{u63(qr1)} + u63(qg1) + u63(qb1) < unsigned{u63(qr0)} + u63(qg0) + u63(qb0)) {
                    std::swap(qr0, qr1); std::swap(qg0, qg1); std::swap(qb0, qb1);
                    sel ^= 0x55555555u;
                }
                const std::uint32_t g2 = t.tbl23[(sel >> 20) & 1023u];
                lo = 0x10243ull | (std::uint64_t{qr0} << 17) | (std::uint64_t{qr1} << 23) |
                     (std::uint64_t{qg0} << 29) | (std::uint64_t{qg1} << 35) |
                     (std::uint64_t{qb0} << 41) | (std::uint64_t{qb1} << 47) |
                     (std::uint64_t{t.tail23[sel >> 30]} << 54) |
                     (std::uint64_t{g2 & 31u} << 59);
                hi = (std::uint64_t{t.tbl23[sel & 1023u]} << 41)
                   | (std::uint64_t{t.tbl23[(sel >> 10) & 1023u]} << 18)
                   | std::uint64_t{g2 >> 5};
            }
        }
    } else if ((sel & (sel >> 1) & 0x55555555u) == 0) {
        // Opaque c0 <= c1 (no selector 3): maxW=2, exact 0/0.5/1 weights, 8-bit endpoints.
        unsigned r0 = e5(r0_5), g0 = e6(g0_6), b0 = e5(b0_5);
        unsigned r1 = e5(r1_5), g1 = e6(g1_6), b1 = e5(b1_5);
        if (r1 + g1 + b1 < r0 + g0 + b0) {
            std::swap(r0, r1); std::swap(g0, g1); std::swap(b0, b1);
            sel ^= (~(sel >> 1) & 0x55555555u);
        }
        lo = 0x10051ull | (std::uint64_t{r0} << 17) | (std::uint64_t{r1} << 25) |
             (std::uint64_t{g0} << 33) | (std::uint64_t{g1} << 41) |
             (std::uint64_t{b0} << 49) | (std::uint64_t{b1 & 0x7fu} << 57);
        hi = std::uint64_t{b1 >> 7}
           | (std::uint64_t{t.tbl2[sel & 1023u]} << 56)
           | (std::uint64_t{t.tbl2[(sel >> 10) & 1023u]} << 48)
           | (std::uint64_t{t.tbl2[(sel >> 20) & 1023u]} << 40)
           | (std::uint64_t{t.tail2[sel >> 30]} << 38);
    } else {
        // Transparent c0 <= c1 (has selector 3): dual-plane maxW=2, CEM 12, CCS=3 (Alpha), 7-bit endpoints.
        unsigned qr0 = t.q7_of_5[r0_5], qg0 = t.q7_of_6[g0_6], qb0 = t.q7_of_5[b0_5];
        unsigned qr1 = t.q7_of_5[r1_5], qg1 = t.q7_of_6[g1_6], qb1 = t.q7_of_5[b1_5];
        if (!gx_model) {
            if (a != 0) return false; // The alpha plane cannot independently select black for RGB.
            // S3TC transparent with c0 == (0,0,0): s0 == 0 <= s1 (no blue-contraction swap),
            // map selector 3 to rgb_trit = 0 so transparent texels decode to exact (0,0,0,0).
            std::uint64_t w_rev = 0;
            static constexpr unsigned s3tc_rgb[4] = {0, 2, 1, 0};
            static constexpr unsigned s3tc_a[4] = {0, 0, 0, 2};
            for (unsigned g = 0; g < 3; ++g) {
                const unsigned k = (sel >> (g * 10u)) & 1023u;
                unsigned trits[10];
                for (unsigned i = 0; i < 5; ++i) {
                    const unsigned s = (k >> (2u * i)) & 3u;
                    trits[2 * i] = s3tc_rgb[s];
                    trits[2 * i + 1] = s3tc_a[s];
                }
                const unsigned T0 = t.trit_enc[trits[0] + trits[1] * 3u + trits[2] * 9u + trits[3] * 27u + trits[4] * 81u];
                const unsigned T1 = t.trit_enc[trits[5] + trits[6] * 3u + trits[7] * 9u + trits[8] * 27u + trits[9] * 81u];
                w_rev |= std::uint64_t{bit_reverse(T0 | (T1 << 8), 16)} << (48u - g * 16u);
            }
            const unsigned s15 = sel >> 30;
            w_rev |= std::uint64_t{bit_reverse(s3tc_rgb[s15] | (s3tc_a[s15] << 2), 4)} << 12;
            lo = 0x18451ull | (std::uint64_t{qr0} << 17) | (std::uint64_t{qr1} << 24) |
                 (std::uint64_t{qg0} << 31) | (std::uint64_t{qg1} << 38) |
                 (std::uint64_t{qb0} << 45) | (std::uint64_t{qb1} << 52) | (0x1full << 59);
            hi = 0x03ull | (3ull << 10) | w_rev;
        } else {
            if (unsigned{u127(qr1)} + u127(qg1) + u127(qb1) < unsigned{u127(qr0)} + u127(qg0) + u127(qb0)) {
                std::swap(qr0, qr1); std::swap(qg0, qg1); std::swap(qb0, qb1);
                sel ^= (~(sel >> 1) & 0x55555555u);
            }
            lo = 0x18451ull | (std::uint64_t{qr0} << 17) | (std::uint64_t{qr1} << 24) |
                 (std::uint64_t{qg0} << 31) | (std::uint64_t{qg1} << 38) |
                 (std::uint64_t{qb0} << 45) | (std::uint64_t{qb1} << 52) | (0x1full << 59);
            hi = 0x03ull | (3ull << 10)
               | (std::uint64_t{t.tbl2d[sel & 1023u]} << 48)
               | (std::uint64_t{t.tbl2d[(sel >> 10) & 1023u]} << 32)
               | (std::uint64_t{t.tbl2d[(sel >> 20) & 1023u]} << 16)
               | (std::uint64_t{t.tail2d[sel >> 30]} << 12);
        }
    }
    store_astc_block(out, lo, hi);
    return true;
}

} // namespace

std::size_t astc_4x4_texture_bytes(const TextureDescriptor& d, unsigned levels) {
    std::size_t bytes = 0;
    unsigned width = d.width, height = d.height;
    for (unsigned lod = 0; lod < levels; ++lod) {
        bytes += astc_4x4_level_bytes(width, height);
        width = std::max(1u, width / 2u);
        height = std::max(1u, height / 2u);
    }
    return bytes;
}

bool transcode_cmpr_block_to_astc_4x4(const std::uint8_t* cmpr_block, std::uint8_t* astc_block,
                                      TextureCmprModel model) {
    return model != TextureCmprModel::reject_unverified &&
           transcode_cmpr_block(astc_tables(), cmpr_block, astc_block, model == TextureCmprModel::gx_candidate_v1);
}

bool transcode_cmpr_to_astc_4x4(const std::uint8_t* source, unsigned width, unsigned height,
                                TextureCmprModel model, std::uint8_t* out) {
    if (!width || !height || model == TextureCmprModel::reject_unverified) return false;
    const auto& tables = astc_tables();
    const bool gx_model = model == TextureCmprModel::gx_candidate_v1;
    const unsigned blocks_x = (width + 3u) / 4u;
    const unsigned blocks_y = (height + 3u) / 4u;
    const unsigned tiles_x = (width + 7u) / 8u;
    const unsigned tiles_y = (height + 7u) / 8u;
    const std::size_t row_stride = std::size_t{blocks_x} * 16u;
    const std::uint8_t* tile = source;

    for (unsigned ty = 0; ty < tiles_y; ++ty) {
        const unsigned by = ty * 2u;
        const bool has_bottom = by + 1u < blocks_y;
        std::uint8_t* row0 = out + std::size_t{by} * row_stride;
        std::uint8_t* row1 = row0 + row_stride;
        for (unsigned tx = 0; tx < tiles_x; ++tx, tile += 32) {
            const unsigned bx = tx * 2u;
            const bool has_right = bx + 1u < blocks_x;
            if (!transcode_cmpr_block(tables, tile, row0 + std::size_t{bx} * 16u, gx_model)) return false;
            if (has_right && !transcode_cmpr_block(tables, tile + 8, row0 + std::size_t{bx + 1u} * 16u, gx_model)) return false;
            if (has_bottom) {
                if (!transcode_cmpr_block(tables, tile + 16, row1 + std::size_t{bx} * 16u, gx_model)) return false;
                if (has_right && !transcode_cmpr_block(tables, tile + 24, row1 + std::size_t{bx + 1u} * 16u, gx_model)) return false;
            }
        }
    }
    return true;
}

bool transcode_cmpr_rows_to_astc_4x4(const TextureDescriptor& d, TextureCmprModel model, const std::uint8_t* source,
                                     unsigned y, unsigned height, std::uint8_t* out) {
    if (d.format != TextureFormat::cmpr || model == TextureCmprModel::reject_unverified ||
        (y % 8u) != 0 || y >= d.height || !height)
        return false;
    const unsigned actual_rows = std::min(height, unsigned{d.height} - y);
    const std::size_t offset = std::size_t{y / 8u} * ((unsigned{d.width} + 7u) / 8u) * 32u;
    return transcode_cmpr_to_astc_4x4(source + offset, d.width, actual_rows, model, out);
}

std::size_t max_packed_texture_bytes(const TextureDescriptor& d, TexturePackOptions options, std::size_t total_texels) {
    if (options.force_rgba8 || !options.compact_textures || !total_texels) return 0;
    switch (d.format) {
    case TextureFormat::i4:
    case TextureFormat::i8: return total_texels;
    case TextureFormat::ia4:
    case TextureFormat::ia8:
    case TextureFormat::rgb565:
    case TextureFormat::rgb5a3:
    case TextureFormat::ci4:
    case TextureFormat::ci8:
    case TextureFormat::ci14x2: return total_texels * 2;
    case TextureFormat::cmpr:
    case TextureFormat::rgba8: return 0;
    }
    return 0;
}

PackedTexture pack_texture_levels(const TextureDescriptor& d, const std::vector<TextureLevel>& levels,
                                  TexturePackOptions options, std::uint8_t* out) {
    if (options.force_rgba8 || !options.compact_textures || levels.empty() || levels.size() > 11) return {};
    switch (d.format) {
    case TextureFormat::i4:
    case TextureFormat::i8:
        return pack_fixed(GlesTextureFormat::r8, levels, out, pack_r8);
    case TextureFormat::ia4:
    case TextureFormat::ia8:
        return pack_fixed(GlesTextureFormat::rg8, levels, out, pack_rg8);
    case TextureFormat::rgb565:
        return pack_fixed(GlesTextureFormat::rgb565, levels, out, pack_rgb565_exact);
    case TextureFormat::rgb5a3: {
        PackedTexture result;
        if (try_pack_all(GlesTextureFormat::rgb5_a1, levels, out, pack_rgb5_a1_exact, result)) return result;
        return {};
    }
    case TextureFormat::ci4:
    case TextureFormat::ci8:
    case TextureFormat::ci14x2:
        switch (d.palette_format) {
        case TexturePaletteFormat::ia8: {
            PackedTexture result;
            if (try_pack_all(GlesTextureFormat::r8, levels, out, pack_r8_if_intensity, result)) return result;
            return pack_fixed(GlesTextureFormat::rg8, levels, out, pack_rg8);
        }
        case TexturePaletteFormat::rgb565:
            return pack_fixed(GlesTextureFormat::rgb565, levels, out, pack_rgb565_exact);
        case TexturePaletteFormat::rgb5a3: {
            PackedTexture result;
            if (try_pack_all(GlesTextureFormat::rgb5_a1, levels, out, pack_rgb5_a1_exact, result)) return result;
            return {};
        }
        }
        return {};
    case TextureFormat::cmpr:
    case TextureFormat::rgba8:
        return {};
    }
    return {};
}

bool pack_texture_rows(TextureFormat gx_format, GlesTextureFormat target_format, const std::uint8_t* rgba,
                       std::size_t texel_count, std::uint8_t* out) {
    if (indexed(gx_format)) return false;
    switch (target_format) {
    case GlesTextureFormat::rgba8:
        return true;
    case GlesTextureFormat::r8:
        if (gx_format == TextureFormat::i4 || gx_format == TextureFormat::i8) {
            pack_r8(rgba, out, texel_count);
            return true;
        }
        return pack_r8_if_intensity(rgba, out, texel_count);
    case GlesTextureFormat::rg8:
        if (gx_format == TextureFormat::ia4 || gx_format == TextureFormat::ia8) {
            pack_rg8(rgba, out, texel_count);
            return true;
        }
        return false;
    case GlesTextureFormat::rgb565:
        if (gx_format == TextureFormat::rgb565) {
            pack_rgb565_exact(rgba, out, texel_count);
            return true;
        }
        return false;
    case GlesTextureFormat::rgb5_a1:
        if (gx_format == TextureFormat::rgb5a3) return pack_rgb5_a1_exact(rgba, out, texel_count);
        return false;
    case GlesTextureFormat::astc_4x4:
        return false;
    }
    return false;
}

} // namespace starlet::gx
