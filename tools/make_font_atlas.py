#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
make_font_atlas.py - generate the BookShelf 3DS fixed bitmap CJK font atlas.

Source font: Noto Sans SC Regular (weight 400), SIL Open Font License 1.1.
The font is fetched from Google Fonts' CSS2 *slice* mechanism (works where
github/jsdelivr are blocked): the stylesheet lists ~100 woff2 slices with
disjoint `unicode-range`s; every slice is downloaded, converted to TTF with
fontTools and glyphs are rasterised with the slice that covers them.  This
avoids fragile full-font merging.  Codepoints the Noto Sans SC webfont does not
contain (Greek/Cyrillic, Roman numerals, some halfwidth/fullwidth forms and 19
rare GB2312 hanzi) are filled from the FALLBACK_FAMILIES below (Noto Sans
TC/JP/HK/KR/Symbols), fetched the same way; everything the primary font covers
stays Noto Sans SC.

Outputs (relative to the project root, override with --out):
  gfx/cjk_0.png, gfx/cjk_1.png        1024x1024 alpha coverage sheets
  gfx/cjk_0.t3s, gfx/cjk_1.t3s        tex3ds input files (one texture each)
  romfs/gfx/cjk_0.t3x, cjk_1.t3x      compiled textures (tex3ds)
  include/cjk_font_map.h              glyph map header (hand written part)
  source/cjk_font_map.c               sorted glyph map + binary search
  assets/font_src/atlas_report.json   machine readable report
  _artifacts/font-report.json         copy of the report for QA

Atlas format: 16x16 px cells, 64x64 cells per 1024x1024 texture, two textures.
CJK / fullwidth glyphs advance 16 px; ASCII/Latin advance is proportional,
taken from the font metrics at 16 px and clamped to 4..16 px.  Glyph bitmaps
are white RGB + 8 bit alpha coverage so a citro2d tint colours them (LA8 is the
preferred texture format; --format rgba4444 is the proven fallback).

Regenerate:
  python tools\\make_font_atlas.py
  python tools\\make_font_atlas.py --em-size 15 --supersample 1
