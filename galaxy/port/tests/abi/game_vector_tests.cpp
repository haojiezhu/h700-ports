#include "Game/Util/MathUtil.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
namespace {
void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"game vectors: %s\n",why);std::abort();}}
void near(float value,long double expected){check(std::isfinite(value)&&std::fabs(value-expected)<=1e-5L+std::fabs(expected)*1e-6L,"vector arithmetic result");}
void same(const TVec3f& a,const TVec3f& b){check(a.x==b.x&&a.y==b.y&&a.z==b.z,"vector value");}
}
int main(){
    TVec3f a(2,-4,8),b(-3,5,7),out(12345,12345,12345);
    MR::PSvecBlend(&a,&b,&out,.25f,.75f);same(out,TVec3f(-1.75f,2.75f,7.25f));
    for(float rate:{0.f,.25f,.5f,1.f}){
        out.set(12345,12345,12345);MR::vecBlend(a,b,&out,rate);
        near(out.x,(1-rate)*a.x+rate*b.x);near(out.y,(1-rate)*a.y+rate*b.y);near(out.z,(1-rate)*a.z+rate*b.z);
        auto alias_a=a,alias_b=b;MR::vecBlend(alias_a,b,&alias_a,rate);MR::vecBlend(a,alias_b,&alias_b,rate);same(alias_a,out);same(alias_b,out);
    }
    for(float scale:{-2.f,0.f,.5f,2.f}){
        auto sum=a;MR::vecScaleAdd(&sum,&b,scale);
        near(sum.x,a.x+b.x*scale);near(sum.y,a.y+b.y*scale);near(sum.z,a.z+b.z*scale);
        sum=a;MR::vecScaleAdd(&sum,&sum,scale);
        near(sum.x,a.x*(1+scale));near(sum.y,a.y*(1+scale));near(sum.z,a.z*(1+scale));
    }
    Vec source{2,-4,8},direction{0,1,0},removed{};
    const auto dot=PSVECKillElement(&source,&direction,&removed);check(dot==-4,"removed scalar projection");
    check(removed.x==2&&removed.y==0&&removed.z==8,"orthogonal component");
    auto src_alias=source,dir_alias=direction;
    check(PSVECKillElement(&src_alias,&direction,&src_alias)==dot,"source alias projection");
    check(PSVECKillElement(&source,&dir_alias,&dir_alias)==dot,"direction alias projection");
    check(src_alias.x==removed.x&&src_alias.y==removed.y&&src_alias.z==removed.z&&dir_alias.x==removed.x&&dir_alias.y==removed.y&&dir_alias.z==removed.z,"projection alias outputs");
    TVec3f zero(0,0,0);check(MR::vecKillElement(a,zero,&out)==0,"zero removal direction");same(out,a);
    unsigned random=0x1234;
    auto sample=[&]{random=random*1664525u+1013904223u;return (int(random>>16)-32768)/32768.0f;};
    for(unsigned i=0;i<200;++i){
        source={sample()*10,sample()*10,sample()*10};direction={sample(),sample(),sample()};
        const auto length=std::sqrt(direction.x*direction.x+direction.y*direction.y+direction.z*direction.z);
        direction.x/=length;direction.y/=length;direction.z/=length;
        const long double expected=static_cast<long double>(source.x)*direction.x+static_cast<long double>(source.y)*direction.y+static_cast<long double>(source.z)*direction.z;
        near(PSVECKillElement(&source,&direction,&removed),expected);
        near(removed.x,source.x-expected*direction.x);near(removed.y,source.y-expected*direction.y);near(removed.z,source.z-expected*direction.z);
        check(std::fabs(removed.x*direction.x+removed.y*direction.y+removed.z*direction.z)<4e-6f,"removed vector is perpendicular to normalized direction");
    }
    std::puts("primary game vector blend, scale-add and projection paths passed");
}
