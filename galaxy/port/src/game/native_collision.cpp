#include "game/native_collision.hpp"
#include "assets/kcl.hpp"
#include "compat/native_heap.hpp"
#include <Game/Map/KCollision.hpp>
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <cstring>
#include <stdexcept>
#undef gx

static_assert(sizeof(TVec3f) == 12 && sizeof(KC_PrismData) == 16);
namespace galaxy::compat {
namespace {
struct CollisionResource : JKRDisposer {
    KCLFile header;
    std::vector<std::uint32_t> payload;
    explicit CollisionResource(assets::ByteView source) {
        HostAllocationScope temporary;
        const assets::Kcl mesh(source);
        payload = mesh.native_words();
        auto *data = reinterpret_cast<u8 *>(payload.data());
        header.mPos = reinterpret_cast<TVec3f *>(data + mesh.offsets[0]);
        header.mNorms = reinterpret_cast<TVec3f *>(data + mesh.offsets[1]);
        header.mPrisms = reinterpret_cast<KC_PrismData *>(data + mesh.offsets[2]);
        header.mOctree = data + mesh.offsets[3];
        header.mThickness = mesh.thickness;
        header.mMin.set(mesh.minimum[0], mesh.minimum[1], mesh.minimum[2]);
        std::memcpy(&header.mXMask, &mesh.masks[0], 4);
        std::memcpy(&header.mYMask, &mesh.masks[1], 4);
        std::memcpy(&header.mZMask, &mesh.masks[2], 4);
        header.mBlockWidthShift = mesh.shifts[0];
        header.mBlockXShift = mesh.shifts[1];
        header.mBlockXYShift = mesh.shifts[2];
        header.mTriangleNum = mesh.triangles;
    }
};
}
KCLFile *load_native_collision(assets::ByteView source, JKRHeap *heap) {
    if (!heap)
        throw std::invalid_argument("collision data requires a live resource heap");
    HeapAllocationScope owner(heap);
    auto *resource = new CollisionResource(source);
    return &resource->header;
}
}
