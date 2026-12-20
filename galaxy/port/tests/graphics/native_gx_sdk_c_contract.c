#include "revolution/gx.h"
#include "revolution/gx/GXRegs.h"

void native_gx_c_draw(float x) {
    GXBegin(GX_POINTS, GX_VTXFMT0, 1);
    GXPosition3f32(x, 2.0f, 3.0f);
    GXEnd();
}

void native_gx_c_bp(u32 value) {
    GX_WRITE_U8(0x61);
    GX_WRITE_U32(value);
}

void native_gx_c_signed_writers(void) {
    GXPosition3s8(-1, 2, -3);
    GXTexCoord2s16(-1234, 2345);
    GXColor4u8(1, 2, 3, 4);
}
