#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks our firmware's band scope on the twin: stations put on the air must show up in the sweep where they are and
as strong as they are, and nowhere else; the speaker must stay shut while it sweeps and open on a station it stops on.

    scope_check.py --fw ../ours/build/dm32/rfoundry_dm32.bin --rf ../ours [--port N] [--keep DIR] [--show]

The band scope is ours (ours/core/radio/scope.c, ours/core/ui/ui_scope.c, ours/docs/spec/radio-features.md 2.3): in
the VFO the receiver steps across 110 frequencies around the VFO's, keeps the signal strength it read on each, and
starts over. What it reads comes from the twin's RF chip model, which holds a set of carriers at the antenna:

  air=HZ,DBM,SOUND          one carrier with sound (as in rx_check.py)
  stations=HZ:DBM,...       up to 16 more without sound

The chip model reads the strongest carrier within 6 kHz of its frequency (assumed, src/chips/fd6818.h) at
dBm = register 0x67 / 2 - 160 (RadioFoundry's docs/spec/hardware-dm32.md 8.4), and -125 dBm on an empty channel. So
every expectation here is exact: a station's bin holds its level, every other bin -125.

What this check cannot say: how fast the real chip settles after a retune, and so whether a reading taken 50 ms
after it is the new frequency's on a radio. The twin's chip model settles in 2 ms (assumed). RadioFoundry measured
its scan settle (45 ms) on an SDR bench with the classic RF section; nobody has measured the newer one.

The screen is driven with the radio's keys (the twin's key matrix and channel knob), the readings are taken through
the firmware's debug link (its scope section).

Exit status 0 when every check passed, 1 when one failed, 3 when the twin could not be started (no check ran).
Environment: TWIN_DM32 names the twin binary.
"""
import argparse
import json
import math
import os
import shutil
import socket
import struct
import subprocess
import sys
import time

import ports
import png_diff

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
RATE = 8000
EMPTY = -125            # dBm the chip model reads on an empty channel (src/chips/fd6818.c)
BINS = 110             # what the screen asks for: two pixels a step on the panel's 220
STEP = 12500
CENTER = 145500000
LO = CENTER - (BINS // 2) * STEP
TALKER = (145600000, -70)           # the carrier with sound: the standard test tone
TEST_TONE = "tone:1000:19660"
# (Hz, dBm) of the carriers without sound. Two share a channel: the stronger is the one read. One is outside the span
STATIONS = [(146500000, -50), (144900000, -95), (145000000, -110), (145002000, -90), (145212500, -85),
            (145787500, -100), (146100000, -60)]
AT_START = [(144000000, -77)]       # the list the twin is started with (--stations), outside every span swept here
results = []


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail == "" else "  [%s]" % str(detail)[:400]), flush=True)


class Control:
    def __init__(self, port):
        end = time.monotonic() + 5
        while True:
            try:
                self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
                return
            except OSError:
                if time.monotonic() > end:
                    raise
                time.sleep(0.05)

    def cmd(self, line):
        self.sock.sendall(line.encode() + b"\n")
        buf = b""
        while not buf.endswith(b"\n.\n"):
            part = self.sock.recv(65536)
            if not part:
                raise OSError("the twin closed its control port")
            buf += part
        return buf[:-2].decode()

    def do(self, action):
        if self.cmd(action).strip() != "ok":
            raise OSError("the twin refused: %s" % action)

    def report(self):
        return json.loads(self.cmd("report"))


def wav(path, first, last):
    with open(path, "rb") as f:
        f.seek(44 + 2 * first)
        data = f.read(2 * (last - first))
    return list(struct.unpack("<%dh" % (len(data) // 2), data))


def tone_amplitude(x, hz):
    n = len(x)
    w = 2 * math.pi * hz / RATE
    s = sum(v * math.sin(w * i) for i, v in enumerate(x)) * 2 / n
    c = sum(v * math.cos(w * i) for i, v in enumerate(x)) * 2 / n
    return math.hypot(s, c)


def expected(lo=LO, step=STEP, bins=BINS):
    """Every bin's reading in dBm with TALKER and STATIONS on the air."""
    want = [EMPTY] * bins
    for hz, dbm in [TALKER] + STATIONS:
        for b in range(bins):
            if abs(lo + b * step - hz) <= 6000:
                want[b] = max(want[b], dbm)
    return want


