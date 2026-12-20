#pragma once

#include <atomic>
#include <cstdint>
#include <thread>

namespace galaxy::platform {
// Chooses which frames draw when drawing cannot keep up with every retrace. Game logic runs
// every retrace; a drawn frame and the logic-only frames after it span `interval()`
// retraces. A frame that starts late skips drawing so game speed holds; the interval lengthens
// once too many of those due to draw do, so presentation keeps a steady cadence instead of
// alternating, and shortens once the averaged frame costs fit the shorter one.
class RenderPacer {
public:
    static constexpr unsigned max_interval = 4;
    explicit RenderPacer(unsigned min_interval = 1, std::uint64_t retrace_ns = 16683333) noexcept;
    void set_min_interval(unsigned min_interval) noexcept;
    // Whether the frame starting now draws; on_time is false when it starts a retrace or more
    // behind its schedule. A frame whose preparation was skipped never draws.
    bool begin_frame(bool on_time) noexcept;
    // Called while a frame computes work that only drawing uses (view matrices, draw entries,
    // material display lists): whether the next frame may draw and so needs it. When it
    // returns false the next frame does not draw, even if the interval shortens meanwhile.
    // Off the thread that begins frames (scene setup on a loader thread) it is always true.
    bool prepare_next_frame() noexcept;
    // Time the frame begun last spent before waiting for the next retrace. Calls without a
    // frame begun since the last one are ignored.
    void end_frame(std::uint64_t busy_ns) noexcept;
    // The next frame runs logic only, outside the drawing cadence: it does not draw, count
    // toward the interval or enter the averages, and work that only drawing uses is skipped
    // before it. Called on the frame thread after the game's update, before that work.
    void plan_logic_frame() noexcept;
    unsigned interval() const noexcept { return interval_; }
    // Both the current and previous logic frames drew on time at one picture per retrace.
    bool consecutive_draws() const noexcept { return consecutive_draws_; }

private:
    bool fits(unsigned interval, double busy) const noexcept;
    unsigned min_interval_, interval_;
    double retrace_ns_;
    double drawn_ns_ = 0, logic_ns_ = 0;
    double failed_full_rate_ns_ = 0;
    // Averaged share of the frames due to draw that started late and did not.
    double missed_ = 0;
    bool drawn_measured_ = false, logic_measured_ = false;
    bool pending_ = false, drawing_ = false, unprepared_ = false, planned_logic_ = false;
    bool full_rate_draw_ = false, consecutive_draws_ = false;
    std::atomic<std::thread::id> frame_thread_{};
    unsigned since_draw_ = 0;
    // Frames the next shorter interval has fitted with headroom, how many it must, and
    // frames since the last shortening; a shortening undone soon after waits longer next time.
    unsigned headroom_frames_ = 0, headroom_required_ = 60, since_shortened_ = ~0u;
};
// The pacer the game's main loop uses, shared with the scene code that skips preparation.
RenderPacer& main_render_pacer() noexcept;
}
