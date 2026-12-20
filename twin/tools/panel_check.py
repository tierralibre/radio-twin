#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks the twin's front panel (tools/panel.py and panel/index.html) with a real browser: what the page shows must be
what the twin shows, and what a hand does on the page must reach the firmware.

    panel_check.py --fw IMAGE.bin [--port N] [--keep DIR] [--show]

It starts the panel, then a headless Chrome with a throwaway profile inside this project's build folder, and works
the page through Chrome's debugging port: real mouse presses on the drawn keys, real key strokes. The expectations
are the twin's own: its screenshot, pixel for pixel, against the page's display; its recording against the sound the
page pulled; the firmware's light and squelch against what the page says.

Exit status 0 when every check passed, 1 when one failed, 3 when the panel or the browser could not be started (no
check ran). Environment: TWIN_DM32 the twin binary, TWIN_PANEL_PY and TWIN_PANEL_PAGE another panel.py and page
(the planted-defect runs use them), CHROME the browser binary.
"""
import argparse
import base64
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zlib

import ports

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PANEL = os.environ.get("TWIN_PANEL_PY", os.path.join(ROOT, "tools", "panel.py"))
ALSO_AS = "twin.example:10000"      # a second name the panel under check is told it is reached by
CHROME = os.environ.get("CHROME", "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
HOLD = 1.2              # seconds a held PTT is watched for: well past the 150 ms of a tap
results = []


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail == "" else "  [%s]" % str(detail)[:300]), flush=True)


class Browser:
    """One page of a headless Chrome, driven over its debugging port (a WebSocket; only the standard library)."""

    def __init__(self, url, port, profile):
        self.proc = subprocess.Popen([CHROME, "--headless=new", "--remote-debugging-port=%d" % port, "--user-data-dir=" + profile,
                                      "--no-first-run", "--no-default-browser-check", "--disable-gpu", "--mute-audio",
                                      "--autoplay-policy=no-user-gesture-required", "about:blank"],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end = time.monotonic() + 20
        while True:
            try:
                req = urllib.request.Request("http://127.0.0.1:%d/json/new?%s" % (port, url), method="PUT")
                target = json.load(urllib.request.urlopen(req, timeout=2))
                break
            except (OSError, ValueError):
                if time.monotonic() > end or self.proc.poll() is not None:
                    self.proc.kill()
                    raise OSError("the browser did not start")
                time.sleep(0.2)
        path = target["webSocketDebuggerUrl"].split("%d" % port, 1)[1]
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=20)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall(("GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                           "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (path, port, key)).encode())
        head = b""
        while b"\r\n\r\n" not in head:
            head += self.sock.recv(1)
        if b" 101 " not in head.split(b"\r\n", 1)[0]:
            raise OSError("the browser refused the debugging connection")
        self.next_id = 0
        self.errors = []
        self.call("Runtime.enable")
        self.call("Emulation.setDeviceMetricsOverride", width=1180, height=1500, deviceScaleFactor=1, mobile=False)

    def take(self, n):
        buf = b""
        while len(buf) < n:
            part = self.sock.recv(n - len(buf))
            if not part:
                raise OSError("the browser closed the debugging connection")
            buf += part
        return buf

    def frame(self, opcode, payload):
        mask = os.urandom(4)
        n = len(payload)
        head = bytes([0x80 | opcode]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n)
                                         if n < 65536 else bytes([0x80 | 127]) + struct.pack(">Q", n))
        self.sock.sendall(head + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(payload)))

    def message(self):
        data = b""
        while True:
            b0, b1 = self.take(2)
            n = b1 & 0x7F
            if n == 126:
                n = struct.unpack(">H", self.take(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self.take(8))[0]
            body = self.take(n)
            if b0 & 0x0F == 9:
                self.frame(10, body)
                continue
            if b0 & 0x0F == 8:
                raise OSError("the browser closed the debugging connection")
            data += body
            if b0 & 0x80:
                return json.loads(data)

    def call(self, method, **params):
        self.next_id += 1
        self.frame(1, json.dumps({"id": self.next_id, "method": method, "params": params}).encode())
        while True:
            m = self.message()
            if m.get("id") == self.next_id:
                if "error" in m:
                    raise OSError("%s: %s" % (method, m["error"]))
                return m["result"]
            if m.get("method") == "Runtime.exceptionThrown":
                self.errors.append(m["params"]["exceptionDetails"].get("text", "") + " " +
                                   str(m["params"]["exceptionDetails"].get("exception", {}).get("description", ""))[:200])
            elif m.get("method") == "Runtime.consoleAPICalled" and m["params"]["type"] == "error":
                self.errors.append("console: " + json.dumps(m["params"]["args"])[:200])

    def ev(self, expression):
        r = self.call("Runtime.evaluate", expression=expression, awaitPromise=True, returnByValue=True)
        if "exceptionDetails" in r:
            raise OSError("the page could not evaluate %s: %s" % (expression[:60], r["exceptionDetails"].get("text")))
        return r["result"].get("value")

    def until(self, expression, seconds=3.0):
        """Whether the expression becomes true within that time."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if self.ev(expression):
                return True
            time.sleep(0.05)
        return False

    def center(self, selector):
        x, y = self.ev("(() => { const e = document.querySelector(%s); e.scrollIntoView({block: 'center'});"
                       " const r = e.getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; })()" % json.dumps(selector))
        return x, y

    def mouse(self, kind, selector):
        x, y = self.center(selector)
        self.call("Input.dispatchMouseEvent", type="mouseMoved", x=x, y=y)
        self.call("Input.dispatchMouseEvent", type=kind, x=x, y=y, button="left", clickCount=1)

    def click(self, selector, hold=0.2):
        self.mouse("mousePressed", selector)
        time.sleep(hold)
        self.mouse("mouseReleased", selector)

    def key(self, kind, key, code, vk):
        self.call("Input.dispatchKeyEvent", type=kind, key=key, code=code, windowsVirtualKeyCode=vk, nativeVirtualKeyCode=vk,
                  text=key if kind == "keyDown" and len(key) == 1 else "")

    def screenshot(self, path):
        data = self.call("Page.captureScreenshot", format="png")["data"]
        with open(path, "wb") as f:
            f.write(base64.b64decode(data))

    def close(self):
        try:
            self.call("Browser.close")
        except OSError:
            pass
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def fnv(rgb):
    h = 2166136261
    for b in rgb:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def png_rgb(data):
    """The pixels of a PNG as the twin writes them: 8 bits each of red, green and blue, rows not filtered."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, w, h = 8, b"", 0, 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            w, h, depth, color = struct.unpack(">IIBB", body[:10])
            if (depth, color) != (8, 2):
                raise ValueError("not 8-bit RGB")
        elif kind == b"IDAT":
            idat += body
    raw = zlib.decompress(idat)
    stride = 3 * w + 1
    if len(raw) != h * stride or any(raw[y * stride] for y in range(h)):
        raise ValueError("filtered rows")
    return w, h, b"".join(raw[y * stride + 1:(y + 1) * stride] for y in range(h))


PAGE_HASH = ("(() => { const d = document.getElementById('lcd').getContext('2d').getImageData(0, 0, 240, 320).data;"
             " let h = 2166136261; for (let i = 0; i < d.length; i += 4) for (let k = 0; k < 3; k++)"
             " h = Math.imul(h ^ d[i + k], 16777619) >>> 0; return h; })()")


def body(args, base, page, out):
    def get(path, headers=None):
        req = urllib.request.Request(base + path, headers=headers or {})
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status, r.read(), r.headers
        except urllib.error.HTTPError as e:
            return e.code, e.read(), e.headers

    def post(action, headers=None):
        h = {"Content-Type": "application/json", "X-Twin-Panel": "1"}
        h.update(headers or {})
        h = {k: v for k, v in h.items() if v is not None}
        req = urllib.request.Request(base + "/do", data=json.dumps({"action": action}).encode(), headers=h, method="POST")
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status
        except urllib.error.HTTPError as e:
            return e.code

    def state():
        return json.loads(get("/state")[1])

    def twin_screen():
        return fnv(png_rgb(get("/screen.png")[1])[2])

    def same_screen(seconds=4.0):
        """The page's display becomes, and is, the twin's own screenshot."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            a = twin_screen()
            if page.ev(PAGE_HASH) == a and twin_screen() == a:
                return a
            time.sleep(0.1)
        return None

    def new_screen(before, seconds=3.0):
        """The twin's screen stops being `before`; then the page's display becomes it."""
        end = time.monotonic() + seconds
        while time.monotonic() < end and twin_screen() == before:
            time.sleep(0.05)
        return same_screen()

    # ---- the server, without the page ----
    probe = os.path.join(out, "must_not_exist.png")
    codes = {
        "no header that only this page sends": post("tap=1", {"X-Twin-Panel": None}),
        "an action that writes a file": post("shot=" + probe),
        "another one": post("flash-out=" + probe),
        "a microphone sound from a file": post("mic=/etc/hosts"),
        "bytes into the cable": post("uart=00"),
        "a request under another site's name": get("/state", {"Host": "example.org"})[0],
        "a change under another site's name": post("tap=1", {"Host": "example.org"}),
    }
    time.sleep(0.3)
    check(list(codes.values()) == [403, 400, 400, 400, 400, 403, 403] and not os.path.exists(probe) and state()["mic"]["sound"] == "silence",
          "the server turns away what a hand at a radio could not do: actions that name files, bytes into the cable, and requests not from its own page",
          codes)
    # the one more name this panel was started with (--also-as), as a proxy in front of it would send it
    also = {
        "the page under the name given": get("/", {"Host": ALSO_AS})[0],
        "the state under the name given": get("/state", {"Host": ALSO_AS})[0],
        "the same name at another port": get("/state", {"Host": ALSO_AS.split(":")[0] + ":8443"})[0],
        "the same name with no port": get("/state", {"Host": ALSO_AS.split(":")[0]})[0],
        "a name that only ends like it": get("/state", {"Host": "x" + ALSO_AS})[0],
    }
    check(list(also.values()) == [200, 200, 403, 403, 403],
          "a name given with --also-as is answered, at that port only; a name like it is not", also)

    # ---- the page ----
    check(page.until("document.getElementById('clock').textContent.startsWith('Running')", 5), "the page loads and says the twin is running",
          page.ev("document.getElementById('clock').textContent"))
    home = same_screen()
    check(home is not None, "the page's display is the twin's screen, pixel for pixel (76,800 pixels)")

    def esc():
        page.key("keyDown", "Escape", "Escape", 27)
        time.sleep(0.15)
        page.key("keyUp", "Escape", "Escape", 27)

    page.click('[data-key="green"]')
    menu = new_screen(home)
    check(menu is not None and menu != home, "a mouse press on the drawn Menu key reaches the firmware: it opens its menu, and the page shows it",
          (menu, home, page.ev(PAGE_HASH), twin_screen()))
    esc()
    back = new_screen(menu)
    check(back == home, "the Esc key is the radio's Back key: the first screen is there again", (back, home))
    page.key("keyDown", "2", "Digit2", 50)
    time.sleep(0.15)
    page.key("keyUp", "2", "Digit2", 50)
    typed = page.until("%s !== %d" % (PAGE_HASH, home), 2)
    esc()
    time.sleep(0.5)
    esc()
    back = same_screen(6)
    check(typed and back == home, "a digit typed on the keyboard is the radio's digit key: the screen answers; Back leaves again", (typed, back, home))

    page.mouse("mousePressed", '[data-key="ptt"]')
    red = page.until("document.getElementById('led').dataset.now === 'red'", 2.5)
    time.sleep(HOLD)        # a hold, not a tap: it must still be keyed after this
    said = page.ev("document.getElementById('now-rx').textContent")
    sends = page.ev("document.getElementById('now-tx').textContent")
    held = state()
    lit = page.ev("document.getElementById('led').dataset.now")
    page.mouse("mouseReleased", '[data-key="ptt"]')
    off = page.until("document.getElementById('led').dataset.now !== 'red'", 2.5)
    check(red and "transmitting" in said and held["led"] == "red" and lit == "red" and off,
          "PTT held with the mouse: the firmware keys up and stays keyed for as long as it is held, the page's light is red "
          "and it says so; let go, the light goes out", (red, said, held["led"], lit, off))
    after = page.until("document.getElementById('now-tx').textContent.includes('so far')", 2.5) and \
        page.ev("document.getElementById('now-tx').textContent")
    tx = held["tx"]
    check(tx["on_air"] and tx["amplifier"] == "vhf" and tx["drive"] > 0 and
          sends == "%.4f MHz through its VHF amplifier, at drive %d of 4095" % (tx["hz"] / 1e6, tx["drive"]) and
          after and after.startswith("nothing now. 1 over so far, the last ") and after.endswith(" s long"),
          "while PTT is held the page says what the twin sends, as the twin reports it: the frequency, the amplifier and its "
          "drive; afterwards, the over it has seen", (sends, tx, after))

    page.key("keyDown", " ", "Space", 32)
    red = page.until("document.getElementById('led').dataset.now === 'red'", 2.5)
    time.sleep(HOLD)
    held = state()["led"]
    page.key("keyUp", " ", "Space", 32)
    off = page.until("document.getElementById('led').dataset.now !== 'red'", 2.5)
    check(red and held == "red" and off, "the space bar held is PTT held", (red, held, off))

    page.click("#air-on")
    open_ = page.until("document.getElementById('air-says').textContent.includes('squelch is open')", 3)
    s = state()
    check(open_ and s["air"]["carrier"] and s["air"]["hz"] == s["receiver"]["hz"] and s["air"]["dbm"] == -100 and s["led"] == "green" and
          page.ev("document.getElementById('led').dataset.now") == "green" and "receiver hears" in page.ev("document.getElementById('now-spk').textContent"),
          "\"Put it on the air\": a carrier at the radio's frequency, the squelch opens, the light is green, and the page says what the twin says",
          (page.ev("document.getElementById('air-says').textContent"), s["air"], s["led"]))

    page.click("#listen")
    heard = page.until("played > 4000 && lastPeak > 1000", 4)
    code, data, headers = get("/audio?from=%d" % max(0, state()["samples"] - 2000))
    first = int(headers["X-First-Sample"])
    pcm = struct.unpack("<%dh" % (len(data) // 2), data)
    start = state()["recording"]["first_sample"]     # asking for the state also makes the file whole
    with open(os.path.join(args.twin_dir, "speaker.wav"), "rb") as f:
        whole = f.read()
    same = whole[44 + 2 * (first - start):44 + 2 * (first - start) + len(data)] == data
    crossings = sum(1 for a, b in zip(pcm, pcm[1:]) if a < 0 <= b)
    hz = crossings * 8000.0 / max(1, len(pcm))
    check(heard and same and len(pcm) > 800 and abs(hz - 1000) < 60 and page.ev("audio.state") == "running",
          "\"Listen\": the page plays the twin's speaker, the samples it is served are the twin's recording byte for byte, and they hold the 1 kHz tone",
          (heard, same, len(pcm), hz, page.ev("[played, lastPeak, audio && audio.state]")))

    page.ev("(() => { const e = document.getElementById('air-dbm'); e.value = -128; e.dispatchEvent(new Event('input', {bubbles: true}));"
            " e.dispatchEvent(new Event('change', {bubbles: true})); })()")
    shut = page.until("document.getElementById('air-says').textContent.includes('squelch stays shut')", 3)
    check(shut and state()["air"]["dbm"] == -128 and page.ev("document.getElementById('air-dbm-out').textContent") == "-128 dBm",
          "the level slider down to -128 dBm: the twin's carrier follows, and the squelch shuts", page.ev("document.getElementById('air-says').textContent"))
    page.click("#air-on")
    gone = page.until("document.getElementById('air-says').textContent === 'Nothing is on the air.'", 3)
    check(gone and not state()["air"]["carrier"], "\"Take it off the air\": the carrier is gone")

    page.ev("(() => { const e = document.getElementById('air-mhz'); e.value = 'abc'; })()")
    page.click("#air-on")
    time.sleep(0.4)
    check("Give the frequency" in page.ev("document.getElementById('air-says').textContent + ''") or
          page.ev("document.getElementById('air-on').getAttribute('aria-pressed')") == "false" and not state()["air"]["carrier"],
          "a frequency that is no number puts nothing on the air", page.ev("document.getElementById('air-says').textContent"))
    page.ev("document.getElementById('air-mhz').value = '145.500'")

    page.click("#power")
    off = page.until("document.getElementById('screen').classList.contains('off')", 4)
    s = state()
    page.click("#power")
    on = page.until("!document.getElementById('screen').classList.contains('off')", 4)
    time.sleep(3.5)
    again = same_screen(6)
    check(off and not s["power"]["on"] and on and again is not None,
          "the power knob: off, the page shows a dark radio; on again, it boots and the page shows its screen", (off, s["power"], on, again))

    s = state()
    check(not page.errors and s["trouble"] == {"exceptions": 0, "unmapped": 0} and not any(s["tx"]["never"].values()) and
          page.ev("document.getElementById('trouble').hidden"),
          "no error in the page, none in the twin, nothing a transmitter must never do, and the page's warning line stays hidden",
          (page.errors, s["trouble"], s["tx"]["never"]))
    if args.keep:
        page.screenshot(os.path.join(args.keep, "panel.png"))

    # Last, a state the firmware never makes, set through its own debug pokes over the twin's cable: an amplifier
    # driven in receive. The page must say so.
    sys.path.insert(0, os.path.join(os.path.abspath(args.rf), "tools"))
    import rfoundry_debug
    link = rfoundry_debug.DebugLink(s["cable"])
    link.mem_arm()
    link.pin(0x37, "high")
    link.mem_write(0x140F000C, 1000)
    link.mem_write(0x140F0000, 2, op="clear")
    shown = page.until("!document.getElementById('trouble').hidden", 3)
    says = page.ev("document.getElementById('trouble').textContent")
    sends = page.ev("document.getElementById('now-tx').textContent")
    link.mem_write(0x140F0000, 2, op="set")
    link.mem_write(0x140F000C, 0)
    link.pin(0x37, "low")
    link.mem_disarm()
    link.close()
    check(shown and "drove an amplifier with no carrier" in says and "a radio must never do that" in says and
          sends == "no carrier, yet an amplifier is driven",
          "an amplifier driven in receive, by hand through the firmware's debug pokes: the page warns that the firmware did "
          "what a radio must never do", (shown, says, sends))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--flash", default=os.path.join(ROOT, "build", "factory_flash.bin"))
    ap.add_argument("--port", type=int, default=7760, help="the first of four ports to use")
    ap.add_argument("--keep", help="keep a picture of the page in this folder")
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"), help="RadioFoundry's tree, for its debug tool")
    ap.add_argument("--show", action="store_true")
    args = ap.parse_args()
    if ports.refuse(args.port, 4):
        return 3
    out = os.path.join(ROOT, "build", "panel_check_%d" % args.port)       # removed at the end
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    if args.keep:
        os.makedirs(args.keep, exist_ok=True)
    args.twin_dir = os.path.join(ROOT, "build", "panel_%d" % args.port)
    base = "http://127.0.0.1:%d" % args.port
    # its own process group: the panel and its twin can then be ended together, whatever state the panel is in
    panel = subprocess.Popen([sys.executable, PANEL, "--fw", args.fw, "--flash", args.flash, "--port", str(args.port),
                              "--also-as", ALSO_AS],
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)

    def end_panel(ask):
        """Ends the panel and its twin. A twin left running would answer the next run on these ports."""
        if ask and panel.poll() is None:
            panel.send_signal(2)
            try:
                panel.wait(10)
            except subprocess.TimeoutExpired:
                pass
        try:
            os.killpg(panel.pid, 9)
        except (ProcessLookupError, PermissionError):
            pass
        panel.wait()
    page = None
    try:
        end = time.monotonic() + 10
        while True:
            try:
                urllib.request.urlopen(base + "/state", timeout=2).read()
                break
            except OSError:
                if time.monotonic() > end or panel.poll() is not None:
                    raise OSError("the panel did not start")
                time.sleep(0.1)
        if not os.path.exists(CHROME):
            raise OSError("no browser at %s (set CHROME)" % CHROME)
        time.sleep(3.0)     # the twin boots, in real time
        page = Browser(base + "/", args.port + 3, os.path.join(out, "chrome"))
    except OSError as e:
        end_panel(False)
        if page:
            page.close()
        print("HARNESS  the panel or the browser could not be started for the checks: %r" % (e,))
        return 3
    try:
        body(args, base, page, out)
    except Exception as e:      # both were up: whatever stopped the checks is a finding
        check(False, "the checks ran to their end", repr(e))
    finally:
        page.close()
        end_panel(True)
    shutil.rmtree(out, ignore_errors=True)
    shutil.rmtree(args.twin_dir, ignore_errors=True)
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d panel checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
