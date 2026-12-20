#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Builds the twin for a browser into web/dist: the model compiled to WebAssembly, the page, and what the page
starts with (a firmware image, one invented calibration page, the license texts).

    build.py [--fw IMAGE.bin --fw-source TEXT --licenses DIR [--third-party DIR] [--notice FILE]...]
             [--out DIR] [--twin DIR] [--wasm-only] [--bench DIR]

  --fw IMAGE.bin    the application image the page starts with (without a voice codec: never ship an image that
                    holds one). Without it the page starts empty and asks for a file
  --fw-source TEXT  where that image's source is: shown on the page beside it (a repository address and a commit)
  --licenses DIR    the firmware tree the image was built from: its LICENSE, who its authors are, the license texts
                    in its LICENSES folder and the list of third-party code in the image go into dist/licenses.txt,
                    as those licenses ask of whoever passes an image on
  --third-party DIR that tree's third_party folder, when its own is empty (a git worktree): for FreeRTOS's notice.
                    Default: the tree's own, else what RFOUNDRY_THIRD_PARTY names
  --notice FILE     one more notice for licenses.txt; may be given again. The C library in the image is newlib,
                    which comes with the compiler and not with the tree: give its COPYING.NEWLIB here
  --out DIR         where to build (default: dist beside this file)
  --twin DIR        the twin's tree (default: ../twin). The planted-defect runs name a changed copy
  --wasm-only       only the model: twin.js and twin.wasm
  --bench DIR       also build the CPU bench (the twin's tools/twin_run.c) to WebAssembly for Node, into DIR: the
                    checks run the CPU's test programs on it. Not part of the page

Needs emcc (Emscripten). Its cache goes to ../toolchains/emcache unless EM_CACHE names another place.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXPORTS = ["tw_boot", "tw_start", "tw_at", "tw_run", "tw_run_to", "tw_act", "tw_ms", "tw_stopped", "tw_report", "tw_screen",
           "tw_frame", "tw_audio", "tw_audio_ptr", "tw_audio_lost", "malloc", "free"]
CALIBRATION_PAGE = 0xB1000      # where tools/make_factory_flash.py puts its one page
PAGE_FILES = ["index.html", "style.css", "app.js", "worker.js", "_headers"]


def sources(twin):
    """The model's source files as the twin's Makefile names them: no second list here."""
    text = open(os.path.join(twin, "Makefile")).read().replace("\\\n", " ")
    out = []
    for name in ("RADIO_SRC", "CPU_SRC"):
        m = re.search(r"^%s := (.*)$" % name, text, re.M)
        if not m:
            raise SystemExit("build.py: %s/Makefile names no %s" % (twin, name))
        out += m.group(1).split()
    return out


def build_wasm(twin, out):
    """Compiles the model in `twin` to out/twin.js and out/twin.wasm. Returns emcc's exit status and its output."""
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ)
    env.setdefault("EM_CACHE", os.path.join(ROOT, "toolchains", "emcache"))
    cmd = ["emcc", "-std=c99", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-D_POSIX_C_SOURCE=200809L",
           "-D_GNU_SOURCE"]
    cmd += ["-I" + os.path.join("src", d) for d in ("cpu", "soc", "chips", "board", "host")]
    cmd += ["src/host/twin_web.c"] + sources(twin)
    cmd += ["-o", os.path.join(os.path.abspath(out), "twin.js"), "-sMODULARIZE=1", "-sEXPORT_NAME=createTwin",
            "-sENVIRONMENT=web,worker,node", "-sALLOW_MEMORY_GROWTH=1", "-sINITIAL_MEMORY=67108864",
            "-sFORCE_FILESYSTEM=1", "-sEXPORTED_FUNCTIONS=" + ",".join("_" + e for e in EXPORTS),
            "-sEXPORTED_RUNTIME_METHODS=FS,ccall,UTF8ToString,HEAPU8,HEAP16"]
    r = subprocess.run(cmd, cwd=twin, env=env, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def build_bench(twin, out):
    """Compiles the CPU bench to out/twin-run.js, with a script out/twin-run that runs it like the native one."""
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ)
    env.setdefault("EM_CACHE", os.path.join(ROOT, "toolchains", "emcache"))
    cpu = [s for s in sources(twin) if s.startswith("src/cpu/")]
    cmd = ["emcc", "-std=c99", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-Isrc/cpu", "tools/twin_run.c"] + cpu
    cmd += ["-o", os.path.join(os.path.abspath(out), "twin-run.js"), "-sENVIRONMENT=node", "-sNODERAWFS=1",
            "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1", "-sINITIAL_MEMORY=33554432"]
    r = subprocess.run(cmd, cwd=twin, env=env, capture_output=True, text=True)
    script = os.path.join(out, "twin-run")
    with open(script, "w") as f:
        f.write('#!/bin/sh\nexec node "$(dirname "$0")/twin-run.js" "$@"\n')
    os.chmod(script, 0o755)
    return r.returncode, r.stdout + r.stderr


def license_text(tree, third_party, notices):
    """What must travel with a firmware image built from `tree` (its FORKING.md): its license and who its authors
    are, and the license and notice of each piece of third-party code in the image."""
    files = [os.path.join(tree, n) for n in ("LICENSE", "AUTHORS", "CONTRIBUTORS", "REUSE.toml")]
    files += [os.path.join(tree, "platform", "hrc7000", "THIRD_PARTY"), os.path.join(tree, "core", "mbe", "THIRD_PARTY")]
    folder = os.path.join(tree, "LICENSES")
    files += [os.path.join(folder, n) for n in sorted(os.listdir(folder))]
    files += [os.path.join(third_party, "FreeRTOS-Kernel", "LICENSE.md")] + notices
    parts = []
    for path in files:
        if not os.path.isfile(path):
            raise SystemExit("build.py: %s is missing: the image may not be passed on without it" % path)
        name = os.path.relpath(path, tree) if path.startswith(tree + os.sep) else os.path.join(*path.split(os.sep)[-2:])
        parts.append("=" * 100 + "\n" + name + "\n" + "=" * 100 + "\n\n" + open(path, errors="replace").read().rstrip() + "\n")
    return "\n".join(parts)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw")
    ap.add_argument("--fw-source", default="")
    ap.add_argument("--licenses")
    ap.add_argument("--third-party")
    ap.add_argument("--notice", action="append", default=[])
    ap.add_argument("--out", default=os.path.join(HERE, "dist"))
    ap.add_argument("--twin", default=os.path.join(ROOT, "twin"))
    ap.add_argument("--wasm-only", action="store_true")
    ap.add_argument("--bench")
    args = ap.parse_args()
    if args.fw and not args.licenses:
        ap.error("--fw needs --licenses: an image is passed on only with its license texts")

    code, text = build_wasm(args.twin, args.out)
    if not code and args.bench:
        code, text = build_bench(args.twin, args.bench)
    if code:
        sys.stderr.write(text)
        return 1
    if args.wasm_only:
        return 0

    for name in PAGE_FILES:
        shutil.copy(os.path.join(HERE, "src", name), os.path.join(args.out, name))
    shutil.copy(os.path.join(ROOT, "LICENSE"), os.path.join(args.out, "LICENSE.txt"))

    # The one calibration page of a radio that never existed (every value invented), cut out of the stand-in flash
    tmp = os.path.join(args.out, "standin_flash.tmp")
    subprocess.run([sys.executable, os.path.join(args.twin, "tools", "make_factory_flash.py"), tmp], check=True,
                   stdout=subprocess.DEVNULL)
    with open(tmp, "rb") as f:
        whole = f.read()
    os.remove(tmp)
    page = whole[CALIBRATION_PAGE:CALIBRATION_PAGE + 0x1000]
    if whole.count(b"\xff") != len(whole) - (len(page) - page.count(b"\xff")):
        raise SystemExit("build.py: the stand-in flash holds more than its one calibration page")
    with open(os.path.join(args.out, "standin-calibration.bin"), "wb") as f:
        f.write(page)

    start = {"calibration_page_at": CALIBRATION_PAGE, "firmware": None}
    if args.fw:
        image = open(args.fw, "rb").read()
        third_party = args.third_party or os.path.join(args.licenses, "third_party")
        if not os.path.isfile(os.path.join(third_party, "FreeRTOS-Kernel", "LICENSE.md")):
            third_party = os.environ.get("RFOUNDRY_THIRD_PARTY", third_party)
        shutil.copy(args.fw, os.path.join(args.out, "firmware.bin"))
        with open(os.path.join(args.out, "licenses.txt"), "w") as f:
            f.write("The firmware image this page starts with (firmware.bin) is built from RadioFoundry with Radio "
                    "Twin's changes.\nSource: %s\n\nThe third-party code in the image: FreeRTOS-Kernel (MIT), newlib (BSD), mbelib "
                    "(ISC). The image holds no AMBE voice codec.\n\n%s"
                    % (args.fw_source or "see the page", license_text(os.path.abspath(args.licenses), third_party, args.notice)))
        start["firmware"] = {"file": "firmware.bin", "bytes": len(image), "sha256": hashlib.sha256(image).hexdigest(),
                             "source": args.fw_source}
    with open(os.path.join(args.out, "start.json"), "w") as f:
        json.dump(start, f, indent=1)
        f.write("\n")
    for name in sorted(os.listdir(args.out)):
        print("%9d  %s" % (os.path.getsize(os.path.join(args.out, name)), name))
    return 0


if __name__ == "__main__":
    sys.exit(main())
