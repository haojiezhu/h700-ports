#include "platform/native_video.hpp"
#include <revolution/os.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace galaxy::platform;
namespace {
void require(bool value,const char* why) {if(!value){std::fprintf(stderr,"native VI: %s\n",why);std::abort();}}
struct Fake : VideoBackend {
    std::uint64_t now=123456789, sleeps=0;
    std::vector<VideoOutput> outputs;
    std::uint64_t monotonic_ns() override {return now;}
    void wait_until_ns(std::uint64_t value) override {require(value>now,"future deadline");now=value;++sleeps;}
    void retrace(const VideoOutput& value) override {outputs.push_back(value);}
};
OSMessageQueue queue;
std::array<OSMessage,1> messages;
std::thread::id owner;
std::vector<unsigned> sequence;
int first,second;
void pre(u32 count) {
    require(std::this_thread::get_id()==owner,"pre callback thread");
    sequence.push_back(1);
    VISetNextFrameBuffer(&second);VIFlush();
    require(count==VIGetRetraceCount(),"callback counter");
}
void post(u32 count) {
    require(std::this_thread::get_id()==owner,"post callback thread");
    sequence.push_back(2);
    OSSendMessage(&queue,reinterpret_cast<OSMessage>(std::uintptr_t(count)),OS_MESSAGE_NOBLOCK);
}
GXRenderModeObj mode() {
    GXRenderModeObj result{};result.viTVmode=VI_TVMODE_NTSC_PROG;
    result.fbWidth=640;result.efbHeight=456;result.xfbHeight=456;result.viWidth=640;result.viHeight=456;return result;
}
void deterministic() {
    Fake clock;const auto epoch=clock.now;owner=std::this_thread::get_id();
    start_native_video(clock);VIInit();VIInit();
    require(VIGetRetraceCount()==0&&VIGetTvFormat()==VI_NTSC&&VIGetDTVStatus()==1,"initial video state");
    require(!VIEnableDimming(TRUE)&&VIGetDimmingCount()==UINT32_MAX,"firmware owns sleep; no Wii dimming countdown");
    VISetTrapFilter(VI_TRUE);
    auto config=mode();VIConfigure(&config);VISetNextFrameBuffer(&first);VISetBlack(FALSE);VIFlush();
    config.fbWidth=1;
    require(!VIGetCurrentFrameBuffer()&&VIGetNextFrameBuffer()==&first,"buffer deferred until retrace");
    VIWaitForRetrace();
    require(clock.now-epoch==16683334&&VIGetRetraceCount()==1,"first NTSC deadline rounded upward");
    require(clock.outputs.back().configured&&clock.outputs.back().mode.fbWidth==640&&!clock.outputs.back().black&&
        VIGetCurrentFrameBuffer()==&first&&clock.outputs.back().trap_filter,"flushed copied mode and buffer latched");
    VISetTrapFilter(VI_FALSE);
    VISetNextFrameBuffer(&second);
    require(VIGetNextFrameBuffer()==&first,"next framebuffer exposes flushed state only");
    VISetBlack(TRUE);VIWaitForRetrace();require(!clock.outputs.back().black&&VIGetCurrentFrameBuffer()==&first,
        "unflushed state must not latch");
    VIFlush();VIWaitForRetrace();require(clock.outputs.back().black&&!clock.outputs.back().trap_filter,"flushed black and trap-filter metadata latch");
    OSInitMessageQueue(&queue,messages.data(),messages.size());
    require(!VISetPreRetraceCallback(pre)&&!VISetPostRetraceCallback(post),"callback installation");
    VIWaitForRetrace();
    require(sequence==std::vector<unsigned>{1,2}&&VIGetCurrentFrameBuffer()==&second,"pre-flush latch and callback order");
    OSMessage message=nullptr;
    require(OSReceiveMessage(&queue,&message,OS_MESSAGE_NOBLOCK)&&reinterpret_cast<std::uintptr_t>(message)==VIGetRetraceCount(),
        "actual JUTVideo-shaped one-slot retrace queue");
    require(VISetPreRetraceCallback(nullptr)==pre&&VISetPostRetraceCallback(nullptr)==post,"callback replacement returns prior callback");
    const auto before=clock.outputs.size();const auto slept=clock.sleeps;
    clock.now=epoch+1001000000000ull;
    require(VIGetRetraceCount()==60000,"exact NTSC rational counter");
    pump_native_video();require(clock.outputs.size()==before+1&&clock.outputs.back().retrace==60000&&clock.sleeps==slept,
        "missed retraces coalesce without replaying presentations");
    pump_native_video();require(clock.outputs.size()==before+1,"same deadline not dispatched twice");
    clock.now=epoch+static_cast<std::uint64_t>((static_cast<unsigned __int128>(UINT32_MAX)+2)*1001000000000ull/60000)+1;
    require(VIGetRetraceCount()==1,"public retrace counter wraps at 32 bits");
    stop_native_video();
}
void worker_queries() {
    Fake backend;
    start_native_video(backend);
    auto worker_expect = [](u32 expected) {
        std::thread worker([=] {
            require(VIGetScanMode() == expected && VIGetTvFormat() == VI_NTSC && VIGetDTVStatus() == 1,
                "worker reads latched video metadata");
            require(VIGetDimmingCount() == UINT32_MAX, "worker dimming query");
        });
        worker.join();
    };
    worker_expect(VI_PROGRESSIVE);
    auto config = mode(); config.viTVmode = VI_TVMODE_NTSC_INT;
    VIConfigure(&config); VIFlush(); worker_expect(VI_PROGRESSIVE);
    VIWaitForRetrace(); worker_expect(VI_INTERLACE);
    std::atomic<bool> started{false};
    std::thread worker([&] {
        started = true;
        for (unsigned i = 0; i < 100000; ++i) {
            const auto scan = VIGetScanMode();
            require(scan == VI_INTERLACE || scan == VI_PROGRESSIVE, "concurrent query sees a complete snapshot");
            require(VIGetTvFormat() == VI_NTSC && VIGetDTVStatus() == 1, "fixed capabilities do not touch backend");
        }
    });
    while (!started) std::this_thread::yield();
    for (unsigned i = 0; i < 500; ++i) {
        config.viTVmode = i & 1 ? VI_TVMODE_NTSC_PROG : VI_TVMODE_NTSC_INT;
        VIConfigure(&config); VIFlush(); VIWaitForRetrace();
    }
    worker.join();
    stop_native_video();
    start_native_video(backend); worker_expect(VI_PROGRESSIVE); stop_native_video();
}
struct Real : VideoBackend {
    std::uint64_t fields=0;
    void retrace(const VideoOutput& output) override {fields=output.retrace;}
};
Fake* idle_clock=nullptr;
unsigned idle_runs=0, idle_budget=0;
std::uint64_t idle_slept=0;
bool idle_step() {
    require(std::this_thread::get_id()==owner,"idle work runs on the video owner");
    if(!idle_budget) return false;
    require(idle_clock->sleeps==idle_slept,"queued idle work runs before the owner sleeps");
    --idle_budget;++idle_runs;idle_clock->now+=4000000;return true;
}
void idle_work() {
    Fake clock;idle_clock=&clock;owner=std::this_thread::get_id();
    start_native_video(clock);
    set_retrace_idle_work(idle_step);
    idle_budget=2;idle_slept=clock.sleeps;VIWaitForRetrace();
    require(idle_runs==2&&clock.sleeps==idle_slept+1&&VIGetRetraceCount()==1,"idle work drains, then the wait sleeps once");
    idle_budget=10;idle_slept=clock.sleeps;VIWaitForRetrace();
    require(idle_runs==7&&clock.sleeps==idle_slept&&VIGetRetraceCount()==2,"idle work stops at the retrace deadline");
    idle_budget=0;
    set_retrace_idle_work(nullptr);
    stop_native_video();
}
std::atomic<bool> queued{false};
std::atomic<std::uint64_t> ran_at{0};
bool queued_step() {
    if(!queued.exchange(false)) return false;
    ran_at=std::chrono::steady_clock::now().time_since_epoch().count();return true;
}
void idle_wakeup() {
    Real backend;owner=std::this_thread::get_id();start_native_video(backend);VIWaitForRetrace();
    set_retrace_idle_work(queued_step);
    const auto start=std::chrono::steady_clock::now();
    std::thread producer([]{std::this_thread::sleep_for(std::chrono::milliseconds(3));queued=true;signal_retrace_idle_work();});
    VIWaitForRetrace();producer.join();
    const auto ran=std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(ran_at.load()));
    require(ran_at&&ran>start&&ran-start<std::chrono::microseconds(16683),"a signalled wait runs new idle work before its retrace");
    set_retrace_idle_work(nullptr);
    stop_native_video();
}
void paced() {
    Real backend;start_native_video(backend);auto config=mode();VIConfigure(&config);VIFlush();
    const auto begin=std::chrono::steady_clock::now();
    for(unsigned i=0;i<60;++i) VIWaitForRetrace();
    const auto seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count();
    require(seconds>=0.99&&seconds<2.5&&backend.fields>=60,"real monotonic retrace pacing");
    std::printf("native VI: %llu elapsed retraces in %.6f s\n",static_cast<unsigned long long>(backend.fields),seconds);
    stop_native_video();
}
}
int main(){deterministic();worker_queries();idle_work();idle_wakeup();paced();std::puts("native VI clock, callbacks, flush, idle work and owner-thread pacing passed");}
