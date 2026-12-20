#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/texture.hpp"
#include <revolution/gx.h>
#include <revolution/gx/GXTypes.h>
#undef gx

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/mman.h>

using namespace galaxy::gx;

using namespace starlet::gx;
extern "C" GXTexObj native_gx_c_texture(void*, void*);
extern "C" void native_gx_c_texture_copy(GXTexObj*, const GXTexObj*);
extern "C" void* native_gx_c_texture_user(const GXTexObj*);
namespace {
void require(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
struct Sink : CommandSink {
    std::vector<std::uint32_t> words;
    std::vector<std::shared_ptr<const TextureSnapshot>> textures;
    std::function<void()> on_draw;
    std::uint8_t map = 0;
    bool draw(const State& state, const Draw&, MemoryReader& memory) override {
        const auto result = capture_texture(state, map, memory);
        if (!result) return false;
        textures.push_back(result.snapshot);
        if (on_draw) on_draw();
        return true;
    }
    bool invalidate_vertices() override { return true; }
    bool bp_write(const State&, std::uint8_t address, std::uint32_t value) override {
        words.push_back((std::uint32_t{address} << 24) | value); return true;
    }
};
void point() {
    GXClearVtxDesc(); GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXBegin(GX_POINTS, GX_VTXFMT0, 1); GXPosition3f32(0, 0, 0); GXEnd();
}
GXTexRegion callback_region{};
GXTlutRegion callback_palette{};
unsigned callback_count = 0;
NativeSource* callback_source = nullptr;
GXTexRegion* read_callback(const GXTexObj* object, GXTexMapID) {
    ++callback_count;
    void* image = nullptr; u16 w, h; GXTexFmt format; GXTexWrapMode s, t; GXBool mip;
    GXGetTexObjAll(object, &image, &w, &h, &format, &s, &t, &mip);
    require(image && w == 8 && h == 4 && GXGetTexObjUserData(object), "callback getter failed");
    return &callback_region;
}
GXTexRegion* write_callback(const GXTexObj* object, GXTexMapID) {
    GXInitTexObjUserData(const_cast<GXTexObj*>(object), nullptr); return &callback_region;
}
GXTexRegion* throw_callback(const GXTexObj*, GXTexMapID) { throw std::runtime_error("callback"); }
GXTexRegion* expire_callback(const GXTexObj*, GXTexMapID) { callback_source->reset(); return &callback_region; }
GXTlutRegion* palette_callback(u32 name) {
    require(name == 0x12345678, "custom palette name truncated"); return &callback_palette;
}
void abi_copies_and_getters() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<std::uint8_t, 64> image{}; int user = 19;
    auto source = context.register_source(image.data(), image.size(), SourceEncoding::canonical_big_endian);
    struct Guarded { std::uint64_t before; GXTexObj object[2]; std::uint64_t after; } guarded{};
    guarded.before = 0x123456789abcdef0; guarded.after = 0xfedcba9876543210;
    guarded.object[0] = native_gx_c_texture(image.data()+32, &user);
    native_gx_c_texture_copy(&guarded.object[1], &guarded.object[0]);
    const GXTexObj object = guarded.object[1];
    require(native_gx_c_texture_user(&object) == &user, "C getter truncated native user pointer");
    void* pointer = nullptr; u16 width, height; GXTexFmt format; GXTexWrapMode s, t; GXBool mip;
    GXGetTexObjAll(&object, &pointer, &width, &height, &format, &s, &t, &mip);
    require(pointer == image.data()+32 && width == 8 && height == 4 && format == GX_TF_I8 &&
            s == GX_REPEAT && t == GX_MIRROR && !mip, "C returned/copied texture changed fields");
    require(GXGetTexObjWidth(&object) == width && GXGetTexObjHeight(&object) == height &&
            GXGetTexObjWrapS(&object) == s && GXGetTexObjWrapT(&object) == t, "scalar getters disagree");
    require(reinterpret_cast<std::uintptr_t>(pointer) > 0xffffffffu, "full-width pointer fixture did not exceed 32 bits");
    require(guarded.before == 0x123456789abcdef0 && guarded.after == 0xfedcba9876543210,
            "texture initializer overwrote neighboring object");
    GXTexRegion region; GXInitTexCacheRegion(&region, GX_FALSE, 0x10000, GX_TEXCACHE_128K, 0x90000, GX_TEXCACHE_NONE);
    const GXTexRegion immutable_region = region;
    const auto before = object; const auto region_before = immutable_region;
    for (unsigned map = 0; map < 8; ++map) {
        GXLoadTexObjPreLoaded(&object, &immutable_region, static_cast<GXTexMapID>(map));
        require(context.finish(), "staged texture load decoded");
        const auto base = (map < 4 ? 0x80 : 0xa0) + map%4;
        require(context.state().bp(base+20) == (source.token()+32)/32, "image token/RID mapping changed");
        require(context.state().bp(base+12) == (region.image1 & 0xffffff) &&
                context.state().bp(base+16) == (region.image2 & 0xffffff), "cache region words changed");
    }
    require(!std::memcmp(&object, &before, sizeof(object)) && !std::memcmp(&immutable_region, &region_before, sizeof(region)),
            "load mutated const texture or region");
    require(context.finish() && sink.words.size() == 48, "map loads failed or emitted extra commands");
}
// Scene setup builds texture objects on a loading thread, as WarpPod does for its JUTTextures.
void loading_thread_objects() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<std::uint8_t, 64> image{}; int user = 7;
    auto source = context.register_source(image.data(), image.size(), SourceEncoding::canonical_big_endian);
    GXTexObj object{}; GXTexRegion region{};
    std::thread([&] {
        object = native_gx_c_texture(image.data() + 32, &user);
        GXInitTexCacheRegion(&region, GX_FALSE, 0x10000, GX_TEXCACHE_128K, 0x90000, GX_TEXCACHE_NONE);
    }).join();
    void* pointer = nullptr; u16 width, height; GXTexFmt format; GXTexWrapMode s, t; GXBool mip;
    GXGetTexObjAll(&object, &pointer, &width, &height, &format, &s, &t, &mip);
    require(pointer == image.data() + 32 && width == 8 && height == 4 && format == GX_TF_I8 &&
            native_gx_c_texture_user(&object) == &user, "loading-thread texture object resolves its image");
    GXLoadTexObjPreLoaded(&object, &region, GX_TEXMAP0);
    require(context.finish() && context.state().bp(0x94) == (source.token() + 32) / 32, "owner loads a loading-thread object");
    // Scene initialization allocates render-target texture storage on its loading thread.
    alignas(32) std::array<std::uint8_t, 64> target{};
    NativeSource storage;
    std::thread([&] { storage = register_bound_texture_storage(target.data(), target.size()); }).join();
    require(storage && context.error() == NativeError::none && context.canonical_address(target.data(), 32) == storage.token(),
            "loading-thread texture storage registers on the owner's context");
    // Objects created there (fur layers, flags) register their vertex data the same way.
    std::array<float, 8> positions{};
    NativeSource vertices;
    std::thread([&] { vertices = register_bound_source(positions.data(), sizeof positions, SourceEncoding::native_f32); }).join();
    require(vertices && context.error() == NativeError::none, "loading-thread vertex source registers on the owner's context");
    std::array<std::uint8_t, 64> unregistered{};
    std::thread([&] { native_gx_c_texture(unregistered.data(), &user); }).join();
    require(context.error() == NativeError::missing_source, "loading-thread lookup failures latch on the context");
}
void samplers_and_mips() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<std::uint8_t, 160> image{};
    std::fill(image.begin(), image.begin()+64, 0x11); std::fill(image.begin()+64, image.begin()+96, 0x22);
    std::fill(image.begin()+96, image.begin()+128, 0x33); std::fill(image.begin()+128, image.end(), 0x44);
    auto source = context.register_source(image.data(), image.size(), SourceEncoding::canonical_big_endian);
    const std::array<unsigned, 6> filters{0,4,1,5,2,6};
    for (unsigned filter = 0; filter < 6; ++filter) for (unsigned mag = 0; mag < 2; ++mag) for (unsigned aniso = 0; aniso < 3; ++aniso) {
        GXTexObj object; GXInitTexObj(&object, image.data(), 8, 8, GX_TF_I8, GX_MIRROR, GX_REPEAT, GX_TRUE);
        GXInitTexObjLOD(&object, static_cast<GXTexFilter>(filter), static_cast<GXTexFilter>(mag),
                       0.5f, 2.25f, -1.25f, GX_TRUE, GX_TRUE, static_cast<GXAnisotropy>(aniso));
        GXTexFilter got_min, got_mag; f32 min, max, bias; GXBool clamp, edge; GXAnisotropy got_aniso;
        GXGetTexObjLODAll(&object, &got_min, &got_mag, &min, &max, &bias, &clamp, &edge, &got_aniso);
        require(got_min == filter && got_mag == mag && min == .5f && max == 2.25f && bias == -1.25f &&
                clamp && edge && got_aniso == aniso, "actual LOD getter lost sampler state");
        GXLoadTexObj(&object, GX_TEXMAP0);
        const auto result = capture_texture(context.state(), 0, context);
        require(bool(result), "actual texture sampler failed capture");
        const auto& sampler = result.snapshot->descriptor().sampler;
        require(static_cast<unsigned>(sampler.min_filter) == filters[filter] && sampler.linear_magnification == bool(mag) &&
                sampler.min_lod_sixteenths == 8 && sampler.max_lod_sixteenths == 36 && sampler.lod_bias_thirtyseconds == -40 &&
                sampler.anisotropy == (1u << aniso) && sampler.bias_clamp && sampler.edge_lod &&
                sampler.wrap_s == TextureWrap::mirror && sampler.wrap_t == TextureWrap::repeat, "sampler BP state changed");
        require(result.snapshot->levels().size() == (filter < 2 ? 1u : 4u), "mip filter lost levels");
        for (unsigned i = 0; i < result.snapshot->levels().size(); ++i)
            require(result.snapshot->levels()[i].rgba[0] == (i+1)*0x11, "mip bytes decoded from wrong offset");
    }
    GXTexObj object; GXInitTexObj(&object, image.data(), 8, 8, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&object, GX_LINEAR, GX_NEAR, -2, 30, -5, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXLoadTexObj(&object, GX_TEXMAP0);
    const auto result = capture_texture(context.state(), 0, context);
    require(result && result.snapshot->descriptor().sampler.max_lod_sixteenths == 160 &&
            result.snapshot->descriptor().sampler.lod_bias_thirtyseconds == -128 &&
            !result.snapshot->descriptor().sampler.edge_lod, "SDK finite LOD clamps or edge flag changed");
    require(context.finish(), "sampler stream failed");
}
void formats_and_snapshots() {
    const std::array<unsigned, 27> formats{GX_TF_I4,GX_TF_I8,GX_TF_IA4,GX_TF_IA8,GX_TF_RGB565,GX_TF_RGB5A3,GX_TF_RGBA8,GX_TF_CMPR,
        GX_TF_C4,GX_TF_C8,GX_TF_C14X2,GX_TF_Z8,GX_TF_Z16,GX_TF_Z24X8,GX_CTF_R4,GX_CTF_RA4,GX_CTF_RA8,GX_CTF_A8,
        GX_CTF_R8,GX_CTF_G8,GX_CTF_B8,GX_CTF_RG8,GX_CTF_GB8,GX_CTF_Z4,GX_CTF_Z8M,GX_CTF_Z8L,GX_CTF_Z16L};
    for (auto format : formats) {
        Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
        std::vector<std::uint8_t> image(GXGetTexBufferSize(8,8,format,GX_TRUE,255), 0);
        auto source = context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object; GXInitTexObj(&object,image.data(),8,8,static_cast<GXTexFmt>(format),GX_CLAMP,GX_CLAMP,GX_TRUE);
        GXLoadTexObj(&object,GX_TEXMAP7);
        require(context.finish() && GXGetTexObjFmt(&object) == format && ((context.state().bp(0xab)>>20)&15) == (format&15),
                "source-supported texture format dropped or changed");
        if (format == GX_TF_CMPR) require(capture_texture(context.state(),7,context).error == TextureError::unsupported_cmpr_model,
                                        "SDK integration silently chose CMPR precision");
    }
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<std::uint8_t,32> image{}; image.fill(0x31);
    auto source = context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
    GXTexObj object; GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);
    // Draws read texture memory when decoded, as the GPU does; decode before rewriting it.
    GXLoadTexObj(&object,GX_TEXMAP0); point(); require(context.finish(), "first draw decoded"); image.fill(0x82); point();
    require(context.finish() && sink.textures.size() == 2 && sink.textures[0]->levels()[0].rgba[0] == 0x31 &&
            sink.textures[1]->levels()[0].rgba[0] == 0x82, "draw snapshots did not own same-frame texture bytes");
    source.reset(); point(); context.finish();
    require(context.error() == NativeError::decoder_failure && sink.textures.size() == 2, "stale texture drew after owner release");
}
void palettes() {
    for (auto format : {GX_TF_C4,GX_TF_C8,GX_TF_C14X2}) for (auto palette_format : {GX_TL_IA8,GX_TL_RGB565,GX_TL_RGB5A3}) {
        Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
        std::vector<std::uint8_t> image(GXGetTexBufferSize(8,8,format,GX_FALSE,1));
        std::vector<std::uint8_t> palette(32768); palette[0]=0xff; palette[1]=0xff;
        auto pixels=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        auto colors=context.register_source(palette.data(),palette.size(),SourceEncoding::canonical_big_endian);
        GXInitTlutRegion(&callback_palette,0x80000,GX_TLUT_16K); GXSetTlutRegionCallback(palette_callback);
        GXTlutObj initialized; GXInitTlutObj(&initialized,palette.data(),palette_format,16384);
        const auto object=initialized; const auto original=object;
        GXLoadTlut(&object,0x12345678);
        require(!std::memcmp(&object,&original,sizeof(object)),"palette load mutated const object");
        GXTexObj texture; GXInitTexObjCI(&texture,image.data(),8,8,format,GX_CLAMP,GX_CLAMP,GX_FALSE,0x12345678);
        require(GXGetTexObjTlut(&texture)==0x12345678,"palette name lost");
        GXLoadTexObj(&texture,GX_TEXMAP0); point();
        require(context.finish(),"TLUT load decoded before its source changes");
        palette[0]=0; palette[1]=0; point(); GXLoadTlut(&object,0x12345678); point();
        require(context.finish() && sink.textures.size()==3,"CI stream failed");
        require(sink.textures[0]->levels()[0].rgba[0]==255 && sink.textures[1]->levels()[0].rgba[0]==255 &&
                sink.textures[2]->levels()[0].rgba[0]==0,"palette source changed before load or snapshot changed after load");
        require(sink.textures[0]->palette()[0].generation != sink.textures[2]->palette()[0].generation,"palette generation did not change");
    }
}
void callbacks_and_recording() {
    Sink sink; NativeGx context(sink); std::array<std::uint8_t,32> image{}; int user=1;
    auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
    GXTexObj object{}; GXTexRegionCallback default_callback=nullptr;
    {
        NativeGxBinding binding(context); object=native_gx_c_texture(image.data(),&user);
        GXInitTexCacheRegion(&callback_region,GX_FALSE,0x10000,GX_TEXCACHE_32K,0x90000,GX_TEXCACHE_32K);
        default_callback=GXSetTexRegionCallback(read_callback); callback_count=0;
        GXLoadTexObj(&object,GX_TEXMAP0);
        require(callback_count==1 && context.error()==NativeError::none,"custom callback failed");
        GXSetTexRegionCallback(default_callback);
        const auto region=__GXData->TexRegions0[0]; const auto state=context.state().revision();
        std::array<std::uint8_t,128> list{}; GXBeginDisplayList(list.data(),list.size());
        GXSetTexRegionCallback(read_callback);
        GXInitTexCacheRegion(&__GXData->TexRegions0[0],GX_FALSE,0x20000,GX_TEXCACHE_128K,0xa0000,GX_TEXCACHE_128K);
        GXLoadTexObj(&object,GX_TEXMAP1); const auto length=GXEndDisplayList();
        require(length && context.state().revision()==state && __GXData->texRegionCallback==default_callback &&
                !std::memcmp(&region,&__GXData->TexRegions0[0],sizeof(region)),"display-list context did not restore texture callbacks/regions");
        const auto calls=callback_count; GXCallDisplayList(list.data(),length);
        require(context.finish() && callback_count==calls && context.state().bp(0x95)==source.token()/32,"recorded texture replay reran callback or lost address");
    }
    { NativeGxBinding binding(context);
      require(__GXData->texRegionCallback==default_callback && context.finish(),"rebinding lost initialized texture context"); }
}
void automatic_su_state() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<std::uint8_t,32> image{}; auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
    GXTexObj object; GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_REPEAT,GX_CLAMP,GX_FALSE);
    // Fixture seeds only the TEV routing cache; its SDK setters belong to the next stage.
    __GXData->genMode=0; __GXData->texmapId[0]=0; __GXData->tevTcEnab=1; __GXData->tref[0]=2<<3;
    __GXData->suTs0[2]|=1u<<17; __GXData->suTs1[2]|=1u<<17;
    GXLoadTexObj(&object,GX_TEXMAP0); GXFlush();
    require(context.finish() && context.state().bp(0x34)==(7|(1u<<16)|(1u<<17)) &&
            context.state().bp(0x35)==(3|(1u<<17)) && !__GXData->dirtyState,"dirty1 lost SU dimensions, repeat bias or cylindrical flags");
    GXSetTexCoordScaleManually(GX_TEXCOORD2,GX_TRUE,12,13); GXLoadTexObj(&object,GX_TEXMAP0); GXFlush();
    require((context.state().bp(0x34)&65535)==11 && (context.state().bp(0x35)&65535)==12,"automatic scale overwrote manual scale");
    GXSetTexCoordScaleManually(GX_TEXCOORD2,GX_FALSE,0,0); GXLoadTexObj(&object,GX_TEXMAP0); GXFlush();
    require(context.finish() && (context.state().bp(0x34)&65535)==7,"disabling manual scale failed");
}
void boundaries() {
    auto run=[](auto operation,NativeError expected) {
        Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
        operation(context,sink); require(context.error()==expected,"texture boundary returned wrong failure");
    };
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); context.forgive_bad_sources();
      std::array<u8,160> image{}; GXTexObj object;
      auto source=context.register_source(image.data(),160,SourceEncoding::canonical_big_endian);
      GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);
      source.reset();GXLoadTexObj(&object,GX_TEXMAP0);
      require(context.error()==NativeError::none&&sink.words.empty(),"forgiving context skips a stale texture load"); }
    run([](NativeGx&,Sink&){ std::array<u8,32> image{}; GXTexObj object; GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE); },NativeError::missing_source);
    for (unsigned kind=0; kind<4; ++kind) run([kind](NativeGx& context,Sink& sink){
        std::array<u8,160> image{}; GXTexObj object;
        auto source=context.register_source(image.data(),kind==0?31:160,kind==1?SourceEncoding::native_u16:SourceEncoding::canonical_big_endian);
        GXInitTexObj(&object,image.data()+(kind==2?1:0),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);
        if(kind==3){source.reset();GXLoadTexObj(&object,GX_TEXMAP0);}
        require(sink.words.empty(),"invalid source emitted state");
    },kind==1?NativeError::wrong_encoding:kind==3?NativeError::missing_source:NativeError::invalid_source);
    run([](NativeGx& context,Sink& sink){ std::array<u8,96> image{}; auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object;GXInitTexObj(&object,image.data(),8,8,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_TRUE);GXLoadTexObj(&object,GX_TEXMAP0);
        require(sink.words.empty(),"short mip source emitted state"); },NativeError::missing_source);
    run([](NativeGx& context,Sink&){ std::array<u8,64> image{};auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object;GXInitTexObj(&object,image.data(),8,8,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_TRUE);
        GXInitTexObjLOD(&object,GX_LIN_MIP_LIN,GX_LINEAR,0,0,0,GX_FALSE,GX_TRUE,GX_ANISO_1);GXLoadTexObj(&object,GX_TEXMAP0); },NativeError::none);
    run([](NativeGx& context,Sink& sink){ std::array<u8,32> colors{};auto source=context.register_source(colors.data(),colors.size(),SourceEncoding::canonical_big_endian);
        GXTlutObj object;GXInitTlutObj(&object,colors.data(),GX_TL_IA8,16);GXLoadTlut(&object,0); require(sink.words.empty(),"short actual palette transfer emitted state"); },NativeError::missing_source);
    run([](NativeGx& context,Sink&){ std::array<u8,32> image{};auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object;GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);GXTexRegion region;
        GXInitTexPreLoadRegion(&region,0,32,0x80000,32);GXLoadTexObjPreLoaded(&object,&region,GX_TEXMAP0); },NativeError::unsupported_state);
    run([](NativeGx& context,Sink&){ std::array<u8,32> image{};auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object;GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);
        GXInitTexObjLOD(&object,GX_LINEAR,GX_LINEAR,0,0,std::numeric_limits<float>::quiet_NaN(),GX_FALSE,GX_FALSE,GX_ANISO_1);
        GXSetMisc(GX_MT_ABORT_WAIT_COPYOUT,0); },NativeError::invalid_source);
    run([](NativeGx& context,Sink&){ std::array<u8,32> image{};auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object;GXInitTexObj(&object,image.data(),0,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE); },NativeError::invalid_source);
    for(auto callback:{write_callback,throw_callback,expire_callback}) run([callback](NativeGx& context,Sink& sink){
        std::array<u8,32> image{};int user=1;auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        callback_source=&source;auto object=native_gx_c_texture(image.data(),&user);GXSetTexRegionCallback(callback);GXLoadTexObj(&object,GX_TEXMAP0);
        require(object.userData==&user && sink.words.empty(),"callback mutated object or emitted state after failure");
    },callback==throw_callback?NativeError::processing_exception:NativeError::reentrant_call);
    run([](NativeGx& context,Sink&){ std::array<u8,32> image{};auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
        GXTexObj object;GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);GXSetTexRegionCallback(nullptr);GXLoadTexObj(&object,GX_TEXMAP0); },NativeError::invalid_source);
    // A token past the 24-bit BP image address: a live 512 MiB source, an address reservation
    // that is never read, puts the next registration beyond it.
    {
        constexpr std::size_t span=0x20000000;
        void* reservation=mmap(nullptr,span,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
        require(reservation!=MAP_FAILED,"token boundary address reservation");
        {
            Sink sink; NativeLimits limits; limits.max_source_bytes=span+64; NativeGx context(sink,limits); NativeGxBinding binding(context);
            auto large=context.register_source(reservation,span,SourceEncoding::canonical_big_endian);
            std::array<u8,32> image{};auto source=context.register_source(image.data(),image.size(),SourceEncoding::canonical_big_endian);
            require(large && source.token()>=0x20000000,"high BP token fixture failed");
            GXTexObj object;GXInitTexObj(&object,image.data(),8,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);
            require(context.error()==NativeError::invalid_source,"texture boundary returned wrong failure");
        }
        munmap(reservation,span);
    }
}
}
int main() {
    try { abi_copies_and_getters(); loading_thread_objects(); samplers_and_mips(); formats_and_snapshots(); palettes(); callbacks_and_recording(); automatic_su_state(); boundaries();
        std::cout << "native GX texture SDK tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
