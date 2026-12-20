#include "graphics/native_gx_sdk.hpp"
#include "compat/native_texture_storage.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <JSystem/JUtility/JUTTexture.hpp>
#include <stdexcept>
#undef gx

static_assert(sizeof(ResTIMG) == 32);
namespace galaxy::compat {
struct NativeTextureStorage : JKRDisposer {
    std::unique_ptr<u8[]> bytes;
    galaxy::gx::NativeSource source;
    explicit NativeTextureStorage(std::size_t count)
        : bytes(new (32) u8[count + sizeof(ResTIMG)]{}) {
        if (!bytes) throw std::bad_alloc();
        source = galaxy::gx::register_bound_texture_storage(bytes.get() + sizeof(ResTIMG), count);
        if (!source) throw std::runtime_error("cannot register owned native texture image");
    }
};
std::shared_ptr<NativeTextureStorage> create_native_texture_storage(std::size_t image_bytes, const void* owner) {
    if (!image_bytes || image_bytes > 32*1024*1024) throw std::invalid_argument("invalid owned texture image size");
    auto* heap = JKRHeap::findFromRoot(const_cast<void*>(owner));
    if (!heap) heap = JKRHeap::getCurrentHeap();
    if (!heap) throw std::logic_error("owned game texture requires a live game heap");
    HeapAllocationScope allocation(heap);
    return std::make_shared<NativeTextureStorage>(image_bytes);
}
ResTIMG* native_texture_header(const std::shared_ptr<NativeTextureStorage>& storage) noexcept {
    return storage ? reinterpret_cast<ResTIMG*>(storage->bytes.get()) : nullptr;
}
}
