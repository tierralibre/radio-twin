<!-- SPDX-License-Identifier: MIT -->

# The twin in a browser

The radio twin compiled to WebAssembly, behind a page that draws the radio: its display, its keys, its knobs, its
light, its speaker, and a signal generator on its antenna. The firmware inside is the image built for the real
radio, unchanged. A visitor can load another firmware file from their own device; the file is read in the browser
and never sent anywhere.

The site is static: `dist/` after a build is all a host needs to serve.

## Build

```
python3 build.py --fw IMAGE.bin --fw-source "https://github.com/OWNER/REPO at COMMIT" \
    --licenses FIRMWARE_TREE --notice ../toolchains/notices/COPYING.NEWLIB
```

| Needs | For |
|---|---|
| `emcc` (Emscripten) | Compiling `../twin/src` to `twin.js` and `twin.wasm` |
| A firmware image and the tree that image was built from | `firmware.bin`, and `licenses.txt`: the firmware's license, its authors and the license texts of the third-party code inside the image |
| newlib's `COPYING.NEWLIB` | The image's C library comes with the compiler, not with the firmware tree: `tar -xzf toolchains/src/newlib-*.tar.gz -O 'newlib-*/COPYING.NEWLIB'` |

`build.py --wasm-only` builds only the twin, and `--bench DIR` builds the CPU test bench for Node. Without `--fw`
the page starts empty and waits for a file.

The built-in image must be the plain build, without the AMBE voice codec, and the exact file that passed the gates.

## What is in `dist/`

| File | What |
|---|---|
| `index.html`, `style.css`, `app.js` | The page |
| `worker.js` | Runs the twin off the page's thread, in step with the clock on the wall |
| `twin.js`, `twin.wasm` | The twin |
| `firmware.bin`, `start.json` | The built-in image, with its size, its SHA-256 and where its source is |
| `standin-calibration.bin` | 4096 invented bytes: the calibration page a radio's factory would have written. No radio's own data |
| `licenses.txt`, `LICENSE.txt` | The licenses the image and this project are passed on under |
| `_headers` | The headers the host sends with every file: a security policy that allows the page its own files and nothing else |

## Files a visitor can load

The page tells three kinds of file apart by size.

| Size | Taken as |
|---|---|
| 4,096 to 999,424 bytes | An application image (`rfoundry_dm32.bin`) |
| Exactly 1,048,576 bytes | A whole program memory. The twin then starts through the chip's boot ROM and the radio's loader |
| Exactly 16,777,216 bytes | A data memory: channels, settings, calibration |

A file that is not firmware for this radio runs into CPU exceptions, and the page says so.

## Check

```
python3 ../twin/tools/web_check.py --fw IMAGE.bin           # the WebAssembly build against twin-dm32
python3 ../twin/tools/web_page_check.py --fw IMAGE.bin      # the page, worked by a headless Chrome
python3 ../twin/tools/web_mutate.py --fw IMAGE.bin          # 15 planted defects: every one must be caught
python3 ../twin/tools/web_page_mutate.py --fw IMAGE.bin     # 22 planted defects in the page
node twin-node.mjs --fw IMAGE.bin --run-ms 5000 --shot home.png --report run.json    # the same wasm, by hand
```

Not covered by any check: sound from a real loudspeaker, touch on a real phone, browsers other than Chrome.

## Deploy

Any static host that honors `_headers` (Cloudflare Pages does):

```
wrangler pages deploy dist --project-name radio-twin --branch main
```

## What the page does not do

- No installer for a real radio. The page's permissions policy turns the browser's serial and USB access off.
- No DMR or other digital modes on the twin's air: FM is received and sent.
- Nothing is stored between visits, and nothing is counted.
