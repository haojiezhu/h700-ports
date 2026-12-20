#include "graphics/native_gx_sdk.hpp"
#include <revolution/gx.h>
#undef gx
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>

using namespace galaxy::gx;

using namespace starlet::gx;
namespace {
void require(bool value,const char* why) { if (!value) { std::fprintf(stderr,"texture copy: %s\n",why); std::abort(); } }
template<class F> void rejects(F function,const char* why) {
    bool rejected = false; try { function(); } catch (const std::exception&) { rejected = true; }
    require(rejected,why);
}
struct Sink : CommandSink {
    bool draw(const State&,const Draw&,MemoryReader&) override { throw std::runtime_error("unexpected primitive"); }
    bool bp_write(const State&,std::uint8_t,std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
struct Backend : TextureCopyBackend {
    TextureCopy last;
    unsigned calls = 0;
    bool fail = false;
    void copy_texture(const TextureCopy& p,std::uint8_t* output,std::size_t capacity) override {
        if (fail) throw std::runtime_error("driver failure");
        std::vector<std::uint8_t> rgba(std::size_t(p.width)*p.height*4,255);
        encode_texture_copy(p,{rgba.data(),rgba.size()},output,capacity);
        last = p; ++calls;
    }
};
void state() {
    GXSetTexCopySrc(11,23,8,8); GXSetTexCopyDst(8,8,GX_TF_RGB5A3,GX_FALSE);
    GXSetPixelFmt(GX_PF_RGBA6_Z24,GX_ZC_LINEAR); GXSetCopyFilter(GX_FALSE,nullptr,GX_FALSE,nullptr);
    GXSetColorUpdate(GX_TRUE); GXSetAlphaUpdate(GX_TRUE); GXSetZMode(GX_TRUE,GX_LEQUAL,GX_TRUE);
}
void encoding() {
    TextureCopy p; p.width=4; p.height=4; p.stride=32; p.rgba6=true;
    const std::array<std::array<std::uint8_t,4>,4> colors{{{{255,0,0,255}},{{0,255,0,223}},{{0,0,255,0}},{{255,255,255,224}}}};
    std::array<std::uint8_t,64> rgba{};
    for (unsigned i=0;i<16;++i) std::copy(colors[i%4].begin(),colors[i%4].end(),rgba.begin()+i*4);
    alignas(32) std::array<std::uint8_t,128> output;
    for (unsigned format : {4u,5u,6u}) {
        p.format=format; p.stride=format==6?64:32; output.fill(0xa7);
        encode_texture_copy(p,{rgba.data(),rgba.size()},output.data()+32,64);
        const std::array<std::uint8_t,8> rgb565{{0xf8,0,7,0xe0,0,0x1f,0xff,0xff}};
        const std::array<std::uint8_t,8> rgb5a3{{0xfc,0,0x60,0xf0,0,0x0f,0xff,0xff}};
        const std::array<std::uint8_t,8> ar{{255,255,223,0,0,0,224,255}}, gb{{0,0,255,0,0,255,255,255}};
        for (unsigned row=0;row<4;++row) {
            const auto& expected=format==4?rgb565:format==5?rgb5a3:ar;
            require(std::equal(expected.begin(),expected.end(),output.begin()+32+row*8),"fixed canonical format bytes");
            if (format==6) require(std::equal(gb.begin(),gb.end(),output.begin()+64+row*8),"RGBA8 separate GB plane");
        }
        for (unsigned i=0;i<32;++i) require(output[i]==0xa7 && output[96+i]==0xa7,"copy canaries");
    }
    p.format=7; p.width=8; p.height=4; p.stride=32;
    std::array<std::uint8_t,128> alpha{};
    for (unsigned i=0;i<32;++i) alpha[i*4+3]=colors[i%4][3];
    output.fill(0xa7);encode_texture_copy(p,{alpha.data(),alpha.size()},output.data()+32,32);
    for (unsigned i=0;i<32;++i) require(output[32+i]==colors[i%4][3] && output[i]==0xa7 && output[64+i]==0xa7,"A8 bytes, 8x4 tile and canaries");
    p.rgba6=false;encode_texture_copy(p,{alpha.data(),alpha.size()},output.data()+32,32);
    for (unsigned i=0;i<32;++i) require(output[32+i]==255,"RGB8 A8 copy is opaque");
    p.width=4;p.height=4;
    p.format=5; p.stride=32; p.rgba6=false;
    encode_texture_copy(p,{rgba.data(),rgba.size()},output.data()+32,64);
    require(output[34]==0x83 && output[35]==0xe0 && output[36]==0x80 && output[37]==0x1f,"RGB8 copies have opaque alpha");
    p.width=8; p.height=8; p.stride=96; p.rgba6=true;
    std::vector<std::uint8_t> pattern(8*8*4,0);
    for (int y=0;y<8;++y) for (int x=0;x<8;++x) {
        auto* pixel=pattern.data()+((7-y)*8+x)*4; pixel[0]=x*16;pixel[1]=y*16;
    }
    alignas(32) std::array<std::uint8_t,224> tiles; tiles.fill(0xa7);
    encode_texture_copy(p,{pattern.data(),pattern.size()},tiles.data()+32,160);
    require(tiles[32]==0 && tiles[33]==0 && tiles[64]==4 && tiles[65]==0 &&
        tiles[128]==0 && tiles[129]==0x40 && tiles[160]==4 && tiles[161]==0x40,"tile order and top-to-bottom copy rows");
    for(unsigned i=0;i<32;++i) require(tiles[i]==0xa7 && tiles[96+i]==0xa7 && tiles[192+i]==0xa7,"tile-row padding and extent");
    rejects([&]{encode_texture_copy(p,{pattern.data(),pattern.size()},tiles.data()+32,159);},"short span rejected");
    p.width=0;rejects([&]{texture_copy_bytes(p);},"empty copy rejected");
}
void reduced_and_partial() {
    TextureCopy p; p.width=8;p.height=8;p.format=6;p.stride=64;p.rgba6=true;p.half_scale=true;
    std::vector<std::uint8_t> pixels(8*8*4);
    for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x){
        auto* c=pixels.data()+((7-y)*8+x)*4;
        c[0]=40+5*x+7*y;c[1]=12+4*x+3*y;c[2]=9+9*x+2*y;c[3]=80+2*x+3*y;
    }
    alignas(32) std::array<std::uint8_t,128> output;output.fill(0xa7);
    require(texture_copy_bytes(p)==64,"half-scale storage follows destination dimensions");
    encode_texture_copy(p,{pixels.data(),pixels.size()},output.data()+32,64);
    for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x){
        const auto at=(y*4+x)*2;
        require(output[32+at]==82+4*x+6*y&&output[33+at]==46+10*x+14*y&&
            output[64+at]==15+8*x+6*y&&output[65+at]==14+18*x+4*y,
            "two-dimensional integer box filter precedes canonical RGBA8 packing");
    }
    p.format=4;p.stride=32;output.fill(0xa7);
    encode_texture_copy(p,{pixels.data(),pixels.size()},output.data()+32,32);
    require(output[32]==0x28&&output[33]==0x61&&output[34]==0x38&&output[35]==0xa4,
            "box-filtered RGB565 truncates after averaging");
    for(unsigned i=0;i<32;++i)require(output[i]==0xa7&&output[96+i]==0xa7,"scaled copy canaries");
    p.width=7;rejects([&]{texture_copy_bytes(p);},"half-scale odd source width rejected");
    p.width=8;p.height=7;rejects([&]{texture_copy_bytes(p);},"half-scale odd source height rejected");
    p.width=2;p.height=2;p.half_scale=false;p.format=6;p.stride=64;output.fill(0xa7);
    std::array<std::uint8_t,16> small;small.fill(31);
    require(texture_copy_bytes(p)==64,"partial tile reserves the complete canonical tile");
    encode_texture_copy(p,{small.data(),small.size()},output.data()+32,64);
    for(unsigned i=0;i<64;++i){
        const auto in_plane=i%32;const auto row=in_plane/8,column=(in_plane%8)/2;
        require(output[32+i]==(row<2&&column<2?31:0xa7),"partial tile preserves unused texels");
    }
    rejects([&]{encode_texture_copy(p,{small.data(),small.size()},output.data()+32,63);},"partial tile extent checked");
}

void channel_copies() {
    TextureCopy p;p.width=8;p.height=4;p.stride=32;
    std::array<std::uint8_t,128> pixels{};
    const std::array<std::array<std::uint8_t,4>,4> colors{{{{255,0,0,1}},{{0,255,0,2}},{{0,0,255,3}},{{255,255,255,4}}}};
    for(unsigned i=0;i<32;++i)std::copy(colors[i%4].begin(),colors[i%4].end(),pixels.begin()+i*4);
    alignas(32) std::array<std::uint8_t,96> output;
    for(unsigned mode=0;mode<5;++mode){
        p.format=mode<3?mode+8:1;p.luminance=mode==3;p.depth=mode==4;output.fill(0xa7);
        encode_texture_copy(p,{pixels.data(),pixels.size()},output.data()+32,32);
        const std::array<std::uint8_t,4> intensity{{81,144,40,235}};
        for(unsigned i=0;i<32;++i){
            const auto expected=mode==3?intensity[i%4]:colors[i%4][mode<3?mode:0];
            require(output[32+i]==expected,"canonical channel, video-range luminance and depth-high bytes");
            require(output[i]==0xa7&&output[64+i]==0xa7,"channel-copy span canaries");
        }
    }
    p.format=4;rejects([&]{texture_copy_bytes(p);},"RGB565 has no depth encoding");
    p.format=1;p.luminance=true;rejects([&]{texture_copy_bytes(p);},"depth and luminance are distinct sources");
}

void sdk() {
    Sink sink; Backend backend; NativeGx context(sink,{},nullptr,nullptr,nullptr,&backend);NativeGxBinding binding(context);
    state();
    alignas(32) std::array<std::uint8_t,320> output; output.fill(0xa7);
    auto lease=context.register_texture_storage(output.data()+32,256);require(bool(lease),"writable registration");
    auto readonly=context.register_source(output.data(),32,SourceEncoding::canonical_big_endian);
    rejects([&]{GXCopyTex(output.data(),GX_FALSE);},"read-only assets cannot become copy destinations");
    GXSetCopyClear({63,127,254,21},0x123456);GXSetColorUpdate(GX_FALSE);
    GXCopyTex(output.data()+64,GX_TRUE);
    require(backend.calls==1 && backend.last.x==11 && backend.last.y==23 && backend.last.width==8 && backend.last.stride==64,"actual SDK registers and interior destination");
    const auto& clear=*backend.last.clear;
    require(!clear.color_write && clear.alpha_write && clear.depth_write && clear.depth==0x123456 &&
        clear.rectangle.x==11 && clear.rectangle.y==425 && clear.tile[0]==std::array<std::uint8_t,4>{{60,125,255,20}},"copy clear color/masks/geometry");
    for(unsigned i=0;i<64;++i) require(output[i]==0xa7,"copy preserves header");
    for(unsigned i=192;i<output.size();++i) require(output[i]==0xa7,"copy preserves tail");
    std::array<std::uint8_t,2> bytes{};
    auto token=context.canonical_address(output.data()+64,128);require(context.copy(token,bytes.data(),2)&&bytes[0]==255&&bytes[1]==255,"copy result readable as canonical texture");
    rejects([&]{GXCopyTex(output.data()+65,GX_FALSE);},"unaligned destination rejected");
    rejects([&]{GXCopyTex(output.data()+192,GX_FALSE);},"copy beyond lease rejected");
    GXSetTexCopyDst(8,8,GX_CTF_A8,GX_FALSE);GXCopyTex(output.data()+32,GX_FALSE);
    require(backend.last.format==7 && backend.last.stride==32,"actual SDK A8 copy format and 8x4 tile stride");
    GXSetTexCopyDst(4,4,GX_TF_RGB5A3,GX_TRUE);GXCopyTex(output.data()+32,GX_FALSE);
    require(backend.last.half_scale && backend.last.destination_width()==4 && backend.last.destination_height()==4 && backend.last.stride==32,"actual SDK half-scale request");
    for(auto format:{GX_CTF_R8,GX_CTF_G8,GX_CTF_B8,GX_TF_I8,GX_TF_Z8}){
        GXSetTexCopyDst(8,8,format,GX_FALSE);GXCopyTex(output.data()+32,GX_FALSE);
        require(backend.last.depth==(format==GX_TF_Z8)&&backend.last.luminance==(format==GX_TF_I8)&&backend.last.format==(unsigned(format)&15),
                "actual SDK channel, luminance and depth selections remain distinct");
    }
    GXSetTexCopyDst(8,8,GX_TF_Z16,GX_FALSE);GXCopyTex(output.data()+32,GX_FALSE);
    require(backend.last.depth && backend.last.format==11,"actual SDK Z16 copy is a depth RG8 copy");
    GXSetTexCopyDst(8,8,GX_CTF_Z4,GX_FALSE);rejects([&]{GXCopyTex(output.data()+32,GX_FALSE);},"Z4 depth copy unsupported");
    GXSetTexCopyDst(8,8,GX_TF_IA8,GX_FALSE);rejects([&]{GXCopyTex(output.data()+32,GX_FALSE);},"unsupported conversion rejected");
    GXSetTexCopyDst(8,8,GX_TF_RGB5A3,GX_FALSE);
    const u8 game[7]{32,0,32,0,0,0,0};GXSetCopyFilter(GX_FALSE,nullptr,GX_TRUE,game);
    GXCopyTex(output.data()+32,GX_FALSE);
    require(backend.last.filtered() && backend.last.filter==std::array<int,3>{{32,32,0}},"game's two-row copy filter reaches the backend");
    const u8 deflicker[7]{8,8,10,12,10,8,8};GXSetCopyFilter(GX_FALSE,nullptr,GX_TRUE,deflicker);
    GXSetTexCopyDst(4,4,GX_TF_RGB5A3,GX_TRUE);GXCopyTex(output.data()+32,GX_FALSE);
    require(backend.last.half_scale && backend.last.filter==std::array<int,3>{{16,32,16}},"filtered half-scale copy reaches the backend");
    GXSetTexCopyDst(8,8,GX_TF_Z8,GX_FALSE);GXCopyTex(output.data()+32,GX_FALSE);
    require(backend.last.depth && backend.last.filtered(),"filtered depth copy reaches the backend");
    GXSetCopyFilter(GX_FALSE,nullptr,GX_FALSE,nullptr);GXSetTexCopyDst(8,8,GX_TF_RGB5A3,GX_FALSE);
    require(backend.calls==12 && context.error()==NativeError::none,"validation has no copy side effects");
    lease.reset();rejects([&]{GXCopyTex(output.data()+32,GX_FALSE);},"expired destination rejected");
    lease=context.register_texture_storage(output.data()+32,256);require(bool(lease),"lease replacement");
    backend.fail=true;rejects([&]{GXCopyTex(output.data()+32,GX_FALSE);},"backend error propagates");
    require(context.error()==NativeError::processing_exception,"driver failure latches GX context");
}
}
// Each output channel is (above*w0 + row*w1 + below*w2) >> 6, kept to nine bits and
// saturated; alpha is the row's own. Outer rows clamp to the rectangle or the EFB edge.
void vertical_filter() {
    for (const bool top : {false, true}) for (const bool bottom : {false, true})
    for (const auto weights : {std::array<int,3>{{32,32,0}}, std::array<int,3>{{16,32,16}}, std::array<int,3>{{63,126,126}}}) {
        TextureCopy p;p.x=0;p.y=0;p.width=2;p.height=3;p.format=6;p.stride=64;p.rgba6=true;
        p.filter=weights;p.clamp_top=top;p.clamp_bottom=bottom;
        for (const int y0 : {0, 5, 453}) {
            p.y=y0;
            const auto [first,last]=texture_copy_filter_rows(p);
            require(first==(top||!y0?y0:y0-1) && last==(bottom||y0+3>455?y0+2:y0+3),"filter reads one row beyond each unclamped edge");
            // Bottom-to-top rows; channel value depends on row, column and channel.
            const int count=last-first+1;std::vector<std::uint8_t> rows(std::size_t(count)*2*4);
            auto value=[&](int y,int x,int c){return std::uint8_t((y*37+x*11+c*53+200)&255);};
            for (int y=first;y<=last;++y) for (int x=0;x<2;++x) for (int c=0;c<4;++c) rows[(std::size_t(last-y)*2+x)*4+c]=value(y,x,c);
            const auto out=filter_texture_copy(p,{rows.data(),rows.size()},first);
            for (int r=0;r<3;++r) for (int x=0;x<2;++x) {
                const int y=y0+r, up=std::clamp(y-1,first,last), down=std::clamp(y+1,first,last);
                for (int c=0;c<4;++c) {
                    const int expected=c==3?value(y,x,3):std::min(((value(up,x,c)*weights[0]+value(y,x,c)*weights[1]+value(down,x,c)*weights[2])>>6)&0x1ff,255);
                    require(out[(std::size_t(2-r)*2+x)*4+c]==expected,"vertical filter weights, clamping, overflow and alpha");
                }
            }
        }
    }
    TextureCopy p;p.width=2;p.height=3;p.filter={{32,32,0}};p.y=5;
    std::vector<std::uint8_t> short_rows(std::size_t(3)*2*4);
    rejects([&]{filter_texture_copy(p,{short_rows.data(),short_rows.size()},5);},"missing neighbour rows rejected");
}
// FullScreenBlur captures its 128x64 RGB565 strip from EFB row 464, below the frame.
void strip_copies() {
    TextureCopy p; p.x=0;p.y=464;p.width=128;p.height=64;p.format=4;p.stride=32*32;p.strip=true;
    require(texture_copy_bytes(p)==15*1024+32*32,"strip copy within rows 456..528");
    p.y=470;rejects([&]{texture_copy_bytes(p);},"strip copy past row 528 rejected");
    p.y=450;rejects([&]{texture_copy_bytes(p);},"strip copy above row 456 rejected");
    p.y=464;p.filter={{21,22,21}};rejects([&]{texture_copy_bytes(p);},"filtered strip copy rejected");
    p.filter={{0,64,0}};p.strip=false;rejects([&]{texture_copy_bytes(p);},"rows below the frame need the strip");
}
int main() { encoding();reduced_and_partial();strip_copies();channel_copies();vertical_filter();sdk();std::puts("Texture copy: fixed format bytes, tiling, bounds, actual SDK, writable leases, clear masks and failure passed"); }
