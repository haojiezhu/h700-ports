#include <cstdio>
#include <JSystem/JGeometry/TMatrix.hpp>

int main() {
    TRot3f rotation;
    rotation.set(1.0f, 2.0f, 3.0f, 0.0f,
                 4.0f, 5.0f, 6.0f, 0.0f,
                 7.0f, 8.0f, 9.0f, 0.0f);
    TVec3f input(1.0f, 2.0f, 3.0f), output;
    rotation.mult33(input, output);
    if (output.x != 14.0f || output.y != 32.0f || output.z != 50.0f) {
        std::fputs("Petari mult33 result mismatch\n", stderr);
        return 1;
    }
    rotation.mult33(input);
    if (input.x != output.x || input.y != output.y || input.z != output.z) {
        std::fputs("Petari mult33 in-place result mismatch\n", stderr);
        return 1;
    }
}
