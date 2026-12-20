#include "platform/sdl_input.hpp"
#include "platform/cutscene_skip.hpp"
#include "platform/native_system.hpp"
#include "platform/overlay.hpp"
#include "platform/second_screen_status.hpp"
#include "starlet/host/controllers.hpp"
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace galaxy::platform {
namespace {
using starlet::host::Input;
// An axial dead zone of 8000, rescaled to 1 at 32768; the Nunchuk range is applied below.
constexpr starlet::host::StickResponse stick_response{starlet::host::StickResponse::Shape::axial, 8000, true, 32768.f, false, 71};
bool button(const starlet::host::Gamepad& pad, Input input) { return (pad.buttons & starlet::host::bit(input)) != 0; }
// The pause menu's Pointer Speed, 1 to 5, scales the pointer; 3 keeps the port's own speed.
constexpr float pointer_speed_scales[pointer_speed_levels]{.5f, .7f, 1.f, 1.4f, 2.f};
// Handhelds print the Nintendo layout: A on the right, B below, X above and Y on the left, so each
// printed label reads the button in its place.
constexpr Input labelled_a = Input::east, labelled_b = Input::south, labelled_x = Input::north, labelled_y = Input::west;
// A face-button press stands in for shaking the Remote. The game reads a swing
// when the acceleration moves at least 1 g from its value 100 ms earlier, so a
// press steps 1.5 g sideways, holds past that window, then eases back too slowly
// to read as a second swing. Presses alternate direction, so one made during the
// ease-back still steps by more than 1 g.
class Shake {
public:
    void press(std::uint64_t time) { previous_ = current_; current_ = {time, -current_.sign, true}; }
    // In g, at any sample time up to the latest observation.
    float acceleration(std::uint64_t time) const { return (time >= current_.start ? current_ : previous_).at(time); }
private:
    struct Gesture {
        std::uint64_t start = 0;
        float sign = -1;
        bool active = false;
        float at(std::uint64_t time) const {
            constexpr std::uint64_t hold = 100000000, ease = 190000000;
            if (!active || time < start) return 0;
            const auto elapsed = time - start;
            if (elapsed < hold) return sign * 1.5f;
            if (elapsed >= hold + ease) return 0;
            return sign * 1.5f * (1 - float(elapsed - hold) / float(ease));
        }
    };
    Gesture current_, previous_;
};
}
struct SdlInput::Impl {
    starlet::host::Controllers controllers;
    starlet::host::Gamepad pad;
    unsigned sticks, usable_sticks;
    std::uint64_t previous = 0;
    bool clock_started = false;
    float pointer_x = 0, pointer_y = 0, sensor_height = 0;
    Shake shake;
    ControlMap controls;
    bool spin_held = false, swap_left;
    std::uint64_t home_until = 0;
    // Second-screen touch.
    std::uint32_t touch_downs = 0, touch_taps = 0;
    bool touch_press_pending = false, touch_a_held = false;
    std::uint64_t touch_a_until = 0, touch_b_until = 0;
    WPADFSStatus cached{};
    Impl(unsigned analog_sticks, const ControlMap& map, bool swap_l)
        : controllers(1, [](const char* line) { std::printf("%s\n", line); }), sticks(analog_sticks),
          usable_sticks(analog_sticks), controls(map), swap_left(swap_l) {
        cached.dev=WPAD_DEV_NOT_FOUND;cached.err=WPAD_ERR_NO_CONTROLLER;
    }
    void update() {
        SDL_PumpEvents();
        controllers.update();
        pad = controllers.state(0);
        // PortMaster declares the handheld's sticks; a stick the mapping leaves unbound is absent.
        if (pad.connected) usable_sticks = std::min(sticks, !pad.left_stick_bound ? 0u : pad.right_stick_bound ? 2u : 1u);
    }
};
SdlInput::SdlInput(unsigned analog_sticks, const ControlMap& controls, bool swap_left)
    : impl_(std::make_unique<Impl>(analog_sticks, controls, swap_left)) {
    impl_->update();
}
SdlInput::~SdlInput() = default;
unsigned SdlInput::analog_sticks() const { return impl_->usable_sticks; }
void SdlInput::pointer_sensor_height(unsigned channel, float height) {
    if (channel != 0) return;
    if (!std::isfinite(height) || std::abs(height) >= .75f)
        throw std::invalid_argument("invalid SDL virtual sensor-bar height");
    impl_->sensor_height = height;
}
void SdlInput::poll(std::uint64_t time) {
    auto& raw = impl_->cached;
    raw = {}; raw.dev = WPAD_DEV_NOT_FOUND; raw.err = WPAD_ERR_NO_CONTROLLER;
    auto& state = *impl_; state.update();
#ifdef PORT_HAS_OVERLAY
    // The overlay owns Guide. While its menu is open or draining held buttons the game reads
    // neutral input; the menu's HOME action presses HOME for the game once the menu has closed.
    constexpr std::uint64_t home_hold = 100000000;
    const bool captured = overlay::captured();
    if (captured) { const bool connected = state.pad.connected; state.pad = {}; state.pad.connected = connected; }
    state.pad.buttons &= ~starlet::host::bit(Input::guide);
    if (!captured && overlay::take_home_request()) state.home_until = time + home_hold;
    if (time < state.home_until) state.pad.buttons |= starlet::host::bit(Input::guide);
#endif
    if (state.clock_started && time < state.previous) throw std::invalid_argument("SDL input time moved backwards");
    const float elapsed = state.clock_started ? std::min(0.05f, float(time - state.previous) / 1.e9f) : 0;
    state.previous = time; state.clock_started = true;
    if (!state.pad.connected) { state.spin_held = false; set_cutscene_skip_held(false); return; }
    raw.dev = WPAD_DEV_FREESTYLE; raw.err = WPAD_ERR_NONE; raw.accZ = raw.fsAccZ = 100;
    const auto& pad = state.pad;
    bool left_trigger = pad.left_trigger > 16000;
    bool left_shoulder = button(pad, Input::left_shoulder);
    if (state.swap_left) std::swap(left_trigger, left_shoulder);
    const bool right_trigger = pad.right_trigger > 16000;
    const auto left = starlet::host::read_stick(pad.left_x, pad.left_y, stick_response);
    const auto right = starlet::host::read_stick(pad.right_x, pad.right_y, stick_response);
    float x = left.x, y = left.y;
    const int dx = int(button(pad, Input::dpad_right)) - int(button(pad, Input::dpad_left));
    const int dy = int(button(pad, Input::dpad_up)) - int(button(pad, Input::dpad_down));
    float aim_x = right.x, aim_y = right.y;
    const unsigned sticks = state.usable_sticks;
    // Screens that stop Mario (patch 0200) aim with the left stick too, which then moves only the
    // pointer; without a right stick their D-pad aims as well.
    const bool menu = menu_pointer();
    const bool menu_dpad_aims = menu && sticks < 2;
    // Without any stick the D-pad moves Mario, and the left trigger turns it into the camera.
    const bool dpad_moves = sticks == 0 && !right_trigger && !left_trigger && !menu_dpad_aims;
    // The triggers also modify the D-pad, so their controls act only without it, and the right
    // trigger's only with a right stick.
    const bool dpad_held = dx || dy;
    const bool held[pad_button_count]{
        button(pad, labelled_a), button(pad, labelled_b), button(pad, labelled_x),
        button(pad, labelled_y), left_shoulder,
        button(pad, Input::right_shoulder), left_trigger && !dpad_held,
        right_trigger && sticks == 2 && !dpad_held};
    const auto active = [&](Action action) {
        for (unsigned b = 0; b < pad_button_count; ++b)
            if (held[b] && state.controls.uses(action, PadButton(b))) return true;
        return false;
    };
    const struct { Action action; u16 output; } controls[]{
        {Action::jump, WPAD_BUTTON_A}, {Action::star_bit, WPAD_BUTTON_B}, {Action::camera, WPAD_BUTTON_C},
        {Action::crouch, WPAD_BUTTON_Z}};
    for (const auto& control : controls) if (active(control.action)) raw.button |= control.output;
    const bool spin = active(Action::spin);
    if (spin && !state.spin_held) state.shake.press(time);
    state.spin_held = spin;
    if (button(pad, Input::start)) raw.button |= WPAD_BUTTON_PLUS;
    if (button(pad, Input::guide)) raw.button |= WPAD_BUTTON_HOME;
    if (!right_trigger && !dpad_moves) {
        const struct { Input input; u16 output; } dpad[]{
            {Input::dpad_left, WPAD_BUTTON_LEFT}, {Input::dpad_right, WPAD_BUTTON_RIGHT},
            {Input::dpad_up, WPAD_BUTTON_UP}, {Input::dpad_down, WPAD_BUTTON_DOWN}};
        for (const auto& mapping : dpad) if (button(pad, mapping.input)) raw.button |= mapping.output;
    }
    if (menu) { aim_x += x; aim_y += y; x = y = 0; }
    if ((right_trigger || menu_dpad_aims) && (dx || dy)) { aim_x = float(dx); aim_y = float(dy); }
    else if (dpad_moves && x == 0 && y == 0) { x = float(dx); y = float(dy); }
    const float aim_length = std::hypot(aim_x, aim_y);
    if (aim_length > 1) { aim_x /= aim_length; aim_y /= aim_length; }
    const float length = std::hypot(x, y);
    if (length > 1) { x /= length; y /= length; }
    raw.fsStickX = static_cast<s8>(std::lround(x * 71)); raw.fsStickY = static_cast<s8>(std::lround(y * 71));
    const float speed = (sticks > 0 && left_trigger ? .6f : 1.5f) * pointer_speed_scales[pointer_speed() - 1];
    state.pointer_x = std::clamp(state.pointer_x + aim_x * elapsed * speed, -1.f, 1.f);
    state.pointer_y = std::clamp(state.pointer_y + aim_y * elapsed * speed, -1.f, 1.f);
    // A finger on the second screen places the pointer where it touches the game screen. On pointer
    // screens the touch presses A once the pointer has rested there for touch_settle: the game's
    // buttons ignore A until the pointer has hovered them for a few frames. In play a short tap
    // fires a Star Bit. The pointer stays where the finger left it.
    constexpr std::uint64_t touch_hold = 50000000, touch_settle = 150000000;
    const auto finger = second_screen::wanted() ? second_screen::touch_state() : second_screen::Touch{};
    const bool new_touch = finger.downs != state.touch_downs;
    if (finger.down || new_touch) {
        state.pointer_x = std::clamp(2 * finger.x - 1, -1.f, 1.f);
        state.pointer_y = std::clamp(1 - 2 * finger.y, -1.f, 1.f);
    }
    if (new_touch) {
        state.touch_downs = finger.downs;
        state.touch_press_pending = menu;
        state.touch_a_held = false;
        state.touch_a_until = time + touch_settle;
    } else if (state.touch_press_pending && time >= state.touch_a_until) {
        state.touch_press_pending = false;
        state.touch_a_held = true;
        state.touch_a_until = time + touch_hold;
    }
    if (state.touch_a_held && !finger.down && time >= state.touch_a_until) state.touch_a_held = false;
    if (finger.taps != state.touch_taps) {
        state.touch_taps = finger.taps;
        if (!menu) state.touch_b_until = time + touch_hold;
    }
    if (state.touch_a_held) raw.button |= WPAD_BUTTON_A;
    if (time < state.touch_b_until) raw.button |= WPAD_BUTTON_B;
    // Select recentres the pointer; held during a cutscene it fast-forwards or skips it.
    const bool select = button(pad, Input::back);
    if (select) state.pointer_x = state.pointer_y = 0;
    set_cutscene_skip_held(select);
    // Invert KPAD's 1024x768 DPD normalization and calibrated screen scaling.
    const float sensor_per_screen = 512.f * (.75f - std::abs(state.sensor_height)) / 1.25f;
    const auto center_x = static_cast<s16>(std::lround(511.5f - state.pointer_x * sensor_per_screen));
    const auto center_y = static_cast<s16>(std::lround(383.5f - 512.f * state.sensor_height + state.pointer_y * sensor_per_screen));
    raw.obj[0] = {static_cast<s16>(center_x - 102), center_y, 10, 0};
    raw.obj[1] = {static_cast<s16>(center_x + 102), center_y, 10, 1};
}
WPADFSStatus SdlInput::sample(unsigned channel, std::uint64_t time) {
    if (channel != 0) { WPADFSStatus absent{};absent.dev=WPAD_DEV_NOT_FOUND;absent.err=WPAD_ERR_NO_CONTROLLER;return absent; }
    if (impl_->clock_started && time > impl_->previous)
        throw std::invalid_argument("SDL input sample requested before observation");
    auto status = impl_->cached;
    // 100 raw units per g, as WPADGetAccGravityUnit reports.
    if (status.dev == WPAD_DEV_FREESTYLE) status.accX = static_cast<s16>(std::lround(impl_->shake.acceleration(time) * 100));
    return status;
}
}
