#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace starlet::gx {

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

enum class AttributeMode : std::uint8_t { none, direct, index8, index16 };

struct Attribute {
    AttributeMode mode = AttributeMode::none;
    std::uint8_t components = 0;
    std::uint8_t format = 0;
    std::uint8_t fraction_bits = 0;
    std::uint8_t indices = 1;
    std::size_t fifo_bytes = 0;
};

struct VertexLayout {
    std::array<bool, 9> matrix_indices{};
    Attribute position;
    Attribute normal;
    std::array<Attribute, 2> colors{};
    std::array<Attribute, 8> texcoords{};
    bool byte_dequant = false;
    std::size_t stride = 0;
};

struct TexGen {
    bool projected = false;
    bool input_abc1 = false;
    std::uint8_t type = 0;
    std::uint8_t source_row = 0;
    std::uint8_t bump_source = 0;
    std::uint8_t bump_light = 0;
};

// A texture size past the 1024 texels a GX image register holds, which a host gives its own
// textures (a PC port joining a font's pages into one image). It applies while the map's
// register holds the extent's low ten bits in each dimension; zero when unset.
struct TextureExtent {
    std::uint16_t width = 0, height = 0;
    bool operator==(const TextureExtent& o) const { return width == o.width && height == o.height; }
    bool operator!=(const TextureExtent& o) const { return !(*this == o); }
};

struct PaletteBlock {
    std::array<std::uint8_t, 512> bytes{};
    std::uint64_t generation = 0;
    std::uint16_t valid_chunks = 0;
};

// GX's EFB is 640x528 pixels. A render mode draws its frame into the top `height`
// rows (456 for Super Mario Galaxy, 480 for NTSC GameCube modes); the rows below hold
// scratch work such as blur strips, which renderers keep in a separate target.
struct EfbLayout {
    static constexpr int width = 640, rows = 528;
    int height = 456;
    int strip_height() const { return rows - height; }
    bool valid() const { return height > 0 && height <= rows && height % 2 == 0; }
    bool operator==(const EfbLayout& other) const { return height == other.height; }
    bool operator!=(const EfbLayout& other) const { return !(*this == other); }
};

class State {
public:
    explicit State(EfbLayout efb = {});
    static constexpr std::size_t xf_words = 0x1058;
    static constexpr std::size_t palette_bytes = 512 * 1024;

