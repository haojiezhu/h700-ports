#include <JSystem/JGeometry/TVec.hpp>
#include <JSystem/JSupport/JSUMemoryInputStream.hpp>
#include <JSystem/JSupport/JSUMemoryOutputStream.hpp>
#include "Game/Util/MathUtil.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "Native stream contract failed: %s\n", message);
        std::abort();
    }
}
void input_contract() {
    const std::array<u8, 8> bytes{11, 22, 33, 44, 55, 66, 77, 88};
    require(reinterpret_cast<std::uintptr_t>(bytes.data()) > UINT32_MAX, "fixture exercises a full-width buffer pointer");
    JSUMemoryInputStream input(bytes.data(), bytes.size());
    std::array<u8, 10> output{};
    require(input.read(output.data(), 3) == 3 && input.getPosition() == 3, "read advances from buffer start");
    require(!std::memcmp(output.data(), bytes.data(), 3), "read preserves bytes");
    require(input.read(output.data(), INT32_MAX) == 5 && input.getPosition() == 8, "large read clamps without signed overflow");
    require(!input.isGood() && input.getAvailable() == 0, "short read sets error and exhausts stream");
    require(!std::memcmp(output.data(), bytes.data() + 3, 5), "partial read starts at full-width offset");
    require(input.read(output.data(), 1) == 0 && input.getPosition() == 8, "read at end does not advance");
    require(input.seek(2, SEEK_FROM_END) == -2 && input.getPosition() == 6 && input.isGood(), "positive end offset seeks backward and clears error");
    require(input.read(output.data(), 2) == 2 && output[0] == 77 && output[1] == 88, "read after end-relative seek");
    require(input.seek(INT32_MIN, SEEK_FROM_END) == 0 && input.getPosition() == 8, "extreme end seek clamps high");
    require(input.seek(INT32_MIN, SEEK_FROM_POSITION) == -8 && input.getPosition() == 0, "extreme negative relative seek clamps low");
    require(input.seek(3, SEEK_FROM_START) == 3, "absolute seek returns movement");
    require(input.seek(INT32_MAX, SEEK_FROM_POSITION) == 5 && input.getPosition() == 8, "relative addition does not overflow");
    require(input.skip(1) == 0 && !input.isGood(), "skip beyond end sets error");
    require(input.seek(-1, SEEK_FROM_START) == -8 && input.getPosition() == 0 && input.isGood(), "negative absolute seek clamps low");
    require(input.read(output.data(), -1) == 0 && input.getPosition() == 0 && !input.isGood(), "negative read transfers no bytes");
    input.setBuffer(nullptr, -1);
    require(input.getLength() == 0 && input.readData(output.data(), 5) == 0, "negative buffer extent is empty");
    input.setBuffer(bytes.data(), bytes.size());
    require(input.getPosition() == 0 && input.getLength() == 8, "buffer replacement resets position");
}
void output_contract() {
    std::array<u8, 10> storage{};
    storage.front() = 0xa5;
    storage.back() = 0x5a;
    const std::array<u8, 8> bytes{11, 22, 33, 44, 55, 66, 77, 88};
    JSUMemoryOutputStream output(storage.data() + 1, 8);
    require(output.write(bytes.data(), 3) == 3 && output.getPosition() == 3, "write advances");
    require(output.write(bytes.data() + 3, INT32_MAX) == 5 && output.getPosition() == 8, "large write clamps without signed overflow");
    require(!output.isGood() && output.getAvailable() == 0, "short write sets error");
    require(!std::memcmp(storage.data() + 1, bytes.data(), 8), "write preserves full-width buffer offset");
    require(storage.front() == 0xa5 && storage.back() == 0x5a, "write keeps buffer guards intact");
    require(output.write(bytes.data(), 1) == 0, "write at end transfers nothing");
    require(output.seek(2, SEEK_FROM_END) == -2 && output.isGood(), "output end-relative seek and error clear");
    require(output.skip(4, -1) == 2 && !output.isGood(), "fill skip clamps at end and sets error");
    require(storage[7] == 255 && storage[8] == 255 && storage.back() == 0x5a, "fill skip stays in bounds");
    require(output.seek(INT32_MIN, SEEK_FROM_POSITION) == -8, "output negative relative clamp");
    require(output.seek(3, SEEK_FROM_START) == 3 && output.seek(INT32_MAX, SEEK_FROM_POSITION) == 5, "output relative overflow clamp");
    require(output.seek(INT32_MIN, SEEK_FROM_END) == 0 && output.getPosition() == 8, "output end subtraction does not overflow");
    require(output.write(bytes.data(), -1) == 0 && output.getPosition() == 8, "negative write transfers nothing");
    output.setBuffer(nullptr, 0);
    require(output.getLength() == 0 && output.writeData(bytes.data(), 1) == 0, "null empty output buffer");
}
void math_contract() {
    JGeometry::TVec3<s32> integral(-7, 0, 42);
    JGeometry::TVec3<double> converted(1, 2, 3);
    require(integral.x == -7 && integral.y == 0 && integral.z == 42, "s32 vector constructor instantiates once");
    require(converted.x == 1.0 && converted.y == 2.0 && converted.z == 3.0, "generic converting vector constructor");
    for (int exponent = -126; exponent <= 126; ++exponent) {
        const float value = std::ldexp(1.125f, exponent);
        const float expected = std::sqrt(value);
        require(std::fabs(JMASqrt(value) / expected - 1.0f) < 5e-7f, "actual JMASqrt refinement over normal f32 range");
    }
    require(JMASqrt(-4.0f) == -4.0f && std::signbit(JMASqrt(-0.0f)), "sqrt preserves original nonpositive branch");
    require(std::isnan(JMASqrt(std::numeric_limits<float>::quiet_NaN())), "sqrt NaN branch");
}
}
int main() {
    input_contract();
    output_contract();
    math_contract();
    std::puts("Native streams: full-width read/write, bounds, seek, error state, vectors and JMASqrt passed");
}
