#pragma once
#include <cstdint>
#include <exception>

namespace galaxy::platform {
enum class ExitReason { frontend, restart, reboot_request, power_request };
class ApplicationExit final : public std::exception {
public:
    explicit ApplicationExit(ExitReason value, std::uint32_t flags = 0) noexcept : reason(value), restart_flags(flags) {}
    const char* what() const noexcept override { return "native application exit requested"; }
    const ExitReason reason;
    const std::uint32_t restart_flags;
};
void start_native_lifecycle();
void stop_native_lifecycle() noexcept;
void set_native_reset_button(bool pressed);
bool dispatch_native_power_event();
}
