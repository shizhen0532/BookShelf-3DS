"""Dump SMDH per-language entries (correct interleaved layout)."""
import sys

b = open(sys.argv[1], "rb").read()
print("size", len(b), "magic", b[:4])
LANGS = ["JP", "EN", "FR", "DE", "IT", "ES", "ZH", "KO", "NL", "PT", "RU", "TW",
         "ZHCN", "KR", "ZHTW", "ZHHK"]


def u16str(off, units):
    return b[off:off + units * 2].decode("utf-16-le", errors="replace").split("\x00")[0]


base = 0x08
for i, lang in enumerate(LANGS):
    e = base + i * 0x200
    short = u16str(e, 64)
    long_ = u16str(e + 0x80, 128)
    pub = u16str(e + 0x180, 64)
    if short or long_ or pub:
        print(f"{i:2d} {lang:5s} short={ascii(short)} long={ascii(long_)} pub={ascii(pub)}")
