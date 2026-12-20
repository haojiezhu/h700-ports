#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/vertex.hpp"
#include "revolution/gx.h"
#include "revolution/gx/GXRegs.h"
#undef gx

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace galaxy::gx;

using namespace starlet::gx;
extern "C" void native_gx_c_draw(float);
extern "C" void native_gx_c_bp(u32);
extern "C" void native_gx_c_signed_writers(void);

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Sink : CommandSink {
    std::vector<std::shared_ptr<const VertexSnapshot>> draws;
    std::vector<std::uint32_t> events;
    std::function<void()> on_draw, on_bp;
    bool reject = false;
    bool draw(const State& state, const Draw& draw, MemoryReader& memory) override {
        const auto result = capture_vertices(state, draw, memory);
        if (!result) return false;
        draws.push_back(result.snapshot);
        events.push_back(0x10000000u | draw.vertex_count);
        if (on_draw) on_draw();
        return !reject;
    }
    bool bp_write(const State&, std::uint8_t address, std::uint32_t value) override {
        events.push_back((std::uint32_t{address} << 24) | value);if(on_bp)on_bp(); return !reject;
    }
    bool invalidate_vertices() override { events.push_back(0x48000000); return !reject; }
};
void direct() {
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
}
void indexed() {
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX8);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
}
void index_point(std::uint8_t index) {
    GXBegin(GX_POINTS, GX_VTXFMT0, 1); GXPosition1x8(index); GXEnd();
}
float x(const Sink& sink, std::size_t index) { return sink.draws.at(index)->vertices().at(0).position[0]; }
void append32(std::vector<std::uint8_t>& list, std::uint32_t word) {
    list.push_back(word >> 24); list.push_back(word >> 16); list.push_back(word >> 8); list.push_back(word);
}
std::vector<std::uint8_t> bp_list(std::uint32_t value) {
    std::vector<std::uint8_t> bytes{0x61}; append32(bytes, value); return bytes;
}
void shared_sources() {
    Sink sink; NativeLimits limits; limits.token_end = 128;
    NativeGx context(sink, limits); NativeGxBinding binding(context);
    std::array<u8,32> bytes{};
    auto first = context.share_source(bytes.data(), bytes.size(), SourceEncoding::canonical_big_endian);
    require(bool(first), "initial shared registration"); const auto token = first->token();
    const auto generation = context.source_generation(bytes.data());
    for (unsigned repeat=0;repeat<2000;++repeat) {
        auto next = share_bound_source(bytes.data(), bytes.size(), SourceEncoding::canonical_big_endian);
        require(next == first && next->token() == token && context.source_count() == 1, "live shared resource consumes one token");
    }
    auto second = first; first.reset();
    require(context.source_count() == 1, "shared resource survives one owner");
    second.reset(); require(context.source_count() == 0, "last shared owner releases registry and weak cache");
    std::array<u8,1> output{}; require(!context.copy(token,output.data(),1), "retired shared token unreadable");
    auto replacement = context.share_source(bytes.data(), bytes.size(), SourceEncoding::canonical_big_endian);
    require(replacement && context.source_generation(bytes.data()) != generation,
            "a replacement registration starts a new source generation");
    auto prefix = context.share_source(bytes.data(), 16, SourceEncoding::canonical_big_endian);
    require(prefix == replacement && context.source_count() == 1, "a covered prefix shares the registration");
    prefix.reset(); replacement.reset();
    require(context.source_count() == 0 && context.error() == NativeError::none, "shared teardown preserves context");
    auto narrow = context.share_source(bytes.data(), 16, SourceEncoding::canonical_big_endian);
    require(!context.share_source(bytes.data(), bytes.size(), SourceEncoding::canonical_big_endian) &&
            context.error() == NativeError::overlapping_source, "a request beyond the shared extent is rejected");
}
void actual_sdk_and_inline_writers() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    direct();
    native_gx_c_bp(0x41001234);
    native_gx_c_draw(1.25f);
    native_gx_c_bp(0x41005678);
    GXInvalidateVtxCache();
    require(context.finish(), "actual SDK C/inline stream failed");
    require(x(sink, 0) == 1.25f, "native float writer changed value");
    require(sink.events == std::vector<std::uint32_t>{0x41001234,0x10000001,0x41005678,0x48000000}, "command order changed");
    require((context.state().cp(0x50) & (3u << 9)) == (1u << 9), "actual SDK VCD bit setter is ineffective");
    require((context.state().cp(0x70) & 15u) == 9, "actual SDK VAT bit setter is ineffective");
}
void typed_arrays_and_lifetimes() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<float, 6> positions{2.5f,3,4, 5.5f,6,7};
    auto source = context.register_source(positions.data(), sizeof(positions), SourceEncoding::native_f32);
    require(bool(source), "native array registration failed");
    require(source.token() != static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(positions.data())), "native pointer used as token");
    require(!context.array_view(source.token()).bytes.data,"array view unavailable outside a draw callback");
    bool saw_view=false;
    sink.on_draw=[&]{const auto view=context.array_view(source.token());saw_view=view.bytes.data==reinterpret_cast<const std::uint8_t*>(positions.data())&&view.bytes.size==sizeof(positions)&&view.native_unit==4;};
    indexed(); GXSetArray(GX_VA_POS, positions.data(), 12); index_point(1);
    require(context.finish(), "staged indexed draw decoded");
    require(saw_view&&!context.array_view(source.token()).bytes.data,"typed view is scoped to the synchronous draw");
    sink.on_draw={};
    positions[3] = 9.5f;
    index_point(1);
    GXSetArray(GX_VA_POS, positions.data()+3, 12); index_point(0);
    require(context.finish() && x(sink, 0) == 5.5f && x(sink, 1) == 9.5f && x(sink, 2) == 9.5f,
            "native typed source/callback snapshots changed");
    require(context.source_count() == 1 && context.source_bytes() == sizeof(positions), "registration accounting wrong");
    std::uint8_t partial[4]{};
    require(context.copy(source.token()+1, partial, 4), "unaligned canonical copy rejected");
    require(partial[0] == 0x20 && partial[1] == 0 && partial[2] == 0 && partial[3] == 0x40, "native words not serialized to BE");
    require(!context.copy(source.token()+sizeof(positions)-1,partial,2), "source boundary ignored");
    require(!context.view(source.token(),sizeof(positions)).data,"native float bytes exposed as canonical");
    const auto stale=source.token(); source.reset();
    require(!context.copy(stale,partial,1) && context.source_count()==0, "expired source remained readable");
    index_point(0);
    require(!context.finish() && context.error() == NativeError::decoder_failure, "stale array did not fail decoder");
    require(sink.draws.size()==3, "stale array published draw");
}
void canonical_and_native_short_views() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    const std::array<std::uint8_t,12> canonical{0x40,0x20,0,0, 0x40,0x40,0,0, 0x40,0x80,0,0};
    auto bytes=context.register_source(canonical.data(),canonical.size(),SourceEncoding::canonical_big_endian);
    const auto span=context.view(bytes.token()+1,canonical.size()-1);
    require(span.data==canonical.data()+1 && span.size==canonical.size()-1,"canonical bounded span differs from original bytes");
    require(!context.view(bytes.token(),canonical.size()+1).data && !context.view(bytes.token()-1,1).data &&
            !context.view(bytes.token()+canonical.size(),1).data,"canonical view admitted unregistered bytes");
    indexed(); GXSetArray(GX_VA_POS,canonical.data(),12); index_point(0);
    require(context.finish() && x(sink,0)==2.5f,"canonical array was host-swapped");
    std::array<std::int16_t,3> shorts{-1234, 2345, -32768};
    auto words=context.register_source(shorts.data(),sizeof(shorts),SourceEncoding::native_u16);
    std::uint8_t result[6]{};
    require(context.copy(words.token(),result,sizeof(result)),"native shorts unreadable");
    const std::array<std::uint8_t,6> expected{0xfb,0x2e,0x09,0x29,0x80,0};
    require(std::equal(expected.begin(),expected.end(),result),"native shorts lost signed bits");
    require(!context.view(words.token(),sizeof(shorts)).data,"native shorts exposed without canonical conversion");
    std::array<std::uint8_t,32> mutable_image{};
    auto image=context.register_source(mutable_image.data(),mutable_image.size(),SourceEncoding::canonical_big_endian);
    mutable_image[7]=0xa9;
    require(context.view(image.token(),mutable_image.size()).data[7]==0xa9,"borrowed source ignored same-address mutation");
    const auto expired=image.token();image.reset();
    require(!context.view(expired,1).data,"retired canonical view remained available");

}
void typed_source_copy_spans() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    const std::array<std::uint32_t, 5> words{{0x80000000,0x7fc12345,0x12345678,0xffeeaa99,0x00000001}};
    const std::array<std::uint16_t, 5> shorts{{0x8000,0x7fff,0x1234,0xfeab,0x0001}};
    for (auto encoding : {SourceEncoding::native_u16,SourceEncoding::native_u32,SourceEncoding::native_f32}) {
        const bool half = encoding == SourceEncoding::native_u16;
        const auto bytes = half ? sizeof(shorts) : sizeof(words);
        auto lease = context.register_source(half ? static_cast<const void*>(shorts.data()) : words.data(),bytes,encoding);
        require(bool(lease),"typed span registration");
        std::vector<std::uint8_t> expected(bytes);
        for(std::size_t i=0;i<bytes;++i)
            expected[i]=static_cast<std::uint8_t>(half ? shorts[i/2] >> ((1-i%2)*8) : words[i/4] >> ((3-i%4)*8));
        for(std::size_t offset=0;offset<=bytes;++offset)for(std::size_t count=0;count<=bytes-offset;++count) {
            std::vector<std::uint8_t> output(count+2,0xa9);
            require(context.copy(lease.token()+offset,output.data()+1,count),"valid typed partial span");
            require(output.front()==0xa9 && output.back()==0xa9 &&
                std::equal(expected.begin()+offset,expected.begin()+offset+count,output.begin()+1),
                "aligned words, unaligned prefix/tail, signed zero and NaN payload preserve canonical bytes");
        }
    }
}
void display_recording_and_context() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    direct(); native_gx_c_draw(1);
    require(context.finish(),"staged commands decoded before recording");
    std::array<std::uint8_t,128> list{};
    const auto before=context.state().revision();
    const auto cache=__GXData->vcdLo;
    GXBeginDisplayList(list.data(),list.size());
    GXSetVtxDesc(GX_VA_POS,GX_INDEX8);
    GXBegin(GX_POINTS,GX_VTXFMT0,1); GXPosition1x8(0);
    const auto length=GXEndDisplayList();
    require(length && !(length%32),"recording missing bounded padding");
    require(context.state().revision()==before && sink.draws.size()==1,"recording executed commands");
    require(__GXData->vcdLo==cache && !__GXData->inDispList,"save-context failed");
    native_gx_c_draw(2);
    require(context.finish() && x(sink,1)==2,"recording changed immediate decoder state");
    std::array<float,3> values{7,8,9};
    auto source=context.register_source(values.data(),sizeof(values),SourceEncoding::native_f32);
    GXSetArray(GX_VA_POS,values.data(),12);
    GXCallDisplayList(list.data(),length);
    require(context.finish() && x(sink,2)==7,"recorded list did not execute through same decoder");
    require(context.source_count()==1,"direct borrowed list leaked source registration");
}
void recording_without_save_and_signed_writers() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    direct(); GXSetMisc(GX_MT_DL_SAVE_CONTEXT,0);
    std::array<std::uint8_t,128> list{};
    GXBeginDisplayList(list.data(),list.size());
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_S8,0);
    GXSetVtxDesc(GX_VA_TEX0,GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_TEX0,GX_TEX_ST,GX_S16,0);
    GXSetVtxDesc(GX_VA_CLR0,GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_CLR0,GX_CLR_RGBA,GX_RGBA8,0);
    // Observe the writer bytes independently of vertex-order interpretation.
    native_gx_c_signed_writers();
    const auto size=GXEndDisplayList();
    require(size==64,"signed writer recording has wrong size");
    const std::array<std::uint8_t,11> expected{255,2,253,0xfb,0x2e,0x09,0x29,1,2,3,4};
    require(std::equal(expected.begin(),expected.end(),list.begin()),"C signed or color writers altered bytes");
    require((__GXData->vatA[0]&15)==3 && __GXData->dirtyState==0,"save-context off discarded cache state");
}
void end_flush_and_recording_policy() {
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      std::array<std::uint8_t,34> empty; empty.fill(0xab);
      GXBeginDisplayList(empty.data()+1,32);
      require(GXEndDisplayList()==32 && context.error()==NativeError::none &&
              std::all_of(empty.begin()+1,empty.end()-1,[](std::uint8_t value){return value==0;}) &&
              empty.front()==0xab && empty.back()==0xab,"empty recording did not publish a bounded NOP list");
      GXCallDisplayList(empty.data()+1,32);
      require(context.finish() && sink.events.empty(),"empty list playback changed state"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct(); GXFlush();
      const auto old_vcd=__GXData->vcdLo;
      std::array<std::uint8_t,96> list{};
      GXBeginDisplayList(list.data(),list.size()); GXSetVtxDesc(GX_VA_POS,GX_INDEX8);
      const auto length=GXEndDisplayList();
      require(length==32 && __GXData->vcdLo==old_vcd && (context.state().cp(0x50)&0x600)==0x200,
              "state-only recording changed immediate cache or decoder");
      GXCallDisplayList(list.data(),length);
      require(context.finish() && (context.state().cp(0x50)&0x600)==0x400,
              "GXEndDisplayList omitted pending VCD state"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct(); GXFlush();
      std::array<std::uint8_t,16> list{};
      GXBeginDisplayList(list.data(),list.size()); GXSetVtxDesc(GX_VA_POS,GX_INDEX8);
      require(GXEndDisplayList()==0 && context.error()==NativeError::recording_overflow && !context.recording() && !__GXData->inDispList,
              "end-time dirty flush overflow failed to restore recording state"); }
    for (const auto initial : {0u,1u}) {
      Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct(); GXFlush();
      GXSetMisc(GX_MT_DL_SAVE_CONTEXT,initial);
      std::array<std::uint8_t,64> list{}; GXBeginDisplayList(list.data(),list.size());
      GXSetMisc(GX_MT_DL_SAVE_CONTEXT,!initial);
      require(context.error()==NativeError::unsupported_state && __GXData->dlSaveContext==initial,
              "mid-recording save policy changed");
      require(GXEndDisplayList()==0 && !context.recording() && !__GXData->inDispList && __GXData->dlSaveContext==initial,
              "rejected save-policy change did not restore recording state");
    }
}
void nested_lists_and_borrow_snapshot() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    auto inner=bp_list(0x41000011);
    auto source=context.register_source(inner.data(),inner.size(),SourceEncoding::canonical_big_endian);
    std::array<std::uint8_t,64> outer{};
    GXBeginDisplayList(outer.data(),outer.size());
    native_gx_c_bp(0x41000010);
    GXCallDisplayList(inner.data(),inner.size());
    native_gx_c_bp(0x41000012);
    const auto count=GXEndDisplayList();
    require(count==32 && sink.events.empty(),"nested recording executed early");
    GXCallDisplayList(outer.data(),count);
    require(context.finish() && sink.events==std::vector<std::uint32_t>{0x41000010,0x41000011,0x41000012},"nested order wrong");
    source.reset();
    GXCallDisplayList(outer.data(),count);
    require(context.error()==NativeError::decoder_failure,"expired nested-list source aliased new memory");
}
void immediate_list_snapshot() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    direct(); native_gx_c_draw(1);
    std::array<std::uint8_t,64> list{};
    GXBeginDisplayList(list.data(),list.size()); native_gx_c_draw(2); native_gx_c_draw(3);
    const auto count=GXEndDisplayList();
    sink.on_draw=[&] { std::fill(list.begin(),list.end(),0xff); };
    GXCallDisplayList(list.data(),count);
    require(context.finish() && x(sink,1)==2 && x(sink,2)==3,"direct list bytes were not snapshotted");
}
void array_address_cache() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    std::array<float, 8> values{};
    auto first = context.register_source(values.data(), 16, SourceEncoding::native_f32);
    auto other = context.register_source(values.data() + 4, 16, SourceEncoding::native_f32);
    require(context.array_address(0, values.data() + 1) == first.token() + 4, "array address inside a source");
    require(context.array_address(0, values.data() + 1) == first.token() + 4, "repeated array address");
    require(context.array_address(0, values.data() + 5) == other.token() + 4, "array address moving to another source");
    first.reset();
    auto replaced = context.register_source(values.data(), 12, SourceEncoding::native_f32);
    require(replaced && context.array_address(1, values.data()) == replaced.token(), "address after re-registration");
    require(context.array_address(0, values.data() + 1) == replaced.token() + 4, "attribute address after re-registration");
    replaced.reset();
    require(context.array_address(0, values.data() + 1) == 0 && context.error() == NativeError::missing_source,
            "a released region is not served from the cache");
}
void errors_and_bounds() {
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      std::array<float,3> values{};
      auto source=context.register_source(values.data(),sizeof(values),SourceEncoding::native_f32);
      auto overlap=context.register_source(values.data(),4,SourceEncoding::canonical_big_endian);
      require(!overlap && context.error()==NativeError::overlapping_source,"ambiguous memory representation accepted"); }
    { Sink sink; NativeLimits limits; limits.token_end=96; NativeGx context(sink,limits);
      std::array<std::uint8_t,64> values{};
      auto a=context.register_source(&values[0],1,SourceEncoding::canonical_big_endian);
      auto b=context.register_source(&values[1],1,SourceEncoding::canonical_big_endian);
      require(a && b && a.token()!=b.token(),"live sources share a token");
      const auto first=a.token(); const auto generation=context.source_generation(&values[0]); a.reset();
      auto c=context.register_source(&values[0],1,SourceEncoding::canonical_big_endian);
      require(c && c.token()==first && context.source_generation(&values[0])!=generation,"released token not reused with a new generation");
      { auto d=context.register_source(&values[2],1,SourceEncoding::canonical_big_endian);
        require(!d && context.error()==NativeError::token_exhausted,"token arena overcommitted"); } }
    { Sink sink; NativeLimits limits; limits.token_end=96; NativeGx context(sink,limits);
      std::array<std::uint8_t,64> values{};
      auto a=context.register_source(&values[0],1,SourceEncoding::canonical_big_endian);
      auto b=context.register_source(&values[1],1,SourceEncoding::canonical_big_endian);
      a.reset(); b.reset();
      auto whole=context.register_source(values.data(),values.size(),SourceEncoding::canonical_big_endian);
      require(whole && whole.token()==32 && context.error()==NativeError::none,"released neighbours not coalesced"); }
    { Sink sink; NativeLimits limits; limits.max_sources=1; NativeGx context(sink,limits);
      std::uint8_t a{},b{}; auto first=context.register_source(&a,1,SourceEncoding::canonical_big_endian);
      auto second=context.register_source(&b,1,SourceEncoding::canonical_big_endian);
      require(!second && context.error()==NativeError::source_limit,"live registration limit ignored"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      direct(); std::array<std::uint8_t,34> list; list.fill(0xab);
      GXBeginDisplayList(list.data()+1,32); native_gx_c_draw(1); native_gx_c_draw(2); native_gx_c_draw(3);
      require(GXEndDisplayList()==0 && context.error()==NativeError::recording_overflow,"recording overflow not latched");
      require(list.front()==0xab && list.back()==0xab && !__GXData->inDispList,"recording overflow escaped destination or restoration"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      direct(); std::array<std::uint8_t,30> list{}; GXBeginDisplayList(list.data(),list.size()); native_gx_c_draw(1);
      require(GXEndDisplayList()==0 && context.error()==NativeError::recording_overflow,"padding overflow not rejected"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      std::array<std::uint8_t,32> outer{}; auto inner=bp_list(0x41000022);
      GXBeginDisplayList(outer.data(),outer.size()); GXCallDisplayList(inner.data(),inner.size());
      require(GXEndDisplayList()==0 && context.error()==NativeError::missing_source,"recorded unowned reference accepted"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      direct(); __GXData->dirtyState |= 0x20; native_gx_c_draw(1);
      require(context.error()==NativeError::unsupported_state && sink.draws.empty(),"unsupported dirty state silently passed"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      direct(); GXBegin(GX_POINTS,GX_VTXFMT0,1);
      require(!context.finish() && context.decoder_status().error==Error::truncated_command,"truncated command accepted"); }
}
void list_budgets_and_empty_calls() {
    { Sink sink; NativeLimits limits; limits.token_end=64; NativeGx context(sink,limits); NativeGxBinding binding(context);
      const auto list=bp_list(0x41000001);
      for (unsigned i=0;i<100;++i) GXCallDisplayList(list.data(),list.size());
      GXCallDisplayList(nullptr,0);
      require(context.finish() && sink.events.size()==100 && context.source_count()==0,
              "direct list calls consumed persistent token space"); }
    { Sink sink; NativeLimits limits; limits.decoder.max_command_bytes=9; limits.decoder.max_expanded_bytes=13;
      NativeGx context(sink,limits); NativeGxBinding binding(context); const auto list=bp_list(0x41000001);
      GXCallDisplayList(list.data(),list.size());
      require(context.decoder_status().error==Error::work_limit && sink.events.empty(),
              "direct outer display-list bytes not charged before callbacks"); }
    { Sink sink; NativeLimits limits; limits.decoder.max_commands=1;
      NativeGx context(sink,limits); NativeGxBinding binding(context); const auto list=bp_list(0x41000001);
      GXCallDisplayList(list.data(),list.size());
      require(context.decoder_status().error==Error::work_limit && sink.events.empty(),
              "direct outer call not charged as a command"); }
    { Sink sink; NativeLimits limits; limits.decoder.max_display_list_depth=1;
      NativeGx context(sink,limits); NativeGxBinding binding(context); const auto inner=bp_list(0x41000001);
      auto region=context.register_source(inner.data(),inner.size(),SourceEncoding::canonical_big_endian);
      std::vector<std::uint8_t> outer{0x40}; append32(outer,region.token()); append32(outer,inner.size());
      GXCallDisplayList(outer.data(),outer.size());
      require(context.decoder_status().error==Error::display_list_depth && sink.events.empty(),
              "direct list outer nesting level not charged"); }
    { Sink sink; NativeLimits limits; limits.decoder.max_command_bytes=9; limits.decoder.max_expanded_bytes=22;
      NativeGx context(sink,limits); NativeGxBinding binding(context); const auto inner=bp_list(0x41000001);
      auto region=context.register_source(inner.data(),inner.size(),SourceEncoding::canonical_big_endian);
      std::vector<std::uint8_t> outer{0x40}; append32(outer,region.token()); append32(outer,inner.size());
      GXCallDisplayList(outer.data(),outer.size());
      require(context.decoder_status().error==Error::work_limit && sink.events.empty(),
              "direct plus nested list expansion budget not combined"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); const std::uint8_t truncated[]={0x61,0x41};
      GXCallDisplayList(truncated,sizeof(truncated));
      require(context.decoder_status().error==Error::truncated_command,"borrowed list fragment escaped submission boundary"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      const std::uint32_t native_list[2]={0,0};
      auto region=context.register_source(native_list,sizeof(native_list),SourceEncoding::native_u32);
      GXCallDisplayList(native_list,sizeof(native_list));
      require(context.error()==NativeError::wrong_encoding,"native words silently treated as canonical display list"); }
}
void source_palette_reload_and_binding() {
    Sink sink; NativeGx context(sink);
    std::array<std::uint8_t,32> palette{}; palette[0]=0x12; palette[1]=0x34;
    auto region=context.register_source(palette.data(),palette.size(),SourceEncoding::canonical_big_endian);
    {
      NativeGxBinding binding(context); direct(); native_gx_c_draw(1);
      native_gx_c_bp(0x64000000u|(region.token()>>5)); native_gx_c_bp(0x65000400);
      // TLUT loads read memory when decoded, like the GPU's own FIFO processing.
      require(context.finish(),"first TLUT load decoded");
      const State saved=context.state(); std::uint64_t before=0,after=0;
      require(saved.palette_generation(0,32,before),"first palette generation absent");
      palette[0]=0x56; palette[1]=0x78; native_gx_c_bp(0x65000400);
      require(context.finish(),"second TLUT load decoded");
      std::array<std::uint8_t,2> old{},now{};
      require(saved.read_palette(0,old.data(),old.size()) && context.state().read_palette(0,now.data(),now.size()),"palette read failed");
      require(old[0]==0x12 && old[1]==0x34 && now[0]==0x56 && now[1]==0x78 &&
              context.state().palette_generation(0,32,after) && before!=after,"same-address palette reload reused old bytes");
      bool rejected=false;
      try { NativeGxBinding nested(context); } catch(const std::logic_error&) { rejected=true; }
      require(rejected,"nested SDK binding permitted");
      bool other_thread_rejected=false;
      std::thread worker([&] {
          Sink other_sink; NativeGx other(other_sink);
          try { NativeGxBinding other_binding(other); }
          catch (const std::logic_error&) { other_thread_rejected=true; }
      });
      worker.join();
      require(other_thread_rejected,"another thread acquired the active SDK context");
    }
    { Sink other_sink; NativeGx other(other_sink); NativeGxBinding binding(other); indexed(); GXFlush(); }
    { NativeGxBinding binding(context); native_gx_c_draw(2); require(context.finish() && x(sink,1)==2,"context rebinding lost SDK cache"); }
}
void cache_only_entry_guards_and_first_error() {
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct(); GXFlush();
      const auto before=*__GXData;
      sink.on_draw=[] { GXSetVtxDesc(GX_VA_POS,GX_INDEX8); };
      native_gx_c_draw(1); context.finish();
      require(context.error()==NativeError::reentrant_call && __GXData->vcdLo==before.vcdLo &&
              __GXData->dirtyState==before.dirtyState,"cache-only GXAttr callback bypassed entry guard"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct(); GXFlush();
      sink.on_draw=[] { GXSetMisc(GX_MT_DL_SAVE_CONTEXT,0); };
      native_gx_c_draw(1); context.finish();
      require(context.error()==NativeError::reentrant_call && __GXData->dlSaveContext==1,
              "cache-only native SDK callback bypassed entry guard"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      galaxy_gx_write_u8(0xff); context.finish();
      require(context.error()==NativeError::decoder_failure && context.decoder_status().error==Error::unknown_opcode,
              "unknown opcode failure missing");
      GXSetMisc(GX_MT_ABORT_WAIT_COPYOUT,0);
      context.fail(NativeError::unsupported_state);
      require(context.error()==NativeError::decoder_failure && context.decoder_status().error==Error::unknown_opcode,
              "native error overwrote first decoder failure"); }
}
void native_address_index() {
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
      alignas(32) std::array<std::array<std::uint8_t,64>,128> storage{};
      std::vector<NativeSource> leases(storage.size());
      for(unsigned i=storage.size();i-->0;) leases[i]=context.register_source(storage[i].data(),storage[i].size(),SourceEncoding::canonical_big_endian);
      for(unsigned repeat=0;repeat<4;++repeat)for(unsigned i=0;i<storage.size();++i){
          require(context.array_address(0,storage[i].data()+5)==leases[i].token()+5,"native index finds an interior byte despite reverse token order");
          require(context.canonical_address(storage[i].data()+32,32)==leases[i].token()+32,"canonical index preserves interior alignment and extent");
          if(i+1<storage.size())require(context.array_address(0,storage[i].data()+64)==leases[i+1].token(),"adjacent native ranges select the correct source");
      }
      for(unsigned i=0;i<storage.size();i+=3){
          const auto previous=leases[i].token();const auto generation=context.source_generation(storage[i].data());
          leases[i].reset();std::uint8_t byte=0;
          require(!context.copy(previous,&byte,1),"retired token is unavailable");
          leases[i]=context.register_source(storage[i].data(),storage[i].size(),SourceEncoding::canonical_big_endian);
          require(leases[i]&&context.source_generation(storage[i].data())!=generation&&context.array_address(0,storage[i].data())==leases[i].token(),"same native address publishes only its new source");
      }
      require(context.error()==NativeError::none&&context.source_count()==storage.size(),"native index remains consistent after interior retire/rebind"); }
    // Thousands of index chunks grow the chunk table; releases in scattered order keep every
    // remaining region reachable and none of the released ones.
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
      constexpr unsigned count=3000;
      std::vector<std::uint8_t> pages(std::size_t{count+1}*4096);
      auto* first=pages.data()+((4096-(reinterpret_cast<std::uintptr_t>(pages.data())&4095))&4095);
      std::vector<NativeSource> leases;
      for(unsigned i=0;i<count;++i)leases.push_back(context.register_source(first+std::size_t{i}*4096+i%32,64,SourceEncoding::canonical_big_endian));
      std::vector<bool> live(count,true);bool consistent=true;
      for(unsigned step=0,at=0;step<count;++step,at=(at+1237)%count){
          leases[at].reset();live[at]=false;
          if(step%250==0)for(unsigned i=0;i<count;++i){
              auto* pointer=first+std::size_t{i}*4096+i%32+8;
              consistent=consistent&&(live[i]?context.array_address(0,pointer)==leases[i].token()+8:context.source_generation(pointer)==0);
          }
          if(!consistent)break;
      }
      require(consistent&&context.source_count()==0,"the chunk table keeps lookups exact through growth and scattered releases"); }
    // Regions far apart, regions sharing an index chunk, and writes inside one region or across two.
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
      std::vector<std::uint8_t> span((32u<<20)+8192);
      auto* first=span.data()+((4096-(reinterpret_cast<std::uintptr_t>(span.data())&4095))&4095);
      auto* second=first+(32u<<20);
      auto a=context.register_source(first,64,SourceEncoding::canonical_big_endian);
      auto b=context.register_source(second,64,SourceEncoding::canonical_big_endian);
      for(unsigned repeat=0;repeat<3;++repeat)
          require(context.array_address(0,first+8)==a.token()+8&&context.array_address(0,second+8)==b.token()+8,"aliasing pages keep their own regions");
      auto c=context.register_source(first+64,64,SourceEncoding::canonical_big_endian);
      const auto ga=context.source_generation(first),gc=context.source_generation(first+64);
      context.note_cpu_write(first+16,16);
      require(context.source_generation(first)!=ga&&context.source_generation(first+64)==gc,"a write inside one region advances only that region");
      const auto ga2=context.source_generation(first);
      context.note_cpu_write(first+48,32);
      require(context.source_generation(first)!=ga2&&context.source_generation(first+64)!=gc,"a write spanning two regions advances both");
      b.reset();
      require(context.array_address(0,first+8)==a.token()+8&&context.array_address(0,second+8)==0&&context.error()==NativeError::missing_source,"a released region leaves the table"); }
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
      std::vector<std::uint8_t> bytes(200000+64);
      auto* below=bytes.data();auto* large=below+64;
      auto low=context.register_source(below,64,SourceEncoding::canonical_big_endian);
      auto big=context.register_source(large,200000,SourceEncoding::canonical_big_endian);
      for(std::size_t offset:{std::size_t{0},std::size_t{70000},std::size_t{131072},std::size_t{199996}})
          require(context.array_address(0,large+offset)==big.token()+offset,"a region spanning chunks is found in each");
      const auto gl=context.source_generation(below),gb=context.source_generation(large);
      context.note_cpu_write(large+130000,8);
      require(context.source_generation(large)!=gb&&context.source_generation(below)==gl,"a write in a later chunk advances only its region");
      const auto gb2=context.source_generation(large);
      context.note_cpu_write(below,200000);
      require(context.source_generation(large)!=gb2&&context.source_generation(below)!=gl,"a write across chunks advances each region");
      big.reset();
      require(context.source_generation(large+131072)==0&&context.source_generation(below)!=0,"a released region leaves every chunk");
      auto again=context.register_source(large+65536,64,SourceEncoding::canonical_big_endian);
      require(again&&context.array_address(0,large+65536)==again.token(),"a released range can be registered again"); }
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);alignas(32)std::array<std::uint8_t,96> bytes{};
      auto low=context.register_source(bytes.data(),32,SourceEncoding::canonical_big_endian);
      auto high=context.register_source(bytes.data()+64,32,SourceEncoding::canonical_big_endian);
      auto middle=context.register_source(bytes.data()+32,32,SourceEncoding::canonical_big_endian);
      require(low&&high&&middle&&context.array_address(0,bytes.data()+63)==middle.token()+31&&context.array_address(0,bytes.data()+64)==high.token(),"gap insertion permits exact adjacency without overlap"); }
    for(unsigned start:{16u,48u}){
      Sink sink;NativeGx context(sink);NativeGxBinding binding(context);std::array<std::uint8_t,96> bytes{};
      auto lease=context.register_source(bytes.data()+32,32,SourceEncoding::canonical_big_endian);
      context.call_list(bytes.data(),32);require(context.finish(),"unregistered list touching a source boundary remains valid");
      context.call_list(bytes.data()+start,32);
      require(context.error()==NativeError::invalid_source,"partial prefix/suffix source overlap remains invalid");
    }
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);std::array<std::uint32_t,4> bytes{};
      auto lease=context.register_source(bytes.data(),sizeof(bytes),SourceEncoding::native_u32);
      context.call_list(bytes.data(),0);require(context.finish(),"empty list at a registered start preserves its original boundary behavior");
      context.call_list(reinterpret_cast<const std::uint8_t*>(bytes.data())+1,0);
      require(context.error()==NativeError::wrong_encoding,"empty list strictly inside typed storage preserves encoding validation"); }
}

