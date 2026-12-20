#include "starlet/gx/texture_pack.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <tuple>
#include <vector>

using namespace starlet::gx;
namespace {
void check(bool value, const char* what) { if (!value) throw std::runtime_error(what); }

std::uint8_t e5(unsigned c) { return static_cast<std::uint8_t>((c << 3) | (c >> 2)); }
std::uint8_t e6(unsigned c) { return static_cast<std::uint8_t>((c << 2) | (c >> 4)); }
std::uint16_t u16_at(const std::uint8_t* p) { std::uint16_t v; std::memcpy(&v, p, 2); return v; }

struct Memory : MemoryReader {
    std::vector<std::uint8_t> image, tlut;
    std::uint32_t image_token = 0x10000, tlut_address = 0x2000;
    bool copy(std::uint32_t address, std::uint8_t* dest, std::size_t size) override {
        const auto* src = address == image_token ? &image : address == tlut_address ? &tlut : nullptr;
        if (!src || size > src->size()) return false;
        std::copy_n(src->data(), size, dest);
        return true;
    }
};
struct Sink : CommandSink {
    bool draw(const State&, const Draw&, MemoryReader&) override { return true; }
    bool bp_write(const State&, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
struct Fixture {
    Memory memory;
    Sink sink;
    Decoder decoder{memory, sink};
    void bp(unsigned reg, std::uint32_t value) {
        check(bool(decoder.write_u8(0x61)) && bool(decoder.write_u32((reg << 24) | value)), "BP write");
    }
    void setup(unsigned format, unsigned width, unsigned height, unsigned mode0 = 0, unsigned mode1 = 0) {
        bp(0x80, mode0); bp(0x84, mode1);
        bp(0x88, (format << 20) | ((height - 1) << 10) | (width - 1));
        bp(0x8c, 0); bp(0x90, 0); bp(0x94, memory.image_token >> 5);
    }
    void palette(unsigned format, unsigned chunks) {
        bp(0x98, format << 10);
        bp(0x64, memory.tlut_address >> 5);
        bp(0x65, chunks << 10);
    }
    std::shared_ptr<const TextureSnapshot> capture(TextureCmprModel model = TextureCmprModel::reject_unverified) {
        const auto result = capture_texture(decoder.state(), 0, memory, model);
        check(bool(result), result.message.c_str());
        return result.snapshot;
    }
};

// --- Independent Khronos-spec CPU ASTC 4x4 LDR decoder (GL_RGBA8 decode precision) ---
struct AstcBitStream {
    std::uint64_t lo = 0, hi = 0;
    unsigned get(unsigned pos, unsigned count) const {
        unsigned out = 0;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned bit_pos = pos + i;
            const std::uint64_t word = bit_pos < 64 ? lo : hi;
            const unsigned bit = static_cast<unsigned>((word >> (bit_pos & 63u)) & 1ull);
            out |= bit << i;
        }
        return out;
    }
    unsigned get_reversed_from_top(unsigned offset_from_top, unsigned count) const {
        unsigned out = 0;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned bit_pos = 127u - (offset_from_top + i);
            const std::uint64_t word = bit_pos < 64 ? lo : hi;
            const unsigned bit = static_cast<unsigned>((word >> (bit_pos & 63u)) & 1ull);
            out |= bit << i;
        }
        return out;
    }
};

struct IseRange {
    unsigned max_val;
    unsigned trits;
    unsigned quints;
    unsigned bits;
};
constexpr IseRange kIseRanges[] = {
    {1, 0, 0, 1},   {2, 1, 0, 0},   {3, 0, 0, 2},   {4, 0, 1, 0},   {5, 1, 0, 1},   {7, 0, 0, 3},
    {9, 0, 1, 1},   {11, 1, 0, 2},  {15, 0, 0, 4},  {19, 0, 1, 2},  {23, 1, 0, 3},  {31, 0, 0, 5},
    {39, 0, 1, 3},  {47, 1, 0, 4},  {63, 0, 0, 6},  {79, 0, 1, 4},  {95, 1, 0, 5},  {127, 0, 0, 7},
    {159, 0, 1, 5}, {191, 1, 0, 6}, {255, 0, 0, 8},
};

unsigned ise_bits(unsigned count, IseRange r) {
    if (r.trits) return (count * 8u + 4u) / 5u + count * r.bits;
    if (r.quints) return (count * 7u + 2u) / 3u + count * r.bits;
    return count * r.bits;
}

void astc_decode_5_trits(unsigned T, unsigned out[5]) {
    unsigned C = 0;
    if (((T >> 2) & 7u) == 7u) {
        C = (((T >> 5) & 7u) << 2) | (T & 3u);
        out[4] = 2; out[3] = 2;
    } else {
        C = T & 31u;
        if (((T >> 5) & 3u) == 3u) { out[4] = 2; out[3] = (T >> 7) & 1u; }
        else { out[4] = (T >> 7) & 1u; out[3] = (T >> 5) & 3u; }
    }
    if ((C & 3u) == 3u) {
        out[2] = 2; out[1] = (C >> 4) & 1u;
        const unsigned c3 = (C >> 3) & 1u, c2 = (C >> 2) & 1u;
        out[0] = (c3 << 1) | (c2 & (1u ^ c3));
    } else if (((C >> 2) & 3u) == 3u) {
        out[2] = 2; out[1] = 2; out[0] = C & 3u;
    } else {
        out[2] = (C >> 4) & 1u; out[1] = (C >> 2) & 3u;
        const unsigned c1 = (C >> 1) & 1u, c0 = C & 1u;
        out[0] = (c1 << 1) | (c0 & (1u ^ c1));
    }
}

struct IseSymbol { unsigned t; unsigned m; };

template <class ReadBits>
std::vector<IseSymbol> decode_ise_symbols(unsigned count, IseRange r, ReadBits read_bits) {
    std::vector<IseSymbol> out;
    out.reserve(count);
    unsigned pos = 0;
    if (!r.trits && !r.quints) {
        for (unsigned i = 0; i < count; ++i) {
            out.push_back({0, read_bits(pos, r.bits)});
            pos += r.bits;
        }
        return out;
    }
    check(r.trits == 1 && r.quints == 0, "CPU ASTC decoder expects binary or trit ISE");
    unsigned rem = count;
    while (rem > 0) {
        const unsigned n = std::min(5u, rem);
        unsigned m[5]{}, T = 0;
        m[0] = read_bits(pos, r.bits); pos += r.bits;
        T |= read_bits(pos, 2); pos += 2;
        if (n > 1) { m[1] = read_bits(pos, r.bits); pos += r.bits; T |= read_bits(pos, 2) << 2; pos += 2; }
        if (n > 2) { m[2] = read_bits(pos, r.bits); pos += r.bits; T |= read_bits(pos, 1) << 4; pos += 1; }
        if (n > 3) { m[3] = read_bits(pos, r.bits); pos += r.bits; T |= read_bits(pos, 2) << 5; pos += 2; }
        if (n > 4) { m[4] = read_bits(pos, r.bits); pos += r.bits; T |= read_bits(pos, 1) << 7; pos += 1; }
        unsigned trits[5];
        astc_decode_5_trits(T, trits);
        for (unsigned i = 0; i < n; ++i) out.push_back({trits[i], m[i]});
        rem -= n;
    }
    return out;
}

unsigned astc_unquantize_weight(IseSymbol sym, IseRange r) {
    unsigned u = 0;
    if (!r.trits && !r.quints) {
        switch (r.bits) {
        case 1: u = sym.m ? 63u : 0u; break;
        case 2: u = sym.m * 21u; break;
        case 3: u = (sym.m << 3) | sym.m; break;
        case 4: u = (sym.m << 2) | (sym.m >> 2); break;
        case 5: u = (sym.m << 1) | (sym.m >> 4); break;
        default: check(false, "unsupported binary weight bits");
        }
    } else if (r.trits) {
        if (r.bits == 0) {
            static constexpr unsigned kTrits[3] = {0, 32, 63};
            check(sym.t < 3, "invalid weight trit");
            u = kTrits[sym.t];
        } else {
            const unsigned a = sym.m & 1u, b = (sym.m >> 1) & 1u, c = (sym.m >> 2) & 1u;
            const unsigned A = a ? 0x7fu : 0u;
            unsigned B = 0, C = 0;
            if (r.bits == 1) { B = 0; C = 50; }
            else if (r.bits == 2) { B = (b << 6) | (b << 2) | b; C = 23; }
            else if (r.bits == 3) { B = (c << 6) | (b << 5) | (c << 1) | b; C = 11; }
            else check(false, "unsupported trit weight bits");
            const unsigned T = (sym.t * C + B) ^ A;
            u = (A & 0x20u) | (T >> 2);
        }
    } else {
        check(false, "quints not handled by test decoder");
    }
    return u > 32u ? u + 1u : u;
}

unsigned astc_unquantize_color(IseSymbol sym, IseRange r) {
    check(!r.trits && !r.quints, "expected pure-binary endpoint range");
    switch (r.bits) {
    case 5: return (sym.m << 3) | (sym.m >> 2);
    case 6: return (sym.m << 2) | (sym.m >> 4);
    case 7: return (sym.m << 1) | (sym.m >> 6);
    case 8: return sym.m;
    default: check(false, "unsupported binary color bits");
    }
    return 0;
}

std::array<std::array<std::uint8_t, 4>, 16> decode_astc_4x4_block(const std::uint8_t* block) {
    AstcBitStream bs;
    for (unsigned i = 0; i < 8; ++i) {
        bs.lo |= std::uint64_t{block[i]} << (i * 8u);
        bs.hi |= std::uint64_t{block[8 + i]} << (i * 8u);
    }
    const unsigned bm = bs.get(0, 11);
    check((bm & 0x1ffu) != 0x1fcu, "non-void-extent block expected");
    check((bm & 3u) != 0 && ((bm >> 2) & 3u) == 0, "4x4 grid row-1 block mode expected");
    const unsigned D = (bm >> 10) & 1u;
    const unsigned H = (bm >> 9) & 1u;
    const unsigned B = (bm >> 7) & 3u;
    const unsigned A = (bm >> 5) & 3u;
    const unsigned R = ((bm & 3u) << 1) | ((bm >> 4) & 1u);
    check(R >= 2 && B + 4 == 4 && A + 2 == 4, "block mode must specify a 4x4 weight grid");

    const IseRange w_range = kIseRanges[(R - 2u) + (H ? 6u : 0u)];
    const unsigned num_weights = 16u * (D ? 2u : 1u);
    const unsigned weight_bits = ise_bits(num_weights, w_range);
    check(num_weights <= 64u && weight_bits >= 24u && weight_bits <= 96u, "legal ASTC weight count and bit budget");

    const unsigned partitions = bs.get(11, 2) + 1u;
    check(partitions == 1u, "single-partition block expected");
    const unsigned cem = bs.get(13, 4);
    check(cem == 8u || cem == 12u, "CEM 8 (RGB direct) or CEM 12 (RGBA direct) expected");
    const unsigned num_ep = cem == 8u ? 6u : 8u;

    const auto w_syms = decode_ise_symbols(num_weights, w_range,
                                           [&](unsigned pos, unsigned n) { return bs.get_reversed_from_top(pos, n); });
    std::vector<unsigned> weights(num_weights);
    for (unsigned i = 0; i < num_weights; ++i) weights[i] = astc_unquantize_weight(w_syms[i], w_range);

    unsigned ccs = 0;
    unsigned ep_avail = 128u - 17u - weight_bits;
    if (D) {
        ccs = bs.get(126u - weight_bits, 2);
        ep_avail -= 2u;
    }
    IseRange ep_range{0, 0, 0, 0};
    for (const auto& r : kIseRanges) {
        if (r.max_val < 5u) continue;
        if (ise_bits(num_ep, r) <= ep_avail) ep_range = r;
    }
    check(ep_range.max_val >= 5u, "valid endpoint quantization range");
    const auto ep_syms = decode_ise_symbols(num_ep, ep_range,
                                            [&](unsigned pos, unsigned n) { return bs.get(17u + pos, n); });
    std::array<unsigned, 8> ep{};
    for (unsigned i = 0; i < num_ep; ++i) ep[i] = astc_unquantize_color(ep_syms[i], ep_range);

    std::array<unsigned, 4> e0{}, e1{};
    const unsigned s0 = ep[0] + ep[2] + ep[4];
    const unsigned s1 = ep[1] + ep[3] + ep[5];
    if (s1 >= s0) {
        e0 = {ep[0], ep[2], ep[4], cem == 12u ? ep[6] : 255u};
        e1 = {ep[1], ep[3], ep[5], cem == 12u ? ep[7] : 255u};
    } else {
        e0 = {(ep[1] + ep[5]) >> 1, (ep[3] + ep[5]) >> 1, ep[5], cem == 12u ? ep[7] : 255u};
        e1 = {(ep[0] + ep[4]) >> 1, (ep[2] + ep[4]) >> 1, ep[4], cem == 12u ? ep[6] : 255u};
    }

    std::array<std::array<std::uint8_t, 4>, 16> out{};
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned w0 = D ? weights[2u * i] : weights[i];
        const unsigned w1 = D ? weights[2u * i + 1u] : weights[i];
        for (unsigned c = 0; c < 4; ++c) {
            const unsigned w = (D && c == ccs) ? w1 : w0;
            out[i][c] = static_cast<std::uint8_t>((e0[c] * (64u - w) + e1[c] * w + 32u) >> 6);
        }
    }
    return out;
}

