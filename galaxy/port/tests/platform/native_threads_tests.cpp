#include "platform/native_threads.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JASCalc.hpp>
#include <JSystem/JAudio2/JASTaskThread.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <Game/System/OSThreadWrapper.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

using CommandPool = JASTaskThread::ThreadMemPool;
// Fixture boundaries: scheduling tests use the real task producer/consumer and pool.
CommandPool* JASKernel::sCommandHeap;
CommandPool* JASKernel::getCommandHeap() { return sCommandHeap; }
void JASCalc::bcopy(const void* source, void* destination, u32 size) { std::memcpy(destination, source, size); }

namespace {
using Clock = std::chrono::steady_clock;
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "native thread check failed: %s\n", reason); std::abort(); }
}
template <class Predicate> void until(Predicate predicate, const char* reason) {
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    while (!predicate()) {
        require(Clock::now() < deadline, reason);
        std::this_thread::yield();
    }
}
struct Thread {
    OSThread record{};
    std::array<unsigned char, 8192> console_stack{};
    std::function<void*()> function;
    explicit Thread(std::function<void*()> work, bool detached = false) : function(std::move(work)) {
        require(OSCreateThread(&record, [](void* p) { return static_cast<Thread*>(p)->function(); }, this,
                               console_stack.data() + console_stack.size(), console_stack.size(), 16, detached), "create thread");
    }
    ~Thread() { OSCancelThread(&record); if (!(record.attr & 1)) OSJoinThread(&record, nullptr); }
    void resume() { require(OSResumeThread(&record) == 1, "initial resume count"); }
    void* join() {
        void* result = nullptr;
        require(OSJoinThread(&record, &result), "join thread");
        return result;
    }
};
void queued(OSThread* thread, OSThreadQueue* queue) {
    until([&] {
        const auto previous = OSDisableInterrupts();
        const bool sleeping = thread->queue == queue;
        OSRestoreInterrupts(previous);
        return sleeping;
    }, "thread reaches expected wait queue");
}
void queue_order() {
    std::array<OSMessage, 3> storage{};
    OSMessageQueue queue{};
    OSInitMessageQueue(&queue, storage.data(), storage.size());
    int a, b, c, d;
    OSMessage message = &d;
    require(!OSReceiveMessage(&queue, &message, 0) && message == &d, "empty receive preserves destination");
    require(OSSendMessage(&queue, &a, 0) && OSSendMessage(&queue, &b, 0), "FIFO enqueue");
    require(OSJamMessage(&queue, &c, 0), "jam at head");
    require(!OSSendMessage(&queue, &d, 0) && !OSJamMessage(&queue, &d, 0), "bounded full queue");
    require(OSReceiveMessage(&queue, &message, 0) && message == &c, "jam is first");
    require(OSSendMessage(&queue, nullptr, 0), "null is a valid message");
    require(OSReceiveMessage(&queue, &message, 0) && message == &a, "FIFO after jam");
    require(OSReceiveMessage(&queue, nullptr, 0), "null destination discards exactly one");
    require(OSReceiveMessage(&queue, &message, 0) && message == nullptr, "ring wrap preserves null");
    require(!OSReceiveMessage(&queue, &message, 0), "fully drained");
}
void producers_consumers() {
    constexpr unsigned producer_count = 4, consumer_count = 3, per_producer = 1500;
    std::array<unsigned, producer_count * per_producer> values{};
    std::array<std::atomic<unsigned>, producer_count * per_producer> seen{};
    std::array<OSMessage, 7> storage{};
    OSMessageQueue queue{};
    OSInitMessageQueue(&queue, storage.data(), storage.size());
    std::vector<std::thread> consumers, producers;
    for (unsigned i = 0; i < consumer_count; ++i) consumers.emplace_back([&] {
        OSMessage message;
        while (OSReceiveMessage(&queue, &message, 1) && message) {
            auto* value = static_cast<unsigned*>(message);
            require(value >= values.data() && value < values.data() + values.size(), "complete native pointer");
            require(*value == static_cast<unsigned>(value - values.data()), "message payload publication");
            ++seen[*value];
        }
    });
    for (unsigned i = 0; i < producer_count; ++i) producers.emplace_back([&, i] {
        for (unsigned n = 0; n < per_producer; ++n) {
            const auto index = i * per_producer + n;
            values[index] = index;
            require(OSSendMessage(&queue, &values[index], 1), "blocked producer eventually sends");
        }
    });
    for (auto& producer : producers) producer.join();
    for (unsigned i = 0; i < consumer_count; ++i) OSSendMessage(&queue, nullptr, 1);
    for (auto& consumer : consumers) consumer.join();
    for (auto& count : seen) require(count == 1, "MPMC delivers each message exactly once");
}
void atomic_sleep_wake() {
    OSThreadQueue waiters{};
    OSInitThreadQueue(&waiters);
    unsigned published = 0, consumed = 0;
    Thread consumer([&]() -> void* {
        for (unsigned n = 1; n <= 3000; ++n) {
            const auto previous = OSDisableInterrupts();
            while (published < n) OSSleepThread(&waiters);
            consumed = n;
            OSRestoreInterrupts(previous);
        }
        return &published;
    });
    consumer.resume();
    for (unsigned n = 1; n <= 3000; ++n) {
        const auto previous = OSDisableInterrupts();
        published = n;
        OSWakeupThread(&waiters);
        OSRestoreInterrupts(previous);
        until([&] {
            const auto token = OSDisableInterrupts();
            const bool ready = consumed == n;
            OSRestoreInterrupts(token);
            return ready;
        }, "atomic predicate/sleep cannot lose wake");
    }
    require(consumer.join() == &published, "thread return pointer");
    require(waiters.head == nullptr && waiters.tail == nullptr, "sleep queue drained");
}
void critical_and_mutex() {
    const auto first = OSDisableInterrupts();
    require(first && !OSDisableInterrupts(), "nested critical previous-state token");
    require(!OSRestoreInterrupts(FALSE), "false restore remains disabled");
    require(OSDisableScheduler() == 0 && OSDisableScheduler() == 1, "nested scheduler disable");
    require(OSEnableScheduler() == 2 && OSEnableScheduler() == 1, "nested scheduler enable");
    require(!OSRestoreInterrupts(first) && OSEnableInterrupts(), "outer restore releases gate");
    OSMutex mutex;
    OSInitMutex(&mutex);
    std::atomic<bool> owned{false}, attempt_gate{false};
    std::thread holder([&] {
        OSLockMutex(&mutex);
        OSLockMutex(&mutex);
        owned = true;
        until([&] { return attempt_gate.load(); }, "gate contention request");
        const auto token = OSDisableInterrupts();
        OSUnlockMutex(&mutex);
        OSUnlockMutex(&mutex);
        OSRestoreInterrupts(token);
    });
    until([&] { return owned.load(); }, "mutex holder ready");
    const auto token = OSDisableInterrupts();
    require(token && !OSDisableInterrupts(), "nested gate before contended mutex");
    attempt_gate = true;
    OSLockMutex(&mutex);
    require(!OSDisableInterrupts(), "contended mutex restores disabled state");
    OSUnlockMutex(&mutex);
    OSRestoreInterrupts(token);
    holder.join();
    require(OSTryLockMutex(&mutex), "mutex is available after inversion test");
    std::thread non_owner([&] { OSUnlockMutex(&mutex); });
    non_owner.join();
    std::atomic<bool> acquired{true};
    std::thread checker([&] { acquired = OSTryLockMutex(&mutex); if (acquired) OSUnlockMutex(&mutex); });
    checker.join();
    require(!acquired, "non-owner unlock cannot release owner's mutex");
    OSUnlockMutex(&mutex);
    OSDestroyMutex(&mutex);
}
void contended_mutex_handoff() {
    OSMutex mutex;
    OSInitMutex(&mutex);
    unsigned counter = 0;
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < 4; ++t)
        workers.emplace_back([&] {
            for (unsigned i = 0; i < 20000; ++i) {
                OSLockMutex(&mutex);
                OSLockMutex(&mutex);
                ++counter;
                OSUnlockMutex(&mutex);
                OSUnlockMutex(&mutex);
            }
        });
    for (auto& worker : workers) worker.join();
    require(counter == 80000, "contended OS mutex excludes and hands off without lost wakes");
    OSDestroyMutex(&mutex);
}
void cancel_waiting_with_mutex() {
    OSMutex mutex;
    OSInitMutex(&mutex);
    OSMessage slot;
    OSMessageQueue queue{};
    OSInitMessageQueue(&queue, &slot, 1);
    OSSendMessage(&queue, nullptr, 0);
    std::atomic<bool> escaped{false};
    Thread worker([&]() -> void* {
        OSLockMutex(&mutex);
        OSLockMutex(&mutex);
        OSSendMessage(&queue, &mutex, 1);
        escaped = true;
        return nullptr;
    }, true);
    worker.resume();
    queued(&worker.record, &queue.queueSend);
    OSDetachThread(&worker.record);
    OSCancelThread(&worker.record);
    require(OSIsThreadTerminated(&worker.record) && !escaped, "detached cancel synchronously quiesces blocked producer");
    require(queue.queueSend.head == nullptr && queue.queueSend.tail == nullptr, "cancel unlinks waiter");
    require(OSTryLockMutex(&mutex), "cancel releases all recursive OS mutex ownership");
    OSUnlockMutex(&mutex);
    OSDestroyMutex(&mutex);
}
void blocked_mutex_control() {
    OSMutex mutex;
    OSInitMutex(&mutex);
    OSLockMutex(&mutex);
    OSLockMutex(&mutex);
    std::atomic<bool> attempted{false}, acquired{false};
    Thread canceled([&]() -> void* {
        attempted = true;
        OSLockMutex(&mutex);
        acquired = true;
        OSUnlockMutex(&mutex);
        return nullptr;
    });
    canceled.resume();
    until([&] { return attempted.load(); }, "mutex cancellation worker enters");
    until([&] {
        const auto token = OSDisableInterrupts();
        const bool waiting = canceled.record.state == OS_THREAD_STATE_WAITING;
        OSRestoreInterrupts(token);
        return waiting;
    }, "worker blocks inside owned mutex API");
    OSCancelThread(&canceled.record);
    require(!acquired && canceled.join() == reinterpret_cast<void*>(UINTPTR_MAX), "cancel mutex waiter while parent retains mutex");
    attempted = false;
    Thread suspended([&]() -> void* {
        attempted = true;
        OSLockMutex(&mutex);
        acquired = true;
        OSUnlockMutex(&mutex);
        return nullptr;
    });
    suspended.resume();
    until([&] { return attempted.load(); }, "mutex suspension worker enters");
    require(OSSuspendThread(&suspended.record) == 0, "suspend a contended mutex waiter");
    OSUnlockMutex(&mutex);
    require(!acquired, "recursive owner remains locked after one unlock");
    OSUnlockMutex(&mutex);
    for (unsigned i = 0; i < 1000; ++i) std::this_thread::yield();
    require(!acquired, "suspended waiter cannot acquire even after mutex becomes free");
    require(OSResumeThread(&suspended.record) == 1, "resume suspended mutex waiter");
    suspended.join();
    require(acquired && OSTryLockMutex(&mutex), "resumed waiter releases ownership normally");
    OSUnlockMutex(&mutex);
    OSDestroyMutex(&mutex);
}
void cancellation_before_mutex_wait() {
    OSMutex mutex;
    OSInitMutex(&mutex);
    OSLockMutex(&mutex);
    Thread worker([&]() -> void* {
        OSDisableInterrupts();
        {
            galaxy::platform::CancellationDeferral defer;
            OSCancelThread(OSGetCurrentThread());
        }
        OSLockMutex(&mutex);
        std::abort();
    });
    worker.resume();
    require(worker.join() == reinterpret_cast<void*>(UINTPTR_MAX),
            "pending cancellation under gate is delivered before entering a contended mutex wait");
    OSUnlockMutex(&mutex);
    OSDestroyMutex(&mutex);
}
void pending_suspend_waits() {
    OSMutex mutex;
    OSInitMutex(&mutex);
    OSLockMutex(&mutex);
    std::atomic<bool> entered{false}, completed{false};
    Thread mutex_waiter([&]() -> void* {
        entered = true;
        until([] { return OSIsThreadSuspended(OSGetCurrentThread()); }, "pending suspend before mutex API");
        OSLockMutex(&mutex);
        completed = true;
        OSUnlockMutex(&mutex);
        return nullptr;
    });
    mutex_waiter.resume();
    until([&] { return entered.load(); }, "mutex worker entered before suspend");
    OSSuspendThread(&mutex_waiter.record);
    OSUnlockMutex(&mutex);
    OSResumeThread(&mutex_waiter.record);
    until([&] { return completed.load(); }, "mutex availability is retried after suspension checkpoint");
    mutex_waiter.join();
    OSDestroyMutex(&mutex);

    OSMessage slot;
    OSMessageQueue queue{};
    OSInitMessageQueue(&queue, &slot, 1);
    int identity;
    entered = completed = false;
    Thread receiver([&]() -> void* {
        entered = true;
        until([] { return OSIsThreadSuspended(OSGetCurrentThread()); }, "pending suspend before receive");
        OSMessage message;
        require(OSReceiveMessage(&queue, &message, 1) && message == &identity, "message produced while receiver suspended");
        completed = true;
        return nullptr;
    });
    receiver.resume();
    until([&] { return entered.load(); }, "receiver entered before suspend");
    OSSuspendThread(&receiver.record);
    OSSendMessage(&queue, &identity, 0);
    OSResumeThread(&receiver.record);
    until([&] { return completed.load(); }, "empty receive registers before acknowledging suspension");
    receiver.join();

    OSSendMessage(&queue, nullptr, 0);
    entered = completed = false;
    Thread sender([&]() -> void* {
        entered = true;
        until([] { return OSIsThreadSuspended(OSGetCurrentThread()); }, "pending suspend before send");
        require(OSSendMessage(&queue, &identity, 1), "sender publishes after space made while suspended");
        completed = true;
        return nullptr;
    });
    sender.resume();
    until([&] { return entered.load(); }, "sender entered before suspend");
    OSSuspendThread(&sender.record);
    OSReceiveMessage(&queue, nullptr, 0);
    OSResumeThread(&sender.record);
    until([&] { return completed.load(); }, "full send registers before acknowledging suspension");
    sender.join();
    OSMessage message;
    require(OSReceiveMessage(&queue, &message, 0) && message == &identity, "pending-suspend send preserves value");

    Thread target([&]() -> void* { OSReceiveMessage(&queue, nullptr, 1); return &identity; });
    target.resume();
    queued(&target.record, &queue.queueReceive);
    entered = completed = false;
    Thread joiner([&]() -> void* {
        entered = true;
        until([] { return OSIsThreadSuspended(OSGetCurrentThread()); }, "pending suspend before join");
        void* value;
        require(OSJoinThread(&target.record, &value) && value == &identity, "target completed while joiner suspended");
        completed = true;
        return nullptr;
    });
    joiner.resume();
    until([&] { return entered.load(); }, "joiner entered before suspend");
    OSSuspendThread(&joiner.record);
    OSSendMessage(&queue, nullptr, 0);
    until([&] { return OSIsThreadTerminated(&target.record); }, "target finishes during joiner suspension");
    OSResumeThread(&joiner.record);
    until([&] { return completed.load(); }, "join registers before acknowledging suspension");
    joiner.join();
}
void termination_wakes_mutex_waiter() {
    OSMutex mutex;
    OSInitMutex(&mutex);
    OSMessage slot;
    OSMessageQueue queue{};
    OSInitMessageQueue(&queue, &slot, 1);
    Thread owner([&]() -> void* {
        OSLockMutex(&mutex);
        OSLockMutex(&mutex);
        OSReceiveMessage(&queue, nullptr, 1);
        std::abort();
    });
    owner.resume();
    queued(&owner.record, &queue.queueReceive);
    std::atomic<bool> acquired{false};
    Thread waiter([&]() -> void* { OSLockMutex(&mutex); acquired = true; OSUnlockMutex(&mutex); return nullptr; });
    waiter.resume();
    until([&] {
        const auto token = OSDisableInterrupts();
        const bool waiting = waiter.record.state == OS_THREAD_STATE_WAITING;
        OSRestoreInterrupts(token);
        return waiting;
    }, "waiter sleeps behind recursive mutex owner");
    OSCancelThread(&owner.record);
    owner.join();
    waiter.join();
    require(acquired, "termination releases recursive ownership and notifies existing mutex waiter");
    OSDestroyMutex(&mutex);
}
void deferred_cancellation() {
    std::atomic<unsigned> progress{0};
    Thread worker([&]() -> void* {
        auto operation = [&]() noexcept {
            galaxy::platform::CancellationDeferral outer;
            {
                galaxy::platform::CancellationDeferral inner;
                OSCancelThread(OSGetCurrentThread());
                galaxy::platform::thread_checkpoint();
                ++progress;
            }
            galaxy::platform::thread_checkpoint();
            ++progress;
        };
        operation();
        ++progress;
        galaxy::platform::thread_checkpoint();
        std::abort();
    });
    worker.resume();
    require(worker.join() == reinterpret_cast<void*>(UINTPTR_MAX) && progress == 3,
            "nested deferral keeps cancellation pending through noexcept then delivers at next checkpoint");
    Thread returning([]() -> void* {
        galaxy::platform::CancellationDeferral defer;
        OSCancelThread(OSGetCurrentThread());
        return nullptr;
    });
    returning.resume();
    require(returning.join() == reinterpret_cast<void*>(UINTPTR_MAX), "thread return delivers pending cancellation after scope unwind");
}
void lifecycle() {
    std::atomic<unsigned> progress{0};
    std::atomic<bool> stop{false};
    Thread worker([&]() -> void* {
        while (!stop) { ++progress; galaxy::platform::thread_checkpoint(); }
        OSExitThread(&stop);
        std::abort();
    });
    require(OSIsThreadSuspended(&worker.record) && progress == 0, "create is suspended");
    require(OSSuspendThread(&worker.record) == 1, "nested initial suspend");
    require(OSResumeThread(&worker.record) == 2 && progress == 0, "one resume does not run nested suspend");
    worker.resume();
    until([&] { return progress > 100; }, "worker progresses");
    require(OSSuspendThread(&worker.record) == 0, "remote suspend waits for parked checkpoint");
    const auto frozen = progress.load();
    for (unsigned i = 0; i < 1000; ++i) std::this_thread::yield();
    require(progress == frozen, "no progress after suspend returns");
    require(OSResumeThread(&worker.record) == 1, "resume remote suspension");
    until([&] { return progress > frozen; }, "resumed worker progresses");
    require(!OSSetThreadPriority(&worker.record, 32), "invalid priority rejected");
    require(!OSSetThreadPriority(&worker.record, 4) && OSGetThreadPriority(&worker.record) == 16, "unsupported host priority change fails explicitly");
    require(OSSetThreadPriority(&worker.record, 16), "unchanged priority succeeds");
    stop = true;
    require(worker.join() == &stop, "OSExitThread return value");
    require(!OSJoinThread(&worker.record, nullptr), "completed join consumes thread");
    worker.function = [&]() -> void* { return &worker; };
    require(OSCreateThread(&worker.record, [](void* p) { return static_cast<Thread*>(p)->function(); }, &worker,
                           worker.console_stack.data() + worker.console_stack.size(), worker.console_stack.size(), 16, 0), "reuse after join");
    worker.resume();
    require(worker.join() == &worker, "restarted storage runs new entry");
    Thread never_started([]() -> void* { std::abort(); });
    OSCancelThread(&never_started.record);
    require(OSIsThreadTerminated(&never_started.record), "cancel before first resume");
    require(never_started.join() == reinterpret_cast<void*>(UINTPTR_MAX), "canceled joinable thread retains its join result");
    Thread completed([]() -> void* { return reinterpret_cast<void*>(0x12345); });
    completed.resume();
    until([&] { return OSIsThreadTerminated(&completed.record); }, "joinable completion");
    OSCancelThread(&completed.record);
    require(completed.join() == reinterpret_cast<void*>(0x12345), "cancel of completed thread preserves its result");
    Thread detached([]() -> void* { return nullptr; }, true);
    detached.resume();
    until([&] { return OSIsThreadTerminated(&detached.record); }, "detached completion");
    require(!OSJoinThread(&detached.record, nullptr), "detached threads cannot join");
}
void join_ownership() {
    OSMessage slot;
    OSMessageQueue queue{};
    OSInitMessageQueue(&queue, &slot, 1);
    Thread target([&]() -> void* { OSReceiveMessage(&queue, nullptr, 1); return &queue; });
    target.resume();
    Thread joiner([&]() -> void* { require(!OSJoinThread(&target.record, nullptr), "detach wakes and rejects pending join"); return nullptr; });
    joiner.resume();
    queued(&joiner.record, &target.record.queueJoin);
    OSDetachThread(&target.record);
    joiner.join();
    OSSendMessage(&queue, nullptr, 1);
    until([&] { return OSIsThreadTerminated(&target.record); }, "detached target completes after rejected join");

    Thread target2([&]() -> void* { OSReceiveMessage(&queue, nullptr, 1); return &queue; });
    target2.resume();
    Thread joiner2([&]() -> void* { OSJoinThread(&target2.record, nullptr); std::abort(); });
    joiner2.resume();
    queued(&joiner2.record, &target2.record.queueJoin);
    OSCancelThread(&joiner2.record);
    require(joiner2.join() == reinterpret_cast<void*>(UINTPTR_MAX), "pending join is a cancellation point");
    require(!target2.record.queueJoin.head, "canceled joiner unlinks its wait record");
    OSSendMessage(&queue, nullptr, 1);
    require(target2.join() == &queue, "canceling a joiner releases target's join ownership");
}
void timed_wait() {
    require(galaxy::platform::configure_thread_tick_frequency(1000000), "configure shared native clock frequency");
    require(!galaxy::platform::configure_thread_tick_frequency(2000000), "clock cannot change after configuration");
    const auto before = Clock::now();
    OSSleepTicks(10000);
    require(Clock::now() - before >= std::chrono::milliseconds(10), "tick sleep never returns early");
    std::atomic<bool> sleeping{false};
    Thread sleeper([&]() -> void* { sleeping = true; OSSleepTicks(1000000000); std::abort(); });
    sleeper.resume();
    until([&] { return sleeping.load(); }, "timed sleeper entered");
    OSCancelThread(&sleeper.record);
}
class EchoThread : public JKRThread {
public:
    EchoThread() : JKRThread(8192, 3, 16) {}
    void* run() override {
        auto first = waitMessageBlock();
        require(first == &identity, "JKRThread native message pointer");
        return first;
    }
    int identity = 7;
};
void check_worker_heap(JKRHeap* expected) {
    require(galaxy::compat::heap_allocation_enabled() && JKRHeap::getCurrentHeap() == expected,
            "native worker enables scoped allocation on its selected heap");
    auto* values = new unsigned[32];
    require(values && JKRHeap::findFromRoot(values) == expected, "worker global new uses selected game heap");
    for (unsigned i = 0; i < 32; ++i) values[i] = i;
    delete[] values;
    auto* aligned = ::operator new(64, std::align_val_t{64});
    require(aligned && JKRHeap::findFromRoot(aligned) == expected, "worker aligned global new uses selected game heap");
    ::operator delete(aligned, std::align_val_t{64});
}
class HeapThread : public JKRThread {
public:
    HeapThread(JKRHeap* storage_heap, JKRHeap* expected)
        : JKRThread(storage_heap, 8192, 2, 16), expected_(expected) {}
    void* run() override { check_worker_heap(expected_); return nullptr; }
private:
    JKRHeap* expected_;
};
class HeapWrapper : public OSThreadWrapper {
public:
    explicit HeapWrapper(JKRHeap* heap) : OSThreadWrapper(8192, 2, 16, heap) {}
    void* run() override { check_worker_heap(mHeap); return nullptr; }
};
void worker_heap_scopes(JKRExpHeap* root) {
    auto* inherited = JKRExpHeap::create(128 * 1024, root, false);
    auto* selected = JKRExpHeap::create(128 * 1024, root, false);
    require(inherited && selected, "separate worker heap fixtures");
    inherited->becomeCurrentHeap();
    {
        HeapThread thread(root, inherited);
        root->becomeCurrentHeap();
        thread.resume();
        until([&] { return OSIsThreadTerminated(thread.mThread); }, "creator heap snapshot worker completes");
    }
    inherited->becomeCurrentHeap();
    {
        HeapThread thread(root, selected);
        thread.setCurrentHeap(selected);
        root->becomeCurrentHeap();
        thread.resume();
        until([&] { return OSIsThreadTerminated(thread.mThread); }, "explicit selected heap worker completes");
    }
    inherited->becomeCurrentHeap();
    {
        HeapWrapper wrapper(selected);
        root->becomeCurrentHeap();
        OSResumeThread(wrapper.mThread);
        until([&] { return OSIsThreadTerminated(wrapper.mThread); }, "wrapper captured heap worker completes");
    }
    selected->destroy();
    inherited->destroy();
    require(JKRHeap::getCurrentHeap() == root && !galaxy::compat::heap_allocation_enabled(),
            "worker scopes leave caller heap and allocation policy unchanged");
}
template <class Operation> void cancel_during_heap_operation(JKRHeap* root, Operation operation) {
    std::atomic<bool> completed{false};
    Thread worker([&]() -> void* {
        galaxy::compat::HeapAllocationScope scope(root);
        {
            galaxy::platform::CancellationDeferral defer;
            OSCancelThread(OSGetCurrentThread());
        }
        operation();
        completed = true;
        galaxy::platform::thread_checkpoint();
        std::abort();
    });
    root->lock();
    worker.resume();
    until([&] {
        const auto token = OSDisableInterrupts();
        const bool waiting = worker.record.state == OS_THREAD_STATE_WAITING;
        OSRestoreInterrupts(token);
        return waiting;
    }, "canceled worker reaches masked allocator mutex wait");
    root->unlock();
    require(worker.join() == reinterpret_cast<void*>(UINTPTR_MAX) && completed,
            "allocator operation completes before pending cancellation reaches safe checkpoint");
}
struct PoolValue : JASPoolAllocObject_MultiThreaded<PoolValue> { unsigned value = 37; };
void allocator_cancellation(JKRExpHeap* root) {
    cancel_during_heap_operation(root, [&] { check_worker_heap(root); });
    auto* global_delete = new (root, 0) unsigned(73);
    cancel_during_heap_operation(root, [&] { delete global_delete; });
    void* raw_free = JKRHeap::alloc(64, 16, root);
    cancel_during_heap_operation(root, [&] { JKRHeap::free(raw_free, root); });
    auto* disposer = new (root, 0) JKRDisposer;
    cancel_during_heap_operation(root, [&] { delete disposer; });

    PoolValue::newMemPool(1);
    std::atomic<bool> completed{false};
    Thread worker([&]() -> void* {
        galaxy::compat::HeapAllocationScope scope(root);
        {
            galaxy::platform::CancellationDeferral defer;
            OSCancelThread(OSGetCurrentThread());
        }
        auto* object = new PoolValue;
        require(object && object->value == 37, "noexcept class-specific allocation does not translate cancellation to OOM");
        delete object;
        completed = true;
        galaxy::platform::thread_checkpoint();
        std::abort();
    });
    OSLockMutex(&PoolValue::memPool_);
    worker.resume();
    until([&] {
        const auto token = OSDisableInterrupts();
        const bool waiting = worker.record.state == OS_THREAD_STATE_WAITING;
        OSRestoreInterrupts(token);
        return waiting;
    }, "canceled worker reaches masked class allocator mutex wait");
    OSUnlockMutex(&PoolValue::memPool_);
    require(worker.join() == reinterpret_cast<void*>(UINTPTR_MAX) && completed,
            "class allocation/deallocation complete before pending cancellation");
    using Pool = JASMemPool_MultiThreaded<PoolValue>;
    PoolValue::memPool_.~Pool();
    ::new (static_cast<void*>(&PoolValue::memPool_)) Pool;
}
struct Payload { std::atomic<unsigned>* calls; OSThread* owner; unsigned value; std::atomic<unsigned>* result; };
void task_callback(void* pointer) {
    auto& value = *static_cast<Payload*>(pointer);
    require(OSGetCurrentThread() == value.owner, "JAS task callback executes on owning worker");
    check_worker_heap(JASKernel::sSystemHeap);
    *value.result = value.value;
    ++*value.calls;
}
void real_jkr_jas() {
    void* storage = nullptr;
    require(posix_memalign(&storage, 64, 2 << 20) == 0, "game arena");
    require(galaxy::compat::configure_heap_arena(storage, 2 << 20), "configure game arena");
    auto* root = JKRExpHeap::createRoot(1, false);
    require(root, "real game heap");
    JASKernel::sSystemHeap = root;
    const auto initial = root->getTotalFreeSize();
    worker_heap_scopes(root);
    allocator_cancellation(root);
    {
        EchoThread echo;
        require(JKRHeap::getSize(echo.mMesgBuffer, root) >= 3 * sizeof(OSMessage), "real JKR queue allocation holds native pointers");
        echo.sendMessage(&echo.identity);
        echo.resume();
        until([&] { return OSIsThreadTerminated(echo.mThread); }, "real JKR worker completes");
    }
    {
        CommandPool pool;
        JASKernel::sCommandHeap = &pool;
        std::atomic<unsigned> calls{0}, result{0};
        {
            JASTaskThread task(16, 2, 8192);
            task.pause(true);
            Payload payload{&calls, task.mThread, 37, &result};
            require(task.sendCmdMsg(task_callback, &payload, sizeof(payload)), "real copied task producer");
            payload.value = 91;
            task.resume();
            queued(task.mThread, &task.threadQueue_);
            require(calls == 0, "paused task holds popped packet without executing");
            task.pause(false);
            until([&] { return calls == 1; }, "unpause wakes real task consumer");
            require(result == 37, "task owns copied payload independently of producer");
            require(task.sendCmdMsg(task_callback, &payload), "real pointer task producer");
            until([&] { return calls == 2; }, "pointer callback executes");
            require(result == 91, "pointer payload identity preserved");
            for (unsigned i = 0; i < 300; ++i) {
                task.pause(true);
                require(task.sendCmdMsg(task_callback, &payload, sizeof(payload)), "stress task submission");
                task.pause(false);
                until([&] { return calls == i + 3; }, "pause/read/sleep race cannot strand callback");
            }
            task.pause(true);
            require(task.sendCmdMsg(task_callback, &payload, sizeof(payload)), "packet popped before destruction");
            queued(task.mThread, &task.threadQueue_);
            require(task.sendCmdMsg(task_callback, &payload, sizeof(payload)), "queued packet before destruction");
            require(task.sendCmdMsg(task_callback, &payload, sizeof(payload)), "full queue before destruction");
            require(!task.sendCmdMsg(task_callback, &payload, sizeof(payload)), "rejected producer reclaims command packet");
        }
        for (auto* chunk = pool.mChunk; chunk; chunk = chunk->mNextChunk)
            require(chunk->mChunks == 0, "derived destruction reclaims popped and queued command packets");
        JASKernel::sCommandHeap = nullptr;
    }
    require(root->getTotalFreeSize() == initial && root->check(), "real thread/task destruction restores heap capacity");
    JASKernel::sSystemHeap = nullptr;
    root->destroy();
    std::free(storage);
}
void unsupported_cancel_is_fatal() {
    const pid_t child = fork();
    require(child >= 0, "fork cancellation contract check");
    if (child == 0) {
        std::atomic<bool> started{false};
        Thread worker([&]() -> void* { started = true; for (;;) std::this_thread::yield(); });
        worker.resume();
        until([&] { return started.load(); }, "uncooperative worker starts");
        OSCancelThread(&worker.record);
        _exit(99);
    }
    int status = 0;
    require(waitpid(child, &status, 0) == child, "wait cancellation contract child");
    require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "unsupported arbitrary preemption fails before freeing storage");
}
}
int main() {
    queue_order();
    producers_consumers();
    atomic_sleep_wake();
    critical_and_mutex();
    contended_mutex_handoff();
    cancel_waiting_with_mutex();
    blocked_mutex_control();
    cancellation_before_mutex_wait();
    pending_suspend_waits();
    termination_wakes_mutex_waiter();
    deferred_cancellation();
    lifecycle();
    join_ownership();
    timed_wait();
    real_jkr_jas();
    unsupported_cancel_is_fatal();
    std::puts("native thread contracts passed");
}
