#include "RVLFaceLibInternal.h"
#include "compat/native_heap.hpp"
#undef gx
#include "graphics/native_gx_sdk.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "RFL storage: %s\n", why); std::abort(); } }
struct Sink : starlet::gx::CommandSink {
    bool draw(const starlet::gx::State&, const starlet::gx::Draw&, starlet::gx::MemoryReader&) override { return false; }
    bool bp_write(const starlet::gx::State&, std::uint8_t, std::uint32_t) override { return false; }
    bool invalidate_vertices() override { return false; }
};
}
int main() {
    void* arena = nullptr;
    require(!posix_memalign(&arena,64,4*1024*1024), "arena allocation");
    require(galaxy::compat::configure_heap_arena(arena,4*1024*1024), "arena configuration");
    auto* root = JKRExpHeap::createRoot(1,false);
    require(root, "root heap");
    auto* scene = JKRExpHeap::create(2*1024*1024,root,false);
    require(scene, "scene heap");
    scene->becomeCurrentHeap();
    Sink sink;
    galaxy::gx::NativeGx context(sink);
    galaxy::gx::NativeGxBinding binding(context);
    const auto scene_free = scene->getFreeSize();
    const unsigned expressions = RFLExpFlag_Normal | RFLExpFlag_Blink;
    const auto size = RFLGetModelBufferSize(RFLResolution_256,expressions);
    for (unsigned repeat = 0; repeat < 3; ++repeat) {
        auto* work = static_cast<u8*>(scene->alloc(size,32));
        require(work, "actual model workspace size");
        std::memset(work,0,size);
        galaxy_rfl_register_model(work,RFLResolution_256,expressions);
        require(context.source_count() == 31 && context.source_bytes() < size, "all model ranges, without native pointer fields");
        auto* res = reinterpret_cast<RFLiCharModelRes*>(work);
        res->noseVtxPos[0] = 0x1234; res->noseVtxPos[1] = -2;
        std::array<u8,4> result{};
        const auto positions = context.array_address(0,res->noseVtxPos);
        require(context.copy(positions,result.data(),4) && result == std::array<u8,4>{0x12,0x34,0xff,0xfe}, "native vertex scalars exposed canonically");
        res->faceTex[0] = 0x81; res->faceTex[1] = 0x23;
        const auto image = context.canonical_address(res->faceTex,sizeof(res->faceTex));
        require(context.copy(image,result.data(),2) && result[0] == 0x81 && result[1] == 0x23, "unchanged texture bytes");
        const auto mask_start = ((sizeof(*res)+31)&~std::size_t(31)) + ((2*sizeof(GXTexObj)+31)&~std::size_t(31));
        require(context.canonical_address(work+mask_start,2*RFLiGetMaskBufSize(RFLResolution_256)), "both expression image ranges");
        galaxy_rfl_register_model(work,RFLResolution_256,expressions);
        require(context.source_count() == 31, "model replacement releases old ranges");
        if (repeat & 1) { galaxy_rfl_release_sources(); scene->free(work); }
        else scene->freeAll();
        require(context.source_count() == 0 && context.source_bytes() == 0 && scene->getFreeSize() == scene_free, "heap disposal or RFL exit releases every lease and owner");
    }
    alignas(32) std::array<u8,64> resource{};
    auto* header = reinterpret_cast<RFLiTexture*>(resource.data());
    header->width = 8; header->height = 8; header->imageOfs = 32;
    resource[32] = 0x12; resource[33] = 0x34;
    galaxy_rfl_register_texture_resource(resource.data(),resource.size());
    std::array<u8,2> bytes{};
    const auto token = context.canonical_address(resource.data()+32,32);
    require(context.source_count() == 1 && context.copy(token,bytes.data(),2) && bytes[0] == 0x12 && bytes[1] == 0x34, "temporary pixel span registered without native header");
    galaxy_rfl_release_source(resource.data());
    require(context.source_count() == 0 && scene->getFreeSize() == scene_free, "temporary free releases lease and anchor");
    galaxy_rfl_release_source(resource.data());
    require(context.error() == galaxy::gx::NativeError::none, "no hidden GX error");
    scene->destroy(); root->destroy(); std::free(arena);
    std::puts("RFL storage: native vertices, exact images, replacement, temporary free and repeated scene disposal passed");
}
