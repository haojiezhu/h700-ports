#include "compat/native_math.hpp"

#include <JSystem/JMath/JMath.hpp>
#include <cmath>
#include <cstring>
#include <limits>

namespace galaxy::compat {
std::int32_t truncate_word(float value) {
    if (std::isnan(value) || value <= -2147483648.0f)
        return std::numeric_limits<std::int32_t>::min();
    if (value >= 2147483648.0f)
        return std::numeric_limits<std::int32_t>::max();
    return static_cast<std::int32_t>(value);
}

float reciprocal_sqrt(float value) {
    return static_cast<float>(1.0 / std::sqrt(static_cast<double>(value)));
}
} // namespace galaxy::compat

u32 __cntlzw(u32 value) { return value ? static_cast<u32>(__builtin_clz(value)) : 32u; }

f32 __frsqrte(f32 value) { return galaxy::compat::reciprocal_sqrt(value); }

f32 JMAHermiteInterpolation(f32 time, f32 start, f32 start_value, f32 start_tangent,
                           f32 end, f32 end_value, f32 end_tangent) {
    const f32 delta = time - start;
    const f32 duration = end - start;
    const f32 u = delta / duration;
    const f32 squared = u * u;
    const f32 twice = u + u;
    const f32 blend = squared - u;
    const f32 difference = start_value - end_value;
    f32 value = std::fma(twice, blend, -squared);
    f32 tangent = std::fma(start_tangent, blend, start_tangent);
    value = std::fma(value, difference, start_value);
    tangent = std::fma(end_tangent, blend, tangent);
    tangent = std::fma(u, start_tangent, -tangent);
    return -std::fma(delta, tangent, -value);
}

namespace JMathInlineVEC {
void PSVECCopy(const Vec* source, Vec* destination) { *destination = *source; }
void PSVECAdd(const Vec* a, const Vec* b, Vec* out) {
    const Vec result = {a->x + b->x, a->y + b->y, a->z + b->z};
    *out = result;
}
void PSVECSubtract(const Vec* a, const Vec* b, Vec* out) {
    const Vec result = {a->x - b->x, a->y - b->y, a->z - b->z};
    *out = result;
}
void PSVECMultiply(const Vec* a, const Vec* b, Vec* out) {
    const Vec result = {a->x * b->x, a->y * b->y, a->z * b->z};
    *out = result;
}
f32 PSVECDotProduct(const Vec* a, const Vec* b) {
    const f32 yz0 = a->y * b->y;
    const f32 yz1 = a->z * b->z;
    return std::fma(a->x, b->x, yz0) + yz1;
}
f32 PSVECSquareMag(const Vec* value) {
    const f32 x_squared = value->x * value->x;
    const f32 y_squared = value->y * value->y;
    return std::fma(value->z, value->z, x_squared) + y_squared;
}
void PSVECNegate(const Vec* source, Vec* destination) {
    const Vec result = {-source->x, -source->y, -source->z};
    *destination = result;
}
f32 PSVECSquareDistance(const Vec* a, const Vec* b) {
    const f32 x = a->x - b->x;
    const f32 y = a->y - b->y;
    const f32 z = a->z - b->z;
    const f32 y_squared = y * y;
    const f32 z_squared = z * z;
    return std::fma(x, x, y_squared) + z_squared;
}
} // namespace JMathInlineVEC

namespace {
f32 refined_reciprocal_sqrt(f32 squared) {
    const f32 estimate = __frsqrte(squared);
    // Below the normal range the estimate's square overflows a float. Gekko keeps these
    // magnitudes finite; without this a Star Ball at rest (momentum near 5e-20) turns NaN.
    if (squared < std::numeric_limits<f32>::min()) {
        const double wide = estimate;
        return static_cast<f32>(wide * 0.5 * (3.0 - wide * wide * squared));
    }
    const f32 estimate_squared = estimate * estimate;
    const f32 half_estimate = estimate * 0.5f;
    const f32 correction = -std::fma(estimate_squared, squared, -3.0f);
    return correction * half_estimate;
}
} // namespace

void PSVECAdd(const Vec* a, const Vec* b, Vec* out) { JMathInlineVEC::PSVECAdd(a, b, out); }
void PSVECSubtract(const Vec* a, const Vec* b, Vec* out) { JMathInlineVEC::PSVECSubtract(a, b, out); }
void PSVECScale(const Vec* source, Vec* destination, f32 scale) {
    const Vec result = {source->x * scale, source->y * scale, source->z * scale};
    *destination = result;
}
f32 PSVECDotProduct(const Vec* a, const Vec* b) { return JMathInlineVEC::PSVECDotProduct(a, b); }
void PSVECNormalize(const Vec* source, Vec* destination) {
    const f32 scale = refined_reciprocal_sqrt(JMathInlineVEC::PSVECSquareMag(source));
    PSVECScale(source, destination, scale);
}
f32 PSVECMag(const Vec* value) {
    const f32 squared = JMathInlineVEC::PSVECSquareMag(value);
    return squared == 0.0f ? squared : squared * refined_reciprocal_sqrt(squared);
}
f32 PSVECDistance(const Vec* a, const Vec* b) {
    const f32 squared = JMathInlineVEC::PSVECSquareDistance(a, b);
    return squared == 0.0f ? squared : squared * refined_reciprocal_sqrt(squared);
}
void PSVECCrossProduct(const Vec* a, const Vec* b, Vec* out) {
    const f32 bx_az = b->x * a->z;
    const f32 by_az = b->y * a->z;
    const f32 by_ax = b->y * a->x;
    const Vec result = {std::fma(a->y, b->z, -by_az),
                        -std::fma(a->x, b->z, -bx_az),
                        -std::fma(a->y, b->x, -by_ax)};
    *out = result;
}
void PSMTXScale(Mtx out, f32 x, f32 y, f32 z) {
    const Mtx result = {{x, 0, 0, 0}, {0, y, 0, 0}, {0, 0, z, 0}};
    std::memcpy(out, result, sizeof(result));
}
void PSMTXConcat(const Mtx a, const Mtx b, Mtx out) {
    Mtx result;
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            f32 value = b[0][column] * a[row][0];
            value = std::fma(b[1][column], a[row][1], value);
            value = std::fma(b[2][column], a[row][2], value);
            if (column >= 2) value = std::fma(column == 3 ? 1.0f : 0.0f, a[row][3], value);
            result[row][column] = value;
        }
    }
    std::memcpy(out, result, sizeof(result));
}
