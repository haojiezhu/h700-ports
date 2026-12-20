#pragma once

#include <cstdint>

namespace starlet::dsp {

// The DSP's coefficient ROM (data memory 0x1000-0x17FF) as Dolphin's free DSP ROM builds it:
// three 4-tap polyphase resampling tables of 0x200 words, then zeros.
constexpr std::uint32_t kCoefRomWords = 0x800;
const std::int16_t* coef_rom();

} // namespace starlet::dsp
