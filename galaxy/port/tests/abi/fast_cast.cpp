#include <revolution/os.h>
#include <nw4r/math/arithmetic.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

extern "C" int fast_cast_c_checks(void);
static int failures=0;
static void check(bool pass) { if(!pass) ++failures; }
int main() {
    OSInitFastCast();
    for(unsigned i=0;i<=65535;++i) {
        u16 integer=static_cast<u16>(i), back=0;
        f32 value=0; OSu16tof32(&integer,&value); OSf32tou16(&value,&back);
        check(value==static_cast<float>(i) && back==i);
        value+=.75f; OSf32tou16(&value,&back); check(back==i);
        const int signed_value=static_cast<int>(i)-32768;
        f32 s=static_cast<float>(signed_value), fraction=s+(s<0?-.75f:.75f);
        s16 converted=0; OSf32tos16(&fraction,&converted); check(converted==signed_value);
    }
    const float inf=std::numeric_limits<float>::infinity(), nan=std::numeric_limits<float>::quiet_NaN();
    struct Case { float input; u16 u16value; u8 u8value; s16 s16value; };
    const Case cases[]={{-inf,0,0,-32768},{-1e30f,0,0,-32768},{-32768.5f,0,0,-32768},
        {-1.75f,0,0,-1},{-0.0f,0,0,0},{0.0f,0,0,0},{.999f,0,0,0},{1.999f,1,1,1},
        {254.999f,254,254,254},{255.75f,255,255,255},{32767.75f,32767,255,32767},
        {65535.75f,65535,255,32767},{1e30f,65535,255,32767},{inf,65535,255,32767},
        {nan,65535,255,32767},{-nan,65535,255,32767}};
    for(auto c:cases) {
        u16 a=0;u8 b=0;s16 d=0;OSf32tou16(&c.input,&a);OSf32tou8(&c.input,&b);OSf32tos16(&c.input,&d);
        check(a==c.u16value && b==c.u8value && d==c.s16value);
        check(nw4r::math::F32ToU16(c.input)==c.u16value);
    }
    const float selectors[]={-inf,-1.0f,-0.0f,0.0f,1.0f,inf,nan,-nan};
    const float expected[]={7,7,3,3,3,3,7,7};
    for(unsigned i=0;i<8;++i) check(nw4r::math::FSelect(selectors[i],3,7)==expected[i]);
    const std::uint32_t bits[]={0,0x80000000,1,0x80000001,0x3f800000,0xbf800000,0x7f800000,0xff800000,0x7fc12345,0xffc12345,0x7f812345,0xff812345};
    for(auto bits_in:bits) {
        float value;std::memcpy(&value,&bits_in,4);value=nw4r::math::FAbs(value);
        std::uint32_t bits_out;std::memcpy(&bits_out,&value,4);check(bits_out==(bits_in&0x7fffffff));
    }
    check(fast_cast_c_checks()==0);
    if(failures) std::fprintf(stderr,"fast cast failures: %d\n",failures);
    return failures?1:0;
}
