#include "graphics/native_gx_sdk.hpp"
#include <revolution/gx.h>
#include <revolution/mtx.h>
#include <revolution/gx/GXRegs.h>
#include <nw4r/ut/Color.h>
#undef gx
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>
#include <thread>
using namespace galaxy::gx;
using namespace starlet::gx;
extern "C" void GXSetViewportJitter(f32,f32,f32,f32,f32,f32,u32);
extern "C" u32 native_gx_cpp_color(GXColor);
extern "C" GXLightObj native_gx_c_light(GXLightObj);
extern "C" void native_gx_c_matrix(const Mtx);
namespace {
void require(bool value,const char* text){if(!value)throw std::runtime_error(text);}
u32 bits(float f){u32 v;std::memcpy(&v,&f,4);return v;}
struct Sink : CommandSink {
    std::vector<u32> events;
    std::function<void()> on_bp;
    bool draw(const State&,const Draw&,MemoryReader&) override{return true;}
    bool bp_write(const State&,u8 address,u32 value) override{events.push_back(u32(address)<<24|value);if(on_bp)on_bp();return true;}
    bool invalidate_vertices() override{return true;}
};
const Mtx matrix={{1.25f,-2.5f,3.75f,4},{5,6,7,8},{9,10,11,12}};
void cpu_light_objects(){
 auto initialize=[](GXLightObj& light){
  GXInitLightSpot(&light,45.0f,GX_SP_COS);
  GXInitLightDistAttn(&light,4.0f,0.5f,GX_DA_MEDIUM);
  GXInitSpecularDir(&light,0,0,1);
  GXInitSpecularDirHA(&light,0,0,1,0,0,1);
  light=native_gx_c_light(light);
 };
 GXLightObj standalone{};initialize(standalone);
 require(standalone.Color==0x12345678,"CPU light initialization without a GX binding");
 Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
 GXLightObj worker_light{};
 std::thread worker([&]{initialize(worker_light);});worker.join();
 require(!std::memcmp(&standalone,&worker_light,sizeof(standalone)),"loading worker preserves exact CPU light bytes");
 require(context.error()==NativeError::none&&sink.events.empty(),"CPU initializers never mutate the bound render context");
 GXLoadLightObjImm(&worker_light,GX_LIGHT0);
 require(context.finish()&&context.state().xf(0x603)==0x12345678,"owner can upload worker-prepared light");
 bool rejected=false;try{GXInitLightPos(nullptr,0,0,0);}catch(const std::invalid_argument&){rejected=true;}
 require(rejected&&context.error()==NativeError::none,"null CPU light rejects before touching renderer state");
}
void matrices_and_light(){
 Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
 native_gx_c_matrix(matrix);
 for(unsigned r=0;r<3;++r)for(unsigned c=0;c<4;++c)require(context.state().xf(12+r*4+c)==bits(matrix[r][c]),"C matrix float bytes/order");
 GXLoadPosMtxImm(matrix,61);GXLoadNrmMtxImm(matrix,29);
 for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c)require(context.state().xf(0x400+87+r*3+c)==bits(matrix[r][c]),"normal matrix row stride");
 GXLoadTexMtxImm(matrix,62,GX_MTX2x4);
 for(unsigned i=0;i<8;++i)require(context.state().xf(248+i)==bits(matrix[i/4][i%4]),"two-row texture matrix");
 GXLoadTexMtxImm(matrix,125,GX_MTX3x4);
 for(unsigned i=0;i<12;++i)require(context.state().xf(0x5f4+i)==bits(matrix[i/4][i%4]),"post matrix bank");
 Mtx degenerate;std::memcpy(degenerate,matrix,sizeof degenerate);degenerate[0][3]=std::numeric_limits<float>::quiet_NaN();degenerate[1][1]=std::numeric_limits<float>::infinity();
 GXLoadPosMtxImm(degenerate,3);GXLoadNrmMtxImm(degenerate,4);GXLoadTexMtxImm(degenerate,30,GX_MTX3x4);
 require(context.finish()&&context.error()==NativeError::none&&context.state().xf(15)==bits(degenerate[0][3])&&context.state().xf(17)==bits(degenerate[1][1])&&
         context.state().xf(0x400+12+4)==bits(degenerate[1][1])&&context.state().xf(123)==bits(degenerate[0][3]),"non-finite matrices load their bits as XF memory does");
 std::array<float,24> indexed{};for(unsigned i=0;i<24;++i)indexed[i]=i+.25f;
 auto source=context.register_source(indexed.data(),sizeof(indexed),SourceEncoding::native_f32);
 GXSetArray(GX_TEX_MTX_ARRAY,indexed.data(),48);GXLoadTexMtxIndx(1,64,GX_MTX3x4);
 for(unsigned i=0;i<12;++i)require(context.state().xf(0x500+i)==bits(indexed[12+i]),"indexed native matrix source");
 GXLightObj light=native_gx_c_light({});GXLoadLightObjImm(&light,GX_LIGHT7);
 require(context.state().xf(0x670)==0 && context.state().xf(0x671)==0 && context.state().xf(0x672)==0 && context.state().xf(0x673)==0x12345678,"light reserved/color words");
 for(unsigned i=0;i<12;++i)require(context.state().xf(0x674+i)==bits(i<9?float(i+1):-float(i+1)),"light float sequence");
 require(light.Color==0x12345678 && context.finish(),"C/C++ light value-copy ABI");
}
void projection_and_dirty(){
 Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
 require(__GXData->tevc[15]==0xde000000 && __GXData->teva[15]==0xdf000000 && __GXData->tevKsel[7]==0xfd000000 &&
         __GXData->cmode0==0x41000000 && __GXData->zmode==0x40000000,"SDK cached register IDs");
 const Mtx44 proj={{2,0,3,4},{0,5,6,7},{0,0,8,9},{0,0,-1,0}};
 GXSetProjection(proj,GX_PERSPECTIVE);GXSetViewportJitter(10,20,640,456,.25f,.75f,0);GXSetZScaleOffset(.5f,.125f);
 GXSetCurrentMtx(6);GXSetNumChans(2);GXSetChanAmbColor(GX_COLOR0A0,{1,2,3,4});GXSetChanMatColor(GX_COLOR1A1,{5,6,7,8});
 GXSetChanCtrl(GX_COLOR1A1,GX_TRUE,GX_SRC_VTX,GX_SRC_REG,GX_LIGHT0|GX_LIGHT5,GX_DF_CLAMP,GX_AF_SPOT);
 GXSetNumTexGens(2);GXSetTexCoordGen2(GX_TEXCOORD1,GX_TG_MTX3x4,GX_TG_TEX1,GX_TEXMTX2,GX_TRUE,GX_PTTEXMTX2);
 GXSetNumTevStages(2);GXSetNumIndStages(0);GXFlush();
 require(context.finish() && !__GXData->dirtyState,"actual complete dirty dispatch");
 const std::array<float,6> expected{2,3,5,6,8,9};for(unsigned i=0;i<6;++i)require(context.state().xf(0x1020+i)==bits(expected[i]),"projection selected terms");
 require(context.state().xf(0x1026)==GX_PERSPECTIVE && context.state().xf(0x101a)==bits(320) && context.state().xf(0x101b)==bits(-228) &&
         context.state().xf(0x101d)==bits(672) && context.state().xf(0x101e)==bits(589.5f),"viewport jitter and bias");
 require(context.state().xf(0x101c)==bits(.5f*__GXData->zScale) && context.state().xf(0x101f)==bits(.75f*__GXData->zScale+__GXData->zOffset),"viewport z scale");
 require(context.state().xf(0x100a)==0x01020304 && context.state().xf(0x100d)==0x05060708 && context.state().xf(0x1009)==2 && context.state().xf(0x103f)==2,"dirty channel/texgen counts");
 require(context.state().xf(0x100f)==__GXData->chanCtrl[1] && context.state().xf(0x1011)==__GXData->chanCtrl[3] &&
         context.state().xf(0x1041)==__GXData->texGenCtrl[1] && context.state().xf(0x1051)==__GXData->dualTexGenCtrl[1] &&
         context.state().matrix_index(0)==6 && context.state().matrix_index(2)==GX_TEXMTX2,"dirty transform fields");
 float out[7]{};GXGetProjectionv(out);require(out[0]==0 && out[2]==3,"projection getter");GXSetProjection(proj,GX_ORTHOGRAPHIC);GXFlush();
 require(context.state().xf(0x1021)==bits(4) && context.state().xf(0x1023)==bits(7) && context.state().xf(0x1026)==1,"orthographic terms");
 GXGetViewportv(out);require(out[1]==19.5f && out[3]==456,"viewport getter");
 const auto revision=context.state().revision();__GXData->dirtyState=2;GXFlush();require(context.state().revision()==revision,"original BPMask no-op emitted state");
}
void color_and_tev(){
 Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
 nw4r::ut::Color color(0x12345678);require(color.r==0x12 && color.g==0x34 && color.b==0x56 && color.a==0x78 && u32(color)==0x12345678,"NW4R color integer ABI");
 require(native_gx_cpp_color({0x12,0x34,0x56,0x78})==0x12345678,"global native C++ color ABI");
 color=GXColor{0x9a,0xbc,0xde,0xf0};require(u32(color)==0x9abcdef0,"NW4R GXColor copy");
 GXSetChanAmbColor(GX_COLOR0A0,{1,2,3,4});GXSetChanAmbColor(GX_COLOR0,{5,6,7,8});GXSetChanAmbColor(GX_ALPHA0,{9,10,11,12});
 GXSetChanMatColor(GX_COLOR1A1,{13,14,15,16});GXSetChanMatColor(GX_ALPHA1,{0,0,0,17});GXSetChanMatColor(GX_COLOR1,{18,19,20,21});GXFlush();
 require(context.state().xf(0x100a)==0x0506070c && context.state().xf(0x100d)==0x12131411,"separate channel RGB/alpha updates");
 GXSetTevColor(GX_TEVREG1,{0x12,0x34,0x56,0x78});GXSetTevKColor(GX_KCOLOR2,{0xab,0xcd,0xef,0x90});GXSetTevColorS10(GX_TEVREG2,{-1024,1023,-7,511});
 require(context.state().tev_register(false,4)==(0x12u|0x78u<<12) && context.state().tev_register(false,5)==(0x56u|0x34u<<12),"TEV color byte order");
 require((context.state().tev_register(true,4)&0x7fffff)==(0xabu|0x90u<<12) && (context.state().tev_register(true,5)&0x7fffff)==(0xefu|0xcdu<<12),"TEV konst byte order");
 require(context.state().tev_register(false,6)==(1024u|511u<<12) && context.state().tev_register(false,7)==(2041u|1023u<<12),"S10 signed component packing");
 for(unsigned stage:{0u,3u})for(unsigned mode=0;mode<5;++mode){
   const unsigned raster=stage?GX_CC_CPREV:GX_CC_RASC,alpha=stage?GX_CA_APREV:GX_CA_RASA;
   const unsigned colors[5][4]={{GX_CC_ZERO,GX_CC_TEXC,raster,GX_CC_ZERO},{raster,GX_CC_TEXC,GX_CC_TEXA,GX_CC_ZERO},
       {raster,GX_CC_ONE,GX_CC_TEXC,GX_CC_ZERO},{GX_CC_ZERO,GX_CC_ZERO,GX_CC_ZERO,GX_CC_TEXC},{GX_CC_ZERO,GX_CC_ZERO,GX_CC_ZERO,raster}};
   const unsigned alphas[5][4]={{GX_CA_ZERO,GX_CA_TEXA,alpha,GX_CA_ZERO},{GX_CA_ZERO,GX_CA_ZERO,GX_CA_ZERO,alpha},
       {GX_CA_ZERO,GX_CA_TEXA,alpha,GX_CA_ZERO},{GX_CA_ZERO,GX_CA_ZERO,GX_CA_ZERO,GX_CA_TEXA},{GX_CA_ZERO,GX_CA_ZERO,GX_CA_ZERO,alpha}};
   GXSetTevSwapMode(GXTevStageID(stage),GX_TEV_SWAP2,GX_TEV_SWAP3);GXSetTevOp(GXTevStageID(stage),GXTevMode(mode));
   const auto* c=colors[mode];const auto* a=alphas[mode];
   require(context.state().bp(0xc0+stage*2)==(0x80000u|c[0]<<12|c[1]<<8|c[2]<<4|c[3]),"TEV color preset semantics");
   require(context.state().bp(0xc1+stage*2)==(0x80000u|a[0]<<13|a[1]<<10|a[2]<<7|a[3]<<4|14u),"TEV alpha preset semantics/swap preservation");
 }
 require(context.finish(),"TEV state emission failed");
}
void pixel_and_indirect(){
 Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
 GXSetBlendMode(GX_BM_BLEND,GX_BL_SRCALPHA,GX_BL_INVSRCALPHA,GX_LO_COPY);GXSetColorUpdate(GX_TRUE);GXSetAlphaUpdate(GX_TRUE);GXSetDither(GX_TRUE);
 GXSetZMode(GX_TRUE,GX_LEQUAL,GX_FALSE);GXSetZCompLoc(GX_TRUE);GXSetPixelFmt(GX_PF_RGB565_Z16,GX_ZC_FAR);GXSetDstAlpha(GX_TRUE,73);
 GXSetScissor(7,11,640,456);GXSetScissorBoxOffset(-6,8);GXSetLineWidth(19,GX_TO_ONE);GXSetPointSize(23,GX_TO_HALF);
 GXEnableTexOffsets(GX_TEXCOORD3,GX_TRUE,GX_TRUE);GXSetFieldMask(GX_TRUE,GX_FALSE);GXSetFieldMode(GX_FALSE,GX_FALSE);
 GXFogAdjTable table{};for(unsigned i=0;i<10;++i)table.r[i]=100+i;GXSetFogRangeAdj(GX_TRUE,320,&table);
 GXSetFog(GX_FOG_PERSP_LIN,2,100,1,200,{0x12,0x34,0x56,0x78});
 GXSetAlphaCompare(GX_GEQUAL,42,GX_AOP_OR,GX_LESS,211);GXSetZTexture(GX_ZT_ADD,GX_TF_Z16,0x123456);
 GXSetIndTexOrder(GX_INDTEXSTAGE3,GX_TEXCOORD7,GX_TEXMAP6);GXSetIndTexCoordScale(GX_INDTEXSTAGE3,GX_ITS_16,GX_ITS_32);GXSetNumIndStages(4);
 const f32 m[2][3]={{.5f,-.25f,0},{.125f,-.5f,.75f}};GXSetIndTexMtx(GX_ITM_2,m,-17);
 GXSetTevIndWarp(GX_TEVSTAGE15,GX_INDTEXSTAGE3,GX_TRUE,GX_TRUE,GX_ITM_T2);GXFlush();
 require(context.finish(),"actual pixel/indirect emitters failed");
 require(context.state().bp(0x41)==(__GXData->cmode0&0xffffff) && context.state().bp(0x40)==7 &&
         context.state().bp(0x42)==(0x100|73) && context.state().bp(0xf2)==0x123456,"pixel cache addresses or fog color");
 u32 left,top,width,height;GXGetScissor(&left,&top,&width,&height);require(left==7 && top==11 && width==640 && height==456,"scissor getter");
 require(context.state().bp(0xe9)==(100u|101u<<12) && context.state().bp(0xed)==(108u|109u<<12) && context.state().bp(0x44)==2,"fog range/field mask");
 require((context.state().bp(0x27)>>18)==62 && (context.state().bp(0x26)&0xff00)==0x5400 &&
         ((context.state().bp(0)>>16)&7)==4 && context.state().bp(0x1f)!=0,"indirect routing/dirty count");
 require(context.state().bp(0xc)==(512u|128u<<11),"indirect matrix quantization");
}
void lists_and_errors(){
 {Sink sink;NativeGx context(sink);NativeGxBinding binding(context);const float before[7]={1,2,3,4,5,6,7},after[7]={0,8,9,10,11,12,13};
  GXSetProjectionv(before);GXSetChanAmbColor(GX_COLOR0A0,{1,2,3,4});GXFlush();const auto revision=context.state().revision();
  std::array<u8,512> bytes{};GXBeginDisplayList(bytes.data(),bytes.size());GXSetProjectionv(after);GXSetChanAmbColor(GX_COLOR0A0,{5,6,7,8});GXLoadPosMtxImm(matrix,0);
  const auto count=GXEndDisplayList();float restored[7];GXGetProjectionv(restored);
  require(count && restored[1]==2 && __GXData->ambColor[0]==0x01020304 && context.state().revision()==revision,"recording cache isolation");
  GXCallDisplayList(bytes.data(),count);require(context.finish() && context.state().xf(0x1020)==bits(8) && context.state().xf(0x100a)==0x05060708 &&
    context.state().xf(0)==bits(1.25f),"recorded final dirty transform not replayed");}
 const std::vector<std::function<void()>> invalid={[]{GXLoadPosMtxImm(matrix,62);},[]{GXLoadNrmMtxImm(matrix,30);},[]{GXLoadTexMtxImm(matrix,126,GX_MTX3x4);},
  []{GXLoadLightObjImm(nullptr,GX_LIGHT0);},[]{GXLightObj light{};GXLoadLightObjImm(&light,GX_LIGHT_NULL);},[]{GXSetNumTevStages(0);},[]{GXSetNumTexGens(9);},
  []{GXSetNumChans(3);},[]{GXSetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD0,GX_TEXMAP0,GXChannelID(9));},[]{GXGetProjectionv(nullptr);},
  []{GXSetViewport(0,0,std::numeric_limits<float>::infinity(),456,0,1);}};
 for(const auto& operation:invalid){Sink sink;NativeGx context(sink);NativeGxBinding binding(context);const auto revision=context.state().revision();operation();
   require(context.error()==NativeError::invalid_source && context.state().revision()==revision,"invalid state bounds mutated command state");}
 {Sink sink;NativeGx context(sink);NativeGxBinding binding(context);__GXData->dirtyState=0x20;GXFlush();require(context.error()==NativeError::unsupported_state && sink.events.empty(),"reserved dirty bit passed");}
 {Sink sink;NativeGx context(sink);NativeGxBinding binding(context);sink.on_bp=[]{GXSetChanAmbColor(GX_COLOR0A0,{1,2,3,4});};GXSetColorUpdate(GX_TRUE);context.finish();
  require(context.error()==NativeError::reentrant_call && __GXData->ambColor[0]==0,"state setter callback reentry");}
 {Sink sink;NativeGx context(sink);NativeGxBinding binding(context);galaxy_gx_write_u8(0xff);GXSetNumChans(3);require(context.error()==NativeError::decoder_failure,"first decoder error overwritten");}
}
}
int main(){try{cpu_light_objects();matrices_and_light();projection_and_dirty();color_and_tev();pixel_and_indirect();lists_and_errors();std::cout<<"native GX state tests passed\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
