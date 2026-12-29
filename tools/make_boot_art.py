#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_boot_art.py - v1.7 BookShelf 3DS boot-intro art pipeline.

Everything is generated locally from the current DSH wallpaper video
(deepseek-cyberpunk-intro.mp4: 3840x2160 / 120 fps / 7.05 s) - no network.

Deliverables
------------
  gfx/boot_eye_closed.png   400x240 rgb565  top screen "eye still closed"
  gfx/boot_eye_half.png     400x240 rgb565  top screen "eye half open" (green iris)
  gfx/boot_eye_open.png     400x240 rgb565  top screen "eye open"
  gfx/boot_eye_closed.t3s   one .t3s per big texture (POT 512x256 each, no
  gfx/boot_eye_half.t3s     atlas holes; the module loads boot_*_t3x separately)
  gfx/boot_eye_open.t3s
  gfx/boot_poster.png       320x240 rgb565  bottom screen wallpaper poster:
                            DeepSeek wordmark (cut from the video) +
                            "欢迎来到专业工作模式" + "PROFESSIONAL WORK MODE"
                            + cyberpunk decorations; the bottom 36 px stay dark
                            for the status line that bootIntroDrawPoster()
                            renders with textdraw.
  gfx/boot_poster.t3s

  cache\\v17\\art\\boot_intro_mock.png
        preview: eye sequence + DS top/bottom composite + scan-stage mock
        (scan background + progress bar + running chibi + poster status line)