def body(args, ctl, rfoundry_debug, spk_path, out):
    link = rfoundry_debug.DebugLink("socket://127.0.0.1:%d" % args.port)

    def screen():
        return link.view(["link"]).get("ui.screen")

    def core():
        return link.view(["core", "features"])     # the state and the VFO; the scan

    def scope():
        return link.scope_view()

    def tap(key, wait=0.35):
        ctl.do("tap=" + key)
        time.sleep(wait)

    def until(cond, seconds, what=scope):
        end = time.monotonic() + seconds
        v = what()
        while not cond(v) and time.monotonic() < end:
            time.sleep(0.1)
            v = what()
        return v

    def open_scope():
        """Home > OK > Tools > Band scope, the last tool."""
        tap("green")
        tap("6")
        if screen() != "tools":
            return False
        tap("up")                   # from the first row to the last
        tap("green", 0.6)
        return screen() == "scope"

    def heard(seconds):
        a = ctl.report()["audio"]["samples"]
        time.sleep(seconds)
        b = ctl.report()["audio"]["samples"]
        return wav(spk_path, a, b)

    v = scope()
    check(v.get("scope.built") == "1" and v.get("scope.on") == "0", "the firmware has the band scope, and none runs yet", v)
    link.vfo_set(CENTER)
    time.sleep(0.3)
    c = core()
    check(c["vfo"] == "1" and int(c["rx_hz"]) == CENTER and c["scan"] == "off", "the VFO is on 145.500 MHz", (c["vfo"], c["rx_hz"]))
    r = ctl.report()["air"]
    check([(x["hz"], x["dbm"]) for x in r["stations"]] == AT_START and not r["carrier"],
          "the station the twin was started with is on the air after the firmware's start, chip reset and all", r)
    ctl.do("air=%d,%d,%s" % (TALKER[0], TALKER[1], TEST_TONE))
    ctl.do("stations=" + ",".join("%d:%d" % s for s in STATIONS))
    r = ctl.report()["air"]
    listed = [(x["hz"], x["dbm"]) for x in r["stations"]]
    check(listed == STATIONS and r["carrier"] and (r["hz"], r["dbm"]) == TALKER,
          "the twin's air holds the talker and the %d stations, each on its frequency at its level" % len(STATIONS), r)

    # ---- opened with the radio's keys ----
    check(open_scope(), "OK, 6, Up, OK opens Tools > Band scope", screen())
    v = until(lambda v: v.get("scope.on") == "1", 3)
    c = core()
    check(v.get("scope.on") == "1" and c["scan"] == "scope", "the scope runs", (v, c["scan"]))
    check(int(v["scope.bins"]) == BINS and int(v["scope.step_hz"]) == STEP and int(v["scope.lo_hz"]) == LO,
          "110 steps of 12.5 kHz with the VFO's frequency in the middle", v)

    # ---- the first sweep: silent, at the pace the firmware sets, and every reading where it belongs ----
    a = scope()
    silent = heard(5.0)
    b = scope()
    amp = ctl.report()["audio"]["speaker"]["amp"]
    pace = (int(b["scope.reads"]) - int(a["scope.reads"])) * 1000.0 / (b["ms"] - a["ms"])
    check(not any(silent) and not amp and core()["state"] == "idle",
          "while it sweeps past the talker the speaker stays shut: five seconds without one sample of sound",
          (len(silent), amp))
    check(19.5 <= pace <= 20.5, "it reads 20 steps a second: a step every second poll, 50 ms", "%.2f" % pace)
    v = until(lambda v: int(v["scope.sweeps"]) >= 1, 10)
    check(int(v["scope.sweeps"]) >= 1, "a whole sweep is done", v["scope.sweeps"])
    v = until(lambda v: int(v["scope.sweeps"]) >= 2, 10)
    want = expected()
    got = v["levels"]
    wrong = [(i, LO + i * STEP, got[i], want[i]) for i in range(BINS) if got[i] != want[i]]
    check(not wrong, "every step holds what is on the air there: the talker, five stations (the stronger of two in one "
          "channel), -125 dBm everywhere else", wrong[:6])
    check(got.count(EMPTY) == BINS - 6, "104 steps are empty, and the station outside the span is on none", got.count(EMPTY))
    peak_bin = (146100000 - LO) // STEP
    check(int(v["scope.peak_bin"]) == peak_bin and int(v["scope.peak_dbm"]) == -60 and int(v["scope.floor_dbm"]) == EMPTY,
          "the strongest step is the -60 dBm station on 146.100 MHz, the lowest reading -125 dBm", v)

    # ---- the screen: the tallest bar stands on the strongest station's step ----
    shot = os.path.join(out, "scope_sweep.png")
    ctl.do("shot=" + shot)
    w, h, px = png_diff.read_png(shot)
    bg = px[h // 2][w - 1]
    # The baseline is the lowest full-width line above the middle of the panel's lower half; a bar is the run of
    # pixels that are not background straight up from it. The cursor's own line (the middle step) is left out
    base = max(y for y in range(80, h - 60) if sum(1 for x in range(w) if px[y][x] != bg) > w * 9 // 10)

    left = min(x for x in range(w) if px[base][x] != bg)      # the panel's margin beside the drawing area

    def bar(b):
        n = 0
        while base - 1 - n > 0 and px[base - 1 - n][left + b * 2] != bg:
            n += 1
        return n

    bars = [bar(b) for b in range(BINS)]
    seen = sorted((want[b], bars[b]) for b in range(BINS) if want[b] != EMPTY and b != BINS // 2)
    check(all(bars[b] == 1 for b in range(BINS) if want[b] == EMPTY and b != BINS // 2),
          "on the screen an empty step is one pixel on the baseline", [(b, bars[b]) for b in range(BINS) if want[b] == EMPTY and bars[b] != 1][:5])
    check(len(seen) == 6 and all(a[1] < b[1] for a, b in zip(seen, seen[1:])) and seen[0][1] >= 5,
          "and the six signals stand as bars, a stronger one taller: -100, -95, -90, -85, -70, -60 dBm", seen)

    # ---- 0 puts the cursor on the strongest step; OK listens there ----
    tap("0")
    tap("green", 0.8)
    v, c, r = scope(), core(), ctl.report()
    check(v["scope.listening"] == "1" and int(v["scope.at"]) == peak_bin and int(c["rx_hz"]) == 146100000,
          "0 then OK: the scope stops on 146.100 MHz and listens", (v["scope.listening"], v["scope.at"], c["rx_hz"]))
    check(c["state"] == "rx" and r["audio"]["speaker"]["amp"] and r["air"]["heard_which"] == "station" and
          r["air"]["heard_dbm"] == -60, "the squelch opens on the station's carrier", (c["state"], r["air"]))
    time.sleep(0.6)
    x = heard(1.0)
    tone = tone_amplitude(x, 1000) if x else 0
    check(len(x) > 4000 and tone < 60, "a station has no sound of its own: the speaker plays no 1 kHz tone there",
          (len(x), round(tone)))
    reads = int(v["scope.reads"])
    # ---- the knob moves the cursor, and the receiver with it: 40 steps down is the talker ----
    ctl.do("turn=-40")
    time.sleep(2.0)
    v, c = until(lambda v: int(v["scope.at"]) == peak_bin - 40, 3), core()
    check(int(v["scope.at"]) == peak_bin - 40 and int(c["rx_hz"]) == TALKER[0] and v["scope.listening"] == "1",
          "the knob, 40 clicks back: the scope listens on 145.600 MHz", (v["scope.at"], c["rx_hz"]))
    time.sleep(0.8)
    x = heard(1.0)
    r = ctl.report()
    tone = tone_amplitude(x, 1000) if x else 0
    check(r["air"]["heard_which"] == "carrier" and r["audio"]["speaker"]["amp"] and tone > 500,
          "the talker's 1 kHz tone comes out of the speaker", (r["air"]["heard_which"], round(tone)))
    check(int(scope()["scope.reads"]) == reads, "no step is read while it listens", (reads, scope()["scope.reads"]))
    shot = os.path.join(out, "scope_listen.png")
    ctl.do("shot=" + shot)

    # ---- Back from a step it listens on keeps the VFO there ----
    tap("red", 0.6)
    c, v = core(), scope()
    check(screen() == "tools" and c["scan"] == "off" and v["scope.on"] == "0" and c["vfo"] == "1" and int(c["rx_hz"]) == TALKER[0],
          "Back while it listens: the scope ends, the VFO stays on 145.600 MHz", (screen(), c["scan"], c["rx_hz"]))
    time.sleep(0.6)
    check(core()["state"] == "rx", "and the radio goes on receiving the talker there", core()["state"])

    # ---- Back from a sweep goes back where the scope was opened ----
    tap("green", 0.8)               # Tools still has Band scope in focus
    v = until(lambda v: v.get("scope.on") == "1" and int(v["scope.reads"]) >= 20, 5)
    check(screen() == "scope" and v.get("scope.on") == "1" and int(v["scope.lo_hz"]) == TALKER[0] - (BINS // 2) * STEP,
          "opened again, the span is around 145.600 MHz", (screen(), v.get("scope.lo_hz")))
    c = core()
    check(int(c["rx_hz"]) != TALKER[0], "the receiver is away on its sweep", c["rx_hz"])
    # Up: half a span higher. 3: the next larger step around the cursor. 1: back to the smaller
    tap("up", 0.6)
    v = scope()
    check(int(v["scope.lo_hz"]) == TALKER[0] and int(v["scope.reads"]) < 20, "Up moves the span half its width up: it starts "
          "at 145.600 MHz with new readings", (v["scope.lo_hz"], v["scope.reads"]))
    tap("3", 0.6)
    v = scope()
    mid = TALKER[0] + (BINS // 2) * STEP
    check(int(v["scope.step_hz"]) == 25000 and int(v["scope.lo_hz"]) == mid - (BINS // 2) * 25000,
          "3 makes the step 25 kHz around the cursor's frequency", (v["scope.step_hz"], v["scope.lo_hz"]))
    tap("1", 0.6)
    v = scope()
    check(int(v["scope.step_hz"]) == 12500 and int(v["scope.lo_hz"]) == mid - (BINS // 2) * STEP,
          "1 makes it 12.5 kHz again", (v["scope.step_hz"], v["scope.lo_hz"]))
    tap("red", 0.6)
    c = core()
    check(screen() == "tools" and c["scan"] == "off" and int(c["rx_hz"]) == TALKER[0],
          "Back while it sweeps: the scope ends and the VFO is back on 145.600 MHz, whatever spans came since",
          (screen(), c["scan"], c["rx_hz"]))

    # ---- from a memory channel: the channel goes into the VFO, and Back returns to the channel ----
    tap("red")
    tap("red")
    link.vfo(False)
    time.sleep(0.4)
    c = core()
    channel_hz, number = int(c["rx_hz"]), c["channel_number"]
    check(c["vfo"] == "0", "on a memory channel", c["vfo"])
    opened = open_scope()
    v = until(lambda v: v.get("scope.on") == "1", 3)
    c = core()
    if opened and v.get("scope.on") == "1":
        check(c["vfo"] == "1" and c["scan"] == "scope", "the scope opens from the channel, in the VFO", (c["vfo"], c["scan"]))
        check(int(v["scope.lo_hz"]) <= channel_hz <= int(v["scope.lo_hz"]) + (int(v["scope.bins"]) - 1) * int(v["scope.step_hz"]),
              "its span holds the channel's frequency", (v["scope.lo_hz"], channel_hz))
        tap("red", 0.8)
        c = core()
        check(c["vfo"] == "0" and c["channel_number"] == number and int(c["rx_hz"]) == channel_hz and c["scan"] == "off",
              "Back: the radio is on the memory channel again", (c["vfo"], c["channel_number"], c["rx_hz"]))
    else:
        # A channel the scope cannot run on (not FM): the screen says so and nothing sweeps
        check(screen() == "scope" and c["scan"] == "off", "on a channel that is not FM the screen opens and nothing sweeps",
              (screen(), c["scan"], c.get("mode")))
        tap("red", 0.6)

    # ---- the list is replaced as a whole ----
    ctl.do("stations=%d:%d" % AT_START[0])
    r = ctl.report()["air"]
    check([(x["hz"], x["dbm"]) for x in r["stations"]] == AT_START, "a new list takes the place of the old one", r["stations"])
    ctl.do("stations=off")
    check(ctl.report()["air"]["stations"] == [], "and 'off' leaves none", ctl.report()["air"]["stations"])

    # ---- the firmware and the twin are both well after all that ----
    r = ctl.report()
    check(r["unmapped_accesses"] == 0, "the firmware touched nothing outside the model in the whole run", r["unmapped_accesses"])
    check(r["tx"]["keyups"] == 0, "the twin was never keyed", r["tx"]["keyups"])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", default=os.path.join(ROOT, "..", "ours", "build", "dm32", "rfoundry_dm32.bin"))
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "ours"), help="the firmware tree (its tools/rfoundry_debug.py)")
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7800, help="the first of two ports to use")
    ap.add_argument("--keep", help="keep the recording and the screenshots in this folder")
    ap.add_argument("--show", action="store_true")
    args = ap.parse_args()
    if ports.refuse(args.port, 2):
        return 3
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug

    out = args.keep or os.path.join(ROOT, "build", "scope_check_%d" % args.port)
    os.makedirs(out, exist_ok=True)
    spk_path = os.path.join(out, "speaker.wav")
    twin = subprocess.Popen([TWIN, "--fw", args.fw, "--flash", args.flash, "--uart-tcp", str(args.port), "--control-tcp",
                             str(args.port + 1), "--run-ms", "3600000", "--quiet", "--audio-out", spk_path, "--stations",
                             ",".join("%d:%d" % x for x in AT_START)],
                            stderr=subprocess.DEVNULL)
    try:
        ctl = Control(args.port + 1)
        time.sleep(3.5)         # boot, in real time
        if twin.poll() is not None or "stations" not in ctl.report()["air"]:
            raise OSError("the twin is not running, or it is a twin without stations")
    except (OSError, ValueError, KeyError) as e:
        twin.kill()
        print("HARNESS  the twin could not be started for the checks: %r" % (e,))
        return 3
    try:
        try:
            body(args, ctl, rfoundry_debug, spk_path, out)
        finally:
            try:
                ctl.cmd("quit")
            except OSError:
                pass
            try:
                twin.wait(10)
            except subprocess.TimeoutExpired:
                twin.kill()
    except Exception as e:      # the twin was up: whatever stopped the checks is a finding
        check(False, "the checks ran to their end", repr(e))
    if not args.keep:
        shutil.rmtree(out, ignore_errors=True)
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d band scope checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