"""

from __future__ import annotations

import argparse
import json
import math
import re
import shutil
import subprocess
import sys
import time
import unicodedata
import urllib.request
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:  # pragma: no cover
    sys.exit("Pillow is required (python -m pip show pillow)")
try:
    from fontTools.ttLib import TTFont
except ImportError:  # pragma: no cover
    sys.exit("fontTools is required (needed for woff2 -> ttf conversion)")

ROOT = Path(__file__).resolve().parents[1]
FONT_SRC = ROOT / "assets" / "font_src"

CSS_URL = "https://fonts.googleapis.com/css2?family=Noto+Sans+SC:wght@400"
UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36")

CELL = 16                     # atlas cell size, px
COLS = 64                     # cells per texture row
ROWS = 64                     # cells per texture column
CELLS_PER_SHEET = COLS * ROWS
MAX_SHEETS = 2
FONT_CACHE_LIMIT = 80 * 1024 * 1024   # never keep more than 80 MB of font source

DEFAULT_TEX3DS = Path(
    r"C:\devkitPro\tools\bin\tex3ds.exe")
DEVKITPRO_TEX3DS = Path(
    r"C:\devkitPro\tools\bin\tex3ds.exe")

SLICE_NAME = "noto-sans-sc-400"
FULL_FONT_GLOBS = ("NotoSansSC*.ttf", "NotoSansSC*.otf",
                   "NotoSansSC-Regular*.ttf", "NotoSansSC-Regular*.otf",
                   "notosanssc*.ttf", "notosanssc*.otf")

# Noto Sans SC on Google Fonts is a webfont subset: 235 of our 7826 codepoints
# (Greek/Cyrillic, Roman numerals, 33 rare GB2312 level-2 hanzi, halfwidth
# kana/fullwidth forms) are not in it.  These families are fetched through the
# same CSS2 slice mechanism to fill those gaps; they are only consulted for
# codepoints the primary font lacks, so the main text is always Noto Sans SC.
# Order matters: earlier families win for a shared codepoint.
FALLBACK_FAMILIES = [
    ("noto-sans-tc", "https://fonts.googleapis.com/css2?family=Noto+Sans+TC:wght@400"),
    ("noto-sans-jp", "https://fonts.googleapis.com/css2?family=Noto+Sans+JP:wght@400"),
    ("noto-sans-hk", "https://fonts.googleapis.com/css2?family=Noto+Sans+HK:wght@400"),
    ("noto-sans-kr", "https://fonts.googleapis.com/css2?family=Noto+Sans+KR:wght@400"),
    ("noto-sans", "https://fonts.googleapis.com/css2?family=Noto+Sans:wght@400"),
    ("noto-sans-symbols", "https://fonts.googleapis.com/css2?family=Noto+Sans+Symbols&display=swap"),
    ("noto-sans-symbols2", "https://fonts.googleapis.com/css2?family=Noto+Sans+Symbols+2&display=swap"),
]
PRIMARY_SLUG = SLICE_NAME

T_START = time.time()


def log(msg: str) -> None:
    print(f"[{time.time() - T_START:7.1f}s] {msg}", flush=True)


# ---------------------------------------------------------------------------
# network helpers
# ---------------------------------------------------------------------------

def http_get(url: str, timeout: int = 60) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.read()


def download(url: str, dest: Path, retries: int = 3) -> None:
    tmp = dest.with_suffix(dest.suffix + ".part")
    for attempt in range(1, retries + 1):
        try:
            data = http_get(url)
            if len(data) < 64:
                raise IOError(f"suspiciously small download ({len(data)} B)")
            tmp.write_bytes(data)
            tmp.replace(dest)
            return
        except Exception as exc:  # noqa: BLE001 - retry any network hiccup
            log(f"  download failed ({attempt}/{retries}): {exc}")
            time.sleep(1.5 * attempt)
    raise RuntimeError(f"could not download {url}")


# ---------------------------------------------------------------------------
# stylesheet parsing
# ---------------------------------------------------------------------------

FACE_RE = re.compile(r"@font-face\s*\{(.*?)\}", re.S)
URL_RE = re.compile(r"url\((https://[^)\s]+\.woff2)\)")
RANGE_RE = re.compile(r"unicode-range:\s*([^;]+);")


def parse_css(css: str) -> list[dict]:
    faces = []
    for m in FACE_RE.finditer(css):
        block = m.group(1)
        u = URL_RE.search(block)
        r = RANGE_RE.search(block)
        if not u or not r:
            continue
        ranges = []
        for tok in r.group(1).split(","):
            tok = tok.strip()
            if not tok.upper().startswith("U+"):
                continue
            body = tok[2:]
            if "-" in body:
                lo, hi = body.split("-", 1)
                ranges.append((int(lo, 16), int(hi, 16)))
            else:
                v = int(body, 16)
                ranges.append((v, v))
        if ranges:
            faces.append({"url": u.group(1), "ranges": ranges})
    return faces


def range_covers(ranges: list[tuple[int, int]], cp: int) -> bool:
    for lo, hi in ranges:
        if lo <= cp <= hi:
            return True
    return False


def load_or_fetch_css(refresh: bool, url: str = CSS_URL,
                      slug: str = "gf") -> list[dict]:
    FONT_SRC.mkdir(parents=True, exist_ok=True)
    css_path = FONT_SRC / (f"{slug}.css" if slug != "gf" else "gf.css")
    # reuse a stylesheet another tool may have cached next to the project
    legacy = ROOT / "assets" / "gf.css"
    if slug == "gf" and not css_path.exists() and legacy.exists():
        shutil.copyfile(legacy, css_path)
    min_faces = 50 if slug == "gf" else 1
    if css_path.exists() and not refresh:
        faces = parse_css(css_path.read_text(encoding="utf-8", errors="replace"))
        if len(faces) >= min_faces:
            log(f"stylesheet cache: {len(faces)} @font-face slices "
                f"({css_path.name})")
            return faces
        log("stylesheet cache unusable, refetching")
    log(f"fetching {url}")
    css = http_get(url).decode("utf-8", errors="replace")
    css_path.write_text(css, encoding="utf-8")
    faces = parse_css(css)
    if len(faces) < 1:
        sys.exit(f"stylesheet parsing failed ({len(faces)} faces); "
                 f"inspect {css_path}")
    log(f"stylesheet: {len(faces)} woff2 slices")
    return faces


# ---------------------------------------------------------------------------
# charset
# ---------------------------------------------------------------------------

def build_charset() -> tuple[list[int], dict]:
    """Return (sorted codepoints, per-source counts)."""
    groups: dict[str, set[int]] = {}

    ascii_cps = set(range(0x20, 0x7F))
    groups["ascii"] = ascii_cps

    gb = set()
    gb_symbols = set()
    gb_hanzi = set()
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes((hi, lo)).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch) != 1:
                continue
            cp = ord(ch)
            gb.add(cp)
            if hi <= 0xA9:
                gb_symbols.add(cp)
            else:
                gb_hanzi.add(cp)
    groups["gb2312"] = gb
    groups["gb2312_symbols"] = gb_symbols
    groups["gb2312_hanzi"] = gb_hanzi

    groups["kana"] = set(range(0x3040, 0x3100))
    groups["cjk_punct"] = set(range(0x3000, 0x3040))
    groups["fullwidth"] = set(range(0xFF00, 0xFFF0))
    groups["latin1"] = set(range(0xA0, 0x100))
    groups["symbols"] = {
        0x2026, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D,   # … — ‘ ’ “ ”
        0x00B7, 0x300A, 0x300B,                            # · 《 》
        0x2605, 0x2606, 0x2103,                            # ★ ☆ ℃
        0x00D7, 0x00F7, 0x00B1,                            # × ÷ ±
        *range(0x2190, 0x2194),                            # ← ↑ → ↓
    }

    all_cps: set[int] = set()
    for s in groups.values():
        all_cps |= s
    all_cps = {cp for cp in all_cps if 0x20 <= cp <= 0xFFEF}
    counts = {k: len(v) for k, v in groups.items()}
    counts["unique_total"] = len(all_cps)
    return sorted(all_cps), counts


# ---------------------------------------------------------------------------
# font acquisition (Google Fonts slices -> TTF cache)
# ---------------------------------------------------------------------------

def find_cached_full_font() -> Path | None:
    for pat in FULL_FONT_GLOBS:
        for p in FONT_SRC.glob(pat):
            if p.is_file() and p.stat().st_size > 1_000_000:
                return p
    return None


def acquire_slices(faces: list[dict], needed_cps: set[int], refresh: bool,
                   slug: str = SLICE_NAME) -> list[dict]:
    """Download + convert only the slices whose unicode-range hits a needed cp.

    Returns [{"index", "path", "ranges"}] in stylesheet order.
    """
    if slug == SLICE_NAME:
        full = find_cached_full_font()
        if full is not None and not refresh:
            log(f"using cached full font {full.name} "
                f"({full.stat().st_size / 1e6:.1f} MB) instead of slices")
            return [{"index": 0, "path": full, "ranges": [(0, 0x10FFFF)]}]

    FONT_SRC.mkdir(parents=True, exist_ok=True)
    ttf_dir = FONT_SRC / "ttf"
    ttf_dir.mkdir(exist_ok=True)

    needed: list[int] = []
    for i, face in enumerate(faces):
        if any(0x20 <= cp <= 0xFFFF and range_covers(face["ranges"], cp)
               for cp in needed_cps):
            needed.append(i)
    if not needed:
        return []
    log(f"{slug}: {len(needed)} of {len(faces)} slices needed")

    out = []
    downloaded = 0
    for n, i in enumerate(needed):
        woff2 = FONT_SRC / f"{slug}.slice{i:03d}.woff2"
        ttf = ttf_dir / f"{slug}.slice{i:03d}.ttf"
        if refresh or not ttf.exists():
            if refresh or not woff2.exists():
                download(faces[i]["url"], woff2)
                downloaded += 1
            try:
                font = TTFont(str(woff2))
                font.flavor = None          # decompress brotli/wOFF2 container
                font.save(str(ttf))
            except Exception as exc:        # noqa: BLE001
                log(f"  slice {i}: conversion failed: {exc}")
                if ttf.exists():
                    ttf.unlink()
                continue
        out.append({"index": i, "path": ttf, "ranges": faces[i]["ranges"],
                    "family": slug})
        if (n + 1) % 20 == 0:
            log(f"  slices ready {n + 1}/{len(needed)}")
    log(f"{slug}: {len(out)} slice TTFs ready "
        f"({downloaded} woff2 downloaded)")

    # keep the cache below FONT_CACHE_LIMIT: drop woff2 once the TTF exists
    total = sum(p.stat().st_size for p in FONT_SRC.rglob("*") if p.is_file())
    if total > FONT_CACHE_LIMIT:
        log(f"font cache {total / 1e6:.1f} MB > "
            f"{FONT_CACHE_LIMIT / 1e6:.0f} MB, pruning woff2 files")
        for p in FONT_SRC.glob("*.woff2"):
            p.unlink()
    return out


# ---------------------------------------------------------------------------
# coverage + metrics
# ---------------------------------------------------------------------------

def load_cmaps(fonts: list[dict]) -> list[dict]:
    """Read every slice font's cmap once; this is the authoritative coverage."""
    infos = []
    for f in fonts:
        cmap: set[int] = set()
        try:
            cmap = set((TTFont(str(f["path"])).getBestCmap() or {}).keys())
        except Exception as exc:  # noqa: BLE001
            log(f"  {f['path'].name}: cmap read failed: {exc}")
        infos.append({"path": f["path"], "ranges": f["ranges"],
                      "family": f.get("family", SLICE_NAME), "cmap": cmap})
    return infos


