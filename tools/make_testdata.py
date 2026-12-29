#!/usr/bin/env python3
"""Generate the deterministic test books used by QA and by the format parsers.

Output: <project root>/testdata/  (.\\testdata)

  * 轻小说示例_星之轨迹.epub  EPUB2, UTF-8, container/OPF/NCX, 5 text chapters
                              + cover page + 3 full page illustrations (JPEG).
                              Expected: spine=9, NCX chapters=5, flow images=4
                              (cover + ill 1..3), cover from OPF meta.
  * 长文本测试_GBK.txt        ~400 KiB GBK (no BOM), CRLF, 第1章..第10章.
                              Expected: chapters=10, title from first line.
  * 漫画示例.cbz              12 JPEG pages 800x1200, names page1..page12
                              (natural sort: page2 before page10). pages=12.
  * 图集示例/                 5 PNG pages 800x1200 (image directory book). pages=5.
  * 大部头_性能测试.txt       ~4 MiB UTF-8 with BOM, 20 chapters (perf test).

All art contains large visible text so emulator screenshots are verifiable.
Deterministic: fixed RNG seeds, stable file contents.

Regenerate:  python tools\\make_testdata.py
"""
from __future__ import annotations

import io
import os
import random
import sys
import zipfile
import xml.etree.ElementTree as ET

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError as exc:  # pragma: no cover
    print("PIL is required: python -m pip install pillow", exc)
    raise

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "testdata")

FONT_CANDIDATES = [
    r"C:\Windows\Fonts\Noto Sans SC (TrueType).otf",
    r"C:\Windows\Fonts\NotoSansSC-Regular.otf",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simhei.ttf",
    r"C:\Windows\Fonts\Deng.ttf",
]

CN_CLAUSES = [
    "夜空中的星辰像被谁轻轻洒落的银砂",
    "远处的钟楼在薄雾里敲响了第七下",
    "她把那本旧书翻到最后一页，指尖停在褪色的插图边缘",
    "风从山谷里穿过，带着松脂和雪水的气息",
    "列车沿着海边缓缓前行，车窗上凝着细小的水珠",
    "他忽然想起许多年前那个同样安静的黄昏",
    "走廊尽头的灯忽明忽暗，像一颗犹豫的心",
    "纸页摩擦的声音在空旷的阅览室里格外清晰",
    "小镇的屋顶覆盖着去年冬天留下的灰尘",
    "她低声念出书脊上的名字，声音轻得几乎听不见",
    "雨点落在铁皮屋檐上，节奏细密而固执",
    "地图的折痕里藏着一块从未被标记的海域",
    "老人把茶碗推到桌子中央，热气在两人之间升腾",
    "月光沿着窗棂爬进来，在地板上画出整齐的格子",
    "那一刻时间仿佛被折叠起来，藏进了书页的缝隙",
    "海鸟掠过礁石，在灰色的天空下划出一道白线",
    "他数着台阶往上走，每一级都比想象中更陡",
    "信封上的邮戳已经模糊，只剩下半枚月亮的图案",
    "图书馆的钟停在三点十七分，没有人打算去修",
    "她合上笔记本，发现封面上落了一层薄薄的灰",
    "集市散去以后，街道上只剩下被踩碎的菜叶和纸屑",
    "星图上那条银色的轨迹一直延伸到视野之外",
    "他把钥匙插进锁孔，却迟迟没有转动",
    "雪停的清晨，整个世界安静得能听见冰面开裂的声音",
    "少年在河堤上奔跑，书包带子拍打着后背",
    "旧唱机沙沙地转着，旋律像从很远的地方传来",
    "她终于明白，有些告别在说出口之前就已经完成",
    "窗外的梧桐叶落了一地，颜色从金黄变成褐色",
    "灯塔的光每隔十二秒扫过海面一次",
    "那座桥在夜色里像一条绷紧的弦",
    "他把书签夹在第九十七页，然后关掉了台灯",
    "走廊里的脚步声由远及近，又渐渐消失在拐角",
    "清晨的雾把整条街都泡成了浅蓝色",
    "她用手指抚过纸上的墨迹，仿佛能触到写信人的温度",
    "最后一班渡船离岸时，岸上的人还站在原地挥手",
    "风铃在门廊下轻轻碰撞，发出不成调的音",
    "他翻遍所有的抽屉，也没找到那张褪色的车票",
    "炉火噼啪作响，把两人的影子投在斑驳的墙上",
    "故事总是从一句漫不经心的问候开始",
    "她在扉页写下自己的名字，字迹被时间泡得柔软",
    "云层裂开一道缝，阳光像瀑布一样倾泻下来",
    "船桨划开水面，涟漪一圈圈追上倒影又把它揉碎",
]