    const EfbLayout& efb() const { return efb_; }
    std::uint32_t bp(std::uint8_t address) const { return bp_[address]; }
    std::uint32_t cp(std::uint8_t address) const { return cp_[address]; }
    // E0..E7 select separate regular/konst banks with BP bit23. half is 0..7.
    std::uint32_t tev_register(bool konst, std::uint8_t half) const;
    std::uint32_t xf(std::uint16_t address) const;
    const std::uint32_t* xf_data() const { return xf_.data(); } // xf_words entries.
    TexGen texgen(std::uint8_t index) const;
    // Effective XF row index: PN=0, TEX0..7=1..8; distinct from raw CP/XF writes.
    std::uint8_t matrix_index(std::uint8_t attribute) const;
    bool vertex_layout(std::uint8_t vat, VertexLayout& layout, std::string& error) const;
    // Offsets are relative to TMEM 0x80000. A State copy retains prior palette bytes.
    bool read_palette(std::size_t offset, std::uint8_t* destination, std::size_t size) const;
    bool palette_generation(std::size_t offset, std::size_t size, std::uint64_t& generation) const;
    std::uint64_t revision() const { return revision_; }
    // Revisions are comparable only within one decoder's history. Copies share it.
    std::uint64_t revision_domain() const { return revision_domain_; }
    // Per-category change counters; each change also advances revision().
    std::uint64_t bp_revision() const { return bp_revision_; }
    // BP changes other than regular-bank TEV color registers (E0..E7 with bit23 clear).
    std::uint64_t bp_state_revision() const { return bp_state_revision_; }
    std::uint64_t cp_revision() const { return cp_revision_; }
    // CP changes other than array bases and strides (A0..BF), which no vertex layout reads.
    std::uint64_t cp_layout_revision() const { return cp_layout_revision_; }
    std::uint64_t xf_memory_revision() const { return xf_memory_revision_; } // XF below 0x1000.
    std::uint64_t xf_register_revision() const { return xf_register_revision_; }
    // XF memory changes reaching words 0x500 and above: post-transform matrices and lights.
    std::uint64_t xf_post_light_revision() const { return xf_post_light_revision_; }
    std::uint64_t matrix_index_revision() const { return matrix_index_revision_; }
    // Fine-grained change counters for direct rendering caches.
    std::uint64_t program_revision() const { return program_revision_; }
    std::uint64_t raster_revision() const { return raster_revision_; }
    std::uint64_t texture_binding_revision() const { return texture_binding_revision_; }
    std::uint64_t texture_invalidation_revision() const { return texture_invalidation_revision_; }
    std::uint64_t texture_state_revision() const { return texture_state_revision_; }
    std::uint64_t indirect_matrix_revision() const { return indirect_matrix_revision_; }
    std::uint64_t tev_color_revision() const { return tev_color_revision_; }
    std::uint64_t tev_other_revision() const { return tev_other_revision_; }
    std::uint64_t xf_shared_revision() const { return xf_shared_revision_; }
    std::uint64_t texture_bp_hash() const { return texture_bp_hash_; }
    // XF memory words [first, end) written by the change that advanced xf_memory_revision() to revision.
    struct XfWrite { std::uint64_t revision = 0; std::uint16_t first = 0, end = 0; };
    XfWrite last_xf_memory_write() const { return last_xf_memory_write_; }
    const TextureExtent& texture_extent(std::uint8_t map) const { return texture_extents_[map & 7]; }
    // The BP/XF words that shape a direct shader, in direct_program_words order,
    // excluding its vertex format and shading-policy-dependent suffix.
    const std::array<std::uint32_t, 96>& program_registers() const { sync_program_registers(); return program_registers_; }
    std::uint64_t program_register_hash() const { sync_program_registers(); return fold_lanes(program_lanes_.data()); }
    struct DrawRegisters {
        std::array<std::uint32_t, 278> words{};
        // Four 32-bit lane sums of word * coefficient per word-index residue: words below 270, then the regular TEV colours.
        std::array<std::uint32_t, 8> lanes{};
        // batched leaves out the regular TEV colours, !indirect the indirect matrices (BP 06..0E).
        std::uint64_t hash(bool batched, bool indirect = true) const;
        bool matches(const DrawRegisters&, bool batched, bool indirect = true) const;
    };
    const DrawRegisters& draw_registers() const { sync_draw_registers(); return draw_registers_; }

private:
    friend class Decoder;
    friend struct TraceAccess;
    static constexpr std::uint8_t kBpProgram  = 1u << 0;
    static constexpr std::uint8_t kBpRaster   = 1u << 1;
    static constexpr std::uint8_t kBpTexBind  = 1u << 2;
    static constexpr std::uint8_t kBpTexState = 1u << 3;
    static constexpr std::uint8_t kBpIndirect = 1u << 4;
    static constexpr std::uint8_t kBpTevOther = 1u << 5;
    static constexpr std::uint8_t kBpTexHash  = 1u << 6;
    static constexpr std::uint8_t kXfProgram  = 1u << 0;
    static constexpr std::uint8_t kXfRaster   = 1u << 1;
    static constexpr std::uint8_t kXfShared   = 1u << 2;
    static constexpr auto bp_category_ = [] {
        std::array<std::uint8_t, 256> c{};
        for (unsigned a = 0; a < 256; ++a) {
            std::uint8_t f = 0;
            if (a == 0x00) f = kBpProgram | kBpRaster | kBpTexState;
            else if (a >= 0x06 && a <= 0x0e) f = kBpIndirect;
            else if (a >= 0x10 && a <= 0x1f) f = kBpProgram | kBpTexState;
            else if (a >= 0x20 && a <= 0x22) f = kBpRaster;
            else if (a >= 0x25 && a <= 0x27) f = kBpProgram | kBpTexState;
            else if (a >= 0x28 && a <= 0x2f) f = kBpProgram;
            else if (a >= 0x30 && a <= 0x3f) f = kBpTexState;
            else if (a >= 0x40 && a <= 0x43) f = kBpProgram | kBpRaster;
            else if (a == 0x44 || a == 0x59 || a == 0x68) f = kBpRaster;
            else if (a == 0x65 || a == 0x66) f = kBpTexBind | kBpTexState;
            else if ((a >= 0x80 && a <= 0x83) || (a >= 0xa0 && a <= 0xa3))
                f = kBpProgram | kBpTexBind | kBpTexState | kBpTexHash;
            else if (a >= 0x80 && a <= 0xbf) f = kBpTexBind | kBpTexState | kBpTexHash;
            else if (a >= 0xc0 && a <= 0xdf) f = kBpProgram;
            else if (a == 0xe8 || a == 0xf1) f = kBpProgram | kBpRaster;
            else if (a >= 0xe9 && a <= 0xf2) f = kBpRaster;
            else if (a == 0xf3) f = kBpProgram | kBpTevOther;
            else if (a == 0xf4) f = kBpRaster | kBpTevOther;
            else if (a == 0xf5) f = kBpProgram | kBpRaster | kBpTevOther;
            else if (a >= 0xf6 && a <= 0xfd) f = kBpProgram;
            c[a] = f;
        }
        return c;
    }();
    static constexpr auto xf_category_ = [] {
        std::array<std::uint8_t, 88> c{};
        for (unsigned i = 0; i < 88; ++i) {
            std::uint8_t f = 0;
            if (i == 0x05 || i == 0x09 || (i >= 0x0e && i <= 0x12) || i == 0x3f ||
                (i >= 0x40 && i <= 0x47) || (i >= 0x50 && i <= 0x57)) f |= kXfProgram;
            if (i == 0x26) f |= kXfProgram | kXfShared;
            if (i >= 0x1a && i <= 0x1f) f |= kXfRaster;
            if ((i >= 0x0a && i <= 0x0d) || (i >= 0x20 && i <= 0x25)) f |= kXfShared;
            c[i] = f;
        }
        return c;
    }();
    void bump_bp_categories(std::uint8_t address, std::uint32_t old_val, std::uint32_t new_val) {
        const auto cat = bp_category_[address];
        if (!cat) return;
        if (cat & kBpProgram)  ++program_revision_;
        if (cat & kBpRaster)   ++raster_revision_;
        if (cat & kBpTexBind)  ++texture_binding_revision_;
        if (cat & kBpTexState) ++texture_state_revision_;
        if (cat & kBpIndirect) ++indirect_matrix_revision_;
        if (cat & kBpTevOther) ++tev_other_revision_;
        if (cat & kBpTexHash) {
            const std::uint64_t coeff = (std::uint64_t{address} + 1) * 0x9e3779b97f4a7c15ull;
            texture_bp_hash_ += (std::uint64_t{new_val} - std::uint64_t{old_val}) * coeff;
        }
    }
    void bump_xf_categories(std::size_t address) {
        const std::size_t i = address - 0x1000;
        if (i >= 88) return;
        const auto cat = xf_category_[i];
        if (!cat) return;
        if (cat & kXfProgram) ++program_revision_;
        if (cat & kXfRaster)  ++raster_revision_;
        if (cat & kXfShared)  ++xf_shared_revision_;
    }
    // Register writes only mark their address. The key words and hashes below are brought up to date
    // from the register images when a draw reads them, so a register rewritten between draws, or one
    // no key covers, costs a bit set instead of a table walk. Single-threaded, like the rest of State.
    void mark_bp(std::uint8_t address) {
        const auto bit = std::uint64_t{1} << (address & 63);
        prog_bp_dirty_[address >> 6] |= bit;
        draw_bp_dirty_[address >> 6] |= bit;
    }
    void mark_xf(std::size_t address) {
        const std::size_t i = address - 0x1000;
        if (i < 88) {
            const auto bit = std::uint64_t{1} << (i & 63);
            prog_xf_dirty_[i >> 6] |= bit;
            draw_xf_dirty_[i >> 6] |= bit;
        }
    }
    void sync_program_registers() const {
        if (prog_bp_dirty_[0] | prog_bp_dirty_[1] | prog_bp_dirty_[2] | prog_bp_dirty_[3] | prog_xf_dirty_[0] | prog_xf_dirty_[1])
            sync_program_dirty();
    }
    void sync_draw_registers() const {
        if (draw_bp_dirty_[0] | draw_bp_dirty_[1] | draw_bp_dirty_[2] | draw_bp_dirty_[3] | draw_xf_dirty_[0] | draw_xf_dirty_[1])
            sync_draw_dirty();
    }
    static std::uint64_t fold_lanes(const std::uint32_t* lanes) {
        auto h = (std::uint64_t{lanes[0]} | std::uint64_t{lanes[1]} << 32) ^
                 ((std::uint64_t{lanes[2]} | std::uint64_t{lanes[3]} << 32) * 0x9e3779b97f4a7c15ull);
        h = (h ^ (h >> 32)) * 0xd6e8feb86659fd93ull;
        return h ^ (h >> 29);
    }
    void sync_program_dirty() const;
    void sync_draw_dirty() const;
    void program_word(unsigned index, std::uint32_t value) const;
    void draw_word(unsigned index, std::uint32_t value) const;
    void rebuild_program_registers() const;
    void rebuild_draw_registers() const;
    void rebuild_registers() const;
    void recompute_texture_bp_hash();
    EfbLayout efb_;
    std::array<std::uint32_t, 256> bp_{};
    std::array<std::uint32_t, 256> cp_{};
    std::array<std::array<std::uint32_t, 8>, 2> tev_registers_{};
    std::array<std::uint32_t, xf_words> xf_{};
    std::array<std::shared_ptr<const PaletteBlock>, palette_bytes / 512> palette_{};
    std::array<std::uint8_t, 9> matrix_indices_{};
    std::uint32_t bp_mask_ = 0x00ffffff;
    std::uint64_t palette_generation_ = 0;
    static std::uint64_t new_revision_domain();
    std::uint64_t revision_domain_ = new_revision_domain();
    std::uint64_t revision_ = 0;
    std::uint64_t bp_revision_ = 0, bp_state_revision_ = 0, cp_revision_ = 0, xf_memory_revision_ = 0, xf_register_revision_ = 0;
    std::uint64_t cp_layout_revision_ = 0, matrix_index_revision_ = 0, xf_post_light_revision_ = 0;
    std::uint64_t program_revision_ = 0, raster_revision_ = 0, texture_binding_revision_ = 0, texture_state_revision_ = 0;
    std::uint64_t texture_invalidation_revision_ = 0;
    std::uint64_t indirect_matrix_revision_ = 0, tev_color_revision_ = 0, tev_other_revision_ = 0, xf_shared_revision_ = 0;
    std::uint64_t texture_bp_hash_ = 0;
    XfWrite last_xf_memory_write_;
    std::array<TextureExtent, 8> texture_extents_{};
    mutable std::array<std::uint32_t, 96> program_registers_{};
    mutable std::array<std::uint32_t, 4> program_lanes_{};
    mutable DrawRegisters draw_registers_;
    mutable std::array<std::uint64_t, 4> prog_bp_dirty_{};
    mutable std::array<std::uint64_t, 2> prog_xf_dirty_{};
    mutable std::array<std::uint64_t, 4> draw_bp_dirty_{};
    mutable std::array<std::uint64_t, 2> draw_xf_dirty_{};
};

} // namespace starlet::gx
