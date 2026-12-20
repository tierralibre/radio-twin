#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Rehearses on the twin what is later done to a real DM-32UV, with RadioFoundry's own tools, unchanged, on the other
end of the cable: the backup through the chip's boot ROM, an install through it, and the vendor's update mode.

    rehearse.py --rf ../radiofoundry [--fw IMAGE.bin] [--only backup,slow,window,procedure,install,update]
                [--port N] [--out DIR]

Scenes:
    backup         stubtool.py reads both memories of a switched-off radio that is then switched on; the files are
                   compared with the twin's flash byte for byte; a second pass by checksum; one changed byte in a
                   copy is noticed; the radio is switched off and on and starts its firmware
    backup-quick   the program memory only (what rehearse_mutate.py runs for each planted defect)
    slow           the program memory with --slow-cable (the answer sent all along, as the web installer does),
                   then out of loader mode by a restart sent from the computer
    window         a boot ROM that stops waiting at once: the tool must fail and nothing may be loaded
    procedure      loop/backup_radio.py, the one command for the day of the real backup: read, the radio's own
                   checksums, a second read, the checksum list, files closed against writing; a second run into
                   the same folder is refused
    install        stubtool.py --write-app over a radio that holds the vendor's firmware: the tool refuses the
                   application alone (it takes the vendor firmware's first word for the sign of a RadioFoundry first
                   stage) and nothing is written; with --replace-stage it installs, then its restart. This is the
                   route for a radio whose update mode is gone. The first install on a radio is "update", below
    update         the vendor's update mode (PTT and SK1 held at power-on): serial_loader.py writes RadioFoundry,
                   the radio starts it; then the first application area is written back the same way
    update-quick   a 48 KB image through update mode (for rehearse_mutate.py)
    probe          the look at the vendor's loader that comes before the first write on a radio: update mode,
                   serial_loader.py --probe (it identifies the loader and writes nothing), a second probe in the
                   same power-on (the loader answers only once: it must fail and write nothing), then off and on
                   without the keys: the firmware in the flash starts as before
    interrupted    an install through update mode cut off a third of the way (the tool killed, as when the plug
                   slips): the loader is untouched, the radio is switched on without the keys (whatever half a
                   firmware does), then update mode again, the whole install, and back to the backup's contents
    rom-back       the way back without update mode: stubtool.py writes the backup's application area through the
                   boot ROM over a radio that holds RadioFoundry; the program flash is the backup again

