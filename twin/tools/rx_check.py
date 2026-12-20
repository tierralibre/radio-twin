#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks the twin's FM receiver: a carrier put on the air must reach the firmware as the readings RadioFoundry
measured on a radio, open the squelch, and come out of the speaker.

    rx_check.py --fw IMAGE.bin --rf ../radiofoundry [--port N] [--keep DIR]

The twin's air holds one carrier: a frequency, a level at the antenna, the sound that modulates it and a sub-audio
tone (`air=HZ,DBM,tone:1000:19660,ctcss:88.5`). The RF chip model turns that into what the firmware reads. What
the readings must be comes from RadioFoundry's description of the chip (docs/spec/hardware-dm32.md 8.4):

  the level           register 0x67: dBm = value / 2 - 160
  the noise reading   register 0x65, measured on a radio with the classic RF section: 57-73 with no signal (mean
                      66-67); means of 60-61 at 1 dB SINAD, 56-58 at 3 dB, 50-52 at 7 dB, 45-47 at 12 dB, 29-32 at
                      20 dB, single readings up to about 5 under the mean; 8 on a strong carrier (another radio)
  the squelch         with those readings RadioFoundry's squelch opens at about 3-4 dB SINAD on level 1, about
                      11-12 dB on level 5 and about 19-20 dB on level 9 (classic RF section)
  a CTCSS tone        found when it is within 1.0 Hz of the channel's (register 0x52 as the firmware writes it)
  the speaker         in FM receive the speaker switch takes the RF chip's audio output (hardware-dm32.md 9)
The model's own part is the level that gives 12 dB SINAD (-119 dBm, assumed) and that SINAD follows the level dB
for dB. The checks state levels as "12 dB SINAD plus N". The squelch figures are the firmware's own doing: the twin
only supplies the readings.