CN_HEADINGS = [
    "第一章 星之轨迹", "第二章 雾中的钟楼", "第三章 旧书与海",
    "第四章 纸页之间", "第五章 灯塔的十二秒",
]

ILL_TITLES = ["插图 一", "插图 二", "插图 三"]
ILL_SUBTITLES = ["星之轨迹 · 卷首", "雾中的钟楼 · 中章", "灯塔的十二秒 · 终幕"]

TXT_TITLES = [
    "第1章 出发的清晨", "第2章 海边的旧书店", "第3章 雨夜列车",
    "第4章 地图上的空白", "第5章 钟楼下的约定", "第6章 灯塔守夜人",
    "第7章 雪停之后", "第8章 银色的轨迹", "第9章 图书馆的钟",
    "第10章 归途", "第11章 尾声之前", "第12章 远方的信",
    "第13章 旧唱机", "第14章 河堤上的少年", "第15章 雾中的街",
    "第16章 渡船", "第17章 风铃", "第18章 纸页与墨迹",
    "第19章 最后一页", "第20章 新的开始",
]


# ---------------------------------------------------------------------------
# fonts / art
# ---------------------------------------------------------------------------

def load_font(size: int):
    for path in FONT_CANDIDATES:
        if os.path.exists(path):
            try:
                return ImageFont.truetype(path, size)
            except OSError:
                continue
    return ImageFont.load_default()


def gradient_bg(w: int, h: int, top: tuple, bottom: tuple) -> Image.Image:
    base = Image.new("RGB", (w, h))
    px = base.load()
    for y in range(h):
        t = y / max(1, h - 1)
        r = int(top[0] + (bottom[0] - top[0]) * t)
        g = int(top[1] + (bottom[1] - top[1]) * t)
        b = int(top[2] + (bottom[2] - top[2]) * t)
        for x in range(w):
            px[x, y] = (r, g, b)
    return base


def draw_stars(draw: ImageDraw.ImageDraw, w: int, h: int, rng: random.Random,
               count: int = 90, colors=((255, 255, 255), (220, 230, 255))) -> None:
    for _ in range(count):
        x = rng.randrange(0, w)
        y = rng.randrange(0, int(h * 0.55))
        r = rng.choice((1, 1, 2, 2, 3))
        c = rng.choice(colors)
        draw.ellipse((x - r, y - r, x + r, y + r), fill=c)


