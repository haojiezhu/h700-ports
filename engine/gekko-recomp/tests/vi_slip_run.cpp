// Slipping retrace (runtime/src/vi.cpp): a frame that overruns costs no more than the overrun,
// and shorter frames after it catch up without passing the display's own rate.
#include "gcrt/devices.hpp"
#include "gcrt/io.hpp"
#include "gcrt/os_thread.hpp"
#include "gcrt/runtime.hpp"

#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace {
namespace os = gcrt::os_thread;
constexpr std::uint32_t kThread = 0x80010000u, kFrames = 0x80020000u, kWaitSite = 0x80003004u;
constexpr double kField = 33.3667 / 2;

unsigned failures = 0;
unsigned retraces = 0;
void check(bool ok, const char* what, double ms) {
    if (!ok) {
        std::printf("FAIL %s: %.2f ms per frame\n", what, ms);
        ++failures;
    }
}

void guest_waits(bool waiting) { gcrt::write16(kThread + os::kState, waiting ? os::kWaiting : 2); }

// One game frame: work, then sleep until the next retrace.
void frame(double work_ms) {
    guest_waits(false);
    const std::uint64_t done = gcrt::now_ns() + static_cast<std::uint64_t>(work_ms * 1e6);
    while (gcrt::now_ns() < done) gcrt::run_due_events();
    guest_waits(true);
    for (const unsigned before = retraces; retraces == before;) gcrt::run_due_events();
}

// Mean frame time over a repeating pattern of work.
double pace(std::initializer_list<double> pattern) {
    for (int i = 0; i < 4; ++i) frame(1);
    constexpr int kRounds = 20;
    const std::uint64_t start = gcrt::now_ns();
    for (int i = 0; i < kRounds; ++i)
        for (const double work : pattern) frame(work);
    return static_cast<double>(gcrt::now_ns() - start) / 1e6 / (kRounds * static_cast<double>(pattern.size()));
}
} // namespace

int main() {
    if (!gcrt::memory_init()) return 1;
    gcrt::io_init();

    // A thread asleep in a call made from the wait site.
    gcrt::write32(os::kActiveQueueHead, kThread);
    gcrt::write32(kThread + os::kContextR1, kFrames);
    gcrt::write32(kThread + os::kActiveNext, 0);
    gcrt::write32(kFrames, kFrames + 0x20);
    gcrt::write32(kFrames + 0x20, kFrames + 0x40);
    gcrt::write32(kFrames + 0x44, kWaitSite);

    gcrt::vi_init([](std::uint32_t, std::uint64_t) { ++retraces; }, kWaitSite);
    // Display interrupts half a frame apart, one per field.
    gcrt::write16(0xCC002030u, 0x1001);
    gcrt::write16(0xCC002034u, 0x1000 | 264);

    const double light = pace({2}), late = pace({21}), mixed = pace({25, 5}), heavy = pace({29, 14});
    check(light > kField * 0.97 && light < kField * 1.05, "light frames follow the display", light);
    check(late > 20.5 && late < 23, "late frames cost their overrun", late);
    check(mixed > kField * 0.97 && mixed < kField * 1.06, "a short frame makes up for a late one", mixed);
    check(heavy > 21 && heavy < 23.5, "a late pair runs back to back", heavy);

    if (!failures) std::puts("all vi slip tests passed");
    return failures ? 1 : 0;
}
