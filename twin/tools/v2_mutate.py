#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Proves that V2 can fail: plants one defect at a time in the interpreter and replays the V2 programs.

Usage: v2_mutate.py            (after tools/v2_run.py, which leaves build/v2/manifest.json)

Each entry of MUTANTS replaces one piece of src/cpu/ck_exec.c with a wrong one. The mutant is built and runs the
programs of the last V2 run, with the rotate setting the compiler expects, so the only difference from a
passing run is the planted defect. A mutant is "caught" when at least one program's output changes, and
"missed" when every program still passes: a missed mutant is an instruction, or a case of one, that V2 does not
check, whatever the coverage report says about it having run.

Exit status 0 when every mutant is caught or listed in EXPECTED_MISSED with its reason.
"""
import concurrent.futures
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'src', 'cpu', 'ck_exec.c')

# (name, text in ck_exec.c, wrong text)
MUTANTS = [
    ('addc drops the carry out', 'cpu->c = (uint32_t)(t >> 32);', 'cpu->c = 0;'),
    ('addc ignores the carry in', '(uint64_t)R[rx] + R[ry] + cpu->c;', '(uint64_t)R[rx] + R[ry];'),
    ('subc borrow off by one', 'cpu->c = a >= b;', 'cpu->c = a > b;'),
    ('subc ignores the carry in', 'b = (uint64_t)R[ry] + (1 - cpu->c);', 'b = (uint64_t)R[ry];'),
    ('andn is and', 'case CK_ANDN: R[rz] = R[rx] & ~R[ry];', 'case CK_ANDN: R[rz] = R[rx] & R[ry];'),
    ('nor is or', 'case CK_NOR: R[rz] = ~(R[rx] | R[ry]);', 'case CK_NOR: R[rz] = R[rx] | R[ry];'),
    ('lsl by 32 or more keeps bits', 'R[rz] = n > 31 ? 0 : R[rx] << n;', 'R[rz] = R[rx] << (n & 31);'),
    ('lsr by 32 or more keeps bits', 'R[rz] = n > 31 ? 0 : R[rx] >> n;', 'R[rz] = R[rx] >> (n & 31);'),
    ('asr loses the sign', '(v >> n) | (sign << (32 - n));', '(v >> n);'),
    ('asr by 32 or more gives 0', 'R[rz] = n > 31 ? sign :', 'R[rz] = n > 31 ? 0 :'),
    ('rotl rotates right', 'R[rz] = n == 0 ? v : (v << n) | (v >> (32 - n));',
     'R[rz] = n == 0 ? v : (v >> n) | (v << (32 - n));'),
    ('mult adds', 'case CK_MULT: R[rz] = R[rx] * R[ry];', 'case CK_MULT: R[rz] = R[rx] + R[ry];'),
    ('mulsh is unsigned', '(int32_t)(int16_t)R[rx] * (int32_t)(int16_t)R[ry]',
     '(int32_t)(uint16_t)R[rx] * (int32_t)(uint16_t)R[ry]'),
    ('divs is unsigned', 'R[rz] = (uint32_t)((int32_t)R[rx] / (int32_t)R[ry]);', 'R[rz] = R[rx] / R[ry];'),
    ('divu is signed', '\t\t\tR[rz] = R[rx] / R[ry];\n\t\t\tbreak;\n\t\tcase CK_DIVS:',
     '\t\t\tR[rz] = (uint32_t)((int32_t)R[rx] / (int32_t)R[ry]);\n\t\t\tbreak;\n\t\tcase CK_DIVS:'),
    ('ixh scales by 4', 'case CK_IXH: R[rz] = R[rx] + (R[ry] << 1);', 'case CK_IXH: R[rz] = R[rx] + (R[ry] << 2);'),
    ('ixw scales by 2', 'case CK_IXW: R[rz] = R[rx] + (R[ry] << 2);', 'case CK_IXW: R[rz] = R[rx] + (R[ry] << 1);'),
    ('andni is andi', 'case CK_ANDNI: R[rz] = R[rx] & ~imm;', 'case CK_ANDNI: R[rz] = R[rx] & imm;'),
    ('asri is unsigned', 'case CK_ASRI: R[rz] = (uint32_t)((int32_t)R[rx] >> imm);',
     'case CK_ASRI: R[rz] = R[rx] >> imm;'),
    ('rotli rotates right', 'R[rz] = imm ? (v << imm) | (v >> (32 - imm)) : v;',
     'R[rz] = imm ? (v >> imm) | (v << (32 - imm)) : v;'),
    ('lslc carry is the wrong bit', 'cpu->c = (v >> (32 - imm)) & 1;', 'cpu->c = (v >> 31) & 1;'),
    ('lsrc carry is the wrong bit', 'cpu->c = (v >> (imm - 1)) & 1;\n\t\t\tR[rz] = imm == 32 ? 0 : v >> imm;',
     'cpu->c = v & 1;\n\t\t\tR[rz] = imm == 32 ? 0 : v >> imm;'),
    ('asrc loses the sign', '(uint32_t)((int32_t)v >> imm);\n\t\t\tbreak;\n\t\t}\n\t\tcase CK_XSR:',
     'v >> imm;\n\t\t\tbreak;\n\t\t}\n\t\tcase CK_XSR:'),
    ('xsr drops the carry in', 't = ((uint64_t)R[rx] << 1) | cpu->c;', 't = ((uint64_t)R[rx] << 1);'),
    ('bclri sets', 'case CK_BCLRI: R[rz] = R[rx] & ~(1u << imm);', 'case CK_BCLRI: R[rz] = R[rx] | (1u << imm);'),
    ('bseti clears', 'case CK_BSETI: R[rz] = R[rx] | (1u << imm);', 'case CK_BSETI: R[rz] = R[rx] & ~(1u << imm);'),
    ('decgt tests >= 0', 'cpu->c = (int32_t)R[rz] > 0;', 'cpu->c = (int32_t)R[rz] >= 0;'),
    ('declt tests <= 0', 'cpu->c = (int32_t)R[rz] < 0; break;', 'cpu->c = (int32_t)R[rz] <= 0; break;'),
    ('decne inverted', 'case CK_DECNE: R[rz] = R[rx] - imm; cpu->c = R[rz] != 0;',
     'case CK_DECNE: R[rz] = R[rx] - imm; cpu->c = R[rz] == 0;'),
    ('incf acts on true', 'case CK_INCF: if (!cpu->c)', 'case CK_INCF: if (cpu->c)'),
    ('inct acts on false', 'case CK_INCT: if (cpu->c)', 'case CK_INCT: if (!cpu->c)'),
    ('decf acts on true', 'case CK_DECF: if (!cpu->c)', 'case CK_DECF: if (cpu->c)'),
    ('dect acts on false', 'case CK_DECT: if (cpu->c)', 'case CK_DECT: if (!cpu->c)'),
    ('movih shifts by 15', 'case CK_MOVIH: R[rz] = imm << 16;', 'case CK_MOVIH: R[rz] = imm << 15;'),
    ('bmaski one bit short', 'R[rz] = imm >= 32 ? ~0u : (1u << imm) - 1;',
     'R[rz] = imm >= 32 ? ~0u : (1u << (imm - 1)) - 1;'),
    ('mvcv is mvc', 'case CK_MVCV: R[rz] = cpu->c ^ 1;', 'case CK_MVCV: R[rz] = cpu->c;'),
    ('clrf acts on true', 'case CK_CLRF: if (!cpu->c)', 'case CK_CLRF: if (cpu->c)'),
    ('clrt acts on false', 'case CK_CLRT: if (cpu->c)', 'case CK_CLRT: if (!cpu->c)'),
    ('abs does nothing', 'R[rz] = (v >> 31) ? 0u - v : v;', 'R[rz] = v;'),
    ('ff1 off by one', 'case CK_FF1: R[rz] = clz32(R[rx]);', 'case CK_FF1: R[rz] = clz32(R[rx]) + 1;'),
    ('ff0 counts ones wrong', 'case CK_FF0: R[rz] = clz32(~R[rx]);', 'case CK_FF0: R[rz] = clz32(R[rx]);'),
    ('brev off by one bit', 'o |= ((v >> i) & 1) << (31 - i);', 'o |= ((v >> i) & 1) << ((32 - i) & 31);'),
    ('revb swaps halves only', "R[rz] = (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);",
     'R[rz] = (v >> 16) | (v << 16);'),
    ('revh swaps the wrong pairs', 'R[rz] = ((v >> 8) & 0x00FF00FF) | ((v << 8) & 0xFF00FF00);',
     'R[rz] = (v >> 16) | (v << 16);'),
    ('bgenr ignores bit 5', 'R[rz] = (R[rx] & 0x20) ? 0 : 1u << (R[rx] & 31);', 'R[rz] = 1u << (R[rx] & 31);'),
    ('zextb keeps 9 bits', 'case CK_ZEXTB: R[rz] = R[rx] & 0xFF;', 'case CK_ZEXTB: R[rz] = R[rx] & 0x1FF;'),
    ('zexth keeps 17 bits', 'case CK_ZEXTH: R[rz] = R[rx] & 0xFFFF;', 'case CK_ZEXTH: R[rz] = R[rx] & 0x1FFFF;'),
    ('sextb does not extend', 'case CK_SEXTB: R[rz] = (uint32_t)(int32_t)(int8_t)R[rx];',
     'case CK_SEXTB: R[rz] = R[rx] & 0xFF;'),
    ('sexth does not extend', 'case CK_SEXTH: R[rz] = (uint32_t)(int32_t)(int16_t)R[rx];',
     'case CK_SEXTH: R[rz] = R[rx] & 0xFFFF;'),
    ('sext does not extend', "if (d->op == CK_SEXT && (v >> (w - 1)))", 'if (0)'),
    ('zext and sext one bit wide', 'unsigned w = msb - lsb + 1;\n\t\t\tuint32_t v = R[rx] >> lsb;',
     'unsigned w = msb - lsb + 2;\n\t\t\tuint32_t v = R[rx] >> lsb;'),
    ('ins one bit narrow', 'unsigned lsb = d->imm2, w = imm - lsb + 1;', 'unsigned lsb = d->imm2, w = imm - lsb;'),
    ('xtrb0 takes the low byte', 'case CK_XTRB0: R[rz] = R[rx] >> 24;', 'case CK_XTRB0: R[rz] = R[rx] & 0xFF;'),
    ('cmphs is strict', 'case CK_CMPHS: cpu->c = R[rx] >= R[ry];', 'case CK_CMPHS: cpu->c = R[rx] > R[ry];'),
    ('cmplt is unsigned', 'case CK_CMPLT: cpu->c = (int32_t)R[rx] < (int32_t)R[ry];',
     'case CK_CMPLT: cpu->c = R[rx] < R[ry];'),
    ('cmpne inverted', 'case CK_CMPNE: cpu->c = R[rx] != R[ry];', 'case CK_CMPNE: cpu->c = R[rx] == R[ry];'),
    ('cmphsi is strict', 'case CK_CMPHSI: cpu->c = R[rx] >= imm;', 'case CK_CMPHSI: cpu->c = R[rx] > imm;'),
    ('cmplti is unsigned', 'case CK_CMPLTI: cpu->c = (int32_t)R[rx] < (int32_t)imm;',
     'case CK_CMPLTI: cpu->c = R[rx] < imm;'),
    ('tst is equality', 'case CK_TST: cpu->c = (R[rx] & R[ry]) != 0;', 'case CK_TST: cpu->c = R[rx] == R[ry];'),
    ('tstnbz ignores the top byte', '(v & 0xFF0000) && (v & 0xFF000000u);', '(v & 0xFF0000);'),
    ('btsti tests the next bit', 'case CK_BTSTI: cpu->c = (R[rx] >> imm) & 1;',
     'case CK_BTSTI: cpu->c = (R[rx] >> ((imm + 1) & 31)) & 1;'),
    ('ld.bs does not extend', 'case CK_LD_BS: R[rz] = (uint32_t)(int32_t)(int8_t)rd(cpu, R[rx] + imm, 1);',
     'case CK_LD_BS: R[rz] = rd(cpu, R[rx] + imm, 1);'),
    ('ld.hs does not extend', 'case CK_LD_HS: R[rz] = (uint32_t)(int32_t)(int16_t)rd(cpu, R[rx] + imm, 2);',
     'case CK_LD_HS: R[rz] = rd(cpu, R[rx] + imm, 2);'),
    ('ldr ignores the scale', 'case CK_LDR_W: R[rz] = rd(cpu, R[rx] + (R[ry] << d->sh), 4);',
     'case CK_LDR_W: R[rz] = rd(cpu, R[rx] + R[ry], 4);'),
    ('ldr.bs does not extend', '(uint32_t)(int32_t)(int8_t)rd(cpu, R[rx] + (R[ry] << d->sh), 1);',
     'rd(cpu, R[rx] + (R[ry] << d->sh), 1);'),
    ('ldr.hs does not extend', '(uint32_t)(int32_t)(int16_t)rd(cpu, R[rx] + (R[ry] << d->sh), 2);',
     'rd(cpu, R[rx] + (R[ry] << d->sh), 2);'),
    ('str ignores the scale', 'case CK_STR_W: wr(cpu, R[rx] + (R[ry] << d->sh), 4, R[rz]);',
     'case CK_STR_W: wr(cpu, R[rx] + R[ry], 4, R[rz]);'),
    ('ldm loads one register short', 'for (unsigned n = 0; n <= imm; n++)\n\t\t\t\tR[ry + n] = rd(',
     'for (unsigned n = 0; n < imm; n++)\n\t\t\t\tR[ry + n] = rd('),
    ('stm stores one register short', 'for (unsigned n = 0; n <= imm; n++)\n\t\t\t\twr(',
     'for (unsigned n = 0; n < imm; n++)\n\t\t\t\twr('),
    ('pop keeps bit 0 of the return address', '\t\t\tR[14] = sp + 4 * n;\n\t\t\tnext = R[15] & ~1u;',
     '\t\t\tR[14] = sp + 4 * n;\n\t\t\tnext = R[15];'),
    ('lrw does not align the address', 'case CK_LRW: R[rz] = rd(cpu, (pc + imm) & ~3u, 4);',
     'case CK_LRW: R[rz] = rd(cpu, pc + imm, 4);'),
    ('bsr links the wrong address', 'case CK_BSR: R[15] = pc + 4;', 'case CK_BSR: R[15] = pc + 2;'),
    ('jsr links pc + 4 as the guide writes it', '\t\t\tR[15] = pc + len;\n\t\t\tnext = target;',
     '\t\t\tR[15] = pc + 4;\n\t\t\tnext = target;'),
    ('jsri links the wrong address', 'case CK_JSRI: R[15] = pc + 4;', 'case CK_JSRI: R[15] = pc + 2;'),
    ('bez is bnez', 'case CK_BEZ: if (R[rx] == 0)', 'case CK_BEZ: if (R[rx] != 0)'),
    ('bhz includes zero', 'case CK_BHZ: if ((int32_t)R[rx] > 0)', 'case CK_BHZ: if ((int32_t)R[rx] >= 0)'),
    ('blsz excludes zero', 'case CK_BLSZ: if ((int32_t)R[rx] <= 0)', 'case CK_BLSZ: if ((int32_t)R[rx] < 0)'),
    ('blz includes zero', 'case CK_BLZ: if ((int32_t)R[rx] < 0)', 'case CK_BLZ: if ((int32_t)R[rx] <= 0)'),
    ('bhsz excludes zero', 'case CK_BHSZ: if ((int32_t)R[rx] >= 0)', 'case CK_BHSZ: if ((int32_t)R[rx] > 0)'),
    ('exception entry leaves ie set', 'psr &= ~(CK_PSR_IE | CK_PSR_EE | CK_PSR_VEC_MASK);',
     'psr &= ~(CK_PSR_EE | CK_PSR_VEC_MASK);'),
    ('rte does not restore psr', '\t\t\tck_set_psr(cpu, cpu->epsr);\n\t\t\tnext = cpu->epc & ~1u;\n\t\t\tbreak;\n\t\tcase CK_RFI:',
     '\t\t\tnext = cpu->epc & ~1u;\n\t\t\tbreak;\n\t\tcase CK_RFI:'),
    ('psrclr ie does nothing', "((imm & 4) ? CK_PSR_IE : 0)", '0'),
    ('interrupt taken with ie clear', 'if (cpu->irq_line && (cpu->psr & CK_PSR_IE)) {', 'if (cpu->irq_line) {'),
]

# Mutants no C program can catch, with the reason. Each needs another kind of check, named here.
EXPECTED_MISSED = {
}


def main():
    b = os.path.join(ROOT, 'build', 'mut')
    os.makedirs(b, exist_ok=True)
    manifest = json.load(open(os.path.join(ROOT, 'build', 'v2', 'manifest.json')))
    src = open(SRC).read()
    others = [os.path.join(ROOT, p) for p in ('tools/twin_run.c', 'src/cpu/ck_decode.c', 'src/cpu/ck_dis.c')]

    def one(item):
        i, (name, old, new) = item
        if src.count(old) != 1:
            return name, 'BAD', f'the text to replace occurs {src.count(old)} times'
        c = os.path.join(b, f'm{i}.c')
        exe = os.path.join(b, f'm{i}')
        open(c, 'w').write(src.replace(old, new))
        r = subprocess.run(['cc', '-std=c99', '-O2', '-w', '-I' + os.path.join(ROOT, 'src', 'cpu'), '-o', exe, c,
                            *others], capture_output=True, text=True)
        if r.returncode:
            return name, 'BAD', 'does not build: ' + r.stderr.strip().split('\n')[0]
        for m in manifest:
            try:
                t = subprocess.run([exe, '--rotl-mod32', '--max-insns', '400000000', m['elf']],
                                   capture_output=True, text=True, errors='replace', timeout=120)
            except subprocess.TimeoutExpired:
                return name, 'caught', os.path.basename(m['elf']) + ' (hang)'
            if m['self_check']:
                good = t.returncode == 0 and not any(x.startswith('FAIL') for x in t.stdout.split('\n'))
            else:
                good = t.returncode == 0 and t.stdout == m['want']
            if not good:
                return name, 'caught', os.path.basename(m['elf'])
        return name, 'missed', ''

    with concurrent.futures.ThreadPoolExecutor(max_workers=10) as pool:
        results = list(pool.map(one, enumerate(MUTANTS)))
    bad = 0
    count = {'caught': 0, 'missed': 0, 'BAD': 0}
    for name, verdict, detail in results:
        count[verdict] += 1
        if verdict == 'missed' and name in EXPECTED_MISSED:
            print(f'missed (expected)  {name}: {EXPECTED_MISSED[name]}')
        elif verdict != 'caught':
            bad += 1
            print(f'{verdict:<7} {name} {detail}')
    print(f'\nmutants: {len(MUTANTS)}   caught: {count["caught"]}   missed: {count["missed"]}   '
          f'broken entries: {count["BAD"]}')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
