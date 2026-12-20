#include "graphics/native_gx_sdk.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <new>
#include <revolution/gx.h>
#undef gx
#include <cstdio>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <vector>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void require(bool ok,const char* why) { if(!ok) { std::fprintf(stderr,"completion: %s\n",why);std::abort(); } }
std::vector<unsigned> events;
JKRHeap* callback_heap = nullptr;
bool query_depth_in_callback=false;
void check_callback_heap() { if (callback_heap) require(galaxy::compat::heap_allocation_enabled() && JKRHeap::getCurrentHeap()==callback_heap,"game callback allocation scope restored"); }
void sync(u16 token) { check_callback_heap(); if(query_depth_in_callback){u32 depth=0;GXPeekZ(639,455,&depth);require(depth==0x123456,"callback depth result");check_callback_heap();} events.push_back(0x10000+token); }
void done() { check_callback_heap(); events.push_back(0x20000); }
struct Sink : CommandSink {
    bool draw(const State&,const Draw&,MemoryReader&) override { events.push_back(1);return true; }
    bool bp_write(const State&,std::uint8_t,std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
struct Backend : GpuCompletionBackend {
    bool fail=false, abort=false;
    void wait_until_idle() override { events.push_back(2);if(abort)request_gpu_abort();if(fail)throw std::runtime_error("driver wait failed"); }
};
struct PeekBackend : EfbPeekBackend {
    unsigned calls=0;bool fail=false;
    std::uint32_t peek_depth(int x,int y) override {
        require(!galaxy::compat::heap_allocation_enabled(),"depth driver allocations use host scope");
        require(x==639&&y==455,"native depth coordinates retained");++calls;
        if(fail)throw std::runtime_error("depth read failed");
        return 0x123456;
    }
    std::uint32_t peek_color(int x,int y) override {
        require(!galaxy::compat::heap_allocation_enabled(),"colour driver allocations use host scope");
        require(x==3&&y==4,"native colour coordinates retained");++calls;
        if(fail)throw std::runtime_error("colour read failed");
        return 0x80112233;
    }
};
void depth_queries() {
    Sink sink;PeekBackend backend;std::uint32_t output=99;
    {
        NativeGx context(sink,{},nullptr,nullptr,nullptr,nullptr,&backend);NativeGxBinding binding(context);
        GXPeekZ(639,455,&output);require(output==0x123456&&backend.calls==1,"synchronous D24 result");
        for(unsigned type=0;type<3;++type){bool rejected=false;try{GXPeekZ(type==0?640:639,type==1?456:455,type==2?nullptr:&output);}catch(const std::invalid_argument&){rejected=true;}
            require(rejected&&output==0x123456&&backend.calls==1,"bad depth query cannot publish or call driver");}
        backend.fail=true;bool rejected=false;try{GXPeekZ(639,455,&output);}catch(const std::runtime_error&){rejected=true;}
        require(rejected&&output==0x123456&&context.error()==NativeError::processing_exception,"depth failure latches without result publication");
    }
    {NativeGx context(sink);NativeGxBinding binding(context);bool rejected=false;
     try{GXPeekZ(0,0,&output);}catch(const std::logic_error&){rejected=true;}
     require(rejected&&output==0x123456,"missing depth backend cannot fabricate a result");}
}
void color_queries() {
    Sink sink;PeekBackend backend;std::uint32_t output=99;
    NativeGx context(sink,{},nullptr,nullptr,nullptr,nullptr,&backend);NativeGxBinding binding(context);
    GXPokeAlphaRead(GX_READ_NONE);GXPeekARGB(3,4,&output);require(output==0x80112233,"stored alpha read");
    GXPokeAlphaRead(GX_READ_FF);GXPeekARGB(3,4,&output);require(output==0xff112233,"alpha read as 0xff");
    GXPokeAlphaRead(GX_READ_00);GXPeekARGB(3,4,&output);require(output==0x00112233,"alpha read as 0x00");
    bool rejected=false;try{GXPeekARGB(640,4,&output);}catch(const std::invalid_argument&){rejected=true;}
    require(rejected&&output==0x00112233&&backend.calls==3,"bad colour query cannot publish or call driver");
    backend.fail=true;rejected=false;try{GXPeekARGB(3,4,&output);}catch(const std::runtime_error&){rejected=true;}
    require(rejected&&output==0x00112233&&context.error()==NativeError::processing_exception,"colour failure latches without result publication");
}
void deferred_draw_syncs() {
    struct Snapshots : GpuCompletionBackend, EfbPeekBackend, DisplayCopyBackend {
        int taken=0,selected=-1,released=0;
        void wait_until_idle() override { events.push_back(2); }
        std::uint32_t peek_depth(int,int) override { return selected<0?0xffffff:0x100000u+unsigned(selected); }
        std::uint32_t peek_color(int,int) override { return 0; }
        int snapshot_efb() override { events.push_back(3); return taken++; }
        void select_snapshot(int index) override { selected=index; }
        void release_snapshot(int) override { ++released; }
        void copy_display(const DisplayCopy&, std::uint8_t*, std::size_t) override { events.push_back(4); }
    } backend;
    Sink sink; events.clear();
    std::vector<std::uint32_t> depths;
    static std::vector<std::uint32_t>* seen; seen=&depths;
    {
        NativeGx context(sink,{},&backend,nullptr,&backend,nullptr,&backend);NativeGxBinding binding(context);
        alignas(32) static std::uint8_t xfb[512];
        galaxy_gx_register_framebuffer(xfb, sizeof xfb);
        GXSetDispCopySrc(0, 0, 16, 16); GXSetDispCopyDst(16, 16); GXSetDispCopyYScale(1);
        GXSetDrawSyncCallback([](u16 token){ u32 z=0; GXPeekZ(1,2,&z); seen->push_back(z); events.push_back(0x10000+token); });
        GXSetDrawSync(5); GXSetDrawSync(6);
        require(events==std::vector<unsigned>{3,3} && depths.empty(),"callbacks wait for a later completion boundary");
        u32 live=0; GXPeekZ(1,2,&live); require(live==0xffffff,"peeks outside callbacks read the live EFB");
        GXDrawDone();
        require(events==std::vector<unsigned>{3,3,2} && depths.empty(),"the token frame's completion leaves its callbacks pending");
        GXCopyDisp(xfb, GX_FALSE);
        GXDrawDone();
        require(events==std::vector<unsigned>{3,3,2,4,2,0x10005,0x10006} && depths==std::vector<std::uint32_t>{0x100000,0x100001},
                "a later frame's completion runs callbacks in token order against their own snapshots");
        require(backend.released==2 && backend.selected==-1,"snapshots are released and live reads restored");
        GXDrawDone();
        require(events.size()==8,"callbacks run once");
        GXSetDrawSync(7);
        galaxy_gx_complete_draw_syncs();
        require(events.size()==11&&events[8]==3&&events[9]==2&&events[10]==0x10007&&depths.back()==0x100002,
                "completing draw syncs runs a pending callback against its snapshot at once");
    }
}
void worker_snapshots() {
    struct Snapshots : GpuCompletionBackend, EfbPeekBackend, DisplayCopyBackend {
        std::promise<void> capturing, resume;
        int attempts = 0, retained = 0, released = 0;
        bool fail_next = false;
        void wait_until_idle() override {}
        void copy_display(const DisplayCopy&, std::uint8_t*, std::size_t) override {}
        std::uint32_t peek_depth(int, int) override { return 0; }
        std::uint32_t peek_color(int, int) override { return 0; }
        bool peek_depth_snapshot(int index, int, int, std::uint32_t& z) const override {
            z = index;
            return true;
        }
        int snapshot_efb() override {
            if (++attempts == 1) {
                capturing.set_value();
                resume.get_future().wait();
            }
            if (fail_next) { fail_next = false; return -1; }
            return attempts;
        }
        void retain_snapshot(int index) override { require(index > 0, "only retain successful captures"); ++retained; }
        void release_snapshot(int) override { ++released; }
    } backend;
    Sink sink;
    NativeGx context(sink, {}, &backend, nullptr, &backend, nullptr, &backend);
    NativeGxBinding binding(context);
    alignas(32) static std::uint8_t xfb[512];
    galaxy_gx_register_framebuffer(xfb, sizeof xfb);
    GXSetDispCopySrc(0, 0, 16, 16); GXSetDispCopyDst(16, 16); GXSetDispCopyYScale(1);
    context.set_effect_reuse([] { return true; });
    context.start_worker([] {}, [] {});
    static std::vector<unsigned> seen;
    auto callback = +[](u16 token) {
        u32 depth = 0;
        GXPeekZ(1, 2, &depth);
        seen.push_back(token * 100 + depth);
    };
    GXSetDrawSyncCallback(callback);
    auto picture = [] { GXCopyDisp(xfb, GX_FALSE); };
    auto check = [&](std::vector<unsigned> expected, const char* why) {
        context.complete_draw_syncs();
        context.drain();
        require(seen == expected, why);
        seen.clear();
    };
    int lens, other;
    GXSetDrawSync(1);
    backend.capturing.get_future().wait();
    galaxy_gx_set_effect_draw_sync(5, &lens);
    picture();
    GXSetDrawSync(1);
    galaxy_gx_set_effect_draw_sync(6, &lens);
    picture();
    picture();
    require(seen.empty(), "the owner polls a pending capture without waiting");
    backend.resume.set_value();
    check({101, 502, 101, 602}, "worker retains pending captures and keeps alternating result tokens");
    GXSetDrawSync(1); GXSetDrawSync(2); picture();
    GXSetDrawSync(2); picture();
    check({103, 204, 205}, "an omitted sync changes the capture point");
    GXSetDrawSync(3); picture();
    GXSetDrawSyncCallback([](u16 token) {
        u32 depth = 0;
        GXPeekZ(1, 2, &depth);
        seen.push_back(token * 100 + depth + 1000);
    });
    GXSetDrawSync(3); picture();
    check({306, 1307}, "callback replacement requires a new capture");
    GXSetDrawSyncCallback(callback);
    galaxy_gx_set_effect_draw_sync(5, &lens); picture();
    galaxy_gx_set_effect_draw_sync(5, &other); picture();
    check({508, 509}, "different effects cannot share an alternating token");
    backend.fail_next = true;
    GXSetDrawSync(4); picture();
    GXSetDrawSync(4); picture();
    check({400, 411}, "a failed capture is retried without changing the previous result");
    context.stop_worker();
    require(backend.retained == 2 && backend.released == 12, "each successful reference released once");
}
void snapshot_peeks() {
    struct Snapshots : GpuCompletionBackend, EfbPeekBackend, DisplayCopyBackend {
        int taken=0,peeks=0;
        void wait_until_idle() override {}
        std::uint32_t peek_depth(int,int) override { ++peeks; return 0xffffff; }
        std::uint32_t peek_color(int,int) override { ++peeks; return 0x10ffffff; }
        int snapshot_efb() override { return taken++; }
        bool peek_depth_snapshot(int index,int x,int y,std::uint32_t& value) const override {
            if(index==1)return false;
            value=0x200000u+unsigned(x+y);return true;
        }
        bool peek_color_snapshot(int index,int x,int y,std::uint32_t& value) const override {
            if(index==1)return false;
            value=0xf0000000u+unsigned(x+y);return true;
        }
        void copy_display(const DisplayCopy&, std::uint8_t*, std::size_t) override {}
    } backend;
    Sink sink;
    std::vector<std::uint32_t> values;
    static std::vector<std::uint32_t>* seen; seen=&values;
    {
        NativeGx context(sink,{},&backend,nullptr,&backend,nullptr,&backend);NativeGxBinding binding(context);
        alignas(32) static std::uint8_t xfb[512];
        galaxy_gx_register_framebuffer(xfb, sizeof xfb);
        GXSetDispCopySrc(0, 0, 16, 16); GXSetDispCopyDst(16, 16); GXSetDispCopyYScale(1);
        GXPokeAlphaRead(GX_READ_NONE);
        GXSetDrawSyncCallback([](u16){ u32 z=0,c=0; GXPeekZ(1,2,&z); GXPeekARGB(3,4,&c); seen->push_back(z); seen->push_back(c); });
        GXSetDrawSync(5); GXSetDrawSync(6);
        GXDrawDone(); GXCopyDisp(xfb, GX_FALSE); GXDrawDone();
        require(values==std::vector<std::uint32_t>{0x200003,0xf0000007,0xffffff,0x10ffffff} && backend.peeks==2,
                "ready snapshots answer callback peeks directly; others peek through the backend");
        u32 live=0; GXPeekZ(1,2,&live);
        require(live==0xffffff && backend.peeks==3,"peeks outside callbacks read the live EFB");
    }
}
void driver_allocations() {
    void* arena = nullptr;
    require(!posix_memalign(&arena,64,2*1024*1024),"heap arena");
    require(galaxy::compat::configure_heap_arena(arena,2*1024*1024),"configure heap arena");
    auto* root=JKRExpHeap::createRoot(1,false);require(root,"root heap");
    auto* game=JKRExpHeap::create(16384,root,false);require(game,"small game heap");
    events.reserve(32);
    struct AllocatingBackend : GpuCompletionBackend, EfbPeekBackend {
        std::uint32_t peek_depth(int,int) override {wait_until_idle();return 0x123456;}
        std::uint32_t peek_color(int,int) override {wait_until_idle();return 0;}
        void wait_until_idle() override {
            require(!galaxy::compat::heap_allocation_enabled(),"GPU driver wait must use host allocations");
            auto* allocation=::operator new(16576);
            require(!JKRHeap::findFromRoot(allocation),"driver allocation cannot enter game arena");
            ::operator delete(allocation);
        }
    } backend;
    Sink sink;
    {
        NativeGx context(sink,{},&backend,nullptr,nullptr,nullptr,&backend);NativeGxBinding binding(context);
        galaxy::compat::HeapAllocationScope allocation(game);
        const auto before=game->getFreeSize();callback_heap=game;
        GXSetDrawDoneCallback(done);GXSetDrawSyncCallback(sync);GXDrawDone();query_depth_in_callback=true;GXSetDrawSync(7);query_depth_in_callback=false;GXPixModeSync();
        check_callback_heap();callback_heap=nullptr;
        require(game->getFreeSize()==before,"driver waits preserve game heap capacity");
    }
    game->destroy();root->destroy();std::free(arena);
}
}
int main() {
    Sink sink; Backend backend;
    {
        NativeGx context(sink,{},&backend); NativeGxBinding binding(context);
        require(GXSetDrawSyncCallback(sync)==nullptr&&GXSetDrawDoneCallback(done)==nullptr,"initial callback registration");
        GXClearVtxDesc();GXSetVtxDesc(GX_VA_POS,GX_DIRECT);GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
        GXBegin(GX_POINTS,GX_VTXFMT0,1);GXPosition3f32(0,0,0);GXEnd();GXSetDrawSync(19);
        require(events==std::vector<unsigned>{1,2,0x10013},"token callback follows draw and real completion backend");
        GXDrawDone();GXSetDrawDone();GXPixModeSync();GXTexModeSync();
        // Pixel/texture mode syncs order GPU work only; they never wait for completion.
        require(events==std::vector<unsigned>{1,2,0x10013,2,0x20000,2,0x20000},"ordered done and synchronization boundaries");
        require(GXSetDrawSyncCallback(nullptr)==sync&&GXSetDrawDoneCallback(nullptr)==done,"callback replacement returns previous");
        GXFifoObj fifo{};require(GXGetCPUFifo(&fifo)==GX_FALSE,"no invented hardware FIFO pointers");
    }
    events.clear();
    {
        NativeGx context(sink,{},&backend);NativeGxBinding binding(context);GXSetDrawSyncCallback(sync);backend.fail=true;
        bool rejected=false;try{GXSetDrawSync(27);}catch(const std::runtime_error&){rejected=true;}
        require(rejected&&events==std::vector<unsigned>{2}&&context.error()==NativeError::processing_exception,"failed GPU wait never publishes callback and latches failure");
    }
    events.clear(); backend.fail=false; backend.abort=true;
    {
        NativeGx context(sink,{},&backend);NativeGxBinding binding(context);GXSetDrawSyncCallback(sync);
        bool rejected=false;try{GXSetDrawSync(31);}catch(const std::runtime_error&){rejected=true;}
        require(rejected&&events==std::vector<unsigned>{2}&&context.error()==NativeError::processing_exception,"watchdog abort never publishes token and remains on owner thread");
    }
    events.clear();
    {
        NativeGx context(sink);NativeGxBinding binding(context);GXSetDrawDoneCallback(done);
        bool rejected=false;try{GXDrawDone();}catch(const std::logic_error&){rejected=true;}
        require(rejected&&events.empty(),"missing backend cannot report successful GPU completion");
    }
    depth_queries(); color_queries(); driver_allocations(); deferred_draw_syncs(); worker_snapshots(); snapshot_peeks();
    std::puts("actual GX SDK completion ordering, callback ownership and backend failure passed");
}
