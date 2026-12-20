// Waits between the thread that delivers mails and a model's render thread.
#pragma once

#include <chrono>

namespace starlet::dsp {

constexpr auto kSpin = std::chrono::microseconds(200);
// About what a futex wake and wait cost the two threads on a Cortex-A53.
constexpr auto kRenderPoll = std::chrono::microseconds(30);

// Polls ready() for up to budget; true once it holds.
template <class Ready> bool spin(Ready ready, std::chrono::microseconds budget = kSpin) {
    const auto until = std::chrono::steady_clock::now() + budget;
    for (unsigned n = 0;; ++n) {
        if (ready()) return true;
        if ((n & 63) == 63 && std::chrono::steady_clock::now() >= until) return false;
#if defined(__aarch64__)
        asm volatile("yield");
#endif
    }
}

// Whether the render thread polls for its next job before it blocks. Polling only pays when
// the job comes sooner than blocking and waking would cost: the CPU sends a block every
// hundred microseconds or more depending on the game, and the next frame is a video frame
// away. So the thread polls for kRenderPoll, only inside a frame, and only while the previous
// wait there was shorter than that.
class RenderWait {
public:
    // Before waiting; frame_end: the job just run was the frame's last.
    bool poll(bool frame_end) {
        frame_end_ = frame_end;
        since_ = std::chrono::steady_clock::now();
        return !frame_end && quick_;
    }
    // Once the next job is there.
    void arrived() {
        if (!frame_end_) quick_ = std::chrono::steady_clock::now() - since_ < kRenderPoll;
    }

private:
    std::chrono::steady_clock::time_point since_{};
    bool frame_end_ = true, quick_ = true;
};

} // namespace starlet::dsp
