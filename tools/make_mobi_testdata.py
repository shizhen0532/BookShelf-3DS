#!/usr/bin/env python3
"""Generate deterministic MOBI test books for the BookShelf 3DS format layer.

Output: <project root>/testdata/mobi/  (.\\testdata\\mobi)

  * 轻小说示例_星空之约.mobi      PalmDOC (compression=2), UTF-8, 3 chapters
                                  (<h1>), 1 inline image (recindex 00001) and a
                                  JPEG cover (EXTH 201), 2-3 text records.
                                  Expected parser result: BOOK_MOBI, chapters=3,
                                  flow images=1, cover=JPEG 300x400.
  * 无压缩示例_鲸鱼女仆.mobi     compression=1 (stored), UTF-8, 2 chapters,
                                  1 inline JPEG, PNG cover, and the UTF-8 text is
                                  deliberately split MID-CHARACTER across text
                                  records (tests the parser's UTF-8 carry).
                                  Expected: chapters=2, flow images=1, PNG cover.
  * CP1252示例_WhaleShelf.mobi   PalmDOC (compression=2), text encoding=1252,
                                  English text with accented characters, 2
                                  chapters, 1 inline image, JPEG cover.
                                  Expected: chapters=2, flow images=1, cover=JPEG.

The generator is pure Python (struct + Pillow for the cover/illustration art) and
does NOT need any third-party MOBI tool.  After writing the files it runs an
independent Python parser over them (`parse_mobi`) and verifies:
  - PalmDB header / record table / record 0 / MOBI header / EXTH structure,
  - PalmDOC compression round-trips (compress -> decompress == source),
  - the decompressed text stream == the original HTML byte-for-byte,
  - a record-by-record decode with a UTF-8 carry reproduces the text (this is
    exactly what source/doc_mobi.c does for split sequences),
  - every <h1> heading and every <img recindex=...> resolves as expected,
  - the EXTH 201 cover record really is a decodable JPEG/PNG image,
  - the EXTH 100/503 author/title decode to the expected UTF-8 strings.

Regenerate:  python tools\\make_mobi_testdata.py
Check only:  python tools\\make_mobi_testdata.py --check
"""
from __future__ import annotations

import io
import os
import re
import struct
import sys

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError as exc:  # pragma: no cover
    print("Pillow is required:", exc)
    raise

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "testdata", "mobi")

FONT_CANDIDATES = [
    r"C:\Windows\Fonts\Noto Sans SC (TrueType).otf",
    r"C:\Windows\Fonts\NotoSansSC-Regular.otf",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simhei.ttf",
    r"C:\Windows\Fonts\Deng.ttf",
    r"C:\Windows\Fonts\arial.ttf",
]

# ---------------------------------------------------------------------------
# text content (keep in sync with the expected results table in docs/FORMATS.md)
# ---------------------------------------------------------------------------
CN_PARAS = [
    "夜空中的星辰像被谁轻轻洒落的银砂，铺满了整片天穹。她仰起头，数到第七颗的时候，风正好吹过屋顶。",
    "她把那本旧书翻到最后一页，指尖停在褪色的插图边缘。纸页发出细微的沙沙声，像有人在她耳边轻声说话。",
    "风从山谷里穿过，带着松脂和雪水的气息，吹动了窗前的风铃。铃声断断续续，把整个下午敲得很长。",
    "列车沿着海边缓缓前行，车窗上凝着细小的水珠，一滴一滴滑落。远处的灯塔刚刚亮起，像一枚别在暮色上的银针。",
    "图书馆的钟停在三点十七分，没有人打算去修，时间仿佛被折叠起来。她坐在最里面的座位，读着一本没有结尾的书。",
    "雨点落在铁皮屋檐上，节奏细密而固执，像在替谁数着心跳。屋檐下的猫缩成一团，把尾巴卷成一只圆圆的问号。",
    "少年在河堤上奔跑，书包带子拍打着后背，影子被夕阳拉得很长。他停下来喘气的时候，对岸的灯一盏一盏亮了。",
    "灯塔的光每隔十二秒扫过海面一次，照亮了归航的桅杆。守塔人把这一天写进日志，字迹被海风吹得有些歪斜。",
    "云层裂开一道缝，阳光像瀑布一样倾泻下来，落在翻开的书页上。她伸手去接，掌心里只留下一小片温暖。",
    "她合上笔记本，发现封面上落了一层薄薄的灰，像落了一层旧时光。桌角的咖啡早就凉了，杯沿画着一圈浅浅的褐色。",
    "旧唱机的唱针落下去，沙沙的底噪先于旋律抵达耳朵。那首曲子缓慢得像一条河，把房间里的灰尘都唱得发亮。",
    "他数着台阶往上走，每一级都比想象中更陡。钟楼的门虚掩着，里面传出齿轮咬合的咔哒声，像时间在咀嚼什么。",
    "海鸟掠过礁石，在灰色的天空下划出一道白线，又消失在天际。潮水退去后，沙地上留下密密麻麻的小孔和贝壳。",
    "故事总是从一句漫不经心的问候开始，然后慢慢长成一片海。多年以后再回想，才发现那天其实没有任何预兆。",
    "月光沿着窗棂爬进来，在地板上画出整齐的格子。她赤着脚踩过去，凉意从脚心一直升到心里，像一小口井水。",
    "集市散去以后，街道上只剩下被踩碎的菜叶和纸屑。卖花的老人在收摊，把最后一枝白玫瑰插进自行车前的铁筐。",
    "他翻遍所有的抽屉，也没找到那张褪色的车票。窗外的梧桐叶落了一地，颜色从金黄慢慢变成褐色，像一封迟到的信。",
    "炉火噼啪作响，把两人的影子投在斑驳的墙上。茶壶盖轻轻跳动，热气在灯下升起，又很快散在黑暗里。",
    "她终于明白，有些告别在说出口之前就已经完成。于是她只是笑了笑，把书签夹回原来的那一页，然后起身离开。",
    "清晨的雾把整条街都泡成了浅蓝色，远处的屋顶像漂在海面上的小岛。邮差推着车穿过雾气，车铃响了两声就不见了。",
    "信封上的邮戳已经模糊，只剩下半枚月亮的图案。他把信纸展开又折好，最后放回信封，塞进了书架上最厚的那本书里。",
    "码头上的汽笛响过三遍，最后一班渡船离岸时，岸上的人还站在原地挥手。水面的涟漪一圈圈追上倒影，又把它揉碎。",
    "雪停的清晨，整个世界安静得能听见冰面开裂的声音。她在窗上呵了一口气，画了一只歪歪扭扭的小鲸鱼。",
    "地图的折痕里藏着一块从未被标记的海域，他用铅笔沿着海岸线描了一遍，仿佛这样就能抵达那里。",
]

