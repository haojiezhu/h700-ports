#include "starlet/gx/direct.hpp"

#include <cstring>

namespace starlet::gx {
namespace {
DrawStatus reject(DrawError error, const std::string& message) { return {error, message}; }
std::uint32_t texture_mode(const State& state, unsigned map) {
    return state.bp(static_cast<std::uint8_t>((map < 4 ? 0x80 : 0xa0) + map % 4));
}
unsigned texture_filter(const State& state, unsigned map) { return (texture_mode(state, map) >> 5) & 7; }
}

namespace {
// Bit 2i: a colour component of TEV register i lies outside 0..255; bit 2i+1: its alpha
// does. Only those registers need the fast program's 8-bit operand wrap.
std::uint8_t wide_registers(const State& state) {
    auto wide = [](std::uint32_t word, unsigned shift) {
        const auto value = static_cast<std::int32_t>((word >> shift) & 0x7ff) - (((word >> shift) & 0x400) ? 0x800 : 0);
        return value < 0 || value > 255;
    };
    std::uint8_t bits = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const auto ra = state.tev_register(false, static_cast<std::uint8_t>(i * 2));
        const auto bg = state.tev_register(false, static_cast<std::uint8_t>(i * 2 + 1));
        if (wide(ra, 0) || wide(bg, 0) || wide(bg, 12)) bits |= 1u << (2 * i);
        if (wide(ra, 12)) bits |= 1u << (2 * i + 1);
    }
    return bits;
}
// Sampled maps whose LOD bias can change a texel: a nonzero bias with mipmaps or with
// different minification and magnification filters.
std::uint8_t biased_maps(const State& state) {
    std::uint8_t biased = 0;
    for (unsigned map = 0; map < 8; ++map) {
        const auto mode = texture_mode(state, map);
        if ((mode & 0x1fe00) && ((mode & 0x60) || ((mode >> 7) & 1) != ((mode >> 4) & 1))) biased |= 1u << map;
    }
    if (!biased) return 0;
    const unsigned stages = ((state.bp(0x00) >> 10) & 15) + 1, lookups = (state.bp(0x00) >> 16) & 7;
    const bool z_texture = (state.bp(0xf5) >> 2) & 3;
    std::uint8_t sampled = 0;
    for (unsigned i = 0; i < stages; ++i) {
        const auto order = state.bp(static_cast<std::uint8_t>(0x28 + i / 2)) >> ((i & 1) * 12);
        if ((order & 64) || (z_texture && i + 1 == stages)) sampled |= 1u << (order & 7);
    }
    for (unsigned i = 0; i < lookups && i < 4; ++i) sampled |= 1u << ((state.bp(0x27) >> (i * 6)) & 7);
    return biased & sampled;
}
// GX_PTIDENTITY (post-transform rows 61-63) holds the identity, as GXInit loads it.
bool identity_post(const State& state) {
    static constexpr std::uint32_t identity[12] = {0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0};
    return !std::memcmp(state.xf_data() + 0x5f4, identity, sizeof identity);
}
// Texgens whose q stays 1: 2x4 or colour sources whose post transform, if any, is the identity.
std::uint8_t affine_coordinates(const State& state, const TransformPipeline& p) {
    const bool identity = identity_post(state);
    std::uint8_t mask = 0;
    for (unsigned i = 0; i < p.texgen_count; ++i) {
        const auto& t = p.texgens[i];
        if (t.type == 1) { mask |= ((mask >> t.emboss_source) & 1u) << i; continue; }
        if (t.type >= 2 || (!t.projected && (!p.dual_texture || (identity && t.post_row == 61 && !t.normalize)))) mask |= 1u << i;
    }
    return mask;
}
// Fog type, projection and range-adjustment enable select the fast fragment program.
// Projection and range adjustment are read only while fog is on, as the raster plan reads them.
std::uint8_t fast_fog(const State& state) {
    const unsigned type = (state.bp(0xf1) >> 21) & 7;
    if (!type) return 0;
    return static_cast<std::uint8_t>(type | ((state.bp(0xf1) >> 20) & 1) << 3 | ((state.bp(0xe8) >> 10) & 1) << 4);
}
}