std::vector<std::uint8_t> decode_astc_4x4_image(const std::uint8_t* astc, unsigned width, unsigned height) {
    const unsigned blocks_x = (width + 3u) / 4u;
    const unsigned blocks_y = (height + 3u) / 4u;
    std::vector<std::uint8_t> rgba(std::size_t{width} * height * 4u, 0);
    for (unsigned by = 0; by < blocks_y; ++by) {
        for (unsigned bx = 0; bx < blocks_x; ++bx) {
            const auto pixels = decode_astc_4x4_block(astc + (std::size_t{by} * blocks_x + bx) * 16u);
            for (unsigned py = 0; py < 4 && by * 4 + py < height; ++py) {
                for (unsigned px = 0; px < 4 && bx * 4 + px < width; ++px) {
                    const auto& c = pixels[py * 4 + px];
                    std::memcpy(rgba.data() + (std::size_t{by * 4 + py} * width + bx * 4 + px) * 4u, c.data(), 4);
                }
            }
        }
    }
    return rgba;
}

// Verifies the GLES 5-bit (c/31) and 6-bit (c/63) expansion against GX bit replication.
void expansion_and_rounding_math() {
    std::vector<unsigned> diff5, diff6;
    double max5 = 0, max6 = 0;
    for (unsigned c = 0; c < 32; ++c) {
        const std::uint8_t rep = e5(c);
        check((rep >> 3) == c && ((rep & 7u) == (rep >> 5)), "e5 bit replication round-trips");
        const double gl = c * 255.0 / 31.0;
        const int rounded = static_cast<int>(std::floor(gl + 0.5));
        max5 = std::max(max5, std::fabs(gl - rep));
        if (rounded != rep) {
            check(std::abs(rounded - int(rep)) == 1, "5-bit rounding differs by at most 1/255");
            diff5.push_back(c);
        }
    }
    check((diff5 == std::vector<unsigned>{3, 7, 24, 28}), "exact set of 5-bit values where c/31 rounds off e5(c)");
    check(max5 < 22.0 / 31.0 && max5 > 20.0 / 31.0, "5-bit max channel difference is 21/31 (~0.68/255)");

    for (unsigned c = 0; c < 64; ++c) {
        const std::uint8_t rep = e6(c);
        check((rep >> 2) == c, "e6 bit replication round-trips");
        const double gl = c * 255.0 / 63.0;
        const int rounded = static_cast<int>(std::floor(gl + 0.5));
        max6 = std::max(max6, std::fabs(gl - rep));
        if (rounded != rep) {
            check(std::abs(rounded - int(rep)) == 1, "6-bit rounding differs by at most 1/255");
            diff6.push_back(c);
        }
    }
    check((diff6 == std::vector<unsigned>{11, 12, 13, 14, 15, 48, 49, 50, 51, 52}),
          "exact set of 6-bit values where c/63 rounds off e6(c)");
    check(max6 < 46.0 / 63.0 && max6 > 44.0 / 63.0, "6-bit max channel difference is 45/63 (~0.71/255)");
}

