#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Holds the twin a web page runs (the model built to WebAssembly, ../web/dist) against twin-dm32: the same images
and the same hands on the keys must give the same radio, cycle for cycle.

    web_check.py --fw IMAGE.bin [--dist DIR] [--bench DIR] [--cross-bin DIR] [--keep DIR]

Each run is done twice, by twin-dm32 and by Node with the page's build (../web/twin-node.mjs), and then compared:
the whole report (every counter the twin keeps: instructions executed, the program counter, each chip's reads and
writes), the screenshots taken on the way, the memories written out at the end, and the speaker's sound sample for
sample. The page's own way of running, a few milliseconds a call, is one of the runs, and so are the display and the
sound in the form the page gets them.

Fifteen seconds of firmware do not use every instruction in every way, so the CPU's own test programs (v2_run.py:
the same C built natively and for the radio's CPU, the outputs compared) are run on the page's build of the CPU as
well: the bench of tools/twin_run.c built to WebAssembly (--bench, made by ../web/build.py --bench). They need the
C-SKY compiler (--cross-bin).

Exit status 0 when every check passed, 1 when one failed, 3 when the check could not run (no Node, no build).
Environment: TWIN_DM32 names the twin binary.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WEB = os.path.join(os.path.dirname(ROOT), "web")
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
results = []

# A hand on the radio for fifteen seconds: the menu, the channel knob, digits, a signal with a tone on the frequency the
# radio starts on, a side key, PTT, the power knob off and on again, and a digit at the end for a screen with color
# in it. That last key comes between two milliseconds (an action on a whole millisecond puts the twin's stepping
# back on whole ones), so that the run's end falls inside a millisecond of the stepping and not on its edge.
HAND = [
    (1500, "air=145600000,-70,tone:1000:19660"), (2500, "tap=green"), (2900, "shot=@menu.png"), (3200.4, "tap=down"),
    (3600, "tap=down"), (3900, "tap=green"), (4300, "shot=@in.png"), (4600, "tap=red"), (4900, "tap=red"),
    (5200, "turn=2"), (5500, "tap=1"), (5700, "tap=4"), (5900, "tap=5"), (6400, "shot=@digits.png"),
    (6600, "tap=red"), (6900, "press=sk1"), (7200, "release=sk1"), (7400, "volume=40"), (7600, "press=ptt"),
    (8100, "release=ptt"), (8500, "knob=off"), (12000, "knob=on"), (14000.4, "tap=1"),
]
END = 15000


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail == "" else "  [%s]" % str(detail)[:300]), flush=True)


