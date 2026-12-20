#include "compat/native_heap.hpp"
#include "platform/native_video.hpp"
#include <Game/System/FunctionAsyncExecutor.hpp>
#include <Game/Util/Functor.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <strings.h>
#include <thread>
#include <type_traits>
#include <sys/wait.h>
#include <unistd.h>

namespace { JKRExpHeap* stationed_heap; }
// Fixture bootstrap bindings; executor, functor templates, heap and OS code are real.
namespace MR {
JKRHeap* getCurrentHeap() { return JKRHeap::getCurrentHeap(); }
JKRExpHeap* getStationedHeapNapa() { return stationed_heap; }
int strcasecmp(const char* a, const char* b) { return ::strcasecmp(a, b); }
}

namespace {
using Clock = std::chrono::steady_clock;
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "async executor check failed: %s\n", reason); std::abort(); }
}
template <class Predicate> void until(Predicate predicate, const char* reason) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        require(Clock::now() < deadline, reason);
        std::this_thread::yield();
    }
}
struct Queue {
    OSMessage storage{};
    OSMessageQueue queue{};
    Queue() { OSInitMessageQueue(&queue, &storage, 1); }
    void wait() { OSReceiveMessage(&queue, nullptr, OS_MESSAGE_BLOCK); }
    void release() { require(OSSendMessage(&queue, nullptr, OS_MESSAGE_NOBLOCK), "one queue release"); }
};
class TrackedFunctor : public MR::FunctorBase {
public:
    using Function = void (*)(void*);
    TrackedFunctor(Function function, void* context, std::atomic<unsigned>& destroys, bool clone = false)
        : function_(function), context_(context), destroys_(destroys), clone_(clone) {}
    ~TrackedFunctor() override { if (clone_) ++destroys_; }
    void operator()() const override { function_(context_); }
    MR::FunctorBase* clone(JKRHeap* heap) const override {
        return new (heap, 0) TrackedFunctor(function_, context_, destroys_, true);
    }
private:
    Function function_;
    void* context_;
    std::atomic<unsigned>& destroys_;
    bool clone_;
};
void increment(void* value) { ++*static_cast<std::atomic<unsigned>*>(value); }
struct Blocking {
    Queue gate;
    std::atomic<bool> entered{false};
    static void call(void* pointer) {
        auto& self = *static_cast<Blocking*>(pointer);
        self.entered = true;
        self.gate.wait();
    }
};
std::size_t holders(const FunctionAsyncExecutor& executor) {
    const auto token = OSDisableInterrupts();
    const auto count = executor.mHolders.size();
    OSRestoreInterrupts(token);
    return count;
}
void expect_abort(void (*function)(), const char* reason) {
    const auto child = fork();
    require(child >= 0, "fork contract child");
    if (child == 0) { function(); _exit(99); }
    int status;
    require(waitpid(child, &status, 0) == child, "wait contract child");
    require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, reason);
}

void reservation_and_completion() {
    FunctionAsyncExecutor executor;
    Blocking first, second;
    std::atomic<unsigned> destroys{0};
    TrackedFunctor a(Blocking::call, &first, destroys), b(Blocking::call, &second, destroys);
    const auto gate = OSDisableInterrupts();
    executor.start(a, 14, "first");
    executor.start(b, 17, "second");
    auto* first_thread = executor.getOSThread("first");
    auto* second_thread = executor.getOSThread("second");
    require(first_thread && second_thread && first_thread != second_thread, "producer reserves different workers before either can execute");
    require(!first.entered && !second.entered, "worker publication does not require host scheduling");
    require(!executor.isEnd("first") && !executor.isEnd("second"), "active records are incomplete");
    OSRestoreInterrupts(gate);
    until([&] { return first.entered && second.entered; }, "both workers enter independently");
    first.gate.release();
    until([&] { return executor.isEnd("first"); }, "completion polling observes worker publication");
    require(!executor.getOSThread("first") && holders(executor) == 2, "completed unconsumed record is separate from active worker");
    executor.waitForEnd("first");
    require(destroys == 1 && holders(executor) == 1 && !executor.isEnd("first"), "wait consumes and destroys exactly one cloned functor");
    second.gate.release();
    executor.waitForEnd("second");
    require(destroys == 2 && holders(executor) == 0, "both completions reclaimed");

    std::atomic<unsigned> calls{0};
    TrackedFunctor quick(increment, &calls, destroys);
    for (unsigned i = 0; i < 2000; ++i) {
        executor.start(quick, 14, "reused");
        executor.waitForEnd("reused");
        require(calls == i + 1 && holders(executor) == 0, "immediate completion consumption and slot reuse");
    }
    require(destroys == 2002, "every clone destroyed exactly once under reuse");
}

