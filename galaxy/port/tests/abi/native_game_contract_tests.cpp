#include "Game/Camera/CameraParamChunk.hpp"
#include "Game/Effect/EffectObjGravityDust.hpp"
#include "Game/Effect/SimpleEffectObj.hpp"
#include "Game/Gravity/GravityInfo.hpp"
#include "Game/Gravity/PlanetGravityManager.hpp"
#include "Game/MapObj/MorphItemObjNeo.hpp"
#include "Game/Util/HashUtil.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <utility>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "Native game contract failed: %s\n", message);
        std::abort();
    }
}
static_assert(std::is_same_v<decltype(std::declval<const SimpleEffectObj&>().getClippingCenterOffset()), TVec3f>);
static_assert(std::is_same_v<decltype(std::declval<const EffectObjGravityDust&>().getClippingCenterOffset()), TVec3f>);
static_assert(std::is_same_v<decltype(std::declval<const EffectObj20x20x10SyncClipping&>().getClippingCenterOffset()), TVec3f>);
static_assert(std::is_same_v<decltype(std::declval<const EffectObj50x50x10SyncClipping&>().getClippingCenterOffset()), TVec3f>);
static_assert(std::is_same_v<decltype(std::declval<const EffectObj10x10x10SyncClipping&>().getClippingCenterOffset()), TVec3f>);
static_assert(sizeof(CameraGeneralParam::mNum1) == 4);

void table_contract() {
    HashSortTable table(8);
    int original = 37;
    int* high_a = reinterpret_cast<int*>(std::uintptr_t{0x100000123});
    int* high_b = reinterpret_cast<int*>(std::uintptr_t{0x200000123});
    require(table.addPointer("z-pointer", &original, false), "append real pointer");
    require(table.addPointer("a-pointer", high_a, false), "append first full-width identity");
    require(table.addPointer("b-pointer", high_b, false), "append distinct identity with matching low bits");
    require(table.add("zero-index", 0, false), "append zero integer index");
    require(table.add("max-index", UINT32_MAX, false), "append maximum integer index");
    require(!table.addPointer("a-pointer", high_b, true), "duplicate skip preserves pointer");
    table.sort();
    int* pointer = nullptr;
    require(table.searchPointer("z-pointer", &pointer) && pointer == &original && *pointer == 37, "real pointer survives sorting and lookup");
    require(table.searchPointer("a-pointer", &pointer) && pointer == high_a, "first high identity survives sorting");
    require(table.searchPointer("b-pointer", &pointer) && pointer == high_b, "matching low bits remain distinct");
    require(!table.searchPointer("missing", &pointer) && pointer == nullptr, "missing pointer lookup clears output");
    u32 index = 17;
    require(table.search("zero-index", &index) && index == 0, "zero index semantics");
    require(table.search("max-index", &index) && index == UINT32_MAX, "maximum index semantics");
    require(table.search("max-index", nullptr), "null index output checks existence");
    require(!table.search("missing", &index) && index == 0, "missing index lookup clears output");
}

void camera_contract() {
    CameraGeneralParam original;
    require(original.mAnimData == nullptr && original.mNum1 == 0, "camera defaults");
    original.mNum1 = -123;
    original.mNum2 = 45;
    original.mAnimData = reinterpret_cast<u8*>(std::uintptr_t{0x200000123});
    original.mString.setCharPtr("camera-data");
    CameraGeneralParam copied;
    copied = original;
    require(copied.mNum1 == -123 && copied.mNum2 == 45, "numeric camera parameters stay independent");
    require(copied.mAnimData == original.mAnimData, "camera assignment preserves full animation pointer");
    require(copied.mString.getCharPtr() == original.mString.getCharPtr(), "camera string ownership stays borrowed");
    copied = CameraGeneralParam();
    require(copied.mAnimData == nullptr && copied.mNum1 == 0, "camera reinitialization clears runtime pointer");
}

class TestGravity final : public PlanetGravity {
public:
    TestGravity(const void* host, const TVec3f& direction, s32 priority) : direction(direction) {
        mHost = host;
        mPriority = priority;
    }
    bool calcOwnGravityVector(TVec3f* output, f32* radius, const TVec3f&) const override {
        *output = direction;
        *radius = 2000.0f;
        return true;
    }
    TVec3f direction;
};
void gravity_contract() {
    const void* a = reinterpret_cast<const void*>(std::uintptr_t{0x100000123});
    const void* b = reinterpret_cast<const void*>(std::uintptr_t{0x200000123});
    TestGravity own(a, TVec3f(1.0f, 0.0f, 0.0f), 10);
    TestGravity other(b, TVec3f(0.0f, 1.0f, 0.0f), 5);
    PlanetGravityManager manager("test");
    manager.registerGravity(&other);
    manager.registerGravity(&own);
    GravityInfo info;
    require(manager.calcTotalGravityVector(nullptr, &info, TVec3f(0.0f, 0.0f, 0.0f), GRAVITY_TYPE_NORMAL, a), "other host remains eligible");
    require(info.mGravityInstance == &other && info.mLargestPriority == 5, "only exact host identity is excluded");
    require(manager.calcTotalGravityVector(nullptr, &info, TVec3f(0.0f, 0.0f, 0.0f), GRAVITY_TYPE_NORMAL, b), "first host remains eligible");
    require(info.mGravityInstance == &own && info.mLargestPriority == 10, "full host identity and priority selection");
    require(!manager.calcTotalGravityVector(nullptr, &info, TVec3f(0.0f, 0.0f, 0.0f), GRAVITY_TYPE_SHADOW, nullptr), "gravity type filter");
    require(info.mGravityInstance == nullptr && info.mLargestPriority == -1, "failed query resets info");
}
}
int main() {
    static_assert(sizeof(void*) == 8);
    table_contract();
    camera_contract();
    gravity_contract();
    std::puts("Native game contracts: pointer and index table lookup, camera copy, gravity identity passed");
}
