#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of tx_check.py can fail: plants one defect at a time in the twin's transmitter (the
amplifiers and their watch in the board model, the modem's FM transmitter, the RF chip's transmit audio stage, the
recording of the carrier), builds that twin, and requires a check to report it.

Usage: tx_mutate.py --fw IMAGE.bin --rf ../radiofoundry [--only TEXT] [--slice A:B --port N --work NAME]

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
SOC, RF, BOARD, HOST = "src/soc/hrc7000.c", "src/chips/fd6818.c", "src/board/dm32.c", "src/host/twin_dm32.c"
MUTANTS = [
    # the amplifiers
    ("the drive is taken from DAC channel A", BOARD, "(uint16_t)(b->soc.dac_reg[3] & 0xFFF);", "(uint16_t)(b->soc.dac_reg[2] & 0xFFF);"),
    ("a powered-down DAC channel still drives", BOARD, "|| (b->soc.dac_reg[0] & 2) ? 0 :", "|| (b->soc.dac_reg[0] & 0) ? 0 :"),
    ("the two amplifiers' select pins are swapped", BOARD,
     "bool vhf = dm32_pin_out(b, PIN_PA_VHF, &level) && level, uhf = dm32_pin_out(b, PIN_PA_UHF, &level) && level;",
     "bool vhf = dm32_pin_out(b, PIN_PA_UHF, &level) && level, uhf = dm32_pin_out(b, PIN_PA_VHF, &level) && level;"),
    ("an amplifier counts as on with no drive", BOARD, "bool on = b->soc.stage != HRC_STAGE_OFF && (vhf || uhf) && drive;",
     "bool on = b->soc.stage != HRC_STAGE_OFF && (vhf || uhf);"),
    ("the receive amplifiers are read from each other's pin", BOARD, "band == 1 ? PIN_LNA_VHF : PIN_LNA_UHF", "band == 1 ? PIN_LNA_UHF : PIN_LNA_VHF"),
    # the watch on them
    ("the watch for an amplifier without a carrier is blind", BOARD, "b->tx_no_carrier += !carrier;", "b->tx_no_carrier += 0 * !carrier;"),
    ("the watch for the wrong band is blind", BOARD, "b->tx_wrong_band += (vhf && uhf) || (hz >= 300000000u ? vhf : uhf);",
     "b->tx_wrong_band += (vhf && uhf);"),
    ("the VHF band is taken to reach 274 MHz", BOARD, "hz <= 174000000u", "hz <= 274000000u"),
    ("the watch for a receive amplifier left on is blind", BOARD, "b->tx_lna_on += dm32_lna_on(b, 1) || dm32_lna_on(b, 2);",
     "b->tx_lna_on += 0 * dm32_lna_on(b, 1);"),
    ("the RF chip's own tone is not counted", BOARD, "b->tx_rf_tone += carrier && fd6818_tx_own_ctcss_mhz(&b->rf);",
     "b->tx_rf_tone += 0 * carrier;"),
    ("a carrier counts without the RF chip in transmit", RF, "return c->reg[REG_STATE] == STATE_TX && fd6818_can_lock(c);",
     "return fd6818_can_lock(c);"),
    # the record
    ("an over is never closed in the record", BOARD, "\t\tif (b->tx_on)\n\t\t\tb->tx_log[(b->tx_keyups - 1) % DM32_TX_LOG].end = now;",
     "\t\tif (b->tx_on)\n\t\t\tb->tx_log[(b->tx_keyups - 1) % DM32_TX_LOG].end = 0 * now;"),
    ("the time on the air is not counted", BOARD, "\t\tb->tx_samples++;\n", "\t\tb->tx_samples += 0;\n"),
    ("the record keeps an over's first drive, not its highest", BOARD, "\t\tif (drive > k->drive)\n", "\t\tif (!k->drive)\n"),
    ("the time the RF chip had is not measured", BOARD, "k->settle = now - fd6818_tuned_at(&b->rf);", "k->settle = 0 * fd6818_tuned_at(&b->rf);"),
    # the microphone on its way to the carrier
    ("the cable in the jack does not cut the microphone on the air", BOARD,
     "if (b->mic_source && !(b->cable_in && !b->mic_through_cable))\n\t\t\t\tb->mic_source(b->mic_ctx, &mic, 1);",
     "if (b->mic_source)\n\t\t\t\tb->mic_source(b->mic_ctx, &mic, 1);"),
    ("the codec's gain is not applied on the way to the carrier", SOC, "audio_gain(mic, s->mbuf[CODEC_BASE + CODEC_GCR_ADCL] & 0x3F);",
     "audio_gain(mic, 0 * s->mbuf[CODEC_BASE + CODEC_GCR_ADCL]);"),
    ("the codec's mute does not silence the FM microphone", SOC, "v = s->mbuf[CODEC_BASE + CODEC_CR_ADC] & 0x80 ? 0 : audio_gain(mic,",
     "v = s->mbuf[CODEC_BASE + CODEC_CR_ADC] & 0x00 ? 0 : audio_gain(mic,"),
    # the modem's FM transmitter
    ("the modem sends without FM_PTT", SOC, "return s->stage != HRC_STAGE_OFF && (sys_get(s, FM_PTT) & 1) && (sys_get(s, WORK_MODE) & 0x80);",
     "return s->stage != HRC_STAGE_OFF && (sys_get(s, WORK_MODE) & 0x80);"),
    ("the modem's limiter does not hold the voice", SOC, "v = v > limit ? limit : v < -limit ? -limit : v;", "v += 0 * limit;"),
    ("the voice is twice as strong on the carrier", SOC, "* (int32_t)(c & 0xFF) * 516 / 20480);", "* (int32_t)(c & 0xFF) * 516 / 10240);"),
    ("12.5 kHz does not halve the voice", SOC, "\tif (!(sys_get(s, FM_BANDWIDTH) & 8))\n\t\tdev /= 2;", "\tif (!(sys_get(s, FM_BANDWIDTH) & 8))\n\t\tdev /= 1;"),
    ("the CTCSS tone's deviation is said to be 6 Hz a step", SOC, "& 0xFF) * 15 / 2;", "& 0xFF) * 12 / 2;"),
    ("the tone on the carrier is half as strong as the modem says", SOC, "(int32_t)(hrc_fm_tx_ctcss_dev_hz(s) * 4) / 32767;",
     "(int32_t)(hrc_fm_tx_ctcss_dev_hz(s) * 2) / 32767;"),
    ("the CTCSS table is read one address off", SOC, "return addr < 0x34 ? ctcss_by_addr[addr] * 100u : 0;",
     "return addr < 0x34 ? ctcss_by_addr[addr ? addr - 1 : 0] * 100u : 0;"),
    ("the step of a tone that is no standard tone is 1 % off", SOC, "* 1000000u) / 65536u);", "* 1000000u) / 64881u);"),
    ("the tone is 1 % fast on the carrier", SOC, "s->audio.fm_tone_phase += (uint32_t)(((uint64_t)mhz << 32) / 8000000u);",
     "s->audio.fm_tone_phase += (uint32_t)(((uint64_t)mhz << 32) / 7920000u);"),
    ("the tone goes out without CTCSS being on", SOC, "\tif (!(sys_get(s, FM_MOD) & 8))\n\t\treturn 0;", "\tif (!(sys_get(s, FM_MOD) & 8) && !sys_get(s, CTCSS_ADDR))\n\t\treturn 0;"),
    # the RF chip's transmit audio stage
    ("the RF chip's mute does not silence the carrier", RF, "\tif (c->reg[REG_TX_AUDIO] & 0x8000)\n\t\tdev = 0;", "\tif (c->reg[REG_TX_AUDIO] & 0x8000)\n\t\tdev += 0;"),
    ("the RF chip's stage does not limit", RF, "dev = dev > limit ? limit : dev < -limit ? -limit : dev;", "dev += 0 * limit;"),
    ("the RF chip's own tone does not reach the carrier", RF, "* (375 * 4) / (0x45 * 32767));", "* (0 * 4) / (0x45 * 32767));"),
    # the recording
    ("the recording of the carrier is at half scale", HOST, "\twav_put(&wav_air, sample);", "\twav_put(&wav_air, (int16_t)(sample / 2));"),
    ("the recording goes on with the last sample off the air", BOARD, "\tif (b->tx_sink)\n\t\tb->tx_sink(b->tx_ctx, out);",
     "\tif (b->tx_sink)\n\t\tb->tx_sink(b->tx_ctx, on ? out : (int16_t)(b->tx_dev_peak / 8));"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--slice", default=":", help="A:B, only the defects from number A up to B (to run parts side by side)")
    ap.add_argument("--port", default="7730", help="the first of the four ports the check uses")
    ap.add_argument("--work", default="tx", help="the name of the build folder under build/mut")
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
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "tx_check.py"), "--fw", args.fw, "--rf", args.rf,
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
