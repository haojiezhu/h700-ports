#include <revolution/mtx.h>
#include <JSystem/JMath/JMATrigonometric.hpp>
#include "compat/native_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

extern "C" int native_matrix_c_contract(void);

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "Native matrix check failed: %s\n", message);
        std::abort();
    }
}
void close(f32 actual, long double expected, long double tolerance, const char* message) {
    require(std::isfinite(actual) && std::fabs(actual - expected) <= tolerance, message);
}
void vector_is(const Vec& vector, f32 x, f32 y, f32 z, const char* message) {
    require(vector.x == x && vector.y == y && vector.z == z, message);
}
void matrix_close(const Mtx matrix, const long double expected[3][4], long double tolerance, const char* message) {
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned column = 0; column < 4; ++column)
            close(matrix[row][column], expected[row][column], tolerance, message);
}

void angle_conversion() {
    using galaxy::compat::truncate_word;
    require(truncate_word(83443.75f) == 83443 && truncate_word(-83443.75f) == -83443,
            "fctiwz truncates before narrowing table indices");
    require(truncate_word(2147483648.0f) == INT32_MAX &&
            truncate_word(-2147483648.0f) == INT32_MIN &&
            truncate_word(std::numeric_limits<float>::infinity()) == INT32_MAX &&
            truncate_word(-std::numeric_limits<float>::infinity()) == INT32_MIN &&
            truncate_word(std::numeric_limits<float>::quiet_NaN()) == INT32_MIN,
            "fctiwz saturation and NaN result bits");
    for (float angle : {-7200.0f,-1440.0f,-32.0f,32.0f,1440.0f,7200.0f}) {
        auto& table = JMath::sSinCosTable;
        close(table.sinRadian(angle), std::sin(static_cast<long double>(angle)), 0.0008L,
              "wide radian angle stays within float-product and lookup error");
        close(table.cosDegree(angle), std::cos(static_cast<long double>(angle)*std::acos(-1.0L)/180), 0.0004L,
              "wide degree angle wraps without a float-to-u16 conversion");
        close(table.sinLap(angle), 0, 0.000001L, "integer turns wrap to zero");
    }
}

void copies_and_simple_transforms() {
    Mtx matrix;
    PSMTXIdentity(matrix);
    const long double identity[3][4] = {{1,0,0,0}, {0,1,0,0}, {0,0,1,0}};
    matrix_close(matrix, identity, 0, "affine identity");
    Mtx44 full;
    PSMTX44Identity(full);
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned column = 0; column < 4; ++column)
            require(full[row][column] == (row == column ? 1 : 0), "4x4 identity");
    std::array<std::uint32_t,16> words{};
    for (unsigned i = 0; i < words.size(); ++i) words[i] = 0x3f800000 + i;
    words[0] = 0x80000000; words[7] = 0x7fc01234;
    std::memcpy(full, words.data(), sizeof(full));
    Mtx44 copy;
    PSMTX44Copy(full, copy);
    require(std::memcmp(full, copy, sizeof(copy)) == 0, "4x4 copy preserves NaN payload and negative zero");
    PSMTX44Copy(copy, copy);
    require(std::memcmp(full, copy, sizeof(copy)) == 0, "4x4 self copy");
    std::memcpy(matrix, words.data(), sizeof(matrix));
    Mtx affine_copy;
    PSMTXCopy(matrix, affine_copy);
    PSMTXCopy(affine_copy, affine_copy);
    require(std::memcmp(matrix, affine_copy, sizeof(matrix)) == 0, "affine copy and self copy preserve raw bits");

    PSMTXTrans(matrix, 4, -5, 6);
    const long double translation[3][4] = {{1,0,0,4}, {0,1,0,-5}, {0,0,1,6}};
    matrix_close(matrix, translation, 0, "translation matrix");
    const Mtx dense = {{1,2,3,4}, {5,6,7,8}, {9,10,11,12}};
    PSMTXTransApply(dense, matrix, 10, -20, 30);
    const long double translated[3][4] = {{1,2,3,14}, {5,6,7,-12}, {9,10,11,42}};
    matrix_close(matrix, translated, 0, "translation apply adds to final column in destination coordinates");
    PSMTXCopy(dense, matrix);
    PSMTXTransApply(matrix, matrix, 10, -20, 30);
    matrix_close(matrix, translated, 0, "translation apply in place");
    PSMTXScaleApply(dense, matrix, 2, -3, 4);
    const long double scaled[3][4] = {{2,4,6,8}, {-15,-18,-21,-24}, {36,40,44,48}};
    matrix_close(matrix, scaled, 0, "scale apply scales rows including translation");
    PSMTXCopy(dense, matrix);
    PSMTXScaleApply(matrix, matrix, 2, -3, 4);
    matrix_close(matrix, scaled, 0, "scale apply in place");
}

