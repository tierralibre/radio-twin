#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks what the vendor's firmware uses of the chip and RadioFoundry's does not: the real-time clock on its I2C
master, the eFuse on SPI master 3, and a PLL register that is cleared and written again while the chip runs from
the PLL.

    rtc_check.py --fw IMAGE.bin --rf ../radiofoundry [--port N] [--show]

RadioFoundry's firmware for this radio touches neither (the first check says so, and will say when that changes).
So the checks work both through the firmware's own debug pokes, register by register, in the order RadioFoundry's
notes give for them:

  hardware-dm32.md 3.3      I2C master 2 at 0x14080000 and its registers; the clock at address 0x70; how one clock
                            register is written and read; the clock's registers: the time now (seconds, minutes,
                            hours, a 16-bit day count), the time to load, the control register (run, load, interrupt
                            enable) and the flag that marks the time valid. The clock has its own crystal and a coin
                            cell
  hardware-dm32.md 3.2      the SPI master's registers
  hardware-dm1801pro.md 6.3 SPI master 3 clocks eight bytes in from the eFuse
  hardware-dm32.md 1.1      the PLL register's fields (24 MHz / 1 x 28 / 2 / 2 = 168 MHz)
  a DM-32UV's own firmware  (run as a black box, 2026-12-19) writes 0 to the PLL register and then its setting again,
                            while the chip runs from the PLL; RadioFoundry goes to the oscillator first

The model's own part, assumed and listed in SPEC.md: a transfer takes no time; a load starts a new second; the
eFuse gives its eight bytes from the first at every chip select; what a radio's eFuse holds (--efuse sets it); a
PLL whose register holds no setting runs on as it was.

Exit status 0 when every check passed, 1 when one failed, 3 when the twin could not be started (no check ran).
Environment: TWIN_DM32 names the twin binary.
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import time

import ports

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))

I2C = 0x14080000
CON, TAR, DATA, HCNT, LCNT, MASK, RX_TL, TX_TL, CLR, ENABLE, STATUS, ENABLE_STATUS, START = (
    0x00, 0x04, 0x10, 0x1C, 0x20, 0x30, 0x38, 0x3C, 0x40, 0x6C, 0x70, 0x9C, 0xA0)
SPI3 = 0x14150000
PLL_REG, PLL_168 = 0x11000010, 1 << 18 | 28 << 6 | 2 << 3 | 2
CTRLR0, SSIENR, SER, SR, DR = 0x00, 0x08, 0x10, 0x28, 0x60
SEC, MIN, HOUR, DAY_L, DAY_H = 0x00, 0x01, 0x02, 0x03, 0x04
LOAD_SEC, LOAD_MIN, LOAD_HOUR, LOAD_DAY_L, LOAD_DAY_H, CCR, VSTAT = 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12
START_DAY, START_TIME = 20000, (12, 34, 50)
EFUSE = "0123456789abcdef"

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
        end = time.monotonic() + seconds
        while True:
            r = self.report()
            if test(r):
                return r
            if time.monotonic() > end:
                return None
            time.sleep(0.02)


