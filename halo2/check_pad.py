#!/usr/bin/env python3
"""Verify the ordered, neutral-separated controller sequence documented here."""
import sys

NAMES = ("A B X Y Black White LT RT Up Down Left Right Start Back LS RS "
         "LX+ LX- LY- LY+ RX+ RX- RY- RY+").split()


def decode(row):
    if len(row) != 13:
        raise ValueError("expected buttons, eight analog values, and four axes")
    buttons, analog, sticks = row[0], row[1:9], row[9:]
    active = [NAMES[i] for i, v in enumerate(analog) if v == 255]
    active += [NAMES[8+i] for i in range(8) if buttons & (1 << i)]
    if any(v not in (0, 255) for v in analog) or not 0 <= buttons <= 255:
        raise ValueError("unexpected button value")
    for i, v in enumerate(sticks):
        if abs(v) <= 8:
            continue
        if not (-32768 <= v <= 32767) or abs(v) < 32760:
            raise ValueError("axis failed to reach its endpoint")
        active.append(("LX", "LY", "RX", "RY")[i] + ("+" if v > 0 else "-"))
    if len(active) > 1:
        raise ValueError(f"multiple active controls {active}")
    return active[0] if active else None


def verify(lines):
    seq = []
    was_idle = False
    ended = False
    ready = False
    for line in lines:
        if line.strip() == "Ready pad=18 state=24 feedback=70":
            if ready or ended:
                raise ValueError("duplicate session")
            ready = True
        if line.strip() == "Closed":
            if not ready or ended:
                raise ValueError("unexpected session close")
            ended = True
        if not line.startswith("pad "):
            continue
        if not ready or ended:
            raise ValueError("input outside the open session")
        name = decode(list(map(int, line.split()[1:])))
        if name is None:
            was_idle = True
            continue
        # The physical driver may re-center an axis between injected events.
        if not seq or seq[-1] != name:
            if not was_idle:
                raise ValueError("missing neutral state before " + name)
            seq.append(name)
        was_idle = False
    if not (ready and ended and was_idle and seq == NAMES):
        raise ValueError(f"incomplete or misordered input session {seq}")
    return seq


if __name__ == "__main__":
    print("Verified", *verify(sys.stdin))
