#!/usr/bin/env python3
"""Runs GameCube and Wii discs headless with no symbol list or configuration and reports how far each gets.

Each disc is translated as the frontend does at first launch (gcbe, functions found in the DOL),
then run by gc-headless-gcbe in virtual time for SECONDS of guest time.

Usage: python3 -I triage.py --bin BUILD_DIR --work DIR [--seconds N] DISC...
Writes DIR/<disc>.gcbe, .log and -saves/, prints a Markdown table and saves it as DIR/triage.md.
A Wii disc must be RVZ or WIA: an encrypted ISO is refused at translation.
"""
import argparse
import os
import re
import signal
import subprocess
import sys

BOOT = re.compile(r"^gcrt: booting (\S+),")
WII = re.compile(r"^gcrt: Wii title \S+, (IOS\d+),")
STALL = re.compile(r"^headless: no field for (\d+) s of host time after field (\d+)")
FATAL = re.compile(r"^gcrt: fatal: (.*)$")
DSP = re.compile(r"^DSP: microcode ([0-9a-f]{8}) .*: (.*)$")
SECOND = re.compile(r"^\[([\d.]+)s\] fields (\d+) .* (\d+) copies \d+ done")
DONE = re.compile(r"^headless: done after")
CALL = re.compile(r"call to ([0-9a-f]{8}): no recompiled function there \(lr ([0-9a-f]{8})\)")
JUMP = re.compile(r"indirect jump from ([0-9a-f]{8}) to ([0-9a-f]{8})")
UNMAPPED = re.compile(r"(\S+ \S+) of unmapped hardware address ([0-9a-f]{8})")


def classify(log, returncode, seconds, killed_after=None):
    """Game ID, stop reason, frames, time of the last new frame and DSP microcode from a run's output.

    killed_after: wall seconds after which the run was killed, if it was."""
    game, system, fatal, done, stall, dsp = "?", "GameCube", None, False, None, []
    frames, last_frame = 0, 0.0
    for line in log.splitlines():
        if m := BOOT.match(line):
            game = m.group(1)
        elif m := WII.match(line):
            system = "Wii " + m.group(1)
        elif m := STALL.match(line):
            stall = f"stalled: no field for {m.group(1)} s wall after field {m.group(2)}"
        elif m := FATAL.match(line):
            fatal = fatal or m.group(1)
        elif m := DSP.match(line):
            dsp.append(f"{m.group(1)} {m.group(2)}")
        elif m := SECOND.match(line):
            copies = int(m.group(3))
            if copies > frames:
                frames, last_frame = copies, float(m.group(1))
        elif DONE.match(line):
            done = True
    if fatal:
        if m := CALL.search(fatal):
            stop = f"unknown address {m.group(1)} (call, lr {m.group(2)})"
        elif m := JUMP.search(fatal):
            stop = f"unknown address {m.group(2)} (jump from {m.group(1)})"
        elif m := UNMAPPED.search(fatal):
            stop = f"unhandled register {m.group(2)} ({m.group(1)})"
        elif fatal.startswith("GX stream:"):
            stop = "GX error: " + fatal[len("GX stream:"):].strip().split("\n")[0]
        else:
            stop = "fatal: " + fatal
    elif stall:
        stop = stall
    elif killed_after:
        stop = f"timeout: {killed_after:g} s wall, guest time not finished"
    elif returncode < 0:
        stop = "crash: " + signal.Signals(-returncode).name
    elif done and not frames:
        stop = "running, no frame"
    elif done and last_frame < seconds - 5:
        stop = f"running, no new frame after {last_frame:.0f} s"
    elif done:
        stop = "running"
    else:
        stop = f"exit {returncode}"
    return {"game": game, "system": system, "stop": stop, "frames": frames, "last_frame": last_frame,
            "dsp": "; ".join(dsp) or "not started"}


def slug(path):
    return re.sub(r"[^A-Za-z0-9._-]+", "-", os.path.splitext(os.path.basename(path))[0]).strip("-")


def triage(disc, args):
    name = slug(disc)
    blob = os.path.join(args.work, name + ".gcbe")
    row = {"disc": os.path.basename(disc), "game": "?", "system": "?", "functions": "-", "stop": "", "frames": 0,
           "last_frame": 0.0, "dsp": "-"}
    t = subprocess.run([os.path.join(args.bin, "gcbe"), "--disc", disc, "--virtual-time", "--out", blob],
                       capture_output=True, text=True)
    if t.returncode != 0:
        row["stop"] = "translation: " + (t.stderr.strip().splitlines() or ["failed"])[-1]
        return row
    if m := re.search(r"functions (\d+), .* invalid (\d+)", t.stdout):
        row["functions"] = m.group(1) + (f" ({m.group(2)} invalid)" if m.group(2) != "0" else "")
    saves = os.path.join(args.work, name + "-saves")
    os.makedirs(saves, exist_ok=True)
    env = dict(os.environ, GCBE_BLOB=blob, GCRT_VIRTUAL_TIME="1", GCRT_SAVES=saves)
    killed_after = None
    try:
        r = subprocess.run([os.path.join(args.bin, "gc-headless-gcbe"), disc, str(args.seconds)], cwd=args.work,
                           env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                           timeout=args.timeout)
        out, code = r.stdout, r.returncode
    except subprocess.TimeoutExpired as e:
        out = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        code, killed_after = -signal.SIGKILL, args.timeout
    with open(os.path.join(args.work, name + ".log"), "w") as f:
        f.write(t.stdout + out)
    row.update(classify(out, code, args.seconds, killed_after))
    return row


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--bin", required=True, help="build directory with gcbe and gc-headless-gcbe")
    p.add_argument("--work", required=True, help="directory for images, logs and saves")
    p.add_argument("--seconds", type=float, default=60, help="guest seconds per disc (default 60)")
    p.add_argument("--timeout", type=float, default=0, help="wall seconds per run (default 10 x seconds + 60)")
    p.add_argument("discs", nargs="+")
    args = p.parse_args()
    args.timeout = args.timeout or args.seconds * 10 + 60
    args.bin, args.work = os.path.abspath(args.bin), os.path.abspath(args.work)
    os.makedirs(args.work, exist_ok=True)
    lines = ["| Disc | Game | System | Functions | Stop | Frames | Last new frame | DSP microcode |",
             "|---|---|---|---|---|---|---|---|"]
    for disc in args.discs:
        r = triage(os.path.abspath(disc), args)
        lines.append(f"| {r['disc']} | {r['game']} | {r['system']} | {r['functions']} | {r['stop']} | {r['frames']} | "
                     f"{r['last_frame']:.0f} s | {r['dsp']} |")
        print(lines[-1], file=sys.stderr)
    table = "\n".join(lines) + "\n"
    with open(os.path.join(args.work, "triage.md"), "w") as f:
        f.write(f"Guest seconds per disc: {args.seconds:g}\n\n" + table)
    print(table, end="")


if __name__ == "__main__":
    main()
