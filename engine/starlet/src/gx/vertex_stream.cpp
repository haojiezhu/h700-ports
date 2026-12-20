#include "starlet/gx/vertex_stream.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <limits>
#include <type_traits>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace starlet::gx {
StreamEyeTransform::StreamEyeTransform(const float matrix[12]) {
    std::copy_n(matrix, 12, matrix_.data());
#if defined(__aarch64__)
    for (auto value : matrix_) nonfinite_ |= !std::isfinite(value);
    for (unsigned column = 0; column < 4; ++column) {
        const float values[4] = {matrix[column], matrix[4 + column], matrix[8 + column], 0};
        columns_[column] = vld1q_f32(values);
    }
#endif
}
void StreamEyeTransform::scalar(const float* m, const float* position, float* out) {
    for (unsigned k = 0; k < 3; ++k)
        out[k] = m[k * 4] * position[0] + m[k * 4 + 1] * position[1] + m[k * 4 + 2] * position[2] + m[k * 4 + 3];
}

namespace {
constexpr std::size_t numeric_size[] = {1, 1, 2, 2, 4};
constexpr std::size_t color_size[] = {2, 3, 4, 2, 3, 4};

inline std::uint16_t be16(const std::uint8_t* p) {
    std::uint16_t v;
    std::memcpy(&v, p, 2);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return __builtin_bswap16(v);
#else
    return v;
#endif
}
inline std::uint32_t be32(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return __builtin_bswap32(v);
#else
    return v;
#endif
}
bool indexed(const Attribute& a) { return a.mode == AttributeMode::index8 || a.mode == AttributeMode::index16; }
std::uint8_t expand(unsigned value, unsigned width) {
    return static_cast<std::uint8_t>((value << (8 - width)) | (value >> (2 * width - 8)));
}

// One consumed attribute: FIFO bytes for direct data or indices, its array view
// when indexed, and an output slot. Members are assigned before use.
struct Input {
    enum Kind : std::uint8_t { numbers, color } kind;
    std::uint8_t format;
    std::uint8_t index_bytes; // 0 for direct data.
    std::uint8_t vectors;
    std::uint8_t components; // Per vector.
    std::uint8_t width;      // Output floats.
    std::uint8_t unit;       // Native word width this format can read in place.
    std::uint8_t native_unit;
    bool host_order;
    std::uint8_t array;
    std::uint16_t output;
    std::uint32_t fifo_offset; // Within a FIFO vertex record.
    std::uint32_t element_bytes;
    float scale;
    std::uint32_t base, stride;
    const std::uint8_t* data;
    std::size_t size;
};

struct Arrays {
    MemoryReader& memory;
    StreamArraySpans* spans;
    std::array<std::uint8_t, 36> scratch;
    // Returns element bytes and whether they are native-endian words.
    [[gnu::noinline]] const std::uint8_t* read(const Input& in, std::uint16_t element, std::size_t offset, std::size_t size, bool& native) {
        const std::uint64_t relative = std::uint64_t{element} * in.stride + offset;
        // Native units are 2 or 4, so the mask tests divisibility.
        const unsigned native_unit = in.host_order ? in.unit : in.native_unit;
        if (in.data && relative <= in.size && size <= in.size - relative &&
            (!native_unit || (native_unit == in.unit && !((relative | size) & (in.unit - 1u))))) {
            native = native_unit != 0;
            if (spans) {
                auto& span = spans->arrays[in.array];
                if (span.first == span.end) { span.first = relative; span.end = relative + size; }
                else { span.first = std::min<std::size_t>(span.first, relative); span.end = std::max<std::size_t>(span.end, relative + size); }
                span.native_unit = static_cast<std::uint8_t>(native_unit);
                span.host_order = in.host_order;
            }
            return in.data + relative;
        }
        if (spans) spans->viewed = false;
        if (std::uint64_t{in.base} + relative + size > (std::uint64_t{1} << 32) ||
            !memory.copy(static_cast<std::uint32_t>(in.base + relative), scratch.data(), size))
            return nullptr;
        native = false;
        return scratch.data();
    }
};

// One input's array, read in place with only a bounds check per element when every
// element is aligned for its native unit; the consumed range reaches the spans once.
struct InPlace {
    const std::uint8_t* data = nullptr; // Null: every read takes Arrays::read.
    std::size_t size = 0, first = std::numeric_limits<std::size_t>::max(), end = 0;
    bool native = false;
    bool bounded = false;
    explicit InPlace(const Input& in, bool known_span = false) {
        const unsigned native_unit = in.host_order ? in.unit : in.native_unit;
        if (!in.data || (native_unit && (native_unit != in.unit || ((in.stride | in.element_bytes) & (in.unit - 1u))))) return;
        data = in.data;
        size = in.size;
        native = native_unit != 0;
        bounded = known_span;
    }
    // Null when the element needs Arrays::read.
    const std::uint8_t* find(const Input& in, std::uint16_t element, std::size_t offset, std::size_t bytes) {
        const std::size_t relative = std::size_t{element} * in.stride + offset;
        if (bounded) return data + relative;
        if (!data || relative > size || bytes > size - relative) return nullptr;
        first = std::min(first, relative);
        end = std::max(end, relative + bytes);
        return data + relative;
    }
    void finish(const Input& in, StreamArraySpans* spans) const {
        if (!spans || first >= end) return;
        auto& span = spans->arrays[in.array];
        if (span.first == span.end) { span.first = first; span.end = end; }
        else { span.first = std::min(span.first, first); span.end = std::max(span.end, end); }
        span.native_unit = static_cast<std::uint8_t>(in.host_order ? in.unit : in.native_unit);
        span.host_order = in.host_order;
    }
};

template <unsigned Format>
void convert(const std::uint8_t* p, unsigned count, float scale, bool native, float* out) {
#if defined(__aarch64__)
    if constexpr (Format == 2 || Format == 3) {
        if (count == 2 || count == 3) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, p, count * 2);
            auto bytes = vcreate_u8(bits);
            if (!native) bytes = vrev16_u8(bytes);
            float32x4_t values;
            if constexpr (Format == 3) values = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(bytes)));
            else values = vcvtq_f32_u32(vmovl_u16(vreinterpret_u16_u8(bytes)));
            values = vmulq_n_f32(values, scale);
            vst1_f32(out, vget_low_f32(values));
            if (count == 3) vst1q_lane_f32(out + 2, values, 2);
            return;
        }
    } else if constexpr (Format == 4) {
        if (count == 2 || count == 3) {
            auto bytes = vld1_u8(p);
            if (!native) bytes = vrev32_u8(bytes);
            vst1_u8(reinterpret_cast<std::uint8_t*>(out), bytes);
            if (count == 3) {
                std::uint32_t word;
                if (native) std::memcpy(&word, p + 8, 4); else word = be32(p + 8);
                std::memcpy(out + 2, &word, 4);
            }
            return;
        }
    }
