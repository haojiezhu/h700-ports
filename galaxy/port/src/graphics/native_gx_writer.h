#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int galaxy_gx_sdk_guard(void);
void galaxy_gx_request_abort(void);
// Runs the draw-sync callbacks the native GX still defers; owner thread only.
void galaxy_gx_complete_draw_syncs(void);
// For one effect alternating its result buffers. The callback still receives the actual token.
void galaxy_gx_set_effect_draw_sync(uint16_t token, const void* effect);
void galaxy_gx_register_framebuffer(void* data, size_t capacity);
void galaxy_gx_clear_efb(int x, int y, int width, int height, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void galaxy_gx_write_u8(uint8_t value);
void galaxy_gx_write_u16(uint16_t value);
void galaxy_gx_write_u32(uint32_t value);
void galaxy_gx_write_f32(float value);
void galaxy_gx_write_bytes(const void* data, size_t size);
void galaxy_gx_write_bp(uint32_t reg);
void galaxy_gx_write_cp(uint8_t reg, uint32_t value);
void galaxy_gx_write_xf(uint32_t hdr, uint32_t value);
void galaxy_gx_write_indx(uint8_t cmd, uint16_t indx, uint16_t addr);
void galaxy_gx_write_2f32(float x, float y);
void galaxy_gx_write_3f32(float x, float y, float z);
void galaxy_gx_write_xf_f32s(uint16_t addr, const float* values, uint32_t count);
void galaxy_gx_write_xf_nrm3x4(uint16_t addr, const float (*mtx)[4]);
void galaxy_gx_draw_jpa_quad(int is_cross);
void galaxy_gx_draw_jpa_quad_mtx0(const float (*mtx)[4], int is_cross);
void galaxy_gx_draw_jpa_quad_batch(const float (*mtxs)[3][4], const uint8_t (*colors)[4],
                                   uint32_t count, int is_cross, int use_clr0);
void galaxy_gx_write_instanced_mtxs(const float* const* pos_mtxs, const float* const* nrm_mtxs,
                                    uint32_t count);
void galaxy_gx_flush_dirty_state(void);
uint32_t galaxy_gx_array_address(unsigned attribute, const void* source);

static inline void galaxy_gx_write_s8(int8_t value) { galaxy_gx_write_u8((uint8_t)value); }
static inline void galaxy_gx_write_s16(int16_t value) { galaxy_gx_write_u16((uint16_t)value); }

#ifdef __cplusplus
}
#endif
