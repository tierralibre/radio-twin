#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of rtc_check.py can fail: plants one defect at a time in the twin's real-time clock, the
I2C master it is on, the eFuse port, the options that set them or the clock model's handling of a PLL register
rewritten in use, builds that twin, and requires a check to report it.

Usage: rtc_mutate.py --fw IMAGE.bin --rf ../radiofoundry [--only TEXT] [--slice A:B --port N --work NAME]

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
SOC, HOST = "src/soc/hrc7000.c", "src/host/twin_dm32.c"
NOW = "return r->base_seconds + (r->running ? (s->cpu.cycles - r->base_cycle) / HRC_CPU_HZ : 0);"
MUTANTS = [
    # the clock
    ("the clock runs 5 % fast", SOC, NOW, "return r->base_seconds + (r->running ? (s->cpu.cycles - r->base_cycle) / (HRC_CPU_HZ / 100 * 95) : 0);"),
    ("a stopped clock runs on", SOC, NOW, "return r->base_seconds + (s->cpu.cycles - r->base_cycle) / HRC_CPU_HZ;"),
    ("the seconds count to 64", SOC, "case RTC_SEC: return (uint8_t)(in_day % 60);", "case RTC_SEC: return (uint8_t)(in_day % 64);"),
    ("the minutes register gives the seconds", SOC, "case RTC_MIN: return (uint8_t)(in_day / 60 % 60);", "case RTC_MIN: return (uint8_t)(in_day % 60);"),
    ("the hours wrap at 12", SOC, "case RTC_HOUR: return (uint8_t)(in_day / 3600);", "case RTC_HOUR: return (uint8_t)(in_day / 3600 % 12);"),
    ("the day count's high byte reads 0", SOC, "case RTC_DAY_H: return (uint8_t)(day >> 8);", "case RTC_DAY_H: return 0;"),
    ("a load takes no day", SOC, "(uint64_t)(r->reg[RTC_LOAD_DAY_L] | r->reg[RTC_LOAD_DAY_H] << 8) * 86400u +",
     "(uint64_t)(r->reg[RTC_LOAD_DAY_L] | r->reg[RTC_LOAD_DAY_H] << 8) * 0u +"),
    ("a load takes the minutes for the hours", SOC, "(r->reg[RTC_LOAD_HOUR] & 0x1F) * 3600u + (r->reg[RTC_LOAD_MIN] & 0x3F) * 60u +",
     "(r->reg[RTC_LOAD_MIN] & 0x1F) * 3600u + (r->reg[RTC_LOAD_HOUR] & 0x3F) * 60u +"),
    ("the load bit stays set", SOC, "r->reg[RTC_CCR] = v & 0x03;", "r->reg[RTC_CCR] = v & 0x07;"),
    ("any write to the control register loads", SOC, "\tif (v & 0x04) {\n\t\tr->base_seconds = (uint64_t)", "\tif (v & 0x07) {\n\t\tr->base_seconds = (uint64_t)"),
    ("the run bit is read from bit 0", SOC, "r->running = v & 0x02;", "r->running = v & 0x01;"),
    ("the valid flag is not kept", SOC, "if (reg > RTC_DAY_H && reg < sizeof r->reg)", "if (reg > RTC_DAY_H && reg < RTC_LOAD_VSTAT)"),
    ("a write to a register the notes do not name is not counted", SOC, "if (reg < RTC_LOAD_SEC || reg > RTC_LOAD_VSTAT)\n\t\t\tr->other_writes++;",
     "if (reg < RTC_LOAD_SEC || reg > RTC_LOAD_VSTAT)\n\t\t\tr->other_writes += 0;"),
    ("a clock set before is not marked valid", SOC, "r->reg[RTC_LOAD_VSTAT] = 0x01;", "r->reg[RTC_LOAD_VSTAT] = 0x00;"),
    ("a clock never set runs", SOC, "memset(s, 0, sizeof *s);\n\ts->audio.mic_at = s->audio.spk_at = UINT64_MAX;",
     "memset(s, 0, sizeof *s);\n\ts->rtc.running = true;\n\ts->audio.mic_at = s->audio.spk_at = UINT64_MAX;"),
    ("the clock is reset with the chip", SOC, "s->i2c2.tx_count = s->i2c2.rx_head = s->i2c2.rx_count = 0;",
     "s->i2c2.tx_count = s->i2c2.rx_head = s->i2c2.rx_count = 0;\n\tmemset(&s->rtc, 0, sizeof s->rtc);"),
    # the port it is on
    ("the port is not reset with the chip", SOC, "s->i2c2.con = s->i2c2.tar = s->i2c2.intr_mask =", "s->i2c2.tar = s->i2c2.intr_mask ="),
    ("the first byte of a transfer is taken as data", SOC, "\t\t\telse if (p->first)\n\t\t\t\ts->rtc.pointer = (uint8_t)w;",
     "\t\t\telse if (!p->first)\n\t\t\t\ts->rtc.pointer = (uint8_t)w;"),
    ("every address on the bus is the clock", SOC, "bool rtc = (p->tar & 0x7F) == RTC_ADDR;", "bool rtc = (p->tar & 0x7F) != 0x7F;"),
    ("a bus with no device reads 00", SOC, "uint8_t v = 0xFF;   // assumed: what a bus with no device on it reads as",
     "uint8_t v = 0x00;   // assumed: what a bus with no device on it reads as"),
    ("a transfer goes out without the start bit", SOC, "if (!p->enable || !p->start || !p->tx_count)", "if (!p->enable || !p->tx_count)"),
    ("the receive flag never clears", SOC, "(p->tx_count == 0 ? 0x04 : 0) | (p->rx_count ? 0x08 : 0) |\n\t\t       (p->rx_count == HRC_I2C_FIFO ? 0x10 : 0);",
     "(p->tx_count == 0 ? 0x04 : 0) | 0x08 |\n\t\t       (p->rx_count == HRC_I2C_FIFO ? 0x10 : 0);"),
    ("the port reads enabled after it is turned off", SOC, "case I2C_ENABLE_STATUS: return p->enable;", "case I2C_ENABLE_STATUS: return 1;"),
    ("the clock's bus answers no read", SOC, "\tcase I2C2_BASE: return i2c_read(s, off);\n", ""),
    # the eFuse
    ("the eFuse goes on where it stopped at a new chip select", SOC, "\tif (n == 2 && on)\n\t\ts->efuse_at = 0;", "\tif (n == 2 && on)\n\t\ts->efuse_at += 0;"),
    ("the eFuse gives its bytes back to front", SOC, "return s->efuse[s->efuse_at++ % sizeof s->efuse];", "return s->efuse[7 - s->efuse_at++ % sizeof s->efuse];"),
    ("SPI master 3 takes no write", SOC, "\tcase SPI3_BASE: ssi_write(s, 2, off, v); return;\n", ""),
    # the options
    ("--efuse takes one digit for a byte", HOST, 'sscanf(efuse + 2 * k, "%2x", &byte);', 'sscanf(efuse + 2 * k, "%1x", &byte);'),
    ("--rtc forgets the day", HOST, "hrc_rtc_set(&b.soc, (uint64_t)days * 86400u + h * 3600u + m * 60u + sec);",
     "hrc_rtc_set(&b.soc, (uint64_t)0 * days * 86400u + h * 3600u + m * 60u + sec);"),
    ("the report gives the clock's time without its minutes", HOST, "(unsigned)(t % 86400u / 3600u), (unsigned)(t % 3600u / 60u), (unsigned)(t % 60u), t, s->rtc.loads,",
     "(unsigned)(t % 86400u / 3600u), 0u, (unsigned)(t % 60u), t, s->rtc.loads,"),
    ("the report gives the clock's day one too high", HOST, "(unsigned)(t / 86400u) & 0xFFFF,", "((unsigned)(t / 86400u) + 1u) & 0xFFFF,"),
    # the PLL register rewritten in use
    ("a blank PLL register in use counts as outside the model", SOC, "\t\t\ts->clock_pll_rewrites += !s->clock_pll_blank;",
     "\t\t\ts->clock_pll_rewrites += !s->clock_pll_blank;\n\t\t\ts->clock_unsupported++;"),
    ("the chip falls to the oscillator's rate while the PLL register is blank", SOC, "cpu_div = s->pll_div ? s->pll_div : 1;",
     "cpu_div = HRC_CPU_HZ / HRC_OSC_HZ;"),
    ("a blank PLL register in use is not counted", SOC, "s->clock_pll_rewrites += !s->clock_pll_blank;", "s->clock_pll_rewrites += 0;"),
    ("every clock write counts a blank PLL register again", SOC, "s->clock_pll_rewrites += !s->clock_pll_blank;", "s->clock_pll_rewrites += 1;"),
    ("the blank flag never clears", SOC, "\tif (!blank)\n\t\ts->clock_pll_blank = false;", "\tif (!blank && false)\n\t\ts->clock_pll_blank = false;"),
    ("the blank flag is never set", SOC, "\t\t\ts->clock_pll_blank = true;\n", ""),
    ("a PLL setting the model cannot run at is not counted", SOC, "\t\t} else {\n\t\t\ts->clock_unsupported++;\n\t\t}",
     "\t\t} else {\n\t\t\ts->clock_unsupported += 0;\n\t\t}"),
    ("the report leaves the PLL rewrites at 0", HOST, "s->clock_changes, s->clock_unsupported, s->clock_switch_unlocked, s->clock_pll_rewrites,",
     "s->clock_changes, s->clock_unsupported, s->clock_switch_unlocked, (uint64_t)0,"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--slice", default=":", help="A:B, only the defects from number A up to B (to run parts side by side)")
    ap.add_argument("--port", default="7790", help="the first of the four ports the check uses")
    ap.add_argument("--work", default="rtc", help="the name of the build folder under build/mut")
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", args.work)
    first, last = (int(x) if x else None for x in args.slice.split(":"))
    todo = [m for m in MUTANTS if not args.only or args.only in m[0]][first:last]
    missed = broken = 0
    for name, path, old, new in todo:
        try:
            exe = mutant.build(work, path, old, new)
        except ValueError as e:
            print("BROKEN  %s: %s" % (name, e), flush=True)
            broken += 1
            continue
        try:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "rtc_check.py"), "--fw", args.fw, "--rf", args.rf,
                                "--port", args.port], capture_output=True, text=True, timeout=900,
                               env=dict(os.environ, TWIN_DM32=exe))
            code, text = r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired as e:
            code, text = -1, "the check did not end: %s" % ((e.stdout or b"").decode(errors="replace")[-200:])
        fails = [line[6:120] for line in text.split("\n") if line.startswith("FAIL")]
        oks = sum(1 for line in text.split("\n") if line.startswith("ok  "))
        if code == 1 and fails:
            print("caught  %s: %d of %d checks failed, first: %s" % (name, len(fails), len(fails) + oks, fails[0]), flush=True)
        elif code == 0:
            print("MISSED  %s" % name, flush=True)
            missed += 1
        else:
            print("BROKEN  %s: the check could not run: %s" % (name, text.strip()[-240:]), flush=True)
            broken += 1
    print("\nplanted: %d   missed: %d   broken entries: %d" % (len(todo), missed, broken))
    return 1 if missed or broken else 0


if __name__ == "__main__":
    sys.exit(main())