void direct_format_choice_and_packing() {
    for (unsigned width : {1u, 2u, 7u, 15u, 16u, 17u, 31u, 32u, 33u, 65u}) {
        const unsigned height = 3;
        const std::size_t texels = std::size_t{width} * height;

        // I4, I8 -> R8.
        for (unsigned fmt : {0u, 1u}) {
            Fixture f;
            f.setup(fmt, width, height);
            f.memory.image.resize(texture_source_bytes(TextureDescriptor{static_cast<TextureFormat>(fmt), std::uint16_t(width), std::uint16_t(height)}, 1));
            for (std::size_t i = 0; i < f.memory.image.size(); ++i) f.memory.image[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0xff);
            const auto snap = f.capture();
            const std::size_t max_bytes = max_packed_texture_bytes(snap->descriptor(), {}, texels);
            check(max_bytes == texels, "I4/I8 max bytes");
            std::vector<std::uint8_t> out(max_bytes, 0xee);
            const auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
            check(packed.format == GlesTextureFormat::r8 && packed.bytes == texels && packed.level_offsets[0] == 0, "I4/I8 packs to R8");
            const auto& rgba = snap->levels()[0].rgba;
            for (std::size_t i = 0; i < texels; ++i)
                check(out[i] == rgba[i * 4], "R8 byte matches intensity");
        }

        // IA4, IA8 -> RG8.
        for (unsigned fmt : {2u, 3u}) {
            Fixture f;
            f.setup(fmt, width, height);
            f.memory.image.resize(texture_source_bytes(TextureDescriptor{static_cast<TextureFormat>(fmt), std::uint16_t(width), std::uint16_t(height)}, 1));
            for (std::size_t i = 0; i < f.memory.image.size(); ++i) f.memory.image[i] = static_cast<std::uint8_t>((i * 53 + 7) & 0xff);
            const auto snap = f.capture();
            const std::size_t max_bytes = max_packed_texture_bytes(snap->descriptor(), {}, texels);
            check(max_bytes == texels * 2, "IA4/IA8 max bytes");
            std::vector<std::uint8_t> out(max_bytes, 0xee);
            const auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
            check(packed.format == GlesTextureFormat::rg8 && packed.bytes == texels * 2, "IA4/IA8 packs to RG8");
            const auto& rgba = snap->levels()[0].rgba;
            for (std::size_t i = 0; i < texels; ++i)
                check(out[i * 2] == rgba[i * 4] && out[i * 2 + 1] == rgba[i * 4 + 3], "RG8 bytes match intensity and alpha");
        }

        // RGB565 -> RGB565.
        {
            Fixture f;
            f.setup(4, width, height);
            f.memory.image.resize(texture_source_bytes(TextureDescriptor{TextureFormat::rgb565, std::uint16_t(width), std::uint16_t(height)}, 1));
            for (std::size_t i = 0; i < f.memory.image.size(); ++i) f.memory.image[i] = static_cast<std::uint8_t>((i * 71 + 3) & 0xff);
            const auto snap = f.capture();
            std::vector<std::uint8_t> out(max_packed_texture_bytes(snap->descriptor(), {}, texels));
            const auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
            check(packed.format == GlesTextureFormat::rgb565 && packed.bytes == texels * 2, "RGB565 packs to RGB565");
            const auto& rgba = snap->levels()[0].rgba;
            for (std::size_t i = 0; i < texels; ++i) {
                const std::uint16_t v = u16_at(out.data() + i * 2);
                check(e5(v >> 11) == rgba[i * 4] && e6((v >> 5) & 63) == rgba[i * 4 + 1] && e5(v & 31) == rgba[i * 4 + 2],
                      "RGB565 packed bits recover exact decoded RGB");
            }
        }

        // RGBA8 -> RGBA8.
        {
            Fixture f;
            f.setup(6, width, height);
            f.memory.image.resize(texture_source_bytes(TextureDescriptor{TextureFormat::rgba8, std::uint16_t(width), std::uint16_t(height)}, 1), 0x42);
            const auto snap = f.capture();
            check(max_packed_texture_bytes(snap->descriptor(), {}, texels) == 0, "RGBA8 needs no packed buffer");
            const auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, nullptr);
            check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0, "RGBA8 stays RGBA8");
        }
    }
}

