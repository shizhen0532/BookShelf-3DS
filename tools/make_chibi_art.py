#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_chibi_art.py - v1.7 BookShelf 3DS art pipeline (HOME icon + banner +
scan-animation chibi sprite).

Everything is generated locally from the user's three-view reference art
(blue-haired whale-maid chibi, 960x536 jpg) - no network, no AI image services.

Deliverables
------------
  build-assets/icon.png              48x48 OPAQUE RGB HOME-menu icon (SMDH).
                                     Head/bust close-up of the FRONT view: both
                                     eyes, bangs, white frilled maid headdress,
                                     blue hair, whale ear-fins, blush + small
                                     mouth. Cream background (#FBF3E6 family),
                                     soft warm/lavender halo, 4 px margin.
                                     NEVER alpha: a transparent SMDH icon turns
                                     black in RGB565.
  build-assets/banner.png            256x128 OPAQUE RGB HOME banner (same
                                     reference art + 轻书架 BookShelf 3DS
                                     wordmark on a cream cozy-library plate).
  gfx/chibi_0..5.png                 6-frame right-facing RUN cycle (96x116).
  gfx/chibi_6.png                    fallen / asleep pose (+ Zzz).
  gfx/chibi_7.png                    front-facing IDLE pose.
  gfx/chibi.t3s                      tex3ds sheet list, one PNG per line,
                                     `-f rgba4444` (alpha sprite atlas), read
                                     by source/chibi.c
                                     (C2D_SpriteSheetLoad("romfs:/gfx/chibi.t3x")).

  cache\\v17\\art\\icon_preview_192.png   8x preview of the icon
  cache\\v17\\art\\chibi_preview.png       contact sheet of all frames
  cache\\v17\\art\\chibi_preview.gif       an animated preview

The chibi is drawn programmatically with PIL at CH_SS=4x supersampling and
LANCZOS-downscaled to the final 1:1 screen pixel size (old-3DS friendly: the
sheet is loaded once as RGBA4444 and blitted as quads).

Usage:
    python tools/make_chibi_art.py                 # everything
    python tools/make_chibi_art.py --stage icon    # icon only
    python tools/make_chibi_art.py --stage banner  # banner only
    python tools/make_chibi_art.py --stage chibi   # chibi frames + t3s
"""
from __future__ import annotations

import argparse
import collections
import math
import os
import sys

from PIL import Image, ImageDraw, ImageEnhance, ImageFilter, ImageFont

# ---------------------------------------------------------------------------
# paths / constants
# ---------------------------------------------------------------------------
TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS_DIR)
GFX_DIR = os.path.join(ROOT, "gfx")
ASSETS_DIR = os.path.join(ROOT, "build-assets")
CACHE_ART = os.environ.get("BOOKSHELF_ART_CACHE",
                           r"cache\v17\art")

REF_CANDIDATES = [
    os.path.join(CACHE_ART, "ref_threeview.jpg"),
    os.path.expandvars(
        r"%USERPROFILE%\.dsh\attachments\v1\objects\3b\"
        r"3b3c12b1c5c03d68c4c3fe32da66b8899ee6be4658c72a6b74a2de2e02056621"),
]

ICON_OUT = os.path.join(ASSETS_DIR, "icon.png")
BANNER_OUT = os.path.join(ASSETS_DIR, "banner.png")
ICON_PREVIEW = os.path.join(CACHE_ART, "icon_preview_192.png")
CHIBI_PREVIEW = os.path.join(CACHE_ART, "chibi_preview.png")
CHIBI_GIF = os.path.join(CACHE_ART, "chibi_preview.gif")

CJK_FONTS = [
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simhei.ttf",
]

# ---------------------------------------------------------------------------
# HOME icon composition (source-image crop, in the 960x536 reference)
# ---------------------------------------------------------------------------
# The FRONT view is the left third of the reference: figure bbox x 59..329,
# y 74..453; face (skin) bbox approx x 137..293, y 200..295; white headdress
# spans roughly x 120..280; whale ear-fins stick out at x ~50..107 (left) and
# x ~320..357 (right).  The crop below keeps the whole head, both ear-fins
# (partially, tips at the sides), the whole white frilled headdress and the
# complete face, and just a hint of collar - it is what reads best at 48 px.
ICON_CROP = (88, 80, 344, 336)       # 256 x 256 source px
ICON_CANVAS = 480                    # 10x of the 48 px final icon
ICON_MARGIN_PX = 4                   # cream margin around the character
ICON_BG_TOP = (254, 248, 238)        # cream #FEF8EE
ICON_BG_BOTTOM = (247, 236, 222)     # warm cream
ICON_BORDER = (227, 212, 190)        # 1 px soft warm border
ICON_SHARPEN = 80                    # UnsharpMask percent after LANCZOS


# ---------------------------------------------------------------------------
# reference loading / background removal
# ---------------------------------------------------------------------------
def load_reference(ref_path: str | None = None) -> Image.Image:
    cands = ([ref_path] if ref_path else []) + REF_CANDIDATES
    for p in cands:
        if p and os.path.isfile(p):
            return Image.open(p).convert("RGB")
    raise SystemExit(
        "reference three-view art not found; tried:\n  " + "\n  ".join(
            str(p) for p in cands))


def remove_white_background(crop: Image.Image, thresh: int = 232,
                            feather: float = 1.0) -> Image.Image:
    """Cut the near-white studio background out of a reference crop.

    Flood-fills from the four borders so white parts *inside* the character
    (the maid headdress, apron, socks) are kept.  Returns RGBA with a feathered
    alpha edge; the caller composites it onto the cream plate so the
    anti-aliased white fringe blends away into the cream.
    """
    a = __import__("numpy").asarray(crop).astype("int16")
    w, h = crop.size
    near_white = ((a[:, :, 0] > thresh) & (a[:, :, 1] > thresh - 2) &
                  (a[:, :, 2] > thresh - 6))
    bg = [[False] * w for _ in range(h)]
    q = collections.deque()

    def push(x, y):
        if near_white[y, x] and not bg[y][x]:
            bg[y][x] = True
            q.append((x, y))

    for x in range(w):
        push(x, 0)
        push(x, h - 1)
    for y in range(h):
        push(0, y)
        push(w - 1, y)
    while q:
        x, y = q.popleft()
        if x > 0:
            push(x - 1, y)
        if x + 1 < w:
            push(x + 1, y)
        if y > 0:
            push(x, y - 1)
        if y + 1 < h:
            push(x, y + 1)

    alpha = Image.new("L", (w, h), 0)
    px = alpha.load()
    for y in range(h):
        row = bg[y]
        for x in range(w):
            if not row[x]:
                px[x, y] = 255
    if feather > 0:
        alpha = alpha.filter(ImageFilter.GaussianBlur(feather))
    out = crop.convert("RGBA")
    out.putalpha(alpha)
    return out


def _vgrad_rgb(size, top, bottom):
    w, h = size
    im = Image.new("RGB", (1, h))
    p = im.load()
    for y in range(h):
        t = y / max(1, h - 1)
        p[0, y] = tuple(int(round(top[i] + (bottom[i] - top[i]) * t))
                        for i in range(3))
    return im.resize((w, h), Image.BILINEAR)


def _font(size, bold=False):
    for p in CJK_FONTS:
        if os.path.isfile(p):
            try:
                return ImageFont.truetype(p, size)
            except OSError:
                continue
    return ImageFont.load_default()


def _ensure_dir(path):
    d = os.path.dirname(path)
    if d:
        os.makedirs(d, exist_ok=True)


def _preview_scale(im: Image.Image, factor: int) -> Image.Image:
    return im.resize((im.width * factor, im.height * factor), Image.NEAREST)


# ---------------------------------------------------------------------------
# 48x48 HOME icon: front-view head close-up on a cream plate (opaque RGB!)
# ---------------------------------------------------------------------------
def make_icon(ref: Image.Image) -> Image.Image:
    import numpy as np  # noqa: F401  (used by remove_white_background)

    CAN = ICON_CANVAS
    content = (48 - 2 * ICON_MARGIN_PX) * 10

    crop = ref.crop(ICON_CROP)
    if crop.width != crop.height:
        # keep it square (never squash the face)
        side = max(crop.width, crop.height)
        cx, cy = crop.width // 2, crop.height // 2
        half = side // 2
        box = (ICON_CROP[0] + cx - half, ICON_CROP[1] + cy - half,
               ICON_CROP[0] + cx - half + side, ICON_CROP[1] + cy - half + side)
        crop = ref.crop(box)
    pic = remove_white_background(crop)

    canvas = _vgrad_rgb((CAN, CAN), ICON_BG_TOP,
                        ICON_BG_BOTTOM).convert("RGBA")

    # very soft warm + lavender halo behind the head (depth without confetti)
    halo = Image.new("RGBA", (CAN, CAN), (0, 0, 0, 0))
    hd = ImageDraw.Draw(halo)
    hd.ellipse([70, 50, 410, 430], fill=(214, 226, 252, 120))
    hd.ellipse([120, 95, 360, 405], fill=(255, 243, 220, 170))
    halo = halo.filter(ImageFilter.GaussianBlur(34))
    canvas = Image.alpha_composite(canvas, halo)

    # fit the head to the content box, centred
    scale = content / max(pic.width, pic.height)
    nw, nh = int(round(pic.width * scale)), int(round(pic.height * scale))
    pic = pic.resize((nw, nh), Image.LANCZOS)
    canvas.paste(pic, ((CAN - nw) // 2, (CAN - nh) // 2), pic)

    # 1 px soft warm border around the plate (baked at 10x, then downscaled)
    border = Image.new("RGBA", (CAN, CAN), (0, 0, 0, 0))
    bd = ImageDraw.Draw(border)
    bd.rectangle([0, 0, CAN - 1, CAN - 1], outline=ICON_BORDER + (255,),
                 width=5)
    bd.rectangle([5, 5, CAN - 6, CAN - 6], outline=(255, 252, 244, 235),
                 width=3)
    canvas = Image.alpha_composite(canvas, border)

    icon = canvas.convert("RGB").resize((48, 48), Image.LANCZOS)
    icon = ImageEnhance.Color(icon).enhance(1.10)
    icon = ImageEnhance.Brightness(icon).enhance(1.07)
    icon = icon.filter(ImageFilter.UnsharpMask(radius=1.0,
                                               percent=ICON_SHARPEN,
                                               threshold=2))
    _ensure_dir(ICON_OUT)
    icon.save(ICON_OUT)
    # build.py's smdhtool step reads the project-root icon.png as well; keep
    # both copies identical so the HOME-menu icon is the new one.
    icon.save(os.path.join(ROOT, "icon.png"))
    assert icon.mode == "RGB" and icon.size == (48, 48)

    _ensure_dir(ICON_PREVIEW)
    _preview_scale(icon, 4).save(ICON_PREVIEW)
    print(f"icon   -> {ICON_OUT} {icon.size} {icon.mode}")
    print(f"preview-> {ICON_PREVIEW} (4x)")
    return icon


# ---------------------------------------------------------------------------
# 256x128 HOME banner: same head art on a cream cozy-library plate
# ---------------------------------------------------------------------------
def make_banner(ref: Image.Image) -> Image.Image:
    Wb, Hb = 256, 128
    im = _vgrad_rgb((Wb, Hb), (255, 252, 246), (240, 239, 250)).convert("RGBA")
    glow = Image.new("RGBA", (Wb, Hb), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.ellipse([-40, 30, 180, 200], fill=(255, 238, 206, 120))
    gd.ellipse([160, -10, 300, 150], fill=(206, 214, 246, 200))
    glow = glow.filter(ImageFilter.GaussianBlur(12))
    im = Image.alpha_composite(im, glow)

    # a few pastel book spines on a warm shelf at the bottom
    d = ImageDraw.Draw(im)
    shelf_y = 120
    d.rectangle([0, shelf_y, Wb - 1, Hb - 1], fill=(244, 234, 218))
    d.line([(0, shelf_y), (Wb - 1, shelf_y)], fill=(214, 201, 184))
    spines = [
        (6, 11, 22, (201, 204, 238), (166, 170, 212)),
        (18, 10, 16, (243, 214, 170), (203, 173, 128)),
        (30, 12, 24, (183, 198, 234), (146, 163, 206)),
        (44, 10, 14, (241, 205, 219), (204, 166, 182)),
        (56, 11, 20, (205, 233, 220), (167, 199, 184)),
        (69, 10, 17, (233, 220, 245), (196, 178, 218)),
    ]
    for x, w, hgt, fill, edge in spines:
        top = shelf_y - hgt
        d.rectangle([x, top, x + w - 1, shelf_y - 1], fill=fill)
        d.rectangle([x, top, x + w - 1, shelf_y - 1], outline=edge)
        d.line([(x + 1, top + 3), (x + w - 2, top + 3)],
               fill=(250, 246, 250))
    # small lying stack
    for x, y, w, hgt, fill, edge in [
            (92, 104, 46, 9, (201, 204, 238), (166, 170, 212)),
            (100, 96, 38, 8, (243, 214, 170), (203, 173, 128))]:
        d.rectangle([x, y, x + w - 1, y + hgt - 1], fill=fill)
        d.rectangle([x, y, x + w - 1, y + hgt - 1], outline=edge)
        d.rectangle([x + 2, y + hgt - 2, x + w - 3, y + hgt - 1],
                    fill=(252, 248, 240))

    # head art on the right (same crop as the icon, a bit wider)
    crop = ref.crop((70, 78, 352, 360))
    pic = remove_white_background(crop)
    s = 108.0 / pic.height
    pic = pic.resize((int(pic.width * s), int(pic.height * s)), Image.LANCZOS)
    im.alpha_composite(pic, (Wb - pic.width - 4, Hb - pic.height - 2))

    # wordmark on the left
    f_big, f_mid = _font(38, True), _font(15, True)
    d.text((12, 6), "轻书架", font=f_big, fill=(58, 52, 72))
    d.text((14, 56), "BookShelf 3DS", font=f_mid, fill=(96, 116, 196))
    d.line([(15, 78), (15 + 96, 78)], fill=(96, 116, 196), width=2)

    _ensure_dir(BANNER_OUT)
    im.convert("RGB").save(BANNER_OUT)
    assert im.mode == "RGBA"
    print(f"banner -> {BANNER_OUT} {Wb}x{Hb}")
    return im


# ---------------------------------------------------------------------------
# chibi sprite frames (implemented below; see draw_chibi_frame())
# ---------------------------------------------------------------------------
def make_chibi_sheet(ref: Image.Image) -> None:
    """Render the 8 sprite frames, the tex3ds sheet list and the previews."""
    frames = [draw_chibi_frame(i) for i in range(CH_FRAME_COUNT)]
    sheet_lines = ["--atlas -f rgba4444"]
    for i, fr in enumerate(frames):
        name = f"chibi_{i}.png"
        path = os.path.join(GFX_DIR, name)
        _ensure_dir(path)
        fr.save(path)
        sheet_lines.append(name)
        print(f"frame {i}: {fr.size[0]}x{fr.size[1]} -> gfx/{name}"
              f" ({os.path.getsize(path):,d} B)")
    t3s = os.path.join(GFX_DIR, "chibi.t3s")
    with open(t3s, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(sheet_lines) + "\n")
    print(f"sheet -> {t3s}")
    make_chibi_previews(frames)


def make_chibi_previews(frames) -> None:
    names = ["run 0", "run 1", "run 2", "run 3", "run 4", "run 5",
             "fallen", "idle"]
    scale = 3
    pad = 10
    cw = max(f.width for f in frames) * scale + pad
    ch = max(f.height for f in frames) * scale + pad
    cols = 4
    rows = 2
    Wpx = cols * cw + pad
    Hpx = rows * (ch + 26) + 46 + pad
    sheet = Image.new("RGBA", (Wpx, Hpx), (250, 247, 240, 255))
    d = ImageDraw.Draw(sheet)
    d.text((pad, 10),
           "BookShelf 3DS v1.7 chibi sprite sheet - %d frames, 1:1 screen px "
           "(shown %dx)" % (len(frames), scale),
           font=_font(15, True), fill=(58, 52, 72))
    d.text((pad, 30),
           "frames 0-5 run cycle (right) · 6 fallen/asleep · 7 idle front",
           font=_font(12), fill=(126, 118, 142))
    for i, fr in enumerate(frames):
        cx = pad + (i % cols) * cw
        cy = 46 + (i // cols) * (ch + 26)
        d.rectangle([cx, cy, cx + cw - 4, cy + ch - 4],
                    outline=(222, 213, 228), fill=(255, 255, 255, 255))
        big = fr.resize((fr.width * scale, fr.height * scale), Image.NEAREST)
        sheet.alpha_composite(big, (cx + pad // 2, cy + pad // 2))
        d.text((cx + 4, cy + ch + 2),
               "%s  %dx%d" % (names[i], fr.width, fr.height),
               font=_font(12), fill=(96, 116, 196))
    sheet.convert("RGB").save(CHIBI_PREVIEW)
    print(f"preview-> {CHIBI_PREVIEW} {sheet.size}")

    # animated preview: run cycle then the fall/idle poses
    gif_frames = []
    bg = Image.new("RGBA", frames[0].size, (250, 247, 240, 255))
    for i in list(range(6)) + [7, 6, 6, 6, 6, 6, 6]:
        f = frames[i]
        canvas = bg.copy()
        canvas.alpha_composite(f, (0, 0))
        gif_frames.append(canvas.convert("RGB"))
    gif_frames[0].save(CHIBI_GIF, save_all=True, append_images=gif_frames[1:],
                       duration=[90] * 6 + [400] * 8, loop=0)
    print(f"gif    -> {CHIBI_GIF}")


# ===========================================================================
# chibi sprite drawing (supersampled PIL, anime chibi maid)
# ===========================================================================
# All coordinates below are FINAL logical pixels (1 logical px = 1 screen px).
# The canvas is CH_SS times larger and downscaled once with LANCZOS, so every
# edge is anti-aliased and the sprite keeps clean 1:1 pixels on the old 3DS.
CH_W, CH_H = 96, 116
CH_SS = 4
CH_FRAME_COUNT = 8

GROUND_Y = 114.0                 # feet / sprite bottom line (logical px)

# ---- palette --------------------------------------------------------------
C_OUTLINE = (36, 42, 84, 255)          # deep navy line art
C_OUTLINE_SOFT = (70, 80, 138, 255)
HAIR_STOPS = [
    (0.00, (46, 60, 118)),
    (0.22, (64, 84, 158)),
    (0.48, (90, 116, 198)),
    (0.72, (126, 156, 226)),
    (0.88, (108, 138, 212)),
    (1.00, (66, 92, 172)),
]
SKIN = (253, 233, 220, 255)
SKIN_SHADE = (241, 202, 189, 255)
SKIN_LIGHT = (255, 246, 238, 255)
BLUSH = (247, 166, 180, 225)
EYE_WHITE = (255, 254, 253, 255)
IRIS_STOPS = [
    (0.00, (34, 58, 132)),
    (0.34, (54, 98, 192)),
    (0.66, (108, 168, 234)),
    (0.88, (170, 212, 248)),
    (1.00, (206, 230, 252)),
]
PUPIL = (22, 32, 84, 255)
EYE_RIM = (30, 46, 108, 255)
DRESS_DARK = (30, 42, 94)
DRESS_MID = (46, 62, 126)
DRESS_LIGHT = (68, 90, 162)
APRON = (253, 253, 255, 255)
APRON_SHADE = (220, 227, 243, 255)
LACE = (252, 249, 253, 255)
LACE_SHADE = (206, 212, 232, 255)
SHOE = (26, 34, 74, 255)
SHOE_LIGHT = (58, 74, 132, 255)
GOLD = (228, 192, 122, 255)
FIN_BLUE = (96, 148, 224)
FIN_LIGHT = (182, 216, 248)
FIN_DARK = (58, 102, 182)
RIBBON = (82, 132, 212)
RIBBON_LIGHT = (156, 194, 246)
MOUTH = (204, 112, 128, 255)
HAIR_SHINE = (168, 196, 242)
HAIR_DEEP = (44, 56, 112)


# ---- small math helpers ---------------------------------------------------
def _mix(c0, c1, k):
    return tuple(int(round(c0[i] + (c1[i] - c0[i]) * k)) for i in range(3))


def _grad_at(stops, t):
    t = max(0.0, min(1.0, t))
    if t <= stops[0][0]:
        return tuple(stops[0][1][:3]) + (255,)
    for i in range(1, len(stops)):
        t0, c0 = stops[i - 1]
        t1, c1 = stops[i]
        if t <= t1:
            k = (t - t0) / max(1e-6, (t1 - t0))
            return tuple(int(round(_mix(c0, c1, k)[j])) for j in range(3)) + (255,)
    return tuple(stops[-1][1][:3]) + (255,)


def _catmull(pts, samples=10):
    """Catmull-Rom spline through pts -> dense polyline (smooth hair strands)."""
    if len(pts) < 3:
        return list(pts)
    ext = [pts[0]] + list(pts) + [pts[-1]]
    out = []
    for i in range(1, len(ext) - 2):
        p0, p1, p2, p3 = ext[i - 1], ext[i], ext[i + 1], ext[i + 2]
        for s in range(samples):
            t = s / samples
            t2, t3 = t * t, t * t * t
            x = 0.5 * ((2 * p1[0]) + (-p0[0] + p2[0]) * t +
                       (2 * p0[0] - 5 * p1[0] + 4 * p2[0] - p3[0]) * t2 +
                       (-p0[0] + 3 * p1[0] - 3 * p2[0] + p3[0]) * t3)
            y = 0.5 * ((2 * p1[1]) + (-p0[1] + p2[1]) * t +
                       (2 * p0[1] - 5 * p1[1] + 4 * p2[1] - p3[1]) * t2 +
                       (-p0[1] + 3 * p1[1] - 3 * p2[1] + p3[1]) * t3)
            out.append((x, y))
    out.append(pts[-1])
    return out


# ---------------------------------------------------------------------------
# supersampled canvas
# ---------------------------------------------------------------------------
class _Cv:
    def __init__(self):
        self.img = Image.new("RGBA", (CH_W * CH_SS, CH_H * CH_SS), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.img)

    # -- coordinate helpers ------------------------------------------------
    @staticmethod
    def _p(v):
        return int(round(v * CH_SS))

    def _box(self, x0, y0, x1, y1):
        return [self._p(x0), self._p(y0), self._p(x1), self._p(y1)]

    # -- primitives --------------------------------------------------------
    def ell(self, cx, cy, rx, ry, fill=None, outline=None, width=0.0):
        self.d.ellipse(self._box(cx - rx, cy - ry, cx + rx, cy + ry),
                       fill=fill, outline=outline,
                       width=max(1, self._p(width)) if outline else 0)

    def rect(self, x0, y0, x1, y1, fill=None, outline=None, width=0.0,
             radius=0.0):
        box = self._box(x0, y0, x1, y1)
        if radius > 0:
            self.d.rounded_rectangle(
                box, radius=self._p(radius), fill=fill, outline=outline,
                width=max(1, self._p(width)) if outline else 0)
        else:
            self.d.rectangle(box, fill=fill, outline=outline,
                             width=max(1, self._p(width)) if outline else 0)

    def poly(self, pts, fill=None, outline=None, width=0.0):
        p = [(self._p(x), self._p(y)) for x, y in pts]
        self.d.polygon(p, fill=fill, outline=outline,
                       width=max(1, self._p(width)) if outline else 0)

    def line(self, pts, fill, width=1.0):
        p = [(self._p(x), self._p(y)) for x, y in pts]
        if len(p) == 1:
            return
        self.d.line(p, fill=fill, width=max(1, self._p(width)), joint="curve")

    def curve(self, pts, fill, width=1.0, samples=10):
        self.line(_catmull(pts, samples), fill, width)

    def arc(self, cx, cy, rx, ry, start, end, fill, width=1.0):
        self.d.arc(self._box(cx - rx, cy - ry, cx + rx, cy + ry),
                   start=start, end=end, fill=fill,
                   width=max(1, self._p(width)))

    # -- masks / gradients -------------------------------------------------
    def mask(self):
        return Image.new("L", self.img.size, 0)

    def md(self, mask):
        return ImageDraw.Draw(mask)

    def grad_v(self, stops, y0=0.0, y1=CH_H):
        im = Image.new("RGBA", (1, CH_H))
        p = im.load()
        for y in range(CH_H):
            p[0, y] = _grad_at(stops, (y - y0) / max(1e-6, (y1 - y0)))
        return im.resize(self.img.size, Image.BILINEAR)

    def paint(self, mask, stops, y0=0.0, y1=CH_H):
        self.img.paste(self.grad_v(stops, y0, y1), (0, 0), mask)

    def finish(self):
        return self.img.resize((CH_W, CH_H), Image.LANCZOS)


def _grad_ellipse(cv, cx, cy, rx, ry, stops):
    """Vertical-gradient ellipse in logical coords (iris)."""
    ss = CH_SS
    x0 = int(math.floor((cx - rx) * ss))
    y0 = int(math.floor((cy - ry) * ss))
    w = int(math.ceil((cx + rx) * ss)) - x0
    h = int(math.ceil((cy + ry) * ss)) - y0
    if w <= 0 or h <= 0:
        return
    g = Image.new("RGBA", (1, h))
    p = g.load()
    for j in range(h):
        t = (y0 + j - (cy - ry) * ss) / max(1e-6, 2.0 * ry * ss)
        p[0, j] = _grad_at(stops, t)
    g = g.resize((w, h), Image.BILINEAR)
    m = Image.new("L", (w, h), 0)
    ImageDraw.Draw(m).ellipse([0, 0, w - 1, h - 1], fill=255)
    cv.img.paste(g, (x0, y0), m)


# ---------------------------------------------------------------------------
# face parts
# ---------------------------------------------------------------------------
def _eye(cv, cx, cy, w, h, look=0.0, closed=False, happy=False):
    """Big anime eye: white almond + gradient iris + pupil + specular shine."""
    rx, ry = w * 0.5, h * 0.5
    if closed or happy:
        # closed sleepy / smiling arc: soft downward lid + tiny lash tips
        cv.curve([(cx - rx, cy + 0.4), (cx - rx * 0.35, cy - ry * 0.55),
                  (cx + rx * 0.35, cy - ry * 0.55), (cx + rx, cy + 0.4)],
                 C_OUTLINE, width=1.05)
        cv.curve([(cx - rx, cy + 0.8), (cx, cy + 0.1), (cx + rx, cy + 0.8)],
                 (150, 160, 196, 160), width=0.5)
        return
    # eye white
    cv.ell(cx, cy, rx, ry, fill=EYE_WHITE)
    # iris (slightly lower, keeps white visible on top/sides)
    irx, iry = rx * 0.80, ry * 0.86
    icy = cy + ry * 0.08
    icx = cx + look * rx * 0.22
    icx = max(cx - rx + irx * 0.55, min(cx + rx - irx * 0.55, icx))
    _grad_ellipse(cv, icx, icy, irx, iry, IRIS_STOPS)
    cv.ell(icx, icy, irx, iry, outline=EYE_RIM, width=0.42)
    # pupil + inner shadow band at the top of the iris
    cv.ell(icx, icy + iry * 0.10, irx * 0.44, iry * 0.50, fill=PUPIL)
    cv.ell(icx, icy - iry * 0.52, irx * 0.80, iry * 0.30,
           fill=(30, 50, 110, 90))
    # specular highlights (upper-left big, lower-right small)
    cv.ell(icx - irx * 0.38, icy - iry * 0.40, irx * 0.34, iry * 0.30,
           fill=(255, 255, 255, 240))
    cv.ell(icx + irx * 0.40, icy + iry * 0.36, irx * 0.17, iry * 0.16,
           fill=(255, 255, 255, 215))
    cv.ell(icx - irx * 0.05, icy + iry * 0.25, irx * 0.10, iry * 0.10,
           fill=(255, 255, 255, 120))
    # upper lash: thick curve slightly winged outward
    lash = [(cx - rx * 1.04, cy - ry * 0.30),
            (cx - rx * 0.72, cy - ry * 0.86),
            (cx + rx * 0.18, cy - ry * 1.02),
            (cx + rx * 0.92, cy - ry * 0.62),
            (cx + rx * 1.06, cy - ry * 0.28)]
    cv.curve(lash, C_OUTLINE, width=1.5)
    # lower lid hint
    cv.curve([(cx - rx * 0.9, cy + ry * 0.82),
              (cx, cy + ry * 1.0),
              (cx + rx * 0.9, cy + ry * 0.80)],
             (150, 150, 186, 150), width=0.45)


def _blush(cv, cx, cy, rx, ry):
    layer = Image.new("RGBA", cv.img.size, (0, 0, 0, 0))
    b = cv._box(cx - rx, cy - ry, cx + rx, cy + ry)
    ImageDraw.Draw(layer).ellipse(b, fill=BLUSH)
    layer = layer.filter(ImageFilter.GaussianBlur(cv._p(0.75)))
    cv.img.alpha_composite(layer)


def _ahoge(cv, root_x, top_y, sway=0.0):
    """Signature single curl on top of the head."""
    pts = _catmull([
        (root_x - 1.2, top_y + 9.5),
        (root_x + 0.2 + sway * 0.3, top_y + 4.2),
        (root_x + 3.0 + sway, top_y + 0.2),
        (root_x + 7.2 + sway, top_y - 0.6),
        (root_x + 8.6 + sway, top_y + 2.6),
    ], samples=12)
    cv.line(pts, C_OUTLINE, width=2.0)
    cv.line([(x, y - 0.15) for x, y in pts], (120, 150, 216, 255), width=0.9)
    cv.line([(x - 0.4, y - 0.5) for x, y in pts], HAIR_SHINE, width=0.35)


def _bonnet(cv, cx, top_y, half_w, bow_side=1, frill=1.25):
    """White frilled maid headdress: arc band + lace ruffles + blue side bow."""
    # geometry of the arc that hugs the top of the head
    acx, acy = cx, top_y + half_w * 0.52
    rx, ry = half_w, half_w * 0.60
    band_w = 3.6
    # main white band
    cv.arc(acx, acy, rx, ry, 190, 350, LACE, width=band_w)
    # outer lace ruffles (small circles along the outer edge)
    n = 9
    for i in range(n):
        ang = math.radians(193 + (344 - 193) * i / (n - 1))
        ox = acx + math.cos(ang) * (rx + 0.6)
        oy = acy + math.sin(ang) * (ry + 0.6)
        cv.ell(ox, oy, frill, frill * 0.92, fill=LACE)
        cv.ell(ox, oy, frill * 0.42, frill * 0.38,
               fill=(232, 232, 244, 255))
    # inner soft shadow under the band
    cv.arc(acx, acy, rx - band_w * 0.5, ry - band_w * 0.35, 190, 350,
           LACE_SHADE, width=0.7)
    # lace holes row on the band
    for i in range(n):
        ang = math.radians(200 + (337 - 200) * i / (n - 1))
        ox = acx + math.cos(ang) * (rx - band_w * 0.1)
        oy = acy + math.sin(ang) * (ry - band_w * 0.1)
        cv.ell(ox, oy, 0.6, 0.55, fill=(212, 216, 236, 255))
    # side bow
    bx = cx + bow_side * (half_w - 1.2)
    by = acy + ry * 0.30
    for s in (-1, 1):
        cv.poly([(bx, by),
                 (bx + bow_side * s * 3.2, by - 2.0),
                 (bx + bow_side * s * 3.2, by + 2.0)],
                fill=RIBBON, outline=C_OUTLINE, width=0.45)
        cv.poly([(bx + bow_side * s * 1.0, by - 0.6),
                 (bx + bow_side * s * 2.6, by - 1.5),
                 (bx + bow_side * s * 2.6, by + 0.4)],
                fill=RIBBON_LIGHT)
    cv.ell(bx, by, 1.0, 1.0, fill=(220, 205, 150, 255), outline=C_OUTLINE,
           width=0.3)


def _ear_fin(cv, side, root_x, root_y, scale=1.0, flap=0.0):
    """Blue whale-tail ear fin; side=-1 left, +1 right. flap wiggles it."""
    s = side
    L = 13.0 * scale
    pts = [
        (root_x + s * 1.0, root_y - 3.0 + flap * 0.8),
        (root_x + s * L * 0.52, root_y - 6.2 + flap * 1.8),
        (root_x + s * L * 0.86, root_y - 5.0 + flap * 2.6),
        (root_x + s * L, root_y - 1.2 + flap * 3.1),
        (root_x + s * L * 0.80, root_y + 2.4 + flap * 2.6),
        (root_x + s * L * 0.46, root_y + 3.6 + flap * 1.6),
        (root_x + s * 1.2, root_y + 4.0 + flap * 0.6),
    ]
    cv.poly(pts, fill=FIN_BLUE, outline=C_OUTLINE, width=0.7)
    # pale inner membrane
    cv.poly([(root_x + s * 2.0, root_y - 1.4 + flap * 1.0),
             (root_x + s * L * 0.62, root_y - 3.2 + flap * 1.9),
             (root_x + s * L * 0.74, root_y - 0.4 + flap * 2.2),
             (root_x + s * L * 0.46, root_y + 1.8 + flap * 1.4),
             (root_x + s * 2.6, root_y + 2.2 + flap * 0.6)],
            fill=FIN_LIGHT)
    # fin ribs
    for k, (a, b) in enumerate((
            ((2.2, -2.0), (L * 0.80, -4.2)),
            ((2.4, 0.4), (L * 0.64, 0.2)),
            ((2.6, 2.4), (L * 0.44, 2.6)))):
        cv.line([(root_x + s * a[0], root_y + a[1] + flap * 1.0),
                 (root_x + s * b[0], root_y + b[1] + flap * 2.0)],
                FIN_DARK, width=0.4)


def _whale_tail(cv, root_x, root_y, scale=1.0, wag=0.0):
    """Blue whale tail fin behind the body (dress back / hair tip)."""
    L = 11.0 * scale
    s = 1
    pts = [
        (root_x, root_y - 1.5),
        (root_x - s * L * 0.50, root_y - 4.6 + wag * 1.3),
        (root_x - s * L * 0.92, root_y - 6.4 + wag * 2.1),
        (root_x - s * L * 0.80, root_y - 1.6 + wag * 2.0),
        (root_x - s * L, root_y + 3.4 + wag * 1.6),
        (root_x - s * L * 0.52, root_y + 2.0 + wag * 0.8),
        (root_x - s * 1.2, root_y + 3.6),
    ]
    cv.poly(pts, fill=FIN_BLUE, outline=C_OUTLINE, width=0.75)
    cv.poly([(root_x - s * 1.6, root_y + 0.6),
             (root_x - s * L * 0.70, root_y - 3.2 + wag * 1.5),
             (root_x - s * L * 0.76, root_y - 0.2 + wag * 1.6),
             (root_x - s * L * 0.40, root_y + 1.8 + wag * 0.8)],
            fill=FIN_LIGHT)
    cv.line([(root_x - 1.2, root_y + 0.2),
             (root_x - L * 0.86, root_y + 2.8 + wag * 1.5)],
            FIN_DARK, width=0.4)


def _whale_emblem(cv, cx, cy, scale=1.0):
    """Tiny blue whale embroidered on the white apron."""
    body = (118, 168, 232, 255)
    cv.ell(cx, cy, 3.1 * scale, 1.9 * scale, fill=body)
    cv.poly([(cx + 2.6 * scale, cy - 0.3 * scale),
             (cx + 4.4 * scale, cy - 1.7 * scale),
             (cx + 4.0 * scale, cy + 0.9 * scale)], fill=body)
    cv.ell(cx - 1.2 * scale, cy + 0.2 * scale, 0.55 * scale, 0.45 * scale,
           fill=(255, 255, 255, 235))
    # spout
    for dx in (-1.0, 0.0, 1.0):
        cv.line([(cx - 0.2 * scale + dx * 0.55 * scale, cy - 2.0 * scale),
                 (cx - 0.4 * scale + dx * 0.9 * scale, cy - 3.5 * scale)],
                (152, 198, 240, 220), width=0.4)


def _lace_hem(cv, cx, y, half, n=7, scallop=1.55, color=LACE):
    for i in range(n):
        t = (i + 0.5) / n
        cv.ell(cx - half + 2 * half * t, y, scallop * 1.35, scallop, fill=color)
    cv.line([(cx - half, y - 1.15), (cx + half, y - 1.15)], LACE_SHADE,
            width=0.6)


# ---------------------------------------------------------------------------
# FRONT view parts (idle & asleep share them)
# ---------------------------------------------------------------------------
def _front_head(cv, cx, cy, closed=False, ahoge_sway=0.0, fin_flap=0.0):
    """Front-facing chibi head.  cy = face centre."""
    face_rx, face_ry = 15.0, 13.8

    # --- long back hair mass (behind the face & shoulders) ---------------
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(cx - 24.5, cy - 21.0, cx + 24.5, cy + 33.0), fill=255)
    # side locks reaching down over the shoulders
    md.ellipse(cv._box(cx - 27.0, cy + 2.0, cx - 13.0, cy + 38.0), fill=255)
    md.ellipse(cv._box(cx + 13.0, cy + 2.0, cx + 27.0, cy + 38.0), fill=255)
    cv.paint(m, HAIR_STOPS, cy - 24, cy + 40)
    # deep inner strand shading on the hair body
    cv.curve([(cx - 15.0, cy - 14.0), (cx - 19.0, cy + 4.0),
              (cx - 17.0, cy + 24.0)], (56, 72, 136, 190), width=1.1)
    cv.curve([(cx + 15.0, cy - 14.0), (cx + 19.0, cy + 4.0),
              (cx + 17.0, cy + 24.0)], (56, 72, 136, 190), width=1.1)
    # light flowing strands
    for s in (-1, 1):
        cv.curve([(cx + s * 21.0, cy - 10.0), (cx + s * 23.5, cy + 6.0),
                  (cx + s * 20.5, cy + 26.0)], (150, 180, 234, 170), width=0.85)
    cv.curve([(cx - 10.0, cy + 16.0), (cx - 14.0, cy + 26.0),
              (cx - 12.0, cy + 34.0)], (150, 180, 234, 150), width=0.8)
    cv.curve([(cx + 10.0, cy + 16.0), (cx + 14.0, cy + 26.0),
              (cx + 12.0, cy + 34.0)], (150, 180, 234, 150), width=0.8)

    # --- face ------------------------------------------------------------
    cv.ell(cx, cy, face_rx, face_ry, fill=SKIN)
    cv.ell(cx, cy + face_ry * 0.62, face_rx * 0.72, face_ry * 0.34,
           fill=SKIN_SHADE)
    cv.ell(cx, cy + face_ry * 0.70, face_rx * 0.56, face_ry * 0.24,
           fill=SKIN)

    # --- bangs: full fringe with a soft centre parting --------------------
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(cx - 21.0, cy - 29.0, cx + 21.0, cy + 3.0), fill=255)
    # forehead window (keeps the bangs above the eyes)
    md.ellipse(cv._box(cx - 12.2, cy - 22.0, cx + 12.2, cy - 4.2), fill=0)
    # side strands in front of the ears, framing the cheeks
    md.polygon([(cv._p(cx - 22.0), cv._p(cy - 12.0)),
                (cv._p(cx - 12.8), cv._p(cy - 15.5)),
                (cv._p(cx - 13.6), cv._p(cy + 13.0)),
                (cv._p(cx - 20.0), cv._p(cy + 15.0))], fill=255)
    md.polygon([(cv._p(cx + 22.0), cv._p(cy - 12.0)),
                (cv._p(cx + 12.8), cv._p(cy - 15.5)),
                (cv._p(cx + 13.6), cv._p(cy + 13.0)),
                (cv._p(cx + 20.0), cv._p(cy + 15.0))], fill=255)
    cv.paint(m, HAIR_STOPS, cy - 31, cy + 16)
    # fringe strand separations + shine
    for dx0, dx1 in ((-16.0, -10.0), (-9.0, -2.0), (2.0, 9.0), (10.0, 16.0)):
        cv.curve([(cx + dx0 * 0.55, cy - 25.0),
                  (cx + dx0, cy - 15.0), (cx + dx1, cy - 8.6)],
                 (54, 70, 134, 150), width=0.5)
    for dx, dy, ln in ((-8.0, -20.0, 7.0), (-1.0, -23.0, 8.0),
                       (6.5, -21.0, 7.5), (12.0, -17.0, 6.0)):
        cv.line([(cx + dx, cy + dy), (cx + dx + 0.9, cy + dy + ln)],
                (172, 200, 244, 190), width=0.85)
    # centre parting V
    cv.curve([(cx, cy - 24.0), (cx - 1.4, cy - 15.0), (cx - 2.6, cy - 8.0)],
             C_OUTLINE_SOFT, width=0.55)
    cv.curve([(cx + 1.6, cy - 24.0), (cx + 3.0, cy - 15.0),
              (cx + 4.0, cy - 8.4)], C_OUTLINE_SOFT, width=0.55)

    # --- whale ear fins ---------------------------------------------------
    _ear_fin(cv, -1, cx - 21.0, cy - 1.0, scale=1.0, flap=fin_flap)
    _ear_fin(cv, +1, cx + 21.0, cy - 1.0, scale=1.0, flap=fin_flap)

    # --- eyes / blush / mouth --------------------------------------------
    eye_y = cy + 0.6
    _eye(cv, cx - 7.0, eye_y, 8.6, 9.6, closed=closed)
    _eye(cv, cx + 7.0, eye_y, 8.6, 9.6, closed=closed)
    # hint of brows under the fringe
    cv.curve([(cx - 10.8, cy - 8.0), (cx - 7.0, cy - 8.8)],
             (84, 94, 148, 150), width=0.55)
    cv.curve([(cx + 7.0, cy - 8.8), (cx + 10.8, cy - 8.0)],
             (84, 94, 148, 150), width=0.55)
    _blush(cv, cx - 11.4, cy + 6.8, 3.3, 1.7)
    _blush(cv, cx + 11.4, cy + 6.8, 3.3, 1.7)
    # nose hint
    cv.ell(cx + 0.3, cy + 6.4, 0.5, 0.38, fill=(234, 194, 182, 190))
    # small mouth
    if closed:
        cv.ell(cx, cy + 8.6, 0.8, 0.62, fill=MOUTH)
    else:
        cv.curve([(cx - 1.7, cy + 8.2), (cx, cy + 9.4),
                  (cx + 1.7, cy + 8.2)], MOUTH, width=0.75)

    # --- headdress + ahoge ------------------------------------------------
    _bonnet(cv, cx, cy - 25.0, 17.5, bow_side=1)
    _ahoge(cv, cx - 0.5, cy - 32.0, sway=ahoge_sway)


def _front_body(cv, cx, neck_y, sway=0.0, arm_swing=0.0):
    """Front view: puff sleeves, navy maid bodice, white apron skirt, legs."""
    hip_y = neck_y + 15.0
    hem_y = neck_y + 38.5
    foot_y = GROUND_Y

    # --- white socks + navy shoes (behind the skirt hem) -----------------
    for s in (-1, 1):
        lx = cx + s * 5.0
        cv.rect(lx - 2.0, hem_y + 1.0, lx + 2.0, foot_y - 3.0, fill=LACE)
        cv.line([(lx - 1.6, hem_y + 3.0), (lx - 1.6, foot_y - 4.0)],
                LACE_SHADE, width=0.5)
        cv.ell(lx, foot_y - 2.0, 2.7, 2.1, fill=SHOE, outline=C_OUTLINE,
               width=0.45)
        cv.ell(lx - 0.6, foot_y - 2.6, 1.1, 0.7, fill=SHOE_LIGHT)

    # --- whale tail behind the skirt -------------------------------------
    _whale_tail(cv, cx + 14.0, hem_y - 4.0, scale=1.0,
                wag=0.5 if arm_swing else 0.0)

    # --- navy skirt + white apron ---------------------------------------
    top_half, hem_half = 9.4, 16.0
    n = 26
    for i in range(n):
        t = i / (n - 1)
        y = hip_y - 1.0 + (hem_y - hip_y + 1.0) * t
        half = top_half + (hem_half - top_half) * t
        cv.rect(cx - half, y, cx + half, y + 1.4, fill=DRESS_MID)
    # apron front panel
    for i in range(22):
        t = i / 21.0
        y = hip_y + 0.5 + (hem_y - hip_y - 1.0) * t
        half = 5.6 + 6.2 * t
        off = sway * (t ** 2) * 1.5
        cv.rect(cx - half + off, y, cx + half + off, y + 1.4, fill=APRON)
    # apron side folds
    cv.curve([(cx - 6.0, hip_y + 3.0), (cx - 9.0, hem_y - 4.0),
              (cx - 11.5, hem_y - 1.0)], APRON_SHADE, width=0.7)
    cv.curve([(cx + 6.0, hip_y + 3.0), (cx + 9.0, hem_y - 4.0),
              (cx + 11.5, hem_y - 1.0)], APRON_SHADE, width=0.7)
    _whale_emblem(cv, cx, hem_y - 6.5, scale=1.05)
    # gold trim above the hem
    cv.line([(cx - (hem_half - 3.0), hem_y - 2.6),
             (cx + (hem_half - 3.0), hem_y - 2.6)],
            (200, 172, 116, 160), width=0.45)
    # scalloped white lace hem
    _lace_hem(cv, cx, hem_y + 0.8, 13.6, n=8, scallop=1.75)

    # --- bodice ----------------------------------------------------------
    m = cv.mask()
    md = cv.md(m)
    md.polygon([(cv._p(cx - 8.0), cv._p(neck_y + 1.0)),
                (cv._p(cx + 8.0), cv._p(neck_y + 1.0)),
                (cv._p(cx + 9.6), cv._p(hip_y + 1.0)),
                (cv._p(cx - 9.6), cv._p(hip_y + 1.0))], fill=255)
    cv.paint(m, [(0.0, DRESS_DARK), (0.55, DRESS_MID),
                 (1.0, DRESS_LIGHT)], neck_y, hip_y + 2)
    # neck
    cv.rect(cx - 2.2, neck_y - 2.0, cx + 2.2, neck_y + 2.0, fill=SKIN)
    cv.line([(cx - 2.2, neck_y + 0.6), (cx + 2.2, neck_y + 0.6)],
            SKIN_SHADE, width=1.0)
    # white lace collar
    cv.ell(cx, neck_y + 1.8, 9.4, 2.6, fill=LACE)
    for i in range(7):
        t = (i + 0.5) / 7.0
        cv.ell(cx - 8.8 + 17.6 * t, neck_y + 3.2, 1.3, 1.1, fill=LACE)
    # blue neck ribbon + gold brooch
    for s in (-1, 1):
        cv.poly([(cx, neck_y + 3.4), (cx + s * 3.4, neck_y + 1.6),
                 (cx + s * 3.4, neck_y + 5.4)], fill=RIBBON,
                outline=C_OUTLINE, width=0.35)
    cv.ell(cx, neck_y + 3.4, 1.0, 1.0, fill=GOLD)
    # apron bib on the bodice
    cv.poly([(cx - 4.8, neck_y + 4.6), (cx + 4.8, neck_y + 4.6),
             (cx + 5.2, hip_y - 0.5), (cx - 5.2, hip_y - 0.5)], fill=APRON)
    cv.line([(cx - 4.8, neck_y + 4.6), (cx - 5.2, hip_y - 0.5)],
            APRON_SHADE, width=0.5)
    # tiny gold buttons
    for i in range(2):
        cv.ell(cx - 2.6, neck_y + 7.0 + i * 2.6, 0.45, 0.45, fill=GOLD)

    # --- puff sleeves + hands clasped in front ---------------------------
    for s in (-1, 1):
        sx = cx + s * 10.0
        cv.ell(sx + s * 1.0, neck_y + 4.6, 4.2, 3.6, fill=DRESS_MID,
               outline=C_OUTLINE, width=0.5)
        cv.ell(sx + s * 1.6, neck_y + 5.4, 2.6, 1.7, fill=DRESS_LIGHT)
        # white cuff + hand
        cv.ell(sx + s * 3.4, neck_y + 9.2 + arm_swing * s * 0.6, 2.1, 1.9,
               fill=LACE, outline=C_OUTLINE_SOFT, width=0.35)
        cv.ell(cx + s * 3.3, neck_y + 10.6, 1.7, 1.8, fill=SKIN,
               outline=C_OUTLINE_SOFT, width=0.3)


# ---------------------------------------------------------------------------
# frame 7: front-facing IDLE pose
# ---------------------------------------------------------------------------
def draw_idle():
    cv = _Cv()
    cx = CH_W * 0.5
    cy = 39.0
    _front_body(cv, cx, neck_y=cy + 16.5)
    _front_head(cv, cx, cy, closed=False, ahoge_sway=0.0)
    return cv.finish()


# ---------------------------------------------------------------------------
# frame 6: fallen / asleep (lying on one side, Zzz)
# ---------------------------------------------------------------------------
def draw_fallen():
    cv = _Cv()
    cx, cy = 60.0, 84.0          # head centre
    # hair pooled on the floor around the head
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(cx - 34.0, cy - 6.0, cx + 20.0, cy + 26.0), fill=255)
    md.ellipse(cv._box(cx + 4.0, cy - 2.0, cx + 30.0, cy + 30.0), fill=255)
    cv.paint(m, HAIR_STOPS, cy - 8, cy + 30)
    for dx in (-24.0, -12.0, 16.0):
        cv.curve([(cx + dx, cy + 4.0), (cx + dx * 0.8, cy + 16.0),
                  (cx + dx * 0.4, cy + 26.0)],
                 (150, 180, 234, 140), width=0.8)

    # body: white aproned dress curled up on the left
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(cx - 34.0, cy + 6.0, cx - 8.0, cy + 28.0), fill=255)
    cv.paint(m, [(0.0, (252, 252, 254, 255)), (1.0, (226, 231, 245, 255))],
             cy + 4, cy + 30)
    # navy skirt panel + white apron over it
    cv.poly([(cx - 34.0, cy + 20.0), (cx - 22.0, cy + 14.0),
             (cx - 8.0, cy + 22.0), (cx - 20.0, cy + 30.0)], fill=DRESS_MID)
    cv.poly([(cx - 30.0, cy + 19.0), (cx - 22.0, cy + 16.0),
             (cx - 13.0, cy + 22.0), (cx - 22.0, cy + 27.0)], fill=APRON)
    _lace_hem(cv, cx - 22.0, cy + 29.0, 11.0, n=5, scallop=1.6)
    _whale_emblem(cv, cx - 23.0, cy + 21.5, scale=0.9)
    # legs tucked to the left (white socks + navy shoes)
    cv.rect(cx - 42.0, cy + 20.0, cx - 32.0, cy + 24.0, fill=LACE)
    cv.ell(cx - 37.0, cy + 23.0, 3.0, 2.2, fill=SHOE, outline=C_OUTLINE,
           width=0.4)
    cv.ell(cx - 30.0, cy + 26.0, 2.6, 2.0, fill=SHOE, outline=C_OUTLINE,
           width=0.4)
    # arm under the cheek
    cv.ell(cx - 2.0, cy + 16.0, 4.6, 2.6, fill=SKIN, outline=C_OUTLINE_SOFT,
           width=0.35)

    # --- head (front view, eyes closed) ----------------------------------
    hx, hy = cx + 2.0, cy - 4.0
    # back hair behind the head
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(hx - 22.0, hy - 19.0, hx + 20.0, hy + 20.0), fill=255)
    cv.paint(m, HAIR_STOPS, hy - 20, hy + 22)
    # face
    cv.ell(hx, hy, 14.6, 13.2, fill=SKIN)
    cv.ell(hx, hy + 8.0, 10.0, 4.4, fill=SKIN_SHADE)
    cv.ell(hx, hy + 8.6, 8.0, 3.0, fill=SKIN)
    # bangs
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(hx - 20.0, hy - 27.0, hx + 19.0, hy + 1.0), fill=255)
    md.ellipse(cv._box(hx - 11.8, hy - 21.0, hx + 11.8, hy - 5.0), fill=0)
    md.polygon([(cv._p(hx - 20.0), cv._p(hy - 10.0)),
                (cv._p(hx - 12.0), cv._p(hy - 14.0)),
                (cv._p(hx - 12.8), cv._p(hy + 11.0)),
                (cv._p(hx - 19.0), cv._p(hy + 12.0))], fill=255)
    md.polygon([(cv._p(hx + 20.0), cv._p(hy - 10.0)),
                (cv._p(hx + 12.0), cv._p(hy - 14.0)),
                (cv._p(hx + 12.8), cv._p(hy + 11.0)),
                (cv._p(hx + 19.0), cv._p(hy + 12.0))], fill=255)
    cv.paint(m, HAIR_STOPS, hy - 29, hy + 14)
    for dx, dy, ln in ((-7.0, -17.0, 6.0), (0.0, -20.0, 7.0),
                       (7.0, -17.5, 6.0)):
        cv.line([(hx + dx, hy + dy), (hx + dx + 0.8, hy + dy + ln)],
                (172, 200, 244, 190), width=0.8)
    # sleeping eyes + blush + open mouth
    _eye(cv, hx - 6.6, hy + 2.6, 8.2, 5.2, closed=True)
    _eye(cv, hx + 6.6, hy + 2.6, 8.2, 5.2, closed=True)
    _blush(cv, hx - 10.6, hy + 7.0, 3.1, 1.6)
    _blush(cv, hx + 10.6, hy + 7.0, 3.1, 1.6)
    cv.ell(hx, hy + 8.8, 1.0, 0.8, fill=MOUTH)
    _ear_fin(cv, +1, hx + 16.0, hy + 1.0, scale=0.95, flap=0.4)
    _ear_fin(cv, -1, hx - 16.0, hy + 1.0, scale=0.95, flap=0.2)
    _bonnet(cv, hx, hy - 17.0, 16.0)
    _ahoge(cv, hx - 1.0, hy - 25.0, sway=0.7)

    # --- Zzz --------------------------------------------------------------
    for (zx, zy, zs, col, wdt) in ((cx + 4.0, 44.0, 6.5, RIBBON_LIGHT, 1.15),
                                   (cx + 13.0, 33.0, 4.6, RIBBON, 1.0),
                                   (cx + 20.0, 25.0, 3.2, RIBBON_LIGHT, 0.8)):
        cv.line([(zx, zy), (zx + zs, zy)], col, width=wdt)
        cv.line([(zx + zs, zy), (zx, zy + zs)], col, width=wdt)
        cv.line([(zx, zy + zs), (zx + zs, zy + zs)], col, width=wdt)
    return cv.finish()


# ---------------------------------------------------------------------------
# frames 0..5: right-facing RUN cycle
# ---------------------------------------------------------------------------
def _run_leg(cv, hip_x, hip_y, phase, back=False):
    """One leg of the run cycle: white sock + navy shoe, tapered."""
    swing = math.sin(phase)                 # +1 forward, -1 behind
    lift = max(0.0, math.sin(phase + 1.15))  # foot height while passing
    knee_x = hip_x + swing * 4.2 + 1.2
    knee_y = hip_y + 9.5 - lift * 1.8
    foot_x = hip_x + swing * 8.2
    foot_y = GROUND_Y - 2.2 - lift * 7.0
    if swing < -0.35:
        foot_y -= (-swing - 0.35) * 2.0
    sock = (247, 247, 251, 255) if not back else (226, 229, 240, 255)
    shoe = SHOE if not back else (46, 56, 106, 255)
    if back:
        cv.line([(hip_x - 0.6, hip_y + 0.5), (knee_x - 0.4, knee_y)],
                sock, width=3.4)
        cv.line([(knee_x - 0.4, knee_y), (foot_x, foot_y - 1.2)],
                sock, width=2.8)
    else:
        cv.line([(hip_x - 0.8, hip_y + 0.5), (knee_x - 0.4, knee_y)],
                (214, 222, 240, 255), width=4.0)
        cv.line([(hip_x - 0.8, hip_y + 0.5), (knee_x - 0.4, knee_y)],
                sock, width=3.2)
        cv.line([(knee_x - 0.4, knee_y), (foot_x, foot_y - 1.2)],
                sock, width=2.9)
    # shoe
    cv.ell(foot_x + 1.0, foot_y - 1.0, 3.1, 1.9, fill=shoe,
           outline=C_OUTLINE, width=0.45)
    cv.ell(foot_x + 0.4, foot_y - 1.6, 1.2, 0.7,
           fill=SHOE_LIGHT if not back else (66, 80, 140, 255))


def _side_head(cv, cx, cy, hair_sway=0.0, fin_flap=0.0):
    """Chibi head in 3/4 profile facing right."""
    face_rx, face_ry = 13.6, 13.0
    # --- hair: back of the head + long tail streaming behind -------------
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(cx - 17.0, cy - 18.0, cx + 10.0, cy + 15.0), fill=255)
    # long wavy tail flowing back-left
    tail = _catmull([
        (cx - 4.0, cy - 12.0),
        (cx - 15.0 + hair_sway * 0.5, cy - 13.0 + hair_sway * 0.8),
        (cx - 26.0 + hair_sway, cy - 4.0 + hair_sway * 1.2),
        (cx - 30.0 + hair_sway, cy + 10.0 + hair_sway * 1.5),
        (cx - 24.0 + hair_sway, cy + 24.0 + hair_sway * 1.5),
        (cx - 16.0 + hair_sway * 0.8, cy + 20.0 + hair_sway),
        (cx - 10.0, cy + 14.0),
    ], samples=8)
    md.polygon([(cv._p(x), cv._p(y)) for x, y in tail] +
               [(cv._p(cx - 4.0), cv._p(cy + 14.0))], fill=255)
    # short bob in front of the ear
    md.ellipse(cv._box(cx - 7.0, cy - 2.0, cx + 10.0, cy + 16.0), fill=255)
    cv.paint(m, HAIR_STOPS, cy - 20, cy + 26)
    # hair strands
    for k in range(4):
        y0 = cy - 9.0 + k * 5.0
        cv.curve([(cx - 5.0, y0),
                  (cx - 16.0 + hair_sway * 0.6, y0 - 2.0 + hair_sway * 0.7),
                  (cx - 25.0 + hair_sway, y0 + 5.0 + hair_sway)],
                 (150, 180, 236, 150), width=0.75)
    cv.curve([(cx - 9.0, cy + 2.0), (cx - 12.0, cy + 12.0),
              (cx - 9.0, cy + 20.0)], (56, 72, 136, 170), width=1.0)
    # ribbon at the base of the hair tail
    cv.ell(cx - 13.0 + hair_sway * 0.5, cy + 9.0 + hair_sway * 0.5, 2.1, 2.1,
           fill=RIBBON, outline=C_OUTLINE, width=0.4)
    cv.ell(cx - 11.8 + hair_sway * 0.5, cy + 9.0 + hair_sway * 0.5, 0.85,
           0.85, fill=RIBBON_LIGHT)

    # --- face in profile --------------------------------------------------
    cv.ell(cx, cy, face_rx, face_ry, fill=SKIN)
    cv.ell(cx - 1.6, cy + face_ry * 0.58, face_rx * 0.72, face_ry * 0.32,
           fill=SKIN_SHADE)
    cv.ell(cx - 1.0, cy + face_ry * 0.66, face_rx * 0.58, face_ry * 0.22,
           fill=SKIN)
    # tiny nose + mouth at the front edge
    cv.poly([(cx + 12.4, cy + 2.2), (cx + 13.9, cy + 3.3),
             (cx + 12.2, cy + 3.9)], fill=(240, 198, 184, 255))
    cv.curve([(cx + 8.6, cy + 7.2), (cx + 10.8, cy + 9.2),
              (cx + 12.4, cy + 7.4)], MOUTH, width=0.7)
    _blush(cv, cx + 7.2, cy + 6.4, 2.9, 1.5)

    # --- bangs swept over the forehead -----------------------------------
    m = cv.mask()
    md = cv.md(m)
    md.ellipse(cv._box(cx - 16.0, cy - 26.0, cx + 12.0, cy - 1.0), fill=255)
    # carve the visible side of the face
    md.ellipse(cv._box(cx + 3.0, cy - 9.0, cx + 16.0, cy + 9.0), fill=0)
    # long pointed strand over the cheek
    md.polygon([(cv._p(cx + 4.0), cv._p(cy - 10.0)),
                (cv._p(cx + 10.0), cv._p(cy - 4.0)),
                (cv._p(cx + 3.0), cv._p(cy + 2.0))], fill=255)
    cv.paint(m, HAIR_STOPS, cy - 28, cy + 6)
    for dx, dy, ln in ((-10.0, -11.0, 8.0), (-4.0, -14.0, 9.0),
                       (2.0, -12.0, 7.0)):
        cv.line([(cx + dx, cy + dy), (cx + dx + 1.0, cy + dy + ln)],
                (172, 200, 244, 190), width=0.85)

    # --- big visible eye --------------------------------------------------
    _eye(cv, cx + 5.4, cy + 0.8, 9.0, 9.8)
    cv.curve([(cx + 9.4, cy - 4.0), (cx + 12.0, cy - 3.0)],
             C_OUTLINE, width=0.85)

    # --- ear fin + headdress ---------------------------------------------
    _ear_fin(cv, -1, cx - 2.0, cy - 1.0, scale=1.0, flap=fin_flap)
    _bonnet(cv, cx - 1.5, cy - 24.0, 15.5, bow_side=-1)
    _ahoge(cv, cx - 3.0, cy - 30.0, sway=hair_sway * 0.5)

    # whale tail at the end of the hair
    _whale_tail(cv, cx - 23.0 + hair_sway, cy + 20.0, scale=0.8,
                wag=hair_sway * 0.5)


def draw_run(index):
    ph = index / 6.0 * 2.0 * math.pi
    cv = _Cv()
    bob = -1.8 * abs(math.sin(ph))
    hip_x, hip_y = 45.0, 70.0 + bob * 0.35
    head_x = 44.0 + 1.6 * math.sin(ph + 0.4)
    head_y = 38.0 + bob + 0.5 * math.sin(ph * 2.0)
    hair_sway = math.sin(ph + 0.9) * 2.0
    fin_flap = math.sin(ph + 1.6) * 0.7
    neck_y = head_y + 12.5

    # legs (behind the skirt)
    _run_leg(cv, hip_x, hip_y, ph + math.pi, back=True)
    _run_leg(cv, hip_x, hip_y, ph, back=False)

    # whale tail behind the skirt
    _whale_tail(cv, hip_x - 5.0, hip_y + 20.0, scale=1.0,
                wag=math.sin(ph + 2.0) * 1.2)

    # skirt: flares backwards while running
    hem_y = hip_y + 20.0
    n = 22
    for i in range(n):
        t = i / (n - 1)
        y = hip_y + 1.0 + (hem_y - hip_y - 1.0) * t
        front = 6.6 + 2.6 * t + 2.2 * math.sin(ph) * t
        back = 15.0 + 5.0 * t + hair_sway * 0.45 * t
        cv.poly([(hip_x - back, y), (hip_x + front, y),
                 (hip_x + front, y + 1.45), (hip_x - back, y + 1.45)],
                fill=DRESS_MID)
    # white apron on the front half of the skirt
    for i in range(18):
        t = i / 17.0
        y = hip_y + 3.0 + (hem_y - hip_y - 4.0) * t
        front = 4.8 + 1.6 * t
        cv.poly([(hip_x - 3.0, y + 0.15), (hip_x + front, y + 0.15),
                 (hip_x + front, y + 1.55), (hip_x - 3.0, y + 1.55)],
                fill=APRON)
    # scalloped lace hem (follows the flared back edge)
    for i in range(6):
        t = (i + 0.5) / 6.0
        x = hip_x - 15.0 + 21.0 * t + hair_sway * 0.3
        cv.ell(x, hem_y + 0.8, 2.1, 1.6, fill=LACE)
    cv.line([(hip_x - 14.0, hem_y - 1.0), (hip_x + 6.0, hem_y - 1.0)],
            LACE_SHADE, width=0.7)
    cv.line([(hip_x - 12.0, hip_y + 8.0), (hip_x + 2.0, hip_y + 8.0)],
            (200, 172, 116, 150), width=0.45)

    # torso (leaning into the run)
    m = cv.mask()
    md = cv.md(m)
    md.polygon([(cv._p(head_x - 7.2), cv._p(neck_y - 1.0)),
                (cv._p(head_x + 6.0), cv._p(neck_y - 0.2)),
                (cv._p(hip_x + 7.6), cv._p(hip_y + 1.0)),
                (cv._p(hip_x - 7.4), cv._p(hip_y + 1.0))], fill=255)
    cv.paint(m, [(0.0, DRESS_DARK), (0.55, DRESS_MID),
                 (1.0, DRESS_LIGHT)], neck_y - 2, hip_y + 2)
    # neck
    cv.rect(head_x - 2.0, neck_y - 3.2, head_x + 2.0, neck_y + 1.2,
            fill=SKIN)
    # white collar + blue bow
    cv.ell(head_x - 0.8, neck_y - 1.2, 7.6, 2.2, fill=LACE)
    cv.poly([(head_x - 0.6, neck_y + 0.2), (head_x - 3.8, neck_y - 1.6),
             (head_x - 3.8, neck_y + 2.0)], fill=RIBBON,
            outline=C_OUTLINE, width=0.3)
    cv.ell(head_x - 1.0, neck_y + 0.2, 0.85, 0.85, fill=GOLD)
    # apron bib
    cv.poly([(head_x - 4.0, neck_y + 1.0), (head_x + 2.6, neck_y + 1.4),
             (hip_x + 2.4, hip_y - 1.0), (hip_x - 3.6, hip_y - 1.0)],
            fill=APRON)

    # arms swinging opposite the legs
    arm = math.sin(ph + math.pi)
    # back arm
    cv.line([(head_x - 4.0, neck_y + 3.0),
             (head_x - 9.0 - arm * 2.4, neck_y + 8.5 + arm * 2.0)],
            (52, 70, 134, 255), width=3.0)
    cv.ell(head_x - 9.8 - arm * 2.4, neck_y + 9.2 + arm * 2.1, 1.75, 1.75,
           fill=SKIN, outline=C_OUTLINE_SOFT, width=0.3)
    # front arm
    cv.line([(head_x + 2.6, neck_y + 2.6),
             (head_x + 8.0 + arm * 2.2, neck_y + 7.0 - arm * 2.6)],
            DRESS_LIGHT, width=3.0)
    cv.ell(head_x + 8.8 + arm * 2.2, neck_y + 6.4 - arm * 2.7, 1.8, 1.8,
           fill=SKIN, outline=C_OUTLINE_SOFT, width=0.3)
    cv.ell(head_x + 6.0 + arm * 1.6, neck_y + 4.4 - arm * 1.8, 1.6, 1.6,
           fill=LACE, outline=C_OUTLINE_SOFT, width=0.3)

    _side_head(cv, head_x + 0.6, head_y, hair_sway=hair_sway,
               fin_flap=fin_flap)
    return cv.finish()


def draw_chibi_frame(index):
    if index < 6:
        return draw_run(index)
    if index == 6:
        return draw_fallen()
    return draw_idle()



# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--stage", default="all",
                    choices=["all", "icon", "banner", "chibi"])
    ap.add_argument("--ref", default=None, help="path to the three-view art")
    args = ap.parse_args(argv)

    os.makedirs(CACHE_ART, exist_ok=True)
    ref = load_reference(args.ref)
    print(f"reference: {ref.size}")

    if args.stage in ("all", "icon"):
        make_icon(ref)
    if args.stage in ("all", "banner"):
        make_banner(ref)
    if args.stage in ("all", "chibi"):
        make_chibi_sheet(ref)
    return 0


if __name__ == "__main__":
    sys.exit(main())
