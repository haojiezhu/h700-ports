#include "compat/native_particles.hpp"
#include "assets/jpac.hpp"
#include "compat/native_heap.hpp"
#include "graphics/native_gx_sdk.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <JSystem/JParticle/JPABaseShape.hpp>
#include <JSystem/JParticle/JPAChildShape.hpp>
#include <JSystem/JParticle/JPADynamicsBlock.hpp>
#include <JSystem/JParticle/JPAExTexShape.hpp>
#include <JSystem/JParticle/JPAExtraShape.hpp>
#include <JSystem/JParticle/JPAFieldBlock.hpp>
#include <JSystem/JParticle/JPAKeyBlock.hpp>
#include <JSystem/JParticle/JPAResource.hpp>
#include <JSystem/JParticle/JPAResourceManager.hpp>
#include <JSystem/JParticle/JPATexture.hpp>
#include <memory>
#include <new>
#include <algorithm>
#undef gx

static_assert(sizeof(JPADynamicsBlockData) == 0x7c && sizeof(JPABaseShapeData) == 0x34);
static_assert(sizeof(JPAExtraShapeData) == 0x60 && sizeof(JPAChildShapeData) == 0x48);
static_assert(sizeof(JPAExTexShapeData) == 0x28 && sizeof(JPAFieldBlockData) == 0x44 &&
              sizeof(JPAClrAnmKeyData) == 6);
namespace galaxy::compat {
namespace {
struct ParticleStorage : JKRDisposer {
    std::vector<std::uint32_t> payload;
    std::array<std::shared_ptr<const gx::NativeSource>, 4> geometry;
    explicit ParticleStorage(const assets::Jpac &archive) {
        HostAllocationScope host;
        std::size_t words = 0;
        for (const auto &resource : archive.resources)
            for (const auto &block : resource.blocks)
                words = assets::checked_add(words, block.source.size() / 4);
        payload.reserve(words);
        for (const auto &resource : archive.resources)
            for (const auto &block : resource.blocks) {
                auto data = block.native_words();
                payload.insert(payload.end(), data.begin(), data.end());
            }
        unsigned i = 0;
        for (const auto &pair : {native_particle_vertices(), native_particle_lists()})
            for (const auto span : pair) {
                geometry[i] = gx::share_bound_source(span.data(), span.size(),
                                                     gx::SourceEncoding::canonical_big_endian);
                if (!geometry[i++])
                    throw assets::AssetError("cannot retain particle geometry source");
            }
    }
};
template <class T, class... Args> T *create(JKRHeap *heap, Args &&...args) {
    auto *result = new (heap, 0) T(std::forward<Args>(args)...);
    if (!result)
        throw std::bad_alloc();
    return result;
}
}
void load_native_jpac(const void *data, std::size_t size, JPAResourceManager &manager) {
    HostAllocationScope staging;
    if (manager.mResNum || manager.mTexNum || manager.mpResArr || manager.mpTexArr)
        throw assets::AssetError("particle manager already loaded");
    auto *heap = manager.mpHeap ? manager.mpHeap : JKRHeap::getCurrentHeap();
    if (!heap)
        throw assets::AssetError("particle manager requires a live game heap");
    const assets::Jpac parsed({data, size});
    std::unique_ptr<ParticleStorage> storage(create<ParticleStorage>(heap, parsed));
    HeapAllocationScope objects(heap);
    manager.mpHeap = heap;
    manager.mResMax = parsed.resources.size();
    manager.mTexMax = parsed.textures.size();
    manager.mpResArr = new (heap, 0) JPAResource *[manager.mResMax] {};
    manager.mpTexArr = new (heap, 0) JPATexture *[manager.mTexMax] {};
    if (!manager.mpResArr || !manager.mpTexArr)
        throw std::bad_alloc();
    auto *cursor = reinterpret_cast<const std::uint8_t *>(storage->payload.data());
    for (const auto &definition : parsed.resources) {
        auto *resource = create<JPAResource>(heap);
        resource->mUsrIdx = definition.id;
        resource->mFieldBlockNum = definition.fields;
        resource->mKeyBlockNum = definition.keys;
        resource->mTDB1Num = definition.textures;
        resource->mpFieldBlocks =
            definition.fields ? new (heap, 0) JPAFieldBlock *[definition.fields] {} : nullptr;
        resource->mpKeyBlocks = definition.keys ? new (heap, 0) JPAKeyBlock *[definition.keys] {} : nullptr;
        if ((definition.fields && !resource->mpFieldBlocks) || (definition.keys && !resource->mpKeyBlocks))
            throw std::bad_alloc();
        unsigned field = 0, key = 0;
        for (const auto &block : definition.blocks) {
            switch (block.kind) {
            case 0x42454d31:
                resource->mpDynamicsBlock = create<JPADynamicsBlock>(heap, cursor);
                break;
            case 0x42535031:
                resource->mpBaseShape = create<JPABaseShape>(heap, cursor, heap);
                break;
            case 0x45535031:
                resource->mpExtraShape = create<JPAExtraShape>(heap, cursor);
                break;
            case 0x53535031:
                resource->mpChildShape = create<JPAChildShape>(heap, cursor);
                break;
            case 0x45545831:
                resource->mpExTexShape = create<JPAExTexShape>(heap, cursor);
                break;
            case 0x464c4431:
                resource->mpFieldBlocks[field++] = create<JPAFieldBlock>(heap, cursor, heap);
                break;
            case 0x4b464131:
                resource->mpKeyBlocks[key++] = create<JPAKeyBlock>(heap, cursor);
                break;
            case 0x54444231:
                resource->mpTDB1 = reinterpret_cast<const u16 *>(cursor + 8);
                break;
            default:
                throw assets::AssetError("unsupported particle resource block");
            }
            cursor += block.source.size();
        }
        resource->init(heap);
        manager.registRes(resource);
    }
    // Ordered by user index for JPAResourceManager::getResource's binary search
    // (patch native-particle-resource-index); stable, so a duplicate index still
    // resolves to the first resource registered with it.
    std::stable_sort(manager.mpResArr, manager.mpResArr + manager.mResNum,
                     [](const JPAResource *a, const JPAResource *b) { return a->getUsrIdx() < b->getUsrIdx(); });
    for (const auto &texture : parsed.textures)
        manager.registTex(create<JPATexture>(heap, texture.source.data(), texture.source.size(), heap));
    storage.release();
}
}