#endif
    for (unsigned i = 0; i < count; ++i) {
        if constexpr (Format == 0) {
            out[i] = p[i] * scale;
        } else if constexpr (Format == 1) {
            out[i] = static_cast<std::int8_t>(p[i]) * scale;
        } else if constexpr (Format == 2 || Format == 3) {
            std::uint16_t word;
            if (native) std::memcpy(&word, p + i * 2, 2);
            else word = be16(p + i * 2);
            out[i] = (Format == 3 ? int{static_cast<std::int16_t>(word)} : int{word}) * scale;
        } else {
            std::uint32_t word;
            if (native) std::memcpy(&word, p + i * 4, 4);
            else word = be32(p + i * 4);
            std::memcpy(out + i, &word, 4);
        }
    }
}
template <unsigned Format>
void convert_color(const std::uint8_t* p, std::uint8_t* out) {
    if constexpr (Format == 0) { const auto w = be16(p); out[0] = expand(w >> 11, 5); out[1] = expand((w >> 5) & 63, 6); out[2] = expand(w & 31, 5); out[3] = 255; }
    else if constexpr (Format == 1 || Format == 2) { out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = 255; }
    else if constexpr (Format == 3) { const auto w = be16(p); out[0] = expand(w >> 12, 4); out[1] = expand((w >> 8) & 15, 4); out[2] = expand((w >> 4) & 15, 4); out[3] = expand(w & 15, 4); }
    else if constexpr (Format == 4) { const auto w = (std::uint32_t{p[0]} << 16) | (std::uint32_t{p[1]} << 8) | p[2];
        out[0] = expand(w >> 18, 6); out[1] = expand((w >> 12) & 63, 6); out[2] = expand((w >> 6) & 63, 6); out[3] = expand(w & 63, 6); }
    else std::memcpy(out, p, 4);
}

void extend_bounds(std::array<float, 6>& box, const float* position) {
    for (unsigned k = 0; k < 3; ++k) {
        box[k] = std::min(box[k], position[k]);
        box[k + 3] = std::max(box[k + 3], position[k]);
    }
}

// One input across a draw's vertices; disabled vertices (null when none) are skipped.
struct Column {
    const Input& in;
    const std::uint8_t* fifo;
    std::size_t fifo_stride;
    std::uint8_t* out;
    std::size_t out_stride;
    std::size_t count;
    const std::uint8_t* disabled;
    Arrays& arrays;
    bool bounded = false;
    std::array<float, 6>* bounds = nullptr;
    std::uint32_t sentinel = 0;
    std::size_t* sentinel_at = nullptr;
};
template <unsigned IndexBytes>
inline std::uint16_t read_fifo_index(const std::uint8_t* p) {
    if constexpr (IndexBytes == 1) return p[0];
    else return be16(p);
}
// Components is the per-vector component count when fixed at compile time, else 0.
template <unsigned IndexBytes, unsigned Format, unsigned Components>
bool numbers_column(const Column& c) {
    const auto& in = c.in;
    const unsigned components = Components ? Components : in.components;
    InPlace array(in, c.bounded);
    std::size_t start = 0;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    // Float vectors through 8/16-bit indices read their words straight from the array.
    // The first element the array does not hold goes to the general loop below.
    if constexpr ((IndexBytes == 1 || IndexBytes == 2) && Format == 4 && (Components == 2 || Components == 3)) {
        if (!c.disabled && in.vectors == 1 && array.data && in.width == Components && in.element_bytes == Components * 4u) {
            const std::uint8_t* const data = array.data;
            const std::size_t size = array.size, stride = in.stride;
            const bool swap = !array.native;
            const std::uint32_t sentinel = c.sentinel;
            std::size_t first = array.first, end = array.end;
            const std::uint8_t* cursor = c.fifo + in.fifo_offset;
            std::uint8_t* target = c.out + in.output;
            constexpr std::size_t elem_bytes = Components * 4u;
            const std::size_t last = size >= elem_bytes ? size - elem_bytes : 0;
            const bool fit_any = size >= elem_bytes;
            for (; start < c.count; ++start, cursor += c.fifo_stride, target += c.out_stride) {
                const std::uint16_t idx = read_fifo_index<IndexBytes>(cursor);
                if (sentinel && idx == sentinel) {
                    if (!c.bounded) { array.first = first; array.end = end; }
                    array.finish(in, c.arrays.spans);
                    *c.sentinel_at = start;
                    return true;
                }
                const std::size_t relative = std::size_t{idx} * stride;
                if (!c.bounded && (!fit_any || relative > last)) break;
#if defined(__aarch64__)
                if (start + 4 < c.count) {
                    const std::size_t pf_rel = std::size_t{read_fifo_index<IndexBytes>(cursor + 4 * c.fifo_stride)} * stride;
                    if (pf_rel < size) __builtin_prefetch(data + pf_rel, 0, 3);
                }
#endif
                std::uint32_t words[Components];
                std::memcpy(words, data + relative, sizeof words);
                float values[Components];
                for (unsigned k = 0; k < Components; ++k) {
                    const std::uint32_t word = swap ? __builtin_bswap32(words[k]) : words[k];
                    std::memcpy(&values[k], &word, 4);
                }
                if (!c.bounded) { first = std::min(first, relative); end = std::max(end, relative + elem_bytes); }
                if constexpr (Components == 3) { if (c.bounds) extend_bounds(*c.bounds, values); }
                std::memcpy(target, values, sizeof values);
            }
            if (!c.bounded) { array.first = first; array.end = end; }
        }
    }
    // Integer vectors (S8, U16, S16) through 8/16-bit indices: positions, normals, and texcoords.
    if constexpr ((IndexBytes == 1 || IndexBytes == 2) && (Format == 1 || Format == 2 || Format == 3) &&
                  (Components == 2 || Components == 3)) {
        constexpr std::size_t elem_bytes = Components * numeric_size[Format];
#if defined(__aarch64__)
        constexpr std::size_t min_load = (Components == 3) ? 8u : elem_bytes;
#else
        constexpr std::size_t min_load = elem_bytes;
#endif
        if (!c.disabled && in.vectors == 1 && array.data && in.width == Components &&
            in.element_bytes == elem_bytes && array.size >= min_load) {
            const std::uint8_t* const data = array.data;
            const std::size_t size = array.size;
            const std::size_t last = size - min_load;
            const std::size_t stride = in.stride;
            const bool swap = (Format == 2 || Format == 3) && !array.native;
            const float scale = in.scale;
            const std::uint32_t sentinel = c.sentinel;
            std::size_t first = array.first, end = array.end;
            const std::uint8_t* cursor = c.fifo + in.fifo_offset;
            std::uint8_t* target = c.out + in.output;
            const bool has_bounds = (Components == 3) && (c.bounds != nullptr);
            bool hit_sentinel = false;

            auto run = [&](auto bounded_tag, auto bounds_tag, auto swap_tag) {
                constexpr bool Bounded = decltype(bounded_tag)::value;
                constexpr bool HasBounds = decltype(bounds_tag)::value;
                constexpr bool Swap = decltype(swap_tag)::value;
#if defined(__aarch64__)
                auto low = vdupq_n_f32(INFINITY), high = vdupq_n_f32(-INFINITY);
#else
                float lo0 = INFINITY, lo1 = INFINITY, lo2 = INFINITY;
                float hi0 = -INFINITY, hi1 = -INFINITY, hi2 = -INFINITY;
#endif
                for (; start < c.count; ++start, cursor += c.fifo_stride, target += c.out_stride) {
                    const std::uint16_t idx = read_fifo_index<IndexBytes>(cursor);
                    if (sentinel && idx == sentinel) { hit_sentinel = true; break; }
                    const std::size_t relative = std::size_t{idx} * stride;
#if defined(__aarch64__)
                    if constexpr (Components == 3) {
                        if (relative > last) break;
                    } else if constexpr (!Bounded) {
                        if (relative > last) break;
                    }
                    if (start + 4 < c.count) {
                        const std::size_t pf_rel = std::size_t{read_fifo_index<IndexBytes>(cursor + 4 * c.fifo_stride)} * stride;
                        if (pf_rel < size) __builtin_prefetch(data + pf_rel, 0, 3);
                    }
                    if constexpr (Components == 3) {
                        auto bytes = vld1_u8(data + relative);
                        float32x4_t values;
                        if constexpr (Format == 1) {
                            const auto halves = vmovl_s8(vreinterpret_s8_u8(bytes));
                            values = vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(vget_low_s16(halves))), scale);
                        } else if constexpr (Format == 3) {
                            const auto ordered = Swap ? vrev16_u8(bytes) : bytes;
                            values = vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(ordered))), scale);
                        } else {
                            const auto ordered = Swap ? vrev16_u8(bytes) : bytes;
                            values = vmulq_n_f32(vcvtq_f32_u32(vmovl_u16(vreinterpret_u16_u8(ordered))), scale);
                        }
                        if constexpr (!Bounded) { first = std::min(first, relative); end = std::max(end, relative + elem_bytes); }
                        if constexpr (HasBounds) { low = vminq_f32(low, values); high = vmaxq_f32(high, values); }
                        // The byte stream may follow a prefix of any length.
                        vst1_u8(target, vreinterpret_u8_f32(vget_low_f32(values)));
                        const auto z = vgetq_lane_f32(values, 2);
                        std::memcpy(target + 8, &z, sizeof z);
                    } else {
                        if constexpr (Format == 1) {
                            const auto* src = data + relative;
                            const float v0 = static_cast<float>(static_cast<std::int8_t>(src[0])) * scale;
                            const float v1 = static_cast<float>(static_cast<std::int8_t>(src[1])) * scale;
                            const float out_v[2] = {v0, v1};
                            std::memcpy(target, out_v, 8);
                        } else {
                            std::uint32_t raw;
                            std::memcpy(&raw, data + relative, 4);
                            auto bytes = vreinterpret_u8_u32(vdup_n_u32(raw));
                            if constexpr (Swap) bytes = vrev16_u8(bytes);
                            float32x4_t values;
                            if constexpr (Format == 3) values = vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(bytes))), scale);
                            else values = vmulq_n_f32(vcvtq_f32_u32(vmovl_u16(vreinterpret_u16_u8(bytes))), scale);
                            vst1_u8(target, vreinterpret_u8_f32(vget_low_f32(values)));
                        }
                        if constexpr (!Bounded) { first = std::min(first, relative); end = std::max(end, relative + elem_bytes); }
                    }