void vector_transforms() {
    const Mtx matrix = {{2,-3,4,5}, {-6,7,-8,9}, {10,-11,12,-13}};
    const Vec source{3,-2,1};
    Vec output;
    PSMTXMultVec(matrix, &source, &output);
    vector_is(output, 21,-31,51, "affine vector transform");
    output = source;
    PSMTXMultVec(matrix, &output, &output);
    vector_is(output, 21,-31,51, "affine vector transform in place");
    PSMTXMultVecSR(matrix, &source, &output);
    vector_is(output, 16,-40,64, "linear vector transform ignores translation");
    output = source;
    PSMTXMultVecSR(matrix, &output, &output);
    vector_is(output, 16,-40,64, "linear vector transform in place");
    const Mtx cancellation = {{-16785408,-1,4097,0}, {-16785408,-1,4097,0}, {-16785408,-1,4097,0}};
    const Vec operands{1,1,4097};
    PSMTXMultVec(cancellation, &operands, &output);
    vector_is(output, 0,0,0, "affine transform sums xz and y-translation lanes");
    PSMTXMultVecSR(cancellation, &operands, &output);
    vector_is(output, 1,1,1, "single linear transform sums rounded xy before fused z");
    PSMTXMultVecArraySR(cancellation, &operands, &output, 1);
    vector_is(output, 1,1,0, "array transform preserves distinct xy and z lane accumulation");
    const Mtx fused_y = {{-16785408,4097,0,0}, {-16785408,4097,0,0}, {-16785408,4097,0,0}};
    const Vec y_operands{1,4097,0};
    PSMTXMultVecArraySR(fused_y, &y_operands, &output, 1);
    vector_is(output, 1,1,0, "array xy rows fuse y multiplication");

    const Vec sentinel{1001,1002,1003};
    for (u32 count : {0u,1u,2u,9u}) {
        std::array<Vec,11> input{}, result{};
        result.fill(sentinel);
        for (unsigned index = 0; index < input.size(); ++index) input[index] = {f32(index), f32(2*index+1), f32(3*index-2.0f)};
        PSMTXMultVecArraySR(matrix, input.data()+1, result.data()+1, count);
        vector_is(result[0], 1001,1002,1003, "array prefix canary");
        vector_is(result[count+1], 1001,1002,1003, "array suffix canary");
        for (unsigned index = 1; index <= count; ++index) {
            const Vec& v = input[index];
            vector_is(result[index], 2*v.x-3*v.y+4*v.z, -6*v.x+7*v.y-8*v.z, 10*v.x-11*v.y+12*v.z,
                      "array output follows independent integer linear transform");
        }
        auto in_place = input;
        PSMTXMultVecArraySR(matrix, in_place.data()+1, in_place.data()+1, count);
        require(std::memcmp(in_place.data()+1, result.data()+1, count*sizeof(Vec)) == 0, "array exact in-place alias");
        require(std::memcmp(&in_place[0], &input[0], sizeof(Vec)) == 0 &&
                std::memcmp(&in_place[count+1], &input[count+1], sizeof(Vec)) == 0, "in-place array canaries");
    }
    PSMTXMultVecArraySR(nullptr, nullptr, nullptr, 0);
}

void reference_inverse(const Mtx input, long double inverse[3][4]) {
    long double augmented[4][8]{};
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column)
            augmented[row][column] = row == 3 ? (column == 3 ? 1 : 0) : input[row][column];
        augmented[row][row+4] = 1;
    }
    for (unsigned column = 0; column < 4; ++column) {
        unsigned pivot = column;
        for (unsigned row = column+1; row < 4; ++row)
            if (std::fabs(augmented[row][column]) > std::fabs(augmented[pivot][column])) pivot = row;
        require(augmented[pivot][column] != 0, "reference inverse is nonsingular");
        for (unsigned k = 0; k < 8; ++k) std::swap(augmented[column][k], augmented[pivot][k]);
        const long double divisor = augmented[column][column];
        for (long double& value : augmented[column]) value /= divisor;
        for (unsigned row = 0; row < 4; ++row) {
            if (row == column) continue;
            const long double multiplier = augmented[row][column];
            for (unsigned k = 0; k < 8; ++k) augmented[row][k] -= multiplier * augmented[column][k];
        }
    }
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned column = 0; column < 4; ++column) inverse[row][column] = augmented[row][column+4];
}

