#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks the twin's sound: what the firmware plays must come out of the twin's speaker as the firmware's own source
says it should sound, sample for sample in order.

    audio_check.py --fw IMAGE.bin --rf ../radiofoundry [--port N] [--keep DIR]

The firmware plays every sound by pushing 32 samples at a time into the modem's prompt FIFO, paced by the
microphone interrupt (docs/spec/modem-hrc7000.md 8.4). The twin records the codec's line out and the speaker as WAV
files. What a sound must be is taken from RadioFoundry's source and not from the twin:

  core/radio/beep.c     error = 400 Hz for 150 ms; call end = 1200 Hz for 50 ms, 30 ms of silence, 900 Hz for 70 ms;
                        battery low = 800 Hz for 150 ms, 100 ms of silence, 600 Hz for 200 ms; key = 1000 Hz for 25 ms; the sweep = 150 to 3800 Hz in 4 s, phase continuous; peak 160 for
                        each step of the beep level; 2 ms fades
  hardware-dm32.md 9    the amplifier is on only while something plays; an open squelch puts the speaker switch at
                        the RF chip and the microphone switch at the DMR path; the volume knob works on the amplifier
The firmware's own counters are read too: beeps played, audio blocks, queue run-outs.

A pure tone obeys x[n+1] + x[n-1] = 2 cos(w) x[n]. A chunk that is lost, repeated or out of order breaks that at
its edges, so the check of that rule over a whole sound is the check that every sample came out in order.

