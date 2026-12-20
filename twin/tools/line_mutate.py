#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of line_check.py can fail: plants one defect at a time in the model of the line shared by
the PTT key and the programming cable, builds that twin, and requires a check to report it.

Usage: line_mutate.py --fw IMAGE.bin --rf ../radiofoundry
Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
SOC, BOARD = "src/soc/hrc7000.c", "src/board/dm32.c"
MUTANTS = [
    ("the computer's bits do not reach the PTT pin", BOARD, "if (hrc_uart_line_low(&b->soc, 0))",
     "if (b->keys & (1u << DM32_KEY_PTT))"),
    ("the PTT pin reads the line upside down", BOARD, "if (hrc_uart_line_low(&b->soc, 0))",
     "if (!hrc_uart_line_low(&b->soc, 0))"),
    ("a held key does not pull the line", SOC, "return !held && host_level(u, t);", "(void)held;\n\treturn host_level(u, t);"),
    ("a held line is not read as a break", SOC, "\t\tflag |= LSR_BI;\n\t\tu->r_state = R_MARK;", "\t\tu->r_state = R_MARK;"),
    ("a low stop bit is not flagged", SOC, "uint8_t flag = (bits & 0x200) ? 0 : LSR_FE;", "uint8_t flag = 0;"),
    ("the computer's bit rate is ignored", SOC, "u->w_bit = u->host_bit ? u->host_bit : uart_bit_cycles(s, u);",
     "u->w_bit = uart_bit_cycles(s, u);"),
    ("the status register hides a character's line error", SOC,
     "return (u->lsr_err | (u->rx_count ? u->rx_flag[u->rx_head] : 0)) & 0x1E;", "return u->lsr_err & 0x1E;"),
    ("the start bit alone is not low on the pin", SOC, "u->w_bits = (uint16_t)(0x200u | (unsigned)b << 1);",
     "u->w_bits = (uint16_t)(0x200u | (unsigned)b << 1); if (b == 0xFF) u->w_bits |= 1;"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", "line")
    missed = broken = 0
    for name, path, old, new in MUTANTS:
        try:
            exe = mutant.build(work, path, old, new)
        except ValueError as e:
            print("BROKEN  %s: %s" % (name, e), flush=True)
            broken += 1
            continue
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "line_check.py"), "--fw", args.fw, "--rf", args.rf,
                            "--port", "7760"], capture_output=True, text=True, env=dict(os.environ, TWIN_DM32=exe))
        fails = [line[6:110] for line in r.stdout.split("\n") if line.startswith("FAIL")]
        if r.returncode == 1 and fails:
            print("caught  %s: %d checks failed, first: %s" % (name, len(fails), fails[0]), flush=True)
        elif r.returncode == 0:
            print("MISSED  %s" % name, flush=True)
            missed += 1
        else:
            print("BROKEN  %s: the check could not run: %s" % (name, (r.stdout + r.stderr).strip()[-200:]), flush=True)
            broken += 1
    print("\nplanted: %d   missed: %d   broken entries: %d" % (len(MUTANTS), missed, broken))
    return 1 if missed or broken else 0


if __name__ == "__main__":
    sys.exit(main())