def assign_coverage(infos: list[dict], charset: list[int]) -> dict[int, int]:
    """Map codepoint -> index into `infos`, earlier fonts winning.

    First pass requires the stylesheet's unicode-range to cover the codepoint
    (cheap, robust); a second pass accepts any font whose cmap really has it so
    a stylesheet that under-declares its ranges cannot hide a glyph.
    """
    assign: dict[int, int] = {}
    for cp in charset:
        for idx, info in enumerate(infos):
            if cp in info["cmap"] and range_covers(info["ranges"], cp):
                assign[cp] = idx
                break
    for cp in charset:
        if cp in assign:
            continue
        for idx, info in enumerate(infos):
            if cp in info["cmap"]:
                assign[cp] = idx
                break
    return assign


def compute_baseline(infos: list) -> tuple[int, float]:
    """Baseline offset inside the 16 px cell, derived from the font's
    typographic em box (OS/2 sTypoAscender/-Descender; Noto Sans SC: 880/-120
    of a 1000 upem).  Using the em box instead of one glyph's ink keeps every
    CJK glyph, Latin baseline and descender consistent with the design."""
    for info in infos:
        try:
            tt = TTFont(str(info["path"]))
            upem = tt["head"].unitsPerEm
            os2 = tt["OS/2"]
            asc = os2.sTypoAscender
            desc = os2.sTypoDescender
            if upem and (asc - desc) == upem:
                baseline = int(round(CELL * asc / upem))
                ratio = asc / upem
                log(f"font metrics: typo {asc}/{desc} of {upem} upem -> "
                    f"baseline {baseline}px in {CELL}px cell")
                return baseline, ratio
            log(f"font metrics: typo box {asc - desc} != upem {upem}, "
                f"falling back to 0.88em")
        except Exception as exc:  # noqa: BLE001
            log(f"font metrics read failed: {exc}")
        break
    log("WARNING: using 0.88em baseline fallback")
    return int(round(0.88 * CELL)), 0.88


