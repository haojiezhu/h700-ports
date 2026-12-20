#include "platform/native_input.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <revolution/kpad.h>
#include <revolution/wenc.h>
#include <revolution/os/OSInterrupt.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <thread>

namespace galaxy::platform {
namespace { std::atomic<bool> menu_pointer_active{false}; }
void set_menu_pointer(bool active) noexcept { menu_pointer_active.store(active, std::memory_order_relaxed); }
bool menu_pointer() noexcept { return menu_pointer_active.load(std::memory_order_relaxed); }
}

namespace {
using galaxy::platform::InputAccess;
struct Channel {
    WPADFSStatus raw{};
    WPADSamplingCallback sampling = nullptr;
    WPADConnectCallback connect = nullptr;
    WPADExtensionCallback extension = nullptr;
    WPADInfo* pending_info = nullptr;
    WPADCallback info_callback = nullptr;
    WPADCallback dpd_callback = nullptr;
    bool motor = false, motor_dirty = false;
    u32 format = WPAD_FMT_CORE_ACC;
    bool dpd = false, blocked = false;
    float pointer_height = 0;
    Channel() { raw.dev = WPAD_DEV_NOT_FOUND; raw.err = WPAD_ERR_NO_CONTROLLER; }
};
struct State {
    std::array<Channel, WPAD_MAX_CONTROLLERS> channels;
    std::uint64_t next_sample = 0, last_poll = 0;
    bool pumping = false, clock_started = false;
};
struct Owner {
    galaxy::platform::InputBackend& backend;
    std::thread::id thread = std::this_thread::get_id();
    WPADAlloc allocate = nullptr;
    WPADFree release = nullptr;
    State* state = nullptr;
    explicit Owner(galaxy::platform::InputBackend& value) : backend(value) {}
};
Owner* active = nullptr;
Owner& owner() {
    if (!active) throw std::logic_error("native input is unbound");
    return *active;
}
Channel& channel(s32 index) {
    auto& value = owner();
    if (!value.state || index < 0 || index >= WPAD_MAX_CONTROLLERS)
        throw std::invalid_argument("invalid native controller channel or lifetime");
    return value.state->channels[index];
}
bool connected(const Channel& value) { return value.raw.err == WPAD_ERR_NONE; }
void sample(Owner& value, unsigned index, std::uint64_t when) {
    auto& c = value.state->channels[index];
    auto next = value.backend.sample(index, when);
    if (next.err != WPAD_ERR_NO_CONTROLLER &&
        (next.err != WPAD_ERR_NONE || (next.dev != WPAD_DEV_CORE && next.dev != WPAD_DEV_FREESTYLE)))
        throw std::invalid_argument("native input backend must supply core/Nunchuk or disconnected samples");
    if (next.err == WPAD_ERR_NO_CONTROLLER) c.blocked = false;
    if (c.blocked || next.err == WPAD_ERR_NO_CONTROLLER) {
        next = {}; next.dev = WPAD_DEV_NOT_FOUND; next.err = WPAD_ERR_NO_CONTROLLER;
    }
    const bool was_connected = connected(c);
    const auto previous_type = c.raw.dev;
    c.raw = next;
    if (!connected(c) && c.motor) { c.motor = false; c.motor_dirty = true; }
    if (c.motor_dirty) { value.backend.rumble(index,c.motor); c.motor_dirty = false; }
    if (c.dpd_callback) {
        const auto callback=c.dpd_callback;c.dpd_callback=nullptr;
        callback(index,connected(c)?WPAD_ERR_NONE:WPAD_ERR_NO_CONTROLLER);
    }
    if (was_connected != connected(c) && c.connect)
        c.connect(index, connected(c) ? WPAD_ERR_NONE : WPAD_ERR_NO_CONTROLLER);
    if (connected(c) && (!was_connected || previous_type != c.raw.dev) && c.extension)
        c.extension(index, c.raw.dev);
    if (c.pending_info) {
        const auto callback = c.info_callback;
        *c.pending_info = {};
        if (connected(c)) {
            c.pending_info->dpd = c.dpd; c.pending_info->attach = c.raw.dev == WPAD_DEV_FREESTYLE;
            c.pending_info->battery = std::min<u8>(value.backend.battery(index), WPAD_BATTERY_LEVEL_MAX);
            c.pending_info->lowBat = c.pending_info->battery <= WPAD_BATTERY_LEVEL_LOW;
        }
        c.pending_info = nullptr; c.info_callback = nullptr;
        if (callback) callback(index, connected(c) ? WPAD_ERR_NONE : WPAD_ERR_NO_CONTROLLER);
    }
    if (c.sampling) c.sampling(index);
}
}
namespace galaxy::platform {
InputAccess::InputAccess() : previous_(OSDisableInterrupts()) {}
InputAccess::~InputAccess() { OSRestoreInterrupts(previous_); }
struct NativeInputBinding::Impl : Owner { explicit Impl(InputBackend& backend) : Owner(backend) {} };
std::uint64_t InputBackend::monotonic_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
NativeInputBinding::NativeInputBinding(InputBackend& backend) : impl_(std::make_unique<Impl>(backend)) {
    InputAccess access;
    if (active) throw std::logic_error("native input already bound");
    active = impl_.get();
}
NativeInputBinding::~NativeInputBinding() {
    InputAccess access;
    if (active != impl_.get() || active->thread != std::this_thread::get_id()) std::abort();
    stop_native_input(); active = nullptr;
}
void stop_native_input() noexcept {
    InputAccess access;
    if (!active) return;
    if (active->thread != std::this_thread::get_id() || (active->state && active->state->pumping)) std::abort();
    if (!active->state) return;
    for (unsigned i = 0; i < WPAD_MAX_CONTROLLERS; ++i) active->backend.rumble(i, false);
    active->state->~State(); active->release(active->state); active->state = nullptr;
    active->allocate = nullptr; active->release = nullptr;
}
void set_native_pointer_height(int index, float height) {
    InputAccess access;
    if (!std::isfinite(height) || std::abs(height) >= .75f)
        throw std::invalid_argument("invalid virtual sensor-bar height");
    channel(index).pointer_height = height;
}
void pump_native_input() {
    InputAccess access;
    auto& value = owner();
    if (value.thread != std::this_thread::get_id()) throw std::logic_error("native input polling requires the application owner thread");
    if (!value.state) throw std::logic_error("native controller service not initialized");
    auto& state = *value.state;
    if (state.pumping) throw std::logic_error("recursive native input pump");
    const auto now = value.backend.monotonic_ns();
    // 200 Hz samples; KPAD keeps 120 of them.
    constexpr std::uint64_t interval = 5000000, history = 120;
    if ((state.clock_started && now < state.last_poll) || now > UINT64_MAX - interval)
        throw std::runtime_error("invalid native input clock");
    if (!state.clock_started) { state.next_sample = now; state.clock_started = true; }
    state.last_poll = now;
    if (now >= state.next_sample && (now - state.next_sample) / interval >= history)
        state.next_sample = now - (history - 1) * interval;
    state.pumping = true;
    try {
        if (state.next_sample <= now) {
            for (unsigned i = 0; i < WPAD_MAX_CONTROLLERS; ++i)
                value.backend.pointer_sensor_height(i,state.channels[i].pointer_height);
            value.backend.poll(now);
        }
        while (state.next_sample <= now) {
            for (unsigned i = 0; i < WPAD_MAX_CONTROLLERS; ++i) sample(value, i, state.next_sample);
            state.next_sample += interval;
        }
    } catch (...) { state.pumping = false; throw; }
    state.pumping = false;
}
}
extern "C" {
u32 WPADGetWorkMemorySize() {
    return sizeof(State) + alignof(State) + sizeof(JKRExpHeap) + sizeof(JKRExpHeap::CMemBlock);
}
void WPADRegisterAllocator(WPADAlloc allocate, WPADFree release) {
    InputAccess access;
    auto& value = owner();
    if (value.state || !allocate || !release) throw std::logic_error("invalid active input allocator replacement");
    value.allocate = allocate; value.release = release;
}
void WPADInit() {
    InputAccess access;
    auto& value = owner();
    if (value.state || !value.allocate || !value.release) throw std::logic_error("native input requires an inactive registered allocator");
    auto* storage = value.allocate(sizeof(State));
    if (!storage) throw std::bad_alloc();
    if (reinterpret_cast<std::uintptr_t>(storage) % alignof(State)) { value.release(storage); throw std::runtime_error("unaligned native input storage"); }
    try { value.state = new (storage) State(); }
    catch (...) { value.release(storage); throw; }
}
s32 WPADGetStatus() { InputAccess access; return active && active->state ? WPAD_STATE_SETUP : WPAD_STATE_DISABLED; }
s32 WPADProbe(s32 index, u32* type) { InputAccess access; auto& c = channel(index); if (type) *type = c.raw.dev; return c.raw.err; }
void WPADDisconnect(s32 index) { InputAccess access; auto& c = channel(index); c.blocked = true; }
WPADConnectCallback WPADSetConnectCallback(s32 index, WPADConnectCallback callback) {
    InputAccess access;
    auto& c = channel(index); const auto old = c.connect; c.connect = callback; return old;
}
WPADExtensionCallback WPADSetExtensionCallback(s32 index, WPADExtensionCallback callback) {
    InputAccess access;
    auto& c = channel(index); const auto old = c.extension; c.extension = callback; return old;
}
WPADSamplingCallback WPADSetSamplingCallback(s32 index, WPADSamplingCallback callback) {
    InputAccess access;
    auto& c = channel(index); const auto old = c.sampling; c.sampling = callback; return old;
}
u32 WPADGetDataFormat(s32 index) { InputAccess access; return channel(index).format; }
s32 WPADSetDataFormat(s32 index, u32 format) {
    InputAccess access;
    auto& c = channel(index);
    if (format > WPAD_FMT_FREESTYLE_ACC_DPD) return WPAD_ERR_INVALID;
    c.format = format; return WPAD_ERR_NONE;
}
void WPADRead(s32 index, void* output) {
    InputAccess access;
    if (!output) throw std::invalid_argument("null raw input destination");
    auto& c = channel(index);
    const auto bytes = c.format <= WPAD_FMT_CORE_ACC_DPD ? sizeof(WPADStatus) : sizeof(WPADFSStatus);
    auto raw = c.raw;
    if (!c.dpd) for (auto& object : raw.obj) object.size = 0;
    std::memcpy(output, &raw, bytes);
}
void WPADGetAccGravityUnit(s32 index, u32 type, WPADAcc* output) {
    InputAccess access;
    channel(index);
    if (!output || (type != WPAD_DEV_CORE && type != WPAD_DEV_FREESTYLE)) throw std::invalid_argument("invalid virtual controller calibration");
    *output = WPADAcc{100,100,100};
}
u8 WPADGetSensorBarPosition() { return WPAD_SENSOR_BAR_POS_TOP; }
u8 WPADGetDpdSensitivity() { return 2; }
BOOL WPADIsDpdEnabled(s32 index) { InputAccess access; return channel(index).dpd; }
s32 WPADControlDpd(s32 index, u32 command, WPADCallback callback) {
    InputAccess access;
    auto& c = channel(index);
    if (!connected(c)) return WPAD_ERR_NO_CONTROLLER;
    if (command > 3) return WPAD_ERR_INVALID;
    if (c.dpd_callback) return WPAD_ERR_BUSY;
    c.dpd = command != 0;
    if (callback) {
        if (owner().thread == std::this_thread::get_id()) callback(index, WPAD_ERR_NONE);
        else c.dpd_callback = callback;
    }
    return WPAD_ERR_NONE;
}
s32 WPADGetInfoAsync(s32 index, WPADInfo* output, WPADCallback callback) {
    InputAccess access;
    auto& c = channel(index);
    if (!output) return WPAD_ERR_INVALID;
    if (c.pending_info) return WPAD_ERR_BUSY;
    c.pending_info = output; c.info_callback = callback; return WPAD_ERR_NONE;
}
void WPADControlMotor(s32 index, u32 command) {
    InputAccess access;
    auto& c = channel(index);
    if (command > WPAD_MOTOR_RUMBLE) throw std::invalid_argument("invalid virtual rumble command");
    c.motor = connected(c) && command == WPAD_MOTOR_RUMBLE;
    c.motor_dirty = true;
    auto& value=owner();
    if (value.thread == std::this_thread::get_id()) { value.backend.rumble(index,c.motor); c.motor_dirty=false; }
}
void WPADSetAutoSleepTime(u8) { InputAccess access; owner(); }
BOOL WPADIsSpeakerEnabled(s32 index) { InputAccess access; channel(index); return FALSE; }
u8 WPADGetSpeakerVolume() { return 0; }
s32 WPADControlSpeaker(s32 index, u32, WPADCallback) { InputAccess access; return connected(channel(index)) ? WPAD_ERR_NOPERM : WPAD_ERR_NO_CONTROLLER; }
BOOL WPADCanSendStreamData(s32 index) { InputAccess access; channel(index); return FALSE; }
s32 WPADSendStreamData(s32 index, void*, u16) { InputAccess access; return connected(channel(index)) ? WPAD_ERR_NOPERM : WPAD_ERR_NO_CONTROLLER; }
// No Remote accepts stream data, so the game never reaches its speaker encoder.
s32 WENCGetEncodeData(WENCInfo*, u32, const s16*, s32, u8*) { throw std::logic_error("Wii Remote speaker encoding requires stream data"); }
s32 PetariKPADRead(s32, KPADStatus[], u32);
s32 KPADRead(s32 index, KPADStatus output[], u32 capacity) {
    InputAccess access;
    channel(index);
    if (!output || !capacity) return 0;
    if (owner().thread == std::this_thread::get_id()) galaxy::platform::pump_native_input();
    return PetariKPADRead(index, output, std::min<u32>(capacity, 120));
}
}