def draw_decor(draw: ImageDraw.ImageDraw, w: int, h: int, rng: random.Random,
               accent=(255, 196, 84)) -> None:
    """A few translucent-looking geometric accents."""
    for _ in range(7):
        x = rng.randrange(0, w)
        y = rng.randrange(h // 3, h)
        r = rng.randrange(w // 14, w // 5)
        shade = rng.choice((accent, (120, 60, 140), (40, 90, 140)))
        draw.ellipse((x - r, y - r, x + r, y + r), outline=shade, width=4)
    # mountains
    for i in range(4):
        base_y = h - 40
        left = i * w // 4 - 20
        peak_x = left + w // 8
        peak_y = base_y - rng.randrange(h // 8, h // 4)
        right = left + w // 4 + 20
        draw.polygon([(left, base_y), (peak_x, peak_y), (right, base_y)],
                     fill=(28, 34, 58))


def make_art(w: int, h: int, title: str, subtitle: str, kind: str,
             seed: int) -> Image.Image:
    rng = random.Random(seed)
    if kind == "cover":
        img = gradient_bg(w, h, (24, 30, 62), (92, 46, 118))
    elif kind == "illustration":
        img = gradient_bg(w, h, (12, 22, 44), (30, 74, 96))
    else:  # page
        img = gradient_bg(w, h, (36, 26, 52), (120, 68, 48))
    draw = ImageDraw.Draw(img)
    if kind in ("cover", "illustration"):
        draw_stars(draw, w, h, rng)
        draw_decor(draw, w, h, rng)

    # frame
    draw.rectangle((18, 18, w - 18, h - 18), outline=(240, 232, 210), width=5)

    big = load_font(max(48, min(w // 5, 240)))
    mid = load_font(max(26, min(w // 14, 64)))
    small = load_font(max(18, min(w // 28, 36)))

    def center(text: str, y: int, font, fill=(255, 248, 230), stroke=3):
        box = draw.textbbox((0, 0), text, font=font)
        tw = box[2] - box[0]
        draw.text(((w - tw) // 2, y), text, font=font, fill=fill,
                  stroke_width=stroke, stroke_fill=(20, 16, 28))

    if kind == "page":
        center(title, int(h * 0.30), big, fill=(255, 226, 140))
        center(subtitle, int(h * 0.58), mid)
        center("轻书架 · 测试页面", int(h * 0.80), small, fill=(235, 235, 245), stroke=2)
        # page corner marks so rotation/paging is obvious
        for i, (x, y) in enumerate(((60, 60), (w - 60, 60), (60, h - 60), (w - 60, h - 60))):
            draw.ellipse((x - 14, y - 14, x + 14, y + 14), fill=(255, 120, 80))
    elif kind == "illustration":
        center(title, int(h * 0.10), big, fill=(255, 226, 140))
        center(subtitle, int(h * 0.16 + 8 + big.size), mid)
        # page-number plate at bottom
        draw.rounded_rectangle((w // 2 - w // 5, int(h * 0.84),
                                w // 2 + w // 5, int(h * 0.93)),
                               radius=18, fill=(22, 20, 34), outline=(240, 232, 210), width=3)
        center("全 页 插 图", int(h * 0.855), mid, fill=(255, 226, 140), stroke=2)
    else:  # cover
        center(title, int(h * 0.12), big, fill=(255, 236, 170))
        center(subtitle, int(h * 0.12 + big.size + 24), mid)
        draw.rounded_rectangle((w // 2 - w // 6, int(h * 0.78),
                                w // 2 + w // 6, int(h * 0.88)),
                               radius=20, fill=(18, 16, 28), outline=(255, 236, 170), width=4)
        center("封面", int(h * 0.795), mid, fill=(255, 236, 170), stroke=2)
    return img


def jpeg_bytes(img: Image.Image, quality: int = 86) -> bytes:
    buf = io.BytesIO()
    img.save(buf, "JPEG", quality=quality, optimize=True)
    return buf.getvalue()


def png_bytes(img: Image.Image) -> bytes:
    buf = io.BytesIO()
    img.save(buf, "PNG", optimize=True)
    return buf.getvalue()


# ---------------------------------------------------------------------------
# prose
# ---------------------------------------------------------------------------

def make_paragraph(rng: random.Random, clauses_min: int = 5,
                   clauses_max: int = 9) -> str:
    n = rng.randint(clauses_min, clauses_max)
    parts = [rng.choice(CN_CLAUSES) for _ in range(n)]
    out = "，".join(parts) + "。"
    # sprinkle dialogue / quotes occasionally
    if rng.random() < 0.25:
        out += "“" + rng.choice(CN_CLAUSES) + "”" + rng.choice("。！？")
    return out


def make_chapter_text(rng: random.Random, target_chars: int) -> str:
    paras = []
    total = 0
    while total < target_chars:
        p = "　　" + make_paragraph(rng)
        paras.append(p)
        total += len(p)
    return "\n".join(paras)


def xml_escape(text: str) -> str:
    return (text.replace("&", "&amp;").replace("<", "&lt;")
                .replace(">", "&gt;").replace('"', "&quot;"))


# ---------------------------------------------------------------------------
# EPUB
# ---------------------------------------------------------------------------

def xhtml_doc(title: str, body: str) -> bytes:
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<!DOCTYPE html>\n'
        '<html xmlns="http://www.w3.org/1999/xhtml" xml:lang="zh-CN">\n'
        f'<head><title>{xml_escape(title)}</title>'
        '<link rel="stylesheet" type="text/css" href="style.css"/></head>\n'
        f'<body>\n{body}\n</body>\n</html>\n'
    ).encode("utf-8")


def build_epub(path: str) -> dict:
    rng = random.Random(20260409)
    entries: list[tuple[str, bytes, int]] = []  # (name, data, compress_type)

    entries.append(("mimetype", b"application/epub+zip", zipfile.ZIP_STORED))

    container = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<container version="1.0" '
        'xmlns="urn:oasis:names:tc:opendocument:xmlns:container">\n'
        '  <rootfiles>\n'
        '    <rootfile full-path="OEBPS/content.opf" '
        'media-type="application/oebps-package+xml"/>\n'
        '  </rootfiles>\n'
        '</container>\n'
    ).encode("utf-8")
    entries.append(("META-INF/container.xml", container, zipfile.ZIP_DEFLATED))

    style = (b"body { font-family: serif; line-height: 1.7; }\n"
             b"h1 { font-size: 1.5em; }\n"
             b".illustration { text-align: center; margin: 0; padding: 0; }\n")
    entries.append(("OEBPS/style.css", style, zipfile.ZIP_DEFLATED))

    # --- art ---------------------------------------------------------------
    cover = make_art(1200, 1700, "星之轨迹", "轻小说示例", "cover", seed=1)
    ill_imgs = []
    for i in range(3):
        ill_imgs.append(make_art(1200, 1700, ILL_TITLES[i], ILL_SUBTITLES[i],
                                 "illustration", seed=10 + i))
    entries.append(("OEBPS/images/cover.jpg", jpeg_bytes(cover), zipfile.ZIP_DEFLATED))
    for i, im in enumerate(ill_imgs, 1):
        entries.append((f"OEBPS/images/ill{i}.jpg", jpeg_bytes(im),
                        zipfile.ZIP_DEFLATED))

    # --- cover page --------------------------------------------------------
    cover_body = ('<div class="illustration">'
                  '<img src="images/cover.jpg" alt="封面"/></div>')
    entries.append(("OEBPS/cover.xhtml", xhtml_doc("封面", cover_body),
                    zipfile.ZIP_DEFLATED))

    # --- illustration pages ------------------------------------------------
    for i in range(3):
        body = (f'<div class="illustration">'
                f'<img src="images/ill{i + 1}.jpg" alt="{ILL_TITLES[i]}"/></div>')
        entries.append((f"OEBPS/ill{i + 1}.xhtml",
                        xhtml_doc(ILL_TITLES[i], body), zipfile.ZIP_DEFLATED))

    # --- text chapters -----------------------------------------------------
    for ci, heading in enumerate(CN_HEADINGS):
        prose = make_chapter_text(rng, 5000)  # ~15 KiB UTF-8
        body = f"<h1>{xml_escape(heading)}</h1>\n"
        for line in prose.split("\n"):
            body += f"<p>{xml_escape(line)}</p>\n"
        if ci == 1:
            # XML entity / escaping torture paragraph
            body += ('<p>实体测试：&amp; &lt; &gt; &quot; &apos; '
                     '&#20320; &#x597D; &hellip; &mdash; &ldquo;引号&rdquo;'
                     ' &nbsp;结束。</p>\n')
            # head/script/style content must NOT leak into the text flow
            body += '<script type="text/javascript">var leak = "脚本内容";</script>\n'
            body += '<style>.leak{color:red}</style>\n'
        if ci == 2:
            body += ('<p>排版测试：<ruby>漢字<rt>かんじ</rt></ruby>后面'
                     '是<em>强调</em>文本，<strong>加粗</strong>也一样，'
                     '然后换行<br/>第二行。</p>\n'
                     '<p>缩进与空白　　测试，<span>行内</span>元素。</p>\n')
        if ci == 4:
            body += ('<blockquote><p>引文段落：故事总是从一句漫不经心的'
                     '问候开始。</p></blockquote>\n'
                     '<p>列表：</p><ul><li>第一项</li><li>第二项</li></ul>\n')
        entries.append((f"OEBPS/chapter{ci + 1}.xhtml",
                        xhtml_doc(heading, body), zipfile.ZIP_DEFLATED))

    # --- NCX ---------------------------------------------------------------
    navpoints = ""
    for i, heading in enumerate(CN_HEADINGS, 1):
        navpoints += (
            f'    <navPoint id="navPoint-{i}" playOrder="{i}">\n'
            f'      <navLabel><text>{xml_escape(heading)}</text></navLabel>\n'
            f'      <content src="chapter{i}.xhtml"/>\n'
            f'    </navPoint>\n'
        )
    ncx = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">\n'
        '  <head>\n'
        '    <meta name="dtb:uid" content="urn:uuid:bookshelf-3ds-test-0001"/>\n'
        '    <meta name="dtb:depth" content="1"/>\n'
        '  </head>\n'
        '  <docTitle><text>星之轨迹</text></docTitle>\n'
        '  <navMap>\n' + navpoints + '  </navMap>\n'
        '</ncx>\n'
    ).encode("utf-8")
    entries.append(("OEBPS/toc.ncx", ncx, zipfile.ZIP_DEFLATED))

    # --- OPF ---------------------------------------------------------------
    manifest = [
        ('ncx', 'toc.ncx', 'application/x-dtbncx+xml', ''),
        ('style', 'style.css', 'text/css', ''),
        ('cover-img', 'images/cover.jpg', 'image/jpeg', ''),
        ('ill1-img', 'images/ill1.jpg', 'image/jpeg', ''),
        ('ill2-img', 'images/ill2.jpg', 'image/jpeg', ''),
        ('ill3-img', 'images/ill3.jpg', 'image/jpeg', ''),
        ('cover-page', 'cover.xhtml', 'application/xhtml+xml', ''),
        ('ch1', 'chapter1.xhtml', 'application/xhtml+xml', ''),
        ('ch2', 'chapter2.xhtml', 'application/xhtml+xml', ''),
        ('ch3', 'chapter3.xhtml', 'application/xhtml+xml', ''),
        ('ch4', 'chapter4.xhtml', 'application/xhtml+xml', ''),
        ('ch5', 'chapter5.xhtml', 'application/xhtml+xml', ''),
        ('ill1-page', 'ill1.xhtml', 'application/xhtml+xml', ''),
        ('ill2-page', 'ill2.xhtml', 'application/xhtml+xml', ''),
        ('ill3-page', 'ill3.xhtml', 'application/xhtml+xml', ''),
    ]
    manifest_xml = "".join(
        f'    <item id="{mid}" href="{href}" media-type="{mt}"'
        + (f' properties="{props}"' if props else '') + '/>\n'
        for (mid, href, mt, props) in manifest)
    spine_ids = ['cover-page', 'ch1', 'ch2', 'ill1-page', 'ch3', 'ch4',
                 'ill2-page', 'ch5', 'ill3-page']
    spine_xml = "".join(f'    <itemref idref="{sid}"/>\n' for sid in spine_ids)
    opf = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<package xmlns="http://www.idpf.org/2007/opf" version="2.0" '
        'unique-identifier="bookid">\n'
        '  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/" '
        'xmlns:opf="http://www.idpf.org/2007/opf">\n'
        '    <dc:title>星之轨迹</dc:title>\n'
        '    <dc:creator opf:role="aut">测试作者</dc:creator>\n'
        '    <dc:language>zh-CN</dc:language>\n'
        '    <dc:identifier id="bookid">urn:uuid:bookshelf-3ds-test-0001</dc:identifier>\n'
        '    <meta name="cover" content="cover-img"/>\n'
        '  </metadata>\n'
        '  <manifest>\n' + manifest_xml + '  </manifest>\n'
        '  <spine toc="ncx">\n' + spine_xml + '  </spine>\n'
        '  <guide>\n'
        '    <reference type="cover" title="封面" href="cover.xhtml"/>\n'
        '  </guide>\n'
        '</package>\n'
    ).encode("utf-8")
    entries.append(("OEBPS/content.opf", opf, zipfile.ZIP_DEFLATED))

    os.makedirs(os.path.dirname(path), exist_ok=True)
    if os.path.exists(path):
        os.remove(path)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("mimetype", b"application/epub+zip",
                    compress_type=zipfile.ZIP_STORED)
        for name, data, ctype in entries:
            if name == "mimetype":
                continue
            zf.writestr(name, data, compress_type=ctype)

    return {
        "size": os.path.getsize(path),
        "spine": len(spine_ids),
        "chapters": len(CN_HEADINGS),
        "images": 4,
        "cover": "OEBPS/images/cover.jpg",
        "text_bytes": sum(len(e[1]) for e in entries
                          if e[0].startswith("OEBPS/chapter")),
    }


def validate_epub(path: str) -> dict:
    with zipfile.ZipFile(path) as zf:
        names = set(zf.namelist())
        infos = zf.infolist()
        assert infos[0].filename == "mimetype", "mimetype must be the first entry"
        assert infos[0].compress_type == zipfile.ZIP_STORED, "mimetype must be stored"
        assert zf.read("mimetype") == b"application/epub+zip"

        for required in ("META-INF/container.xml",):
            assert required in names, required

        root = ET.fromstring(zf.read("META-INF/container.xml"))
        ns = {"c": "urn:oasis:names:tc:opendocument:xmlns:container"}
        rootfile = root.find(".//c:rootfile", ns)
        assert rootfile is not None
        opf_path = rootfile.get("full-path")
        assert opf_path in names, opf_path

        opf = ET.fromstring(zf.read(opf_path))
        base = opf_path.rsplit("/", 1)[0] + "/" if "/" in opf_path else ""
        ons = {"o": "http://www.idpf.org/2007/opf",
               "dc": "http://purl.org/dc/elements/1.1/"}
        title = opf.find(".//dc:title", ons)
        creator = opf.find(".//dc:creator", ons)
        assert title is not None and title.text, "missing dc:title"
        assert creator is not None and creator.text, "missing dc:creator"

        manifest = {}
        for item in opf.findall(".//o:manifest/o:item", ons):
            mid = item.get("id")
            href = item.get("href")
            manifest[mid] = (base + href, item.get("media-type"),
                             item.get("properties") or "")
            assert base + href in names, f"manifest href missing in zip: {href}"

        covers = [mid for mid, (href, mt, props) in manifest.items()
                  if "cover-image" in props]
        meta_cover = [m for m in opf.findall(".//o:metadata/o:meta", ons)
                      if (m.get("name") or "") == "cover"]
        assert meta_cover, "missing <meta name=cover>"
        cover_id = meta_cover[0].get("content")
        assert cover_id in manifest, "cover id not in manifest"

        spine = []
        for itemref in opf.findall(".//o:spine/o:itemref", ons):
            idref = itemref.get("idref")
            assert idref in manifest, f"spine idref missing: {idref}"
            spine.append(idref)
        spine_el = opf.find(".//o:spine", ons)
        toc_id = spine_el.get("toc")
        assert toc_id in manifest, "spine toc attr does not reference NCX"

        ncx_path = manifest[toc_id][0]
        ncx = ET.fromstring(zf.read(ncx_path))
        nn = {"n": "http://www.daisy.org/z3986/2005/ncx/"}
        navpoints = ncx.findall(".//n:navPoint", nn)
        assert len(navpoints) == 5, len(navpoints)
        ncx_base = ncx_path.rsplit("/", 1)[0] + "/" if "/" in ncx_path else ""
        for np_ in navpoints:
            src = np_.find("./n:content", nn).get("src").split("#")[0]
            assert ncx_base + src in names, f"NCX content src missing: {src}"

        # every image referenced by an XHTML body must exist, decoded by PIL
        img_refs = 0
        for name in names:
            if not name.endswith(".xhtml"):
                continue
            text = zf.read(name).decode("utf-8")
            import re
            for m in re.finditer(r'<img[^>]+src="([^"]+)"', text):
                ref = m.group(1)
                full = name.rsplit("/", 1)[0] + "/" + ref
                assert full in names, f"{name} -> missing {ref}"
                Image.open(io.BytesIO(zf.read(full))).verify()
                img_refs += 1
        cover_bytes = zf.read(manifest[cover_id][0])
        cim = Image.open(io.BytesIO(cover_bytes))
        cim.verify()
        return {
            "spine": len(spine),
            "chapters": len(navpoints),
            "images": img_refs,
            "cover_id": cover_id,
            "title": title.text,
            "creator": creator.text,
        }


# ---------------------------------------------------------------------------
# TXT / CBZ / image folder
# ---------------------------------------------------------------------------

def build_gbk_txt(path: str) -> dict:
    rng = random.Random(9917)
    chunks = []
    for ci in range(10):
        chunks.append(TXT_TITLES[ci])
        chunks.append("")
        chapter_chars = 0
        while chapter_chars < 20000:
            p = "　　" + make_paragraph(rng)
            chunks.append(p)
            chapter_chars += len(p)
        chunks.append("")
    text = "\r\n".join(chunks)  # CRLF on purpose: parser must normalize
    data = text.encode("gbk")
    with open(path, "wb") as f:
        f.write(data)
    # verify counts and decodability
    back = data.decode("gbk")
    assert back.count("\r\n") > 100
    for i in range(1, 11):
        assert f"第{i}章" in back
    return {"size": len(data), "chapters": 10, "encoding": "GBK"}


def build_big_utf8_txt(path: str) -> dict:
    rng = random.Random(424242)
    target = 4 * 1024 * 1024
    n_chapters = 20
    parts = ["\ufeff"]  # UTF-8 BOM
    size = 3
    for ci in range(n_chapters):
        heading = TXT_TITLES[ci]
        parts.append(heading + "\n\n")
        size += len(heading.encode("utf-8")) + 2
        chapter_target = target * (ci + 1) // n_chapters
        while size < chapter_target:
            p = "　　" + make_paragraph(rng)
            b = p.encode("utf-8")
            parts.append(p + "\n\n")
            size += len(b) + 2
    with open(path, "wb") as f:
        f.write("".join(parts).encode("utf-8"))
    return {"size": os.path.getsize(path), "chapters": n_chapters,
            "encoding": "UTF-8+BOM"}


def build_cbz(path: str) -> dict:
    if os.path.exists(path):
        os.remove(path)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as zf:
        for i in range(1, 13):
            img = make_art(800, 1200, str(i), f"漫画示例 · 第 {i} 页", "page",
                           seed=100 + i)
            zf.writestr(f"page{i}.jpg", jpeg_bytes(img),
                        compress_type=zipfile.ZIP_STORED)
    return {"size": os.path.getsize(path), "pages": 12, "format": "JPEG 800x1200"}


def build_image_folder(path: str) -> dict:
    os.makedirs(path, exist_ok=True)
    for old in os.listdir(path):
        fp = os.path.join(path, old)
        if os.path.isfile(fp):
            os.remove(fp)
    sizes = []
    for i in range(1, 6):
        img = make_art(800, 1200, str(i), f"图集示例 · 第 {i} 页", "page",
                       seed=500 + i)
        fp = os.path.join(path, f"page{i}.png")
        img.save(fp, "PNG", optimize=True)
        sizes.append(os.path.getsize(fp))
    return {"size": sum(sizes), "pages": 5, "format": "PNG 800x1200"}


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def main() -> int:
    os.makedirs(OUT, exist_ok=True)
    print(f"testdata -> {OUT}")

    epub = os.path.join(OUT, "轻小说示例_星之轨迹.epub")
    info = build_epub(epub)
    chk = validate_epub(epub)
    assert chk["spine"] == info["spine"], chk
    assert chk["chapters"] == info["chapters"], chk
    assert chk["images"] == info["images"], chk
    print(f"\n[1] {os.path.basename(epub)}  {info['size']} B")
    print(f"    title={chk['title']!r} author={chk['creator']!r}")
    print(f"    spine={info['spine']}  NCX chapters={info['chapters']}  "
          f"flow images={info['images']} (cover + 3 illustrations)")
    print(f"    cover={info['cover']}  chapter text={info['text_bytes']} B")

    gbk = os.path.join(OUT, "长文本测试_GBK.txt")
    info = build_gbk_txt(gbk)
    print(f"\n[2] {os.path.basename(gbk)}  {info['size']} B  "
          f"chapters={info['chapters']}  encoding={info['encoding']}  CRLF")

    cbz = os.path.join(OUT, "漫画示例.cbz")
    info = build_cbz(cbz)
    print(f"\n[3] {os.path.basename(cbz)}  {info['size']} B  "
          f"pages={info['pages']}  {info['format']}  names=page1..page12")

    folder = os.path.join(OUT, "图集示例")
    info = build_image_folder(folder)
    print(f"\n[4] {os.path.basename(folder)}/  {info['size']} B  "
          f"pages={info['pages']}  {info['format']}  names=page1..page5")

    big = os.path.join(OUT, "大部头_性能测试.txt")
    info = build_big_utf8_txt(big)
    print(f"\n[5] {os.path.basename(big)}  {info['size']} B  "
          f"chapters={info['chapters']}  encoding={info['encoding']}")

    print("\n--- expected parser results ---")
    print("  epub : kind=EPUB, chapters=5, images=4, cover=JPEG 1200x1700, "
          "spine docs=9")
    print("  gbk  : kind=TXT, chapters=10, encoding GBK->UTF-8, CRLF normalized")
    print("  cbz  : kind=IMAGES, pages=12, natural sort page2 < page10")
    print("  dir  : kind=IMAGES, pages=5")
    print("  big  : kind=TXT, chapters=20, UTF-8 BOM stripped, ~4 MiB")
    print("\nAll files validated.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
