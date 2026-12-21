#include "graphics/native_gx_texture.h"
#include "graphics/native_gx_writer.h"
#undef gx

#include <cmath>
#include <cstddef>
#include <type_traits>

static_assert(sizeof(GXTexObj) == 40 && alignof(GXTexObj) == 8);
static_assert(offsetof(GXTexObj, userData) == 16 && offsetof(GXTexObj, fmt) == 24);
static_assert(std::is_same<GXTexObj, GXTexObjInt>::value && std::is_trivially_copyable<GXTexObj>::value);
static_assert(std::is_same<GXTlutObj, GXTlutObjInt>::value && sizeof(GXTlutObj) == 12);
static_assert(std::is_same<GXTexRegion, GXTexRegionInt>::value && sizeof(GXTexRegion) == 16);
static_assert(std::is_same<GXTlutRegion, GXTlutRegionInt>::value && sizeof(GXTlutRegion) == 16);

namespace {
bool known_format(GXTexFmt format) {
    switch (static_cast<unsigned>(format)) {
    case GX_TF_I4: case GX_TF_I8: case GX_TF_IA4: case GX_TF_IA8:
    case GX_TF_RGB565: case GX_TF_RGB5A3: case GX_TF_RGBA8: case GX_TF_CMPR:
    case GX_TF_C4: case GX_TF_C8: case GX_TF_C14X2:
    case GX_TF_Z8: case GX_TF_Z16: case GX_TF_Z24X8:
    case GX_CTF_R4: case GX_CTF_RA4: case GX_CTF_RA8: case GX_CTF_A8:
    case GX_CTF_R8: case GX_CTF_G8: case GX_CTF_B8: case GX_CTF_RG8: case GX_CTF_GB8:
    case GX_CTF_Z4: case GX_CTF_Z8M: case GX_CTF_Z8L: case GX_CTF_Z16L: return true;
    default: return false;
    }
}
}

