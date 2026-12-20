#include <revolution/mtx.h>
#include <climits>
#include <cmath>
#include <cstring>
#include <stdexcept>

extern "C" {
void PSQUATMultiply(const Quaternion* a,const Quaternion* b,Quaternion* output){
    const Quaternion result{a->w*b->x+a->x*b->w+a->y*b->z-a->z*b->y,
        a->w*b->y-a->x*b->z+a->y*b->w+a->z*b->x,
        a->w*b->z+a->x*b->y-a->y*b->x+a->z*b->w,
        a->w*b->w-a->x*b->x-a->y*b->y-a->z*b->z};
    *output=result;
}
f32 PSQUATDotProduct(const Quaternion* a,const Quaternion* b){return a->x*b->x+a->y*b->y+a->z*b->z+a->w*b->w;}
f32 C_VECMag(const Vec* value){return std::sqrt(value->x*value->x+value->y*value->y+value->z*value->z);}
}
namespace MR {f32 fastSqrtf(f32 value){return value>0?std::sqrt(value):value;}}
int __abs(int value){return value==INT_MIN?value:(value<0?-value:value);}
void* __memcpy(void* output,const void* input,int bytes){
    if(bytes<0)throw std::invalid_argument("negative MSL memcpy size");
    if(!bytes)return output;
    if(!output||!input)throw std::invalid_argument("null MSL memcpy span");
    return std::memcpy(output,input,static_cast<std::size_t>(bytes));
}