void inverses() {
    std::uint32_t random = 0x31415926;
    auto sample = [&]() {
        random = random*1664525u + 1013904223u;
        return (static_cast<int>(random >> 16)-32768)/16384.0f;
    };
    long double largest_error = 0;
    for (unsigned fixture = 0; fixture < 300; ++fixture) {
        Mtx input, inverse, transpose, alias;
        for (auto& row : input) for (f32& value : row) value = sample();
        for (unsigned i = 0; i < 3; ++i) input[i][i] += 6;
        long double reference[3][4];
        reference_inverse(input, reference);
        require(PSMTXInverse(input, inverse) == 1, "nonsingular inverse returns one");
        require(PSMTXInvXpose(input, transpose) == 1, "nonsingular inverse transpose returns one");
        for (unsigned row = 0; row < 3; ++row) {
            for (unsigned column = 0; column < 4; ++column) {
                const long double error = std::fabs(inverse[row][column]-reference[row][column]);
                largest_error = std::max(largest_error, error);
                close(inverse[row][column], reference[row][column], 3e-7L, "inverse against pivoted long-double elimination");
            }
            for (unsigned column = 0; column < 3; ++column)
                require(transpose[row][column] == inverse[column][row], "normal matrix is inverse transpose");
            require(transpose[row][3] == 0, "inverse transpose has no translation");
        }
        PSMTXCopy(input, alias);
        require(PSMTXInverse(alias, alias) == 1 && std::memcmp(alias, inverse, sizeof(alias)) == 0, "inverse in-place alias");
        PSMTXCopy(input, alias);
        require(PSMTXInvXpose(alias, alias) == 1 && std::memcmp(alias, transpose, sizeof(alias)) == 0, "inverse transpose in-place alias");
    }
    const Mtx singular = {{1,2,3,4}, {1,2,3,5}, {0,0,-0.0f,6}};
    Mtx destination;
    std::memset(destination, 0xa5, sizeof(destination));
    Mtx saved;
    std::memcpy(saved, destination, sizeof(saved));
    require(PSMTXInverse(singular, destination) == 0 && std::memcmp(saved,destination,sizeof(saved)) == 0,
            "singular inverse leaves destination untouched");
    require(PSMTXInvXpose(singular, destination) == 0 && std::memcmp(saved,destination,sizeof(saved)) == 0,
            "singular inverse transpose leaves destination untouched");
    PSMTXCopy(singular, destination);
    require(PSMTXInverse(destination, destination) == 0 && std::memcmp(singular,destination,sizeof(destination)) == 0,
            "singular in-place inverse unchanged");
    require(PSMTXInvXpose(destination, destination) == 0 && std::memcmp(singular,destination,sizeof(destination)) == 0,
            "singular in-place inverse transpose unchanged");
    const Mtx near_singular = {{1,1,0,0}, {1,0x1.000002p0f,0,0}, {0,0,1,0}};
    require(PSMTXInverse(near_singular, destination) == 1, "nonzero small determinant is not epsilon-clamped");
    const long double near_expected[3][4] = {{8388609,-8388608,0,0}, {-8388608,8388608,0,0}, {0,0,1,0}};
    matrix_close(destination, near_expected, 0, "near singular inverse");
    const Mtx tiny = {{1e-8f,0,0,0}, {0,1e-8f,0,0}, {0,0,1e-8f,0}};
    require(PSMTXInverse(tiny, destination) == 1, "small normal determinant inverse");
    close(destination[0][0], 1.0L/tiny[0][0], 16, "small normal determinant reciprocal");
    const Mtx underflow = {{1e-20f,0,0,0}, {0,1e-20f,0,0}, {0,0,1e-20f,0}};
    require(PSMTXInverse(underflow, destination) == 0, "f32 determinant underflow is a singular return");
    Mtx nonfinite;
    PSMTXIdentity(nonfinite);
    nonfinite[0][0] = std::numeric_limits<f32>::quiet_NaN();
    require(PSMTXInverse(nonfinite, destination) == 1 && std::isnan(destination[0][0]), "NaN determinant propagates without false singular return");
    nonfinite[0][0] = std::numeric_limits<f32>::infinity();
    require(PSMTXInverse(nonfinite, destination) == 1 && std::isnan(destination[1][1]), "infinite matrix exposes nonfinite output");
    std::printf("matrix inverse maximum absolute error %.3Le across 300 conditioned fixtures\n", largest_error);
}

