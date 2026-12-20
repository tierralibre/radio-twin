#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of panel_check.py can fail: plants one defect at a time in a copy of the panel's server
(tools/panel.py) or of its page (panel/index.html), and requires a check to report it.

Usage: panel_mutate.py --fw IMAGE.bin [--only TEXT] [--slice A:B --port N --work NAME]

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SERVER, PAGE = "tools/panel.py", "panel/index.html"
MUTANTS = [
    ("the server passes on any action", SERVER, "return isinstance(action, str) and any(p.fullmatch(action) for p in ALLOWED)",
     "return isinstance(action, str)"),
    ("the server answers requests under another site's name", SERVER, 'return self.headers.get("Host", "") in names', "return True"),
    ("a name given with --also-as is not answered", SERVER, ' | set(args.also_as)\n', "\n"),
    ("a name given with --also-as is answered at any port", SERVER, 'return self.headers.get("Host", "") in names',
     'return self.headers.get("Host", "").split(":")[0] in {n.split(":")[0] for n in names}'),
    ("a change needs no header of the page's", SERVER, 'if not self.ours() or self.headers.get("X-Twin-Panel") != "1":', "if not self.ours():"),
    ("the sound served starts 100 samples early", SERVER, "f.seek(44 + 2 * (start - first))", "f.seek(44 + 2 * max(0, start - first - 100))"),
    ("the server always says the light is off", SERVER, '"led": r["leds"]["now"],', '"led": "off",'),
    ("a drawn key is never let go", PAGE, 'act("release=" + name);', "void name;"),
    ("the page names no frequency for what is sent", PAGE, 'tx.on_air ? mhz(tx.hz) + " through its "', 'tx.on_air ? mhz(0) + " through its "'),
    ("the page keeps saying nothing was sent yet", PAGE, 'tx.keyups ? "nothing now. "', 'tx.keyups < 0 ? "nothing now. "'),
    ("the page is silent about what a transmitter must never do", PAGE, "const bad = t.exceptions || t.unmapped || never.length;",
     "const bad = t.exceptions || t.unmapped;"),
    ("the server passes no drive", SERVER, '"drive": r["tx"]["drive"],', '"drive": 0,'),
    ("PTT is a short tap, not a hold", PAGE, 'act("press=" + name);', 'act((name === "ptt" ? "tap=" : "press=") + name);'),
    ("the display is drawn once and never again", PAGE, "if (on && (s.display.frame !== frame || now - lastShot > 2000))", "if (on && frame < 0)"),
    ("the space bar is not PTT", PAGE, 'Enter: "green", Escape: "red", " ": "ptt",', 'Enter: "green", Escape: "red",'),
    ("Esc is the Menu key", PAGE, 'Enter: "green", Escape: "red",', 'Enter: "green", Escape: "green",'),
    ("digits on the keyboard do nothing", PAGE, "const name = /^[0-9]$/.test(e.key) ? e.key : KEYBOARD[e.key];\n\tif (!name) return;",
     "const name = KEYBOARD[e.key];\n\tif (!name) return;"),
    ("the carrier goes to 446 MHz whatever the field says", PAGE, 'let spec = Math.round(mhz * 1e6) + "," + $("air-dbm").value;',
     'let spec = "446000000," + $("air-dbm").value;'),
    ("a moved level slider is not sent", PAGE, '["air-mhz", "air-dbm", "air-sound", "air-ctcss"].forEach(', '["air-mhz", "air-sound", "air-ctcss"].forEach('),
    ("the light shows red for green and green for red", PAGE, '$("led").dataset.now = s.led;',
     '$("led").dataset.now = s.led === "green" ? "red" : s.led === "red" ? "green" : s.led;'),
    ("listening pulls no sound", PAGE, "if (!listening || pulling) return;", "if (listening || !listening) return;"),
    ("the power knob does nothing", PAGE, '$("power").addEventListener("click", () => act("knob="', '$("power").addEventListener("click", () => String("knob="'),
    ("a frequency that is no number goes on the air", PAGE, "if (!(mhz >= 1 && mhz <= 2000)) return null;",
     'if (!(mhz >= 1 && mhz <= 2000)) return "145500000,-100";'),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--slice", default=":", help="A:B, only the defects from number A up to B (to run parts side by side)")
    ap.add_argument("--port", default="7770", help="the first of the four ports the check uses")
    ap.add_argument("--work", default="panel", help="the name of the folder under build/mut for the changed copies")
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", args.work)
    os.makedirs(work, exist_ok=True)
    first, last = (int(x) if x else None for x in args.slice.split(":"))
    todo = [m for m in MUTANTS if not args.only or args.only in m[0]][first:last]
    missed = broken = 0
    for name, path, old, new in todo:
        files = {}
        for p in (SERVER, PAGE):
            with open(os.path.join(ROOT, p)) as f:
                files[p] = f.read()
        if files[path].count(old) != 1:
            print("BROKEN  %s: its text occurs %d times in %s" % (name, files[path].count(old), path), flush=True)
            broken += 1
            continue
        files[path] = files[path].replace(old, new)
        copies = {}
        for p, text in files.items():
            copies[p] = os.path.join(work, os.path.basename(p))
            with open(copies[p], "w") as f:
                f.write(text)
        env = dict(os.environ, TWIN_ROOT=ROOT, TWIN_PANEL_PY=copies[SERVER], TWIN_PANEL_PAGE=copies[PAGE])
        try:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "panel_check.py"), "--fw", args.fw, "--port", args.port],
                               capture_output=True, text=True, timeout=300, env=env)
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
