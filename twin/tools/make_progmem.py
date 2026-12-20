#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Builds a 1 MB program flash image for the twin: what a DM-32UV holds in its program flash, with a stand-in where
the radio has the vendor's loader.

    make_progmem.py --fw rfoundry_dm32.bin --out progmem.bin [--fill blank|random] [--seed N]
    make_progmem.py --out stock_standin.bin --fill random          (no --fw: see below)

Layout (hardware-dm32.md 1.2 and 2):
    0x00000  the boot ROM's flag "thd\\x0c" and the address it starts, 0x03001000, little endian
    0x00010  a line of text that says what this is
    0x01000  to 0x0C000: bytes from a fixed pseudo-random sequence. NOT the vendor's loader: that program is not
             available to this project. The twin models what the loader does (src/board/dm32_loader.c) and never
             executes these bytes; they are here so that a backup has something to get right, byte for byte
    0x0C000  the application image
    then     0xFF (blank), or with --fill random more of the sequence up to the end: a radio with stock firmware
             has no blank sector, and a rehearsal of its backup should not have one either

Without --fw the whole application area is the sequence: a stand-in for a radio that still holds the vendor's
firmware, which the twin has no copy of and never runs. It serves the rehearsals that only move those bytes: the
backup, the update mode install over them, and putting them back. Its first four bytes are the ones a radio's
stock firmware starts with (2C 11 01 C0, the "stock entry" of RadioFoundry's boot/README.md; read at 0xC000 of a
DM-32UV with DM32.NRFB.01.050, 2026-12-19): RadioFoundry's flashing tool looks at them, so a rehearsal has to
have them.

The sequence is SHA-256 in counter mode over the seed, so the same arguments give the same file on every computer."""
import argparse
import hashlib
import sys

SIZE, LOADER_END, APP = 0x100000, 0xC000, 0xC000
ROM_FLAG, ROM_ENTRY = b"thd\x0c", 0x03001000
NOTE = b"RADIO TWIN STAND-IN FOR THE VENDOR LOADER. NOT VENDOR CODE. NEVER FLASH THIS TO A RADIO."
STOCK_ENTRY = bytes.fromhex("2c1101c0")     # the first word of the vendor's firmware


def sequence(seed, n):
    out = bytearray()
    i = 0
    while len(out) < n:
        out += hashlib.sha256(b"radio-twin-progmem:%d:%d" % (seed, i)).digest()
        i += 1
    return bytes(out[:n])


def build(fw, fill="blank", seed=1):
    if len(fw) > SIZE - APP:
        raise ValueError("the application image is %d bytes; %d fit" % (len(fw), SIZE - APP))
    img = bytearray(b"\xff" * SIZE)
    img[0:4] = ROM_FLAG
    img[4:8] = ROM_ENTRY.to_bytes(4, "little")
    img[0x10:0x10 + len(NOTE)] = NOTE
    img[0x1000:LOADER_END] = sequence(seed, LOADER_END - 0x1000)
    img[APP:APP + len(fw)] = fw
    if fill == "random":
        end = (APP + len(fw) + 0xFFF) & ~0xFFF      # from the next 4 KB sector on
        img[end:] = sequence(seed + 1, SIZE - end)
        if not fw:
            img[APP:APP + 4] = STOCK_ENTRY
    return bytes(img)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fw", help="application image, as flashed at 0x0300C000 (none: a stand-in for stock firmware)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--fill", choices=("blank", "random"), default="blank")
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    fw = b""
    if args.fw:
        with open(args.fw, "rb") as f:
            fw = f.read()
    elif args.fill != "random":
        sys.exit("make_progmem: without --fw the application area has to be filled: --fill random")
    try:
        img = build(fw, args.fill, args.seed)
    except ValueError as e:
        sys.exit("make_progmem: %s" % e)
    with open(args.out, "wb") as f:
        f.write(img)
    print("%s: %d bytes, sha256 %s" % (args.out, len(img), hashlib.sha256(img).hexdigest()))


if __name__ == "__main__":
    main()
