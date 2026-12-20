#pragma once
#include <revolution/wpad.h>
#include <cstdint>
#include <memory>

namespace galaxy::platform {
class InputAccess {
public:
    InputAccess();
    ~InputAccess();
    InputAccess(const InputAccess&) = delete;
    InputAccess& operator=(const InputAccess&) = delete;
private:
    bool previous_;
};
// Raw virtual Remote/Nunchuk samples, processed by Petari's original KPAD code.
// Gravity is 100 raw units per g; stick range is -71..71. Absent DPD objects
// have size zero. The backend remains borrowed on the application owner thread.
class InputBackend {
public:
    virtual ~InputBackend() = default;
    virtual std::uint64_t monotonic_ns();
    // Observe the current physical state once, before supplying timestamped history.
    virtual void poll(std::uint64_t time_ns) {}
    virtual void pointer_sensor_height(unsigned channel, float height) {}
    virtual WPADFSStatus sample(unsigned channel, std::uint64_t time_ns) = 0;
    virtual void rumble(unsigned channel, bool enabled) {}
    virtual u8 battery(unsigned channel) { return WPAD_BATTERY_LEVEL_MAX; }
};
// The game reports whether its pointer screens have stopped Mario.
void set_menu_pointer(bool active) noexcept;
bool menu_pointer() noexcept;
class NativeInputBinding {
public:
    explicit NativeInputBinding(InputBackend&);
    ~NativeInputBinding();
    NativeInputBinding(const NativeInputBinding&) = delete;
    NativeInputBinding& operator=(const NativeInputBinding&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
void pump_native_input();
void set_native_pointer_height(int channel, float height);
// Called before destroying the game heaps, after consumers are quiescent.
void stop_native_input() noexcept;
}
