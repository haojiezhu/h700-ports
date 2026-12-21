#pragma once

namespace galaxy::platform {

// False when GALAXY_SPLIT=0 is set in the environment.
bool split_enabled() noexcept;

// Runs fn(context) on the persistent host helper thread ("game-helper").
// Only one helper task may be active at a time; pair every start with join_helper_task().
void start_helper_task(void (*fn)(void*), void* context);
void join_helper_task();
bool helper_task_active() noexcept;
bool helper_task_done() noexcept;

// True when called from the helper thread.
bool on_helper_thread() noexcept;

// Lightweight platform-layer hooks used by low-level subsystems (JParticle)
// that standalone unit tests compile without the game-layer split orchestrator.
using ParticleDrawHook = bool (*)(void* manager, const void* draw_info, unsigned char group_id);
using ParticleBeforeForceDeleteHook = void (*)(void* manager, void* emitter);
using DisplayListBeforeReuseHook = void (*)(void* dl_obj);

void set_split_particle_hooks(ParticleDrawHook draw_hook, ParticleBeforeForceDeleteHook before_delete_hook) noexcept;
ParticleDrawHook split_particle_draw_hook() noexcept;
ParticleBeforeForceDeleteHook split_particle_before_force_delete_hook() noexcept;

void set_split_dl_reuse_hook(DisplayListBeforeReuseHook hook) noexcept;
DisplayListBeforeReuseHook split_dl_reuse_hook() noexcept;

} // namespace galaxy::platform
