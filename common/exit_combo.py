"""exit_combo.py <pid>: ends the game (SIGTERM) when FN (Menu) and Start are held together on the handheld's own
controls; exits by itself when the game does."""
import os
import select
import signal
import struct
import sys

BTN_START, BTN_FN = 311, 312   # of the H700 handhelds' driver
EV_KEY = 1
EVENT = struct.Struct("llHHi")
INPUTS = "/sys/class/input"


def text(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except OSError:
        return ""


def has_keys(event):
    """Whether the device has both buttons, from its bitmap: words of 64 bits, the highest first."""
    words = [int(w, 16) for w in text(f"{INPUTS}/{event}/device/capabilities/key").split()][::-1]
    return all(code // 64 < len(words) and words[code // 64] >> code % 64 & 1 for code in (BTN_START, BTN_FN))


def controller():
    """The built-in controls' event device. They are on the chip's own pins (bus 0x19, a "gpio-keys" device), which no
    controller of another player is."""
    found = []
    for event in sorted((n for n in os.listdir(INPUTS) if n.startswith("event")), key=lambda n: int(n[5:])):
        if not has_keys(event):
            continue
        place = os.path.realpath(f"{INPUTS}/{event}/device")
        if "gpio" in place or text(f"{INPUTS}/{event}/device/id/bustype") == "0019":
            return f"/dev/input/{event}"
        if "/usb" not in place and "bluetooth" not in place and "/virtual/" not in place:
            found.append(f"/dev/input/{event}")
    return found[0] if found else None


def main():
    pid = int(sys.argv[1])
    path = controller()
    if path is None:
        print("exit_combo: no built-in controls found, FN + Start will not quit the game")
        return
    fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
    held = set()
    while True:
        try:
            os.kill(pid, 0)
        except OSError:
            return
        ready, _, _ = select.select([fd], [], [], 1.0)
        if not ready:
            continue
        try:
            data = os.read(fd, EVENT.size * 64)
        except BlockingIOError:
            continue
        for i in range(0, len(data) - EVENT.size + 1, EVENT.size):
            _, _, kind, code, value = EVENT.unpack_from(data, i)
            if kind != EV_KEY:
                continue
            (held.add if value else held.discard)(code)
            if BTN_FN in held and BTN_START in held:
                os.kill(pid, signal.SIGTERM)
                return


main()
