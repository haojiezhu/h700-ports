// The DSP interface (runtime/src/dsp.cpp). Uploaded microcode is identified by a hash of its
// IRAM image and served by a Starlet host model (starlet/dsp/microcode.hpp).
#pragma once

namespace gcrt {

// Writes what the recorder or the comparison still holds (before a quick exit).
void dsp_finish();
// Whether the DSP renders on the guest thread at each mail (virtual time, recording, LLE).
bool dsp_renders_inline();
// Finishes ReverbHiExp loops still running on the reverb worker (natives.cpp).
void reverb_join();

} // namespace gcrt
