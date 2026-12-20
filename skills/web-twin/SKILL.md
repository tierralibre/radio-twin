---
name: web-twin
description: Build, check and deploy the Radio Twin web page - the twin compiled to WebAssembly, running a DM-32UV firmware image inside a browser, with a file loader for other firmware images. Use for any change under web/, to twin/src/host/twin_web.c, when the page and twin-dm32 disagree, and before deploying the page.
---

# The twin in a browser

`web/` is a static site: one page, one worker, the twin as WebAssembly, and one firmware image. No server code. A
file a visitor loads is read in the browser and never sent anywhere.

| File | What |
|---|---|
| `twin/src/host/twin_web.c` | The browser's host program. Includes `twin_dm32.c` unchanged and exports `tw_boot`, `tw_start`, `tw_run`, `tw_run_to`, `tw_act`, `tw_at`, `tw_report`, `tw_screen`, `tw_audio` |
| `web/build.py` | Builds `web/dist`: compiles the twin with Emscripten, copies the page, the image and the license texts |
| `web/src/worker.js` | Runs the twin off the page's thread, in step with the wall clock; keeps the allow-list of actions |
| `web/src/app.js`, `index.html`, `style.css` | The drawn radio and the bench beside it |
| `web/src/_headers` | The security policy the host must send with every file |
| `web/twin-node.mjs` | The same WebAssembly under Node, with twin-dm32's command line: what the checks drive |

## Build

```
python3 web/build.py --fw IMAGE.bin --fw-source "https://github.com/OWNER/REPO at COMMIT" \
    --licenses FIRMWARE_TREE --notice PATH/TO/COPYING.NEWLIB
```

Needs `emcc` (Emscripten). `--licenses` is not optional with `--fw`: an image that is passed on must carry the
firmware's license, its authors, and the license of each piece of third-party code inside (FreeRTOS, newlib, the
ISC-licensed tables). `build.py` stops when one is missing. Do not work around that.

**The built-in image**

- is the plain build: never one with the AMBE voice codec merged in;
- is the exact file that passed gates G0 to G4, named by the commit it was built from;
- starts with an invented calibration (`standin-calibration.bin`). No radio's own data goes into `web/dist`.

## Check, every time

```
python3 twin/tools/web_check.py --fw IMAGE.bin          # WebAssembly against twin-dm32
python3 twin/tools/web_page_check.py --fw IMAGE.bin     # the page in a real browser (needs Chrome)
python3 twin/tools/web_mutate.py --fw IMAGE.bin         # planted defects: the first check can fail
python3 twin/tools/web_page_mutate.py --fw IMAGE.bin    # planted defects: the second can
```

`web_check.py` runs one scripted quarter of a minute on both builds and requires the whole report, four
screenshots, the data memory and the speaker's sound to be equal, byte for byte and sample for sample, in one call
and in 16 ms steps; a start through the boot ROM; and the CPU's own test programs on the WebAssembly build.

`web_page_check.py` works the built page with real mouse presses, key strokes and files: the page's display must be
twin-dm32's screenshot pixel for pixel; a loaded firmware file must be what runs; a loaded data memory must be what
the radio has; no request may carry any of a loaded file; the browser must hold the page to the security policy.

What neither check can show: sound from a real loudspeaker, touch on a real phone, Safari and Firefox. Say so, and
try the page by hand on a phone after a deploy.

## Rules for the page

- **The page is a hand on a radio and nothing more.** `worker.js` passes on only keys, knobs, the battery and the
  two signal sources. No action that names a file.
- **Nothing leaves the browser.** No analytics, no fonts or scripts from other sites, no upload. The security
  policy in `_headers` (`default-src 'none'`, `connect-src 'self'`) enforces that; do not loosen that policy to
  make something work.
- **No inline script or style.** The policy refuses both.
- **What the page says about the radio comes from the twin's report**, not from what the page asked for.
- **No installer for a real radio** until this project's image has run on a real radio (skill `radio-safety`).
- A change to `twin_web.c` or to the models needs `web_check.py`; a change to the page needs `web_page_check.py`;
  a new behavior needs a planted defect in the matching runner.

## Deploy (Cloudflare Pages)

```
python3 web/build.py --fw IMAGE.bin --fw-source "..." --licenses FIRMWARE_TREE --notice ...
python3 twin/tools/web_check.py --fw IMAGE.bin && python3 twin/tools/web_page_check.py --fw IMAGE.bin
wrangler pages deploy web/dist --project-name radio-twin --branch main
```

Deploying publishes to the internet: do so only when the project's owner has asked for a deploy. Never print or
store a token; `wrangler` reads its own login. After a deploy, fetch the live page and check the response headers
(the security policy must be there), that `twin.wasm` is served as `application/wasm`, and that `firmware.bin` has
the size and the SHA-256 that `start.json` names.
