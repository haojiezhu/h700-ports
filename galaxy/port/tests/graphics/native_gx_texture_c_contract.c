#include <revolution/gx.h>
#include <revolution/gx/GXTypes.h>
#include <stddef.h>

#ifdef GALAXY_NATIVE_GX
#error This consumer must verify the global native ABI without the writer target flag.
#endif
_Static_assert(sizeof(GXTexObj) == 40 && _Alignof(GXTexObj) == 8, "native public texture ABI");
_Static_assert(sizeof(GXTexObjInt) == sizeof(GXTexObj), "private texture ABI");
_Static_assert(offsetof(GXTexObj, userData) == 16 && offsetof(GXTexObj, fmt) == 24, "native pointer fields");
_Static_assert(sizeof(GXTlutObj) == 12 && sizeof(GXTexRegion) == 16 && sizeof(GXTlutRegion) == 16, "region ABI");

GXTexObj native_gx_c_texture(void* image, void* user) {
    GXTexObj object;
    GXInitTexObj(&object, image, 8, 4, GX_TF_I8, GX_REPEAT, GX_MIRROR, GX_FALSE);
    GXInitTexObjUserData(&object, user);
    return object;
}
void native_gx_c_texture_copy(GXTexObj* output, const GXTexObj* input) { *output = *input; }
void* native_gx_c_texture_user(const GXTexObj* object) { return GXGetTexObjUserData(object); }
