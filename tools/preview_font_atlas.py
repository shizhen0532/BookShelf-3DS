#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
preview_font_atlas.py - visual QA render for the generated bitmap CJK atlas.

Re-composes sample text from the *generated* atlas + glyph map using exactly the
metrics the on-device renderer uses (cell top-left, baseline inside the cell,
proportional advances, hollow-square fallback), and writes one PNG for humans:

    _artifacts/font-preview.png

Sections: a 1:1 and 2x mock of a 400x240 reader page, the size ladder
12/14/16/18/20 px, punctuation/kana/ASCII coverage lines, a light "paper" theme
tint check, a 4x pixel zoom of 16 px glyphs and coverage statistics.

Usage:
  python tools\\preview_font_atlas.py
  ... --root <dir with gfx/ and assets/font_src/atlas_report.json> --out foo.png
"""

from __future__ import annotations

import argparse
import json
import random
import sys
from pathlib import Path

try:
    from PIL import Image, ImageDraw
except ImportError:  # pragma: no cover
    sys.exit("Pillow is required")

ROOT = Path(__file__).resolve().parents[1]
WIDTH = 1120

# theme colours (mirror include/theme.h so the preview shows real contrast)
BG_DEEP = (24, 20, 18)
BG = (38, 32, 28)
PAPER = (28, 26, 24)
INK = (224, 216, 200)
INK_DIM = (150, 142, 130)
ACCENT = (232, 176, 84)
WHITE = (245, 242, 236)
MUTED = (124, 116, 104)
LIGHT_PAPER = (242, 236, 222)
LIGHT_INK = (38, 34, 30)


class Atlas:
    def __init__(self, root: Path, report: dict):
        atlas = report["atlas"]
        self.cell = atlas["cell"]
        self.cols = atlas["cols"]
        self.sheets = atlas["sheets"]
        self.baseline = atlas.get("baseline_px", 14)
        self.glyphs = {g["cp"]: g for g in report["glyphs"]}
        self.sheet_alpha = []
        for i in range(self.sheets):
            png = root / "gfx" / f"cjk_{i}.png"
            if not png.exists():
                sys.exit(f"missing atlas texture {png}")
            # the texture is white RGB + coverage alpha; we only need coverage
            self.sheet_alpha.append(
                Image.open(png).convert("RGBA").getchannel("A"))

    # -- low level: paste one glyph at an integer position ------------------
    def _blit_glyph(self, dst: Image.Image, cp: int, x: int, y: int,
                    scale: float, color: tuple[int, int, int]) -> None:
        g = self.glyphs.get(cp)
        if g is None:
            # hollow square fallback, same 14 px box the renderer draws
            bx, by = x + scale, y + scale
            box = 14.0 * scale
            w = max(1, int(round(scale)))
            d = ImageDraw.Draw(dst)
            d.rectangle([round(bx), round(by), round(bx + box), round(by + box)],
                        outline=color + (255,), width=w)
            return
        sheet = self.sheet_alpha[g["sheet"]]
        col = g["cell"] % self.cols
        row = g["cell"] // self.cols
        adv = g["adv"]
        alpha = sheet.crop((col * self.cell, row * self.cell,
                            col * self.cell + adv, row * self.cell + self.cell))
        tw = max(1, int(round(adv * scale)))
        th = max(1, int(round(self.cell * scale)))
        if (tw, th) != alpha.size:
            alpha = alpha.resize((tw, th),
                                 Image.LANCZOS if scale < 1.0 else Image.BILINEAR)
        layer = Image.new("RGBA", alpha.size, color + (255,))
        layer.putalpha(alpha)
        dst.alpha_composite(layer, (x, y))

    # -- public: draw a string, returns the end pen x ----------------------
    def draw_text(self, dst: Image.Image, text: str, x: float, y: float,
                  size_px: int, color: tuple[int, int, int],
                  max_width: float | None = None) -> float:
        scale = size_px / float(self.cell)
        pen = x
        start = x
        for ch in text:
            cp = ord(ch)
            if ch == "\n":
                pen = start
                y += size_px * 1.38
                continue
            g = self.glyphs.get(cp)
            adv = (g["adv"] if g else self.cell) * scale
            if max_width is not None and pen + adv > start + max_width:
                pen = start
                y += size_px * 1.38
            self._blit_glyph(dst, cp, int(round(pen)), int(round(y)), scale,
                             color)
            pen += adv
        return pen - start

    def wrap_lines(self, text: str, size_px: int, max_width: float) -> list[str]:
        scale = size_px / float(self.cell)
        lines, line = [], ""
        width = 0.0
        for ch in text:
            cp = ord(ch)
            g = self.glyphs.get(cp)
            adv = (g["adv"] if g else self.cell) * scale
            if width + adv > max_width and line:
                lines.append(line)
                line, width = "", 0.0
            line += ch
            width += adv
        if line:
            lines.append(line)
        return lines


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", type=Path, default=ROOT,
                    help="project root that holds gfx/ (default: 3dsbook)")
    ap.add_argument("--report", type=Path, default=None,
                    help="atlas_report.json (default: <root>/assets/font_src/)")
    ap.add_argument("--out", type=Path, default=None,
                    help="output PNG (default: <root>/_artifacts/font-preview.png)")
    ap.add_argument("--width", type=int, default=WIDTH)
    args = ap.parse_args(argv)

    root = args.root.resolve()
    report_path = args.report or (root / "assets" / "font_src" /
                                  "atlas_report.json")
    if not report_path.exists():
        sys.exit(f"missing report {report_path}; run tools/make_font_atlas.py")
    report = json.loads(report_path.read_text(encoding="utf-8"))
    out = args.out or (root / "_artifacts" / "font-preview.png")
    out.parent.mkdir(parents=True, exist_ok=True)

    atlas = Atlas(root, report)
    width = args.width
    height = 1750
    img = Image.new("RGBA", (width, height), BG_DEEP + (255,))
    d = ImageDraw.Draw(img)

    def label(text: str, x: float, y: float, color=MUTED, size: int = 12) -> None:
        atlas.draw_text(img, text, x, y, size, color)

    # ---- header -----------------------------------------------------------
    atlas.draw_text(img, "BookShelf 3DS bitmap font atlas", 24, 18, 20, WHITE)
    fam_names = ", ".join(sorted(report["font"].get("family_counts", {})))
    atlas.draw_text(img,
                    "Noto Sans SC Regular (OFL 1.1) + Noto fallbacks  |  "
                    "generated by tools/make_font_atlas.py  |  " + fam_names,
                    24, 44, 12, MUTED)
    families = len(report["font"].get("family_counts", {}))
    stats = (f"{report['coverage']['glyphs']} glyphs   "
             f"{report['atlas']['sheets']} x {report['atlas']['texture_w']}x"
             f"{report['atlas']['texture_h']} {report['atlas']['format']}   "
             f"cell {report['atlas']['cell']}px   em {report['atlas']['em_px']}px   "
             f"supersample {report['atlas']['supersample']}   "
             f"baseline {report['atlas']['baseline_px']}px   "
             f"families {families}   "
             f"missing {report['coverage']['missing']}")
    atlas.draw_text(img, stats, 24, 62, 12, MUTED)
    d.line([(24, 84), (width - 24, 84)], fill=INK_DIM + (255,), width=1)

    # ---- 1x and 2x reader page mock --------------------------------------
    y = 96
    label("READER PAGE MOCK - 400x240 logical, 1:1 (top) and 2x (bottom)",
          24, y, ACCENT, 12)
    y += 22
    page_w, page_h = 400, 240
    page = Image.new("RGBA", (page_w, page_h), PAPER + (255,))
    pd = ImageDraw.Draw(page)
    # status bar
    pd.rectangle([0, 0, page_w, 20], fill=BG_DEEP + (255,))
    atlas.draw_text(page, "第一章  星之轨迹", 12, 3, 14, ACCENT)
    atlas.draw_text(page, "12 / 128", page_w - 72, 4, 12, INK_DIM)
    # body: 16 px Chinese text, 22 px line pitch, 24 px margins
    body = ("夜色像一层薄薄的墨，缓缓浸透了山谷。远处的灯火在雨里轻轻摇晃，"
            "像是某个故事的开头。少年合上书，听见风从窗缝里钻进来，"
            "带着潮湿的青草气息。他忽然想起很多年前的夏天，"
            "那时候他还不认识她，也不知道这本书会改变什么。")
    lines = atlas.wrap_lines(body, 16, page_w - 48)
    ly = 30.0
    for line in lines[:8]:
        atlas.draw_text(page, line, 24, ly, 16, INK)
        ly += 16 * 1.38
    atlas.draw_text(page, "轻小说阅读器 BookShelf 3DS v1.0", 24, ly, 14, INK_DIM)
    img.alpha_composite(page, (24, y))
    y += page_h + 10
    big = page.resize((page_w * 2, page_h * 2), Image.NEAREST)
    img.alpha_composite(big, (24, y))
    # size ladder on the right of the 2x page
    ladder_x = 24 + page_w * 2 + 36
    ly = y + 4
    label("SIZE LADDER (scale of the 16 px atlas)", ladder_x, y - 20, ACCENT, 12)
    for size in (12, 14, 16, 18, 20):
        label(f"{size}px", ladder_x, ly + 3, MUTED, 12)
        atlas.draw_text(img, "轻小说阅读器 3DS", ladder_x + 34, ly, size, INK)
        ly += max(size * 1.38, 20) + 4
    ly += 6
    label("ASCII proportional advance:", ladder_x, ly, MUTED, 12)
    ly += 18
    atlas.draw_text(img, "The quick brown fox", ladder_x, ly, 16, INK)
    ly += 24
    atlas.draw_text(img, "jumps over the lazy dog", ladder_x, ly, 16, INK)
    ly += 24
    atlas.draw_text(img, "0123456789 @#$%&*()", ladder_x, ly, 16, INK)
    y = max(y + page_h * 2 + 16, ly + 30)

    # ---- punctuation / kana / symbols ------------------------------------
    d.line([(24, y), (width - 24, y)], fill=INK_DIM + (255,), width=1)
    y += 14
    label("CJK PUNCTUATION / SYMBOLS / KANA / FULL-WIDTH (16 px)", 24, y, ACCENT, 12)
    y += 20
    atlas.draw_text(img, "，。！？；：“”‘’…—《》〈〉、·「」【】（）〔〕",
                    24, y, 16, INK)
    y += 24
    atlas.draw_text(img, "ひらがな カタカナ アイウエオ がぎぐげご テスト",
                    24, y, 16, INK)
    y += 24
    atlas.draw_text(img, "ｱｲｳｴｵ ｶｷｸｹｺ ﾊﾋﾌﾍﾎ (halfwidth katakana)", 24, y, 16, INK)
    y += 24
    atlas.draw_text(img, "ＡＢＣＤ １２３４ ！？（）［］｛｝", 24, y, 16, INK)
    y += 24
    atlas.draw_text(img, "★☆ ℃ × ÷ ± ← ↑ → ↓ — … · 《》", 24, y, 16, INK)
    y += 24
    atlas.draw_text(img, "Greek: ΑΒΓΔΕ αβγδε  Cyrillic: АБВГД абвгд", 24, y, 16, INK)
    y += 24
    atlas.draw_text(img, "Roman: Ⅰ Ⅱ Ⅲ Ⅳ Ⅴ Ⅵ Ⅶ Ⅷ Ⅸ Ⅹ Ⅺ Ⅻ   Box: ┌ ─ ┬ ┐ └ ┴ ┘",
                    24, y, 16, INK)
    y += 24
    atlas.draw_text(img,
                    "Latin-1: café naïve Über straße Æ Ø å ñ ç ß ¿ ¡ « » ° ± ² ³ µ",
                    24, y, 16, INK)
    y += 30

    # ---- light "paper" theme + colour tints ------------------------------
    label("TINT CHECK - dark reader theme (INX/ACCENT) and light paper theme",
          24, y, ACCENT, 12)
    y += 20
    card_w = (width - 24 * 3) // 2
    card_h = 74
    # dark card
    d.rounded_rectangle([24, y, 24 + card_w, y + card_h], radius=6,
                        fill=BG + (255,), outline=BG_DEEP + (255,), width=1)
    atlas.draw_text(img, "书页在灯下泛黄，故事却依然清晰。", 40, y + 14, 16, INK)
    atlas.draw_text(img, "沉舟侧畔千帆过，病树前头万木春。", 40, y + 42, 14, ACCENT)
    # light card
    x2 = 24 + card_w + 24
    d.rounded_rectangle([x2, y, x2 + card_w, y + card_h], radius=6,
                        fill=LIGHT_PAPER + (255,), outline=WHITE + (255,), width=1)
    atlas.draw_text(img, "书页在灯下泛黄，故事却依然清晰。", x2 + 16, y + 14, 16,
                    LIGHT_INK)
    atlas.draw_text(img, "沉舟侧畔千帆过，病树前头万木春。", x2 + 16, y + 42, 14,
                    (150, 80, 40))
    y += card_h + 26

    # ---- 4x pixel zoom of 16 px glyphs -----------------------------------
    label("PIXEL ZOOM 4x - 16 px glyphs (bilinear scaled 12 px below for contrast)",
          24, y, ACCENT, 12)
    y += 20
    zoom_src = Image.new("RGBA", (188, 26), PAPER + (255,))
    atlas.draw_text(zoom_src, "星之轨迹阅读器", 2, 2, 16, INK)
    img.alpha_composite(zoom_src, (24, y))
    zoom = zoom_src.resize((zoom_src.width * 4, zoom_src.height * 4),
                           Image.NEAREST)
    img.alpha_composite(zoom, (24, y + 30))
    small = Image.new("RGBA", (60, 16), BG + (255,))
    atlas.draw_text(small, "星之轨迹", 2, 0, 12, INK)
    img.alpha_composite(small.resize((240, 64), Image.NEAREST), (24 + 4 * 188 + 30, y + 30))
    y += 30 + zoom.height + 16

    # ---- GB2312 coverage grid -------------------------------------------
    d.line([(24, y), (width - 24, y)], fill=INK_DIM + (255,), width=1)
    y += 14
    cps = sorted(atlas.glyphs.keys())
    hanzi = [cp for cp in cps if 0x4E00 <= cp <= 0x9FFF]
    rng = random.Random(20260101)
    sample = sorted(rng.sample(hanzi, min(200, len(hanzi))))
    label(f"GB2312 HANZI SAMPLE - 200 of {len(hanzi)} hanzi at 14 px, "
          f"even coverage over U+4E00..U+9FFF", 24, y, ACCENT, 12)
    y += 20
    per_line = 40
    for i in range(0, len(sample), per_line):
        line = "".join(chr(cp) for cp in sample[i:i + per_line])
        atlas.draw_text(img, line, 24, y, 14, INK)
        y += 20
    y += 8
    label("fallback demo: U+FFFD / U+2FA1D are not mapped -> hollow square; "
          "U+3007, U+2160 (fallback font), U+03B1 are mapped", 24, y, MUTED, 12)
    y += 18
    atlas.draw_text(img, "missing: \uFFFD \u2FA1D   present: \u3007 \u2160 "
                         "\u03B1 \u4E2D \u0410", 24, y, 16, INK)
    y += 34

    # ---- footer ----------------------------------------------------------
    d.line([(24, y), (width - 24, y)], fill=INK_DIM + (255,), width=1)
    y += 12
    cov = report["coverage"]
    missing = cov["missing_sample"]
    miss_txt = " ".join(f"U+{cp:04X}" for cp in missing[:16])
    label(f"{cov['glyphs']} glyphs  |  requested {cov['requested']}  |  "
          f"missing {cov['missing']}  |  squeezed {cov['squeezed_advance']}  |  "
          f"ink outside cell {cov['ink_outside_cell']}", 24, y, INK_DIM, 12)
    y += 18
    label("missing sample (expected: unassigned fullwidth/kana codepoints): "
          + miss_txt, 24, y, MUTED, 12)
    y += 18
    label("preview built from " + str(report_path), 24, y, MUTED, 12)

    img = img.crop((0, 0, width, min(height, y + 24)))
    img.convert("RGB").save(out)
    print(f"wrote {out} ({img.width}x{img.height})")
    print(f"  glyphs {cov['glyphs']}, missing {cov['missing']}, "
          f"em {report['atlas']['em_px']}px ss{report['atlas']['supersample']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
