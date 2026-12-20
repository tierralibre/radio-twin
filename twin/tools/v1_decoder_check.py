#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""V1: the twin's decoder against the toolchain's disassembler.

Reads an objdump listing (csky-elf-objdump -d), feeds every item's address and raw bytes to build/twin-dis, and
compares mnemonic and operands token by token. Numbers are compared by value, so 0x10 and 16 are the same. For
lrw, jmpi and jsri objdump prints the literal's value and puts its address in a comment; the twin prints the
address, and that is what is compared.

Every listing line that carries bytes is accounted for as one of:
  agree         both decode the same instruction
  differ        both decode an instruction, not the same one
  twin-only     objdump prints data (.long, .short), the twin decodes an instruction
  objdump-only  objdump decodes an instruction, the twin says illegal
  both-data     objdump prints data and the twin says illegal (or the bytes are not one instruction)
A line with bytes that the script cannot parse is an error.

Exit status 0 when nothing differs and no line is unparsed. --strict also fails on objdump-only items.
"""
import argparse
import collections
import re
import subprocess
import sys

HAS_BYTES = re.compile(r'^\s*[0-9a-f]+:\t[0-9a-f]')
LINE = re.compile(r'^\s*([0-9a-f]+):\t([0-9a-f]+(?: [0-9a-f]+)*)\s*\t(\S+)[ \t]*(.*)$')
NUM = re.compile(r'^-?(0x[0-9a-f]+|\d+)$')


def tokens(ops):
    """Operand text to a list of comparable tokens."""
    out = []
    for t in re.split(r'[\s,()<>]+', ops.strip()):
        if not t:
            continue
        out.append(int(t, 0) & 0xFFFFFFFF if NUM.match(t) else t)
    return out


def parse_objdump(path):
    """Returns ([(addr, raw, mnemonic, operands, literal_address or None)], unparsed line count)."""
    items = []
    unparsed = 0
    for line in open(path, errors='replace'):
        line = line.rstrip('\n')
        if not HAS_BYTES.match(line):
            continue
        m = LINE.match(line)
        if not m:
            unparsed += 1
            if unparsed <= 5:
                print(f'UNPARSED: {line!r}')
            continue
        addr, raw, mnem, ops = m.group(1), m.group(2).replace(' ', ''), m.group(3), m.group(4)
        lit = None
        c = re.search(r'//\s*(?:0x)?([0-9a-f]+)', ops)
        if c:
            lit = int(c.group(1), 16)
        ops = re.sub(r'\s*//.*$', '', ops)
        if 'cr<' not in ops:
            ops = re.sub(r'\s*<[^>]*>\s*$', '', ops)   # a trailing <symbol+offset>
        items.append((addr, raw, mnem, ops, lit))
    return items, unparsed


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('listing', help='objdump output')
    ap.add_argument('--twin-dis', default='build/twin-dis')
    ap.add_argument('--show', type=int, default=20, help='differences to print')
    ap.add_argument('--forms', help='map file from gen_form_corpus.py: print a per-form report')
    ap.add_argument('--strict', action='store_true', help='fail on instructions only objdump decodes')
    args = ap.parse_args()

    items, unparsed = parse_objdump(args.listing)
    inp = ''.join(f'{a} {raw}\n' for a, raw, _, _, _ in items)
    res = subprocess.run([args.twin_dis], input=inp, capture_output=True, text=True, check=True)
    ours = res.stdout.rstrip('\n').split('\n')
    if len(ours) != len(items):
        print(f'twin-dis returned {len(ours)} lines for {len(items)} items')
        return 2

    form_of = {}
    if args.forms:
        for line in open(args.forms):
            off, name = line.split()
            form_of[int(off, 16)] = name

    kinds = collections.Counter()
    pairs = collections.Counter()
    mnems = set()
    per_form = collections.defaultdict(collections.Counter)
    only_objdump = collections.Counter()
    shown = 0
    for (addr, raw, mnem, ops, lit), line in zip(items, ours):
        _, tm, tops = line.split('\t')
        obj_data = mnem.startswith('.')
        twin_none = tm in ('illegal', 'data')
        if obj_data and twin_none:
            kind = 'both-data'
        elif obj_data:
            kind = 'twin-only'
        elif twin_none:
            kind = 'objdump-only'
            only_objdump[mnem] += 1
        else:
            want, got = tokens(ops), tokens(tops)
            if mnem in ('lrw', 'jmpi', 'jsri') and lit is not None:
                want = want[:-1] + [lit]
            kind = 'agree' if tm == mnem and want == got else 'differ'
            mnems.add(mnem)
        kinds[kind] += 1
        if form_of:
            per_form[form_of.get(int(addr, 16), '?')][kind] += 1
        if kind == 'differ':
            pairs[(mnem, tm)] += 1
            if shown < args.show:
                shown += 1
                print(f'DIFF {addr} {raw}: objdump "{mnem} {ops}"  twin "{tm} {tops}"')

    print(f'items: {len(items)}   ' + '   '.join(f'{k}: {kinds[k]}' for k in
          ('agree', 'differ', 'twin-only', 'objdump-only', 'both-data')) + f'   unparsed: {unparsed}')
    print(f'distinct mnemonics both decode: {len(mnems)}')
    if pairs:
        print('differences by (objdump, twin) mnemonic:')
        for (m, t), n in pairs.most_common(40):
            print(f'  {n:7d}  {m} / {t}')
    if only_objdump:
        print('decoded by objdump, illegal in the twin: ' +
              ', '.join(f'{m} ({n})' for m, n in sorted(only_objdump.items())))
    if form_of:
        groups = collections.defaultdict(list)
        for name, c in sorted(per_form.items()):
            n = sum(c.values())
            if c['differ']:
                g = 'DIFFER'
            elif c['agree'] == n:
                g = 'agree, every instance'
            elif c['agree'] and not c['objdump-only'] and not c['twin-only']:
                g = 'agree where objdump decodes; some instances are not valid encodings'
            elif c['both-data'] == n:
                g = 'not an instruction for this CPU in either'
            elif c['objdump-only'] and not c['agree'] and not c['twin-only']:
                g = 'objdump decodes, the twin does not implement'
            else:
                g = 'mixed'
                name += '[' + ' '.join(f'{k}={v}' for k, v in c.items()) + ']'
            groups[g].append(name)
        print('per form:')
        for g, names in sorted(groups.items()):
            print(f'  {g} ({len(names)}): {" ".join(names)}')
    bad = kinds['differ'] or unparsed or (args.strict and kinds['objdump-only'])
    return 1 if bad or not kinds['agree'] else 0


if __name__ == '__main__':
    sys.exit(main())