void rotations() {
    const char axes[] = {'x','y','z','X','Y','Z'};
    for (char axis : axes) for (float radians : {-6.0f,-3.0f,-1.0f,0.0f,1.0f,3.0f,6.0f}) {
        Mtx matrix; PSMTXRotRad(matrix,axis,radians);
        const long double sn=std::sin(static_cast<long double>(radians));
        const long double cs=std::cos(static_cast<long double>(radians));
        const long double x[3][4]={{1,0,0,0},{0,cs,-sn,0},{0,sn,cs,0}};
        const long double y[3][4]={{cs,0,sn,0},{0,1,0,0},{-sn,0,cs,0}};
        const long double z[3][4]={{cs,-sn,0,0},{sn,cs,0,0},{0,0,1,0}};
        matrix_close(matrix,(axis|0x20)=='x'?x:(axis|0x20)=='y'?y:z,0.0004L,
                     "original radian table rotation within one lookup step");
    }
    for (char axis : axes) {
        Mtx matrix;
        PSMTXRotTrig(matrix, axis, 1, 0);
        Vec x{1,0,0}, y{0,1,0}, z{0,0,1};
        PSMTXMultVecSR(matrix, &x, &x);
        PSMTXMultVecSR(matrix, &y, &y);
        PSMTXMultVecSR(matrix, &z, &z);
        switch (axis | 0x20) {
        case 'x': vector_is(x,1,0,0,"x axis fixed"); vector_is(y,0,0,1,"x turn y to z"); vector_is(z,0,-1,0,"x turn z to negative y"); break;
        case 'y': vector_is(y,0,1,0,"y axis fixed"); vector_is(z,1,0,0,"y turn z to x"); vector_is(x,0,0,-1,"y turn x to negative z"); break;
        case 'z': vector_is(z,0,0,1,"z axis fixed"); vector_is(x,0,1,0,"z turn x to y"); vector_is(y,-1,0,0,"z turn y to negative x"); break;
        }
        Mtx saved;
        PSMTXCopy(matrix, saved);
        PSMTXRotTrig(matrix, '?', 0, 1);
        require(std::memcmp(saved,matrix,sizeof(matrix)) == 0, "unknown rotation axis leaves destination unchanged");
    }
    for (Vec axis : {Vec{1,2,-3}, Vec{0,17,0}, Vec{-5,2,1}}) {
        const long double norm = std::sqrt(static_cast<long double>(axis.x)*axis.x +
                                           static_cast<long double>(axis.y)*axis.y + static_cast<long double>(axis.z)*axis.z);
        const long double n[] = {axis.x/norm,axis.y/norm,axis.z/norm};
        for (f32 radians : {0.0f,0.3f,-1.2f,3.1415927f}) {
            Mtx matrix;
            PSMTXRotAxisRad(matrix, &axis, radians);
            const long double c = std::cos(static_cast<long double>(radians)), s = std::sin(static_cast<long double>(radians));
            const long double cross[3][3] = {{0,-n[2],n[1]}, {n[2],0,-n[0]}, {-n[1],n[0],0}};
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned column = 0; column < 3; ++column)
                    close(matrix[row][column], c*(row==column) + (1-c)*n[row]*n[column] + s*cross[row][column],
                          5e-7L, "normalized arbitrary-axis rotation against Rodrigues formula");
                require(matrix[row][3] == 0, "axis rotation translation zero");
            }
        }
    }
    const Vec zero{};
    Mtx matrix;
    PSMTXRotAxisRad(matrix, &zero, 0);
    require(std::isnan(matrix[0][0]) && std::isnan(matrix[1][1]) && std::isnan(matrix[2][2]), "zero rotation axis is not silently replaced");
}

