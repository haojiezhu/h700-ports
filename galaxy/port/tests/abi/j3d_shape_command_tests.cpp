#include "compat/native_heap.hpp"
#include "compat/native_j3d_shape.hpp"
#include "starlet/gx/vertex.hpp"
#include <revolution/gx.h>
#include <JSystem/J3DGraphBase/J3DShapeDraw.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#undef gx
using namespace galaxy;
namespace {
void require(bool value, const char *why) {
    if (!value)
        throw std::runtime_error(why);
}
struct Sink : starlet::gx::CommandSink {
    bool draw(const starlet::gx::State &, const starlet::gx::Draw &, starlet::gx::MemoryReader &) override {
        throw std::runtime_error("unexpected shape test draw");
    }
    bool bp_write(const starlet::gx::State &, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
void array_rebinding() {
    struct PointSink : starlet::gx::CommandSink {
        starlet::gx::VertexResult last;
        bool draw(const starlet::gx::State& state,const starlet::gx::Draw& draw,starlet::gx::MemoryReader& memory) override {
            last=starlet::gx::capture_vertices(state,draw,memory);return bool(last);
        }
        bool bp_write(const starlet::gx::State&,std::uint8_t,std::uint32_t) override { return true; }
        bool invalidate_vertices() override { return true; }
    } sink;
    gx::NativeGx context(sink);gx::NativeGxBinding binding(context);
    const std::array<float,6> first{1,2,3,4,5,6},second{7,8,9,10,11,12};
    require(reinterpret_cast<std::uintptr_t>(second.data())>UINT32_MAX,"native array pointer retains host width");
    auto a=context.register_source(first.data(),sizeof(first),gx::SourceEncoding::native_f32);
    auto b=context.register_source(second.data(),sizeof(second),gx::SourceEncoding::native_f32);
    require(bool(a)&&bool(b),"registered actual array spans");
    GXSetArray(GX_VA_POS,first.data(),12);GXSetArray(GX_VA_NRM,first.data(),12);
    compat::load_j3d_array_base(GX_VA_POS,second.data());
    compat::load_j3d_array_base(GX_VA_NBT,second.data());
    GXFlush();require(context.finish(),"J3D base-only commands");
    require(context.state().cp(0xa0)==b.token() && context.state().cp(0xa1)==b.token() &&
        context.state().cp(0xb0)==12 && context.state().cp(0xb1)==12,"base tokens preserve strides and NBT aliases normals");
    compat::load_j3d_array_base(GX_VA_NRM,nullptr);
    GXClearVtxDesc();GXSetVtxDesc(GX_VA_POS,GX_INDEX16);GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    auto point=[&](u16 index=1){GXBegin(GX_POINTS,GX_VTXFMT0,1);GXCmd1u16(index);GXEnd();GXFlush();return context.finish();};
    require(point() && sink.last.snapshot && sink.last.snapshot->vertices()[0].position==std::array<float,3>{10,11,12},"actual indexed draw consumes rebound array and permits inactive null normal");
    require(context.state().cp(0xa1)==UINT32_MAX && context.error()==gx::NativeError::none,"unused null array has no invented registration");
    compat::load_j3d_array_base(GX_VA_POS,nullptr);
    require(!point(3) && sink.last.error==starlet::gx::VertexError::memory_read,"active null array remains an explicit read failure");
}
void rewrite() {
    constexpr unsigned stride = 5;
    unsigned vertices = 0;
    std::vector<std::uint8_t> input{0xa5}, expected;
    for (unsigned command : {0x80, 0x92, 0x98, 0xa0, 0xa8, 0xb0, 0xb8}) {
        unsigned count = command == 0x98 ? 257 : 3;
        for (auto v : {command, count >> 8, count & 255}) {
            input.push_back(v);
            expected.push_back(v);
        }
        for (unsigned i = 0; i < count; ++i) {
            const std::array<std::uint8_t, 5> vertex{std::uint8_t(3 * (i % 10)), std::uint8_t(i >> 8),
                                                     std::uint8_t(i), 0x12, 0x34};
            input.insert(input.end(), vertex.begin(), vertex.end());
            expected.push_back(vertex[0]);
            expected.push_back(30 + vertex[0]);
            expected.insert(expected.end(), vertex.begin() + 1, vertex.end());
        }
        vertices += count;
    }
    auto source_bytes = input.size() - 1;
    input.resize(input.size() + 32);
    input.push_back(0x5a);
    expected.resize((expected.size() + 31) & ~std::size_t{31});
    auto original = input;
    Sink sink;
    gx::NativeGx context(sink);
    gx::NativeGxBinding binding(context);
    {
        J3DShapeDraw shape(input.data() + 1, input.size() - 2);
        require(shape.countVertex(stride) == vertices, "canonical shape counts, including 257 vertices");
        shape.addTexMtxIndexInDL(stride, 1, 30);
        require(shape.getDisplayListSize() == expected.size(), "expanded shape alignment/size");
        require(!std::memcmp(shape.getDisplayList(), expected.data(), expected.size()),
                "shape expansion changed original attribute bytes/counts");
        require(input == original, "shape expansion mutated source/canaries");
        require(context.source_count() == 1, "expanded shape must retain a single GPU source");
        auto token = context.canonical_address(shape.getDisplayList(), expected.size());
        std::vector<std::uint8_t> wire(expected.size());
        require(token && context.copy(token, wire.data(), wire.size()) && wire == expected,
                "expanded shape GPU source lost canonical bytes");
        shape.addTexMtxIndexInDL(stride + 1, 2, 60);
        require(shape.countVertex(stride + 2) == vertices && context.source_count() == 1,
                "repeated rewrite must replace previous GPU lease");
    }
    require(context.source_count() == 0 && context.error() == gx::NativeError::none,
            "shape destruction must release GPU source before storage");
    for (const auto &bad :
         std::vector<std::vector<std::uint8_t>>{{0x98}, {0x98, 1}, {0x98, 0, 3, 0}, {0x61, 0, 0, 0, 0}}) {
        bool rejected = false;
        try {
            (void)compat::shape_vertex_count({bad.data(), bad.size()}, stride);
        } catch (const assets::AssetError &) {
            rejected = true;
        }
        require(rejected, "truncated or non-vertex shape command accepted");
    }
    for (unsigned offset : {stride + 1, 0xffffffffu}) {
        bool rejected = false;
        try {
            (void)compat::add_shape_texture_matrix({input.data() + 1, source_bytes}, stride, offset, 0);
        } catch (const assets::AssetError &) {
            rejected = true;
        }
        require(rejected, "out-of-stride matrix insertion accepted");
    }
    bool zero = false;
    try {
        (void)compat::shape_vertex_count({}, 0);
    } catch (const assets::AssetError &) {
        zero = true;
    }
    require(zero, "zero stride accepted");
    std::array<std::uint8_t, 32> empty{};
    auto nop = compat::add_shape_texture_matrix({empty.data(), empty.size()}, 1, 0, 30);
    require(nop->bytes.size() == 32 &&
                compat::shape_vertex_count({nop->bytes.data(), nop->bytes.size()}, 2) == 0,
            "empty shape padding");
}
void coalescing() {
    Sink sink;gx::NativeGx context(sink);gx::NativeGxBinding binding(context);
    std::vector<std::uint8_t> input;
    const auto command=[&](unsigned opcode,std::initializer_list<unsigned> values){
        input.push_back(opcode);input.push_back(values.size()>>8);input.push_back(values.size());
        for(auto v:values){input.push_back(v>>8);input.push_back(v);}
    };
    command(0x80,{10,11,12,13});input.push_back(0);
    command(0x90,{20,21,22,23,24,25});command(0x98,{30,31,32,33,34});command(0xa0,{40,41,42,43,44});
    const auto original=input;
    const std::vector<unsigned> expected{10,11,12,10,12,13,20,21,22,23,24,25,
        30,31,32,31,33,32,32,33,34,40,41,42,40,42,43,40,43,44};
    auto result=compat::coalesce_shape_commands({input.data(),input.size()},2);
    require(bool(result)&&input==original,"coalescing retains the canonical source");
    require(result->bytes[0]==0x90 && result->bytes[1]==0 && result->bytes[2]==expected.size(),"coalesced triangle command/count");
    for(std::size_t i=0;i<expected.size();++i)
        require(result->bytes[3+i*2]==expected[i]>>8 && result->bytes[4+i*2]==(expected[i]&255),"coalescing changes triangle winding/order/attributes");
    auto second=compat::coalesce_shape_commands({result->bytes.data(),result->bytes.size()},2);
    require(!second,"already compact commands need no duplicate allocation");
    input[0]|=1;
    require(!compat::coalesce_shape_commands({input.data(),input.size()},2),"nonzero VAT retains its original command stream");
    input=original;input.pop_back();bool truncated=false;
    try{compat::coalesce_shape_commands({input.data(),input.size()},2);}catch(const assets::AssetError&){truncated=true;}
    require(truncated,"coalescing accepts truncated vertex data");
    input.clear();
    for(unsigned i=0;i<21846;++i)command(0x90,{i*3,i*3+1,i*3+2});
    auto split=compat::coalesce_shape_commands({input.data(),input.size()},2);
    require(bool(split)&&compat::shape_vertex_count({split->bytes.data(),split->bytes.size()},2)==65538,"coalescing retains vertices across the u16 run boundary");
    require(split->bytes[1]==255 && split->bytes[2]==255 && split->bytes[3+65535*2]==0x90 && split->bytes[5+65535*2]==3,"large runs split at a complete triangle");
    require(context.error()==gx::NativeError::none,"coalesced source ownership");
}
void coalesced_dispatch() {
    struct Triangles:gx::CommandSink {
        std::vector<std::array<float,3>> positions;
        unsigned draws=0;
        bool draw(const starlet::gx::State& state,const starlet::gx::Draw& draw,starlet::gx::MemoryReader& memory)override{
            auto value=starlet::gx::capture_vertices(state,draw,memory);require(bool(value),"coalesced dispatch vertex capture");
            if(!value.snapshot->indices().empty())++draws;
            for(auto i:value.snapshot->indices())positions.push_back(value.snapshot->vertices()[i].position);
            return true;
        }
        bool bp_write(const starlet::gx::State&,std::uint8_t,std::uint32_t)override{return true;}
        bool invalidate_vertices()override{return true;}
    } sink;
    gx::NativeGx context(sink);gx::NativeGxBinding binding(context);
    GXClearVtxDesc();GXSetVtxDesc(GX_VA_POS,GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    std::vector<std::uint8_t> input;
    const auto word=[&](float f){std::uint32_t bits;std::memcpy(&bits,&f,4);for(int shift:{24,16,8,0})input.push_back(bits>>shift);};
    for(unsigned primitive=0;primitive<2;++primitive){
        input.insert(input.end(),{std::uint8_t(primitive?0xa0:0x98),0,4});
        for(unsigned i=0;i<4;++i){word(float(primitive*5+i));word(float(i%2));word(-.5f);}
    }
    const auto original=input;
    auto source=context.register_source(input.data(),input.size(),gx::SourceEncoding::canonical_big_endian);
    J3DShapeDraw shape(input.data(),input.size());shape.draw();GXFlush();require(context.finish(),"original shape dispatch");
    const auto expected=sink.positions;require(sink.draws==2 && expected.size()==12,"original primitive sequence");
    sink.positions.clear();sink.draws=0;
    shape.coalesce(12);shape.draw();GXFlush();require(context.finish(),"coalesced shape dispatch");
    require(sink.draws==1 && sink.positions==expected && input==original && shape.getDisplayList()==input.data(),"actual J3D draw selects compact commands while CPU readers retain original vertices");
    sink.positions.clear();sink.draws=0;
    shape.setDisplayListSize(input.size());shape.draw();GXFlush();require(context.finish(),"invalidated coalesced dispatch");
    require(sink.draws==2 && sink.positions==expected,"shape extent edits invalidate compact commands");
}
void heap_disposal() {
    alignas(64) static std::array<u8, 1024 * 1024> arena;
    require(compat::configure_heap_arena(arena.data(), arena.size()), "shape heap arena");
    auto *root = JKRExpHeap::createRoot(1, false);
    require(root, "shape root heap");
    Sink sink;
    gx::NativeGx context(sink);
    gx::NativeGxBinding binding(context);
    const auto before = root->getTotalFreeSize();
    for (unsigned pass = 0; pass < 3; ++pass) {
        {
            compat::HeapAllocationScope game(root);
            const std::array<u8, 12> input{0x98,0,3,0,1,2,0x98,0,3,3,4,5};
            auto *shape = new J3DShapeDraw(input.data(), input.size());
            shape->addTexMtxIndexInDL(1, 1, 30);
            const auto original_pointer=shape->getDisplayList();
            const auto original_size=shape->getDisplayListSize();
            shape->coalesce(2);
            require(shape->getDisplayList()==original_pointer && shape->getDisplayListSize()==original_size,"CPU shape inspectors retain the original stream");
            require(!JKRHeap::findFromRoot(shape->getDisplayList()),
                    "expanded command payload must not consume the fixed Wii scene heap");
            require(context.source_count() == 2, "arena-owned original and coalesced shape sources");
        }
        root->freeAll();
        require(context.source_count() == 0 && root->getTotalFreeSize() == before,
                "heap disposal must release expanded shape GPU sources and storage");
    }
    root->destroy();
    require(compat::reset_heap_arena_configuration(), "shape arena shutdown");
}
void failed_registration() {
    Sink sink;
    gx::NativeLimits limits;
    limits.max_sources = 0;
    gx::NativeGx context(sink, limits);
    gx::NativeGxBinding binding(context);
    std::array<std::uint8_t, 4> input{0x98, 0, 1, 3};
    J3DShapeDraw shape(input.data(), input.size());
    bool failed = false;
    try {
        shape.addTexMtxIndexInDL(1, 1, 30);
    } catch (const assets::AssetError &) {
        failed = true;
    }
    require(failed && shape.getDisplayList() == input.data() && shape.getDisplayListSize() == input.size(),
            "failed registration must preserve previous shape");
}
} // namespace
int main() {
    try {
        array_rebinding();
        rewrite();
        coalescing();
        coalesced_dispatch();
        failed_registration();
        heap_disposal();
        std::cout << "native actual J3D shape command tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
