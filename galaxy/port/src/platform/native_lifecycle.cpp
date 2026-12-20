#include "platform/native_lifecycle.hpp"
#include <revolution/os.h>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <thread>

namespace {
struct State {
    std::thread::id owner = std::this_thread::get_id();
    OSPowerCallback power = nullptr;
    OSResetCallback reset = nullptr;
    bool reset_pressed = false;
};
std::optional<State> active;
State& state() {
    if (!active || active->owner != std::this_thread::get_id())
        throw std::logic_error("native application lifecycle is unbound or used from another thread");
    return *active;
}
[[noreturn]] void exit_application(galaxy::platform::ExitReason reason, u32 flags = 0) {
    state(); throw galaxy::platform::ApplicationExit(reason, flags);
}
}
namespace galaxy::platform {
void start_native_lifecycle() {
    if (active) throw std::logic_error("native application lifecycle already active");
    active.emplace();
}
void stop_native_lifecycle() noexcept {
    if (!active) return;
    if (active->owner != std::this_thread::get_id()) std::abort();
    active.reset();
}
void set_native_reset_button(bool pressed) {
    auto& value = state(); const bool rising = pressed && !value.reset_pressed;
    value.reset_pressed = pressed;
    if (rising && value.reset) value.reset();
}
bool dispatch_native_power_event() {
    const auto callback = state().power;
    if (!callback) return false;
    callback(); return true;
}
}
extern "C" {
BOOL OSGetResetButtonState() { return state().reset_pressed; }
OSResetCallback OSSetResetCallback(OSResetCallback callback) {
    auto& value = state(); const auto previous = value.reset; value.reset = callback; return previous;
}
OSPowerCallback OSSetPowerCallback(OSPowerCallback callback) {
    auto& value = state(); const auto previous = value.power; value.power = callback; return previous;
}
void OSReturnToMenu() { exit_application(galaxy::platform::ExitReason::frontend); }
void OSRestart(u32 flags) { exit_application(galaxy::platform::ExitReason::restart, flags); }
void OSRebootSystem() { exit_application(galaxy::platform::ExitReason::reboot_request); }
void OSShutdownSystem() { exit_application(galaxy::platform::ExitReason::power_request); }
}
