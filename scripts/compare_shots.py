#!/usr/bin/env python3
"""Compares two sets of in-game screenshots (cod4ps2/shotNN.tga, written by src/debug/shot.c from cod4ps2/view.txt).

    python scripts/compare_shots.py <baseline_dir> <candidate_dir> [--strict] [--heat <out_dir>]

For every shotNN.tga present in both folders it prints the number of differing pixels, the number that differ by more than
one colour step (a step is 8 levels in a 5-bit channel) and the largest channel difference. With --heat it writes a PNG
heat map per shot (differences amplified) into out_dir: keep that inside build/ (git-ignored), the pictures come from game assets.
Default tolerance is one step. --strict requires identical filenames and zero differing RGB pixels.
Pure Python, no third-party modules. SPDX-License-Identifier: GPL-3.0-only
"""
import os
import struct
import sys
import zlib


def read_tga(path):
    with open(path, "rb") as f:
        d = f.read()
    idlen, cmap, typ = d[0], d[1], d[2]
    w, h, bpp, desc = struct.unpack_from("<HHBB", d, 12)
    if typ != 2 or cmap or bpp not in (24, 32):
        raise ValueError("%s: only uncompressed 24/32-bit TGA supported (type %d, %d bpp)" % (path, typ, bpp))
    n = bpp // 8
    off = 18 + idlen
    if not w or not h or len(d) < off + w * h * n or desc & 0x10:
        raise ValueError("%s: empty, truncated or right-origin TGA" % path)
    rows = [d[off + y * w * n: off + (y + 1) * w * n] for y in range(h)]
    if not (desc & 0x20):
        rows.reverse()
    return w, h, n, rows


def write_png(path, w, h, rows_rgb):
    raw = b"".join(b"\x00" + r for r in rows_rgb)

    def chunk(t, c):
        body = t + c
        return struct.pack(">I", len(c)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def compare(a, b, heat):
    wa, ha, na, ra = read_tga(a)
    wb, hb, nb, rb = read_tga(b)
    if (wa, ha) != (wb, hb):
        return None
    diff = big = mx = 0
    out = []
    for ya in range(ha):
        ra_row, rb_row = ra[ya], rb[ya]
        if ra_row == rb_row and na == nb:
            out.append(bytes(wa * 3))
            continue
        row = bytearray(wa * 3)
        for x in range(wa):
            pa, pb = ra_row[x * na:x * na + 3], rb_row[x * nb:x * nb + 3]
            if pa != pb:
                m = max(abs(pa[0] - pb[0]), abs(pa[1] - pb[1]), abs(pa[2] - pb[2]))
                diff += 1
                mx = max(mx, m)
                if m > 8:
                    big += 1
                v = min(255, 64 + m * 4)
                row[3 * x:3 * x + 3] = bytes((v, 0 if m <= 8 else 255 - v // 2, 0))
        out.append(bytes(row))
    if heat:
        write_png(heat, wa, ha, out)
    return wa * ha, diff, big, mx


def main():
    args = sys.argv[1:]
    strict = "--strict" in args
    if strict:
        args.remove("--strict")
    heat_dir = None
    if "--heat" in args:
        i = args.index("--heat")
        heat_dir = args[i + 1]
        del args[i:i + 2]
        os.makedirs(heat_dir, exist_ok=True)
    if len(args) != 2:
        sys.exit(__doc__)
    da, db = args
    left, right = ({n for n in os.listdir(d) if n.lower().endswith(".tga")} for d in (da, db))
    if strict and left != right:
        sys.exit("unmatched captures: " + ", ".join(sorted(left ^ right)))
    names = sorted(left & right)
    if not names:
        sys.exit("no common .tga files")
    bad = 0
    for n in names:
        r = compare(os.path.join(da, n), os.path.join(db, n), os.path.join(heat_dir, n[:-4] + ".png") if heat_dir else None)
        if r is None:
            print("%s: size differs" % n)
            bad += 1
            continue
        total, diff, big, mx = r
        print("%s: %d of %d pixels differ (%.3f%%), %d by more than one step, max channel diff %d" % (n, diff, total, 100.0 * diff / total, big, mx))
        bad += (diff if strict else big) > 0
    print("%d of %d shots failed (%s)" % (bad, len(names), "exact RGB" if strict else "one-step tolerance"))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