void worker_source_retirement() {
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);GXFlush();
      std::uint8_t bytes=7;auto lease=context.register_source(&bytes,1,SourceEncoding::canonical_big_endian);
      sink.on_bp=[&]{std::thread worker([&]{lease.reset();});worker.join();};
      native_gx_c_bp(0x41000099);
      require(context.finish()&&context.source_count()==0,"worker retirement during unrelated commands is not owner reentry"); }
    for(unsigned trial=0;trial<16;++trial){
        struct CaptureSink:CommandSink{
            std::atomic<bool> begin{false},attempted{false},finished{false},stop{false};
            std::shared_ptr<const VertexSnapshot> captured;
            bool draw(const State& state,const Draw& command,MemoryReader& memory)override{
                const auto borrowed=memory.array_view(state.cp(0xa0));
                if(!borrowed.bytes.data||borrowed.bytes.size!=12||borrowed.native_unit!=4)return false;
                begin=true;while(!attempted.load())std::this_thread::yield();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                const auto result=capture_vertices(state,command,memory);
                if(!result||finished.load())return false;captured=result.snapshot;return true;
            }
            bool bp_write(const State&,std::uint8_t,std::uint32_t)override{return true;}
            bool invalidate_vertices()override{return true;}
        } sink;
        NativeGx context(sink);NativeGxBinding binding(context);indexed();
        const float expected=1.25f+trial;
        auto storage=std::make_unique<std::array<float,3>>(std::array<float,3>{{expected,2,3}});
        auto lease=context.register_source(storage->data(),sizeof(*storage),SourceEncoding::native_f32);
        const auto token=lease.token();GXSetArray(GX_VA_POS,storage->data(),12);
        std::thread worker([&,lease=std::move(lease),storage=std::move(storage)]()mutable{
            while(!sink.begin.load()&&!sink.stop.load())std::this_thread::yield();
            if(!sink.begin.load())return;sink.attempted=true;lease.reset();storage.reset();sink.finished=true;
        });
        index_point(0);const bool decoded=context.finish();sink.stop=true;worker.join();require(decoded,"staged draw decoded");
        require(context.finish()&&sink.finished&&sink.captured&&sink.captured->vertices()[0].position[0]==expected,
                "worker destruction preserves the source through synchronous owned capture");
        std::uint8_t byte=0;require(context.source_count()==0&&!context.copy(token,&byte,1),"retired worker token is unavailable");
    }
    { Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
      alignas(32)std::array<std::uint8_t,32> stable{};stable[0]=0x91;
      auto owner=context.share_source(stable.data(),stable.size(),SourceEncoding::canonical_big_endian);
      std::array<std::array<std::uint8_t,32>,128> others{};std::vector<NativeSource> leases;
      for(auto& item:others)leases.push_back(context.register_source(item.data(),item.size(),SourceEncoding::canonical_big_endian));
      std::atomic<bool> begin{false};std::thread worker([&]{while(!begin.load())std::this_thread::yield();for(auto& lease:leases){lease.reset();std::this_thread::yield();}});
      bool correct=true;begin=true;
      for(unsigned i=0;i<2048;++i){std::uint8_t byte=0;const auto view=context.view(owner->token(),1);
        correct=correct&&context.copy(owner->token(),&byte,1)&&byte==0x91&&view.data==stable.data()&&
            context.canonical_address(stable.data(),32)==owner->token()&&context.canonical_pointer(owner->token(),32)==stable.data()&&
            context.array_address(0,stable.data())==owner->token()&&context.share_source(stable.data(),32,SourceEncoding::canonical_big_endian)==owner;
        (void)context.source_count();(void)context.source_bytes();
      }
      worker.join();require(correct&&context.error()==NativeError::none&&context.source_count()==1,
              "concurrent retirement cannot race stable source lookup, shared cache or accounting"); }
}
void worker_decodes_in_order() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    const auto owner = std::this_thread::get_id();
    std::thread::id decoded{}, started{}, stopped{};
    sink.on_draw = [&] { decoded = std::this_thread::get_id(); };
    context.start_worker([&] { started = std::this_thread::get_id(); }, [&] { stopped = std::this_thread::get_id(); });
    direct();
    native_gx_c_bp(0x41001234);
    native_gx_c_draw(1.25f);
    native_gx_c_bp(0x41005678);
    std::thread::id posted{};
    context.post([&] { posted = std::this_thread::get_id(); });
    std::array<std::uint8_t,64> list{};
    GXBeginDisplayList(list.data(),list.size()); native_gx_c_draw(2); const auto count=GXEndDisplayList();
    GXCallDisplayList(list.data(),count);
    list.fill(0);
    native_gx_c_bp(0x41009abc);
    GXBeginDisplayList(list.data(),list.size()); native_gx_c_draw(4); const auto second=GXEndDisplayList();
    GXCallDisplayList(list.data(),second);
    require(context.state().bp(0x41) == 0x9abc, "state reads drain the worker");
    require(sink.events == std::vector<std::uint32_t>{0x41001234,0x10000001,0x41005678,0x10000001,0x41009abc,0x10000001},
            "worker changed command order");
    require(x(sink,0) == 1.25f && x(sink,1) == 2 && x(sink,2) == 4, "worker draws unregistered lists as called");
    require(decoded == started && posted == started && started != owner, "decode and posted calls run on the worker");
    bool thrown = false;
    try { context.run_sync([] { throw std::runtime_error("worker"); }); } catch (const std::runtime_error&) { thrown = true; }
    require(thrown && context.error() == NativeError::none, "synchronous worker calls rethrow on the owner");
    context.stop_worker();
    require(stopped == started, "stop runs on the worker");
    native_gx_c_draw(3);
    require(context.finish() && x(sink,3) == 3 && decoded == owner, "stopping restores inline decoding");
}
void worker_list_region_cache() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    context.start_worker([] {}, [] {});
    direct();
    // State reads drain the worker.
    auto drained=[&] { (void)context.state(); return context.error()==NativeError::none; };
    std::array<std::uint8_t,128> lists{};
    GXBeginDisplayList(lists.data(),64); native_gx_c_draw(1); const auto first=GXEndDisplayList();
    GXBeginDisplayList(lists.data()+64,64); native_gx_c_draw(2); const auto second=GXEndDisplayList();
    auto source=context.register_source(lists.data(),lists.size(),SourceEncoding::canonical_big_endian);
    GXCallDisplayList(lists.data(),first); GXCallDisplayList(lists.data()+64,second); GXCallDisplayList(lists.data(),first);
    require(drained() && x(sink,0)==1 && x(sink,1)==2 && x(sink,2)==1,
            "lists in one region called repeatedly");
    source.reset();
    lists.fill(0);
    GXBeginDisplayList(lists.data(),64); native_gx_c_draw(3); const auto third=GXEndDisplayList();
    GXCallDisplayList(lists.data(),third);
    require(drained() && x(sink,3)==3, "a released region's list is not called by its old token");
    auto again=context.register_source(lists.data(),64,SourceEncoding::canonical_big_endian);
    GXCallDisplayList(lists.data(),third); GXCallDisplayList(lists.data(),third);
    require(drained() && x(sink,4)==3 && x(sink,5)==3, "list in a re-registered region");
    again.reset();
    // Unregistered lists are copied when called; registered ones are read when decoded.
    std::array<std::uint8_t,64> loose{};
    GXBeginDisplayList(loose.data(),loose.size()); native_gx_c_draw(5); const auto fifth=GXEndDisplayList();
    GXCallDisplayList(loose.data(),fifth); GXCallDisplayList(loose.data(),fifth);
    require(drained() && x(sink,6)==5 && x(sink,7)==5, "unregistered list called repeatedly");
    auto late=context.register_source(loose.data(),loose.size(),SourceEncoding::canonical_big_endian);
    GXCallDisplayList(loose.data(),fifth);
    const std::array<std::uint8_t,4> five{0x40,0xa0,0,0};
    const auto value=std::search(loose.begin(),loose.end(),five.begin(),five.end());
    require(value!=loose.end(),"recorded position");
    (*value)=0x40; *(value+1)=0xc0;
    require(drained() && x(sink,8)==6, "a list registered after an unregistered call is called by token");
    late.reset();
    context.stop_worker();
}
void callbacks_latch_errors() {
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct();
      sink.on_draw=[] { throw std::runtime_error("callback"); };
      native_gx_c_draw(1); context.finish();
      require(context.error()==NativeError::processing_exception,"exception crossed C writer or did not latch");
      native_gx_c_draw(2); require(sink.draws.size()==1,"failed callback replayed"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct();
      sink.on_draw=[] { native_gx_c_bp(0x41000099); };
      std::array<std::uint8_t,64> list{};
      GXBeginDisplayList(list.data(),list.size()); native_gx_c_draw(1); native_gx_c_draw(2); const auto count=GXEndDisplayList();
      GXCallDisplayList(list.data(),count);
      require(context.error()==NativeError::reentrant_call && sink.draws.size()==1,"reentrant C writer failed to stop list"); }
    { Sink sink; NativeGx context(sink); NativeGxBinding binding(context); direct();
      std::uint8_t data=0; auto source=context.register_source(&data,1,SourceEncoding::canonical_big_endian);
      sink.on_draw=[&] { source.reset(); };
      native_gx_c_draw(1); context.finish();
      require(context.error()==NativeError::reentrant_call,"source registry mutation during callback accepted"); }
}
}
int main() {
    try {
        shared_sources(); actual_sdk_and_inline_writers(); typed_arrays_and_lifetimes(); canonical_and_native_short_views();
        typed_source_copy_spans(); display_recording_and_context(); recording_without_save_and_signed_writers(); end_flush_and_recording_policy();
        nested_lists_and_borrow_snapshot();
        immediate_list_snapshot(); array_address_cache(); errors_and_bounds(); list_budgets_and_empty_calls();
        source_palette_reload_and_binding(); cache_only_entry_guards_and_first_error(); native_address_index(); worker_source_retirement(); worker_decodes_in_order(); worker_list_region_cache(); callbacks_latch_errors();
        std::cout << "native GX SDK contracts passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
