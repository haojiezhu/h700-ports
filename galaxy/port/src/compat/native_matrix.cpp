#include <revolution/mtx.h>
#include <JSystem/JMath/JMATrigonometric.hpp>

#include <cmath>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

// std::fma sites mirror the paired-single operation order; the target builds with -ffp-contract=off.
namespace {
bool inverse_linear(const Mtx source, Mtx result) {
    const f32 a = source[0][0], b = source[0][1], c = source[0][2];
    const f32 d = source[1][0], e = source[1][1], f = source[1][2];
    const f32 g = source[2][0], h = source[2][1], i = source[2][2];
    result[0][0] = std::fma(e, i, -(h * f));
    result[0][1] = std::fma(h, c, -(b * i));
    result[0][2] = std::fma(b, f, -(e * c));
    result[1][0] = std::fma(f, g, -(i * d));
    result[1][1] = std::fma(i, a, -(c * g));
    result[1][2] = std::fma(c, d, -(f * a));
    result[2][0] = std::fma(d, h, -(e * g));
    result[2][1] = std::fma(b, g, -(a * h));
    result[2][2] = std::fma(a, e, -(b * d));
    const f32 determinant = std::fma(g, result[0][2], std::fma(d, result[0][1], a * result[0][0]));
    // Only an exactly zero determinant fails; a nonzero one can still yield a nonfinite inverse.
    if (determinant == 0.0f) return false;
    const f32 reciprocal = 1.0f / determinant;
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned column = 0; column < 3; ++column) result[row][column] *= reciprocal;
    }
    return true;
}
} // namespace

void PSMTXIdentity(Mtx out) {
    const Mtx identity = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    std::memcpy(out, identity, sizeof(identity));
}

void PSMTXCopy(const Mtx source, Mtx out) { std::memmove(out, source, sizeof(Mtx)); }

void PSMTX44Identity(Mtx44 out) {
    const Mtx44 identity = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    std::memcpy(out, identity, sizeof(identity));
}

void PSMTX44Copy(const Mtx44 source, Mtx44 out) { std::memmove(out, source, sizeof(Mtx44)); }

u32 PSMTXInverse(const Mtx source, Mtx out) {
    Mtx result;
    if (!inverse_linear(source, result)) return 0;
    for (unsigned row = 0; row < 3; ++row) {
        result[row][3] = -std::fma(result[row][2], source[2][3],
                                 std::fma(result[row][1], source[1][3], result[row][0] * source[0][3]));
    }
    std::memcpy(out, result, sizeof(result));
    return 1;
}

u32 PSMTXInvXpose(const Mtx source, Mtx out) {
    Mtx inverse;
    if (!inverse_linear(source, inverse)) return 0;
    Mtx result;
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned column = 0; column < 3; ++column) result[row][column] = inverse[column][row];
        result[row][3] = 0.0f;
    }
    std::memcpy(out, result, sizeof(result));
    return 1;
}

void PSMTXMultVec(const Mtx matrix, const Vec* source, Vec* out) {
    const Vec input = *source;
    f32 result[3];
    for (unsigned row = 0; row < 3; ++row) {
        result[row] = std::fma(matrix[row][2], input.z, matrix[row][0] * input.x) +
                      std::fma(matrix[row][3], 1.0f, matrix[row][1] * input.y);
    }
    *out = {result[0], result[1], result[2]};
}

void PSMTXMultVecSR(const Mtx matrix, const Vec* source, Vec* out) {
    const Vec input = *source;
    f32 result[3];
    for (unsigned row = 0; row < 3; ++row) {
        result[row] = std::fma(matrix[row][2], input.z, matrix[row][0] * input.x + matrix[row][1] * input.y);
    }
    *out = {result[0], result[1], result[2]};
}

void PSMTXMultVecArraySR(const Mtx matrix, const Vec* source, Vec* out, u32 count) {
    for (u32 index = 0; index < count; ++index) {
        const Vec input = source[index];
        const Vec result = {
            std::fma(matrix[0][2], input.z, std::fma(matrix[0][1], input.y, matrix[0][0] * input.x)),
            std::fma(matrix[1][2], input.z, std::fma(matrix[1][1], input.y, matrix[1][0] * input.x)),
            std::fma(matrix[2][2], input.z, matrix[2][0] * input.x) + matrix[2][1] * input.y};
        out[index] = result;
    }
}

void PSMTXTrans(Mtx out, f32 x, f32 y, f32 z) {
    const Mtx result = {{1, 0, 0, x}, {0, 1, 0, y}, {0, 0, 1, z}};
    std::memcpy(out, result, sizeof(result));
}

