#include <revolution/types.h>

_Static_assert((char)-1 < 0, "Petari requires signed plain char");
_Static_assert(sizeof(s8) == 1 && sizeof(u8) == 1, "8-bit types");
_Static_assert(sizeof(s16) == 2 && sizeof(u16) == 2, "16-bit types");
_Static_assert(sizeof(s32) == 4 && sizeof(u32) == 4, "32-bit types");
_Static_assert(sizeof(s64) == 8 && sizeof(u64) == 8, "64-bit types");

int check_c_types(void) {
    return (s32)-1 < 0 && (u32)-1 == UINT32_MAX ? 0 : 1;
}
