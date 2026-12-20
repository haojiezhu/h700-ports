#include "platform/native_threads.hpp"
#include <revolution/os/OSInterrupt.h>
#include <revolution/os/OSMessage.h>
#include <revolution/os/OSMutex.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <pthread.h>
#include <unordered_map>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto quiesce_timeout = std::chrono::seconds(5);

[[noreturn]] void fail(const char* reason) {
    std::fprintf(stderr, "Native thread contract failure: %s\n", reason);
    std::abort();
}
void check(int result) { if (result) fail("pthread operation failed"); }

// Platform bookkeeping must not recurse through the game's global new/heap.
template <class T> struct HostAllocator {
    using value_type = T;
    HostAllocator() = default;
    template <class U> HostAllocator(const HostAllocator<U>&) {}
    T* allocate(std::size_t n) {
        if (n > SIZE_MAX / sizeof(T)) throw std::bad_alloc();
        if (void* p = std::malloc(n * sizeof(T))) return static_cast<T*>(p);
        throw std::bad_alloc();
    }
    void deallocate(T* p, std::size_t) { std::free(p); }
    template <class U> bool operator==(const HostAllocator<U>&) const { return true; }
    template <class U> bool operator!=(const HostAllocator<U>&) const { return false; }
};
struct OwnedMutex { OSMutex* mutex; unsigned count; };
struct ThreadState {
    OSThread* record = nullptr;
    pthread_t native{};
    void* (*entry)(void*) = nullptr;
    void* argument = nullptr;
    std::condition_variable changed;
    std::vector<OwnedMutex, HostAllocator<OwnedMutex>> mutexes;
    bool external = false;
    bool done = false;
    bool cancel = false;
    bool parked = false;
    bool join_claimed = false;
    bool native_joined = false;
    OSMutex* waiting_mutex = nullptr;
};
using State = std::shared_ptr<ThreadState>;
struct Kernel {
    std::mutex gate;
    std::unordered_map<OSThread*, State, std::hash<OSThread*>, std::equal_to<OSThread*>,
                       HostAllocator<std::pair<OSThread* const, State>>> threads;
    std::uint64_t tick_frequency = 0;
    // Threads in OSLockMutex's contended path. An unlock that sees none skips the gate: a
    // waiter counts itself before its last try, so that try sees the unlock or the unlocker
    // sees the waiter.
    std::atomic<unsigned> mutex_waiters{0};
};
Kernel& kernel() {
    static Kernel* instance = [] {
        void* p = std::malloc(sizeof(Kernel));
        if (!p) fail("kernel allocation failed");
        return ::new (p) Kernel;
    }();
    return *instance;
}
struct Local {
    OSThread external_record{};
    State current;
    bool interrupts_disabled = false;
    unsigned scheduler_depth = 0;
    unsigned cancellation_deferrals = 0;
    ~Local();
};
thread_local Local local;

