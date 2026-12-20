#pragma once

#include <revolution/vi.h>
#include <cstdint>

namespace galaxy::platform {
struct VideoOutput {
    GXRenderModeObj mode{};
    void* framebuffer = nullptr;
    bool configured = false;
    bool black = true;
    bool trap_filter = false;
    std::uint64_t retrace = 0;
};
class VideoBackend {
public:
    virtual ~VideoBackend() = default;
    virtual std::uint64_t monotonic_ns();
    // Returns at the deadline, or earlier once retrace idle work is signalled.
    virtual void wait_until_ns(std::uint64_t deadline);
#ifdef GALAXY_TEST_STAGE
    virtual void before_wait() {}
#endif
    virtual void retrace(const VideoOutput&) = 0;
};
// Borrowed backend and callbacks stay on this thread; stop before their storage dies.
void start_native_video(VideoBackend&);
void stop_native_video();
void pump_native_video();
// Owner-thread work that VIWaitForRetrace runs before sleeping; returns whether it ran anything.
using RetraceIdleWork = bool (*)();
void set_retrace_idle_work(RetraceIdleWork);
// Wakes a retrace wait so newly queued idle work runs before the deadline. Any thread may call it.
void signal_retrace_idle_work();
}
