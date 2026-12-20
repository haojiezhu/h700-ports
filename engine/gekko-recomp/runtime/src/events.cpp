// Host-time event queue. Callbacks run on the guest thread from safepoints; a timer
// thread raises gc_attn when the earliest event falls due so running guest code stops
// at its next loop back-edge.
#include "gcrt/runtime.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace gcrt {
namespace {
struct Pending {
    std::uint64_t when;
    EventId id;
    std::function<void()> fn;
};
std::mutex mu;
std::condition_variable guest_cv, timer_cv;
// Latest first, so the next event is at the back; equal times run in scheduling order. A
// handful of events are pending at a time, and the vector keeps its storage.
std::vector<Pending> queue;
// queue.back().when, or ~0 when empty: run_due_events checks it without the lock.
std::atomic<std::uint64_t> next_due{~0ull};
EventId next_id = 1;
// When the timer thread wakes by itself (~0: only when notified). An event at or after it needs
// no notification: the timer finds it when it wakes.
std::uint64_t timer_target = ~0ull;

void note_next_due() { next_due.store(queue.empty() ? ~0ull : queue.back().when, std::memory_order_release); }
bool woken = false;
bool running = false;
std::thread timer;

void timer_main() {
    std::unique_lock<std::mutex> lock(mu);
    while (running) {
        if (queue.empty()) {
            timer_target = ~0ull;
            timer_cv.wait(lock);
            continue;
        }
        std::uint64_t when = queue.back().when, now = now_ns();
        if (now >= when) {
            raise_attention();
            guest_cv.notify_all();
            // The guest consumes due events at its next safepoint; check again shortly.
            timer_target = now + 500000;
            timer_cv.wait_for(lock, std::chrono::microseconds(500));
        } else {
            timer_target = when;
            timer_cv.wait_for(lock, std::chrono::nanoseconds(when - now));
        }
    }
}
} // namespace

EventId schedule_at(std::uint64_t when_ns, std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(mu);
    EventId id = next_id++;
    bool earliest = queue.empty() || when_ns < queue.back().when;
    auto at = std::lower_bound(queue.begin(), queue.end(), when_ns, [](const Pending& p, std::uint64_t w) { return p.when > w; });
    queue.insert(at, Pending{when_ns, id, std::move(fn)});
    note_next_due();
    // Already due: stop the guest directly instead of waking the timer thread to do it.
    if (!virtual_time && when_ns <= now_ns()) {
        raise_attention();
        guest_cv.notify_all();
    } else if (when_ns < timer_target) {
        timer_target = when_ns;
        timer_cv.notify_all();
    }
    if (earliest) set_virtual_deadline(when_ns);
    return id;
}

EventId schedule_in(std::uint64_t delay_ns, std::function<void()> fn) { return schedule_at(now_ns() + delay_ns, std::move(fn)); }

void cancel(EventId id) {
    std::lock_guard<std::mutex> lock(mu);
    auto it = std::find_if(queue.begin(), queue.end(), [id](const Pending& p) { return p.id == id; });
    if (it == queue.end()) return;
    queue.erase(it);
    note_next_due();
}

bool run_due_events() {
    if (!virtual_time && now_ns() < next_due.load(std::memory_order_acquire)) return false;
    bool any = false;
    struct Rearm {
        ~Rearm() {
            std::lock_guard<std::mutex> lock(mu);
            set_virtual_deadline(queue.empty() ? ~0ull : queue.back().when);
        }
    } rearm;
    for (;;) {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (queue.empty() || queue.back().when > now_ns()) break;
            fn = std::move(queue.back().fn);
            queue.pop_back();
            note_next_due();
        }
        fn();
        any = true;
    }
    if (any) interrupt_check.store(true, std::memory_order_release);
    return any;
}

namespace {
bool time_polled = false;
}

void note_time_poll() { time_polled = true; }

void wait_for_event(std::uint64_t max_ns) {
    if (time_polled) {
        time_polled = false;
        if (virtual_time) advance_virtual_time(now_ns() + 200);
        return;
    }
    if (virtual_time) {
        // Every guest thread waits: jump to the next event.
        std::uint64_t to = now_ns() + max_ns;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (!queue.empty()) to = std::min(to, queue.back().when);
        }
        advance_virtual_time(to);
        return;
    }
    std::unique_lock<std::mutex> lock(mu);
    if (woken) {
        woken = false;
        return;
    }
    std::uint64_t deadline = now_ns() + max_ns;
    if (!queue.empty() && queue.back().when < deadline) deadline = queue.back().when;
    std::uint64_t now = now_ns();
    if (deadline <= now) return;
    guest_cv.wait_for(lock, std::chrono::nanoseconds(deadline - now), [] { return woken; });
    woken = false;
}

void wake_guest() {
    {
        std::lock_guard<std::mutex> lock(mu);
        woken = true;
    }
    raise_attention();
    guest_cv.notify_all();
}

void events_start() {
    std::lock_guard<std::mutex> lock(mu);
    if (running || virtual_time) return;
    running = true;
    timer = std::thread(timer_main);
}

void events_stop() {
    {
        std::lock_guard<std::mutex> lock(mu);
        running = false;
        timer_cv.notify_all();
    }
    if (timer.joinable()) timer.join();
}

} // namespace gcrt
