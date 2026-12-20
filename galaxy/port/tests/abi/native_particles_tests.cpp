#include <algorithm>
#include "../assets/jpac_fixture.hpp"
#include "assets/jpac.hpp"
#include "compat/native_heap.hpp"
#include "compat/native_particles.hpp"
#include "graphics/native_gx_sdk.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <JSystem/JParticle/JPABaseShape.hpp>
#include <JSystem/JParticle/JPAChildShape.hpp>
#include <JSystem/JParticle/JPADynamicsBlock.hpp>
#include <JSystem/JParticle/JPAEmitter.hpp>
#include <JSystem/JParticle/JPAEmitterManager.hpp>
#include <JSystem/JParticle/JPAExTexShape.hpp>
#include <JSystem/JParticle/JPAExtraShape.hpp>
#include <JSystem/JParticle/JPAFieldBlock.hpp>
#include <JSystem/JParticle/JPAKeyBlock.hpp>
#include <JSystem/JParticle/JPAResource.hpp>
#include <JSystem/JParticle/JPAResourceManager.hpp>
#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#undef gx

namespace {
using namespace galaxy;
using Buffer = particle_fixture::Buffer;
void require(bool value, const char *text) {
    if (!value)
        throw std::runtime_error(text);
}
struct Sink : starlet::gx::CommandSink {
    bool draw(const starlet::gx::State &, const starlet::gx::Draw &, starlet::gx::MemoryReader &) override { return true; }
    bool bp_write(const starlet::gx::State &, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
int signed16(assets::ByteView b, unsigned at) {
    auto n = b.be16(at);
    return n < 32768 ? int(n) : int(n) - 65536;
}
template <class T> void callbacks(JKRHeap *heap, T *table, unsigned count) {
    require((count == 0) || table, "particle callback table missing");
    if (count)
        require(JKRHeap::getSize(table, heap) >= s32(count * sizeof(*table)),
                "particle callback storage truncated native pointers");
}
void exercise(const Buffer &bytes, JKRExpHeap *root, gx::NativeGx &context) {
    const auto original = bytes;
    const auto before = root->getTotalFreeSize();
    const auto sources = context.source_count(), registered = context.source_bytes();
    const assets::Jpac expected({bytes.data(), bytes.size()});
    for (unsigned repeat = 0; repeat < 3; ++repeat) {
        auto *heap = JKRExpHeap::create(16 * 1024 * 1024, root, false);
        require(heap, "particle owner heap");
        {
            compat::HeapAllocationScope allocation(heap);
            auto *manager = new JPAResourceManager(bytes.data(), bytes.size(), heap);
            require(manager->mResNum == expected.resources.size() &&
                        manager->mTexNum == expected.textures.size(),
                    "actual particle manager imports every resource/texture");
            unsigned unused = 0;
            for (const auto &definition : expected.resources) unused = std::max(unused, unsigned(definition.id) + 1);
            require(unused > 0xffff || !manager->getResource(static_cast<u16>(unused)), "unknown particle indices find nothing");
            auto *emitters = new JPAEmitterManager(64, 4, heap, 8, 1);
            emitters->entryResourceManager(manager, 0);
            for (const auto &definition : expected.resources) {
                auto *resource = manager->getResource(definition.id);
                require(resource && resource->mFieldBlockNum == definition.fields &&
                            resource->mKeyBlockNum == definition.keys &&
                            resource->mTDB1Num == definition.textures,
                        "actual particle identity and block counts");
                unsigned key_index = 0, field_index = 0;
                for (const auto &block : definition.blocks) {
                    const auto b = block.source;
                    if (block.kind == 0x42454d31) {
                        require(resource->getDyn()->getFlag() == b.be32(8) &&
                                    resource->getDyn()->getRate() == b.be_float(0x4c) &&
                                    resource->getDyn()->getMaxFrame() == signed16(b, 0x6e) &&
                                    resource->getDyn()->getLifetime() == signed16(b, 0x72),
                                "actual emitter getters match original flag/rate/frame/lifetime");
                    }
                    if (block.kind == 0x42535031) {
                        GXColor color;
                        resource->getBsp()->getPrmClr(&color);
                        require(!std::memcmp(&color, b.data() + 0x26, 4) &&
                                    resource->getBsp()->getBaseSizeX() == b.be_float(0x10) &&
                                    resource->getBsp()->getBaseSizeY() == b.be_float(0x14),
                                "actual base shape sizes/color match original bytes");
                    }
                    if (block.kind == 0x45535031)
                        require(resource->getEsp()->getAlphaInTiming() == b.be_float(0x2c) &&
                                    resource->getEsp()->getScaleAnmCycleX() == signed16(b, 0x28) &&
                                    resource->getEsp()->getRotateDirection() == b.be_float(0x5c),
                                "extra shape float/halfword partitions");
                    if (block.kind == 0x53535031)
                        require(resource->getCsp()->getLife() == signed16(b, 0x40) &&
                                    resource->getCsp()->getRate() == signed16(b, 0x42) &&
                                    resource->getCsp()->getTiming() == b.be_float(0x3c),
                                "child shape lifetime/rate/timing");
                    if (block.kind == 0x45545831)
                        for (unsigned i = 0; i < 6; ++i)
                            require(resource->getEts()->getIndTexMtx()[i] == b.be_float(12 + i * 4),
                                    "indirect particle texture matrix");
                    if (block.kind == 0x464c4431) {
                        auto *field = resource->mpFieldBlocks[field_index++];
                        require(field->getPos().x == b.be_float(12) && field->getDir().z == b.be_float(32) &&
                                    field->getFadeInTime() == b.be_float(0x30),
                                "field vectors and fade timing");
                    }
                    if (block.kind == 0x4b464131) {
                        auto *key = resource->mpKeyBlocks[key_index++];
                        require(key->getID() == b.u8(8) && key->calc(b.be_float(12)) == b.be_float(16),
                                "real key evaluator reads native first key/value");
                    }
                    if (block.kind == 0x54444231)
                        for (unsigned i = 0; i < definition.textures; ++i)
                            require(resource->getTexIdx(i) == b.be16(8 + i * 2),
                                    "actual texture index remapping");
                }
                callbacks(heap, resource->mpCalcEmitterFuncList, resource->mpCalcEmitterFuncListNum);
                callbacks(heap, resource->mpDrawEmitterFuncList, resource->mpDrawEmitterFuncListNum);
                callbacks(heap, resource->mpDrawEmitterChildFuncList,
                          resource->mpDrawEmitterChildFuncListNum);
                callbacks(heap, resource->mpCalcParticleFuncList, resource->mpCalcParticleFuncListNum);
                callbacks(heap, resource->mpDrawParticleFuncList, resource->mpDrawParticleFuncListNum);
                callbacks(heap, resource->mpCalcParticleChildFuncList,
                          resource->mpCalcParticleChildFuncListNum);
                callbacks(heap, resource->mpDrawParticleChildFuncList,
                          resource->mpDrawParticleChildFuncListNum);
                auto *emitter = emitters->createSimpleEmitterID(JGeometry::TVec3<f32>(0, 0, 0), definition.id,
                                                                0, 0, nullptr, nullptr);
                require(emitter && emitter->mpRes == resource &&
                            emitter->mMaxFrame == resource->getDyn()->getMaxFrame(),
                        "real emitter creation/startup scan no longer returns null");
                int owner = 7;
                const auto user = reinterpret_cast<uintptr_t>(&owner);
                emitter->setUserWork(user);
                require(emitter->getUserWork() == user, "emitter user data truncates a native pointer");
                require(*reinterpret_cast<int*>(emitter->getUserWork()) == 7, "emitter user pointer remains dereferenceable");
                const auto tag = static_cast<uintptr_t>(0x1234567887654321ULL);
                emitter->setUserWork(tag);
                require(emitter->getUserWork() == tag, "emitter user data loses high or sign bits");
                emitters->forceDeleteEmitter(emitter);
                require(emitters->getEmitterNumber() == 0, "emitter returns to actual pool");
                emitter = emitters->createSimpleEmitterID(JGeometry::TVec3<f32>(0, 0, 0), definition.id,
                                                          0, 0, nullptr, nullptr);
                require(emitter && emitter->getUserWork() == 0, "recycled emitter clears its prior owner");
                emitters->forceDeleteEmitter(emitter);
            }
            for (unsigned i = 0; i < manager->mTexNum; ++i) {
                auto *texture = manager->mpTexArr[i];
                auto b = expected.textures[i].source.subview(32, expected.textures[i].source.size() - 32);
                require(expected.textures[i].name == texture->getName() &&
                            texture->getJUTTexture()->getTexInfo()->mWidth == b.be16(2) &&
                            texture->getJUTTexture()->getTexInfo()->mHeight == b.be16(4),
                        "actual particle texture names and native dimensions");
                const auto *header = texture->getJUTTexture()->getTexInfo();
                const auto count = GXGetTexBufferSize(b.be16(2), b.be16(4), b.u8(0), b.u8(24) > 1, b.u8(24));
                require(!std::memcmp(reinterpret_cast<const u8 *>(header) + header->mImageDataOffset,
                                     b.data() + b.be32(28), count),
                        "particle texture pixels remain byte-exact");
            }
            require(heap->check() && context.error() == gx::NativeError::none,
                    "particle SDK construction corrupts neither heap nor GX state");
        }
        heap->destroy();
        require(context.source_count() == sources && context.source_bytes() == registered &&
                    root->getTotalFreeSize() == before,
                "particle heap disposal releases metadata/pixels/geometry sources");
    }
    require(bytes == original, "native particles changed original archive");
    std::cout << "native particle resources=" << expected.resources.size()
              << " textures=" << expected.textures.size()
              << " all emitters scanned, callback widths and three heap clears passed\n";
}
}
int main(int argc, char **argv) {
    try {
        alignas(64) static std::array<u8, 32 * 1024 * 1024> arena;
        require(compat::configure_heap_arena(arena.data(), arena.size()), "particle test arena");
        auto *root = JKRExpHeap::createRoot(1, false);
        require(root, "particle root");
        JKRFileLoader::initializeVolumeList();
        Sink sink;
        gx::NativeGx context(sink);
        gx::NativeGxBinding binding(context);
        exercise(particle_fixture::fixture(), root, context);
        for (int i = 1; i < argc; ++i) {
            std::ifstream input(argv[i], std::ios::binary);
            require(bool(input), "original particles file");
            Buffer bytes(std::istreambuf_iterator<char>(input), {});
            exercise(bytes, root, context);
        }
        root->destroy();
        std::cout << "native particle tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