struct MemberTarget {
    std::atomic<unsigned> calls{0};
    void call(unsigned value, void* pointer) {
        require(value == 73 && pointer == this, "real native member functor payload");
        require(galaxy::compat::heap_allocation_enabled() && JKRHeap::getCurrentHeap() == stationed_heap,
                "executor callback runs in wrapper's captured worker heap");
        auto* allocation = new unsigned[32];
        require(JKRHeap::findFromRoot(allocation) == stationed_heap, "worker global allocation uses stationed heap");
        delete[] allocation;
        ++calls;
    }
};
void sealed_parent() {
    auto* parent = JKRExpHeap::create(256 * 1024, JKRHeap::getCurrentHeap(), false);
    require(parent, "executor owner heap");
    {
        galaxy::compat::HeapAllocationScope allocation(parent);
        auto* executor = new FunctionAsyncExecutor;
        require(executor->mHeap != parent && executor->mHeap->getParent() == parent,
                "functors have an independently reserved child heap");
        require(parent->adjustSize() > 0, "executor owner trimmed");
        while (parent->getMaxAllocatableSize(16) >= 32) {
            require(parent->alloc(parent->getMaxAllocatableSize(16), 16), "exhaust owner holes");
        }
        const auto remaining = parent->getFreeSize();
        std::atomic<unsigned> calls{0}, destroys{0};
        TrackedFunctor task(increment, &calls, destroys);
        for (unsigned i = 0; i < 200; ++i) {
            executor->start(task, 14, "sealed-owner");
            executor->waitForEnd("sealed-owner");
        }
        require(calls == 200 && destroys == 200 && parent->getFreeSize() == remaining,
                "late task cloning never consumes trimmed owner heap space");
        delete executor;
    }
    parent->destroy();
}
void real_functors() {
    FunctionAsyncExecutor executor;
    MemberTarget target;
    executor.start(MR::Functor(&target, &MemberTarget::call, 73u, static_cast<void*>(&target)), 14, "member");
    executor.waitForEnd("member");
    require(target.calls == 1, "actual FunctorV2M clone and invocation");
    std::atomic<unsigned> calls{0}, destroys{0};
    TrackedFunctor inline_functor(increment, &calls, destroys);
    require(!executor.startOnMainThread(inline_functor, "inline") && calls == 1 && destroys == 0 && holders(executor) == 0,
            "main-owner submission executes immediately without a completion record");
}

struct MainRequest {
    FunctionAsyncExecutor* executor;
    OSThread* main;
    bool delay_wait;
    Queue allow_wait;
    std::atomic<bool> submitted{false}, returned{false};
    unsigned value = 0;
    std::atomic<unsigned>* destroys;
    static void on_main(void* pointer) {
        auto& self = *static_cast<MainRequest*>(pointer);
        require(OSGetCurrentThread() == self.main, "main callback stays on owning thread");
        self.value = self.delay_wait ? 11 : 29;
    }
    static void on_worker(void* pointer) {
        auto& self = *static_cast<MainRequest*>(pointer);
        TrackedFunctor callback(on_main, &self, *self.destroys);
        require(self.executor->startOnMainThread(callback, "same-main-name"), "worker main dispatch queues");
        self.submitted = true;
        if (self.delay_wait) self.allow_wait.wait();
        self.executor->waitForEnd("same-main-name");
        require(self.value == (self.delay_wait ? 11u : 29u), "wait observes its own main callback writes");
        self.returned = true;
    }
};
void main_dispatch_ownership() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> destroys{0};
    MainRequest first{&executor, OSGetCurrentThread(), true, {}, false, false, 0, &destroys};
    MainRequest second{&executor, OSGetCurrentThread(), false, {}, false, false, 0, &destroys};
    TrackedFunctor a(MainRequest::on_worker, &first, destroys), b(MainRequest::on_worker, &second, destroys);
    executor.start(a, 14, "worker-a");
    until([&] { return first.submitted.load(); }, "first main task queued");
    executor.start(b, 14, "worker-b");
    until([&] { return second.submitted.load(); }, "second same-name task queued by different owner");
    require(!executor.isEnd("same-main-name"), "main owner cannot claim worker-owned task name");
    executor.update();
    for (unsigned i = 0; i < 1000; ++i) std::this_thread::yield();
    require(!second.returned && !first.returned, "second submitter cannot consume first submitter's completion");
    executor.update();
    until([&] { return second.returned.load(); }, "second task consumes its own completion");
    first.allow_wait.release();
    executor.waitForEnd("worker-a");
    executor.waitForEnd("worker-b");
    require(first.returned && second.returned && destroys == 4 && holders(executor) == 0,
            "same-name main dispatch retains distinct lifetimes and exactly-once cleanup");
}

