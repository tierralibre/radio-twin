#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""V2: the CPU core against compiled C.

Every program in tests/cpu/t_*.c, and random-expression programs from gen_rand_c.py, is built twice: natively,
and for the radio's CPU with the firmware's compiler flags at several optimization levels. The C-SKY builds run in
build/twin-run. The outputs must be the same text and the exit status must be 0.

The reference is the C standard as two unrelated compilers implement it, not this project's own reading of the
instruction manual: a wrong instruction changes a hash line.

Programs named s_*.c have no native twin (system instructions, exceptions). They check themselves: exit status 0
and no line starting with FAIL. They guard the model; they do not prove it matches the chip.

Three results per run: ok, FAIL, and OPEN. OPEN is a difference in a run that executed "rotl" with a count above
31, where the vendor's guide and the compiler disagree and only the radio can say which is right. Such a run is
repeated with the other setting (--rotl-mod32): if it then matches, the difference is that question and nothing
else.

Also reports which instructions ran, and which instructions of a firmware listing never did (--firmware-dis).
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CPU_FLAGS = ['-mcpu=ck803s', '-mlittle-endian', '-mno-high-registers', '-msoft-float']
# What objdump calls an instruction the twin names differently.
ALIAS = {'rts': 'jmp'}


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--cross', default='csky-elf-', help='tool prefix of the C-SKY compiler')
    ap.add_argument('--opts', default='-O0,-O1,-Os,-O2,-O3')
    ap.add_argument('--random', type=int, default=6, help='random programs to generate')
    ap.add_argument('--random-funcs', type=int, default=120)
    ap.add_argument('--seed', type=int, default=1, help='first random seed')
    ap.add_argument('--firmware-dis', help='objdump listing of a firmware image, for the coverage report')
    ap.add_argument('--only', help='run only tests whose name contains this')
    args = ap.parse_args()

    b = os.path.join(ROOT, 'build', 'v2')
    os.makedirs(b, exist_ok=True)
    gcc = args.cross + 'gcc'
    rt = os.path.join(ROOT, 'tests', 'cpu', 'rt')
    # TWIN_RUN names another build of the bench: the WebAssembly one, for web_check.py
    twin = os.environ.get('TWIN_RUN', os.path.join(ROOT, 'build', 'twin-run'))

    for src, obj in (('crt0.S', 'crt0.o'), ('syscalls.c', 'syscalls.o')):
        r = run([gcc, *CPU_FLAGS, '-Os', '-Wall', '-Wextra', '-Werror', '-c', '-o', os.path.join(b, obj),
                 os.path.join(rt, src)])
        if r.returncode:
            print(r.stderr)
            return 2

    tests = sorted(os.path.join(ROOT, 'tests', 'cpu', f) for f in os.listdir(os.path.join(ROOT, 'tests', 'cpu'))
                   if re.match(r'[ts]_.*\.c$', f))
    for i in range(args.random):
        path = os.path.join(b, f'rand_{args.seed + i}.c')
        r = run([sys.executable, os.path.join(ROOT, 'tools', 'gen_rand_c.py'), path, str(args.seed + i),
                 str(args.random_funcs)])
        if r.returncode:
            print(r.stderr)
            return 2
        tests.append(path)
    if args.only:
        tests = [t for t in tests if args.only in os.path.basename(t)]

    cov_path = os.path.join(b, 'coverage.txt')
    if os.path.exists(cov_path):
        os.remove(cov_path)
    failed, opened = [], []
    manifest = []
    total = collections.Counter()
    runs = 0

    def stat(stderr, key):
        m = re.search(key + r' (\d+)', stderr)
        return int(m.group(1)) if m else 0

    for src in tests:
        name = os.path.splitext(os.path.basename(src))[0]
        self_check = name.startswith('s_')
        want = None
        if not self_check:
            native = os.path.join(b, name + '.native')
            r = run(['cc', '-std=gnu99', '-O1', '-ffp-contract=off', '-w', '-o', native, src])
            if r.returncode:
                print(f'{name}: native build failed\n{r.stderr}')
                failed.append((name, 'native build'))
                continue
            ref = run([native])
            if ref.returncode:
                print(f'{name}: native run exit {ref.returncode}')
                failed.append((name, 'native run'))
                continue
            want = ref.stdout

        def good(t):
            if t.returncode != 0:
                return False
            if self_check:
                return not any(line.startswith('FAIL') for line in t.stdout.split('\n'))
            return t.stdout == want

        row = []
        for opt in args.opts.split(','):
            elf = os.path.join(b, f'{name}{opt}.elf')
            r = run([gcc, *CPU_FLAGS, opt, '-std=gnu99', '-w', '-nostartfiles', '-Wl,--no-warn-rwx-segments',
                     '-T', os.path.join(rt, 'link.ld'), '-o', elf, os.path.join(b, 'crt0.o'), src,
                     os.path.join(b, 'syscalls.o')])
            if r.returncode:
                print(f'{name} {opt}: C-SKY build failed\n{r.stderr[-1500:]}')
                failed.append((name, opt + ' build'))
                row.append('BUILD')
                continue
            manifest.append({'elf': elf, 'want': want, 'self_check': self_check})
            t = run([twin, '--coverage', cov_path, elf])
            runs += 1
            total['insns'] += stat(t.stderr, 'after')
            total['unaligned reads'] += stat(t.stderr, 'unaligned reads')
            total['unaligned writes'] += stat(t.stderr, 'writes')
            over = stat(t.stderr, 'rotl over 31:')
            total['rotl over 31'] += over
            if good(t):
                row.append('ok')
                continue
            ours = t.stdout.split('\n')
            ref_lines = want.split('\n') if want is not None else []
            bad = [(i, w, o) for i, (w, o) in enumerate(zip(ref_lines, ours)) if w != o]
            bad += [(i, '', o) for i, o in enumerate(ours) if self_check and o.startswith('FAIL')]
            if over and good(run([twin, '--rotl-mod32', elf])):
                row.append('OPEN')
                opened.append((name, opt, over, [w.split()[0] for _, w, _ in bad]))
                continue
            row.append('FAIL')
            failed.append((name, opt))
            print(f'{name} {opt}: exit {t.returncode}, {len(bad)} lines differ'
                  f'{" (and the line counts differ)" if want is not None and len(ours) != len(ref_lines) else ""}')
            for i, w, o in bad[:6]:
                print(f'    line {i + 1}: native "{w}"  twin "{o}"')
            if t.stderr.strip():
                print('    ' + t.stderr.strip().split('\n')[-1])
        print(f'{name:<12} ' + ' '.join(f'{o}:{s}' for o, s in zip(args.opts.split(','), row)))

    json.dump(manifest, open(os.path.join(b, 'manifest.json'), 'w'))
    executed = collections.Counter()
    if os.path.exists(cov_path):
        for line in open(cov_path):
            op, n = line.split()
            executed[op] += int(n)
    print(f'\nruns: {runs}   ok: {runs - len(failed) - len(opened)}   FAIL: {len(failed)}   OPEN: {len(opened)}')
    print(f'instructions executed in the twin: {total["insns"]}')
    print(f'unaligned reads: {total["unaligned reads"]}   unaligned writes: {total["unaligned writes"]}   '
          f'rotl with a count above 31: {total["rotl over 31"]}')
    for name, opt, over, groups in opened:
        print(f'OPEN  {name} {opt}: differs only with the guide\'s rotl ({over} rotates by more than 31); '
              f'lines: {", ".join(groups)}')
    print(f'distinct instructions executed: {len(executed)}')
    if args.firmware_dis:
        used = collections.Counter()
        for line in open(args.firmware_dis, errors='replace'):
            p = line.rstrip('\n').split('\t')
            if len(p) >= 3 and re.match(r'^ +[0-9a-f]+:$', p[0]):
                m = p[2].strip()
                if m and not m.startswith('.'):
                    used[ALIAS.get(m, m)] += 1
        never = sorted((n, m) for m, n in used.items() if m not in executed)
        covered = sum(n for m, n in used.items() if m in executed)
        print(f'firmware: {len(used)} distinct instructions; {len(used) - len(never)} of them executed here, '
              f'covering {100.0 * covered / sum(used.values()):.2f} % of the image\'s instructions')
        if never:
            print('in the firmware but never executed here: ' + ', '.join(f'{m} ({n})' for n, m in never))
        extra = sorted(m for m in executed if m not in used)
        if extra:
            print('executed here but not in the firmware: ' + ' '.join(extra))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
