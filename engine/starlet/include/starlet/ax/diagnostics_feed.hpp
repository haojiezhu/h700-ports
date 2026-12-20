#pragma once

// What feeds the audio diagnostics (diagnostics.hpp) once per 5 ms frame: the host of a DSP model,
// which sees the parameter blocks and buffers the DSP reads.

#include "starlet/ax/diagnostics.hpp"
#include "starlet/sdk/ax.h"

#include <cstddef>
#include <cstdint>

namespace starlet::ax::diag {

void reset();
// Once per frame for each running voice after the sync; started when it was not running before.
void running_voice(int index, const starlet::sdk::AXPB& pb, bool started, std::size_t memory_bytes);
void stopped_voice(int index);
// What reached the speaker since the AI opened (starlet::ai::Stats): device requests the output
// ring could not fill (heard as gaps), the frames of silence they got, and blocks the AI played
// twice because the game had not programmed the next one in time.
struct OutputTotals {
    std::uint64_t gaps = 0, gap_frames = 0, replays = 0;
};

// Once per frame after the aux callbacks. main is the AI buffer (right channel first); aux_a and aux_b
// are the aux buffers (L, R, S of 160 samples each) or null without a callback.
void end_frame(const std::int16_t* main_rl, const std::int32_t* aux_a, const std::int32_t* aux_b,
               unsigned main_saturated, unsigned reads_past_end, const OutputTotals& output = {});

}