class Bus:
    """The clock's bus, worked register by register through the firmware's debug pokes, as the notes give it."""

    def __init__(self, link):
        self.link = link

    def w(self, off, value):
        self.link.mem_arm()
        self.link.mem_write(I2C + off, value)

    def r(self, off):
        return self.link.mem_read(I2C + off)[0]

    def set_up(self):
        for off, value in ((ENABLE, 0), (CON, 0x65), (MASK, 0x40), (HCNT, 0x61), (LCNT, 0x68), (TX_TL, 6), (RX_TL, 6)):
            self.w(off, value)

    def write(self, reg, value, tar=0x70):
        """One clock register written; whether the port's flags went as the notes say they do."""
        self.w(ENABLE, 0)
        self.r(CLR)
        self.w(TAR, tar)
        self.w(ENABLE, 1)
        self.w(DATA, reg)
        self.w(DATA, value)
        self.w(START, 1)
        sent = (self.r(STATUS) & 0x05) == 0x04
        self.w(START, 0)
        self.w(ENABLE, 0)
        return sent and not (self.r(ENABLE_STATUS) & 1)

    def read(self, reg, tar=0x70):
        """One clock register read: (value or None, the receive flag before the read, and after)."""
        for _ in range(32):
            if not self.r(STATUS) & 0x08:
                break
            self.r(DATA)
        self.w(ENABLE, 0)
        self.r(CLR)
        self.w(TAR, tar)
        self.w(ENABLE, 1)
        self.w(DATA, reg)
        self.w(DATA, 0x100)
        self.queued = self.r(STATUS)        # two bytes wait, nothing has gone out yet
        self.w(START, 1)
        before = bool(self.r(STATUS) & 0x08)
        value = self.r(DATA) if before else None
        after = bool(self.r(STATUS) & 0x08)
        self.w(START, 0)
        self.w(ENABLE, 0)
        return value, before, after

    def now(self):
        """(day, hour, minute, second), read register by register; again when a second ended meanwhile."""
        for _ in range(4):
            s0 = self.read(SEC)[0]
            got = (self.read(DAY_L)[0] | self.read(DAY_H)[0] << 8, self.read(HOUR)[0], self.read(MIN)[0], s0)
            if self.read(SEC)[0] == s0:
                return got
        return got


def stamp(day, h, m, s):
    return day * 86400 + h * 3600 + m * 60 + s


def told(r):
    """The clock's time as the report's words give it, in seconds."""
    h, m, s = (int(x) for x in r["rtc"]["time"].split(":"))
    return stamp(r["rtc"]["day"], h, m, s)


def in_step(r, base):
    """The clock stands exactly where its start and the twin's time put it. The report gives both at one instant."""
    v = r["virtual_seconds"]
    d = r["rtc"]["seconds"] - base
    return told(r) == r["rtc"]["seconds"] and (d == int(v) or (abs(v - round(v)) < 0.002 and abs(d - v) < 1.002))


