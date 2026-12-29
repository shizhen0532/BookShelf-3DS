#!/usr/bin/env python3
"""Build the 3DS homebrew banner (.bnr) for BookShelf 3DS / 轻书架.

bannertool 1.2.3 (`makebanner`) needs BOTH a 256x128 PNG image and a WAV audio
file.  This script can generate a decent placeholder image + a short pleasant
2-note chime when no inputs are supplied, so the whole pipeline is reproducible
from a clean checkout:

    python .\\tools\\make_banner.py
    # -> .\\build-assets\\banner.png   (256x128 RGB)
    # -> .\\build-assets\\banner.wav   (22050 Hz 16-bit mono)
    # -> .\\build-assets\\banner.bnr   (CBMD banner)

Explicit inputs (e.g. final art from the Lead):

    python tools/make_banner.py --png art\\banner.png --wav art\\chime.wav \
        --out build-assets\\banner.bnr

The output banner always starts with the ASCII magic "CBMD" (banner header);
this script validates that magic and the file size.
"""
import argparse
import math
import os
import struct
import subprocess
import sys
import wave

DEFAULT_OUT = r".\build-assets\banner.bnr"
DEFAULT_BANNERTOOL = r".\tools-cia\bin\bannertool.exe"

# Font candidates for the placeholder art (first existing wins).  CJK-capable
# fonts are preferred so "轻书架" renders; PIL's built-in font is the fallback.
FONT_CANDIDATES = [
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simhei.ttf",
    r"C:\Windows\Fonts\simsun.ttc",
    r"C:\Windows\Fonts\arialbd.ttf",
    r"C:\Windows\Fonts\arial.ttf",
]


def find_font(size):
    for path in FONT_CANDIDATES:
        if os.path.isfile(path):
            try:
                from PIL import ImageFont
                return ImageFont.truetype(path, size), True
            except Exception:
                continue
    from PIL import ImageFont
    try:
        return ImageFont.load_default(size=size), False
    except TypeError:  # very old Pillow
        return ImageFont.load_default(), False


def _rounded(draw, box, radius, fill, outline=None, width=1):
    draw.rounded_rectangle(box, radius=radius, fill=fill, outline=outline, width=width)


