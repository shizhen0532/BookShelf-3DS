#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_ai_compare.py - optional "pure AI pixelation" variants + A/B comparison.

Takes the archived ComfyUI run sheets (8 full-body poses each) through the
deterministic postprocess pipeline (white-background removal -> normalise ->
20-colour semantic remap -> 2x2 majority downscale -> navy outline) and writes
alternative frame sets, so the Lead can compare them against the shipped
authored frames:

    assets/comfy/v18/ai_pixelated/v1_painterly/chibi_0..7.png   128x116 RGBA
    assets/comfy/v18/ai_pixelated/v2_pixel/chibi_0..7.png       128x116 RGBA
    assets/comfy/v18/ai_pixelated/ai_compare_strip.png          3-row A/B/C strip
    assets/comfy/v18/ai_pixelated/v1_run_loop.gif
    assets/comfy/v18/ai_pixelated/v2_run_loop.gif

Nothing is installed into gfx/ - these are comparison / fallback candidates.
"""
from __future__ import annotations

import os
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from postprocess_v18 import (TEX_W, TEX_H, WORK, split_sheet,  # noqa: E402
                             recolor_frames, upscale_2x, save_frame)

ROOT = os.path.dirname(os.path.dirname(HERE))
ASSETS = os.path.join(ROOT, "assets", "comfy", "v18")
RAW = os.path.join(ASSETS, "raw")
AI_DIR = os.path.join(ASSETS, "ai_pixelated")
SHIPPED = os.path.join(WORK, "frames_native_1x")

VARIANTS = [
    ("v1_painterly", os.path.join(RAW, "run_sheet_180182.png")),
    ("v2_pixel", os.path.join(RAW, "run_sheet_pixel_180183.png")),
]


def build_ai_frames(sheet_path, name):
    if not os.path.isfile(sheet_path):
        print("  [skip] missing sheet:", sheet_path)
        return None
    cells = split_sheet(sheet_path, cols=4, rows=2, n=8, mirror=True)
    frames = recolor_frames(cells, verbose=False)
    out_dir = os.path.join(AI_DIR, name)
    os.makedirs(out_dir, exist_ok=True)
    for i, fr in enumerate(frames):
        save_frame(fr, os.path.join(out_dir, "chibi_%d.png" % i))
    print("  %s -> %s" % (name, out_dir))
    return frames


def ab_strip(rows, path):
    """rows = [(label, [native frames])] - one row per variant, 2x scale."""
    k = 2
    pad = 6
    fw, fh = TEX_W, TEX_H
    W = pad + 8 * (fw + pad)
    n_rows = len(rows)
    H = pad * (n_rows + 1) + n_rows * (fh + 22)
    out = Image.new("RGB", (W, H), (236, 240, 247))
    d = ImageDraw.Draw(out)
    y = pad
    for label, frames in rows:
        d.text((pad, y), label, fill=(60, 70, 100))
        y += 12
        for i, fr in enumerate(frames):
            x = pad + i * (fw + pad)
            big = upscale_2x(fr)
            out.paste(big, (x, y), big)
            d.rectangle([x - 1, y - 1, x + fw, y + fh], outline=(150, 160, 190))
            d.text((x + 2, y + fh - 12), str(i), fill=(120, 130, 160))
        y += fh + 10
    out.save(path)
    return out


def gif(frames, path, fps=12):
    fr = [upscale_2x(f) for f in frames]
    fr[0].save(path, save_all=True, append_images=fr[1:],
               duration=int(1000 / fps), loop=0, disposal=2, optimize=False)


def main():
    shipped = [Image.open(os.path.join(SHIPPED, "chibi_%d.png" % i))
               .convert("RGBA") for i in range(8)]
    rows = [("shipped: authored native pixel frames (gfx/chibi_0..7.png)",
             shipped)]
    for name, sheet in VARIANTS:
        frames = build_ai_frames(sheet, name)
        if not frames:
            continue
        rows.append(("pure AI pixelation: %s (ComfyUI %s)" %
                     (name, os.path.basename(sheet)), frames))
        gif(frames, os.path.join(AI_DIR, name.split("_")[0] + "_run_loop.gif"))
    os.makedirs(AI_DIR, exist_ok=True)
    p = os.path.join(AI_DIR, "ai_compare_strip.png")
    ab_strip(rows, p)
    print("A/B/C strip ->", p)


if __name__ == "__main__":
    main()