void main_dispatch_heap_context() {
    FunctionAsyncExecutor executor;
    auto* caller = JKRExpHeap::create(1024 * 1024, JKRHeap::sRootHeap, false);
    auto* main_heap = JKRExpHeap::create(256 * 1024, JKRHeap::sRootHeap, false);
    require(caller && main_heap, "separate scene and small system heaps");
    const auto caller_free = caller->getFreeSize();
    const auto main_free = main_heap->getFreeSize();
    std::atomic<bool> submitted{false};
    std::atomic<unsigned> destroys{0};
    struct Allocation {
        JKRHeap* owner;
        void* result = nullptr;
        static void call(void* pointer) {
            auto& self = *static_cast<Allocation*>(pointer);
            require(JKRHeap::getCurrentHeap() == self.owner && galaxy::compat::heap_allocation_enabled(), "main callback inherits submitting scene heap");
            self.result = new (32) unsigned char[295680];
            require(JKRHeap::findFromRoot(self.result) == self.owner, "real Mii-sized allocation belongs to scene");
        }
    } allocation{caller};
    std::thread producer([&] {
        galaxy::compat::HeapAllocationScope scope(caller);
        TrackedFunctor callback(Allocation::call, &allocation, destroys);
        require(executor.startOnMainThread(callback, "scene-allocation"), "scene main callback queued");
        submitted = true;
        executor.waitForEnd("scene-allocation");
        require(JKRHeap::getCurrentHeap() == caller, "submitter heap unchanged");
    });
    until([&] { return submitted.load(); }, "scene callback publication");
    {
        galaxy::compat::HeapAllocationScope scope(main_heap);
        executor.update();
        require(JKRHeap::getCurrentHeap() == main_heap && main_heap->getFreeSize() == main_free, "main owner heap restored without consuming its budget");
    }
    producer.join();
    require(allocation.result && destroys == 1 && holders(executor) == 0, "scene callback completed once");
    delete[] static_cast<unsigned char*>(allocation.result);
    require(caller->getFreeSize() == caller_free, "scene payload released without leakage");
    main_heap->destroy(); caller->destroy();
}

void idle_main_dispatch() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> destroys{0}, frame_calls{0}, idle_calls{0};
    std::atomic<bool> frame_queued{false}, idle_queued{false};
    std::thread frame([&] {
        TrackedFunctor callback(increment, &frame_calls, destroys);
        require(executor.startOnMainThread(callback, "frame-ordered"), "frame callback queued");
        frame_queued = true;
        executor.waitForEnd("frame-ordered");
    });
    until([&] { return frame_queued.load(); }, "frame callback publication");
    std::thread idle([&] {
        TrackedFunctor callback(increment, &idle_calls, destroys);
        require(executor.startOnMainThread(callback, "idle-ordered", true), "idle callback queued");
        idle_queued = true;
        executor.waitForEnd("idle-ordered");
    });
    until([&] { return idle_queued.load(); }, "idle callback publication");
    require(!executor.mMainThreadExec->updateIdle() && !frame_calls && !idle_calls, "idle time neither runs nor reorders a frame-ordered head");
    executor.update();
    require(frame_calls == 1 && !idle_calls, "update keeps queue order");
    require(executor.mMainThreadExec->updateIdle() && idle_calls == 1, "idle head runs at idle time");
    require(!executor.mMainThreadExec->updateIdle(), "empty queue has no idle work");
    frame.join();
    idle.join();
    require(destroys == 2 && holders(executor) == 0, "idle and frame callbacks complete once");
}

