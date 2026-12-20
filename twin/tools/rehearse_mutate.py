#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the rehearsals of rehearse.py can fail: plants one defect at a time in the boot ROM model, the clock
model, the flash ports, the flash chip or the loader model, builds that twin, and requires the scene named with the
defect to report it.

Usage: rehearse_mutate.py --rf ../radiofoundry [--only TEXT] [--port N]
Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
SOC, NOR, BOARD, LOADER = "src/soc/hrc7000.c", "src/chips/spi_nor.c", "src/board/dm32.c", "src/board/dm32_loader.c"
# (what is wrong, file, text, replacement, the scene that has to notice)
MUTANTS = [
    ("boot ROM: a wrong byte in the greeting", SOC, "{ 0x00, 0x02, 0x24, 0x00, 0x03 }", "{ 0x00, 0x02, 0x25, 0x00, 0x03 }",
     "backup-quick"),
    ("boot ROM: a block is acknowledged with the wrong code", SOC, "rom_reply(s, 0x05, 4);", "rom_reply(s, 0x06, 4);",
     "backup-quick"),
    ("boot ROM: a block lands one byte off", SOC, "memcpy(s->ram + (addr - HRC_RAM_BASE), pl + 8, len);",
     "memcpy(s->ram + (addr - HRC_RAM_BASE), pl + 9, len - 1);", "backup-quick"),
    ("boot ROM: good checksums refused", SOC, "if ((sum & 0xFF) != r->buf[2]) {", "if ((sum & 0xFF) == r->buf[2]) {",
     "backup-quick"),
    # Not "two bytes past": RadioFoundry's RAM program begins with a 4-byte "interrupts off", and its second half
    # read alone is a harmless shift, so a start two bytes late works, here and (by the same reading) on a radio.
    ("boot ROM: the program starts 256 bytes past its address", SOC, "r->start_addr = addr;", "r->start_addr = addr + 0x100;",
     "backup-quick"),
    ("boot ROM: the window never closes", SOC, "if (r->state == ROM_WINDOW && now >= r->at)", "if (false)", "window"),
    ("clock: the chip is not on the oscillator after a reset", SOC, "sys_set(s, CLK_MGR_CTRL, 0x0C);",
     "sys_set(s, CLK_MGR_CTRL, 0x00);", "backup-quick"),
    ("clock: the timers run at half their rate", SOC,
     "return s->apb_base_tick + (s->cpu.cycles - s->apb_base_cycle) / s->apb_div;",
     "return s->apb_base_tick + (s->cpu.cycles - s->apb_base_cycle) / (2 * s->apb_div);", "backup-quick"),
    ("flash port: chip select lets go when the transmit FIFO is empty", SOC,
     "\t\tssi_rx_push(p, ssi_frame(s, n, 0));\n\t\tp->rx_left--;\n\t}\n}",
     "\t\tssi_rx_push(p, ssi_frame(s, n, 0));\n\t\tp->rx_left--;\n\t}\n\tssi_select(s, n, false);\n}", "backup-quick"),
    ("flash chip: one byte reads wrong", NOR, "in = f->addr < f->size ? f->mem[f->addr] : 0xFF;",
     "in = f->addr < f->size ? (uint8_t)(f->mem[f->addr] ^ (f->addr == 0x4321)) : 0xFF;", "backup-quick"),
    ("flash chip: the program flash names itself wrongly", BOARD, "b->pflash.jedec[2] = 0x14;", "b->pflash.jedec[2] = 0x15;",
     "backup-quick"),
    ("flash chip: one byte of the program flash reads differently every second time", NOR,
     "in = f->addr < f->size ? f->mem[f->addr] : 0xFF;",
     "{ static unsigned again; in = f->addr < f->size ? (uint8_t)(f->mem[f->addr] ^ "
     "(f->size == 0x100000 && f->addr == 0x4321 ? (again++ & 1) : 0)) : 0xFF; }", "procedure"),
    ("flash chip: the application's first word reads as blank", NOR, "in = f->addr < f->size ? f->mem[f->addr] : 0xFF;",
     "in = f->addr < f->size && (f->addr & ~3u) != 0xC000u ? f->mem[f->addr] : 0xFF;", "install"),
    ("flash chip: asking for its name counts as an erase", NOR, "case 0x9F: in = f->jedec[(k - 1) % 3]; break;",
     "case 0x9F: in = f->jedec[(k - 1) % 3]; f->erases += k == 1; break;", "install"),
    ("LEDs: the green one shows as red", BOARD, "lit |= dm32_pin_out(b, PIN_LED_GREEN, &level) && level ? 2 : 0;",
     "lit |= dm32_pin_out(b, PIN_LED_GREEN, &level) && level ? 1 : 0;", "backup-quick"),
    ("reset register: a soft reset does nothing", SOC, "if ((now & RSTN_RUN) != RSTN_RUN)", "if (false)", "install"),
    ("flash controller: execute in place never works in single-bit mode", SOC,
     "return div && HRC_CPU_HZ / s->cpu_div / div <= 50000000u;", "return false;", "window"),
    ("loader: update mode without the keys", LOADER, "if ((b->keys & keys) == keys) {", "if (true) {", "window"),
    ("loader: blocks written 1 KB too high", LOADER, "uint32_t addr = APP_OFFSET + l->next_block * BLOCK;",
     "uint32_t addr = APP_OFFSET + (l->next_block + 1) * BLOCK;", "update-quick"),
    ("loader: block checksum bytes swapped", LOADER,
     "crc16_xmodem(l->buf + 2, BLOCK) == (l->buf[2 + BLOCK] << 8 | l->buf[3 + BLOCK]) &&",
     "crc16_xmodem(l->buf + 2, BLOCK) == (l->buf[3 + BLOCK] << 8 | l->buf[2 + BLOCK]) &&", "update-quick"),
    ("loader: the erase stops one sector short", LOADER, "for (uint32_t a = APP_OFFSET; a < APP_END; a += 0x1000) {",
     "for (uint32_t a = APP_OFFSET; a < APP_END - 0x1000; a += 0x1000) {", "update-quick"),
    ("loader: it writes into its own area", LOADER, "#define APP_OFFSET   DM32_LOADER_SIZE",
     "#define APP_OFFSET   (DM32_LOADER_SIZE - 0x1000)", "update-quick"),
    ("loader: identifying it erases the application", LOADER, 'say(b, "BFUV32-V2", 9);\n\t\t\tl->state = L_STEP4;',
     'say(b, "BFUV32-V2", 9);\n\t\t\terase_app(b);\n\t\t\tl->state = L_STEP4;', "probe"),
    ("loader: it identifies itself again in the same power-on", LOADER, "\tcase L_STEP4:\n",
     "\tcase L_STEP4:\n\t\tif (byte == 0x52) {\n\t\t\tsay1(b, 0x06);\n\t\t\tl->state = L_STEP2;\n\t\t\tbreak;\n\t\t}\n", "probe"),
    ("loader: the wrong model name", LOADER, 'say(b, "BFUV32-V2", 9);', 'say(b, "BFUV32-V3", 9);', "update-quick"),
    # The recovery scenes: an install cut off part way, and the way back through the boot ROM
    ("loader: no update mode after an install that did not finish", LOADER, "if ((b->keys & keys) == keys) {",
     "if ((b->keys & keys) == keys && l->erases == l->finished) {", "interrupted"),
    ("loader: only its first erase works", LOADER, "static void erase_app(dm32_t *b)\n{\n",
     "static void erase_app(dm32_t *b)\n{\n\tif (b->loader.erases > 0) {\n\t\tb->loader.erases++;\n\t\treturn;\n\t}\n",
     "interrupted"),
    ("flash chip: one byte of the application is never programmed", NOR, "f->mem[a] &= f->page[i];",
     "f->mem[a] &= f->page[i] | (uint8_t)(f->size == 0x100000 && a == 0x54321 ? 0xFF : 0);", "rom-back"),
    ("flash chip: erasing the application's first sector wipes the sector below too", NOR,
     "memset(f->mem + addr, 0xFF, len);",
     "memset(f->mem + addr - (f->size == 0x100000 && addr == 0xC000 ? 0x1000 : 0), 0xFF, "
     "len + (f->size == 0x100000 && addr == 0xC000 ? 0x1000 : 0));", "rom-back"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--only", help="only the defects whose description holds this text")
    ap.add_argument("--port", default="7700", help="the first of the four ports the scenes use")
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", "rehearse")
    out = os.path.join(ROOT, "build", "mut", "rehearse_out")
    missed = broken = planted = 0
    for name, path, old, new, scene in MUTANTS:
        if args.only and args.only not in name:
            continue
        planted += 1
        try:
            exe = mutant.build(work, path, old, new)
        except ValueError as e:
            print("BROKEN  %s: %s" % (name, e), flush=True)
            broken += 1
            continue
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "rehearse.py"), "--rf", args.rf, "--only", scene,
                            "--port", args.port, "--out", out], capture_output=True, text=True, env=dict(os.environ, TWIN_DM32=exe))
        fails = [line[6:96] for line in r.stdout.split("\n") if line.startswith("FAIL")]
        if r.returncode not in (0, 1) or (r.returncode == 1 and not fails):
            # the rehearsal did not run: that says nothing about the defect
            print("BROKEN  %s: the scene %s could not run: %s" % (name, scene, (r.stdout + r.stderr).strip()[-200:]), flush=True)
            broken += 1
        elif r.returncode and fails:
            print("caught  %s: %d checks of %s failed, first: %s" % (name, len(fails), scene, fails[0]), flush=True)
        else:
            print("MISSED  %s (scene %s)" % (name, scene), flush=True)
            missed += 1
    print("\nplanted: %d   missed: %d   broken entries: %d" % (planted, missed, broken))
    return 1 if missed or broken else 0


if __name__ == "__main__":
    sys.exit(main())
