#include "Game/NameObj/NameObj.hpp"
#include "Game/Util/MathUtil.hpp"
#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

// The fixture omits registration in an unrelated scene and tests no movement paths.
NameObj::NameObj(const char* name) : mName(name), mFlag(), mExecutorIdx(-1) {}
NameObj::~NameObj() {}
void NameObj::init(const JMapInfoIter&) {}
void NameObj::initAfterPlacement() {}
void NameObj::movement() {}
void NameObj::draw() const {}
void NameObj::calcAnim() {}
void NameObj::calcViewAndEntry() {}
namespace MR {
void sortSmall(s32 count, u32* values, s32* indices) {
    std::vector<std::pair<u32, s32>> sorted;
    for (s32 i = 0; i < count; ++i) sorted.emplace_back(values[i], i);
    std::sort(sorted.begin(), sorted.end());
    for (s32 i = 0; i < count; ++i) {
        values[i] = sorted[i].first;
        indices[i] = sorted[i].second;
    }
}
bool normalizeOrZero(TVec3f*) {
    std::abort(); // Queries in this fixture deliberately leave vector output null.
}
}