bool owns_gate() { return local.interrupts_disabled || local.scheduler_depth; }
#ifdef GALAXY_TEST_STAGE
// Test builds: the game thread goes on only when the threads it woke, or that woke it, wait again.
void (*settle_hook)() = nullptr;
thread_local bool hands_over = false, woke = false;
// How often other threads than the game's have taken the gate; under the gate.
std::uint64_t gate_visits = 0;
thread_local bool looks_around = false;
void entered_gate() { if (!looks_around) ++gate_visits; }
void hand_over() {
    if (!woke || !hands_over || owns_gate()) return;
    woke = false;
    hands_over = false;
    settle_hook();
    hands_over = true;
}
#else
inline void entered_gate() {}
inline void hand_over() {}
#endif
bool set_interrupts(bool enabled) {
    const bool previous = !local.interrupts_disabled;
    const bool held = owns_gate();
    if (!held && !enabled) { kernel().gate.lock(); entered_gate(); }
    local.interrupts_disabled = !enabled;
    if (held && !owns_gate()) { kernel().gate.unlock(); hand_over(); }
    return previous;
}
class Gate {
public:
    Gate() : previous_(set_interrupts(false)) {}
    ~Gate() { set_interrupts(previous_); }
private:
    bool previous_;
};
State lookup(OSThread* record) {
    auto it = kernel().threads.find(record);
    return it == kernel().threads.end() ? State{} : it->second;
}
State current() {
    if (!local.current) {
        try {
            auto state = std::allocate_shared<ThreadState>(HostAllocator<ThreadState>{});
            state->external = true;
            state->native = pthread_self();
            state->record = &local.external_record;
            state->record->state = OS_THREAD_STATE_RUNNING;
            state->record->base = state->record->priority = 16;
            kernel().threads.emplace(state->record, state);
            local.current = state;
        } catch (const std::bad_alloc&) { fail("thread bookkeeping allocation failed"); }
    }
    return local.current;
}
// Registering a host thread needs the gate; finding an already registered one does not.
ThreadState& self() {
    if (!local.current) { Gate guard; current(); }
    return *local.current;
}
class MutexWait {
public:
    MutexWait(ThreadState& state, OSMutex* mutex) : state_(state) {
        state.waiting_mutex = mutex;
        kernel().mutex_waiters.fetch_add(1);
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    ~MutexWait() {
        state_.waiting_mutex = nullptr;
        kernel().mutex_waiters.fetch_sub(1);
    }
private:
    ThreadState& state_;
};
void unlink_waiter(OSThread* record) {
    if (!record->queue) return;
    if (record->link.prev) record->link.prev->link.next = record->link.next;
    else record->queue->head = record->link.next;
    if (record->link.next) record->link.next->link.prev = record->link.prev;
    else record->queue->tail = record->link.prev;
    record->queue = nullptr;
    record->link = {};
}
void notify_mutex_waiters(OSMutex* mutex) {
    for (const auto& thread : kernel().threads)
        if (thread.second->waiting_mutex == mutex) thread.second->changed.notify_all();
}
void release_mutexes(ThreadState& state) {
    for (const auto& owned : state.mutexes) {
        for (unsigned i = 0; i < owned.count; ++i) check(pthread_mutex_unlock(&owned.mutex->native));
        notify_mutex_waiters(owned.mutex);
    }
    state.mutexes.clear();
}
Local::~Local() {
    if (current && current->external) {
        Gate guard;
        release_mutexes(*current);
        current->done = true;
        current->record->state = 0;
        current->changed.notify_all();
        kernel().threads.erase(current->record);
    }
    if (owns_gate()) fail("host thread exited inside a native critical section");
}
struct ThreadExit { void* value; };
void cancellation_point(const State& state) {
    if (state->cancel && !local.cancellation_deferrals) throw ThreadExit{reinterpret_cast<void*>(UINTPTR_MAX)};
}
void wait_once(const State& state) {
    if (local.scheduler_depth) fail("blocking while the scheduler is disabled");
    std::unique_lock<std::mutex> lock(kernel().gate, std::adopt_lock);
    state->parked = true;
    state->changed.notify_all();
    state->changed.wait(lock);
    state->parked = false;
    lock.release();
#ifdef GALAXY_TEST_STAGE
    ++gate_visits;
    woke = true;
#endif
}
void checkpoint(const State& state) {
    cancellation_point(state);
    while (state->record->suspend > 0) {
        state->record->state = OS_THREAD_STATE_READY;
        wait_once(state);
        cancellation_point(state);
    }
    if (!state->record->queue) state->record->state = OS_THREAD_STATE_RUNNING;
}
void wait_finished(const State& state) {
    if (local.scheduler_depth) fail("joining while the scheduler is disabled");
    std::unique_lock<std::mutex> lock(kernel().gate, std::adopt_lock);
    const bool finished = state->changed.wait_for(lock, quiesce_timeout, [&] { return state->done; });
    lock.release();
    if (!finished) fail("cancellation did not reach a cooperative checkpoint within five seconds");
}
void join_native(const State& state, bool consume = true) {
    if (!state->native_joined) {
        if (local.scheduler_depth) fail("joining while the scheduler is disabled");
        kernel().gate.unlock();
        const int result = pthread_join(state->native, nullptr);
        kernel().gate.lock();
        check(result);
        state->native_joined = true;
    }
    if (consume) {
        kernel().threads.erase(state->record);
        state->record->state = 0;
    }
}
void* thread_entry(void* argument) {
    auto* raw = static_cast<ThreadState*>(argument);
    State state;
    void* result = nullptr;
    {
        Gate guard;
        state = lookup(raw->record);
        local.current = state;
    }
    try {
        { Gate guard; checkpoint(state); }
        result = state->entry(state->argument);
        { Gate guard; cancellation_point(state); }
    } catch (const ThreadExit& exit) {
        result = exit.value;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Native thread exception: %s\n", error.what());
        fail("exception escaped a native thread entry");
    } catch (...) {
        fail("exception escaped a native thread entry");
    }
    {
        Gate guard;
        if (local.scheduler_depth) fail("thread exited with scheduler disabled");
        unlink_waiter(state->record);
        release_mutexes(*state);
        state->record->value = result;
        state->done = true;
        OSWakeupThread(&state->record->queueJoin);
        if ((state->record->attr & 1) && !state->join_claimed) {
            check(pthread_detach(state->native));
            state->record->state = 0;
            kernel().threads.erase(state->record);
        } else {
            state->record->state = OS_THREAD_STATE_MORIBUND;
        }
        state->changed.notify_all();
    }
    set_interrupts(true);
    local.current.reset();
    return nullptr;
}
void remember_mutex(ThreadState& state, OSMutex* mutex) {
    for (auto& owned : state.mutexes) {
        if (owned.mutex == mutex) { ++owned.count; return; }
    }
    try { state.mutexes.push_back({mutex, 1}); }
    catch (...) { fail("mutex ownership allocation failed"); }
}
}

