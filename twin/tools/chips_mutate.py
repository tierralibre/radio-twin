#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the chip checks of boot_check.py can fail: plants one defect at a time in a chip or board model,
builds that twin, and requires the check to report it.

Usage: chips_mutate.py --fw IMAGE.bin --debug-tool PATH/rfoundry_debug.py
Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MUTANTS = [
    ('broadcast chip: wrong chip ID', 'src/chips/rda5807m.c', 'r->reg[0x00] = 0x5804;', 'r->reg[0x00] = 0x5704;'),
    ('broadcast chip: never acknowledges', 'src/chips/rda5807m.c', 'r->drive_low = !r->sending && r->ack;',
     'r->drive_low = false;'),
    ('broadcast chip: sends its bits one clock late', 'src/chips/rda5807m.c',
     'r->drive_low = !((r->shift >> (7 - r->clocks)) & 1);', 'r->drive_low = !((r->shift >> (8 - r->clocks)) & 1);'),
    ('broadcast chip: tune never completes', 'src/chips/rda5807m.c', 'if (!r->busy || r->now < r->busy_until)',
     'if (true)'),
    ('broadcast chip: channel spacing table wrong', 'src/chips/rda5807m.c', '{ 100, 200, 50, 25 }',
     '{ 100, 200, 100, 25 }'),
    ('knob: turns the other way', 'src/board/dm32.c', 'if ((b->enc_dir > 0) != b->enc_mid)',
     'if ((b->enc_dir > 0) == b->enc_mid)'),
    ('knob: contact B on the wrong pin', 'src/board/dm32.c', '#define PIN_ENC_B         0x26',
     '#define PIN_ENC_B         0x25'),
    ('GPS: checksum wrong', 'src/chips/gps_nmea.c', 'sum ^= (unsigned char)*p;', 'sum += (unsigned char)*p;'),
    ('GPS: power pin sense inverted', 'src/board/dm32.c',
     'gps_nmea_poll(&b->gps, driven_low(b, PIN_GPS_POWER),', 'gps_nmea_poll(&b->gps, !driven_low(b, PIN_GPS_POWER),'),
    ('GPS: sentences at ten times the speed the UART takes', 'src/soc/hrc7000.c', None, None),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--fw', required=True)
    ap.add_argument('--debug-tool', required=True)
    args = ap.parse_args()
    work = os.path.join(ROOT, 'build', 'mut', 'chips')
    missed = broken = 0
    for name, path, old, new in MUTANTS:
        if old is None:
            continue
        try:
            exe = mutant.build(work, path, old, new)
        except ValueError as e:
            print(f'BROKEN  {name}: {e}')
            broken += 1
            continue
        r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'boot_check.py'), '--fw', args.fw,
                            '--debug-tool', args.debug_tool, '--only-chips', '--port', '7670'],
                           capture_output=True, text=True, env=dict(os.environ, TWIN_DM32=exe))
        fails = [line[6:60] for line in r.stdout.split('\n') if line.startswith('FAIL')]
        if r.returncode:
            print(f'caught  {name}: {len(fails)} checks failed, first: {fails[0] if fails else "?"}', flush=True)
        else:
            print(f'MISSED  {name}', flush=True)
            missed += 1
    print(f'\nplanted: {len([m for m in MUTANTS if m[2]])}   missed: {missed}   broken entries: {broken}')
    return 1 if missed or broken else 0


if __name__ == '__main__':
    sys.exit(main())
