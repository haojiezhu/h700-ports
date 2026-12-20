#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/texture.hpp"
#include "starlet/gx/vertex.hpp"
#include <revolution/gd.h>
#include <JSystem/J3DGraphBase/J3DGD.hpp>
#include <revolution/gd/GDTransform.h>
#undef gx
#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace galaxy::gx;

using namespace starlet::gx;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Sink : CommandSink {
    std::vector<std::shared_ptr<const VertexSnapshot>> vertices;
    std::vector<std::shared_ptr<const TextureSnapshot>> textures;
    bool draw(const State& state, const Draw& draw, MemoryReader& memory) override {
        auto v = capture_vertices(state, draw, memory);
        auto t = capture_texture(state, 0, memory);
        if (!v || !t) return false;
        vertices.push_back(v.snapshot); textures.push_back(t.snapshot); return true;
    }
    bool bp_write(const State&, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
void encoding_and_owner() {
    alignas(32) std::array<u8,64> bytes{};
    GDLObj list; GDInitGDLObj(&list, bytes.data(), bytes.size()); GDSetCurrent(&list);
    GDWrite_u8(0x12); GDWrite_u16(0x3456); GDWrite_u32(0x789abcde); GDWrite_f32(1.0f);
    const std::array<u8,11> expected{0x12,0x34,0x56,0x78,0x9a,0xbc,0xde,0x3f,0x80,0,0};
    require(std::memcmp(bytes.data(),expected.data(),expected.size())==0,"GD byte order changed");
    GDPadCurr32(); GDFlushCurrToMem(); require(GDGetCurrOffset()==32,"GD padding changed");
    std::thread other([]{
        require(__GDCurrentDL==nullptr,"GD current list leaked across threads");
        std::array<u8,4> data{}; GDLObj own; GDInitGDLObj(&own,data.data(),data.size());
        GDSetCurrent(&own); GDWrite_u32(0x98765432); GDSetCurrent(nullptr);
    });
    other.join(); require(__GDCurrentDL==&list,"worker changed owner list");
    GDSetCurrOffset(0); GDWrite_u16(0xabcd); require(bytes[0]==0xab&&bytes[1]==0xcd,"patch offset failed");
    GDSetCurrent(nullptr);
}
void original_encoders_and_replay() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<float,6> points{1,2,3,6.5f,5,6}; std::array<u8,32> image{}; image.fill(9);
    auto points_owner=context.register_source(points.data(),sizeof(points),SourceEncoding::native_f32);
    auto image_owner=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
    require(bool(points_owner)&&bool(image_owner),"GD sources failed");
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    alignas(32) std::array<u8,1024> bytes{}; GDLObj list;
    GDInitGDLObj(&list,bytes.data(),bytes.size()); GDSetCurrent(&list);
    const GXVtxDescList desc[]{{GX_VA_POS,GX_INDEX8},{GX_VA_NULL,GX_NONE}};
    GDSetVtxDescv(desc); GDSetArray(GX_VA_POS,points.data(),12);
    GDSetArray(GX_VA_TEX7,points.data(),12); GDSetArray(GX_VA_NBT,points.data(),12);
    GDSetGenMode2(1,0,1,0,GX_CULL_NONE);
    GDSetCurrentMtx(0,60,60,60,60,60,60,60,60);
    GDSetTexCoordGen(GX_TEXCOORD0,GX_TG_MTX2x4,GX_TG_TEX0,GX_FALSE,GX_PTIDENTITY);
    GDSetTexImgAttr(GX_TEXMAP0,8,4,GX_TF_I8); GDSetTexImgPtr(GX_TEXMAP0,image.data());
    GDSetTexLookupMode(GX_TEXMAP0,GX_CLAMP,GX_CLAMP,GX_NEAR,GX_NEAR,0,0,0,GX_FALSE,GX_FALSE,GX_ANISO_1);
    GDSetTevDirect(GX_TEVSTAGE0);
    GDSetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD0,GX_TEXMAP0,GX_COLOR_NULL,GX_TEXCOORD_NULL,GX_TEXMAP_NULL,GX_COLOR_NULL);
    GDSetTevColorCalc(GX_TEVSTAGE0,GX_CC_ZERO,GX_CC_TEXC,GX_CC_ONE,GX_CC_ZERO,GX_TEV_ADD,GX_TB_ZERO,GX_CS_SCALE_1,GX_TRUE,GX_TEVPREV);
    GDSetTevAlphaCalcAndSwap(GX_TEVSTAGE0,GX_CA_ZERO,GX_CA_ZERO,GX_CA_ZERO,GX_CA_TEXA,GX_TEV_ADD,GX_TB_ZERO,GX_CS_SCALE_1,GX_TRUE,GX_TEVPREV,GX_TEV_SWAP0,GX_TEV_SWAP0);
    GDSetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
    GDSetBlendModeEtc(GX_BM_NONE,GX_BL_ONE,GX_BL_ZERO,GX_LO_COPY,GX_TRUE,GX_FALSE,GX_FALSE);
    GDSetZMode(GX_FALSE,GX_ALWAYS,GX_FALSE); GDSetDstAlpha(GX_FALSE,0);
    GDSetChanAmbColor(GX_COLOR0A0,{1,2,3,4}); GDSetChanMatColor(GX_COLOR0A0,{5,6,7,8});
    GDSetFog(GX_FOG_NONE,0,1,0,1,{0,0,0,0});
    GDWrite_u8(GX_POINTS); GDWrite_u16(1); GDWrite_u8(1); GDPadCurr32(); GDFlushCurrToMem();
    const auto size=GDGetCurrOffset(); GDSetCurrent(nullptr);
    require(sink.vertices.empty(),"GD construction executed commands");
    GXCallDisplayList(bytes.data(),size);
    require(context.finish()&&sink.vertices.size()==1,"GD list did not reach the GX decoder");
    require(sink.vertices[0]->vertices()[0].position[0]==6.5f&&sink.textures[0]->levels()[0].rgba[0]==9,"GD resource addresses changed");
    require(context.state().cp(0xab)==points_owner.token()&&context.state().cp(0xa1)==points_owner.token(),"GD high texture/NBT array mapping changed");
    require(context.state().xf(0x100a)==0x01020304&&context.state().xf(0x100c)==0x05060708,"GD XF light encoder changed");
    points[3]=7.75f; image.fill(26); GXCallDisplayList(bytes.data(),size);
    require(context.finish()&&sink.vertices[1]->vertices()[0].position[0]==7.75f&&sink.textures[1]->levels()[0].rgba[0]==26,"GD list replay used stale data");
    require(sink.vertices[0]->vertices()[0].position[0]==6.5f&&sink.textures[0]->levels()[0].rgba[0]==9,"GD replay changed prior snapshots");
    points_owner.reset(); GXCallDisplayList(bytes.data(),size);
    require(context.error()!=NativeError::none&&sink.vertices.size()==2,"GD list accepted an expired array");
}
void j3d_palette_commands() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<u8,32> image{}; std::array<u8,512> palette{}; palette[0]=0xf8;
    auto image_owner=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
    auto palette_owner=context.register_source(palette.data(),palette.size(),SourceEncoding::canonical_big_endian);
    require(bool(image_owner)&&bool(palette_owner),"J3D palette resources failed");
    GXClearVtxDesc(); GXSetVtxDesc(GX_VA_POS,GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    alignas(32) std::array<u8,256> bytes{}; GDLObj list;
    GDInitGDLObj(&list,bytes.data(),bytes.size()); GDSetCurrent(&list);
    J3DGDSetLightColor(GX_LIGHT3,{11,22,33,44});
    J3DGDSetTexImgAttr(GX_TEXMAP0,8,4,static_cast<GXTexFmt>(GX_TF_C8));
    J3DGDSetTexImgPtr(GX_TEXMAP0,image.data());
    J3DGDSetTexLookupMode(GX_TEXMAP0,GX_CLAMP,GX_CLAMP,GX_NEAR,GX_NEAR,0,0,-1,GX_FALSE,GX_FALSE,GX_ANISO_1);
    J3DGDLoadTlut(palette.data(),0x80000,GX_TLUT_256);
    J3DGDSetTexTlut(GX_TEXMAP0,0x80000,GX_TL_RGB565);
    GDWrite_u8(GX_POINTS); GDWrite_u16(1);
    J3DGDWrite_f32(2.5f); J3DGDWrite_f32(0); J3DGDWrite_f32(0);
    GDPadCurr32(); const auto size=GDGetCurrOffset(); GDSetCurrent(nullptr);
    GXCallDisplayList(bytes.data(),size);
    require(context.finish()&&sink.textures.size()==1,"J3D material list failed");
    require(context.state().xf(0x0633)==0x0b16212c,"J3D light index intrinsic changed");
    const auto& first=*sink.textures[0];
    require(first.levels()[0].rgba[0]==255&&first.levels()[0].rgba[1]==0&&
        first.descriptor().sampler.lod_bias_thirtyseconds==-32,"J3D palette or signed LOD changed");
    require(sink.vertices[0]->vertices()[0].position[0]==2.5f,"J3D float writer changed");
    palette[0]=0x07; palette[1]=0xe0; GXCallDisplayList(bytes.data(),size);
    require(context.finish()&&sink.textures[1]->levels()[0].rgba[0]==0&&
        sink.textures[1]->levels()[0].rgba[1]==255&&first.levels()[0].rgba[0]==255,"J3D TLUT replay stale or aliased");
}
void bounds(unsigned kind) {
    const auto child=fork(); require(child>=0,"fork failed");
    if (!child) {
        rlimit limit{0,0}; setrlimit(RLIMIT_CORE,&limit);
        alignas(32) std::array<u8,16> data{}; GDLObj list;
        GDInitGDLObj(&list,data.data(),data.size()); GDSetCurrent(&list);
        if(kind==0) { GDSetCurrOffset(15); GDWrite_u32(1); }
        if(kind==1) GDSetCurrOffset(17);
        if(kind==2) { GDWrite_u8(1); GDPadCurr32(); }
        if(kind==3) { GDSetCurrent(nullptr); GDWrite_u8(1); }
        _exit(1);
    }
    int status=0; require(waitpid(child,&status,0)==child,"wait failed");
    require(WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT,"GD boundary did not fail before writing");
}
}
int main() {
    try { require(__cntlzw(0)==32,"zero leading count");
        for(unsigned bit=0;bit<32;++bit) require(__cntlzw(1u<<bit)==31-bit,"word leading count");
        encoding_and_owner(); original_encoders_and_replay(); j3d_palette_commands(); for(unsigned i=0;i<4;++i) bounds(i); }
    catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    std::puts("native GD encoders, resources, replay, ownership and bounds passed");
}