def is_fullwidth(cp: int, gb_symbols: set[int], gb_all: set[int]) -> bool:
    """Full-width (16 px advance) test for one codepoint."""
    if cp in gb_symbols:                      # GB2312 symbol rows are full-width
        return True
    if not (0x20 <= cp <= 0xFFEF):
        return False
    if 0x4E00 <= cp <= 0x9FFF or 0x3400 <= cp <= 0x4DBF:
        return True                           # CJK unified ideographs
    if 0xF900 <= cp <= 0xFAFF:
        return True
    if 0x3000 <= cp <= 0x303F:                # CJK punctuation
        return True
    if 0x3040 <= cp <= 0x30FF:                # kana
        return True
    if 0xFF00 <= cp <= 0xFFEF:                # full/half-width forms
        # U+FF61..FFDC halfwidth katakana/hangul and U+FFE8..FFEE halfwidth
        # symbols are narrow; everything else in this block is fullwidth
        return not (0xFF61 <= cp <= 0xFFDC or 0xFFE8 <= cp <= 0xFFEE)
    if 0x2E80 <= cp <= 0x2FDF:
        return True
    if cp in gb_all:
        return True
    return unicodedata.east_asian_width(chr(cp)) in ("F", "W")


# ---------------------------------------------------------------------------
# rasterisation
# ---------------------------------------------------------------------------

def make_font_loader():
    cache: dict[tuple[str, int], ImageFont.FreeTypeFont] = {}

    def get(path: Path, px: int) -> ImageFont.FreeTypeFont:
        key = (str(path), px)
        if key not in cache:
            cache[key] = ImageFont.truetype(str(path), px)
        return cache[key]

    return get


def render_cell(font_ss, ch: str, baseline_px: int, ss: int):
    """Rasterise one glyph into a CELL x CELL 8-bit alpha cell image.

    The cell coordinate system is the 16 px em cell: pen origin at x=0,
    baseline at y=baseline_px.  With ss>1 the glyph is drawn at ss x the cell
    size and box-downsampled with Lanczos, which keeps stroke shapes and gives
    256 levels of grey AA even though FreeType is asked for an integer size.

    Returns (cell_image_or_None, bbox_at_ss_or_None).
    """
    try:
        bbox = font_ss.getbbox(ch, anchor="ls")
    except Exception:  # noqa: BLE001 - blank/unprintable glyph
        return None, None
    if not bbox:
        return None, None
    left, top, right, bottom = bbox
    if right - left <= 0 or bottom - top <= 0:
        return None, bbox                  # space / zero-ink glyph
    px = int(round(left / ss))             # left side bearing in cell px
    py_baseline = baseline_px * ss
    canvas = Image.new("L", (CELL * ss, CELL * ss), 0)
    ImageDraw.Draw(canvas).text(
        (px * ss, py_baseline), ch, font=font_ss, fill=255, anchor="ls")
    return canvas.resize((CELL, CELL), Image.LANCZOS), bbox


