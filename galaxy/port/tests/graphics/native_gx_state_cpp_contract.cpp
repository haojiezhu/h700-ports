#include <nw4r/ut/Color.h>
#include <revolution/gx/GXTypes.h>
#include <type_traits>
#ifdef GALAXY_NATIVE_GX
#error This consumer verifies the global native ABI without the writer target flag.
#endif
static_assert(std::is_same<GXLightObj,GXLightObjInt>::value);
static_assert(sizeof(nw4r::ut::Color)==4 && alignof(nw4r::ut::Color)==4);
extern "C" u32 native_gx_cpp_color(GXColor input) {
    nw4r::ut::Color color(input);
    return color;
}
