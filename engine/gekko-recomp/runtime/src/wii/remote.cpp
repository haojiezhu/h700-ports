#include "gcrt/devices.hpp"
#include "gcrt/input.hpp"

#include <algorithm>

namespace gcrt {

RemoteState remote_from_pad(const PadState& p, RemoteHold hold) {
    RemoteState r;
    r.connected = p.connected;
    if (!p.connected) return r;
    const bool up = (p.buttons & PAD_UP) || p.stick_y > 192, down = (p.buttons & PAD_DOWN) || p.stick_y < 64;
    const bool left = (p.buttons & PAD_LEFT) || p.stick_x < 64, right = (p.buttons & PAD_RIGHT) || p.stick_x > 192;
    auto map = [&](bool on, std::uint16_t button) {
        if (on) r.buttons |= button;
    };
    map(p.buttons & PAD_START, remote::kPlus);
    map(p.buttons & PAD_Z, remote::kMinus);
    if (hold == RemoteHold::sideways) {
        map(up, remote::kRight);
        map(down, remote::kLeft);
        map(left, remote::kUp);
        map(right, remote::kDown);
        map(p.buttons & PAD_A, remote::kTwo);
        map(p.buttons & (PAD_B | PAD_Y), remote::kOne);
        map(p.buttons & PAD_L, remote::kA);
        r.shaking = p.buttons & (PAD_X | PAD_R);
        // The host maps full stick travel to 100 in either direction.
        r.tilt = std::clamp(int(p.cstick_x) - 128, -100, 100);
    } else {
        map(up, remote::kUp);
        map(down, remote::kDown);
        map(left, remote::kLeft);
        map(right, remote::kRight);
        map(p.buttons & PAD_A, remote::kA);
        map(p.buttons & PAD_B, remote::kB);
        map(p.buttons & PAD_X, remote::kOne);
        map(p.buttons & PAD_Y, remote::kTwo);
        map(p.buttons & PAD_L, remote::kHome);
        r.shaking = p.buttons & PAD_R;
    }
    return r;
}

} // namespace gcrt
