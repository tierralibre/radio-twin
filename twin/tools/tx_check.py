#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks the twin's FM transmitter: when the unmodified firmware keys up, the twin must see what a radio's
hardware would be told to do, and nothing a radio must never do.

    tx_check.py --fw IMAGE.bin --rf ../radiofoundry [--port N] [--keep DIR] [--show]

Nothing here reaches a radio or an antenna: the twin's "air" is a record of what its transmitter does and a WAV file
of what its carrier carries (`--air-out`, one sample = the deviation then, in quarters of a hertz).

What must happen comes from RadioFoundry's description of the radio:

  hardware-dm32.md 5, 8.5   a band's power amplifier is on while its select pin is high (0x37 VHF, 0x23 UHF) and its
                            drive, DAC channel B, is on and not 0. To transmit FM: both receive amplifiers off, the RF
                            chip to transmit (0x30 = C1FE), then the amplifier of the band, then the drive. Back to
                            receive: drive 0, amplifier off, the receive amplifier on, 0x30 = BFF1
  the firmware itself       the drive it uses for each power level at the frequency (its `tx_drive` list), its
                            time-out timer, its transmit inhibit and the cap on a PTT held through the debug link
  modem-hrc7000.md 8        the modem makes the FM signal. Its CTCSS tone has 7.5 Hz of deviation for each step of
                            SUBVOICE_COEF (measured: 300 Hz at 0x28, 374-392 Hz at 0x32, 600 Hz at 0x50), and
                            RadioFoundry writes 0x32 at 12.5 kHz and 0x64 at 25 kHz. Its limiter holds the voice to
                            12.9 Hz x limiter x coefficient at 25 kHz (measured at three settings)
  hardware-dm32.md 8.4, 9   the RF chip's transmit audio stage (register 0x50) limits near 5.2 kHz and has a mute;
                            its own sub-audio must be off in transmit, or its tone goes out on top of the modem's;
                            the programming cable in the jack cuts the microphone
