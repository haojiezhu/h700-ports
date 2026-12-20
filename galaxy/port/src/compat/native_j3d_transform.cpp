#include <JSystem/J3DGraphBase/J3DTransform.hpp>

#include <cmath>
#include <cstring>

void J3DPSCalcInverseTranspose(Mtx source, Mtx33 destination) {
    Mtx result;
    if (!PSMTXInvXpose(source, result)) return;
    for (unsigned row = 0; row < 3; ++row)
        std::memcpy(destination[row], result[row], sizeof(result[row][0]) * 3);
}

void J3DScaleNrmMtx(Mtx matrix, const Vec& scale) {
    for (unsigned row = 0; row < 3; ++row) {
        // The PPC 3x4 routine reloads scale before each row's stores.
        const Vec factors = scale;
        const f32 x = matrix[row][0] * factors.x;
        const f32 y = matrix[row][1] * factors.y;
        const f32 z = matrix[row][2] * factors.z;
        matrix[row][0] = x;
        matrix[row][1] = y;
        matrix[row][2] = z;
    }
}

void J3DScaleNrmMtx33(Mtx33 matrix, const Vec& scale) {
    const Vec factors = scale;
    Mtx33 result;
    for (unsigned row = 0; row < 3; ++row) {
        result[row][0] = matrix[row][0] * factors.x;
        result[row][1] = matrix[row][1] * factors.y;
        result[row][2] = matrix[row][2] * factors.z;
    }
    std::memcpy(matrix, result, sizeof(result));
}

void J3DMtxProjConcat(Mtx left, Mtx right, Mtx destination) {
    // Petari's effect matrices provide four rows despite the decayed Mtx parameter.
    for (unsigned row = 0; row < 3; ++row) {
        const f32 a = left[row][0], b = left[row][1], c = left[row][2], d = left[row][3];
        for (unsigned column = 0; column < 4; column += 2) {
            const f32 x = std::fma(d, right[3][column],
                std::fma(c, right[2][column], std::fma(b, right[1][column], a * right[0][column])));
            const f32 y = std::fma(d, right[3][column + 1],
                std::fma(c, right[2][column + 1], std::fma(b, right[1][column + 1], a * right[0][column + 1])));
            destination[row][column] = x;
            destination[row][column + 1] = y;
        }
    }
}
