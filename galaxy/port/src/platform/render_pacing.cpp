#include "platform/render_pacing.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace galaxy::platform {
namespace {
// A drawn frame's time includes its waits for the display and the GPU, which fill a whole
// interval whenever they keep up, so it cannot tell whether an interval holds: the pictures it
// misses can. Two missed in five, 36 pictures a second, still beat the next longer interval's 30.
// Averaged over about a second, so that a loading screen's stalls do not count as a slow level.
constexpr double tolerated_misses = 0.4, missed_weight = 1.0 / 64;
// Share of the shorter interval's retraces that the averaged cost may use: shortening needs
// slack for frame-to-frame variation.
constexpr double shorten_share = 0.9;
// The longest wait for another trial is ten seconds: the next room may be a light one.
constexpr unsigned initial_headroom = 60, longest_headroom = 600;
// A shortening undone within this many frames failed: the averaged misses take that long to show it.
constexpr unsigned trial_frames = 300;
}

namespace {
// Diagnostics: GALAXY_PACING_LOG names each change of the interval with the costs behind it.
void log_change(const char* what, unsigned interval, double drawn_ns, double logic_ns, double missed, unsigned headroom) noexcept {
    static const bool wanted = std::getenv("GALAXY_PACING_LOG");
    if (wanted) std::fprintf(stderr, "pacing: %s to %u: drawn %.1f ms, logic %.1f ms, missed %.2f, headroom %u\n", what, interval, drawn_ns / 1e6, logic_ns / 1e6, missed, headroom);
}
}

RenderPacer::RenderPacer(unsigned min_interval, std::uint64_t retrace_ns) noexcept
    : min_interval_(std::clamp(min_interval, 1u, max_interval)), interval_(min_interval_),
      retrace_ns_(static_cast<double>(retrace_ns)) {}

void RenderPacer::set_min_interval(unsigned min_interval) noexcept {
    min_interval_ = std::clamp(min_interval, 1u, max_interval);
    interval_ = std::max(interval_, min_interval_);
}

bool RenderPacer::begin_frame(bool on_time) noexcept {
    frame_thread_.store(std::this_thread::get_id(), std::memory_order_relaxed);
    const bool previous = full_rate_draw_;
    full_rate_draw_ = consecutive_draws_ = false;
    if (planned_logic_) {
        // The cadence frame after this one is prepared by this frame, not the one before.
        planned_logic_ = unprepared_ = drawing_ = pending_ = false;
        return false;
    }
    const bool prepared = !unprepared_;
    unprepared_ = false;
    since_draw_ = std::min(since_draw_ + 1, max_interval);
    const bool due = prepared && since_draw_ >= interval_;
    drawing_ = due && (on_time || since_draw_ == max_interval);
    full_rate_draw_ = drawing_ && on_time && interval_ == 1;
    consecutive_draws_ = previous && full_rate_draw_;
    if (due) missed_ += ((drawing_ ? 0.0 : 1.0) - missed_) * missed_weight;
    if (drawing_) since_draw_ = 0;
    pending_ = true;
    return drawing_;
}

bool RenderPacer::prepare_next_frame() noexcept {
    if (frame_thread_.load(std::memory_order_relaxed) != std::this_thread::get_id()) return true;
    if (planned_logic_) return false;
    if (std::min(since_draw_ + 1, max_interval) >= interval_) return true;
    unprepared_ = true;
    return false;
}

void RenderPacer::plan_logic_frame() noexcept { planned_logic_ = true; }

RenderPacer& main_render_pacer() noexcept {
    static RenderPacer pacer;
    return pacer;
}

bool RenderPacer::fits(unsigned interval, double busy) const noexcept {
    // Before any logic-only frame is measured, a drawn frame bounds its cost.
    const double logic = logic_measured_ ? logic_ns_ : drawn_ns_;
    if (drawn_ns_ + (interval - 1) * logic <= interval * retrace_ns_ * shorten_share) return true;
    // At full rate a display wait can fill the entire retrace. Allow a trial if
    // even the latest draw fits with a small share of logic-only catch-up frames.
    // For a skipped fraction f the cost is (1-f)*drawn + f*logic. Keep a margin
    // below the actual miss limit and restart the trial period on a spike.
    if (interval != 1) return false;
    constexpr double skipped = tolerated_misses * 0.75;
    const double draw = drawing_ ? std::max(busy, drawn_ns_) : drawn_ns_;
    if ((1 - skipped) * draw + skipped * logic <= retrace_ns_) return true;
    // Display waits can still make this estimate pessimistic. Try again when
    // draws have saved at least 5% of a retrace since full rate failed, within
    // the budget that the tolerated misses could recover. A failed
    // trial sets a new baseline, so the same workload cannot keep retrying.
    return draw + 0.05 * retrace_ns_ <= failed_full_rate_ns_ &&
           (1 - tolerated_misses) * draw <= retrace_ns_;
}

void RenderPacer::end_frame(std::uint64_t busy_ns) noexcept {
    if (!pending_) return;
    pending_ = false;
    auto& average = drawing_ ? drawn_ns_ : logic_ns_;
    auto& measured = drawing_ ? drawn_measured_ : logic_measured_;
    // Only cap at the catch-up limit. Clipping to twice a cheap frame can hide
    // every recurring expensive draw that caused the missed pictures.
    const double busy = std::min(static_cast<double>(busy_ns), max_interval * retrace_ns_);
    average = measured ? average + (busy - average) / 8 : busy;
    measured = true;
    if (!drawn_measured_) return;
    if (since_shortened_ != ~0u) ++since_shortened_;

    // Lengthening one step a frame measures the logic-only frames each step adds.
    static const bool hold = std::getenv("GALAXY_PACING_HOLD"); // Diagnostics: never lengthens.
    if (hold) return;
    if (missed_ > tolerated_misses && interval_ < max_interval) {
        if (interval_ == 1) failed_full_rate_ns_ = drawn_ns_;
        ++interval_;
        headroom_required_ = since_shortened_ < std::max(trial_frames, 2 * headroom_required_)
            ? std::min(headroom_required_ * 2, longest_headroom) : initial_headroom;
        headroom_frames_ = 0;
        since_shortened_ = ~0u;
        log_change("longer", interval_, drawn_ns_, logic_ns_, missed_, headroom_required_);
        missed_ = 0;
        return;
    }
    if (interval_ > min_interval_ && fits(interval_ - 1, busy)) {
        if (++headroom_frames_ < headroom_required_) return;
        --interval_;
        since_shortened_ = 0;
        log_change("shorter", interval_, drawn_ns_, logic_ns_, missed_, headroom_required_);
        missed_ = 0;
    }
    headroom_frames_ = 0;
}
}
