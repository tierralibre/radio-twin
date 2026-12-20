#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""The twin's front panel: starts a twin and serves a page on this computer that shows its display, keys, knobs,
lights and speaker, and puts a signal on its antenna.

    panel.py --fw IMAGE.bin [--flash FLASH.bin] [--rf classic|newer] [--port 7700] [--also-as NAME[:PORT]]
             [-- more twin options]

Open http://127.0.0.1:7700/ in a browser. The programming cable of the same twin is at socket://127.0.0.1:PORT+2,
for RadioFoundry's tools, while the page runs.

The page is one file, ../panel/index.html, with nothing fetched from anywhere else. The server listens on this
computer only, answers only requests addressed to it by that name, and passes on only the actions a hand could do to
a radio (keys, knobs, the battery) and the two signal sources (antenna, microphone): no action that names a file.

To show the page to someone else, put a proxy on this computer in front of it (Tailscale's serve or funnel) and name
the address people then use with --also-as, port included unless it is 443: requests under that name are answered
too. Whoever can open the page can work this twin's keys. Start such a twin from the stand-in data flash, never
from a copy of a real radio's: its screens would show that radio's channels and identity.

Environment: TWIN_DM32 names the twin binary, TWIN_PANEL_PAGE another page to serve, TWIN_ROOT the twin's folder
when this file is a copy somewhere else (the checks use them).
"""
import argparse
import http.server
import json
import os
import re
import signal
import socket
import subprocess
import sys
import threading
import time

ROOT = os.environ.get("TWIN_ROOT", os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
PAGE = os.environ.get("TWIN_PANEL_PAGE", os.path.join(ROOT, "panel", "index.html"))
RATE = 8000
RECORD_S = 600          # the speaker's recording starts over after this long, so the file stays small

KEY = r"(green|red|up|down|left|right|[0-9]|star|hash|sk1|sk2|ptt)"
SOUND = r"tone:[0-9]{2,4}:[0-9]{1,5}"
ALLOWED = [re.compile(p) for p in (
    r"(press|release|tap)=" + KEY,
    r"knob=(on|off)",
    r"battery=(in|out)",
    r"turn=-?[1-9]",
    r"volume=(100|[0-9]{1,2})",
    r"mic=(off|" + SOUND + ")",
    r"air=(off|[0-9]{6,10},-?[0-9]{1,3}(," + SOUND + r")?(,ctcss:[0-9]{2,3}(\.[0-9])?)?)",
)]


def allowed(action):
    return isinstance(action, str) and any(p.fullmatch(action) for p in ALLOWED)


class Twin:
    """One twin process and the one connection its control port takes."""

    def __init__(self, args, extra):
        self.dir = os.path.join(ROOT, "build", "panel_%d" % args.port)
        os.makedirs(self.dir, exist_ok=True)
        self.wav = os.path.join(self.dir, "speaker.wav")
        self.png = os.path.join(self.dir, "screen.png")
        self.cable_port = args.port + 2
        self.lock = threading.Lock()
        self.recorded_from = time.monotonic()
        cmd = [TWIN, "--flash", args.flash, "--rf", args.rf, "--uart-tcp", str(self.cable_port), "--control-tcp",
               str(args.port + 1), "--run-ms", "86400000", "--quiet", "--audio-out", self.wav]
        if args.fw:
            cmd += ["--fw", args.fw]
        self.proc = subprocess.Popen(cmd + extra)
        end = time.monotonic() + 5
        while True:
            try:
                self.sock = socket.create_connection(("127.0.0.1", args.port + 1), timeout=10)
                break
            except OSError:
                if time.monotonic() > end or self.proc.poll() is not None:
                    self.proc.kill()
                    raise OSError("the twin did not start: %s" % " ".join(cmd))
                time.sleep(0.05)
        # A twin that could not listen has ended by now: whatever answered on that port is then not this twin
        time.sleep(0.3)
        if self.proc.poll() is not None:
            self.sock.close()
            raise OSError("the twin did not start (another program holds port %d or %d?): %s"
                          % (args.port + 1, self.cable_port, " ".join(cmd)))
        # the page offers a microphone, and this twin's cable is a socket, not a plug in the microphone's jack
        self.cmd("miccut=off")

    def cmd(self, line):
        with self.lock:
            self.sock.sendall(line.encode() + b"\n")
            buf = b""
            while not buf.endswith(b"\n.\n"):
                part = self.sock.recv(65536)
                if not part:
                    raise OSError("the twin closed its control port")
                buf += part
            return buf[:-2].decode()

    def report(self):
        return json.loads(self.cmd("report"))

    def state(self):
        r = self.report()
        a = r["audio"]
        return {
            "seconds": r["virtual_seconds"], "stopped": r["stopped"], "power": r["power"], "stage": r["boot"]["stage"],
            "led": r["leds"]["now"],
            "display": {"on": r["display"]["on"] and not r["display"]["sleeping"], "backlight": r["display"]["backlight"],
                        "frame": r["display"]["pixels_written"]},
            "key_backlight": r["pins"]["key_backlight"],
            "receiver": {"hz": r["rf_chip"]["frequency_hz"], "locked": r["rf_chip"]["locked"], "state": r["rf_chip"]["state"]},
            "air": r["air"], "speaker": a["speaker"], "mic": a["mic"], "samples": a["samples"], "recording": a["speaker_wav"],
            "tx": {"on_air": r["tx"]["on_air"], "amplifier": r["tx"]["amplifier"], "hz": r["tx"]["hz"], "drive": r["tx"]["drive"],
                   "keyups": r["tx"]["keyups"], "last_ms": r["tx"]["last"]["ms"], "ctcss_hz": r["tx"]["fm"]["ctcss_hz"],
                   "never": r["tx"]["never"]},
            "cable": "socket://127.0.0.1:%d" % self.cable_port,
            "trouble": {"exceptions": sum(r["exceptions"].values()) if isinstance(r["exceptions"], dict) else len(r["exceptions"]),
                        "unmapped": r["unmapped_accesses"]},
        }

    def screen(self):
        if self.cmd("shot=" + self.png).strip() != "ok":
            raise OSError("no screenshot")
        with open(self.png, "rb") as f:
            return f.read()

    def audio(self, start):
        """Samples of the speaker's recording from `start` on, at most a second: (first sample's number, bytes)."""
        if time.monotonic() - self.recorded_from > RECORD_S:
            self.cmd("audio-out=" + self.wav)
            self.recorded_from = time.monotonic()
        r = self.report()["audio"]      # a report also makes the file whole up to now
        first, count = r["speaker_wav"]["first_sample"], r["speaker_wav"]["samples"]
        now = first + count
        if start < first or start > now or now - start > 2 * RATE:
            start = max(first, now - RATE // 4)      # a listener who is new, or fell behind, joins near now
        n = min(now - start, RATE)
        with open(self.wav, "rb") as f:
            f.seek(44 + 2 * (start - first))
            data = f.read(2 * n)
        return start, data

    def stop(self):
        """Ends the twin, in a bounded time whatever it or a request in flight is doing."""
        try:
            self.sock.settimeout(2)
            if self.lock.acquire(timeout=2):
                try:
                    self.sock.sendall(b"quit\n")
                finally:
                    self.lock.release()
            self.proc.wait(3)
        except (OSError, subprocess.TimeoutExpired):
            pass
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()


def handler(twin, names):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def answer(self, code, kind, body, extra=()):
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            for k, v in extra:
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def refuse(self, code, why):
            self.answer(code, "text/plain; charset=utf-8", (why + "\n").encode())

        def ours(self):
            # A page of another site can make a browser send requests here: only those addressed to this server by
            # its own name are answered, and a change needs a header no other site's page can add unasked.
            return self.headers.get("Host", "") in names

        def do_GET(self):
            if not self.ours():
                return self.refuse(403, "not addressed to this panel")
            path, _, query = self.path.partition("?")
            try:
                if path == "/":
                    with open(PAGE, "rb") as f:
                        return self.answer(200, "text/html; charset=utf-8", f.read())
                if path == "/state":
                    return self.answer(200, "application/json", json.dumps(twin.state()).encode())
                if path == "/screen.png":
                    return self.answer(200, "image/png", twin.screen())
                if path == "/audio":
                    m = re.fullmatch(r"from=([0-9]{1,15})", query)
                    first, data = twin.audio(int(m.group(1)) if m else 0)
                    return self.answer(200, "application/octet-stream", data, (("X-First-Sample", str(first)),))
            except (OSError, ValueError, KeyError) as e:
                return self.refuse(503, "the twin does not answer: %r" % (e,))
            self.refuse(404, "nothing here")

        def do_POST(self):
            if not self.ours() or self.headers.get("X-Twin-Panel") != "1":
                return self.refuse(403, "not from this panel's page")
            if self.path != "/do":
                return self.refuse(404, "nothing here")
            try:
                n = int(self.headers.get("Content-Length", "0"))
                action = json.loads(self.rfile.read(n) if 0 < n <= 200 else b"null").get("action")
            except (ValueError, AttributeError):
                return self.refuse(400, "expected {\"action\": \"...\"}")
            if not allowed(action):
                return self.refuse(400, "not an action this panel passes on")
            try:
                ok = twin.cmd(action).strip() == "ok"
            except OSError as e:
                return self.refuse(503, "the twin does not answer: %r" % (e,))
            self.answer(200 if ok else 409, "application/json", json.dumps({"ok": ok}).encode())

    return Handler


def main():
    argv = sys.argv[1:]
    extra = []
    if "--" in argv:
        extra = argv[argv.index("--") + 1:]
        argv = argv[:argv.index("--")]
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", help="the application image (or give --progmem after --)")
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--rf", default="newer", choices=["classic", "newer"])
    ap.add_argument("--port", type=int, default=7700, help="the page's port; the two after it are the twin's")
    ap.add_argument("--also-as", action="append", default=[], metavar="NAME[:PORT]",
                    help="another name the page is reached by, through a proxy on this computer; may be given again")
    args = ap.parse_args(argv)
    for name in args.also_as:
        if not re.fullmatch(r"[a-z0-9]([a-z0-9.-]{0,251}[a-z0-9])?(:[0-9]{1,5})?", name):
            ap.error("--also-as takes a host name in small letters, with :PORT when the address has one")
    if not args.fw and "--progmem" not in extra:
        ap.error("give --fw IMAGE.bin")
    try:
        twin = Twin(args, extra)
    except OSError as e:
        print("panel: %s" % e, file=sys.stderr)
        return 3
    names = {"127.0.0.1:%d" % args.port, "localhost:%d" % args.port} | set(args.also_as)
    try:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), handler(twin, names))
    except OSError as e:
        twin.stop()
        print("panel: port %d: %s" % (args.port, e), file=sys.stderr)
        return 3
    print("The twin's front panel: http://127.0.0.1:%d/   its cable: %s   (Ctrl-C ends both)"
          % (args.port, "socket://127.0.0.1:%d" % twin.cable_port), flush=True)
    signal.signal(signal.SIGTERM, lambda number, frame: sys.exit(0))      # so that the twin is stopped too
    try:
        server.serve_forever()
    except (KeyboardInterrupt, SystemExit):
        pass
    finally:
        server.server_close()
        twin.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
