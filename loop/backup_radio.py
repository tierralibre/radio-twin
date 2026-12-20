#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Backs up a DM-32UV: both memories, read and checked, into a folder that is then closed against writing.

    backup_radio.py PORT [--out DIR] [--slow-cable] [-- options passed on to stubtool.py]

PORT is the programming cable (/dev/cu.usbserial-110) or a twin (socket://127.0.0.1:7632). The same command runs
against both: it is rehearsed on the twin (twin/tools/rehearse.py, scene "procedure") before it is run on a radio.

It writes nothing to the radio's flash. RadioFoundry's stub/stubtool.py loads a small program into the radio's RAM
through the chip's boot ROM and reads through it. This script adds what one careful run needs around that:

  1. refuses a folder that already holds a backup (a backup is never overwritten);
  2. reads the program memory (1 MB) and the data memory (16 MB);
  3. has the radio checksum both memories again and compares them with the files;
  4. reads the program memory a second time into a second file and requires the two to be equal;
  5. says which stock build the program memory holds, by the codec fingerprints RadioFoundry's tools carry;
  6. writes SHA256SUMS and makes every file read-only.

Run it with the radio switched OFF and the cable in: it says when to switch the radio on. Afterwards switch the radio
off and on: it starts as before. The files are private (your codeplug, your radio's calibration, the vendor's
firmware): never commit or upload them.

Exit status 0 only when every step succeeded.
"""
import argparse
import datetime
import hashlib
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RF = os.path.join(HERE, "radiofoundry")
TOOL = os.path.join(RF, "stub", "stubtool.py")
HOME = os.path.join(HERE, "twin", "build", "home")   # the tool keeps a small cache under $HOME: not in the real one
SIZES = {"progmem.bin": 0x100000, "q128.bin": 0x1000000}


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for part in iter(lambda: f.read(1 << 20), b""):
            h.update(part)
    return h.hexdigest()


def tool(port, args, log_path):
    """Runs stubtool.py, its output to the terminal and to a log; (exit status, the text)."""
    cmd = [sys.executable, "-u", TOOL, port, *args]
    text = []
    with open(log_path, "a") as log:
        log.write("$ stubtool.py %s\n" % " ".join([port, *args]))
        p = subprocess.Popen(cmd, cwd=RF, env=dict(os.environ, HOME=HOME), stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True, errors="replace")
        for line in p.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            log.write(line)
            text.append(line)
        p.wait()
    return p.returncode, "".join(text)


def stock_build(progmem):
    """The name RadioFoundry's codec tool gives this program memory, or None."""
    sys.path.insert(0, os.path.join(RF, "tools"))
    try:
        import hrc7000_codec
        prof = hrc7000_codec.identify(progmem, board="dm32")
    except SystemExit:
        return None
    except Exception as e:  # noqa: BLE001  the fingerprint is a help, not a condition
        print("   (the codec tool could not judge it: %s)" % e)
        return None
    return prof.get("name") if prof else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("port")
    ap.add_argument("--out", help="folder for the backup (default: backups/DATE-TIME next to this project)")
    ap.add_argument("--slow-cable", action="store_true", help="send the answer to the boot ROM all along: for a cable "
                    "or hub that is too slow for its 48 ms")
    ap.add_argument("rest", nargs="*", help="after --: more options for stubtool.py (for example --baud off)")
    a = ap.parse_args()
    out = os.path.abspath(a.out or os.path.join(HERE, "backups", datetime.datetime.now().strftime("%Y-%m-%d-%H%M%S")))
    if os.path.isdir(out) and os.listdir(out):
        sys.exit("backup_radio: %s is not empty. A backup is never overwritten: name another folder." % out)
    os.makedirs(out, exist_ok=True)
    os.makedirs(HOME, exist_ok=True)
    log = os.path.join(out, "backup.log")
    files = {n: os.path.join(out, n) for n in SIZES}
    second = os.path.join(out, "progmem_second_read.bin")

    def stop(why):
        print("\nbackup_radio: STOPPED: %s\nNothing was written to the radio. What was read so far is in %s" % (why, out))
        return 1

    print("1/4  reading both memories into %s" % out)
    rc, text = tool(a.port, ["--board", "dm32", "--progmem", files["progmem.bin"], "--q128", files["q128.bin"],
                             *(["--slow-cable"] if a.slow_cable else []), *a.rest], log)
    if rc:
        late = "started its firmware" in text or "stopped waiting" in text
        return stop("the tool ended with an error (exit %d): its own words are above.%s" % (rc, (
            " The boot ROM did not get its answer in time and the radio started as on any other day: switch it off "
            "and run again with --slow-cable." if late and not a.slow_cable else "")))
    for name, size in SIZES.items():
        if not os.path.exists(files[name]) or os.path.getsize(files[name]) != size:
            return stop("%s is missing or not %d bytes" % (name, size))

    print("\n2/4  the radio checksums both memories again")
    rc, text = tool(a.port, ["--attach", "--board", "dm32", "--verify-progmem", files["progmem.bin"], "--verify-q128",
                             files["q128.bin"], *a.rest], log)
    # the tool reports a difference in words and still ends with status 0: read the words
    if rc or text.count(": identical") != 2 or "differ" in text:
        return stop("the second pass does not agree with the files")

    print("\n3/4  reading the program memory a second time")
    rc, text = tool(a.port, ["--attach", "--board", "dm32", "--progmem", second, *a.rest], log)
    if rc or not os.path.exists(second):
        return stop("the second read failed")
    if sha(second) != sha(files["progmem.bin"]):
        return stop("two reads of the program memory differ")

    print("\n4/4  closing the backup")
    progmem = open(files["progmem.bin"], "rb").read()
    name = stock_build(progmem)
    lines = ["%s  %s\n" % (sha(p), os.path.basename(p)) for p in (*files.values(), second)]
    with open(os.path.join(out, "SHA256SUMS"), "w") as f:
        f.writelines(lines)
    for p in (*files.values(), second, os.path.join(out, "SHA256SUMS")):
        os.chmod(p, 0o444)
    print("".join("   " + line for line in lines), end="")
    print("   program memory holds: %s" % (name or "no stock build RadioFoundry's tools know by its codec"))
    print("\nBackup complete and checked. Nothing was written to the radio.")
    print("Now switch the radio OFF, then ON: it starts as before.")
    print("Keep a second copy of %s somewhere else. These files are private." % out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