The video frames are only extracted once into
cache\\v17\\art\\boot_src\\ (ffmpeg is part of the local
wallpaper-engine installation).
"""
from __future__ import annotations

import argparse
import math
import os
import random
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS_DIR)
GFX_DIR = os.path.join(ROOT, "gfx")
# all temp/preview files go to the F: cache (docs/V17-PLAN.md 0); overridable
# for other machines with BOOKSHELF_ART_CACHE.
CACHE_ART = os.environ.get("BOOKSHELF_ART_CACHE",
                           r"cache\v17\art")
SRC_DIR = os.path.join(CACHE_ART, "boot_src")
MOCK_OUT = os.path.join(CACHE_ART, "boot_intro_mock.png")

# local wallpaper source; override with BOOKSHELF_FFMPEG / BOOKSHELF_WALLPAPER
FFMPEG = os.environ.get(
    "BOOKSHELF_FFMPEG",
    os.path.expandvars(r"%USERPROFILE%\.dsh-wallpaper-engine\ffmpeg\ffmpeg.exe"))
VIDEO = os.environ.get(
    "BOOKSHELF_WALLPAPER",
    r"D:\path\to\deepseek-cyberpunk-intro.mp4")

CJK_FONTS = [
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simhei.ttf",
]

TOP_W, TOP_H = 400, 240
BOT_W, BOT_H = 320, 240

# video timestamps (seconds) used as source frames
T_CLOSED = 2.20      # top: eye closed, cyan wireframe overlay on the cheek
T_HALF = 3.00        # top: eye half open (green iris sliver)
T_OPEN = 3.90        # top: eye fully open / poster eye
T_WORDMARK = 6.00    # poster: "DeepSeek" wordmark layout

# top-screen eye crop in the 3840x2160 frame (5:3 -> 400x240, no video UI text)
EYE_CROP = (2440, 800, 3610, 1502)
# poster eye strip (portrait, open eye + cheek)
POST_EYE_CROP = (3050, 640, 3510, 1560)
# DeepSeek wordmark block (white italic mark + sparkle on dark background)
WORDMARK_CROP = (280, 750, 1940, 1120)

STATUS_H = 36                 # bottom status strip reserved for textdraw


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------
def _ensure_dirs():
    for d in (CACHE_ART, SRC_DIR, GFX_DIR):
        os.makedirs(d, exist_ok=True)


def _font(size, bold=True):
    for p in CJK_FONTS:
        if os.path.isfile(p):
            try:
                return ImageFont.truetype(p, size)
            except OSError:
                continue
    return ImageFont.load_default()


def frame_path(tag: str, t: float) -> str:
    return os.path.join(SRC_DIR, f"full_{tag}.png")


def extract_frames(force: bool = False):
    """Pull the full-res key frames out of the wallpaper video once."""
    jobs = {
        "closed": T_CLOSED,
        "half": T_HALF,
        "open": T_OPEN,
        "wordmark": T_WORDMARK,
    }
    for tag, t in jobs.items():
        out = frame_path(tag, t)
        if os.path.isfile(out) and not force:
            continue
        if not os.path.isfile(FFMPEG):
            raise SystemExit(f"ffmpeg not found: {FFMPEG}")
        if not os.path.isfile(VIDEO):
            raise SystemExit(f"wallpaper video not found: {VIDEO}")
        cmd = [FFMPEG, "-hide_banner", "-loglevel", "error", "-y",
               "-ss", f"{t:.2f}", "-i", VIDEO, "-frames:v", "1", out]
        print(f"  ffmpeg {t:.2f}s -> {os.path.basename(out)}")
        subprocess.run(cmd, check=True)


def load_frame(tag: str) -> Image.Image:
    return Image.open(frame_path(tag, 0)).convert("RGB")


# ---------------------------------------------------------------------------
# grade helpers
# ---------------------------------------------------------------------------
def _bloom(im: Image.Image, thresh=150, radius=7.0, strength=0.30):
    """Soft additive bloom on the bright parts (iris/lashes glow)."""
    a = np.asarray(im).astype(np.float32)
    lum = a.max(axis=2)
    mask = np.clip((lum - thresh) / max(1.0, 255.0 - thresh), 0.0, 1.0)
    bright = (a * mask[..., None]).astype(np.uint8)
    bright = np.asarray(
        Image.fromarray(bright).filter(ImageFilter.GaussianBlur(radius))
    ).astype(np.float32)
    out = a + bright * strength
    return Image.fromarray(np.clip(out, 0, 255).astype(np.uint8))


def _vignette(im: Image.Image, strength=0.42, power=2.2):
    w, h = im.size
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    nx = (xx - (w - 1) * 0.5) / (w * 0.5)
    ny = (yy - (h - 1) * 0.5) / (h * 0.5)
    r = np.sqrt(nx * nx + ny * ny) / math.sqrt(2.0)
    m = 1.0 - strength * (r ** power)
    a = np.asarray(im).astype(np.float32) * m[..., None]
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))


def _cool_grade(im: Image.Image, warm=0.0, contrast=1.05):
    a = np.asarray(im).astype(np.float32)
    a[..., 2] *= 1.04 + warm * 0.02
    a[..., 0] *= 0.97 - warm * 0.02
    a = (a - 128.0) * contrast + 128.0
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))


# ---------------------------------------------------------------------------
# top-screen eye frames
# ---------------------------------------------------------------------------
def make_eye(tag: str, out_name: str) -> Image.Image:
    im = load_frame(tag).crop(EYE_CROP).resize((TOP_W, TOP_H), Image.LANCZOS)
    im = _cool_grade(im, contrast=1.06)
    im = _bloom(im, thresh=145, radius=6.5, strength=0.34)
    im = _vignette(im, strength=0.40, power=2.1)
    # a touch darker at the very top/bottom so overlay text stays readable
    a = np.asarray(im).astype(np.float32)
    fade = np.ones((TOP_H, 1), np.float32)
    for y in range(26):
        fade[y, 0] = 0.80 + 0.20 * y / 26.0
        fade[TOP_H - 1 - y, 0] = 0.80 + 0.20 * y / 26.0
    a *= fade[..., None]
    im = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
    path = os.path.join(GFX_DIR, out_name)
    im.save(path)
    print(f"  {out_name}  {im.size[0]}x{im.size[1]} "
          f"({os.path.getsize(path):,d} B)")
    return im


def make_eyes():
    closed = make_eye("closed", "boot_eye_closed.png")
    half = make_eye("half", "boot_eye_half.png")
    open_ = make_eye("open", "boot_eye_open.png")
    for name in ("boot_eye_closed", "boot_eye_half", "boot_eye_open"):
        write_t3s(name, [f"{name}.png"], rgb565=True)
    return closed, half, open_


# ---------------------------------------------------------------------------
# bottom-screen poster
# ---------------------------------------------------------------------------
def _screen_blend(bg: Image.Image, fg: Image.Image, pos, mask_alpha=None):
    """Additive/screen blend a dark-background crop onto the poster."""
    out = bg.convert("RGB")
    x0, y0 = pos
    reg = out.crop((x0, y0, x0 + fg.width, y0 + fg.height))
    a = np.asarray(reg).astype(np.float32)
    b = np.asarray(fg.convert("RGB")).astype(np.float32)
    if mask_alpha is not None:
        ma = np.asarray(mask_alpha).astype(np.float32)[..., None] / 255.0
        b = b * ma
    res = 255.0 - (255.0 - a) * (255.0 - b) / 255.0
    out.paste(Image.fromarray(np.clip(res, 0, 255).astype(np.uint8)), (x0, y0))
    return out


def _letterspace_text(draw, text, cx, y, font, fill, spacing):
    widths = [draw.textlength(ch, font=font) for ch in text]
    total = sum(widths) + spacing * (len(text) - 1)
    x = cx - total * 0.5
    for ch, w in zip(text, widths):
        draw.text((x, y), ch, font=font, fill=fill)
        x += w + spacing


def make_poster() -> Image.Image:
    W, H = BOT_W, BOT_H
    # --- background: deep cyberpunk gradient + glow + grid -----------------
    grad = Image.new("RGB", (1, H))
    p = grad.load()
    for y in range(H):
        t = y / (H - 1)
        p[0, y] = (int(4 + 5 * t), int(8 + 9 * t), int(15 + 17 * t))
    bg = grad.resize((W, H), Image.BILINEAR).convert("RGBA")

    glow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.ellipse([-70, 20, 250, 230], fill=(22, 96, 132, 120))
    gd.ellipse([-30, 130, 180, 280], fill=(16, 58, 96, 90))
    glow = glow.filter(ImageFilter.GaussianBlur(26))
    bg = Image.alpha_composite(bg, glow)

    d = ImageDraw.Draw(bg)
    # faint perspective grid
    for gx in range(0, W + 1, 32):
        d.line([(gx, 0), (gx, H)], fill=(20, 40, 58, 60), width=1)
    for gy in range(0, H + 1, 32):
        d.line([(0, gy), (W, gy)], fill=(16, 32, 50, 55), width=1)
    # scan-line texture
    for sy in range(0, H, 3):
        d.line([(0, sy), (W, sy)], fill=(0, 0, 0, 30), width=1)
    # particles
    rnd = random.Random(0xB00C)
    for _ in range(46):
        px = rnd.randrange(4, W - 4)
        py = rnd.randrange(4, H - STATUS_H - 6)
        r = rnd.choice((1, 1, 1, 2))
        alpha = rnd.randrange(18, 80)
        d.ellipse([px - r, py - r, px + r, py + r],
                  fill=(90, 170, 210, alpha))
    # corner brackets (cyberpunk HUD)
    br = (86, 176, 208, 200)
    for (bx, by, sx, sy) in ((8, 8, 1, 1), (W - 8, 8, -1, 1),
                             (8, H - STATUS_H - 6, 1, -1),
                             (W - 8, H - STATUS_H - 6, -1, -1)):
        d.line([(bx, by), (bx + sx * 22, by)], fill=br, width=1)
        d.line([(bx, by), (bx, by + sy * 14)], fill=br, width=1)

    # --- right-hand portrait eye (open frame), blended into the dark ------
    eye = load_frame("open").crop(POST_EYE_CROP)
    ew, eh = 116, H
    eye = eye.resize((ew, eh), Image.LANCZOS)
    eye = _cool_grade(eye, contrast=1.02)
    eye = _bloom(eye, thresh=150, radius=5.0, strength=0.25)
    a = np.asarray(eye).astype(np.float32)
    # fade the left edge of the strip into the poster background
    gradx = np.linspace(0.0, 1.0, ew, dtype=np.float32) ** 0.65
    a *= gradx[None, :, None] * 0.88
    eye = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
    bg.paste(eye, (W - ew, 0))
    # darken the very right edge a bit
    edge = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    ed = ImageDraw.Draw(edge)
    for x in range(24):
        ed.line([(W - 1 - x, 0), (W - 1 - x, H)],
                fill=(2, 5, 10, int(150 * (1 - x / 24.0))), width=1)
    bg = Image.alpha_composite(bg, edge)
    d = ImageDraw.Draw(bg)

    # --- DeepSeek wordmark: cut from the video, screen-blended ------------
    wm = load_frame("wordmark").crop(WORDMARK_CROP)
    wm_w = 182
    wm_h = int(round(wm.height * wm_w / wm.width))
    wm = wm.resize((wm_w, wm_h), Image.LANCZOS)
    # only keep the bright logo pixels (drop the video background)
    wa = np.asarray(wm).astype(np.float32)
    wl = wa.max(axis=2)
    alpha_mask = np.clip((wl - 18.0) / 120.0, 0.0, 1.0) * 255.0
    mask_img = Image.fromarray(alpha_mask.astype(np.uint8), "L")
    bg = _screen_blend(bg, wm, (16, 40), mask_img).convert("RGBA")
    d = ImageDraw.Draw(bg)

    # --- typeset text block -----------------------------------------------
    cn = "欢迎来到专业工作模式"
    d.text((18, 12), "DEEPSEEK  ·  BOOKSHELF 3DS",
           font=_font(9), fill=(120, 190, 214, 220))

    # Chinese line: render at 4x then downscale for smooth small text
    SS = 4
    f_cn = _font(15 * SS, True)
    probe = Image.new("L", (1, 1))
    pd = ImageDraw.Draw(probe)
    tw = int(pd.textlength(cn, font=f_cn))
    th = int(15 * SS * 1.35)
    txt = Image.new("RGBA", (tw + 8, th), (0, 0, 0, 0))
    td = ImageDraw.Draw(txt)
    td.text((4, 0), cn, font=f_cn, fill=(228, 241, 249, 255))
    txt = txt.resize((txt.width // SS, txt.height // SS), Image.LANCZOS)
    cn_x = 16 + (196 - txt.width) // 2
    bg.alpha_composite(txt, (max(8, cn_x), 92))
    d = ImageDraw.Draw(bg)
    d.text((18, 8), "", font=_font(8))
    _letterspace_text(d, "PROFESSIONAL WORK MODE", 112, 114, _font(8),
                      (156, 212, 234, 235), 1.4)
    # decorative dotted rules flanking the Chinese line
    for side in (-1, 1):
        bx = 16 if side < 0 else 220
        for k in range(6):
            d.ellipse([bx + k * 6, 100, bx + k * 6 + 2, 102],
                      fill=(96, 190, 214, 190))
    # tiny cyan accent line under the wordmark
    d.line([(18, 88), (212, 88)], fill=(84, 186, 220, 120), width=1)
    d.text((18, 134), "· 轻书架  BookShelf 3DS  ·",
           font=_font(9), fill=(128, 176, 198, 210))
    # right top small label (mirrors the wallpaper HUD)
    d.text((W - 58, 12), "DEEPSEEK\nV1.7",
           font=_font(8), fill=(150, 196, 214, 200), spacing=2)

    # HUD divider between the text block and the portrait strip
    d.line([(203, 10), (203, H - STATUS_H - 8)], fill=(60, 130, 160, 120),
           width=1)
    for yy in range(14, H - STATUS_H - 10, 24):
        d.line([(202, yy), (204, yy)], fill=(96, 190, 214, 200), width=1)

    # --- bottom status strip (reserved for bootIntroDrawPoster(status)) ---
    d.rectangle([0, H - STATUS_H, W - 1, H - 1], fill=(4, 8, 16, 255))
    d.line([(0, H - STATUS_H), (W, H - STATUS_H)],
           fill=(70, 150, 180, 255), width=1)
    d.rectangle([0, H - STATUS_H + 1, 2, H - 1], fill=(88, 196, 226, 255))

    im = bg.convert("RGB")
    path = os.path.join(GFX_DIR, "boot_poster.png")
    im.save(path)
    print(f"  boot_poster.png  {W}x{H} ({os.path.getsize(path):,d} B)")
    write_t3s("boot_poster", ["boot_poster.png"], rgb565=True)
    return im


# ---------------------------------------------------------------------------
# .t3s sheet lists (one sprite sheet per big texture: no POT atlas holes)
# ---------------------------------------------------------------------------
def write_t3s(stem: str, images, rgb565=True):
    lines = ["--atlas"]
    if rgb565:
        lines.append("-f rgb565")
    lines.extend(images)
    path = os.path.join(GFX_DIR, stem + ".t3s")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print(f"  {stem}.t3s -> {', '.join(images)}")


# ---------------------------------------------------------------------------
# preview mock (top/bottom composite + scan stage)
# ---------------------------------------------------------------------------
def _chibi_frame(i):
    p = os.path.join(GFX_DIR, f"chibi_{i}.png")
    if not os.path.isfile(p):
        return None
    return Image.open(p).convert("RGBA")


def _draw_scan_mock(top: Image.Image, poster: Image.Image,
                    chibi: Image.Image) -> Image.Image:
    """Imitate what app.c draws during the SD-scan stage."""
    im = top.copy()
    ov = Image.new("RGBA", im.size, (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    od.rectangle([0, 0, 400, 240], fill=(5, 9, 18, 216))
    for x in range(0, 400, 3):
        od.line([(x, 0), (x, 240)], fill=(0, 0, 0, 26), width=1)
    im = Image.alpha_composite(im.convert("RGBA"), ov)
    d = ImageDraw.Draw(im)
    # title + progress
    d.text((18, 12), "轻书架", font=_font(20, True), fill=(226, 238, 248))
    d.text((100, 18), "BOOKSHELF 3DS v1.7", font=_font(9),
           fill=(120, 176, 198))
    d.line([(18, 40), (382, 40)], fill=(70, 150, 180, 160), width=1)
    d.text((18, 52), "正在扫描 SD 卡…", font=_font(14, True),
           fill=(198, 226, 240))
    # progress bar
    bx, by, bw = 40, 222, 320
    d.rectangle([bx, by, bx + bw, by + 6], fill=(30, 48, 66, 255))
    d.rectangle([bx, by, bx + int(bw * 0.62), by + 6], fill=(96, 206, 230, 255))
    d.text((bx, by - 18), "62%", font=_font(11, True), fill=(150, 206, 226))
    # ground line + chibi running at the progress head
    d.line([(30, 216), (370, 216)], fill=(50, 92, 116, 220), width=1)
    cx = 60 + int(280 * 0.62)
    if chibi is not None:
        im.alpha_composite(chibi, (cx - chibi.width // 2, 216 - chibi.height))
    return im


def make_mock(closed, half, open_, poster):
    chibi = _chibi_frame(0)
    S = 1.0
    pad = 16
    label_h = 20
    eye_w, eye_h = TOP_W, TOP_H
    scan = _draw_scan_mock(open_, poster, chibi)

    # layout: three eye frames stacked left; composite column middle; poster
    # centre; scan composite right
    eye_col_w = eye_w + pad
    comp_w = TOP_W + pad
    post_w = BOT_W + pad
    scan_w = TOP_W + pad
    W = pad + eye_col_w + comp_w + post_w + scan_w + pad
    H = 40 + 3 * (eye_h + label_h + pad) + pad

    sheet = Image.new("RGB", (W, H), (12, 14, 20))
    d = ImageDraw.Draw(sheet)
    d.text((pad, 10), "BookShelf 3DS v1.7 boot intro - top eye frames / DS "
                      "composite / bottom poster / scan-stage mock",
           font=_font(15, True), fill=(220, 236, 244))

    x0 = pad
    y0 = 40
    for i, (img, lab) in enumerate(((closed, "boot_eye_closed  闭眼 0.7s"),
                                    (half, "boot_eye_half  半睁 0.25s"),
                                    (open_, "boot_eye_open  睁眼 0.9s"))):
        y = y0 + i * (eye_h + label_h + pad)
        sheet.paste(img, (x0, y))
        d.text((x0 + 2, y + eye_h + 2), lab, font=_font(11),
               fill=(150, 190, 210))

    # DS composite: top eye open (400x240) + bottom poster (320x240)
    xc = x0 + eye_col_w
    yc = y0
    sheet.paste(open_, (xc, yc))
    d.text((xc + 2, yc + eye_h + 2), "上屏 · 睁眼（开场）",
           font=_font(11), fill=(150, 190, 210))
    yb = yc + eye_h + label_h + pad - 60
    sheet.paste(poster, (xc + 40, yb))
    d.text((xc + 42, yb + BOT_H + 2), "下屏 · 壁纸海报（常驻）",
           font=_font(11), fill=(150, 190, 210))

    # poster alone, actual pixels
    xp = xc + comp_w
    sheet.paste(poster, (xp, y0))
    d.text((xp + 2, y0 + BOT_H + 2), "boot_poster.png 320x240（1:1）",
           font=_font(11), fill=(150, 190, 210))
    # poster + status line variant
    ps = poster.copy()
    pd = ImageDraw.Draw(ps)
    pd.text((10, BOT_H - STATUS_H + 10), "正在扫描 SD 卡…  ·  62%",
            font=_font(12, True), fill=(198, 226, 240))
    sheet.paste(ps, (xp, y0 + BOT_H + 44))
    d.text((xp + 2, y0 + 2 * BOT_H + 46),
           "海报 + status 行（textdraw 由 bootIntroDrawPoster 绘制）",
           font=_font(11), fill=(150, 190, 210))

    # scan-stage composite
    xs = xp + post_w
    sheet.paste(scan, (xs, y0))
    d.text((xs + 2, y0 + eye_h + 2), "扫描阶段 mock：扫描背景 + 进度条 + 小女仆",
           font=_font(11), fill=(150, 190, 210))
    ys = y0 + eye_h + label_h + pad
    sheet.paste(poster, (xs + 40, ys))
    d.text((xs + 42, ys + BOT_H + 2), "扫描阶段 下屏：海报 + status 行",
           font=_font(11), fill=(150, 190, 210))

    sheet.save(MOCK_OUT)
    print(f"mock -> {MOCK_OUT} {sheet.size}")


# ---------------------------------------------------------------------------
# animated preview of the actual bootIntroPlay() timeline (same math as C)
# ---------------------------------------------------------------------------
TM_FADEIN, TM_CLOSED, TM_HALF, TM_OPEN, TM_FADEOUT = 320.0, 700.0, 250.0, 900.0, 300.0
TM_XFADE = 140.0
TM_MIDOPEN = TM_FADEIN + TM_CLOSED + TM_HALF
TM_TOTAL = TM_MIDOPEN + TM_OPEN + TM_FADEOUT
ANIM_OUT = os.path.join(CACHE_ART, "boot_intro_preview.gif")
KEYS_OUT = os.path.join(CACHE_ART, "boot_intro_keys.png")


def _smooth(t):
    t = max(0.0, min(1.0, t))
    return t * t * (3.0 - 2.0 * t)


def _alphas(t):
    if t < TM_FADEIN:
        return _smooth(t / TM_FADEIN), 0.0, 0.0
    if t < TM_FADEIN + TM_CLOSED:
        return 1.0, 0.0, 0.0
    if t < TM_MIDOPEN:
        k = _smooth((t - TM_FADEIN - TM_CLOSED) / TM_HALF)
        return 1.0 - k, k, 0.0
    if t < TM_MIDOPEN + TM_XFADE:
        k = _smooth((t - TM_MIDOPEN) / TM_XFADE)
        return 0.0, 1.0 - k, k
    return 0.0, 0.0, 1.0


def _frame_ds(frames, poster, t) -> Image.Image:
    """One 400x480 DS-like frame (top eye animation + bottom poster)."""
    closed, half, open_ = frames
    W, H = TOP_W, TOP_H
    prog = max(0.0, min(1.0, t / TM_TOTAL))
    zoom = 1.0 + 0.045 * prog
    dy = -1.8 * prog

    canvas = Image.new("RGB", (W, H), (2, 5, 11))
    a_closed, a_half, a_open = _alphas(t)
    for img, a, z in ((closed, a_closed, zoom), (half, a_half, zoom * 1.006),
                      (open_, a_open, zoom * 1.012)):
        if a <= 0.001:
            continue
        w, h = int(W * z), int(H * z)
        scaled = img.resize((w, h), Image.BILINEAR)
        layer = Image.new("RGB", (W, H), (2, 5, 11))
        layer.paste(scaled, ((W - w) // 2, (H - h) // 2 + int(dy)))
        canvas = layer if a >= 0.999 else Image.blend(canvas, layer, a)

    ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for y in range(0, H, 3):
        od.line([(0, y), (W, y)], fill=(0, 0, 0, 26))
    for y in range(26):
        od.line([(0, y), (W, y)], fill=(0, 0, 0, 96))
        od.line([(0, H - 1 - y), (W, H - 1 - y)], fill=(0, 0, 0, 96))
    od.rectangle([0, 0, 15, H - 1], fill=(0, 0, 0, 70))
    od.rectangle([W - 16, 0, W - 1, H - 1], fill=(0, 0, 0, 70))
    canvas = Image.alpha_composite(canvas.convert("RGBA"), ov).convert("RGB")

    brand = 0.0
    if t > TM_MIDOPEN + TM_XFADE * 0.5:
        brand = _smooth((t - (TM_MIDOPEN + TM_XFADE * 0.5)) / 420.0)
    if brand > 0.01:
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        od.text((20, 8), "DeepSeek", font=_font(20, True),
                fill=(236, 246, 252, int(255 * brand)))
        od.text((22, 36), "轻书架 BookShelf 3DS", font=_font(11, True),
                fill=(150, 208, 230, int(210 * brand)))
        oy = int(30 + 176 * brand)
        od.rectangle([0, oy, W, oy], fill=(120, 210, 240, int(70 * brand)))
        canvas = Image.alpha_composite(canvas.convert("RGBA"), ov).convert("RGB")

    fade_start = TM_TOTAL - TM_FADEOUT
    if t > fade_start:
        k = _smooth((t - fade_start) / TM_FADEOUT)
        canvas = Image.blend(canvas, Image.new("RGB", (W, H), (3, 6, 13)), k)

    ds = Image.new("RGB", (W, H + 6 + BOT_H), (8, 8, 12))
    ds.paste(canvas, (0, 0))
    ds.paste(poster, ((W - BOT_W) // 2, H + 6))
    return ds


def make_anim_preview(frames, poster):
    times = [i * 50.0 for i in range(int(TM_TOTAL / 50.0) + 1)]
    gif = [_frame_ds(frames, poster, t) for t in times]
    gif[0].save(ANIM_OUT, save_all=True, append_images=gif[1:],
                duration=50, loop=0)
    print(f"anim -> {ANIM_OUT} {gif[0].size} ({len(gif)} frames)")

    keys = [0.15, 0.55, 0.95, 1.15, 1.45, 1.85, 2.20, 2.42]
    tiles = [_frame_ds(frames, poster, t * 1000.0) for t in keys]
    tw, th = tiles[0].size
    sc = 0.62
    tw, th = int(tw * sc), int(th * sc)
    cols = 4
    rows = (len(tiles) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * (tw + 10) + 10,
                              rows * (th + 26) + 40), (12, 14, 20))
    d = ImageDraw.Draw(sheet)
    d.text((10, 10), "bootIntroPlay() timeline preview - top eye animation + "
                     "bottom poster (0.15s .. 2.42s)",
           font=_font(13, True), fill=(220, 236, 244))
    for i, (t, tile) in enumerate(zip(keys, tiles)):
        x = 10 + (i % cols) * (tw + 10)
        y = 40 + (i // cols) * (th + 26)
        sheet.paste(tile.resize((tw, th), Image.LANCZOS), (x, y))
        d.text((x + 2, y + th + 3), f"t={t:.2f}s", font=_font(10),
               fill=(150, 190, 210))
    sheet.save(KEYS_OUT)
    print(f"keys -> {KEYS_OUT} {sheet.size}")


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--stage", default="all",
                    choices=["all", "eyes", "poster", "mock", "anim"])
    ap.add_argument("--force-frames", action="store_true")
    args = ap.parse_args(argv)

    _ensure_dirs()
    if args.stage in ("all", "eyes", "poster"):
        extract_frames(args.force_frames)

    if args.stage in ("all", "eyes"):
        closed, half, open_ = make_eyes()
    if args.stage in ("all", "poster"):
        poster = make_poster()
    if args.stage in ("all", "mock", "anim") and args.stage != "all":
        closed = Image.open(os.path.join(GFX_DIR,
                                         "boot_eye_closed.png")).convert("RGB")
        half = Image.open(os.path.join(GFX_DIR,
                                       "boot_eye_half.png")).convert("RGB")
        open_ = Image.open(os.path.join(GFX_DIR,
                                        "boot_eye_open.png")).convert("RGB")
        poster = Image.open(os.path.join(GFX_DIR,
                                         "boot_poster.png")).convert("RGB")
    if args.stage in ("all", "mock"):
        make_mock(closed, half, open_, poster)
    if args.stage in ("all", "anim"):
        make_anim_preview((closed, half, open_), poster)
    return 0


if __name__ == "__main__":
    sys.exit(main())