void rgb5a3_exactness_and_mipmaps() {
    Fixture f;
    f.setup(5, 37, 1);
    f.memory.image.resize(texture_source_bytes(TextureDescriptor{TextureFormat::rgb5a3, 37, 1}, 1));
    for (std::size_t i = 0; i < f.memory.image.size(); i += 2) {
        const std::uint16_t word = static_cast<std::uint16_t>(0x8000u | ((i * 131u) & 0x7fffu));
        f.memory.image[i] = static_cast<std::uint8_t>(word >> 8);
        f.memory.image[i + 1] = static_cast<std::uint8_t>(word);
    }
    auto snap = f.capture();
    std::vector<std::uint8_t> out(max_packed_texture_bytes(snap->descriptor(), {}, 37));
    auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
    check(packed.format == GlesTextureFormat::rgb5_a1 && packed.bytes == 37 * 2, "opaque 5-5-5 RGB5A3 packs to RGB5_A1");
    for (std::size_t i = 0; i < 37; ++i) {
        const std::uint16_t v = u16_at(out.data() + i * 2);
        const auto* px = snap->levels()[0].rgba.data() + i * 4;
        check(e5(v >> 11) == px[0] && e5((v >> 6) & 31) == px[1] && e5((v >> 1) & 31) == px[2] && ((v & 1) == 1) && px[3] == 255,
              "RGB5_A1 opaque word matches decoded texel");
    }

    f.memory.image[0] = 0x00; f.memory.image[1] = 0x00;
    f.memory.image[9 * 32] = 0x0f; f.memory.image[9 * 32 + 1] = 0xff;
    snap = f.capture();
    packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
    check(packed.format == GlesTextureFormat::rgb5_a1 && u16_at(out.data()) == 0x0000 && u16_at(out.data() + 36 * 2) == 0xfffe,
          "exact 1-bit cutout RGB5A3 packs to RGB5_A1");

    f.memory.image[0] = 0x73; f.memory.image[1] = 0x33;
    snap = f.capture();
    check(snap->levels()[0].rgba[3] == 255 && snap->levels()[0].rgba[0] == 51, "0x7333 decodes with alpha 255 and 4-bit RGB");
    packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
    check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0, "opaque 4-4-4 RGB5A3 falls back to RGBA8");

    f.memory.image[0] = 0x01; f.memory.image[1] = 0x23;
    snap = f.capture();
    packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
    check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0, "transparent 4-4-4 RGB5A3 falls back to RGBA8");

    f.memory.image[0] = 0x80; f.memory.image[1] = 0x00;
    f.memory.image[9 * 32] = 0x30; f.memory.image[9 * 32 + 1] = 0x00;
    snap = f.capture();
    packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
    check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0, "translucent RGB5A3 falls back to RGBA8");

    Fixture mip;
    mip.setup(5, 8, 8, 1u << 5, 16u << 8);
    mip.memory.image.assign(160, 0x80);
    for (std::size_t i = 0; i < 160; i += 2) { mip.memory.image[i] = 0x92; mip.memory.image[i + 1] = 0x49; }
    auto msnap = mip.capture();
    std::vector<std::uint8_t> mout(max_packed_texture_bytes(msnap->descriptor(), {}, 80));
    auto mpacked = pack_texture_levels(msnap->descriptor(), msnap->levels(), {}, mout.data());
    check(mpacked.format == GlesTextureFormat::rgb5_a1 && mpacked.bytes == 160 && mpacked.level_offsets[1] == 128,
          "opaque RGB5A3 mip chain packs all levels to RGB5_A1");
    mip.memory.image[128] = 0x40;
    msnap = mip.capture();
    mpacked = pack_texture_levels(msnap->descriptor(), msnap->levels(), {}, mout.data());
    check(mpacked.format == GlesTextureFormat::rgba8 && mpacked.bytes == 0,
          "translucent mip level forces whole RGB5A3 texture to RGBA8");
}

