#include "platform/split_worker.hpp"
#include "compat/native_heap.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <thread>
#ifdef __linux__
#include <pthread.h>
#endif

namespace galaxy::platform {
namespace {

__thread bool is_helper = false;

void relax_cpu() noexcept {
#if defined(__aarch64__)
    asm volatile("yield");
#elif defined(__x86_64__)
    __builtin_ia32_pause();
#endif
}

class HelperWorker {
public:
    HelperWorker() = default;
    ~HelperWorker() { stop(); }
    HelperWorker(const HelperWorker&) = delete;
    HelperWorker& operator=(const HelperWorker&) = delete;

    void start_task(void (*fn)(void*), void* context) {
        ensure_started();
        fn_ = fn;
        context_ = context;
        failure_ = nullptr;
        active_ = true;
        // Release publishes fn_, context_, failure_; acq_rel orders against kIdleSleeping CAS.
        if (state_.exchange(kRunning, std::memory_order_acq_rel) == kIdleSleeping) {
            std::lock_guard<std::mutex> lock(mutex_);
            wake_helper_.notify_one();
        }
    }

    void join_task() {
        if (!active_) return;
        // Tiny bounded spin so already-finishing tasks avoid futex overhead
        // without hogging a core on 4-core handhelds.
        if (!is_idle(state_.load(std::memory_order_acquire))) {
            for (unsigned i = 0; i < 64; ++i) {
                if (is_idle(state_.load(std::memory_order_acquire))) break;
                relax_cpu();
            }
            if (!is_idle(state_.load(std::memory_order_acquire))) {
                std::unique_lock<std::mutex> lock(mutex_);
                unsigned expected = kRunning;
                if (state_.compare_exchange_strong(expected, kRunningJoinerSleeping,
                                                   std::memory_order_acq_rel, std::memory_order_acquire)) {
                    wake_joiner_.wait(lock, [this] {
                        return is_idle(state_.load(std::memory_order_acquire));
                    });
                }
            }
        }
        active_ = false;
        std::exception_ptr err = failure_;
        failure_ = nullptr;
        if (err) std::rethrow_exception(err);
    }

    bool active() const noexcept { return active_; }
    bool done() const noexcept {
        return !active_ || is_idle(state_.load(std::memory_order_acquire));
    }

private:
    enum : unsigned {
        kIdle = 0,
        kIdleSleeping = 1,
        kRunning = 2,
        kRunningJoinerSleeping = 3,
        kStopping = 4,
    };
    static bool is_idle(unsigned s) noexcept {
        return s == kIdle || s == kIdleSleeping;
    }

    void ensure_started() {
        if (started_) return;
        compat::HostAllocationScope host;
        started_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() noexcept {
        if (!started_) return;
        if (active_) {
            try { join_task(); } catch (...) {}
        }
        if (state_.exchange(kStopping, std::memory_order_acq_rel) == kIdleSleeping) {
            std::lock_guard<std::mutex> lock(mutex_);
            wake_helper_.notify_one();
        }
        if (thread_.joinable()) thread_.join();
        started_ = false;
    }

    void run() noexcept {
        compat::HostAllocationScope host;
        is_helper = true;
#ifdef __linux__
        pthread_setname_np(pthread_self(), "game-helper");
#endif
        for (;;) {
            unsigned s = state_.load(std::memory_order_acquire);
            if (s == kIdle) {
                for (unsigned i = 0; i < 64; ++i) {
                    s = state_.load(std::memory_order_acquire);
                    if (s != kIdle) break;
                    relax_cpu();
                }
                if (s == kIdle) {
                    std::unique_lock<std::mutex> lock(mutex_);
                    unsigned expected = kIdle;
                    if (state_.compare_exchange_strong(expected, kIdleSleeping,
                                                       std::memory_order_acq_rel, std::memory_order_acquire)) {
                        wake_helper_.wait(lock, [this] {
                            return state_.load(std::memory_order_acquire) != kIdleSleeping;
                        });
                        s = state_.load(std::memory_order_acquire);
                    } else {
                        s = expected;
                    }
                }
            }
            if (s == kStopping) break;
            try {
                fn_(context_);
            } catch (...) {
                failure_ = std::current_exception();
            }
            // Release publishes all writes made by fn_ (and failure_); acq_rel orders against kRunningJoinerSleeping CAS.
            if (state_.exchange(kIdle, std::memory_order_acq_rel) == kRunningJoinerSleeping) {
                std::lock_guard<std::mutex> lock(mutex_);
                wake_joiner_.notify_one();
            }
        }
    }

    bool started_ = false;
    bool active_ = false;
    void (*fn_)(void*) = nullptr;
    void* context_ = nullptr;
    std::exception_ptr failure_;
    std::atomic<unsigned> state_{kIdle};
    std::mutex mutex_;
    std::condition_variable wake_helper_;
    std::condition_variable wake_joiner_;
    std::thread thread_;
};

HelperWorker& worker() {
    static HelperWorker instance;
    return instance;
}

} // namespace

bool split_enabled() noexcept {
    static const bool enabled = [] {
        const char* value = std::getenv("GALAXY_SPLIT");
        return !(value && std::strcmp(value, "0") == 0);
    }();
    return enabled;
}

void start_helper_task(void (*fn)(void*), void* context) {
    worker().start_task(fn, context);
}

void join_helper_task() {
    worker().join_task();
}

bool helper_task_active() noexcept {
    return worker().active();
}

bool helper_task_done() noexcept {
    return worker().done();
}

bool on_helper_thread() noexcept {
    return is_helper;
}

namespace {
std::atomic<ParticleDrawHook> particle_draw_hook{nullptr};
std::atomic<ParticleBeforeForceDeleteHook> particle_before_force_delete_hook{nullptr};
std::atomic<DisplayListBeforeReuseHook> dl_reuse_hook{nullptr};
} // namespace

void set_split_particle_hooks(ParticleDrawHook draw_hook, ParticleBeforeForceDeleteHook before_delete_hook) noexcept {
    particle_draw_hook.store(draw_hook, std::memory_order_release);
    particle_before_force_delete_hook.store(before_delete_hook, std::memory_order_release);
}

ParticleDrawHook split_particle_draw_hook() noexcept {
    return particle_draw_hook.load(std::memory_order_acquire);
}

ParticleBeforeForceDeleteHook split_particle_before_force_delete_hook() noexcept {
    return particle_before_force_delete_hook.load(std::memory_order_acquire);
}

void set_split_dl_reuse_hook(DisplayListBeforeReuseHook hook) noexcept {
    dl_reuse_hook.store(hook, std::memory_order_release);
}

DisplayListBeforeReuseHook split_dl_reuse_hook() noexcept {
    return dl_reuse_hook.load(std::memory_order_acquire);
}

} // namespace galaxy::platform
