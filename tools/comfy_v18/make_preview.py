#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_preview.py - deliverable previews for the v1.8 scan-animation art.

Reads the finished native pixel frames (gfx/chibi_*.png are 2x textures; the
authoritative native frames live in assets/comfy/v18/frames_native/) and writes:

  assets/comfy/v18/preview/chibi_run_strip.png   8 run frames, 2x, light bg
  assets/comfy/v18/preview/chibi_all_strip.png   run + fallen + idle, 2x
  assets/comfy/v18/preview/chibi_run_loop.gif    12 fps seamless run loop, 2x
  assets/comfy/v18/preview/chibi_contact_4x.png  4x contact sheet for review
  assets/comfy/v18/preview/chibi_idle_4x.png     front idle close-up
  assets/comfy/v18/preview/chibi_fallen_4x.png   fallen/asleep close-up
"""
from __future__ import annotations

import json
import os

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ASSETS = os.path.join(ROOT, "assets", "comfy", "v18")
WORK = os.path.join(ASSETS, "work")
FRAMES = os.path.join(WORK, "frames_native")
PREVIEW = os.path.join(ASSETS, "preview")

BG = (235, 239, 246)          # light bluish background (matches Lead request)
INK = (70, 80, 110)
TAG = (150, 162, 190)


def load_meta():
    p = os.path.join(WORK, "frames.json")
    if os.path.isfile(p):
        with open(p, encoding="utf-8") as f:
            return json.load(f)
    return {"run": 8, "fallen": 8, "idle": 9}


def native(i: int) -> Image.Image:
    return Image.open(os.path.join(FRAMES, "chibi_%d.png" % i)).convert("RGBA")


def scaled(img: Image.Image, k: int) -> Image.Image:
    return img.resize((img.width * k, img.height * k), Image.NEAREST)


def strip(indices, k, path, labels=None, title=None):
    frames = [scaled(native(i), k) for i in indices]
    fw, fh = frames[0].size
    pad = 6
    head = 22 if title else 0
    W = pad + len(frames) * (fw + pad)
    H = pad + fh + pad + head
    out = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(out)
    if title:
        d.text((pad, 5), title, fill=INK)
    for n, fr in enumerate(frames):
        x = pad + n * (fw + pad)
        y = pad + head
        out.paste(fr, (x, y), fr)
        d.rectangle([x - 1, y - 1, x + fw, y + fh], outline=TAG)
        if labels:
            d.text((x + 2, y + 2), labels[n], fill=TAG)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    out.save(path)
    return out


def contact(indices, k, path, cols=4, title=None):
    frames = [scaled(native(i), k) for i in indices]
    fw, fh = frames[0].size
    pad = 8
    rows = (len(frames) + cols - 1) // cols
    head = 26 if title else 0
    W = pad + cols * (fw + pad)
    H = pad + rows * (fh + pad) + head
    out = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(out)
    if title:
        d.text((pad, 7), title, fill=INK)
    for n, fr in enumerate(frames):
        x = pad + (n % cols) * (fw + pad)
        y = pad + head + (n // cols) * (fh + pad)
        out.paste(fr, (x, y), fr)
        d.rectangle([x - 1, y - 1, x + fw, y + fh], outline=TAG)
        d.text((x + 3, y + 2), str(indices[n]), fill=TAG)
    out.save(path)
    return out


def gif(path, fps=12):
    meta = load_meta()
    n = int(meta.get("run", 8))
    frames = [scaled(native(i), 2) for i in range(n)]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    frames[0].save(path, save_all=True, append_images=frames[1:],
                   duration=int(1000 / fps), loop=0,
                   disposal=2, optimize=False)
    return path


def main():
    meta = load_meta()
    n = int(meta.get("run", 8))
    fallen = int(meta.get("fallen", n))
    idle = int(meta.get("idle", n + 1))
    os.makedirs(PREVIEW, exist_ok=True)
    run_idx = list(range(n))
    strip(run_idx, 2, os.path.join(PREVIEW, "chibi_run_strip.png"),
          labels=[str(i) for i in run_idx],
          title="BookShelf 3DS v1.8 - scan-run cycle (%d frames, 2x)" % n)
    strip(run_idx + [fallen, idle], 2,
          os.path.join(PREVIEW, "chibi_all_strip.png"),
          labels=[str(i) for i in run_idx] + ["fallen", "idle"],
          title="v1.8 chibi sprite: %d run + fallen + idle" % n)
    gif(os.path.join(PREVIEW, "chibi_run_loop.gif"), fps=12)
    contact(run_idx, 4, os.path.join(PREVIEW, "chibi_contact_4x.png"),
            cols=4, title="run cycle 4x (native %dx%d -> 2x texture)" %
                         (64, 58))
    contact([idle], 6, os.path.join(PREVIEW, "chibi_idle_4x.png"), cols=1,
            title="front idle 6x")
    contact([fallen], 6, os.path.join(PREVIEW, "chibi_fallen_4x.png"), cols=1,
            title="fallen / asleep 6x")
    print("previews written to", PREVIEW)


if __name__ == "__main__":
    main()