#else
                    if constexpr (!Bounded) { if (relative > last) break; }
                    const auto* src = data + relative;
                    float out_v[Components];
                    if constexpr (Format == 1) {
                        out_v[0] = static_cast<float>(static_cast<std::int8_t>(src[0])) * scale;
                        out_v[1] = static_cast<float>(static_cast<std::int8_t>(src[1])) * scale;
                        if constexpr (Components == 3) out_v[2] = static_cast<float>(static_cast<std::int8_t>(src[2])) * scale;
                    } else {
                        std::uint16_t raw[Components];
                        std::memcpy(raw, src, sizeof raw);
                        for (unsigned k = 0; k < Components; ++k) {
                            const std::uint16_t w = Swap ? __builtin_bswap16(raw[k]) : raw[k];
                            out_v[k] = static_cast<float>(Format == 3 ? int{static_cast<std::int16_t>(w)} : int{w}) * scale;
                        }
                    }
                    std::memcpy(target, out_v, sizeof out_v);
                    if constexpr (!Bounded) { first = std::min(first, relative); end = std::max(end, relative + elem_bytes); }
                    if constexpr (HasBounds) {
                        lo0 = std::min(lo0, out_v[0]); hi0 = std::max(hi0, out_v[0]);
                        lo1 = std::min(lo1, out_v[1]); hi1 = std::max(hi1, out_v[1]);
                        lo2 = std::min(lo2, out_v[2]); hi2 = std::max(hi2, out_v[2]);
                    }
#endif
                }
                if constexpr (!Bounded) { array.first = first; array.end = end; }
                if constexpr (HasBounds) {
                    if (start) {
#if defined(__aarch64__)
                        float box[8]; vst1q_f32(box, low); vst1q_f32(box + 4, high);
                        for (unsigned k = 0; k < 3; ++k) {
                            (*c.bounds)[k] = std::min((*c.bounds)[k], box[k]);
                            (*c.bounds)[k + 3] = std::max((*c.bounds)[k + 3], box[k + 4]);
                        }
#else
                        (*c.bounds)[0] = std::min((*c.bounds)[0], lo0); (*c.bounds)[3] = std::max((*c.bounds)[3], hi0);
                        (*c.bounds)[1] = std::min((*c.bounds)[1], lo1); (*c.bounds)[4] = std::max((*c.bounds)[4], hi1);
                        (*c.bounds)[2] = std::min((*c.bounds)[2], lo2); (*c.bounds)[5] = std::max((*c.bounds)[5], hi2);
#endif
                    }
                }
            };
            auto dispatch_swap = [&](auto bounded_tag, auto bounds_tag) {
                if constexpr (Format == 1) run(bounded_tag, bounds_tag, std::false_type{});
                else if (swap) run(bounded_tag, bounds_tag, std::true_type{});
                else run(bounded_tag, bounds_tag, std::false_type{});
            };
            auto dispatch_bounds = [&](auto bounded_tag) {
                if constexpr (Components == 3) {
                    if (has_bounds) dispatch_swap(bounded_tag, std::true_type{});
                    else dispatch_swap(bounded_tag, std::false_type{});
                } else {
                    dispatch_swap(bounded_tag, std::false_type{});
                }
            };
            if (c.bounded) dispatch_bounds(std::true_type{});
            else dispatch_bounds(std::false_type{});

            if (hit_sentinel) {
                array.finish(in, c.arrays.spans);
                *c.sentinel_at = start;
                return true;
            }
        }
    }