def body(args, ctl, rfoundry_debug, url):
    base = stamp(START_DAY, *START_TIME)
    r = ctl.report()
    check(r["rtc"]["running"] and r["rtc"]["valid"] and in_step(r, base) and r["rtc"]["day"] == START_DAY,
          "a clock that was set before (--rtc): it runs, its time is marked valid, and it stands where its start and "
          "the time since put it", (r["virtual_seconds"], r["rtc"]))
    check(r["rtc"]["bus"]["transfers"] == 0 and r["efuse"]["frames"] == 0 and r["efuse"]["bytes"] == EFUSE,
          "RadioFoundry's firmware has touched neither the clock nor the eFuse by itself", (r["rtc"]["bus"], r["efuse"]))

    link = rfoundry_debug.DebugLink(url)
    bus = Bus(link)
    bus.set_up()
    got = bus.now()
    r = ctl.report()
    want = r["rtc"]["seconds"]
    if args.show:
        print("      read by hand: day %d %02d:%02d:%02d; the twin says day %d %s" % (*got, r["rtc"]["day"], r["rtc"]["time"]))
    check(0 <= want - stamp(*got) <= 2 and in_step(r, base),
          "read register by register as the notes give it: seconds, minutes, hours and the day count are the clock's",
          (got, r["rtc"]))
    ctl.until(lambda x: x["rtc"]["seconds"] - base >= 12, 14.0)     # 12:34:50 and 12 s: the minute has turned
    got = bus.now()
    r = ctl.report()
    check(got[0] == START_DAY and got[1:3] == (12, 35) and got[3] < 30 and in_step(r, base) and r["rtc"]["time"][:5] == "12:35",
          "ten seconds later the minute has turned: 12:35, on the bus and in the twin's report", (got, r["rtc"]["time"]))

    v, before, after = bus.read(HOUR)
    flags = bus.write(LOAD_SEC, 7)
    back = bus.read(LOAD_SEC)[0]
    check(v == 12 and (bus.queued & 0x0E) == 0x02 and before and not after and flags and back == 7,
          "the port's flags go as the notes say: nothing goes out before the start bit; receive-not-empty from the transfer "
          "until the byte is read; after a write the transmit side is empty and idle, and the port reads disabled once it "
          "is turned off", (v, hex(bus.queued), before, after, flags, back))

    # ---- loading a time ----
    bus.write(VSTAT, 0)
    r0 = ctl.report()
    for reg, value in ((LOAD_SEC, 58), (LOAD_MIN, 59), (LOAD_HOUR, 23), (LOAD_DAY_L, 12345 & 0xFF), (LOAD_DAY_H, 12345 >> 8)):
        bus.write(reg, value)
    held = ctl.report()
    bus.write(CCR, 0x07)
    ccr = bus.read(CCR)[0]
    got = bus.now()
    bus.write(VSTAT, 1)
    r1 = ctl.report()
    check(not r0["rtc"]["valid"] and in_step(held, base) and ccr == 0x03 and got[0] in (12345, 12346) and
          0 <= stamp(*got) - stamp(12345, 23, 59, 58) <= 3 and r1["rtc"]["valid"] and r1["rtc"]["loads"] == 1 and r1["rtc"]["running"],
          "a time loaded as the notes give it (valid flag off, the five load registers, control 0x07, valid flag on): the "
          "clock goes on from that time only at the load, the load bit clears itself, and the time is marked valid again",
          (r0["rtc"], held["rtc"]["time"], ccr, got, r1["rtc"]))
    r = ctl.until(lambda x: x["rtc"]["seconds"] >= stamp(12346, 0, 0, 2), 6.0)
    got = bus.now()
    check(r is not None and got[0] == 12346 and got[1:3] == (0, 0) and got[3] < 30 and told(r) == r["rtc"]["seconds"] and
          r["rtc"]["day"] == 12346 and r["rtc"]["time"][:5] == "00:00",
          "two seconds on, midnight has passed: the day count is one more and the time 00:00", (got, r and r["rtc"]))

    # ---- stopped and started ----
    a = ctl.report()
    time.sleep(1.0)
    b = ctl.report()
    bus.write(CCR, 0x01)
    c = ctl.report()
    time.sleep(2.2)
    d = ctl.report()
    stopped = bus.now()
    bus.write(CCR, 0x03)
    time.sleep(2.2)
    e = ctl.report()
    ran = (b["rtc"]["seconds"] - a["rtc"]["seconds"], b["virtual_seconds"] - a["virtual_seconds"])
    check(abs(ran[0] - ran[1]) <= 1.0 and not c["rtc"]["running"] and 0 <= c["rtc"]["seconds"] - b["rtc"]["seconds"] <= 2 and
          d["rtc"]["seconds"] == c["rtc"]["seconds"] and
          stamp(*stopped) == c["rtc"]["seconds"] and e["rtc"]["running"] and 1 <= e["rtc"]["seconds"] - d["rtc"]["seconds"] <= 4,
          "the run bit: cleared, the clock stands still where it was and reads the same two seconds later; set again, it "
          "goes on from there", (ran, b["rtc"]["seconds"], c["rtc"], d["rtc"]["seconds"], stopped, e["rtc"]["seconds"]))

    # ---- what is not the clock ----
    before_r = ctl.report()
    v = bus.read(SEC, tar=0x50)[0]
    bus.write(CCR, 0x00, tar=0x50)
    bus.write(0x1E, 0x5A)
    after_r = ctl.report()
    check(v == 0xFF and after_r["rtc"]["running"] and after_r["rtc"]["bus"]["to_no_device"] - before_r["rtc"]["bus"]["to_no_device"] == 4 and
          after_r["rtc"]["writes_to_other_registers"] - before_r["rtc"]["writes_to_other_registers"] == 1,
          "another address on the bus reaches no device (it reads FF, its four bytes are counted, and the clock runs on); "
          "a write to a clock register the notes do not name is counted",
          (v, before_r["rtc"]["bus"], after_r["rtc"]["bus"], after_r["rtc"]["writes_to_other_registers"], after_r["rtc"]["running"]))

    # ---- the eFuse ----
    def spi(off, value):
        link.mem_arm()
        return link.mem_write(SPI3 + off, value)

    spi(SSIENR, 0)
    spi(CTRLR0, 0x47)           # 8-bit frames, mode 1, send and receive
    spi(SSIENR, 1)
    spi(SER, 1)
    first = [spi(DR, 0) & 0xFF for _ in range(8)]       # the firmware reads the register back: that is the byte clocked in
    more = [spi(DR, 0) & 0xFF for _ in range(2)]
    spi(SER, 0)
    spi(SER, 1)
    again = [spi(DR, 0) & 0xFF for _ in range(3)]
    spi(SER, 0)
    spi(SSIENR, 0)
    r = ctl.report()
    want = list(bytes.fromhex(EFUSE))
    check(first == want and more == want[:2] and again == want[:3] and r["efuse"]["frames"] == 13,
          "SPI master 3 clocks the eFuse's eight bytes in, one a frame, from the first at every chip select",
          (bytes(first).hex(), bytes(more).hex(), bytes(again).hex(), r["efuse"]))

    # ---- the PLL register, rewritten in use ----
    c0 = ctl.report()["clock"]
    link.mem_arm()
    link.mem_write(PLL_REG, 0)
    mid_r = ctl.report()
    c1 = mid_r["clock"]
    link.mem_arm()
    link.mem_write(PLL_REG, 0)          # cleared once more: still the one rewrite
    again = ctl.report()["clock"]["pll_rewritten_in_use"]
    link.mem_arm()
    back = link.mem_write(PLL_REG, PLL_168)
    time.sleep(1.0)
    end_r = ctl.report()
    c2 = end_r["clock"]
    rate = (end_r["rtc"]["seconds"] - mid_r["rtc"]["seconds"], end_r["virtual_seconds"] - mid_r["virtual_seconds"])
    check(c0["cpu_hz"] == 168000000 and not c0["pll_setting_blank"] and c1["pll_setting_blank"] and c1["cpu_hz"] == 168000000 and
          c1["apb_hz"] == c0["apb_hz"] and c1["pll_rewritten_in_use"] == c0["pll_rewritten_in_use"] + 1 == again and back == PLL_168 and
          not c2["pll_setting_blank"] and c2["pll_rewritten_in_use"] == c1["pll_rewritten_in_use"] and c2["cpu_hz"] == 168000000 and
          c2["unsupported"] == c0["unsupported"] == 0 and c2["changes"] == c0["changes"] and abs(rate[0] - rate[1]) <= 1.0,
          "the PLL register cleared and written again while the chip runs from the PLL, as the vendor's firmware does it: "
          "the clocks run on as they were, the link stays up, and the twin counts it without calling it outside its model",
          (c0, c1, again, c2, hex(back), rate))
    link.mem_arm()
    link.mem_write(PLL_REG, 1 << 18 | 29 << 6 | 2 << 3 | 2)       # 174 MHz: not a whole fraction of the model's 168 MHz
    c3 = ctl.report()["clock"]
    link.mem_arm()
    link.mem_write(PLL_REG, PLL_168)
    c4 = ctl.report()["clock"]
    check(c3["unsupported"] == 1 and not c3["pll_setting_blank"] and c3["pll_rewritten_in_use"] == c2["pll_rewritten_in_use"] and
          c4["unsupported"] == 1 and c4["cpu_hz"] == 168000000,
          "a PLL setting the model cannot run at (174 MHz) is counted as outside the model, not as a rewrite", (c3, c4))

    # ---- the coin cell ----
    link.close()
    off_base = ctl.report()
    ctl.do("knob=off")
    gone = ctl.until(lambda x: not x["power"]["on"], 5.0)
    time.sleep(2.5)
    dark = ctl.report()
    ctl.do("knob=on")
    time.sleep(4.0)
    link = rfoundry_debug.DebugLink(url)
    link.mem_arm()              # the firmware takes memory reads too only while armed
    con = link.mem_read(I2C + CON)[0]
    back_r = ctl.report()
    link.close()
    kept = (back_r["rtc"]["seconds"] - off_base["rtc"]["seconds"], back_r["virtual_seconds"] - off_base["virtual_seconds"])
    check(gone is not None and dark["rtc"]["seconds"] > off_base["rtc"]["seconds"] and abs(kept[0] - kept[1]) <= 1.0 and kept[0] >= 6 and
          back_r["rtc"]["running"] and back_r["rtc"]["valid"] and back_r["rtc"]["loads"] == 1 and con == 0 and back_r["resets"]["power_on"] == 2,
          "the radio switched off and on again: the clock ran on its coin cell all the while and kept its valid flag; "
          "the port it is on was reset with the chip", (gone is not None, kept, con, back_r["rtc"], back_r["resets"]))
    check(not back_r["exceptions"] and back_r["unmapped_accesses"] == 0 and told(back_r) == back_r["rtc"]["seconds"],
          "no CPU exception, no access to an address nothing answers at",
          (back_r["exceptions"], back_r["unmapped"]))


