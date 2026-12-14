#!/usr/bin/env python3
"""Compare a locally matched, pre-framed 4:3 PC reference with two PS2 captures.
Requires Pillow and NumPy. Use compare_shots.py --strict for exact PS2 regression tests.
SPDX-License-Identifier: GPL-3.0-only
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image


def metrics(reference, sample):
    a, b = (np.asarray(im, dtype=np.float64) for im in (reference, sample))
    # Luma in display code values. Non-overlapping 8x8 windows, population variance.
    x, y = (im @ [0.299, 0.587, 0.114] for im in (a, b))
    dx, dy = (np.diff(im, axis=1) for im in (x, y))
    ex, ey = (np.diff(im, axis=0) for im in (x, y))
    edge = (np.abs(dx - dy).mean() + np.abs(ex - ey).mean()) / 2
    u, v = (im.reshape(56, 8, 64, 8).transpose(0, 2, 1, 3).reshape(-1, 64) for im in (x, y))
    m, n = u.mean(axis=1), v.mean(axis=1)
    cov = ((u - m[:, None]) * (v - n[:, None])).mean(axis=1)
    c1, c2 = (0.01 * 255)**2, (0.03 * 255)**2
    ssim = ((2*m*n + c1) / (m*m + n*n + c1)) * ((2*cov + c2) / (u.var(axis=1) + v.var(axis=1) + c2))
    return f"block SSIM {ssim.mean():.5f}  RGB MAE {np.abs(a-b).mean():.3f}  edge MAE {edge:.3f}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("reference", "baseline", "candidate", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1] / "build/shots"
    if root.resolve() not in args.output.resolve().parents or args.output.suffix.lower() != ".png":
        parser.error("choose a new PNG under build/shots")
    ref, a, b = (Image.open(path).convert("RGB") for path in (args.reference, args.baseline, args.candidate))
    if a.size != (512, 448) or a.size != b.size or ref.width * 3 != ref.height * 4:
        parser.error("expected a matched 4:3 PC reference and two native 512x448 captures")
    ref = ref.resize(a.size, Image.Resampling.LANCZOS)
    print("PC to baseline ", metrics(ref, a))
    print("PC to candidate", metrics(ref, b))
    # Restore 4:3 display aspect for review. Metrics above stay on the native grid.
    sheet = Image.new("RGB", (3 * 640, 480))
    for i, im in enumerate((ref, a, b)):
        sheet.paste(im.resize((640, 480), Image.Resampling.BILINEAR), (640*i, 0))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("xb") as f:
        sheet.save(f, format="PNG")


if __name__ == "__main__":
    main()
