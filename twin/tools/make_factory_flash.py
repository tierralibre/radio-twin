#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Writes the 16 MB data flash of a radio that never existed: erased everywhere, except for one factory calibration
page laid out as RadioFoundry's hardware-dm32.md section 11 describes it.

Usage: make_factory_flash.py OUT.bin

Every calibration value here is invented, chosen inside the ranges that section quotes for real radios. The file
lets the firmware take its "factory calibration found" path instead of its fallback. It says nothing about any
real radio: for that, the twin takes a private copy of that radio's own flash (--flash).
"""
import sys

SIZE = 16 * 1024 * 1024
PAGE = 0xB1000        # where one real radio keeps the page (hardware-dm32.md 8.10); any page 0x1000..0xC8000 will do


def bcd_freq(mhz):
    """A frequency as the page stores it: eight BCD digits of 10 Hz units, as a little-endian 32-bit word."""
    digits = f'{round(mhz * 100000):08d}'
    return int(digits, 16).to_bytes(4, 'little')


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    page = bytearray(b'\xff' * 0x1000)

    def put(offset, values):
        page[offset:offset + len(values)] = bytes(values)

    put(0x000, [0x00, 0x40, 0x00, 0x47, 0xFF, 0xFF, 0xFF, 0xFF])   # header: UHF limits 400.0 and 470.0 MHz in BCD
    put(0x016, [131])                    # TX center: 128 would mean no offset, and reads as "not calibrated"
    put(0x017, [84, 80, 77, 74, 71])     # UHF modulation points, falling with frequency
    put(0x01C, [0x80] * 5)               # UHF byte for RF chip register 0x40 on FM transmit
    put(0x040, [58, 59, 60, 61, 62])     # UHF PA drive, low row (value x 16 = DAC)
    put(0x045, [98, 99, 100, 101, 102])  # mid row
    put(0x04A, [166, 168, 170, 172, 174])  # high row
    put(0x064, [94, 95, 96, 97, 98])     # UHF squelch, level 9
    put(0x069, [76, 77, 78, 79, 80])     # UHF squelch, level 1
    put(0x06E, [20] * 5)
    put(0x073, [20] * 5)
    put(0x080, [61] * 5)                 # air band squelch, level 9
    put(0x085, [71] * 5)                 # air band squelch, level 1
    put(0x0A6, [84, 80, 77, 74, 71])     # VHF modulation points
    put(0x0AB, [0x80] * 5)               # VHF byte for register 0x40
    put(0x0CC, [0x60, 0x13, 0x40, 0x17])   # VHF limits 136.0 and 174.0 MHz in BCD
    put(0x0D0, [58, 59, 60, 61, 62])     # VHF PA drive, low / mid / high rows
    put(0x0D5, [98, 99, 100, 101, 102])
    put(0x0DA, [166, 168, 170, 172, 174])
    put(0x0E0, [115, 116, 117, 118, 119])  # VHF squelch, level 9
    put(0x0E5, [95, 97, 98, 100, 102])   # VHF squelch, level 1
    put(0x0EA, [110] * 5)
    put(0x0EF, [30] * 5)
    uhf = [400.0, 417.5, 435.0, 452.5, 470.0]
    vhf = [136.0, 145.5, 155.0, 164.5, 174.0]
    tables = b''.join(bcd_freq(f) for f in uhf + uhf + vhf + vhf)   # tables 0 and 1 UHF, 2 and 3 VHF
    put(0x300, tables)
    page[0xFFF] = 2                      # the translation layer's ID of the calibration page

    image = bytearray(b'\xff' * SIZE)
    image[PAGE:PAGE + 0x1000] = page
    with open(sys.argv[1], 'wb') as f:
        f.write(image)
    print(f'{sys.argv[1]}: {SIZE} bytes, calibration page at 0x{PAGE:06X} (invented values)')


if __name__ == '__main__':
    main()