def fresh(ctl, rfoundry_debug, url):
    """A twin started without --rtc and --efuse."""
    time.sleep(1.5)
    r = ctl.report()
    link = rfoundry_debug.DebugLink(url)
    bus = Bus(link)
    bus.set_up()
    got = bus.now()
    vstat = bus.read(VSTAT)[0]
    link.mem_arm()
    for off, value in ((SSIENR, 0), (CTRLR0, 0x47), (SSIENR, 1), (SER, 1)):
        link.mem_write(SPI3 + off, value)
    fuse = [link.mem_write(SPI3 + DR, 0) & 0xFF for _ in range(8)]
    link.close()
    r2 = ctl.report()
    check(not r["rtc"]["running"] and not r["rtc"]["valid"] and r["rtc"]["seconds"] == 0 and r2["rtc"]["seconds"] == 0 and
          got == (0, 0, 0, 0) and vstat == 0 and r["virtual_seconds"] > 4,
          "a clock that was never set: it stands at day 0, 00:00:00, and its time is not marked valid", (r["rtc"], got, vstat))
    check(fuse == [0] * 8 and r2["efuse"]["bytes"] == "0" * 16 and not r2["exceptions"] and r2["unmapped_accesses"] == 0,
          "an eFuse nobody described: eight bytes of 00, and no access to an address nothing answers at", (fuse, r2["efuse"]))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7780, help="the first of four ports to use")
    ap.add_argument("--show", action="store_true", help="print what was read")
    args = ap.parse_args()
    if ports.refuse(args.port, 4):
        return 3
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug

    def start(port, extra):
        twin = subprocess.Popen([TWIN, "--fw", args.fw, "--flash", args.flash, "--uart-tcp", str(port), "--control-tcp",
                                 str(port + 1), "--run-ms", "3600000", "--quiet"] + extra, stderr=subprocess.DEVNULL)
        try:
            ctl = Control(port + 1)
            time.sleep(3.5)     # boot, in real time
            if twin.poll() is not None or "rtc" not in ctl.report():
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
        twin, ctl = start(args.port, ["--rtc", "%d,%02d:%02d:%02d" % (START_DAY, *START_TIME), "--efuse", EFUSE])
    except (OSError, ValueError, KeyError) as e:
        print("HARNESS  the twin could not be started for the checks: %r" % (e,))
        return 3
    try:
        try:
            body(args, ctl, rfoundry_debug, "socket://127.0.0.1:%d" % args.port)
        finally:
            stop(twin, ctl)
        twin, ctl = start(args.port + 2, [])
        try:
            fresh(ctl, rfoundry_debug, "socket://127.0.0.1:%d" % (args.port + 2))
        finally:
            stop(twin, ctl)
    except Exception as e:      # the twin was up: whatever stopped the checks is a finding about it
        check(False, "the checks ran to their end", repr(e))
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d clock and eFuse checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
