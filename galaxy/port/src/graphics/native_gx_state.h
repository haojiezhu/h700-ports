#pragma once

#include "graphics/native_gx_writer.h"
#include <revolution/gx/GXStruct.h>
#include <math.h>
#include <string.h>

#define GALAXY_GX_STATE_DEST ((void*)0)

#ifdef __cplusplus
extern "C" {
#endif

void __GXSetDirtyState(void);
void galaxy_gx_check_cpu_pointer(const void*);
int galaxy_gx_state_check(int);
int galaxy_gx_dirty_allowed(u32);
void galaxy_gx_initialize_state(void);

static inline u32 galaxy_gx_color(GXColor color) {
    return ((u32)color.r << 24) | ((u32)color.g << 16) | ((u32)color.b << 8) | color.a;
}

static inline u32 galaxy_gx_float_bits(f32 value) {
    u32 word;
    memcpy(&word, &value, sizeof(word));
    return word;
}

static inline int galaxy_gx_finite(const f32* values, u32 count) {
    if (!values) return galaxy_gx_state_check(0);
    for (u32 i = 0; i < count; ++i) {
        if (!isfinite(values[i])) return galaxy_gx_state_check(0);
    }
    return 1;
}

#ifdef __cplusplus
}
#endif
