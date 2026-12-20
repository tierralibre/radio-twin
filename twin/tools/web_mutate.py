#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that web_check.py can fail: plants one defect at a time in the twin a web page runs, builds that one to
WebAssembly (twin-dm32 stays as it is), and requires the check to report it.

    web_mutate.py --fw IMAGE.bin [--only TEXT]

The defects are of the kinds that could set the page's twin apart from twin-dm32: in what only the page's build has
(src/host/twin_web.c: how it starts the radio, steps it, and hands the display and the sound to the page), and in
the model itself as a compiler for another target might get it wrong.

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WEB = os.path.join(os.path.dirname(ROOT), "web")
HOST, CPU, SOC = "src/host/twin_web.c", "src/cpu/ck_exec.c", "src/soc/hrc7000.c"
MUTANTS = [
    ("the page's sound is the codec's line out, not the speaker", HOST, "web_pcm[web_pcm_len++] = speaker;",
     "web_pcm[web_pcm_len++] = line_out;"),
    ("the page's sound loses a sample now and then", HOST, "\taudio_sink(ctx, line_out, speaker);",
     "\tstatic unsigned made;\n\taudio_sink(ctx, line_out, speaker);\n\tif (++made % 3000 == 0)\n\t\treturn;"),
    ("the page's display has red and blue the wrong way round", HOST, "web_rgba[4 * i] = rgb[3 * i];",
     "web_rgba[4 * i] = rgb[3 * i + 2];"),
    ("the page's display is one pixel to the side", HOST, "web_rgba[4 * i + 1] = rgb[3 * i + 1];",
     "web_rgba[4 * i + 1] = rgb[3 * (i ? i - 1 : 0) + 1];"),
    ("a queued action comes a millisecond late", HOST,
     "add_event((uint64_t)(ms * (HRC_CPU_HZ / 1000.0)), action)", "add_event((uint64_t)((ms + 1) * (HRC_CPU_HZ / 1000.0)), action)"),
    ("the radio is made without its GPS module", HOST, "web.gps.fitted = true;", "web.gps.fitted = false;"),
    ("the volume knob starts at half", HOST, "web.volume = 100;", "web.volume = 50;"),
    ("an instruction is charged three cycles", HOST, "web.soc.insn_cycles = 2;", "web.soc.insn_cycles = 3;"),
    # (Not here: "a run in whole milliseconds runs a millisecond more". That is no defect: by design, in how many
    # calls a stretch of time is run changes nothing, and the check's run 16 ms a call shows as much.)
    ("a run to a time on the clock runs the last millisecond whole", HOST,
     "web_run((uint64_t)(ms * (HRC_CPU_HZ / 1000.0)), true);", "web_run((uint64_t)(ms * (HRC_CPU_HZ / 1000.0)), false);"),
    ("the boot ROM is left out when asked for", HOST, "web.soc.boot_mode = boot_rom ? HRC_BOOT_ROM : HRC_BOOT_APP;",
     "web.soc.boot_mode = boot_rom && 0 ? HRC_BOOT_ROM : HRC_BOOT_APP;"),
    ("the older RF section is fitted whatever was asked", HOST, "newer_rf ? FD6818_NEWER : FD6818_CLASSIC", "newer_rf && 0 ? FD6818_NEWER : FD6818_CLASSIC"),
    ("the newer RF section is fitted whatever was asked", HOST,
     "newer_rf ? FD6818_NEWER : FD6818_CLASSIC", "newer_rf || 1 ? FD6818_NEWER : FD6818_CLASSIC"),
    ("the CPU: mult adds", CPU, "case CK_MULT: R[rz] = R[rx] * R[ry];", "case CK_MULT: R[rz] = R[rx] + R[ry];"),
    ("the CPU: asr loses the sign", CPU, "(v >> n) | (sign << (32 - n));", "(v >> n);"),
    ("the CPU: lsl by 32 or more keeps bits", CPU, "R[rz] = n > 31 ? 0 : R[rx] << n;", "R[rz] = R[rx] << (n & 31);"),
]


def build(work, path, old, new):
    """A folder holding the page's build of the tree with `old` in `path` replaced by `new`."""
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    shutil.copytree(os.path.join(ROOT, "src"), os.path.join(work, "src"))
    shutil.copy(os.path.join(ROOT, "Makefile"), work)
    f = os.path.join(work, path)
    text = open(f).read()
    if text.count(old) != 1:
        raise ValueError("the text to change was found %d times" % text.count(old))
    open(f, "w").write(text.replace(old, new))
    out = os.path.join(work, "dist")
    shutil.copytree(os.path.join(ROOT, "tools"), os.path.join(work, "tools"), ignore=shutil.ignore_patterns("__pycache__"))
    c = subprocess.run([sys.executable, os.path.join(WEB, "build.py"), "--wasm-only", "--twin", work, "--out", out,
                        "--bench", os.path.join(work, "bench")], capture_output=True, text=True)
    if c.returncode:
        raise ValueError("does not build: %s" % (c.stdout + c.stderr).strip()[-200:])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--only", help="only the defects whose name holds this text")
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", "web")
    todo = [m for m in MUTANTS if not args.only or args.only in m[0]]
    missed = broken = 0
    for name, path, old, new in todo:
        try:
            dist = build(work, path, old, new)
        except ValueError as e:
            print("BROKEN  %s: %s" % (name, e), flush=True)
            broken += 1
            continue
        try:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "web_check.py"), "--fw", args.fw, "--dist", dist,
                                "--bench", os.path.join(work, "bench"), "--keep", os.path.join(work, "runs")],
                               capture_output=True, text=True, timeout=3600)
            code, text = r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired as e:
            code, text = -1, "the check did not end: %s" % ((e.stdout or b"").decode(errors="replace")[-200:])
        fails = [line[6:130] for line in text.split("\n") if line.startswith("FAIL")]
        oks = sum(1 for line in text.split("\n") if line.startswith("ok  "))
        if code == 1 and fails:
            print("caught  %s: %d of %d checks failed, first: %s" % (name, len(fails), len(fails) + oks, fails[0]), flush=True)
        elif code == 0:
            print("MISSED  %s" % name, flush=True)
            missed += 1
        else:
            print("BROKEN  %s: the check could not run: %s" % (name, text.strip()[-240:]), flush=True)
            broken += 1
    shutil.rmtree(work, ignore_errors=True)
    print("\nplanted: %d   missed: %d   broken entries: %d" % (len(todo), missed, broken))
    return 1 if missed or broken else 0


if __name__ == "__main__":
    sys.exit(main())
