// Draw rate (runtime/src/gx_starlet.cpp): a frame with a draw pass draws or not as
// begin_draw_pass answered the game, any other frame by the GX thread's own rule.
#include "gcrt/gx.hpp"
#include "gcrt/gx_starlet.hpp"
#include "gcrt/io.hpp"
#include "gcrt/runtime.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>

namespace {
unsigned failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

void byte(std::uint32_t value) { gcrt::write8(0xCC008000u, value); }
void bp(std::uint32_t value) {
    byte(0x61);
    for (int shift = 24; shift >= 0; shift -= 8) byte(value >> shift & 0xFF);
}
void display_copy() { bp(0x52004000u); }
// Frames drawn since the last call. Pads the last 32-byte burst with NOPs.
unsigned drawn() {
    static std::uint64_t before = 0;
    for (int i = 0; i < 32; ++i) byte(0);
    gcrt::gx_drain();
    const std::uint64_t now = gcrt::gx_stats().drawn_frames, count = now - before;
    before = now;
    return static_cast<unsigned>(count);
}
} // namespace

int main() {
    if (!gcrt::memory_init()) return 1;
    gcrt::io_init();

    const std::unique_ptr<gcrt::GxBackend> every_frame(gcrt::starlet_backend(nullptr, {}));
    check(gcrt::begin_draw_pass() && gcrt::begin_draw_pass(), "without a rate every pass runs");

    // No gap to wait for: only "never two in a row" holds frames back.
    gcrt::StarletOptions options;
    options.draw_rate = 1000000000;
    const std::unique_ptr<gcrt::GxBackend> backend(gcrt::starlet_backend(nullptr, options));
    gcrt::gx_init(backend.get(), true);
    gcrt::write32(0xCC00300Cu, 0x00100000u);
    gcrt::write32(0xCC003010u, 0x00110000u - 32);
    gcrt::write32(0xCC003014u, 0x00100000u);
    const auto cp_pair = [](std::uint32_t lo, std::uint32_t value) {
        gcrt::write16(0xCC000000u + lo, value & 0xFFFF);
        gcrt::write16(0xCC000002u + lo, value >> 16);
    };
    cp_pair(0x20, 0x00100000u);
    cp_pair(0x24, 0x00110000u - 32);
    cp_pair(0x34, 0x00100000u);
    cp_pair(0x38, 0x00100000u);
    gcrt::write16(0xCC000002u, 0x11);   // GP read and link enabled

    // 640x480, unscaled and unfiltered.
    for (std::uint32_t value : {0x43000000u, 0x49000000u, 0x4A077E7Fu, 0x4D000028u, 0x4E000100u, 0x53595000u, 0x54000015u})
        bp(value);

    for (int i = 0; i < 7; ++i) display_copy();
    check(drawn() == 4, "frames without a pass draw every second one");

    // Whatever the GX thread would have done, also after a frame without a pass.
    unsigned passes = 0;
    for (int i = 0; i < 20; ++i) {
        const bool run = gcrt::begin_draw_pass();
        passes += run;
        display_copy();
        check(drawn() == run, "a frame with a pass draws as the game was told");
        if (i % 5 == 4) {
            display_copy();
            drawn();
        }
    }
    check(passes == 10, "every second pass runs");

    // The answers stay with their frames when the GX thread runs behind.
    passes = 0;
    for (int i = 0; i < 9; ++i) {
        passes += gcrt::begin_draw_pass();
        display_copy();
    }
    check(drawn() == passes, "queued frames keep their answers");

    // A requested pass waits for one to come, runs right after a drawn one, and runs once.
    while (!gcrt::begin_draw_pass()) display_copy();
    display_copy();
    drawn();
    gcrt::request_draw_pass();
    for (const bool run : {true, false, true, false}) {
        check(gcrt::begin_draw_pass() == run, "a requested pass runs, then every second one");
        display_copy();
        check(drawn() == run, "a requested frame draws");
    }
    gcrt::request_draw_pass();
    display_copy();
    display_copy();
    drawn();
    check(gcrt::begin_draw_pass(), "a request outlives frames without a pass");
    display_copy();
    check(drawn() == 1, "a frame requested earlier draws");

    // A gap that is not over holds back any other pass.
    options.draw_rate = 1;
    const std::unique_ptr<gcrt::GxBackend> slow(gcrt::starlet_backend(nullptr, options));
    check(!gcrt::begin_draw_pass() && !gcrt::begin_draw_pass(), "passes wait for the gap");
    gcrt::request_draw_pass();
    check(gcrt::begin_draw_pass() && !gcrt::begin_draw_pass(), "a requested pass does not wait for the gap");

    if (failures) return 1;
    std::printf("draw rate: ok\n");
    return 0;
}
