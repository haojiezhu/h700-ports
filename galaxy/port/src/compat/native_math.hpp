#pragma once

#include <cstdint>

namespace galaxy::compat {

// A portable f32 approximation within Gekko's documented reciprocal-sqrt bound.
// This does not reproduce hardware estimate bits or PowerPC FPSCR state.
float reciprocal_sqrt(float value);

// Result bits of fctiwz with invalid-operation exceptions disabled.
std::int32_t truncate_word(float value);

} // namespace galaxy::compat
