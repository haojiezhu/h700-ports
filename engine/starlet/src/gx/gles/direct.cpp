#include "starlet/gx/sync_stats.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/gles/program_builder.hpp"
#include "starlet/gx/gles/program_cache.hpp"
#include "starlet/gx/gles/program_list.hpp"
#include "starlet/gx/line_point.hpp"
#include "starlet/gx/vertex.hpp"
#include "../normal_cursor.hpp"

#include <tuple>
#include <GLES3/gl32.h>
#ifndef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
#define GL_COMPRESSED_RGBA_ASTC_4x4_KHR 0x93B0
#endif
#ifndef GL_TEXTURE_ASTC_DECODE_PRECISION_EXT
#define GL_TEXTURE_ASTC_DECODE_PRECISION_EXT 0x8F69
#endif
#include <algorithm>
#include <limits>
#include <optional>
#include <array>
#include <atomic>
#include <cstddef>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace starlet::gx {
namespace {
// A block's stamp: its first eight bytes, unique per copy and block.
std::uint64_t stamp_word(std::uint64_t stamp, std::size_t block) { return stamp * 0x9e3779b97f4a7c15ull + block; }
// Up to 64 blocks spread over a copy, its first and last included: a game reusing the
// memory overwrites far more than that, and stamping every block of full-screen copies
// costs a cache miss per block on small CPUs.
template<class F> bool sampled_blocks(std::size_t blocks, F f) {
    const std::size_t step = std::max<std::size_t>(1, blocks / 63);
    for (std::size_t block = 0; block < blocks; block += step)
        if (!f(block)) return false;
    return !blocks || f(blocks - 1);
}
} // namespace
namespace {
// The stamp blocks of a copy's tile rows: block i of them is f's argument's block number.
template<class F> bool stamp_blocks(const GlesResidentCopy& c, F f) {
    if (!c.rows.count || c.rows.bytes >= c.rows.stride) return sampled_blocks(c.bytes / 32, f);
    const auto per_row = c.rows.bytes / 32, stride = c.rows.stride / 32;
    return sampled_blocks(c.rows.count * per_row, [&](std::size_t i) { return f(i / per_row * stride + i % per_row); });
}
} // namespace
void GlesResidentCopy::write_stamps() const {
    stamp_blocks(*this, [this](std::size_t block) {
        const auto word = stamp_word(stamp, block);
        std::memcpy(destination + block * 32, &word, sizeof word);
        return true;
    });
}
bool GlesResidentCopy::stamped(std::size_t block) const {
    const auto word = stamp_word(stamp, block);
    return std::memcmp(destination + block * 32, &word, sizeof word) == 0;
}
bool GlesResidentCopy::intact() const {
    if (expected)
        return each_owned([this](std::size_t from, std::size_t to) { return std::memcmp(destination + from, expected->data() + from, to - from) == 0; });
    return !stamp || stamp_blocks(*this, [this](std::size_t block) {
        return covers(block * 32, block * 32 + 32) || stamped(block);
    });
}
bool GlesResidentCopy::covers(std::size_t begin, std::size_t end) const {
    for (const auto& r : covered)
        if (r.first <= begin && end <= r.second) return true;
    return false;
}
bool GlesResidentCopy::cover(std::size_t begin, std::size_t end) {
    auto it = covered.begin();
    while (it != covered.end() && it->second < begin) ++it;
    while (it != covered.end() && it->first <= end) {
        begin = std::min(begin, it->first); end = std::max(end, it->second);
        it = covered.erase(it);
    }
    covered.insert(it, {begin, end});
    return each_owned([](std::size_t, std::size_t) { return false; });
}
bool GlesResidentCopy::owns(std::size_t begin, std::size_t end) const {
    return !each_owned([begin, end](std::size_t from, std::size_t to) { return !(from < end && begin < to); });
}
namespace {
// The array still holds its numbers in the encoding a span was converted from.
bool same_encoding(const MemoryArrayView& view, std::uint8_t native_unit, bool host_order) {
    return view.host_order == host_order && (host_order || view.native_unit == native_unit);
}
} // namespace
namespace {
// Uninitialized byte buffer backed by malloc/realloc/free: avoids both zero-fill
// on resize and libstdc++'s byte-by-byte construct() fallback on reallocation.
class RawBuffer {
public:
    RawBuffer() = default;
    ~RawBuffer() { std::free(data_); }
    RawBuffer(const RawBuffer&) = delete;
    RawBuffer& operator=(const RawBuffer&) = delete;
    RawBuffer(RawBuffer&& o) noexcept : data_(o.data_), size_(o.size_), cap_(o.cap_) {
        o.data_ = nullptr; o.size_ = o.cap_ = 0;
    }
    RawBuffer& operator=(RawBuffer&& o) noexcept {
        if (this != &o) {
            std::free(data_);
            data_ = o.data_; size_ = o.size_; cap_ = o.cap_;
            o.data_ = nullptr; o.size_ = o.cap_ = 0;
        }
        return *this;
    }
    std::uint8_t* data() noexcept { return data_; }
    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return cap_; }
    bool empty() const noexcept { return size_ == 0; }
    void clear() noexcept { size_ = 0; }
    void swap(RawBuffer& o) noexcept {
        std::swap(data_, o.data_); std::swap(size_, o.size_); std::swap(cap_, o.cap_);
    }
    void reserve(std::size_t n) {
        if (n <= cap_) return;
        std::size_t next = cap_ ? cap_ : 1024;
        while (next < n) next = next <= (std::size_t{1} << 20) ? next * 2 : next + (next >> 1);
        auto* p = static_cast<std::uint8_t*>(std::realloc(data_, next));
        if (!p) throw std::bad_alloc();
        data_ = p; cap_ = next;
    }
    void resize(std::size_t n) {
        if (n > cap_) reserve(n);
        size_ = n;
    }
private:
    std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0, cap_ = 0;
};
using UniformBytes = RawBuffer;
// Grow all of a pool's parallel arrays before publishing a new slot.
template<class T> void prepare_append(std::vector<T>& v) {
    static_assert(std::is_nothrow_move_constructible_v<T>);
    if (v.size() == v.capacity()) v.reserve(v.empty() ? 1 : v.size() * 2);
}
// Flat open-addressing hash multimap with linear probing and backward-shift deletion.
template<class Val, Val Empty = Val{}>
class FlatMultiMap {
public:
    struct Slot { std::uint64_t hash = 0; Val value = Empty; };
    void prepare_insert() {
        if (slots_.empty() || count_ + 1 >= (slots_.size() / 8) * 5)
            rehash(slots_.empty() ? 64 : slots_.size() * 2);
    }
    void emplace(std::uint64_t hash, Val value) {
        prepare_insert();
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = mix(hash) & mask;
        while (slots_[i].value != Empty) i = (i + 1) & mask;
        slots_[i] = {hash, value};
        ++count_;
    }
    template<class F> bool for_each(std::uint64_t hash, F&& f) const {
        if (slots_.empty()) return false;
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = mix(hash) & mask;
        while (slots_[i].value != Empty) {
            if (slots_[i].hash == hash && f(slots_[i].value)) return true;
            i = (i + 1) & mask;
        }
        return false;
    }
    bool erase_one(std::uint64_t hash, Val value) {
        if (slots_.empty()) return false;
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = mix(hash) & mask;
        while (slots_[i].value != Empty) {
            if (slots_[i].hash == hash && slots_[i].value == value) {
                remove_at(i);
                return true;
            }
            i = (i + 1) & mask;
        }
        return false;
    }
    void replace_one(std::uint64_t hash, Val old_val, Val new_val) {
        if (slots_.empty()) return;
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = mix(hash) & mask;
        while (slots_[i].value != Empty) {
            if (slots_[i].hash == hash && slots_[i].value == old_val) {
                slots_[i].value = new_val;
                return;
            }
            i = (i + 1) & mask;
        }
    }
    void clear() { slots_.clear(); count_ = 0; }
private:
    static std::size_t mix(std::uint64_t h) {
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdull;
        return static_cast<std::size_t>(h ^ (h >> 33));
    }
    void remove_at(std::size_t hole) {
        const std::size_t mask = slots_.size() - 1;
        std::size_t cur = (hole + 1) & mask;
        while (slots_[cur].value != Empty) {
            const std::size_t home = mix(slots_[cur].hash) & mask;
            if (((cur - home) & mask) >= ((cur - hole) & mask)) {
                slots_[hole] = slots_[cur];
                hole = cur;
            }
            cur = (cur + 1) & mask;
        }
        slots_[hole] = {};
        --count_;
    }
    void rehash(std::size_t cap) {
        std::vector<Slot> next(cap);
        const std::size_t mask = cap - 1;
        for (const auto& s : slots_) {
            if (s.value == Empty) continue;
            std::size_t i = mix(s.hash) & mask;
            while (next[i].value != Empty) i = (i + 1) & mask;
            next[i] = s;
        }
        slots_.swap(next);
    }
    std::vector<Slot> slots_;
    std::size_t count_ = 0;
};
void gl_check(const char* operation) {
    const auto error = glGetError();
    if (error != GL_NO_ERROR) throw std::runtime_error(std::string(operation) + ": GLES error " + std::to_string(error));
}
std::uint64_t hash_words(const std::vector<std::uint32_t>& words) {
    std::uint64_t h = 14695981039346656037ull;
    for (auto w : words) { h ^= w; h *= 1099511628211ull; }
    return h;
}
// Four independent multiply-rotate lanes; collisions only matter against the
// same key's previous content, so a 64-bit non-cryptographic mix suffices.
std::uint64_t hash_bytes(const std::uint8_t* p, std::size_t n) {
    constexpr std::uint64_t k = 0x9e3779b97f4a7c15ull;
    std::uint64_t a = n, b = k, c = ~k, d = n * k;
    auto rotate = [](std::uint64_t x, unsigned r) { return (x << r) | (x >> (64 - r)); };
    std::size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        std::uint64_t w[4]; std::memcpy(w, p + i, 32);
        a = rotate(a ^ w[0], 29) * k; b = rotate(b ^ w[1], 31) * k;
        c = rotate(c ^ w[2], 27) * k; d = rotate(d ^ w[3], 33) * k;
    }
    for (; i + 8 <= n; i += 8) {
        std::uint64_t w; std::memcpy(&w, p + i, 8);
        a = rotate(a ^ w, 29) * k;
    }
    if (i + 4 <= n) {
        std::uint32_t w; std::memcpy(&w, p + i, 4);
        a = rotate(a ^ w, 29) * k;
        i += 4;
    }
    for (; i < n; ++i) a = rotate(a ^ p[i], 7) * k;
    return rotate(a, 1) ^ rotate(b, 7) ^ rotate(c, 13) ^ rotate(d, 19) ^ (a * b) ^ (c + d);
}
struct Hash128 { std::uint64_t low, high; };
// Both filters share the same four lanes, so a change can be made up that neither sees: the bytes of a hit
// are compared once per period.
Hash128 hash_bytes128(const std::uint8_t* p, std::size_t n) {
    constexpr std::uint64_t k = 0x9e3779b97f4a7c15ull;
    std::uint64_t a = n, b = k, c = ~k, d = n * k;
    auto rotate = [](std::uint64_t x, unsigned r) { return (x << r) | (x >> (64 - r)); };
    std::size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        std::uint64_t w[4]; std::memcpy(w, p + i, 32);
        a = rotate(a ^ w[0], 29) * k; b = rotate(b ^ w[1], 31) * k;
        c = rotate(c ^ w[2], 27) * k; d = rotate(d ^ w[3], 33) * k;
    }
    for (; i + 8 <= n; i += 8) {
        std::uint64_t w; std::memcpy(&w, p + i, 8);
        a = rotate(a ^ w, 29) * k;
    }
    if (i + 4 <= n) {
        std::uint32_t w; std::memcpy(&w, p + i, 4);
        a = rotate(a ^ w, 29) * k;
        i += 4;
    }
    for (; i < n; ++i) a = rotate(a ^ p[i], 7) * k;
    const auto mix = [](std::uint64_t x) {
        x ^= x >> 32; x *= 0xd6e8feb86659fd93ull; x ^= x >> 32; x *= 0xd6e8feb86659fd93ull; return x ^ (x >> 32);
    };
    std::uint64_t high = mix(a);
    high = mix(high ^ b); high = mix(high ^ c); high = mix(high ^ d);
    return {rotate(a, 1) ^ rotate(b, 7) ^ rotate(c, 13) ^ rotate(d, 19) ^ (a * b) ^ (c + d), high};
}
inline void hash_word_step(std::uint64_t& h, std::uint64_t& g, std::uint32_t w) {
    h ^= w; h *= 1099511628211ull;
    g = (g ^ w) * 0xbf58476d1ce4e5b9ull; g ^= g >> 31;
}
template<class T> struct Cached {
    GLint location = -1;
    T value{};
    bool set = false;
    bool update(const T& next) {
        if (location < 0 || (set && !std::memcmp(value.data(), next.data(), sizeof(T)))) return false;
        value = next; set = true; return true;
    }
    bool update_active(const T& next) {
        if (set && !std::memcmp(value.data(), next.data(), sizeof(T))) return false;
        value = next; set = true; return true;
    }
};
GLenum wrap(TextureWrap value) {
    switch (value) {
    case TextureWrap::clamp: return GL_CLAMP_TO_EDGE;
    case TextureWrap::repeat: return GL_REPEAT;
    case TextureWrap::mirror: return GL_MIRRORED_REPEAT;
    }
    throw std::runtime_error("invalid admitted texture wrap");
}
GLenum min_filter(TextureMinFilter filter) {
    switch (filter) {
    case TextureMinFilter::nearest: return GL_NEAREST;
    case TextureMinFilter::nearest_mip_nearest: return GL_NEAREST_MIPMAP_NEAREST;
    case TextureMinFilter::nearest_mip_linear: return GL_NEAREST_MIPMAP_LINEAR;
    case TextureMinFilter::linear: return GL_LINEAR;
    case TextureMinFilter::linear_mip_nearest: return GL_LINEAR_MIPMAP_NEAREST;
    case TextureMinFilter::linear_mip_linear: return GL_LINEAR_MIPMAP_LINEAR;
    }
    throw std::runtime_error("invalid texture minification filter");
}
GLenum factor(unsigned value, bool source) {
    const GLenum factors[] = {GL_ZERO, GL_ONE, static_cast<GLenum>(source ? GL_DST_COLOR : GL_SRC_COLOR),
        static_cast<GLenum>(source ? GL_ONE_MINUS_DST_COLOR : GL_ONE_MINUS_SRC_COLOR), GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
        GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    if (value >= 8) throw std::runtime_error("invalid admitted blend factor");
    return factors[value];
}
// Byte-identical vertices yield identical attributes, so every triangle has zero area.
bool zero_area(const Draw& draw) {
    const auto n = draw.vertex_count;
    const bool valid = (draw.primitive == 0x80 && (n % 4 == 0 || n % 4 == 3)) || (draw.primitive == 0x90 && n % 3 == 0) ||
                       ((draw.primitive == 0x98 || draw.primitive == 0xa0) && n >= 3);
    if (!valid || n < 3 || !draw.layout.stride || draw.vertices.size != draw.layout.stride * n) return false;
    for (std::size_t i = 1; i < n; ++i)
        if (std::memcmp(draw.vertices.data, draw.vertices.data + i * draw.layout.stride, draw.layout.stride)) return false;
    return true;
}
// Fast 4-byte-stride vertex record hash for deduplication.
inline std::uint64_t hash_vertex_record(const std::uint8_t* p, std::size_t n) {
    std::uint64_t h = n * 0x9e3779b97f4a7c15ull;
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        std::uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xbf58476d1ce4e5b9ull;
    }
    if (i + 4 <= n) {
        std::uint32_t w;
        std::memcpy(&w, p + i, 4);
        h = (h ^ w) * 0xbf58476d1ce4e5b9ull;
        i += 4;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ (h >> 32);
}
// Byte-identical records shade to identical vertices: keeping one of each, in first-use
// order, lets the GPU reuse a shaded vertex wherever strips and fans repeat it.
void merge_identical_vertices(std::vector<std::uint8_t>& vertices, std::vector<std::uint32_t>& indices, std::size_t stride) {
    const std::size_t count = vertices.size() / stride;
    if (count < 2) return;
    struct Slot { std::uint32_t tag; std::uint32_t index; };
    thread_local std::vector<Slot> table;
    thread_local std::vector<std::uint32_t> remap;
    std::size_t cap = 64;
    while (cap * 10 < count * 16) cap <<= 1;
    if (table.size() < cap) table.resize(cap);
    std::memset(table.data(), 0xff, cap * sizeof(Slot));
    remap.resize(count);
    const std::size_t mask = cap - 1;
    auto* const vdata = vertices.data();
    auto* const slots = table.data();
    std::size_t kept = 0;
    for (std::size_t v = 0; v < count; ++v) {
        const auto* record = vdata + v * stride;
        const std::uint64_t hash = hash_vertex_record(record, stride);
        const std::uint32_t tag = static_cast<std::uint32_t>(hash >> 32);
        std::size_t pos = static_cast<std::size_t>(hash) & mask;
        std::uint32_t found = ~0u;
        for (;;) {
            const Slot s = slots[pos];
            if (s.index == ~0u) break;
            if (s.tag == tag && !std::memcmp(vdata + std::size_t{s.index} * stride, record, stride)) {
                found = s.index;
                break;
            }
            pos = (pos + 1) & mask;
        }
        if (found == ~0u) {
            found = static_cast<std::uint32_t>(kept);
            if (kept != v) std::memcpy(vdata + kept * stride, record, stride);
            slots[pos] = {tag, found};
            ++kept;
        }
        remap[v] = found;
    }
    if (kept == count) return;
    vertices.resize(kept * stride);
    for (auto& i : indices) i = remap[i];
}
std::size_t palette_bytes(TextureFormat format) {
    return format == TextureFormat::ci4 ? 32 : format == TextureFormat::ci8 ? 512 : format == TextureFormat::ci14x2 ? 32768 : 0;
}
}

