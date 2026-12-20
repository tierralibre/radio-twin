#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of scope_check.py can fail: plants one defect at a time in the twin's stations on the air
(the RF chip model's extra carriers, the option and the action that set them, what the report says of them), builds
that twin, and requires a check to report it.

The defects in the firmware's own band scope are planted by its host tests' runner (loop/fw_scope_mutants.py): the
firmware is not rebuilt here.

Usage: scope_mutate.py [--fw IMAGE.bin] [--rf ../ours] [--only TEXT] [--slice A:B --port N --work NAME]

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
RF, HOST, BOARD = "src/chips/fd6818.c", "src/host/twin_dm32.c", "src/board/dm32.c"
HEARD = "if (c->station[i].hz != 0 && in_channel(f, c->station[i].hz) && (best < 0 || c->station[i].dbm > level)) {"
MUTANTS = [
    # what the receiver hears
    ("a station is heard on every frequency", RF, HEARD, "if (c->station[i].hz != 0 && (best < 0 || c->station[i].dbm > level)) {"),
    ("a station is heard a step away", RF, "return (f > hz ? f - hz : hz - f) <= FD6818_CHANNEL_HZ;",
     "return (f > hz ? f - hz : hz - f) <= 3 * FD6818_CHANNEL_HZ;"),
    ("a station is heard only on its exact frequency", RF, "return (f > hz ? f - hz : hz - f) <= FD6818_CHANNEL_HZ;",
     "return f == hz;"),
    ("of two stations in a channel the weaker is read", RF, HEARD,
     "if (c->station[i].hz != 0 && in_channel(f, c->station[i].hz) && (best < 0 || c->station[i].dbm < level)) {"),
    ("of two stations in a channel the first is read", RF, HEARD,
     "if (c->station[i].hz != 0 && in_channel(f, c->station[i].hz) && best < 0) {"),
    ("no station is heard", RF, HEARD, "if (false) {"),
    ("the last station of the list is not heard", RF, "for (unsigned i = 0; i < FD6818_STATIONS; i++) {\n\t\tif (c->station[i].hz != 0 && in_channel",
     "for (unsigned i = 0; i + 10 < FD6818_STATIONS; i++) {\n\t\tif (c->station[i].hz != 0 && in_channel"),
    ("the carrier with sound is not heard where a station is on the air", RF, "\tif (c->air_on && in_channel(f, c->air_hz)) {\n\t\tbest = 0;",
     "\tif (c->air_on && in_channel(f, c->air_hz) && c->station[0].hz == 0) {\n\t\tbest = 0;"),
    ("a station's level reads 6 dB low", RF, "\t\t\tlevel = c->station[i].dbm;", "\t\t\tlevel = c->station[i].dbm - 6;"),
    ("a station reads as the carrier's level", RF, "\tif (best >= 0 && dbm)\n\t\t*dbm = level;", "\tif (best >= 0 && dbm)\n\t\t*dbm = c->air_on ? c->air_dbm : level;"),
    ("an empty channel reads 10 dB up", RF, "#define RSSI_EMPTY 70 ", "#define RSSI_EMPTY 90 "),
    ("the strength register does not follow the stations", RF,
     "int v = fd6818_heard(c, now, &level) >= 0 ? 2 * (level + 160) : RSSI_EMPTY;",
     "int v = c->air_on && fd6818_heard(c, now, &level) == 0 ? 2 * (level + 160) : RSSI_EMPTY;"),
    ("a station has the carrier's sound", RF, "\t\tif (which != 0)\n\t\t\tmodulation = 0;    // a carrier without sound\n", ""),
    # the list
    ("a chip reset loses the stations", BOARD, "\tmemcpy(b->rf.station, rf.station, sizeof b->rf.station);\n", ""),
    ("a shorter list leaves the old stations after it", HOST, "\t\tfd6818_station(&b->rf, i, i < n ? hz[i] : 0, i < n ? dbm[i] : 0);",
     "\t\tif (i < n)\n\t\t\tfd6818_station(&b->rf, i, hz[i], dbm[i]);"),
    ("the option --stations is not taken", HOST, "if (stations_spec && !stations_set(&b, stations_spec))", "if (stations_spec && false)"),
    ("the action takes only the first station", HOST, "\t\t\tif (*end != ',')\n\t\t\t\treturn false;\n\t\t\tp = end + 1;",
     "\t\t\tif (*end != ',')\n\t\t\t\treturn false;\n\t\t\tbreak;"),
    ("the action drops a station's sign", HOST, "\t\t\tdbm[n++] = (int)level;", "\t\t\tdbm[n++] = (int)(level < 0 ? -level : level);"),
    ("the action takes kHz for Hz", HOST, "\t\t\thz[n] = (uint32_t)f;", "\t\t\thz[n] = (uint32_t)f / 1000u * 1000u + 1000u;"),
    ("the stations action does nothing", HOST, "\tif (n == 8 && !memcmp(action, \"stations\", 8))\n\t\treturn stations_set(b, arg);",
     "\tif (n == 8 && !memcmp(action, \"stations\", 8))\n\t\treturn true;"),
    # the report
    ("the report calls a station the carrier", HOST, 'heard < 0 ? "none" : heard == 0 ? "carrier" : "station", heard < 0 ? 0 : heard_dbm);',
     'heard < 0 ? "none" : "carrier", heard < 0 ? 0 : heard_dbm);'),
    ("the report calls the carrier a station", HOST, 'heard < 0 ? "none" : heard == 0 ? "carrier" : "station", heard < 0 ? 0 : heard_dbm);',
     'heard < 0 ? "none" : "station", heard < 0 ? 0 : heard_dbm);'),
    ("the report lists no stations", HOST, "\t\tif (b->rf.station[i].hz != 0)\n\t\t\tfprintf(f, \"%s{ \\\"hz\\\": %u, \\\"dbm\\\": %d }\"",
     "\t\tif (b->rf.station[i].hz != 0 && false)\n\t\t\tfprintf(f, \"%s{ \\\"hz\\\": %u, \\\"dbm\\\": %d }\""),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", default=os.path.join(ROOT, "..", "ours", "build", "dm32", "rfoundry_dm32.bin"))
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "ours"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--slice", default=":", help="A:B, only the defects from number A up to B (to run parts side by side)")
    ap.add_argument("--port", default="7820", help="the first of the two ports the check uses")
    ap.add_argument("--work", default="scope", help="the name of the build folder under build/mut")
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
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "scope_check.py"), "--fw", args.fw, "--rf", args.rf,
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
