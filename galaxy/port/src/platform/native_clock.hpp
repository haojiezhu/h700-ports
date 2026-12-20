#pragma once

#include <atomic>
#include <cstdint>

namespace galaxy::platform {

constexpr std::int64_t wii_ticks_per_second = 60750000;

// Convert UTC Unix time to Wii's 2000-01-01 epoch without floating point.
// Returns false for invalid nanoseconds or values outside signed 64-bit ticks.
bool unix_time_to_wii_ticks(std::int64_t seconds, std::uint32_t nanoseconds,
                           std::int64_t& result) noexcept;

// Bootstrap once before game threads. Calibrate UTC wall time once, then advance
// from CLOCK_MONOTONIC so later host clock corrections cannot change frame deltas.
void start_native_clock();

#ifdef GALAXY_TEST_STAGE
// Test builds: from now on the game's time is this many nanoseconds after a fixed date. Before start_native_clock.
void set_test_clock(const std::atomic<std::uint64_t>* nanoseconds) noexcept;
bool on_test_clock() noexcept;
#endif

} // namespace galaxy::platform