def squeeze_to_advance(cell: "Image.Image", adv: int) -> "Image.Image":
    """Horizontally squeeze a glyph whose ink is wider than its advance so it
    cannot be clipped by the renderer's adv-wide quad (only a few ASCII glyphs
    such as '@' need this)."""
    if adv >= CELL:
        return cell
    import numpy as np
    a = np.asarray(cell)
    cols = (a > 0).any(axis=0)
    if not cols.any():
        return cell
    x0 = int(cols.argmax())
    x1 = CELL - 1 - int(cols[::-1].argmax())
    ink_w = x1 - x0 + 1
    if ink_w <= adv:
        return cell
    crop = cell.crop((x0, 0, x1 + 1, CELL)).resize((adv, CELL), Image.LANCZOS)
    out = Image.new("L", (CELL, CELL), 0)
    out.paste(crop, (min(x0, CELL - adv), 0))
    return out


# ---------------------------------------------------------------------------
# output writers
# ---------------------------------------------------------------------------

def write_map_header(path: Path, count: int) -> None:
    path.write_text(
        "/*\n"
        " * cjk_font_map.h - generated by tools/make_font_atlas.py, do not edit.\n"
        " *\n"
        " * Fixed bitmap glyph map for BookShelf 3DS.\n"
        " *   atlas: 2 x 1024x1024 textures, 64x64 cells of CJK_ATLAS_CELL px;\n"
        " *   source: Noto Sans SC Regular (OFL 1.1), GB2312 + kana + ASCII +\n"
        " *   punctuation + full-width forms + Latin-1 + common symbols.\n"
        " * Lookup: cjkMapFind(codepoint) -> entry or NULL.  Entries are sorted\n"
        " * by codepoint so the lookup is a binary search (no allocation).\n"
        " */\n"
        "#pragma once\n"
        "#include <stdint.h>\n"
        "\n"
        f"#define CJK_ATLAS_COLS {COLS}\n"
        f"#define CJK_ATLAS_CELL {CELL}\n"
        f"#define CJK_GLYPH_COUNT {count}\n"
        "\n"
        "typedef struct {\n"
        "    uint16_t cp;     /* Unicode codepoint (BMP only)              */\n"
        "    uint8_t  sheet;  /* atlas texture index (0/1)                 */\n"
        "    uint16_t cell;   /* cell index inside the sheet (row major)   */\n"
        "    uint8_t  adv;    /* advance in atlas pixels (4..16)           */\n"
        "} CjkGlyphMap;\n"
        "\n"
        "extern const CjkGlyphMap cjkGlyphMap[];\n"
        "extern const int cjkGlyphMapCount;\n"
        "\n"
        "#ifdef __cplusplus\n"
        "extern \"C\" {\n"
        "#endif\n"
        "const CjkGlyphMap *cjkMapFind(uint32_t cp);\n"
        "#ifdef __cplusplus\n"
        "}\n"
        "#endif\n",
        encoding="utf-8")


def write_map_source(path: Path, glyphs: list[dict]) -> None:
    lines = [
        "/*",
        " * cjk_font_map.c - generated by tools/make_font_atlas.py, do not edit.",
        " *",
        " * Sorted codepoint -> atlas cell map (binary search by the renderer).",
        " * Source font: Noto Sans SC Regular, SIL Open Font License 1.1.",
        " */",
        '#include "cjk_font_map.h"',
        "",
        "#include <stddef.h>",
        "",
        "const int cjkGlyphMapCount = CJK_GLYPH_COUNT;",
        "",
        "const CjkGlyphMap cjkGlyphMap[CJK_GLYPH_COUNT] = {",
    ]
    row = []
    for g in glyphs:
        row.append("{%#06x, %d, %d, %d}," % (g["cp"], g["sheet"], g["cell"], g["adv"]))
        if len(row) == 6:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += [
        "};",
        "",
        "const CjkGlyphMap *cjkMapFind(uint32_t cp) {",
        "    int lo = 0;",
        "    int hi = cjkGlyphMapCount - 1;",
        "    while (lo <= hi) {",
        "        int mid = (lo + hi) >> 1;",
        "        uint16_t v = cjkGlyphMap[mid].cp;",
        "        if (v == (uint16_t)cp) return &cjkGlyphMap[mid];",
        "        if (v < (uint16_t)cp) lo = mid + 1;",
        "        else hi = mid - 1;",
        "    }",
        "    return NULL;",
        "}",
        "",
    ]
    path.write_text("\n".join(lines), encoding="utf-8")


def write_t3s(path: Path, png_name: str, fmt: str) -> None:
    path.write_text(f"--atlas -f {fmt}\n{png_name}\n", encoding="ascii")


