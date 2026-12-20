#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Compares two PNG files pixel by pixel. Usage: png_diff.py A.png B.png [--inset L,R,T,B]

Reads 8-bit RGB, RGBA, gray and palette PNGs with the standard library only. --inset leaves a border out of
the comparison. Exit status 0 when the sizes match and no compared pixel differs."""
import struct
import sys
import zlib


def read_png(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'\x89PNG\r\n\x1a\n', path + ': not a PNG file'
    pos, idat, pal, w = 8, b'', None, None
    while pos < len(d):
        n, kind = struct.unpack('>I4s', d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if kind == b'IHDR':
            w, h, depth, color, _, _, lace = struct.unpack('>IIBBBBB', body)
            assert lace == 0, 'interlaced PNG'
        elif kind == b'PLTE':
            pal = [tuple(body[i:i + 3]) for i in range(0, len(body), 3)]
        elif kind == b'IDAT':
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    chans = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color]
    bpp = max(1, chans * depth // 8)
    stride = (w * chans * depth + 7) // 8
    rows, prev, p = [], bytearray(stride), 0
    for _ in range(h):
        f, line = raw[p], bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b, c = prev[i], (prev[i - bpp] if i >= bpp else 0)
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    px = []
    for line in rows:
        out = []
        for x in range(w):
            if color == 2:
                out.append(tuple(line[3 * x:3 * x + 3]))
            elif color == 6:
                out.append(tuple(line[4 * x:4 * x + 3]))
            elif color == 3:
                idx = line[x] if depth == 8 else (line[x * depth // 8] >> (8 - depth - (x * depth) % 8)) & ((1 << depth) - 1)
                out.append(pal[idx])
            else:
                v = line[x * chans] if depth == 8 else 0
                out.append((v, v, v))
        px.append(out)
    return w, h, px


def main():
    a, b = sys.argv[1], sys.argv[2]
    inset = (0, 0, 0, 0)
    if '--inset' in sys.argv:
        inset = tuple(int(v) for v in sys.argv[sys.argv.index('--inset') + 1].split(','))
    wa, ha, pa = read_png(a)
    wb, hb, pb = read_png(b)
    if (wa, ha) != (wb, hb):
        print(f'sizes differ: {wa}x{ha} against {wb}x{hb}')
        return 1
    left, right, top, bottom = inset
    diff, total, first, colors = 0, 0, None, set()
    for y in range(top, ha - bottom):
        for x in range(left, wa - right):
            total += 1
            colors.add(pa[y][x])
            if pa[y][x] != pb[y][x]:
                diff += 1
                first = first or (x, y, pa[y][x], pb[y][x])
    print(f'{wa}x{ha}, compared {total} pixels, {len(colors)} distinct colors in the first image, {diff} differ')
    if first:
        print(f'first difference at x={first[0]} y={first[1]}: {first[2]} against {first[3]}')
    return 1 if diff else 0


if __name__ == '__main__':
    sys.exit(main())
