"""Build the 14,016-byte SMDH (HOME-menu icon/banner metadata).

v1.7.1: this is the REAL fix for the long-standing "HOME icon is black" bug.
Two layout mistakes in the previous hand-written SMDH:
  1. icon blocks were swapped: SMDH stores the **24x24 small icon first at
     0x2040 (0x480 bytes)** and the **48x48 large icon at 0x24C0 (0x1200)**;
  2. icon pixels are stored **8x8 Morton-tiled RGB565**, not linear row-major
     (verified byte-exactly against the known-good `.\\dist\\iphone-duo.smdh`).
Also the application-settings block (0x2008..0x2040) was all zeros; the real
format needs region-lockout 0xFFFFFFFF and flags 0x00000141 (Visible |
RatingRequired | RecordUsage) like every working title.

Layout (little endian):
  0x0000 u32 magic 'SMDH', 0x0004 u16 version=0, 0x0006 u16 reserved=0
  0x0008 16 x { u16 short[64]; u16 long[128]; u16 publisher[64]; } (0x200/lang)
  0x2008 application settings (0x38 bytes; see SETTINGS below)
  0x2040 small icon 24x24 RGB565, tiled (0x0480 bytes)
  0x24C0 large icon 48x48 RGB565, tiled (0x1200 bytes)
Total 0x36C0 = 14016 bytes.

Usage:
  python .\\tools\\make_smdh.py [icon.png] [out.smdh]
"""
import struct
import sys

from PIL import Image

LANGS = ["JP", "EN", "FR", "DE", "IT", "ES", "ZH", "KO", "NL", "PT", "RU", "TW",
         "ZHCN", "KR", "ZHTW", "ZHHK"]


def tables():
    t = {}
    t["JP"] = ("本棚", "EPUB/TXT/CBZ 電子書籍リーダー", "BookShelf 3DS")
    for lang in ("EN", "FR", "DE", "IT", "ES", "NL", "PT", "RU", "KO"):
        t[lang] = ("BookShelf", "E-book reader: EPUB / TXT / CBZ", "BookShelf 3DS")
    for lang in ("ZH", "TW", "ZHCN", "ZHTW", "ZHHK"):
        t[lang] = ("轻书架", "EPUB/TXT/CBZ 轻小说阅读器", "BookShelf 3DS")
    t["KR"] = ("BookShelf", "E-book reader: EPUB / TXT / CBZ", "BookShelf 3DS")
    return t


def u16_fixed(s, units):
    b = s.encode("utf-16-le")
    b = b[: units * 2]
    b += b"\x00" * (units * 2 - len(b))
    return b


def _morton_xy(i):
    """8x8 tile-local Morton index -> (dx, dy)."""
    x = y = 0
    for bit in range(3):
        x |= ((i >> (2 * bit)) & 1) << bit
        y |= ((i >> (2 * bit + 1)) & 1) << bit
    return x, y


def rgb565_tiled(im):
    """Convert a PIL image (multiple of 8 px) to 3DS 8x8 Morton-tiled RGB565."""
    w, h = im.size
    assert w % 8 == 0 and h % 8 == 0
    px = im.load()
    out = bytearray()
    for ty in range(h // 8):
        for tx in range(w // 8):
            for i in range(64):
                dx, dy = _morton_xy(i)
                r, g, b = px[tx * 8 + dx, ty * 8 + dy]
                v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
                out += struct.pack("<H", v)
    return bytes(out)


def settings_block():
    """0x2008..0x2040, byte-for-byte the same field values as working titles."""
    b = bytes.fromhex("a0a000a0a000a0a0a0a0a00000000000")
    b += struct.pack("<I", 0xFFFFFFFF)   # 0x2018 region lockout (all regions)
    b += struct.pack("<I", 0)            # 0x201C matchmaker id
    b += struct.pack("<Q", 0)            # 0x2020 matchmaker bit id
    b += struct.pack("<I", 0x00000141)   # 0x2028 flags: Visible|RatingRequired|RecordUsage
    b += bytes([0, 0, 0, 0])             # 0x202C EULA minor/major + reserved
    b += struct.pack("<I", 0)            # 0x2030 optimal frame
    b += struct.pack("<I", 0)            # 0x2034 CEC id
    b += b"\x00" * 8                     # 0x2038..0x2040 reserved
    assert len(b) == 0x2040 - 0x2008, hex(len(b))
    return b


def main():
    icon = sys.argv[1] if len(sys.argv) > 1 else r".\build-assets\icon.png"
    out = sys.argv[2] if len(sys.argv) > 2 else r".\build-assets\bookshelf.smdh"
    t = tables()
    buf = bytearray()
    buf += b"SMDH"
    buf += struct.pack("<HH", 0, 0)
    for lang in LANGS:
        short, long_, pub = t[lang]
        buf += u16_fixed(short, 64)
        buf += u16_fixed(long_, 128)
        buf += u16_fixed(pub, 64)
    assert len(buf) == 0x2008, hex(len(buf))
    buf += settings_block()
    im = Image.open(icon).convert("RGB")
    small = im.resize((24, 24), Image.LANCZOS)
    large = im.resize((48, 48), Image.LANCZOS)
    small_block = rgb565_tiled(small)
    large_block = rgb565_tiled(large)
    assert len(small_block) == 0x480, hex(len(small_block))
    assert len(large_block) == 0x1200, hex(len(large_block))
    buf += small_block                 # 0x2040 small 24x24 first
    buf += large_block                 # 0x24C0 large 48x48
    assert len(buf) == 0x36C0, hex(len(buf))
    with open(out, "wb") as f:
        f.write(buf)
    print("SMDH ->", out, len(buf), "bytes")
    print("  small icon @0x2040 (24x24 tiled), large icon @0x24C0 (48x48 tiled),"
          " region lockout 0xFFFFFFFF, flags 0x141")


if __name__ == "__main__":
    main()