void PSMTXTransApply(const Mtx source, Mtx out, f32 x, f32 y, f32 z) {
    Mtx result;
    std::memcpy(result, source, sizeof(result));
    result[0][3] = x + result[0][3];
    result[1][3] = y + result[1][3];
    result[2][3] = z + result[2][3];
    std::memcpy(out, result, sizeof(result));
}

void PSMTXScaleApply(const Mtx source, Mtx out, f32 x, f32 y, f32 z) {
#if defined(__aarch64__)
    const float32x4_t r0 = vmulq_n_f32(vld1q_f32(source[0]), x);
    const float32x4_t r1 = vmulq_n_f32(vld1q_f32(source[1]), y);
    const float32x4_t r2 = vmulq_n_f32(vld1q_f32(source[2]), z);
    vst1q_f32(out[0], r0);
    vst1q_f32(out[1], r1);
    vst1q_f32(out[2], r2);
#else
    const f32 scales[] = {x, y, z};
    Mtx result;
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned column = 0; column < 4; ++column) result[row][column] = source[row][column] * scales[row];
    }
    std::memcpy(out, result, sizeof(result));
#endif
}

// JMath's lookup tables, not libm, keep the original angle quantisation.
void PSMTXRotRad(Mtx out, char axis, f32 radians) {
    const f32 sine = JMASinRadian(radians);
    const f32 cosine = JMACosRadian(radians);
    PSMTXRotTrig(out, axis, sine, cosine);
}

void PSMTXRotTrig(Mtx out, char axis, f32 sine, f32 cosine) {
    Mtx result;
    switch (static_cast<unsigned char>(axis) | 0x20) {
    case 'x': {
        const Mtx rotation = {{1, 0, 0, 0}, {0, cosine, -sine, 0}, {0, sine, cosine, 0}};
        std::memcpy(result, rotation, sizeof(result));
        break;
    }
    case 'y': {
        const Mtx rotation = {{cosine, 0, sine, 0}, {0, 1, 0, 0}, {-sine, 0, cosine, 0}};
        std::memcpy(result, rotation, sizeof(result));
        break;
    }
    case 'z': {
        const Mtx rotation = {{cosine, -sine, 0, 0}, {sine, cosine, 0, 0}, {0, 0, 1, 0}};
        std::memcpy(result, rotation, sizeof(result));
        break;
    }
    default: return;
    }
    std::memcpy(out, result, sizeof(result));
}

extern "C" void __PSMTXRotAxisRadInternal(Mtx out, const Vec* axis, f32 sine, f32 cosine) {
    Vec unit;
    PSVECNormalize(axis, &unit);
    const f32 complement = 1.0f - cosine;
    const f32 tx = unit.x * complement, ty = unit.y * complement, tz = unit.z * complement;
    const f32 sx = unit.x * sine, sy = unit.y * sine;
    const f32 xy = tx * unit.y, xz = tx * unit.z, yz = ty * unit.z;
    const Mtx result = {{tx * unit.x + cosine, -std::fma(unit.z, sine, -xy), xz + sy, 0},
                        {std::fma(unit.z, sine, xy), ty * unit.y + cosine, -sx + yz, 0},
                        {xz + -sy, sx + yz, tz * unit.z + cosine, 0}};
    std::memcpy(out, result, sizeof(result));
}

void PSMTXQuat(Mtx out, const Quaternion* quaternion) {
    const Quaternion q = *quaternion;
    const f32 xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const f32 norm = std::fma(q.z, q.z, xx) + std::fma(q.w, q.w, yy);
    const f32 scale = (1.0f / norm) * 2.0f;
    const f32 zw = q.z * q.w, yw = q.y * q.w, xw = q.x * q.w;
    const f32 xz_yw = std::fma(q.x, q.z, yw), yz_xw = std::fma(q.y, q.z, xw);
    const Mtx result = {{-std::fma(zz + yy, scale, -1.0f), std::fma(q.x, q.y, -zw) * scale, xz_yw * scale, 0},
                        {std::fma(q.x, q.y, zw) * scale, -std::fma(zz + xx, scale, -1.0f), -std::fma(xw, 2.0f, -yz_xw) * scale, 0},
                        {-std::fma(yw, 2.0f, -xz_yw) * scale, yz_xw * scale, -std::fma(xx + yy, scale, -1.0f), 0}};
    std::memcpy(out, result, sizeof(result));
}