struct GlesDirect::Impl {
    enum ActiveMisc : std::uint8_t {
        active_alpha = 1, active_z_bias = 2, active_const_alpha = 4, active_fog = 8,
        active_fog_color = 16, active_fog_center = 32, active_fog_table = 64, active_pixel = 128
    };
    struct Program {
        // Hot GL-thread fields packed into the first cache lines.
        GLuint name = 0;
        std::uint8_t maps = 0, biased_maps = 0, fog_flags = 0, vertex_materials = 0;
        std::uint8_t active_coords = 0, stage_count = 0;
        std::uint32_t raster_policy = 0, tex_topology_id = 0;
        bool fast = false, rgba6 = false, constant_alpha_used = false, has_indirect = false;
        bool has_z_texture = false, reads_matrices = false, reads_normal_matrix = false, batched_prog = false;
        bool uniform_chain_valid = false; // GL thread; a skipped record breaks its delta chain.
        std::uint8_t active_reg = 0, active_konst = 0, active_bias = 0, active_misc = 0;
        std::uint16_t active_scales = 0, active_image_sizes = 0;
        std::uint8_t active_indirect_scales = 0, active_indirect_rows = 0, active_sampler_lod = 0;
        std::array<std::uint32_t, 3> latch_mask{};
        // Hot uniform caches.
        Cached<std::array<std::uint8_t, 2>> alpha;
        Cached<std::array<float, 3>> constant_alpha;
        Cached<std::array<float, 4>> fog;
        Cached<std::array<float, 3>> fog_color;
        Cached<std::array<std::uint32_t, 1>> z_bias;
        std::array<Cached<TevSignedColor>, 4> registers{};
        std::array<Cached<TevColor>, 4> konst{};
        std::array<Cached<std::array<float, 2>>, 16> scales{};
        // Less frequent GL uniform caches.
        std::array<Cached<std::array<float, 1>>, 8> bias{};
        Cached<std::array<float, 1>> fog_center;
        Cached<std::array<float, 10>> fog_table;
        std::array<Cached<std::array<float, 2>>, 16> image_sizes{};
        std::array<Cached<std::array<float, 4>>, 4> indirect_scales{};
        std::array<Cached<std::array<std::int32_t, 4>>, 6> indirect_rows{};
        std::array<Cached<std::array<float, 4>>, 8> sampler_lod{};
        Cached<std::array<std::uint32_t, 4>> pixel;
        // Recording-thread and cold metadata.
        std::vector<std::uint32_t> words;
        std::uint64_t hash = 0;
        std::shared_ptr<const DirectProgram> plan;
        std::uint64_t used = 0, segment = 0;
        // Small draws of a batchable program use its batched variant; see draw_batched.
        bool batchable = false;
        Program* batched = nullptr;
        // A batched program's variants by their options (batched_options_mask).
        std::array<Program*, batched_options_mask + 1> variants{};
        // Resident draws that differ only in their position and normal matrix share one
        // instanced draw of this variant; see join_instances.
        bool instanceable = false;
        Program* instanced = nullptr;
        // GL thread: handed to the builder; the segment that last found it unbuilt; the driver
        // rejected it.
        bool requested = false, rejected = false;
        std::uint64_t unbuilt = 0;
        std::chrono::steady_clock::time_point requested_at{};
        // Recording thread: the segment that last queued it for warm-up.
        std::uint64_t warmed = 0;
        std::uint64_t uniform_record_segment = ~std::uint64_t{0};
        std::uint32_t uniform_record_state = 0;
    };
    using SourceBytes = std::shared_ptr<const std::vector<std::uint8_t>>;
    static bool same_bytes(const SourceBytes& a, const SourceBytes& b) {
        return a == b || (a && b && *a == *b);
    }
    struct TextureKey {
        std::uint32_t address = 0, levels = 0, palette = 0;
        std::uint64_t image = 0, palette_hash = 0;
        SourceBytes palette_data;
        TextureCmprModel model = TextureCmprModel::reject_unverified;
        bool operator==(const TextureKey& o) const {
            return address == o.address && image == o.image && levels == o.levels && palette == o.palette &&
                   palette_hash == o.palette_hash && model == o.model && same_bytes(palette_data, o.palette_data);
        }
    };
    static std::uint64_t hash_texture_key(const TextureKey& k) {
        constexpr std::uint64_t m = 0x9e3779b97f4a7c15ull;
        auto rot = [](std::uint64_t x, unsigned r) { return (x << r) | (x >> (64 - r)); };
        const std::uint64_t a = rot((std::uint64_t{k.address} | (std::uint64_t{k.levels} << 32)) ^ m, 29) * m;
        const std::uint64_t b = rot(k.image ^ ~m, 31) * m;
        const std::uint64_t c = rot((std::uint64_t{k.palette} | (static_cast<std::uint64_t>(k.model) << 32)) ^ (m * 3), 27) * m;
        const std::uint64_t d = rot(k.palette_hash ^ (m * 5), 33) * m;
        return rot(a, 1) ^ rot(b, 7) ^ rot(c, 13) ^ rot(d, 19) ^ (a * b) ^ (c + d);
    }
    struct TextureRange { std::uintptr_t begin = 0, end = 0; };
    struct PaletteHashSlot {
        std::size_t offset = 0, bytes = 0;
        std::uint64_t generation = 0, hash = 0;
        SourceBytes data;
    };
    struct Texture {
        TextureKey key;
        std::uint64_t key_hash = 0, content = 0, validated = 0, used = 0, segment = 0;
        GLuint name = 0;
        GlesTextureFormat format = GlesTextureFormat::rgba8;
        std::size_t bytes = 0, source_bytes = 0;
        const std::uint8_t* pointer = nullptr;
        const void* source_key = nullptr;
        std::uint64_t generation = 0, epoch = 0;
        std::uint64_t invalidation = 0;
        bool volatile_data = false;
        // Exact tiled bytes decoded into this texture. Changing large textures
        // also track page generations for incremental row comparisons.
        std::vector<std::uint8_t> shadow;
        bool row_updates = false;
        std::vector<std::uint64_t> pages;
        std::size_t page = 0;
    };
    struct Run { StreamFormat format; std::uint32_t base = 0, vertices = 0; };
    // Converted indexed geometry split into hot hit-path metadata and cold validation/packing data.
    struct SpanHot {
        std::uint32_t base = 0, first = 0, end = 0;
        std::uint64_t generation = 0;
        std::uint8_t native_unit = 0;
        bool host_order = false;
    };
    static constexpr unsigned inline_span_limit = 4;
    struct Cluster { std::uint32_t first, count; std::array<float, 6> box; std::uint32_t low, high; };
    struct GeometryHot {
        std::uint64_t hash = 0, hash2 = 0, key_hash = 0, key_hash2 = 0;
        std::uint64_t validated_epoch = 0, segment = 0, used = 0, inserted = 0;
        const void* fifo_pointer = nullptr;
        std::uint64_t fifo_generation = 0;
        GLuint buffer = 0;
        std::int32_t arena = -1, base_vertex = 0, pending_index = -1;
        std::uint32_t vertex_base = 0, vertex_count = 0, index_count = 0;
        std::uint32_t index_offset = 0, payload = 0, fifo_size = 0;
        StreamFormat format;
        bool short_indices = false, volatile_data = false, kept = false, retired = false, live = false;
        bool boxed = false, has_clusters = false;
        std::uint8_t phase = 0, span_count = 0;
        std::array<float, 6> box{};
        std::array<SpanHot, inline_span_limit> inline_spans{};
    };
    struct GeometryCold {
        std::vector<std::uint32_t> key;
        std::vector<std::uint8_t> fifo;
        std::vector<std::uint8_t> data;
        std::vector<std::vector<std::uint8_t>> span_bytes;
        std::vector<SpanHot> extra_spans;
        std::vector<Cluster> clusters;
        std::size_t bytes = 0;
    };
    // Mali drivers pay per draw for every live buffer object, and writing into a
    // buffer that submitted draws use makes them copy it whole. New geometry gets
    // its own buffer; settled entries are packed into a fresh exact-size arena.
    // Packed entries share one vertex array per arena and stream format and are
    // addressed by base vertex, keeping the number of driver objects small.
    struct Arena { GLuint buffer = 0; std::size_t capacity = 0, live = 0; };
    std::vector<Arena> arenas;
    std::vector<std::uint32_t> loose, pending_loose, retired_geometries;
    std::size_t loose_bytes = 0;
    // Draw identities whose sources changed after caching; they are streamed.
    std::unordered_map<std::uint64_t, std::uint8_t> unstable_geometry;
    std::vector<GeometryHot> geom_hot;
    std::vector<GeometryCold> geom_cold;
    std::vector<std::uint32_t> geom_free;
    std::size_t live_geometries = 0;
    std::unordered_set<std::uint32_t> volatile_bases;
    std::vector<std::uint8_t> geometry_vertices;
    std::vector<std::uint32_t> geometry_indices;
    FlatMultiMap<std::uint32_t, ~0u> geometry_index;
    static std::uint64_t source_key_hash(const void* pointer, std::uint64_t key, std::size_t size) {
        return (reinterpret_cast<std::uintptr_t>(pointer) * 0x9e3779b97f4a7c15ull) ^ key ^ (std::uint64_t{size} << 40);
    }
    struct SourceKey {
        const void* pointer; std::uint64_t key; std::size_t size;
        bool operator==(const SourceKey& o) const { return pointer == o.pointer && key == o.key && size == o.size; }
    };
    struct SourceKeyHash {
        std::size_t operator()(const SourceKey& k) const { return static_cast<std::size_t>(source_key_hash(k.pointer, k.key, k.size)); }
    };
    FlatMultiMap<std::uint32_t, ~0u> geometry_pointers;
    struct ConvertedGeometry {
        std::size_t bytes = 0;
        std::vector<std::uint32_t> key;
        std::vector<std::uint8_t> fifo;
        std::uint64_t generation = 0;
        StreamGeometry stream;
        std::int32_t page = -1;
        std::uint32_t static_offset = 0, index_offset = 0, payload = 0;
        std::uint64_t dynamic_segment = 0;
        std::uint32_t dynamic_offset = 0;
    };
    struct StreamPage {
        GLuint buffer = 0;
        std::size_t capacity = 0, live = 0;
        std::shared_ptr<std::vector<std::uint8_t>> data;
    };
    std::vector<StreamPage> stream_pages;
    std::int32_t open_stream_page = -1;
    UniformBytes dynamic_vertices;
    void seal_stream_page() {
        if (open_stream_page < 0) return;
        auto& page = stream_pages[open_stream_page];
        pending.push_back([buffer = page.buffer, data = std::move(page.data)] {
            sync_stats::Task timed("seg: stream page data");
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(data->size()), data->data(), GL_STATIC_DRAW);
        });
        open_stream_page = -1;
    }
    void release_stream(ConvertedGeometry& entry) {
        if (entry.page < 0) return;
        auto& page = stream_pages[entry.page];
        page.live -= entry.payload;
        if (!page.live) {
            if (open_stream_page == entry.page) seal_stream_page();
            retire_buffer(page.buffer);
            page = {};
        }
        entry.page = -1;
    }
    void trim_stream_pages() {
        std::size_t capacity = 0, live = 0, sparsest = stream_pages.size();
        for (std::size_t i = 0; i < stream_pages.size(); ++i) {
            const auto& page = stream_pages[i];
            if (!page.buffer) continue;
            capacity += page.capacity; live += page.live;
            if (static_cast<std::int32_t>(i) != open_stream_page && (sparsest == stream_pages.size() ||
                page.live * stream_pages[sparsest].capacity < stream_pages[sparsest].live * page.capacity)) sparsest = i;
        }
        if (sparsest == stream_pages.size() || capacity <= std::max<std::size_t>(16u << 20, live * 2 + (1u << 20))) return;
        for (auto& entry : converted_geometry) if (entry.second.page == static_cast<std::int32_t>(sparsest)) release_stream(entry.second);
    }
    std::unordered_map<SourceKey, ConvertedGeometry, SourceKeyHash> converted_geometry;
    std::size_t converted_bytes = 0;
    // Sources whose new entries are not reused in later frames, such as a model's list drawn
    // from vertex arrays the CPU rewrites at another address every frame, are streamed.
    // reused counts the later frames that drew the source's newest entry.
    struct SourceUse { std::uint64_t inserted = 0, hit = 0; std::uint8_t reused = 0, unreused = 0; };
    static constexpr unsigned reused_frames = 4;
    std::unordered_map<const void*, SourceUse> source_uses;
    // Payloads without a source identity, by content hash and the frame last seen. They are
    // cached once their content shows up again; vertices a port rewrites with new content for
    // each draw, such as Dusklight's grass, stream instead of being inserted every frame.
    std::unordered_map<std::uint64_t, std::uint64_t> sourceless_seen;
    std::uint64_t sourceless_pruned = 0;
    MemoryReader::SourceIdentity source; // The current draw's payload source (find_geometry_by_pointer).
    struct CpKeyCache {
        bool valid = false;
        std::uint64_t cp_rev = 0;
        std::uint8_t vat = 0, len = 0;
        std::array<std::uint32_t, 29> words{};
        std::uint64_t h1 = 0, h2 = 0;
    };
    std::array<CpKeyCache, 2> cp_key_cache{};
    bool geometry_key_bases = true;
    std::uint32_t geometry_key_hdr0 = 0, geometry_key_hdr1 = 0;
    bool geometry_key_has_matrices = false;
    std::array<std::uint32_t, 3> geometry_key_latches{};
    std::vector<std::uint32_t> geometry_key;
    std::uint64_t geometry_key_hash = 0, geometry_key_hash2 = 0, draw_hash2 = 0;
    StreamArraySpans spans;
    // Resident geometry as drawn: copied at record time, since packing moves entries
    // while earlier segments may still be executing.
    struct GeometryDraw {
        GLuint buffer = 0;
        StreamFormat format;
        std::int32_t base_vertex = 0;
        std::uint32_t index_offset = 0;
        bool short_indices = false;
        bool split = false;
        std::uint32_t static_offset = 0, dynamic_offset = 0;
        std::int32_t pending_index = -1;
    };
    // Mali-G31 r20p0 fetches wrong attributes for some draws whose split vertex bindings start
    // off this boundary.
    static constexpr std::size_t binding_alignment = 64;
    static std::size_t align_binding(std::size_t offset) { return (offset + binding_alignment - 1) & ~(binding_alignment - 1); }
    GeometryDraw stream_geometry(ConvertedGeometry& entry, const StreamFormat& format) {
        const auto& elements = entry.stream.indices();
        const auto count = entry.stream.moving().size() / format.moving_stride();
        const bool short_indices = count <= 65535;
        if (entry.page < 0 || (entry.stream.changed_columns() & ~3u)) {
            release_stream(entry);
            const auto& converted = entry.stream.vertices();
            const auto index_bytes = elements.size() * (short_indices ? 2 : 4);
            const auto payload = ((converted.size() + 3) & ~std::size_t{3}) + index_bytes;
            if (open_stream_page >= 0 && stream_pages[open_stream_page].capacity + payload > (1u << 20)) seal_stream_page();
            if (open_stream_page < 0) {
                std::size_t slot = 0;
                while (slot < stream_pages.size() && stream_pages[slot].buffer) ++slot;
                if (slot == stream_pages.size()) stream_pages.emplace_back();
                stream_pages[slot] = {take(Kind::buffer), 0, 0, std::make_shared<std::vector<std::uint8_t>>()};
                open_stream_page = static_cast<std::int32_t>(slot);
            }
            auto& page = stream_pages[open_stream_page];
            entry.page = open_stream_page;
            page.data->resize(align_binding(page.data->size()));
            entry.static_offset = static_cast<std::uint32_t>(page.data->size());
            page.data->insert(page.data->end(), converted.begin(), converted.end());
            page.data->resize((page.data->size() + 3) & ~std::size_t{3});
            entry.index_offset = static_cast<std::uint32_t>(page.data->size());
            page.data->resize(page.data->size() + index_bytes);
            if (short_indices) {
                for (std::size_t i = 0; i < elements.size(); ++i) {
                    const auto index = static_cast<std::uint16_t>(elements[i]);
                    std::memcpy(page.data->data() + entry.index_offset + i * 2, &index, 2);
                }
            } else std::memcpy(page.data->data() + entry.index_offset, elements.data(), index_bytes);
            entry.payload = static_cast<std::uint32_t>(payload);
            page.capacity = page.data->size(); page.live += payload;
            stats.static_stream_bytes += payload;
        }
        if (entry.dynamic_segment != segment || (entry.stream.changed_columns() & 3u)) {
            const auto& moving = entry.stream.moving();
            entry.dynamic_offset = static_cast<std::uint32_t>(align_binding(dynamic_vertices.size()));
            dynamic_vertices.resize(entry.dynamic_offset + moving.size());
            std::memcpy(dynamic_vertices.data() + entry.dynamic_offset, moving.data(), moving.size());
            entry.dynamic_segment = segment;
            stats.vertex_bytes += moving.size();
        }
        return {stream_pages[entry.page].buffer, format, 0, entry.index_offset, short_indices, true,
                entry.static_offset, entry.dynamic_offset};
    }
    // Offsets of a draw's GXMatrices, GXTransform and GXPost blocks in the segment's
    // uniforms; post is no_block for programs without GXPost.
    static constexpr std::uint32_t no_block = ~0u;
    struct Blocks {
        std::uint32_t matrices = 0, shared = 0, post = no_block;
        bool operator==(const Blocks& o) const { return matrices == o.matrices && shared == o.shared && post == o.post; }
        bool operator!=(const Blocks& o) const { return !(*this == o); }
    };
    struct TextureSet {
        std::array<GLuint, 8> textures{}, samplers{};
    };
    struct Record {
        Program* program = nullptr;
        std::uint32_t state = 0;
        std::uint32_t texture_set = 0;
        Blocks blocks;
        std::uint32_t run = 0, first = 0, count = 0, low = 0, high = 0;
        std::array<std::uint32_t, 3> latches{};
        GeometryDraw geometry;
        // Instanced records: instance count and the offset of their rows in the segment's uniforms.
        std::uint32_t instances = 0, instance_offset = 0;
        std::uint16_t uniform_changes = 0xffff;
        std::uint8_t texture_changes = 0xff;
        bool resident = false; // Draws geometry instead of the segment run.
        bool raster_changed = true;
        std::uint8_t flags = 0; // bit 0: strip, bit 1: split
    };
    struct StateGroups { std::uint64_t raster = 0, textures = 0, tev = 0; };
    struct DrawStateRecord {
        std::uint32_t raster = 0;
        const DirectTextureState* textures = nullptr;
        TevUniforms tev;
        StateGroups groups;
        bool expanded = false;
    };
    struct DrawStateView {
        const DirectRasterState& raster_state;
        const TevUniforms& tev;
        const decltype(DirectRasterState::raster)& raster;
        const decltype(DirectRasterState::pixel_controls)& pixel_controls;
        const decltype(DirectRasterState::alpha_write)& alpha_write;
        const decltype(DirectRasterState::constant_alpha)& constant_alpha;
        const decltype(DirectTextureState::coordinate_scale)& coordinate_scale;
        const decltype(DirectTextureState::image_size)& image_size;
        const decltype(DirectTextureState::indirect_scale)& indirect_scale;
        const decltype(DirectTextureState::sampler_lod)& sampler_lod;
        const decltype(DirectTextureState::indirect_rows)& indirect_rows;
        const decltype(DirectTextureState::textures)& textures;
        DrawStateView(const DirectRasterState& r, const DirectTextureState& t, const TevUniforms& v)
            : raster_state(r), tev(v), raster(r.raster), pixel_controls(r.pixel_controls), alpha_write(r.alpha_write), constant_alpha(r.constant_alpha), coordinate_scale(t.coordinate_scale), image_size(t.image_size), indirect_scale(t.indirect_scale), sampler_lod(t.sampler_lod), indirect_rows(t.indirect_rows), textures(t.textures) {}
    };
    // Everything one flush hands to the GL thread: GL work recorded since the last
    // flush runs first, then the draws, then deletions of objects they used.
    // Sources reported unchanged are still compared in full every 64th frame, staggered
    // per entry, against writes that bypass the report.
    static constexpr unsigned full_check_period = 63;
    struct Segment {
        std::vector<std::function<void()>> before, after;
        std::vector<Program*> warm;
        std::vector<Record> records;
        std::vector<TextureSet> texture_sets;
        std::vector<DrawStateRecord> states;
        std::vector<DirectRasterState> raster_states;
        std::vector<std::unique_ptr<const DirectTextureState>> retired_texture_states;
        std::vector<Run> runs;
        std::vector<std::uint8_t> vertices;
        UniformBytes dynamic_vertices;
        UniformBytes uniforms;
        std::shared_ptr<UniformBytes> upload_bytes;
        std::vector<std::uint32_t> indices;
        std::uint64_t state_serial = 0;
        bool drop = false, has_strip_or_split = false, uses_depth = false, all_fast = true;
        std::optional<StripTile> tile;
    };
    std::uint64_t rendered_flushes = 0;
    std::vector<std::function<void()>> pending, retiring;
    std::vector<Program*> warming;
    // Executed segments return here with their storage kept for the next flush.
    std::mutex spare_mutex;
    std::vector<std::shared_ptr<Segment>> spare_segments;
    std::vector<std::shared_ptr<UniformBytes>> spare_uploads;
    std::shared_ptr<UniformBytes> upload_bytes = std::make_shared<UniformBytes>();
    // GL names generated on the GL thread ahead of use; recording takes them so
    // records can name objects whose creation is still queued.
    struct NamePool {
        std::mutex mutex;
        std::vector<GLuint> textures, buffers, samplers, framebuffers;
        bool refilling = false;
    } names;
    enum class Kind { texture, buffer, sampler, framebuffer };

    GlesDirectLimits limits;
    FramebufferFetch fetch;
    Target target;
    GlesDirectStats stats;
    // GL-thread totals, published together under spare_mutex at segment return.
    struct { std::uint64_t submissions = 0, segments = 0, strip_tiles = 0, dropped = 0; } completed;
    std::vector<std::unique_ptr<Program>> programs;
    std::vector<std::array<std::uint32_t, 21>> tex_topologies;
    // GL thread.
    std::unique_ptr<GlesProgramCache> program_cache, internal_cache;
    // Declared after the cache it fills, so it stops first.
    std::unique_ptr<GlesProgramBuilder> builder;
    std::unique_ptr<ProgramList> program_list; // GL thread.
    std::atomic<std::uint64_t> link_us{0}, unready_draws{0};
    std::array<std::atomic<std::uint64_t>, 5> program_waits{};
    std::atomic<std::uint64_t> program_wait_max_ms{0}, fallback_links{0}, fallback_link_max_ms{0};
    std::chrono::steady_clock::time_point last_fallback{}; // GL thread: end of its last link of an unready program.
    std::uint64_t gl_segments = 0; // GL thread.
    std::atomic<std::uint64_t> rejected_programs{0};
    FlatMultiMap<Program*, nullptr> program_index;
    // The programs of register states, by direct_program_key: many states share a program (canonical_program_words).
    struct ProgramAlias { std::vector<std::uint32_t> words; Program* program; };
    static constexpr std::size_t max_program_aliases = 8192;
    std::unordered_multimap<std::uint64_t, ProgramAlias> program_aliases;
    std::vector<Texture> textures;
    std::vector<TextureRange> texture_ranges;
    std::uintptr_t tex_range_min = ~std::uintptr_t{0}, tex_range_max = 0;
    std::uint32_t tex_null_pointers = 0;
    bool tex_bounds_dirty = false;
    FlatMultiMap<std::uint32_t, ~0u> texture_index;
    std::array<PaletteHashSlot, 32> palette_hash_cache{};
    std::vector<std::pair<std::uint32_t, GLuint>> samplers;
    std::map<std::uint32_t, GlesResidentCopy> copies;
    // Older copies whose bytes newer ones overlap, oldest first. The bytes each writes and no
    // newer copy covers are disjoint from each other's and from those of every copy in copies.
    std::vector<GlesResidentCopy> shadowed;
    std::uint64_t stamps = 0, serials = 0;
    // The most bytes a copy in copies spans: copies starting this far before an address can reach it.
    std::size_t widest = 0;
    // The bytes copies and shadowed hold, as [begin, end) addresses, for resident_in on other
    // threads: each copy's destination and each shadowed copy's uncovered ranges. Up to
    // inline_ranges of them are also kept in atomics under a sequence count (odd while being
    // written), so transfers check them without a lock; more are read under the mutex.
    static constexpr std::size_t inline_ranges = 32;
    mutable std::mutex published_mutex;
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> published;
    std::atomic<std::uint64_t> published_sequence{0};
    std::atomic<std::size_t> published_count{0};
    std::array<std::atomic<std::uintptr_t>, 2 * inline_ranges> published_inline{};
    // Copy targets are reused only once the GPU has retired their last frame of use:
    // rendering into a texture that pending draws still sample makes the driver wait.
    struct SpareTarget { int width, height; GLuint texture, framebuffer; std::uint64_t frame; };
    std::vector<SpareTarget> spare_targets;
    std::size_t spare_bytes = 0;
    // Textures made on the GPU from a resident copy, for lookups the copy cannot serve itself:
    // its top-left part (crop), its rows plus memory rows below (extend), its I4/I8 values
    // through a CI palette (palette, with key the palette's hash and the palette texture), or
    // memory with copies over it (compose, with token the lookup's address and key its sources).
    enum class CropKind : std::uint8_t { crop, extend, palette, compose };
    // A copy the current lookup composes from; see composable().
    struct Placed {
        std::uint64_t serial; GLuint texture; int left, top, width, height;
        bool covers(int x, int y, int w, int h) const { return left <= x && top <= y && x + w <= left + width && y + h <= top + height; }
    };
    struct Crop {
        std::uint32_t token; unsigned width, height; GLuint texture, framebuffer;
        std::uint64_t key = 0; CropKind kind = CropKind::crop; GLuint palette = 0;
        std::uint64_t used = 0; // The frame a compose texture was last looked up.
        // For a compose texture: the segment that sampled it last, and what it holds.
        std::uint64_t segment = 0, content = 0; GLuint base = 0; std::vector<Placed> placed;
        SourceBytes source_bytes{};
    };
    std::vector<Placed> composing;
    std::vector<Crop> crops;
    std::vector<std::uint8_t> vertices, scratch, row_rgba;
    std::vector<std::uint64_t> page_generations;
    std::uint64_t content_changes = 0;   // names each full upload or row change
    UniformBytes uniforms;
    // Bytes the bound GXMatrices ranges reach: a packed block is bound at its declared size
    // over whatever follows it, so the segment's uniforms are padded to this on flush.
    std::size_t uniform_reach = 0;
    // The draw's GXMatrices rows, packed (pack_matrix_rows) or in the full form.
    std::array<TransformVector, transform_matrix_rows> draw_rows{};
    unsigned draw_row_count = 0;
    // GXTransform and GXPost as last appended (its other fields unused); a draw's blocks start
    // as copies of them, so lanes its program does not read never differ.
    // Each builder leaves its own built and retained fields equal.
    TransformUniforms shared_block{}, built_block{};
    struct { bool valid = false; std::uint64_t segment = 0; unsigned count = 0; std::uint32_t offset = 0; } last_matrices;
    struct { bool valid = false; std::uint64_t segment = 0, registers = 0, lights = 0, latch = 0; const Program* program = nullptr;
             std::uint32_t offset = 0; } last_shared;
    struct { bool valid = false; std::uint64_t segment = 0, lights = 0, rows = 0; std::uint32_t offset = 0; } last_post;
    std::vector<std::uint32_t> indices, words;
    std::vector<Record> records;
    std::vector<TextureSet> texture_sets;
    std::vector<DrawStateRecord> states;
    std::vector<DirectRasterState> raster_states;
    // Texture state plans evicted while recorded draws may still point at them.
    std::vector<std::unique_ptr<const DirectTextureState>> retired_texture_states;
    std::uint32_t intern_texture_set(const std::array<GLuint, 8>& tex, const std::array<GLuint, 8>& samp) {
        if (!texture_sets.empty() && texture_sets.back().textures == tex && texture_sets.back().samplers == samp)
            return static_cast<std::uint32_t>(texture_sets.size() - 1);
        const auto idx = static_cast<std::uint32_t>(texture_sets.size());
        texture_sets.push_back({tex, samp});
        return idx;
    }
    DrawStateView state_view(std::uint32_t index) const {
        const auto& entry = states[index];
        return {raster_states[entry.raster], *entry.textures, entry.tev};
    }
    struct SnapshotSlot { std::uint64_t segment = 0, group = 0; std::uint32_t index = 0; bool expanded = false; };
    std::array<SnapshotSlot, 512> raster_snapshots;
    std::uint32_t snapshot_raster(std::uint64_t id, const DirectRasterState& value, bool expanded) {
        auto& slot = raster_snapshots[(id ^ (expanded ? (std::uint64_t{1} << 63) : 0)) % raster_snapshots.size()];
        if (slot.segment == segment && slot.group == id && slot.expanded == expanded) return slot.index;
        const auto index = static_cast<std::uint32_t>(raster_states.size());
        raster_states.push_back(value);
        if (expanded) raster_states.back().raster.cull = 0;
        ++stats.raster_snapshots;
        stats.state_snapshot_bytes += sizeof(DirectRasterState);
        slot = {segment, id, index, expanded};
        return index;
    }
    std::uint64_t next_state_group = 1;
    std::vector<Run> runs;
    struct RasterPlanSlot {
        std::uint64_t hash = 0, id = 0;
        std::array<std::uint32_t, 32> words{};
        DirectRasterState result{};
    };
    std::array<RasterPlanSlot, 256> raster_plans{};
    struct {
        std::uint64_t rev = ~std::uint64_t{0}, id = 0;
        std::uint32_t policy = 0;
        const DirectRasterState* result = nullptr;
    } last_raster;
    struct TexturePlanSlot {
        std::uint64_t hash = 0, id = 0, used = 0;
        TextureCmprModel cmpr{};
        std::uint16_t count = 0;
        std::array<std::uint32_t, 28> inline_words{};
        std::vector<std::uint32_t> extra_words;
        std::unique_ptr<DirectTextureState> result;
        bool matches(const std::uint32_t* w, std::uint16_t n) const {
            if (count != n) return false;
            if (n <= inline_words.size()) return !std::memcmp(inline_words.data(), w, n * sizeof(std::uint32_t));
            return extra_words.size() == n && !std::memcmp(extra_words.data(), w, n * sizeof(std::uint32_t));
        }
        void store_words(const std::uint32_t* w, std::uint16_t n) {
            count = n;
            if (n <= inline_words.size()) {
                std::memcpy(inline_words.data(), w, n * sizeof(std::uint32_t));
                extra_words.clear();
            } else {
                extra_words.assign(w, w + n);
            }
        }
    };
    std::array<std::array<TexturePlanSlot, 2>, 256> texture_plans{};
    struct {
        std::uint64_t tex_rev = ~std::uint64_t{0}, ind_rev = ~std::uint64_t{0}, id = 0;
        std::uint32_t topology_id = 0;
        TextureCmprModel cmpr{};
        const DirectTextureState* result = nullptr;
    } last_tex_plan;
    struct {
        bool valid = false;
        std::uint64_t color_rev = 0, other_rev = 0, non_reg_hash = 0;
        TevUniforms tev{};
    } last_tev;
    const TevUniforms& cached_tev(const State& state) {
        if (last_tev.valid && last_tev.color_rev == state.tev_color_revision() &&
            last_tev.other_rev == state.tev_other_revision())
            return last_tev.tev;
        last_tev.tev = capture_tev_uniforms(state);
        last_tev.color_rev = state.tev_color_revision();
        last_tev.other_rev = state.tev_other_revision();
        last_tev.valid = true;
        std::uint64_t h = 14695981039346656037ull;
        for (const auto& k : last_tev.tev.konst) {
            std::uint32_t w;
            std::memcpy(&w, k.data(), 4);
            h = (h ^ w) * 0x100000001b3ull;
        }
        const std::uint32_t alpha_w = std::uint32_t{last_tev.tev.alpha_reference[0]} |
                                      (std::uint32_t{last_tev.tev.alpha_reference[1]} << 8);
        h = (h ^ alpha_w) * 0x100000001b3ull;
        h = (h ^ last_tev.tev.z_texture_bias) * 0x100000001b3ull;
        last_tev.non_reg_hash = h;
        return last_tev.tev;
    }
    struct StateCacheEntry {
        bool valid = false, batched = false, expanded = false;
        TextureCmprModel cmpr{};
        std::uint64_t raster_id = 0, tex_id = 0, tev_non_reg_hash = 0, tex_bp_hash = 0;
        std::uint64_t segment = 0, used = 0, tev_group = 0;
        std::array<TevColor, 4> konst{};
        std::array<std::uint8_t, 2> alpha_reference{};
        std::uint32_t z_texture_bias = 0;
        std::array<TevSignedColor, 4> regular_tev{};
        std::uint32_t index = 0;
    };
    std::array<std::array<StateCacheEntry, 2>, 128> state_cache{};
    DrawStatus resolve_raster(const State& state, const Program& program, const DirectRasterState*& out, std::uint64_t& id) {
        const auto rev = state.raster_revision();
        if (last_raster.result && last_raster.rev == rev && last_raster.policy == program.raster_policy) {
            out = last_raster.result;
            id = last_raster.id;
            ++stats.raster_plan_hits;
            return {};
        }
        std::array<std::uint32_t, 32> raster{};
        unsigned n = 0;
        for (unsigned i = 0; i < 6; ++i) raster[n++] = state.xf(0x101a + i);
        for (auto address : {0, 0x20, 0x21, 0x22, 0x40, 0x41, 0x42, 0x43, 0x44, 0x59, 0x68})
            raster[n++] = state.bp(address) & (address == 0 ? 0x8c300u : address == 0x22 ? 1u << 22 :
                                               address == 0x44 ? 3u : address == 0x68 ? 1u : 0xffffffu);
        for (unsigned i = 0xe8; i <= 0xf2; ++i) raster[n++] = state.bp(i);
        raster[n++] = state.bp(0xf4); raster[n++] = state.bp(0xf5); raster[n++] = state.efb().height;
        raster[n++] = program.raster_policy;
        std::uint64_t hash = 0;
        for (auto w : raster) hash = (hash ^ w) * 0x100000001b3ull;
        auto& entry = raster_plans[hash & (raster_plans.size() - 1)];
        if (entry.id && entry.hash == hash && entry.words == raster) {
            ++stats.raster_plan_hits;
            out = &entry.result;
            id = entry.id;
            last_raster = {rev, entry.id, program.raster_policy, out};
            return {};
        }
        DirectRasterState built{};
        const auto status = plan_direct_raster(state, *program.plan, built, limits.guard_band, limits.fractional_viewport);
        if (!status) return status;
        if (last_raster.result == &entry.result) last_raster.result = nullptr;
        entry.hash = hash;
        entry.words = raster;
        entry.result = built;
        id = entry.id = next_state_group++;
        out = &entry.result;
        last_raster = {rev, id, program.raster_policy, out};
        return {};
    }
    DrawStatus resolve_textures(const State& state, const Program& program, TextureCmprModel cmpr,
                                const DirectTextureState*& out, std::uint64_t& id) {
        const auto tex_rev = state.texture_state_revision();
        const auto ind_rev = program.has_indirect ? state.indirect_matrix_revision() : 0;
        if (last_tex_plan.result && last_tex_plan.tex_rev == tex_rev &&
            (!program.has_indirect || last_tex_plan.ind_rev == ind_rev) &&
            last_tex_plan.topology_id == program.tex_topology_id && last_tex_plan.cmpr == cmpr) {
            out = last_tex_plan.result;
            id = last_tex_plan.id;
            ++stats.texture_plan_hits;
            return {};
        }
        std::uint32_t words[132];
        std::uint16_t n = 0;
        words[n++] = program.tex_topology_id;
        if (program.has_indirect) {
            words[n++] = state.bp(0) & 0x70000;
            for (unsigned i = 6; i < 0xf; ++i) words[n++] = state.bp(static_cast<std::uint8_t>(i));
            for (unsigned i = 0; i < program.stage_count; ++i) words[n++] = state.bp(static_cast<std::uint8_t>(0x10 + i));
            for (unsigned i = 0x25; i <= 0x27; ++i) words[n++] = state.bp(static_cast<std::uint8_t>(i));
        }
        for (unsigned m = program.active_coords; m; m &= m - 1) {
            const unsigned c = __builtin_ctz(m);
            words[n++] = state.bp(static_cast<std::uint8_t>(0x30 + c * 2));
            words[n++] = state.bp(static_cast<std::uint8_t>(0x31 + c * 2));
        }
        for (unsigned m = program.maps; m; m &= m - 1) {
            const unsigned map = __builtin_ctz(m);
            const unsigned base = (map < 4 ? 0x80u : 0xa0u) + (map & 3u);
            for (unsigned r = 0; r < 28; r += 4) words[n++] = state.bp(static_cast<std::uint8_t>(base + r));
            const auto extent = state.texture_extent(static_cast<std::uint8_t>(map));
            words[n++] = extent.width | (std::uint32_t{extent.height} << 16);
        }
        std::uint64_t hash = 0;
        for (std::uint16_t i = 0; i < n; ++i) hash = (hash ^ words[i]) * 0x100000001b3ull;
        auto& ways = texture_plans[hash & (texture_plans.size() - 1)];
        const auto match = [&](const TexturePlanSlot& s) {
            return s.result && s.hash == hash && s.cmpr == cmpr && s.matches(words, n);
        };
        if (match(ways[0]) || match(ways[1])) {
            auto& hit = match(ways[0]) ? ways[0] : ways[1];
            hit.used = ++sequence;
            ++stats.texture_plan_hits;
            out = hit.result.get();
            id = hit.id;
            last_tex_plan = {tex_rev, ind_rev, id, program.tex_topology_id, cmpr, out};
            return {};
        }
        auto built = std::make_unique<DirectTextureState>();
        const auto status = plan_direct_textures(state, *program.plan, cmpr, *built);
        if (!status) return status;
        auto& victim = !ways[0].result ? ways[0] : !ways[1].result ? ways[1] : (ways[0].used < ways[1].used ? ways[0] : ways[1]);
        if (victim.result) {
            if (last_tex_plan.result == victim.result.get()) last_tex_plan.result = nullptr;
            retired_texture_states.push_back(std::move(victim.result));
        }
        victim.hash = hash;
        victim.cmpr = cmpr;
        victim.store_words(words, n);
        victim.result = std::move(built);
        victim.used = ++sequence;
        id = victim.id = next_state_group++;
        out = victim.result.get();
        last_tex_plan = {tex_rev, ind_rev, id, program.tex_topology_id, cmpr, out};
        return {};
    }
    DrawStatus plan_state(const State& state, const Program& program, TextureCmprModel cmpr, std::uint32_t& index,
                          bool expanded = false) {
        const DirectRasterState* raster_ptr = nullptr;
        std::uint64_t raster_id = 0;
        auto status = resolve_raster(state, program, raster_ptr, raster_id);
        if (!status) return status;
        const DirectTextureState* tex_ptr = nullptr;
        std::uint64_t tex_id = 0;
        status = resolve_textures(state, program, cmpr, tex_ptr, tex_id);
        if (!status) return status;
        const auto& tev = cached_tev(state);
        const auto tev_hash = last_tev.non_reg_hash;
        const auto tex_bp_hash = state.texture_bp_hash();
        const std::uint64_t key_hash = ((raster_id * 0x9e3779b97f4a7c15ull) ^ (tex_id * 0xbf58476d1ce4e5b9ull) ^
                                        tev_hash ^ tex_bp_hash ^ (static_cast<std::uint64_t>(cmpr) << 1) ^ program.batched_prog);
        auto& ways = state_cache[(key_hash ^ (key_hash >> 16)) & (state_cache.size() - 1)];
        const auto holds = [&](const StateCacheEntry& s) {
            return s.valid && s.raster_id == raster_id && s.tex_id == tex_id && s.tev_non_reg_hash == tev_hash &&
                   s.tex_bp_hash == tex_bp_hash && s.cmpr == cmpr && s.batched == program.batched_prog &&
                   s.konst == tev.konst && s.alpha_reference == tev.alpha_reference && s.z_texture_bias == tev.z_texture_bias;
        };
        const bool hit0 = holds(ways[0]), hit1 = !hit0 && holds(ways[1]);
        auto& cached = ways[hit0 ? 0 : hit1 ? 1 : (ways[0].used > ways[1].used ? 1 : 0)];
        cached.used = ++sequence;
        if (hit0 || hit1) {
            ++stats.state_hits;
            const bool same_regular = program.batched_prog || cached.regular_tev == tev.registers;
            if (cached.segment == segment && cached.expanded == expanded && same_regular) {
                index = cached.index;
                ++stats.state_reuses;
                return {};
            }
            if (!same_regular) {
                cached.regular_tev = tev.registers;
                cached.tev_group = next_state_group++;
            }
        } else {
            ++stats.state_misses;
            cached.valid = true;
            cached.batched = program.batched_prog;
            cached.cmpr = cmpr;
            cached.raster_id = raster_id;
            cached.tex_id = tex_id;
            cached.tev_non_reg_hash = tev_hash;
            cached.tex_bp_hash = tex_bp_hash;
            cached.konst = tev.konst;
            cached.alpha_reference = tev.alpha_reference;
            cached.z_texture_bias = tev.z_texture_bias;
            cached.regular_tev = tev.registers;
            cached.tev_group = next_state_group++;
        }
        index = static_cast<std::uint32_t>(states.size());
        const auto raster_idx = snapshot_raster(raster_id, *raster_ptr, expanded);
        states.push_back({raster_idx, tex_ptr, tev, {raster_id, tex_id, cached.tev_group}, expanded});
        stats.state_snapshot_bytes += sizeof(DrawStateRecord);
        ++stats.state_plans;
        cached.segment = segment;
        cached.index = index;
        cached.expanded = expanded;
        return {};
    }
    std::uint64_t segment = 1, frame = 1, sequence = 0;
    // The last frame in which every texture was found in use.
    std::uint64_t textures_in_use = 0;
    std::uint64_t texture_epoch = 0;
    struct { bool valid = false; std::uint64_t prog = 0, cp = 0; std::uint32_t registers = 0; std::uint8_t vat = 0;
             Program* program = nullptr; std::uint8_t latch = 0; } last_program;
    struct { bool valid = false; std::uint64_t tev = 0, prog = 0; std::uint32_t word = 0; } last_registers;
    struct {
        bool valid = false;
        std::uint64_t raster_rev = 0, tex_rev = 0, ind_rev = 0, tev_color_rev = 0, tev_other_rev = 0, segment = 0;
        const Program* program = nullptr;
        std::uint32_t index = 0;
        TextureCmprModel cmpr{};
        bool expanded = false;
    } last_state;
    bool last_state_matches(const State& state, const Program& p, TextureCmprModel cmpr, bool expanded) const {
        return last_state.valid && last_state.segment == segment && last_state.program == &p &&
               last_state.cmpr == cmpr && last_state.expanded == expanded &&
               last_state.raster_rev == state.raster_revision() &&
               last_state.tex_rev == state.texture_state_revision() &&
               (!p.has_indirect || last_state.ind_rev == state.indirect_matrix_revision()) &&
               last_state.tev_other_rev == state.tev_other_revision() &&
               (p.batched_prog || last_state.tev_color_rev == state.tev_color_revision());
    }
    void set_last_state(const State& state, const Program& p, std::uint32_t index, TextureCmprModel cmpr, bool expanded) {
        last_state = {true, state.raster_revision(), state.texture_state_revision(),
                      state.indirect_matrix_revision(), state.tev_color_revision(), state.tev_other_revision(),
                      segment, &p, index, cmpr, expanded};
    }
    struct { bool valid = false; std::uint64_t memory = 0, registers = 0, indices = 0, segment = 0, latch = 0; const Program* program = nullptr;
             bool full = false; Blocks blocks; std::array<std::uint32_t, 3> latches{}; } last_uniform;
    // The XF's latched normal, binormal and tangent: components held (0, 3 or 9), values and
    // a revision that changes with them.
    std::uint8_t latch_components = 0;
    std::array<float, 9> latch{};
    std::uint64_t latch_revision = 0;
    // Raw bytes captured since the last decode; only draws that read the latch convert them.
    LatchedNormal pending_latch;
    bool latch_pending = false;
    void resolve_latch() {
        if (!latch_pending) return;
        latch_pending = false;
        auto vectors = latch;
        decode_normal(pending_latch, vectors);
        if (vectors != latch) { latch = vectors; ++latch_revision; }
    }
    struct {
        bool valid = false;
        std::uint64_t tex_rev = 0, segment = 0, frame = 0;
        const Program* program = nullptr;
        std::uint32_t texture_set = 0;
        std::array<GLuint, 8> textures{}, samplers{};
        TextureCmprModel cmpr{};
    } last_textures;
    struct {
        bool valid = false;
        std::uint64_t segment = 0, frame = 0;
        const Program* program = nullptr;
        std::uint32_t state = 0, texture_set = 0;
        std::array<GLuint, 8> textures{}, samplers{};
        bool expanded = false;
        std::uint32_t options = 0;
        std::uint64_t tex_rev = 0;
    } batch;
    struct SegmentTracker {
        std::uint32_t prev_state = ~0u;
        std::array<GLuint, 8> bound_tex{}, bound_samp{};
        std::uint8_t bound_mask = 0;
        bool has_strip_or_split = false, uses_depth = false, all_fast = true;
        std::uint64_t back_prev_prog_seg = ~std::uint64_t{0};
        std::uint32_t back_prev_prog_state = 0;
    } seg_track;
    std::uint32_t append_block(const void* data, std::size_t bytes, std::size_t declared) {
        const auto offset = (uniforms.size() + uniform_alignment - 1) / uniform_alignment * uniform_alignment;
        uniforms.resize(offset + bytes);
        std::memcpy(uniforms.data() + offset, data, bytes);
        uniform_reach = std::max(uniform_reach, offset + declared);
        return static_cast<std::uint32_t>(offset);
    }
    // The rows a draw with the XF's matrix indices reads, packed: its position matrix (unless
    // batched, which transforms positions on the CPU), its normal matrix when read, then each
    // texgen's rows, shared by texgens of the same rows. latches name the packed rows.
    void pack_matrix_rows(const State& state, const TransformPipeline& t, bool batched, std::array<std::uint32_t, 3>& latches) {
        const auto* xf = state.xf_data();
        unsigned n = 0;
        latches = {};
        if (!batched) {
            const unsigned pn = state.matrix_index(0);
            std::memcpy(draw_rows[0].data(), xf + pn * 4, 48);
            n = 3;
            if (transform_reads_normal_matrix(t)) {
                latches[0] = 3u << 24;
                for (unsigned k = 0; k < 3; ++k, ++n) {
                    std::memcpy(draw_rows[n].data(), xf + 0x400 + (pn % 32 + k) * 3, 12);
                    draw_rows[n][3] = 0.0f;
                }
            }
        }
        std::array<std::uint8_t, 8> base{}, rows{};
        for (unsigned i = 0; i < t.texgen_count; ++i) {
            if (t.texgens[i].type != 0) continue;
            const unsigned row = state.matrix_index(static_cast<std::uint8_t>(1 + i)), count = t.texgens[i].projected ? 3 : 2;
            rows[i] = static_cast<std::uint8_t>(count);
            base[i] = static_cast<std::uint8_t>(n);
            for (unsigned j = 0; j < i; ++j)
                if (rows[j] >= count && state.matrix_index(static_cast<std::uint8_t>(1 + j)) == row) { base[i] = base[j]; break; }
            if (base[i] == n) { std::memcpy(draw_rows[n].data(), xf + row * 4, count * 16); n += count; }
            latches[(i + 1) / 3] |= std::uint32_t{base[i]} << ((i + 1) % 3 * 8);
        }
        draw_row_count = n;
    }
    // The full form, for vertices that carry their own matrix indices.
    void full_matrix_rows(const State& state) {
        const auto* xf = state.xf_data();
        std::memcpy(draw_rows.data(), xf, 64 * 16);
        for (unsigned i = 0; i < 32; ++i) { std::memcpy(draw_rows[64 + i].data(), xf + 0x400 + i * 3, 12); draw_rows[64 + i][3] = 0.0f; }
        draw_row_count = transform_matrix_rows;
    }
    // The draw's rows as a GXMatrices block, the previous block when equal. A draw without
    // rows binds offset 0, inside the padded uniforms.
    std::uint32_t matrix_block() {
        if (!draw_row_count) { uniform_reach = std::max(uniform_reach, transform_matrix_bytes); return 0; }
        const std::size_t bytes = std::size_t{draw_row_count} * 16;
        if (last_matrices.valid && last_matrices.segment == segment && last_matrices.count == draw_row_count &&
            !std::memcmp(uniforms.data() + last_matrices.offset, draw_rows.data(), bytes))
            return last_matrices.offset;
        const auto offset = append_block(draw_rows.data(), bytes, transform_matrix_bytes);
        last_matrices = {true, segment, draw_row_count, offset};
        ++stats.uniform_blocks;
        return offset;
    }
    // GXTransform with what the program reads; appended only when that differs from the last.
    std::uint32_t shared_offset(const State& state, const Program& p, std::uint64_t latch_used) {
        if (last_shared.valid && last_shared.segment == segment && last_shared.program == &p &&
            last_shared.registers == state.xf_shared_revision() && last_shared.lights == state.xf_post_light_revision() &&
            last_shared.latch == latch_used)
            return last_shared.offset;
        auto* built = reinterpret_cast<std::uint8_t*>(&built_block) + transform_shared_offset;
        auto* current = reinterpret_cast<std::uint8_t*>(&shared_block) + transform_shared_offset;
        direct_transform_shared(state, p.plan->transform, built_block);
        if (latch_used)
            for (unsigned k = 0; k < 9; ++k) built_block.latched_normal[k / 3][k % 3] = latch[k];
        std::uint32_t offset = last_shared.offset;
        if (!(last_shared.valid && last_shared.segment == segment && !std::memcmp(built, current, transform_shared_bytes))) {
            std::memcpy(current, built, transform_shared_bytes);
            offset = append_block(built, transform_shared_bytes, transform_shared_bytes);
            ++stats.shared_blocks;
        }
        last_shared = {true, segment, state.xf_shared_revision(), state.xf_post_light_revision(), latch_used, &p, offset};
        return offset;
    }
    // GXPost for programs that declare it, likewise.
    std::uint32_t post_offset(const State& state, const Program& p) {
        const auto rows = transform_post_rows(p.plan->transform);
        if (!rows) return no_block;
        if (last_post.valid && last_post.segment == segment && last_post.rows == rows && last_post.lights == state.xf_post_light_revision())
            return last_post.offset;
        const auto* xf = state.xf_data();
        for (unsigned row = 0; row < 64; ++row)
            if ((rows >> row) & 1) std::memcpy(built_block.post[row].data(), xf + 0x500 + row * 4, 16);
        std::uint32_t offset = last_post.offset;
        if (!(last_post.valid && last_post.segment == segment &&
              !std::memcmp(built_block.post.data(), shared_block.post.data(), transform_post_bytes))) {
            shared_block.post = built_block.post;
            offset = append_block(shared_block.post.data(), transform_post_bytes, transform_post_bytes);
            ++stats.shared_blocks;
        }
        last_post = {true, segment, state.xf_post_light_revision(), rows, offset};
        return offset;
    }
    // An evicted program's address may come back.
    void forget_program(const Program* p) {
        if (last_uniform.program == p) last_uniform.valid = false;
        if (last_shared.program == p) last_shared.valid = false;
        if (last_state.program == p) last_state.valid = false;
        if (last_textures.program == p) last_textures.valid = false;
    }
    std::vector<std::uint8_t> batch_vertices, expansion;
    void textures_changed() { last_textures.valid = false; batch.valid = false; }
    struct StreamRingSlot { GLuint vbo = 0, ibo = 0, ubo = 0, dynamic_vbo = 0; };
    static constexpr unsigned stream_ring_size = 4;
    std::array<StreamRingSlot, stream_ring_size> stream_ring{};
    unsigned stream_ring_cursor = 0; // GL thread.
    // The recording thread advances this on frame and context transitions.
    // On a shared queue a host task can change GL state between any two segments.
    std::uint64_t state_serial = 1;
    bool shared_context = false;
    std::uint64_t fixed_serial = 0; // GL thread only.
    GLint uniform_alignment = 256;
    bool has_astc = false, has_astc_decode_mode = false;
    // GL thread.
    std::unordered_map<std::uint64_t, GLuint> geometry_vaos;
    std::unordered_map<std::uint64_t, GLuint> stream_vaos;
    struct SplitBinding { GLuint dyn_buf = 0, stat_buf = 0; GLintptr dyn_off = -1, stat_off = -1; GLsizei dyn_stride = 0, stat_stride = 0; };
    std::unordered_map<GLuint, SplitBinding> split_bindings;

    Impl(GlesDirectLimits l, FramebufferFetch f, Target t) : limits(l), fetch(f), target(std::move(t)) {
        if (!target.format) throw std::invalid_argument("direct renderer requires an EFB format callback");
        records.reserve(256);
        texture_sets.reserve(128);
        states.reserve(128);
        raster_states.reserve(64);
        uniforms.reserve(64u << 10);
        vertices.reserve(64u << 10);
        indices.reserve(8192);
        upload_bytes->reserve(512u << 10);
        if (limits.shading == DirectShading::fast && !limits.program_cache.empty())
            program_list = std::make_unique<ProgramList>(limits.program_cache + "/programs.list");
        run_gl([this] {
            glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniform_alignment);
            if (uniform_alignment <= 0) uniform_alignment = 256;
            GLint major = 0, minor = 0, num_extensions = 0;
            glGetIntegerv(GL_MAJOR_VERSION, &major);
            glGetIntegerv(GL_MINOR_VERSION, &minor);
            has_astc = major > 3 || (major == 3 && minor >= 2);
            glGetIntegerv(GL_NUM_EXTENSIONS, &num_extensions);
            for (GLint i = 0; i < num_extensions; ++i) {
                const auto* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
                if (!ext) continue;
                if (!std::strcmp(ext, "GL_KHR_texture_compression_astc_ldr")) has_astc = true;
                else if (!std::strcmp(ext, "GL_EXT_texture_compression_astc_decode_mode")) has_astc_decode_mode = true;
            }
            GLuint ring_buffers[stream_ring_size * 4];
            glGenBuffers(static_cast<GLsizei>(stream_ring_size * 4), ring_buffers);
            for (unsigned i = 0; i < stream_ring_size; ++i)
                stream_ring[i] = {ring_buffers[i * 4], ring_buffers[i * 4 + 1], ring_buffers[i * 4 + 2], ring_buffers[i * 4 + 3]};
            program_cache = std::make_unique<GlesProgramCache>(limits.program_cache);
            internal_cache = std::make_unique<GlesProgramCache>(program_cache->enabled() ? limits.program_cache + "/internal" : "");
            gl_check("direct renderer initialization");
            if (limits.shading == DirectShading::fast && program_cache->enabled() && limits.background_programs)
                builder = std::make_unique<GlesProgramBuilder>(*program_cache, limits.program_lists, fetch, 2u, limits.builder_policy,
                    GlesInternalPrograms{internal_cache.get(), [this](const auto& words) { return internal_sources(words); }});
        }, true);
    }
    ~Impl() {
        seal_stream_page();
        for (auto& entry : converted_geometry) release_stream(entry.second);
        for (std::uint32_t s = 0; s < geom_hot.size(); ++s)
            if (geom_hot[s].buffer || geom_hot[s].arena >= 0) delete_geometry(s);
        try {
            run_gl([this] {
                for (auto& op : pending) op();
                for (auto& op : retiring) op();
                for (const auto& p : programs) if (p->name) glDeleteProgram(p->name);
                for (const auto& t : textures) if (t.name) glDeleteTextures(1, &t.name);
                for (const auto& s : samplers) glDeleteSamplers(1, &s.second);
                for (const auto& c : copies) { glDeleteFramebuffers(1, &c.second.framebuffer); glDeleteTextures(1, &c.second.texture); }
                for (const auto& c : shadowed) { glDeleteFramebuffers(1, &c.framebuffer); glDeleteTextures(1, &c.texture); }
                for (const auto& s : spare_targets) { glDeleteFramebuffers(1, &s.framebuffer); glDeleteTextures(1, &s.texture); }
                for (const auto& c : crops) { glDeleteFramebuffers(1, &c.framebuffer); glDeleteTextures(1, &c.texture); if (c.palette) glDeleteTextures(1, &c.palette); }
                if (palette_program) glDeleteProgram(palette_program);
                if (compose_program) glDeleteProgram(compose_program);
                for (const auto& a : arenas) if (a.buffer) glDeleteBuffers(1, &a.buffer);
                for (const auto& v : geometry_vaos) glDeleteVertexArrays(1, &v.second);
                for (const auto& v : stream_vaos) glDeleteVertexArrays(1, &v.second);
                glDeleteTextures(GLsizei(names.textures.size()), names.textures.data());
                glDeleteBuffers(GLsizei(names.buffers.size()), names.buffers.data());
                glDeleteSamplers(GLsizei(names.samplers.size()), names.samplers.data());
                glDeleteFramebuffers(GLsizei(names.framebuffers.size()), names.framebuffers.data());
                for (const auto& r : stream_ring) {
                    GLuint bufs[4] = {r.vbo, r.ibo, r.ubo, r.dynamic_vbo};
                    glDeleteBuffers(4, bufs);
                }
            }, true);
        } catch (...) {}
    }
    // Runs GL work after all previously submitted work, on the thread owning the context.
    void run_gl(std::function<void()> op, bool wait) {
        sync_stats::Context ctx(sync_stats::context("gl: segment"));
        if (target.execute) target.execute(std::move(op), wait);
        else op();
    }
    GLuint take(Kind kind) {
        auto pool = [&]() -> std::vector<GLuint>& {
            switch (kind) {
            case Kind::texture: return names.textures;
            case Kind::buffer: return names.buffers;
            case Kind::sampler: return names.samplers;
            default: return names.framebuffers;
            }
        };
        std::unique_lock<std::mutex> lock(names.mutex);
        if (pool().empty()) {
            lock.unlock();
            run_gl([this] { refill(); }, true);
            lock.lock();
        }
        const auto name = pool().back();
        pool().pop_back();
        if (pool().size() < 16 && !names.refilling) {
            names.refilling = true;
            lock.unlock();
            run_gl([this] { refill(); }, false);
        }
        return name;
    }
    // GL thread: tops every pool up to 64 names.
    void refill() {
        std::vector<GLuint>* pools[] = {&names.textures, &names.buffers, &names.samplers, &names.framebuffers};
        std::size_t need[4];
        {
            std::lock_guard<std::mutex> lock(names.mutex);
            for (unsigned i = 0; i < 4; ++i) need[i] = 64 - std::min<std::size_t>(pools[i]->size(), 64);
        }
        GLuint fresh[4][64];
        if (need[0]) glGenTextures(GLsizei(need[0]), fresh[0]);
        if (need[1]) glGenBuffers(GLsizei(need[1]), fresh[1]);
        if (need[2]) glGenSamplers(GLsizei(need[2]), fresh[2]);
        if (need[3]) glGenFramebuffers(GLsizei(need[3]), fresh[3]);
        std::lock_guard<std::mutex> lock(names.mutex);
        for (unsigned i = 0; i < 4; ++i) pools[i]->insert(pools[i]->end(), fresh[i], fresh[i] + need[i]);
        names.refilling = false;
    }
    void retire_texture(GLuint name) { if (name) retiring.push_back([this, name] { settle_copy(name); glDeleteTextures(1, &name); }); }
    void settle_copy(GLuint texture) { if (target.settle_copy) target.settle_copy(texture); }
    void retire_framebuffer(GLuint name) { if (name) retiring.push_back([name] { glDeleteFramebuffers(1, &name); }); }
    // GL thread: a buffer's vertex arrays go with it.
    void delete_buffer(GLuint name) {
        for (auto it = geometry_vaos.begin(); it != geometry_vaos.end();) {
            if ((it->first >> 32) == name) {
                split_bindings.erase(it->second);
                glDeleteVertexArrays(1, &it->second);
                it = geometry_vaos.erase(it);
            } else ++it;
        }
        glDeleteBuffers(1, &name);
    }
    void retire_buffer(GLuint name) { if (name) retiring.push_back([this, name] { delete_buffer(name); }); }
    Program& program(const State& state, const Draw& draw) {
        if (!(last_registers.valid && last_registers.tev == state.tev_color_revision() &&
              last_registers.prog == state.program_revision()))
            last_registers = {true, state.tev_color_revision(), state.program_revision(),
                              direct_program_register_word(state, limits.shading)};
        const auto registers = last_registers.word;
        if (last_program.valid && last_program.prog == state.program_revision() && last_program.cp == state.cp_layout_revision() &&
            last_program.vat == draw.vat && last_program.registers == registers &&
            last_program.latch == latch_components) {
            ++stats.program_hits;
            last_program.program->used = ++sequence; last_program.program->segment = segment;
            return *last_program.program;
        }
        const auto key = direct_program_key(state, draw.layout, fetch, limits.shading, latch_components);
        Program* found = nullptr;
        const auto range = program_aliases.equal_range(key.hash);
        for (auto it = range.first; it != range.second; ++it) if (key.matches(state, it->second.words)) { found = it->second.program; break; }
        if (found) ++stats.program_hits;
        else {
            direct_program_words(state, draw.layout, fetch, limits.shading, words, latch_components);
            auto own_words = words;
            canonical_program_words(words);
            const auto hash = hash_words(words);
            found = find_program(hash);
            if (found) ++stats.program_hits;
            else {
                auto planned = plan_direct_program(state, draw.layout, fetch, limits.shading, false, latch_components);
                if (!planned) throw std::runtime_error(planned.status.message);
                found = &create_program(hash, std::move(planned.program));
                found->batchable = batchable(*found->plan);
                found->instanceable = instanceable(*found->plan);
            }
            if (program_aliases.size() >= max_program_aliases) program_aliases.clear();
            program_aliases.emplace(key.hash, ProgramAlias{std::move(own_words), found});
        }
        found->used = ++sequence; found->segment = segment;
        last_program = {true, state.program_revision(), state.cp_layout_revision(), registers, draw.vat, found,
                        latch_components};
        return *found;
    }
    // Eye-space positions are exact for any pipeline that reads no object-space
    // normal or position input; TEV registers then travel per vertex.
    // A layout may carry normals the program never reads; draw_batched drops them.
    static bool batchable(const DirectProgram& p) {
        return p.fast && !p.transform.latched_normal && !transform_reads_object_space(p.transform);
    }
    Program* batched_program(Program& base, const State& state, const Draw& draw) {
        if (!base.batched) {
            words = base.words;
            words.push_back(batched_program_word);
            const auto hash = hash_words(words);
            Program* found = find_program(hash);
            if (!found) {
                auto planned = plan_direct_program(state, draw.layout, fetch, limits.shading, true);
                if (!planned) { base.batchable = false; return nullptr; }
                found = &create_program(hash, std::move(planned.program));
            }
            base.batched = found;
        }
        base.batched->used = ++sequence; base.batched->segment = segment;
        return base.batched;
    }
    // The variant of a batched program with options; p itself without any.
    Program* batched_variant(Program& p, const State& state, const Draw& draw, std::uint32_t options) {
        if (!options) return &p;
        auto& variant = p.variants[options];
        if (!variant) {
            words = p.words;
            words.push_back(options);
            const auto hash = hash_words(words);
            Program* found = find_program(hash);
            if (!found) {
                auto planned = plan_direct_program(state, draw.layout, fetch, limits.shading, true, 0, false, options);
                if (!planned) throw std::runtime_error(planned.status.message);
                found = &create_program(hash, std::move(planned.program));
            }
            variant = found;
        }
        variant->used = ++sequence; variant->segment = segment;
        return variant;
    }
    // Fast programs without emboss texgens, which read the normal matrix outside the
    // instanced rows; see generate_transform_glsl.
    static bool instanceable(const DirectProgram& p) {
        if (!p.fast || p.batched) return false;
        for (unsigned i = 0; i < p.transform.texgen_count; ++i)
            if (p.transform.texgens[i].type == 1) return false;
        return true;
    }
    Program* instanced_program(Program& base, const State& state, const Draw& draw) {
        if (!base.instanced) {
            words = base.words;
            words.push_back(instanced_program_word);
            const auto hash = hash_words(words);
            Program* found = find_program(hash);
            if (!found) {
                auto planned = plan_direct_program(state, draw.layout, fetch, limits.shading, false, latch_components, true);
                if (!planned) { base.instanceable = false; return nullptr; }
                found = &create_program(hash, std::move(planned.program));
            }
            base.instanced = found;
        }
        base.instanced->used = ++sequence; base.instanced->segment = segment;
        return base.instanced;
    }
    // Packed rows (pack_matrix_rows): the position matrix, then the normal matrix when read.
    void append_instance_rows(const TransformVector* rows, bool normal) {
        const auto at = uniforms.size();
        uniforms.resize(at + transform_instance_rows * 16);
        std::memcpy(uniforms.data() + at, rows, 48);
        if (normal) std::memcpy(uniforms.data() + at + 48, rows + 3, 48);
        else std::memset(uniforms.data() + at + 48, 0, 48);
    }
    static bool same_maps(std::uint8_t maps, const std::array<GLuint, 8>& a, const std::array<GLuint, 8>& b) {
        for (unsigned m = maps; m; m &= m - 1) {
            const unsigned i = __builtin_ctz(m);
            if (a[i] != b[i]) return false;
        }
        return true;
    }
    static bool same_latches(const std::array<std::uint32_t, 3>& mask,
                             const std::array<std::uint32_t, 3>& a, const std::array<std::uint32_t, 3>& b) {
        return (((a[0] ^ b[0]) & mask[0]) | ((a[1] ^ b[1]) & mask[1]) | ((a[2] ^ b[2]) & mask[2])) == 0;
    }
    static bool same_blocks(const Program& p, bool per_vertex_matrices, const Blocks& a, const Blocks& b) {
        if (a.shared != b.shared || a.post != b.post) return false;
        return (!p.reads_matrices && !per_vertex_matrices) || a.matrices == b.matrices;
    }
    bool same_state(std::uint32_t a, std::uint32_t b) const {
        if (a == b) return true;
        const auto& x = states[a]; const auto& y = states[b];
        return x.expanded == y.expanded && x.tev == y.tev &&
               (x.raster == y.raster || x.groups.raster == y.groups.raster || raster_states[x.raster] == raster_states[y.raster]) &&
               (x.textures == y.textures || *x.textures == *y.textures);
    }
    // Adds the draw as an instance of the previous record when both draw the same resident
    // geometry with the same program, state, textures, latches and GXTransform and GXPost
    // blocks, and their packed rows differ only in the position and normal matrix. The
    // previous record becomes an instanced draw of the program's instanced variant on its
    // first join. The draw's rows are in draw_rows.
    struct { bool open = false; std::uint32_t record = 0, base = 0; unsigned pn = 0; } instance_group;
    bool join_instances(Program& p, const State& state, const Draw& draw, const GeometryDraw& geometry, std::uint32_t count,
                        std::uint32_t low, std::uint32_t high, const std::array<std::uint32_t, 3>& latches, const Blocks& blocks) {
        if (!p.instanceable || records.empty() || geometry.format.matrices) return false;
        const unsigned pn = state.matrix_index(0);
        if (pn > 61) return false;
        const bool normal = p.reads_normal_matrix;
        const unsigned instance_rows = normal ? 6 : 3;
        auto& last = records.back();
        const auto index = static_cast<std::uint32_t>(records.size() - 1);
        const bool grouped = instance_group.open && instance_group.record == index;
        // Games rewrite unchanged state between draws: a new plan with the same content is the same state.
        const auto& last_ts = texture_sets[last.texture_set];
        if (!last.resident || !(last.program == &p || (grouped && last.program == p.instanced)) || !same_state(last.state, last_state.index) ||
            (last.texture_set != last_textures.texture_set &&
             (!same_maps(p.maps, last_ts.textures, last_textures.textures) || !same_maps(p.maps, last_ts.samplers, last_textures.samplers))) ||
            !same_latches(p.latch_mask, last.latches, latches) ||
            last.geometry.buffer != geometry.buffer || last.geometry.pending_index != geometry.pending_index ||
            last.geometry.base_vertex != geometry.base_vertex ||
            last.geometry.index_offset != geometry.index_offset || last.geometry.short_indices != geometry.short_indices ||
            last.geometry.split != geometry.split || last.geometry.static_offset != geometry.static_offset ||
            last.geometry.dynamic_offset != geometry.dynamic_offset ||
            last.geometry.format != geometry.format || last.count != count || last.low != low || last.high != high ||
            last.blocks.shared != blocks.shared || last.blocks.post != blocks.post)
            return false;
        if (grouped && (instance_group.pn != pn || last.instances >= transform_instance_limit ||
                        uniforms.size() != std::size_t{last.instance_offset} + std::size_t{last.instances} * transform_instance_rows * 16))
            return false;
        const std::size_t bytes = std::size_t{draw_row_count} * 16;
        if (!grouped && (last.instances || last.blocks.matrices + bytes > uniforms.size())) return false;
        // The same program and latches pack the same rows; the texgen rows must match.
        const auto* base = uniforms.data() + (grouped ? instance_group.base : last.blocks.matrices);
        if (std::memcmp(base + instance_rows * 16, draw_rows.data() + instance_rows, bytes - instance_rows * 16)) return false;
        if (!grouped) {
            Program* variant = instanced_program(p, state, draw);
            if (!variant) return false;
            // The first instance's rows come from its own block.
            const auto first = (uniforms.size() + uniform_alignment - 1) / uniform_alignment * uniform_alignment;
            uniforms.resize(first);
            instance_group = {true, index, last.blocks.matrices, pn};
            // Hand off inline uniform delta tracking from base program to instanced variant.
            p.uniform_record_segment = seg_track.back_prev_prog_seg;
            p.uniform_record_state = seg_track.back_prev_prog_state;
            seg_track.back_prev_prog_seg = variant->uniform_record_segment;
            seg_track.back_prev_prog_state = variant->uniform_record_state;
            if (variant->uniform_record_segment == segment)
                last.uniform_changes = uniform_changes(states[variant->uniform_record_state].groups, states[last.state].groups);
            else
                last.uniform_changes = 0xffff;
            variant->uniform_record_segment = segment;
            variant->uniform_record_state = last.state;
            last.program = variant;
            last.instance_offset = static_cast<std::uint32_t>(first);
            last.instances = 1;
            std::array<TransformVector, 6> first_rows;
            std::memcpy(first_rows.data(), uniforms.data() + last.blocks.matrices, instance_rows * 16);
            append_instance_rows(first_rows.data(), normal);
        }
        append_instance_rows(draw_rows.data(), normal);
        ++last.instances;
        ++stats.draws; ++stats.instanced_draws;
        return true;
    }
    void init_program_flags(Program& p) {
        const auto& plan = *p.plan;
        p.maps = plan.maps;
        p.biased_maps = plan.biased_maps;
        p.fog_flags = plan.fog;
        p.vertex_materials = plan.vertex_materials;
        p.stage_count = static_cast<std::uint8_t>(plan.tev.stage_count);
        p.raster_policy = plan.fast | (plan.rgba6 << 1) | (plan.early_depth << 2) |
                          (plan.needs_fetch << 3) | (plan.fog << 4);
        p.fast = plan.fast;
        p.rgba6 = plan.rgba6;
        p.constant_alpha_used = plan.constant_alpha;
        p.has_indirect = plan.indirect.lookup_mask != 0;
        p.has_z_texture = plan.z_texture.op != 0;
        p.batched_prog = plan.batched;
        p.reads_normal_matrix = transform_reads_normal_matrix(plan.transform);
        p.latch_mask = {};
        p.reads_matrices = false;
        if (!plan.batched && !plan.instanced) {
            p.latch_mask[0] |= 0x000000ffu;
            p.reads_matrices = true;
            if (p.reads_normal_matrix) p.latch_mask[0] |= 0xff000000u;
        }
        for (unsigned i = 0; i < plan.transform.texgen_count; ++i) {
            if (plan.transform.texgens[i].type == 0) {
                p.reads_matrices = true;
                p.latch_mask[(i + 1) / 3] |= 0xffu << (((i + 1) % 3) * 8);
            } else if (plan.transform.texgens[i].type == 1) {
                p.reads_matrices = true;
                p.latch_mask[0] |= 0xff000000u;
            }
        }
        std::array<std::uint32_t, 21> topo{};
        topo[0] = plan.fast | (std::uint32_t{plan.maps} << 1) |
                  (std::uint32_t{plan.tev.stage_count} << 9) | (std::uint32_t{plan.indirect.lookup_mask} << 14);
        unsigned coordinates = 0;
        for (unsigned i = 0; i < 16; ++i) {
            const bool sampled = i < plan.tev.stage_count && tev_stage_samples(plan.tev, i);
            const auto& stage = plan.tev.stages[i];
            topo[1 + i] = sampled ? 1u | (stage.texture_map << 1) | (stage.texture_coord << 4) : 0;
            if (sampled) coordinates |= 1u << stage.texture_coord;
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto& lookup = plan.indirect.lookups[i];
            const bool active = plan.indirect.lookup_mask & (1u << i);
            topo[17 + i] = active ? 1u | (lookup.map << 1) | (lookup.coordinate << 4) : 0;
            if (active) coordinates |= 1u << lookup.coordinate;
        }
        p.active_coords = static_cast<std::uint8_t>(coordinates);
        std::uint32_t topo_id = 0;
        for (std::size_t i = 0; i < tex_topologies.size(); ++i)
            if (tex_topologies[i] == topo) { topo_id = static_cast<std::uint32_t>(i + 1); break; }
        if (!topo_id) {
            tex_topologies.push_back(topo);
            topo_id = static_cast<std::uint32_t>(tex_topologies.size());
        }
        p.tex_topology_id = topo_id;
    }
    // The program of words, whose hash is hash.
    Program* find_program(std::uint64_t hash) const {
        Program* found = nullptr;
        program_index.for_each(hash, [&](Program* p) {
            if (p->words == words) found = p;
            return found != nullptr;
        });
        return found;
    }
    // Registers a program for words; it is linked on the GL thread before its first draw.
    Program& create_program(std::uint64_t hash, std::shared_ptr<const DirectProgram> plan) {
        auto entry = std::make_unique<Program>();
        entry->words = words; entry->hash = hash; entry->plan = std::move(plan);
        init_program_flags(*entry);
        Program* found = entry.get();
        program_index.prepare_insert();
        programs.push_back(std::move(entry));
        program_index.emplace(hash, found);
        ++stats.program_misses;
        found->used = ++sequence; found->segment = segment;
        evict_programs(found);
        return *found;
    }
    inline static const std::vector<std::uint32_t> palette_words{internal_program_word, 0, 0, 0}, compose_words{internal_program_word, 0, 1, 0};
    std::optional<GlesInternalPrograms::Sources> internal_sources(const std::vector<std::uint32_t>& words) const {
        if (words == palette_words) return GlesInternalPrograms::Sources{palette_vertex, palette_fragment};
        if (words == compose_words) return GlesInternalPrograms::Sources{palette_vertex, compose_fragment};
        return target.internal_sources ? target.internal_sources(words) : std::nullopt;
    }
    // GL thread.
    GLuint link_internal(const std::vector<std::uint32_t>& words, const std::string& vertex, const std::string& fragment) {
        if (program_list && !words.empty()) program_list->record(words);
        return gx::link_program(vertex, fragment, *internal_cache);
    }
    // GL thread.
    void link_program(Program& p) {
        static constexpr const char* kRegNames[4] = {
            "uGxTevRegisters[0]", "uGxTevRegisters[1]", "uGxTevRegisters[2]", "uGxTevRegisters[3]"};
        static constexpr const char* kKonstNames[4] = {
            "uGxTevKonst[0]", "uGxTevKonst[1]", "uGxTevKonst[2]", "uGxTevKonst[3]"};
        static constexpr const char* kIndScaleNames[4] = {
            "uGxIndirectScale[0]", "uGxIndirectScale[1]", "uGxIndirectScale[2]", "uGxIndirectScale[3]"};
        static constexpr const char* kScaleNames[16] = {
            "uGxCoordinateScale[0]", "uGxCoordinateScale[1]", "uGxCoordinateScale[2]", "uGxCoordinateScale[3]",
            "uGxCoordinateScale[4]", "uGxCoordinateScale[5]", "uGxCoordinateScale[6]", "uGxCoordinateScale[7]",
            "uGxCoordinateScale[8]", "uGxCoordinateScale[9]", "uGxCoordinateScale[10]", "uGxCoordinateScale[11]",
            "uGxCoordinateScale[12]", "uGxCoordinateScale[13]", "uGxCoordinateScale[14]", "uGxCoordinateScale[15]"};
        static constexpr const char* kImgSizeNames[16] = {
            "uGxImageSize[0]", "uGxImageSize[1]", "uGxImageSize[2]", "uGxImageSize[3]",
            "uGxImageSize[4]", "uGxImageSize[5]", "uGxImageSize[6]", "uGxImageSize[7]",
            "uGxImageSize[8]", "uGxImageSize[9]", "uGxImageSize[10]", "uGxImageSize[11]",
            "uGxImageSize[12]", "uGxImageSize[13]", "uGxImageSize[14]", "uGxImageSize[15]"};
        static constexpr const char* kIndRowNames[6] = {
            "uGxIndirectRows[0]", "uGxIndirectRows[1]", "uGxIndirectRows[2]",
            "uGxIndirectRows[3]", "uGxIndirectRows[4]", "uGxIndirectRows[5]"};
        static constexpr const char* kLodNames[8] = {
            "uGxSamplerLod[0]", "uGxSamplerLod[1]", "uGxSamplerLod[2]", "uGxSamplerLod[3]",
            "uGxSamplerLod[4]", "uGxSamplerLod[5]", "uGxSamplerLod[6]", "uGxSamplerLod[7]"};
        static constexpr const char* kBiasNames[8] = {
            "uGxSamplerBias[0]", "uGxSamplerBias[1]", "uGxSamplerBias[2]", "uGxSamplerBias[3]",
            "uGxSamplerBias[4]", "uGxSamplerBias[5]", "uGxSamplerBias[6]", "uGxSamplerBias[7]"};
        static constexpr const char* kTexNames[8] = {
            "uGxTexture0", "uGxTexture1", "uGxTexture2", "uGxTexture3",
            "uGxTexture4", "uGxTexture5", "uGxTexture6", "uGxTexture7"};
        const auto start = std::chrono::steady_clock::now();
        p.name = gx::link_program(p.plan->vertex, p.plan->fragment, *program_cache);
        // Programs are listed when first linked: for a drawn record or a warm-up (see warm).
        if (program_list) program_list->record(p.words);
        link_us += std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        const auto block = glGetUniformBlockIndex(p.name, "GXTransform");
        if (block == GL_INVALID_INDEX) throw std::runtime_error("missing GX transform uniform block");
        glUniformBlockBinding(p.name, block, 0); glUseProgram(p.name);
        auto location = [&](const char* name) { return glGetUniformLocation(p.name, name); };
        p.active_reg = p.active_konst = p.active_bias = p.active_misc = 0;
        p.active_scales = p.active_image_sizes = 0;
        p.active_indirect_scales = p.active_indirect_rows = p.active_sampler_lod = 0;
        if (!p.batched_prog) {
            for (unsigned i = 0; i < 4; ++i) {
                p.registers[i].location = location(kRegNames[i]);
                if (p.registers[i].location >= 0) p.active_reg |= static_cast<std::uint8_t>(1u << i);
            }
        }
        for (unsigned i = 0; i < 4; ++i) {
            p.konst[i].location = location(kKonstNames[i]);
            if (p.konst[i].location >= 0) p.active_konst |= static_cast<std::uint8_t>(1u << i);
        }
        const unsigned stages = p.plan->tev.stage_count;
        for (unsigned i = 0; i < stages; ++i) {
            p.scales[i].location = location(kScaleNames[i]);
            if (p.scales[i].location >= 0) p.active_scales |= static_cast<std::uint16_t>(1u << i);
        }
        // Coordinate wrapping uses image size even without a matrix lookup.
        if (indirect_coordinates(p.plan->indirect)) {
            for (unsigned i = 0; i < stages; ++i) {
                p.image_sizes[i].location = location(kImgSizeNames[i]);
                if (p.image_sizes[i].location >= 0) p.active_image_sizes |= static_cast<std::uint16_t>(1u << i);
            }
        }
        if (p.has_indirect) {
            for (unsigned i = 0; i < 4; ++i) {
                p.indirect_scales[i].location = location(kIndScaleNames[i]);
                if (p.indirect_scales[i].location >= 0) p.active_indirect_scales |= static_cast<std::uint8_t>(1u << i);
            }
            for (unsigned i = 0; i < 6; ++i) {
                p.indirect_rows[i].location = location(kIndRowNames[i]);
                if (p.indirect_rows[i].location >= 0) p.active_indirect_rows |= static_cast<std::uint8_t>(1u << i);
            }
        }
        if (!p.fast) {
            for (unsigned m = p.maps; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                p.sampler_lod[i].location = location(kLodNames[i]);
                if (p.sampler_lod[i].location >= 0) p.active_sampler_lod |= static_cast<std::uint8_t>(1u << i);
            }
            if (p.rgba6) {
                p.pixel.location = location("uGxPixel");
                if (p.pixel.location >= 0) p.active_misc |= active_pixel;
            }
        } else {
            for (unsigned m = p.biased_maps; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                p.bias[i].location = location(kBiasNames[i]);
                if (p.bias[i].location >= 0) p.active_bias |= static_cast<std::uint8_t>(1u << i);
            }
            if (p.constant_alpha_used) {
                p.constant_alpha.location = location("uGxConstantAlpha");
                if (p.constant_alpha.location >= 0) p.active_misc |= active_const_alpha;
            }
            if (p.fog_flags & 7) {
                p.fog.location = location("uGxFog");
                if (p.fog.location >= 0) p.active_misc |= active_fog;
                p.fog_color.location = location("uGxFogColor");
                if (p.fog_color.location >= 0) p.active_misc |= active_fog_color;
                if (p.fog_flags & 16) {
                    p.fog_center.location = location("uGxFogCenter");
                    if (p.fog_center.location >= 0) p.active_misc |= active_fog_center;
                    p.fog_table.location = location("uGxFogTable[0]");
                    if (p.fog_table.location >= 0) p.active_misc |= active_fog_table;
                }
            }
        }
        p.alpha.location = location("uGxTevAlphaRef");
        if (p.alpha.location >= 0) p.active_misc |= active_alpha;
        if (p.has_z_texture) {
            p.z_bias.location = location("uGxZBias");
            if (p.z_bias.location >= 0) p.active_misc |= active_z_bias;
        }
        for (unsigned m = p.maps; m; m &= m - 1) {
            const unsigned i = __builtin_ctz(m);
            const auto t = location(kTexNames[i]);
            if (t >= 0) glUniform1i(t, static_cast<GLint>(i));
        }
        gl_check("direct GX program");
    }
    // GL thread: links p once its binary can be loaded. Without one, the builder compiles it
    // while draws using p are skipped, instead of stalling frames on the compile.
    bool ready(Program& p) {
        if (p.unbuilt == gl_segments || p.rejected) return false;
        const auto& v = p.plan->vertex; const auto& f = p.plan->fragment;
        const auto now = std::chrono::steady_clock::now();
        bool fallback = false;
        if (builder && builder->running() && !program_cache->contains(v, f) && !(p.requested && !builder->building(v, f))) {
            const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(now - p.requested_at);
            const auto since_link = last_fallback == std::chrono::steady_clock::time_point{} ? std::chrono::milliseconds::max()
                                  : std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fallback);
            // A program a worker already compiles is left to it: linking it here would repeat the compile.
            if (!link_unready_program(p.requested, waited, limits.unready_link_ms, since_link, limits.unready_link_interval_ms) ||
                !builder->claim(v, f)) {
                if (!p.requested) { p.requested = true; p.requested_at = now; builder->request(v, f); }
                p.unbuilt = gl_segments;
                return false;
            }
            fallback = true;
        }
        try {
            link_program(p);
        } catch (const std::exception& e) {
            // A driver that rejects one generated program costs that program's draws, not the game.
            p.rejected = true;
            if (++rejected_programs <= 8) std::fprintf(stderr, "Shader rejected by the driver, its draws are skipped: %s\n", e.what());
            return false;
        }
        if (p.requested) note_wait(p, now, fallback);
        if (fallback) last_fallback = std::chrono::steady_clock::now();
        return true;
    }
    // A program its draws waited for is ready: how long they waited, and the GL thread's link
    // when it linked the program itself.
    void note_wait(const Program& p, std::chrono::steady_clock::time_point link_start, bool fallback) {
        using std::chrono::duration_cast; using std::chrono::milliseconds;
        const auto end = std::chrono::steady_clock::now();
        const auto waited = std::uint64_t(duration_cast<milliseconds>(end - p.requested_at).count());
        const std::uint64_t bounds[] = {33, 67, 133, 267};
        unsigned bucket = 0;
        while (bucket < 4 && waited > bounds[bucket]) ++bucket;
        ++program_waits[bucket];
        auto raise = [](std::atomic<std::uint64_t>& max, std::uint64_t value) {
            for (auto old = max.load(); value > old && !max.compare_exchange_weak(old, value);) {}
        };
        raise(program_wait_max_ms, waited);
        if (!fallback) return;
        const auto link = std::uint64_t(duration_cast<milliseconds>(end - link_start).count());
        raise(fallback_link_max_ms, link);
        if (++fallback_links <= 16)
            std::fprintf(stderr, "Shader linked on the GL thread after its draws waited %llu ms (link %llu ms)\n",
                         (unsigned long long)(waited - link), (unsigned long long)link);
    }
    // Draws culled before the GPU still start their program's build, so geometry that moves into
    // view, such as a model entering at a screen edge, does not stay missing while it builds.
    void warm(Program& p) {
        if (p.warmed == segment) return;
        p.warmed = segment;
        warming.push_back(&p);
    }
    void evict_programs(const Program* keep) {
        while (programs.size() > limits.programs) {
            auto oldest = programs.end();
            for (auto it = programs.begin(); it != programs.end(); ++it)
                if (it->get() != keep && (*it)->segment != segment && (oldest == programs.end() || (*it)->used < (*oldest)->used)) oldest = it;
            if (oldest == programs.end()) return;
            program_index.erase_one((*oldest)->hash, oldest->get());
            for (auto it = program_aliases.begin(); it != program_aliases.end();)
                it = it->second.program == oldest->get() ? program_aliases.erase(it) : std::next(it);
            for (auto& other : programs) {
                if (other->batched == oldest->get()) other->batched = nullptr;
                for (auto& variant : other->variants) if (variant == oldest->get()) variant = nullptr;
                if (other->instanced == oldest->get()) other->instanced = nullptr;
            }
            if (batch.program == oldest->get()) batch.valid = false;
            forget_program(oldest->get());
            // Queued segments may still draw with it; the GL thread deletes it after them.
            std::shared_ptr<Program> retired(oldest->release());
            retiring.push_back([retired] { if (retired->name) glDeleteProgram(retired->name); });
            programs.erase(oldest);
            last_program.valid = false;
        }
    }
    GLuint sampler(const TextureSampler& s) {
        const bool fast = limits.shading == DirectShading::fast;
        std::uint32_t key = std::uint32_t(s.wrap_s) | (std::uint32_t(s.wrap_t) << 2) |
                            (std::uint32_t(s.min_filter) << 4) | (std::uint32_t(s.linear_magnification) << 7);
        if (fast) key |= (std::uint32_t(s.min_lod_sixteenths) << 8) | (std::uint32_t(s.max_lod_sixteenths) << 20);
        for (const auto& entry : samplers) if (entry.first == key) return entry.second;
        const GLuint name = take(Kind::sampler);
        pending.push_back([name, s, fast] {
            glSamplerParameteri(name, GL_TEXTURE_MIN_FILTER, min_filter(s.min_filter));
            glSamplerParameteri(name, GL_TEXTURE_MAG_FILTER, s.linear_magnification ? GL_LINEAR : GL_NEAREST);
            glSamplerParameteri(name, GL_TEXTURE_WRAP_S, wrap(s.wrap_s));
            glSamplerParameteri(name, GL_TEXTURE_WRAP_T, wrap(s.wrap_t));
            if (fast) {
                glSamplerParameterf(name, GL_TEXTURE_MIN_LOD, s.min_lod_sixteenths / 16.0f);
                glSamplerParameterf(name, GL_TEXTURE_MAX_LOD, s.max_lod_sixteenths / 16.0f);
            }
        });
        samplers.emplace_back(key, name);
        return name;
    }
    struct GlFormatInfo {
        GLenum internal, format, type;
        bool swizzle;
        std::array<GLint, 4> channels;
    };
    static GlFormatInfo gl_format_info(GlesTextureFormat format) {
        switch (format) {
        case GlesTextureFormat::r8:
            return {GL_R8, GL_RED, GL_UNSIGNED_BYTE, true, {{GL_RED, GL_RED, GL_RED, GL_RED}}};
        case GlesTextureFormat::rg8:
            return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, true, {{GL_RED, GL_RED, GL_RED, GL_GREEN}}};
        case GlesTextureFormat::rgb565:
            return {GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, false, {{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}}};
        case GlesTextureFormat::rgb5_a1:
            return {GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, false, {{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}}};
        case GlesTextureFormat::astc_4x4:
        case GlesTextureFormat::rgba8:
            return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, {{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}}};
        }
        return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, {{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}}};
    }
    static bool z_texture_map(const DirectProgram& plan, unsigned map) {
        return plan.z_texture.op != 0 && plan.tev.stage_count > 0 &&
               map == plan.tev.stages[plan.tev.stage_count - 1].texture_map;
    }
    bool upload_cmpr_astc(Texture& entry, const TextureDescriptor& d, unsigned levels, MemoryReader& memory,
                          TextureCmprModel cmpr) {
        const TextureLimits tlimits{};
        if (!levels || levels > tlimits.max_levels)
            throw std::runtime_error("GX texture mip level limit exceeded");
        std::array<std::uint16_t, 11> widths{}, heights{};
        std::array<std::size_t, 11> src_offsets{}, dst_offsets{}, dst_sizes{};
        std::size_t source_bytes = 0, astc_bytes = 0;
        unsigned width = d.width, height = d.height;
        for (unsigned lod = 0; lod < levels; ++lod) {
            widths[lod] = static_cast<std::uint16_t>(width);
            heights[lod] = static_cast<std::uint16_t>(height);
            src_offsets[lod] = source_bytes;
            const std::size_t level_src = std::size_t{(width + 7u) / 8u} * ((height + 7u) / 8u) * 32u;
            if (level_src > tlimits.max_source_bytes - source_bytes)
                throw std::runtime_error("GX texture source byte limit exceeded");
            source_bytes += level_src;
            dst_offsets[lod] = astc_bytes;
            dst_sizes[lod] = astc_4x4_level_bytes(width, height);
            astc_bytes += dst_sizes[lod];
            width = std::max(1u, width / 2u);
            height = std::max(1u, height / 2u);
        }
        if (source_bytes > std::uint64_t{std::numeric_limits<std::uint32_t>::max()} + 1 - d.address)
            throw std::runtime_error("GX texture address range overflows");
        const auto view = memory.view(d.address, source_bytes);
        if (!view.data || view.size != source_bytes) throw std::runtime_error("GX texture source read failed");

        const std::size_t start = upload_bytes->size();
        upload_bytes->resize(start + astc_bytes);
        for (unsigned lod = 0; lod < levels; ++lod) {
            if (!transcode_cmpr_to_astc_4x4(view.data + src_offsets[lod], widths[lod], heights[lod], cmpr,
                                            upload_bytes->data() + start + dst_offsets[lod])) {
                upload_bytes->resize(start);
                return false;
            }
        }
        retire_texture(entry.name);
        stats.texture_bytes -= entry.bytes;
        entry.format = GlesTextureFormat::astc_4x4;
        entry.bytes = astc_bytes;
        entry.source_bytes = source_bytes;
        entry.name = take(Kind::texture);
        pending.push_back([name = entry.name, levels, widths, heights, dst_offsets, dst_sizes,
                           data = upload_bytes, start, decode_mode = has_astc_decode_mode] {
            sync_stats::Task timed("seg: texture upload");
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, name);
            glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(levels), GL_COMPRESSED_RGBA_ASTC_4x4_KHR,
                           widths[0], heights[0]);
            if (decode_mode)
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_ASTC_DECODE_PRECISION_EXT, GL_RGBA8);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            for (unsigned lod = 0; lod < levels; ++lod) {
                glCompressedTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(lod), 0, 0, widths[lod], heights[lod],
                                          GL_COMPRESSED_RGBA_ASTC_4x4_KHR, static_cast<GLsizei>(dst_sizes[lod]),
                                          data->data() + start + dst_offsets[lod]);
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels - 1));
        });
        stats.texture_bytes += entry.bytes;
        stats.texture_upload_bytes[static_cast<std::size_t>(GlesTextureFormat::astc_4x4)] += entry.bytes;
        ++stats.texture_uploads;
        return true;
    }
    void upload(Texture& entry, std::shared_ptr<const TextureSnapshot> image, bool force_rgba8) {
        const auto& d = image->descriptor();
        const auto& levels = image->levels();
        retire_texture(entry.name);
        stats.texture_bytes -= entry.bytes;
        // Exact TEV comparisons need GX bit replication, including colours from palettes.
        const bool reduced_rgb = d.format == TextureFormat::rgb565 || d.format == TextureFormat::rgb5a3 ||
                                 (palette_bytes(d.format) && d.palette_format != TexturePaletteFormat::ia8);
        const TexturePackOptions options{limits.compact_textures, force_rgba8 || (limits.shading == DirectShading::exact && reduced_rgb)};
        std::size_t total_texels = 0;
        for (const auto& level : levels) total_texels += std::size_t{level.width} * level.height;
        const std::size_t max_bytes = max_packed_texture_bytes(d, options, total_texels);
        const std::size_t start = upload_bytes->size();
        PackedTexture packed;
        if (max_bytes) {
            upload_bytes->resize(start + max_bytes);
            packed = pack_texture_levels(d, levels, options, upload_bytes->data() + start);
            upload_bytes->resize(start + packed.bytes);
        }
        entry.format = packed.format;
        entry.bytes = packed.format == GlesTextureFormat::rgba8 ? total_texels * 4 : packed.bytes;
        entry.name = take(Kind::texture);
        if (packed.format == GlesTextureFormat::rgba8) {
            pending.push_back([name = entry.name, image] {
                sync_stats::Task timed("seg: texture upload");
                const auto& levels = image->levels();
                glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, name);
                glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(levels.size()), GL_RGBA8, levels[0].width, levels[0].height);
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                for (unsigned lod = 0; lod < levels.size(); ++lod) {
                    const auto& level = levels[lod];
                    glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(lod), 0, 0, level.width, level.height, GL_RGBA, GL_UNSIGNED_BYTE, level.rgba.data());
                }
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels.size() - 1));
            });
        } else {
            const unsigned count = static_cast<unsigned>(levels.size());
            std::array<std::uint16_t, 11> widths{}, heights{};
            for (unsigned lod = 0; lod < count; ++lod) {
                widths[lod] = levels[lod].width;
                heights[lod] = levels[lod].height;
            }
            pending.push_back([name = entry.name, format = packed.format, count, widths, heights,
                               offsets = packed.level_offsets, data = upload_bytes, start] {
                sync_stats::Task timed("seg: texture upload");
                const auto gl = gl_format_info(format);
                glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, name);
                glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(count), gl.internal, widths[0], heights[0]);
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                for (unsigned lod = 0; lod < count; ++lod) {
                    glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(lod), 0, 0, widths[lod], heights[lod], gl.format, gl.type,
                                    data->data() + start + offsets[lod]);
                }
                if (gl.swizzle) {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, gl.channels[0]);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, gl.channels[1]);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, gl.channels[2]);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, gl.channels[3]);
                }
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(count - 1));
            });
        }
        stats.texture_bytes += entry.bytes;
        stats.texture_upload_bytes[static_cast<std::size_t>(entry.format)] += entry.bytes;
        ++stats.texture_uploads;
        const auto& last = levels.back();
        entry.source_bytes = last.source_offset + last.source_size;
    }
    void sync_texture_range(std::size_t idx) {
        const auto& t = textures[idx];
        const auto begin = reinterpret_cast<std::uintptr_t>(t.pointer);
        const auto end = begin ? begin + t.source_bytes : 0;
        const auto old = texture_ranges[idx];
        if (old.begin == begin && old.end == end) return;
        texture_ranges[idx] = {begin, end};
        tex_bounds_dirty = true;
    }
    void rebuild_texture_bounds() {
        tex_range_min = ~std::uintptr_t{0};
        tex_range_max = 0;
        tex_null_pointers = 0;
        for (const auto& r : texture_ranges) {
            if (!r.begin) ++tex_null_pointers;
            else {
                if (r.begin < tex_range_min) tex_range_min = r.begin;
                if (r.end > tex_range_max) tex_range_max = r.end;
            }
        }
        tex_bounds_dirty = false;
    }
    GLuint texture(const State& state, unsigned map, const TextureDescriptor& d, MemoryReader& memory, TextureCmprModel cmpr,
                   bool force_rgba8 = false) {
        ++stats.texture_lookups;
        TextureKey key;
        key.address = d.address;
        // The image register holds only the low ten bits of each dimension.
        key.image = d.width | (std::uint64_t{d.height} << 16) | (std::uint64_t(d.format) << 32);
        const auto filter = static_cast<unsigned>(d.sampler.min_filter);
        if (filter != 0 && filter != 4) {
            unsigned width = d.width, height = d.height, count = 0;
            const unsigned last = (d.sampler.max_lod_sixteenths + 15u) / 16u;
            for (unsigned lod = 0; lod <= last; ++lod) { ++count; if (width == 1 && height == 1) break; width = std::max(1u, width / 2); height = std::max(1u, height / 2); }
            key.levels = count;
        } else key.levels = 1;
        if (const auto bytes = palette_bytes(d.format)) {
            key.palette = d.bp_words[6];
            std::uint64_t pgen = 0;
            const bool loaded = state.palette_generation(d.palette_offset, bytes, pgen);
            auto& pslot = palette_hash_cache[((d.palette_offset >> 5) ^ (bytes >> 5)) & (palette_hash_cache.size() - 1)];
            if (loaded && pgen && pslot.generation == pgen && pslot.offset == d.palette_offset && pslot.bytes == bytes) {
                key.palette_hash = pslot.hash;
                key.palette_data = pslot.data;
            } else {
                // Unloaded 32-byte chunks hash as a marker; decoding rejects any that are referenced.
                auto data = std::make_shared<std::vector<std::uint8_t>>(bytes + bytes / 32, 0);
                for (std::size_t chunk = 0; chunk < bytes / 32; ++chunk)
                    (*data)[bytes + chunk] = state.read_palette(d.palette_offset + chunk * 32, data->data() + chunk * 32, 32);
                key.palette_hash = hash_bytes(data->data(), data->size());
                key.palette_data = std::move(data);
                if (loaded && pgen) pslot = {d.palette_offset, bytes, pgen, key.palette_hash, key.palette_data};
            }
        }
        if (d.format == TextureFormat::cmpr) key.model = cmpr;
        composing.clear();
        if (!copies.empty() || !shadowed.empty()) if (const auto name = resident(state, d, key.levels, memory, key.palette_data)) return name;
        const auto key_hash = hash_texture_key(key);
        std::uint32_t entry_idx = ~0u;
        texture_index.for_each(key_hash, [&](std::uint32_t idx) {
            if (textures[idx].key == key) { entry_idx = idx; return true; }
            return false;
        });
        auto unchanged = [&](Texture& t) {
            ByteView view = memory.view(d.address, t.source_bytes);
            if (!view.data || view.size != t.source_bytes) {
                scratch.resize(t.source_bytes);
                if (!memory.copy(d.address, scratch.data(), t.source_bytes)) throw std::runtime_error("GX texture source read failed");
                view = {scratch.data(), scratch.size()};
                t.pointer = nullptr;
            } else t.pointer = view.data;
            stats.texture_hash_bytes += view.size;
            return t.shadow.size() == view.size && !std::memcmp(t.shadow.data(), view.data, view.size);
        };
        // A large single-level texture that changes is decoded from a copy of its source bytes into its GL
        // texture, and later changes only in the tile rows that differ from the copy. Not while the open segment
        // samples it: the write runs before the segment's draws, so decode replaces the texture instead.
        // Once it has the copy, only pages that may have been written are compared, and every page each 16 frames.
        // Tiles under the copies in composing differ by their stamps and are not seen, so they do not count; their
        // pages are compared again once the copies are gone.
        auto update_rows = [&](Texture& t) {
            if (t.key.levels != 1 || (t.source_bytes < (256u << 10) && composing.empty()) || palette_bytes(d.format)) return false;
            unsigned tile_width = 0, tile_height = 0, tile_bytes = 0;
            if (!texture_tile(d.format, tile_width, tile_height, tile_bytes)) return false;
            const std::size_t row_bytes = std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes;
            if (t.source_bytes != row_bytes * ((d.height + tile_height - 1u) / tile_height)) return false;
            // view() is borrowed only until the next reader call.
            const auto page = memory.page_generations(d.address, t.source_bytes, page_generations);
            if (!page) page_generations.clear();
            const ByteView now = memory.view(d.address, t.source_bytes);
            if (!now.data || now.size != t.source_bytes) return false;
            t.pointer = now.data;
            std::size_t first = 0, last = now.size - row_bytes;
            if (t.shadow.size() == now.size) {
                first = now.size; last = 0;
                // Returns whether tiles under copies differ.
                const auto compare = [&](std::size_t from, std::size_t to) {
                    stats.texture_hash_bytes += to - from;
                    bool covered = false;
                    if (!std::memcmp(t.shadow.data() + from, now.data + from, to - from)) return covered;
                    for (std::size_t at = from / tile_bytes * tile_bytes; at < to; at += tile_bytes) {
                        if (!std::memcmp(t.shadow.data() + at, now.data + at, tile_bytes)) continue;
                        const int x = int(at % row_bytes / tile_bytes * tile_width), y = int(at / row_bytes * tile_height);
                        if (std::any_of(composing.begin(), composing.end(),
                                        [&](const Placed& p) { return p.covers(x, y, int(tile_width), int(tile_height)); })) {
                            covered = true;
                            continue;
                        }
                        first = std::min(first, at / row_bytes * row_bytes);
                        last = std::max(last, at / row_bytes * row_bytes);
                    }
                    return covered;
                };
                if (!page || page != t.page || t.pages.size() != page_generations.size() || limits.verify_textures)
                    for (std::size_t at = 0; at < now.size; at += row_bytes) compare(at, at + row_bytes);
                else for (std::size_t i = 0; i < page_generations.size(); ++i)
                    if (!page_generations[i] || page_generations[i] != t.pages[i] || ((frame + i) & 15) == 0) {
                        const std::size_t skip = d.address % page;   // the first page begins before the texture
                        if (compare(i ? i * page - skip : 0, std::min(now.size, (i + 1) * page - skip))) page_generations[i] = 0;
                    }
            } else t.shadow.resize(now.size);
            t.pages = page_generations;
            t.page = page;
            if (first <= last && t.segment == segment) return false;
            t.row_updates = true;
            if (first <= last) {
                std::memcpy(t.shadow.data() + first, now.data + first, last + row_bytes - first);
                const unsigned y = static_cast<unsigned>(first / row_bytes) * tile_height;
                const unsigned height = static_cast<unsigned>((last - first) / row_bytes + 1) * tile_height;
                if (t.format == GlesTextureFormat::astc_4x4) {
                    const unsigned actual_rows = std::min(height, unsigned{d.height} - y);
                    const std::size_t bytes = astc_4x4_level_bytes(d.width, actual_rows);
                    const std::size_t offset = upload_bytes->size();
                    upload_bytes->resize(offset + bytes);
                    if (!transcode_cmpr_rows_to_astc_4x4(d, cmpr, t.shadow.data(), y, actual_rows,
                                                         upload_bytes->data() + offset)) {
                        upload_bytes->resize(offset);
                        return false;
                    }
                    pending.push_back([name = t.name, y, width = GLsizei(d.width), rows = GLsizei(actual_rows),
                                       size = GLsizei(bytes), data = upload_bytes, offset] {
                        sync_stats::Task timed("seg: texture rows");
                        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, name);
                        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                        glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(y), width, rows,
                                                  GL_COMPRESSED_RGBA_ASTC_4x4_KHR, size, data->data() + offset);
                    });
                    ++stats.texture_row_updates;
                    stats.texture_row_texels += std::size_t{d.width} * actual_rows;
                    stats.texture_upload_bytes[static_cast<std::size_t>(GlesTextureFormat::astc_4x4)] += bytes;
                    t.content = ++content_changes;
                    return true;
                }
                if (!decode_texture_rows(d, cmpr, t.shadow.data(), y, height, row_rgba)) return false;
                const auto rows = static_cast<GLsizei>(row_rgba.size() / 4 / d.width);
                const std::size_t texels = std::size_t{d.width} * static_cast<std::size_t>(rows);
                const std::size_t bytes = texels * gles_texture_bytes_per_texel(t.format);
                const std::size_t offset = upload_bytes->size();
                upload_bytes->resize(offset + bytes);
                if (t.format == GlesTextureFormat::rgba8) {
                    std::memcpy(upload_bytes->data() + offset, row_rgba.data(), bytes);
                } else if (!pack_texture_rows(d.format, t.format, row_rgba.data(), texels, upload_bytes->data() + offset)) {
                    // The mutated texels no longer fit t.format; decode() widens and re-uploads.
                    upload_bytes->resize(offset);
                    return false;
                }
                pending.push_back([name = t.name, format = t.format, y, width = GLsizei(d.width), rows,
                                   data = upload_bytes, offset] {
                    sync_stats::Task timed("seg: texture rows");
                    const auto gl = gl_format_info(format);
                    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, name);
                    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(y), width, rows, gl.format, gl.type,
                                    data->data() + offset);
                });
                ++stats.texture_row_updates;
                stats.texture_row_texels += texels;
                stats.texture_upload_bytes[static_cast<std::size_t>(t.format)] += bytes;
                t.content = ++content_changes;
            }
            return true;
        };
        const bool need_rgba8 = force_rgba8 || !composing.empty();
        const bool use_astc_cmpr = !need_rgba8 && d.format == TextureFormat::cmpr &&
                                   cmpr != TextureCmprModel::reject_unverified &&
                                   limits.compact_textures && limits.compact_cmpr &&
                                   limits.shading == DirectShading::fast && has_astc;
        // Both decoders read a single canonical span. Save that very read for
        // validation: a second read could already see a newer version.
        struct Snapshot final : MemoryReader {
            MemoryReader& source;
            std::vector<std::uint8_t> bytes;
            const std::uint8_t* pointer = nullptr;
            SourceIdentity identity{};
            explicit Snapshot(MemoryReader& reader) : source(reader) {}
            ByteView view(std::uint32_t address, std::size_t size) override {
                auto v = source.view(address, size);
                identity = {};
                if (v.data && v.size == size) {
                    // Take the generation before reading. The query ends the first loan.
                    const auto* first = v.data;
                    identity = source.source_identity(first, size);
                    v = source.view(address, size);
                    if (v.data != first || v.size != size) identity = {};
                }
                if (v.data && v.size == size) {
                    pointer = v.data;
                    bytes.assign(v.data, v.data + size);
                } else {
                    pointer = nullptr;
                    bytes.resize(size);
                    if (!source.copy(address, bytes.data(), size)) return {};
                }
                return {bytes.data(), size};
            }
            bool copy(std::uint32_t, std::uint8_t*, std::size_t) override { return false; }
        };
        auto decode = [&](Texture& t) {
            Snapshot snapshot(memory);
            if (!(use_astc_cmpr && upload_cmpr_astc(t, d, key.levels, snapshot, cmpr))) {
                const auto captured = capture_texture(state, static_cast<std::uint8_t>(map), snapshot, cmpr, {}, nullptr);
                if (!captured) throw std::runtime_error(captured.message);
                upload(t, captured.snapshot, need_rgba8);
            }
            t.shadow = std::move(snapshot.bytes);
            t.pointer = snapshot.pointer;
            t.content = ++content_changes;
            t.row_updates = false;
            t.pages.clear();
            t.page = 0;
            t.source_key = snapshot.identity.key;
            t.generation = t.source_key ? snapshot.identity.generation : 0;
        };
        if (entry_idx != ~0u) {
            auto& entry = textures[entry_idx];
            // Without an epoch from the reader: once per frame and whenever the game invalidates the texture
            // cache, which it must do for the GP to see new bytes. Asking at every draw would compare the bytes
            // of each texture on an often written page again and again.
            const bool validate = limits.verify_textures || entry.validated != frame || entry.epoch != texture_epoch ||
                                  entry.invalidation != state.texture_invalidation_revision();
            if (need_rgba8 && entry.format != GlesTextureFormat::rgba8) {
                decode(entry);
            } else if (entry.row_updates && validate) {
                ++stats.texture_validations;
                if (!update_rows(entry)) decode(entry);
            } else if (validate) {
                // Tokens may be remapped. Never query the previous view's expired pointer.
                const auto current = memory.view(d.address, entry.source_bytes);
                entry.pointer = current.size == entry.source_bytes ? current.data : nullptr;
                const auto id = entry.pointer ? memory.source_identity(entry.pointer, entry.source_bytes)
                                              : MemoryReader::SourceIdentity{};
                const bool same = id.key && id.key == entry.source_key && id.generation && id.generation == entry.generation;
                const bool full = limits.verify_textures || !same || entry.volatile_data ||
                                  ((frame + (entry.key_hash & 15)) & 15) == 0;
                if (full) {
                    ++stats.texture_validations;
                    if (!unchanged(entry)) {
                        ++stats.texture_mutations;
                        if (same) entry.volatile_data = true;
                        if (!update_rows(entry)) decode(entry);
                    } else {
                        entry.source_key = id.key;
                        entry.generation = id.key ? id.generation : 0;
                    }
                }
            }
            sync_texture_range(entry_idx);
        } else {
            Texture created;
            created.key = key; created.key_hash = key_hash;
            prepare_append(textures);
            prepare_append(texture_ranges);
            texture_index.prepare_insert();
            decode(created);
            entry_idx = static_cast<std::uint32_t>(textures.size());
            const auto begin = reinterpret_cast<std::uintptr_t>(created.pointer);
            const auto end = begin ? begin + created.source_bytes : 0;
            textures.push_back(std::move(created));
            texture_ranges.push_back({begin, end});
            if (!begin) ++tex_null_pointers;
            else if (!tex_bounds_dirty) {
                if (begin < tex_range_min) tex_range_min = begin;
                if (end > tex_range_max) tex_range_max = end;
            }
            texture_index.emplace(key_hash, entry_idx);
        }
        auto& entry = textures[entry_idx];
        entry.validated = frame;
        entry.epoch = texture_epoch;
        entry.invalidation = state.texture_invalidation_revision();
        entry.used = ++sequence; entry.segment = segment;
        const auto name = composing.empty() ? entry.name : compose(entry.name, entry.content, d);
        evict_textures();
        return name;
    }
    std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator> overlapping(std::uint32_t begin, std::size_t bytes) {
        std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator> found;
        auto it = copies.lower_bound(begin > widest ? std::uint32_t(begin - widest) : 0u);
        for (; it != copies.end() && it->first < std::uint64_t{begin} + bytes; ++it)
            if (std::uint64_t{it->first} + it->second.bytes > begin) found.push_back(it);
        return found;
    }
    static bool owns_any(const GlesResidentCopy& c, std::uint32_t begin, std::size_t bytes) {
        const auto from = std::max<std::uint64_t>(begin, c.token), to = std::min<std::uint64_t>(std::uint64_t{begin} + bytes, std::uint64_t{c.token} + c.bytes);
        return from < to && c.owns(std::size_t(from - c.token), std::size_t(to - c.token));
    }
    void materialize(const GlesResidentCopy& c) {
        target.materialize(c);
        ++stats.materialized;
        // The readback is queued before any later use of the target.
        retire_shadowed(c);
        invalidate_pointer(c.destination, c.bytes);
    }
    void materialize(std::map<std::uint32_t, GlesResidentCopy>::iterator it) {
        drop_crops(it->first);
        materialize(it->second);
        copies.erase(it);
    }
    // Diagnostic: once per distinct case, why a sampled texture could not use a resident copy.
    void log_materialize_case(const TextureDescriptor& d, unsigned levels, const std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator>& found) {
        static std::set<std::string> seen;
        for (auto it : found) {
            const auto& c = it->second;
            const auto& p = c.plan;
            const bool eight_wide = d.format == TextureFormat::i8 || d.format == TextureFormat::i4 ||
                                    d.format == TextureFormat::ci8 || d.format == TextureFormat::ci4;
            const unsigned tile_width = eight_wide ? 8 : 4, tile_bytes = d.format == TextureFormat::rgba8 ? 64 : 32;
            std::string why;
            if (found.size() != 1) why += "several-copies ";
            if (it->first != d.address) why += "address ";
            if (levels != 1) why += "mips ";
            if (static_cast<unsigned>(d.format) != texture_copy_sample_format(p)) why += "format ";
            if (d.width > p.destination_width() || d.height > p.destination_height()) why += "larger-than-copy ";
            if (p.stride != std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes) why += "stride ";
            if (!c.intact()) why += "not-intact ";
            char text[512];
            std::snprintf(text, sizeof text,
                "materialize case: sample addr=0x%08x fmt=%u %ux%u levels=%u palfmt=%u tlut=0x%08x lod=[%u,%u] | copy token=0x%08x bytes=%zu "
                "fmt=%u rect=(%d,%d %dx%d) half=%d out=%dx%d stride=%zu rgba6=%d depth=%d lum=%d filter=%d,%d,%d | why: %s",
                unsigned(d.address), unsigned(d.format), unsigned(d.width), unsigned(d.height), levels, unsigned(d.palette_format),
                unsigned(d.bp_words[6]), unsigned(d.sampler.min_lod_sixteenths), unsigned(d.sampler.max_lod_sixteenths), unsigned(it->first), c.bytes, p.format, p.x, p.y,
                p.width, p.height, int(p.half_scale), p.destination_width(), p.destination_height(), p.stride, int(p.rgba6), int(p.depth),
                int(p.luminance), p.filter[0], p.filter[1], p.filter[2], why.c_str());
            if (seen.insert(text).second) std::fprintf(stderr, "%s\n", text);
        }
    }
    // A written-back copy compares all its memory, so lookups do that once a frame: Super Mario
    // Sunshine samples its goop map in some 30 draws a frame. A CPU write later in the frame is
    // seen at the next frame's first lookup.
    bool intact(const GlesResidentCopy& c) const {
        if (!c.expected) return c.intact();
        if (c.verified == frame) return true;
        if (!c.intact()) return false;
        c.verified = frame;
        return true;
    }
    GLuint resident(const State& state, const TextureDescriptor& d, unsigned levels, MemoryReader& memory, const SourceBytes& palette_data) {
        const auto bytes = texture_source_bytes(d, levels);
        auto found = overlapping(d.address, bytes);
        found.erase(std::remove_if(found.begin(), found.end(), [&](auto it) { return !owns_any(it->second, d.address, bytes); }), found.end());
        const bool older = std::any_of(shadowed.begin(), shadowed.end(), [&](const GlesResidentCopy& c) { return owns_any(c, d.address, bytes); });
        if (found.empty() && !older) return 0;
        if (found.size() == 1 && !older) {
            const auto& c = found[0]->second;
            const auto& p = c.plan;
            const unsigned tile_width = d.format == TextureFormat::i8 || d.format == TextureFormat::i4 ? 8 : 4, tile_bytes = d.format == TextureFormat::rgba8 ? 64 : 32;
            const unsigned width = p.destination_width(), height = p.destination_height();
            // With the copy's stride, texel (x, y) of a lookup no larger than the copy is the copy's texel (x, y).
            if (found[0]->first == d.address && levels == 1 && static_cast<unsigned>(d.format) == texture_copy_sample_format(p) &&
                d.width <= width && d.height <= height &&
                p.stride == std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes && intact(c)) {
                ++stats.resident_hits;
                if (d.width == width && d.height == height) return c.texture;
                return crop(found[0]->first, c, d.width, d.height);
            }
            if (found[0]->first == d.address && static_cast<unsigned>(d.format) == texture_copy_sample_format(p) &&
                texture_copy_extends(p, d, levels) && intact(c)) {
                ++stats.resident_hits;
                return extend(found[0]->first, c, d, memory);
            }
            // CI4 and CI8 tile like I4 and I8, so over a copy with the lookup's stride the copy's
            // value at texel (x, y) is the index there.
            const auto sample = texture_copy_sample_format(p);
            const bool indices = (d.format == TextureFormat::ci8 && sample == unsigned(TextureFormat::i8)) ||
                                 (d.format == TextureFormat::ci4 && sample == unsigned(TextureFormat::i4));
            if (indices && found[0]->first == d.address && levels == 1 && d.width <= width && d.height <= height &&
                p.stride == std::size_t{(d.width + 7u) / 8u} * 32u && intact(c)) {
                ++stats.resident_hits;
                return palette_lookup(state, found[0]->first, c, d, palette_data);
            }
        }
        const char* refused = composable(d, levels, bytes);
        if (!refused) return 0;
        ++stats.resident_fallbacks;
        if (sync_stats::enabled()) log_compose_refusal(d, levels, refused);
        if (older) {
            sync_stats::Context ctx("materialize: texture overlaps shadowed copy");
            for (auto it = shadowed.begin(); it != shadowed.end();) {
                if (!owns_any(*it, d.address, bytes)) { ++it; continue; }
                materialize(*it); it = shadowed.erase(it);
            }
            if (found.empty()) { textures_changed(); publish(); return 0; }
        }
        sync_stats::Context ctx("materialize: texture not a plain copy match");
        if (sync_stats::enabled()) log_materialize_case(d, levels, found);
        for (auto it : found) materialize(it);
        textures_changed();
        publish();
        return 0;
    }
    // Where each copy whose tile rows meet the lookup's bytes sits in the lookup: its texel
    // (x, y) is the lookup's (x + left, y + top). Fills composing, oldest first, when every such
    // copy samples as the lookup's format with the lookup's row stride from a whole tile of it,
    // and no host transfer wrote over its bytes; otherwise names why not.
    const char* composable(const TextureDescriptor& d, unsigned levels, std::size_t bytes) {
        composing.clear();
        if (levels != 1) return "mips";
        unsigned tile_width = 4, tile_rows = 4, tile_bytes = 32;
        switch (d.format) {
        case TextureFormat::i4: tile_width = 8; tile_rows = 8; break;
        case TextureFormat::i8: tile_width = 8; break;
        case TextureFormat::ia8: case TextureFormat::rgb565: case TextureFormat::rgb5a3: break;
        case TextureFormat::rgba8: tile_bytes = 64; break;
        default: return "format";
        }
        const std::int64_t stride = std::int64_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes;
        const auto meets = [&](const GlesResidentCopy& c) {
            const bool contiguous = !c.rows.count || c.rows.bytes >= c.rows.stride;
            for (std::size_t row = 0; row < (contiguous ? 1 : c.rows.count); ++row) {
                const std::uint64_t from = std::uint64_t{c.token} + (contiguous ? 0 : row * c.rows.stride);
                const std::uint64_t to = from + (contiguous ? c.bytes : c.rows.bytes);
                if (from < std::uint64_t{d.address} + bytes && d.address < to) return true;
            }
            return false;
        };
        const auto add = [&](const GlesResidentCopy& c) -> const char* {
            if (!meets(c)) return nullptr;
            if (texture_copy_sample_format(c.plan) != static_cast<unsigned>(d.format)) return "copy format";
            if (std::int64_t(c.plan.stride) != stride) return "stride";
            if (c.written) return "transfer";
            const auto offset = std::int64_t{c.token} - std::int64_t{d.address};
            const auto row = offset >= 0 ? offset / stride : -((-offset + stride - 1) / stride);
            const auto column = offset - row * stride;
            if (column % tile_bytes || column + std::int64_t(c.rows.bytes ? c.rows.bytes : c.bytes) > stride) return "tile";
            if (!intact(c)) return "overwritten";
            composing.push_back({c.serial, c.texture, int(column / tile_bytes * tile_width), int(row * tile_rows),
                                 c.plan.destination_width(), c.plan.destination_height()});
            return nullptr;
        };
        for (const auto& c : shadowed) if (const auto why = add(c)) { composing.clear(); return why; }
        for (auto it : overlapping(d.address, bytes)) if (const auto why = add(it->second)) { composing.clear(); return why; }
        if (composing.empty()) return "none";
        std::sort(composing.begin(), composing.end(), [](const Placed& a, const Placed& b) { return a.serial < b.serial; });
        return nullptr;
    }
    // Diagnostic: once per distinct case, why a lookup over resident copies was not composed.
    void log_compose_refusal(const TextureDescriptor& d, unsigned levels, const char* why) {
        static std::set<std::string> seen;
        char text[256];
        std::snprintf(text, sizeof text, "compose refused: sample addr=0x%08x fmt=%u %ux%u levels=%u | why: %s",
                      unsigned(d.address), unsigned(d.format), unsigned(d.width), unsigned(d.height), levels, why);
        if (seen.insert(text).second) std::fprintf(stderr, "%s\n", text);
    }
    void publish() {
        std::vector<std::pair<std::uintptr_t, std::uintptr_t>> next;
        next.reserve(copies.size() + shadowed.size());
        for (const auto& c : copies) {
            const auto destination = reinterpret_cast<std::uintptr_t>(c.second.destination);
            next.emplace_back(destination, destination + c.second.bytes);
        }
        for (const auto& c : shadowed) {
            const auto destination = reinterpret_cast<std::uintptr_t>(c.destination);
            std::size_t from = 0;
            for (const auto& r : c.covered) {
                if (from < r.first) next.emplace_back(destination + from, destination + r.first);
                from = std::max(from, r.second);
            }
            if (from < c.bytes) next.emplace_back(destination + from, destination + c.bytes);
        }
        std::lock_guard<std::mutex> lock(published_mutex);
        published.swap(next);
        const auto sequence = published_sequence.load(std::memory_order_relaxed);
        published_sequence.store(sequence + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        published_count.store(published.size(), std::memory_order_relaxed);
        for (std::size_t i = 0; i < published.size() && i < inline_ranges; ++i) {
            published_inline[2 * i].store(published[i].first, std::memory_order_relaxed);
            published_inline[2 * i + 1].store(published[i].second, std::memory_order_relaxed);
        }
        published_sequence.store(sequence + 2, std::memory_order_release);
    }
    bool resident_in(std::uintptr_t begin, std::size_t size) const {
        const auto end = begin + size;
        for (int attempt = 0; attempt < 4; ++attempt) {
            const auto sequence = published_sequence.load(std::memory_order_acquire);
            if (sequence & 1) continue;
            const auto count = published_count.load(std::memory_order_relaxed);
            if (count > inline_ranges) break;
            bool found = false;
            for (std::size_t i = 0; i < count && !found; ++i)
                found = begin < published_inline[2 * i + 1].load(std::memory_order_relaxed) &&
                        published_inline[2 * i].load(std::memory_order_relaxed) < end;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (published_sequence.load(std::memory_order_relaxed) == sequence) return found;
        }
        std::lock_guard<std::mutex> lock(published_mutex);
        for (const auto& r : published) if (begin < r.second && r.first < end) return true;
        return false;
    }
    // The bytes [from, to) of c that [begin, begin + size) reaches; false when it reaches none c owns.
    static bool reached(const GlesResidentCopy& c, std::uintptr_t begin, std::size_t size, std::size_t& from, std::size_t& to) {
        const auto destination = reinterpret_cast<std::uintptr_t>(c.destination);
        const auto first = std::max(begin, destination), last = std::min(begin + size, destination + c.bytes);
        if (first >= last) return false;
        from = first - destination; to = last - destination;
        return c.owns(from, to);
    }
    void before_read(std::uintptr_t begin, std::size_t size) {
        ++stats.dma_settled;
        bool changed = false;
        std::size_t from = 0, to = 0;
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (!reached(*it, begin, size, from, to)) { ++it; continue; }
            sync_stats::Context ctx("materialize: dma read");
            materialize(*it); it = shadowed.erase(it); changed = true;
        }
        for (auto it = copies.begin(); it != copies.end();) {
            if (!reached(it->second, begin, size, from, to)) { ++it; continue; }
            sync_stats::Context ctx("materialize: dma read");
            materialize(it++); changed = true;
        }
        if (changed) { textures_changed(); publish(); }
    }
    // Written bytes become covered, as if a newer copy owned them: partly written copies
    // move to shadowed and keep their other bytes on the GPU.
    void before_write(std::uintptr_t begin, std::size_t size) {
        ++stats.dma_settled;
        // DMA can also overwrite the source of a decoded, non-resident texture.
        invalidate_pointer(reinterpret_cast<const std::uint8_t*>(begin), size);
        bool changed = false;
        std::size_t from = 0, to = 0;
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (!reached(*it, begin, size, from, to)) { ++it; continue; }
            changed = true; ++stats.dma_overwritten;
            it->written = true;
            if (it->cover(from, to)) { retire_shadowed(*it); it = shadowed.erase(it); } else ++it;
        }
        for (auto it = copies.begin(); it != copies.end();) {
            if (!reached(it->second, begin, size, from, to)) { ++it; continue; }
            changed = true; ++stats.dma_overwritten;
            if (it->second.cover(from, to)) { retire_target(it->second); it = copies.erase(it); continue; }
            drop_crops(it->first);
            it->second.written = true;
            shadowed.push_back(std::move(it->second));
            it = copies.erase(it);
        }
        while (shadowed.size() > 8) { sync_stats::Context ctx("materialize: shadow limit"); materialize(shadowed.front()); shadowed.erase(shadowed.begin()); }
        if (changed) { textures_changed(); publish(); }
    }
    void invalidate_pointer(const std::uint8_t* begin, std::size_t size) {
        const auto address = reinterpret_cast<std::uintptr_t>(begin);
        const auto end = address + size;
        if (tex_bounds_dirty) rebuild_texture_bounds();
        if (tex_null_pointers || (end > tex_range_min && address < tex_range_max)) {
            for (std::size_t i = 0, n = texture_ranges.size(); i < n; ++i) {
                const auto r = texture_ranges[i];
                if (r.begin && (r.begin >= end || address >= r.end)) continue;
                auto& t = textures[i];
                t.validated = 0; t.generation = 0;
                if (t.pages.empty()) continue;
                if (!r.begin || !t.page) {
                    std::fill(t.pages.begin(), t.pages.end(), 0);
                    continue;
                }
                const auto skip = t.key.address % t.page;
                const auto from = std::max(address, r.begin) - r.begin + skip;
                const auto to = std::min(end, r.end) - r.begin + skip;
                if (from < to)
                    std::fill(t.pages.begin() + std::ptrdiff_t(from / t.page), t.pages.begin() + std::ptrdiff_t((to - 1) / t.page) + 1, 0);
            }
        }
        textures_changed();
    }
    // GL thread: target samples as from does (a copy's swizzle selects its decoded channels).
    // Leaves target bound to texture unit 0.
    static void copy_swizzle(GLuint from, GLuint target) {
        static constexpr GLenum channels[] = {GL_TEXTURE_SWIZZLE_R, GL_TEXTURE_SWIZZLE_G, GL_TEXTURE_SWIZZLE_B, GL_TEXTURE_SWIZZLE_A};
        GLint swizzle[4];
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, from);
        for (unsigned i = 0; i < 4; ++i) glGetTexParameteriv(GL_TEXTURE_2D, channels[i], &swizzle[i]);
        glBindTexture(GL_TEXTURE_2D, target);
        for (unsigned i = 0; i < 4; ++i) glTexParameteri(GL_TEXTURE_2D, channels[i], swizzle[i]);
    }
    // GL thread: rows [first, first + count) of source's colour, width texels wide, into the same
    // rows of destination. A blit is queued GPU work; glCopyTexSubImage2D waits on Mali's vendor
    // driver for the GPU to finish the source's pass. Bindings and the scissor test are restored.
    void blit_rows(GLuint source, GLuint destination, unsigned width, unsigned first, unsigned count) {
        GLint read = 0, draw = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glDisable(GL_SCISSOR_TEST);
        set_open_pass(0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, destination);
        glBlitFramebuffer(0, GLint(first), GLint(width), GLint(first + count), 0, GLint(first), GLint(width), GLint(first + count),
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
        if (scissor) glEnable(GL_SCISSOR_TEST);
    }
    // Copies the resident copy's rows and columns below width and height into a texture of
    // that size, on the GPU after the copy's pass; kept until the copy is replaced or dropped.
    GLuint crop(std::uint32_t token, const GlesResidentCopy& c, unsigned width, unsigned height) {
        for (const auto& k : crops) if (k.token == token && k.kind == CropKind::crop && k.width == width && k.height == height) return k.texture;
        const auto t = target_of(int(width), int(height));
        crops.push_back({token, width, height, t.texture, t.framebuffer});
        pending.push_back([this, source = GLuint(c.framebuffer), from = GLuint(c.texture), texture = t.texture,
                           framebuffer = t.framebuffer, width, height] {
            sync_stats::Task timed("seg: crop copy");
            settle_copy(from);
            copy_swizzle(from, texture);
            blit_rows(source, framebuffer, width, 0, height);
        });
        ++stats.resident_crops;
        return t.texture;
    }
    // A lookup taller than the copy: the copy's rows on the GPU, then the rows memory holds after
    // the copy's bytes, decoded here as the CPU path would after materializing (texture_copy.hpp).
    // A changed tail rebuilds the texture.
    GLuint extend(std::uint32_t token, const GlesResidentCopy& c, const TextureDescriptor& d, MemoryReader& memory) {
        const auto tail_offset = texture_copy_bytes(c.plan), tail_bytes = texture_copy_tail_bytes(c.plan, d);
        ByteView view = memory.view(d.address + std::uint32_t(tail_offset), tail_bytes);
        if (!view.data || view.size != tail_bytes) {
            scratch.resize(tail_bytes);
            if (!memory.copy(d.address + std::uint32_t(tail_offset), scratch.data(), tail_bytes)) throw std::runtime_error("GX texture source read failed");
            view = {scratch.data(), scratch.size()};
        }
        for (auto it = crops.begin(); it != crops.end(); ++it) {
            if (it->token != token || it->kind != CropKind::extend || it->width != d.width || it->height != d.height) continue;
            if (it->source_bytes->size() == view.size && !std::memcmp(it->source_bytes->data(), view.data, view.size))
                return it->texture;
            retire_crop(it);
            break;
        }
        const auto t = target_of(int(d.width), int(d.height));
        auto tail = std::make_shared<std::vector<std::uint8_t>>(view.data, view.data + view.size);
        crops.push_back({token, d.width, d.height, t.texture, t.framebuffer, 0, CropKind::extend});
        crops.back().source_bytes = tail;
        auto rows = std::make_shared<std::vector<std::uint8_t>>(decode_texture_copy_tail(c.plan, d, view));
        const unsigned first = unsigned(c.plan.destination_height()), width = d.width;
        pending.push_back([this, source = GLuint(c.framebuffer), from = GLuint(c.texture), texture = t.texture,
                           framebuffer = t.framebuffer, width, first, rows] {
            sync_stats::Task timed("seg: extend copy");
            settle_copy(from);
            copy_swizzle(from, texture);
            // The tail from memory first: an upload into a texture the GPU has yet to write would wait for it.
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, GLint(first), GLsizei(width), GLsizei(rows->size() / (std::size_t(width) * 4)), GL_RGBA,
                            GL_UNSIGNED_BYTE, rows->data());
            blit_rows(source, framebuffer, width, 0, first);
        });
        ++stats.resident_crops;
        stats.texture_upload_bytes[static_cast<std::size_t>(GlesTextureFormat::rgba8)] += rows->size();
        return t.texture;
    }
    // A CI lookup over a resident copy's index values: the palette, decoded here, applied to the
    // copy's texels on the GPU. Kept per palette until the copy is replaced or dropped.
    GLuint palette_lookup(const State& state, std::uint32_t token, const GlesResidentCopy& c, const TextureDescriptor& d,
                          const SourceBytes& palette_data) {
        const auto key = (std::uint64_t{d.bp_words[6]} << 32) | static_cast<std::uint64_t>(d.format);
        const auto same = [&](const Crop& k) {
            return k.token == token && k.kind == CropKind::palette && k.width == d.width && k.height == d.height;
        };
        unsigned held = 0;
        for (const auto& k : crops) if (same(k)) {
            if (k.key == key && same_bytes(k.source_bytes, palette_data)) return k.texture;
            ++held;
        }
        // A copy looked up with ever new palettes (palette animation) keeps the latest few.
        if (held >= 4) retire_crop(std::find_if(crops.begin(), crops.end(), same));
        const unsigned entries = d.format == TextureFormat::ci4 ? 16 : 256;
        auto colors = std::make_shared<std::vector<std::uint8_t>>(std::size_t{entries} * 4);
        std::array<std::uint8_t, 32> line{};
        for (unsigned i = 0; i < entries / 16; ++i) {
            // An unloaded TLUT line reads as zero bytes; the CPU path rejects lookups that reach one.
            if (!state.read_palette(d.palette_offset + i * 32, line.data(), line.size())) line.fill(0);
            for (unsigned e = 0; e < 16; ++e) {
                const auto rgba = decode_palette_entry(d.palette_format, line.data() + e * 2);
                std::copy(rgba.begin(), rgba.end(), colors->data() + (std::size_t{i} * 16 + e) * 4);
            }
        }
        const auto t = target_of(int(d.width), int(d.height));
        const GLuint palette = take(Kind::texture);
        crops.push_back({token, d.width, d.height, t.texture, t.framebuffer, key, CropKind::palette, palette});
        crops.back().source_bytes = palette_data;
        // I4 copies hold their value times 17, I8 copies the value itself.
        const float scale = d.format == TextureFormat::ci4 ? 15.0f : 255.0f;
        pending.push_back([this, from = GLuint(c.texture), texture = t.texture, framebuffer = t.framebuffer, palette, entries,
                           colors, scale, width = GLsizei(d.width), height = GLsizei(d.height)] {
            sync_stats::Task timed("seg: palette lookup");
            settle_copy(from);
            if (!palette_program) {
                palette_program = link_internal(palette_words, palette_vertex, palette_fragment);
                glUseProgram(palette_program);
                glUniform1i(glGetUniformLocation(palette_program, "uIndices"), 0);
                glUniform1i(glGetUniformLocation(palette_program, "uPalette"), 1);
                palette_scale = glGetUniformLocation(palette_program, "uScale");
            }
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, palette);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(entries), 1);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(entries), 1, GL_RGBA, GL_UNSIGNED_BYTE, colors->data());
            glBindSampler(1, 0);
            glActiveTexture(GL_TEXTURE0);
            // Spare targets keep the swizzle of their last use.
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
            glBindTexture(GL_TEXTURE_2D, from);
            glBindSampler(0, 0);
            GLint read = 0, draw = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
            // The segment that follows sets all of its own raster state.
            glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST);
            glDisable(GL_CULL_FACE); glDisable(GL_DITHER);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            set_open_pass(0);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glViewport(0, 0, width, height);
            const GLenum output = GL_COLOR_ATTACHMENT0;
            glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &output);
            glUseProgram(palette_program);
            glUniform1f(palette_scale, scale);
            glBindVertexArray(0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
            gl_check("resident copy palette lookup");
        });
        ++stats.resident_palettes;
        stats.texture_upload_bytes[static_cast<std::size_t>(GlesTextureFormat::rgba8)] += std::size_t{entries} * 4;
        return t.texture;
    }
    static constexpr const char* palette_vertex =
        "#version 300 es\n"
        "void main(){vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));gl_Position=vec4(p*2.0-1.0,0.0,1.0);}\n";
    static constexpr const char* palette_fragment =
        "#version 300 es\nprecision highp float;\n"
        "uniform highp sampler2D uIndices;\nuniform highp sampler2D uPalette;\nuniform float uScale;\n"
        "layout(location=0) out vec4 color;\n"
        "void main(){\n"
        " int i=int(texelFetch(uIndices,ivec2(gl_FragCoord.xy),0).r*uScale+0.5);\n"
        " color=texelFetch(uPalette,ivec2(i,0),0);\n}\n";
    GLuint palette_program = 0;
    GLint palette_scale = -1;
    // The lookup's texels as memory holds them once the copies in composing are stored there:
    // the texture decoded from memory, then each copy's texels at its place, oldest first. Kept
    // while the memory texture and the copies stay the same.
    GLuint compose(GLuint base, std::uint64_t content, const TextureDescriptor& d) {
        std::vector<std::uint64_t> fields{base, content, static_cast<std::uint64_t>(d.format)};
        for (const auto& p : composing) fields.push_back(p.serial);
        const auto key = hash_bytes(reinterpret_cast<const std::uint8_t*>(fields.data()), fields.size() * sizeof fields[0]);
        ++stats.resident_hits; ++stats.resident_composed;
        for (auto it = crops.begin(); it != crops.end(); ++it) {
            if (it->token != d.address || it->kind != CropKind::compose || it->width != d.width || it->height != d.height) continue;
            if (it->key == key) { it->used = frame; it->segment = segment; return it->texture; }
            if (it->base == base && it->content == content && it->segment != segment && replaces(it->placed)) {
                // Newer copies over a texture no draw of the open segment samples: only they are drawn.
                fresh.assign(std::find_if(composing.begin(), composing.end(), [&](const Placed& p) { return !placed_in(it->placed, p); }), composing.end());
                it->key = key; it->used = frame; it->segment = segment; it->placed = composing;
                draw_parts(it->texture, it->framebuffer, 0, fresh, d);
                return it->texture;
            }
            retire_crop(it);
            break;
        }
        const auto t = target_of(int(d.width), int(d.height));
        crops.push_back({d.address, d.width, d.height, t.texture, t.framebuffer, key, CropKind::compose, 0, frame, segment, content, base, composing});
        draw_parts(t.texture, t.framebuffer, base, composing, d);
        return t.texture;
    }
    static bool placed_in(const std::vector<Placed>& parts, const Placed& p) {
        return std::any_of(parts.begin(), parts.end(), [&](const Placed& o) { return o.serial == p.serial; });
    }
    // Whether drawing the copies in composing that before lacks over a texture composed from before gives what
    // composing from scratch would: they are the newest, and cover each copy that is gone.
    bool replaces(const std::vector<Placed>& before) const {
        bool added = false;
        for (const auto& p : composing) {
            if (!placed_in(before, p)) added = true;
            else if (added) return false;
        }
        return std::all_of(before.begin(), before.end(), [&](const Placed& old) {
            return placed_in(composing, old) || std::any_of(composing.begin(), composing.end(), [&](const Placed& p) {
                return !placed_in(before, p) && p.covers(old.left, old.top, old.width, old.height);
            });
        });
    }
    std::vector<Placed> fresh;
    // Queues the composition of a compose texture: base, or with none what it holds, then the copies over it.
    void draw_parts(GLuint target, GLuint target_framebuffer, GLuint base, const std::vector<Placed>& copies_over, const TextureDescriptor& d) {
        // A source's texel (x, y) lands at (x + left, y + top), clipped to the box.
        struct Part { GLuint texture; GLint left, top; std::array<GLint, 4> box; };
        auto parts = std::make_shared<std::vector<Part>>();
        if (base) parts->push_back({base, 0, 0, {0, 0, GLint(d.width), GLint(d.height)}});
        for (const auto& p : copies_over) {
            const int left = std::max(p.left, 0), top = std::max(p.top, 0);
            const int right = std::min(p.left + p.width, int(d.width)), bottom = std::min(p.top + p.height, int(d.height));
            if (left < right && top < bottom) parts->push_back({p.texture, p.left, p.top, {left, top, right - left, bottom - top}});
        }
        pending.push_back([this, parts, whole = base != 0, texture = target, framebuffer = target_framebuffer, width = GLsizei(d.width), height = GLsizei(d.height)] {
            sync_stats::Task timed("seg: compose copies");
            for (const auto& part : *parts) settle_copy(part.texture);
            if (!compose_program) {
                compose_program = link_internal(compose_words, palette_vertex, compose_fragment);
                glUseProgram(compose_program);
                glUniform1i(glGetUniformLocation(compose_program, "uSource"), 0);
                compose_offset = glGetUniformLocation(compose_program, "uOffset");
            }
            glActiveTexture(GL_TEXTURE0);
            // Spare targets keep the swizzle of their last use; the sources' own swizzles apply as they are read.
            if (whole) {
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
            }
            glBindSampler(0, 0);
            GLint read = 0, draw = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
            // The segment that follows sets all of its own raster state.
            glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST);
            glDisable(GL_CULL_FACE); glDisable(GL_DITHER);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            set_open_pass(0);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glViewport(0, 0, width, height);
            const GLenum output = GL_COLOR_ATTACHMENT0;
            if (whole) glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &output);
            glUseProgram(compose_program);
            glBindVertexArray(0);
            glEnable(GL_SCISSOR_TEST);
            for (const auto& part : *parts) {
                glBindTexture(GL_TEXTURE_2D, part.texture);
                glUniform2i(compose_offset, part.left, part.top);
                glScissor(part.box[0], part.box[1], part.box[2], part.box[3]);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
            gl_check("resident copy composition");
        });
    }
    // Compose textures no lookup used for two frames: their sources have changed or gone.
    void prune_compositions() {
        for (auto it = crops.begin(); it != crops.end();)
            it = it->kind == CropKind::compose && it->used + 2 < frame ? retire_crop(it) : std::next(it);
    }
    static constexpr const char* compose_fragment =
        "#version 300 es\nprecision highp float;\n"
        "uniform highp sampler2D uSource;\nuniform ivec2 uOffset;\n"
        "layout(location=0) out vec4 color;\n"
        "void main(){ color=texelFetch(uSource,ivec2(gl_FragCoord.xy)-uOffset,0); }\n";
    GLuint compose_program = 0;
    GLint compose_offset = -1;
    void drop_crops(std::uint32_t token) {
        for (auto it = crops.begin(); it != crops.end();) {
            if (it->token != token) { ++it; continue; }
            it = retire_crop(it);
        }
    }
    std::vector<Crop>::iterator retire_crop(std::vector<Crop>::iterator it) {
        retire_target(int(it->width), int(it->height), it->texture, it->framebuffer);
        retire_texture(it->palette);
        return crops.erase(it);
    }
    void retire_target(const GlesResidentCopy& c) {
        drop_crops(c.token);
        retire_target(int(c.plan.destination_width()), int(c.plan.destination_height()), c.texture, c.framebuffer);
    }
    void retire_target(int width, int height, GLuint texture, GLuint framebuffer) {
        spare_targets.push_back({width, height, texture, framebuffer, frame});
        spare_bytes += std::size_t(width) * std::size_t(height) * 4;
        // Bounded by size, not count: a spare waits two frames before reuse, so a frame's dozens of
        // small copies and its large compositions must all fit, or each frame deletes and recreates them.
        while (spare_bytes > (std::size_t{32} << 20) || spare_targets.size() > 512) {
            const auto& oldest = spare_targets.front();
            spare_bytes -= std::size_t(oldest.width) * std::size_t(oldest.height) * 4;
            retire_texture(oldest.texture); retire_framebuffer(oldest.framebuffer);
            spare_targets.erase(spare_targets.begin());
        }
    }
    void retire_shadowed(const GlesResidentCopy& c) {
        retire_target(int(c.plan.destination_width()), int(c.plan.destination_height()), c.texture, c.framebuffer);
    }
    GlesDirect::ResidentTarget resident_copy(const TextureCopy& p, std::uint32_t token, std::uint8_t* destination, std::size_t capacity,
                                             std::uint64_t write_back, bool landed) {
        const auto bytes = texture_copy_bytes(p);
        const auto rows = texture_copy_rows(p);
        const bool contiguous = rows.bytes >= rows.stride;
        // f(from, to) for the bytes of c each tile row of this copy writes over, until f returns true.
        const auto meets = [&](const GlesResidentCopy& c, auto f) {
            for (std::size_t row = 0; row < (contiguous ? 1 : rows.count); ++row) {
                const std::uint64_t begin = std::uint64_t{token} + (contiguous ? 0 : row * rows.stride);
                const std::uint64_t end = contiguous ? std::uint64_t{token} + bytes : std::min<std::uint64_t>(begin + rows.bytes, std::uint64_t{token} + bytes);
                const auto from = std::max<std::uint64_t>(begin, c.token), to = std::min<std::uint64_t>(end, std::uint64_t{c.token} + c.bytes);
                if (from < to && f(std::size_t(from - c.token), std::size_t(to - c.token))) return true;
            }
            return false;
        };
        // Copies this one writes over keep their other bytes on the GPU until a lookup needs them.
        // Cells of one atlas interleave their tile rows without meeting and stay as they are.
        for (auto it : overlapping(token, bytes)) {
            const auto& c = it->second;
            if (it->first != token && !meets(c, [&](std::size_t from, std::size_t to) { return c.owns(from, to); })) continue;
            drop_crops(it->first);
            shadowed.push_back(std::move(it->second));
            copies.erase(it);
        }
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (!meets(*it, [&](std::size_t from, std::size_t to) { return it->cover(from, to); })) { ++it; continue; }
            retire_shadowed(*it); it = shadowed.erase(it);
        }
        // Bounds the GPU memory older copies hold.
        while (shadowed.size() > 8) { sync_stats::Context ctx("materialize: shadow limit"); materialize(shadowed.front()); shadowed.erase(shadowed.begin()); }
        const auto t = target_of(p.destination_width(), p.destination_height());
        widest = std::max(widest, bytes);
        auto& entry = copies[token];
        entry = {token, bytes, t.texture, t.framebuffer, p, destination, capacity};
        entry.rows = rows;
        entry.serial = ++serials;
        if (write_back || landed) {
            entry.write_back = write_back;
            entry.expected = std::make_shared<const std::vector<std::uint8_t>>(destination, destination + bytes);
            entry.verified = frame;
            entry.landed = landed;
        } else if (limits.stamp_resident_copies) { entry.stamp = ++stamps; entry.write_stamps(); }
        invalidate_pointer(destination, bytes);
        textures_changed();
        publish();
        ++stats.resident_copies;
        return t;
    }
    // A spare RGBA8 target of this size, or a new one whose creation is queued.
    GlesDirect::ResidentTarget target_of(int width, int height) {
        GLuint texture = 0, framebuffer = 0;
        for (auto it = spare_targets.begin(); it != spare_targets.end(); ++it)
            if (it->width == width && it->height == height && it->frame + 2 <= frame) {
                texture = it->texture; framebuffer = it->framebuffer; spare_bytes -= std::size_t(width) * std::size_t(height) * 4;
                spare_targets.erase(it); break;
            }
        if (!texture) {
            texture = take(Kind::texture); framebuffer = take(Kind::framebuffer);
            pending.push_back([this, texture, framebuffer, width, height] {
                sync_stats::Task timed("seg: copy target");
                glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, texture);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                set_open_pass(0);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    throw std::runtime_error("resident texture-copy framebuffer is incomplete");
            });
        }
        return {texture, framebuffer};
    }
    bool land_write_back(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels, bool encoded) {
        GlesResidentCopy* c = nullptr;
        const auto it = copies.find(token);
        if (it != copies.end() && it->second.write_back == write_back) c = &it->second;
        for (auto& s : shadowed) if (!c && s.write_back == write_back) c = &s;
        if (!c || c->landed || !c->intact() || (encoded && texels.size() != c->bytes)) return false;
        // Newer copies own the covered ranges: their bytes stay.
        if (encoded) {
            c->each_owned([&](std::size_t from, std::size_t to) { std::memcpy(c->destination + from, texels.data() + from, to - from); return true; });
        } else {
            std::vector<std::uint8_t> kept;
            for (const auto& r : c->covered) kept.insert(kept.end(), c->destination + r.first, c->destination + r.second);
            store_texture_copy(c->plan, {texels.data(), texels.size()}, c->destination, c->capacity);
            auto from = kept.data();
            for (const auto& r : c->covered) { std::memcpy(c->destination + r.first, from, r.second - r.first); from += r.second - r.first; }
        }
        // intact() compares only the uncovered bytes, which the encoded texels now equal.
        if (encoded) c->expected = std::make_shared<const std::vector<std::uint8_t>>(std::move(texels));
        else c->expected = std::make_shared<const std::vector<std::uint8_t>>(c->destination, c->destination + c->bytes);
        c->landed = true;
        c->verified = frame;
        // Textures decoded from this memory are stale; the copy itself stays resident.
        invalidate_pointer(c->destination, c->bytes);
        return true;
    }
    void release(std::uint32_t token, std::size_t bytes) {
        for (auto it : overlapping(token, bytes)) { retire_target(it->second); copies.erase(it); }
        for (auto it = shadowed.begin(); it != shadowed.end();) {
            if (it->token < std::uint64_t{token} + bytes && token < std::uint64_t{it->token} + it->bytes) { retire_shadowed(*it); it = shadowed.erase(it); }
            else ++it;
        }
        textures_changed();
        publish();
    }
    void evict_textures() {
        while (textures.size() > limits.textures || stats.texture_bytes > limits.texture_bytes) {
            const bool in_use_fits = textures.size() <= limits.textures && stats.texture_bytes <= limits.texture_bytes_in_use;
            if (in_use_fits && textures_in_use == frame) return;
            std::size_t oldest = textures.size();
            for (std::size_t i = 0; i < textures.size(); ++i)
                if (textures[i].segment != segment && (oldest == textures.size() || textures[i].used < textures[oldest].used)) oldest = i;
            if (oldest == textures.size()) return; // Everything is pending; evict after submission.
            if (textures[oldest].validated + 1 >= frame && in_use_fits) { textures_in_use = frame; return; }
            texture_index.erase_one(textures[oldest].key_hash, static_cast<std::uint32_t>(oldest));
            retire_texture(textures[oldest].name);
            stats.texture_bytes -= textures[oldest].bytes;
            const std::size_t last = textures.size() - 1;
            if (oldest != last) {
                textures[oldest] = std::move(textures[last]);
                texture_ranges[oldest] = texture_ranges[last];
                texture_index.replace_one(textures[oldest].key_hash, static_cast<std::uint32_t>(last), static_cast<std::uint32_t>(oldest));
            }
            textures.pop_back();
            texture_ranges.pop_back();
            tex_bounds_dirty = true;
            textures_changed();
        }
    }
    bool cacheable(const Draw& draw) const {
        if (draw.total_vertices() < std::max(3u, limits.geometry_min_vertices)) return false;
        const auto& l = draw.layout;
        auto indexed = [](const Attribute& a) { return a.mode == AttributeMode::index8 || a.mode == AttributeMode::index16; };
        if (indexed(l.position) || indexed(l.normal)) return true;
        for (const auto& a : l.colors) if (indexed(a)) return true;
        for (const auto& a : l.texcoords) if (indexed(a)) return true;
        return false;
    }
    std::uint64_t geometry_hash(const Draw& draw) {
        const auto h = hash_bytes128(draw.vertices.data, draw.vertices.size);
        draw_hash2 = h.high ^ (geometry_key_hash2 * 0x9e3779b97f4a7c15ull);
        return h.low ^ (geometry_key_hash * 0x9e3779b97f4a7c15ull);
    }
    void build_geometry_key(const State& state, const Draw& draw, const StreamFormat& format, bool bases = true) {
        auto& c = cp_key_cache[bases ? 1 : 0];
        const auto cp_rev = state.cp_revision();
        if (!c.valid || c.cp_rev != cp_rev || c.vat != draw.vat) {
            std::uint8_t n = 0;
            for (unsigned a : {0x50u, 0x60u, 0x70u + draw.vat, 0x80u + draw.vat, 0x90u + draw.vat})
                c.words[n++] = state.cp(static_cast<std::uint8_t>(a));
            for (unsigned i = 0; i < 12; ++i) {
                if (bases) c.words[n++] = state.cp(static_cast<std::uint8_t>(0xa0 + i));
                c.words[n++] = state.cp(static_cast<std::uint8_t>(0xb0 + i)) & 255;
            }
            std::uint64_t h = 14695981039346656037ull, g = 0xcbf29ce484222325ull ^ 0x517cc1b727220a95ull;
            for (std::uint8_t i = 0; i < n; ++i) hash_word_step(h, g, c.words[i]);
            c.len = n; c.h1 = h; c.h2 = g; c.cp_rev = cp_rev; c.vat = draw.vat; c.valid = true;
        }
        geometry_key_bases = bases;
        geometry_key_hdr0 = draw.primitive | (std::uint32_t{draw.vat} << 8) | (std::uint32_t{draw.vertex_count} << 16);
        // A merged draw's payload holds each later run's header, so its bytes already
        // name the runs; the count separates it from a single primitive.
        geometry_key_hdr1 = draw.run_count;
        geometry_key_has_matrices = format.matrices;
        std::uint64_t h = c.h1, g = c.h2;
        hash_word_step(h, g, geometry_key_hdr0);
        hash_word_step(h, g, geometry_key_hdr1);
        if (format.matrices) {
            geometry_key_latches = stream_matrix_latches(state);
            for (auto w : geometry_key_latches) hash_word_step(h, g, w);
        }
        geometry_key_hash = h;
        geometry_key_hash2 = g;
    }
    const std::vector<std::uint32_t>& materialize_geometry_key() {
        const auto& c = cp_key_cache[geometry_key_bases ? 1 : 0];
        geometry_key.clear();
        geometry_key.insert(geometry_key.end(), c.words.begin(), c.words.begin() + c.len);
        geometry_key.push_back(geometry_key_hdr0);
        geometry_key.push_back(geometry_key_hdr1);
        if (geometry_key_has_matrices)
            geometry_key.insert(geometry_key.end(), geometry_key_latches.begin(), geometry_key_latches.end());
        return geometry_key;
    }
    bool matches_geometry_key(const GeometryCold& entry) const {
        const auto& c = cp_key_cache[1];
        const auto& key = entry.key;
        return key.size() == c.len + (geometry_key_has_matrices ? 5u : 2u) &&
               key[c.len] == geometry_key_hdr0 && key[c.len + 1] == geometry_key_hdr1 &&
               !std::memcmp(key.data(), c.words.data(), c.len * sizeof(std::uint32_t)) &&
               (!geometry_key_has_matrices ||
                !std::memcmp(key.data() + c.len + 2, geometry_key_latches.data(), sizeof geometry_key_latches));
    }
    StreamResult append_converted(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format,
                                  std::vector<std::uint8_t>& output, std::vector<std::uint32_t>& elements, std::uint32_t first,
                                  std::array<float, 6>* object_bounds = nullptr, ConvertedGeometry** retained = nullptr) {
        const auto identity = memory.source_identity(draw.vertices.data, draw.vertices.size);
        if (!identity.generation || !limits.geometries)
            return append_stream_vertices(state, draw, memory, format, output, elements, first, nullptr, object_bounds);
        build_geometry_key(state, draw, format, false);
        const auto& full_key = materialize_geometry_key();
        if (converted_bytes > 16 * 1024 * 1024 || converted_geometry.size() >= 4096) {
            for (auto& entry : converted_geometry) release_stream(entry.second);
            converted_geometry.clear(); converted_bytes = 0;
        }
        auto& entry = converted_geometry[{identity.key, geometry_key_hash, draw.vertices.size}];
        if (entry.key != full_key ||
            ((entry.generation != identity.generation || frame % 64 == 0) &&
             (entry.fifo.size() != draw.vertices.size || std::memcmp(entry.fifo.data(), draw.vertices.data, draw.vertices.size)))) {
            release_stream(entry);
            converted_bytes -= entry.bytes;
            entry = {};
            entry.key = full_key;
            entry.fifo.assign(draw.vertices.data, draw.vertices.data + draw.vertices.size);
        }
        entry.generation = identity.generation;
        static const bool verify = std::getenv("STARLET_VERIFY_STREAM") != nullptr;
        // The source memory is written while it is read: the cache is only wrong when the memory
        // held the same bytes before the update and after the comparison conversion.
        std::vector<std::uint8_t> before_vertices;
        std::vector<std::uint32_t> before_indices;
        StreamResult before;
        if (verify) before = append_stream_vertices(state, draw, memory, format, before_vertices, before_indices, 0);
        const auto result = entry.stream.update(state, draw, memory, format);
        if (!entry.bytes) {
            entry.bytes = entry.stream.bytes() + entry.fifo.capacity() + entry.key.capacity() * 4 + sizeof(ConvertedGeometry);
            converted_bytes += entry.bytes;
        }
        if (!result) return result;
        if (entry.stream.changed_columns()) ++stats.stream_updates;
        else ++stats.stream_reuses;
        if (verify) {
            std::vector<std::uint8_t> reference_vertices;
            std::vector<std::uint32_t> reference_indices;
            const auto reference = append_stream_vertices(state, draw, memory, format, reference_vertices, reference_indices, 0);
            bool equal = reference && reference_indices.size() == entry.stream.indices().size();
            if (equal) for (std::size_t i = 0; i < reference_indices.size(); ++i)
                if (std::memcmp(reference_vertices.data() + std::size_t{reference_indices[i]} * format.stride,
                                entry.stream.vertices().data() + std::size_t{entry.stream.indices()[i]} * format.stride, format.stride)) {
                    equal = false; break;
                }
            const bool memory_stable = before.error == reference.error && before_vertices == reference_vertices && before_indices == reference_indices;
            if (!equal && memory_stable && entry.stream.settled())
                throw std::runtime_error("cached stream differs from scalar conversion: " + entry.stream.describe_sources(state, memory));
            if (equal) ++stats.stream_verified;
        }
        if (object_bounds) *object_bounds = entry.stream.position_bounds();
        if (retained && result.vertices >= 8 && !format.registers) {
            *retained = &entry;
            return result;
        }
        const auto& converted = entry.stream.vertices();
        output.insert(output.end(), converted.begin(), converted.end());
        for (auto index : entry.stream.indices()) elements.push_back(first + index);
        return result;
    }
    // MemoryReader::array_view, kept while the reader's write epoch holds: every draw of a frame reads the same few arrays.
    struct ViewSlot { std::uint32_t base = 0; std::uint64_t epoch = 0; std::uint32_t tick = 0; MemoryArrayView view; };
    mutable std::array<std::array<ViewSlot, 2>, 64> view_cache{};
    mutable std::uint32_t view_tick = 0;
    MemoryArrayView array_view_of(MemoryReader& memory, std::uint32_t base, std::uint64_t epoch) const {
        if (!epoch) return memory.array_view(base);
        auto& ways = view_cache[((base >> 4) ^ (base >> 11)) & 63];
        if (ways[0].epoch == epoch && ways[0].base == base) { ways[0].tick = ++view_tick; return ways[0].view; }
        if (ways[1].epoch == epoch && ways[1].base == base) { ways[1].tick = ++view_tick; return ways[1].view; }
        auto& slot = ways[ways[0].tick > ways[1].tick ? 1 : 0];
        slot.view = memory.array_view(base);
        slot.base = base;
        // Never tag a view with a write that raced its acquisition.
        slot.epoch = epoch;
        slot.tick = ++view_tick;
        return slot.view;
    }
    MemoryArrayView array_view_of(MemoryReader& memory, std::uint32_t base) const {
        return array_view_of(memory, base, memory.write_epoch());
    }
    // Cached-array-view fast path for capture_normal: avoids per-draw memory.array_view() lookups.
    unsigned capture_normal_fast(const State& state, const Draw& draw, MemoryReader& memory, std::uint64_t epoch, LatchedNormal& latch) const {
        const auto& layout = draw.layout;
        const auto& a = layout.normal;
        if (a.mode == AttributeMode::none || !layout.stride || !draw.vertices.data) return 0;
        const bool nrm_indexed = a.mode == AttributeMode::index8 || a.mode == AttributeMode::index16;
        if (!nrm_indexed) return capture_normal(state, draw, memory, latch);
        const std::uint32_t base = state.cp(0xa1);
        const auto view = array_view_of(memory, base, epoch);
        if (!view.bytes.data) return capture_normal(state, draw, memory, latch);
        static constexpr std::size_t nsize[] = {1, 1, 2, 2, 4};
        const unsigned components = a.components / a.indices;
        const std::size_t bytes = components * nsize[a.format];
        const unsigned unit = a.format == 4 ? 4u : (a.format == 2 || a.format == 3 ? 2u : 0u);
        const unsigned view_unit = view.host_order ? unit : view.native_unit;
        if (view_unit && (view_unit != unit || bytes % unit != 0))
            return capture_normal(state, draw, memory, latch);
        const std::uint32_t stride = state.cp(0xb1) & 255u;
        const bool nrm_idx8 = a.mode == AttributeMode::index8;
        if (const auto* cursor = last_normal_cursor(draw)) {
            LatchedNormal read;
            read.attribute = a;
            read.byte_dequant = layout.byte_dequant;
            for (unsigned v = 0; v < a.indices; ++v) {
                const std::uint16_t elem = nrm_idx8 ? cursor[0] : static_cast<std::uint16_t>(cursor[0] << 8 | cursor[1]);
                cursor += nrm_idx8 ? 1 : 2;
                const std::uint64_t rel = std::uint64_t{elem} * stride + v * bytes;
                if (std::uint64_t{base} + rel + bytes > (std::uint64_t{1} << 32)) return 0;
                if (rel > view.bytes.size || bytes > view.bytes.size - rel || (view_unit && rel % unit != 0))
                    return capture_normal(state, draw, memory, latch);
                std::memcpy(read.bytes.data() + v * bytes, view.bytes.data + rel, bytes);
                read.native[v] = view_unit != 0;
            }
            read.count = a.components == 9 ? 9 : 3;
            latch = read;
            return read.count;
        }
        return 0;
    }
    // Unchanged reported-write generations prove the span unchanged, except on the
    // entry's periodic full comparison, which also detects unreported writers.
    bool span_valid(SpanHot& span, const std::vector<std::uint8_t>& expected_bytes, MemoryReader& memory, std::uint64_t epoch, bool full) {
        const auto view = array_view_of(memory, span.base, epoch);
        if (!view.bytes.data || !same_encoding(view, span.native_unit, span.host_order) || span.end > view.bytes.size)
            return false;
        const auto generation = memory.range_generation(view, span.base + span.first, span.end - span.first);
        if (!full && generation && generation == span.generation) return true;
        stats.geometry_validated_bytes += span.end - span.first;
        if (std::memcmp(view.bytes.data + span.first, expected_bytes.data(), expected_bytes.size())) {
            if (generation == span.generation) volatile_bases.insert(span.base);
            return false;
        }
        span.generation = generation;
        return true;
    }
    // Same display-list payload as a cached entry without hashing or comparing it.
    std::uint32_t find_geometry_by_pointer(const Draw& draw, MemoryReader& memory, std::uint64_t epoch) {
        source = memory.source_identity(draw.vertices.data, draw.vertices.size);
        if (!source.generation) return ~0u;
        const auto sh = source_key_hash(source.key, geometry_key_hash, draw.vertices.size);
        std::uint32_t slot = ~0u;
        geometry_pointers.for_each(sh, [&](std::uint32_t s) {
            const auto& g = geom_hot[s];
            if (g.fifo_pointer == source.key && g.key_hash == geometry_key_hash && g.fifo_size == draw.vertices.size) {
                slot = s;
                return true;
            }
            return false;
        });
        if (slot == ~0u) return ~0u;
        const auto& g = geom_hot[slot];
        if (g.fifo_generation != source.generation || g.key_hash2 != geometry_key_hash2) return ~0u;
        // The periodic full comparison also covers list bytes rewritten without a reported write.
        if (((frame + g.phase) & full_check_period) == 0 &&
            (!matches_geometry_key(geom_cold[slot]) ||
             std::memcmp(geom_cold[slot].fifo.data(), draw.vertices.data, draw.vertices.size)))
            return ~0u;
        return validate_geometry(slot, memory, epoch);
    }
    // Two inserts for a source in later frames, each reused in fewer than four frames, stream it:
    // a GL buffer costs more than streaming the few draws that would share it;
    // it is tried again after 64 frames, then after twice as many each time, up to 2048.
    bool unreused_source() const {
        if (!source.generation) return false;
        const auto found = source_uses.find(source.key);
        if (found == source_uses.end() || found->second.unreused < 2) return false;
        return frame - found->second.inserted < (64u << std::min(found->second.unreused - 2, 5));
    }
    bool sourceless_repeat(std::uint64_t hash) {
        if (source.generation) return true;
        if (sourceless_pruned != frame) {
            sourceless_pruned = frame;
            for (auto it = sourceless_seen.begin(); it != sourceless_seen.end();)
                it = frame - it->second > 8 ? sourceless_seen.erase(it) : std::next(it);
        }
        const auto [found, added] = sourceless_seen.try_emplace(hash, frame);
        found->second = frame;
        return !added;
    }
    void source_hit(GeometryHot& entry) {
        if (entry.kept || !source.generation) return;
        const auto found = source_uses.find(source.key);
        if (found == source_uses.end()) return;
        auto& use = found->second;
        if (entry.inserted != use.inserted || use.hit == frame || use.inserted == frame) return;
        use.hit = frame;
        entry.kept = ++use.reused >= reused_frames;
    }
    void source_inserted() {
        if (!source.generation) return;
        if (source_uses.size() > 4096) source_uses.clear();
        auto& use = source_uses[source.key];
        if (use.inserted && use.inserted < frame) {
            if (use.reused < reused_frames) { if (use.unreused < 255) ++use.unreused; }
            else use.unreused = 0;
            use.reused = 0;
        }
        use.inserted = frame;
    }
    std::uint32_t validate_geometry(std::uint32_t slot, MemoryReader& memory, std::uint64_t draw_epoch) {
        auto& g = geom_hot[slot];
        bool valid = true;
        const bool full = g.volatile_data || ((frame + g.phase) & full_check_period) == 0;
        const auto epoch = full ? 0 : draw_epoch;
        if (!epoch || g.validated_epoch != epoch) {
            auto& cold = geom_cold[slot];
            const unsigned inline_n = std::min<unsigned>(g.span_count, inline_span_limit);
            for (unsigned i = 0; i < inline_n; ++i)
                if (!span_valid(g.inline_spans[i], cold.span_bytes[i], memory, epoch, full)) { valid = false; break; }
            if (valid && g.span_count > inline_span_limit) {
                for (unsigned i = inline_span_limit; i < g.span_count; ++i)
                    if (!span_valid(cold.extra_spans[i - inline_span_limit], cold.span_bytes[i], memory, epoch, full)) { valid = false; break; }
            }
            // A write during any one check invalidates the shortcut for the next draw.
            // An untracked span needs byte comparisons until it is tracked again.
            g.validated_epoch = valid ? epoch : 0;
            for (unsigned i = 0; g.validated_epoch && i < g.span_count; ++i) {
                const auto& span = i < inline_span_limit ? g.inline_spans[i] : cold.extra_spans[i - inline_span_limit];
                if (!span.generation) g.validated_epoch = 0;
            }
        }
        if (!valid) {
            if (unstable_geometry.size() > 4096) unstable_geometry.clear();
            auto& changes = unstable_geometry[g.hash];
            if (changes < 255) ++changes;
            erase_geometry(slot);
            return ~0u;
        }
        g.used = ++sequence;
        g.segment = segment;
        ++stats.geometry_hits;
        return slot;
    }
    std::uint32_t find_geometry(const Draw& draw, MemoryReader& memory, std::uint64_t hash, std::uint64_t epoch) {
        std::uint32_t matched = ~0u;
        geometry_index.for_each(hash, [&](std::uint32_t slot) {
            const auto& g = geom_hot[slot];
            if (g.hash2 != draw_hash2 || g.key_hash != geometry_key_hash || g.fifo_size != draw.vertices.size) return false;
            matched = slot;
            return true;
        });
        if (matched == ~0u) return ~0u;
        // Two 64-bit hashes and the size name the payload; the entry's own bytes confirm it once per period.
        // Comparing them at every draw reads every list twice.
        if (((frame + geom_hot[matched].phase) & full_check_period) == 0 &&
            (!matches_geometry_key(geom_cold[matched]) ||
             std::memcmp(geom_cold[matched].fifo.data(), draw.vertices.data, draw.vertices.size))) {
            erase_geometry(matched);
            return ~0u;
        }
        const auto found = validate_geometry(matched, memory, epoch);
        // The compared bytes now stand for the payload's source at its current generation.
        if (found != ~0u && source.generation) name_geometry(found);
        return found;
    }
    // The entry now holds the bytes at source; an entry named there before holds older
    // bytes (an earlier generation, or an unreported write) and is found by hash only.
    void name_geometry(std::uint32_t slot) {
        auto& g = geom_hot[slot];
        g.fifo_generation = source.generation;
        if (g.fifo_pointer == source.key) return;
        unname_geometry(slot);
        const auto sh = source_key_hash(source.key, g.key_hash, g.fifo_size);
        std::uint32_t existing = ~0u;
        geometry_pointers.for_each(sh, [&](std::uint32_t s) {
            const auto& other = geom_hot[s];
            if (other.fifo_pointer == source.key && other.key_hash == g.key_hash && other.fifo_size == g.fifo_size) {
                existing = s;
                return true;
            }
            return false;
        });
        if (existing != ~0u) {
            geom_hot[existing].fifo_pointer = nullptr;
            geometry_pointers.replace_one(sh, existing, slot);
        } else {
            geometry_pointers.emplace(sh, slot);
        }
        g.fifo_pointer = source.key;
    }
    void unname_geometry(std::uint32_t slot) {
        auto& g = geom_hot[slot];
        if (!g.fifo_pointer) return;
        geometry_pointers.erase_one(source_key_hash(g.fifo_pointer, g.key_hash, g.fifo_size), slot);
        g.fifo_pointer = nullptr;
    }
    // Pending records may still name the entry, so its buffers retire after the segment.
    void erase_geometry(std::uint32_t slot) {
        auto& g = geom_hot[slot];
        geometry_index.erase_one(g.hash, slot);
        unname_geometry(slot);
        g.retired = true;
        stats.geometry_bytes -= geom_cold[slot].bytes;
        --live_geometries;
        retired_geometries.push_back(slot);
    }
    void delete_geometry(std::uint32_t slot) {
        auto& g = geom_hot[slot];
        g.pending_index = -1;
        if (g.arena < 0) {
            if (g.buffer) {
                retire_buffer(g.buffer);
                const auto found = std::find(loose.begin(), loose.end(), slot);
                if (found != loose.end()) { *found = loose.back(); loose.pop_back(); loose_bytes -= g.payload; }
            }
        } else {
            auto& a = arenas[static_cast<std::size_t>(g.arena)];
            a.live -= g.payload;
            if (!a.live) { retire_buffer(a.buffer); a = {}; }
        }
        g.buffer = 0; g.arena = -1;
    }
    static std::uint32_t format_key(const StreamFormat& f) {
        return std::uint32_t{f.normal_vectors} | (std::uint32_t{f.colors} << 2) | (std::uint32_t{f.texcoords} << 4) |
               (std::uint32_t{f.matrices} << 12) | (std::uint32_t{f.registers} << 13);
    }
    // GL thread: binds and returns the vertex array drawing geometry from buffer in format,
    // shared by every entry packed into that buffer.
    GLuint bind_geometry_vao(GLuint buffer, const StreamFormat& format, bool split, GLuint& bound_vao) {
        auto& name = geometry_vaos[(std::uint64_t{buffer} << 32) | format_key(format) | (split ? 1u << 31 : 0)];
        if (name) {
            if (bound_vao != name) { glBindVertexArray(name); bound_vao = name; }
            return name;
        }
        glGenVertexArrays(1, &name);
        glBindVertexArray(name);
        bound_vao = name;
        if (split) {
            const auto attribute = [&](GLuint index, GLint size, GLenum type, GLboolean normalized, GLuint offset, bool integer = false) {
                glEnableVertexAttribArray(index);
                if (integer) glVertexAttribIFormat(index, size, type, offset);
                else glVertexAttribFormat(index, size, type, normalized, offset);
                glVertexAttribBinding(index, index <= 3 ? 0 : 1);
            };
            attribute(0, 3, GL_FLOAT, GL_FALSE, 0);
            for (unsigned i = 0; i < format.normal_vectors; ++i) attribute(1 + i, 3, GL_FLOAT, GL_FALSE, 12 + i * 12);
            for (unsigned i = 0; i < 2; ++i) if (format.colors & (1u << i))
                attribute(4 + i, 4, GL_UNSIGNED_BYTE, GL_TRUE, format.color_offset(i));
            for (unsigned i = 0; i < 8; ++i) if (format.texcoords & (1u << i))
                attribute(6 + i, 2, GL_FLOAT, GL_FALSE, format.texcoord_offset(i));
            if (format.matrices) attribute(14, 3, GL_UNSIGNED_INT, GL_FALSE, format.matrix_offset(), true);
        } else {
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            bind_format(format, 0, true);
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
        return name;
    }
    // GL thread: binds and returns the persistent vertex array for a streaming ring buffer and format.
    GLuint bind_stream_vao(GLuint vbo_name, GLuint ibo_name, const StreamFormat& format, GLuint& bound_vao) {
        auto& name = stream_vaos[(std::uint64_t{vbo_name} << 32) | format_key(format)];
        if (name) {
            if (bound_vao != name) { glBindVertexArray(name); bound_vao = name; }
            return name;
        }
        glGenVertexArrays(1, &name);
        glBindVertexArray(name);
        bound_vao = name;
        glBindBuffer(GL_ARRAY_BUFFER, vbo_name);
        bind_format(format, 0, true);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_name);
        return name;
    }
    // Packs batch into one new exact-size arena. Entries of the same (format, short_indices)
    // share a chunk base_vertex with contiguous vertices followed by offset-adjusted contiguous
    // indices, so consecutive same-state resident draws merge into one draw call.
    void pack_into_arena(std::vector<std::uint32_t>& batch, bool from_loose) {
        if (batch.empty()) return;
        std::vector<std::uint32_t> ordered = batch;
        std::stable_sort(ordered.begin(), ordered.end(), [&](std::uint32_t sa, std::uint32_t sb) {
            const auto& a = geom_hot[sa];
            const auto& b = geom_hot[sb];
            const auto ka = (std::uint64_t{format_key(a.format)} << 1) | a.short_indices;
            const auto kb = (std::uint64_t{format_key(b.format)} << 1) | b.short_indices;
            return ka < kb;
        });
        struct Chunk { std::size_t begin, end, vert_offset, idx_offset; std::int32_t base_vertex; };
        std::vector<Chunk> chunks;
        std::size_t total = 0;
        for (std::size_t i = 0; i < ordered.size();) {
            const auto& first_g = geom_hot[ordered[i]];
            const auto fkey = format_key(first_g.format);
            const bool is_short = first_g.short_indices;
            const std::size_t stride = first_g.format.stride;
            // Leave 0xffff unused even when the context has fixed-index restart enabled.
            const std::uint64_t max_verts = is_short ? 65535u : 0x7fffffffu;
            std::size_t j = i;
            std::uint64_t verts = 0;
            std::size_t idx_bytes = 0;
            while (j < ordered.size()) {
                const auto s = ordered[j];
                const auto& g = geom_hot[s];
                if (format_key(g.format) != fkey || g.short_indices != is_short) break;
                if (j != i && verts + g.vertex_count > max_verts) break;
                verts += g.vertex_count;
                idx_bytes += geom_cold[s].data.size() - g.index_offset;
                ++j;
            }
            const std::size_t vert_offset = (total + stride - 1) / stride * stride;
            const std::size_t idx_offset = (vert_offset + std::size_t(verts) * stride + 3) & ~std::size_t{3};
            chunks.push_back({i, j, vert_offset, idx_offset, static_cast<std::int32_t>(vert_offset / stride)});
            total = idx_offset + idx_bytes;
            i = j;
        }
        auto packed = std::make_shared<std::vector<std::uint8_t>>(total, 0);
        std::size_t arena_slot = 0;
        while (arena_slot < arenas.size() && arenas[arena_slot].buffer) ++arena_slot;
        if (arena_slot == arenas.size()) arenas.emplace_back();
        auto& a = arenas[arena_slot];
        a.buffer = take(Kind::buffer);
        a.capacity = total; a.live = 0;
        for (const auto& c : chunks) {
            std::size_t v_pos = c.vert_offset;
            std::size_t i_pos = c.idx_offset;
            std::uint32_t v_off = 0;
            for (std::size_t k = c.begin; k < c.end; ++k) {
                const auto s = ordered[k];
                auto& g = geom_hot[s];
                auto& cold = geom_cold[s];
                const std::size_t v_bytes = std::size_t{g.vertex_count} * g.format.stride;
                const std::size_t i_bytes = cold.data.size() - g.index_offset;
                std::memcpy(packed->data() + v_pos, cold.data.data(), v_bytes);
                if (!v_off) {
                    std::memcpy(packed->data() + i_pos, cold.data.data() + g.index_offset, i_bytes);
                } else if (g.short_indices) {
                    const auto* src = cold.data.data() + g.index_offset;
                    auto* dst = packed->data() + i_pos;
                    for (std::uint32_t n = 0; n < g.index_count; ++n) {
                        std::uint16_t idx;
                        std::memcpy(&idx, src + n * 2, 2);
                        idx = static_cast<std::uint16_t>(idx + v_off);
                        std::memcpy(dst + n * 2, &idx, 2);
                    }
                } else {
                    const auto* src = cold.data.data() + g.index_offset;
                    auto* dst = packed->data() + i_pos;
                    for (std::uint32_t n = 0; n < g.index_count; ++n) {
                        std::uint32_t idx;
                        std::memcpy(&idx, src + n * 4, 4);
                        idx += v_off;
                        std::memcpy(dst + n * 4, &idx, 4);
                    }
                }
                if (from_loose) { retire_buffer(g.buffer); loose_bytes -= g.payload; }
                g.buffer = a.buffer;
                g.arena = static_cast<std::int32_t>(arena_slot);
                g.base_vertex = c.base_vertex;
                g.vertex_base = v_off;
                g.index_offset = static_cast<std::uint32_t>(i_pos);
                if (v_off) for (auto& cluster : cold.clusters) { cluster.low += v_off; cluster.high += v_off; }
                a.live += g.payload;
                if (!g.retired) stats.geometry_bytes -= cold.data.size();
                cold.bytes -= cold.data.size();
                std::vector<std::uint8_t>().swap(cold.data);
                v_pos += v_bytes;
                i_pos += i_bytes;
                v_off += g.vertex_count;
            }
        }
        pending.push_back([buffer = a.buffer, packed] {
            sync_stats::Task timed("seg: geometry arena data");
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(packed->size()), packed->data(), GL_STATIC_DRAW);
        });
    }
    // Packs loose entries inserted before this frame into one new arena. The arena is
    // written once before any draw uses it, so no submitted buffer is modified.
    void pack_loose() {
        std::vector<std::uint32_t> settled;
        for (auto s : loose) if (geom_hot[s].inserted < frame) settled.push_back(s);
        if (!settled.empty() && (settled.size() >= 64 || loose_bytes >= (1u << 20))) {
            pack_into_arena(settled, true);
            loose.erase(std::remove_if(loose.begin(), loose.end(), [&](std::uint32_t s) { return geom_hot[s].arena >= 0; }), loose.end());
        }
        release_sparse_arena();
    }
    // Uploads geometries inserted during the open segment, packing multi-mesh batches
    // straight into an arena to avoid per-mesh buffers, VAOs and deferred repacking.
    void flush_pending_loose() {
        if (pending_loose.empty()) return;
        std::vector<std::uint32_t> orig_index_offset(pending_loose.size());
        for (std::size_t i = 0; i < pending_loose.size(); ++i) {
            auto& g = geom_hot[pending_loose[i]];
            orig_index_offset[i] = g.index_offset;
            g.pending_index = -1;
        }
        bool packed_batch = false;
        if (pending_loose.size() >= 2) {
            pack_into_arena(pending_loose, false);
            packed_batch = true;
        } else {
            const auto s = pending_loose[0];
            auto& g = geom_hot[s];
            g.buffer = take(Kind::buffer);
            auto data = std::make_shared<std::vector<std::uint8_t>>(geom_cold[s].data);
            pending.push_back([buffer = g.buffer, data = std::move(data)] {
                sync_stats::Task timed("seg: geometry data");
                glBindVertexArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, buffer);
                glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(data->size()), data->data(), GL_STATIC_DRAW);
            });
            loose.push_back(s);
            loose_bytes += g.payload;
        }
        for (auto& r : records) {
            if (!r.resident || r.geometry.pending_index < 0) continue;
            const auto idx = static_cast<std::size_t>(r.geometry.pending_index);
            const auto& g = geom_hot[pending_loose[idx]];
            const std::uint32_t delta = r.geometry.index_offset - orig_index_offset[idx];
            r.geometry.buffer = g.buffer;
            r.geometry.base_vertex = g.base_vertex;
            r.geometry.index_offset = g.index_offset + delta;
            r.low += g.vertex_base;
            r.high += g.vertex_base;
            r.geometry.pending_index = -1;
        }
        if (packed_batch && records.size() >= 2) {
            std::size_t out = 0;
            for (std::size_t i = 1; i < records.size(); ++i) {
                if (can_merge_resident(records[out], records[i])) {
                    records[out].count += records[i].count;
                    records[out].low = std::min(records[out].low, records[i].low);
                    records[out].high = std::max(records[out].high, records[i].high);
                } else if (++out != i) {
                    records[out] = records[i];
                }
            }
            records.resize(out + 1);
        }
        pending_loose.clear();
    }
    // Arenas only shrink when empty; once dead space dominates, the sparsest arena's
    // entries are dropped and reconverted on their next use.
    void release_sparse_arena() {
        std::size_t capacity = 0, live = 0, sparsest = arenas.size();
        for (std::size_t i = 0; i < arenas.size(); ++i) if (arenas[i].buffer) {
            capacity += arenas[i].capacity; live += arenas[i].live;
            if (sparsest == arenas.size() || arenas[i].live * arenas[sparsest].capacity < arenas[sparsest].live * arenas[i].capacity) sparsest = i;
        }
        if (sparsest == arenas.size() || capacity < (8u << 20) || capacity < 2 * live) return;
        for (std::uint32_t s = 0; s < geom_hot.size(); ++s)
            if (geom_hot[s].live && !geom_hot[s].retired && geom_hot[s].arena == static_cast<std::int32_t>(sparsest) &&
                geom_hot[s].segment != segment)
                erase_geometry(s);
    }
    void bind_format(const StreamFormat& f, std::uintptr_t base, bool fresh_vao = false) {
        const auto stride = static_cast<GLsizei>(f.stride);
        auto pointer = [&](std::size_t offset) { return reinterpret_cast<const void*>(base + offset); };
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, pointer(0));
        for (unsigned i = 0; i < 3; ++i) {
            if (f.registers) {
                glEnableVertexAttribArray(1 + i);
                glVertexAttribPointer(1 + i, 4, GL_SHORT, GL_FALSE, stride, pointer(f.register_offset() + i * 8u));
            } else if (i < f.normal_vectors) {
                glEnableVertexAttribArray(1 + i);
                glVertexAttribPointer(1 + i, 3, GL_FLOAT, GL_FALSE, stride, pointer(f.normal_offset() + i * 12u));
            } else if (!fresh_vao) glDisableVertexAttribArray(1 + i);
        }
        if (f.registers) {
            glEnableVertexAttribArray(15);
            glVertexAttribPointer(15, 4, GL_SHORT, GL_FALSE, stride, pointer(f.register_offset() + 24u));
        } else if (!fresh_vao) glDisableVertexAttribArray(15);
        for (unsigned c = 0; c < 2; ++c) {
            if (f.colors & (1u << c)) {
                glEnableVertexAttribArray(4 + c);
                glVertexAttribPointer(4 + c, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, pointer(f.color_offset(c)));
            } else if (!fresh_vao) glDisableVertexAttribArray(4 + c);
        }
        for (unsigned t = 0; t < 8; ++t) {
            if (f.texcoords & (1u << t)) {
                glEnableVertexAttribArray(6 + t);
                glVertexAttribPointer(6 + t, 2, GL_FLOAT, GL_FALSE, stride, pointer(f.texcoord_offset(t)));
            } else if (!fresh_vao) glDisableVertexAttribArray(6 + t);
        }
        if (f.matrices) {
            glEnableVertexAttribArray(14);
            glVertexAttribIPointer(14, 3, GL_UNSIGNED_INT, stride, pointer(f.matrix_offset()));
        } else if (!fresh_vao) glDisableVertexAttribArray(14);
    }
    // Uploads the converted draw into resident buffers; ~0u when it cannot be cached.
    std::uint32_t insert_geometry(const State& state, const Draw& draw, MemoryReader& memory, std::uint64_t hash,
                                  const StreamFormat& format, const StreamResult& result, std::uint64_t epoch) {
        if (!spans.viewed) return ~0u;
        GeometryHot g;
        GeometryCold cold;
        g.hash = hash; g.hash2 = draw_hash2; g.key_hash = geometry_key_hash;
        g.key_hash2 = geometry_key_hash2; g.format = format;
        g.fifo_size = static_cast<std::uint32_t>(draw.vertices.size);
        cold.key = materialize_geometry_key();
        cold.fifo.assign(draw.vertices.data, draw.vertices.data + draw.vertices.size);
        g.vertex_count = result.vertices; g.index_count = result.indices;
        std::size_t span_bytes = 0;
        for (unsigned a = 0; a < 12; ++a) {
            const auto& s = spans.arrays[a];
            if (s.first == s.end) continue;
            const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + a));
            const auto view = array_view_of(memory, base, epoch);
            if (!view.bytes.data || !same_encoding(view, s.native_unit, s.host_order) || s.end > view.bytes.size) return ~0u;
            const auto generation = memory.range_generation(view, base + s.first, s.end - s.first);
            const SpanHot sh{base, static_cast<std::uint32_t>(s.first), static_cast<std::uint32_t>(s.end),
                             generation, s.native_unit, s.host_order};
            if (g.span_count < inline_span_limit) g.inline_spans[g.span_count] = sh;
            else cold.extra_spans.push_back(sh);
            ++g.span_count;
            cold.span_bytes.emplace_back(view.bytes.data + s.first, view.bytes.data + s.end);
            span_bytes += s.end - s.first;
            g.volatile_data |= !generation || volatile_bases.count(base) != 0;
        }
        // Never retain old converted vertices under a newer source snapshot.
        if (epoch && epoch != memory.write_epoch()) return ~0u;
        if (!epoch || g.volatile_data) {
            // A range generation first queried after conversion cannot vouch
            // for the earlier reads. Confirm the conversion on cold insertion
            // only. Epoch-tracked, nonvolatile arrays skip this pass.
            std::vector<std::uint8_t> check_vertices;
            std::vector<std::uint32_t> check_indices;
            if (!append_stream_vertices(state, draw, memory, format, check_vertices, check_indices, 0) ||
                check_vertices != geometry_vertices || check_indices != geometry_indices) return ~0u;
        }
        g.phase = static_cast<std::uint8_t>(hash & full_check_period);
        merge_identical_vertices(geometry_vertices, geometry_indices, format.stride);
        g.vertex_count = static_cast<std::uint32_t>(geometry_vertices.size() / format.stride);
        if (!format.matrices) {
            g.box = bounds(geometry_vertices.data(), g.vertex_count, format.stride); g.boxed = true;
            constexpr std::uint32_t cluster_indices = 3 * 256;
            if (g.index_count >= 4 * cluster_indices) {
                for (std::uint32_t first = 0; first < g.index_count; first += cluster_indices) {
                    const auto count = std::min(cluster_indices, g.index_count - first);
                    std::array<float, 6> box{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
                    std::uint32_t low = ~0u, high = 0;
                    for (std::uint32_t i = first; i < first + count; ++i) {
                        float position[3];
                        std::memcpy(position, geometry_vertices.data() + std::size_t{geometry_indices[i]} * format.stride, sizeof position);
                        for (unsigned k = 0; k < 3; ++k) { box[k] = std::min(box[k], position[k]); box[3 + k] = std::max(box[3 + k], position[k]); }
                        low = std::min(low, geometry_indices[i]); high = std::max(high, geometry_indices[i]);
                    }
                    cold.clusters.push_back({first, count, box, low, high});
                }
                g.has_clusters = !cold.clusters.empty();
            }
        }
        g.short_indices = g.vertex_count <= 65535;
        const auto index_bytes = std::size_t{g.index_count} * (g.short_indices ? 2 : 4);
        cold.bytes = sizeof(GeometryHot) + sizeof(GeometryCold) + cold.fifo.size() + geometry_vertices.size() + index_bytes +
                     cold.key.size() * 4 + g.span_count * sizeof(SpanHot) + span_bytes;
        if (cold.bytes > limits.geometry_bytes) return ~0u;
        const auto vertex_bytes = (geometry_vertices.size() + 15) & ~std::size_t{15};
        cold.data.assign(vertex_bytes + index_bytes, 0);
        std::memcpy(cold.data.data(), geometry_vertices.data(), geometry_vertices.size());
        if (g.short_indices) for (std::size_t i = 0; i < geometry_indices.size(); ++i) {
            const auto narrow = static_cast<std::uint16_t>(geometry_indices[i]);
            std::memcpy(cold.data.data() + vertex_bytes + i * 2, &narrow, 2);
        } else std::memcpy(cold.data.data() + vertex_bytes, geometry_indices.data(), index_bytes);
        g.payload = static_cast<std::uint32_t>(cold.data.size());
        g.index_offset = static_cast<std::uint32_t>(vertex_bytes);
        cold.bytes += cold.data.size(); // CPU copy until packed.
        g.buffer = 0;
        g.pending_index = static_cast<std::int32_t>(pending_loose.size());
        g.inserted = frame;
        g.segment = segment;
        g.used = ++sequence;
        g.live = true;
        prepare_append(pending_loose);
        geometry_index.prepare_insert();
        if (source.generation) geometry_pointers.prepare_insert();
        std::uint32_t slot;
        if (!geom_free.empty()) {
            slot = geom_free.back();
            geom_free.pop_back();
            geom_hot[slot] = std::move(g);
            geom_cold[slot] = std::move(cold);
        } else {
            slot = static_cast<std::uint32_t>(geom_hot.size());
            prepare_append(geom_hot);
            prepare_append(geom_cold);
            geom_hot.push_back(std::move(g));
            geom_cold.push_back(std::move(cold));
        }
        ++live_geometries;
        geometry_index.emplace(hash, slot);
        stats.geometry_bytes += geom_cold[slot].bytes;
        ++stats.geometry_misses;
        pending_loose.push_back(slot);
        if (source.generation) name_geometry(slot);
        source_inserted();
        evict_geometry();
        return slot;
    }
    bool unstable(std::uint64_t hash) const {
        const auto found = unstable_geometry.find(hash);
        return found != unstable_geometry.end() && found->second >= 2;
    }
    void evict_geometry() {
        while (live_geometries > limits.geometries || stats.geometry_bytes > limits.geometry_bytes) {
            std::uint32_t oldest = ~0u;
            std::uint64_t oldest_used = ~std::uint64_t{0};
            for (std::uint32_t s = 0, n = static_cast<std::uint32_t>(geom_hot.size()); s < n; ++s) {
                const auto& g = geom_hot[s];
                if (g.live && !g.retired && g.segment != segment && g.used < oldest_used) {
                    oldest = s;
                    oldest_used = g.used;
                }
            }
            if (oldest == ~0u) return; // Everything is named by pending records.
            erase_geometry(oldest);
        }
    }
    static std::array<float, 6> bounds(const std::uint8_t* records, std::size_t count, std::size_t stride) {
        std::array<float, 6> box{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
        for (std::size_t v = 0; v < count; ++v) {
            float position[3];
            std::memcpy(position, records + v * stride, sizeof position);
            for (unsigned k = 0; k < 3; ++k) { box[k] = std::min(box[k], position[k]); box[3 + k] = std::max(box[3 + k], position[k]); }
        }
        return box;
    }
    // True when every corner of the box, transformed by the 3x4 rows m and the XF
    // projection, lies beyond one clip plane; such geometry produces no fragments.
    // Disabled clipping and non-finite values never cull.
    static bool outside_clip(const State& state, const float* m, const std::array<float, 6>& box) {
        if (state.xf(0x1005)) return false;
        float p[6];
        for (unsigned i = 0; i < 6; ++i) { const auto word = state.xf(static_cast<std::uint16_t>(0x1020 + i)); std::memcpy(&p[i], &word, 4); }
        const bool ortho = state.xf(0x1026) != 0;
        unsigned common = 0x3f;
        for (unsigned c = 0; c < 8 && common; ++c) {
            const float x = box[c & 1 ? 3 : 0], y = box[c & 2 ? 4 : 1], z = box[c & 4 ? 5 : 2];
            const float ex = m[0] * x + m[1] * y + m[2] * z + m[3];
            const float ey = m[4] * x + m[5] * y + m[6] * z + m[7];
            const float ez = m[8] * x + m[9] * y + m[10] * z + m[11];
            const float cx = ex * p[0] + (ortho ? p[1] : ez * p[1]);
            const float cy = ey * p[2] + (ortho ? p[3] : ez * p[3]);
            const float cz = 2 * (ez * p[4] + p[5]);
            const float cw = ortho ? 1.0f : -ez;
            // A relative margin keeps geometry the GPU might still rasterize at the edge.
            const float w = cw + std::fabs(cw) * 1e-4f;
            unsigned out = 0;
            if (cx < -w) out |= 1;
            if (cx > w) out |= 2;
            if (cy < -w) out |= 4;
            if (cy > w) out |= 8;
            if (cz + cw < -w) out |= 16;
            if (cz + cw > w) out |= 32;
            common &= out;
        }
        return common != 0;
    }
    bool outside_clip(const State& state, unsigned row, const std::array<float, 6>& box) const {
        float m[12];
        std::memcpy(m, state.xf_data() + row * 4, sizeof m);
        return outside_clip(state, m, box);
    }
    // Small draws without per-vertex matrices, such as particle quads, are tested from their
    // positions alone, before any program, state or vertex conversion work. Positions are
    // dequantized as conversion does. Larger draws keep their cached boxes.
    bool early_outside_clip(const State& state, const Draw& draw, MemoryReader& memory) const {
        std::array<float, 6> box;
        return position_box(state, draw, memory, box) && outside_clip(state, state.matrix_index(0), box);
    }
    // Object-space bounds of a small single-matrix draw's positions; false when not read.
    bool position_box(const State& state, const Draw& draw, MemoryReader& memory, std::array<float, 6>& out) const {
        const auto& position = draw.layout.position;
        if (draw.merged() || position.mode == AttributeMode::none || position.format > 4 || draw.vertex_count < 3 ||
            draw.vertex_count > 64)
            return false;
        for (bool explicit_index : draw.layout.matrix_indices) if (explicit_index) return false;
        const unsigned row = state.matrix_index(0);
        if (row > 61 || draw.vertices.size < std::size_t{draw.vertex_count} * draw.layout.stride) return false;
        const unsigned size = position.format < 2 ? 1 : position.format < 4 ? 2 : 4;
        const bool direct = position.mode == AttributeMode::direct;
        MemoryArrayView array;
        std::uint32_t stride = 0;
        if (!direct) {
            array = array_view_of(memory, state.cp(0xa0));
            stride = state.cp(0xb0) & 255;
            if (!array.bytes.data || (array.native_unit && !array.host_order && array.native_unit != size)) return false;
        }
        const bool native = array.host_order ? size > 1 : array.native_unit != 0;
        const float scale = fraction_scale(position.format < 2 && !draw.layout.byte_dequant ? 0 : position.fraction_bits);
        const auto component = [&](const std::uint8_t* b) {
            switch (position.format) {
            case 0: return b[0] * scale;
            case 1: return static_cast<std::int8_t>(b[0]) * scale;
            case 2: case 3: {
                std::uint16_t word;
                if (native) std::memcpy(&word, b, 2);
                else word = static_cast<std::uint16_t>(b[0] << 8 | b[1]);
                return (position.format == 3 ? int{static_cast<std::int16_t>(word)} : int{word}) * scale;
            }
            default: {
                std::uint32_t word;
                if (native) std::memcpy(&word, b, 4);
                else word = std::uint32_t{b[0]} << 24 | std::uint32_t{b[1]} << 16 | std::uint32_t{b[2]} << 8 | b[3];
                float value;
                std::memcpy(&value, &word, 4);
                return value;
            }
            }
        };
        const std::size_t bytes = std::size_t{size} * position.components;
        // Two-component positions have z = 0.
        const float z = position.components == 3 ? INFINITY : 0.0f;
        std::array<float, 6> box{{INFINITY, INFINITY, z, -INFINITY, -INFINITY, -z}};
        if (position.format == 4 && position.components == 3 && !direct) {
            // Float positions through an index: the common case reads three words per vertex.
            const bool short_index = position.mode == AttributeMode::index16;
            const auto* data = draw.vertices.data;
            for (std::size_t v = 0; v < draw.vertex_count; ++v, data += draw.layout.stride) {
                const unsigned element = short_index ? unsigned{data[0]} << 8 | data[1] : data[0];
                if (element == (short_index ? 0xffffu : 0xffu)) return false;
                const std::uint64_t at = std::uint64_t{element} * stride;
                if (at > array.bytes.size || bytes > array.bytes.size - at || (native && (at & (size - 1)))) return false;
                const auto* in = array.bytes.data + at;
                std::uint32_t words[3];
                std::memcpy(words, in, 12);
                float values[3];
                for (unsigned k = 0; k < 3; ++k) {
                    // Native words are in host order; GX data is big-endian.
                    const bool swap = !native && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;
                    const std::uint32_t word = swap ? __builtin_bswap32(words[k]) : words[k];
                    std::memcpy(&values[k], &word, 4);
                }
                for (unsigned k = 0; k < 3; ++k) {
                    box[k] = std::min(box[k], values[k]);
                    box[3 + k] = std::max(box[3 + k], values[k]);
                }
            }
            out = box;
            return true;
        }
        for (std::size_t v = 0; v < draw.vertex_count; ++v) {
            const auto* data = draw.vertices.data + v * draw.layout.stride;
            if (!direct) {
                const bool short_index = position.mode == AttributeMode::index16;
                const unsigned element = short_index ? unsigned{data[0]} << 8 | data[1] : data[0];
                if (element == (short_index ? 0xffffu : 0xffu)) return false;
                const std::uint64_t at = std::uint64_t{element} * stride;
                if (at > array.bytes.size || bytes > array.bytes.size - at || (native && (at & (size - 1)))) return false;
                data = array.bytes.data + at;
            }
            for (unsigned k = 0; k < position.components; ++k) {
                const float value = component(data + size * k);
                box[k] = std::min(box[k], value);
                box[3 + k] = std::max(box[3 + k], value);
            }
        }
        out = box;
        return true;
    }
    // True when the draw provably writes no pixel: its scissor reaches past the viewport, but
    // the screen bounds of its position box miss the scissor. GX rasterizes only inside the
    // scissor, and with W > 0 at every corner the box projects inside the corners' bounds.
    // Lines and points widen past their positions and are never discarded.
    bool misses_scissor(const State& state, const Draw& draw, MemoryReader& memory) const {
        std::array<float, 6> box;
        if (line_point(draw) || !position_box(state, draw, memory, box)) return false;
        float m[12], p[6], v[6];
        std::memcpy(m, state.xf_data() + state.matrix_index(0) * 4, sizeof m);
        for (unsigned i = 0; i < 6; ++i) {
            auto word = state.xf(static_cast<std::uint16_t>(0x1020 + i)); std::memcpy(&p[i], &word, 4);
            word = state.xf(static_cast<std::uint16_t>(0x101a + i)); std::memcpy(&v[i], &word, 4);
        }
        const bool ortho = state.xf(0x1026) != 0;
        float low[2] = {INFINITY, INFINITY}, high[2] = {-INFINITY, -INFINITY};
        for (unsigned c = 0; c < 8; ++c) {
            const float x = box[c & 1 ? 3 : 0], y = box[c & 2 ? 4 : 1], z = box[c & 4 ? 5 : 2];
            const float ex = m[0] * x + m[1] * y + m[2] * z + m[3];
            const float ey = m[4] * x + m[5] * y + m[6] * z + m[7];
            const float ez = m[8] * x + m[9] * y + m[10] * z + m[11];
            const float w = ortho ? 1.0f : -ez;
            if (!std::isfinite(w) || !(w > 0)) return false;
            const float screen[2] = {(ex * p[0] + (ortho ? p[1] : ez * p[1])) / w * v[0] + v[3],
                                     (ey * p[2] + (ortho ? p[3] : ez * p[3])) / w * v[1] + v[4]};
            for (unsigned a = 0; a < 2; ++a) {
                if (!std::isfinite(screen[a])) return false;
                low[a] = std::min(low[a], screen[a]); high[a] = std::max(high[a], screen[a]);
            }
        }
        // Viewport and scissor share the quad offset, so both compare in GX screen units.
        // A scissor the offset wraps past 2048 keeps the rejection.
        const std::uint32_t words[2] = {state.bp(0x20), state.bp(0x21)}, offset = state.bp(0x59);
        for (unsigned a = 0; a < 2; ++a) {
            const int first = int((words[0] >> (a ? 0 : 12)) & 0x7ff), last = int((words[1] >> (a ? 0 : 12)) & 0x7ff);
            const int q = int((offset >> (a ? 10 : 0)) & 0x3ff) * 2;
            if (first - q + 2048 < (a ? EfbLayout::rows : EfbLayout::width)) return false;
            // A pixel is written when its centre is covered; edges on the boundary cover none.
            if (high[a] <= float(first) || low[a] >= float(last + 1)) return true;
        }
        return false;
    }
    // True when a quad, given as eye positions, is a rectangle on the screen that covers every pixel
    // of the draw's scissor in the strip, and replaces colour and alpha there.
    static bool covers_scissor(const State& state, const std::uint8_t* eyes, std::uint32_t count, std::uint32_t index_count,
                               std::size_t stride, const DrawStateView& s) {
        const auto& r = s.raster;
        if (count != 4 || index_count != 6 || !r.strip || r.split || r.cull || !r.color_write || !s.alpha_write || r.alpha_factors ||
            (r.blend && (r.subtract || r.source_factor != 1 || r.destination_factor != 0)) || (r.depth_test && r.depth_compare != 7) ||
            r.scissor.width <= 0 || r.scissor.height <= 0 || !state.xf(0x1026) || state.xf(0x1005))
            return false;
        float p[6];
        for (unsigned i = 0; i < 6; ++i) { const auto word = state.xf(static_cast<std::uint16_t>(0x1020 + i)); std::memcpy(&p[i], &word, 4); }
        float x[4], y[4];
        for (unsigned v = 0; v < 4; ++v) {
            float eye[3];
            std::memcpy(eye, eyes + v * stride, sizeof eye);
            const float z = eye[2] * p[4] + p[5]; // GX depth: -1 to 0.
            if (!(z >= -1 && z <= 0)) return false;
            x[v] = r.viewport.x + (eye[0] * p[0] + p[1] + 1) * 0.5f * r.viewport.width;
            y[v] = r.viewport.y + (eye[1] * p[2] + p[3] + 1) * 0.5f * r.viewport.height;
        }
        if (!((x[0] == x[1] && y[1] == y[2] && x[2] == x[3] && y[3] == y[0]) || (y[0] == y[1] && x[1] == x[2] && y[2] == y[3] && x[3] == x[0])))
            return false;
        // Covering the centres of the outer pixels is enough; a quarter pixel absorbs rounding.
        const auto covers = [](float a, float b, int first, int size) { return std::min(a, b) <= first + 0.25f && std::max(a, b) >= first + size - 0.25f; };
        return covers(x[0], x[2], r.scissor.x, r.scissor.width) && covers(y[0], y[2], r.scissor.y, r.scissor.height);
    }
    // The strip tile the recorded draws make, if they do.
    std::optional<StripTile> strip_tile() const {
        if (!first_covers || records.empty() || records.size() > 8 || target.divisor != 1 || !target.strip_tile) return {};
        const auto& first = raster_states[states[records[0].state].raster].raster;
        if (first.scissor.width > EfbLayout::width / 2) return {};
        const StripTile tile{first.scissor, first.depth_test && first.depth_write};
        for (const auto& r : records) {
            const auto& raster = raster_states[states[r.state].raster].raster;
            const auto& s = raster.scissor;
            // Range-adjusted fog reads the pixel's column.
            if (!r.program->plan->fast || !raster.strip || raster.split || raster.fog.range || (raster.depth_test && raster.depth_compare != 7 && !tile.depth) ||
                (raster.depth_test && raster.depth_write && !tile.depth) || s.x < first.scissor.x || s.y < first.scissor.y ||
                s.x + s.width > first.scissor.x + first.scissor.width || s.y + s.height > first.scissor.y + first.scissor.height)
                return {};
        }
        if (fast_alpha_test(records[0].program->plan->tev)) return {};
        return tile;
    }
    static bool line_point(const Draw& draw) { return draw.primitive == 0xa8 || draw.primitive == 0xb0 || draw.primitive == 0xb8; }
    // The setup unit's size and texture offsets for a line or point draw. An offset is
    // applied to the input coordinate through the inverse of an affine texgen.
    static LinePointSetup line_point_setup(const State& state, const DirectProgram& plan, std::uint8_t primitive) {
        LinePointSetup setup;
        const auto value = [&](std::uint16_t address) { const auto word = state.xf(address); float f; std::memcpy(&f, &word, 4); return f; };
        for (unsigned i = 0; i < 6; ++i) setup.projection[i] = value(static_cast<std::uint16_t>(0x1020 + i));
        setup.orthographic = state.xf(0x1026) != 0;
        setup.viewport_x = value(0x101a);
        setup.viewport_y = value(0x101b);
        const bool points = primitive == 0xb8;
        const auto sizes = state.bp(0x22);
        setup.size = static_cast<float>((sizes >> (points ? 8 : 0)) & 255) / 6;
        const float amount = line_point_texture_offset((sizes >> (points ? 19 : 16)) & 7);
        if (!amount) return setup;
        const auto& transform = plan.transform;
        std::array<bool, 8> used{};
        for (unsigned i = 0; i < transform.texgen_count; ++i) {
            if (!((state.bp(static_cast<std::uint8_t>(0x30 + 2 * i)) >> (points ? 19 : 18)) & 1)) continue;
            const auto& g = transform.texgens[i];
            if (g.type != 0 || g.source_row < 5 || g.source_row > 12 || g.projected || g.normalize || g.input_abc1)
                throw std::runtime_error("GX line and point texture offsets need an affine texgen from a texture coordinate");
            float m[8], q[12];
            std::memcpy(m, state.xf_data() + state.matrix_index(static_cast<std::uint8_t>(1 + i)) * 4, sizeof m);
            float a = m[0], b = m[1], c = m[4], d = m[5];
            if (transform.dual_texture) {
                std::memcpy(q, state.xf_data() + 0x500 + g.post_row * 4, sizeof q);
                if (q[8] || q[9]) throw std::runtime_error("GX line and point texture offsets need an affine post-transform");
                const float pa = q[0] * a + q[1] * c, pb = q[0] * b + q[1] * d, pc = q[4] * a + q[5] * c, pd = q[4] * b + q[5] * d;
                a = pa; b = pb; c = pc; d = pd;
            }
            const float det = a * d - b * c;
            if (!std::isfinite(det) || !det) throw std::runtime_error("GX line and point texture offsets need an invertible texgen");
            const std::array<float, 4> offset{{d * amount / det, -c * amount / det, -b * amount / det, a * amount / det}};
            const unsigned input = g.source_row - 5u;
            if (used[input] && setup.offsets[input] != offset)
                throw std::runtime_error("GX line and point texture offsets disagree on a shared input coordinate");
            used[input] = true;
            setup.offsets[input] = offset;
        }
        return setup;
    }
    bool draw_batched(Program& base, const State& state, const Draw& draw, MemoryReader& memory, TextureCmprModel cmpr) {
        const auto format = stream_format(draw.layout);
        const bool expanded = line_point(draw);
        if (draw.merged() || (!expanded && draw.vertex_count > 64) || format.matrices) return false;
        const unsigned pn = state.matrix_index(0);
        if (pn > 61) return false;
        const auto& transform = base.plan->transform;
        for (unsigned i = 0; i < transform.texgen_count; ++i) {
            if (transform.texgens[i].type >= 2) continue;
            const unsigned row = state.matrix_index(static_cast<std::uint8_t>(1 + i));
            if (row + 3 > pn && row < pn + 3) return false;
        }
        Program* p = batched_program(base, state, draw);
        if (!p) return false;
        auto setup = expanded ? line_point_setup(state, *p->plan, draw.primitive) : LinePointSetup{};
        // A line thinner than a rendered pixel would break up.
        if (target.divisor > 1) setup.size = std::max(setup.size, float(target.divisor));
        std::uint32_t planned_index;
        if (last_state_matches(state, *p, cmpr, expanded)) {
            planned_index = last_state.index;
            ++stats.state_hits; ++stats.state_reuses;
        } else {
            const auto status = plan_state(state, *p, cmpr, planned_index, expanded);
            if (!status) {
                if (status.error == DrawError::guard_band && misses_scissor(state, draw, memory)) { ++stats.culled_draws; return true; }
                throw std::runtime_error(status.message);
            }
            set_last_state(state, *p, planned_index, cmpr, expanded);
        }
        if (!(batch.valid && batch.program == p && batch.segment == segment && batch.frame == frame &&
              batch.state == planned_index && batch.tex_rev == state.texture_binding_revision() &&
              batch.expanded == expanded && !limits.verify_textures)) {
            std::array<GLuint, 8> names{}, samplers_used{};
            const auto planned = state_view(planned_index);
            for (unsigned m = p->maps; m; m &= m - 1) {
                const unsigned map = __builtin_ctz(m);
                names[map] = texture(state, map, planned.textures[map], memory, cmpr, z_texture_map(*p->plan, map));
                samplers_used[map] = sampler(planned.textures[map].sampler);
            }
            const auto ts_idx = intern_texture_set(names, samplers_used);
            batch = {true, segment, frame, p, planned_index, ts_idx, names, samplers_used, expanded,
                     batched_zero_alpha_exact(*p->plan, planned.raster_state) ? batched_zero_alpha : 0u,
                     state.texture_binding_revision()};
        }
        // Batched programs read no position or normal matrix, and only the material lanes of
        // channels with a register material: blocks that differ elsewhere are shared.
        std::array<std::uint32_t, 3> latches;
        // A later split-stream instance join reads draw_rows even on a uniform
        // cache hit. These rows omit the position and normal matrices.
        last_uniform.valid = false;
        pack_matrix_rows(state, p->plan->transform, true, latches);
        const Blocks blocks{matrix_block(), shared_offset(state, *p, 0), post_offset(state, *p)};
        // The batched vertex: eye position, colours, texture coordinates, TEV registers. Normals
        // are dropped; with vertex materials, colour c holds what channel c reads, its register
        // material parts written over it.
        const auto materials = p->plan->vertex_materials;
        auto batched = format;
        batched.normal_vectors = 0;
        if (materials) batched.colors = 3;
        batched.registers = true;
        batched.stride = static_cast<std::uint16_t>(batched.texcoord_offset(8) + 32);
        std::array<std::array<std::uint8_t, 4>, 2> material{};
        std::array<unsigned, 2> color_source{};
        for (unsigned c = 0; c < 2; ++c) {
            const auto word = state.xf(static_cast<std::uint16_t>(0x100c + c));
            material[c] = {{std::uint8_t(word >> 24), std::uint8_t(word >> 16), std::uint8_t(word >> 8), std::uint8_t(word)}};
            color_source[c] = transform_vertex_color_source(transform, c);
        }
        const std::size_t color_bytes = format.texcoord_offset(0) - format.color_offset(0);
        const std::size_t texcoord_bytes = format.texcoord_offset(8) - format.texcoord_offset(0);
        const std::size_t prev_vertices = vertices.size();
        const bool created_run = runs.empty() || runs.back().format != batched;
        auto& run = ensure_run(batched);
        const auto low = run.vertices;
        batch_vertices.clear();
        const auto result = expanded ? append_stream_records(state, draw, memory, format, batch_vertices)
                                     : append_converted(state, draw, memory, format, batch_vertices, indices, run.vertices);
        if (!result) throw std::runtime_error(result.message);
        const auto& registers = cached_tev(state).registers;
        static_assert(sizeof registers == 32, "four signed RGBA registers");
        float m[12];
        std::memcpy(m, state.xf_data() + pn * 4, sizeof m);
        const StreamEyeTransform eye_transform(m);
        std::array<float, 6> eye_bounds{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
        static const bool verify_eye = std::getenv("STARLET_VERIFY_STREAM") != nullptr;
        // Line and point records are expanded into quads after the eye transform.
        auto& target = expanded ? expansion : vertices;
        const auto at = expanded ? 0 : vertices.size();
        target.resize(at + std::size_t{result.vertices} * batched.stride);
        // Fog per vertex is exact only where every fragment sees the vertices' depth.
        const auto& fog = p->plan->fog;
        bool one_depth = limits.vertex_fog && !expanded && (fog & 7) && !(fog & 16) && !p->plan->z_texture.op;
        std::uint32_t depth = 0;
        for (std::uint32_t v = 0; v < result.vertices; ++v) {
            auto* out = target.data() + at + std::size_t{v} * batched.stride;
            const auto* in = batch_vertices.data() + std::size_t{v} * format.stride;
            float position[3];
            std::memcpy(position, in, sizeof position);
            float eye[3];
            eye_transform.apply(position, eye);
            if (verify_eye) {
                float reference[3];
                for (unsigned k = 0; k < 3; ++k)
                    reference[k] = m[k * 4] * position[0] + m[k * 4 + 1] * position[1] + m[k * 4 + 2] * position[2] + m[k * 4 + 3];
                if (std::memcmp(reference, eye, sizeof eye)) throw std::runtime_error("SIMD eye transform differs from scalar");
            }
            for (unsigned k = 0; k < 3; ++k) {
                eye_bounds[k] = std::min(eye_bounds[k], eye[k]);
                eye_bounds[3 + k] = std::max(eye_bounds[3 + k], eye[k]);
            }
            std::memcpy(out, eye, sizeof eye);
            if (one_depth) {
                std::uint32_t bits;
                std::memcpy(&bits, &eye[2], 4);
                if (!v) depth = bits;
                else one_depth = bits == depth;
            }
            if (!materials) std::memcpy(out + batched.color_offset(0), in + format.color_offset(0), color_bytes);
            else for (unsigned c = 0; c < 2; ++c) {
                auto* color = out + batched.color_offset(c);
                if (color_source[c] < 2) std::memcpy(color, in + format.color_offset(color_source[c]), 4);
                else std::memset(color, 255, 4);
                if (materials & (1u << c)) std::memcpy(color, material[c].data(), 3);
                if (materials & (4u << c)) color[3] = material[c][3];
            }
            std::memcpy(out + batched.texcoord_offset(0), in + format.texcoord_offset(0), texcoord_bytes);
            std::memcpy(out + batched.register_offset(), registers.data(), sizeof registers);
        }
        auto added = result.vertices;
        auto added_indices = result.indices;
        const auto vertex_end = vertices.size();
        if (expanded) {
            const auto quads = expand_lines_points(draw.primitive, expansion.data(), result.vertices, batched, setup,
                                                   vertices, indices, run.vertices);
            added = quads.vertices;
            added_indices = quads.indices;
        }
        const auto first = expanded ? vertex_end : at;
        Program* drawn = batched_variant(*p, state, draw, batch.options | (one_depth ? batched_vertex_fog : 0u));
        static constexpr float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        if (added_indices && outside_clip(state, identity, expanded ? bounds(vertices.data() + first, added, batched.stride) : eye_bounds)) {
            vertices.resize(created_run ? prev_vertices : first);
            if (created_run) runs.pop_back();
            indices.resize(indices.size() - added_indices);
            ++stats.culled_draws;
            warm(*drawn);
            return true;
        }
        if (records.empty())
            first_covers = !expanded && covers_scissor(state, vertices.data() + at, added, added_indices, batched.stride, state_view(batch.state));
        run.vertices += added;
        stats.vertex_bytes += std::size_t{added} * batched.stride;
        ++stats.draws; ++stats.batched_draws;
        if (batch.options & batched_zero_alpha) ++stats.zero_alpha_draws;
        if (one_depth) ++stats.vertex_fog_draws;
        if (added_indices) push_record(*drawn, static_cast<std::uint32_t>(indices.size() - added_indices), added_indices,
                                       low, low + added - 1, latches, batch.state, blocks, batch.texture_set);
        else if (created_run) { vertices.resize(prev_vertices); runs.pop_back(); }
        check_segment();
        return true;
    }
    std::uint64_t revision_domain = 0, memory_domain = 0;
    void change_reader(std::uint64_t id) {
        if (memory_domain) {
            view_cache = {};
            for (std::uint32_t i = 0; i < geom_hot.size(); ++i)
                if (geom_hot[i].live && !geom_hot[i].retired) erase_geometry(i);
            for (auto& pair : converted_geometry) release_stream(pair.second);
            converted_geometry.clear();
            converted_bytes = 0;
            for (auto& t : textures) {
                t.validated = t.generation = 0;
                t.pointer = nullptr;
                t.pages.clear();
            }
            textures_changed();
        }
        memory_domain = id;
    }
    void draw(const State& state, const Draw& draw, MemoryReader& memory, TextureCmprModel cmpr) {
        if (memory_domain != memory.domain_.id) change_reader(memory.domain_.id);
        if (revision_domain != state.revision_domain()) {
            revision_domain = state.revision_domain();
            last_program.valid = last_registers.valid = last_tev.valid = last_state.valid = false;
            last_uniform.valid = last_shared.valid = last_post.valid = false;
            last_raster.result = nullptr;
            last_tex_plan.result = nullptr;
            cp_key_cache = {};
            palette_hash_cache = {};
            textures_changed();
        }
        const auto draw_epoch = memory.write_epoch();
        if (draw_epoch < texture_epoch) {
            // Tracking stopped or wrapped. A later repeat of an old counter
            // must not revive a borrowed view or bypass range validation.
            view_cache = {};
            for (auto& g : geom_hot) g.validated_epoch = 0;
            for (auto& t : textures) t.validated = 0;
        }
        if (draw_epoch != texture_epoch) {
            textures_changed();
            texture_epoch = draw_epoch;
        }
        // The XF receives every vertex, including those of draws culled or skipped below.
        if (draw.layout.normal.mode != AttributeMode::none) {
            LatchedNormal captured;
            if (const auto count = capture_normal_fast(state, draw, memory, draw_epoch, captured)) {
                // A narrower capture keeps the remaining components of an earlier wider one.
                if (latch_pending && count < pending_latch.count) resolve_latch();
                pending_latch = captured; latch_pending = true;
                latch_components = std::max<std::uint8_t>(latch_components, static_cast<std::uint8_t>(count));
            }
        }
        if (zero_area(draw)) { ++stats.zero_area; return; }
        if (!line_point(draw) && early_outside_clip(state, draw, memory)) { ++stats.culled_draws; return; }
        auto& p = program(state, draw);
        if (line_point(draw)) {
            if (!p.batchable || !draw_batched(p, state, draw, memory, cmpr))
                throw std::runtime_error("GX lines and points need a fast unlit program without per-vertex matrices");
            return;
        }
        if (p.batchable && draw_batched(p, state, draw, memory, cmpr)) return;
        const auto format = stream_format(draw.layout);
        // Resident geometry is found first, so draws outside the clip volume skip all state work.
        std::uint32_t cached_slot = ~0u;
        std::uint64_t hash = 0;
        bool cache = false;
        if (limits.geometries && cacheable(draw)) {
            build_geometry_key(state, draw, format);
            cached_slot = find_geometry_by_pointer(draw, memory, draw_epoch);
            cache = cached_slot != ~0u || (!unreused_source() && !unstable(hash = geometry_hash(draw)));
            if (cache && cached_slot == ~0u) cached_slot = find_geometry(draw, memory, hash, draw_epoch);
            if (cache && cached_slot == ~0u && !sourceless_repeat(hash)) cache = false;
            if (cached_slot != ~0u) {
                auto& g = geom_hot[cached_slot];
                source_hit(g);
                if (g.boxed && outside_clip(state, state.matrix_index(0), g.box)) { ++stats.culled_draws; warm(p); return; }
            }
        }
        if (last_state_matches(state, p, cmpr, false)) {
            ++stats.state_hits; ++stats.state_reuses;
        } else {
            std::uint32_t planned_index;
            const auto status = plan_state(state, p, cmpr, planned_index);
            if (!status) {
                if (status.error == DrawError::guard_band && misses_scissor(state, draw, memory)) { ++stats.culled_draws; return; }
                throw std::runtime_error(status.message);
            }
            set_last_state(state, p, planned_index, cmpr, false);
        }
        if (p.plan->transform.latched_normal) resolve_latch();
        const std::uint64_t latch_used = p.plan->transform.latched_normal ? latch_revision + 1 : 0;
        const bool full = format.matrices;
        const bool uniform_current = last_uniform.valid && last_uniform.memory == state.xf_memory_revision() &&
                                     last_uniform.registers == state.xf_shared_revision() &&
                                     last_uniform.indices == state.matrix_index_revision() && last_uniform.segment == segment &&
                                     last_uniform.latch == latch_used && last_uniform.program == &p && last_uniform.full == full;
        Blocks blocks;
        std::array<std::uint32_t, 3> latches{};
        if (uniform_current) { blocks = last_uniform.blocks; latches = last_uniform.latches; }
        else {
            if (full) full_matrix_rows(state);
            else pack_matrix_rows(state, p.plan->transform, false, latches);
            blocks.shared = shared_offset(state, p, latch_used);
            blocks.post = post_offset(state, p);
        }
        const auto planned = state_view(last_state.index);
        if (limits.verify_textures || !(last_textures.valid && last_textures.tex_rev == state.texture_binding_revision() &&
              last_textures.segment == segment && last_textures.frame == frame && last_textures.program == &p &&
              last_textures.cmpr == cmpr)) {
            last_textures.valid = false;
            last_textures.textures.fill(0); last_textures.samplers.fill(0);
            for (unsigned m = p.maps; m; m &= m - 1) {
                const unsigned map = __builtin_ctz(m);
                last_textures.textures[map] = texture(state, map, planned.textures[map], memory, cmpr, z_texture_map(*p.plan, map));
                last_textures.samplers[map] = sampler(planned.textures[map].sampler);
            }
            last_textures.texture_set = intern_texture_set(last_textures.textures, last_textures.samplers);
            last_textures.valid = true; last_textures.tex_rev = state.texture_binding_revision();
            last_textures.segment = segment; last_textures.frame = frame; last_textures.program = &p;
            last_textures.cmpr = cmpr;
        }
        // A matrix change alone on resident geometry: an instance of the previous draw.
        if (!uniform_current && cached_slot != ~0u && !geom_hot[cached_slot].has_clusters) {
            const auto& cg = geom_hot[cached_slot];
            const GeometryDraw resident{cg.buffer, cg.format, cg.base_vertex, cg.index_offset,
                                        cg.short_indices, false, 0, 0, cg.pending_index};
            if (join_instances(p, state, draw, resident, cg.index_count,
                               cg.vertex_base, cg.vertex_base + cg.vertex_count - 1, latches, blocks)) {
                last_uniform.valid = false;
                return check_segment();
            }
        }
        if (!uniform_current) {
            blocks.matrices = matrix_block();
            last_uniform = {true, state.xf_memory_revision(), state.xf_shared_revision(), state.matrix_index_revision(), segment,
                            latch_used, &p, full, blocks, latches};
        }
        if (cache) {
            std::uint32_t gslot = cached_slot;
            if (gslot == ~0u) {
                geometry_vertices.clear(); geometry_indices.clear();
                const auto converted = append_stream_vertices(state, draw, memory, format, geometry_vertices, geometry_indices, 0, &spans);
                if (!converted) throw std::runtime_error(converted.message);
                gslot = converted.indices ? insert_geometry(state, draw, memory, hash, format, converted, draw_epoch) : ~0u;
                if (gslot == ~0u) {
                    // Uncacheable conversion: stream the vertices just produced.
                    // Counted from the buffer: insert_geometry may have merged identical vertices.
                    const auto count = static_cast<std::uint32_t>(geometry_vertices.size() / format.stride);
                    ++stats.draws;
                    if (converted.indices) {
                        auto& run = ensure_run(format);
                        const auto low = run.vertices, first = static_cast<std::uint32_t>(indices.size());
                        vertices.insert(vertices.end(), geometry_vertices.begin(), geometry_vertices.end());
                        for (auto i : geometry_indices) indices.push_back(i + low);
                        run.vertices += count;
                        stats.vertex_bytes += std::size_t{count} * format.stride;
                        push_record(p, first, converted.indices, low, low + count - 1, latches,
                                    last_state.index, blocks, last_textures.texture_set);
                    }
                    return check_segment();
                }
            }
            ++stats.draws;
            const auto& g = geom_hot[gslot];
            GeometryDraw resident{g.buffer, g.format, g.base_vertex, g.index_offset, g.short_indices, false, 0, 0, g.pending_index};
            // Exact vertex bounds: drivers may shade the whole declared range for each draw.
            auto push = [&](std::uint32_t first, std::uint32_t count, std::uint32_t low, std::uint32_t high) {
                auto part = resident;
                part.index_offset += first * (g.short_indices ? 2 : 4);
                push_resident_record(p, part, last_state.index, blocks, count, low, high, last_textures.texture_set, latches);
            };
            if (!g.has_clusters) push(0, g.index_count, g.vertex_base, g.vertex_base + g.vertex_count - 1);
            else {
                // Visible runs of clusters; gaps of one cluster are drawn rather than split.
                const unsigned row = state.matrix_index(0);
                std::uint32_t begin = 0, end = 0, gap = 0, low = 0, high = 0;
                std::uint32_t pending_low = ~0u, pending_high = 0; // Culled clusters inside the open run.
                bool open = false;
                for (const auto& cluster : geom_cold[gslot].clusters) {
                    if (!outside_clip(state, row, cluster.box)) {
                        if (open && gap > 1) { push(begin, end - begin, low, high); open = false; }
                        if (!open) { begin = cluster.first; low = cluster.low; high = cluster.high; }
                        else { low = std::min({low, pending_low, cluster.low}); high = std::max({high, pending_high, cluster.high}); }
                        open = true; end = cluster.first + cluster.count; gap = 0; pending_low = ~0u; pending_high = 0;
                    } else {
                        ++stats.culled_clusters;
                        if (open) { ++gap; pending_low = std::min(pending_low, cluster.low); pending_high = std::max(pending_high, cluster.high); }
                    }
                }
                if (open) push(begin, end - begin, low, high);
            }
            return check_segment();
        }
        const std::size_t prev_vertices = vertices.size();
        const bool created_run = runs.empty() || runs.back().format != format;
        auto& run = ensure_run(format);
        const auto low = run.vertices;
        const auto at = vertices.size();
        std::array<float, 6> object_bounds;
        ConvertedGeometry* retained = nullptr;
        const auto result = append_converted(state, draw, memory, format, vertices, indices, run.vertices, &object_bounds, &retained);
        if (!result) {
            if (created_run) { vertices.resize(prev_vertices); runs.pop_back(); }
            throw std::runtime_error(result.message);
        }
        if (result.indices && !format.matrices && outside_clip(state, state.matrix_index(0), object_bounds)) {
            vertices.resize(created_run ? prev_vertices : at);
            if (created_run) runs.pop_back();
            if (!retained) indices.resize(indices.size() - result.indices);
            ++stats.culled_draws;
            warm(p);
            return check_segment();
        }
        if (retained) {
            if (created_run) { vertices.resize(prev_vertices); runs.pop_back(); }
            if (result.indices) {
                const auto geometry = stream_geometry(*retained, format);
                if (join_instances(p, state, draw, geometry, result.indices, 0, result.vertices - 1, latches, blocks)) return check_segment();
                Record rec;
                rec.program = &p; rec.resident = true; rec.geometry = geometry; rec.state = last_state.index;
                rec.texture_set = last_textures.texture_set; rec.blocks = blocks;
                rec.count = result.indices; rec.low = 0; rec.high = result.vertices - 1; rec.latches = latches;
                append_record(rec);
            }
            ++stats.draws;
            return check_segment();
        }
        run.vertices += result.vertices;
        stats.vertex_bytes += std::size_t{result.vertices} * format.stride;
        ++stats.draws;
        if (result.indices) push_record(p, static_cast<std::uint32_t>(indices.size() - result.indices), result.indices,
                                        low, low + result.vertices - 1, latches, last_state.index, blocks,
                                        last_textures.texture_set);
        else if (created_run) { vertices.resize(prev_vertices); runs.pop_back(); }
        check_segment();
    }
    Run& ensure_run(const StreamFormat& format) {
        if (!runs.empty() && runs.back().format == format) return runs.back();
        const std::size_t stride = format.stride;
        const std::size_t base_offset = (vertices.size() + stride - 1) / stride * stride;
        vertices.resize(base_offset);
        runs.push_back({format, static_cast<std::uint32_t>(base_offset), 0});
        return runs.back();
    }
    void append_record(Record rec) {
        const auto& st = states[rec.state];
        auto& prog = *rec.program;
        const auto& raster = raster_states[st.raster].raster;
        const std::uint8_t flags = (raster.strip ? 1u : 0u) | (raster.split ? 2u : 0u);
        rec.flags = flags;
        seg_track.has_strip_or_split |= flags != 0;
        seg_track.uses_depth |= raster.depth_test && (raster.depth_compare != 7 || raster.depth_write);
        seg_track.all_fast &= prog.fast;
        seg_track.back_prev_prog_seg = prog.uniform_record_segment;
        seg_track.back_prev_prog_state = prog.uniform_record_state;
        if (prog.uniform_record_segment == segment)
            rec.uniform_changes = uniform_changes(states[prog.uniform_record_state].groups, st.groups);
        else
            rec.uniform_changes = 0xffff;
        prog.uniform_record_segment = segment;
        prog.uniform_record_state = rec.state;
        if (seg_track.prev_state != ~0u) {
            const auto& prev = states[seg_track.prev_state];
            rec.raster_changed = prev.groups.raster != st.groups.raster || prev.expanded != st.expanded;
        } else {
            rec.raster_changed = true;
        }
        seg_track.prev_state = rec.state;
        rec.texture_changes = 0;
        const auto& ts = texture_sets[rec.texture_set];
        for (unsigned m = prog.maps; m; m &= m - 1) {
            const unsigned map = __builtin_ctz(m);
            if (!(seg_track.bound_mask & (1u << map)) || seg_track.bound_tex[map] != ts.textures[map] ||
                seg_track.bound_samp[map] != ts.samplers[map])
                rec.texture_changes |= static_cast<std::uint8_t>(1u << map);
            seg_track.bound_tex[map] = ts.textures[map];
            seg_track.bound_samp[map] = ts.samplers[map];
            seg_track.bound_mask |= static_cast<std::uint8_t>(1u << map);
        }
        records.push_back(rec);
    }
    bool same_texture_set(std::uint8_t maps, std::uint32_t a, std::uint32_t b) const {
        if (a == b) return true;
        const auto& x = texture_sets[a];
        const auto& y = texture_sets[b];
        return same_maps(maps, x.textures, y.textures) && same_maps(maps, x.samplers, y.samplers);
    }
    bool can_merge_resident(const Record& last, const Record& cur) const {
        if (!last.resident || !cur.resident || last.instances || cur.instances) return false;
        if (last.program != cur.program) return false;
        const auto& p = *last.program;
        if (last.geometry.split || cur.geometry.split) return false;
        if (last.geometry.pending_index >= 0 || cur.geometry.pending_index >= 0) return false;
        if (last.geometry.buffer != cur.geometry.buffer || last.geometry.base_vertex != cur.geometry.base_vertex ||
            last.geometry.short_indices != cur.geometry.short_indices || last.geometry.format != cur.geometry.format)
            return false;
        const std::uint32_t idx_size = last.geometry.short_indices ? 2u : 4u;
        if (last.geometry.index_offset + last.count * idx_size != cur.geometry.index_offset) return false;
        if (!same_state(last.state, cur.state)) return false;
        if (!same_blocks(p, last.geometry.format.matrices, last.blocks, cur.blocks)) return false;
        if (!same_texture_set(p.maps, last.texture_set, cur.texture_set)) return false;
        if (!last.geometry.format.matrices && !same_latches(p.latch_mask, last.latches, cur.latches)) return false;
        return true;
    }
    void push_resident_record(Program& p, const GeometryDraw& part, std::uint32_t state, const Blocks& blocks,
                              std::uint32_t count, std::uint32_t low, std::uint32_t high,
                              std::uint32_t texture_set, const std::array<std::uint32_t, 3>& latches) {
        Record rec;
        rec.program = &p; rec.resident = true; rec.geometry = part; rec.state = state;
        rec.texture_set = texture_set; rec.blocks = blocks;
        rec.count = count; rec.low = low; rec.high = high; rec.latches = latches;
        if (!records.empty() && can_merge_resident(records.back(), rec)) {
            auto& last = records.back();
            last.count += rec.count;
            last.low = std::min(last.low, rec.low);
            last.high = std::max(last.high, rec.high);
            return;
        }
        append_record(rec);
    }
    void push_record(Program& p, std::uint32_t first, std::uint32_t count, std::uint32_t low, std::uint32_t high,
                     const std::array<std::uint32_t, 3>& latches, std::uint32_t state, const Blocks& blocks,
                     std::uint32_t texture_set) {
        const auto run_index = static_cast<std::uint32_t>(runs.size() - 1);
        if (!records.empty()) {
            auto& last = records.back();
            const bool per_vertex_matrices = runs[run_index].format.matrices;
            if (!last.resident && last.program == &p && last.run == run_index && last.first + last.count == first &&
                same_blocks(p, per_vertex_matrices, last.blocks, blocks) && same_state(last.state, state) &&
                same_texture_set(p.maps, last.texture_set, texture_set) &&
                (per_vertex_matrices || same_latches(p.latch_mask, last.latches, latches))) {
                last.count += count;
                last.high = high;
                return;
            }
        }
        Record rec;
        rec.program = &p; rec.resident = false; rec.state = state; rec.texture_set = texture_set;
        rec.blocks = blocks; rec.run = run_index; rec.first = first; rec.count = count;
        rec.low = low; rec.high = high; rec.latches = latches;
        append_record(rec);
    }
    void check_segment() {
        if (vertices.size() + dynamic_vertices.size() + indices.size() * 4 + uniforms.size() + upload_bytes->size() > limits.segment_bytes) flush();
    }
    // tile: the framebuffer of the strip tile being drawn, or 0.
    void set_open_pass(GLuint framebuffer) { if (target.open_pass) *target.open_pass = framebuffer; }
    void fixed_state(bool depth, GLuint tile, std::uint64_t serial, bool force_invariant = false) {
        gl.valid = false;
        const bool open = target.open_pass && *target.open_pass == target.framebuffer;
        efb_framebuffer = tile ? tile : depth || open || !target.color_framebuffer ? target.framebuffer : target.color_framebuffer;
        glBindFramebuffer(GL_FRAMEBUFFER, efb_framebuffer);
        set_open_pass(tile ? 0 : efb_framebuffer);
        gl.strip = tile != 0;
        glEnable(GL_SCISSOR_TEST);
        if (force_invariant || fixed_serial != serial) {
            fixed_serial = serial;
            glDisable(GL_DITHER); glDisable(GL_STENCIL_TEST); glDisable(GL_RASTERIZER_DISCARD);
            glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE); glDisable(GL_SAMPLE_COVERAGE);
            glFrontFace(GL_CW);
            for (unsigned i = 1; i < 14; ++i) glVertexAttrib4f(i, 0, 0, 0, 0);
        }
    }
    // GL raster state as last set within the current flush; Mali revalidates draw
    // state on every call, so only changed fields are sent.
    GLuint efb_framebuffer = 0;
    bool first_covers = false; // Whether the segment's first draw covers its scissor (covers_scissor).
    int tile_offset = 0; // From the strip's columns to those of the tile being drawn.
    struct GlRaster {
        bool valid = false, strip = false;
        bool depth_mask_valid = false, depth_func_valid = false, cull_face_valid = false;
        bool blend_eq_valid = false, blend_func_valid = false;
        RasterRect viewport, scissor;
        std::array<float, 2> depth_range{};
        bool depth_mask = false, depth_test = false, cull = false, blend = false;
        GLenum depth_func = 0, cull_face = 0;
        GLenum blend_eq_rgb = 0, blend_eq_alpha = 0;
        GLenum blend_src_rgb = 0, blend_dst_rgb = 0, blend_src_alpha = 0, blend_dst_alpha = 0;
        std::array<bool, 2> color_mask{};
    } gl;
    static bool same(const RasterRect& a, const RasterRect& b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }
    // lower: the part of a split draw in the EFB rows below the frame.
    void apply_raster(const DrawStateView& s, bool lower) {
        const auto& r = s.raster;
        bool fresh = !gl.valid;
        gl.valid = true;
        const bool strip = r.strip || lower;
        if (gl.strip != strip) {
            if (strip && !target.strip_framebuffer) throw std::runtime_error("direct renderer has no EFB strip target");
            if (strip && target.strip_clears && target.strip_clears()) fresh = true;
            else glBindFramebuffer(GL_FRAMEBUFFER, strip ? target.strip_framebuffer : efb_framebuffer);
            gl.strip = strip;
            set_open_pass(0);
        }
        if (fresh) {
            gl.depth_mask_valid = gl.depth_func_valid = gl.cull_face_valid = false;
            gl.blend_eq_valid = gl.blend_func_valid = false;
        }
        const auto& viewport = lower ? r.strip_viewport : r.viewport;
        const auto& scissor = lower ? r.strip_scissor : r.scissor;
        if (fresh || !same(gl.viewport, viewport)) {
            const auto v = divide_rect(viewport, target.divisor);
            glViewport(v.x + tile_offset, v.y, v.width, v.height); gl.viewport = viewport;
        }
        if (fresh || !same(gl.scissor, scissor)) {
            const auto v = divide_rect(scissor, target.divisor);
            glScissor(v.x + tile_offset, v.y, v.width, v.height); gl.scissor = scissor;
        }
        if (fresh || gl.depth_range != r.depth_range) { glDepthRangef(r.depth_range[0], r.depth_range[1]); gl.depth_range = r.depth_range; }
        if (fresh || gl.depth_test != r.depth_test) { if (r.depth_test) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); gl.depth_test = r.depth_test; }
        if (r.depth_test) {
            if (!gl.depth_mask_valid || gl.depth_mask != r.depth_write) {
                glDepthMask(r.depth_write); gl.depth_mask = r.depth_write; gl.depth_mask_valid = true;
            }
            constexpr GLenum comparison[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
            const auto func = comparison[r.depth_compare];
            if (!gl.depth_func_valid || gl.depth_func != func) {
                glDepthFunc(func); gl.depth_func = func; gl.depth_func_valid = true;
            }
        }
        const bool cull = r.cull != 0;
        if (fresh || gl.cull != cull) { if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE); gl.cull = cull; }
        if (cull) {
            const GLenum face = r.cull == 1 ? GL_BACK : r.cull == 2 ? GL_FRONT : GL_FRONT_AND_BACK;
            if (!gl.cull_face_valid || gl.cull_face != face) {
                glCullFace(face); gl.cull_face = face; gl.cull_face_valid = true;
            }
        }
        const std::array<bool, 2> mask{{r.color_write, s.alpha_write}};
        if (fresh || gl.color_mask != mask) { glColorMask(mask[0], mask[0], mask[0], mask[1]); gl.color_mask = mask; }
        if (fresh || gl.blend != r.blend) { if (r.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND); gl.blend = r.blend; }
        if (r.blend) {
            const GLenum eq_rgb = r.subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD;
            const GLenum eq_alpha = r.alpha_factors ? GL_FUNC_ADD : eq_rgb;
            if (!gl.blend_eq_valid || gl.blend_eq_rgb != eq_rgb || gl.blend_eq_alpha != eq_alpha) {
                glBlendEquationSeparate(eq_rgb, eq_alpha);
                gl.blend_eq_rgb = eq_rgb; gl.blend_eq_alpha = eq_alpha; gl.blend_eq_valid = true;
            }
            const auto src_rgb = factor(r.source_factor, true), dst_rgb = factor(r.destination_factor, false);
            const GLenum src_alpha = r.alpha_factors ? (r.alpha_factors == 1 ? GL_ONE : GL_ZERO) : (r.blend_alpha ? src_rgb : GL_ONE);
            const GLenum dst_alpha = r.alpha_factors ? GL_ZERO : (r.blend_alpha ? dst_rgb : GL_ZERO);
            if (!gl.blend_func_valid || gl.blend_src_rgb != src_rgb || gl.blend_dst_rgb != dst_rgb ||
                gl.blend_src_alpha != src_alpha || gl.blend_dst_alpha != dst_alpha) {
                if (src_rgb == src_alpha && dst_rgb == dst_alpha) glBlendFunc(src_rgb, dst_rgb);
                else glBlendFuncSeparate(src_rgb, dst_rgb, src_alpha, dst_alpha);
                gl.blend_src_rgb = src_rgb; gl.blend_dst_rgb = dst_rgb;
                gl.blend_src_alpha = src_alpha; gl.blend_dst_alpha = dst_alpha;
                gl.blend_func_valid = true;
            }
        }
    }
    enum UniformChange : std::uint16_t {
        tev_colors = 1, alpha_reference = 2, z_bias = 4, constant_alpha = 8,
        fog_parameters = 16, coordinate_scales = 32, indirect = 64, lod_bias = 128
    };
    static std::uint16_t uniform_changes(const StateGroups& a, const StateGroups& b) {
        std::uint16_t changes = 0;
        if (a.tev != b.tev) changes |= tev_colors | alpha_reference | z_bias;
        if (a.raster != b.raster) changes |= constant_alpha | fog_parameters;
        if (a.textures != b.textures) changes |= coordinate_scales | indirect | lod_bias;
        return changes;
    }
    void apply_fast_uniforms(Program& p, const DrawStateView& s, std::uint16_t changes) {
        if (changes & tev_colors) {
            for (unsigned m = p.active_reg; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                const auto& r = s.tev.registers[i];
                if (p.registers[i].update_active(r))
                    glUniform4f(p.registers[i].location, r[0] / 255.0f, r[1] / 255.0f, r[2] / 255.0f, r[3] / 255.0f);
            }
            for (unsigned m = p.active_konst; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                const auto& k = s.tev.konst[i];
                if (p.konst[i].update_active(k))
                    glUniform4f(p.konst[i].location, k[0] / 255.0f, k[1] / 255.0f, k[2] / 255.0f, k[3] / 255.0f);
            }
        }
        if ((changes & alpha_reference) && (p.active_misc & active_alpha) && p.alpha.update_active(s.tev.alpha_reference))
            glUniform2i(p.alpha.location, s.tev.alpha_reference[0], s.tev.alpha_reference[1]);
        if ((changes & z_bias) && (p.active_misc & active_z_bias) && p.z_bias.update_active({{s.tev.z_texture_bias}}))
            glUniform1ui(p.z_bias.location, s.tev.z_texture_bias);
        if ((changes & constant_alpha) && (p.active_misc & active_const_alpha) && p.constant_alpha.update_active(s.constant_alpha))
            glUniform3f(p.constant_alpha.location, s.constant_alpha[0], s.constant_alpha[1], s.constant_alpha[2]);
        if ((changes & fog_parameters) && (p.active_misc & (active_fog | active_fog_color | active_fog_center | active_fog_table))) {
            const auto& fog = s.raster.fog;
            if ((p.active_misc & active_fog) && p.fog.update_active(fog.parameters)) glUniform4fv(p.fog.location, 1, fog.parameters.data());
            if ((p.active_misc & active_fog_color) && p.fog_color.update_active(fog.color)) glUniform3fv(p.fog_color.location, 1, fog.color.data());
            if (p.active_misc & (active_fog_center | active_fog_table)) {
                // Programs read a table entry every 32 rendered pixels.
                if (p.active_misc & active_fog_center) {
                    const float center = fog.center / target.divisor;
                    if (p.fog_center.update_active({{center}})) glUniform1f(p.fog_center.location, center);
                }
                if (p.active_misc & active_fog_table) {
                    std::array<float, 10> table;
                    for (int i = 0; i < 10; ++i) table[i] = fog.table[std::min((i + 1) * target.divisor - 1, 9)];
                    if (p.fog_table.update_active(table)) glUniform1fv(p.fog_table.location, 10, table.data());
                }
            }
        }
        if (changes & coordinate_scales) {
            for (unsigned m = p.active_scales; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.scales[i].update_active(s.coordinate_scale[i]))
                    glUniform2f(p.scales[i].location, s.coordinate_scale[i][0], s.coordinate_scale[i][1]);
            }
        }
        if ((changes & indirect) && (p.has_indirect || p.active_image_sizes)) {
            for (unsigned m = p.active_image_sizes; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.image_sizes[i].update_active(s.image_size[i]))
                    glUniform2f(p.image_sizes[i].location, s.image_size[i][0], s.image_size[i][1]);
            }
            for (unsigned m = p.active_indirect_scales; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.indirect_scales[i].update_active(s.indirect_scale[i]))
                    glUniform4f(p.indirect_scales[i].location, s.indirect_scale[i][0], s.indirect_scale[i][1], s.indirect_scale[i][2], s.indirect_scale[i][3]);
            }
            for (unsigned m = p.active_indirect_rows; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.indirect_rows[i].update_active(s.indirect_rows[i]))
                    glUniform4i(p.indirect_rows[i].location, s.indirect_rows[i][0], s.indirect_rows[i][1], s.indirect_rows[i][2], s.indirect_rows[i][3]);
            }
        }
        if (changes & lod_bias) {
            for (unsigned m = p.active_bias; m; m &= m - 1) {
                const unsigned map = __builtin_ctz(m);
                if (p.bias[map].update_active({{s.sampler_lod[map][0]}}))
                    glUniform1f(p.bias[map].location, s.sampler_lod[map][0]);
            }
        }
    }
    void apply_uniforms(Program& p, const DrawStateView& s, std::uint16_t changes) {
        if (p.fast) return apply_fast_uniforms(p, s, changes);
        for (unsigned m = p.active_reg; m; m &= m - 1) {
            const unsigned i = __builtin_ctz(m);
            const auto& r = s.tev.registers[i];
            if (p.registers[i].update_active(r)) glUniform4i(p.registers[i].location, r[0], r[1], r[2], r[3]);
        }
        for (unsigned m = p.active_konst; m; m &= m - 1) {
            const unsigned i = __builtin_ctz(m);
            const auto& k = s.tev.konst[i];
            if (p.konst[i].update_active(k)) glUniform4i(p.konst[i].location, k[0], k[1], k[2], k[3]);
        }
        if ((p.active_misc & active_pixel) && p.pixel.update_active(s.pixel_controls))
            glUniform4ui(p.pixel.location, s.pixel_controls[0], s.pixel_controls[1], s.pixel_controls[2], s.pixel_controls[3]);
        if ((p.active_misc & active_alpha) && p.alpha.update_active(s.tev.alpha_reference))
            glUniform2i(p.alpha.location, s.tev.alpha_reference[0], s.tev.alpha_reference[1]);
        if ((p.active_misc & active_z_bias) && p.z_bias.update_active({{s.tev.z_texture_bias}}))
            glUniform1ui(p.z_bias.location, s.tev.z_texture_bias);
        for (unsigned m = p.active_scales; m; m &= m - 1) {
            const unsigned i = __builtin_ctz(m);
            if (p.scales[i].update_active(s.coordinate_scale[i]))
                glUniform2f(p.scales[i].location, s.coordinate_scale[i][0], s.coordinate_scale[i][1]);
        }
        if (p.has_indirect || p.active_image_sizes) {
            for (unsigned m = p.active_image_sizes; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.image_sizes[i].update_active(s.image_size[i]))
                    glUniform2f(p.image_sizes[i].location, s.image_size[i][0], s.image_size[i][1]);
            }
            for (unsigned m = p.active_indirect_scales; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.indirect_scales[i].update_active(s.indirect_scale[i]))
                    glUniform4f(p.indirect_scales[i].location, s.indirect_scale[i][0], s.indirect_scale[i][1], s.indirect_scale[i][2], s.indirect_scale[i][3]);
            }
            for (unsigned m = p.active_indirect_rows; m; m &= m - 1) {
                const unsigned i = __builtin_ctz(m);
                if (p.indirect_rows[i].update_active(s.indirect_rows[i]))
                    glUniform4i(p.indirect_rows[i].location, s.indirect_rows[i][0], s.indirect_rows[i][1], s.indirect_rows[i][2], s.indirect_rows[i][3]);
            }
        }
        for (unsigned m = p.active_sampler_lod; m; m &= m - 1) {
            const unsigned map = __builtin_ctz(m);
            if (p.sampler_lod[map].update_active(s.sampler_lod[map]))
                glUniform4f(p.sampler_lod[map].location, s.sampler_lod[map][0], s.sampler_lod[map][1], s.sampler_lod[map][2], s.sampler_lod[map][3]);
        }
    }
    void flush(bool drop = false) {
        if (records.empty() && pending.empty() && retiring.empty() && warming.empty() && pending_loose.empty()) { reset_segment(); return; }
        if (!drop && !records.empty()) ++rendered_flushes;
        flush_pending_loose();
        seal_stream_page();
        trim_stream_pages();
        std::shared_ptr<Segment> segment_data;
        {
            std::lock_guard<std::mutex> lock(spare_mutex);
            if (!spare_segments.empty()) { segment_data = std::move(spare_segments.back()); spare_segments.pop_back(); }
        }
        if (!segment_data) segment_data = std::make_shared<Segment>();
        auto& seg = *segment_data;
        seg.state_serial = shared_context ? ++state_serial : state_serial;
        seg.drop = drop;
        seg.has_strip_or_split = seg_track.has_strip_or_split;
        seg.uses_depth = seg_track.uses_depth;
        seg.all_fast = seg_track.all_fast;
        seg.tile = drop ? std::optional<StripTile>{} : strip_tile();
        seg.before.swap(pending);
        seg.warm.swap(warming);
        seg.records.swap(records); seg.texture_sets.swap(texture_sets); seg.states.swap(states); seg.runs.swap(runs);
        seg.raster_states.swap(raster_states); seg.retired_texture_states.swap(retired_texture_states);
        if (uniforms.size() < uniform_reach) uniforms.resize(uniform_reach);
        stats.uniform_bytes += uniforms.size();
        seg.dynamic_vertices.swap(dynamic_vertices);
        seg.vertices.swap(vertices); seg.uniforms.swap(uniforms); seg.indices.swap(indices);
        if (!upload_bytes->empty()) {
            seg.upload_bytes = std::move(upload_bytes);
            {
                std::lock_guard<std::mutex> lock(spare_mutex);
                if (!spare_uploads.empty()) { upload_bytes = std::move(spare_uploads.back()); spare_uploads.pop_back(); }
            }
            if (!upload_bytes) {
                upload_bytes = std::make_shared<UniformBytes>();
                upload_bytes->reserve(512u << 10);
            }
        }
        reset_segment();
        seg.after.swap(retiring);
        run_gl([this, segment_data] { execute(segment_data); }, false);
    }
    // GL thread: creations, then the segment's draws, then deletions.
    void execute(const std::shared_ptr<Segment>& segment_data) {
        auto& seg = *segment_data;
        { sync_stats::Task timed("seg: creations"); for (auto& op : seg.before) op(); }
        if (!seg.records.empty()) {
            if (seg.drop) {
                // Uniform deltas are recorded against the program's previous draw; this one never ran.
                for (auto& r : seg.records) r.program->uniform_chain_valid = false;
                completed.dropped += seg.records.size();
            } else {
                draw_segment(seg);
            }
        }
        // After the visible draws, so their programs reach the builder first.
        for (Program* p : seg.warm)
            if (!p->name && !p->rejected && builder && builder->running()) ready(*p);
        { sync_stats::Task timed("seg: deletions"); for (auto& op : seg.after) op(); }
        seg.before.clear(); seg.after.clear(); seg.warm.clear(); seg.records.clear(); seg.texture_sets.clear();
        seg.states.clear(); seg.runs.clear();
        seg.dynamic_vertices.clear();
        seg.vertices.clear(); seg.uniforms.clear(); seg.indices.clear();
        seg.raster_states.clear(); seg.retired_texture_states.clear();
        std::shared_ptr<UniformBytes> returned_uploads;
        if (seg.upload_bytes) {
            seg.upload_bytes->clear();
            if (seg.upload_bytes->capacity() <= (std::size_t{16} << 20)) returned_uploads = std::move(seg.upload_bytes);
            else seg.upload_bytes.reset();
        }
        std::lock_guard<std::mutex> lock(spare_mutex);
        stats.dropped_draws = completed.dropped;
        stats.submissions = completed.submissions;
        stats.segments = completed.segments;
        stats.strip_tiles = completed.strip_tiles;
        if (returned_uploads && spare_uploads.size() < 4) spare_uploads.push_back(std::move(returned_uploads));
        if (spare_segments.size() < 4) spare_segments.push_back(segment_data);
    }
    // GX blends colour with the TEV alpha and stores the constant alpha. With one fragment output and
    // a destination factor that reads the TEV alpha, the draw runs again over the pixels it wrote and
    // stores only the constant.
    void alpha_pass(Program& p, const DrawStateView& s) {
        const auto& r = s.raster;
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glDisable(GL_BLEND);
        if (r.depth_test && r.depth_write) { glDepthMask(GL_FALSE); glDepthFunc(GL_EQUAL); }
        const std::array<float, 3> constant{{s.constant_alpha[0], 0.0f, 0.0f}};
        if (p.constant_alpha.update(constant)) glUniform3f(p.constant_alpha.location, constant[0], constant[1], constant[2]);
    }
    void end_alpha_pass(Program& p, const DrawStateView& s) {
        const auto& r = s.raster;
        glColorMask(gl.color_mask[0], gl.color_mask[0], gl.color_mask[0], gl.color_mask[1]);
        glEnable(GL_BLEND);
        if (r.depth_test && r.depth_write) { glDepthMask(GL_TRUE); glDepthFunc(gl.depth_func); }
        if (p.constant_alpha.update(s.constant_alpha))
            glUniform3f(p.constant_alpha.location, s.constant_alpha[0], s.constant_alpha[1], s.constant_alpha[2]);
    }
    void draw_segment(const Segment& seg) {
        ++gl_segments;
        const auto& records = seg.records; const auto& states = seg.states; const auto& runs = seg.runs;
        TilePlace tile;
        if (seg.tile && std::all_of(records.begin(), records.end(), [&](const Record& r) { return r.program->name || ready(*r.program); })) {
            for (const auto& r : records) {
                const auto& ts = seg.texture_sets[r.texture_set];
                for (unsigned maps = r.program->maps; maps; maps &= maps - 1) settle_copy(ts.textures[__builtin_ctz(maps)]);
            }
            tile = target.strip_tile(*seg.tile);
            tile_offset = tile.column - seg.tile->rectangle.x;
            ++completed.strip_tiles;
        } else if (target.before_draws)
            target.before_draws(seg.has_strip_or_split);
        auto& ring = stream_ring[stream_ring_cursor];
        stream_ring_cursor = (stream_ring_cursor + 1) % stream_ring_size;
        std::optional<sync_stats::Task> phase(std::in_place, "seg: buffer data");
        if (!seg.dynamic_vertices.empty()) {
            glBindBuffer(GL_ARRAY_BUFFER, ring.dynamic_vbo);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(seg.dynamic_vertices.size()), seg.dynamic_vertices.data(), GL_STREAM_DRAW);
        }
        if (!seg.vertices.empty()) {
            glBindBuffer(GL_ARRAY_BUFFER, ring.vbo);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(seg.vertices.size()), seg.vertices.data(), GL_STREAM_DRAW);
        }
        GLuint bound_vao = ~0u;
        if (!seg.indices.empty()) {
            glBindVertexArray(0);
            bound_vao = 0;
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ring.ibo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(seg.indices.size() * 4), seg.indices.data(), GL_STREAM_DRAW);
        }
        if (!seg.uniforms.empty()) {
            glBindBuffer(GL_UNIFORM_BUFFER, ring.ubo);
            glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(seg.uniforms.size()), seg.uniforms.data(), GL_STREAM_DRAW);
        }
        phase.reset();
        phase.emplace("seg: draws");
        const bool depth = seg.uses_depth;
        fixed_state(depth, tile.framebuffer, seg.state_serial);
        const Program* program = nullptr;
        std::uint32_t state = ~0u;
        Blocks bound_blocks{no_block, no_block, no_block};
        std::array<GLuint, 8> bound{}, bound_samplers{};
        std::array<std::uint32_t, 3> latches{}, latches_known{};
        unsigned active_unit = ~0u;
        std::uint8_t samplers_bound_mask = 0;
        bool fresh = true;
        bool raster_current = false, lower_current = false;
        std::uint8_t texture_current = 0;
        // Draws in the EFB rows below the frame (the strip, a target of its own) run after the
        // frame's: the two targets share no pixels, so the order between them is free, and one
        // pass per target replaces a pass break at every switch.
        const Record* last_issued = nullptr;
        const auto issue = [&](const Record& r, bool lower) {
            // Out of recording order, the deltas recorded against the previous draw do not apply.
            const bool in_order = last_issued && (last_issued + 1 == &r || last_issued == &r);
            if (last_issued && !in_order) {
                r.program->uniform_chain_valid = false;
                texture_current = 0;
            }
            last_issued = &r;
            if (!r.program->fast && target.format(r.program->rgba6)) { fixed_state(depth, 0, seg.state_serial, true); bound_vao = ~0u; fresh = true; }
            if (fresh) {
                program = nullptr; state = ~0u; bound_blocks = {no_block, no_block, no_block};
                latches = {}; latches_known = {};
                active_unit = ~0u;
                for (unsigned i = 0; i < 8; ++i) { bound[i] = ~0u; bound_samplers[i] = ~0u; }
                fresh = false;
                raster_current = false;
                texture_current = 0;
            }
            auto& p = *r.program;
            if (!p.name) {
                if (!ready(p)) {
                    if (!lower) ++unready_draws;
                    p.uniform_chain_valid = false; raster_current = false;
                    texture_current &= ~p.maps;
                    return;
                }
                program = &p; // link_program already called glUseProgram(p.name).
            } else if (program != &p) {
                glUseProgram(p.name); program = &p;
            }
            const auto& format = r.resident ? r.geometry.format : runs[r.run].format;
            const auto vertex_array = r.resident
                ? bind_geometry_vao(r.geometry.buffer, r.geometry.format, r.geometry.split, bound_vao)
                : bind_stream_vao(ring.vbo, ring.ibo, format, bound_vao);
            if (r.resident && r.geometry.split) {
                auto& sb = split_bindings[vertex_array];
                const auto mstride = static_cast<GLsizei>(r.geometry.format.moving_stride());
                const auto sstride = static_cast<GLsizei>(r.geometry.format.stride);
                if (sb.dyn_buf != ring.dynamic_vbo || sb.dyn_off != r.geometry.dynamic_offset || sb.dyn_stride != mstride) {
                    glBindVertexBuffer(0, ring.dynamic_vbo, r.geometry.dynamic_offset, mstride);
                    sb.dyn_buf = ring.dynamic_vbo; sb.dyn_off = r.geometry.dynamic_offset; sb.dyn_stride = mstride;
                }
                if (sb.stat_buf != r.geometry.buffer || sb.stat_off != r.geometry.static_offset || sb.stat_stride != sstride) {
                    glBindVertexBuffer(1, r.geometry.buffer, r.geometry.static_offset, sstride);
                    sb.stat_buf = r.geometry.buffer; sb.stat_off = r.geometry.static_offset; sb.stat_stride = sstride;
                }
            }
            if (!format.matrices) {
                const auto& mask = p.latch_mask;
                if ((mask[0] & (~latches_known[0] | (latches[0] ^ r.latches[0]))) ||
                    (mask[1] & (~latches_known[1] | (latches[1] ^ r.latches[1]))) ||
                    (mask[2] & (~latches_known[2] | (latches[2] ^ r.latches[2])))) {
                    glVertexAttribI4ui(14, r.latches[0], r.latches[1], r.latches[2], 0);
                    latches = r.latches;
                    latches_known = {{~0u, ~0u, ~0u}};
                }
            }
            const auto& b = r.blocks;
            if ((p.reads_matrices || format.matrices) && bound_blocks.matrices != b.matrices) {
                glBindBufferRange(GL_UNIFORM_BUFFER, 2, ring.ubo, b.matrices, transform_matrix_bytes);
                bound_blocks.matrices = b.matrices;
            }
            if (bound_blocks.shared != b.shared) {
                glBindBufferRange(GL_UNIFORM_BUFFER, 0, ring.ubo, b.shared, transform_shared_bytes);
                bound_blocks.shared = b.shared;
            }
            if (b.post != no_block && bound_blocks.post != b.post) {
                glBindBufferRange(GL_UNIFORM_BUFFER, 3, ring.ubo, b.post, transform_post_bytes);
                bound_blocks.post = b.post;
            }
            if (r.instances)
                glBindBufferRange(GL_UNIFORM_BUFFER, 1, ring.ubo, r.instance_offset,
                                  static_cast<GLsizeiptr>(r.instances) * transform_instance_rows * 16);
            const auto& entry = states[r.state];
            const DrawStateView s(seg.raster_states[entry.raster], *entry.textures, entry.tev);
            if (!raster_current || lower != lower_current || (state != r.state && (r.raster_changed || !in_order))) apply_raster(s, lower);
            state = r.state; raster_current = true; lower_current = lower;
            apply_uniforms(p, s, p.uniform_chain_valid ? r.uniform_changes : 0xffff);
            p.uniform_chain_valid = true;
            unsigned changed = r.texture_changes | (p.maps & ~texture_current);
            if (changed) {
                const auto& ts = seg.texture_sets[r.texture_set];
                while (changed) {
                    const unsigned map = __builtin_ctz(changed);
                    changed &= changed - 1;
                    if (bound[map] != ts.textures[map]) {
                        if (active_unit != map) { glActiveTexture(GL_TEXTURE0 + map); active_unit = map; }
                        glBindTexture(GL_TEXTURE_2D, ts.textures[map]);
                        bound[map] = ts.textures[map];
                    }
                    if (bound_samplers[map] != ts.samplers[map]) {
                        glBindSampler(map, ts.samplers[map]);
                        bound_samplers[map] = ts.samplers[map];
                        if (ts.samplers[map]) samplers_bound_mask |= static_cast<std::uint8_t>(1u << map);
                    }
                }
            }
            texture_current |= p.maps;
            // Explicit bounds spare drivers an index scan to find the vertex range.
            const auto submit = [&] {
                if (r.resident && r.instances) {
                    const auto& g = r.geometry;
                    glDrawElementsInstancedBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(r.count),
                        g.short_indices ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                        reinterpret_cast<const void*>(std::uintptr_t{g.index_offset}), static_cast<GLsizei>(r.instances), g.base_vertex);
                } else if (r.resident) {
                    const auto& g = r.geometry;
                    glDrawRangeElementsBaseVertex(GL_TRIANGLES, r.low, r.high, static_cast<GLsizei>(r.count),
                        g.short_indices ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                        reinterpret_cast<const void*>(std::uintptr_t{g.index_offset}), g.base_vertex);
                } else {
                    const auto& run_obj = runs[r.run];
                    const GLint base_vertex = static_cast<GLint>(run_obj.base / run_obj.format.stride);
                    if (base_vertex)
                        glDrawRangeElementsBaseVertex(GL_TRIANGLES, r.low, r.high, static_cast<GLsizei>(r.count), GL_UNSIGNED_INT,
                            reinterpret_cast<const void*>(std::uintptr_t{r.first} * 4), base_vertex);
                    else
                        glDrawRangeElements(GL_TRIANGLES, r.low, r.high, static_cast<GLsizei>(r.count), GL_UNSIGNED_INT,
                            reinterpret_cast<const void*>(std::uintptr_t{r.first} * 4));
                }
            };
            submit();
            ++completed.submissions;
            if (s.raster.alpha_factors == 2 && p.constant_alpha_used && s.constant_alpha[0] != 0) {
                alpha_pass(p, s);
                submit();
                end_alpha_pass(p, s);
                ++completed.submissions;
            }
        };
        // Programs that are not fast reinterpret the EFB format in draw order.
        const bool defer = seg.all_fast;
        for (std::size_t i = 0, n = records.size(); i < n; ++i) {
            if (i + 1 < n) {
                __builtin_prefetch(&records[i + 1], 0, 1);
                __builtin_prefetch(records[i + 1].program, 0, 1);
            }
            const auto& r = records[i];
            const bool is_strip = (r.flags & 1) != 0;
            const bool is_split = (r.flags & 2) != 0;
            if (!defer || !is_strip) issue(r, false);
            // Uniform deltas are recorded against the program's previous draw.
            else r.program->uniform_chain_valid = false;
            if (!defer && is_split) issue(r, true);
        }
        if (defer && seg.has_strip_or_split) {
            for (const auto& r : records)
                if (r.flags & 3) {
                    r.program->uniform_chain_valid = false;
                    issue(r, (r.flags & 2) != 0);
                }
            // The next segment's deltas start from the last draw in recording order.
            for (const auto& r : records) r.program->uniform_chain_valid = false;
        }
        for (unsigned m = samplers_bound_mask; m; m &= m - 1) glBindSampler(__builtin_ctz(m), 0);
        if (bound_vao != 0) glBindVertexArray(0);
        if (gl.strip) { glBindFramebuffer(GL_FRAMEBUFFER, efb_framebuffer); gl.strip = false; }
        tile_offset = 0;
        gl_check("direct GX segment");
        ++completed.segments;
    }
    void reset_segment() {
        vertices.clear(); indices.clear(); uniforms.clear(); records.clear(); texture_sets.clear();
        states.clear(); runs.clear(); raster_states.clear();
        seg_track = {};
        for (auto slot : retired_geometries) {
            delete_geometry(slot);
            geom_hot[slot] = {};
            geom_cold[slot] = {};
            geom_free.push_back(slot);
        }
        retired_geometries.clear();
        ++segment;
        first_covers = false;
        evict_geometry();
        last_state.valid = last_uniform.valid = false;
        uniform_reach = 0;
        instance_group.open = false;
        textures_changed();
        evict_textures();
        evict_programs(nullptr);
    }
};