def png_rgb(data):
    """The pixels of a PNG as the twin writes one: 8-bit RGB, no interlace."""
    pos, idat, w, h = 8, b"", 0, 0
    while pos < len(data):
        n = int.from_bytes(data[pos:pos + 4], "big")
        kind = data[pos + 4:pos + 8]
        if kind == b"IHDR":
            w, h = int.from_bytes(data[pos + 8:pos + 12], "big"), int.from_bytes(data[pos + 12:pos + 16], "big")
        elif kind == b"IDAT":
            idat += data[pos + 8:pos + 8 + n]
        pos += 12 + n
    raw, out, prev = zlib.decompress(idat), bytearray(), bytearray(3 * w)
    for y in range(h):
        row = bytearray(raw[y * (3 * w + 1) + 1:(y + 1) * (3 * w + 1)])
        kind = raw[y * (3 * w + 1)]
        for i in range(len(row)):
            a = row[i - 3] if i >= 3 else 0
            b = prev[i]
            c = prev[i - 3] if i >= 3 else 0
            if kind == 1:
                row[i] = (row[i] + a) & 255
            elif kind == 2:
                row[i] = (row[i] + b) & 255
            elif kind == 3:
                row[i] = (row[i] + (a + b) // 2) & 255
            elif kind == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += row
        prev = row
    return bytes(out)


def events(folder):
    out = []
    for ms, action in HAND:
        out += ["--at", "%s:%s" % (ms, action.replace("@", folder + os.sep))]
    return out


def run(cmd, what):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
    if r.returncode not in (0, 1):
        print("HARNESS  %s did not run: %s" % (what, (r.stdout + r.stderr).strip()[-300:]), flush=True)
        sys.exit(3)
    return r


def report(path):
    r = json.load(open(path))
    for key in ("host_seconds", "firmware"):      # the clock on the wall, and the file's name on this side
        r.pop(key)
    wav = {k: r["audio"].pop(k) for k in ("speaker_wav", "lineout_wav")}      # recordings are per run, see below
    return r, wav


def same_file(a, b):
    return os.path.isfile(a) and os.path.isfile(b) and open(a, "rb").read() == open(b, "rb").read()


def differs(a, b, path=""):
    """The first place two reports differ, for the line a failed check prints."""
    if isinstance(a, dict) and isinstance(b, dict):
        for k in a:
            d = differs(a[k], b.get(k), path + "." + k)
            if d:
                return d
        return "" if a.keys() == b.keys() else path + ": other keys"
    return "" if a == b else "%s: %s / %s" % (path, str(a)[:80], str(b)[:80])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--dist", default=os.path.join(WEB, "dist"))
    ap.add_argument("--bench", default=os.path.join(WEB, "bench"), help="the CPU bench built to WebAssembly")
    ap.add_argument("--cross-bin", default=os.path.join(os.path.dirname(ROOT), "toolchains", "csky-elf", "bin"),
                    help="where csky-elf-gcc is")
    ap.add_argument("--keep", help="keep the runs' files in this folder")
    args = ap.parse_args()
    work = args.keep or os.path.join(ROOT, "build", "web_check")
    shutil.rmtree(work, ignore_errors=True)
    node = shutil.which("node")
    if not node or not os.path.isfile(os.path.join(args.dist, "twin.wasm")) or not os.path.isfile(TWIN):
        print("HARNESS  needs node, %s and %s (web/build.py and make build them)" % (os.path.join(args.dist, "twin.wasm"), TWIN))
        return 3
    bench = os.path.join(args.bench, "twin-run")
    if not os.path.isfile(bench) or not os.path.isfile(os.path.join(args.cross_bin, "csky-elf-gcc")):
        print("HARNESS  needs the CPU bench %s (web/build.py --bench) and csky-elf-gcc in %s" % (bench, args.cross_bin))
        return 3
    side = {}
    for name in ("native", "one_call", "as_a_page", "rom_native", "rom_page"):
        side[name] = os.path.join(work, name)
        os.makedirs(side[name])
    flash = os.path.join(work, "standin_flash.bin")
    progmem = os.path.join(work, "standin_progmem.bin")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "make_factory_flash.py"), flash], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "make_progmem.py"), "--fw", args.fw, "--out", progmem],
                   check=True, stdout=subprocess.DEVNULL)
    runner = [node, os.path.join(WEB, "twin-node.mjs"), "--dist", args.dist]

    def common(d):
        return ["--fw", args.fw, "--flash", flash, "--run-ms", str(END), "--report", os.path.join(d, "report.json"),
                "--shot", os.path.join(d, "end.png"), "--flash-out", os.path.join(d, "flash.bin")] + events(d)

    # ---- the application image, a hand on the keys ----
    d = side["native"]
    run([TWIN] + common(d) + ["--quiet", "--audio-out", os.path.join(d, "speaker.wav")], "twin-dm32")
    native, native_wav = report(os.path.join(d, "report.json"))
    check(native["instructions"] > 100e6 and not native["stopped"], "twin-dm32 ran the image to the end",
          "%s instructions, stopped %s" % (native["instructions"], native["stopped"]))
    shots = ["menu.png", "in.png", "digits.png", "end.png"]
    pictures = [open(os.path.join(d, s), "rb").read() for s in shots]
    check(len(set(pictures)) == len(shots), "the keys changed what the display shows: four different screens")
    last = png_rgb(pictures[-1])
    check(last[0::3] != last[2::3] and last[0::3] != last[1::3], "the last screen has color in it: a display with two colors swapped would show")
    check(native["audio"]["speaker"]["loud_samples"] > 1000 and native["tx"]["keyups"] == 1 and
          native["power"]["power_offs"] == 1, "the run made sound, sent once and switched off once",
          "%s loud samples, %s key-ups, %s power-offs" % (native["audio"]["speaker"]["loud_samples"], native["tx"]["keyups"],
                                                          native["power"]["power_offs"]))

    for name, extra, how in (("one_call", [], "run in one call"), ("as_a_page", ["--chunk", "16"], "run 16 ms a call, as a page does")):
        d = side[name]
        run(runner + common(d) + extra + ["--rgba", os.path.join(d, "end.rgba"), "--audio-raw", os.path.join(d, "speaker.raw")] +
            (["--audio-out", os.path.join(d, "speaker.wav")] if name == "one_call" else []), "the WebAssembly twin")
        wasm, wasm_wav = report(os.path.join(d, "report.json"))
        check(wasm == native, "WebAssembly, %s: the whole report is twin-dm32's (%d instructions)" % (how, wasm["instructions"]),
              differs(native, wasm))
        for s in shots:
            check(same_file(os.path.join(d, s), os.path.join(side["native"], s)), "WebAssembly, %s: screenshot %s is twin-dm32's" % (how, s))
        check(same_file(os.path.join(d, "flash.bin"), os.path.join(side["native"], "flash.bin")),
              "WebAssembly, %s: the data flash at the end is twin-dm32's" % how)
        rgba = open(os.path.join(d, "end.rgba"), "rb").read()
        rgb = png_rgb(open(os.path.join(side["native"], "end.png"), "rb").read())
        check(len(rgba) == 240 * 320 * 4 and rgba[0::4] == rgb[0::3] and rgba[1::4] == rgb[1::3] and rgba[2::4] == rgb[2::3] and
              set(rgba[3::4]) == {255}, "WebAssembly, %s: the display as the page gets it is twin-dm32's screenshot" % how)
        if name == "one_call":
            check(wasm_wav == native_wav and same_file(os.path.join(d, "speaker.wav"), os.path.join(side["native"], "speaker.wav")),
                  "WebAssembly, %s: the speaker's recording is twin-dm32's, byte for byte" % how)
        else:
            sound = open(os.path.join(side["native"], "speaker.wav"), "rb").read()[44:]
            raw = open(os.path.join(d, "speaker.raw"), "rb").read()
            check(len(raw) == len(sound) == 2 * native["audio"]["samples"] and raw == sound,
                  "WebAssembly, %s: the sound as the page gets it is twin-dm32's recording, sample for sample" % how,
                  "%d bytes against %d" % (len(raw), len(sound)))

    # ---- the whole program flash, started as a radio starts: boot ROM, loader, application; the other RF section ----
    def rom(d):
        return ["--progmem", progmem, "--boot", "rom", "--rf", "classic", "--flash", flash, "--run-ms", "6000", "--report", os.path.join(d, "report.json"),
                "--shot", os.path.join(d, "end.png"), "--progmem-out", os.path.join(d, "progmem.bin"),
                "--at", "4500:tap=green", "--at", "5200:shot=" + os.path.join(d, "menu.png")]
    run([TWIN] + rom(side["rom_native"]) + ["--quiet"], "twin-dm32")
    native, _ = report(os.path.join(side["rom_native"], "report.json"))
    check(native["boot"]["mode"] == "rom" and native["boot"]["stage"] == "cpu" and native["boot"]["loader"]["starts"] == 1 and
          native["rf_chip"]["section"] == "classic",
          "twin-dm32 started the program flash through its boot ROM and loader, with the older RF section", native["boot"])
    run(runner + rom(side["rom_page"]) + ["--chunk", "16"], "the WebAssembly twin")
    wasm, _ = report(os.path.join(side["rom_page"], "report.json"))
    check(wasm == native, "WebAssembly, from the boot ROM on: the whole report is twin-dm32's", differs(native, wasm))
    for s in ("menu.png", "end.png", "progmem.bin"):
        check(same_file(os.path.join(side["rom_page"], s), os.path.join(side["rom_native"], s)),
              "WebAssembly, from the boot ROM on: %s is twin-dm32's" % s)

    # ---- the CPU's test programs on the page's build of the CPU, and on twin-run for the same lines to compare ----
    def cpu_tests(extra):
        env = dict(os.environ, PATH=args.cross_bin + os.pathsep + os.environ.get("PATH", ""), **extra)
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "v2_run.py")], capture_output=True, text=True, env=env, timeout=3600)
        lines = (r.stdout + r.stderr).strip().split("\n")
        total = ([line for line in lines if line.startswith("runs:")] or ["no result"])[0]
        return r.returncode, lines, total
    code, lines, total = cpu_tests({"TWIN_RUN": bench})
    runs = int(total.split()[1]) if total.startswith("runs:") else 0
    check(code == 0 and runs > 50 and "FAIL: 0" in total,
          "WebAssembly: the CPU's test programs give what the same C gives natively (%s)" % total, " | ".join(lines[-6:]))
    _, native_lines, _ = cpu_tests({})
    check(lines == native_lines, "WebAssembly: those test runs read line for line as on twin-run, instruction counts included",
          next((a + " / " + b for a, b in zip(lines, native_lines) if a != b), "%d lines against %d" % (len(lines), len(native_lines))))

    print("\n%s: %d checks, %d failed" % ("all passed" if all(results) else "FAILED", len(results), results.count(False)))
    if not args.keep and all(results):
        shutil.rmtree(work, ignore_errors=True)
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
