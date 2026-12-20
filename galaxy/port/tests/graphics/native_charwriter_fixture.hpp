#pragma once
#include "graphics/native_gx_sdk.hpp"
#include "assets/brfnt.hpp"
#include <nw4r/ut/CharWriter.h>
#include <nw4r/ut/ResFont.h>
#include <revolution/gx.h>
#include <revolution/gx/GXRegs.h>
#undef gx
#include <stdexcept>

namespace charwriter_fixture {
inline void inherited_state() {
    const Mtx identity={{1,0,0,0},{0,1,0,0},{0,0,1,0}};
    const Mtx44 projection={{2.0f/640,0,0,-1},{0,-2.0f/456,0,1},{0,0,1,0},{0,0,0,1}};
    GXLoadPosMtxImm(identity,GX_PNMTX0); GXLoadNrmMtxImm(identity,GX_PNMTX0);
    GXLoadTexMtxImm(identity,GX_IDENTITY,GX_MTX3x4); GXLoadTexMtxImm(identity,GX_PTIDENTITY,GX_MTX3x4);
    GXSetCurrentMtx(GX_PNMTX0); GXSetProjection(projection,GX_ORTHOGRAPHIC);
    // GXInit.c revision setup enables the post-transform bank; this fixture has no hardware GXInit.
    GX_WRITE_XF_REG(0x1012,1,0);
    GXSetViewport(0,0,640,456,0,1); GXSetScissor(0,0,640,456); GXSetScissorBoxOffset(0,0);
    GXSetCullMode(GX_CULL_NONE); GXSetClipMode(GX_CLIP_ENABLE);
    GXSetPixelFmt(GX_PF_RGB8_Z24,GX_ZC_LINEAR); GXSetColorUpdate(GX_TRUE); GXSetAlphaUpdate(GX_FALSE);
    GXSetDither(GX_FALSE); GXSetZMode(GX_FALSE,GX_LEQUAL,GX_FALSE); GXSetDstAlpha(GX_FALSE,0);
    GXSetFieldMask(GX_TRUE,GX_TRUE); GXSetFieldMode(GX_FALSE,GX_FALSE); GXSetFogRangeAdj(GX_FALSE,0,nullptr);
    GXSetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
}
inline void print(nw4r::ut::CharWriter& writer,nw4r::ut::CharCode code,unsigned mode,bool mapping) {
    writer.SetColorMapping(mapping?0x12345678u:0u,mapping?0xbacdef90u:0xffffffffu);
    writer.SetTextColor(0x3179cbd5u,0xd8435b91u); writer.SetAlpha(167);
    writer.SetGradationMode(static_cast<nw4r::ut::CharWriter::GradationMode>(mode));
    writer.SetCursor(100,120,-.5f); writer.SetScale(1.25f,.75f); writer.SetupGX(); writer.Print(code);
}

// The caller retains bytes, an active binding, and a native font heap for this object's lifetime.
class Font {
public:
    Font(galaxy::gx::NativeGx& context, void* bytes, std::size_t size) : context_(context), parsed_({bytes,size}) {
        if (!font_.SetResource(bytes,size)) throw std::runtime_error("font attachment failed");
        code_ = 'A';
        if (!font_.HasGlyph(code_) || !font_.GetCharWidths(code_).glyphWidth) {
            bool found = false;
            for (unsigned c=0;c<65536;++c) if (font_.HasGlyph(c) && font_.GetCharWidths(c).glyphWidth) {
                code_ = c; found = true; break;
            }
            if (!found) throw std::runtime_error("font has no nonempty glyph");
        }
        font_.GetGlyph(&glyph_,code_);
        if (!glyph_.widths.glyphWidth || !glyph_.height) throw std::runtime_error("fixture glyph empty");
        writer_.SetFont(font_);
    }
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;
    void draw(unsigned gradation, bool mapping) {
        if (gradation > 2) throw std::runtime_error("invalid fixture gradation");
        print(writer_,code_,gradation,mapping);
    }
    const nw4r::ut::Glyph& glyph() const { return glyph_; }
    nw4r::ut::CharCode code() const { return code_; }
    galaxy::assets::ByteView sheets() const { return parsed_.glyphs.sheets; }
    u32 sheet_token() const { return context_.canonical_address(parsed_.glyphs.sheets.data(),1); }
private:
    galaxy::gx::NativeGx& context_;
    galaxy::assets::BrfntView parsed_;
    nw4r::ut::ResFont font_;
    nw4r::ut::CharWriter writer_;
    nw4r::ut::Glyph glyph_{};
    nw4r::ut::CharCode code_{};
};

}