GlesDirect::GlesDirect(GlesDirectLimits limits, FramebufferFetch fetch, Target target)
    : impl_(std::make_unique<Impl>(limits, fetch, std::move(target))) {}
GlesDirect::~GlesDirect() = default;
void GlesDirect::draw(const State& state, const Draw& draw, MemoryReader& memory, TextureCmprModel cmpr) {
    impl_->draw(state, draw, memory, cmpr);
}
unsigned GlesDirect::link_internal(const std::vector<std::uint32_t>& words, const std::string& vertex, const std::string& fragment) {
    return impl_->link_internal(words, vertex, fragment);
}
void GlesDirect::flush() { impl_->flush(); }
void GlesDirect::discard_draws() { impl_->flush(true); }
std::uint64_t GlesDirect::rendered_flushes() const { return impl_->rendered_flushes; }
void GlesDirect::context_handoff(bool shared) { impl_->shared_context = shared; ++impl_->state_serial; }
void GlesDirect::next_frame() { ++impl_->state_serial; ++impl_->frame; impl_->textures_changed(); impl_->pack_loose(); impl_->prune_compositions(); }
void GlesDirect::invalidate(const void* data, std::size_t size) {
    impl_->invalidate_pointer(static_cast<const std::uint8_t*>(data), size);
}
GlesDirect::ResidentTarget GlesDirect::resident_copy(const TextureCopy& p, std::uint32_t token, std::uint8_t* destination, std::size_t capacity,
                                                     std::uint64_t write_back, bool landed) {
    return impl_->resident_copy(p, token, destination, capacity, write_back, landed);
}
bool GlesDirect::land_write_back(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels, bool encoded) {
    return impl_->land_write_back(token, write_back, std::move(texels), encoded);
}
void GlesDirect::release(std::uint32_t token, std::size_t bytes) { impl_->release(token, bytes); }
void GlesDirect::before_read(const void* data, std::size_t size) {
    impl_->before_read(reinterpret_cast<std::uintptr_t>(data), size);
}
void GlesDirect::before_write(const void* data, std::size_t size) {
    impl_->before_write(reinterpret_cast<std::uintptr_t>(data), size);
}
bool GlesDirect::resident_in(const void* data, std::size_t size) const {
    return impl_->resident_in(reinterpret_cast<std::uintptr_t>(data), size);
}
GlesProgramBuilderStats GlesDirect::program_builder() const {
    return impl_->builder ? impl_->builder->stats() : GlesProgramBuilderStats{};
}

