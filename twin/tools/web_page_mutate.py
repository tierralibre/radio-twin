#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that web_page_check.py can fail: plants one defect at a time in a copy of the built page (../web/dist) and
requires the check to report it.

    web_page_mutate.py --fw IMAGE.bin [--dist DIR] [--only TEXT] [--jobs N] [--port N]

The defects are in what only the page has: its script (app.js), the worker that runs the twin (worker.js) and the
headers the folder asks its server for (_headers). Defects in the twin the page runs are web_mutate.py's.

  --jobs N   so many copies of the check at once, each with its own ports (default 1). The check times the radio's
             clock against the wall's: on a busy computer keep this low.

For each defect the runner prints every check that failed, so that a reader can see the defect was caught by the
check written for that kind of defect and not by chance. Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WEB = os.path.join(os.path.dirname(ROOT), "web")
APP, WORKER, HEADERS = "app.js", "worker.js", "_headers"
MUTANTS = [
    ("Esc on the keyboard works the Menu key", APP, 'Escape: "red"', 'Escape: "green"'),
    ("a key that was pressed is never let go", APP, '\tact("release=" + name);', ""),
    ("the display is drawn one pixel to the side", WORKER, "M.HEAPU8.slice(p, p + 240 * 320 * 4)", "M.HEAPU8.slice(p + 4, p + 4 + 240 * 320 * 4)"),
    ("the page names a loaded firmware file but runs the built-in one", APP, "fw: n === PROGMEM ? null : buffer,", "fw: n === PROGMEM ? null : builtin,"),
    ("the page sends a loaded file to its server", APP, "\tconst buffer = await file.arrayBuffer();\n",
     '\tconst buffer = await file.arrayBuffer();\n\tfetch("upload", { method: "POST", body: buffer }).catch(() => {});\n'),
    ("the page asks another site for a file", APP, "\tairButton();\n\tboot();", '\tairButton();\n\tboot();\n\tfetch("https://other.invalid/count").catch(() => {});'),
    ("the security policy is left out of the headers", HEADERS, "  Content-Security-Policy: ", "  X-Not-The-Policy: "),
    ("the security policy lets the page fetch from anywhere", HEADERS, "connect-src 'self'", "connect-src *"),
    ("the worker passes any action on to the twin", WORKER, '&& ALLOWED.some((p) => p.test(a));', ';'),
    ("the worker posts no sound while the page listens", WORKER, "if (n && listening) {", "if (n && !listening) {"),
    ("the sound is never queued on the audio output", APP, "\tsrc.start(playAt);\n\tplayAt += pcm.length / RATE;\n", "\tsrc.start(playAt);\n"),
    ("the power knob cannot switch the radio off", APP, 'act("knob=" + (state && state.power.knob === "on" ? "off" : "on"))', 'act("knob=on")'),
    ("the signal is put a thousand times too low in frequency", APP, "Math.round(mhz * 1e6)", "Math.round(mhz * 1e3)"),
    ("the radio's clock runs half again as fast as the wall's", WORKER, "let owed = now - base - M._tw_ms();", "let owed = (now - base) * 1.5 - M._tw_ms();"),
    ("Restart does not restart the radio", APP, '$("fw-restart").addEventListener("click", boot);', '$("fw-restart").addEventListener("click", describe);'),
    ("the choice of RF section is not passed on", APP, 'rf: $("rf").value,', 'rf: "newer",'),
    ("a program memory is started without the boot ROM", WORKER, "m.rom ? 1 : 0]", "0]"),
    ("the saved copy is the page's stand-in, not the radio's memory", APP, "new Blob([m.flash],", "new Blob([standin],"),
    ("a loaded data memory is named but not used", APP, "data = { name: file.name, bytes: buffer };", "data = { name: file.name, bytes: standin.buffer };"),
    ("Forget this data memory forgets nothing", APP, "\tdata = null;\n", ""),
    ("the invented calibration is put at the wrong place", APP, "standin.set(page, start.calibration_page_at);", "standin.set(page, 0);"),
    ("a file of any size is taken as firmware", APP, "if (n !== DATA && n !== PROGMEM && !(n >= 4096 && n <= APP_MAX)) {", "if (n < 0) {"),
]


def plant(dist, work, path, old, new):
    shutil.rmtree(work, ignore_errors=True)
    shutil.copytree(dist, work)
    f = os.path.join(work, path)
    text = open(f).read()
    if text.count(old) != 1:
        raise ValueError("%s holds the text to change %d times, not once: %r" % (path, text.count(old), old[:50]))
    with open(f, "w") as out:
        out.write(text.replace(old, new))
    return work


def one(args, slot, mutant):
    name, path, old, new = mutant
    work = os.path.join(ROOT, "build", "mut", "page%d" % slot)
    try:
        dist = plant(args.dist, work, path, old, new)
    except ValueError as e:
        return "BROKEN", name, str(e)
    env = dict(os.environ)
    try:
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "web_page_check.py"), "--fw", args.fw, "--dist", dist,
                            "--port", str(args.port + 10 * slot), "--work", os.path.join(ROOT, "build", "mut", "page%d_work" % slot)],
                           capture_output=True, text=True, timeout=1200, env=env)
        code, text = r.returncode, r.stdout + r.stderr
    except subprocess.TimeoutExpired as e:
        code, text = -1, "the check did not end: %s" % ((e.stdout or b"").decode(errors="replace")[-200:])
    shutil.rmtree(work, ignore_errors=True)
    fails = [line[6:].split("  [")[0][:110] for line in text.split("\n") if line.startswith("FAIL")]
    oks = sum(1 for line in text.split("\n") if line.startswith("ok  "))
    if code == 1 and fails:
        return "caught", name, "%d of %d checks failed:\n          %s" % (len(fails), len(fails) + oks, "\n          ".join(fails))
    if code == 0:
        return "MISSED", name, ""
    return "BROKEN", name, "the check could not run: %s" % text.strip()[-240:]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--dist", default=os.path.join(WEB, "dist"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--port", type=int, default=7920, help="the first port; each job takes ten from there")
    args = ap.parse_args()
    todo = [m for m in MUTANTS if not args.only or args.only in m[0]]
    missed = broken = 0
    free = list(range(args.jobs))

    def run(mutant):
        slot = free.pop()
        try:
            return one(args, slot, mutant)
        finally:
            free.append(slot)

    with ThreadPoolExecutor(args.jobs) as pool:
        for verdict, name, detail in pool.map(run, todo):
            print("%s  %s%s" % (verdict, name, ": " + detail if detail else ""), flush=True)
            missed += verdict == "MISSED"
            broken += verdict == "BROKEN"
    print("\nplanted: %d   missed: %d   broken entries: %d" % (len(todo), missed, broken))
    return 1 if missed or broken else 0


if __name__ == "__main__":
    sys.exit(main())