struct StepClock : galaxy::platform::VideoBackend {
    std::uint64_t now = 1000, sleeps = 0;
    std::uint64_t monotonic_ns() override { return now; }
    void wait_until_ns(std::uint64_t deadline) override { now = deadline; ++sleeps; }
    void retrace(const galaxy::platform::VideoOutput&) override {}
};
void idle_retrace_wait() {
    StepClock clock;
    galaxy::platform::start_native_video(clock);
    {
        FunctionAsyncExecutor executor;
        std::atomic<unsigned> destroys{0}, calls{0};
        std::atomic<bool> queued{false};
        std::thread producer([&] {
            TrackedFunctor callback(increment, &calls, destroys);
            require(executor.startOnMainThread(callback, "retrace-idle", true), "idle callback queued");
            queued = true;
            executor.waitForEnd("retrace-idle");
        });
        until([&] { return queued.load(); }, "idle callback publication");
        VIWaitForRetrace();
        require(calls == 1 && clock.sleeps == 1, "retrace wait runs idle callbacks before sleeping");
        producer.join();
        require(destroys == 1 && holders(executor) == 0, "retrace idle callback completes once");
    }
    VIWaitForRetrace();
    require(clock.sleeps == 2, "destroyed executor removes its idle work");
    galaxy::platform::stop_native_video();
}

struct MainBatchItem {
    unsigned index;
    unsigned* count;
    std::array<unsigned, 64>* order;
    static void call(void* pointer) {
        auto& self = *static_cast<MainBatchItem*>(pointer);
        (*self.order)[(*self.count)++] = self.index;
    }
};
void full_main_queue() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> destroys{0};
    std::atomic<bool> posted{false};
    std::array<std::array<char, 32>, 64> names{};
    std::array<unsigned, 64> order{};
    std::array<MainBatchItem, 64> items{};
    unsigned count = 0;
    for (unsigned i = 0; i < names.size(); ++i) {
        std::snprintf(names[i].data(), names[i].size(), "batch-%u", i);
        items[i] = {i, &count, &order};
    }
    std::thread producer([&] {
        for (unsigned i = 0; i < names.size(); ++i) {
            TrackedFunctor callback(MainBatchItem::call, &items[i], destroys);
            require(executor.startOnMainThread(callback, names[i].data()), "bounded main callback submission");
        }
        posted = true;
        for (auto& name : names) executor.waitForEnd(name.data());
    });
    until([&] { return posted.load(); }, "exactly64 main callbacks published");
    {
        const auto token = OSDisableInterrupts();
        require(executor.mMainThreadExec->mPending == 64 && executor.mMainThreadExec->mQueue.usedCount == 64,
                "all reserved main slots map to queued callbacks");
        OSRestoreInterrupts(token);
    }
    for (unsigned i = 0; i < 64; ++i) {
        executor.update();
        require(count == i + 1 && order[i] == i, "one FIFO main callback per update");
    }
    producer.join();
    require(destroys == 64 && holders(executor) == 0, "full main queue drains without dropping records");
}
struct SuspendRequest {
    FunctionAsyncExecutor* executor;
    std::atomic<bool> resumed{false};
    void run() {
        require(executor->getOSThread("suspend-self") == OSGetCurrentThread(), "reserved task identity available to its callback");
        OSSuspendThread(OSGetCurrentThread());
        resumed = true;
    }
};
void named_suspend() {
    FunctionAsyncExecutor executor;
    SuspendRequest request{&executor};
    executor.start(MR::Functor(&request, &SuspendRequest::run), 14, "suspend-self");
    auto* thread = executor.getOSThread("suspend-self");
    require(thread, "named identity published before start returns");
    until([&] { return OSIsThreadSuspended(thread); }, "actual scene-style self suspension");
    require(executor.getOSThread("suspend-self") == thread && !request.resumed, "suspended task retains name and identity");
    OSResumeThread(thread);
    executor.waitForEnd("suspend-self");
    require(request.resumed && !executor.getOSThread("suspend-self"), "named resume completes and releases worker");
}