DirectProgramKey direct_program_key(const State& state, const VertexLayout& layout, FramebufferFetch fetch,
                                    DirectShading shading, std::uint8_t latched_normal) {
    DirectProgramKey key;
    const auto format = stream_format(layout);
    const bool fast = shading == DirectShading::fast;
    const std::uint32_t latched = format.normal_vectors ? 0 : latched_normal;
    key.edges[0] = std::uint32_t{format.normal_vectors} | (std::uint32_t{format.colors} << 4) |
                   (std::uint32_t{format.texcoords} << 8) | (static_cast<std::uint32_t>(fetch) << 16) |
                   (std::uint32_t{fast} << 20) | (latched << 21);
    const auto pixel = state.bp(0x43);
    if (fast) {
        key.count = 5;
        key.edges[1] = (state.bp(0x40) & 1u) | ((pixel & 7) == 1 ? (state.bp(0x42) & 0x100u) : 0u);
        key.edges[2] = identity_post(state);
        key.edges[3] = fast_fog(state);
        key.edges[4] = direct_program_register_word(state, shading);
    } else {
        key.count = 3;
        key.edges[1] = (state.bp(0x40) & 1u) | ((pixel & 7) == 1 ? ((state.bp(0x41) & 0xfffu) << 1) |
                       ((state.bp(0x42) & 0x100u) << 5) : 0u);
        for (unsigned map = 0; map < 8; ++map) key.edges[2] |= texture_filter(state, map) << (map * 3);
    }
    key.hash = state.program_register_hash();
    for (unsigned i = 0; i < key.count; ++i) key.hash = (key.hash ^ key.edges[i]) * 0x100000001b3ull;
    return key;
}

bool DirectProgramKey::matches(const State& state, const std::vector<std::uint32_t>& words) const {
    const auto& registers = state.program_registers();
    return words.size() == registers.size() + count && words[0] == edges[0] &&
           !std::memcmp(words.data() + 1, registers.data(), sizeof registers) &&
           !std::memcmp(words.data() + 1 + registers.size(), edges.data() + 1, (count - 1) * sizeof(std::uint32_t));
}

void direct_program_words(const State& state, const VertexLayout& layout, FramebufferFetch fetch, DirectShading shading,
                          std::vector<std::uint32_t>& words, std::uint8_t latched_normal) {
    words.clear();
    const auto format = stream_format(layout);
    const bool fast = shading == DirectShading::fast;
    const std::uint32_t latched = format.normal_vectors ? 0 : latched_normal;
    words.push_back(std::uint32_t{format.normal_vectors} | (std::uint32_t{format.colors} << 4) |
                    (std::uint32_t{format.texcoords} << 8) | (static_cast<std::uint32_t>(fetch) << 16) | (std::uint32_t{fast} << 20) |
                    (latched << 21));
    for (std::uint16_t a : {0x1005, 0x1009, 0x100e, 0x100f, 0x1010, 0x1011, 0x1012, 0x1026, 0x103f}) words.push_back(state.xf(a));
    for (std::uint16_t a = 0x1040; a < 0x1048; ++a) words.push_back(state.xf(a));
    for (std::uint16_t a = 0x1050; a < 0x1058; ++a) words.push_back(state.xf(a));
    words.push_back(state.bp(0x00) & ~0xc000u); // Cull mode is raster state.
    for (unsigned a = 0x10; a < 0x20; ++a) words.push_back(state.bp(static_cast<std::uint8_t>(a)));
    for (unsigned a = 0x25; a < 0x30; ++a) words.push_back(state.bp(static_cast<std::uint8_t>(a)));
    for (unsigned a = 0xc0; a < 0xe0; ++a) words.push_back(state.bp(static_cast<std::uint8_t>(a)));
    words.push_back(state.bp(0xf3) & 0xff0000u); // Alpha references are uniforms.
    for (unsigned a = 0xf5; a < 0xfe; ++a) words.push_back(state.bp(static_cast<std::uint8_t>(a)));
    const auto pixel = state.bp(0x43);
    words.push_back(pixel);
    if (fast) {
        // Blending is GL state; only the forced-alpha enable shapes the program.
        words.push_back((state.bp(0x40) & 1u) | ((pixel & 7) == 1 ? (state.bp(0x42) & 0x100u) : 0u));
        words.push_back(identity_post(state));
        words.push_back(fast_fog(state));
        words.push_back(direct_program_register_word(state, shading));
        return;
    }
    // RGBA6 programs fix blend/subtract, factors, masks, dither and the forced-alpha enable.
    words.push_back((state.bp(0x40) & 1u) | ((pixel & 7) == 1 ? ((state.bp(0x41) & 0xfffu) << 1) | ((state.bp(0x42) & 0x100u) << 5) : 0u));
    std::uint32_t filters = 0;
    for (unsigned map = 0; map < 8; ++map) filters |= texture_filter(state, map) << (map * 3);
    words.push_back(filters);
}

