// Input scripts (runtime/src/input.cpp): buttons, main stick and C-stick directions; a pad as a
// Wii Remote (runtime/src/wii/remote.cpp).
#include "gcrt/devices.hpp"
#include "gcrt/input.hpp"

#include <cstdio>
#include <string>

int main() {
    gcrt::InputScript script;
    std::string error;
    if (!script.parse("1:a+sleft+cup,2:cright,3:-", error)) {
        std::printf("FAIL parse: %s\n", error.c_str());
        return 1;
    }
    unsigned failures = 0;
    const auto check = [&failures](bool ok, const char* what) { if (!ok) { std::printf("FAIL %s\n", what); ++failures; } };
    gcrt::PadState p;
    script.apply(1.5, p);
    check(p.buttons == gcrt::PAD_A && p.stick_x == 28 && p.stick_y == 128 && p.cstick_x == 128 && p.cstick_y == 228,
          "buttons, stick and C-stick up");
    gcrt::PadState q;
    script.apply(2.5, q);
    check(q.buttons == 0 && q.stick_x == 128 && q.cstick_x == 228 && q.cstick_y == 128, "C-stick right alone");
    std::string bad;
    check(!script.parse("1:cnorth", bad), "unknown directions are refused");

    gcrt::PadState pad;
    pad.connected = true;
    pad.buttons = gcrt::PAD_A | gcrt::PAD_X | gcrt::PAD_START;
    pad.stick_x = 255;
    const gcrt::RemoteState up = gcrt::remote_from_pad(pad, gcrt::RemoteHold::upright);
    check(up.connected && up.buttons == (gcrt::remote::kA | gcrt::remote::kOne | gcrt::remote::kPlus | gcrt::remote::kRight) &&
              !up.shaking,
          "upright remote: A, X as 1, Start as +, stick right");
    const gcrt::RemoteState side = gcrt::remote_from_pad(pad, gcrt::RemoteHold::sideways);
    check(side.buttons == (gcrt::remote::kTwo | gcrt::remote::kPlus | gcrt::remote::kDown) && side.shaking,
          "sideways remote: A as 2, stick right as d-pad down, X shakes");
    check(!gcrt::remote_from_pad(gcrt::PadState{}, gcrt::RemoteHold::sideways).connected, "no pad, no remote");
    for (const int x : {0, 28, 78, 128, 178, 228, 255}) {
        pad.cstick_x = static_cast<std::uint8_t>(x);
        const auto tilted = gcrt::remote_from_pad(pad, gcrt::RemoteHold::sideways);
        check(tilted.tilt == (x < 28 ? -100 : x > 228 ? 100 : x - 128), "sideways remote tilt");
        check(tilted.buttons == side.buttons && tilted.shaking, "tilt leaves buttons and shake alone");
        check(gcrt::remote_from_pad(pad, gcrt::RemoteHold::upright).tilt == 0, "upright remote ignores tilt");
    }
    pad.connected = false;
    check(gcrt::remote_from_pad(pad, gcrt::RemoteHold::sideways).tilt == 0, "disconnected remote rests flat");
    if (failures) return 1;
    std::printf("input: ok\n");
    return 0;
}
