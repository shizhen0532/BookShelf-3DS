"""v1.8: rebuild build-assets/bookshelf.smdh from the OFFICIAL smdhtool output.

build.py step [4/5] runs devkitPro's `smdhtool` on the 48x48 icon.png and writes
`bookshelf.smdh` in the project root.  That file already has the canonical icon
layout (24x24 @0x2040 / 48x48 @0x24C0, 8x8 Morton-tiled RGB565) and application
settings.  This script keeps those bytes untouched and only rewrites the
16 language title blocks so the HOME / hbmenu entries stay multilingual
(JP 本棚 / EN+EU BookShelf / ZH 轻书架 ...).

Usage:
  python .\\tools\\make_smdh_from_tool.py
"""
import struct
import sys
from pathlib import Path

ROOT = Path(r".")
TOOL_SMDH = ROOT / "bookshelf.smdh"
OUT = ROOT / "build-assets" / "bookshelf.smdh"

LANGS = ["JP", "EN", "FR", "DE", "IT", "ES", "ZH", "KO", "NL", "PT", "RU",
         "TW", "ZHCN", "KR", "ZHTW", "ZHHK"]


def tables():
    t = {}
    t["JP"] = ("本棚", "EPUB/TXT/CBZ 電子書籍リーダー", "BookShelf 3DS")
    for lang in ("EN", "FR", "DE", "IT", "ES", "NL", "PT", "RU", "KO", "KR"):
        t[lang] = ("BookShelf", "E-book reader: EPUB / TXT / CBZ",
                   "BookShelf 3DS")
    for lang in ("ZH", "TW", "ZHCN", "ZHTW", "ZHHK"):
        t[lang] = ("轻书架", "EPUB/TXT/CBZ 轻小说阅读器", "BookShelf 3DS")
    return t


def u16_fixed(s: str, units: int) -> bytes:
    b = s.encode("utf-16-le")
    b = b[: units * 2]
    return b + b"\x00" * (units * 2 - len(b))


def main() -> int:
    if not TOOL_SMDH.exists():
        print("missing smdhtool SMDH:", TOOL_SMDH, file=sys.stderr)
        return 2
    smdh = bytearray(TOOL_SMDH.read_bytes())
    if len(smdh) != 0x36C0 or smdh[:4] != b"SMDH":
        print("unexpected SMDH file (need 14016 B / SMDH magic)", file=sys.stderr)
        return 2
    t = tables()
    for idx, lang in enumerate(LANGS):
        short, long_, pub = t[lang]
        base = 0x8 + idx * 0x200
        smdh[base:base + 0x80] = u16_fixed(short, 64)
        smdh[base + 0x80:base + 0x180] = u16_fixed(long_, 128)
        smdh[base + 0x180:base + 0x200] = u16_fixed(pub, 64)
    # sanity: icon blocks + settings untouched
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(bytes(smdh))
    print(f"SMDH -> {OUT} {len(smdh)} bytes "
          f"(smdhtool icons kept @0x2040/0x24C0, 16 language titles patched)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
