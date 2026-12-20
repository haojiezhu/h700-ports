#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/draw.hpp"
#include <JSystem/J2DGraph/J2DOrthoGraph.hpp>
#include <JSystem/JUtility/TColor.hpp>
#undef gx
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"color: %s\n",why);std::abort();}}
struct Sink : CommandSink {
    std::shared_ptr<const DrawPacket> packet;
    bool draw(const State& state,const Draw& draw,MemoryReader& memory)override{
        auto value=capture_draw(state,draw,memory);if(!value)throw std::runtime_error(value.status.message);
        packet=value.packet;return true;
    }
    bool bp_write(const State&,std::uint8_t,std::uint32_t)override{return true;}
    bool invalidate_vertices()override{return true;}
};
}
int main(){
    JUtility::TColor packed(0x12345678u);check(packed.r==0x12&&packed.g==0x34&&packed.b==0x56&&packed.a==0x78,"logical packed RGBA to component bytes");
    JUtility::TColor black(GXColor{0,0,0,255});check(black.toUInt32()==0xff,"opaque black numeric word");
    JUtility::TColor transparent(GXColor{255,0,0,0});check(transparent.toUInt32()==0xff000000,"transparent red numeric word");
    for(unsigned value=0;value<256;++value){JUtility::TColor c(value,255-value,53,91);JUtility::TColor round(c.toUInt32());check(c.r==round.r&&c.g==round.g&&c.b==round.b&&c.a==round.a,"component roundtrip");}
    Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
    GXSetScissorBoxOffset(0,0);GXSetFieldMask(GX_TRUE,GX_TRUE);GXSetFieldMode(GX_FALSE,GX_FALSE);
    GXSetPixelFmt(GX_PF_RGBA6_Z24,GX_ZC_LINEAR);GXSetDither(GX_TRUE);GXSetColorUpdate(GX_TRUE);GXSetAlphaUpdate(GX_TRUE);
    GXSetTevSwapModeTable(GX_TEV_SWAP0,GX_CH_RED,GX_CH_GREEN,GX_CH_BLUE,GX_CH_ALPHA);
    GXSetDstAlpha(GX_FALSE,0);GXSetZTexture(GX_ZT_DISABLE,GX_TF_Z24X8,0);
    J2DOrthoGraph graph(0,0,640,456,-30000,30000);graph.setPort();graph.setColor(black);
    check(graph.mBoxPart.mType==GX_BM_NONE,"actual J2D opaque black uses copy mode");
    graph.fillBox(0,0,640,456);check(context.finish()&&sink.packet,"actual original J2D emits a captured quad");
    for(const auto& v:sink.packet->vertices->vertices())check(v.colors[0]==std::array<std::uint8_t,4>{{0,0,0,255}},"actual FIFO keeps black opaque");
    const auto plan=plan_gles_draw(*sink.packet);check(bool(plan),plan.status.message.c_str());
    check(plan.pipeline.rgba6_copy&&plan.pipeline.full_replacement,"original startup quad proves complete RGBA6 replacement");
    graph.fillBox(0,0,639,456);check(context.finish(),"partial quad stream");
    check(!plan_gles_draw(*sink.packet).pipeline.full_replacement,"partial quad cannot replace EFB format");
    GXSetAlphaUpdate(GX_FALSE);graph.fillBox(0,0,640,456);check(context.finish(),"alpha-masked quad stream");
    check(!plan_gles_draw(*sink.packet).pipeline.full_replacement,"masked alpha cannot replace EFB format");
    GXSetAlphaUpdate(GX_TRUE);GXSetScissor(1,0,639,456);graph.fillBox(0,0,640,456);check(context.finish(),"scissored quad stream");
    check(!plan_gles_draw(*sink.packet).pipeline.full_replacement,"scissored quad cannot replace EFB format");
    graph.setPort();graph.setColor(transparent);check(graph.mBoxPart.mType==GX_BM_BLEND,"actual J2D transparent red keeps blend mode");
    graph.fillBox(0,0,640,456);check(context.finish(),"second original J2D quad");
    check(!plan_gles_draw(*sink.packet),"unsupported alpha blend remains explicit");
    std::puts("native packed colors and actual J2D startup quad, copy mode and FIFO passed");
}
