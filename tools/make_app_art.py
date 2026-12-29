"""Generate the BookShelf 3DS home-menu icon (48x48) and banner (256x128).

Art direction: warm dark-wood bookshelf, three book spines, one glowing amber
book (the "selected" one), subtle paper glow.  The banner adds the app name in
both Chinese and Latin.
"""
import math
import os
import struct
import wave

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "assets")
ART = os.path.join(ROOT, "build-assets")
os.makedirs(OUT, exist_ok=True)
os.makedirs(ART, exist_ok=True)

CJK_FONTS = [
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simhei.ttf",
    r"C:\Windows\Fonts\simkai.ttf",
]


def font(size):
    for p in CJK_FONTS:
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except OSError:
                continue
    return ImageFont.load_default()


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def vgrad(size, top, bottom):
    w, h = size
    im = Image.new("RGB", (1, h))
    px = im.load()
    for y in range(h):
        px[0, y] = lerp(top, bottom, y / max(1, h - 1))
    return im.resize((w, h), Image.BILINEAR)


def rounded_mask(size, radius):
    m = Image.new("L", size, 0)
    d = ImageDraw.Draw(m)
    d.rounded_rectangle([0, 0, size[0] - 1, size[1] - 1], radius=radius, fill=255)
    return m


PALETTE = [
    (122, 48, 44), (38, 66, 96), (46, 92, 66), (110, 82, 36), (78, 50, 96),
]


def draw_shelf_scene(size, scale=1.0):
    """Return RGBA image with the basic warm bookshelf scene (no text)."""
    w, h = size
    im = Image.new("RGB", (w, h))
    bg = vgrad((w, h), (46, 38, 32), (16, 13, 11))
    im.paste(bg, (0, 0))

    # glow behind the highlighted book
    glow = Image.new("RGB", (w, h), (0, 0, 0))
    gd = ImageDraw.Draw(glow)
    cx, cy = int(w * 0.46), int(h * 0.52)
    gd.ellipse([cx - int(w * 0.30), cy - int(h * 0.34),
                cx + int(w * 0.30), cy + int(h * 0.34)], fill=(120, 84, 30))
    glow = glow.filter(ImageFilter.GaussianBlur(max(2, int(w * 0.06))))
    im = Image.blend(im, glow, 0.55)

    d = ImageDraw.Draw(im)
    # shelf plank near the bottom
    plank_top = int(h * 0.72)
    plank_h = max(2, int(h * 0.09))
    for y in range(plank_top, min(h, plank_top + plank_h)):
        t = (y - plank_top) / max(1, plank_h - 1)
        d.line([(0, y), (w, y)], fill=lerp((126, 82, 52), (58, 36, 22), t))
    d.line([(0, plank_top), (w, plank_top)], fill=(150, 104, 66))
    d.line([(0, plank_top + plank_h), (w, plank_top + plank_h)], fill=(10, 8, 7))

    # book spines standing on the plank
    books = [
        (0.10, 0.14, 0.34, 0),   # x, width, height, palette
        (0.26, 0.15, 0.46, 1),
        (0.43, 0.20, 0.60, 2),   # highlighted (amber edge)
        (0.66, 0.14, 0.42, 3),
        (0.82, 0.14, 0.32, 4),
    ]
    for bx, bw, bh, ci in books:
        x0 = int(w * bx)
        x1 = int(w * (bx + bw))
        y1 = plank_top
        y0 = int(y1 - h * bh)
        base = PALETTE[ci]
        for y in range(y0, y1):
            t = (y - y0) / max(1, y1 - y0)
            d.line([(x0, y), (x1, y)], fill=lerp(base, (14, 11, 10), t * 0.85))
        # spine details
        d.line([(x0, y0), (x0, y1)], fill=(0, 0, 0, 60))
        d.line([(x1 - 1, y0), (x1 - 1, y1)], fill=(0, 0, 0, 90))
        band_y = y0 + int((y1 - y0) * 0.12)
        d.line([(x0 + 1, band_y), (x1 - 2, band_y)], fill=(240, 220, 180, 90))
        band2 = y0 + int((y1 - y0) * 0.88)
        d.line([(x0 + 2, band2), (x1 - 2, band2)], fill=(240, 220, 180, 60))
        if ci == 2:
            # glow around the featured book
            d.rounded_rectangle([x0 - 2, y0 - 2, x1 + 2, y1 + 1], radius=2,
                                outline=(232, 176, 84, 255), width=1)

    # a small opened-book silhouette lying on the plank front
    ob_y = min(h - 1, plank_top + plank_h + max(1, int(h * 0.03)))
    d.polygon([(int(w * 0.30), ob_y), (int(w * 0.46), ob_y - int(h * 0.05)),
               (int(w * 0.62), ob_y)], fill=(232, 216, 190))
    return im


def make_icon():
    S = 48
    icon = draw_shelf_scene((S, S), 1.0).convert("RGBA")
    mask = rounded_mask((S, S), 9)
    icon.putalpha(mask)
    icon.save(os.path.join(ART, "icon.png"))
    icon.save(os.path.join(OUT, "icon.png"))
    print("icon -> build-assets/icon.png", icon.size)


def make_banner():
    W, H = 256, 128
    im = draw_shelf_scene((W, H)).convert("RGBA")
    d = ImageDraw.Draw(im)

    # dark translucent plate on the left for the wordmark
    plate = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    pd = ImageDraw.Draw(plate)
    pd.rounded_rectangle([8, 34, 150, 96], radius=10, fill=(12, 10, 9, 170))
    plate = plate.filter(ImageFilter.GaussianBlur(2))
    im = Image.alpha_composite(im, plate)
    d = ImageDraw.Draw(im)

    f_big = font(34)
    f_small = font(13)
    d.text((20, 40), "轻书架", font=f_big, fill=(240, 196, 108, 255))
    d.text((22, 78), "BookShelf 3DS", font=f_small, fill=(214, 202, 182, 255))
    d.rectangle([22, 96, 60, 98], fill=(232, 176, 84, 255))

    im.convert("RGB").save(os.path.join(ART, "banner.png"))
    print("banner -> build-assets/banner.png", im.size)


def make_chime():
    sr = 22050
    samples = []

    def note(freq, dur, amp=0.5, harmonics=((1, 1.0), (2, 0.22), (3, 0.10))):
        n = int(sr * dur)
        out = []
        for i in range(n):
            t = i / sr
            env = min(1.0, t / 0.006) * math.exp(-3.4 * t)
            v = sum(a * math.sin(2 * math.pi * freq * h * t) for h, a in harmonics)
            out.append(amp * env * v / 1.4)
        return out

    samples += note(659.25, 0.26)   # E5
    samples += [0.0] * int(sr * 0.02)
    samples += note(987.77, 0.55, 0.45)  # B5
    tail = int(sr * 0.05)
    samples += [0.0] * tail
    path = os.path.join(ART, "banner.wav")
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(sr)
        w.writeframes(b"".join(
            struct.pack("<h", max(-32767, min(32767, int(s * 32767)))) for s in samples))
    print("chime ->", path, os.path.getsize(path), "bytes")


def main():
    make_icon()
    make_banner()
    make_chime()


if __name__ == "__main__":
    main()