def generate_banner_png(path, w=256, h=128):
    """Draw a warm wood-tone bookshelf placeholder banner, exactly 256x128."""
    from PIL import Image, ImageDraw, ImageFilter

    S = 4  # supersample then downscale -> clean anti-aliased edges
    W, H = w * S, h * S
    img = Image.new("RGB", (W, H), (46, 28, 18))
    d = ImageDraw.Draw(img)

    # warm wood vertical gradient
    for y in range(H):
        t = y / (H - 1)
        r = int(74 + 60 * t)
        g = int(44 + 34 * t)
        b = int(24 + 20 * t)
        d.line([(0, y), (W, y)], fill=(r, g, b))

    # subtle wood grain
    import random
    rnd = random.Random(20251109)
    for _ in range(90):
        y = rnd.randrange(H)
        x0 = rnd.randrange(-W // 3, W)
        ln = rnd.randrange(W // 6, W // 2)
        shade = rnd.randrange(-12, 13)
        col = (max(0, min(255, 74 + shade)), max(0, min(255, 44 + shade)),
               max(0, min(255, 24 + shade)))
        d.line([(x0, y), (x0 + ln, y + rnd.choice((-1, 0, 0, 1)))], fill=col, width=S // 2)

    # shelf boards
    board_col = (92, 58, 33)
    board_hi = (126, 82, 48)
    shelf_ys = [int(H * 0.47), int(H * 0.80)]
    for y in shelf_ys:
        d.rectangle([0, y, W, y + 6 * S], fill=board_col)
        d.rectangle([0, y, W, y + S], fill=board_hi)

    # book spines on both shelves
    spine_palette = [
        (196, 74, 58), (212, 158, 62), (94, 142, 96), (74, 118, 168),
        (154, 96, 148), (222, 118, 66), (120, 168, 158), (182, 92, 92),
        (198, 178, 120), (108, 128, 190),
    ]
    rnd = random.Random(7)
    for shelf_top in shelf_ys:
        x = int(W * 0.045)
        book_h_max = shelf_top - int(H * 0.05)
        while x < W - 6 * S:
            bw = rnd.randrange(5 * S, 12 * S)
            bh = rnd.randrange(int(H * 0.16), max(int(H * 0.18), book_h_max - int(H * 0.02)))
            col = rnd.choice(spine_palette)
            y0 = shelf_top - bh
            d.rounded_rectangle([x, y0, x + bw, shelf_top], radius=2 * S, fill=col)
            # spine highlight + bands
            d.rectangle([x + S, y0 + 3 * S, x + 2 * S, shelf_top - 3 * S],
                        fill=tuple(min(255, c + 28) for c in col))
            for by in (y0 + bh // 4, y0 + bh // 2, y0 + 3 * bh // 4):
                d.rectangle([x + S, by, x + bw - S, by + S], fill=(238, 224, 190))
            x += bw + rnd.randrange(1 * S, 3 * S)

    # top-left "app" badge: dark plate with a mini open book
    plate = [int(W * 0.035), int(H * 0.055), int(W * 0.31), int(H * 0.34)]
    _rounded(d, plate, 10 * S, (28, 20, 14, 255), outline=(228, 190, 120), width=2 * S)
    bx0, by0, bx1, by1 = plate[0] + 8 * S, plate[1] + 8 * S, plate[2] - 8 * S, plate[3] - 8 * S
    mid = (bx0 + bx1) // 2
    d.polygon([(bx0, by0 + 4 * S), (mid, by0 + 9 * S), (mid, by1), (bx0, by1 - 4 * S)],
              fill=(240, 228, 200))
    d.polygon([(bx1, by0 + 4 * S), (mid, by0 + 9 * S), (mid, by1), (bx1, by1 - 4 * S)],
              fill=(214, 198, 168))
    d.line([(mid, by0 + 9 * S), (mid, by1)], fill=(150, 120, 84), width=S)

    # title text
    font_cjk, has_cjk = find_font(30 * S)
    font_small, _ = find_font(11 * S)
    title = "轻书架" if has_cjk else "BookShelf"
    tx = int(W * 0.38)
    ty = int(H * 0.12)
    # soft shadow then cream text
    d.text((tx + 2 * S, ty + 2 * S), title, font=font_cjk, fill=(20, 12, 6))
    d.text((tx, ty), title, font=font_cjk, fill=(248, 230, 190))
    sub = "BOOKSHELF 3DS"
    d.text((tx + 2 * S, ty + 40 * S), sub, font=font_small, fill=(20, 12, 6))
    d.text((tx, ty + 38 * S), sub, font=font_small, fill=(226, 182, 116))
    tag = "E-BOOK READER"
    d.text((tx + 2 * S, ty + 56 * S), tag, font=font_small, fill=(20, 12, 6))
    d.text((tx, ty + 54 * S), tag, font=font_small, fill=(190, 150, 96))

    # warm vignette
    vig = Image.new("L", (W, H), 0)
    vd = ImageDraw.Draw(vig)
    vd.ellipse([-W * 0.25, -H * 0.45, W * 1.25, H * 1.45], fill=255)
    vig = vig.filter(ImageFilter.GaussianBlur(18 * S))
    dark = Image.new("RGB", (W, H), (18, 10, 5))
    img = Image.composite(img, dark, vig)

    img = img.resize((w, h), Image.LANCZOS)
    os.makedirs(os.path.dirname(os.path.abspath(path)) or ".", exist_ok=True)
    img.save(path, "PNG")
    return path


def generate_chime_wav(path, rate=22050, seconds=1.25):
    """Two-note pleasant chime: C5 (523.25 Hz) -> G5 (783.99 Hz), soft decay."""
    os.makedirs(os.path.dirname(os.path.abspath(path)) or ".", exist_ok=True)
    n = int(rate * seconds)
    notes = [(523.25, 0.0, 0.62), (783.99, 0.62, 0.63)]
    frames = bytearray()
    for i in range(n):
        t = i / rate
        v = 0.0
        for freq, start, dur in notes:
            if start <= t < start + dur:
                lt = t - start
                env = math.exp(-3.2 * lt / dur) * min(1.0, lt / 0.012)
                v += (math.sin(2 * math.pi * freq * lt) * 0.80
                      + math.sin(2 * math.pi * freq * 2 * lt) * 0.18
                      + math.sin(2 * math.pi * freq * 3 * lt) * 0.06) * env
        # global fade out at the very end to avoid a click
        if t > seconds - 0.08:
            v *= max(0.0, (seconds - t) / 0.08)
        s = int(max(-1.0, min(1.0, v * 0.34)) * 32767)
        frames += struct.pack("<h", s)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))
    return path


def check_png(path):
    from PIL import Image
    im = Image.open(path)
    if im.size != (256, 128):
        raise SystemExit(f"banner PNG must be exactly 256x128, got {im.size[0]}x{im.size[1]}: {path}")
    return im


def check_wav(path):
    with wave.open(path, "rb") as w:
        if w.getnchannels() not in (1, 2):
            raise SystemExit(f"banner WAV has unsupported channel count: {w.getnchannels()}")
        if w.getsampwidth() != 2:
            raise SystemExit(f"banner WAV must be 16-bit PCM, got {w.getsampwidth() * 8}-bit")
    return path


def main():
    ap = argparse.ArgumentParser(description="Create the BookShelf 3DS banner (.bnr)")
    ap.add_argument("--png", default="", help="256x128 PNG input (default: generate placeholder art)")
    ap.add_argument("--wav", default="", help="WAV input (default: generate 2-note chime)")
    ap.add_argument("--out", default=DEFAULT_OUT, help=f"output .bnr (default: {DEFAULT_OUT})")
    ap.add_argument("--bannertool", default=DEFAULT_BANNERTOOL)
    args = ap.parse_args()

    out = os.path.abspath(args.out)
    assets = os.path.dirname(out)
    os.makedirs(assets, exist_ok=True)

    png = os.path.abspath(args.png) if args.png else os.path.join(assets, "banner.png")
    wav = os.path.abspath(args.wav) if args.wav else os.path.join(assets, "banner.wav")

    if args.png:
        print(f"using banner image: {png}")
    else:
        print(f"generating placeholder banner image: {png}")
        generate_banner_png(png)
    check_png(png)

    if args.wav:
        print(f"using banner audio: {wav}")
    else:
        print(f"generating 2-note chime: {wav}")
        generate_chime_wav(wav)
    check_wav(wav)

    if not os.path.isfile(args.bannertool):
        raise SystemExit(f"bannertool not found: {args.bannertool}")

    cmd = [args.bannertool, "makebanner", "-i", png, "-a", wav, "-o", out]
    print("bannertool:", " ".join(f'"{c}"' if " " in c else c for c in cmd))
    p = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=300)
    outtxt = ((p.stdout or "") + (p.stderr or "")).strip()
    if outtxt:
        print(outtxt[-2000:])
    if p.returncode != 0:
        raise SystemExit(f"bannertool makebanner failed rc={p.returncode}")
    if not os.path.isfile(out):
        raise SystemExit("bannertool reported success but no .bnr was produced")

    size = os.path.getsize(out)
    with open(out, "rb") as f:
        magic = f.read(4)
    if magic != b"CBMD":
        raise SystemExit(f"banner validation failed: expected magic CBMD, got {magic!r}")
    if size < 1024:
        raise SystemExit(f"banner validation failed: suspiciously small ({size} bytes)")

    print(f"BANNER OK")
    print(f"  file  : {out}")
    print(f"  size  : {size:,d} bytes")
    print(f"  magic : {magic.decode('ascii')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