void canonical_program_words(std::vector<std::uint32_t>& words) {
    // Positions in direct_program_words.
    constexpr unsigned texgen_count = 9, texgens = 10, post_texgens = 18, gen_mode = 26, indirect_stages = 27, indirect_scales = 43,
                       indirect_orders = 45, orders = 46, combiners = 54, konstants = 88;
    if (words.size() < 96) return;
    for (unsigned i = words[texgen_count] & 15; i < 8; ++i) words[texgens + i] = words[post_texgens + i] = 0;
    const unsigned stages = ((words[gen_mode] >> 10) & 15) + 1, lookups = std::min((words[gen_mode] >> 16) & 7, 4u);
    for (unsigned i = stages; i < 16; ++i) {
        words[indirect_stages + i] = words[combiners + 2 * i] = words[combiners + 2 * i + 1] = 0;
        words[orders + i / 2] &= i & 1 ? 0x000fffu : 0xfff000u;
        words[konstants + i / 2] &= i & 1 ? 0x003fffu : 0xffc00fu; // The low four bits are a swap table's.
    }
    for (unsigned i = lookups; i < 4; ++i) {
        words[indirect_scales + i / 2] &= i & 1 ? 0x00ffu : 0xff00u;
        words[indirect_orders] &= ~(0x3fu << (6 * i));
    }
}