def find_tex3ds(explicit: str | None) -> Path | None:
    if explicit:
        p = Path(explicit)
        return p if p.exists() else None
    if DEFAULT_TEX3DS.exists():
        return DEFAULT_TEX3DS
    env = Path(r"C:\devkitPro")
    cand = env / "tools" / "bin" / "tex3ds.exe"
    return cand if cand.exists() else None


def run_tex3ds(tex3ds: Path, gfx_dir: Path, romfs_gfx: Path, sheets: int,
               fmt: str) -> list[str]:
    romfs_gfx.mkdir(parents=True, exist_ok=True)
    outs = []
    for i in range(sheets):
        t3s = gfx_dir / f"cjk_{i}.t3s"
        t3x = (romfs_gfx / f"cjk_{i}.t3x").resolve()
        proc = subprocess.run(
            [str(tex3ds), "-i", t3s.name, "-o", str(t3x)],
            cwd=str(gfx_dir), capture_output=True, text=True)
        if proc.returncode != 0:
            sys.exit(f"tex3ds failed for {t3s.name}:\n"
                     f"{proc.stdout}\n{proc.stderr}")
        if not t3x.exists():
            sys.exit(f"tex3ds produced no output for {t3s.name}")
        outs.append(str(t3x))
        log(f"tex3ds: {t3x.name} {t3x.stat().st_size / 1024:.0f} KiB "
            f"({fmt})")
    return outs


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description="Generate the BookShelf 3DS bitmap CJK font atlas.")
    ap.add_argument("--out", type=Path, default=ROOT,
                    help="output project root (default: 3dsbook)")
    ap.add_argument("--em-size", type=int, default=16,
                    help="font em size in px used for rasterisation (default 16)")
    ap.add_argument("--supersample", type=int, default=2, choices=(1, 2, 3, 4),
                    help="render at N*cell then Lanczos downscale (default 2)")
    ap.add_argument("--format", default="la8",
                    choices=("la8", "rgba4444"),
                    help="tex3ds texture format (default la8)")
    ap.add_argument("--refresh", action="store_true",
                    help="refetch the stylesheet and every slice")
    ap.add_argument("--latin-raise", type=int, default=1,
                    help="raise proportional (ASCII/Latin) glyphs by N px inside\n                         the cell so their descenders are not clipped by the\n                         16 px cell (CJK stays on the typographic baseline)")
    ap.add_argument("--tex3ds", default=None, help="path to tex3ds.exe")
    ap.add_argument("--no-tex3ds", action="store_true",
                    help="only write .t3s, do not compile .t3x")
    ap.add_argument("--dry-run", action="store_true",
                    help="acquire fonts and print coverage metrics only")
    args = ap.parse_args(argv)

    out: Path = args.out.resolve()
    gfx_dir = out / "gfx"
    inc_dir = out / "include"
    src_dir = out / "source"
    for d in (gfx_dir, inc_dir, src_dir, out / "romfs" / "gfx",
              FONT_SRC, out / "assets" / "font_src"):
        d.mkdir(parents=True, exist_ok=True)

    charset, counts = build_charset()
    log(f"charset: {len(charset)} unique codepoints "
        f"(ascii {counts['ascii']}, gb2312 {counts['gb2312']} "
        f"[{counts['gb2312_hanzi']} hanzi + {counts['gb2312_symbols']} symbols], "
        f"kana {counts['kana']}, cjk-punct {counts['cjk_punct']}, "
        f"fullwidth {counts['fullwidth']}, latin1 {counts['latin1']}, "
        f"symbols {counts['symbols']})")

    charset_set = set(charset)
    # ---- primary font: Noto Sans SC (Google Fonts woff2 slices) ----
    faces = load_or_fetch_css(args.refresh)
    fonts = acquire_slices(faces, charset_set, args.refresh, PRIMARY_SLUG)
    if not fonts:
        sys.exit("no usable Noto Sans SC slices")
    primary_infos = load_cmaps(fonts)
    baseline, top_ratio = compute_baseline(primary_infos)
    infos = primary_infos
    assign = assign_coverage(infos, charset)
    log(f"Noto Sans SC: {len(assign)}/{len(charset)} codepoints")

    # ---- fallback families: only for codepoints the primary font lacks ----
    family_slugs = [PRIMARY_SLUG]
    fallback_counts: dict[str, int] = {}
    for fam_slug, fam_url in FALLBACK_FAMILIES:
        still = [cp for cp in charset if cp not in assign]
        if not still:
            break
        try:
            fam_faces = load_or_fetch_css(args.refresh, fam_url, fam_slug)
        except SystemExit:
            raise
        except Exception as exc:  # noqa: BLE001
            log(f"{fam_slug}: stylesheet unavailable ({exc}); skipped")
            continue
        fam_fonts = acquire_slices(fam_faces, set(still), args.refresh, fam_slug)
        if not fam_fonts:
            log(f"{fam_slug}: no slice covers the remaining codepoints")
            continue
        offset = len(infos)
        infos.extend(load_cmaps(fam_fonts))
        gained = 0
        for cp in still:
            for k in range(offset, len(infos)):
                if (cp in infos[k]["cmap"]
                        and range_covers(infos[k]["ranges"], cp)):
                    assign[cp] = k
                    gained += 1
                    break
            else:
                for k in range(offset, len(infos)):
                    if cp in infos[k]["cmap"]:
                        assign[cp] = k
                        gained += 1
                        break
        if gained:
            family_slugs.append(fam_slug)
            fallback_counts[fam_slug] = gained
        log(f"{fam_slug}: +{gained} fallback glyphs "
            f"({len(charset) - len(assign)} still missing)")
    missing = [cp for cp in charset if cp not in assign]
    log(f"coverage: {len(assign)}/{len(charset)} codepoints, "
        f"{len(missing)} missing")
    if missing:
        log("missing (no fetched font has these): " + ", ".join(
            "U+%04X(%s)" % (cp, unicodedata.name(chr(cp), "?"))
            for cp in missing[:48]))

    if args.dry_run:
        log("dry run: stopping before rasterisation")
        return 0

    gb_all = set()
    gb_symbols = set()
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes((hi, lo)).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1:
                gb_all.add(ord(ch))
                if hi <= 0xA9:
                    gb_symbols.add(ord(ch))

    # codepoints we actually render, sorted
    render_cps = [cp for cp in charset if cp in assign]
    if len(render_cps) > MAX_SHEETS * CELLS_PER_SHEET:
        sys.exit(f"{len(render_cps)} glyphs do not fit in "
                 f"{MAX_SHEETS} x {COLS}x{ROWS} sheets; narrow the charset")

    get_font_ss = make_font_loader()
    font_ss_px = args.em_size * args.supersample
    font_prop_px = 16                       # ASCII advance measured at 16 px

    # per-sheet alpha accumulators
    import numpy as np
    sheets_needed = (len(render_cps) + CELLS_PER_SHEET - 1) // CELLS_PER_SHEET
    sheet_alpha = [np.zeros((COLS * CELL, COLS * CELL), dtype=np.uint8)
                   for _ in range(sheets_needed)]

    glyphs: list[dict] = []
    clipped_ink: list[int] = []
    squeezed = 0
    adv_by_cp: dict[int, int] = {}

    font_objects: dict[int, tuple[ImageFont.FreeTypeFont, ImageFont.FreeTypeFont]] = {}

    def fonts_for(fi: int):
        if fi not in font_objects:
            path = infos[fi]["path"]
            font_objects[fi] = (get_font_ss(path, font_ss_px),
                                get_font_ss(path, font_prop_px))
        return font_objects[fi]

    for n, cp in enumerate(render_cps):
        ch = chr(cp)
        fi = assign[cp]
        f_ss, f_prop = fonts_for(fi)
        fullwidth = is_fullwidth(cp, gb_symbols, gb_all)
        if fullwidth:
            adv = CELL
        else:
            try:
                advance = f_prop.getlength(ch)
            except Exception:  # noqa: BLE001
                advance = float(CELL)
            adv = max(4, min(CELL, int(round(advance))))
        adv_by_cp[cp] = adv
        # Latin/ASCII glyphs may be raised so their descenders survive the cell
        # (CJK, kana, fullwidth forms and symbols keep the typographic baseline)
        latin_like = (cp < 0x200 and not fullwidth)
        py_base = baseline - args.latin_raise if latin_like else baseline

        cell, bbox = render_cell(f_ss, ch, py_base, args.supersample)
        if cell is not None and not fullwidth:
            old = cell
            cell = squeeze_to_advance(cell, adv)
            if cell is not old:
                squeezed += 1
        if cell is None:
            cell = Image.new("L", (CELL, CELL), 0)
            cell_arr = np.zeros((CELL, CELL), dtype=np.uint8)
        else:
            if bbox is not None:
                # ink box in cell px (top/bottom relative to the baseline)
                ink_top = py_base + bbox[1] / args.supersample
                ink_bot = py_base + bbox[3] / args.supersample
                if ink_top < -0.05 or ink_bot > CELL + 0.05:
                    clipped_ink.append(cp)
            cell_arr = np.asarray(cell)

        sheet = n // CELLS_PER_SHEET
        cell_idx = n % CELLS_PER_SHEET
        col = cell_idx % COLS
        row = cell_idx // COLS
        sheet_alpha[sheet][row * CELL:(row + 1) * CELL,
                          col * CELL:(col + 1) * CELL] = cell_arr
        glyphs.append({"cp": cp, "sheet": sheet, "cell": cell_idx, "adv": adv})

        if (n + 1) % 1000 == 0:
            log(f"rasterised {n + 1}/{len(render_cps)} glyphs")

    # texture PNGs: white RGB everywhere, coverage in alpha
    png_paths = []
    for i, alpha in enumerate(sheet_alpha):
        h, w = alpha.shape
        rgba = np.empty((h, w, 4), dtype=np.uint8)
        rgba[:, :, 0:3] = 255
        rgba[:, :, 3] = alpha
        png = gfx_dir / f"cjk_{i}.png"
        Image.fromarray(rgba, "RGBA").save(png, optimize=True)
        write_t3s(gfx_dir / f"cjk_{i}.t3s", png.name, args.format)
        png_paths.append(str(png))
        log(f"wrote {png.name} ({png.stat().st_size / 1024:.0f} KiB, "
            f"{sheets_needed} sheet(s))")

    write_map_header(inc_dir / "cjk_font_map.h", len(glyphs))
    write_map_source(src_dir / "cjk_font_map.c", glyphs)
    log(f"wrote include/cjk_font_map.h ({len(glyphs)} glyphs) and "
        f"source/cjk_font_map.c")

    t3x_paths: list[str] = []
    tex3ds = None if args.no_tex3ds else find_tex3ds(args.tex3ds)
    if tex3ds is None and not args.no_tex3ds:
        log("WARNING: tex3ds.exe not found; .t3x textures were not compiled "
            "(build.py compiles gfx/*.t3s)")
    if tex3ds is not None:
        t3x_paths = run_tex3ds(tex3ds, gfx_dir, out / "romfs" / "gfx",
                               sheets_needed, args.format)

    # how many glyphs came from which font family (primary = Noto Sans SC)
    family_counts: dict[str, int] = {}
    for idx in assign.values():
        fam = infos[idx]["family"]
        family_counts[fam] = family_counts.get(fam, 0) + 1

    report = {
        "generator": "tools/make_font_atlas.py",
        "font": {
            "family": "Noto Sans SC",
            "weight": 400,
            "license": "SIL Open Font License 1.1",
            "source": "Google Fonts CSS2 woff2 slices",
            "stylesheet": CSS_URL,
            "slices_in_stylesheet": len(faces),
            "slices_used": len(fonts),
            "fallback_families": family_slugs[1:],
            "family_counts": family_counts,
            "fallback_counts": fallback_counts,
        },
        "atlas": {
            "cell": CELL,
            "cols": COLS,
            "rows": ROWS,
            "cell_px": CELL,
            "sheets": sheets_needed,
            "texture_w": COLS * CELL,
            "texture_h": ROWS * CELL,
            "format": args.format,
            "em_px": args.em_size,
            "supersample": args.supersample,
            "baseline_px": baseline,
            "latin_raise_px": args.latin_raise,
            "typo_ascender_em": round(top_ratio, 4),
        },
        "charset": counts,
        "coverage": {
            "requested": len(charset),
            "glyphs": len(glyphs),
            "missing": len(missing),
            "missing_sample": missing[:64],
            "missing_all": missing,
            "squeezed_advance": squeezed,
            "ink_outside_cell": len(set(clipped_ink)),
        },
        "outputs": {
            "png": png_paths,
            "t3s": [str(gfx_dir / f"cjk_{i}.t3s")
                    for i in range(sheets_needed)],
            "t3x": t3x_paths,
            "header": str(inc_dir / "cjk_font_map.h"),
            "source": str(src_dir / "cjk_font_map.c"),
        },
        "glyphs": glyphs,
    }
    report_dirs = {out / "assets" / "font_src"}
    if out == ROOT:
        report_dirs.add(ROOT / "_artifacts")
    for d in report_dirs:
        d.mkdir(parents=True, exist_ok=True)
        (d / "atlas_report.json").write_text(
            json.dumps(report, ensure_ascii=False, separators=(",", ":")),
            encoding="utf-8")
        (d / "font-report.json").write_text(
            json.dumps(report, ensure_ascii=False, separators=(",", ":")),
            encoding="utf-8")

    log("done")
    log(f"  glyphs           : {len(glyphs)} "
        f"(missing {len(missing)})")
    log(f"  atlas            : {sheets_needed} x "
        f"{COLS * CELL}x{ROWS * CELL} {args.format}")
    log(f"  em size          : {args.em_size}px, supersample "
        f"{args.supersample}, baseline {baseline}px")
    log(f"  gfx              : {gfx_dir}")
    log(f"  map              : {inc_dir / 'cjk_font_map.h'}")
    log(f"  report           : {out / 'assets' / 'font_src' / 'atlas_report.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
