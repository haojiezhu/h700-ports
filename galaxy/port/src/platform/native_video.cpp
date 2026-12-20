#include "platform/native_video.hpp"
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

namespace {
constexpr std::uint64_t rate_numerator=60000, period_numerator=1001000000000ull;
struct VideoState {
    galaxy::platform::VideoBackend& backend;
    std::thread::id owner=std::this_thread::get_id();
    std::uint64_t epoch, dispatched=0;
    VIRetraceCallback pre=nullptr, post=nullptr;
    galaxy::platform::VideoOutput pending, flushed, active;
    bool flush=false, dispatching=false;
    explicit VideoState(galaxy::platform::VideoBackend& b):backend(b),epoch(b.monotonic_ns()) {}
};
std::mutex lifecycle_mutex;
std::unique_ptr<VideoState> video;
std::atomic<galaxy::platform::RetraceIdleWork> idle_work{nullptr};
std::mutex idle_mutex;
std::condition_variable idle_changed;
bool idle_signalled = false;
constexpr u32 query_bound = 0x100;
std::atomic<u32> query_snapshot{0};
[[noreturn]] void fail(const char* message) {
    std::fprintf(stderr,"Native VI failure: %s\n",message); std::abort();
}
VideoState& state() {
    if (!video || video->owner!=std::this_thread::get_id()) fail("unbound or non-owner call");
    return *video;
}
u32 query_state() {
    const auto value = query_snapshot.load(std::memory_order_acquire);
    if (!(value & query_bound)) fail("query while video is unbound");
    return value;
}
std::uint64_t elapsed(VideoState& v) {
    const auto now=v.backend.monotonic_ns();
    if(now<v.epoch) fail("monotonic clock moved backwards");
    return static_cast<std::uint64_t>((static_cast<unsigned __int128>(now-v.epoch)*rate_numerator)/period_numerator);
}
std::uint64_t deadline(VideoState& v,std::uint64_t tick) {
    const auto relative=(static_cast<unsigned __int128>(tick)*period_numerator+rate_numerator-1)/rate_numerator;
    if(relative>UINT64_MAX-v.epoch) fail("retrace deadline overflow");
    return v.epoch+static_cast<std::uint64_t>(relative);
}
void dispatch(VideoState& v) {
    if(v.dispatching) fail("recursive retrace dispatch");
    const auto count=elapsed(v);
    if(count<=v.dispatched) return;
    v.dispatched=count; v.dispatching=true;
    try {
        if(v.pre) v.pre(static_cast<u32>(count));
        if(v.flush) {v.active=v.flushed;v.flush=false;}
        v.active.retrace=count;
        query_snapshot.store(query_bound | (v.active.configured ? (v.active.mode.viTVmode & 3) : VI_PROGRESSIVE), std::memory_order_release);
        v.backend.retrace(v.active);
        if(v.post) v.post(static_cast<u32>(count));
    } catch(...) {v.dispatching=false;throw;}
    v.dispatching=false;
}
}
namespace galaxy::platform {
std::uint64_t VideoBackend::monotonic_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void VideoBackend::wait_until_ns(std::uint64_t target) {
    std::unique_lock<std::mutex> lock(idle_mutex);
    idle_changed.wait_until(lock, std::chrono::steady_clock::time_point(std::chrono::nanoseconds(target)), [] { return idle_signalled; });
    idle_signalled = false;
}
void set_retrace_idle_work(RetraceIdleWork work) { idle_work.store(work, std::memory_order_release); }
void signal_retrace_idle_work() {
    { std::lock_guard<std::mutex> lock(idle_mutex); idle_signalled = true; }
    idle_changed.notify_one();
}
void start_native_video(VideoBackend& backend) {
    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    if(video) fail("video already started");
    video=std::make_unique<VideoState>(backend);
    query_snapshot.store(query_bound | VI_PROGRESSIVE, std::memory_order_release);
}
void stop_native_video() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    auto& v=state(); if(v.dispatching) fail("stop during retrace callback");
    query_snapshot.store(0, std::memory_order_release);
    video.reset();
}
void pump_native_video() {dispatch(state());}
}
extern "C" {
void VIInit() {state();}
void VISetTrapFilter(VIBool enabled) { state().pending.trap_filter = enabled != VI_FALSE; }
// Firmware owns idle dimming. Reporting it disabled keeps the game's Wii-only screensaver audio attenuation off.
BOOL VIEnableDimming(BOOL) { state(); return FALSE; }
u32 VIGetDimmingCount() { query_state(); return UINT32_MAX; }
void VIConfigure(const GXRenderModeObj* mode) {
    auto& v=state();
    if(!mode || mode->viTVmode>>2!=VI_NTSC || (mode->viTVmode&3)>VI_PROGRESSIVE ||
       !mode->fbWidth || mode->fbWidth>640 || !mode->efbHeight || mode->efbHeight>528 ||
       !mode->xfbHeight || mode->xfbHeight>528 || !mode->viWidth || mode->viWidth>720 ||
       !mode->viHeight || mode->viHeight>480) fail("unsupported or invalid render mode");
    v.pending.mode=*mode;v.pending.configured=true;
}
void VIFlush() {auto& v=state();v.flushed=v.pending;v.flush=true;}
void VISetBlack(BOOL black) {state().pending.black=black!=0;}
void VISetNextFrameBuffer(void* framebuffer) {state().pending.framebuffer=framebuffer;}
void* VIGetNextFrameBuffer() {return state().flushed.framebuffer;}
void* VIGetCurrentFrameBuffer() {return state().active.framebuffer;}
VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback callback) {
    auto& v=state();const auto previous=v.pre;v.pre=callback;return previous;
}
VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback callback) {
    auto& v=state();const auto previous=v.post;v.post=callback;return previous;
}
u32 VIGetRetraceCount() {auto& v=state();return static_cast<u32>(elapsed(v));}
void VIWaitForRetrace() {
    auto& v=state(); if(v.dispatching) fail("wait during retrace callback");
    while(elapsed(v)<=v.dispatched) {
#ifdef GALAXY_TEST_STAGE
        v.backend.before_wait();
#endif
        const auto work=idle_work.load(std::memory_order_acquire);
        if(work && work()) continue;
        v.backend.wait_until_ns(deadline(v,v.dispatched+1));
    }
    dispatch(v);
}
u32 VIGetTvFormat() {query_state();return VI_NTSC;}
u32 VIGetScanMode() {
    return query_state() & 3;
}
u32 VIGetDTVStatus() {query_state();return 1;}
}
