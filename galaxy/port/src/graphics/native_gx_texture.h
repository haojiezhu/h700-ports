#pragma once

#include <revolution/gx/GXTypes.h>
#include <revolution/gx/GXTexture.h>

#ifdef __cplusplus
extern "C" {
#endif

// GXTexObj, GXTlutObj and region initializers only fill the caller's object, as on the
// console, so loading threads may call them while a binding exists.
int galaxy_gx_object_guard(void);
int galaxy_gx_begin_resource_callback(void);
int galaxy_gx_end_resource_callback(void);
void galaxy_gx_texture_exception(void);
void galaxy_gx_texture_unsupported(void);
u32 galaxy_gx_texture_address(const void* source, u32 bytes);
void* galaxy_gx_texture_pointer(u32 token, u32 bytes);
int galaxy_gx_texture_parameters(const GXTexObj*, u16, u16, GXTexFmt, GXTexWrapMode, GXTexWrapMode);
int galaxy_gx_texture_load(const GXTexObj*, const GXTexRegion*, GXTexMapID);
int galaxy_gx_texture_lod(const GXTexObj*, GXTexFilter, GXTexFilter, f32, f32, f32, GXAnisotropy);
int galaxy_gx_texture_check(int condition);
GXTexRegion* galaxy_gx_default_tex_region_callback(const GXTexObj*, GXTexMapID);
GXTlutRegion* galaxy_gx_default_tlut_region_callback(u32 name);
GXTexRegion* galaxy_gx_texture_region(const GXTexObj*, GXTexMapID);
GXTlutRegion* galaxy_gx_tlut_region(u32 name);
void galaxy_gx_flush_texture_state(void);
void galaxy_gx_initialize_texture_state(void);

#ifdef __cplusplus
}
#endif