Exit status 0 when every check passed, 1 when one failed, 3 when the twin could not be started (no check ran).
Environment: TWIN_DM32 names the twin binary.
"""
import argparse
import hashlib
import json
import math
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time

import ports

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
RATE = 8000
AMP_PER_LEVEL = 160     # core/radio/beep.c
RAMP = 16               # samples of fade at each end of a tone (beep.c RAMP_SAMPLES)
results = []


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail == "" else "  [%s]" % str(detail)[:300]), flush=True)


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
    """Samples first..last-1 of a recording that began with the twin."""
    with open(path, "rb") as f:
        f.seek(44 + 2 * first)
        data = f.read(2 * (last - first))
    return list(struct.unpack("<%dh" % (len(data) // 2), data))


def sounds(x, quiet=40):
    """(first, end) of every stretch of sound in x: `quiet` silent samples or more end one."""
    out, start, last = [], None, None
    for i, v in enumerate(x):
        if v:
            if start is None:
                start = i
            last = i
        elif start is not None and i - last >= quiet:
            out.append((start, last + 1))
            start = None
    if start is not None:
        out.append((start, last + 1))
    return out


def crossings(x):
    """Where x rises through zero, between samples."""
    return [i + x[i] / (x[i] - x[i + 1]) for i in range(len(x) - 1) if x[i] < 0 <= x[i + 1]]


def frequency(x):
    """Of a steady tone, from its rising zero crossings; the fades are left out."""
    z = crossings(x[RAMP + 4:len(x) - RAMP - 4])
    return RATE * (len(z) - 1) / (z[-1] - z[0]) if len(z) > 2 else 0.0


def worst_break(x, hz_at):
    """The largest miss of x[n+1] + x[n-1] = 2 cos(w) x[n] over the steady part, hz_at(n) being the tone's
    frequency at sample n. In units of the sample values."""
    worst = 0.0
    for n in range(RAMP + 2, len(x) - RAMP - 2):
        w = 2 * math.pi * hz_at(n) / RATE
        worst = max(worst, abs(x[n + 1] + x[n - 1] - 2 * math.cos(w) * x[n]))
    return worst


def fades(x, peak):
    """True when the first and last samples stay under a 2 ms ramp to the peak."""
    for i in range(RAMP):
        limit = peak * (i + 2) / RAMP + 2
        if abs(x[i]) > limit or abs(x[len(x) - 1 - i]) > limit:
            return False
    return True


def deterministic(args, out):
    """Two runs from the same inputs with no socket: the recordings must be the same file, and hold the key beep."""
    sums, files = [], []
    for run in (1, 2):
        path = os.path.join(out, "same%d.wav" % run)
        r = subprocess.run([TWIN, "--fw", args.fw, "--flash", args.flash, "--run-ms", "4500", "--quiet", "--at", "3500:tap=1",
                            "--audio-out", path], capture_output=True, text=True)
        if r.returncode != 0:
            raise OSError("the twin stopped: %s" % (r.stdout + r.stderr)[-200:])
        sums.append(hashlib.sha256(open(path, "rb").read()).hexdigest())
        files.append(path)
    x = wav(files[0], 0, 4500 * RATE // 1000)
    found = sounds(x)
    check(sums[0] == sums[1], "the same run twice gives the same recording, byte for byte", sums)
    check(len(x) == 4500 * RATE // 1000, "a recording has one sample for every 125 us of the run", len(x))
    ok = len(found) == 1
    if ok:
        a, b = found[0]
        ok = abs((b - a) - 25 * RATE // 1000) <= 8 and abs(frequency(x[a:b]) - 1000) < 5 and a >= 3500 * RATE // 1000
    check(ok, "a key pressed at 3.5 s gives the key beep after it: 1000 Hz for 25 ms, and nothing else sounds",
          [(a, b, round(frequency(x[a:b]), 1)) for a, b in found][:6])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7740)
    ap.add_argument("--keep", help="keep the recordings in this folder")
    ap.add_argument("--show", action="store_true", help="print what was measured")
    args = ap.parse_args()
    if ports.refuse(args.port, 2):
        return 3
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug

    out = args.keep or os.path.join(ROOT, "build", "audio_check_%d" % args.port)    # removed at the end
    os.makedirs(out, exist_ok=True)
    spk_path, line_path = os.path.join(out, "speaker.wav"), os.path.join(out, "lineout.wav")
    twin = subprocess.Popen([TWIN, "--fw", args.fw, "--flash", args.flash, "--uart-tcp", str(args.port), "--control-tcp",
                             str(args.port + 1), "--run-ms", "3600000", "--quiet", "--audio-out", spk_path,
                             "--lineout-out", line_path], stderr=subprocess.DEVNULL)
    try:
        ctl = Control(args.port + 1)
        time.sleep(3.5)     # boot, in real time
        if twin.poll() is not None or "audio" not in ctl.report():
            raise OSError("the twin is not running, or it is not this twin")
    except (OSError, ValueError, KeyError) as e:
        twin.kill()
        print("HARNESS  the twin could not be started for the checks: %r" % (e,))
        return 3
    try:
        body(args, ctl, rfoundry_debug, spk_path, line_path)
        deterministic(args, out)
    except Exception as e:      # the twin was up: whatever stopped the checks is a finding about it
        check(False, "the checks ran to their end", repr(e))
    finally:
        try:
            ctl.cmd("quit")
        except OSError:
            pass
        try:
            twin.wait(10)
        except subprocess.TimeoutExpired:
            twin.kill()
    if not args.keep:
        shutil.rmtree(out, ignore_errors=True)
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d audio checks passed" % len(results))
    return 1 if bad else 0


def body(args, ctl, rfoundry_debug, spk_path, line_path):
    if True:
        link = rfoundry_debug.DebugLink("socket://127.0.0.1:%d" % args.port)

        def firmware():
            """What the firmware says of itself."""
            text = "\n".join(link.diag()[1])
            view = link.view(["features", "audio", "board"])
            aud = re.search(r"^aud (\d+) ov (\d+) un (\d+)", text, re.M)
            pg = re.search(r"^pg .*\bun(\d+)", text, re.M)
            return {"played": int(view["beep.played"]), "no_stream": int(view["beep.no_stream"]),
                    "busy": view["beep.busy"], "level": int(view["set.beep_level"]),
                    "amp_users": int(view["board.amp_users"], 16), "blocks": int(aud.group(1)), "ov": int(aud.group(2)),
                    "un": int(aud.group(3)), "pg_un": int(pg.group(1))}

        def play(action, seconds):
            """Does `action`, waits, and returns what sounded: the line out and the speaker over that time, the
            twin's counters before and after, and the firmware's."""
            f0, r0 = firmware(), ctl.report()
            action()
            time.sleep(seconds)
            f1, r1 = firmware(), ctl.report()
            a, b = r0["audio"]["samples"], r1["audio"]["samples"]
            return {"line": wav(line_path, a, b), "spk": wav(spk_path, a, b), "r0": r0["audio"], "r1": r1["audio"],
                    "f0": f0, "f1": f1}

        def delta(p, *keys):
            a, b = p["r0"], p["r1"]
            for k in keys:
                a, b = a[k], b[k]
            return b - a

        # ---- nothing plays ----
        p = play(lambda: None, 1.0)
        r = ctl.report()
        check(not any(p["spk"]) and not any(p["line"]) and not p["r1"]["speaker"]["amp"] and p["f1"]["amp_users"] == 0,
              "nothing plays: the speaker is silent, the amplifier is off and the firmware names no user of it",
              (p["r1"]["speaker"], p["f1"]["amp_users"]))
        check(abs(r["audio"]["samples"] - r["virtual_seconds"] * RATE) <= 8,
              "the sample clock keeps the twin's time: 8000 samples for every second",
              (r["audio"]["samples"], r["virtual_seconds"]))
        level = p["f1"]["level"]
        peak_want = AMP_PER_LEVEL * level

        # ---- the error beep: 400 Hz for 150 ms ----
        p = play(lambda: link.beep("error"), 1.2)
        found = sounds(p["line"])
        check(p["f1"]["played"] - p["f0"]["played"] == 1 and p["f1"]["no_stream"] == p["f0"]["no_stream"],
              "error beep: the firmware counts one beep played on its stream", (p["f0"], p["f1"]))
        check(len(found) == 1, "error beep: one sound on the line out", found[:6])
        if len(found) == 1:
            a, b = found[0]
            x = p["line"][a:b]
            hz, peak = frequency(x), max(abs(v) for v in x)
            miss = worst_break(x, lambda n: 400)
            if args.show:
                print("      400 Hz beep: %.2f Hz, %d samples, peak %d, worst break %.1f" % (hz, b - a, peak, miss))
            check(abs(hz - 400) <= 0.8, "error beep: 400 Hz as the firmware's source says", hz)
            check(abs((b - a) - 150 * RATE // 1000) <= 8, "error beep: 150 ms long", (b - a) / 8)
            check(abs(peak - peak_want) <= peak_want * 0.01,
                  "error beep: the peak is 160 for each step of the beep level (%d: %d)" % (level, peak_want), peak)
            check(fades(x, peak), "error beep: it fades in and out over 2 ms", (x[:RAMP], x[-RAMP:]))
            check(miss <= peak * 0.01, "error beep: every sample in order, none lost or repeated", miss)
            check(p["spk"][a:b] == x and not any(p["spk"][:a]) and not any(p["spk"][b:]),
                  "error beep: the speaker gives all of it (the amplifier was on in time and the switch at the codec)",
                  (sounds(p["spk"])[:4], found))
        check(delta(p, "prompt_fifo", "writes") % 64 == 0 and delta(p, "prompt_fifo", "writes") > 0 and
              delta(p, "prompt_fifo", "wide_writes") == 0 and delta(p, "prompt_fifo", "overflow") == 0,
              "error beep: the FIFO took whole pushes of 64 single bytes and never overflowed", p["r1"]["prompt_fifo"])
        check(delta(p, "speaker", "amp_on_samples") >= 150 * RATE // 1000 and not p["r1"]["speaker"]["amp"] and
              p["f1"]["amp_users"] == 0, "error beep: the amplifier was on for it and is off again after",
              (delta(p, "speaker", "amp_on_samples"), p["r1"]["speaker"], p["f1"]["amp_users"]))
        mic, blocks = delta(p, "mic_blocks"), p["f1"]["blocks"] - p["f0"]["blocks"]
        check(blocks > 0 and abs(mic - 2 * blocks) <= 2,
              "error beep: the firmware counts one 20 ms audio block for every two microphone blocks of the modem",
              (mic, blocks))

        # ---- patterns of several notes ----
        for name, want in (("call_end", ((1200, 50), (0, 30), (900, 70))),
                           ("battery_low", ((800, 150), (0, 100), (600, 200)))):
            p = play(lambda: link.beep(name), 1.4)
            found = sounds(p["line"])
            notes = [(b - a, frequency(p["line"][a:b])) for a, b in found]
            gaps = [found[i + 1][0] - found[i][1] for i in range(len(found) - 1)]
            if args.show:
                print("      %s:" % name, [(n / 8, round(hz, 1)) for n, hz in notes], [g / 8 for g in gaps])
            tones = [seg for seg in want if seg[0]]
            check(len(notes) == len(tones) and all(abs(n - ms * 8) <= 8 and abs(hz - f) <= f * 0.003
                                                   for (n, hz), (f, ms) in zip(notes, tones)),
                  "%s: %s" % (name, ", then ".join("%d Hz for %d ms" % seg for seg in tones)), notes)
            check(len(gaps) == 1 and abs(gaps[0] - want[1][1] * 8) <= 8, "%s: %d ms of silence between the notes" % (name, want[1][1]),
                  gaps)
            check(p["spk"] == p["line"], "%s: the speaker gives both notes" % name, sounds(p["spk"])[:5])

        # ---- the volume knob ----
        ctl.do("volume=25")
        p = play(lambda: link.beep("error"), 1.2)
        check(max(abs(v) for v in p["line"]) == peak_want and abs(max(abs(v) for v in p["spk"]) - peak_want // 4) <= 1,
              "volume at a quarter: the line out is as before, the speaker gives a quarter of it",
              (max(abs(v) for v in p["line"]), max(abs(v) for v in p["spk"])))
        ctl.do("volume=0")
        p = play(lambda: link.beep("error"), 1.2)
        check(any(p["line"]) and not any(p["spk"]) and p["f1"]["played"] - p["f0"]["played"] == 1,
              "volume at zero: the firmware plays as before (it cannot read the knob) and the speaker is silent",
              (len(sounds(p["line"])), len(sounds(p["spk"]))))
        ctl.do("volume=100")

        # ---- a key ----
        p = play(lambda: ctl.do("tap=1"), 1.0)
        found = sounds(p["spk"])
        ok = len(found) == 1
        if ok:
            a, b = found[0]
            ok = abs((b - a) - 25 * 8) <= 8 and abs(frequency(p["spk"][a:b]) - 1000) <= 5
        check(ok, "a key: the key beep, 1000 Hz for 25 ms", [(b - a, round(frequency(p["spk"][a:b]), 1)) for a, b in found][:4])
        link.setting("key_beep", 0)
        p = play(lambda: ctl.do("tap=red"), 1.0)
        link.setting("key_beep", 1)
        check(not any(p["line"]), "a key with key beeps off in the firmware's settings: silence", sounds(p["line"])[:4])

        # ---- the monitor: an open squelch ----
        link.monitor(True)
        time.sleep(0.4)
        f, r = firmware(), ctl.report()["audio"]
        check(f["amp_users"] & 1 and r["speaker"]["amp"] and r["speaker"]["source"] == "rf chip" and
              r["mic"]["path"] == "dmr",
              "monitor on: the amplifier is on for receive audio, the speaker switch at the RF chip, the microphone "
              "switch at the DMR path", (f["amp_users"], r["speaker"], r["mic"]))
        link.monitor(False)
        time.sleep(0.4)
        f, r = firmware(), ctl.report()["audio"]
        check(f["amp_users"] == 0 and not r["speaker"]["amp"] and r["mic"]["path"] == "fm",
              "monitor off: the amplifier is off again and the microphone switch back at the FM path",
              (f["amp_users"], r["speaker"], r["mic"]))

        # ---- the sweep: four seconds, 150 to 3800 Hz ----
        p = play(lambda: link.beep("sweep"), 5.4)
        found = sounds(p["line"])
        check(len(found) == 1 and abs((found[0][1] - found[0][0]) - 4 * RATE) <= 16, "sweep: one sound of four seconds",
              [(a, b, b - a) for a, b in found][:4])
        if len(found) == 1:
            a, b = found[0]
            x = p["line"][a:b]
            n_all = 4 * RATE
            # Sample n of the sweep is at 150 + 3650 n / 32000 Hz; x[0] is its sample 1 (sample 0 is a zero).
            miss = worst_break(x, lambda n: 150 + 3650 * (n + 0.5) / n_all)
            cycles = len(crossings(x))
            if args.show:
                print("      sweep: %d samples, %d cycles, worst break %.1f, peak %d" % (b - a, cycles, miss, max(map(abs, x))))
            check(abs(cycles - (150 + 3800) / 2 * 4) <= 3, "sweep: 7900 cycles, as 150 to 3800 Hz in 4 s makes", cycles)
            check(miss <= peak_want * 0.02,
                  "sweep: all thousand pushes came out in order (no break anywhere in the tone)", miss)
            check(p["spk"][a:b] == x, "sweep: the speaker gives all of it", len(sounds(p["spk"])))
        check(p["f1"]["un"] == p["f0"]["un"] and p["f1"]["ov"] == p["f0"]["ov"] and p["f1"]["pg_un"] == p["f0"]["pg_un"] and
              delta(p, "prompt_fifo", "overflow") == 0,
              "sweep: the firmware's queue never ran out or over, and the FIFO never overflowed", (p["f0"], p["f1"]))
        mic, blocks = delta(p, "mic_blocks"), p["f1"]["blocks"] - p["f0"]["blocks"]
        check(blocks >= 200 and abs(mic - 2 * blocks) <= 2, "sweep: two microphone blocks for each of the firmware's audio blocks",
              (mic, blocks))

        u = ctl.report()
        check(not u["exceptions"] and u["unmapped_accesses"] == 0, "no CPU exception, no access to an address nothing answers at",
              (u["exceptions"], u["unmapped"]))
        link.close()


if __name__ == "__main__":
    sys.exit(main())
