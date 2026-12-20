#include <JSystem/J3DGraphBase/J3DTransform.hpp>
#include <JSystem/J3DGraphBase/J3DDrawBuffer.hpp>
#include <JSystem/J3DGraphBase/J3DStruct.hpp>
void J3DPSMtx33Copy(Mtx3P, Mtx3P);

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {
void require(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}
void near(f32 value, long double expected, long double tolerance, const char* message) {
    require(std::isfinite(value) && std::fabs(value - expected) <= tolerance, message);
}
void matrix_service_paths() {
    struct Guarded { u32 before;Mtx33 matrix;u32 after; } out{0x12345678,{},0x90abcdef};
    Mtx source={{1,2,3,100},{4,5,6,200},{7,8,9,300}};
    const Mtx33 expected={{1,2,3},{4,5,6},{7,8,9}};
    J3DPSMtx33CopyFrom34(source,out.matrix);
    require(!std::memcmp(out.matrix,expected,sizeof(expected)),"actual shape normal matrix 3x4-to-3x3 copy");
    Mtx33 other={{-1,-2,-3},{-4,-5,-6},{-7,-8,-9}};
    J3DPSMtx33Copy(other,out.matrix);
    require(!std::memcmp(other,out.matrix,sizeof(other)),"actual shape compact normal matrix copy");
    require(out.before==0x12345678&&out.after==0x90abcdef,"shape matrix copy canaries");
    Mtx overlapping;std::memcpy(overlapping,source,sizeof(source));
    J3DPSMtx33CopyFrom34(overlapping,reinterpret_cast<Mtx3P>(overlapping));
    require(!std::memcmp(overlapping,expected,sizeof(expected)),"shape normal copy source/destination overlap");
    std::array<float,12> compact{1,2,3,4,5,6,7,8,9,10,11,12};
    J3DPSMtx33Copy(reinterpret_cast<Mtx3P>(compact.data()),reinterpret_cast<Mtx3P>(compact.data()+1));
    for(unsigned i=0;i<9;++i)require(compact[i+1]==float(i+1),"compact normal copy overlapping store order");
    J3DTexMtxInfo info{};for(auto& row:info.mEffectMtx)for(auto& x:row)x=12345;
    info.setEffectMtx(source);
    require(!std::memcmp(info.mEffectMtx,source,sizeof(source)),"effect matrix must copy all affine rows");
    require(info.mEffectMtx[3][0]==0&&info.mEffectMtx[3][1]==0&&info.mEffectMtx[3][2]==0&&info.mEffectMtx[3][3]==1,"effect matrix homogeneous row");
    Vec point={3,-2,5};require(J3DCalcZValue(source,point)==350,"draw sorting depth uses matrix Z row");
    point={0,0,0};require(J3DCalcZValue(source,point)==300,"draw sorting includes translation");
}
void inverse_transpose() {
    std::uint32_t random = 0x31415926;
    auto sample = [&] { random = random * 1664525u + 1013904223u; return (int(random >> 16) - 32768) / 16384.0f; };
    long double maximum = 0;
    for (unsigned fixture = 0; fixture < 300; ++fixture) {
        Mtx matrix, saved;
        for (auto& row : matrix) for (auto& value : row) value = sample();
        for (unsigned i = 0; i < 3; ++i) matrix[i][i] += 6;
        std::memcpy(saved, matrix, sizeof(matrix));
        struct Guarded { std::uint32_t before; Mtx33 matrix; std::uint32_t after; } output{0x12345678, {}, 0xabcdef01};
        J3DPSCalcInverseTranspose(matrix, output.matrix);
        require(output.before == 0x12345678 && output.after == 0xabcdef01, "compact inverse transpose bounds");
        require(std::memcmp(matrix, saved, sizeof(matrix)) == 0, "inverse transpose mutated source");
        for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 3; ++column) {
            long double dot = 0;
            for (unsigned k = 0; k < 3; ++k) dot += static_cast<long double>(matrix[k][row]) * output.matrix[k][column];
            maximum = std::max(maximum, std::fabs(dot - (row == column)));
            require(std::fabs(dot - (row == column)) < 4e-7L, "A transpose times normal matrix must be identity");
        }
        matrix[0][3] = std::numeric_limits<float>::quiet_NaN();
        matrix[1][3] = std::numeric_limits<float>::infinity();
        Mtx33 changed_translation;
        J3DPSCalcInverseTranspose(matrix, changed_translation);
        require(std::memcmp(changed_translation, output.matrix, sizeof(Mtx33)) == 0, "normal transform consumed translation");
        std::memcpy(matrix, saved, sizeof(matrix));
        J3DPSCalcInverseTranspose(matrix, reinterpret_cast<f32 (*)[3]>(matrix));
        require(std::memcmp(matrix, output.matrix, sizeof(Mtx33)) == 0, "overlapping inverse transpose output");
        require(std::memcmp(reinterpret_cast<char*>(matrix) + sizeof(Mtx33), reinterpret_cast<char*>(saved) + sizeof(Mtx33),
                            sizeof(Mtx) - sizeof(Mtx33)) == 0, "compact inverse transpose overwrote trailing input");
    }
    Mtx singular = {{1, 2, 3, 4}, {1, 2, 3, 5}, {0, 0, -0.0f, 6}};
    Mtx33 output, before;
    std::memset(output, 0xa5, sizeof(output)); std::memcpy(before, output, sizeof(output));
    J3DPSCalcInverseTranspose(singular, output);
    require(std::memcmp(before, output, sizeof(output)) == 0, "singular transform must not publish output");
    Mtx saved; std::memcpy(saved, singular, sizeof(saved));
    J3DPSCalcInverseTranspose(singular, reinterpret_cast<f32 (*)[3]>(singular));
    require(std::memcmp(saved, singular, sizeof(saved)) == 0, "singular alias must remain unchanged");
    Mtx small = {{1, 1, 0, 0}, {1, 0x1.000002p0f, 0, 0}, {0, 0, 1, 0}};
    J3DPSCalcInverseTranspose(small, output);
    near(output[0][0], 8388609, 0, "nonzero determinant must not be epsilon-clamped");
    near(output[1][0], -8388608, 0, "near-singular compact inverse transpose");
    std::printf("J3D normal identity maximum residual %.3Le across 300 conditioned matrices\n", maximum);
}
void normal_scaling() {
    const Vec scale{2, -3, 0};
    Mtx matrix = {{1, 2, 3, 11}, {4, 5, 6, -22}, {7, 8, 9, 33}};
    const Mtx expected = {{2, -6, 0, 11}, {8, -15, 0, -22}, {14, -24, 0, 33}};
    J3DScaleNrmMtx(matrix, scale);
    require(std::memcmp(matrix, expected, sizeof(matrix)) == 0, "normal scale must multiply columns and preserve translation");
    const std::array<std::uint32_t, 3> bits{0x7fc01234, 0x80000000, 0x7f800000};
    for (unsigned row = 0; row < 3; ++row) std::memcpy(&matrix[row][3], &bits[row], sizeof(f32));
    J3DScaleNrmMtx(matrix, Vec{1, 1, 1});
    for (unsigned row = 0; row < 3; ++row)
        require(std::memcmp(&matrix[row][3], &bits[row], sizeof(f32)) == 0, "normal scaling must not read or rewrite translation bits");
    struct Guarded { std::uint32_t before; Mtx33 matrix; std::uint32_t after; } compact{0x12345678, {{1, 2, 3}, {4, 5, 6}, {7, 8, 9}}, 0xabcdef01};
    const Mtx33 compact_expected = {{2, -6, 0}, {8, -15, 0}, {14, -24, 0}};
    J3DScaleNrmMtx33(compact.matrix, scale);
    require(std::memcmp(compact.matrix, compact_expected, sizeof(Mtx33)) == 0, "compact column scaling");
    require(compact.before == 0x12345678 && compact.after == 0xabcdef01, "compact normal scale bounds");
}
void projection_concat() {
    Mtx left = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}};
    Mtx44 right = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}, {13, 14, 15, 16}};
    const Mtx expected = {{90, 100, 110, 120}, {202, 228, 254, 280}, {314, 356, 398, 440}};
    struct Guarded { std::uint32_t before; Mtx matrix; std::uint32_t after; } output{0x12345678, {}, 0xabcdef01};
    J3DMtxProjConcat(left, right, output.matrix);
    require(std::memcmp(output.matrix, expected, sizeof(expected)) == 0, "projection concatenation requires all four right rows");
    require(output.before == 0x12345678 && output.after == 0xabcdef01, "projection output bounds");
    J3DMtxProjConcat(left, right, left);
    require(std::memcmp(left, expected, sizeof(expected)) == 0, "projection destination may alias left input");
    Mtx original = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}};
    const Mtx sequential = {{90, 100, 110, 120}, {647, 718, 789, 860}, {7535, 8358, 9181, 10004}};
    J3DMtxProjConcat(original, right, right);
    require(std::memcmp(right, sequential, sizeof(sequential)) == 0, "projection right alias must retain original row-store order");
    require(right[3][0] == 13 && right[3][3] == 16, "projection output must not write right operand fourth row");
    Mtx fused = {{-16785408, 4097, 0, 0}, {-16785408, 4097, 0, 0}, {-16785408, 4097, 0, 0}};
    Mtx44 terms = {{1, 1, 1, 1}, {4097, 4097, 4097, 4097}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    J3DMtxProjConcat(fused, terms, output.matrix);
    for (const auto& row : output.matrix) for (auto value : row) require(value == 1, "projection fused accumulation order");
    std::uint32_t random = 0x27182818;
    auto sample = [&] { random = random * 1664525u + 1013904223u; return (int(random >> 16) - 32768) / 8192.0f; };
    for (unsigned fixture = 0; fixture < 300; ++fixture) {
        for (auto& row : left) for (auto& value : row) value = sample();
        for (auto& row : terms) for (auto& value : row) value = sample();
        J3DMtxProjConcat(left, terms, output.matrix);
        for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column) {
            long double reference = 0;
            for (unsigned k = 0; k < 4; ++k) reference += static_cast<long double>(left[row][k]) * terms[k][column];
            near(output.matrix[row][column], reference, 6e-6L, "projection product against independent long-double dot product");
        }
    }
}
}
int main() {
    matrix_service_paths(); inverse_transpose(); normal_scaling(); projection_concat();
    Mtx result; J3DGetTranslateRotateMtx(0, 0, 0, 3, -5, 7, result);
    require(result[0][0] == 1 && result[1][1] == 1 && result[2][2] == 1 && result[0][3] == 3 && result[1][3] == -5 && result[2][3] == 7,
            "retained Petari transform translation unit must link and execute");
    std::puts("J3D native transform tests passed");
}