void quaternion_matrices() {
    for (Quaternion q : {Quaternion{0,0,0,1}, Quaternion{0,0,1,1}, Quaternion{1,2,3,4}, Quaternion{-2,-4,-6,-8}}) {
        Mtx matrix;
        PSMTXQuat(matrix, &q);
        const long double x=q.x,y=q.y,z=q.z,w=q.w;
        const long double norm=x*x+y*y+z*z+w*w;
        const long double expected[3][4] = {{1-2*(y*y+z*z)/norm, 2*(x*y-z*w)/norm, 2*(x*z+y*w)/norm, 0},
                                           {2*(x*y+z*w)/norm, 1-2*(x*x+z*z)/norm, 2*(y*z-x*w)/norm, 0},
                                           {2*(x*z-y*w)/norm, 2*(y*z+x*w)/norm, 1-2*(x*x+y*y)/norm, 0}};
        matrix_close(matrix,expected,2e-7L,"quaternion matrix normalizes non-unit input");
        for (unsigned a=0; a<3; ++a) for (unsigned b=0; b<3; ++b) {
            const long double dot=static_cast<long double>(matrix[a][0])*matrix[b][0] +
                                   static_cast<long double>(matrix[a][1])*matrix[b][1] + static_cast<long double>(matrix[a][2])*matrix[b][2];
            require(std::fabs(dot-(a==b)) < 5e-7L, "quaternion basis is orthonormal");
        }
    }
    Quaternion zero{};
    Mtx matrix;
    PSMTXQuat(matrix,&zero);
    require(std::isnan(matrix[0][0]) && std::isnan(matrix[1][2]) && matrix[2][3] == 0, "zero quaternion retains undefined arithmetic");
    zero.w = std::numeric_limits<f32>::infinity();
    PSMTXQuat(matrix,&zero);
    require(std::isnan(matrix[0][1]) && matrix[0][3] == 0, "nonfinite quaternion is not normalized to identity");
}

long double depth(const Mtx44 matrix, f32 z) {
    return (static_cast<long double>(matrix[2][2])*z + matrix[2][3]) /
           (static_cast<long double>(matrix[3][2])*z + matrix[3][3]);
}
void scalar_algorithms() {
    Mtx44 projection;
    C_MTXPerspective(projection,60,4.0f/3,2,100);
    require(std::fabs(depth(projection,-2)+1) < 1e-7L && std::fabs(depth(projection,-100)) < 1e-8L,
            "retained perspective maps near to minus one and far to zero");
    close(projection[1][1],std::sqrt(3.0L),2e-7L,"perspective vertical field of view");
    close(projection[0][0],std::sqrt(3.0L)/(4.0f/3),2e-7L,"perspective aspect");
    C_MTXOrtho(projection,4,-4,-8,8,2,10);
    require(depth(projection,-2) == -1 && depth(projection,-10) == 0,"retained orthographic depth range");
    require(projection[0][0] == 0.125f && projection[1][1] == 0.25f,"orthographic lateral range");
    Mtx light;
    C_MTXLightOrtho(light,4,-4,-8,8,0.5f,-0.25f,0.3f,0.7f);
    require(light[0][0] == 0.0625f && light[1][1] == -0.0625f && light[0][3] == 0.3f && light[1][3] == 0.7f && light[2][3] == 1,
            "retained orthographic texture coordinates");
    C_MTXLightPerspective(light,60,4.0f/3,0.5f,-0.25f,0.3f,0.7f);
    close(light[0][0],std::sqrt(3.0L)/(4.0f/3)*0.5L,1e-7L,"perspective texture s scale");
    close(light[1][1],-std::sqrt(3.0L)*0.25L,1e-7L,"perspective texture t scale");
    require(light[0][2] == -0.3f && light[1][2] == -0.7f && light[2][2] == -1,"perspective texture offsets and homogeneous q");
    const Point3d camera{2,3,8}, target{2,3,1};
    const Vec up{0,1,0};
    Mtx view;
    C_MTXLookAt(view,&camera,&up,&target);
    const long double expected[3][4] = {{1,0,0,-2}, {0,1,0,-3}, {0,0,1,-8}};
    matrix_close(view,expected,2e-6L,"retained look-at camera basis and translation");
    Vec origin;
    PSMTXMultVec(view,&camera,&origin);
    vector_is(origin,0,0,0,"view transforms camera position to origin");
    C_MTXLookAt(view,&camera,&up,&camera);
    require(std::isnan(view[0][0]) && std::isnan(view[2][3]),"degenerate look-at retains undefined arithmetic");
}
} // namespace

int main() {
    angle_conversion();
    require(native_matrix_c_contract() == 1,"new declarations and implementations have C linkage");
    copies_and_simple_transforms();
    vector_transforms();
    inverses();
    rotations();
    quaternion_matrices();
    scalar_algorithms();
}
