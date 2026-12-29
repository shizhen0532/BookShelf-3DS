#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_run_v2_compare.py - A/B comparison of the two authored run cycles.

v1 = shipped run cycle (gfx/chibi_0..7.png)
v2 = optional more dynamic run (bigger stride / higher lift / stronger bob),
     following the ComfyUI pixel-sheet poses; fallen/idle frames are unchanged.

Writes (into assets/comfy/v18/candidate_run_v2/):
    run_v1_vs_v2_strip.png   2-row 2x strip on light background
    run_v2_loop.gif          12.5 fps loop of the candidate
    run_v1_loop.gif          reference loop of the shipped frames
and runs the same per-frame sanity checks as the shipped set (size, binary
alpha, exact 2x grid, lowest pixel on the bottom row).
"""
from __future__ import annotations

import os
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
ASSETS = os.path.join(ROOT, "assets", "comfy", "v18")
WORK = os.path.join(ASSETS, "work")
CAND = os.path.join(ASSETS, "candidate_run_v2")
V1_DIR = os.path.join(WORK, "frames_native_1x")       # native 64x58 (checks)
V2_DIR = os.path.join(CAND, "frames_native_1x")
V1_TEX = os.path.join(WORK, "frames_native")          # 2x textures (128x116)
V2_TEX = os.path.join(CAND, "frames_native")
TEX_W, TEX_H = 128, 116
BG = (236, 240, 247)


def load(d, i):
    return Image.open(os.path.join(d, "chibi_%d.png" % i)).convert("RGBA")


def check(name, d):
    ok = True
    for i in range(8):
        a = np.asarray(upscale(load(d, i)))       # native -> 2x texture
        if a.shape != (TEX_H, TEX_W, 4):
            print("  [%s] frame %d BAD size %s" % (name, i, a.shape))
            ok = False
            continue
        if not set(np.unique(a[:, :, 3]).tolist()) <= {0, 255}:
            print("  [%s] frame %d non-binary alpha" % (name, i))
            ok = False
        if not (a.reshape(58, 2, 64, 2, 4) ==
                a.reshape(58, 2, 64, 2, 4)[:, :1, :, :1, :]).all():
            print("  [%s] frame %d 2x grid broken" % (name, i))
            ok = False
        if a[TEX_H - 1, :, 3].max() == 0:
            print("  [%s] frame %d lowest pixel NOT on bottom row" % (name, i))
            ok = False
    print("  [%s] %s" % (name, "ALL OK" if ok else "PROBLEMS"))
    return ok


def upscale(img, k=2):
    return img.resize((img.width * k, img.height * k), Image.NEAREST)


def strip(v1, v2, path):
    k = 2
    fw, fh = TEX_W * k, TEX_H * k          # 256x232 = 2x of the in-game size
    pad = 6
    W = pad + 8 * (fw + pad)
    H = pad * 2 + 34 + 2 * fh + 10
    out = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(out)
    rows = [("v1 shipped run cycle (current gfx/chibi_0..7.png)", v1, pad + 14),
            ("v2 candidate: bigger stride / higher knee lift / +-2px bob",
             v2, pad + fh + 26 + 14)]
    for label, frames, y in rows:
        d.text((pad, y - 12), label, fill=(60, 70, 100))
        for i in range(8):
            x = pad + i * (fw + pad)
            big = upscale(frames[i], k)
            out.paste(big, (x, y), big)
            d.rectangle([x - 1, y - 1, x + fw, y + fh], outline=(150, 160, 190))
            d.text((x + 2, y + fh - 12), "%d" % i, fill=(120, 130, 160))
    out.save(path)
    return out


def gif(frames, path, fps=12):
    fr = [upscale(f) for f in frames]
    fr[0].save(path, save_all=True, append_images=fr[1:],
               duration=int(1000 / fps), loop=0, disposal=2, optimize=False)


def gif_side_by_side(v1, v2, path, fps=12):
    """One animated GIF with the two run cycles side by side (v1 | v2)."""
    pad = 8
    k = 2
    fw, fh = TEX_W * k, TEX_H * k
    W = pad + fw + pad + fw + pad
    H = pad + fh + pad + 18
    out = []
    for i in range(8):
        im = Image.new("RGB", (W, H), BG)
        d = ImageDraw.Draw(im)
        d.text((pad + 4, 4), "v1 shipped", fill=(60, 70, 100))
        d.text((pad + fw + pad + 4, 4), "v2 candidate", fill=(60, 70, 100))
        a = upscale(v1[i], k)
        b = upscale(v2[i], k)
        im.paste(a, (pad, pad + 12), a)
        im.paste(b, (pad + fw + pad, pad + 12), b)
        d.rectangle([pad - 1, pad + 11, pad + fw, pad + 12 + fh],
                    outline=(150, 160, 190))
        d.rectangle([pad + fw + pad - 1, pad + 11,
                     pad + fw + pad + fw, pad + 12 + fh],
                    outline=(150, 160, 190))
        d.text((pad + fw - 24, pad + 12 + fh + 2), str(i), fill=(120, 130, 160))
        out.append(im)
    out[0].save(path, save_all=True, append_images=out[1:],
                duration=int(1000 / fps), loop=0, disposal=2, optimize=False)


def main():
    # native frames for the sanity checks
    ok = check("v1", V1_DIR)
    ok = check("v2", V2_DIR) and ok
    # 2x textures (128x116) for the previews: x2 again -> 256x232 (in-game 2x)
    v1 = [load(V1_TEX, i) for i in range(8)]
    v2 = [load(V2_TEX, i) for i in range(8)]
    os.makedirs(CAND, exist_ok=True)
    p = os.path.join(CAND, "run_v1_vs_v2_strip.png")
    strip(v1, v2, p)
    gif(v1, os.path.join(CAND, "run_v1_loop.gif"))
    gif(v2, os.path.join(CAND, "run_v2_loop.gif"))
    gif_side_by_side(v1, v2, os.path.join(CAND, "run_v1_vs_v2_loop.gif"))
    print("comparison strip:", p)
    print("gifs:", os.path.join(CAND, "run_v1_loop.gif"),
          os.path.join(CAND, "run_v2_loop.gif"),
          os.path.join(CAND, "run_v1_vs_v2_loop.gif"))
    if not ok:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