extern "C" {
GXTexRegion* galaxy_gx_default_tex_region_callback(const GXTexObj* object, GXTexMapID id) {
    if (!object || static_cast<unsigned>(id) >= 8) return nullptr;
    const auto format = static_cast<unsigned>(object->fmt);
    const bool mipmap = (object->flags & 1) != 0;
    if (format == GX_TF_RGBA8)
        return mipmap ? &__GXData->TexRegions2[id] : &__GXData->TexRegions1[id];
    if (format == GX_TF_C4 || format == GX_TF_C8 || format == GX_TF_C14X2)
        return &__GXData->TexRegions0[id];
    return mipmap ? &__GXData->TexRegions1[id] : &__GXData->TexRegions0[id];
}
GXTlutRegion* galaxy_gx_default_tlut_region_callback(u32 name) { return name < 20 ? &__GXData->TlutRegions[name] : nullptr; }
int galaxy_gx_texture_parameters(const GXTexObj* object, u16 width, u16 height, GXTexFmt format,
                                 GXTexWrapMode wrap_s, GXTexWrapMode wrap_t) {
    return galaxy_gx_texture_check(object && width && height && width <= 1024 && height <= 1024 &&
        known_format(format) && static_cast<unsigned>(wrap_s) <= GX_MIRROR && static_cast<unsigned>(wrap_t) <= GX_MIRROR);
}
int galaxy_gx_texture_lod(const GXTexObj* object, GXTexFilter min_filter, GXTexFilter mag_filter,
                         f32 min_lod, f32 max_lod, f32 bias, GXAnisotropy anisotropy) {
    return galaxy_gx_texture_check(object && static_cast<unsigned>(min_filter) <= GX_LIN_MIP_LIN &&
        static_cast<unsigned>(mag_filter) <= GX_LINEAR && static_cast<unsigned>(anisotropy) <= GX_ANISO_4 &&
        std::isfinite(min_lod) && std::isfinite(max_lod) && std::isfinite(bias));
}
int galaxy_gx_texture_load(const GXTexObj* object, const GXTexRegion* region, GXTexMapID id) {
    if (!galaxy_gx_texture_check(object && region && static_cast<unsigned>(id) < 8)) return 0;
    if (!region->isCached || (region->image1 & (1u << 21))) { galaxy_gx_texture_unsupported(); return 0; }
    const auto width = static_cast<u16>((object->image0 & 1023) + 1);
    const auto height = static_cast<u16>(((object->image0 >> 10) & 1023) + 1);
    const auto filter = (object->mode0 >> 5) & 7;
    if (!galaxy_gx_texture_check(known_format(object->fmt) && filter != 3 && filter != 7)) return 0;
    const bool mipmaps = filter != 0 && filter != 4;
    const auto levels = static_cast<u8>((((object->mode1 >> 8) & 255) + 15) / 16 + 1);
    const auto bytes = GXGetTexBufferSize(width, height, object->fmt, mipmaps, levels);
    return galaxy_gx_texture_pointer((object->image3 & 0xffffff) << 5, bytes) != nullptr;
}
GXTexRegion* galaxy_gx_texture_region(const GXTexObj* object, GXTexMapID id) {
    const auto callback = __GXData->texRegionCallback;
    if (callback == galaxy_gx_default_tex_region_callback) {
        if (!galaxy_gx_sdk_guard()) return nullptr;
        GXTexRegion* result = galaxy_gx_default_tex_region_callback(object, id);
        return galaxy_gx_texture_check(result != nullptr) ? result : nullptr;
    }
    if (!galaxy_gx_texture_check(callback != nullptr) || !galaxy_gx_begin_resource_callback()) return nullptr;
    GXTexRegion* result = nullptr;
    try { result = callback(object, id); }
    catch (...) { galaxy_gx_texture_exception(); }
    if (!galaxy_gx_end_resource_callback()) return nullptr;
    return galaxy_gx_texture_check(result != nullptr) ? result : nullptr;
}
GXTlutRegion* galaxy_gx_tlut_region(u32 name) {
    const auto callback = __GXData->tlutRegionCallback;
    if (callback == galaxy_gx_default_tlut_region_callback) {
        if (!galaxy_gx_sdk_guard()) return nullptr;
        GXTlutRegion* result = galaxy_gx_default_tlut_region_callback(name);
        return galaxy_gx_texture_check(result != nullptr) ? result : nullptr;
    }
    if (!galaxy_gx_texture_check(callback != nullptr) || !galaxy_gx_begin_resource_callback()) return nullptr;
    GXTlutRegion* result = nullptr;
    try { result = callback(name); }
    catch (...) { galaxy_gx_texture_exception(); }
    if (!galaxy_gx_end_resource_callback()) return nullptr;
    return galaxy_gx_texture_check(result != nullptr) ? result : nullptr;
}
void galaxy_gx_flush_texture_state(void) {
    if (!galaxy_gx_sdk_guard()) return;
    galaxy_gx_write_bp(__GXData->bpMask);
    __GXData->bpSentNot = 0;
}
void galaxy_gx_initialize_texture_state(void) {
    if (!galaxy_gx_sdk_guard()) return;
    __GXData->bpMask = 0x0f0000ff;
    __GXData->iref = 0x27000000;
    for (unsigned i = 0; i < 16; ++i) __GXData->texmapId[i] = GX_TEXMAP_NULL;
    for (unsigned i = 0; i < 8; ++i) {
        __GXData->suTs0[i] = (0x30u + 2 * i) << 24;
        __GXData->suTs1[i] = (0x31u + 2 * i) << 24;
    }
    static const u32 addresses[48] = {
        0x00000,0x10000,0x20000,0x30000,0x40000,0x50000,0x60000,0x70000,
        0x08000,0x18000,0x28000,0x38000,0x48000,0x58000,0x68000,0x78000,
        0x00000,0x90000,0x20000,0xb0000,0x40000,0x98000,0x60000,0xb8000,
        0x80000,0x10000,0xa0000,0x30000,0x88000,0x50000,0xa8000,0x70000,
        0x00000,0x90000,0x20000,0xb0000,0x40000,0x90000,0x60000,0xb0000,
        0x80000,0x10000,0xa0000,0x30000,0x80000,0x50000,0xa0000,0x70000
    };
    for (unsigned i = 0; i < 8; ++i) {
        GXInitTexCacheRegion(&__GXData->TexRegions0[i], 0, addresses[i], GX_TEXCACHE_32K, addresses[i+8], GX_TEXCACHE_32K);
        GXInitTexCacheRegion(&__GXData->TexRegions1[i], 0, addresses[i+16], GX_TEXCACHE_32K, addresses[i+24], GX_TEXCACHE_32K);
        GXInitTexCacheRegion(&__GXData->TexRegions2[i], 1, addresses[i+32], GX_TEXCACHE_32K, addresses[i+40], GX_TEXCACHE_32K);
    }
    for (unsigned i = 0; i < 16; ++i) GXInitTlutRegion(&__GXData->TlutRegions[i], 0xc0000+0x2000*i, GX_TLUT_256);
    for (unsigned i = 0; i < 4; ++i) GXInitTlutRegion(&__GXData->TlutRegions[i+16], 0xe0000+0x8000*i, GX_TLUT_1K);
    GXSetTexRegionCallback(galaxy_gx_default_tex_region_callback);
    GXSetTlutRegionCallback(galaxy_gx_default_tlut_region_callback);
}
}
