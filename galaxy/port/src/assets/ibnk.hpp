#pragma once
#include "assets/byte_view.hpp"
#include <array>
#include <optional>
#include <vector>
namespace galaxy::assets {
struct EnvelopePoint {
    std::int16_t command, time, value;
};
struct BankOscillator {
    std::uint8_t target;
    float rate, scale, vertex;
    std::vector<EnvelopePoint> attack, release;
};
struct BankEffect {
    bool random;
    std::uint8_t target, sense, pivot;
    float first, second;
};
struct BankVelocity {
    std::uint8_t high;
    std::uint16_t wave;
    float volume, pitch;
};
struct BankKeyRegion {
    std::uint8_t high;
    std::vector<BankVelocity> velocities;
};
struct BankPercussion {
    float volume, pitch, pan;
    std::uint16_t release;
    std::vector<BankEffect> effects;
    std::vector<BankVelocity> velocities;
};
struct BankInstrument {
    bool percussion = false;
    float volume = 1, pitch = 1;
    std::vector<unsigned> oscillators;
    std::vector<BankEffect> effects;
    std::vector<BankKeyRegion> keys;
    std::array<std::optional<BankPercussion>, 128> drums;
};
struct InstrumentBankMetadata {
    std::uint32_t number;
    std::vector<BankOscillator> oscillators;
    std::vector<std::optional<BankInstrument>> programs;
};
InstrumentBankMetadata read_ibnk(ByteView);
} // namespace galaxy::assets
