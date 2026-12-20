# tools/triage.py: stop reasons, frames and DSP microcode read from headless output.
import importlib.util
import signal
import sys

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("triage", sys.argv[1])
triage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(triage)

BOOT = "gcrt: booting GXXE01, entry 80003100, 1000 functions\n"
WII = "gcrt: Wii title 00010000534d4e45, IOS53, NAND in /tmp/saves/nand\n"
DSP = "DSP: microcode 64d75375 (6112 bytes at 0038f340, entry 0000): Jaudio (early)\n"


def seconds(*copies):
    return "".join(f"[{n + 1}.0s] fields {60 * (n + 1)} xfb 00610880 gx 4096 bytes 300 draws {c} copies {2 * c + 7} done,"
               f" cpu 1%,"
                   f" fibers 4\n" for n, c in enumerate(copies))


cases = [
    (BOOT + DSP + seconds(10, 20, 30) + "headless: done after 3.0 s of guest time\n", 0, 3, None,
     "running", 30, "64d75375 Jaudio (early)"),
    (BOOT + seconds(10, 20) + seconds(*[20] * 10) + "headless: done after 12.0 s of guest time\n", 0, 12, None,
     "running, no new frame after 2 s", 20, "not started"),
    (BOOT + seconds(0, 0) + "headless: done after 2.0 s of guest time\n", 0, 2, None, "running, no frame", 0,
     "not started"),
    (BOOT + seconds(5) + "gcrt: fatal: call to 80123450: no recompiled function there (lr 80001234)\n", -6, 60, None,
     "unknown address 80123450 (call, lr 80001234)", 5, "not started"),
    (BOOT + "gcrt: fatal: indirect jump from 80010000 to 80020004: not a function start\n", -6, 60, None,
     "unknown address 80020004 (jump from 80010000)", 0, "not started"),
    (BOOT + "gcrt: fatal: 16-bit read of unmapped hardware address cc00a000\n", -6, 60, None,
     "unhandled register cc00a000 (16-bit read)", 0, "not started"),
    (BOOT + "gcrt: fatal: GX stream: unknown opcode 0x57 (chunk of 32 bytes, 64 bytes before)\n", -6, 60, None,
     "GX error: unknown opcode 0x57 (chunk of 32 bytes, 64 bytes before)", 0, "not started"),
    (BOOT + "gcrt: fatal: trap at 80001000 (lr 80002000 r3 00000000 r4 00000000)\n", -6, 60, None,
     "fatal: trap at 80001000 (lr 80002000 r3 00000000 r4 00000000)", 0, "not started"),
    (BOOT + seconds(1), -signal.SIGSEGV, 60, None, "crash: SIGSEGV", 1, "not started"),
    (BOOT, -signal.SIGKILL, 60, 660, "timeout: 660 s wall, guest time not finished", 0, "not started"),
    (BOOT + seconds(3) + "headless: no field for 10 s of host time after field 180\n", 2, 60, None,
     "stalled: no field for 10 s wall after field 180", 3, "not started"),
]
wii_cases = [
    (WII + BOOT + seconds(4) + "headless: done after 1.0 s of guest time\n", "Wii IOS53"),
    (BOOT + seconds(4) + "headless: done after 1.0 s of guest time\n", "GameCube"),
]
failed = 0
for log, code, secs, killed_after, stop, frames, dsp in cases:
    r = triage.classify(log, code, secs, killed_after)
    if (r["game"], r["stop"], r["frames"], r["dsp"]) != ("GXXE01", stop, frames, dsp):
        print(f"FAIL: expected {stop!r} {frames} {dsp!r}, got {r}")
        failed += 1
for log, system in wii_cases:
    if (r := triage.classify(log, 0, 1))["system"] != system:
        print(f"FAIL: expected {system!r}, got {r}")
        failed += 1
total = len(cases) + len(wii_cases)
print(f"triage: {total - failed} of {total} cases")
sys.exit(1 if failed else 0)
