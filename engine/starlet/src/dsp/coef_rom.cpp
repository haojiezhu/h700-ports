#include "starlet/dsp/coef_rom.hpp"

#include <algorithm>
#include <cmath>

namespace starlet::dsp {
namespace {

double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 64; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

// Dolphin's free DSP ROM coefficients (docs/DSP/free_dsp_rom/generate_coefs.py): windowed-sinc
// tables with cutoffs 0.5, 0.75 and 1.0, 512 taps split into 128 phases of 4.
struct CoefRom {
    std::int16_t data[kCoefRomWords] = {};

    CoefRom() {
        constexpr int taps = 512;
        constexpr double pi = 3.14159265358979323846;
        const double beta = pi * 9 / 4;
        double hamming[taps], kaiser[taps], x[taps];
        for (int n = 0; n < taps; ++n) {
            x[n] = -2 + 4.0 * n / (taps - 1);
            hamming[n] = 0.54 - 0.46 * std::cos(2 * pi * n / (taps - 1));
            const double r = (n - (taps - 1) / 2.0) / ((taps - 1) / 2.0);
            kaiser[n] = bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
        }
        const auto sinc = [&](double t) { return t == 0 ? 1.0 : std::sin(pi * t) / (pi * t); };
        double table[taps];
        const double cutoffs[3] = {0.5, 0.75, 1.0};
        for (int t = 0; t < 3; ++t) {
            for (int n = 0; n < taps; ++n) table[n] = sinc(x[n] * cutoffs[t]) * (t == 1 ? kaiser[n] : hamming[n]);
            double peak = -1e300;
            for (int k = 0; k < 128; ++k)
                peak = std::max(peak, table[127 - k] + table[255 - k] + table[383 - k] + table[511 - k]);
            for (int k = 0; k < 128; ++k)
                for (int j = 0; j < 4; ++j)
                    data[t * 0x200 + k * 4 + j] = static_cast<std::int16_t>(static_cast<std::uint16_t>(
                        std::lround(std::nearbyint(table[j * 128 + 127 - k] / peak * 32767)) & 0xFFFF));
        }
        // Words the free ROM sets for the GBA microcode.
        static constexpr std::uint16_t patches[][2] = {
            {0x03B, 0x0065}, {0x043, 0x0076}, {0x0CA, 0x3461}, {0x0E2, 0x376F}, {0x1B8, 0x007F}, {0x1F8, 0x0009},
            {0x1FC, 0x0003}, {0x229, 0x657C}, {0x231, 0x64FC}, {0x259, 0x6143}, {0x285, 0x5AFF}, {0x456, 0x102F},
            {0x468, 0xF808}, {0x491, 0x6A0F}, {0x5F1, 0x0200}, {0x5F6, 0x7F65}, {0x65B, 0x0000}, {0x66B, 0x0000},
            {0x66C, 0x06F2}, {0x6FE, 0x0008}, {0x723, 0xFFE0}, {0x766, 0x0273},
        };
        for (const auto& p : patches) data[p[0]] = static_cast<std::int16_t>(p[1]);
    }
};

} // namespace

const std::int16_t* coef_rom() {
    static const CoefRom rom;
    return rom.data;
}

} // namespace starlet::dsp
