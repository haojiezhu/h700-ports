#pragma once

#include <cstdint>

namespace galaxy::platform {

// Native OS calls serialize participating critical sections; they do not mask
// hardware interrupts or preempt arbitrary host code. Thread cancellation and
// remote suspension require a blocking wait, yield, or explicit checkpoint.
// Cancellation waits for worker quiescence before returning; failure to reach a
// checkpoint aborts after five seconds. Callers must stop concurrent producers
// before destroying their worker, queue storage, heap, or callback state.
// OSSetThreadPriority rejects changes: strict console scheduling is not provided.
// Created pthreads use host-owned stacks of at least 1 MiB; console stack buffers
// remain caller-owned metadata and may be freed once cancellation/join completes.

// Keep cooperative cancellation pending through noexcept allocation/destruction.
// Destruction restores eligibility without throwing; delivery needs a later wait
// or explicit checkpoint. Owners must release required locks before cancel/join.
void begin_cancellation_deferral() noexcept;
void end_cancellation_deferral() noexcept;

class CancellationDeferral {
public:
    CancellationDeferral() noexcept;
    ~CancellationDeferral() noexcept;
    CancellationDeferral(const CancellationDeferral&) = delete;
    CancellationDeferral& operator=(const CancellationDeferral&) = delete;
};

// Call before starting timed waits, with the same frequency used by OSGetTime.
bool configure_thread_tick_frequency(std::uint64_t ticks_per_second) noexcept;

// Whether this thread currently owns an interrupt or scheduler scope.
bool thread_in_critical_section() noexcept;

// Cooperative cancellation/suspension boundary for long native service loops.
void thread_checkpoint();

#ifdef GALAXY_TEST_STAGE
// Whether every thread the game created, but for the caller, waits for another's work.
bool game_threads_idle();
// Changes whenever another thread than the caller has touched the game's threads, queues or requests.
std::uint64_t native_gate_visits();
// The calling thread runs the hook after it has woken other game threads, outside critical sections.
void settle_after_wakeups(void (*hook)());
#endif

} // namespace galaxy::platform