void palette_formats() {
    {
        Fixture f;
        f.setup(9, 20, 2);
        f.memory.image.assign(texture_source_bytes(TextureDescriptor{TextureFormat::ci8, 20, 2}, 1), 0);
        f.memory.image[1] = 1;
        f.memory.tlut.assign(32, 0);
        f.memory.tlut[0] = 0x55; f.memory.tlut[1] = 0x55;
        f.memory.tlut[2] = 0xaa; f.memory.tlut[3] = 0xaa;
        f.palette(0, 1);
        auto snap = f.capture();
        std::vector<std::uint8_t> out(max_packed_texture_bytes(snap->descriptor(), {}, 40));
        auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
        check(packed.format == GlesTextureFormat::r8 && packed.bytes == 40 && out[0] == 0x55 && out[1] == 0xaa,
              "CI8 with intensity-only IA8 palette packs to R8");
        f.memory.tlut[2] = 0x12; f.memory.tlut[3] = 0x34;
        f.palette(0, 1);
        snap = f.capture();
        packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
        check(packed.format == GlesTextureFormat::rg8 && packed.bytes == 80 && out[2] == 0x34 && out[3] == 0x12,
              "CI8 with general IA8 palette packs to RG8");
    }

    {
        Fixture f;
        f.setup(8, 17, 2);
        f.memory.image.assign(texture_source_bytes(TextureDescriptor{TextureFormat::ci4, 17, 2}, 1), 0x01);
        f.memory.tlut.assign(32, 0);
        f.memory.tlut[0] = 0xf8; f.memory.tlut[1] = 0x00;
        f.memory.tlut[2] = 0x07; f.memory.tlut[3] = 0xe0;
        f.palette(1, 1);
        auto snap = f.capture();
        std::vector<std::uint8_t> out(max_packed_texture_bytes(snap->descriptor(), {}, 34));
        auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
        check(packed.format == GlesTextureFormat::rgb565 && packed.bytes == 68 &&
              u16_at(out.data()) == 0xf800 && u16_at(out.data() + 2) == 0x07e0,
              "CI4 with RGB565 palette packs to RGB565");
    }

    {
        Fixture f;
        f.setup(9, 17, 1);
        f.memory.image.assign(texture_source_bytes(TextureDescriptor{TextureFormat::ci8, 17, 1}, 1), 0);
        f.memory.tlut.assign(32, 0);
        f.memory.tlut[0] = 0xfc; f.memory.tlut[1] = 0x1f;
        f.memory.tlut[2] = 0x31; f.memory.tlut[3] = 0x2f;
        f.memory.tlut[4] = 0x73; f.memory.tlut[5] = 0x33;
        f.palette(2, 1);
        auto snap = f.capture();
        std::vector<std::uint8_t> out(max_packed_texture_bytes(snap->descriptor(), {}, 17));
        auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
        check(packed.format == GlesTextureFormat::rgb5_a1 && packed.bytes == 34,
              "CI8 RGB5A3 palette checks decoded texels, ignoring unreferenced translucent entries");
        f.memory.image[1] = 1;
        snap = f.capture();
        packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
        check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0,
              "CI8 RGB5A3 palette with referenced translucent entry falls back to RGBA8");
        f.memory.image[1] = 2;
        snap = f.capture();
        packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, out.data());
        check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0,
              "CI8 RGB5A3 palette with referenced opaque 4-4-4 entry falls back to RGBA8");
    }
}

