#include "RVLFaceLibInternal.h"
#include "compat/native_heap.hpp"
#undef gx
#include "graphics/native_gx_sdk.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <map>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace {
class Sources;
std::mutex owners_mutex;
std::map<const void*, Sources*> owners;
class Sources : public JKRDisposer {
public:
    const void* key;
    std::vector<galaxy::gx::NativeSource> ranges;
    explicit Sources(const void* value) : key(value) {}
    ~Sources() override {
        galaxy::compat::HostAllocationScope allocation;
        std::lock_guard<std::mutex> lock(owners_mutex);
        const auto found = owners.find(key);
        if (found != owners.end() && found->second == this) owners.erase(found);
    }
    void add(const void* data, std::size_t bytes, galaxy::gx::SourceEncoding encoding) {
        galaxy::compat::HostAllocationScope allocation;
        auto range = galaxy::gx::register_bound_source(data, bytes, encoding);
        if (!range) throw std::runtime_error("cannot register native RFL source");
        ranges.push_back(std::move(range));
    }
};
void destroy(Sources* sources) {
    if (!sources) return;
    sources->~Sources();
    JKRHeap::free(sources, nullptr);
}
struct Release { void operator()(Sources* p) const { destroy(p); } };
std::unique_ptr<Sources, Release> create(const void* key) {
    galaxy_rfl_release_source(key);
    auto* heap = JKRHeap::findFromRoot(const_cast<void*>(key));
    if (!heap) heap = JKRHeap::getCurrentHeap();
    if (!heap) throw std::logic_error("RFL graphics storage requires a live game heap");
    return std::unique_ptr<Sources, Release>(new (heap, 0) Sources(key));
}
void publish(std::unique_ptr<Sources, Release> sources) {
    galaxy::compat::HostAllocationScope allocation;
    std::lock_guard<std::mutex> lock(owners_mutex);
    if (owners.size() >= 256 || !owners.emplace(sources->key, sources.get()).second)
        throw std::runtime_error("native RFL source owner limit or duplicate");
    sources.release();
}
}
extern "C" void galaxy_rfl_release_source(const void* key) {
    Sources* sources = nullptr;
    {
        galaxy::compat::HostAllocationScope allocation;
        std::lock_guard<std::mutex> lock(owners_mutex);
        const auto found = owners.find(key);
        if (found != owners.end()) { sources = found->second; owners.erase(found); }
    }
    destroy(sources);
}
extern "C" void galaxy_rfl_release_sources(void) {
    for (;;) {
        const void* key;
        {
            std::lock_guard<std::mutex> lock(owners_mutex);
            if (owners.empty()) return;
            key = owners.begin()->first;
        }
        galaxy_rfl_release_source(key);
    }
}
extern "C" void galaxy_rfl_register_model(void* work, unsigned resolution, unsigned expressions) {
    galaxy::compat::HostAllocationScope allocation;
    auto sources = create(work);
    auto* res = static_cast<RFLiCharModelRes*>(work);
    using Encoding = galaxy::gx::SourceEncoding;
#define RFL_SOURCE(member, encoding) sources->add(res->member, sizeof(res->member), Encoding::encoding)
    RFL_SOURCE(noseDl, canonical_big_endian); RFL_SOURCE(capDl, canonical_big_endian);
    RFL_SOURCE(faceDl, canonical_big_endian); RFL_SOURCE(beardDl, canonical_big_endian);
    RFL_SOURCE(noselineDl, canonical_big_endian); RFL_SOURCE(maskDl, canonical_big_endian);
    RFL_SOURCE(glassesDl, canonical_big_endian);
    RFL_SOURCE(faceTex, canonical_big_endian); RFL_SOURCE(capTex, canonical_big_endian);
    RFL_SOURCE(noseTex, canonical_big_endian); RFL_SOURCE(glassesTex, canonical_big_endian);
    RFL_SOURCE(noseVtxPos, native_u16); RFL_SOURCE(noseVtxNrm, native_u16);
    RFL_SOURCE(capVtxPos, native_u16); RFL_SOURCE(capVtxNrm, native_u16); RFL_SOURCE(capVtxTxc, native_u16);
    RFL_SOURCE(faceVtxPos, native_u16); RFL_SOURCE(faceVtxNrm, native_u16); RFL_SOURCE(faceVtxTxc, native_u16);
    RFL_SOURCE(beardVtxPos, native_u16); RFL_SOURCE(beardVtxNrm, native_u16);
    RFL_SOURCE(noselineVtxPos, native_u16); RFL_SOURCE(noselineVtxNrm, native_u16); RFL_SOURCE(noselineVtxTxc, native_u16);
    RFL_SOURCE(maskVtxPos, native_u16); RFL_SOURCE(maskVtxNrm, native_u16); RFL_SOURCE(maskVtxTxc, native_u16);
    RFL_SOURCE(glassesVtxPos, native_u16); RFL_SOURCE(glassesVtxNrm, native_u16); RFL_SOURCE(glassesVtxTxc, native_u16);
#undef RFL_SOURCE
    const auto count = RFLiGetExpressionNum(expressions);
    const auto images = ((sizeof(*res) + 31) & ~std::size_t(31)) + ((count * sizeof(GXTexObj) + 31) & ~std::size_t(31));
    const auto bytes = count * std::size_t(RFLiGetMaskBufSize(static_cast<RFLResolution>(resolution)));
    if (!bytes || images + bytes > RFLGetModelBufferSize(static_cast<RFLResolution>(resolution), expressions))
        throw std::invalid_argument("invalid native RFL model workspace");
    auto masks = galaxy::gx::register_bound_texture_storage(static_cast<u8*>(work) + images,bytes);
    if (!masks) throw std::runtime_error("cannot register writable native RFL masks");
    sources->ranges.push_back(std::move(masks));
    publish(std::move(sources));
}
extern "C" void galaxy_rfl_register_texture_resource(void* resource, std::size_t bytes) {
    galaxy::compat::HostAllocationScope allocation;
    auto* texture = static_cast<RFLiTexture*>(resource);
    if (bytes < sizeof(*texture) || texture->imageOfs < sizeof(*texture) || texture->imageOfs >= bytes)
        throw std::invalid_argument("invalid native RFL texture source");
    auto sources = create(resource);
    sources->add(static_cast<u8*>(resource) + texture->imageOfs, bytes - texture->imageOfs,
        galaxy::gx::SourceEncoding::canonical_big_endian);
    publish(std::move(sources));
}