#endif
    for (std::size_t i = start; i < c.count; ++i) {
        if (c.disabled && c.disabled[i]) {
            if (c.bounds) {
                float position[3]; std::memcpy(position, c.out + i * c.out_stride, sizeof position);
                extend_bounds(*c.bounds, position);
            }
            continue;
        }
        const auto* cursor = c.fifo + i * c.fifo_stride + in.fifo_offset;
        float values[9];
        unsigned filled = components;
        if constexpr (IndexBytes != 0) {
            for (unsigned v = 0; v < in.vectors; ++v) {
                const std::uint16_t element = IndexBytes == 1 ? cursor[v] : be16(cursor + v * 2);
                if (c.sentinel && element == c.sentinel) {
                    array.finish(in, c.arrays.spans);
                    *c.sentinel_at = i;
                    return true;
                }
                bool native = array.native;
                const auto* data = array.find(in, element, v * in.element_bytes, in.element_bytes);
                if (!data && !(data = c.arrays.read(in, element, v * in.element_bytes, in.element_bytes, native))) {
                    array.finish(in, c.arrays.spans);
                    return false;
                }
                convert<Format>(data, components, in.scale, native, values + v * components);
            }
            filled = components * in.vectors;
        } else {
            convert<Format>(cursor, components, in.scale, false, values);
        }
        for (unsigned k = filled; k < in.width; ++k) values[k] = 0;
        if (c.bounds) extend_bounds(*c.bounds, values);
        auto* target = c.out + i * c.out_stride + in.output;
        switch (in.width) {
        case 2: std::memcpy(target, values, 8); break;
        case 3: std::memcpy(target, values, 12); break;
        case 9: std::memcpy(target, values, 36); break;
        default: std::memcpy(target, values, in.width * 4u); break;
        }
    }
    array.finish(in, c.arrays.spans);
    return true;
}
template <unsigned IndexBytes, unsigned Format>
bool color_column(const Column& c) {
    const auto& in = c.in;
    InPlace array(in, c.bounded);
    std::size_t start = 0;
    if constexpr ((IndexBytes == 1 || IndexBytes == 2) && Format == 5) {
        if (!c.disabled && array.data && in.element_bytes == 4 && array.size >= 4) {
            const std::uint8_t* const data = array.data;
            const std::size_t size = array.size, last = size - 4, stride = in.stride;
            std::size_t first = array.first, end = array.end;
            const std::uint8_t* cursor = c.fifo + in.fifo_offset;
            std::uint8_t* target = c.out + in.output;
            if (c.bounded) {
                for (; start < c.count; ++start, cursor += c.fifo_stride, target += c.out_stride) {
                    const std::size_t relative = std::size_t{read_fifo_index<IndexBytes>(cursor)} * stride;
#if defined(__aarch64__)
                    if (start + 4 < c.count) {
                        const std::size_t pf_rel = std::size_t{read_fifo_index<IndexBytes>(cursor + 4 * c.fifo_stride)} * stride;
                        if (pf_rel < size) __builtin_prefetch(data + pf_rel, 0, 3);
                    }
#endif
                    std::memcpy(target, data + relative, 4);
                }
            } else {
                for (; start < c.count; ++start, cursor += c.fifo_stride, target += c.out_stride) {
                    const std::size_t relative = std::size_t{read_fifo_index<IndexBytes>(cursor)} * stride;
                    if (relative > last) break;
#if defined(__aarch64__)
                    if (start + 4 < c.count) {
                        const std::size_t pf_rel = std::size_t{read_fifo_index<IndexBytes>(cursor + 4 * c.fifo_stride)} * stride;
                        if (pf_rel < size) __builtin_prefetch(data + pf_rel, 0, 3);
                    }
#endif
                    first = std::min(first, relative);
                    end = std::max(end, relative + 4);
                    std::memcpy(target, data + relative, 4);
                }
                array.first = first; array.end = end;
            }
        }
    }
    for (std::size_t i = start; i < c.count; ++i) {
        if (c.disabled && c.disabled[i]) continue;
        const auto* data = c.fifo + i * c.fifo_stride + in.fifo_offset;
        if constexpr (IndexBytes != 0) {
            const std::uint16_t element = IndexBytes == 1 ? data[0] : be16(data);
            bool native = false;
            data = array.find(in, element, 0, in.element_bytes);
            if (!data && !(data = c.arrays.read(in, element, 0, in.element_bytes, native))) {
                array.finish(in, c.arrays.spans);
                return false;
            }
        }
        convert_color<Format>(data, c.out + i * c.out_stride + in.output);
    }
    array.finish(in, c.arrays.spans);
    return true;
}
using ColumnFunction = bool (*)(const Column&);
template <unsigned IndexBytes, unsigned Components>
constexpr ColumnFunction numbers_columns[] = {
    numbers_column<IndexBytes, 0, Components>, numbers_column<IndexBytes, 1, Components>, numbers_column<IndexBytes, 2, Components>,
    numbers_column<IndexBytes, 3, Components>, numbers_column<IndexBytes, 4, Components>};
template <unsigned Components>
ColumnFunction numbers_function(const Input& in) {
    return in.index_bytes == 0 ? numbers_columns<0, Components>[in.format]
         : in.index_bytes == 1 ? numbers_columns<1, Components>[in.format] : numbers_columns<2, Components>[in.format];
}
template <unsigned IndexBytes>
constexpr ColumnFunction color_columns[] = {color_column<IndexBytes, 0>, color_column<IndexBytes, 1>, color_column<IndexBytes, 2>,
                                            color_column<IndexBytes, 3>, color_column<IndexBytes, 4>, color_column<IndexBytes, 5>};
ColumnFunction column_function(const Input& in) {
    if (in.kind == Input::color)
        return in.index_bytes == 0 ? color_columns<0>[in.format] : in.index_bytes == 1 ? color_columns<1>[in.format] : color_columns<2>[in.format];
    return in.components == 3 ? numbers_function<3>(in) : in.components == 2 ? numbers_function<2>(in) : numbers_function<0>(in);
}
bool primitive_count(std::uint8_t primitive, std::size_t n, std::size_t& count) {
    switch (primitive) {
    // Three vertices left after the last full quad draw one triangle (The Wind Waker's stars).
    case 0x80: count = (n / 4) * 6 + (n % 4 == 3 ? 3 : 0); return n % 4 == 0 || n % 4 == 3;
    case 0x90: count = n; return n % 3 == 0;
    case 0x98: case 0xa0: count = n >= 3 ? (n - 2) * 3 : 0; return n == 0 || n >= 3;
    default: return false;
    }
}
}

std::uint16_t StreamFormat::color_offset(unsigned channel) const {
    const unsigned mask = (1u << channel) - 1u;
    return static_cast<std::uint16_t>(12u + normal_vectors * 12u +
                                      static_cast<unsigned>(__builtin_popcount(colors & mask)) * 4u);
}
std::uint16_t StreamFormat::texcoord_offset(unsigned coordinate) const {
    const unsigned mask = (1u << coordinate) - 1u;
    return static_cast<std::uint16_t>(color_offset(2) +
                                      static_cast<unsigned>(__builtin_popcount(texcoords & mask)) * 8u);
}

StreamFormat stream_format(const VertexLayout& layout) {
    StreamFormat f;
    if (layout.normal.mode != AttributeMode::none) f.normal_vectors = layout.normal.components == 9 ? 3 : 1;
    f.colors = static_cast<std::uint8_t>((layout.colors[0].mode != AttributeMode::none ? 1u : 0u) |
                                         (layout.colors[1].mode != AttributeMode::none ? 2u : 0u));
    unsigned tc = 0;
    for (unsigned i = 0; i < 8; ++i) tc |= static_cast<unsigned>(layout.texcoords[i].mode != AttributeMode::none) << i;
    f.texcoords = static_cast<std::uint8_t>(tc);
    bool mat = false;
    for (bool explicit_index : layout.matrix_indices) mat |= explicit_index;
    f.matrices = mat;
    f.stride = f.texcoord_offset(8);
    if (f.matrices) f.stride = static_cast<std::uint16_t>(f.stride + 12);
    return f;
}

std::array<std::uint32_t, 3> stream_matrix_latches(const State& state) {
    std::array<std::uint32_t, 3> words{};
    for (unsigned i = 0; i < 9; ++i)
        words[i / 3] |= std::uint32_t{state.matrix_index(static_cast<std::uint8_t>(i))} << ((i % 3) * 8);
    words[0] |= std::uint32_t{transform_normal_row(state.matrix_index(0))} << 24;
    return words;
}

