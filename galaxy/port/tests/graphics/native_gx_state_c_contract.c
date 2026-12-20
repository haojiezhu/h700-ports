#include <revolution/gx.h>
#include <revolution/mtx.h>
#include <revolution/gx/GXTypes.h>
#include <stddef.h>
#ifdef GALAXY_NATIVE_GX
#error This consumer verifies the global native ABI without the writer target flag.
#endif
_Static_assert(sizeof(GXLightObj) == 64 && _Alignof(GXLightObj) == 4, "global native light ABI");
_Static_assert(offsetof(GXLightObj, Color) == 12 && offsetof(GXLightObj, ldir) == 52, "light fields");
GXLightObj native_gx_c_light(GXLightObj input) {
    GXInitLightColor(&input, (GXColor){0x12,0x34,0x56,0x78});
    GXInitLightAttn(&input, 1,2,3,4,5,6);
    GXInitLightPos(&input, 7,8,9);
    GXInitLightDir(&input, 10,11,12);
    return input;
}
void native_gx_c_matrix(const Mtx matrix) { GXLoadPosMtxImm(matrix, GX_PNMTX1); }
