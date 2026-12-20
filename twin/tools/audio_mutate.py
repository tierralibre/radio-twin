#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the checks of audio_check.py can fail: plants one defect at a time in the twin's sound (the modem's
prompt FIFO and PCM interrupts, the codec, the speaker's switch, amplifier and volume knob, the recording), builds
that twin, and requires a check to report it.

Usage: audio_mutate.py --fw IMAGE.bin --rf ../radiofoundry [--only TEXT]

Exit status 0 only when every planted defect was reported.
"""
import argparse
import os
import subprocess
import sys

import mutant

ROOT = mutant.ROOT
SOC, BOARD, HOST = "src/soc/hrc7000.c", "src/board/dm32.c", "src/host/twin_dm32.c"
POP = "v += (int16_t)(a->ring[a->ring_rd] | a->ring[(a->ring_rd + 1) % HRC_PROMPT_RING] << 8);"
FULL = "\t\tif (s->audio.ring_count > HRC_PROMPT_RING / 2)\n\t\t\tv |= AUD_RING_FULL;"
MUTANTS = [
    ("samples are taken high byte first", SOC, POP,
     "v += (int16_t)(a->ring[a->ring_rd] << 8 | a->ring[(a->ring_rd + 1) % HRC_PROMPT_RING]);"),
    # The fault RadioFoundry measured on a radio when a push lands in the half being played (modem-hrc7000.md 8.4)
    ("each push plays one push early or late", SOC, POP,
     "v += (int16_t)(a->ring[a->ring_rd ^ 64] | a->ring[((a->ring_rd + 1) % HRC_PROMPT_RING) ^ 64] << 8);"),
    ("one sample in a thousand is lost", SOC, "\t\t\t\ta->ring_played++;\n",
     "\t\t\t\ta->ring_played++;\n\t\t\t\tif (a->ring_played % 997 == 0 && a->ring_count >= 2) {\n"
     "\t\t\t\t\ta->ring_rd = (a->ring_rd + 2) % HRC_PROMPT_RING;\n\t\t\t\t\ta->ring_count -= 2;\n\t\t\t\t}\n"),
    ("the sample clock runs 1.3 % slow", SOC, "#define AUDIO_TICK     (HRC_CPU_HZ / HRC_AUDIO_HZ)",
     "#define AUDIO_TICK     (HRC_CPU_HZ / HRC_AUDIO_HZ + 273)"),
    ("the FIFO never says it is full", SOC, FULL, "\t\tif (0)\n\t\t\tv |= AUD_RING_FULL;"),
    ("the FIFO always says it is full", SOC, FULL, "\t\tif (1)\n\t\t\tv |= AUD_RING_FULL;"),
    ("the FIFO says it is full with one push in it", SOC, FULL, "\t\tif (s->audio.ring_count > 0)\n\t\t\tv |= AUD_RING_FULL;"),
    ("the microphone block comes every 20 ms", SOC, "a->mic_at += PCM_PERIOD;", "a->mic_at += 2 * PCM_PERIOD;"),
    ("the microphone block asks for no interrupt", SOC, "\t\ta->pcm_wr = true;", "\t\ta->pcm_wr = false;"),
    ("the microphone's interrupt request cannot be taken back", SOC,
     "\tif (bits & AUD_PCM_MIC)\n\t\ts->audio.pcm_wr = false;", "\t(void)bits;"),
    ("the codec's line out is 6 dB too loud", SOC, "v = audio_gain(v, g < 32 ? -(int)g : 64 - (int)g);",
     "v = audio_gain(v, 6 + (g < 32 ? -(int)g : 64 - (int)g));"),
    ("the codec's mute bit is read upside down", SOC, "if ((s->mbuf[CODEC_BASE + CODEC_CR_DAC] & 0x80) ||",
     "if (!(s->mbuf[CODEC_BASE + CODEC_CR_DAC] & 0x80) ||"),
    ("the amplifier's pin is read upside down", BOARD, "dm32_pin_out(b, PIN_AUDIO_AMP, &level) && level;",
     "dm32_pin_out(b, PIN_AUDIO_AMP, &level) && !level;"),
    ("the speaker switch is read upside down", BOARD, "return dm32_pin_out(b, PIN_SPK_SOURCE, &level) && level;",
     "return dm32_pin_out(b, PIN_SPK_SOURCE, &level) && !level;"),
    ("the microphone switch is read upside down", BOARD, "return dm32_pin_out(b, PIN_MIC_PATH, &level) && level;",
     "return !(dm32_pin_out(b, PIN_MIC_PATH, &level) && level);"),
    ("the volume knob does nothing", BOARD, "(int16_t)(in * (int32_t)b->volume / 100)", "(int16_t)in"),
    ("the recording loses a sample now and then", HOST, "\t\tfputc(v & 0xFF, w->f);\n",
     "\t\tif (w->samples % 3000 == 2999) {\n\t\t\tw->samples++;\n\t\t\treturn;\n\t\t}\n\t\tfputc(v & 0xFF, w->f);\n"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fw", required=True)
    ap.add_argument("--rf", default=os.path.join(ROOT, "..", "radiofoundry"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    args = ap.parse_args()
    work = os.path.join(ROOT, "build", "mut", "audio")
    todo = [m for m in MUTANTS if not args.only or args.only in m[0]]
    missed = broken = 0
    for name, path, old, new in todo:
        try:
            exe = mutant.build(work, path, old, new)
        except ValueError as e:
            print("BROKEN  %s: %s" % (name, e), flush=True)
            broken += 1
            continue
        try:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "audio_check.py"), "--fw", args.fw, "--rf", args.rf,
                                "--port", "7730"], capture_output=True, text=True, timeout=600,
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