namespace {
// Appends one record per vertex; index-disabled vertices keep zeroed slots and are marked.
StreamResult convert_records(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format,
                             std::vector<std::uint8_t>& vertices, StreamArraySpans* spans, std::vector<std::uint8_t>& disabled,
                             std::uint16_t columns = 0xfff, bool overwrite = false,
                             const StreamArraySpans* known_spans = nullptr, const std::vector<std::uint8_t>* known_disabled = nullptr,
                             std::array<float, 6>* bounds = nullptr, std::uint32_t records = 0, std::uint8_t* moving = nullptr,
                             const MemoryArrayView* pre_views = nullptr, const bool* have_pre_views = nullptr) {
    const std::uint32_t count = records ? records : draw.vertex_count;
    StreamResult result;
    auto fail = [&](VertexError error, const char* message) { result.error = error; result.message = message; return result; };
    const auto& layout = draw.layout;
    if (stream_format(layout) != format) return fail(VertexError::invalid_layout, "stream format does not match draw layout");
    if ((draw.vertices.size && !draw.vertices.data) || draw.vertices.size != layout.stride * count)
        return fail(VertexError::invalid_input, "GX draw byte count does not match its vertex layout");
    for (const auto& a : layout.colors)
        if (a.mode != AttributeMode::none && ((a.format < 3) != (a.components == 3)))
            return fail(VertexError::unsupported_layout, "GX color format and component count disagree");

    Input inputs[12];
    ColumnFunction col_fns[12];
    unsigned input_count = 0;
    std::uint16_t explicit_mask = 0;
    std::uint32_t matrix_bytes = 0;
    for (unsigned m = 0; m < 9; ++m) {
        if (layout.matrix_indices[m]) { explicit_mask |= static_cast<std::uint16_t>(1u << m); ++matrix_bytes; }
    }
    std::uint32_t fifo_offset = matrix_bytes;
    auto add = [&](const Attribute& a, Input::Kind kind, unsigned array, std::uint16_t output) -> Input& {
        auto& in = inputs[input_count++];
        in.fifo_offset = fifo_offset;
        fifo_offset += static_cast<std::uint32_t>(a.fifo_bytes);
        in.kind = kind;
        in.format = a.format;
        in.index_bytes = a.mode == AttributeMode::index8 ? 1 : (a.mode == AttributeMode::index16 ? 2 : 0);
        in.vectors = 1;
        in.components = a.components;
        in.width = 0;
        in.unit = 0;
        in.native_unit = 0;
        in.host_order = false;
        in.array = static_cast<std::uint8_t>(array);
        in.output = output;
        in.element_bytes = 0;
        in.scale = 1;
        in.base = in.stride = 0;
        in.data = nullptr;
        in.size = 0;
        if (in.index_bytes && (columns & (1u << array))) {
            in.base = state.cp(static_cast<std::uint8_t>(0xa0 + array));
            in.stride = state.cp(static_cast<std::uint8_t>(0xb0 + array)) & 255;
            MemoryArrayView view{};
            if (pre_views && have_pre_views && have_pre_views[array]) {
                view = pre_views[array];
            } else {
                bool reused = false;
                for (unsigned prev = 0; prev + 1 < input_count; ++prev) {
                    if (inputs[prev].index_bytes && (columns & (1u << inputs[prev].array)) && inputs[prev].base == in.base) {
                        in.data = inputs[prev].data;
                        in.size = inputs[prev].size;
                        in.native_unit = inputs[prev].native_unit;
                        in.host_order = inputs[prev].host_order;
                        reused = true;
                        break;
                    }
                }
                if (!reused) {
                    view = memory.array_view(in.base);
                    in.data = view.bytes.data;
                    in.size = view.bytes.size;
                    in.native_unit = view.native_unit;
                    in.host_order = view.host_order;
                }
            }
            if (pre_views && have_pre_views && have_pre_views[array]) {
                in.data = view.bytes.data;
                in.size = view.bytes.size;
                in.native_unit = view.native_unit;
                in.host_order = view.host_order;
            }
        }
        return in;
    };
    auto add_numbers = [&](const Attribute& a, unsigned array, bool normal, std::uint16_t output) {
        if (a.mode == AttributeMode::none) return;
        auto& in = add(a, Input::numbers, array, output);
        if (in.index_bytes) in.vectors = a.indices;
        in.components = static_cast<std::uint8_t>(a.components / in.vectors);
        const unsigned fraction = !normal && a.format < 2 && !layout.byte_dequant ? 0 : a.fraction_bits;
        in.scale = fraction_scale(fraction);
        in.element_bytes = static_cast<std::uint32_t>(in.components * numeric_size[a.format]);
        in.width = static_cast<std::uint8_t>(array == 0 ? 3 : (array == 1 ? format.normal_vectors * 3u : 2));
        in.unit = a.format == 4 ? 4 : (a.format == 2 || a.format == 3 ? 2 : 0);
    };
    add_numbers(layout.position, 0, false, 0);
    add_numbers(layout.normal, 1, true, format.normal_offset());
    for (unsigned c = 0; c < 2; ++c) {
        const auto& a = layout.colors[c];
        if (a.mode == AttributeMode::none) continue;
        auto& in = add(a, Input::color, 2 + c, format.color_offset(c));
        in.element_bytes = static_cast<std::uint32_t>(color_size[a.format]);
    }
    for (unsigned t = 0; t < 8; ++t) add_numbers(layout.texcoords[t], 4 + t, false, format.texcoord_offset(t));
    for (unsigned k = 0; k < input_count; ++k) col_fns[k] = column_function(inputs[k]);

    const auto vertex_start = overwrite ? 0 : vertices.size();
    vertices.resize(vertex_start + std::size_t{count} * format.stride);
    auto restore = [&](VertexError error, const char* message) { vertices.resize(vertex_start); return fail(error, message); };
    disabled.clear();
    if (spans) *spans = known_spans ? *known_spans : StreamArraySpans{};
    Arrays arrays{memory, spans, {}};
    const auto latches = format.matrices ? stream_matrix_latches(state) : std::array<std::uint32_t, 3>{};
    const bool sentinel_possible = indexed(layout.position) && !known_disabled;
    const bool pos_idx8 = layout.position.mode == AttributeMode::index8;
    const std::uint32_t sentinel = pos_idx8 ? 255u : 65535u;
    const bool fold_sentinel = !format.matrices && sentinel_possible && (columns & 1u) && input_count > 0 && inputs[0].array == 0;
    const std::size_t matrix_off = format.matrices ? format.matrix_offset() : format.stride;
    const std::size_t moving_stride = moving ? format.moving_stride() : 0;
    if (bounds) *bounds = {{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};

    // Tile conversion in 256-vertex chunks so FIFO input (~3 KB) and interleaved output (~12 KB)
    // remain L1D-resident across all attribute columns.
    constexpr std::size_t tile_vertices = 256;
    for (std::size_t base_v = 0; base_v < count; base_v += tile_vertices) {
        const std::size_t chunk = std::min<std::size_t>(tile_vertices, count - base_v);
        const auto* fifo_base = draw.vertices.data + base_v * layout.stride;
        auto* out_base = vertices.data() + vertex_start + base_v * format.stride;
        auto* moving_base = moving ? moving + base_v * moving_stride : nullptr;
        bool tile_has_disabled = known_disabled && !known_disabled->empty();

        if (format.matrices) {
            if (explicit_mask == 1u) {
                const std::uint32_t w0_hi = latches[0] & 0x00ffff00u;
                const std::uint32_t w1 = latches[1], w2 = latches[2];
                for (std::size_t i = 0; i < chunk; ++i) {
                    auto* out = out_base + i * format.stride;
                    const auto* cursor = fifo_base + i * layout.stride;
                    const std::uint32_t pnmtx = cursor[0] & 63u;
                    const std::uint32_t words[3] = {
                        pnmtx | w0_hi | (std::uint32_t{transform_normal_row(pnmtx)} << 24),
                        w1, w2};
                    std::memcpy(out + matrix_off, words, 12);
                    if (sentinel_possible) {
                        const unsigned position = pos_idx8 ? cursor[1] : be16(cursor + 1);
                        if (position == sentinel) {
                            if (disabled.empty()) disabled.resize(count);
                            disabled[base_v + i] = 1;
                            tile_has_disabled = true;
                            std::memset(out, 0, matrix_off);
                        }
                    }
                }
            } else {
                for (std::size_t i = 0; i < chunk; ++i) {
                    auto* out = out_base + i * format.stride;
                    const auto* cursor = fifo_base + i * layout.stride;
                    std::array<std::uint32_t, 3> words{};
                    for (unsigned m = 0; m < 9; ++m) {
                        const std::uint32_t row = layout.matrix_indices[m] ? (*cursor++ & 63u) : ((latches[m / 3] >> ((m % 3) * 8)) & 255u);
                        words[m / 3] |= row << ((m % 3) * 8);
                    }
                    words[0] |= std::uint32_t{transform_normal_row(words[0] & 63u)} << 24;
                    std::memcpy(out + matrix_off, words.data(), 12);
                    if (sentinel_possible) {
                        const unsigned position = pos_idx8 ? cursor[0] : be16(cursor);
                        if (position == sentinel) {
                            if (disabled.empty()) disabled.resize(count);
                            disabled[base_v + i] = 1;
                            tile_has_disabled = true;
                            std::memset(out, 0, matrix_off);
                        }
                    }
                }
            }
        } else if (sentinel_possible && !fold_sentinel) {
            for (std::size_t i = 0; i < chunk; ++i) {
                const auto* cursor = fifo_base + i * layout.stride;
                const unsigned position = pos_idx8 ? cursor[0] : be16(cursor);
                if (position == sentinel) {
                    if (disabled.empty()) disabled.resize(count);
                    disabled[base_v + i] = 1;
                    tile_has_disabled = true;
                    std::memset(out_base + i * format.stride, 0, format.stride);
                }
            }
        }

        for (unsigned k = 0; k < input_count; ++k) {
            const auto& in = inputs[k];
            if (!(columns & (1u << in.array))) continue;
            const bool bounded = known_spans && known_spans->arrays[in.array].end > known_spans->arrays[in.array].first;
            const bool apart = moving && in.array < 2;
            const std::uint8_t* col_disabled = nullptr;
            if (tile_has_disabled) {
                const auto& mask = known_disabled ? *known_disabled : disabled;
                col_disabled = mask.data() + base_v;
            }
            const bool check_sentinel = (k == 0 && fold_sentinel);
            std::size_t sentinel_at = chunk;
            const Column column{in, fifo_base, layout.stride, apart ? moving_base : out_base,
                                apart ? moving_stride : format.stride,
                                chunk, check_sentinel ? nullptr : col_disabled, arrays, bounded,
                                in.array == 0 ? bounds : nullptr,
                                check_sentinel ? sentinel : 0u,
                                check_sentinel ? &sentinel_at : nullptr};
            if (!col_fns[k](column))
                return restore(VertexError::memory_read, in.kind == Input::color ? "GX indexed color unavailable" : "GX indexed vertex data unavailable");
            if (check_sentinel && sentinel_at < chunk) {
                if (disabled.empty()) disabled.resize(count);
                tile_has_disabled = true;
                for (std::size_t i = sentinel_at; i < chunk; ++i) {
                    const auto* cursor = fifo_base + i * layout.stride;
                    const unsigned position = pos_idx8 ? cursor[0] : be16(cursor);
                    if (position == sentinel) {
                        disabled[base_v + i] = 1;
                        std::memset(out_base + i * format.stride, 0, format.stride);
                    }
                }
                const Column rem{in, fifo_base + sentinel_at * layout.stride, layout.stride,
                                 (apart ? moving_base : out_base) + sentinel_at * (apart ? moving_stride : format.stride),
                                 apart ? moving_stride : format.stride,
                                 chunk - sentinel_at, disabled.data() + base_v + sentinel_at, arrays, bounded,
                                 bounds, 0u, nullptr};
                if (!col_fns[k](rem))
                    return restore(VertexError::memory_read, "GX indexed vertex data unavailable");
            }
        }
    }
    result.vertices = count;
    return result;
}
}

StreamResult append_stream_vertices(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format,
                                    std::vector<std::uint8_t>& vertices, std::vector<std::uint32_t>& indices,
                                    std::uint32_t first_index, StreamArraySpans* spans, std::array<float, 6>* bounds) {
    StreamResult result;
    auto fail = [&](VertexError error, const char* message) { result.error = error; result.message = message; return result; };
    const PrimitiveRun single{draw.primitive, draw.vertex_count, 0};
    const PrimitiveRun* runs = draw.merged() ? draw.runs : &single;
    const std::size_t run_count = draw.merged() ? draw.run_count : 1;
    std::size_t index_count = 0;
    std::uint32_t total = 0;
    for (std::size_t r = 0; r < run_count; ++r) {
        const auto primitive = runs[r].primitive;
        std::size_t count = 0;
        if (primitive == 0xa8 || primitive == 0xb0 || primitive == 0xb8) {
            result.topology = primitive == 0xb8 ? Topology::points : Topology::lines;
            return fail(VertexError::unsupported_layout, "stream renderer admits triangle primitives only");
        }
        if (primitive != 0x80 && primitive != 0x90 && primitive != 0x98 && primitive != 0xa0)
            return fail(VertexError::invalid_primitive, "unsupported GX primitive opcode");
        if (!primitive_count(primitive, runs[r].vertex_count, count))
            return fail(VertexError::partial_primitive, "GX draw has an incomplete primitive");
        if (count > UINT32_MAX - index_count || runs[r].vertex_count > UINT32_MAX - total)
            return fail(VertexError::storage_limit, "GX merged draw exceeds stream count range");
        index_count += count;
        total += runs[r].vertex_count;
    }
    if (total && first_index > UINT32_MAX - (total - 1))
        return fail(VertexError::storage_limit, "GX stream index exceeds 32 bits");
    Draw flat = draw;
    thread_local std::vector<std::uint8_t> gathered;
    if (draw.merged()) {
        const auto stride = draw.layout.stride;
        gathered.resize(std::size_t{total} * stride);
        std::size_t at = 0;
        for (std::size_t r = 0; r < run_count; ++r) {
            const std::size_t bytes = std::size_t{runs[r].vertex_count} * stride;
            if (runs[r].offset > draw.vertices.size || bytes > draw.vertices.size - runs[r].offset)
                return fail(VertexError::invalid_primitive, "GX merged draw run exceeds its vertices");
            std::memcpy(gathered.data() + at, draw.vertices.data + runs[r].offset, bytes);
            at += bytes;
        }
        flat.vertex_count = static_cast<std::uint16_t>(total);
        flat.vertices = {gathered.data(), gathered.size()};
        flat.runs = nullptr;
        flat.run_count = 0;
    }
    const auto vertex_start = vertices.size();
    const auto index_start = indices.size();
    std::vector<std::uint8_t> disabled;
    result = convert_records(state, flat, memory, format, vertices, spans, disabled, 0xfff, false, nullptr, nullptr, bounds, total);
    if (!result) return result;
    auto restore = [&](VertexError error, const char* message) {
        vertices.resize(vertex_start); indices.resize(index_start); return fail(error, message);
    };
    const auto triangles = [&](auto&& emit) {
        std::size_t base = 0;
        for (std::size_t r = 0; r < run_count; ++r) {
            const std::size_t n = runs[r].vertex_count, b = base;
            switch (runs[r].primitive) {
            case 0x80:
                for (std::size_t i = 0; i + 4 <= n; i += 4) { emit(b + i, b + i + 1, b + i + 2); emit(b + i, b + i + 2, b + i + 3); }
                if (n % 4 == 3) emit(b + n - 3, b + n - 2, b + n - 1);
                break;
            case 0x90: for (std::size_t i = 0; i < n; i += 3) emit(b + i, b + i + 1, b + i + 2); break;
            case 0x98: for (std::size_t i = 2; i < n; ++i) { if (i % 2 == 0) emit(b + i - 2, b + i - 1, b + i); else emit(b + i - 2, b + i, b + i - 1); } break;
            case 0xa0: for (std::size_t i = 2; i < n; ++i) emit(b, b + i - 1, b + i); break;
            }
            base += n;
        }
    };
    bool partial = false;
    if (disabled.empty()) {
        indices.resize(index_start + index_count);
        auto* out = indices.data() + index_start;
        triangles([&](std::size_t a, std::size_t b, std::size_t c) {
            out[0] = first_index + static_cast<std::uint32_t>(a);
            out[1] = first_index + static_cast<std::uint32_t>(b);
            out[2] = first_index + static_cast<std::uint32_t>(c);
            out += 3;
        });
    } else {
        indices.reserve(index_start + index_count);
        triangles([&](std::size_t a, std::size_t b, std::size_t c) {
            const unsigned off = unsigned(disabled[a]) + disabled[b] + disabled[c];
            if (off) { partial |= off != 3; return; }
            indices.push_back(first_index + static_cast<std::uint32_t>(a));
            indices.push_back(first_index + static_cast<std::uint32_t>(b));
            indices.push_back(first_index + static_cast<std::uint32_t>(c));
        });
    }
    if (partial) return restore(VertexError::partially_disabled_primitive, "GX partially disabled primitive has undefined behavior");
    // convert_records already counted every run, including totals above UINT16_MAX.
    result.indices = static_cast<std::uint32_t>(indices.size() - index_start);
    return result;
}


StreamResult append_stream_records(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format,
                                   std::vector<std::uint8_t>& vertices) {
    StreamResult result;
    if (draw.merged() || (draw.primitive != 0xa8 && draw.primitive != 0xb0 && draw.primitive != 0xb8)) {
        result.error = VertexError::invalid_primitive; result.message = "stream records are for GX lines and points"; return result;
    }
    result.topology = draw.primitive == 0xb8 ? Topology::points : Topology::lines;
    if (draw.primitive == 0xa8 && draw.vertex_count % 2) {
        result.error = VertexError::partial_primitive; result.message = "GX line list has an odd vertex count"; return result;
    }
    const auto start = vertices.size();
    std::vector<std::uint8_t> disabled;
    const auto topology = result.topology;
    result = convert_records(state, draw, memory, format, vertices, nullptr, disabled);
    result.topology = topology;
    if (result && !disabled.empty()) {
        vertices.resize(start);
        result.error = VertexError::partially_disabled_primitive;
        result.message = "GX records with index-disabled vertices are not supported";
        result.vertices = 0;
    }
    return result;
}

std::size_t StreamGeometry::bytes() const {
    std::size_t size = sizeof(*this) + vertices_.capacity() + moving_.capacity() + flattened_.capacity() + disabled_.capacity() +
                       indices_.capacity() * sizeof(std::uint32_t);
    for (const auto& array : arrays_) size += array.bytes.capacity();
    return size;
}

const std::vector<std::uint8_t>& StreamGeometry::vertices() {
    if (behind_ && result_.vertices) {
        const std::size_t stride = vertices_.size() / result_.vertices, part = moving_.size() / result_.vertices;
        for (std::size_t i = 0; i < result_.vertices; ++i)
            std::memcpy(vertices_.data() + i * stride, moving_.data() + i * part, part);
        behind_ = false;
    }
    return vertices_;
}

std::string StreamGeometry::describe_sources(const State& state, MemoryReader& memory) const {
    std::string text = "updates=" + std::to_string(updates_) + " changed=" + std::to_string(changed_) + "\n";
    char line[512];
    for (unsigned i = 0; i < arrays_.size(); ++i) {
        const auto& a = arrays_[i];
        if (a.span.first == a.span.end) continue;
        const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
        const auto view = memory.array_view(base);
        std::size_t first = SIZE_MAX, last = 0;
        std::uint64_t generation = 0;
        if (view.bytes.data && a.span.end <= view.bytes.size) {
            generation = memory.range_generation(view, base + a.span.first, a.span.end - a.span.first);
            for (std::size_t k = 0; k < a.bytes.size(); ++k)
                if (view.bytes.data[a.span.first + k] != a.bytes[k]) { if (first == SIZE_MAX) first = k; last = k; }
        }
        std::snprintf(line, sizeof line, "  array %u base=%08x snapbase=%08x stride=%u span=[%zu,%zu) volatile=%d snapgen=%llu nowgen=%llu diff=%s",
                      i, base, a.base, a.stride, a.span.first, a.span.end, int(a.volatile_data),
                      (unsigned long long)a.generation, (unsigned long long)generation, first == SIZE_MAX ? "none" : "yes");
        text += line;
        if (first != SIZE_MAX) {
            std::snprintf(line, sizeof line, " bytes[%zu..%zu] (span off %zu) snap=", first, last, a.span.first + first);
            text += line;
            for (std::size_t k = first; k < std::min(first + 16, a.bytes.size()); ++k) { std::snprintf(line, 8, "%02x", a.bytes[k]); text += line; }
            text += " now=";
            for (std::size_t k = first; k < std::min(first + 16, a.bytes.size()); ++k) { std::snprintf(line, 8, "%02x", view.bytes.data[a.span.first + k]); text += line; }
        }
        text += "\n";
    }
    return text;
}

bool StreamGeometry::settled() const {
    for (const auto& array : arrays_) if (array.untrusted) return false;
    return true;
}

StreamResult StreamGeometry::update(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format) {
    if (memory_domain_ != memory.domain_.id) {
        memory_domain_ = memory.domain_.id;
        valid_ = false;
    }
    const bool full = (++updates_ & 63) == 0;
    // Equal FIFO tuples keep the same source attributes even when the arrays move.
    Draw flat = draw;
    if (valid_) {
        flat.vertex_count = static_cast<std::uint16_t>(result_.vertices);
        flat.vertices = {flattened_.data(), flattened_.size()};
        flat.runs = nullptr; flat.run_count = 0;
    }
    changed_ = valid_ ? 0 : 0xfff;
    StreamArraySpans known_spans;
    std::array<MemoryArrayView, 12> cached_views{};
    std::array<bool, 12> have_view{};
    auto get_view = [&](unsigned i, std::uint32_t base) -> const MemoryArrayView& {
        if (!have_view[i]) {
            cached_views[i] = memory.array_view(base);
            have_view[i] = true;
        }
        return cached_views[i];
    };
    if (valid_) for (unsigned i = 0; i < arrays_.size(); ++i) {
        auto& old = arrays_[i];
        if (old.span.first == old.span.end) continue;
        if (old.untrusted) { changed_ |= 1u << i; continue; }
        const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
        const auto stride = state.cp(static_cast<std::uint8_t>(0xb0 + i)) & 255;
        const auto& view = get_view(i, base);
        const bool encoding = view.host_order == old.span.host_order &&
                              (view.host_order || view.native_unit == old.span.native_unit);
        if (stride != old.stride || !view.bytes.data || old.span.end > view.bytes.size || !encoding) {
            changed_ |= 1u << i;
            continue;
        }
        known_spans.arrays[i] = old.span;
        const auto generation = memory.range_generation(view, base + old.span.first, old.span.end - old.span.first);
        if (!full && !old.volatile_data && base == old.base && generation && generation == old.generation) continue;
        if (std::memcmp(view.bytes.data + old.span.first, old.bytes.data(), old.bytes.size())) {
            if (base == old.base && generation == old.generation) old.volatile_data = true;
            changed_ |= 1u << i;
        }
        else { old.base = base; old.generation = generation; }
    }
    // A writer may change an array while it is converted. The snapshot is the bytes before the
    // conversion, so the cache never holds a snapshot newer than the vertices it describes.
    const auto conversion_epoch = changed_ ? memory.write_epoch() : 0;
    // Without a global epoch the first conversion has no known byte ranges.
    // Sample whole-array generations before discovering those ranges.
    if (!valid_ && !conversion_epoch) {
        const auto& l = draw.layout;
        for (unsigned i = 0; i < arrays_.size(); ++i) {
            const auto& a = i == 0 ? l.position : i == 1 ? l.normal : i < 4 ? l.colors[i - 2] : l.texcoords[i - 4];
            if (indexed(a)) get_view(i, state.cp(static_cast<std::uint8_t>(0xa0 + i)));
        }
    }
    struct Before { std::uint64_t generation = 0; bool read = false; };
    std::array<Before, 12> before;
    for (unsigned i = 0; i < arrays_.size(); ++i) {
        auto& old = arrays_[i];
        if (!(changed_ & (1u << i)) || old.span.first == old.span.end) continue;
        const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
        const auto& view = get_view(i, base);
        if (!view.bytes.data || old.span.end > view.bytes.size) continue;
        before[i].generation = memory.range_generation(view, base + old.span.first, old.span.end - old.span.first);
        old.bytes.assign(view.bytes.data + old.span.first, view.bytes.data + old.span.end);
        before[i].read = true;
    }
    StreamArraySpans spans;
    if (!valid_) {
        vertices_.clear(); indices_.clear();
        behind_ = false;
        result_ = append_stream_vertices(state, draw, memory, format, vertices_, indices_, 0, &spans, &bounds_);
        if (result_) {
            flattened_.clear();
            const std::size_t total_verts = draw.total_vertices();
            const std::size_t fstride = draw.layout.stride;
            flattened_.reserve(total_verts * fstride);
            struct TupleSlot { std::uint32_t tag; std::uint32_t index; };
            thread_local std::vector<TupleSlot> tuple_table;
            thread_local std::vector<std::uint32_t> remap;
            std::size_t cap = 64;
            while (cap * 10 < total_verts * 16) cap <<= 1;
            if (tuple_table.size() < cap) tuple_table.resize(cap);
            std::memset(tuple_table.data(), 0xff, cap * sizeof(TupleSlot));
            const std::size_t mask = cap - 1;
            remap.clear();
            remap.reserve(total_verts);
            auto* const slots = tuple_table.data();
            std::uint32_t unique_count = 0;
            const PrimitiveRun single{draw.primitive, draw.vertex_count, 0};
            const auto* runs = draw.merged() ? draw.runs : &single;
            const unsigned count = draw.merged() ? draw.run_count : 1;
            for (unsigned r = 0; r < count; ++r) for (unsigned v = 0; v < runs[r].vertex_count; ++v) {
                const auto* fifo = draw.vertices.data + runs[r].offset + v * fstride;
                std::uint64_t h = fstride * 0x9e3779b97f4a7c15ull;
                std::size_t bi = 0;
                for (; bi + 8 <= fstride; bi += 8) {
                    std::uint64_t w; std::memcpy(&w, fifo + bi, 8);
                    h = (h ^ w) * 0xbf58476d1ce4e5b9ull;
                }
                for (; bi < fstride; ++bi) h = (h ^ fifo[bi]) * 0x100000001b3ull;
                h ^= h >> 32;
                const std::uint32_t tag = static_cast<std::uint32_t>(h >> 32);
                std::size_t pos = static_cast<std::size_t>(h) & mask;
                std::uint32_t found = ~0u;
                for (;;) {
                    const TupleSlot s = slots[pos];
                    if (s.index == ~0u) break;
                    if (s.tag == tag && !std::memcmp(flattened_.data() + std::size_t{s.index} * fstride, fifo, fstride)) {
                        found = s.index;
                        break;
                    }
                    pos = (pos + 1) & mask;
                }
                if (found == ~0u) {
                    found = unique_count++;
                    flattened_.insert(flattened_.end(), fifo, fifo + fstride);
                    if (found != remap.size()) {
                        std::memmove(vertices_.data() + std::size_t{found} * format.stride,
                                     vertices_.data() + remap.size() * format.stride, format.stride);
                    }
                    slots[pos] = {tag, found};
                }
                remap.push_back(found);
            }
            vertices_.resize(std::size_t{unique_count} * format.stride);
            const std::size_t part = format.moving_stride();
            moving_.resize(std::size_t{unique_count} * part);
            for (std::size_t i = 0; i < unique_count; ++i)
                std::memcpy(moving_.data() + i * part, vertices_.data() + i * format.stride, part);
            for (auto& index : indices_) index = remap[index];
            result_.vertices = unique_count;
            disabled_.assign(result_.vertices, 1);
            for (auto index : indices_) disabled_[index] = 0;
            if (std::none_of(disabled_.begin(), disabled_.end(), [](auto disabled) { return disabled != 0; })) disabled_.clear();
        }
    } else if (changed_ || format.matrices) {
        std::vector<std::uint8_t> disabled;
        const auto result = convert_records(state, flat, memory, format, vertices_, &spans, disabled, changed_, true,
                                            &known_spans, &disabled_, changed_ & 1 ? &bounds_ : nullptr, result_.vertices,
                                            moving_.data(), cached_views.data(), have_view.data());
        behind_ |= (changed_ & 3) != 0;
        if (!result) result_ = result;
    }
    valid_ = bool(result_) && spans.viewed;
    if (!result_) return result_;
    for (unsigned i = 0; i < arrays_.size(); ++i) if (changed_ & (1u << i)) {
        auto& out = arrays_[i];
        const auto previous = out.span;
        out.span = spans.arrays[i];
        out.untrusted = false;
        if (out.span.first == out.span.end) { out.bytes.clear(); continue; }
        out.base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
        out.stride = state.cp(static_cast<std::uint8_t>(0xb0 + i)) & 255;
        const auto& view = get_view(i, out.base);
        if (!view.bytes.data || out.span.end > view.bytes.size) { valid_ = false; continue; }
        out.generation = memory.range_generation(view, out.base + out.span.first, out.span.end - out.span.first);
        // For a newly discovered range, a generation first obtained after
        // conversion cannot by itself prove the conversion read those bytes.
        const bool same_range = before[i].read && previous.first == out.span.first && previous.end == out.span.end;
        if (same_range && !std::memcmp(view.bytes.data + out.span.first, out.bytes.data(), out.bytes.size())) {
            out.generation = before[i].generation;
            continue;
        }
        out.bytes.assign(view.bytes.data + out.span.first, view.bytes.data + out.span.end);
        if (same_range || !out.generation || (!conversion_epoch &&
            (!view.generation || memory.array_view(out.base).generation != view.generation))) out.untrusted = true;
    }
    if (conversion_epoch && memory.write_epoch() != conversion_epoch)
        for (unsigned i = 0; i < arrays_.size(); ++i)
            if ((changed_ & (1u << i)) && arrays_[i].span.first != arrays_[i].span.end) arrays_[i].untrusted = true;
    return result_;
}

} // namespace starlet::gx
