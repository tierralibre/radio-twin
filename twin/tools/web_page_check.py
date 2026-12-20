#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Checks the page that runs the twin in a browser (../web/dist) with a real browser: what the page shows must be
what twin-dm32 shows for the same firmware and the same keys, a file the visitor loads must be what then runs, and
no request the page makes may carry any of that file.

    web_page_check.py --fw IMAGE.bin [--other-fw IMAGE.bin] [--dist DIR] [--port N] [--shots DIR] [--work DIR]

  --fw        the image the page was built with (dist/firmware.bin must be that file)
  --other-fw  another firmware for the same radio, to load into the page as a visitor would (default: upstream
              RadioFoundry's build beside this tree, when there is one)
  --shots     keep pictures of the whole page, wide and at a phone's width, in this folder

It serves the folder on this computer only, with the headers the folder's _headers file gives the page when it is
deployed, then works the page in a headless Chrome through its debugging port: real mouse presses on the drawn keys,
real key strokes, files put into the page's own file field. The expectations are twin-dm32's screenshots, pixel
for pixel.

Exit status 0 when every check passed, 1 when one failed, 3 when the server or the browser could not be started.
Environment: TWIN_DM32 the twin binary, CHROME the browser binary.
"""
import argparse
import functools
import http.server
import json
import os
import shutil
import subprocess
import sys
import threading
import time

import panel_check
import ports
from panel_check import PAGE_HASH, fnv, png_rgb

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WEB = os.path.join(os.path.dirname(ROOT), "web")
TWIN = os.environ.get("TWIN_DM32", os.path.join(ROOT, "build", "twin-dm32"))
# The world the page starts its radio in (app.js): one signal with a tone, six stations
AIR = "145600000,-70,tone:1000:19660"
STATIONS = "144900000:-95,145012500:-88,145212500:-85,145375000:-100,145787500:-75,146100000:-60"
results = []


def check(ok, what, detail=""):
    results.append(bool(ok))
    print("%s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail == "" else "  [%s]" % str(detail)[:300]), flush=True)


def deployed_headers(dist):
    """The headers _headers gives every path."""
    out, on = [], False
    for line in open(os.path.join(dist, "_headers")):
        if not line.startswith((" ", "\t")):
            on = line.strip() == "/*"
        elif on and ":" in line:
            name, value = line.strip().split(":", 1)
            out.append((name.strip(), value.strip()))
    return out


def serve(dist, port):
    extra = deployed_headers(dist)

    class Handler(http.server.SimpleHTTPRequestHandler):
        extensions_map = dict(http.server.SimpleHTTPRequestHandler.extensions_map, **{".wasm": "application/wasm", ".js": "text/javascript"})

        def log_message(self, fmt, *args):
            pass

        def end_headers(self):
            for name, value in extra:
                self.send_header(name, value)
            self.send_header("Cache-Control", "no-store")
            super().end_headers()

    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), functools.partial(Handler, directory=dist))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


class Page(panel_check.Browser):
    """The page under check, with every request it makes written down."""

    def __init__(self, port, profile):
        self.requests = []
        self.keep, self.dumps = None, 0
        super().__init__("about:blank", port, profile)
        self.call("Network.enable")
        self.call("Page.enable")
        # Before any of the page's own scripts: what the browser refuses under the page's content security policy
        self.call("Page.addScriptToEvaluateOnNewDocument", source="window.__refused = []; document.addEventListener("
                  "'securitypolicyviolation', (e) => window.__refused.push(e.violatedDirective + ' ' + e.blockedURI));")

    def message(self):
        m = super().message()
        if m.get("method") == "Network.requestWillBeSent":
            r = m["params"]["request"]
            self.requests.append((r["method"], r["url"], bool(r.get("hasPostData"))))
        return m

    def put_file(self, selector, path):
        root = self.call("DOM.getDocument")["root"]["nodeId"]
        node = self.call("DOM.querySelector", nodeId=root, selector=selector)["nodeId"]
        self.call("DOM.setFileInputFiles", nodeId=node, files=[path])

    def text(self, selector):
        return self.ev("document.querySelector(%s).textContent" % json.dumps(selector))

    def shows(self, want, seconds=8.0):
        if self.until("%s === %d" % (PAGE_HASH, want), seconds):
            return True
        if self.keep:       # for whoever reads the failure: the display as the page had it
            import base64
            self.dumps += 1
            with open(os.path.join(self.keep, "display_%d.png" % self.dumps), "wb") as f:
                f.write(base64.b64decode(self.ev("document.getElementById('lcd').toDataURL('image/png')").split(",", 1)[1]))
        return False

    def running(self, seconds=20.0):
        return self.until("document.getElementById('clock').textContent.startsWith('Running') && "
                          "!document.getElementById('lcd').classList.contains('dark')", seconds)

    def load(self, path, where, names):
        """Puts a file into the page's file field; whether the page then names it at `where` and its radio starts.
        (The page reads the file first: until it names the file, what it shows is still the radio from before.)"""
        self.put_file("#fw-file", path)
        named = self.until("document.querySelector(%s).textContent.includes(%s)" % (json.dumps(where), json.dumps(names)), 10.0)
        return named and self.running()

    def booted(self, seconds=14.0):
        """Waits until the firmware has had six seconds of the radio's clock: past its start screen, at home."""
        return self.until("state && state.seconds >= 6 && state.power.on", seconds)

    def keys(self, names):
        for key, code, vk in names:
            self.key("keyDown", key, code, vk)
            time.sleep(0.2)
            self.key("keyUp", key, code, vk)
            time.sleep(0.6)


def expected(fw, flash, out, extra=()):
    """What twin-dm32 shows for this firmware: the menu, the Tools list with its last entry in focus, home again."""
    os.makedirs(out, exist_ok=True)
    cmd = [TWIN, "--flash", flash, "--air", AIR, "--stations", STATIONS, "--run-ms", "13500", "--quiet",
           "--at", "6000:tap=green", "--at", "7400:shot=" + os.path.join(out, "menu.png"), "--at", "7600:tap=6",
           "--at", "8600:tap=up", "--at", "9900:shot=" + os.path.join(out, "tools.png"), "--at", "10200:tap=red",
           "--at", "11000:tap=red", "--at", "13000:shot=" + os.path.join(out, "home.png")] + list(extra)
    r = subprocess.run(cmd + (["--fw", fw] if fw else []), capture_output=True, text=True, timeout=300)
    if r.returncode:
        raise OSError("twin-dm32 did not run: %s" % (r.stdout + r.stderr).strip()[-200:])
    return {name: fnv(png_rgb(open(os.path.join(out, name + ".png"), "rb").read())[2]) for name in ("menu", "tools", "home")}


ESC, UP, SIX = ("Escape", "Escape", 27), ("ArrowUp", "ArrowUp", 38), ("6", "Digit6", 54)


def body(args, base, page, work):
    flash = os.path.join(work, "standin_flash.bin")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "make_factory_flash.py"), flash], check=True, stdout=subprocess.DEVNULL)
    ours = expected(args.fw, flash, os.path.join(work, "ours"))
    check(len(set(ours.values())) == 3, "twin-dm32 shows three different screens for the keys this check presses", ours)

    # ---- what the folder tells the server to send with every file ----
    policy = dict((k.lower(), v) for k, v in deployed_headers(args.dist)).get("content-security-policy", "")
    check("default-src 'none'" in policy and "connect-src 'self'" in policy and "script-src 'self' 'wasm-unsafe-eval'" in policy and
          "unsafe-inline" not in policy and "'unsafe-eval'" not in policy and "http" not in policy and "*" not in policy,
          "the folder's _headers gives the page a security policy that allows only the page's own files", policy)

    page.call("Page.navigate", url=base + "/")
    check(page.running(), "the page starts the radio by itself", page.text("#clock"))
    size = os.path.getsize(args.fw)
    check("built in" in page.text("#fw-name") and "{:,}".format(size) in page.text("#fw-name"),
          "the page names what runs: the built-in firmware and its size", page.text("#fw-name"))
    check(open(os.path.join(args.dist, "firmware.bin"), "rb").read() == open(args.fw, "rb").read(),
          "the folder's firmware.bin is the image this check was given")
    check(page.until("document.getElementById('now-boot').textContent.includes('at the application') && "
                     "document.getElementById('now-rf').textContent.includes('newer')", 4.0),
          "the twin says the radio started at the application, with the newer RF section",
          (page.text("#now-boot"), page.text("#now-rf")))

    # ---- the drawn radio against twin-dm32, pixel for pixel ----
    page.booted()
    page.click('[data-key="green"]')
    check(page.shows(ours["menu"]), "a mouse press on the drawn Menu key: the display is twin-dm32's menu, pixel for pixel")
    page.keys([SIX, UP])
    check(page.shows(ours["tools"]), "6 and Up on the keyboard: the display is twin-dm32's Tools list, the band scope in focus")
    page.keys([ESC, ESC])
    check(page.shows(ours["home"], 10.0), "Esc twice: the display is twin-dm32's home screen")

    # The twin takes from the page only what a hand could do. A tap is none of that: twin-dm32 would open the menu
    page.ev("worker.postMessage({ t: 'act', action: 'tap=green' })")
    time.sleep(1.5)
    check(page.shows(ours["home"], 0.5), "an action that is not on the worker's list does nothing: the display stays the home screen")

    # ---- the radio's clock against the clock on the wall ----
    t0, s0 = page.ev("[performance.now(), state.seconds]")
    time.sleep(4.0)
    t1, s1, speed = page.ev("[performance.now(), state.seconds, state.speed]")
    pace = (s1 - s0) / ((t1 - t0) / 1000)
    check(0.88 < pace < 1.12, "the radio's clock keeps step with the clock on the wall (%.2f of real speed)" % pace, (pace, speed))

    # ---- the bench ----
    page.click("#air-match")
    check(page.until("document.getElementById('air-says').textContent.includes('squelch is open')", 6.0),
          "a signal put on the radio's own frequency opens the squelch", page.text("#air-says"))
    page.click("#listen")
    check(page.until("parseInt(document.getElementById('spk-meter').style.width) > 20", 6.0),
          "Listen: the page plays what the speaker gives (the test tone moves the meter)",
          page.ev("document.getElementById('spk-meter').style.width"))
    check(page.until("audio && audio.state === 'running' && playAt > audio.currentTime", 3.0),
          "and the sound is queued on a running audio output, ahead of its clock",
          page.ev("audio && [audio.state, playAt, audio.currentTime]"))
    # One chunk moves the meter. Listening is three seconds of sound for three seconds of the clock, end to end
    q0, g0, t0 = page.ev("[sound.queued, sound.gaps, performance.now()]")
    time.sleep(3.0)
    q1, g1, t1 = page.ev("[sound.queued, sound.gaps, performance.now()]")
    rate = (q1 - q0) / ((t1 - t0) / 1000)
    check(0.88 < rate < 1.12 and g1 - g0 <= 1, "three seconds of listening: the page queued %.2f s of sound a second, and the output ran dry %d times"
          % (rate, g1 - g0), (rate, g1 - g0))
    page.click("#listen")
    # The signal goes back to where the page had it: the screens compared below are those of a radio that hears nothing
    page.ev("(() => { const e = document.getElementById('air-mhz'); e.value = '145.600'; e.dispatchEvent(new Event('change')); })()")
    check(page.until("document.getElementById('air-says').textContent.includes('does not hear')", 6.0),
          "the signal moved off the radio's frequency: the page says the radio does not hear the signal", page.text("#air-says"))
    page.click("#power")
    check(page.until("document.getElementById('screen').classList.contains('off')", 12.0), "the power knob switches the radio off",
          page.text("#clock"))
    page.click("#power")
    check(page.running(), "and on again")

    # ---- a copy of the data memory ----
    saved_dir = os.path.join(work, "saved")
    os.makedirs(saved_dir)
    page.call("Browser.setDownloadBehavior", behavior="allow", downloadPath=saved_dir)
    saved = os.path.join(saved_dir, "radio-twin-data-memory.bin")
    page.click("#data-save")
    end = time.monotonic() + 20
    while time.monotonic() < end and not (os.path.isfile(saved) and os.path.getsize(saved) == 0x1000000):
        time.sleep(0.2)
        page.ev("1")        # keeps reading what the browser reports
    got = open(saved, "rb").read() if os.path.isfile(saved) else b""
    was = open(flash, "rb").read()
    check(len(got) == 0x1000000, "Save a copy: the browser saves a file of the data memory's 16 MB", len(got))
    if len(got) == 0x1000000:
        changed = [i for i in range(0, len(got), 4096) if got[i:i + 4096] != was[i:i + 4096]]
        check(changed and min(changed) >= 0x700000,
              "the copy is the memory as the firmware left it: the invented calibration untouched, the firmware's own pages written",
              [hex(i) for i in changed[:6]])

    # ---- restart, and the other RF section ----
    page.click("#fw-restart")
    check(page.until("document.getElementById('clock').textContent.match(/Running, 0:0[0-2] /)", 8.0), "Restart: the radio's clock starts again",
          page.text("#clock"))
    page.ev("(() => { const e = document.getElementById('rf'); e.value = 'classic'; e.dispatchEvent(new Event('change')); })()")
    check(page.until("document.getElementById('now-rf').textContent.includes('classic')", 8.0) and page.running(),
          "the other RF section chosen: the twin says the classic one is fitted", page.text("#now-rf"))
    page.ev("(() => { const e = document.getElementById('rf'); e.value = 'newer'; e.dispatchEvent(new Event('change')); })()")
    check(page.until("document.getElementById('now-rf').textContent.includes('newer')", 8.0) and page.running(), "and the newer one again",
          page.text("#now-rf"))

    # ---- files a visitor loads ----
    before = len(page.requests)
    junk = os.path.join(work, "not_firmware.bin")
    with open(junk, "wb") as f:
        f.write(bytes(8192))
    page.put_file("#fw-file", junk)
    check(page.until("!document.getElementById('trouble').hidden && document.getElementById('trouble').textContent.includes('not firmware for this radio')", 15.0),
          "a file that is no firmware: the page says the firmware did what a radio would not take", page.text("#trouble"))
    check("not_firmware.bin" in page.text("#fw-name") and "application image" in page.text("#fw-name"),
          "and names the file as what runs", page.text("#fw-name"))

    odd = os.path.join(work, "odd_size.bin")
    with open(odd, "wb") as f:
        f.write(bytes(2000000))
    page.put_file("#fw-file", odd)
    check(page.until("document.getElementById('fw-says').textContent.includes('none of the three kinds')", 4.0) and
          "not_firmware.bin" in page.text("#fw-name"), "a file of no known size is refused, and what ran keeps running",
          page.text("#fw-says"))

    if args.other_fw:
        theirs = expected(args.other_fw, flash, os.path.join(work, "theirs"))
        check(theirs["tools"] != ours["tools"], "the other firmware's Tools list differs from ours: loading that file shows on the display")
        check(page.load(args.other_fw, "#fw-name", os.path.basename(args.other_fw)), "another firmware file starts", page.text("#fw-name"))
        page.booted()
        page.click('[data-key="green"]')       # (Enter would work the bench's button that has the focus)
        time.sleep(0.6)
        page.keys([SIX, UP])
        check(page.shows(theirs["tools"]), "and is what runs: its Tools list is twin-dm32's for that file, pixel for pixel")
    else:
        print("note  no other firmware to load (--other-fw): that check did not run", flush=True)

    progmem = os.path.join(work, "program_memory.bin")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "make_progmem.py"), "--fw", args.fw, "--out", progmem],
                   check=True, stdout=subprocess.DEVNULL)
    rom = expected(None, flash, os.path.join(work, "rom"), ["--progmem", progmem, "--boot", "rom"])
    check(page.load(progmem, "#fw-name", "whole program memory"), "a 1 MB program memory starts", page.text("#fw-name"))
    check(page.until("document.getElementById('now-boot').textContent.includes('boot ROM, then the radio')", 8.0),
          "and the twin says the radio came up through the boot ROM and the loader", page.text("#now-boot"))
    page.booted()
    page.click('[data-key="green"]')
    check(page.shows(rom["menu"]), "and shows twin-dm32's menu for that memory, pixel for pixel")

    # A data memory with a mark where no firmware writes: a copy saved after loading that file must hold the mark
    marked = os.path.join(work, "marked_data_memory.bin")
    mark = b"a mark this check left at 2 MB"
    with open(marked, "wb") as f:
        f.write(was[:0x200000] + mark + was[0x200000 + len(mark):])
    check(page.load(marked, "#data-says", "marked_data_memory.bin"),
          "a 16 MB file is taken as the radio's data memory, and the radio starts", page.text("#data-says"))
    if os.path.isfile(saved):
        os.remove(saved)
    page.booted()
    page.click("#data-save")
    end = time.monotonic() + 20
    while time.monotonic() < end and not (os.path.isfile(saved) and os.path.getsize(saved) == 0x1000000):
        time.sleep(0.2)
        page.ev("1")
    again = open(saved, "rb").read() if os.path.isfile(saved) else b""
    check(again[0x200000:0x200000 + len(mark)] == mark, "with that file as its data memory: a copy saved now holds the file's mark",
          (len(again), again[0x200000:0x200000 + 8]))
    page.click("#data-builtin")
    check(page.until("document.getElementById('data-says').textContent.includes('Invented')", 6.0) and page.running(),
          "Forget this data memory: the radio starts with the invented calibration again", page.text("#data-says"))

    check(page.ev("!document.getElementById('fw-builtin').hidden"), "the way back to the built-in firmware is offered")
    page.click("#fw-builtin")
    check(page.until("document.getElementById('fw-name').textContent.includes('built in')", 6.0) and page.running(),
          "and takes the page back to the built-in firmware", page.text("#fw-name"))

    # ---- what left the browser ----
    sent = page.requests[before:]
    check(all(method == "GET" and not body_ and (url.startswith(base + "/") or url.startswith(("blob:", "data:"))) for method, url, body_ in sent),
          "after five files were loaded, every request was a plain fetch of the page's own files (%d of them)" % len(sent),
          [r for r in sent if r[0] != "GET" or r[2] or not r[1].startswith(base)][:3])
    check(all(url.startswith((base + "/", "blob:", "data:", "about:")) for _, url, _ in page.requests),
          "the page asked no other site for anything", [u for _, u, _ in page.requests if not u.startswith(base)][:3])
    refused = page.ev("window.__refused")
    check(refused == [] and page.errors == [], "nothing the page did was refused by its own security policy, and no script failed",
          (refused, page.errors))
    # The policy must be one the browser holds the page to: a fetch from another site is refused
    probe = page.ev("fetch('https://other.invalid/x').then(() => 'fetched', () => 'refused')")
    check(probe == "refused" and any("connect-src" in r for r in page.ev("window.__refused")),
          "the browser holds the page to that policy: a fetch from another site is refused", (probe, page.ev("window.__refused")))

    if args.shots:
        page.screenshot(os.path.join(args.shots, "wide.png"))
        page.call("Emulation.setDeviceMetricsOverride", width=390, height=2600, deviceScaleFactor=2, mobile=True)
        time.sleep(1.0)
        page.screenshot(os.path.join(args.shots, "phone.png"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    upstream = os.path.join(os.path.dirname(ROOT), "radiofoundry", "build", "dm32", "rfoundry_dm32.bin")
    ap.add_argument("--other-fw", default=upstream if os.path.isfile(upstream) else None)
    ap.add_argument("--dist", default=os.path.join(WEB, "dist"))
    ap.add_argument("--port", type=int, default=7910, help="the page's port; the next one is the browser's")
    ap.add_argument("--shots")
    ap.add_argument("--work", default=os.path.join(ROOT, "build", "web_page_check"), help="a folder of this run's own, emptied first")
    args = ap.parse_args()
    taken = ports.taken(args.port, 2)
    if taken:
        print("HARNESS  another program holds port %s: nothing was checked" % ", ".join(map(str, taken)))
        return 3
    work = args.work
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    page = server = None
    try:
        for name in ("index.html", "app.js", "worker.js", "twin.wasm", "firmware.bin", "_headers"):
            if not os.path.isfile(os.path.join(args.dist, name)):
                raise OSError("%s has no %s (web/build.py --fw builds the folder)" % (args.dist, name))
        if not os.path.exists(panel_check.CHROME):
            raise OSError("no browser at %s (set CHROME)" % panel_check.CHROME)
        server = serve(args.dist, args.port)
        page = Page(args.port + 1, os.path.join(work, "chrome"))
    except OSError as e:
        if page:
            page.close()
        print("HARNESS  the server or the browser could not be started for the checks: %r" % (e,))
        return 3
    if args.shots:
        os.makedirs(args.shots, exist_ok=True)
        page.keep = args.shots
    try:
        body(args, "http://127.0.0.1:%d" % args.port, page, work)
    except Exception as e:      # both were up: whatever stopped the checks is a finding
        check(False, "the checks ran to their end", repr(e))
    finally:
        page.close()
        server.shutdown()
    if not (args.shots and results.count(False)):
        shutil.rmtree(work, ignore_errors=True)
    bad = results.count(False)
    print("\n%d checks, %d failed" % (len(results), bad) if bad else "\nall %d page checks passed" % len(results))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
