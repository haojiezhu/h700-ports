#include "platform/native_alarm.hpp"
#include "platform/native_clock.hpp"
#include "platform/native_threads.hpp"
#include <revolution/os.h>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <pthread.h>

namespace {
[[noreturn]] void fail(const char* reason) {
    std::fprintf(stderr, "Native alarm contract failure: %s\n", reason);
    std::abort();
}
void check(int status) { if (status) fail("pthread operation failed"); }
class Gate {
public:
    Gate() : enabled_(OSDisableInterrupts()) {}
    ~Gate() { OSRestoreInterrupts(enabled_); }
private:
    BOOL enabled_;
};
struct Pending {
    OSAlarm* alarm = nullptr;
    OSAlarmHandler handler = nullptr;
    OSTime fire = 0, start = 0, period = 0;
    std::uint64_t sequence = 0;
};
struct Service {
    std::mutex mutex;
    std::condition_variable changed;
    std::array<Pending, 128> pending{};
    pthread_t worker{};
    std::uint64_t sequence = 0;
    bool running = false, stopping = false;
};
Service service;
thread_local bool on_alarm_worker = false;

OSTime checked_time(__int128 value) {
    if (value < INT64_MIN || value > INT64_MAX) fail("deadline overflow");
    return static_cast<OSTime>(value);
}
OSTime periodic_fire(OSTime start, OSTime period, OSTime now) {
    if (start >= now) return start;
    return checked_time(static_cast<__int128>(start) +
        ((static_cast<__int128>(now) - start) / period + 1) * period);
}
std::uint64_t next_sequence() {
    if (service.sequence == UINT64_MAX) fail("alarm insertion sequence exhausted");
    return ++service.sequence;
}
void require_running() {
    if (!service.running || service.stopping) fail("alarm service is not running");
}
Pending* find(const OSAlarm* alarm) {
    for (auto& entry : service.pending) if (entry.alarm == alarm) return &entry;
    return nullptr;
}
Pending* next() {
    Pending* result = nullptr;
    for (auto& entry : service.pending) {
        if (!entry.alarm) continue;
        if (!result || entry.fire < result->fire ||
            (entry.fire == result->fire && entry.sequence < result->sequence)) result = &entry;
    }
    return result;
}
void insert(OSAlarm* alarm, OSTime fire, OSTime start, OSTime period, OSAlarmHandler handler) {
    require_running();
    if (!alarm || !handler) fail("null alarm or handler");
    if (find(alarm)) fail("alarm is already pending; cancel before rearming");
    auto* entry = find(nullptr);
    if (!entry) fail("128 pending alarms exceeded");
    *entry = {alarm, handler, fire, start, period, next_sequence()};
    alarm->handler = handler;
    alarm->fire = fire;
    alarm->period = period;
    alarm->start = start;
    alarm->prev = alarm->next = nullptr;
    service.changed.notify_one();
}
void* run(void*) {
    on_alarm_worker = true;
    std::unique_lock<std::mutex> lock(service.mutex);
    while (!service.stopping) {
        auto* pending = next();
        if (!pending) { service.changed.wait(lock); continue; }
        const __int128 remaining = static_cast<__int128>(pending->fire) - OSGetTime();
        if (remaining > 0) {
            const __int128 ns = (remaining * 1000000000 + galaxy::platform::wii_ticks_per_second - 1) /
                                galaxy::platform::wii_ticks_per_second;
            constexpr std::int64_t hour = 3600000000000LL;
            service.changed.wait_for(lock, std::chrono::nanoseconds(ns > hour ? hour : static_cast<std::int64_t>(ns)));
            continue;
        }
        lock.unlock();
        {
            Gate gate;
            OSAlarm* alarm = nullptr;
            OSAlarmHandler handler = nullptr;
            {
                std::lock_guard<std::mutex> guard(service.mutex);
                // The queue may change while the worker waits for the OS gate.
                auto* current = next();
                const auto now = OSGetTime();
                if (!service.stopping && current && current->fire <= now) {
                    alarm = current->alarm;
                    handler = current->handler;
                    if (current->period > 0) {
                        current->fire = periodic_fire(current->start, current->period, now);
                        current->sequence = next_sequence();
                        alarm->fire = current->fire;
                    } else {
                        alarm->handler = nullptr;
                        *current = {};
                    }
                }
            }
            if (handler) {
                OSDisableScheduler();
                try { handler(alarm, nullptr); }
                catch (...) { fail("exception escaped alarm callback"); }
                if (OSEnableScheduler() != 1) fail("callback left unbalanced scheduler scope");
                // No access to the borrowed alarm after its callback returns.
            }
        }
        lock.lock();
    }
    on_alarm_worker = false;
    return nullptr;
}
}

