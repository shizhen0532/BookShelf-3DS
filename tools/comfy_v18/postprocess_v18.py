#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""postprocess_v18.py - ComfyUI sheet/pictures -> 3DS pixel-art frames.

The AI output is a normal-resolution illustration sheet; the 3DS needs a
limited-palette pixel sprite whose pixel grid is exactly 2x on screen.  This
module does the deterministic conversion:

  1. split the 4x2 sheet into 8 cells
  2. chroma-key the solid green background, despill, keep the main blob
  3. normalise every pose to the same character height / feet baseline /
     horizontal body anchor (frame-to-frame consistency)
  4. resize to the native pixel grid, map to the shared 20-colour BookShelf
     palette (navy / blue / white / skin, taken from the user's references)
  5. enforce the dark outline, then integer 2x upscale (nearest) = final PNG

Native frame size is 64x58 -> 128x116 texture: exactly 2x on the 3DS top
screen at scale 1.0 (chibiNaturalHeight() == 116.0f).
"""
from __future__ import annotations

import json
import os
from collections import deque

import numpy as np
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ASSETS = os.path.join(ROOT, "assets", "comfy", "v18")
WORK = os.path.join(ASSETS, "work")
RAW = os.path.join(ASSETS, "raw")
PREVIEW = os.path.join(ASSETS, "preview")
GFX = os.path.join(ROOT, "gfx")

NATIVE_W, NATIVE_H = 64, 58
SCALE = 2
TEX_W, TEX_H = NATIVE_W * SCALE, NATIVE_H * SCALE

# ---------------------------------------------------------------------------
# shared 20-colour palette: sampled from the user's reconstructed 47x61 pixel
# art (style reference) and the three-view character reference
# ---------------------------------------------------------------------------
PALETTE = [
    ("outline",    (0x1a, 0x16, 0x2e)),   # deep plum outline
    ("dark",       (0x29, 0x25, 0x3d)),   # dark navy shadow
    ("deep",       (0x13, 0x34, 0x58)),   # deep navy (dress shadow)
    ("navy",       (0x2f, 0x32, 0x5e)),   # maid dress navy
    ("navy2",      (0x34, 0x41, 0x63)),   # navy mid tone
    ("blue_dark",  (0x2f, 0x4c, 0x7e)),   # hair shadow
    ("blue",       (0x26, 0x55, 0x87)),   # main hair blue
    ("blue_mid",   (0x26, 0x60, 0x9d)),   # bright hair blue / eye
    ("blue_light", (0x53, 0x62, 0xa2)),   # hair highlight
    ("lav",        (0x68, 0x74, 0xab)),   # lavender highlight
    ("lav2",       (0x8d, 0x90, 0xb9)),   # pale lavender
    ("pale",       (0xd0, 0xdb, 0xea)),   # pale blue-white
    ("pale2",      (0xe2, 0xdf, 0xe7)),   # off white shadow
    ("white",      (0xf2, 0xea, 0xec)),   # warm white (apron / headdress)
    ("white2",     (0xfc, 0xf7, 0xf9)),   # pure white
    ("skin",       (0xfc, 0xf1, 0xed)),   # skin light
    ("skin2",      (0xf3, 0xd7, 0xcd)),   # skin shade
    ("blush",      (0xf2, 0xb9, 0xb6)),   # blush
    ("eye",        (0x1f, 0x4f, 0x8f)),   # iris
    ("pupil",      (0x0e, 0x0d, 0x1f)),   # pupil / eye outline
]
PAL_NAMES = [p[0] for p in PALETTE]
PAL_RGB = np.array([p[1] for p in PALETTE], dtype=np.int16)
PAL_IDX = {n: i for i, n in enumerate(PAL_NAMES)}


def save_palette_json(path=None):
    path = path or os.path.join(WORK, "palette_v18.json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    data = {"note": "20 colours sampled from the user's reference art "
                    "(ref-pixel-style-reconstructed-47x61 + three-view chibi)",
            "native_frame": [NATIVE_W, NATIVE_H],
            "texture_2x": [TEX_W, TEX_H],
            "palette": [{"name": n, "rgb": list(c)} for n, c in PALETTE]}
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=1)
    return path


# ---------------------------------------------------------------------------
# background removal
# ---------------------------------------------------------------------------
def _flood_from_border(mask: np.ndarray) -> np.ndarray:
    """Return the part of `mask` connected to the image border."""
    h, w = mask.shape
    seen = np.zeros((h, w), dtype=bool)
    q = deque()
    for x in range(w):
        for y in (0, h - 1):
            if mask[y, x] and not seen[y, x]:
                seen[y, x] = True
                q.append((y, x))
    for y in range(h):
        for x in (0, w - 1):
            if mask[y, x] and not seen[y, x]:
                seen[y, x] = True
                q.append((y, x))
    while q:
        y, x = q.popleft()
        for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            ny, nx = y + dy, x + dx
            if 0 <= ny < h and 0 <= nx < w and mask[ny, nx] and not seen[ny, nx]:
                seen[ny, nx] = True
                q.append((ny, nx))
    return seen


def _largest_blob(mask: np.ndarray) -> np.ndarray:
    """Keep the largest 8-connected component of `mask`."""
    h, w = mask.shape
    seen = np.zeros((h, w), dtype=bool)
    best = None
    best_n = 0
    for sy in range(h):
        for sx in range(w):
            if not mask[sy, sx] or seen[sy, sx]:
                continue
            q = deque([(sy, sx)])
            seen[sy, sx] = True
            comp = []
            while q:
                y, x = q.popleft()
                comp.append((y, x))
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        ny, nx = y + dy, x + dx
                        if 0 <= ny < h and 0 <= nx < w and mask[ny, nx] \
                                and not seen[ny, nx]:
                            seen[ny, nx] = True
                            q.append((ny, nx))
            if len(comp) > best_n:
                best_n = len(comp)
                best = comp
    out = np.zeros((h, w), dtype=bool)
    if best:
        for y, x in best:
            out[y, x] = True
    return out


def _background_mask(arr: np.ndarray, tol: int = 30) -> np.ndarray:
    """Adaptive background mask: sample the border colour and flood-fill the
    pixels close to it from the image border.  Works for the 'white background'
    ComfyUI output without eating the white apron/headdress inside the
    character (only border-connected regions are treated as background)."""
    h, w = arr.shape[:2]
    b = np.concatenate([arr[0, :, :], arr[-1, :, :],
                        arr[:, 0, :], arr[:, -1, :]]).astype(np.int16)
    med = np.median(b, axis=0)
    d = np.abs(arr.astype(np.int16) - med[None, None, :]).max(axis=2)
    bgish = d <= tol
    # also treat very light desaturated pixels as background candidates
    light = (arr.astype(np.int16).min(axis=2) > 238)
    return _flood_from_border(bgish | light)


def extract_character(cell_rgb: Image.Image):
    """Return (rgba_image_cropped_to_bbox, debug_info)."""
    arr = np.asarray(cell_rgb.convert("RGB"))
    bg = _background_mask(arr)
    fg = _largest_blob(~bg)
    ys, xs = np.where(fg)
    if len(ys) == 0:
        raise RuntimeError("no character found in cell")
    y0, y1, x0, x1 = ys.min(), ys.max(), xs.min(), xs.max()
    rgba = np.zeros((y1 - y0 + 1, x1 - x0 + 1, 4), dtype=np.uint8)
    rgba[:, :, :3] = arr[y0:y1 + 1, x0:x1 + 1]
    rgba[:, :, 3] = np.where(fg[y0:y1 + 1, x0:x1 + 1], 255, 0)
    return Image.fromarray(rgba, "RGBA"), (x0, y0, x1, y1)



# ---------------------------------------------------------------------------
# normalisation / pixelisation
# ---------------------------------------------------------------------------
def head_width(rgba: Image.Image) -> int:
    """Rough head width: widest opaque run in the top 55% of the character."""
    a = np.asarray(rgba)[:, :, 3] > 0
    h = a.shape[0]
    top = a[: max(1, int(h * 0.55))]
    widths = top.sum(axis=1)
    return int(widths.max()) if widths.size else 0


def _body_anchor_x(rgba: Image.Image) -> float:
    """Horizontal centre of mass of the upper body (stable during the run)."""
    a = np.asarray(rgba)[:, :, 3] > 0
    h, w = a.shape
    top = a[: max(1, int(h * 0.6))]
    xs = np.where(top)[1]
    return float(xs.mean()) if xs.size else w / 2.0


def normalize_to_native(rgba: Image.Image, target_h: int = NATIVE_H,
                        anchor: str = "bbox"):
    """Scale the character so its height == target_h px, then place it on the
    native canvas with the lowest pixel on the bottom row and the body centred
    horizontally."""
    h = rgba.height
    scale = target_h / float(h)
    new_w = max(1, int(round(rgba.width * scale)))
    big = rgba.resize((new_w, target_h), Image.BOX)
    canvas = Image.new("RGBA", (NATIVE_W, NATIVE_H), (0, 0, 0, 0))
    # horizontal anchor: centre of the upper body, not the bbox (the bbox
    # includes the trailing hair and the forward stride)
    ax = _body_anchor_x(big) if anchor != "bbox" else new_w / 2.0
    ox = int(round(NATIVE_W / 2.0 - ax))
    ox = max(-new_w + 8, min(NATIVE_W - 8, ox))
    canvas.alpha_composite(big, (ox, 0))
    return canvas


def quantize_palette(rgba: Image.Image):
    """Snap every opaque pixel to the shared palette (no dithering)."""
    a = np.asarray(rgba).astype(np.int16)
    alpha = a[:, :, 3]
    rgb = a[:, :, :3]
    dist = ((rgb[:, :, None, :] - PAL_RGB[None, None, :, :]) ** 2).sum(axis=3)
    idx = dist.argmin(axis=2)
    out = np.zeros_like(a)
    out[:, :, 0] = PAL_RGB[idx, 0]
    out[:, :, 1] = PAL_RGB[idx, 1]
    out[:, :, 2] = PAL_RGB[idx, 2]
    out[:, :, 3] = np.where(alpha >= 110, 255, 0)
    return Image.fromarray(out.astype(np.uint8), "RGBA")


def enforce_outline(rgba: Image.Image):
    """Reference style: every silhouette edge gets the dark outline colour.

    The AI art already draws its own outline, but at 58 px the rim is one pixel
    of mixed palette colour; forcing the outermost opaque ring to the same deep
    navy `outline` colour gives the crisp comic-style pixel-art contour of the
    user's reference art."""
    a = np.asarray(rgba).copy()
    alpha = a[:, :, 3] > 0
    h, w = alpha.shape
    out_rgb = PAL_RGB[PAL_IDX["outline"]]
    pad = np.zeros((h + 2, w + 2), dtype=bool)
    pad[1:-1, 1:-1] = alpha
    boundary = alpha & (~(pad[:-2, 1:-1] & pad[2:, 1:-1] &
                          pad[1:-1, :-2] & pad[1:-1, 2:]))
    a[boundary, 0] = out_rgb[0]
    a[boundary, 1] = out_rgb[1]
    a[boundary, 2] = out_rgb[2]
    a[boundary, 3] = 255
    return Image.fromarray(a, "RGBA")


def pixelise(cell_rgb: Image.Image, target_h: int = NATIVE_H,
             outline=True, anchor="upper"):
    ch, _ = extract_character(cell_rgb)
    nat = normalize_to_native(ch, target_h, anchor=anchor)
    q = quantize_palette(nat)
    if outline:
        q = enforce_outline(q)
    return q


# ---------------------------------------------------------------------------
# semantic recolor: cluster the sheet's colours, then map each cluster to a
# *role* of the BookShelf palette (blue family ordered by value, whites, skin,
# blush, dark lines).  This keeps the character's colour design readable even
# when the AI returns washed-out / pale paintings, and guarantees that all 8
# frames share exactly the same limited palette.
# ---------------------------------------------------------------------------
def _rgb_to_hsv(rgb: np.ndarray):
    r, g, b = (rgb[..., i].astype(np.float32) / 255.0 for i in range(3))
    mx = np.maximum(np.maximum(r, g), b)
    mn = np.minimum(np.minimum(r, g), b)
    d = mx - mn
    v = mx
    s = np.where(mx > 1e-6, d / np.maximum(mx, 1e-6), 0.0)
    h = np.zeros_like(v)
    nz = d > 1e-6
    rm = nz & (mx == r)
    gm = nz & (mx == g) & ~rm
    bm = nz & (mx == b) & ~rm & ~gm
    h[rm] = ((g[rm] - b[rm]) / d[rm]) % 6.0
    h[gm] = (b[gm] - r[gm]) / d[gm] + 2.0
    h[bm] = (r[bm] - g[bm]) / d[bm] + 4.0
    h = h / 6.0
    return h, s, v


def _kmeans(pixels: np.ndarray, k: int, iters: int = 30, seed: int = 7):
    """Tiny deterministic k-means (numpy only)."""
    rng = np.random.default_rng(seed)
    n = len(pixels)
    k = min(k, n)
    centers = pixels[rng.choice(n, k, replace=False)].astype(np.float32)
    labels = np.zeros(n, dtype=np.int32)
    for _ in range(iters):
        d = ((pixels[:, None, :] - centers[None, :, :]) ** 2).sum(axis=2)
        labels = d.argmin(axis=1).astype(np.int32)
        for j in range(k):
            m = labels == j
            if m.any():
                centers[j] = pixels[m].mean(axis=0)
    counts = np.bincount(labels, minlength=k)
    return centers, labels, counts


# ordered palette families (by luminance) used for the semantic mapping
BLUE_ORDER = ["deep", "navy", "navy2", "blue_dark", "blue", "blue_mid",
              "blue_light", "lav", "lav2"]
WHITE_ORDER = ["pale2", "pale", "white", "white2"]


def _role_map(centers: np.ndarray, verbose=True):
    """Assign one BookShelf palette colour to every k-means centre.

    The AI painting is pale/washed out, so the mapping is *semantic*: blue-ish
    clusters become the ordered hair/dress blues (dark -> light), warm pale
    clusters become skin, neutral bright clusters become the white apron/lace,
    and the darkest clusters become the outline/eye colour.
    """
    h, s, v = _rgb_to_hsv(centers.astype(np.float32))
    rgb = centers.astype(np.float32)
    roles = [None] * len(centers)
    blues, whites, skins, pinks, darks = [], [], [], [], []
    for i in range(len(centers)):
        if v[i] < 0.24:
            darks.append(i)
        elif 0.86 <= h[i] or h[i] <= 0.055:          # warm: skin / blush
            if s[i] >= 0.22 and v[i] > 0.55:
                pinks.append(i)
            else:
                skins.append(i)
        elif 0.055 < h[i] < 0.16 and s[i] >= 0.07:   # skin / skin shade
            skins.append(i)
        elif 0.50 <= h[i] <= 0.82:                   # blue family
            blues.append(i)
        elif s[i] < 0.10:                            # neutral white / lace
            whites.append(i)
        elif 0.16 <= h[i] < 0.50:                    # green/yellow: keep neutral
            whites.append(i)
        else:
            blues.append(i)                          # purple mid-tones = hair

    def assign(order, idx_list, spread=True):
        idx_sorted = sorted(idx_list, key=lambda i: v[i])
        n = len(idx_sorted)
        if n == 0:
            return
        if n == 1:
            picks = [order[min(2, len(order) - 1)]]
        elif n >= len(order):
            picks = order
        else:
            if spread:
                step = (len(order) - 1) / float(n - 1)
                picks = [order[int(round(k * step))] for k in range(n)]
            else:
                picks = order[:n]
        for i, name in zip(idx_sorted, picks):
            roles[i] = name

    assign(BLUE_ORDER, blues)
    assign(WHITE_ORDER, whites)
    assign(["skin2", "skin"], skins)
    assign(["blush"], pinks)
    for i in darks:
        roles[i] = "outline"
    for i in range(len(centers)):
        if roles[i] is None:
            d = ((PAL_RGB.astype(np.float32) - rgb[i]) ** 2).sum(axis=1)
            roles[i] = PAL_NAMES[int(d.argmin())]
    if verbose:
        for i, c in enumerate(centers):
            print("  cluster %2d rgb=(%3d,%3d,%3d) h=%.2f s=%.2f v=%.2f "
                  "-> %s" % (i, c[0], c[1], c[2], h[i], s[i], v[i], roles[i]))
    return roles


def prepare_2x(cell_rgb: Image.Image, target_h: int = TEX_H, anchor="upper"):
    """Extract the character and normalise it onto the 128x116 (2x) canvas."""
    ch, _ = extract_character(cell_rgb)
    h = ch.height
    scale = target_h / float(h)
    new_w = max(1, int(round(ch.width * scale)))
    big = ch.resize((new_w, target_h), Image.BOX)
    canvas = Image.new("RGBA", (TEX_W, TEX_H), (0, 0, 0, 0))
    ax = _body_anchor_x(big) if anchor != "bbox" else new_w / 2.0
    ox = int(round(TEX_W / 2.0 - ax))
    ox = max(-new_w + 16, min(TEX_W - 16, ox))
    canvas.alpha_composite(big, (ox, 0))
    return canvas


def downscale_majority(idx2x: np.ndarray, kind="cluster"):
    """2x -> native by majority vote (exact 2:1 ratio, no blending)."""
    h2, w2 = idx2x.shape
    h, w = h2 // SCALE, w2 // SCALE
    blocks = idx2x.reshape(h, SCALE, w, SCALE)
    out = np.zeros((h, w), dtype=idx2x.dtype)
    for dy in range(SCALE):
        for dx in range(SCALE):
            out += blocks[:, dy, :, dx]
    # round to the most common value: (sum of 4 values) / 4 == nearest
    out = np.rint(out.astype(np.float32) / (SCALE * SCALE)).astype(idx2x.dtype)
    return out


def recolor_frames(cells, target_h=TEX_H, k=16, outline=True, verbose=True):
    """Whole-sheet semantic recolor -> list of native RGBA frames."""
    canvases = [prepare_2x(c, target_h=target_h) for c in cells]
    px = []
    for c in canvases:
        a = np.asarray(c)
        m = a[:, :, 3] > 160
        px.append(a[m][:, :3])
    allpx = np.concatenate(px, axis=0).astype(np.float32)
    if verbose:
        print("  recolor: %d opaque px, k=%d" % (len(allpx), k))
    centers, labels, counts = _kmeans(allpx, k)
    roles = _role_map(centers, verbose=verbose)
    # palette index per cluster
    cluster_pal = np.array([PAL_IDX[r] for r in roles], dtype=np.int16)
    frames = []
    for c in canvases:
        a = np.asarray(c)
        hh, ww = a.shape[:2]
        rgb = a[:, :, :3].astype(np.float32)
        alpha = a[:, :, 3]
        d = ((rgb.reshape(-1, 1, 3) - centers[None, :, :]) ** 2).sum(axis=2)
        lab = d.argmin(axis=1).reshape(hh, ww).astype(np.int32)
        # transparent pixels get a sentinel cluster (nearest colour, masked)
        idx = lab.copy()
        idx[alpha <= 160] = -1
        # downscale the cluster index by 2 with alpha-aware majority
        h, w = hh // SCALE, ww // SCALE
        native_idx = np.full((h, w), -1, dtype=np.int32)
        for y in range(h):
            for x in range(w):
                votes = idx[y * SCALE:(y + 1) * SCALE,
                            x * SCALE:(x + 1) * SCALE].ravel()
                valid = votes[votes >= 0]
                if len(valid) == 0:
                    continue
                bc = np.bincount(valid, minlength=len(centers))
                native_idx[y, x] = int(bc.argmax())
        out = np.zeros((h, w, 4), dtype=np.uint8)
        for y in range(h):
            for x in range(w):
                ci = native_idx[y, x]
                if ci < 0:
                    continue
                col = PAL_RGB[cluster_pal[ci]]
                out[y, x, :3] = col
                out[y, x, 3] = 255
        fr = Image.fromarray(out, "RGBA")
        if outline:
            fr = enforce_outline(fr)
        frames.append(fr)
    return frames



# ---------------------------------------------------------------------------
# sheet level
# ---------------------------------------------------------------------------
def split_sheet(sheet_path, cols=4, rows=2, n=8, mirror=False):
    im = Image.open(sheet_path).convert("RGB")
    cw = im.width // cols
    ch = im.height // rows
    cells = []
    for i in range(n):
        cx = (i % cols) * cw
        cy = (i // cols) * ch
        cell = im.crop((cx, cy, cx + cw, cy + ch))
        if mirror:
            # the AI insists on drawing the maid facing left; mirror each cell
            # so the sprite runs to the right as the app needs
            cell = cell.transpose(Image.FLIP_LEFT_RIGHT)
        cells.append(cell)
    return cells


def upscale_2x(img: Image.Image) -> Image.Image:
    return img.resize((img.width * SCALE, img.height * SCALE), Image.NEAREST)


def save_frame(img_native: Image.Image, path_png: str):
    os.makedirs(os.path.dirname(path_png), exist_ok=True)
    tex = upscale_2x(img_native)
    # verify the pixel grid: every 2x2 block must be uniform
    a = np.asarray(tex)
    blocks = a.reshape(TEX_H // SCALE, SCALE, TEX_W // SCALE, SCALE, 4)
    uniform = (blocks == blocks[:, :1, :, :1, :]).all()
    if not uniform:
        raise RuntimeError("2x upscale broke the pixel grid: " + path_png)
    tex.save(path_png)
    return tex


def debug_contact_sheet(frames, path, scale=4):
    """Big contact sheet with every frame on a light background + 1px grid."""
    n = len(frames)
    cw, chh = TEX_W, TEX_H
    pad = 4
    W = n * (cw + pad) + pad
    H = chh + 2 * pad
    out = Image.new("RGB", (W, H), (232, 236, 244))
    for i, fr in enumerate(frames):
        x = pad + i * (cw + pad)
        out.paste(fr, (x, pad), fr)
        d = ImageDraw.Draw(out)
        d.rectangle([x - 1, pad - 1, x + cw, pad + chh], outline=(160, 168, 190))
    out.save(path)
    return out


def process_sheet(sheet_path, out_dir=None, target_h=NATIVE_H, cols=4, rows=2,
                  n=8, tag="run", mirror=True, recolor=True):
    """Turn a ComfyUI sprite sheet into native pixel frames + a debug sheet."""
    out_dir = out_dir or os.path.join(WORK, "frames_native")
    os.makedirs(out_dir, exist_ok=True)
    cells = split_sheet(sheet_path, cols=cols, rows=rows, n=n, mirror=mirror)
    if recolor:
        frames = recolor_frames(cells)
    else:
        frames = []
        for i, cell in enumerate(cells):
            try:
                fr = pixelise(cell, target_h=target_h)
            except Exception as e:                   # noqa: BLE001
                print("  frame %d: kept empty (%s)" % (i, e))
                fr = Image.new("RGBA", (NATIVE_W, NATIVE_H), (0, 0, 0, 0))
            frames.append(fr)
    for i, fr in enumerate(frames):
        save_frame(fr, os.path.join(out_dir, "chibi_%d.png" % i))
    debug_path = os.path.join(WORK, "post_%s_contact.png" % tag)
    big = [upscale_2x(f) for f in frames]
    n2 = len(big)
    pad = 4
    W = pad + n2 * (TEX_W + pad)
    H = pad + TEX_H + pad + 14
    out = Image.new("RGB", (W, H), (232, 236, 244))
    d = ImageDraw.Draw(out)
    for i, fr in enumerate(big):
        x = pad + i * (TEX_W + pad)
        out.paste(fr, (x, pad + 14), fr)
        d.rectangle([x - 1, pad + 13, x + TEX_W, pad + 14 + TEX_H],
                    outline=(150, 160, 190))
        d.text((x + 2, pad + 2), "%d" % i, fill=(60, 70, 100))
    out.save(debug_path)
    print("post-processed %d frames -> %s (debug: %s)" %
          (len(frames), out_dir, debug_path))
    return frames, debug_path


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--sheet", required=True)
    ap.add_argument("--tag", default="test")
    ap.add_argument("--cols", type=int, default=4)
    ap.add_argument("--rows", type=int, default=2)
    ap.add_argument("--n", type=int, default=8)
    ap.add_argument("--target-h", type=int, default=NATIVE_H)
    args = ap.parse_args()
    save_palette_json()
    process_sheet(args.sheet, tag=args.tag, cols=args.cols, rows=args.rows,
                  n=args.n, target_h=args.target_h)


if __name__ == "__main__":
    main()

