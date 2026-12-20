#include <Game/Util/MathUtil.hpp>
#include <utility>
#include <cmath>
#include <cstddef>
#include <type_traits>
#include <JSystem/JMath/JMATrigonometric.hpp>

static_assert(std::is_standard_layout_v<JMath::SinCosEntry<f32>>);
static_assert(sizeof(JMath::SinCosEntry<f32>) == 8);
static_assert(offsetof(JMath::SinCosEntry<f32>, a1) == 0);
static_assert(offsetof(JMath::SinCosEntry<f32>, b1) == 4);
static_assert(sizeof(JMath::TSinCosTable<14, f32>) == 131072);
static_assert(sizeof(JMath::TAtanTable<1024, f32>) == 4100);
static_assert(sizeof(JMath::TAsinAcosTable<1024, f32>) == 4100);

int main() {
    if (MR::abs(-3.5f) != 3.5f || MR::fabs(-7.25) != 7.25f ||
        std::signbit(MR::abs(-0.0f)) || std::signbit(MR::fabs(-0.0))) return 3;
    const std::pair<int, int> native_pair(7, 11);
    const JMath::SinCosEntry<f32> entry;
    if (native_pair.first != 7 || native_pair.second != 11 || entry.a1 != 0 || entry.b1 != 0) {
        return 1;
    }
    const float inputs[][2] = {{1, 1}, {-1, 1}, {1, -1}, {-1, -1}, {0, 0}, {-0.0f, -1.0f}, {1e-30f, 1e30f}};
    for (const auto& input : inputs) {
        const float expected = static_cast<float>(std::atan2(static_cast<double>(input[0]), static_cast<double>(input[1])));
        const float actual = JMath::atan2(input[0], input[1]);
        if (actual != expected || std::signbit(actual) != std::signbit(expected)) {
            return 2;
        }
    }
}