bool link_unready_program(bool requested, std::chrono::milliseconds waited, unsigned link_ms, std::chrono::milliseconds since_link,
                          unsigned interval_ms) {
    return requested && link_ms && waited.count() >= std::chrono::milliseconds::rep(link_ms) &&
           since_link.count() >= std::chrono::milliseconds::rep(interval_ms);
}

void GlesDirect::build_programs_in_background() {
    if (impl_->builder) impl_->builder->background();
}

GlesDirectStats GlesDirect::stats() const {
    std::lock_guard<std::mutex> lock(impl_->spare_mutex);
    auto result = impl_->stats;
    result.textures = impl_->textures.size();
    result.geometries = impl_->live_geometries;
    result.programs = impl_->programs.size();
    result.program_link_us = impl_->link_us.load();
    result.unready_draws = impl_->unready_draws.load();
    for (unsigned i = 0; i < 5; ++i) result.program_waits[i] = impl_->program_waits[i].load();
    result.program_wait_max_ms = impl_->program_wait_max_ms.load();
    result.fallback_links = impl_->fallback_links.load();
    result.fallback_link_max_ms = impl_->fallback_link_max_ms.load();
    result.rejected_programs = impl_->rejected_programs.load();
    if (impl_->program_cache) result.program_cache = impl_->program_cache->stats();
    return result;
}

} // namespace starlet::gx