void cmpr_astc_4x4_transcode_and_error_bounds() {
    {
        std::uint8_t tile[32]{0x00, 0x1f, 0xf8, 0x00, 0x1b, 0x1b, 0x1b, 0x1b};
        std::uint8_t astc[64]{};
        const auto model = TextureCmprModel::s3tc_candidate_v1;
        check(!transcode_cmpr_block_to_astc_4x4(tile, astc, model) && !transcode_cmpr_to_astc_4x4(tile, 8, 8, model, astc),
              "nonblack endpoints with S3TC selector 3 require RGBA8");
        check(transcode_cmpr_to_astc_4x4(tile, 8, 8, TextureCmprModel::gx_candidate_v1, astc),
              "GX transparent midpoint stays representable");
    }
    // Uncompressed pack_texture_levels leaves CMPR as RGBA8 (CMPR uses direct ASTC transcoding).
    {
        Fixture f;
        f.setup(14, 8, 8);
        f.memory.image.assign(32, 0x55);
        const auto snap = f.capture(TextureCmprModel::gx_candidate_v1);
        check(max_packed_texture_bytes(snap->descriptor(), {}, 64) == 0, "uncompressed packer skips CMPR");
        const auto packed = pack_texture_levels(snap->descriptor(), snap->levels(), {}, nullptr);
        check(packed.format == GlesTextureFormat::rgba8 && packed.bytes == 0, "pack_texture_levels returns rgba8 for CMPR");
    }

    // Check pixel ordering for every single pixel position (0..15) across all 5 ASTC block modes!
    const auto verify_block = [](std::uint16_t a, std::uint16_t b, std::array<std::uint8_t, 4> rows,
                                 TextureCmprModel model, unsigned max_rgb_allowed, bool check_transp_rgb = true) {
        Fixture f;
        f.setup(14, 4, 4);
        f.memory.image.assign(32, 0);
        f.memory.image[0] = static_cast<std::uint8_t>(a >> 8);
        f.memory.image[1] = static_cast<std::uint8_t>(a);
        f.memory.image[2] = static_cast<std::uint8_t>(b >> 8);
        f.memory.image[3] = static_cast<std::uint8_t>(b);
        for (unsigned r = 0; r < 4; ++r) f.memory.image[4 + r] = rows[r];
        const auto snap = f.capture(model);
        std::array<std::uint8_t, 16> astc{};
        check(transcode_cmpr_block_to_astc_4x4(f.memory.image.data(), astc.data(), model), "representable CMPR block");
        const auto decoded = decode_astc_4x4_block(astc.data());
        const auto& ref = snap->levels()[0].rgba;
        for (unsigned i = 0; i < 16; ++i) {
            check(decoded[i][3] == ref[i * 4 + 3], "ASTC 4x4 alpha must match CMPR exactly");
            if (ref[i * 4 + 3] == 0 && !check_transp_rgb) continue;
            for (unsigned c = 0; c < 3; ++c) {
                const unsigned err = static_cast<unsigned>(std::abs(int(decoded[i][c]) - int(ref[i * 4 + c])));
                check(err <= max_rgb_allowed, "ASTC 4x4 RGB error exceeds bound");
            }
        }
    };

    // Single-pixel probe for each of 16 positions in a 4x4 block across all 5 modes:
    for (unsigned pos = 0; pos < 16; ++pos) {
        std::array<std::uint8_t, 4> rows{};
        const unsigned y = pos / 4, x = pos % 4;
        rows[y] = static_cast<std::uint8_t>(3u << (6 - 2 * x));
        verify_block(0x4208, 0x2104, rows, TextureCmprModel::gx_candidate_v1, 2); // GX low-contrast maxW=5 (s1 < s0 swap)
        verify_block(0xf800, 0x07ff, rows, TextureCmprModel::gx_candidate_v1, 2); // GX high-contrast maxW=23 (s1 > s0)
        verify_block(0xffff, 0x0000, rows, TextureCmprModel::gx_candidate_v1, 2); // GX black/white maxW=23 (s1 < s0 swap)
        verify_block(0xf800, 0x001f, rows, TextureCmprModel::s3tc_candidate_v1, 2); // S3TC opaque maxW=3
        verify_block(0x0000, 0xffff, rows, TextureCmprModel::gx_candidate_v1, 1); // GX transparent dual-plane maxW=2
        verify_block(0x07e0, 0xf800, rows, TextureCmprModel::gx_candidate_v1, 1); // GX transparent (s1 == s0)
        verify_block(0x07ff, 0xf800, rows, TextureCmprModel::gx_candidate_v1, 1); // GX transparent (s1 < s0 swap!)
        verify_block(0x0000, 0x8410, rows, TextureCmprModel::s3tc_candidate_v1, 1); // S3TC transparent with c0==0 exact (0,0,0,0)
        rows[y] = static_cast<std::uint8_t>(2u << (6 - 2 * x));
        verify_block(0x07ff, 0xf800, rows, TextureCmprModel::gx_candidate_v1, 1); // Opaque c0 <= c1 maxW=2 (s1 < s0 swap)
        verify_block(0x1234, 0x1234, rows, TextureCmprModel::gx_candidate_v1, 0); // Equal endpoints c0 == c1
        rows[y] = static_cast<std::uint8_t>(1u << (6 - 2 * x));
        verify_block(0xffff, 0x0000, rows, TextureCmprModel::gx_candidate_v1, 0); // High contrast with only sel 0/1 -> exact 0 error!
    }

    // Systematic sampling across 24,000 RGB565 endpoint pairs covering all 4 selectors in each category.
    std::uint64_t rng = 0x9e3779b97f4a7c15ull;
    auto next_u32 = [&]() -> std::uint32_t {
        rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
        return static_cast<std::uint32_t>((rng * 0x2545f4914f6cdd1dull) >> 32);
    };
    unsigned max_gx_opaque = 0, max_gx_c0le_op = 0, max_gx_c0le_tr = 0, max_s3tc_opaque = 0, max_alpha = 0;
    std::uint64_t sum_gx_opaque = 0, cnt_gx_opaque = 0;
    std::uint64_t sum_gx_tr = 0, cnt_gx_tr = 0;

    auto decode_cmpr_ref = [](std::uint16_t a, std::uint16_t b, const std::uint8_t rows[4], bool gx_model) {
        const std::array<unsigned, 3> c0{e5(a >> 11), e6((a >> 5) & 63u), e5(a & 31u)};
        const std::array<unsigned, 3> c1{e5(b >> 11), e6((b >> 5) & 63u), e5(b & 31u)};
        std::array<std::array<std::uint8_t, 4>, 4> pal{};
        pal[0] = {std::uint8_t(c0[0]), std::uint8_t(c0[1]), std::uint8_t(c0[2]), 255};
        pal[1] = {std::uint8_t(c1[0]), std::uint8_t(c1[1]), std::uint8_t(c1[2]), 255};
        for (unsigned c = 0; c < 3; ++c) {
            if (a <= b) {
                pal[2][c] = static_cast<std::uint8_t>((c0[c] + c1[c]) / 2u);
                pal[3][c] = gx_model ? pal[2][c] : 0u;
            } else if (gx_model) {
                pal[2][c] = static_cast<std::uint8_t>((5u * c0[c] + 3u * c1[c]) / 8u);
                pal[3][c] = static_cast<std::uint8_t>((3u * c0[c] + 5u * c1[c]) / 8u);
            } else {
                pal[2][c] = static_cast<std::uint8_t>((2u * c0[c] + c1[c]) / 3u);
                pal[3][c] = static_cast<std::uint8_t>((c0[c] + 2u * c1[c]) / 3u);
            }
        }
        pal[2][3] = 255;
        pal[3][3] = a <= b ? 0 : 255;
        std::array<std::array<std::uint8_t, 4>, 16> out{};
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < 4; ++x)
                out[y * 4 + x] = pal[(rows[y] >> (6 - 2 * x)) & 3u];
        return out;
    };

    for (unsigned i = 0; i < 24000; ++i) {
        std::uint16_t a = static_cast<std::uint16_t>(next_u32());
        std::uint16_t b = static_cast<std::uint16_t>(next_u32());
        std::uint8_t blk[8];
        if (i < 10000) {
            if (a <= b) { if (a == b) a ^= 1u; if (a < b) std::swap(a, b); }
            blk[4] = 0x1b; blk[5] = 0xe4; blk[6] = static_cast<std::uint8_t>(next_u32()); blk[7] = static_cast<std::uint8_t>(next_u32());
            blk[0] = static_cast<std::uint8_t>(a >> 8); blk[1] = static_cast<std::uint8_t>(a);
            blk[2] = static_cast<std::uint8_t>(b >> 8); blk[3] = static_cast<std::uint8_t>(b);
            std::uint8_t astc[16];
            transcode_cmpr_block_to_astc_4x4(blk, astc, TextureCmprModel::gx_candidate_v1);
            const auto got = decode_astc_4x4_block(astc);
            const auto ref = decode_cmpr_ref(a, b, blk + 4, true);
            for (unsigned p = 0; p < 16; ++p) {
                max_alpha = std::max(max_alpha, static_cast<unsigned>(std::abs(int(got[p][3]) - int(ref[p][3]))));
                for (unsigned c = 0; c < 3; ++c) {
                    const unsigned e = static_cast<unsigned>(std::abs(int(got[p][c]) - int(ref[p][c])));
                    max_gx_opaque = std::max(max_gx_opaque, e);
                    sum_gx_opaque += e; ++cnt_gx_opaque;
                }
            }
        } else if (i < 14000) {
            if (a > b) std::swap(a, b);
            blk[0] = static_cast<std::uint8_t>(a >> 8); blk[1] = static_cast<std::uint8_t>(a);
            blk[2] = static_cast<std::uint8_t>(b >> 8); blk[3] = static_cast<std::uint8_t>(b);
            for (unsigned r = 0; r < 4; ++r) {
                std::uint8_t row = 0;
                for (unsigned x = 0; x < 4; ++x) row |= static_cast<std::uint8_t>((next_u32() % 3u) << (6 - 2 * x));
                blk[4 + r] = row;
            }
            std::uint8_t astc[16];
            transcode_cmpr_block_to_astc_4x4(blk, astc, TextureCmprModel::gx_candidate_v1);
            const auto got = decode_astc_4x4_block(astc);
            const auto ref = decode_cmpr_ref(a, b, blk + 4, true);
            for (unsigned p = 0; p < 16; ++p) {
                max_alpha = std::max(max_alpha, static_cast<unsigned>(std::abs(int(got[p][3]) - int(ref[p][3]))));
                for (unsigned c = 0; c < 3; ++c)
                    max_gx_c0le_op = std::max(max_gx_c0le_op, static_cast<unsigned>(std::abs(int(got[p][c]) - int(ref[p][c]))));
            }
        } else if (i < 20000) {
            if (a > b) std::swap(a, b);
            blk[0] = static_cast<std::uint8_t>(a >> 8); blk[1] = static_cast<std::uint8_t>(a);
            blk[2] = static_cast<std::uint8_t>(b >> 8); blk[3] = static_cast<std::uint8_t>(b);
            blk[4] = 0x1b; blk[5] = static_cast<std::uint8_t>(next_u32()); blk[6] = static_cast<std::uint8_t>(next_u32()); blk[7] = static_cast<std::uint8_t>(next_u32());
            std::uint8_t astc[16];
            transcode_cmpr_block_to_astc_4x4(blk, astc, TextureCmprModel::gx_candidate_v1);
            const auto got = decode_astc_4x4_block(astc);
            const auto ref = decode_cmpr_ref(a, b, blk + 4, true);
            for (unsigned p = 0; p < 16; ++p) {
                max_alpha = std::max(max_alpha, static_cast<unsigned>(std::abs(int(got[p][3]) - int(ref[p][3]))));
                for (unsigned c = 0; c < 3; ++c) {
                    const unsigned e = static_cast<unsigned>(std::abs(int(got[p][c]) - int(ref[p][c])));
                    max_gx_c0le_tr = std::max(max_gx_c0le_tr, e);
                    sum_gx_tr += e; ++cnt_gx_tr;
                }
            }
        } else {
            if (a <= b) { if (a == b) a ^= 1u; if (a < b) std::swap(a, b); }
            blk[0] = static_cast<std::uint8_t>(a >> 8); blk[1] = static_cast<std::uint8_t>(a);
            blk[2] = static_cast<std::uint8_t>(b >> 8); blk[3] = static_cast<std::uint8_t>(b);
            blk[4] = 0x1b; blk[5] = 0xe4; blk[6] = static_cast<std::uint8_t>(next_u32()); blk[7] = static_cast<std::uint8_t>(next_u32());
            std::uint8_t astc[16];
            transcode_cmpr_block_to_astc_4x4(blk, astc, TextureCmprModel::s3tc_candidate_v1);
            const auto got = decode_astc_4x4_block(astc);
            const auto ref = decode_cmpr_ref(a, b, blk + 4, false);
            for (unsigned p = 0; p < 16; ++p) {
                max_alpha = std::max(max_alpha, static_cast<unsigned>(std::abs(int(got[p][3]) - int(ref[p][3]))));
                for (unsigned c = 0; c < 3; ++c)
                    max_s3tc_opaque = std::max(max_s3tc_opaque, static_cast<unsigned>(std::abs(int(got[p][c]) - int(ref[p][c]))));
            }
        }
    }
    check(max_alpha == 0, "alpha must be exact across all sampled blocks");
    check(max_gx_opaque <= 2, "GX opaque CMPR -> ASTC 4x4 max RGB error <= 2/255");
    check(max_gx_c0le_op <= 1, "GX c0<=c1 opaque CMPR -> ASTC 4x4 max RGB error <= 1/255");
    check(max_gx_c0le_tr <= 1, "GX c0<=c1 transparent CMPR -> ASTC 4x4 max RGB error <= 1/255");
    check(max_s3tc_opaque <= 2, "S3TC opaque CMPR -> ASTC 4x4 max RGB error <= 2/255");
    std::cout << "CMPR->ASTC 4x4 sampled 24k endpoint pairs: GX opaque max=" << max_gx_opaque
              << " mean=" << std::fixed << std::setprecision(3) << (double(sum_gx_opaque) / double(cnt_gx_opaque))
              << ", GX c0<=c1 opaque max=" << max_gx_c0le_op
              << ", GX transparent max=" << max_gx_c0le_tr
              << " mean=" << (double(sum_gx_tr) / double(cnt_gx_tr))
              << ", S3TC opaque max=" << max_s3tc_opaque
              << ", alpha max=" << max_alpha << '\n';

    // Full GX tile order + non-multiple-of-4 + small mip dimensions.
    const std::pair<unsigned, unsigned> sizes[] = {
        {1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}, {6, 2}, {2, 6}, {7, 9},
        {8, 4}, {4, 8}, {8, 8}, {12, 8}, {8, 12}, {12, 12}, {13, 11}, {16, 16}
    };
    for (const auto [w, h] : sizes) {
        Fixture f;
        f.setup(14, w, h);
        const std::size_t src_bytes = texture_source_bytes(TextureDescriptor{TextureFormat::cmpr, std::uint16_t(w), std::uint16_t(h)}, 1);
        f.memory.image.resize(src_bytes);
        for (std::size_t i = 0; i < src_bytes; ++i)
            f.memory.image[i] = static_cast<std::uint8_t>((i * 73u + w * 19u + h * 31u + 5u) & 0xffu);
        const auto snap = f.capture(TextureCmprModel::gx_candidate_v1);
        std::vector<std::uint8_t> astc(astc_4x4_level_bytes(w, h), 0xcc);
        transcode_cmpr_to_astc_4x4(f.memory.image.data(), w, h, TextureCmprModel::gx_candidate_v1, astc.data());
        const auto decoded = decode_astc_4x4_image(astc.data(), w, h);
        const auto& ref = snap->levels()[0].rgba;
        check(decoded.size() == ref.size(), "decoded ASTC size matches reference");
        for (std::size_t i = 0; i < std::size_t{w} * h; ++i) {
            check(decoded[i * 4 + 3] == ref[i * 4 + 3], "full-image ASTC alpha matches CMPR");
            for (unsigned c = 0; c < 3; ++c)
                check(std::abs(int(decoded[i * 4 + c]) - int(ref[i * 4 + c])) <= 2, "full-image ASTC RGB within 2/255");
        }
    }

    // Complete mipmap chain 16x16 -> 8x8 -> 4x4 -> 2x2 -> 1x1.
    {
        Fixture f;
        f.setup(14, 16, 16, 1u << 5, 64u << 8); // 5 levels down to 1x1
        const TextureDescriptor d{TextureFormat::cmpr, 16, 16};
        const std::size_t src_bytes = texture_source_bytes(d, 5);
        check(astc_4x4_texture_bytes(d, 5) == (16 + 4 + 1 + 1 + 1) * 16u, "ASTC 4x4 mip chain byte count");
        f.memory.image.resize(src_bytes);
        for (std::size_t i = 0; i < src_bytes; ++i) f.memory.image[i] = static_cast<std::uint8_t>((i * 97u + 13u) & 0xffu);
        const auto snap = f.capture(TextureCmprModel::gx_candidate_v1);
        check(snap->levels().size() == 5, "5 mip levels captured");
        for (const auto& level : snap->levels()) {
            std::vector<std::uint8_t> astc(astc_4x4_level_bytes(level.width, level.height));
            transcode_cmpr_to_astc_4x4(f.memory.image.data() + level.source_offset, level.width, level.height,
                                       TextureCmprModel::gx_candidate_v1, astc.data());
            const auto decoded = decode_astc_4x4_image(astc.data(), level.width, level.height);
            for (std::size_t i = 0; i < std::size_t{level.width} * level.height; ++i) {
                check(decoded[i * 4 + 3] == level.rgba[i * 4 + 3], "mip ASTC alpha exact");
                for (unsigned c = 0; c < 3; ++c)
                    check(std::abs(int(decoded[i * 4 + c]) - int(level.rgba[i * 4 + c])) <= 2, "mip ASTC RGB within 2/255");
            }
        }
    }

    // Row-slice transcoding (including bottom non-multiple-of-8 slice and misaligned y rejection).
    {
        Fixture f;
        f.setup(14, 13, 19);
        const TextureDescriptor d{TextureFormat::cmpr, 13, 19};
        f.memory.image.resize(texture_source_bytes(d, 1));
        for (std::size_t i = 0; i < f.memory.image.size(); ++i) f.memory.image[i] = static_cast<std::uint8_t>((i * 41u + 9u) & 0xffu);
        const auto snap = f.capture(TextureCmprModel::gx_candidate_v1);
        std::vector<std::uint8_t> dummy(16);
        check(!transcode_cmpr_rows_to_astc_4x4(d, TextureCmprModel::gx_candidate_v1, f.memory.image.data(), 4, 8, dummy.data()),
              "y not multiple of 8 is rejected");
        check(!transcode_cmpr_rows_to_astc_4x4(d, TextureCmprModel::gx_candidate_v1, f.memory.image.data(), 24, 8, dummy.data()),
              "y >= height is rejected");

        // Middle tile row y=8, height=8 (actual_rows=8) and bottom partial tile row y=16, height=8 (actual_rows=3).
        for (const auto [y, h_req, h_act] : std::array<std::tuple<unsigned, unsigned, unsigned>, 2>{{{8, 8, 8}, {16, 8, 3}}}) {
            std::vector<std::uint8_t> astc(astc_4x4_level_bytes(13, h_act));
            check(transcode_cmpr_rows_to_astc_4x4(d, TextureCmprModel::gx_candidate_v1, f.memory.image.data(), y, h_req, astc.data()),
                  "CMPR row slice transcode succeeds");
            const auto decoded = decode_astc_4x4_image(astc.data(), 13, h_act);
            const auto& ref = snap->levels()[0].rgba;
            for (unsigned row = 0; row < h_act; ++row) {
                for (unsigned x = 0; x < 13; ++x) {
                    const std::size_t di = (std::size_t{row} * 13 + x) * 4;
                    const std::size_t ri = (std::size_t{y + row} * 13 + x) * 4;
                    check(decoded[di + 3] == ref[ri + 3], "row-slice ASTC alpha matches");
                    for (unsigned c = 0; c < 3; ++c)
                        check(std::abs(int(decoded[di + c]) - int(ref[ri + c])) <= 2, "row-slice ASTC RGB within 2/255");
                }
            }
        }
    }
}