CN_CHAPTERS = [
    ("第一章 星空之约", CN_PARAS[0:12] + [
        "&nbsp;她在页边写道：&ldquo;星之轨迹&rdquo; &amp; &ldquo;海的尽头&rdquo;"
        "&#x2014;两行小字，被岁月磨得很淡。&lt;注&gt;",
    ]),
    ("第二章 雾中的钟楼", CN_PARAS[12:24]),
    ("第三章 旧书与海", CN_PARAS[0:6] + CN_PARAS[18:24]),
]

EN_CHAPTERS = [
    ("Chapter One — The Whale", [
        "The lighthouse keeper wrote in his journal: \u201cCaf\u00e9 at dawn, "
        "na\u00efve gulls on the railing, and a whale that never sleeps.\u201d "
        "Every page smelled of salt and old paper; the ink had faded to a "
        "gentle sepia, but the words were still warm.",
        "He turned the page and found a map of a coastline that did not exist. "
        "The bay was drawn in blue ink, and someone had written \u201cVoil\u00e0\u201d "
        "in the margin with a very small hand.",
        "Outside the window the sea moved like a slow sentence, one wave after "
        "another, and the lighthouse beam swept across the water every twelve "
        "seconds, exactly on time.",
        "In the morning the keeper made coffee and read the last entry again. "
        "The whale had been sighted near the reef, and the gulls were gone, "
        "but the bookshelf was still full of quiet books.",
    ]),
    ("Chapter Two — Whale Shelf", [
        "Voil\u00e0, she said, and the bookshelf opened like a pair of wings. "
        "Somewhere below the harbour a whale sang a note that made the windows "
        "shiver, and the whole library held its breath.",
        "The shelves were full of stories about the sea: shipwrecks, lighthouses, "
        "maps with missing corners, and a novel about a whale who wanted to be "
        "a bookshelf when it grew up.",
        "She took down the oldest volume and found a pressed flower between the "
        "pages. It was blue, the colour of a winter morning, and it still "
        "smelled faintly of salt.",
        "The end.",
    ]),
]

TEST_AUTHOR = "BookShelf 格式层"
TEST_AUTHOR_EN = "BookShelf Formats"


# ---------------------------------------------------------------------------
# art (deterministic, Pillow only)
# ---------------------------------------------------------------------------
def load_font(size: int):
    for path in FONT_CANDIDATES:
        if os.path.exists(path):
            try:
                return ImageFont.truetype(path, size)
            except OSError:
                continue
    return ImageFont.load_default()


def _draw_bg(draw, w, h, top, bottom):
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3))
        draw.line([(0, y), (w, y)], fill=c)