namespace galaxy::platform {
ScopedAlarm::ScopedAlarm(OSTime delay, OSAlarmHandler callback) {
    OSCreateAlarm(&alarm_); OSSetAlarm(&alarm_, delay, callback);
}
ScopedAlarm::~ScopedAlarm() { OSCancelAlarm(&alarm_); }
void start_native_alarms() {
    if (thread_in_critical_section()) fail("startup inside native critical section");
    (void)OSGetTime();
    Gate gate;
    std::lock_guard<std::mutex> lock(service.mutex);
    if (service.running) fail("alarm service already running");
    service.stopping = false;
    service.running = true;
    pthread_attr_t attributes;
    check(pthread_attr_init(&attributes));
    check(pthread_attr_setstacksize(&attributes, 1024 * 1024));
    check(pthread_create(&service.worker, &attributes, run, nullptr));
    check(pthread_attr_destroy(&attributes));
}
void stop_native_alarms() {
    if (on_alarm_worker || thread_in_critical_section()) fail("shutdown inside native callback or critical section");
    {
        Gate gate;
        std::lock_guard<std::mutex> lock(service.mutex);
        require_running();
        service.stopping = true;
        for (auto& entry : service.pending) {
            if (entry.alarm) entry.alarm->handler = nullptr;
            entry = {};
        }
        service.changed.notify_one();
    }
    check(pthread_join(service.worker, nullptr));
    Gate gate;
    std::lock_guard<std::mutex> lock(service.mutex);
    service.running = false;
}
}

extern "C" {
void OSCreateAlarm(OSAlarm* alarm) {
    if (!alarm) fail("null alarm");
    Gate gate;
    std::lock_guard<std::mutex> lock(service.mutex);
    if (find(alarm)) fail("creating a pending alarm");
    *alarm = {};
}
void OSSetAlarm(OSAlarm* alarm, OSTime ticks, OSAlarmHandler handler) {
    Gate gate;
    std::lock_guard<std::mutex> lock(service.mutex);
    insert(alarm, checked_time(static_cast<__int128>(OSGetTime()) + ticks), 0, 0, handler);
}
void OSSetPeriodicAlarm(OSAlarm* alarm, OSTime start, OSTime period, OSAlarmHandler handler) {
    if (period <= 0) fail("period must be positive");
    Gate gate;
    std::lock_guard<std::mutex> lock(service.mutex);
    insert(alarm, periodic_fire(start, period, OSGetTime()), start, period, handler);
}
void OSCancelAlarm(OSAlarm* alarm) {
    if (!alarm) fail("null alarm");
    Gate gate;
    std::lock_guard<std::mutex> lock(service.mutex);
    if (auto* entry = find(alarm)) *entry = {};
    alarm->handler = nullptr;
    alarm->prev = alarm->next = nullptr;
    service.changed.notify_one();
}
void OSSetAlarmTag(OSAlarm* alarm, u32 tag) {
    if (!alarm) fail("null alarm");
    Gate gate;
    alarm->tag = tag;
}
void OSSetAlarmUserData(OSAlarm* alarm, void* data) {
    if (!alarm) fail("null alarm");
    Gate gate;
    alarm->userData = data;
}
void* OSGetAlarmUserData(const OSAlarm* alarm) {
    if (!alarm) fail("null alarm");
    Gate gate;
    return alarm->userData;
}
}