The recording is judged as a receiver is on the bench: with the standard test tone (1 kHz at 60 % of peak
deviation) on the carrier, SINAD is the whole output against what is left when the tone is taken out.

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
SENS = -119             # dBm for 12 dB SINAD: the model's assumption (src/chips/fd6818.h)
TEST_TONE = "tone:1000:19660"       # 1 kHz at 60 % of peak deviation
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
    with open(path, "rb") as f:
        f.seek(44 + 2 * first)
        data = f.read(2 * (last - first))
    return list(struct.unpack("<%dh" % (len(data) // 2), data))


def tone_and_rest(x, hz):
    """The amplitude of the tone at hz in x, and the rms of what is left when it is taken out."""
    n = len(x)
    w = 2 * math.pi * hz / RATE
    s = sum(v * math.sin(w * i) for i, v in enumerate(x)) * 2 / n
    c = sum(v * math.cos(w * i) for i, v in enumerate(x)) * 2 / n
    rest = math.sqrt(sum((v - s * math.sin(w * i) - c * math.cos(w * i)) ** 2 for i, v in enumerate(x)) / n)
    return math.hypot(s, c), rest


def sinad_db(x, hz=1000):
    amp, rest = tone_and_rest(x, hz)
    total = math.sqrt(sum(v * v for v in x) / len(x))
    return 20 * math.log10(total / rest) if rest > 0 else 99.0


def raw_noise(link, n):
    """n noise readings as the firmware took them from the chip."""
    return [int(re.search(r"^rssi \d+ nz (\d+)", "\n".join(link.diag()[1]), re.M).group(1)) for _ in range(n)]


def body(args, ctl, rfoundry_debug, spk_path):
    link = rfoundry_debug.DebugLink("socket://127.0.0.1:%d" % args.port)

    def firmware():
        view = link.view()
        return {"state": view["state"], "dbm": int(view["rssi_dbm"]), "noise": int(view["noise"]),
                "amp_users": int(view["board.amp_users"], 16), "hz": int(view["rx_hz"]),
                "tone_ok": view.get("tone_ok"), "rx_tone": view.get("ch.rx_tone")}

    def air(spec, wait=0.6):
        ctl.do("air=" + spec)
        time.sleep(wait)

    def heard(seconds):
        """What the speaker gives over the next `seconds`."""
        a = ctl.report()["audio"]["samples"]
        time.sleep(seconds)
        b = ctl.report()["audio"]["samples"]
        return wav(spk_path, a, b)

    f = firmware()
    hz = f["hz"]
    r = ctl.report()
    check(f["state"] == "idle" and not r["audio"]["speaker"]["amp"] and not any(heard(0.5)),
          "an empty channel: the squelch is shut and the speaker silent", f)

    # ---- the level ----
    got = []
    for dbm in (-120, -100, -80, -60):
        air("%d,%d" % (hz, dbm))
        got.append((dbm, firmware()["dbm"]))
    check(all(abs(a - b) <= 1 for a, b in got), "the firmware reads the carrier's level: -120, -100, -80 and -60 dBm", got)
    x = raw_noise(link, 16)
    check(set(x) == {8}, "on a strong carrier the noise reading is 8 (measured)", sorted(set(x)))

    # ---- a strong carrier with the test tone ----
    air("off")
    air("%d,-60,%s" % (hz, TEST_TONE), 1.0)
    f, r = firmware(), ctl.report()
    check(f["state"] == "rx" and f["amp_users"] & 1 and r["audio"]["speaker"]["amp"] and
          r["audio"]["speaker"]["source"] == "rf chip" and r["air"]["heard"],
          "a strong carrier: the firmware opens the squelch, the amplifier is on and the speaker switch at the RF chip",
          (f, r["audio"]["speaker"], r["air"]))
    x = heard(1.0)
    amp, rest = tone_and_rest(x, 1000)
    s = sinad_db(x)
    if args.show:
        print("      strong carrier: tone amplitude %.0f, rest %.1f rms, SINAD %.1f dB" % (amp, rest, s))
    check(amp > 500 and s >= 40, "a strong carrier: the speaker gives its 1 kHz tone, clean (40 dB SINAD or better)", (amp, s))
    air("off", 1.2)
    f, r = firmware(), ctl.report()
    check(f["state"] == "idle" and f["amp_users"] == 0 and not r["audio"]["speaker"]["amp"] and not any(heard(0.5)),
          "the carrier gone: the squelch shuts, the amplifier goes off, the speaker is silent", (f, r["audio"]["speaker"]))

    # ---- a weak one, heard through the monitor ----
    link.monitor(True)
    for sinad in (12, 20):
        air("%d,%d,%s" % (hz, SENS + sinad - 12, TEST_TONE), 0.8)
        s = sinad_db(heard(1.5))
        if args.show:
            print("      %d dB SINAD by the model: %.1f dB in the recording" % (sinad, s))
        check(abs(s - sinad) <= 1.5, "at the level of %d dB SINAD the test tone comes out of the speaker with %d dB SINAD" % (sinad, sinad), s)
    air("off", 0.8)
    x = heard(0.5)
    check(len([v for v in x if v]) > len(x) * 0.9 and tone_and_rest(x, 1000)[0] < 200,
          "the monitor open on an empty channel: the speaker hisses, and no tone is in it", (len([v for v in x if v]), len(x)))
    link.monitor(False)
    time.sleep(0.5)

    # ---- other frequencies ----
    air("%d,-60,%s" % (hz + 12500, TEST_TONE))
    f = firmware()
    check(f["state"] == "idle" and f["dbm"] < -120, "a strong carrier one channel away (12.5 kHz): nothing is heard", f)
    link.vfo(True)
    link.vfo_set(433500000)
    time.sleep(0.8)
    f0 = firmware()
    air("433500000,-70,%s" % TEST_TONE, 1.0)
    f1 = firmware()
    air("%d,-70,%s" % (hz, TEST_TONE), 1.0)
    f2 = firmware()
    check(f0["hz"] == 433500000 and f0["state"] == "idle" and f1["state"] == "rx" and abs(f1["dbm"] + 70) <= 1 and
          f2["state"] == "idle", "the radio tuned to 433.500 MHz: it hears a carrier there and no longer the one on the first channel",
          (f0, f1, f2))
    air("off")

    # ---- a CTCSS tone ----
    link.tone(2, "ctcss", 885)
    time.sleep(0.8)
    got = []
    for name, ctcss in (("none", ""), ("88.5", ",ctcss:88.5"), ("100.0", ",ctcss:100.0"), ("89.3", ",ctcss:89.3"), ("90.2", ",ctcss:90.2")):
        air("433500000,-70,%s%s" % (TEST_TONE, ctcss), 1.2)
        got.append((name, "rx" if ctl.report()["audio"]["speaker"]["amp"] else "idle"))
        air("off", 0.8)
    if args.show:
        print("      channel tone 88.5 Hz:", got, firmware()["rx_tone"])
    check(dict(got) == {"none": "idle", "88.5": "rx", "100.0": "idle", "89.3": "rx", "90.2": "idle"},
          "a channel with CTCSS 88.5 Hz: the squelch opens for a carrier with that tone or one within 1.0 Hz of it, and for no other",
          got)
    link.tone(2, "none", 0)
    link.vfo(False)

    u = ctl.report()
    check(not u["exceptions"] and u["unmapped_accesses"] == 0, "no CPU exception, no access to an address nothing answers at",
          (u["exceptions"], u["unmapped"]))
    link.close()


def classic(args, ctl, rfoundry_debug):
    """The classic RF section, on which the readings were measured, and RadioFoundry's squelch on them."""
    link = rfoundry_debug.DebugLink("socket://127.0.0.1:%d" % (args.port + 2))
    hz = int(link.view()["rx_hz"])
    check(any(line.rstrip().endswith("rf A") for line in link.diag()[1]), "the firmware finds the classic RF section",
          [line for line in link.diag()[1] if "rf " in line])

    x = raw_noise(link, 64)
    mean = sum(x) / len(x)
    if args.show:
        print("      empty channel: readings %d to %d, mean %.2f" % (min(x), max(x), mean))
    check(57 <= min(x) and max(x) <= 73 and 65.0 <= mean <= 68.0 and max(x) - min(x) >= 6,
          "an empty channel: single noise readings scatter inside 57-73, around a mean of 66-67 (measured)", (min(x), max(x), mean))

    got = []
    for sinad, lo, hi in ((1, 60, 61), (3, 56, 58), (7, 50, 52), (12, 45, 47), (20, 29, 32)):
        ctl.do("air=%d,%d" % (hz, SENS + sinad - 12))
        time.sleep(0.3)
        x = raw_noise(link, 64)
        got.append((sinad, sum(x) / len(x), min(x), max(x), lo, hi))
    ctl.do("air=off")
    if args.show:
        print("      noise reading by SINAD (mean, least, most):", [(s, round(m, 2), a, b) for s, m, a, b, lo, hi in got])
    check(all(lo - 0.75 <= m <= hi + 0.75 for s, m, a, b, lo, hi in got),
          "the mean noise reading at 1, 3, 7, 12 and 20 dB SINAD is the one measured on a radio", [(s, round(m, 2)) for s, m, a, b, lo, hi in got])
    check(all(m - 6.5 <= a <= m - 2.5 for s, m, a, b, lo, hi in got),
          "single readings fall up to about 5 counts under the mean, as measured", [(s, round(m, 2), a) for s, m, a, b, lo, hi in got])

    def level(n):
        for _ in range(12):
            now = int(link.view()["squelch"])
            if now == n:
                return
            link.squelch_step(n - now)
            time.sleep(0.2)
        raise OSError("the squelch level did not go to %d" % n)

    def opens(sinad, seconds=2.0):
        """Whether the squelch opens (the amplifier comes on) within `seconds` of a carrier of that quality."""
        ctl.do("air=%d,%d" % (hz, SENS + sinad - 12) if sinad else "air=off")
        end = time.monotonic() + seconds
        got = False
        while time.monotonic() < end and not got:
            got = ctl.report()["audio"]["speaker"]["amp"]
            time.sleep(0.01)
        ctl.do("air=off")
        time.sleep(0.4)
        return got

    level(1)
    check(not opens(0, 3.0), "squelch level 1, the loosest, on an empty channel: it stays shut")
    for lvl, first, lo, hi, said in ((1, 1, 2, 5, "3-4"), (5, 8, 10, 13, "11-12"), (9, 15, 18, 21, "19-20")):
        level(lvl)
        at = next((s for s in range(first, hi + 3) if opens(s)), None)
        if args.show:
            print("      squelch level %d opens at %s dB SINAD" % (lvl, at))
        check(at is not None and lo <= at <= hi,
              "squelch level %d opens at about %s dB SINAD, as RadioFoundry measured on a radio" % (lvl, said), at)
    level(5)
    u = ctl.report()
    check(not u["exceptions"] and u["unmapped_accesses"] == 0, "the classic RF section: no CPU exception, no access to an address nothing answers at",
          (u["exceptions"], u["unmapped"]))
    link.close()


def deterministic(args, out):
    """Two runs with a carrier from the start and no socket: the same recording, noise and all."""
    sums = []
    for run in (1, 2):
        path = os.path.join(out, "same%d.wav" % run)
        r = subprocess.run([TWIN, "--fw", args.fw, "--flash", args.flash, "--run-ms", "5000", "--quiet", "--air",
                            "145500000,-100," + TEST_TONE, "--audio-out", path], capture_output=True, text=True)
        if r.returncode != 0:
            raise OSError("the twin stopped: %s" % (r.stdout + r.stderr)[-200:])
        sums.append(hashlib.sha256(open(path, "rb").read()).hexdigest())
    x = wav(path, 4 * RATE, 5 * RATE)
    s = sinad_db(x) if any(x) else 0
    check(sums[0] == sums[1], "the same run twice gives the same recording, its noise included", sums)
    check(abs(s - 31) <= 1.5, "a carrier there from the start, 19 dB over the level of 12 dB SINAD: heard without any tool, at 31 dB SINAD", s)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7720, help="the first of four ports to use")
    ap.add_argument("--keep", help="keep the recordings in this folder")
    ap.add_argument("--show", action="store_true", help="print what was measured")
    args = ap.parse_args()
    if ports.refuse(args.port, 4):
        return 3
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug

    out = args.keep or os.path.join(ROOT, "build", "rx_check_%d" % args.port)      # removed at the end
    os.makedirs(out, exist_ok=True)
    spk_path = os.path.join(out, "speaker.wav")

    def start(port, extra):
        twin = subprocess.Popen([TWIN, "--fw", args.fw, "--flash", args.flash, "--uart-tcp", str(port), "--control-tcp",
                                 str(port + 1), "--run-ms", "3600000", "--quiet"] + extra, stderr=subprocess.DEVNULL)
        try:
            ctl = Control(port + 1)
            time.sleep(3.5)     # boot, in real time
            if twin.poll() is not None or "air" not in ctl.report():
                raise OSError("the twin is not running, or it is not this twin")
        except (OSError, ValueError, KeyError):
            twin.kill()
            raise
        return twin, ctl

    def stop(twin, ctl):
        try:
            ctl.cmd("quit")
        except OSError:
            pass
        try:
            twin.wait(10)
        except subprocess.TimeoutExpired:
            twin.kill()

    try:
        twin, ctl = start(args.port, ["--audio-out", spk_path])
    except (OSError, ValueError, KeyError) as e:
        print("HARNESS  the twin could not be started for the checks: %r" % (e,))
        return 3
    try:
        try:
            body(args, ctl, rfoundry_debug, spk_path)
        finally:
            stop(twin, ctl)
        twin, ctl = start(args.port + 2, ["--rf", "classic"])
        try:
            classic(args, ctl, rfoundry_debug)
        finally:
            stop(twin, ctl)
        deterministic(args, out)
    except Exception as e:      # the twin was up: whatever stopped the checks is a finding about it
        check(False, "the checks ran to their end", repr(e))
    if not args.keep:
        shutil.rmtree(out, ignore_errors=True)
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d receive checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