namespace {
struct NoMemory : MemoryReader {
    bool copy(std::uint32_t, std::uint8_t*, std::size_t) override { return false; }
};
struct NoDraws : CommandSink {
    bool draw(const State&, const Draw&, MemoryReader&) override { return false; }
    bool bp_write(const State&, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
}

std::uint32_t direct_program_register_word(const State& state, DirectShading shading) {
    return shading == DirectShading::fast ? wide_registers(state) | std::uint32_t{biased_maps(state)} << 8 : 0;
}

bool direct_program_state(const std::vector<std::uint32_t>& words, State& state, VertexLayout& layout,
                          std::uint8_t* latched_normal) {
    if (words.size() != 101) return false;
    const auto format = words[0];
    const auto normals = format & 15, colors = (format >> 4) & 15, fetch = (format >> 16) & 15;
    const auto latched = (format >> 21) & 15;
    if (((format >> 20) & 1) != 1 || (format >> 25) || normals == 2 || normals > 3 || colors > 3 || fetch > 2) return false;
    if ((latched != 0 && latched != 3 && latched != 9) || (latched && normals) || (latched && !latched_normal)) return false;
    NoMemory memory;
    NoDraws sink;
    Decoder decoder(memory, sink);
    bool ok = true;
    auto u8 = [&](std::uint8_t v) { ok = ok && decoder.write_u8(v); };
    auto u32 = [&](std::uint32_t v) { ok = ok && decoder.write_u32(v); };
    auto xf = [&](std::uint16_t address, const std::uint32_t* values, unsigned count) {
        u8(0x10); u32(((count - 1u) << 16) | address);
        for (unsigned i = 0; i < count; ++i) u32(values[i]);
    };
    auto bp = [&](unsigned address, std::uint32_t value) { u8(0x61); u32((address << 24) | (value & 0xffffffu)); };
    std::size_t at = 1;
    for (std::uint16_t a : {0x1005, 0x1009, 0x100e, 0x100f, 0x1010, 0x1011, 0x1012, 0x1026, 0x103f}) xf(a, &words[at++], 1);
    xf(0x1040, &words[at], 8); at += 8;
    xf(0x1050, &words[at], 8); at += 8;
    bp(0x00, words[at++]);
    for (unsigned a = 0x10; a < 0x20; ++a) bp(a, words[at++]);
    for (unsigned a = 0x25; a < 0x30; ++a) bp(a, words[at++]);
    for (unsigned a = 0xc0; a < 0xe0; ++a) bp(a, words[at++]);
    bp(0xf3, words[at++]);
    for (unsigned a = 0xf5; a < 0xfe; ++a) bp(a, words[at++]);
    bp(0x43, words[at++]);
    const auto blend = words[at++];
    bp(0x40, blend & 1u);
    bp(0x42, blend & 0x100u);
    if (words[at++]) {
        static constexpr std::uint32_t identity[12] = {0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0};
        xf(0x5f4, identity, 12);
    }
    const auto fog = words[at++];
    bp(0xf1, ((fog & 7u) << 21) | (((fog >> 3) & 1u) << 20));
    bp(0xe8, ((fog >> 4) & 1u) << 10);
    // An out-of-range component stands for every one the wide flags cover.
    const auto wide = words[at++];
    for (unsigned i = 0; i < 4; ++i) {
        const std::uint32_t color = wide & (1u << (2 * i)) ? 0x7ffu : 0, alpha = wide & (2u << (2 * i)) ? 0x7ffu : 0;
        bp(0xe0 + 2 * i, color | (alpha << 12));
        bp(0xe1 + 2 * i, 0);
    }
    for (unsigned map = 0; map < 8; ++map)
        if (wide & (0x100u << map)) bp((map < 4 ? 0x80 : 0xa0) + map % 4, 0x220); // Any bias, with mipmaps.
    if (!ok) return false;
    state = decoder.state();
    layout = {};
    if (normals) { layout.normal.mode = AttributeMode::direct; layout.normal.components = normals == 3 ? 9 : 3; }
    for (unsigned i = 0; i < 2; ++i) if (colors & (1u << i)) layout.colors[i].mode = AttributeMode::direct;
    for (unsigned i = 0; i < 8; ++i) if (format & (0x100u << i)) layout.texcoords[i].mode = AttributeMode::direct;
    std::vector<std::uint32_t> rebuilt;
    direct_program_words(state, layout, static_cast<FramebufferFetch>(fetch), DirectShading::fast, rebuilt,
                         static_cast<std::uint8_t>(latched));
    if (rebuilt != words) return false;
    if (latched_normal) *latched_normal = static_cast<std::uint8_t>(latched);
    return true;
}

DirectProgramResult plan_direct_program(const State& state, const VertexLayout& layout, FramebufferFetch fetch, DirectShading shading,
                                        bool batched, std::uint8_t latched_normal, bool instanced, std::uint32_t batched_options) {
    auto fail = [](DrawError error, const std::string& message) { return DirectProgramResult{reject(error, message), {}}; };
    auto p = std::make_shared<DirectProgram>();
    const auto tev = capture_tev(state);
    if (!tev) return fail(DrawError::tev, tev.status.message);
    p->tev = tev.material->pipeline;
    const auto indirect = capture_indirect(state, p->tev);
    if (!indirect) return fail(DrawError::tev, indirect.status.message);
    p->indirect = *indirect.snapshot;
    std::uint8_t raster_colors = 0;
    for (unsigned i = 0; i < p->tev.stage_count; ++i) raster_colors |= tev_input_use(p->tev.stages[i]).raster_mask;
    const auto transform = capture_transform_pipeline(state, layout, raster_colors, p->transform, latched_normal);
    if (!transform) return fail(DrawError::transform, transform.message);
    if (batched) p->vertex_materials = transform_vertex_materials(p->transform);
    std::uint8_t direct_maps = 0;
    for (unsigned i = 0; i < p->tev.stage_count; ++i) {
        const auto& stage = p->tev.stages[i];
        const auto use = tev_input_use(stage);
        if (use.raster_mask & ~p->transform.computed_colors)
            return fail(DrawError::missing_input, "TEV consumes an unavailable raster color");
        if (!tev_stage_samples(p->tev, i)) continue;
        if (stage.texture_coord >= p->transform.texgen_count)
            return fail(DrawError::missing_input, "TEV consumes an unavailable texture coordinate");
        direct_maps |= 1u << stage.texture_map;
        const auto& s = p->indirect.stages[i];
        if (s.matrix > 3 || s.lookup > 3 || s.bias > 7 || s.wrap_s > 6 || s.wrap_t > 6 ||
            (s.matrix && !(p->indirect.lookup_mask & (1u << s.lookup))))
            return fail(DrawError::unsupported_state, "invalid captured indirect stage");
    }
    if (p->indirect.lookup_mask & ~15u) return fail(DrawError::unsupported_state, "invalid indirect lookup mask");
    p->maps = direct_maps;
    for (unsigned i = 0; i < 4; ++i) if (p->indirect.lookup_mask & (1u << i)) {
        const auto& lookup = p->indirect.lookups[i];
        if (lookup.coordinate >= p->transform.texgen_count)
            return fail(DrawError::missing_input, "indirect lookup consumes an unavailable coordinate");
        if (lookup.shift_s > 15 || lookup.shift_t > 15) return fail(DrawError::unsupported_state, "invalid indirect coordinate shift");
        p->maps |= 1u << lookup.map;
    }
    for (unsigned map = 0; map < 8; ++map) if (p->maps & (1u << map)) {
        const auto filter = texture_filter(state, map);
        if (filter != 0 && filter != 4) p->mip_maps |= 1u << map;
    }
    p->rgba6 = (state.bp(0x43) & 7) == 1;
    p->fast = shading == DirectShading::fast;
    p->early_depth = (state.bp(0x40) & 1) && (state.bp(0x43) & 64) && !p->tev.z_texture_op;
    p->z_texture = {p->tev.z_texture_op, p->tev.z_texture_type, (state.bp(0x40) & 1) != 0};
    if ((batched || instanced) && !p->fast) return fail(DrawError::unsupported_state, "batched and instanced programs require fast shading");
    if (batched_options && (!batched || (batched_options & ~batched_options_mask)))
        return fail(DrawError::unsupported_state, "invalid batched program options");
    p->batched_options = batched_options;
    p->batched = batched;
    p->instanced = instanced;
    if (p->fast) {
        p->constant_alpha = p->rgba6 && (state.bp(0x42) & 0x100);
        p->fog = fast_fog(state);
        p->affine = affine_coordinates(state, p->transform);
        p->biased_maps = biased_maps(state) & p->maps;
        const bool vertex_fog = batched_options & batched_vertex_fog;
        if (vertex_fog && (!(p->fog & 7) || (p->fog & 16) || p->z_texture.op))
            return fail(DrawError::unsupported_state, "vertex fog needs fog without range adjustment or a Z texture");
        const auto vertex = generate_transform_glsl(p->transform, TransformArithmetic::float32_candidate_v1, true, batched, p->affine, true,
                                                    instanced, vertex_fog ? p->fog : 0);
        if (!vertex) return fail(DrawError::transform, vertex.status.message);
        p->vertex = vertex.source;
        p->fragment = fast_fragment_source(p->tev, p->indirect, p->maps, p->early_depth, p->constant_alpha, batched, p->affine, p->fog,
                                           wide_registers(state), p->z_texture, (batched_options & batched_zero_alpha) != 0, vertex_fog,
                                           p->biased_maps);
        return {{}, std::move(p)};
    }
    if (p->rgba6) {
        const auto pixel = capture_pixel(state, PixelPolicy::candidate_v1);
        if (!pixel) return fail(DrawError::raster, pixel.status.message);
        if (pixel.snapshot->plan().format != PixelFormat::rgba6 || pixel.snapshot->plan().operation == PixelOperation::logic)
            return fail(DrawError::unsupported_state, "RGBA6 renderer requires owned copy/blend/subtract pixel state");
        p->pixel = pixel.snapshot->plan();
        p->needs_fetch = pixel.snapshot->plan().operation != PixelOperation::copy;
        if (p->needs_fetch && fetch != FramebufferFetch::arm && fetch != FramebufferFetch::ext)
            return fail(DrawError::unsupported_state, "RGBA6 blending requires coherent framebuffer fetch");
    }
    const auto vertex = generate_transform_glsl(p->transform, TransformArithmetic::float32_candidate_v1);
    if (!vertex) return fail(DrawError::transform, vertex.status.message);
    const auto shader = generate_tev_shader(p->tev, TevArithmeticModel::fixed8_candidate_v1);
    if (!shader) return fail(DrawError::tev, shader.status.message);
    p->vertex = vertex.source;
    p->fragment = gles_fragment_source(p->tev, shader.functions, p->indirect, p->maps, p->mip_maps, p->rgba6 ? &p->pixel : nullptr,
                                       p->needs_fetch, p->needs_fetch ? fetch : FramebufferFetch::none, p->early_depth,
                                       state.efb().height, p->z_texture);
    return {{}, std::move(p)};
}

DrawStatus plan_direct_raster(const State& state, const DirectProgram& program, DirectRasterState& out,
                              GuardBand guard_band, FractionalViewport fractional) {
    const auto raster = capture_raster(state);
    if (!raster) return reject(DrawError::raster, raster.status.message);
    const auto plan = program.fast ? plan_gles_raster_fast(*raster.snapshot, guard_band, fractional)
                                   : plan_gles_raster(*raster.snapshot, program.rgba6, guard_band, fractional);
    if (!plan)
        return reject(plan.status.error == RasterError::guard_band ? DrawError::guard_band : DrawError::raster, plan.status.message);
    out.raster = plan.plan;
    if (out.raster.early_depth != program.early_depth) return reject(DrawError::unsupported_state, "early depth differs from program");
    const auto& fog = out.raster.fog;
    if (program.fast && (fog.type | fog.orthographic << 3 | fog.range << 4) != program.fog)
        return reject(DrawError::unsupported_state, "fog differs from program");
    if (program.fast) {
        out.pixel_controls = {};
        out.alpha_write = out.raster.alpha_write;
        out.constant_alpha = {float(state.bp(0x42) & 0xff) / 255.0f, out.raster.tev_alpha ? 1.0f : 0.0f, float(out.raster.premultiply)};
    } else if (program.rgba6) {
        const auto pixel = capture_pixel(state, PixelPolicy::candidate_v1);
        if (!pixel) return reject(DrawError::raster, pixel.status.message);
        if ((pixel.snapshot->plan().operation != PixelOperation::copy) != program.needs_fetch)
            return reject(DrawError::unsupported_state, "RGBA6 operation differs from program");
        out.pixel_controls = pixel.snapshot->uniforms();
        out.alpha_write = pixel.snapshot->plan().alpha_write;
    } else {
        out.pixel_controls = {};
        out.alpha_write = false;
    }
    return {};
}

DrawStatus plan_direct_textures(const State& state, const DirectProgram& program, TextureCmprModel cmpr, DirectTextureState& out) {
    const auto coordinate_scale = [&](unsigned i) {
        RasterScale scale;
        scale.words = {{state.bp(0x30 + i * 2), state.bp(0x31 + i * 2)}};
        scale.s = (scale.words[0] & 0xffff) + 1;
        scale.t = (scale.words[1] & 0xffff) + 1;
        return scale;
    };
    for (unsigned map = 0; map < 8; ++map) if (program.maps & (1u << map)) {
        auto& d = out.textures[map];
        const auto described = describe_texture(state, static_cast<std::uint8_t>(map), cmpr, {}, d);
        if (!described) return reject(DrawError::texture, described.message);
        const auto& sampler = d.sampler;
        const auto filter = static_cast<unsigned>(sampler.min_filter);
        if (!program.fast && (sampler.linear_magnification != ((filter & 4) != 0) || sampler.bias_clamp || sampler.anisotropy != 1))
            return reject(DrawError::unsupported_state, "GLES isotropic sampler requires matching min/mag filters without bias clamp");
        out.sampler_lod[map] = {{sampler.lod_bias_thirtyseconds / 32.0f, sampler.min_lod_sixteenths / 16.0f,
                                 sampler.max_lod_sixteenths / 16.0f, sampler.edge_lod ? 1.0f : 0.0f}};
    }
    auto check_scale = [&](unsigned coordinate) -> const char* {
        const auto scale = coordinate_scale(coordinate);
        if ((scale.words[0] | scale.words[1]) & 0x20000) return "GX cylindrical coordinate wrapping is not implemented";
        return nullptr;
    };
    for (unsigned i = 0; i < program.tev.stage_count; ++i) {
        const auto& stage = program.tev.stages[i];
        if (!tev_stage_samples(program.tev, i)) continue;
        if (const auto error = check_scale(stage.texture_coord)) return reject(DrawError::unsupported_state, error);
        const auto& d = out.textures[stage.texture_map];
        const auto scale = coordinate_scale(stage.texture_coord);
        // Texture coordinates scale against the size the image register holds; a host extent
        // keeps them normalized to its whole texture.
        const auto image = d.bp_words[2];
        out.coordinate_scale[i] = {{float(scale.s) / ((image & 1023) + 1), float(scale.t) / (((image >> 10) & 1023) + 1)}};
        out.image_size[i] = {{float(d.width), float(d.height)}};
    }
    if (program.indirect.lookup_mask) {
        const auto indirect = capture_indirect(state, program.tev);
        if (!indirect) return reject(DrawError::tev, indirect.status.message);
        for (unsigned i = 0; i < 6; ++i) out.indirect_rows[i] = indirect.snapshot->matrices[i / 2].rows[i % 2];
        for (unsigned i = 0; i < 4; ++i) if (program.indirect.lookup_mask & (1u << i)) {
            const auto& lookup = program.indirect.lookups[i];
            if (const auto error = check_scale(lookup.coordinate)) return reject(DrawError::unsupported_state, error);
            const auto scale = coordinate_scale(lookup.coordinate);
            const auto& d = out.textures[lookup.map];
            out.indirect_scale[i] = {{float(scale.s) * 128, float(scale.t) * 128, 1.0f / (128 * d.width), 1.0f / (128 * d.height)}};
        }
    }
    return {};
}

DrawStatus plan_direct_state(const State& state, const DirectProgram& program, TextureCmprModel cmpr, DirectDrawState& out,
                             GuardBand guard_band, FractionalViewport fractional) {
    const auto raster = plan_direct_raster(state, program, out, guard_band, fractional);
    if (!raster) return raster;
    out.tev = capture_tev_uniforms(state);
    return plan_direct_textures(state, program, cmpr, out);
}

bool batched_zero_alpha_exact(const DirectProgram& program, const DirectRasterState& s) {
    const auto& r = s.raster;
    return program.fast && !program.constant_alpha && fast_alpha_test(program.tev) && r.blend && !r.subtract && !r.premultiply &&
           r.source_factor == 4 && (r.destination_factor == 1 || r.destination_factor == 5) && !(r.depth_test && r.depth_write) &&
           !s.alpha_write;
}

} // namespace starlet::gx
