#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Writes random instances of every instruction form in the table extracted from the ISA manual.

Usage: gen_form_corpus.py TABLE.json OUT.s OUT.map PER_FORM SEED

OUT.s is assembly source: one .short per half-word, in .text, so the assembler makes an object for the right CPU
and objdump disassembles it as code. OUT.map lists "offset form-name", for the per-form report of
v1_decoder_check.py --forms.

PC-relative literal loads (lrw, jmpi, jsri) are left out of the random part: objdump marks their targets as
literal pools, which would turn other instances into data. The firmware image checks those forms instead."""
import json
import random
import sys

table, out_s, out_map, per_form, seed = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
rng = random.Random(seed)
lines = ['\t.text']
fmap = []
offset = 0
skipped = []
for form in json.load(open(table)):
    name, pat = form['name'], form['pattern']
    if name.startswith(('lrw', 'jmpi', 'jsri', 'lrs', 'srs', 'grs')):
        skipped.append(name)
        continue
    for _ in range(per_form):
        w = int(''.join(ch if ch in '01' else rng.choice('01') for ch in pat), 2)
        fmap.append(f'{offset:x} {name}')
        if len(pat) == 16:
            lines.append(f'\t.short 0x{w:04x}')
            offset += 2
        else:
            lines.append(f'\t.short 0x{w >> 16:04x}, 0x{w & 0xFFFF:04x}')
            offset += 4
open(out_s, 'w').write('\n'.join(lines) + '\n')
open(out_map, 'w').write('\n'.join(fmap) + '\n')
print(f'{len(fmap)} instances, {per_form} per form, {offset} bytes; left out: {" ".join(skipped)}')
