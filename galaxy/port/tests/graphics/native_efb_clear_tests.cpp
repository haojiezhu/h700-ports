#include "graphics/native_gx_sdk.hpp"
#include "graphics/native_gx_writer.h"
#include <revolution/gx.h>
#undef gx
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void require(bool value,const char* why) { if(!value){std::fprintf(stderr,"EFB clear: %s\n",why);std::abort();} }
struct Sink : CommandSink {
    bool draw(const State&,const Draw&,MemoryReader&) override { throw std::runtime_error("unexpected synthetic draw"); }
    bool bp_write(const State&,std::uint8_t,std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
struct Clear : EfbClearBackend {
    EfbClear last; unsigned calls=0; bool fail=false;
    void clear_efb(const EfbClear& value) override { if(fail)throw std::runtime_error("GPU rejected");last=value;++calls; }
};
void state() {
    GXSetViewport(0,0,640,456,0,1);GXSetScissor(0,0,640,456);GXSetScissorBoxOffset(0,0);
    GXSetFieldMask(GX_TRUE,GX_TRUE);GXSetFieldMode(GX_FALSE,GX_FALSE);
    GXSetPixelFmt(GX_PF_RGB8_Z24,GX_ZC_LINEAR);GXSetDither(GX_TRUE);
    GXSetColorUpdate(GX_TRUE);GXSetAlphaUpdate(GX_TRUE);GXSetDstAlpha(GX_TRUE,0x7f);
    GXSetBlendMode(GX_BM_NONE,GX_BL_ZERO,GX_BL_ZERO,GX_LO_NOOP);
    GXSetZMode(GX_TRUE,GX_ALWAYS,GX_TRUE);GXSetZTexture(GX_ZT_REPLACE,GX_TF_Z24X8,0);
}
template<class F>void rejects(F action,const char* why){bool failed=false;try{action();}catch(const std::exception&){failed=true;}require(failed,why);}
}
int main() {
    Sink sink; Clear clear;
    {
        NativeGx context(sink,{},nullptr,&clear);NativeGxBinding binding(context);state();
        galaxy_gx_clear_efb(13,17,23,29,63,127,254,21);
        require(clear.calls==1 && clear.last.rectangle.x==13 && clear.last.rectangle.y==410 &&
            clear.last.rectangle.width==23 && clear.last.rectangle.height==29,"top-left quad to lower-left rectangle");
        require(clear.last.color_write&&!clear.last.alpha_write&&clear.last.tile[0]==std::array<std::uint8_t,4>{{63,127,254,255}},"RGB8 ignores absent alpha plane");
        GXSetPixelFmt(GX_PF_RGBA6_Z24,GX_ZC_LINEAR);GXSetDither(GX_TRUE);
        galaxy_gx_clear_efb(0,0,640,456,63,127,254,21);
        require(clear.calls==2&&clear.last.alpha_write,"RGBA6 alpha plane");
        require(clear.last.tile[0]==std::array<std::uint8_t,4>{{60,125,251,125}}&&
            clear.last.tile[3]==std::array<std::uint8_t,4>{{65,130,255,125}},"documented dither row and forced alpha candidate");
        GXSetColorUpdate(GX_FALSE);GXSetAlphaUpdate(GX_FALSE);
        galaxy_gx_clear_efb(0,0,640,456,0,0,0,0);
        require(!clear.last.color_write&&!clear.last.alpha_write,"both masks preserve color while Z clears");
        GXSetScissor(20,30,7,9);galaxy_gx_clear_efb(0,0,640,456,0,0,0,0);
        require(clear.last.rectangle.x==20&&clear.last.rectangle.y==417&&clear.last.rectangle.width==7&&clear.last.rectangle.height==9,"inherited scissor intersection");
        const auto count=clear.calls;
        rejects([&]{galaxy_gx_clear_efb(-1,0,640,456,0,0,0,0);},"negative rectangle rejected before backend");
        GXSetZTexture(GX_ZT_ADD,GX_TF_Z24X8,0);
        rejects([&]{galaxy_gx_clear_efb(0,0,640,456,0,0,0,0);},"non-clear Z state rejected");
        require(clear.calls==count&&context.error()==NativeError::none,"pure rejection does not poison or call backend");
        GXSetZTexture(GX_ZT_REPLACE,GX_TF_Z24X8,0);clear.fail=true;
        rejects([&]{galaxy_gx_clear_efb(0,0,640,456,0,0,0,0);},"backend failure propagates");
        require(context.error()==NativeError::processing_exception,"GPU clear failure latches");
    }
    { NativeGx context(sink);NativeGxBinding binding(context);rejects([&]{galaxy_gx_clear_efb(0,0,640,456,0,0,0,0);},"missing backend never pretends to clear"); }
    std::puts("actual GX SDK native clear state, masks, quantization, scissor and failure passed");
}
