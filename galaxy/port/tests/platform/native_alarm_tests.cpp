#include "platform/native_alarm.hpp"
#include "platform/native_clock.hpp"
#include "platform/native_threads.hpp"
#include <revolution/os.h>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
void require(bool condition, const char* reason) {
    if (!condition) { std::fprintf(stderr, "Alarm check failed: %s\n", reason); std::abort(); }
}
template<class Predicate> void wait_for(Predicate done, const char* reason) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!done()) {
        require(std::chrono::steady_clock::now() < end, reason);
        std::this_thread::sleep_for(100us);
    }
}
struct Counter { std::atomic<unsigned> count{0}; };
void count_callback(OSAlarm* alarm, OSContext* context) {
    require(context == nullptr, "native callback does not fabricate a PPC context");
    require(galaxy::platform::thread_in_critical_section(), "callback serializes native interrupt scopes");
    require(alarm->handler == nullptr, "one-shot is removed before callback");
    static_cast<Counter*>(OSGetAlarmUserData(alarm))->count.fetch_add(1);
}
std::atomic<unsigned> scoped_fired{0};
void scoped_callback(OSAlarm*, OSContext*) { ++scoped_fired; }
void scoped_unwind() {
    bool caught = false;
    try {
        galaxy::platform::ScopedAlarm alarm(OSMillisecondsToTicks(50), scoped_callback);
        throw 17;
    } catch (int value) { caught = value == 17; }
    std::this_thread::sleep_for(60ms);
    require(caught && scoped_fired.load() == 0, "exception unwinding cancels borrowed stack alarm");
}
void basic_and_reuse() {
    Counter counter;
    OSAlarm alarm;
    OSCreateAlarm(&alarm);
    OSSetAlarmTag(&alarm, 17);
    OSSetAlarmUserData(&alarm, &counter);
    require(alarm.tag == 17 && OSGetAlarmUserData(&alarm) == &counter, "tag and native pointer survive");
    for (int delay : {0, -100, 10000}) {
        const auto expected = counter.count.load() + 1;
        OSSetAlarm(&alarm, delay, count_callback);
        // Hold no external lock while waiting for an interrupt callback.
        wait_for([&] { return counter.count.load() >= expected; }, "one-shot completion");
        OSCancelAlarm(&alarm);
    }
    const auto count = counter.count.load();
    OSSetAlarm(&alarm, OSMillisecondsToTicks(50), count_callback);
    OSCancelAlarm(&alarm);
    OSCancelAlarm(&alarm);
    std::this_thread::sleep_for(60ms);
    require(counter.count == count, "cancel suppresses future callback and is idempotent");
}
struct Rearm { std::atomic<unsigned> count{0}; unsigned replacement = 93; };
void rearm_callback(OSAlarm* alarm, OSContext*) {
    auto* data = static_cast<Rearm*>(OSGetAlarmUserData(alarm));
    const auto count = ++data->count;
    OSCancelAlarm(alarm);
    OSSetAlarmUserData(alarm, data);
    if (count < 4) OSSetAlarm(alarm, OSMillisecondsToTicks(1), rearm_callback);
    else OSSetAlarmTag(alarm, data->replacement);
}
void callback_rearm() {
    Rearm data;
    OSAlarm alarm{};
    OSCreateAlarm(&alarm); OSSetAlarmUserData(&alarm, &data);
    OSSetAlarm(&alarm, 0, rearm_callback);
    wait_for([&] { return data.count == 4; }, "RFL-style callback rearm");
    OSCancelAlarm(&alarm);
    require(alarm.tag == data.replacement, "nested user-data/tag operations complete before cancel returns");
}
struct Order {
    std::array<unsigned, 4> seen{};
    unsigned used = 0;
    std::atomic<bool> complete{false};
};
struct Ordered { Order* order; unsigned id; };
void ordered_callback(OSAlarm* alarm, OSContext*) {
    auto* item = static_cast<Ordered*>(OSGetAlarmUserData(alarm));
    auto& order = *item->order;
    require(order.used < order.seen.size(), "ordered callback count bounded");
    order.seen[order.used++] = item->id;
    OSCancelAlarm(alarm);
    if (order.used == 4) order.complete = true;
}
void equal_deadline_order() {
    Order order;
    std::array<OSAlarm, 4> alarms{};
    std::array<Ordered, 4> data{};
    const auto enabled = OSDisableInterrupts();
    const auto start = OSGetTime() + OSMillisecondsToTicks(200);
    for (unsigned i = 0; i < alarms.size(); ++i) {
        OSCreateAlarm(&alarms[i]); data[i] = {&order, i};
        OSSetAlarmUserData(&alarms[i], &data[i]);
        OSSetPeriodicAlarm(&alarms[i], start, OSMillisecondsToTicks(10), ordered_callback);
    }
    OSCancelAlarm(&alarms[1]);
    OSSetPeriodicAlarm(&alarms[1], start, OSMillisecondsToTicks(10), ordered_callback);
    OSRestoreInterrupts(enabled);
    wait_for([&] { return order.complete.load(); }, "equal-deadline order completion");
    for (auto& alarm : alarms) OSCancelAlarm(&alarm);
    require(order.seen == std::array<unsigned,4>{0,2,3,1}, "equal deadline preserves insertion order after rearm");
}
struct QueueChange {
    OSAlarm first{}, canceled{}, inserted{};
    std::atomic<unsigned> calls{0};
};
void never_called(OSAlarm*, OSContext*) { require(false, "callback canceled by current queue head"); }
void inserted_callback(OSAlarm* alarm, OSContext*) {
    auto* data = static_cast<QueueChange*>(OSGetAlarmUserData(alarm));
    require(++data->calls == 2, "inserted due alarm follows first callback");
}
void change_queue_callback(OSAlarm* alarm, OSContext*) {
    auto* data = static_cast<QueueChange*>(OSGetAlarmUserData(alarm));
    require(++data->calls == 1, "first alarm is head");
    OSCancelAlarm(alarm);
    OSCancelAlarm(&data->canceled);
    OSSetAlarm(&data->inserted, -100, inserted_callback);
}
void callback_changes_queue() {
    QueueChange data;
    const auto enabled = OSDisableInterrupts();
    const auto start = OSGetTime() + OSMillisecondsToTicks(200);
    for (auto* alarm : {&data.first, &data.canceled, &data.inserted}) {
        OSCreateAlarm(alarm); OSSetAlarmUserData(alarm, &data);
    }
    OSSetPeriodicAlarm(&data.first, start, OSMillisecondsToTicks(10), change_queue_callback);
    OSSetPeriodicAlarm(&data.canceled, start, OSMillisecondsToTicks(10), never_called);
    OSRestoreInterrupts(enabled);
    wait_for([&] { return data.calls == 2; }, "changed queue head completes");
    for (auto* alarm : {&data.first, &data.canceled, &data.inserted}) OSCancelAlarm(alarm);
}
struct Periodic {
    OSTime start = 0, period = 0;
    std::array<OSTime, 3> fires{}, observed{};
    unsigned count = 0;
    std::atomic<bool> complete{false};
};
void periodic_callback(OSAlarm* alarm, OSContext*) {
    auto* data = static_cast<Periodic*>(OSGetAlarmUserData(alarm));
    require(alarm->handler == periodic_callback, "periodic reinsertion precedes callback");
    const unsigned i = data->count++;
    require(i < 3, "periodic cancellation stops service");
    data->fires[i] = alarm->fire;
    data->observed[i] = OSGetTime();
    require((alarm->fire - data->start) % data->period == 0, "periodic deadline stays aligned to original start");
    if (i == 0) std::this_thread::sleep_for(45ms);
    if (i == 2) { OSCancelAlarm(alarm); data->complete = true; }
}
void periodic_skip() {
    OSAlarm alarm{}; Periodic data;
    data.period = OSMillisecondsToTicks(5);
    data.start = OSGetTime() + data.period;
    OSCreateAlarm(&alarm); OSSetAlarmUserData(&alarm, &data);
    OSSetPeriodicAlarm(&alarm, data.start, data.period, periodic_callback);
    wait_for([&] { return data.complete.load(); }, "periodic callback completion");
    OSCancelAlarm(&alarm);
    require(data.fires[1] - data.fires[0] >= data.period * 7, "overrun skips missed periods instead of replaying each tick");
    require(data.fires[2] > data.fires[1], "subsequent period advances");
}
struct Latch {
    std::atomic<bool> entered{false}, release{false}, exited{false};
};
void held_callback(OSAlarm* alarm, OSContext*) {
    auto* latch = static_cast<Latch*>(OSGetAlarmUserData(alarm));
    latch->entered = true;
    wait_for([&] { return latch->release.load(); }, "callback release latch");
    latch->exited = true;
}
void cancellation_quiescence() {
    Latch latch;
    auto alarm = std::make_unique<OSAlarm>();
    OSCreateAlarm(alarm.get()); OSSetAlarmUserData(alarm.get(), &latch);
    OSSetAlarm(alarm.get(), 0, held_callback);
    wait_for([&] { return latch.entered.load(); }, "callback entered before cancellation");
    std::atomic<bool> attempted{false}, canceled{false};
    std::thread canceler([&] {
        attempted = true;
        OSCancelAlarm(alarm.get());
        require(latch.exited, "foreign cancel waits for callback return");
        canceled = true;
    });
    wait_for([&] { return attempted.load(); }, "canceler attempted");
    std::this_thread::sleep_for(10ms);
    require(!canceled, "cancel cannot complete during callback");
    latch.release = true;
    canceler.join();
    alarm.reset();
    Counter counter;
    for (unsigned i = 0; i < 100; ++i) {
        const auto enabled = OSDisableInterrupts();
        OSDisableScheduler();
        auto pending = std::make_unique<OSAlarm>();
        OSCreateAlarm(pending.get()); OSSetAlarmUserData(pending.get(), &counter);
        OSSetAlarm(pending.get(), 0, count_callback);
        OSCancelAlarm(pending.get());
        pending.reset();
        OSEnableScheduler(); OSRestoreInterrupts(enabled);
    }
    std::this_thread::sleep_for(10ms);
    require(counter.count == 0, "canceled stack-style alarms never fire after storage destruction");
}
void shutdown_quiescence() {
    Latch latch; OSAlarm alarm{};
    OSCreateAlarm(&alarm); OSSetAlarmUserData(&alarm, &latch);
    OSSetAlarm(&alarm, 0, held_callback);
    wait_for([&] { return latch.entered.load(); }, "shutdown fixture callback entered");
    std::atomic<bool> attempted{false}, stopped{false};
    std::thread stopper([&] {
        attempted = true;
        galaxy::platform::stop_native_alarms();
        require(latch.exited, "shutdown waits for active callback");
        stopped = true;
    });
    wait_for([&] { return attempted.load(); }, "stopper attempted");
    std::this_thread::sleep_for(10ms);
    require(!stopped, "shutdown cannot return during callback");
    latch.release = true; stopper.join();
    galaxy::platform::start_native_alarms();
}
void shutdown_and_restart() {
    Counter counter; OSAlarm alarm{};
    OSCreateAlarm(&alarm); OSSetAlarmUserData(&alarm, &counter);
    OSSetAlarm(&alarm, OSMillisecondsToTicks(20), count_callback);
    galaxy::platform::stop_native_alarms();
    require(alarm.handler == nullptr, "shutdown clears outstanding callback");
    std::this_thread::sleep_for(30ms);
    require(counter.count == 0, "no callbacks after joined shutdown");
    galaxy::platform::start_native_alarms();
    OSSetAlarm(&alarm, 0, count_callback);
    wait_for([&] { return counter.count == 1; }, "service restart");
    OSCancelAlarm(&alarm);
    galaxy::platform::stop_native_alarms();
}
void empty(OSAlarm*, OSContext*) {}
void stop_from_callback(OSAlarm*, OSContext*) { galaxy::platform::stop_native_alarms(); }
void death_case(unsigned which) {
    const pid_t child = fork(); require(child >= 0, "fork negative contract");
    if (!child) {
        galaxy::platform::start_native_alarms();
        OSAlarm alarm{}; OSCreateAlarm(&alarm);
        if (which == 0) OSSetPeriodicAlarm(&alarm, OSGetTime(), 0, empty);
        if (which == 1) OSSetAlarm(&alarm, 1, nullptr);
        if (which == 2) OSSetAlarm(&alarm, INT64_MAX, empty);
        if (which == 3) { OSDisableScheduler(); galaxy::platform::stop_native_alarms(); }
        if (which == 4) {
            OSSetAlarm(&alarm, 0, stop_from_callback);
            std::this_thread::sleep_for(2s);
        }
        if (which == 5) {
            std::array<OSAlarm, 129> alarms{};
            const auto enabled = OSDisableInterrupts();
            for (auto& entry : alarms) {
                OSCreateAlarm(&entry); OSSetAlarm(&entry, OSMillisecondsToTicks(10000), empty);
            }
            OSRestoreInterrupts(enabled);
        }
        if (which == 6) {
            OSSetAlarm(&alarm, OSMillisecondsToTicks(10000), empty);
            OSSetAlarm(&alarm, 0, empty);
        }
        _exit(5);
    }
    int status = 0; require(waitpid(child, &status, 0) == child, "wait negative contract");
    require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "unsupported alarm contract fails explicitly");
}
}
int main() {
    galaxy::platform::start_native_clock();
    galaxy::platform::start_native_alarms();
    scoped_unwind(); basic_and_reuse(); callback_rearm(); equal_deadline_order(); callback_changes_queue();
    periodic_skip(); cancellation_quiescence(); shutdown_quiescence();
    shutdown_and_restart();
    for (unsigned i = 0; i < 7; ++i) death_case(i);
    std::puts("Native alarm ordering, periodic cadence and cancellation ownership tests passed");
}