def _save_image(im: Image.Image, fmt: str, **kwargs) -> bytes:
    buf = io.BytesIO()
    im.save(buf, format=fmt, **kwargs)
    return buf.getvalue()


def make_cover_jpeg(title_lines, caption, size=(300, 400)) -> bytes:
    w, h = size
    im = Image.new("RGB", size, (250, 246, 238))
    d = ImageDraw.Draw(im)
    _draw_bg(d, w, h, (238, 244, 252), (206, 220, 244))
    # rounded card
    d.rounded_rectangle([14, 14, w - 14, h - 14], radius=18, fill=(252, 250, 246),
                        outline=(96, 116, 196), width=3)
    f_big = load_font(30)
    f_mid = load_font(18)
    y = 60
    for line in title_lines:
        try:
            tw = d.textlength(line, font=f_big)
        except Exception:
            tw = len(line) * 20
        d.text(((w - tw) / 2, y), line, font=f_big, fill=(38, 44, 70))
        y += 46
    d.line([(44, y + 6), (w - 44, y + 6)], fill=(96, 116, 196), width=2)
    y += 30
    try:
        tw = d.textlength(caption, font=f_mid)
    except Exception:
        tw = len(caption) * 12
    d.text(((w - tw) / 2, y), caption, font=f_mid, fill=(96, 116, 196))
    # simple whale-ish silhouette
    cx, cy = w // 2, h - 96
    d.ellipse([cx - 62, cy - 26, cx + 44, cy + 26], fill=(64, 92, 160))
    d.polygon([(cx + 40, cy - 4), (cx + 86, cy - 34), (cx + 82, cy + 4)],
              fill=(64, 92, 160))
    d.ellipse([cx - 44, cy - 12, cx - 30, cy - 2], fill=(252, 250, 246))
    d.ellipse([cx - 40, cy - 8, cx - 34, cy - 2], fill=(30, 36, 60))
    d.text((w // 2 - 34, h - 40), "MOBI TEST", font=load_font(14),
           fill=(120, 132, 164))
    return _save_image(im, "JPEG", quality=88, optimize=False)


def make_cover_png(title_lines, caption, size=(320, 400)) -> bytes:
    w, h = size
    im = Image.new("RGB", size, (252, 248, 240))
    d = ImageDraw.Draw(im)
    _draw_bg(d, w, h, (252, 236, 226), (232, 214, 236))
    d.rounded_rectangle([14, 14, w - 14, h - 14], radius=18, fill=(255, 253, 250),
                        outline=(196, 150, 96), width=3)
    f_big = load_font(28)
    y = 58
    for line in title_lines:
        try:
            tw = d.textlength(line, font=f_big)
        except Exception:
            tw = len(line) * 18
        d.text(((w - tw) / 2, y), line, font=f_big, fill=(70, 46, 38))
        y += 44
    d.line([(40, y + 4), (w - 40, y + 4)], fill=(196, 150, 96), width=2)
    try:
        tw = d.textlength(caption, font=load_font(16))
    except Exception:
        tw = len(caption) * 10
    d.text(((w - tw) / 2, y + 24), caption, font=load_font(16), fill=(150, 100, 70))
    d.rectangle([50, h - 150, w - 50, h - 60], fill=(240, 224, 206))
    d.text((70, h - 110), "PNG COVER", font=load_font(20), fill=(120, 84, 60))
    return _save_image(im, "PNG")


def make_illustration_png(caption, size=(400, 300)) -> bytes:
    w, h = size
    im = Image.new("RGB", size, (240, 246, 252))
    d = ImageDraw.Draw(im)
    _draw_bg(d, w, h, (226, 238, 252), (196, 214, 244))
    d.rounded_rectangle([12, 12, w - 12, h - 12], radius=16, fill=(250, 252, 255),
                        outline=(96, 116, 196), width=3)
    f = load_font(40)
    try:
        tw = d.textlength(caption, font=f)
    except Exception:
        tw = len(caption) * 30
    d.text(((w - tw) / 2, 80), caption, font=f, fill=(38, 44, 70))
    d.line([(70, 170), (w - 70, 170)], fill=(96, 116, 196), width=3)
    d.text((70, 200), "MOBI inline image", font=load_font(22), fill=(96, 116, 196))
    return _save_image(im, "PNG")


def make_illustration_jpeg(caption, size=(360, 270)) -> bytes:
    w, h = size
    im = Image.new("RGB", size, (252, 246, 238))
    d = ImageDraw.Draw(im)
    _draw_bg(d, w, h, (250, 240, 230), (226, 230, 246))
    d.rounded_rectangle([10, 10, w - 10, h - 10], radius=14, fill=(255, 253, 250),
                        outline=(150, 160, 200), width=3)
    f = load_font(34)
    try:
        tw = d.textlength(caption, font=f)
    except Exception:
        tw = len(caption) * 22
    d.text(((w - tw) / 2, 70), caption, font=f, fill=(60, 60, 90))
    d.text((40, h - 70), "JPEG inline image", font=load_font(20),
           fill=(150, 160, 200))
    return _save_image(im, "JPEG", quality=88, optimize=False)


# ---------------------------------------------------------------------------
# PalmDOC LZ77 (compression=2) - encoder + reference decoder
# ---------------------------------------------------------------------------
MAX_DIST = 2047


def palmdoc_compress(data: bytes) -> bytes:
    """Greedy PalmDOC LZ77 encoder (matches the decoder in source/doc_mobi.c)."""
    out = bytearray()
    n = len(data)
    index: dict[bytes, list[int]] = {}
    i = 0

    def register(k: int) -> None:
        if k + 2 < n:
            key = data[k:k + 3]
            lst = index.get(key)
            if lst is None:
                index[key] = [k]
            else:
                lst.append(k)
                if len(lst) > 24:
                    lst.pop(0)

    while i < n:
        best_len = 0
        best_dist = 0
        if i + 2 < n:
            for j in reversed(index.get(data[i:i + 3], ())):
                dist = i - j
                if dist <= 0 or dist > MAX_DIST:
                    continue
                length = 0
                while length < 10 and i + length < n and data[j + length] == data[i + length]:
                    length += 1
                if length > best_len:
                    best_len = length
                    best_dist = dist
                    if best_len == 10:
                        break
        if best_len >= 3:
            m = ((best_dist & 0x7FF) << 3) | (best_len - 3)
            out.append(0x80 | (m >> 8))
            out.append(m & 0xFF)
            for k in range(i, i + best_len):
                register(k)
            i += best_len
            continue
        b = data[i]
        if b == 0x20 and i + 1 < n and 0x40 <= data[i + 1] <= 0x7F:
            out.append(data[i + 1] ^ 0x80)      # space + char
            register(i)
            i += 2
        elif b == 0x00 or 0x09 <= b <= 0x7F:
            out.append(b)                        # literal (0x00 / 0x09..0x7F)
            register(i)
            i += 1
        else:
            out.append(0x01)                     # literal run of length 1
            out.append(b)
            register(i)
            i += 1
    return bytes(out)


def palmdoc_decompress(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        b = data[i]
        i += 1
        if 0x01 <= b <= 0x08:
            if i + b > n:
                raise ValueError("truncated literal run")
            out += data[i:i + b]
            i += b
        elif b <= 0x7F:
            out.append(b)
        elif b <= 0xBF:
            if i >= n:
                raise ValueError("truncated back-reference")
            m = (b << 8) | data[i]
            i += 1
            dist = (m >> 3) & 0x7FF
            length = (m & 0x07) + 3
            if dist == 0 or dist > len(out):
                raise ValueError("invalid back-reference distance")
            for _ in range(length):
                out.append(out[-dist])
        else:
            out.append(0x20)
            out.append(b ^ 0x80)
    return bytes(out)


# ---------------------------------------------------------------------------
# MOBI writer
# ---------------------------------------------------------------------------
MOBI_HDR_LEN = 232
PALMDOC_HDR_LEN = 16


def _exth_record(kind: int, data: bytes) -> bytes:
    return struct.pack(">II", kind, len(data) + 8) + data


def _raw_name(enc: str, text: str) -> bytes:
    try:
        return text.encode(enc)
    except UnicodeEncodeError:
        return text.encode(enc, "replace")


def build_mobi(*, title: str, author: str, html: str, encoding: int = 65001,
               compression: int = 2, images=(), cover_index=None,
               thumbnail_index=None, record_size: int = 4096,
               split_mid_char: bool = False) -> bytes:
    enc = "utf-8" if encoding == 65001 else "cp1252"
    text = html.encode(enc)

    # --- split the HTML into text records (each compressed independently) ---
    chunks: list[bytes] = []
    if split_mid_char:
        for start in range(0, len(text), record_size):
            chunks.append(text[start:start + record_size])
    else:
        cur = bytearray()
        for ch in html:
            cb = ch.encode(enc)
            if cur and len(cur) + len(cb) > record_size:
                chunks.append(bytes(cur))
                cur = bytearray()
            cur += cb
        if cur:
            chunks.append(bytes(cur))
    if not chunks:
        chunks = [b""]

    text_records = [palmdoc_compress(c) if compression == 2 else c for c in chunks]
    first_image = 1 + len(chunks)

    # --- EXTH ---
    exth_recs = []
    if author:
        exth_recs.append(_exth_record(100, _raw_name(enc, author)))
    exth_recs.append(_exth_record(503, _raw_name(enc, title)))
    if cover_index is not None:
        exth_recs.append(_exth_record(201, struct.pack(">I", cover_index)))
    if thumbnail_index is not None:
        exth_recs.append(_exth_record(202, struct.pack(">I", thumbnail_index)))
    exth_body = b"".join(exth_recs)
    exth = (b"EXTH" + struct.pack(">II", 12 + len(exth_body), len(exth_recs)) +
            exth_body)

    name_bytes = _raw_name(enc, title)
    name_off = PALMDOC_HDR_LEN + MOBI_HDR_LEN + len(exth)

    # --- MOBI header (232 bytes, MOBI6) ---
    mobi = bytearray(MOBI_HDR_LEN)

    def put(fmt: str, off: int, *vals) -> None:
        struct.pack_into(">" + fmt, mobi, off, *vals)

    put("4s", 0, b"MOBI")
    put("I", 0x04, MOBI_HDR_LEN)          # header length
    put("I", 0x08, 2)                     # MOBI type = Mobipocket book
    put("I", 0x0C, encoding)              # text encoding
    put("I", 0x10, 0x4D4F4249)            # unique id ("MOBI")
    put("I", 0x14, 6)                     # file version = 6 (MOBI6)
    for off in range(0x18, 0x3C, 4):      # absent index records
        put("I", off, 0xFFFFFFFF)
    put("I", 0x40, first_image + len(images))   # first non-book index
    put("I", 0x44, name_off)              # full name offset
    put("I", 0x48, len(name_bytes))       # full name length
    put("I", 0x4C, 0)                     # locale
    put("I", 0x50, 0)                     # input language
    put("I", 0x54, 0)                     # output language
    put("I", 0x58, 6)                     # minimum version
    put("I", 0x5C, first_image)           # first image record
    put("I", 0x60, 0xFFFFFFFF)            # HUFF record offset (none)
    put("I", 0x64, 0)                     # HUFF record count
    put("I", 0x68, 0)                     # HUFF table offset
    put("I", 0x6C, 0)                     # HUFF table length
    put("I", 0x70, 0x40)                  # EXTH flags: EXTH header present
    # 0x74..0x93: 32 unknown bytes (zero)
    put("I", 0x94, 0xFFFFFFFF)            # DRM offset (none)
    put("I", 0x98, 0)                     # DRM count
    put("I", 0x9C, 0)                     # DRM size
    put("I", 0xA0, 0)                     # DRM flags
    put("H", 0xAC, 1)                     # first content record
    put("H", 0xAE, len(chunks))           # last content record
    put("I", 0xE0, 0)                     # extra record data flags
    put("I", 0xE4, 0xFFFFFFFF)            # NCX index offset (none)

    # --- PalmDOC header (16 bytes) ---
    palmdoc = struct.pack(">HHIHHHH", compression, 0, len(text), len(chunks),
                          record_size, 0, 0)

    # --- record 0 ---
    record0 = bytearray(palmdoc + bytes(mobi) + exth + name_bytes)
    while len(record0) % 4:
        record0.append(0)

    records = [bytes(record0)] + text_records + [bytes(im) for im in images]
    records.append(b"\xE9\x8E\r\n")       # EOF record

    # --- PalmDB container ---
    num_records = len(records)
    info_size = 8 * num_records
    cursor = 78 + info_size + 2           # + 2-byte gap before the first record
    offsets = []
    for rec in records:
        offsets.append(cursor)
        cursor += len(rec)

    pdb = bytearray(78)
    pdb[0:14] = b"BookShelf MOBI"
    struct.pack_into(">H", pdb, 32, 0)    # attributes
    struct.pack_into(">H", pdb, 34, 0)    # version
    struct.pack_into(">I", pdb, 36, 0)    # creation date
    struct.pack_into(">I", pdb, 40, 0)    # modification date
    struct.pack_into(">I", pdb, 44, 0)    # backup date
    struct.pack_into(">I", pdb, 48, 0)    # modification number
    struct.pack_into(">I", pdb, 52, 0)    # appInfoID
    struct.pack_into(">I", pdb, 56, 0)    # sortInfoID
    pdb[60:64] = b"BOOK"
    pdb[64:68] = b"MOBI"
    struct.pack_into(">I", pdb, 68, 1)    # uniqueIDseed
    struct.pack_into(">I", pdb, 72, 0)    # nextRecordListID
    struct.pack_into(">H", pdb, 76, num_records)

    table = bytearray()
    for i, off in enumerate(offsets):
        table += struct.pack(">I", off) + bytes([0]) + struct.pack(">I", i)[1:4]

    return bytes(pdb) + bytes(table) + b"\x00\x00" + b"".join(records)


# ---------------------------------------------------------------------------
# independent parser + validators
# ---------------------------------------------------------------------------
def _u16(b: bytes, o: int) -> int:
    return struct.unpack_from(">H", b, o)[0]


def _u32(b: bytes, o: int) -> int:
    return struct.unpack_from(">I", b, o)[0]


def _cp1252_decode(data: bytes) -> str:
    return data.decode("cp1252", "replace")


def decode_records_incremental(chunks, encoding: int) -> str:
    """Mirror the C parser: decode each record, carrying split UTF-8 bytes."""
    if encoding != 65001:
        return "".join(_cp1252_decode(c) for c in chunks)
    out = []
    carry = b""
    for chunk in chunks:
        data = carry + chunk
        carry = b""
        i = 0
        while i < len(data):
            b = data[i]
            if b < 0x80:
                out.append(chr(b))
                i += 1
                continue
            if 0xC2 <= b <= 0xDF:
                need = 2
            elif 0xE0 <= b <= 0xEF:
                need = 3
            elif 0xF0 <= b <= 0xF4:
                need = 4
            else:
                out.append("\ufffd")
                i += 1
                continue
            if i + need > len(data):
                carry = data[i:]
                break
            out.append(data[i:i + need].decode("utf-8", "replace"))
            i += need
    if carry:
        out.append("\ufffd")
    return "".join(out)


def parse_mobi(data: bytes) -> dict:
    """Independent parser of the generated container (not the C code)."""
    if len(data) < 78:
        raise ValueError("file too short")
    num = _u16(data, 76)
    if not 2 <= num <= 32768:
        raise ValueError("bad record count")
    offsets = [_u32(data, 78 + i * 8) for i in range(num)]
    if offsets[0] < 78 + 8 * num or offsets != sorted(offsets):
        raise ValueError("bad record offset table")
    recs = []
    for i, off in enumerate(offsets):
        end = offsets[i + 1] if i + 1 < num else len(data)
        recs.append(data[off:end])

    r0 = recs[0]
    if r0[16:20] != b"MOBI":
        raise ValueError("missing MOBI identifier")
    compression = _u16(r0, 0)
    text_length = _u32(r0, 4)
    text_records = _u16(r0, 8)
    record_size = _u16(r0, 10)
    encryption = _u16(r0, 12)
    hdr_len = _u32(r0, 20)
    if hdr_len not in (232, 264):
        raise ValueError("unexpected MOBI header length")
    encoding = _u32(r0, 16 + 0x0C)
    version = _u32(r0, 16 + 0x14)
    first_image = _u32(r0, 16 + 0x5C)
    exth_flags = _u32(r0, 16 + 0x70)
    name_off = _u32(r0, 16 + 0x44)
    name_len = _u32(r0, 16 + 0x48)

    exth: dict[int, bytes] = {}
    exth_off = 16 + hdr_len
    if exth_flags & 0x40:
        if r0[exth_off:exth_off + 4] != b"EXTH":
            raise ValueError("EXTH flag set but no EXTH magic")
        count = _u32(r0, exth_off + 8)
        p = exth_off + 12
        for _ in range(count):
            kind = _u32(r0, p)
            ln = _u32(r0, p + 4)
            if ln < 8:
                raise ValueError("bad EXTH record length")
            exth[kind] = r0[p + 8:p + ln]
            p += ln
    name_bytes = r0[name_off:name_off + name_len]

    if not 1 <= text_records < num:
        raise ValueError("bad text record count")
    raw_chunks = []
    for i in range(1, text_records + 1):
        chunk = recs[i]
        if compression == 2:
            chunk = palmdoc_decompress(chunk)
        elif compression != 1:
            raise ValueError("unsupported compression in test data")
        raw_chunks.append(chunk)
    raw = b"".join(raw_chunks)[:text_length]

    return {
        "num_records": num,
        "records": recs,
        "compression": compression,
        "text_length": text_length,
        "text_records": text_records,
        "record_size": record_size,
        "encryption": encryption,
        "encoding": encoding,
        "version": version,
        "first_image": first_image,
        "exth": exth,
        "full_name_bytes": name_bytes,
        "raw_chunks": raw_chunks,
        "raw": raw,
    }


def _decode_meta(info: dict, raw: bytes) -> str:
    if info["encoding"] == 65001:
        return raw.decode("utf-8", "replace")
    return _cp1252_decode(raw)


def summarize_html(html_text: str) -> dict:
    chapters = []
    for m in re.finditer(r"<h([1-6])[^>]*>(.*?)</h\1>", html_text, re.S | re.I):
        chapters.append(re.sub(r"<[^>]+>", "", m.group(2)).strip())
    images = [int(m.group(1)) for m in
              re.finditer(r"<img\b[^>]*\brecindex\s*=\s*[\"']?(\d+)",
                          html_text, re.I)]
    return {"chapters": chapters, "recindices": images}


def _image_magic(data: bytes) -> str | None:
    if data[:3] == b"\xFF\xD8\xFF":
        return "JPEG"
    if data[:4] == b"\x89PNG":
        return "PNG"
    return None


def validate(path: str, spec: dict) -> list[str]:
    """Returns a list of problems (empty == OK)."""
    problems: list[str] = []
    data = open(path, "rb").read()
    try:
        info = parse_mobi(data)
    except Exception as exc:  # noqa: BLE001 - report all checker errors
        return [f"parse error: {exc}"]

    if info["version"] != 6:
        problems.append(f"expected MOBI6 (version 6), got {info['version']}")
    if info["encryption"] != 0:
        problems.append("encryption flag set")
    if info["compression"] != spec["compression"]:
        problems.append(f"compression {info['compression']} != {spec['compression']}")
    if info["encoding"] != spec["encoding"]:
        problems.append(f"encoding {info['encoding']} != {spec['encoding']}")

    html = spec["html"]
    enc_name = "utf-8" if spec["encoding"] == 65001 else "cp1252"
    expected_raw = html.encode(enc_name)
    if info["raw"] != expected_raw:
        problems.append(f"text stream mismatch ({len(info['raw'])} vs "
                        f"{len(expected_raw)} bytes)")
    else:
        # record-by-record decode with a UTF-8 carry must rebuild the HTML;
        # this is the exact situation the C parser handles across records.
        rebuilt = decode_records_incremental(info["raw_chunks"], spec["encoding"])
        if rebuilt != html:
            problems.append("record-by-record decode did not reproduce the HTML")

    meta_title = _decode_meta(info, info["exth"].get(503, b""))
    if meta_title != spec["title"]:
        problems.append(f"EXTH 503 title {meta_title!r} != {spec['title']!r}")
    meta_author = _decode_meta(info, info["exth"].get(100, b""))
    if meta_author != spec["author"]:
        problems.append(f"EXTH 100 author {meta_author!r} != {spec['author']!r}")
    full_name = _decode_meta(info, info["full_name_bytes"])
    if full_name != spec["title"]:
        problems.append(f"full name {full_name!r} != {spec['title']!r}")

    summary = summarize_html(html)
    if summary["chapters"] != spec["chapters"]:
        problems.append(f"<h1> headings {summary['chapters']} != {spec['chapters']}")
    if len(summary["recindices"]) != len(spec["images"]):
        problems.append("inline image count mismatch")

    # every <img recindex> must point at the expected image record
    first_image = info["first_image"]
    for k, recindex in enumerate(summary["recindices"]):
        rec = first_image + recindex
        if rec >= info["num_records"]:
            problems.append(f"recindex {recindex} -> record {rec} out of range")
            continue
        magic = _image_magic(info["records"][rec])
        if magic != spec["image_magic"][k % len(spec["image_magic"])]:
            problems.append(f"recindex {recindex} -> record {rec} is {magic}")

    # cover: EXTH 201, JPEG/PNG magic and Pillow-decodable
    cover_off = info["exth"].get(201)
    if cover_off is None:
        problems.append("EXTH 201 cover offset missing")
    else:
        cover_rec = first_image + _u32(cover_off, 0)
        if cover_rec >= info["num_records"]:
            problems.append("cover record out of range")
        else:
            cover_bytes = info["records"][cover_rec]
            magic = _image_magic(cover_bytes)
            if magic != spec["cover_format"]:
                problems.append(f"cover record is {magic}, expected "
                                f"{spec['cover_format']}")
            else:
                import io
                try:
                    with Image.open(io.BytesIO(cover_bytes)) as im:
                        im.load()
                        if im.size != spec["cover_size"]:
                            problems.append(f"cover size {im.size} != "
                                            f"{spec['cover_size']}")
                except Exception as exc:  # noqa: BLE001
                    problems.append(f"cover does not decode: {exc}")

    print(f"[ok] {os.path.basename(path)}")
    print(f"     size={len(data)} B  records={info['num_records']}  "
          f"text_records={info['text_records']}  "
          f"compression={info['compression']}  encoding={info['encoding']}  "
          f"text={info['text_length']} B")
    print(f"     title={spec['title']!r}  author={spec['author']!r}  "
          f"chapters={len(summary['chapters'])}  "
          f"flow_images={len(summary['recindices'])}  "
          f"cover={spec['cover_format']} {spec['cover_size'][0]}x"
          f"{spec['cover_size'][1]}  first_image_record={first_image}")
    return problems


# ---------------------------------------------------------------------------
# test book definitions
# ---------------------------------------------------------------------------
def build_html(chapters, *, illustration_recindex=None, illustration_alt=""):
    parts = ["<html><head><title>ignored title</title>"
             "<style>p { margin: 0; }</style></head><body>"]
    parts.append("<!-- generated by tools/make_mobi_testdata.py -->")
    for idx, (heading, paras) in enumerate(chapters):
        parts.append("<mbp:pagebreak/>")
        parts.append(f"<h1>{heading}</h1>")
        for k, para in enumerate(paras):
            parts.append(f"<p>{para}</p>")
            if illustration_recindex is not None and idx == 0 and k == 0:
                parts.append(
                    f'<p><img recindex="{illustration_recindex:05d}" '
                    f'alt="{illustration_alt}"/></p>')
    parts.append("</body></html>")
    return "".join(parts)


def main() -> int:
    check_only = "--check" in sys.argv
    os.makedirs(OUT, exist_ok=True)

    cn_cover = make_cover_jpeg(["星空之约", "MOBI 测试样书"], "PalmDOC · UTF-8")
    cn_ill = make_illustration_png("插图 一")
    nc_cover = make_cover_png(["鲸鱼女仆", "无压缩示例"], "compression = 1")
    nc_ill = make_illustration_jpeg("插图 二")
    en_cover = make_cover_jpeg(["Whale Shelf", "CP1252 Sample"], "encoding = 1252")
    en_ill = make_illustration_png("Illustration One")

    cn_html = build_html(CN_CHAPTERS, illustration_recindex=1,
                         illustration_alt="插图一")
    nc_html = build_html(CN_CHAPTERS[:2], illustration_recindex=1,
                         illustration_alt="插图二")
    en_html = build_html(EN_CHAPTERS, illustration_recindex=1,
                         illustration_alt="Illustration")

    specs = [
        {
            "file": "轻小说示例_星空之约.mobi",
            "title": "轻小说示例：星空之约",
            "author": TEST_AUTHOR,
            "html": cn_html,
            "encoding": 65001,
            "compression": 2,
            "cover_format": "JPEG",
            "cover_size": (300, 400),
            "chapters": [h for h, _ in CN_CHAPTERS],
            "images": [cn_ill],
            "image_magic": ["PNG"],
            "kw": dict(images=[cn_cover, cn_ill], cover_index=0,
                       record_size=4096),
        },
        {
            "file": "无压缩示例_鲸鱼女仆.mobi",
            "title": "无压缩示例：鲸鱼女仆",
            "author": TEST_AUTHOR,
            "html": nc_html,
            "encoding": 65001,
            "compression": 1,
            "cover_format": "PNG",
            "cover_size": (320, 400),
            "chapters": [h for h, _ in CN_CHAPTERS[:2]],
            "images": [nc_ill],
            "image_magic": ["JPEG"],
            "kw": dict(images=[nc_cover, nc_ill], cover_index=0,
                       split_mid_char=True, record_size=1024),
        },
        {
            "file": "CP1252示例_WhaleShelf.mobi",
            "title": "Whale Shelf Café",
            "author": TEST_AUTHOR_EN,
            "html": en_html,
            "encoding": 1252,
            "compression": 2,
            "cover_format": "JPEG",
            "cover_size": (300, 400),
            "chapters": [h for h, _ in EN_CHAPTERS],
            "images": [en_ill],
            "image_magic": ["PNG"],
            "kw": dict(images=[en_cover, en_ill], cover_index=0,
                       record_size=1024),
        },
    ]

    failures = 0
    for spec in specs:
        path = os.path.join(OUT, spec["file"])
        if not check_only:
            data = build_mobi(title=spec["title"], author=spec["author"],
                              html=spec["html"], encoding=spec["encoding"],
                              compression=spec["compression"],
                              images=spec["kw"]["images"],
                              cover_index=spec["kw"].get("cover_index"),
                              record_size=spec["kw"].get("record_size", 4096),
                              split_mid_char=spec["kw"].get("split_mid_char",
                                                            False))
            with open(path, "wb") as f:
                f.write(data)
        if not os.path.exists(path):
            print(f"[FAIL] missing {path} (run without --check first)")
            failures += 1
            continue
        problems = validate(path, spec)
        for p in problems:
            print(f"[FAIL] {spec['file']}: {p}")
        failures += len(problems)

    # sanity check the PalmDOC encoder on some tricky byte patterns too
    for sample in (b"abcabcabcabc", b"\x00\x01\x02\x80\xbf\xc0\xff" * 40,
                   bytes(range(256)) * 8):
        try:
            if palmdoc_decompress(palmdoc_compress(sample)) != sample:
                print("[FAIL] PalmDOC round-trip on synthetic sample")
                failures += 1
        except ValueError as exc:
            print(f"[FAIL] PalmDOC round-trip error: {exc}")
            failures += 1

    if failures:
        print(f"\n{failures} check(s) FAILED")
        return 1
    print(f"\nall checks passed ({len(specs)} MOBI files in "
          f"{os.path.relpath(OUT, ROOT)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