The tool's own verdict is not taken as proof: every scene compares what the twin's chips hold, and reads the twin's
record of what was done to them (erases, programs, writes to the vendor's loader, accesses to nothing).
The "stock" radio in these scenes holds bytes from a fixed pseudo-random sequence where a real one holds the vendor's
firmware (tools/make_progmem.py): no vendor code is used.

Exit status 0 only when every check passed, 3 when a scene could not be set up at all (a port in use, no twin
binary). Environment: TWIN_DM32 names the twin binary (default build/twin-dm32).
"""
import argparse
import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_progmem  # noqa: E402

TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
OUT = os.path.join(ROOT, "build", "rehearse")
APP, SIZE, FACTORY_END = 0xC000, 0x100000, 0x700000
PING, PONG = bytes.fromhex("A55A0100000074F2"), bytes.fromhex("a55a8100010000bdae")

results = []
live = []          # every process a scene started: none may outlive it (a left-over twin keeps its ports)


class HarnessError(Exception):
    """The rehearsal itself could not run (not a finding about the twin)."""


def reap():
    for p in live:
        if p.poll() is None:
            p.terminate()
            try:
                p.wait(3)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
    del live[:]


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or not detail else "  [%s]" % str(detail)[:300]), flush=True)
    return bool(ok)


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


class Twin:
    """A running twin and its control channel."""

    def __init__(self, name, args, ctl_port):
        self.dir = os.path.join(OUT, name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.report_path = os.path.join(self.dir, "twin.json")
        self.final_progmem = os.path.join(self.dir, "twin_progmem_end.bin")
        self.final_flash = os.path.join(self.dir, "twin_flash_end.bin")
        cmd = [TWIN, *args, "--control-tcp", str(ctl_port), "--run-ms", "3600000", "--quiet", "--report", self.report_path,
               "--progmem-out", self.final_progmem, "--flash-out", self.final_flash]
        self.log = open(os.path.join(self.dir, "twin.log"), "w")
        self.proc = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT)
        live.append(self.proc)
        self.sock = None
        end = time.monotonic() + 5
        while self.sock is None:
            try:
                self.sock = socket.create_connection(("127.0.0.1", ctl_port), timeout=5)
            except OSError:
                if time.monotonic() > end or self.proc.poll() is not None:
                    raise HarnessError("the twin did not start: %s" % open(self.log.name).read().strip()[:200])
                time.sleep(0.05)
        # A port that takes a connection is not yet this twin: a left-over one may hold it. Ours answers and lives.
        try:
            self.report()
        except (OSError, RuntimeError, ValueError) as e:
            raise HarnessError("no answer on the control port %d: %s" % (ctl_port, e))
        if self.proc.poll() is not None:
            raise HarnessError("the twin did not start: %s" % open(self.log.name).read().strip()[:200])

    def cmd(self, line):
        self.sock.sendall(line.encode() + b"\n")
        buf = b""
        while not buf.endswith(b"\n.\n"):
            part = self.sock.recv(65536)
            if not part:
                raise RuntimeError("the twin closed its control channel")
            buf += part
        return buf[:-2].decode()

    def do(self, action):
        if self.cmd(action).strip() != "ok":
            raise RuntimeError("the twin refused: %s" % action)

    def report(self):
        return json.loads(self.cmd("report"))

    def wait(self, cond, timeout):
        end = time.monotonic() + timeout
        while True:
            r = self.report()
            if cond(r) or time.monotonic() > end:
                return cond(r), r
            time.sleep(0.1)

    def stop(self):
        """Ends the run; the last report (the twin may already have stopped by itself)."""
        try:
            if self.proc.poll() is None:
                self.cmd("quit")
        except (OSError, RuntimeError):
            pass
        try:
            self.proc.wait(15)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.log.close()
        if self.sock:
            self.sock.close()
        return json.load(open(self.report_path))


class Tools:
    def __init__(self, rf):
        self.rf = rf
        home = os.path.join(ROOT, "build", "home")      # the tool keeps a small cache under the home directory
        os.makedirs(home, exist_ok=True)
        self.env = dict(os.environ, HOME=home, PYTHONUNBUFFERED="1")

    def start(self, script, args, log_path):
        log = open(log_path, "w")
        p = subprocess.Popen([sys.executable, os.path.join(self.rf, script), *args], cwd=self.rf, env=self.env,
                             stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        live.append(p)
        return p, log

    def run(self, script, args, log_path, timeout=900):
        p, log = self.start(script, args, log_path)
        try:
            rc = p.wait(timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            rc = -1
        log.close()
        return rc, open(log_path, errors="replace").read().replace("\r", "\n")


def wait_text(path, text, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if os.path.exists(path) and text in open(path, errors="replace").read():
            return True
        time.sleep(0.05)
    return False


def ping_tcp(port, timeout=10):
    """True when the firmware answers the debug link's PING on the cable."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1) as s:
                s.settimeout(0.5)
                s.sendall(PING)
                got = b""
                try:
                    while len(got) < 4096 and PONG not in got:
                        part = s.recv(256)
                        if not part:
                            break
                        got += part
                except socket.timeout:
                    pass
                if PONG in got:
                    return True
        except OSError:
            pass
        time.sleep(0.3)
    return False


def ping_serial(device, timeout=10):
    import serial
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        with serial.Serial(device, 115200, timeout=0.5) as s:
            s.reset_input_buffer()
            s.write(PING)
            got = s.read(64)
            if PONG in got:
                return True
        time.sleep(0.3)
    return False


def quiet(r, where, ran_unknown_code=False):
    """What every scene expects of the twin's own record."""
    pf = r["program_flash"]
    if not ran_unknown_code:
        check(not r["exceptions"] and r["unmapped_accesses"] == 0, "%s: no CPU exception, no access to nothing" % where,
              (r["exceptions"], r["unmapped"]))
        check(all(v == 0 for v in r["cpu_open_questions"].values()), "%s: no open CPU question came up" % where,
              r["cpu_open_questions"])
    check(r["uart0"]["rx_overruns"] == 0, "%s: no byte from the cable was lost" % where, r["uart0"]["rx_overruns"])
    check(pf["port_receive_waits"] == 0 and pf["port_receive_overflows"] == 0 and pf["port_frames_in_quad_mode"] == 0
          and pf["reads_while_unreachable"] == 0 and r["spi0"]["receive_waits"] == 0 and r["spi0"]["receive_overflows"] == 0,
          "%s: the flash ports were used inside what the model covers" % where, (pf, r["spi0"]))
    check(r["clock"]["unsupported"] == 0 and r["clock"]["switched_to_unlocked_pll"] == 0 and not r["clock"]["pll_setting_blank"],
          "%s: the clocks stayed inside what the model covers" % where, r["clock"])
    check(pf["writes_below_0xC000"] == 0, "%s: nothing wrote to the vendor's loader" % where, pf["writes_below_0xC000"])
    check(r["data_flash"]["writes_below_0x700000"] == 0, "%s: nothing wrote to the factory data" % where)


def led_story(twin, name):
    """What a person at the radio sees, against RadioFoundry's user guide ("What the LED means")."""
    time.sleep(2.6)     # the three flashes, a pause, then at least two phases of the slow blink
    h = twin.report()["leds"]["history_ms"]
    runs = []           # each phase and how long it lasted
    for i, (at, color) in enumerate(h[:-1]):
        ms = h[i + 1][0] - at
        if ms < 20:     # the two pins change a moment apart: nobody sees a millisecond of one color
            continue
        if runs and runs[-1][0] == color:
            runs[-1] = (color, runs[-1][1] + ms)
        else:
            runs.append((color, ms))
    fast = sum(1 for color, ms in runs if color in ("yellow", "off") and 100 <= ms <= 150)
    greens = [ms for color, ms in runs if color == "green"]
    after = runs[max(i for i, (color, ms) in enumerate(runs) if color == "green") + 2:] if greens else []   # past the pause
    check(fast >= 10, "%s: the LED blinked yellow in eighth-of-a-second phases while data moved" % name, runs[-30:])
    check(len(greens) == 3 and all(120 <= ms <= 180 for ms in greens), "%s: three green flashes when it was done" % name, runs[-12:])
    check(len(after) >= 2 and all(color in ("yellow", "off") and 450 <= ms <= 550 for color, ms in after),
          "%s: then the slow yellow blink of loader mode again" % name, runs[-6:])


def scene_backup(t, name, quick=False, slow=False):
    progmem, flash, port, ctl = t["progmem_rf"], t["flash"], t["port"], t["port"] + 1
    twin = Twin(name, ["--progmem", progmem, "--flash", flash, "--boot", "rom", "--knob", "off", "--uart-tcp", str(port)], ctl)
    url = "socket://127.0.0.1:%d" % port
    out_p, out_q = os.path.join(twin.dir, "progmem.bin"), os.path.join(twin.dir, "q128.bin")
    args = [url, "--board", "dm32", "--progmem", out_p] + ([] if quick else ["--q128", out_q]) + (["--slow-cable"] if slow else [])
    log = os.path.join(twin.dir, "tool.log")
    p, f = t["tools"].start("stub/stubtool.py", args, log)
    check(wait_text(log, "switch it on", 20), "%s: the tool asks for the radio to be switched on" % name)
    twin.do("knob=on")
    try:
        rc = p.wait(900)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = -1
    f.close()
    text = open(log, errors="replace").read()
    check(rc == 0, "%s: the tool finished without an error" % name, text[-300:])
    led_story(twin, name)
    check("boot ROM answered" in text and "clock 24.0 MHz" in text,
          "%s: the stub came up through the boot ROM and its clock measures 24.0 MHz" % name)
    check("program flash JEDEC ID c84014" in text, "%s: the program flash names itself" % name)
    check(os.path.exists(out_p) and read(out_p) == read(progmem),
          "%s: the program memory file is the twin's program flash, byte for byte" % name)
    sha = hashlib.sha256(read(progmem)).hexdigest()
    check("sha256 " + sha in text, "%s: the tool prints the SHA-256 of what the twin holds" % name)
    if not quick:
        check("data flash JEDEC ID 852018" in text, "%s: the data flash names itself" % name)
        check(os.path.exists(out_q) and read(out_q) == read(flash),
              "%s: the data memory file is the twin's data flash, byte for byte" % name)
    r = twin.report()
    rom = r["boot"]["rom"]
    check(rom["greetings"] == 1 and rom["answers"] == 1 and rom["gave_up"] == 0 and rom["starts"] == 1
          and rom["blocks"] >= 28 and rom["bad_addresses"] == 0, "%s: one greeting, one answer, the stub loaded and started" % name, rom)
    if slow:
        check(rom["dropped_before_greeting"] > 0, "%s: answers sent before the greeting were dropped, as on the radio" % name, rom)
    else:
        check(rom["not_acknowledged"] == 0 and rom["stray_bytes"] == 0, "%s: the boot ROM refused nothing" % name, rom)
    check(r["clock"]["cpu_hz"] == 24000000 and r["clock"]["apb_hz"] == 24000000, "%s: the chip ran on the 24 MHz oscillator" % name, r["clock"])
    check(r["program_flash"]["programs"] == 0 and r["program_flash"]["erases"] == 0 and r["data_flash"]["programs"] == 0
          and r["data_flash"]["erases"] == 0, "%s: the backup erased and programmed nothing" % name,
          (r["program_flash"], r["data_flash"]))
    quiet(r, name)
    if not quick:
        rc, text = t["tools"].run("stub/stubtool.py", [url, "--attach", "--board", "dm32", "--verify-progmem", out_p,
                                                       "--verify-q128", out_q], os.path.join(twin.dir, "verify.log"))
        check(rc == 0, "%s: a second pass by checksum agrees with both files" % name, text[-300:])
        bad = bytearray(read(out_p))
        bad[0x54321] ^= 0x01
        bad_path = os.path.join(twin.dir, "progmem_one_bit_off.bin")
        write(bad_path, bad)
        rc, text = t["tools"].run("stub/stubtool.py", [url, "--attach", "--board", "dm32", "--verify-progmem", bad_path],
                                  os.path.join(twin.dir, "verify_bad.log"))
        # the tool reports a difference in its text and still exits 0
        check("1 sectors differ, first at 0x54000" in text, "%s: the checksum pass notices a file with one bit changed" % name, text[-200:])
        # the person switches the radio off and on: it starts its firmware as before
        twin.do("knob=off")
        ok, r = twin.wait(lambda r: not r["power"]["on"], 5)
        check(ok, "%s: knob off, the radio in loader mode loses power" % name, r["power"])
        twin.do("knob=on")
        ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu" and r["display"]["on"], 15)
        check(ok, "%s: knob on, the radio starts its firmware and the display comes on" % name, r["boot"])
        check(ping_tcp(port), "%s: the firmware answers on the cable again" % name)
    if slow:
        # the other way out of loader mode, the one the user guide prefers: a restart sent from the computer
        rc, text = t["tools"].run("stub/stubtool.py", [url, "--attach", "--board", "dm32", "--boot", "reset"],
                                  os.path.join(twin.dir, "leave.log"))
        check(rc == 0, "%s: the tool leaves loader mode with a restart" % name, text[-300:])
        ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu" and r["display"]["on"] and r["resets"]["soft"] == 1, 20)
        check(ok, "%s: the radio restarts into its firmware and the display comes on" % name, (r["boot"], r["resets"]))
        check(ping_tcp(port), "%s: the firmware answers on the cable again" % name)
    r = twin.stop()
    check(read(twin.final_progmem) == read(progmem), "%s: the program flash is as it was" % name)
    check(read(twin.final_flash)[:FACTORY_END] == read(flash)[:FACTORY_END], "%s: the factory part of the data flash is as it was" % name)


def scene_procedure(t):
    """The one command meant for the day of the real backup, loop/backup_radio.py, with a twin as the radio."""
    name, port, ctl = "procedure", t["port"], t["port"] + 1
    progmem, flash = t["progmem_rf"], t["flash"]
    twin = Twin(name, ["--progmem", progmem, "--flash", flash, "--boot", "rom", "--knob", "off", "--uart-tcp", str(port)], ctl)
    url, out = "socket://127.0.0.1:%d" % port, os.path.join(twin.dir, "backup")
    helper = [sys.executable, os.path.join(ROOT, "..", "loop", "backup_radio.py"), url, "--out", out]
    log = os.path.join(twin.dir, "helper.log")
    with open(log, "w") as f:
        p = subprocess.Popen(helper, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        live.append(p)
        check(wait_text(log, "switch it on", 20), "%s: it asks for the radio to be switched on" % name)
        twin.do("knob=on")
        try:
            rc = p.wait(900)
        except subprocess.TimeoutExpired:
            p.kill()
            rc = -1
    text = open(log, errors="replace").read()
    check(rc == 0 and "Backup complete and checked" in text, "%s: it finished and says the backup is checked" % name, text[-300:])
    names = ("progmem.bin", "q128.bin", "progmem_second_read.bin")
    have = all(os.path.exists(os.path.join(out, n)) for n in names + ("SHA256SUMS",))
    check(have, "%s: both memories, the second read and the checksum list are there" % name)
    if have:
        check(read(os.path.join(out, "progmem.bin")) == read(progmem) and read(os.path.join(out, "q128.bin")) == read(flash)
              and read(os.path.join(out, "progmem_second_read.bin")) == read(progmem),
              "%s: the files are the twin's chips, byte for byte" % name)
        sums = dict(reversed(line.split()) for line in open(os.path.join(out, "SHA256SUMS")))
        check(all(sums.get(n) == hashlib.sha256(read(os.path.join(out, n))).hexdigest() for n in names),
              "%s: the checksum list holds the SHA-256 of each file" % name, sums)
        check(not any(os.access(os.path.join(out, n), os.W_OK) for n in names), "%s: the files are closed against writing" % name)
    r = twin.report()
    check(r["program_flash"]["programs"] == 0 and r["program_flash"]["erases"] == 0 and r["data_flash"]["programs"] == 0
          and r["data_flash"]["erases"] == 0, "%s: it erased and programmed nothing" % name, (r["program_flash"], r["data_flash"]))
    quiet(r, name)
    again = subprocess.run(helper, capture_output=True, text=True, stdin=subprocess.DEVNULL)
    check(again.returncode != 0 and "never overwritten" in again.stdout + again.stderr
          and (not have or read(os.path.join(out, "progmem.bin")) == read(progmem)),
          "%s: a second run into the same folder is refused and changes nothing" % name, (again.stdout + again.stderr)[-200:])
    twin.do("knob=off")
    ok, r = twin.wait(lambda r: not r["power"]["on"], 5)
    twin.do("knob=on")
    ok2, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu" and r["display"]["on"], 15)
    check(ok and ok2 and ping_tcp(port), "%s: knob off and on, the radio starts its firmware and answers" % name, r["boot"])
    twin.stop()
    check(read(twin.final_progmem) == read(progmem), "%s: the program flash is as it was" % name)
    check(read(twin.final_flash)[:FACTORY_END] == read(flash)[:FACTORY_END], "%s: the factory part of the data flash is as it was" % name)


def scene_window(t):
    port, ctl = t["port"], t["port"] + 1
    twin = Twin("window", ["--progmem", t["progmem_rf"], "--flash", t["flash"], "--boot", "rom", "--knob", "off",
                           "--rom-window-ms", "0", "--uart-tcp", str(port)], ctl)
    log = os.path.join(twin.dir, "tool.log")
    p, f = t["tools"].start("stub/stubtool.py", ["socket://127.0.0.1:%d" % port, "--board", "dm32", "--progmem",
                                                 os.path.join(twin.dir, "progmem.bin")], log)
    wait_text(log, "switch it on", 20)
    twin.do("knob=on")
    try:
        rc = p.wait(60)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = -1
    f.close()
    text = open(log, errors="replace").read()
    check(rc not in (0, -1), "window: an answer that comes too late makes the tool stop with an error", text[-300:])
    check("stopped waiting" in text or "started its firmware" in text, "window: the tool says the boot ROM stopped waiting", text[-300:])
    ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu" and r["display"]["on"], 15)
    check(ok, "window: the radio started its firmware instead", r["boot"])
    r = twin.stop()
    rom = r["boot"]["rom"]
    check(rom["gave_up"] == 1 and rom["blocks"] == 0 and rom["starts"] == 0, "window: the boot ROM loaded nothing", rom)
    check(read(twin.final_progmem) == read(t["progmem_rf"]), "window: the program flash is as it was")


def write_app(t, twin, port, more=()):
    """stubtool.py --write-app against a twin that is switched off: (exit status, what the tool said)."""
    log = os.path.join(twin.dir, "tool.log")
    p, f = t["tools"].start("stub/stubtool.py", ["socket://127.0.0.1:%d" % port, "--board", "dm32", "--write-app", t["fw"],
                                                 *more, "--boot", "reset"], log)
    wait_text(log, "switch it on", 20)
    twin.do("knob=on")
    try:
        rc = p.wait(600)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = -1
    f.close()
    return rc, open(log, errors="replace").read()


def scene_install(t):
    port, ctl = t["port"], t["port"] + 1
    start = ["--progmem", t["progmem_stock"], "--flash", t["flash"], "--boot", "rom", "--knob", "off", "--uart-tcp", str(port)]
    more = []
    if read(t["progmem_stock"])[APP:APP + 4] == make_progmem.STOCK_ENTRY:
        # The vendor's firmware starts with the word RadioFoundry's first stages start with (boot/README.md), and the
        # tool takes it for one (stubtool.py write_image): it must refuse the application alone, and write nothing
        twin = Twin("install-refused", start, ctl)
        rc, text = write_app(t, twin, port)
        said = "install image" in text and "--replace-stage" in text
        check(rc != 0 and said, "install: over the vendor's firmware the tool refuses the application alone", (rc, text[-300:]))
        r = twin.stop()
        pf = r["program_flash"]
        check(read(twin.final_progmem) == read(t["progmem_stock"]) and pf["erases"] == 0 and pf["programs"] == 0,
              "install: the refusal erased nothing and wrote nothing", (pf["erases"], pf["programs"]))
        check(r["boot"]["rom"]["starts"] == 1, "install: the refusal came from the tool's own program in the radio's RAM, "
              "which read the flash", r["boot"]["rom"])
        reap()
        more = ["--replace-stage"]
    twin = Twin("install", start, ctl)
    rc, text = write_app(t, twin, port, more)
    check(rc == 0, "install: the tool finished without an error", text[-300:])
    check("verified by CRC" in text, "install: the tool verified what it wrote")
    ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu" and r["display"]["on"] and r["resets"]["soft"] == 1, 20)
    check(ok, "install: the tool's reset restarts the chip and the new firmware brings the display up", (r["boot"], r["resets"]))
    check(ping_tcp(port), "install: the new firmware answers on the cable")
    r = twin.stop()
    fw, before, after = read(t["fw"]), read(t["progmem_stock"]), read(twin.final_progmem)
    end = APP + (len(fw) + 0xFFF) // 0x1000 * 0x1000
    check(after[:APP] == before[:APP], "install: the vendor's loader is as it was")
    check(after[APP:APP + len(fw)] == fw and set(after[APP + len(fw):end]) <= {0xFF}, "install: the application area holds the image")
    check(after[end:] == before[end:], "install: flash beyond the image is as it was")
    check(r["program_flash"]["erases"] > 0 and r["program_flash"]["programs"] > 0, "install: the flash was erased and programmed through the port")
    check(r["boot"]["rom"]["greetings"] == 2 and r["boot"]["rom"]["gave_up"] == 1, "install: after the reset the boot ROM greeted again and started the firmware", r["boot"]["rom"])
    quiet(r, "install")


def enter_update_mode(twin, sessions):
    twin.do("press=ptt")
    twin.do("press=sk1")
    twin.do("knob=on")
    ok, r = twin.wait(lambda r: r["boot"]["stage"] == "loader" and r["boot"]["loader"]["update_sessions"] == sessions, 10)
    twin.do("release=ptt")
    twin.do("release=sk1")
    return ok, r


def scene_update(t, quick=False):
    name = "update-quick" if quick else "update"
    ctl = t["port"] + 1
    link = os.path.join(OUT, "cable")
    twin = Twin(name, ["--progmem", t["progmem_stock"], "--flash", t["flash"], "--boot", "rom", "--knob", "off",
                       "--uart-pty", link], ctl)
    stock = read(t["progmem_stock"])
    fw = read(t["fw"])
    image = t["fw"]
    if quick:
        fw = fw[:0xC000]
        image = os.path.join(twin.dir, "first_48k.bin")
        write(image, fw)
    ok, r = enter_update_mode(twin, 1)
    check(ok, "%s: PTT and SK1 held at power-on put the radio in update mode" % name, r["boot"])
    rc, text = t["tools"].run("tools/serial_loader.py", [image, "--model", "dm32", "--port", link, "--yes"],
                              os.path.join(twin.dir, "install.log"))
    check(rc == 0, "%s: serial_loader.py finished without an error" % name, text[-300:])
    check("bootloader found (BFUV32-V2)" in text, "%s: the loader names itself BFUV32-V2" % name)
    ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu", 10)
    check(ok, "%s: after the last block the radio starts what was written" % name, r["boot"])
    after_path = os.path.join(twin.dir, "after_install.bin")
    twin.do("progmem-out=" + after_path)
    after = read(after_path)
    blocks = (len(fw) + 1023) // 1024
    check(after[:APP] == stock[:APP], "%s: the vendor's loader is as it was" % name)
    check(after[APP:APP + len(fw)] == fw and set(after[APP + len(fw):APP + blocks * 1024]) <= {0}
          and set(after[APP + blocks * 1024:]) <= {0xFF}, "%s: the application area holds the image, the rest is erased" % name)
    ld = r["boot"]["loader"]
    check(ld["erases"] == 1 and ld["blocks"] == blocks and ld["not_acknowledged"] == 0 and ld["finished"] == 1,
          "%s: one erase, %d blocks, none refused" % (name, blocks), ld)
    if quick:
        r = twin.stop()
        quiet(r, name, ran_unknown_code=True)
        return
    check(ping_serial(link), "%s: RadioFoundry answers on the cable" % name)
    quiet(twin.report(), name + ", install")
    # and back: the first application area, from the copy a backup holds, through the same update mode
    raw = os.path.join(twin.dir, "stock_app.bin")
    vendor = os.path.join(twin.dir, "stock_app_BFUV32.bin")
    write(raw, stock[APP:])
    rc, text = t["tools"].run("tools/serial_loader.py", [raw, "--model", "dm32", "--wrap", vendor], os.path.join(twin.dir, "wrap.log"))
    check(rc == 0 and os.path.exists(vendor), "%s: the backup's application area wrapped as a vendor firmware file" % name, text[-200:])
    twin.do("knob=off")
    ok, r = twin.wait(lambda r: not r["power"]["on"], 20)
    check(ok, "%s: knob off, RadioFoundry lets go of the power latch and the radio is off" % name, r["power"])
    ok, r = enter_update_mode(twin, 2)
    check(ok, "%s: update mode again" % name, r["boot"])
    rc, text = t["tools"].run("tools/serial_loader.py", ["--stock", vendor, "--port", link, "--yes"], os.path.join(twin.dir, "restore.log"))
    check(rc == 0, "%s: serial_loader.py wrote the first application area back" % name, text[-300:])
    time.sleep(0.5)
    r = twin.stop()
    check(read(twin.final_progmem) == stock, "%s: the program flash is again what the backup held, byte for byte" % name)
    quiet(r, name + ", back", ran_unknown_code=True)


def scene_probe(t):
    ctl = t["port"] + 1
    link = os.path.join(OUT, "cable")
    twin = Twin("probe", ["--progmem", t["progmem_stock"], "--flash", t["flash"], "--boot", "rom", "--knob", "off",
                          "--uart-pty", link], ctl)
    stock = read(t["progmem_stock"])
    ok, r = enter_update_mode(twin, 1)
    check(ok, "probe: PTT and SK1 held at power-on put the radio in update mode", r["boot"])
    rc, text = t["tools"].run("tools/serial_loader.py", ["--probe", "--port", link], os.path.join(twin.dir, "probe.log"))
    check(rc == 0 and "BFUV32-V2" in text and "nothing was written" in text,
          "probe: serial_loader.py --probe names the loader BFUV32-V2 and says it wrote nothing", text[-300:])
    r = twin.report()
    ld, pf = r["boot"]["loader"], r["program_flash"]
    check(ld["erases"] == 0 and ld["blocks"] == 0 and pf["erases"] == 0 and pf["programs"] == 0 and r["boot"]["stage"] == "loader",
          "probe: nothing was erased or written, and the radio is still in update mode", (ld, pf["erases"], pf["programs"]))
    # RadioFoundry's notes (hardware-dm32.md 13.2): the loader answers its first steps once for each power-on. A second
    # look, or an install started after a probe, must get no answer, and must write nothing
    rc, text = t["tools"].run("tools/serial_loader.py", ["--probe", "--port", link], os.path.join(twin.dir, "probe2.log"))
    check(rc != 0 and "step 1" in text, "probe: a second probe in the same power-on gets no answer, as on the radio", (rc, text[-300:]))
    rc, text = t["tools"].run("tools/serial_loader.py", [t["fw"], "--model", "dm32", "--port", link, "--yes"],
                              os.path.join(twin.dir, "install_after_probe.log"))
    r = twin.report()
    ld, pf = r["boot"]["loader"], r["program_flash"]
    check(rc != 0 and ld["erases"] == 0 and ld["blocks"] == 0 and pf["erases"] == 0 and pf["programs"] == 0,
          "probe: an install started after a probe, without switching off first, fails and writes nothing", (rc, text[-300:], ld))
    twin.do("knob=off")
    ok, r = twin.wait(lambda r: not r["power"]["on"], 20)
    check(ok, "probe: knob off in update mode switches the radio off", r["power"])
    twin.do("knob=on")
    ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu", 10)
    check(ok and r["boot"]["loader"]["update_sessions"] == 1, "probe: on again without the keys, the firmware in the flash starts",
          r["boot"])
    time.sleep(0.5)
    r = twin.stop()
    check(read(twin.final_progmem) == stock, "probe: the program flash is as it was, byte for byte")
    quiet(r, "probe", ran_unknown_code=True)


def power_off(twin, name):
    """Knob off; the battery out and in again when the radio stays on (code that is not a firmware may hold the latch)."""
    twin.do("knob=off")
    ok, r = twin.wait(lambda r: not r["power"]["on"], 20)
    if not ok:
        twin.do("battery=out")
        ok, r = twin.wait(lambda r: not r["power"]["on"], 20)
        twin.do("battery=in")
    check(ok, "%s: the radio is off" % name, r["power"])


def back_to_stock(t, twin, link, name, session, stock):
    """The backup's application area through update mode; the twin is stopped and its flash compared."""
    raw = os.path.join(twin.dir, "stock_app.bin")
    vendor = os.path.join(twin.dir, "stock_app_BFUV32.bin")
    write(raw, stock[APP:])
    rc, text = t["tools"].run("tools/serial_loader.py", [raw, "--model", "dm32", "--wrap", vendor], os.path.join(twin.dir, "wrap.log"))
    check(rc == 0 and os.path.exists(vendor), "%s: the backup's application area wrapped as a vendor firmware file" % name, text[-200:])
    power_off(twin, name)
    ok, r = enter_update_mode(twin, session)
    check(ok, "%s: update mode once more" % name, r["boot"])
    rc, text = t["tools"].run("tools/serial_loader.py", ["--stock", vendor, "--port", link, "--yes"], os.path.join(twin.dir, "restore.log"))
    check(rc == 0, "%s: serial_loader.py wrote the first application area back" % name, text[-300:])
    time.sleep(0.5)
    r = twin.stop()
    check(read(twin.final_progmem) == stock, "%s: the program flash is again what the backup held, byte for byte" % name)
    return r


def scene_interrupted(t):
    """An install through update mode that stops part way, as when the plug slips or the computer sleeps. The radio
    must still give update mode, take the whole image, and then take the backup's application area back."""
    name = "interrupted"
    ctl = t["port"] + 1
    link = os.path.join(OUT, "cable")
    twin = Twin(name, ["--progmem", t["progmem_stock"], "--flash", t["flash"], "--boot", "rom", "--knob", "off",
                       "--uart-pty", link], ctl)
    stock, fw = read(t["progmem_stock"]), read(t["fw"])
    blocks = (len(fw) + 1023) // 1024
    cut = blocks // 3
    ok, r = enter_update_mode(twin, 1)
    check(ok, "%s: PTT and SK1 held at power-on put the radio in update mode" % name, r["boot"])
    p, f = t["tools"].start("tools/serial_loader.py", [t["fw"], "--model", "dm32", "--port", link, "--yes"],
                            os.path.join(twin.dir, "install_cut.log"))
    ok, r = twin.wait(lambda r: r["boot"]["loader"]["blocks"] >= cut, 300)
    p.kill()            # the cable pulled: the tool is gone between two blocks, or in the middle of one
    p.wait()
    f.close()
    time.sleep(0.5)
    r = twin.report()
    got = r["boot"]["loader"]["blocks"]
    check(ok and cut <= got < blocks and r["boot"]["loader"]["finished"] == 0,
          "%s: the install was cut off with %d of %d blocks written" % (name, got, blocks), r["boot"]["loader"])
    part = os.path.join(twin.dir, "after_cut.bin")
    twin.do("progmem-out=" + part)
    half = read(part)
    check(half[:APP] == stock[:APP], "%s: the vendor's loader is as it was" % name)
    check(half[APP:] != stock[APP:] and half[APP:APP + len(fw)] != fw, "%s: the application area holds neither firmware whole" % name)
    # What the owner does next, not knowing better: off, and on without the keys. Whatever half a firmware does then,
    # it must not write to the loader or the factory data (the twin's record at the end says so), and off must work
    power_off(twin, name + ", after the cut")
    twin.do("knob=on")
    time.sleep(3.0)
    r = twin.report()
    print("      %s: switched on without the keys, half an application: stage %s, display %s, %s" %
          (name, r["boot"]["stage"], "on" if r["display"]["on"] else "dark", "exceptions %s" % (r["exceptions"],)), flush=True)
    power_off(twin, name + ", after that")
    # Update mode does not depend on what the application area holds
    ok, r = enter_update_mode(twin, 2)
    check(ok, "%s: PTT and SK1 at power-on give update mode again, with half an application in the flash" % name, r["boot"])
    rc, text = t["tools"].run("tools/serial_loader.py", [t["fw"], "--model", "dm32", "--port", link, "--yes"],
                              os.path.join(twin.dir, "install_again.log"))
    check(rc == 0, "%s: the install, started again, finished without an error" % name, text[-300:])
    ok, r = twin.wait(lambda r: r["boot"]["stage"] == "cpu", 10)
    check(ok and ping_serial(link), "%s: the radio starts the firmware, which answers on the cable" % name, r["boot"])
    again = os.path.join(twin.dir, "after_again.bin")
    twin.do("progmem-out=" + again)
    after = read(again)
    check(after[:APP] == stock[:APP] and after[APP:APP + len(fw)] == fw,
          "%s: the loader is as it was and the application area holds the whole image" % name)
    r = back_to_stock(t, twin, link, name, 3, stock)
    quiet(r, name, ran_unknown_code=True)


def scene_rom_back(t):
    """The way back that does not need update mode: the backup's application area written through the chip's boot
    ROM, with stubtool.py, over a radio that holds RadioFoundry (or anything else)."""
    name = "rom-back"
    port, ctl = t["port"], t["port"] + 1
    stock, fw = read(t["progmem_stock"]), read(t["fw"])
    start = os.path.join(OUT, "progmem_with_firmware.bin")
    write(start, stock[:APP] + fw + b"\xff" * (SIZE - APP - len(fw)))   # this radio's loader, then the firmware
    raw = os.path.join(OUT, "stock_app_for_rom.bin")
    write(raw, stock[APP:])
    twin = Twin(name, ["--progmem", start, "--flash", t["flash"], "--boot", "rom", "--knob", "off", "--uart-tcp", str(port)], ctl)
    log = os.path.join(twin.dir, "tool.log")
    p, f = t["tools"].start("stub/stubtool.py", ["socket://127.0.0.1:%d" % port, "--board", "dm32", "--write-app", raw,
                                                 "--replace-stage", "--boot", "reset"], log)
    wait_text(log, "switch it on", 20)
    twin.do("knob=on")
    try:
        rc = p.wait(900)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = -1
    f.close()
    text = open(log, errors="replace").read()
    check(rc == 0 and "verified by CRC" in text, "%s: stubtool.py wrote the backup's application area and verified it" % name, text[-400:])
    time.sleep(0.5)
    r = twin.stop()
    after = read(twin.final_progmem)
    check(after[:APP] == stock[:APP], "%s: the vendor's loader is as it was" % name)
    check(after == stock, "%s: the program flash is what the backup held, byte for byte" % name,
          sum(1 for a, b in zip(after, stock) if a != b))
    pf = r["program_flash"]
    check(pf["writes_below_0xC000"] == 0 and r["data_flash"]["writes_below_0x700000"] == 0,
          "%s: nothing wrote to the vendor's loader or the factory data" % name, pf["writes_below_0xC000"])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"), help="the RadioFoundry tree")
    ap.add_argument("--fw", help="application image (default: RF/build/dm32/rfoundry_dm32.bin)")
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"),
                    help="data flash image (tools/make_factory_flash.py)")
    ap.add_argument("--stock-progmem", help="start the install and update scenes from this 1 MB program memory "
                    "(a private backup of a radio) instead of the stand-in")
    ap.add_argument("--only", default="backup,slow,window,procedure,install,probe,update")
    ap.add_argument("--port", type=int, default=7680)
    ap.add_argument("--out", help="where the scenes keep their files (default build/rehearse)")
    args = ap.parse_args()
    global OUT
    if args.out:
        OUT = os.path.abspath(args.out)
    rf = os.path.abspath(args.rf)
    fw = os.path.abspath(args.fw or os.path.join(rf, "build", "dm32", "rfoundry_dm32.bin"))
    os.makedirs(OUT, exist_ok=True)
    t = {"tools": Tools(rf), "fw": fw, "flash": os.path.abspath(args.flash), "port": args.port,
         "progmem_rf": os.path.join(OUT, "progmem_rfoundry.bin"), "progmem_stock": os.path.join(OUT, "progmem_stock_standin.bin")}
    write(t["progmem_rf"], make_progmem.build(read(fw), "random", 1))
    if args.stock_progmem:
        if os.path.getsize(args.stock_progmem) != SIZE:
            sys.exit("rehearse: %s is not a 1 MB program memory" % args.stock_progmem)
        t["progmem_stock"] = os.path.abspath(args.stock_progmem)
    else:
        write(t["progmem_stock"], make_progmem.build(b"", "random", 50))
    scenes = {"backup": lambda: scene_backup(t, "backup"), "backup-quick": lambda: scene_backup(t, "backup-quick", quick=True),
              "slow": lambda: scene_backup(t, "slow", quick=True, slow=True), "window": lambda: scene_window(t),
              "procedure": lambda: scene_procedure(t),
              "install": lambda: scene_install(t), "update": lambda: scene_update(t),
              "update-quick": lambda: scene_update(t, quick=True), "probe": lambda: scene_probe(t),
              "interrupted": lambda: scene_interrupted(t), "rom-back": lambda: scene_rom_back(t)}
    for name in args.only.split(","):
        if name not in scenes:
            sys.exit("rehearse: no scene called %s (%s)" % (name, ", ".join(scenes)))
        try:
            scenes[name]()
        except HarnessError as e:
            reap()
            print("HARNESS  %s: %s" % (name, e), flush=True)
            return 3
        except Exception as e:  # noqa: BLE001  a twin that stops answering is a finding, whatever the error's type
            check(False, "%s: ran to its end" % name, "%s: %s" % (type(e).__name__, e))
        finally:
            reap()
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d rehearsal checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
