#include <revolution/mtx.h>
#include <Game/Util/MathUtil.hpp>
#include <array>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
int __abs(int);void* __memcpy(void*,const void*,int);
namespace{void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"runtime math: %s\n",why);std::abort();}}bool near(float a,float b){return std::fabs(a-b)<.00001f;}}
int main(){
    const auto h=std::sqrt(.5f);Quaternion x{h,0,0,h},y{0,h,0,h},z{0,0,h,h},identity{0,0,0,1},result;
    PSQUATMultiply(&x,&y,&result);require(near(result.x,.5)&&near(result.y,.5)&&near(result.z,.5)&&near(result.w,.5),"quaternion composition order");
    PSQUATMultiply(&z,&z,&z);require(near(z.z,1)&&near(z.w,0),"in-place quaternion multiplication");require(near(PSQUATDotProduct(&x,&x),1),"four-component dot");
    Quaternion quarter{0,0,h,h};C_QUATSlerp(&identity,&quarter,&result,.5f);require(near(result.z,std::sin(float(M_PI)/8))&&near(result.w,std::cos(float(M_PI)/8)),"actual SDK spherical interpolation");
    Mtx matrix{{0,-1,0,0},{1,0,0,0},{0,0,1,0}};C_QUATMtx(&result,matrix);require(near(result.z,h)&&near(result.w,h),"actual SDK matrix conversion");
    Mtx halfturn{{1,0,0,0},{0,-1,0,0},{0,0,-1,0}};C_QUATMtx(&result,halfturn);require(near(std::fabs(result.x),1)&&near(result.w,0),"negative trace branch");
    Vec value{3,4,0};require(C_VECMag(&value)==5&&MR::fastSqrtf(9)==3&&MR::fastSqrtf(-4)==-4,"vector norm and primary nonpositive sqrt behavior");
    require(__abs(-7)==7&&__abs(INT_MIN)==INT_MIN,"MSL abs boundary");std::array<unsigned char,8> input{1,2,3},output{};require(__memcpy(output.data(),input.data(),8)==output.data()&&output==input,"MSL native pointer copy");
    bool rejected=false;try{__memcpy(output.data(),input.data(),-1);}catch(const std::invalid_argument&){rejected=true;}require(rejected,"negative copy rejects");std::puts("native runtime quaternion, vector, sqrt and MSL bindings passed");
}