extern "C" BOOL OSDisableInterrupts() { return set_interrupts(false); }
extern "C" BOOL OSEnableInterrupts() { return set_interrupts(true); }
extern "C" BOOL OSRestoreInterrupts(BOOL enabled) { return set_interrupts(enabled != 0); }
extern "C" s32 OSDisableScheduler() {
    if (local.scheduler_depth == INT_MAX) fail("scheduler nesting overflow");
    if (!owns_gate()) { kernel().gate.lock(); entered_gate(); }
    return static_cast<s32>(local.scheduler_depth++);
}
extern "C" s32 OSEnableScheduler() {
    if (!local.scheduler_depth) fail("unbalanced scheduler enable");
    const auto previous = local.scheduler_depth--;
    if (!owns_gate()) { kernel().gate.unlock(); hand_over(); }
    return static_cast<s32>(previous);
}
extern "C" void __OSThreadInit() { Gate guard; current(); }
extern "C" OSThread* OSGetCurrentThread() { Gate guard; return current()->record; }
extern "C" void OSInitThreadQueue(OSThreadQueue* queue) {
    if (!queue) fail("null thread queue");
    Gate guard;
    queue->head = queue->tail = nullptr;
}
extern "C" BOOL OSCreateThread(OSThread* record, void* (*entry)(void*), void* argument,
                                 void* stack_top, u32 stack_size, OSPriority priority, u16 attr) {
    if (!record || !entry || priority < 0 || priority > 31 || !stack_top || !stack_size ||
        reinterpret_cast<std::uintptr_t>(stack_top) < stack_size) return FALSE;
    Gate guard;
    if (lookup(record)) return FALSE;
    try {
        auto state = std::allocate_shared<ThreadState>(HostAllocator<ThreadState>{});
        state->record = record;
        state->entry = entry;
        state->argument = argument;
        *record = {};
        record->state = OS_THREAD_STATE_READY;
        record->attr = attr & 1;
        record->suspend = 1;
        record->priority = record->base = priority;
        record->value = reinterpret_cast<void*>(UINTPTR_MAX);
        record->stackBase = static_cast<u8*>(stack_top);
        record->stackEnd = reinterpret_cast<u32*>(reinterpret_cast<std::uintptr_t>(stack_top) - stack_size);
        kernel().threads.emplace(record, state);
        pthread_attr_t attributes;
        check(pthread_attr_init(&attributes));
        // Host ABIs and sanitizers need more stack than the console's small buffers.
        const auto native_size = std::max<std::size_t>(stack_size, 1024 * 1024);
        int result = pthread_attr_setstacksize(&attributes, native_size);
        if (!result) result = pthread_create(&state->native, &attributes, thread_entry, state.get());
        check(pthread_attr_destroy(&attributes));
        if (result) { kernel().threads.erase(record); record->state = 0; return FALSE; }
        return TRUE;
    } catch (const std::bad_alloc&) { record->state = 0; return FALSE; }
}
extern "C" BOOL OSIsThreadSuspended(OSThread* record) { Gate guard; return record->suspend > 0; }
extern "C" BOOL OSIsThreadTerminated(OSThread* record) {
    Gate guard;
    return record->state == 0 || record->state == OS_THREAD_STATE_MORIBUND;
}
extern "C" s32 OSResumeThread(OSThread* record) {
    Gate guard;
    auto state = lookup(record);
    if (!state || state->done) return 0;
    const auto previous = record->suspend;
    if (previous > 0) --record->suspend;
    state->changed.notify_all();
#ifdef GALAXY_TEST_STAGE
    woke = true;
#endif
    return previous;
}
extern "C" s32 OSSuspendThread(OSThread* record) {
    Gate guard;
    auto state = lookup(record);
    if (!state || state->done) return 0;
    if (record->suspend == INT_MAX) fail("thread suspension overflow");
    const auto previous = record->suspend++;
    state->changed.notify_all();
    if (state == current()) checkpoint(state);
    else if (!state->parked) {
        if (local.scheduler_depth) fail("suspending another thread while the scheduler is disabled");
        std::unique_lock<std::mutex> lock(kernel().gate, std::adopt_lock);
        const bool stopped = state->changed.wait_for(lock, quiesce_timeout, [&] { return state->parked || state->done; });
        lock.release();
        if (!stopped) fail("suspension did not reach a cooperative checkpoint within five seconds");
    }
    return previous;
}
extern "C" void OSCancelThread(OSThread* record) {
    Gate guard;
    auto state = lookup(record);
    if (!state || state->done) return;
    if (state->external) fail("cancellation of an externally owned host thread");
    if (state == current()) {
        state->cancel = true;
        cancellation_point(state);
        return;
    }
    if (state->join_claimed) fail("concurrent cancellation/join of one thread");
    state->join_claimed = true;
    state->cancel = true;
    state->changed.notify_all();
    wait_finished(state);
    join_native(state, (record->attr & 1) != 0);
    state->join_claimed = false;
}
extern "C" void OSExitThread(void* value) {
    Gate guard;
    if (current()->external) fail("OSExitThread on an externally owned host thread");
    throw ThreadExit{value};
}
extern "C" BOOL OSJoinThread(OSThread* record, void** value) {
    Gate guard;
    auto state = lookup(record);
    if (!state || state->external || (record->attr & 1) || state->join_claimed || state == current()) return FALSE;
    state->join_claimed = true;
    auto caller = current();
    try {
        while (!state->done && !(record->attr & 1)) {
            if (local.scheduler_depth) fail("joining while the scheduler is disabled");
            // Join uses the caller's queue so cancellation can wake the joining thread.
            OSSleepThread(&record->queueJoin);
            checkpoint(caller);
        }
    } catch (...) {
        state->join_claimed = false;
        if ((record->attr & 1) && state->done) {
            if (!state->native_joined) check(pthread_detach(state->native));
            record->state = 0;
            kernel().threads.erase(record);
        }
        throw;
    }
    if (record->attr & 1) {
        state->join_claimed = false;
        if (state->done) {
            if (!state->native_joined) check(pthread_detach(state->native));
            record->state = 0;
            kernel().threads.erase(record);
        }
        return FALSE;
    }
    if (value) *value = record->value;
    join_native(state);
    return TRUE;
}
extern "C" void OSDetachThread(OSThread* record) {
    Gate guard;
    auto state = lookup(record);
    if (!state) return;
    if (state->external) fail("detaching an externally owned host thread");
    record->attr |= 1;
    OSWakeupThread(&record->queueJoin);
    if (state->done && !state->join_claimed) {
        if (!state->native_joined) check(pthread_detach(state->native));
        record->state = 0;
        kernel().threads.erase(record);
    }
}
extern "C" void OSSleepThread(OSThreadQueue* queue) {
    Gate guard;
    auto state = current();
    cancellation_point(state);
    auto* record = state->record;
    if (!queue || record->queue) fail("invalid thread sleep queue");
    record->queue = queue;
    record->link.prev = queue->tail;
    record->link.next = nullptr;
    if (queue->tail) queue->tail->link.next = record;
    else queue->head = record;
    queue->tail = record;
    record->state = OS_THREAD_STATE_WAITING;
    try {
        while (record->queue) { wait_once(state); cancellation_point(state); }
        checkpoint(state);
    } catch (...) { unlink_waiter(record); throw; }
}
extern "C" void OSWakeupThread(OSThreadQueue* queue) {
    Gate guard;
    while (queue->head) {
        auto* record = queue->head;
        unlink_waiter(record);
        record->state = OS_THREAD_STATE_READY;
        auto state = lookup(record);
        if (!state) fail("unknown sleeping thread");
        state->changed.notify_all();
#ifdef GALAXY_TEST_STAGE
        woke = true;
#endif
    }
}
// Ready guest threads already run in parallel, so a yield is only a safe point.
// A host yield handed the core to unrelated busy processes for whole time slices.
extern "C" void OSYieldThread() {
    Gate guard;
    if (local.scheduler_depth) return;
    checkpoint(current());
}
extern "C" BOOL OSSetThreadPriority(OSThread* record, OSPriority priority) {
    if (priority < 0 || priority > 31) return FALSE;
    Gate guard;
    // Host scheduling cannot provide the console's privileged priority/preemption contract.
    return record->base == priority;
}
extern "C" OSPriority OSGetThreadPriority(OSThread* record) { Gate guard; return record->base; }
extern "C" void OSSleepTicks(OSTime ticks) {
    Gate guard;
    auto state = current();
    checkpoint(state);
    if (ticks <= 0) return;
    const auto frequency = kernel().tick_frequency;
    if (!frequency) fail("tick frequency must be configured by the native clock service");
    const auto seconds = static_cast<std::uint64_t>(ticks) / frequency;
    const auto remainder = static_cast<std::uint64_t>(ticks) % frequency;
    if (seconds > static_cast<std::uint64_t>(INT64_MAX / 1000000000)) fail("sleep duration overflow");
    const auto fraction = (remainder * 1000000000 + frequency - 1) / frequency;
    const auto whole = seconds * 1000000000;
    if (fraction > static_cast<std::uint64_t>(INT64_MAX) - whole) fail("sleep duration overflow");
    const auto duration = std::chrono::nanoseconds(whole + fraction);
    const auto now = Clock::now();
    if (duration > Clock::time_point::max() - now) fail("sleep deadline overflow");
    const auto deadline = now + duration;
    if (local.scheduler_depth) fail("timed sleep while the scheduler is disabled");
    std::unique_lock<std::mutex> lock(kernel().gate, std::adopt_lock);
    while (Clock::now() < deadline && (!state->cancel || local.cancellation_deferrals)) {
        state->parked = true;
        state->changed.notify_all();
        state->changed.wait_until(lock, deadline);
        state->parked = false;
    }
    lock.release();
    checkpoint(state);
}
extern "C" void OSInitMessageQueue(OSMessageQueue* queue, OSMessage* storage, s32 count) {
    if (!queue || !storage || count <= 0) fail("invalid bounded message queue storage");
    Gate guard;
    queue->queueSend = {};
    queue->queueReceive = {};
    queue->msgArray = storage;
    queue->msgCount = count;
    queue->firstIndex = queue->usedCount = 0;
}
namespace {
BOOL send_message(OSMessageQueue* queue, OSMessage message, s32 flags, bool jam) {
    Gate guard;
    while (queue->usedCount == queue->msgCount) {
        if (!(flags & OS_MESSAGE_BLOCK)) return FALSE;
        OSSleepThread(&queue->queueSend);
    }
    if (jam) queue->firstIndex = queue->firstIndex ? queue->firstIndex - 1 : queue->msgCount - 1;
    const auto index = jam ? queue->firstIndex :
        static_cast<s32>((static_cast<std::uint64_t>(queue->firstIndex) + queue->usedCount) % queue->msgCount);
    queue->msgArray[index] = message;
    ++queue->usedCount;
    OSWakeupThread(&queue->queueReceive);
    return TRUE;
}
}
extern "C" BOOL OSSendMessage(OSMessageQueue* queue, OSMessage message, s32 flags) { return send_message(queue, message, flags, false); }
extern "C" BOOL OSJamMessage(OSMessageQueue* queue, OSMessage message, s32 flags) { return send_message(queue, message, flags, true); }
extern "C" BOOL OSReceiveMessage(OSMessageQueue* queue, OSMessage* message, s32 flags) {
    Gate guard;
    while (!queue->usedCount) {
        if (!(flags & OS_MESSAGE_BLOCK)) return FALSE;
        OSSleepThread(&queue->queueReceive);
    }
    if (message) *message = queue->msgArray[queue->firstIndex];
    queue->firstIndex = queue->firstIndex + 1 == queue->msgCount ? 0 : queue->firstIndex + 1;
    --queue->usedCount;
    OSWakeupThread(&queue->queueSend);
    return TRUE;
}
extern "C" void OSInitMutex(OSMutex* mutex) {
    pthread_mutexattr_t attributes;
    check(pthread_mutexattr_init(&attributes));
    check(pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE));
    check(pthread_mutex_init(&mutex->native, &attributes));
    check(pthread_mutexattr_destroy(&attributes));
}
extern "C" void OSDestroyMutex(OSMutex* mutex) { check(pthread_mutex_destroy(&mutex->native)); }
extern "C" void OSLockMutex(OSMutex* mutex) {
    if (!pthread_mutex_trylock(&mutex->native)) { remember_mutex(self(), mutex); return; }
    Gate guard;
    auto state = current();
    int result;
    while ((result = pthread_mutex_trylock(&mutex->native)) == EBUSY) {
        if (local.scheduler_depth) fail("contended mutex while the scheduler is disabled");
        MutexWait wait(*state, mutex);
        state->record->state = OS_THREAD_STATE_WAITING;
        checkpoint(state);
        result = pthread_mutex_trylock(&mutex->native);
        if (result != EBUSY) break;
        state->record->state = OS_THREAD_STATE_WAITING;
        wait_once(state);
        checkpoint(state);
    }
    check(result);
    remember_mutex(*state, mutex);
}
extern "C" BOOL OSTryLockMutex(OSMutex* mutex) {
    const int result = pthread_mutex_trylock(&mutex->native);
    if (result == EBUSY) return FALSE;
    check(result);
    remember_mutex(self(), mutex);
    return TRUE;
}
extern "C" void OSUnlockMutex(OSMutex* mutex) {
    if (!local.current) return;
    auto& owned = local.current->mutexes;
    auto it = std::find_if(owned.begin(), owned.end(), [mutex](const OwnedMutex& value) { return value.mutex == mutex; });
    if (it == owned.end()) return;
    check(pthread_mutex_unlock(&mutex->native));
    if (--it->count) return;
    owned.erase(it);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (kernel().mutex_waiters.load(std::memory_order_relaxed)) {
        Gate guard;
        notify_mutex_waiters(mutex);
#ifdef GALAXY_TEST_STAGE
        woke = true;
#endif
    }
}
namespace galaxy::platform {
bool thread_in_critical_section() noexcept { return owns_gate(); }
void begin_cancellation_deferral() noexcept {
    if (local.cancellation_deferrals == UINT_MAX) fail("cancellation deferral overflow");
    ++local.cancellation_deferrals;
}
void end_cancellation_deferral() noexcept {
    if (!local.cancellation_deferrals) fail("unbalanced cancellation deferral");
    --local.cancellation_deferrals;
}
CancellationDeferral::CancellationDeferral() noexcept { begin_cancellation_deferral(); }
CancellationDeferral::~CancellationDeferral() noexcept { end_cancellation_deferral(); }
bool configure_thread_tick_frequency(std::uint64_t frequency) noexcept {
    Gate guard;
    if (!frequency || frequency > UINT32_MAX || (kernel().tick_frequency && kernel().tick_frequency != frequency)) return false;
    kernel().tick_frequency = frequency;
    return true;
}
#ifdef GALAXY_TEST_STAGE
void settle_after_wakeups(void (*hook)()) { settle_hook = hook; hands_over = hook != nullptr; woke = false; }
std::uint64_t native_gate_visits() {
    looks_around = true;
    Gate guard;
    return gate_visits;
}
bool game_threads_idle() {
    Gate guard;
    current();
    const auto& threads = kernel().threads;
    const auto asleep = [](const ThreadState& thread) { return thread.external || thread.done || thread.parked; };
    for (const auto& entry : threads)
        if (entry.second != local.current && !asleep(*entry.second)) return false;
    // All are parked now, so their lists of mutexes stand still.
    const auto held = [&](const OSMutex* mutex) {
        for (const auto& entry : threads) {
            if (entry.second->external && entry.second != local.current) continue;
            for (const auto& owned : entry.second->mutexes) if (owned.mutex == mutex) return true;
        }
        return false;
    };
    for (const auto& entry : threads) {
        const auto& thread = *entry.second;
        if (thread.external || thread.done || entry.second == local.current) continue;
        // A woken thread has left its queue but may still be parked.
        if (!(entry.first->queue || entry.first->suspend > 0 || (thread.waiting_mutex && held(thread.waiting_mutex)))) return false;
    }
    return true;
}
#endif
void thread_checkpoint() { Gate guard; checkpoint(current()); }
}
