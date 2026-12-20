#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of rx_check.py can fail: plants one defect at a time in the twin's FM receiver (the RF
chip's level and noise readings, its tone detector and audio output, the speaker's path), builds that twin, and
requires a check to report it.

Usage: rx_mutate.py --fw IMAGE.bin --rf ../radiofoundry [--only TEXT] [--slice A:B --port N --work NAME]

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
RF, BOARD = "src/chips/fd6818.c", "src/board/dm32.c"
MUTANTS = [
    ("the level register reads half the level", RF, "? 2 * (level + 160) : RSSI_EMPTY;", "? (level + 160) : RSSI_EMPTY;"),
    ("an empty channel reads -100 dBm", RF, "#define RSSI_EMPTY 70 ", "#define RSSI_EMPTY 120 "),
    ("the noise reading at 12 dB SINAD is 3 counts high", RF, "{ 12, 460 },\n", "{ 12, 490 },\n"),
    ("the noise reading does not fall with the signal", RF, "return v < 10 * NOISE_FLOOR ? 10 * NOISE_FLOOR : v;",
     "return 665 + 0 * v;"),
    ("single noise readings do not scatter", RF, "return (int)((c->lfsr_rd & 0xFFFu) % (n + 1));",
     "return (int)(n / 2 + 0 * c->lfsr_rd);"),
    ("single noise readings scatter by 9 counts", RF, "s1 = heard ? 5 : 7, s2 = heard ? 5 : 6,", "s1 = heard ? 9 : 7, s2 = heard ? 9 : 6,"),
    ("a strong carrier reads 2, not 8", RF, "#define NOISE_FLOOR 8 ", "#define NOISE_FLOOR 2 "),
    ("the chip never says it uses its weak-signal filter", RF, "\t\t\tv |= 0x0080;", "\t\t\tv |= 0x0000;"),
    ("a carrier on any frequency is heard", RF,
     "return (f > hz ? f - hz : hz - f) <= FD6818_CHANNEL_HZ;", "return f != 0;"),
    ("the audio output carries no modulation", RF, "v = modulation / 2 + hiss * (k > 4096 ? 4096 : k) / 4096;",
     "v = hiss * (k > 4096 ? 4096 : k) / 4096;"),
    ("the noise in the audio does not fall with the signal", RF, "v = modulation / 2 + hiss * (k > 4096 ? 4096 : k) / 4096;",
     "v = modulation / 2 + hiss + 0 * k;"),
    ("the noise in the audio is 6 dB too strong", RF, "v = modulation / 2 + hiss * (k > 4096 ? 4096 : k) / 4096;",
     "v = modulation / 2 + hiss * (k > 2048 ? 4096 : 2 * k) / 4096;"),
    ("an empty channel gives no hiss", RF, "\t} else {\n\t\tv = hiss;\n\t}", "\t} else {\n\t\tv = 0 * hiss;\n\t}"),
    ("any CTCSS tone is found", RF, "return off <= ((c->reg[REG_CSS_TH] >> 6) & 0x3Fu) * 100u;", "return off + 1 > 0;"),
    ("no CTCSS tone is ever found", RF, "return off <= ((c->reg[REG_CSS_TH] >> 6) & 0x3Fu) * 100u;", "return off + 1 == 0;"),
    ("a CTCSS tone is found ten times too far off", RF, "& 0x3Fu) * 100u;", "& 0x3Fu) * 1000u;"),
    ("the tone word's scale is 1 % off", RF, "uint32_t want = (uint32_t)(((uint64_t)(c->tone_word & 0x1FFF) * 100000000u) / 2064888u);",
     "uint32_t want = (uint32_t)(((uint64_t)(c->tone_word & 0x1FFF) * 100000000u) / 2044444u);"),
    ("the speaker does not get the RF chip's audio", BOARD, "int32_t in = dm32_speaker_from_rf(b) ? af : line_out;",
     "int32_t in = dm32_speaker_from_rf(b) ? 0 * af : line_out;"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--slice", default=":", help="A:B, only the defects from number A up to B (to run two parts side by side)")
    ap.add_argument("--port", default="7710", help="the first of the four ports the check uses")
    ap.add_argument("--work", default="rx", help="the name of the build folder under build/mut")
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", args.work)
    first, last = (int(x) if x else None for x in args.slice.split(":"))
    todo = [m for m in MUTANTS if not args.only or args.only in m[0]][first:last]
    missed = broken = 0
    for name, path, old, new in todo:
        try:
            exe = mutant.build(work, path, old, new)
        except ValueError as e:
            print("BROKEN  %s: %s" % (name, e), flush=True)
            broken += 1
            continue
        try:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "rx_check.py"), "--fw", args.fw, "--rf", args.rf,
                                "--port", args.port], capture_output=True, text=True, timeout=900,
                               env=dict(os.environ, TWIN_DM32=exe))
            code, text = r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired as e:
            code, text = -1, "the check did not end: %s" % ((e.stdout or b"").decode(errors="replace")[-200:])
        fails = [line[6:120] for line in text.split("\n") if line.startswith("FAIL")]
        oks = sum(1 for line in text.split("\n") if line.startswith("ok  "))
        if code == 1 and fails:
            print("caught  %s: %d of %d checks failed, first: %s" % (name, len(fails), len(fails) + oks, fails[0]), flush=True)
        elif code == 0:
            print("MISSED  %s" % name, flush=True)
            missed += 1
        else:
            print("BROKEN  %s: the check could not run: %s" % (name, text.strip()[-240:]), flush=True)
            broken += 1
    print("\nplanted: %d   missed: %d   broken entries: %d" % (len(todo), missed, broken))
    return 1 if missed or broken else 0


if __name__ == "__main__":
    sys.exit(main())
