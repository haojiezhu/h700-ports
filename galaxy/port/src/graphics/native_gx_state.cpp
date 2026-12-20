#include "graphics/native_gx_state.h"
#include <revolution/gx/GXTypes.h>

#include <cstddef>
#include <type_traits>

static_assert(std::is_same<GXLightObj, GXLightObjInt>::value);
static_assert(sizeof(GXLightObj) == 64 && alignof(GXLightObj) == 4);
static_assert(offsetof(GXLightObj, Color) == 12 && offsetof(GXLightObj, a) == 16);

extern "C" void galaxy_gx_initialize_state(void) {
    if (!galaxy_gx_sdk_guard()) return;
    gx->genMode = 0;
    gx->lpSize = 0x22000000;
    gx->suScis0 = 0x20000000;
    gx->suScis1 = 0x21000000;
    gx->cmode0 = 0x41000000;
    gx->cmode1 = 0x42000000;
    gx->zmode = 0x40000000;
    gx->peCtrl = 0x43000000;
    gx->zScale = 16777216.0f;
    gx->zOffset = 0;
    for (unsigned i = 0; i < 16; ++i) {
        gx->tevc[i] = (0xc0u + 2 * i) << 24;
        gx->teva[i] = (0xc1u + 2 * i) << 24;
    }
    for (unsigned i = 0; i < 8; ++i) {
        gx->tref[i] = (0x28u + i) << 24;
        gx->tevKsel[i] = (0xf6u + i) << 24;
    }
}