The model's own part, assumed and listed in SPEC.md: how loud a sound at the microphone comes out below the limiter
(the limiter counts in sixteenths of the ADC's full scale), and that 12.5 kHz halves the voice's deviation.

The last part puts the twin's hardware into states the firmware never makes, through the firmware's own debug
pokes, to show that the twin's watch on its amplifiers can report them: an amplifier on in receive, the wrong
band's amplifier, a frequency outside the bands.

Exit status 0 when every check passed, 1 when one failed, 3 when the twin could not be started (no check ran).
Environment: TWIN_DM32 names the twin binary.
"""
import argparse
import hashlib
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

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
RATE = 8000
QUIET, LOUD = 1500, 20000       # the two levels of the 1 kHz tone at the microphone (full scale is 32767)
ADC_GAIN_DB = 11                # the codec's microphone gain as RadioFoundry leaves it (hardware-dm32.md 9.1)
HZ_PER_STEP = 12.9              # the voice: Hz for each step of limiter x coefficient at 25 kHz (measured)
CTCSS_HZ_PER_STEP = 7.5         # the tone: Hz for each step of SUBVOICE_COEF (measured)
RF_STAGE_HZ = 5200              # where the RF chip's transmit audio stage limits (measured)
results = []


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail == "" else "  [%s]" % str(detail)[:320]), flush=True)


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

    def until(self, test, seconds):
        """The first report for which test holds, or None after `seconds`."""
        end = time.monotonic() + seconds
        while True:
            r = self.report()
            if test(r):
                return r
            if time.monotonic() > end:
                return None
            time.sleep(0.01)


def wav(path, first, last):
    with open(path, "rb") as f:
        f.seek(44 + 2 * first)
        data = f.read(2 * (last - first))
    return list(struct.unpack("<%dh" % (len(data) // 2), data))


def tone_hz(x, hz):
    """The deviation, in hertz, of the tone at hz in a stretch of the air recording."""
    n = len(x)
    w = 2 * math.pi * hz / RATE
    s = sum(v * math.sin(w * i) for i, v in enumerate(x)) * 2 / n
    c = sum(v * math.cos(w * i) for i, v in enumerate(x)) * 2 / n
    return math.hypot(s, c) / 4


def peak_hz(x):
    return max(map(abs, x)) / 4 if x else 0.0


def near(got, want, part=0.015, least=2.0):
    return abs(got - want) <= max(want * part, least)


def body(args, ctl, rfoundry_debug, air_path):
    link = rfoundry_debug.DebugLink("socket://127.0.0.1:%d" % args.port)

    def firmware():
        core = link.view(["core"])
        return {"state": core["state"], "deny": core["tx_deny"], "hz": int(core["tx_hz"]), "power": int(core["power"])}

    def drives():
        return [int(v) for v in link.view(["power"])["tx_drive"].split("/")]

    def key(down, cap_ms=6000):
        link.ptt(down, cap_ms)
        return ctl.until(lambda r: r["tx"]["amplifier"] != "off" if down else r["tx"]["amplifier"] == "off", 2.0)

    def over(seconds=1.0):
        """Key up, listen to the carrier for `seconds`, let go. Gives the report taken while keyed and the recording."""
        if key(True) is None:
            raise OSError("the twin's amplifier did not come on")
        time.sleep(0.25)
        a = ctl.report()["audio"]["samples"]
        time.sleep(seconds)
        r = ctl.report()
        x = wav(air_path, a, r["audio"]["samples"])
        key(False)
        time.sleep(0.3)
        return r, x

    # ---- before anything is keyed ----
    f, r = firmware(), ctl.report()
    hz, t = f["hz"], r["tx"]
    check(f["state"] == "idle" and not t["on_air"] and t["amplifier"] == "off" and t["keyups"] == 0 and t["pa_drive_now"] == 0 and
          t["lna"] == "vhf" and not t["fm"]["modem_sends"] and r["rf_chip"]["state"] == "0xbff1",
          "in receive: no amplifier on, no drive, the VHF receive amplifier on for a VHF channel, the modem not sending", (f, t))

    # ---- one over, with the cable in the jack ----
    want = drives()
    t0 = time.monotonic()
    k = key(True)
    time.sleep(0.5)
    f, r = firmware(), ctl.report()
    t = r["tx"]
    check(k is not None and f["state"] == "tx" and t["on_air"] and t["amplifier"] == "vhf" and t["hz"] == hz == 145500000,
          "PTT: the firmware transmits, and the twin is on the air on the channel's frequency with the VHF amplifier", (f, t))
    check(len(want) == 5 and want == sorted(want) and t["drive"] == want[f["power"]] and t["pa_drive_now"] == t["drive"],
          "the amplifier's drive is the one the firmware names for its power level at this frequency", (t["drive"], want, f["power"]))
    check(t["lna"] == "off" and r["rf_chip"]["state"] == "0xc1fe" and r["leds"]["now"] == "red" and t["fm"]["modem_sends"] and
          t["fm"]["rf_chip_audio"] == "on" and r["audio"]["mic"]["path"] == "fm",
          "keyed: both receive amplifiers off, the RF chip in transmit, the modem sending FM through the chip's audio stage, "
          "the microphone on the FM path, the light red", (t, r["rf_chip"]["state"], r["leds"]["now"], r["audio"]["mic"]))
    check(all(v == 0 for v in t["never"].values()) and 200 <= t["last"]["settle_us"] <= 5000,
          "the order at key-up: the amplifier gets its drive only once the RF chip is in transmit (0.2 to 5 ms after), and "
          "nothing a radio must never do was seen", (t["never"], t["last"]))
    a = r["audio"]["samples"]
    time.sleep(0.6)
    x = wav(air_path, a, ctl.report()["audio"]["samples"])
    check(len(x) > 3000 and not any(x) and r["audio"]["mic"]["cut_by_cable"],
          "the cable in the jack cuts the microphone: the carrier goes out unmodulated", (len(x), peak_hz(x)))
    held = time.monotonic() - t0
    k = key(False)
    time.sleep(0.4)
    f, r = firmware(), ctl.report()
    t = r["tx"]
    check(k is not None and f["state"] == "idle" and not t["on_air"] and t["amplifier"] == "off" and t["pa_drive_now"] == 0 and
          t["lna"] == "vhf" and r["rf_chip"]["state"] == "0xbff1" and not t["fm"]["modem_sends"] and t["fm"]["rf_chip_audio"] == "muted",
          "PTT let go: drive 0, the amplifier off, the receive amplifier on again, the RF chip in receive with its transmit "
          "audio muted", (f, t, r["rf_chip"]["state"]))
    check(t["keyups"] == 1 and abs(t["last"]["ms"] / 1000 - held) <= 0.15 and abs(t["seconds"] - t["last"]["ms"] / 1000) <= 0.01 and
          t["last"]["hz"] == hz and t["last"]["drive"] == want[f["power"]],
          "the twin's record of the over: one key-up, as long as PTT was held, with its frequency and drive", (t, held))

    # ---- the firmware's cap on a PTT held through the debug link ----
    link.ptt(True, 900)
    time.sleep(1.8)
    t = ctl.report()["tx"]
    check(not t["on_air"] and t["keyups"] == 2 and abs(t["last"]["ms"] - 900) <= 40,
          "a PTT keyed through the debug link and never let go: the firmware ends it at the cap it was given (900 ms)", t)
    link.ptt(False)

    # ---- every power level ----
    start, got = firmware()["power"], []
    for n in range(5):
        for _ in range(6):
            if firmware()["power"] == n:
                break
            link.power_step(1)
            time.sleep(0.15)
        k = key(True)
        time.sleep(0.25)
        got.append((n, ctl.report()["tx"]["drive"] if k else None))
        key(False)
        time.sleep(0.3)
    for _ in range(6):
        if firmware()["power"] == start:
            break
        link.power_step(1)
        time.sleep(0.15)
    if args.show:
        print("      drive by power level: twin %s, firmware %s" % ([d for n, d in got], want))
    check([d for n, d in got] == want, "each of the five power levels: the amplifier gets that level's drive", (got, want))

    # ---- the voice ----
    ctl.do("miccut=off")
    gain = 10 ** (ADC_GAIN_DB / 20)
    r, x = over()
    quiet = QUIET * gain / 2048 * 0x20 * HZ_PER_STEP
    if args.show:
        print("      25 kHz, quiet tone: 1 kHz at %.1f Hz (want %.1f), peak %.1f Hz, 88.5 Hz at %.1f Hz; limit %d Hz" %
              (tone_hz(x, 1000), quiet, peak_hz(x), tone_hz(x, 88.5), r["tx"]["fm"]["voice_limit_hz"]))
    check(r["audio"]["mic"]["codec_gain_db"] == ADC_GAIN_DB and near(tone_hz(x, 1000), quiet) and near(peak_hz(x), quiet) and
          tone_hz(x, 88.5) < 5 and r["tx"]["fm"]["ctcss_hz"] == 0,
          "a quiet 1 kHz tone at the microphone, 25 kHz channel: it is on the carrier at the deviation the modem's figures "
          "give (%.0f Hz), and no sub-audio tone with it" % quiet, (tone_hz(x, 1000), peak_hz(x), tone_hz(x, 88.5), r["tx"]["fm"]))
    link.mem_arm()
    link.mem_write(0x160009CF, 0x80, 1, "set")      # the codec's CR_ADC bit 7: its microphone muted
    r, x = over(0.6)
    link.mem_arm()
    link.mem_write(0x160009CF, 0x80, 1, "clear")
    link.mem_disarm()
    r2, y = over(0.6)
    check(r["audio"]["mic"]["codec_muted"] and len(x) > 3000 and not any(x) and not r2["audio"]["mic"]["codec_muted"] and
          near(tone_hz(y, 1000), quiet),
          "the codec's microphone muted by hand before an over: the carrier goes out unmodulated, as RadioFoundry's driver "
          "relies on for its tone tail; unmuted, the voice is back", (r["audio"]["mic"], peak_hz(x), tone_hz(y, 1000)))
    ctl.do("mic=tone:1000:%d" % LOUD)
    r, x = over()
    check(near(r["tx"]["fm"]["voice_limit_hz"], 0x0F * 0x20 * HZ_PER_STEP, 0.001, 1) and near(peak_hz(x), RF_STAGE_HZ, 0, 1) and
          tone_hz(x, 1000) > RF_STAGE_HZ,
          "a loud tone, 25 kHz channel: the modem's limiter stands at 6.19 kHz (0x0F x 0x20), so the RF chip's stage holds "
          "the carrier to 5.2 kHz, clipped", (r["tx"]["fm"], peak_hz(x), tone_hz(x, 1000)))
    link.bandwidth(False)
    time.sleep(0.5)
    r, x = over()
    narrow = 5 * 0x25 * HZ_PER_STEP / 2
    if args.show:
        print("      12.5 kHz, loud tone: peak %.1f Hz (want %.1f), limit %d Hz" % (peak_hz(x), narrow, r["tx"]["fm"]["voice_limit_hz"]))
    check(near(r["tx"]["fm"]["voice_limit_hz"], narrow, 0.001, 1) and near(peak_hz(x), narrow, 0, 2),
          "the same tone, 12.5 kHz channel: the modem's limiter (5 x 0x25) holds it to %.0f Hz" % narrow, (r["tx"]["fm"], peak_hz(x)))

    # ---- the CTCSS tone ----
    ctl.do("mic=tone:1000:%d" % QUIET)
    got = []
    # the standard tone comes last: the modem then still holds its table address when the tone is taken off below
    for name, value, wide, step in (("88.5 Hz at 12.5 kHz", 885, False, 0x32), ("88.5 Hz at 25 kHz", 885, True, 0x64),
                                    ("105.5 Hz at 25 kHz, no standard tone", 1055, True, 0x64), ("100.0 Hz at 25 kHz", 1000, True, 0x64)):
        link.bandwidth(wide)
        link.tone(1, "ctcss", value)
        time.sleep(0.5)
        r, x = over(1.6)
        other = 100.0 if value != 1000 else 88.5
        got.append((name, r["tx"]["fm"]["ctcss_hz"], r["tx"]["fm"]["ctcss_deviation_hz"], round(tone_hz(x, value / 10), 1),
                    round(tone_hz(x, other), 1), round(tone_hz(x, 1000), 1), value / 10, CTCSS_HZ_PER_STEP * step))
    link.tone(1, "none", 0)
    time.sleep(0.4)
    if args.show:
        for g in got:
            print("      CTCSS %s: modem %.1f Hz at %d Hz; on the carrier %.1f Hz, at the other tone %.1f Hz, voice %.1f Hz" % g[:6])
    check(all(m == f and d == want_dev and near(on, want_dev) and off < 60 and voice > 300 for name, m, d, on, off, voice, f, want_dev in got),
          "a channel with a CTCSS tone: the carrier has that tone at 375 Hz of deviation on a 12.5 kHz channel and 750 Hz on a "
          "25 kHz one (7.5 Hz for each step RadioFoundry writes), a standard tone or not, and the voice with it", got)
    r, x = over()
    off = [round(tone_hz(x, f), 1) for f in (88.5, 100.0, 105.5)]
    check(max(off) < 5 and r["tx"]["fm"]["ctcss_hz"] == 0 and r["tx"]["never"]["rf_chip_tone_on_top"] == 0,
          "the tone taken off the channel again: none on the carrier, and the RF chip never added its own", (off, r["tx"]))

    # ---- the RF chip's own part, by hand while keyed ----
    key(True)
    time.sleep(0.3)
    link.chip_reg(0, 0x50, 0xBB18)
    time.sleep(0.2)
    a = ctl.report()["audio"]["samples"]
    time.sleep(0.4)
    r = ctl.report()
    x = wav(air_path, a, r["audio"]["samples"])
    link.chip_reg(0, 0x50, 0x3B18)
    link.chip_reg(0, 0x07, 0x0811)      # 100.0 Hz, as hardware-dm32.md 8.4 gives the word
    link.chip_reg(0, 0x51, 0x9045)
    time.sleep(0.2)
    a = ctl.report()["audio"]["samples"]
    time.sleep(0.8)
    r2 = ctl.report()
    y = wav(air_path, a, r2["audio"]["samples"])
    link.chip_reg(0, 0x51, 0)
    key(False)
    time.sleep(0.3)
    check(r["tx"]["on_air"] and r["tx"]["fm"]["rf_chip_audio"] == "muted" and len(x) > 2000 and not any(x),
          "the RF chip's transmit audio muted by hand while keyed (0x50 = BB18): the carrier stays, unmodulated", (r["tx"]["fm"], peak_hz(x)))
    check(r2["tx"]["never"]["rf_chip_tone_on_top"] > 4000 and tone_hz(y, 100.0) > 200 and tone_hz(y, 1000) > 300,
          "the RF chip's own sub-audio turned on by hand while keyed: its tone is on the carrier with the voice, and the twin "
          "counts it as something a radio must not do", (r2["tx"]["never"], tone_hz(y, 100.0)))

    # ---- the other band ----
    link.vfo(True)
    link.vfo_set(433500000)
    time.sleep(0.8)
    f, r, want_uhf = firmware(), ctl.report(), drives()
    k = key(True)
    time.sleep(0.3)
    t = ctl.report()["tx"]
    key(False)
    time.sleep(0.4)
    r2 = ctl.report()
    link.vfo(False)
    time.sleep(0.6)
    check(f["hz"] == 433500000 and r["tx"]["lna"] == "uhf" and k is not None and t["on_air"] and t["amplifier"] == "uhf" and
          t["hz"] == 433500000 and t["drive"] == want_uhf[f["power"]] and want_uhf != want and t["lna"] == "off" and
          r2["tx"]["lna"] == "uhf" and t["never"]["wrong_band"] == 0,
          "433.500 MHz: the UHF receive amplifier in receive; keyed, the UHF amplifier with the drive the firmware names "
          "for that frequency, and never the VHF one", (f, t, want_uhf))

    # ---- what the firmware refuses ----
    link.setting("tx_inhibit", 1)
    time.sleep(0.3)
    before = ctl.report()["tx"]["keyups"]
    link.ptt(True, 1500)
    time.sleep(0.6)
    f, t = firmware(), ctl.report()["tx"]
    link.ptt(False)
    link.setting("tx_inhibit", 0)
    time.sleep(0.4)
    check(f["state"] == "tx_denied" and f["deny"] == "inhibit" and t["keyups"] == before and t["pa_drive_now"] == 0 and not t["on_air"],
          "transmit inhibit set in the firmware: PTT is refused and no amplifier ever comes on", (f, t))

    # ---- the time-out timer, with the PTT key itself (the cable's line is the PTT line: no traffic meanwhile) ----
    tot = int(link.view()["set.tot_s"])
    link.setting("tot_s", 3)
    time.sleep(0.4)
    before = ctl.report()["tx"]["keyups"]
    ctl.do("press=ptt")
    time.sleep(1.5)
    mid = ctl.report()["tx"]
    time.sleep(3.0)
    t = ctl.report()["tx"]
    ctl.do("release=ptt")
    time.sleep(0.6)
    link.setting("tot_s", tot)
    check(mid["on_air"] and mid["keyups"] == before + 1 and not t["on_air"] and t["keyups"] == before + 1 and
          abs(t["last"]["ms"] - 3000) <= 60,
          "the PTT key held for 4.5 s with the time-out timer at 3 s: the firmware takes the carrier off after 3 s", (mid, t))

    # ---- states the firmware never makes: the twin's watch must report them ----
    time.sleep(0.4)
    base = ctl.report()["tx"]
    link.mem_arm()
    link.pin(0x37, "high")                      # the VHF amplifier's select, in receive
    link.mem_write(0x140F000C, 1000)            # DAC channel B: a drive
    time.sleep(0.3)
    off = ctl.report()["tx"]
    link.mem_write(0x140F0000, 2, op="clear")   # and the channel powered
    time.sleep(0.3)
    one = ctl.report()["tx"]
    link.pin(0x37, "low")
    link.pin(0x23, "high")                      # the UHF amplifier on a VHF frequency
    time.sleep(0.3)
    two = ctl.report()["tx"]
    link.chip_reg(0, 0x38, (200000000 // 10) & 0xFFFF)   # the RF chip to 200 MHz, outside the bands
    link.chip_reg(0, 0x39, (200000000 // 10) >> 16)
    time.sleep(0.3)
    three = ctl.report()["tx"]
    link.chip_reg(0, 0x38, (hz // 10) & 0xFFFF)
    link.chip_reg(0, 0x39, (hz // 10) >> 16)
    link.pin(0x23, "low")
    link.mem_write(0x140F000C, 0)
    link.mem_write(0x140F0000, 2, op="set")
    link.mem_disarm()
    time.sleep(0.4)
    end = ctl.report()["tx"]

    def grew(a, b, name):
        return b["never"][name] - a["never"][name]

    check(off["amplifier"] == "off" and off["keyups"] == base["keyups"] and off["never"] == base["never"],
          "by hand in receive, an amplifier selected and a drive written while the drive's DAC channel is powered down: "
          "no amplifier is on", (off, base["keyups"]))
    check(one["amplifier"] == "vhf" and one["drive"] == 1000 and not one["on_air"] and one["keyups"] == base["keyups"] + 1 and
          grew(off, one, "amplifier_without_carrier") > 1000 and grew(off, one, "receive_amplifier_on") > 1000,
          "the DAC channel powered too: the twin reports an amplifier driven with no carrier from the RF chip, and with "
          "the receive amplifier still on", one)
    check(two["amplifier"] == "uhf" and grew(one, two, "wrong_band") > 1000 and grew(one, two, "out_of_band") == 0,
          "the UHF amplifier driven on a VHF frequency: reported as the wrong band", two["never"])
    check(three["hz"] == 200000000 and grew(two, three, "out_of_band") > 1000,
          "an amplifier driven with the RF chip at 200 MHz: reported as outside the bands", (three["hz"], three["never"]))
    f = firmware()
    check(end["amplifier"] == "off" and not end["on_air"] and f["state"] == "idle" and f["hz"] == hz,
          "all of it undone: no amplifier on, the firmware in receive on its channel", (end, f))

    # ---- the power knob while keyed ----
    link.ptt(True, 6000)
    k = ctl.until(lambda r: r["tx"]["on_air"], 2.0)
    link.close()
    ctl.do("knob=off")
    gone = ctl.until(lambda r: r["power"]["stage"] == "off" if isinstance(r.get("power"), dict) and "stage" in r["power"] else
                     r["tx"]["amplifier"] == "off", 4.0)
    time.sleep(0.5)
    r = ctl.report()
    check(k is not None and gone is not None and not r["tx"]["on_air"] and r["tx"]["amplifier"] == "off" and r["tx"]["pa_drive_now"] == 0 and
          0 < r["tx"]["last"]["ms"] < 4000,
          "the power knob turned off while keyed: the carrier ends, and the twin's record closes the over", r["tx"])
    check(not r["exceptions"] and r["unmapped_accesses"] == 0, "no CPU exception, no access to an address nothing answers at",
          (r["exceptions"], r["unmapped"]))


def classic(args, ctl, rfoundry_debug):
    """The classic RF section: another set-up of the RF chip, the same amplifiers."""
    link = rfoundry_debug.DebugLink("socket://127.0.0.1:%d" % (args.port + 2))
    want = [int(v) for v in link.view(["power"])["tx_drive"].split("/")]
    power = int(link.view(["core"])["power"])
    link.ptt(True, 3000)
    k = ctl.until(lambda r: r["tx"]["on_air"], 2.0)
    time.sleep(0.4)
    t = ctl.report()["tx"]
    link.ptt(False)
    time.sleep(0.5)
    r = ctl.report()
    check(any(line.rstrip().endswith("rf A") for line in link.diag()[1]) and k is not None and t["on_air"] and
          t["amplifier"] == "vhf" and t["drive"] == want[power] and all(v == 0 for v in t["never"].values()) and
          0 < t["last"]["settle_us"] <= 5000 and r["tx"]["amplifier"] == "off" and r["tx"]["lna"] == "vhf",
          "the classic RF section: keyed, the twin is on the air with the firmware's drive, the RF chip in transmit before "
          "the amplifier; let go, back in receive", (t, want, r["tx"]["lna"]))
    check(not r["exceptions"] and r["unmapped_accesses"] == 0, "the classic RF section: no CPU exception, no access to an address "
          "nothing answers at", (r["exceptions"], r["unmapped"]))
    link.close()


def deterministic(args, out):
    """Two runs with nothing attached: the PTT key pressed for 1.5 s at the same virtual time, the same recording."""
    sums = []
    for run in (1, 2):
        path = os.path.join(out, "same%d.wav" % run)
        r = subprocess.run([TWIN, "--fw", args.fw, "--flash", args.flash, "--run-ms", "6500", "--quiet", "--mic", "tone:1000:%d" % QUIET,
                            "--air-out", path, "--at", "4000:press=ptt", "--at", "5500:release=ptt"], capture_output=True, text=True)
        if r.returncode != 0:
            raise OSError("the twin stopped: %s" % (r.stdout + r.stderr)[-200:])
        sums.append(hashlib.sha256(open(path, "rb").read()).hexdigest())
    x = wav(path, 0, 6 * RATE + RATE // 2)
    loud = [i for i, v in enumerate(x) if v]
    quiet = QUIET * 10 ** (ADC_GAIN_DB / 20) / 2048 * 0x20 * HZ_PER_STEP
    inside = x[loud[0] + 800:loud[-1] - 800] if loud else []
    check(sums[0] == sums[1], "the same run twice gives the same recording of the carrier", sums)
    check(loud and abs(loud[0] / RATE - 4.0) <= 0.1 and abs((loud[-1] - loud[0]) / RATE - 1.5) <= 0.1 and near(tone_hz(inside, 1000), quiet),
          "no cable in the jack and the PTT key pressed for 1.5 s: the recording holds that over, the microphone's tone on it, "
          "and silence around it", (loud[:1], loud[-1:], tone_hz(inside, 1000) if inside else None))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7740, help="the first of four ports to use")
    ap.add_argument("--keep", help="keep the recordings in this folder")
    ap.add_argument("--show", action="store_true", help="print what was measured")
    args = ap.parse_args()
    if ports.refuse(args.port, 4):
        return 3
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug

    out = args.keep or os.path.join(ROOT, "build", "tx_check_%d" % args.port)      # removed at the end
    os.makedirs(out, exist_ok=True)
    air_path = os.path.join(out, "air.wav")

    def start(port, extra):
        twin = subprocess.Popen([TWIN, "--fw", args.fw, "--flash", args.flash, "--uart-tcp", str(port), "--control-tcp",
                                 str(port + 1), "--run-ms", "3600000", "--quiet"] + extra, stderr=subprocess.DEVNULL)
        try:
            ctl = Control(port + 1)
            time.sleep(3.5)     # boot, in real time
            if twin.poll() is not None or "tx" not in ctl.report():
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
        twin, ctl = start(args.port, ["--air-out", air_path, "--mic", "tone:1000:%d" % QUIET])
    except (OSError, ValueError, KeyError) as e:
        print("HARNESS  the twin could not be started for the checks: %r" % (e,))
        return 3
    try:
        try:
            body(args, ctl, rfoundry_debug, air_path)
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
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d transmit checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
