#include <revolution/os.h>
int fast_cast_c_checks(void) {
    f32 value=42.75f, back=0;
    u16 a=0;u8 b=0;s16 c=0;
    OSf32tou16(&value,&a);OSf32tou8(&value,&b);OSf32tos16(&value,&c);OSu16tof32(&a,&back);
    return a!=42 || b!=42 || c!=42 || back!=42.0f;
}
