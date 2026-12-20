#include "platform/native_clock.hpp"
#include "platform/native_threads.hpp"
#include <revolution/os.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <time.h>

namespace {
std::atomic<bool> ready{false};
timespec monotonic_origin{};
std::int64_t calendar_origin = 0;
#ifdef GALAXY_TEST_STAGE
const std::atomic<std::uint64_t>* test_clock = nullptr;
#endif
[[noreturn]] void fail(const char* message) {
    std::fprintf(stderr, "Native clock contract failure: %s\n", message);
    std::abort();
}
std::int64_t checked(__int128 value) {
    if (value < INT64_MIN || value > INT64_MAX) fail("time exceeds signed Wii tick range");
    return static_cast<std::int64_t>(value);
}
}

extern "C" {
u32 __OSBusClock = 243000000;
vu32 OS_BUS_CLOCK_SPEED = 243000000;
}

namespace galaxy::platform {
bool unix_time_to_wii_ticks(std::int64_t seconds, std::uint32_t nanoseconds, std::int64_t& result) noexcept {
    if (nanoseconds >= 1000000000) return false;
    constexpr std::int64_t unix_to_2000 = 946684800;
    const __int128 ticks = (static_cast<__int128>(seconds) - unix_to_2000) * wii_ticks_per_second +
                          static_cast<__int128>(nanoseconds) * wii_ticks_per_second / 1000000000;
    if (ticks < INT64_MIN || ticks > INT64_MAX) return false;
    result = static_cast<std::int64_t>(ticks);
    return true;
}
#ifdef GALAXY_TEST_STAGE
void set_test_clock(const std::atomic<std::uint64_t>* nanoseconds) noexcept { test_clock = nanoseconds; }
bool on_test_clock() noexcept { return test_clock != nullptr; }
#endif
void start_native_clock() {
    if (ready.load(std::memory_order_acquire)) fail("clock already initialized");
    timespec wall{};
    if (clock_gettime(CLOCK_REALTIME, &wall) || clock_gettime(CLOCK_MONOTONIC, &monotonic_origin)) fail("clock_gettime failed");
    if (!unix_time_to_wii_ticks(wall.tv_sec, static_cast<std::uint32_t>(wall.tv_nsec), calendar_origin)) fail("host wall clock is out of range");
#ifdef GALAXY_TEST_STAGE
    if (test_clock) unix_time_to_wii_ticks(1200000000, 0, calendar_origin);
#endif
    if (!configure_thread_tick_frequency(wii_ticks_per_second)) fail("thread wait frequency differs from timebase");
    ready.store(true, std::memory_order_release);
}
}

extern "C" {
OSTime OSGetTime() {
    if (!ready.load(std::memory_order_acquire)) fail("clock has not been initialized");
#ifdef GALAXY_TEST_STAGE
    if (test_clock)
        return calendar_origin + static_cast<OSTime>(static_cast<__int128>(test_clock->load()) * galaxy::platform::wii_ticks_per_second / 1000000000);
#endif
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now)) fail("monotonic clock read failed");
    const __int128 elapsed = (static_cast<__int128>(now.tv_sec) - monotonic_origin.tv_sec) * 1000000000 +
                             now.tv_nsec - monotonic_origin.tv_nsec;
    if (elapsed < 0) fail("monotonic clock moved backwards");
    return checked(static_cast<__int128>(calendar_origin) + elapsed * galaxy::platform::wii_ticks_per_second / 1000000000);
}
OSTick OSGetTick() { return static_cast<OSTick>(OSGetTime()); }
// This native runtime never rebases the timebase; its system-time bias is zero.
OSTime __OSGetSystemTime() { return OSGetTime(); }
OSTime __OSTimeToSystemTime(OSTime value) { return value; }
}