void record_capacity() {
    std::atomic<unsigned> calls{0}, destroys{0};
    std::array<std::array<char, 32>, FunctionAsyncExecutor::kTaskCapacity> names{};
    {
        FunctionAsyncExecutor executor;
        TrackedFunctor callback(increment, &calls, destroys);
        for (unsigned i = 0; i < names.size(); ++i) {
            std::snprintf(names[i].data(), names[i].size(), "record-%u", i);
            executor.start(callback, 14, names[i].data());
            until([&] { return executor.isEnd(names[i].data()); }, "completed record retained until wait");
        }
        require(holders(executor) == 256 && calls == 256 && destroys == 0, "typed record pool preserves original holder count at native size");
        for (auto& name : names) executor.waitForEnd(name.data());
        require(destroys == 256 && holders(executor) == 0, "all native record slots reclaimed");
        executor.start(callback, 14, "after-full");
        executor.waitForEnd("after-full");
    }
    require(destroys == 257, "full pool can be reused without allocation-size constants");
}

struct ShutdownRequest {
    FunctionAsyncExecutor* executor;
    std::atomic<bool> submitted{false};
    std::atomic<unsigned>* callbacks;
    std::atomic<unsigned>* destroys;
    static void run(void* pointer) {
        auto& self = *static_cast<ShutdownRequest*>(pointer);
        TrackedFunctor callback(increment, self.callbacks, *self.destroys);
        self.executor->startOnMainThread(callback, "pending-shutdown");
        self.submitted = true;
        self.executor->waitForEnd("pending-shutdown");
        std::abort();
    }
};
void shutdown_pending() {
    std::atomic<unsigned> callbacks{0}, destroys{0};
    ShutdownRequest request{nullptr, false, &callbacks, &destroys};
    {
        FunctionAsyncExecutor executor;
        request.executor = &executor;
        TrackedFunctor callback(ShutdownRequest::run, &request, destroys);
        executor.start(callback, 14, "shutdown-worker");
        until([&] { return request.submitted.load(); }, "worker main callback queued before teardown");
        until([&] {
            const auto token = OSDisableInterrupts();
            bool claimed = false;
            for (auto* info : executor.mHolders) if (info->isSame("pending-shutdown")) claimed = info->mWaitClaimed;
            OSRestoreInterrupts(token);
            return claimed;
        }, "worker owns a pending completion before teardown");
    }
    require(callbacks == 0 && destroys == 2, "teardown cancels workers before reclaiming unexecuted main callbacks");
}

