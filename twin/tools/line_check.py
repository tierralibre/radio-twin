#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks the twin's model of the line that the DM-32UV's PTT key shares with the programming cable, against what
RadioFoundry measured on a radio (docs/spec/hardware-dm32.md 6.2) and against what its firmware reports of itself.

    line_check.py --fw IMAGE.bin --rf ../radiofoundry [--port N]

On the radio every 0 bit the computer sends pulls the PTT pin low; a real press grounds the line, which the UART
reads as one break and no good byte. The firmware counts what it sees: the low key scans it ignored (`ptt ign`),
the flagged characters (`ue`), the presses it took (`input.ptt_downs`). The checks read those counters:

  nothing on the cable        no low scan
  0xFF bytes back to back     the start bit alone is low: about 1 scan in 10 (measured on a radio: 21 of 300)
  0x00 bytes back to back     9 bit times in 10 are low (measured: 266 of 300)
  the debug link polled       some low scans, no press
  0x55 at 6000 baud           a 3 kHz square: flagged characters only, never a good byte, no press
  a press of one second       one break, one press; bytes sent into the held line never arrive
  the same, transmit allowed  the firmware keys the RF chip model for the press and returns to receive
Transmitting is inhibited for all but the last case (the firmware's own setting, RAM only), as RadioFoundry's
tests do. A twin transmits into nothing.

Exit status 0 only when every check passed. Environment: TWIN_DM32 names the twin binary.
"""
import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time

import ports

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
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

    def send(self, data):
        """Bytes from the computer onto the cable, back to back."""
        for i in range(0, len(data), 128):
            self.do("uart=" + data[i:i + 128].hex())


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7750)
    ap.add_argument("--show", action="store_true", help="print the counters after each case")
    args = ap.parse_args()
    if ports.refuse(args.port, 2):
        return 3
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug

    twin = subprocess.Popen([TWIN, "--fw", args.fw, "--flash", args.flash, "--uart-tcp", str(args.port), "--control-tcp",
                             str(args.port + 1), "--run-ms", "3600000", "--quiet"], stderr=subprocess.DEVNULL)
    try:
        ctl = Control(args.port + 1)
        time.sleep(3.5)     # boot, in real time
        url = "socket://127.0.0.1:%d" % args.port

        def counters():
            """What the firmware counted, and what the twin did."""
            for attempt in range(8):        # after noise the link's first frames may be lost: RadioFoundry's tests resync too
                try:
                    with rfoundry_debug.DebugLink(url) as link:
                        text = " ".join(link.diag()[1])
                        view = link.view()
                    break
                except rfoundry_debug.DebugLinkError:
                    if attempt == 7:
                        raise
                    time.sleep(0.3)
            m = re.search(r"ptt ign (\d+) st (\d+) nr (\d+)", text)
            ue = re.search(r"\bue (\d+)", text)
            r = ctl.report()["uart0"]
            c = {"ign": int(m.group(1)), "st": int(m.group(2)), "nr": int(m.group(3)), "ue": int(ue.group(1)),
                 "downs": int(view["input.ptt_downs"]), "state": view.get("state"), "tx_ms": int(view["tx_elapsed_ms"]),
                 "flagged": r["rx_flagged"], "breaks": r["rx_breaks"], "masked": r["host_bytes_into_held_ptt"],
                 "rx": r["rx_bytes"]}
            time.sleep(0.2)     # past the firmware's 50 ms guard after the last byte of the answer
            return c

        def case(name, action, seconds):
            before = counters()
            action()
            time.sleep(seconds)
            after = counters()
            d = {k: after[k] - before[k] for k in before if isinstance(before[k], int)}
            d["state"], d["st_now"] = after["state"], after["st"]
            if args.show:
                print("     %s: %s" % (name, d))
            return d

        with rfoundry_debug.DebugLink(url) as link:
            link.setting("tx_inhibit", 1)       # RAM only: a press, if one came, would transmit nothing
        time.sleep(0.2)

        # What the two reads of the counters themselves cost: they are traffic too.
        own = case("the two reads alone", lambda: None, 0.0)
        check(own["downs"] == 0 and own["ue"] == 0, "reading the counters makes no press and no flagged character", own)
        slack = own["ign"] + 3

        d = case("nothing", lambda: None, 3.0)
        check(d["ign"] <= slack and d["downs"] == 0 and d["ue"] == 0, "nothing on the cable: no low scan beyond the reads' own", d)

        n = int(3.0 * 11413)     # 3 s of characters at the rate the radio's UART is set to (divisor 46 of 84 MHz / 16)
        d = case("0xFF", lambda: ctl.send(b"\xff" * n), 3.3)
        check(10 <= d["ign"] - own["ign"] <= 50 and d["downs"] == 0 and d["ue"] == 0,
              "0xFF back to back for 3 s: about 1 key scan in 10 reads low (measured on a radio: 21 of 300), no press", d)

        d = case("0x00", lambda: ctl.send(b"\x00" * n), 3.3)
        check(240 <= d["ign"] - own["ign"] <= 300 and d["downs"] == 0 and d["ue"] == 0,
              "0x00 back to back for 3 s: about 9 scans in 10 read low (measured on a radio: 266 of 300), no press", d)

        def poll():
            end = time.monotonic() + 5
            with rfoundry_debug.DebugLink(url) as link:
                while time.monotonic() < end:
                    link.view(["link"])      # request after request, as a logging host does
        d = case("polling", poll, 0.3)
        # how many scans fall on a 0 bit of so little traffic is chance (a handful): shown, not judged
        check(d["downs"] == 0 and d["state"] != "tx",
              "the debug link polled for 5 s: no press (%d low scans ignored)" % max(0, d["ign"] - own["ign"]), d)

        def noise():
            ctl.do("uartbaud=6000")
            ctl.send(b"\x55" * 1200)      # 2 s of a 3 kHz square
            time.sleep(2.3)
            ctl.do("uartbaud=0")          # the computer is back at the radio's rate
        d = case("noise", noise, 0.3)
        check(d["flagged"] > 1000 and d["rx"] - own["rx"] == d["flagged"],
              "0x55 at 6000 baud for 2 s: the UART receives flagged characters only, never a good byte", d)
        check(d["ue"] > 1000, "and the firmware counts them as line errors", d)
        check(d["downs"] == 0 and d["state"] != "tx", "and takes no press from them", d)

        mid = {}

        def press():
            ctl.do("press=ptt")
            time.sleep(0.5)
            ctl.send(b"\xa5\x5a\x01\x00\x00\x00\x74\xf2" * 4)     # the computer talks into the held line
            mid["rf"] = ctl.report()["rf_chip"]["state"]
            time.sleep(0.5)
            ctl.do("release=ptt")
        rf_idle = ctl.report()["rf_chip"]["state"]
        d = case("press, transmitting inhibited", press, 0.5)
        check(d["downs"] == 1, "a press of one second: the firmware takes exactly one press", d)
        check(d["breaks"] == 1 and d["ue"] >= 1, "the UART reads it as one break, which the firmware counts", d)
        check(d["masked"] == 32 and d["rx"] - own["rx"] == 1,
              "the 32 bytes the computer sent into the held line never reached the UART", d)
        check(d["tx_ms"] == 0 and mid["rf"] == rf_idle, "transmitting is inhibited: the RF chip stays in receive", (d, mid, rf_idle))

        with rfoundry_debug.DebugLink(url) as link:
            link.setting("tx_inhibit", 0)
        time.sleep(0.2)
        d = case("press", press, 0.5)
        check(d["downs"] == 1 and 800 <= d["tx_ms"] <= 1200 and mid["rf"] != rf_idle,
              "the same press with transmitting allowed keys the radio for about a second", (d, mid, rf_idle))
        check(ctl.report()["rf_chip"]["state"] == rf_idle and d["state"] == "idle", "and it is back in receive after", d)
        r = ctl.report()
        check(not r["exceptions"] and r["unmapped_accesses"] == 0, "no CPU exception, no access to nothing", (r["exceptions"], r["unmapped"]))
        ctl.cmd("quit")
    except Exception as e:  # noqa: BLE001  a radio that stops answering is a finding, whatever the error's type
        check(False, "the run reached its end", "%s: %s" % (type(e).__name__, e))
        twin.terminate()
    finally:
        try:
            twin.wait(10)
        except subprocess.TimeoutExpired:
            twin.kill()
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d line checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