void row_packing_and_widening() {
    std::vector<std::uint8_t> rgba(25 * 4), out(25 * 2);
    for (std::size_t i = 0; i < 25; ++i) {
        rgba[i * 4 + 0] = e5(i & 31);
        rgba[i * 4 + 1] = e5((i * 3) & 31);
        rgba[i * 4 + 2] = e5((i * 7) & 31);
        rgba[i * 4 + 3] = 255;
    }
    check(pack_texture_rows(TextureFormat::rgb5a3, GlesTextureFormat::rgb5_a1, rgba.data(), 25, out.data()),
          "opaque 5-5-5 rows fit rgb5_a1");
    rgba[20 * 4 + 3] = 109;
    check(!pack_texture_rows(TextureFormat::rgb5a3, GlesTextureFormat::rgb5_a1, rgba.data(), 25, out.data()),
          "translucent row signals widening out of rgb5_a1");
    rgba[20 * 4 + 3] = 255;
    rgba[20 * 4 + 0] = 51;
    check(!pack_texture_rows(TextureFormat::rgb5a3, GlesTextureFormat::rgb5_a1, rgba.data(), 25, out.data()),
          "non-5-bit opaque row signals widening out of rgb5_a1");
    check(!pack_texture_rows(TextureFormat::cmpr, GlesTextureFormat::astc_4x4, rgba.data(), 25, out.data()),
          "ASTC 4x4 CMPR rows use transcode_cmpr_rows_to_astc_4x4, not RGBA8 row packing");
    check(pack_texture_rows(TextureFormat::rgba8, GlesTextureFormat::rgba8, rgba.data(), 25, nullptr),
          "rgba8 row packing is a no-op");
    check(!pack_texture_rows(TextureFormat::ci8, GlesTextureFormat::rg8, rgba.data(), 25, out.data()),
          "indexed formats do not row-pack");
}
} // namespace

int main() {
    try {
        expansion_and_rounding_math();
        direct_format_choice_and_packing();
        rgb5a3_exactness_and_mipmaps();
        palette_formats();
        cmpr_astc_4x4_transcode_and_error_bounds();
        row_packing_and_widening();
    } catch (const std::exception& e) {
        std::cerr << "GX texture pack test failed: " << e.what() << '\n';
        return 1;
    }
    std::cout << "GX compact texture format choice, packing, and CMPR->ASTC 4x4 tests passed\n";
    return 0;
}