struct ShutdownRace {
    FunctionAsyncExecutor* executor;
    std::atomic<bool> entered{false}, submit{false};
    std::atomic<unsigned>* callbacks;
    std::atomic<unsigned>* destroys;
    static void run(void* pointer) {
        auto& self = *static_cast<ShutdownRace*>(pointer);
        self.entered = true;
        until([&] { return self.submit.load(); }, "shutdown release before submission");
        TrackedFunctor callback(increment, self.callbacks, *self.destroys);
        self.executor->startOnMainThread(callback, "too-late-main");
        std::abort();
    }
};
void shutdown_submission_race() {
    std::atomic<unsigned> callbacks{0}, destroys{0};
    auto* executor = new (MR::getCurrentHeap(), 0) FunctionAsyncExecutor;
    ShutdownRace request{executor, false, false, &callbacks, &destroys};
    TrackedFunctor callback(ShutdownRace::run, &request, destroys);
    executor->start(callback, 14, "shutdown-race");
    until([&] { return request.entered.load(); }, "owned worker waits before submission");
    std::thread release([&] {
        until([&] {
            const auto token = OSDisableInterrupts();
            const bool stopping = executor->mStopping;
            OSRestoreInterrupts(token);
            return stopping;
        }, "destructor publishes shutdown phase");
        request.submit = true;
    });
    delete executor;
    release.join();
    require(callbacks == 0 && destroys == 1,
            "owned worker self-cancels at shutdown submission boundary before cloning or publishing new work");
}
void third_worker_failure() {
    FunctionAsyncExecutor executor;
    Blocking first, second;
    std::atomic<unsigned> destroys{0};
    TrackedFunctor a(Blocking::call, &first, destroys), b(Blocking::call, &second, destroys);
    executor.start(a, 14, "one");
    executor.start(b, 14, "two");
    executor.start(a, 14, "three");
}
void main_queue_failure() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> calls{0}, destroys{0};
    std::array<std::array<char, 32>, 65> names{};
    std::thread producer([&] {
        TrackedFunctor callback(increment, &calls, destroys);
        for (unsigned i = 0; i < names.size(); ++i) {
            std::snprintf(names[i].data(), names[i].size(), "main-%u", i);
            executor.startOnMainThread(callback, names[i].data());
        }
    });
    producer.join();
}
void record_pool_failure() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> calls{0}, destroys{0};
    std::array<std::array<char, 32>, 257> names{};
    TrackedFunctor callback(increment, &calls, destroys);
    for (unsigned i = 0; i < names.size(); ++i) {
        std::snprintf(names[i].data(), names[i].size(), "pool-%u", i);
        executor.start(callback, 14, names[i].data());
        until([&] { return executor.isEnd(names[i].data()); }, "record retained before pool exhaustion");
    }
}
void ambiguous_background_failure() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> calls{0}, destroys{0};
    TrackedFunctor callback(increment, &calls, destroys);
    executor.start(callback, 14, "ambiguous");
    until([&] { return executor.isEnd("ambiguous"); }, "completed background name retained");
    std::thread producer([&] { executor.start(callback, 14, "ambiguous"); });
    producer.join();
}
void missing_wait_failure() { FunctionAsyncExecutor executor; executor.waitForEnd("never-submitted"); }
void duplicate_owner_failure() {
    FunctionAsyncExecutor executor;
    std::atomic<unsigned> calls{0}, destroys{0};
    TrackedFunctor callback(increment, &calls, destroys);
    executor.start(callback, 14, "duplicate");
    until([&] { return executor.isEnd("duplicate"); }, "first duplicate completes");
    executor.start(callback, 14, "duplicate");
}
}

int main() {
    static_assert(sizeof(FunctionAsyncExecInfo) > 0x34);
    static_assert(std::has_virtual_destructor_v<MR::FunctorBase>);
    void* storage = nullptr;
    require(posix_memalign(&storage, 64, 8 << 20) == 0, "native test arena");
    require(galaxy::compat::configure_heap_arena(storage, 8 << 20), "configure real heap");
    auto* root = JKRExpHeap::createRoot(1, false);
    require(root, "real root heap");
    stationed_heap = JKRExpHeap::create(2 << 20, root, false);
    require(stationed_heap, "separate stationed heap");
    root->becomeCurrentHeap();
    const auto root_free = root->getTotalFreeSize();
    const auto stationed_free = stationed_heap->getTotalFreeSize();
    reservation_and_completion();
    sealed_parent();
    real_functors();
    main_dispatch_ownership();
    main_dispatch_heap_context();
    idle_main_dispatch();
    idle_retrace_wait();
    full_main_queue();
    named_suspend();
    record_capacity();
    shutdown_pending();
    shutdown_submission_race();
    require(root->check() && stationed_heap->check() && root->getTotalFreeSize() == root_free &&
            stationed_heap->getTotalFreeSize() == stationed_free, "all real executor records/functors/workers restore both heaps");
    expect_abort(third_worker_failure, "third active worker request fails explicitly");
    expect_abort(main_queue_failure, "main queue saturation fails explicitly");
    expect_abort(record_pool_failure, "typed task pool exhaustion fails explicitly");
    expect_abort(ambiguous_background_failure, "background names stay unambiguous until consumption");
    expect_abort(missing_wait_failure, "unknown completion cannot dereference end iterator");
    expect_abort(duplicate_owner_failure, "duplicate outstanding owner/name rejected");
    stationed_heap->destroy();
    stationed_heap = nullptr;
    root->destroy();
    std::free(storage);
    std::puts("native async executor contracts passed");
}
