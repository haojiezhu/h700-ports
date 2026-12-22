#!/usr/bin/env python3
"""Translate the stock CubeXX SDL mapping for the Linux Halo 2 input backend."""
import re
import sys
from pathlib import Path

NAME = "Anbernic RG CubeXX Controller"
# The CubeXX node presents three system keys before the face buttons.
# Knulli numbers them first. The port's evdev reader starts at BTN_JOYSTICK.
EXPECTED_KEYS = {1, 114, 115, *range(304, 317), 354}


def translate(line, keys):
    guid, name, fields = line.strip().split(",", 2)
    if name != NAME or not re.fullmatch("[a-fA-F0-9]{32}", guid):
        raise ValueError("expected a CubeXX controller mapping")
    if keys != EXPECTED_KEYS:
        raise ValueError("unrecognized CubeXX key layout")
    order = sorted(keys)
    evdev = sorted(keys, key=lambda code: (code < 288, code))
    bindings = []
    seen = set()
    for field in fields.split(","):
        if not field:
            continue
        action, source = field.split(":", 1)
        if re.fullmatch("b[0-9]+", source):
            i = int(source[1:])
            if i >= len(order) or order[i] not in range(304, 317):
                raise ValueError("unexpected game button index")
            source = "b" + str(evdev.index(order[i]))
            seen.add(action)
        bindings.append(action + ":" + source)
    if not {"a", "b", "x", "y", "start", "back"} <= seen:
        raise ValueError("missing face or menu buttons")
    return ",".join([guid, name, *bindings, ""])


def main():
    nodes = [p for p in Path("/sys/class/input").glob("event*/device")
             if (p / "name").read_text().strip() == NAME]
    if len(nodes) != 1:
        raise SystemExit("expected one built-in CubeXX pad")
    # Linux prints a space-separated list of native words, most significant first.
    words = (nodes[0] / "capabilities/key").read_text().split()
    bits = 0
    for word in words:
        bits = (bits << 64) | int(word, 16)
    keys = {i for i in range(bits.bit_length()) if bits & (1 << i)}
    lines = [line for line in sys.stdin if f",{NAME}," in line]
    if len(lines) != 1:
        raise SystemExit("expected just one CubeXX mapping")
    print(translate(lines[0], keys))


if __name__ == "__main__":
    main()
