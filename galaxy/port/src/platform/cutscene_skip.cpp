#include "platform/cutscene_skip.hpp"

#include <atomic>

namespace galaxy::platform {
namespace {
std::atomic<bool> skip_held{false};
std::atomic<bool> cutscene_noted{false};
// Frames in a row planned to start at once; only the main loop's thread touches it.
unsigned fast_frames = 0;
}

void set_cutscene_skip_held(bool held) noexcept { skip_held.store(held, std::memory_order_relaxed); }
bool cutscene_skip_held() noexcept { return skip_held.load(std::memory_order_relaxed); }
void note_cutscene_frame() noexcept { cutscene_noted.store(true, std::memory_order_relaxed); }

bool plan_fast_forward_frame() noexcept {
    const bool cutscene = cutscene_noted.exchange(false, std::memory_order_relaxed);
    if (cutscene && cutscene_skip_held() && fast_frames + 1 < cutscene_speed) {
        ++fast_frames;
        return true;
    }
    fast_frames = 0;
    return false;
}
}
