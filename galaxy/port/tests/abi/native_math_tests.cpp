#include "compat/native_math.hpp"
#include <JSystem/JGeometry/TMatrix.hpp>
#include <JSystem/JMath/JMath.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "Native math check failed: %s\n", message);
        std::abort();
    }
}
void close(float actual, long double expected, long double tolerance, const char* message) {
    require(std::isfinite(actual) && std::fabs(static_cast<long double>(actual) - expected) <= tolerance, message);
}
void vector_is(const Vec& actual, float x, float y, float z, const char* message) {
    require(actual.x == x && actual.y == y && actual.z == z, message);
}
float from_bits(std::uint32_t bits) {
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void copies_and_aliasing() {
    using Copy = void (*)(void*, const void*);
    const Copy copies[] = {JMath::gekko_ps_copy3, JMath::gekko_ps_copy6, JMath::gekko_ps_copy12, JMath::gekko_ps_copy16};
    const std::size_t counts[] = {3, 6, 12, 16};
    for (unsigned kind = 0; kind < 4; ++kind) {
        std::array<std::uint32_t, 20> words{};
        for (unsigned i = 0; i < words.size(); ++i) words[i] = 0x3f800000 + i;
        words[2] = 0x80000000;
        words[3] = 0x7fc01234;
        const auto original = words;
        copies[kind](words.data() + 1, words.data());
        require(std::memcmp(words.data() + 1, original.data(), counts[kind] * sizeof(float)) == 0, "copy overlap forward and raw bits");
        require(words[counts[kind] + 1] == original[counts[kind] + 1], "copy does not overrun destination");
        words = original;
        copies[kind](words.data(), words.data() + 1);
        require(std::memcmp(words.data(), original.data() + 1, counts[kind] * sizeof(float)) == 0, "copy overlap backward");
        const auto before_self = words;
        copies[kind](words.data(), words.data());
        require(words == before_self, "self copy");
    }
    const Vec source{2, -3, 4};
    TVec3f a(source), b(a), out;
    out = b;
    vector_is(out, 2, -3, 4, "native vector copy constructors and assignment");
    out = out;
    vector_is(out, 2, -3, 4, "native vector self assignment");
    out.setPSZeroVec();
    vector_is(out, 0, 0, 0, "zero vector");
    const Mtx transform{{1,2,3,4}, {5,6,7,8}, {9,10,11,12}};
    out.setTrans(const_cast<MtxPtr>(transform));
    vector_is(out, 4, 8, 12, "matrix translation uses row bounds");
}

void vector_operations() {
    TVec3f a(1.0f, 2.0f, 3.0f), b(4.0f, -5.0f, 6.0f), out;
    out.add(a, b); vector_is(out, 5, -3, 9, "vector add");
    out.sub(a, b); vector_is(out, -3, 7, -3, "vector subtract");
    out.mul(a, b); vector_is(out, 4, -10, 18, "vector multiply");
    a.add(a, b); vector_is(a, 5, -3, 9, "add aliases first input");
    b.sub(a, b); vector_is(b, 1, 2, 3, "subtract aliases second input");
    b.mul(b); vector_is(b, 1, 4, 9, "multiply self");
    b.negate(); vector_is(b, -1, -4, -9, "negate in place");
    a.set(1.0f, 2.0f, 3.0f); b.set(4.0f, -5.0f, 6.0f);
    require(a.dot(b) == 12 && a.squared() == 14 && a.squared(b) == 67, "dot, magnitude and distance squares");
    out.cross(a, b); vector_is(out, 27, 6, -13, "cross product");
    a.cross(a, b); vector_is(a, 27, 6, -13, "cross aliases first input");
    a.set(1.0f, 2.0f, 3.0f); b.cross(a, b); vector_is(b, 27, 6, -13, "cross aliases second input");
    a.set(3.0f, 4.0f, 12.0f);
    close(a.length(), 13, 2e-6L, "magnitude");
    close(a.normalize(), 13, 2e-6L, "normalize returns old magnitude");
    close(a.x, 3.0L/13, 1e-7L, "normalize x");
    close(a.y, 4.0L/13, 1e-7L, "normalize y");
    close(a.z, 12.0L/13, 1e-7L, "normalize z");
    a.set(1.0f, 0.0f, 0.0f); b.set(0.0f, 1.0f, 0.0f);
    close(a.angle(b), std::acos(-1.0L)/2, 1e-7L, "native absolute-value angle seam");
    a.set(-3.5e-20f, 0.0f, -3.9e-20f); b.zero();
    close(a.length(), 5.24e-20L, 1e-22L, "subnormal squared magnitude stays finite");
    close(a.distance(b), 5.24e-20L, 1e-22L, "subnormal squared distance stays finite");
    a.zero(); b.zero();
    require(a.length() == 0 && a.distance(b) == 0, "zero magnitude and distance");
    a.normalize();
    require(std::isnan(a.x) && std::isnan(a.y) && std::isnan(a.z), "original zero-normalization arithmetic is not silently clamped");
    float raw_a[] = {1,2,3}, raw_b[] = {4,5,6};
    JGeometry::subInternal(raw_a, raw_b, raw_a);
    require(raw_a[0] == -3 && raw_a[1] == -3 && raw_a[2] == 3, "source subInternal reverses Z");
    a.set(2.0f, 3.0f, 4.0f); b.set(5.0f, 6.0f, 7.0f);
    out = a * b; vector_is(out, 10, 18, 28, "component operator multiply uses native mulInternal");
    out *= out; vector_is(out, 100, 324, 784, "component operator multiply aliases both inputs");
    out = -a; vector_is(out, -2, -3, -4, "negate to distinct destination");
    out.scaleAdd(2, a); vector_is(out, 2, 3, 4, "inline scale-add seam");
    out.scaleAdd(2, a, b); vector_is(out, 9, 12, 15, "three-argument scale-add seam");
    Vec copied{};
    JMathInlineVEC::PSVECCopy(&a, &copied);
    vector_is(copied, 2, 3, 4, "inline copy symbol");
    JMathInlineVEC::PSVECNegate(&copied, &copied);
    vector_is(copied, -2, -3, -4, "inline negate symbol aliases input");
    const Vec cancellation_a{4097, -16785408, 0}, cancellation_b{4097, 1, 0};
    require(PSVECDotProduct(&cancellation_a, &cancellation_b) == 1, "dot preserves fused cancellation");
}

void interpolation_and_matrices() {
    Vec a{2,4,6}, b{10,20,30};
    JMAVECLerp(&a, &b, &a, 0.25f); vector_is(a, 4,8,12, "lerp aliases first input");
    JMAVECLerp(&a, &b, &b, 0.5f); vector_is(b, 7,14,21, "lerp aliases second input");
    JMAVECScaleAdd(&a, &b, &b, -0.5f); vector_is(b, 5,10,15, "scale-add aliases addend");
    const Vec product{4097,4097,4097};
    Vec cancellation{-16785408,-16785408,-16785408};
    JMAVECScaleAdd(&product, &cancellation, &cancellation, 4097);
    vector_is(cancellation, 1,1,1, "scale-add is fused");
    require(JMAHermiteInterpolation(2,2,3,1,6,11,-2) == 3, "Hermite start");
    require(JMAHermiteInterpolation(6,2,3,1,6,11,-2) == 11, "Hermite end");
    require(JMAHermiteInterpolation(4,2,3,1,6,11,-2) == 8.5f, "Hermite midpoint with tangents");
    require(JMAHermiteInterpolation(0,2,3,1,6,11,-2) == 9.5f, "Hermite extrapolation left");
    require(JMAHermiteInterpolation(8,2,3,1,6,11,-2) == -4.5f, "Hermite extrapolation right");
    require(std::isnan(JMAHermiteInterpolation(2,2,3,1,2,11,-2)), "zero-duration Hermite stays undefined numerically");
    for (unsigned i = 0; i <= 1000; ++i) {
        const float time = 2.0f + 4.0f * i / 1000.0f;
        const long double u = (static_cast<long double>(time)-2)/4;
        const long double expected = (2*u*u*u-3*u*u+1)*3 + (u*u*u-2*u*u+u)*4 +
                                     (-2*u*u*u+3*u*u)*11 + (u*u*u-u*u)*(-8);
        close(JMAHermiteInterpolation(time,2,3,1,6,11,-2), expected, 4e-6L, "Hermite polynomial reference");
    }
    Quaternion p{0,0,0,1}, q{0,0,1,0}, out;
    JMAQuatLerp(&p,&q,0.25f,&out);
    require(out.x == 0 && out.y == 0 && out.z == 0.25f && out.w == 0.75f, "quaternion lerp");
    q = {0,0,0,-1}; JMAQuatLerp(&p,&q,0.5f,&p);
    require(p.w == 1 && p.x == 0 && p.y == 0 && p.z == 0, "antipodal shortest path and alias");
    JMAEulerToQuat(0,0,16384,&out);
    close(out.z, std::sqrt(0.5L), 1e-6L, "Euler quaternion sine table");
    close(out.w, std::sqrt(0.5L), 1e-6L, "Euler quaternion cosine table");
    Mtx m{{1,2,3,4},{5,6,7,8},{9,10,11,12}};
    JMAMTXApplyScale(m,m,2,3,4);
    const Mtx expected{{2,6,12,4},{10,18,28,8},{18,30,44,12}};
    require(std::memcmp(m,expected,sizeof(m)) == 0, "matrix scaling and alias");
    Mtx left{{1,0,0,2},{0,1,0,3},{0,0,1,4}}, right{{2,0,0,5},{0,3,0,6},{0,0,4,7}};
    PSMTXConcat(left,right,right);
    const Mtx concat{{2,0,0,7},{0,3,0,9},{0,0,4,11}};
    require(std::memcmp(right,concat,sizeof(right)) == 0, "matrix concatenation aliases right operand");
    Mtx dense_a{{1,2,3,4},{-5,6,-7,8},{9,-10,11,-12}};
    const Mtx dense_b{{2,-3,5,7},{11,13,-17,19},{23,-29,31,-37}};
    const Mtx dense_product{{93,-64,64,-62},{-105,296,-344,346},{161,-476,556,-546}};
    PSMTXConcat(dense_a,dense_b,dense_a);
    require(std::memcmp(dense_a,dense_product,sizeof(dense_a)) == 0, "dense affine concatenation aliases left operand");
    require(JMAATan2(1,1) == JMath::sAtanTable._1000, "atan endpoint member instead of out-of-bounds array access");
    close(JMAATan2(-1,-1), -3*std::acos(-1.0L)/4, 3e-7L, "atan negative quadrant");
    require(JMASinShort(0) == 0 && JMACosShort(0) == 1, "sin-cos table origin");
    close(JMASinShort(16384), 1, 1e-7L, "sin-cos table quarter turn");
}

void reciprocal_sqrt_contract() {
    using galaxy::compat::reciprocal_sqrt;
    const float infinity = std::numeric_limits<float>::infinity();
    require(reciprocal_sqrt(0) == infinity && reciprocal_sqrt(-0.0f) == -infinity, "reciprocal sqrt signed zero");
    require(reciprocal_sqrt(infinity) == 0 && !std::signbit(reciprocal_sqrt(infinity)), "reciprocal sqrt positive infinity");
    require(std::isnan(reciprocal_sqrt(-1)) && std::isnan(reciprocal_sqrt(-infinity)), "reciprocal sqrt negative domain");
    require(std::isnan(reciprocal_sqrt(std::numeric_limits<float>::quiet_NaN())), "reciprocal sqrt NaN");
    long double maximum_error = 0, maximum_refinement_error = 0;
    auto check = [&](float value, bool check_refinement) {
        const long double exact = 1/std::sqrt(static_cast<long double>(value));
        const float actual = __frsqrte(value);
        const long double error = std::fabs(actual/exact - 1);
        require(std::isfinite(actual) && error <= 1.0L/4096, "Gekko reciprocal-sqrt relative bound");
        maximum_error = std::max(maximum_error,error);
        if (check_refinement) {
            const long double root = std::sqrt(static_cast<long double>(value));
            const long double refined_error = std::fabs(JGeometry::TUtil<float>::sqrt(value)/root - 1);
            require(refined_error < 5e-7L, "Petari sqrt refinement over normal f32 range");
            require(std::fabs(JGeometry::TUtil<float>::inv_sqrt(value)/exact - 1) < 5e-7L,
                    "Petari reciprocal-sqrt refinement over normal f32 range");
            require(std::fabs(JMAFastSqrt(value)/root - 1) < 2e-7L, "Petari fast square root");
            maximum_refinement_error = std::max(maximum_refinement_error,refined_error);
        }
    };
    for (std::uint32_t exponent = 1; exponent < 255; ++exponent) {
        for (std::uint32_t mantissa = 0; mantissa < 512; ++mantissa) check(from_bits((exponent<<23)|(mantissa<<14)),true);
    }
    check(std::numeric_limits<float>::max(),true);
    for (std::uint32_t bits : {1u,2u,0x100u,0x10000u,0x3fffffu,0x7fffffu}) check(from_bits(bits),false);
    require(JMAFastSqrt(-4) == -4 && JGeometry::TUtil<float>::sqrt(-4) == -4, "original nonpositive sqrt branches");
    require(std::signbit(JMAFastSqrt(-0.0f)) && std::signbit(JGeometry::TUtil<float>::sqrt(-0.0f)), "sqrt retains signed zero");
    std::printf("reciprocal-sqrt max relative error %.3Le; Petari sqrt refinement %.3Le\n", maximum_error, maximum_refinement_error);
}
} // namespace

int main() {
    copies_and_aliasing();
    vector_operations();
    interpolation_and_matrices();
    reciprocal_sqrt_contract();
}
