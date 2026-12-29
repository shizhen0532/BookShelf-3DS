# 轻书架 3DS — Document Formats (owner: formats)

The document layer turns the SD library into the in-memory `Book` model declared in
`include/doc.h`: recursive SD scan, EPUB/TXT/MOBI/CBZ/image-folder parsing, image bytes
access and JPEG/PNG → RGB565 decoding (`include/img_decode.h`).

## Text flow encoding (`bookText`)

UTF-8 bytes plus in-band markers (see `include/doc.h`):

| byte | meaning |
|---|---|
| `0x01` | at start of a line: the line is a chapter heading |
| `0x02` | inline image: consumes the next `BookImageRef` in order |
| `\n` | paragraph / line break |

`bookText()` length excludes the trailing NUL. `BOOK_IMAGES` books return NULL text.
`BookImageRef.storage` selects how `.ref` is interpreted: `0` = zip entry path,
`1` = sdmc file path, `2` = MOBI PalmDB record number (v1.7.1, decimal ASCII, read on
demand through `bookReadImage()`).

## Supported formats & subset

### EPUB (`.epub`, EPUB2 + EPUB3)

* Zip via libminizip (`source/zipwrap.c`): UTF-8 entry names, `\` normalised to `/`,
  `./`–`../` resolved, case-sensitive, percent-escapes in hrefs decoded.
* `META-INF/container.xml` → first `<rootfile full-path>` → OPF. Fallbacks
  (`OEBPS/content.opf`, `content.opf`) are tried for broken containers.
* OPF: `dc:title`, first `dc:creator`, manifest items (`id`/`href`/`media-type`/
  `properties`), spine itemrefs (skips `linear="no"`), `<spine toc="...">`.
* Cover: `<meta name="cover" content="id">` → manifest item, else manifest item with
  `properties="cover-image"`.
* XHTML → text flow: scripts/styles/head/title/template/iframe/noscript and `<rt>`/`<rp>`
  are skipped, `<br>` and block tags (`p`, `div`, `h1`–`h6`, `li`, `tr`, `td`, `blockquote`,
  `pre`, sections…) become `'\n'`, `<h1>`–`<h6>` emit `0x01` at the next line start,
  `<img src>` and SVG `<image xlink:href>` become `0x02` + `BookImageRef` (zip path resolved
  relative to the spine document, verified to exist in the zip). `<ruby>` keeps the base
  text. XML/HTML entities (`&amp; &lt; &gt; &quot; &apos; &nbsp; &#nnn; &#xhh;` and common
  named entities) are decoded. Whitespace is collapsed; no space is inserted between two
  CJK/full-width glyphs, ASCII word spacing is preserved.
* Non-UTF-8 XHTML is transcoded through the GBK table (declared charset or invalid UTF-8).
* Chapters: NCX `navPoint > navLabel > text` + `content src` mapped to the spine document
  offset; EPUB3 `nav[epub:type=toc]` anchors (fragments dropped, best-effort document
  offset); fallback = one chapter per spine item using the manifest id. Duplicate nav
  entries resolving to the same spine document are merged.
* Limits: one XHTML/XML file ≤ 8 MiB decoded, whole flow ≤ `BOOK_TEXT_CAP_BYTES` (24 MiB)
  else `bookLastError()` = `文件过大`.

### MOBI (`.mobi`, `.prc`, `.azw` — unencrypted MOBI6)

Added in v1.7.1, pure C in `source/doc_mobi.c`, no extra library dependency.

* Container: PalmDB header + record offset table (≤ 32768 records; the table is
  validated monotonic and inside the file) → record 0 = 16-byte PalmDOC header +
  MOBI header + optional EXTH + full name.
* Text records 1..N are decompressed record by record with a resumable HTML scanner:
  * `compression = 1` (stored): text records are used as-is;
  * `compression = 2` (PalmDOC LZ77): literal runs `0x01`–`0x08`, literals
    `0x09`–`0x7F`, two-byte back-references `0x80`–`0xBF` (11-bit distance,
    length 3–10) and "space + char" `0xC0`–`0xFF`. Output is clamped to the
    PalmDOC `text_length`, so trailing bytes after the final text record are
    ignored instead of corrupting the book;
  * `compression = 17480` (HUFF/CDIC): not supported → clear error.
* Text encoding: `65001` = UTF-8 (multi-byte sequences split across record
  boundaries are carried over, real MOBI files do split them); every other value is
  decoded as CP1252 (`0x80`–`0x9F` mapped, `0xA0`–`0xFF` as Latin-1). Other code
  pages (936/GBK, 1251, 932…) decode as CP1252 → mojibake (documented limit).
* HTML → flow: same in-band encoding as EPUB. Tags, entities and comments may span
  text-record boundaries. `<script>/<style>/<head>/<title>/<iframe>/<noscript>/
  <template>` are skipped raw; `<br>` and block tags (`p`, `div`, `li`, `tr`, `td`,
  `blockquote`, `pre`, `section`, `mbp:pagebreak`, …) become `'\n'`; `<h1>`–`<h6>`
  emit `0x01` at the next line start and add a `BookChapter` (title = heading text,
  `text_offset` = offset of the `0x01` marker); `<img recindex="N">` emits `0x02`
  plus a `BookImageRef`. XML/HTML entities are decoded like the EPUB parser;
  whitespace is collapsed (no space between two CJK glyphs in body text, heading
  text keeps its explicit spaces); the flow ends with `'\n'`.
* Images are **never copied during `bookOpen`**: `BookImageRef.storage =
  DOC_IMAGE_STORAGE_MOBI (2)`, `.ref` = decimal PDB record number; the reader/shelf
  reads them on demand through `bookReadImage()` → `docMobiReadImage()` (PalmDB
  table only, no whole-book load, no per-frame allocation).
  `recindex` is an offset from the first image record (MOBI standard 0-based base,
  the same base as EXTH 201); when the 0-based record is not a JPEG/PNG the 1-based
  variant is tried (some files in the wild use it).
* Metadata: EXTH 503 (updated title) else the MOBI full name for the title; EXTH 100
  (first author) for the author; both decoded with the text encoding.
* Cover: EXTH 201 (cover offset) → else EXTH 202 (thumbnail offset) → else the first
  JPEG/PNG image record. `bookReadCover()` and `bookReadCoverFile()` return the raw
  JPEG/PNG bytes without parsing the text (the shelf thumbnail path stays cheap).
* Version/DRM: the MOBI header file version must be 6 (MOBI6). A dual-format
  MOBI6+KF8 file opens through its MOBI6 part (the KF8 part is ignored); a
  KF8/AZW3-only file (version ≥ 8) and encrypted files (`encryption != 0`) are
  rejected with a clear message.
* Limits: whole flow ≤ `BOOK_TEXT_CAP_BYTES` (24 MiB) else `bookLastError()` =
  `文件过大`; record 0 ≤ 1 MiB; at most one compressed + one decompressed text record
  (~64 KiB) plus the record table are held while parsing; the PalmDOC `text_length`
  is authoritative (a truncated file opens with the text it has).

### Support matrix (MOBI)

| case | result |
|---|---|
| `.mobi`/`.prc`/`.azw`, MOBI6, compression 1 or 2, UTF-8/CP1252 | supported: text + chapters + inline images + cover |
| dual MOBI6 + KF8 (e.g. Calibre "both" output) | supported via the MOBI6 text stream |
| HUFF/CDIC (`compression = 17480`) | rejected: `MOBI 为 HUFF 压缩，暂不支持，请用 Calibre 转 EPUB` |
| KF8/AZW3-only (file version ≥ 8) | rejected: `MOBI 为 KF8/AZW3 格式，暂不支持，请转成 MOBI6 或 EPUB` |
| DRM / encrypted (`encryption != 0`) | rejected: `MOBI 有 DRM 加密，无法打开` |
| unknown compression value | rejected: `MOBI 压缩类型不支持` |
| `.prc` that is plain PalmDOC without a MOBI header | rejected: `MOBI 结构错误` |
| text encoding other than UTF-8/CP1252 | opens, likely mojibake (see limitation above) |

### TXT (`.txt`)

* Encoding detection: BOM (UTF-8 / UTF-16LE / UTF-16BE), else strict UTF-8 validation over
  the first 256 KiB, else GB18030 (`romfs:/gbk.bin`, 126×190 uint16 table). Streamed
  transcoding in 256 KiB chunks (decoder handles sequences split across chunks); 4-byte
  GB18030 sequences become `'?'`.
* Normalisation: CRLF/CR → `\n`, BOM stripped, NUL/C0 control bytes dropped, tab → space.
* Chapters: line (trimmed, ignoring ASCII/full-width spaces) matching
  `^第[0-9０-９一二三四五六七八九十百千零两]+[章节回卷部篇]` or starting with
  `序章|楔子|前言|后记|尾声|终章|卷一|卷二|卷三` or `Chapter <number>` → `0x01` marker +
  `BookChapter{title = line, text_offset = line start}`. Max `BOOK_MAX_CHAPTERS` (512).
* Title fallback: scan uses the first non-empty line of the first 4 KiB when it has 2..40
  codepoints, otherwise the basename without extension.
* Files larger than the decoded cap fail with `bookLastError()` = `文件过大`.

### Image books (`.cbz`, image-only `.zip`, image folder)

* Page order = natural sort of entry/file names (`page2` before `page10`; zero padding
  ignored), case-sensitive, dotfiles and `__MACOSX/` skipped.
* `.cbz` / `.zip` need ≥ 1 image entry (scan accepts a `.zip` as a book only when it
  contains images); a directory needs ≥ 3 image files (`.jpg/.jpeg/.png`) to be detected.
* `bookText()` is NULL; page *i* = image *i*; `BookImageRef.storage` = 0 (zip entry) or
  1 (sdmc file path).
* No chapters for image books.

## Covers

* `bookReadCover(Book*)`: `BOOK_IMAGES` → image 0; EPUB → OPF cover, else the first flow
  image that appears before any text; MOBI → EXTH 201/202 record (else first image
  record); TXT → NULL.
* `bookReadCoverFile(path)`: lightweight cover extraction **without opening the book**:
  EPUB opens only container+OPF (no spine/text parse), MOBI reads only the PalmDB table
  + record 0 + the cover record (no text decompression), CBZ/ZIP returns the
  natural-first image entry, image folder returns the natural-first file, TXT → NULL.
  Used by the shelf thumbnail generator.

## Image decode (`source/img_decode.c`)

* Format sniffed by magic (`FF D8` JPEG, `89 50 4E 47` PNG). `max_dim` clamped to 64..1024.
* JPEG: libjpeg DCT scaling 1/1,1/2,1/4,1/8 chosen so the long edge is ≥ `max_dim` but as
  close as possible; RGB888; box-filter downscale to exactly fit `max_dim` (aspect kept).
* PNG: libpng classic API, `setjmp` error handling; palette/gray/16-bit expanded to RGB888,
  alpha composited on white; then the same box downscale.
* Hard limits: source side ≤ 5000 px, allocation ≤ 64 MiB; corrupt input returns false.
* `imgScaleRgb565`: box filter, preserves aspect, never upscales. `imgFree` releases.

## SD scan (`source/scan.c`)

* Roots: `sdmc:/books`, `sdmc:/novels`, `sdmc:/小说`, `sdmc:/3ds/Reader/books` (missing
  roots skipped), recursion depth ≤ 3; dotfiles and `System Volume Information`,
  `$RECYCLE.BIN`, `Nintendo 3DS`, `lost+found`, `__MACOSX` skipped.
* Detection: `.epub` (container+OPF metadata probe only), `.txt` (≤ 4 KiB title probe),
  `.mobi`/`.prc`/`.azw` (PalmDB table + record 0 + EXTH metadata probe only, no text
  decompression), `.cbz`, `.zip` with image entries, image folder with ≥ 3 images.
  Metadata only — no book is fully decoded and no image is decoded during the scan.
  MOBI metadata is also refined lazily by `libPeekBookMeta()` (fast category and auto
  classification paths), and MOBI entries take part in every scan mode (flat library,
  folder categories, auto series classification, "全部书籍") like EPUB/TXT.
* Dedupe by path; sort by title (UTF-8 byte order == codepoint order), then path.
* Progress callback receives `ScanProgress{files_seen, books_found, current}`; returning
  false cancels the scan (`libScan` then returns false).
* Cache `sdmc:/3ds/Reader/library.txt`: first line `LIBSHELF1`, then one book per line,
  TAB-separated `title TAB author TAB path TAB kind TAB file_size` with `\t \n \r \\`
  escaped. Written atomically (tmp + rename). `libLoad` returns false on missing/corrupt
  cache and leaves `lib->count == 0`.
* Progress `sdmc:/3ds/Reader/progress.txt`: one line per book,
  `<fnv1a64 path hex 16 digits> TAB <page> TAB <percent>`, atomic rewrite;
  `bookPathHash` is FNV-1a 64 over the UTF-8 path bytes.

## Error messages (`bookLastError()`)

`无效路径`, `格式不支持`, `无法打开文件`, `读取失败`, `内存不足`, `文件过大`,
`压缩包损坏`, `压缩包内没有图片`, `文件夹内没有图片`, `EPUB 结构错误`, `EPUB 无正文`,
`MOBI 结构错误`, `MOBI 有 DRM 加密，无法打开`, `MOBI 为 KF8/AZW3 格式，暂不支持，请转成 MOBI6 或 EPUB`,
`MOBI 为 HUFF 压缩，暂不支持，请用 Calibre 转 EPUB`, `MOBI 压缩类型不支持`, `MOBI 无正文`,
`MOBI 文本损坏`.
Failures are also printed to the app log (`[doc] error: ...`).

## Module map

| file | role |
|---|---|
| `source/zipwrap.c` + `include/zipwrap.h` | minizip read-only wrapper |
| `source/doc.c` | Book lifecycle, accessors, cover helpers, shared utils |
| `source/doc_epub.c` | container/OPF/spine/NCX/nav/XHTML → flow |
| `source/doc_mobi.c` | PalmDB/MOBI/EXTH, PalmDOC decompression, streaming HTML → flow, XHTML images/cover |
| `include/doc_mobi.h` | MOBI module API + `DOC_IMAGE_STORAGE_MOBI` contract extension |
| `source/doc_txt.c` | encoding detect + streaming transcode + chapters, GBK table |
| `source/doc_img.c` | cbz/zip/folder image books, natural sort |
| `source/scan.c` | SD scan, library.txt, progress.txt, FNV hash |
| `source/img_decode.c` | JPEG/PNG → RGB565, box downscale |
| `source/doc_priv.h` | internal (non-contract) shared definitions |

## Test data (`tools/make_testdata.py` / `tools/make_mobi_testdata.py`)

Regenerate (deterministic, needs Pillow):

```
python .\tools\make_gbk_table.py
python .\tools\make_testdata.py
python .\tools\make_mobi_testdata.py
```

### EPUB/TXT/CBZ/image-folder samples

| file | size | expected parser result |
|---|---|---|
| `轻小说示例_星之轨迹.epub` | ~418 KiB | EPUB, spine docs 9, **chapters 5**, **flow images 4** (cover + ill 1..3), cover from OPF, JPEG |
| `长文本测试_GBK.txt` | ~405 KiB | TXT GBK no BOM, CRLF, **chapters 10** |
| `漫画示例.cbz` | ~475 KiB | IMAGES, **pages 12** (800×1200 JPEG, natural sort `page2` < `page10`) |
| `图集示例/` | ~187 KiB | IMAGES, **pages 5** (800×1200 PNG) |
| `大部头_性能测试.txt` | ~4 MiB | TXT UTF-8 BOM, **chapters 20** (load/scroll perf) |

The EPUB generator self-validates with `zipfile`: mimetype first and stored,
container→OPF→manifest hrefs all resolvable, spine idrefs valid, NCX 5 navPoints,
cover meta resolves, every XHTML `<img>` exists and decodes with PIL.

### MOBI samples (`testdata/mobi/`, generated by `tools/make_mobi_testdata.py`)

The generator writes the files with pure Python (no external MOBI tool) and then
**self-validates** each one with an independent parser: PalmDB/MOBI/EXTH structure,
PalmDOC compression round-trip, decompressed bytes == original HTML, record-by-record
decode with the UTF-8 carry, every `<h1>`/`<img recindex>` resolution, EXTH 100/503
title/author decode, and the EXTH 201 cover record decodes as a real image.
Run `... make_mobi_testdata.py --check` to validate existing files without rewriting.

| file | compression | encoding | text records | expected parser result |
|---|---|---|---|---|
| `轻小说示例_星空之约.mobi` | PalmDOC (2) | UTF-8 (65001) | 2 | **chapters 3**, **flow images 1** (recindex 00001 PNG), cover JPEG 300×400 (EXTH 201), title `轻小说示例：星空之约`, author `BookShelf 格式层` |
| `无压缩示例_鲸鱼女仆.mobi` | stored (1) | UTF-8 (65001) | 5 (UTF-8 sequences deliberately cut by 3 record boundaries) | **chapters 2**, **flow images 1**, cover PNG 320×400, tests the UTF-8 carry and the multi-record loop |
| `CP1252示例_WhaleShelf.mobi` | PalmDOC (2) | CP1252 (1252) | 2 | **chapters 2**, **flow images 1**, cover JPEG 300×400, `Café`/`Voilà`/`naïve` decoded from CP1252 |

All generated art carries large visible CJK/Latin text (page numbers, `插图 一`,
`PNG COVER`) so emulator screenshots are verifiable. QA copies `testdata/**` to
`sdmc:/books` (`tests/prepare_sd.py`), so the MOBI samples appear on the shelf in
`/books/mobi/` (folder category) and in "全部书籍".

<!-- v1.8.0 -->
## v1.8.0（2026-11-09 22:14）

- **扫描动画**：SD 扫描小人改为 ComfyUI 生成的像素画风奔跑循环（三视图角色 + 参考像素画风，
  有限调色板/深色描边，跑步帧 + 摔倒 + idle），素材经 tex3ds RGBA4444 打包进 `romfs/gfx/chibi.t3x`；
  工作流/生成脚本/预览见 `tools/comfy_v18/` 与 `assets/comfy/v18/`。
- **HOME 图标**：`app.rsf` UniqueId `0xE0B20` → TitleId `0x000400000E0B2000`；`build-assets/bookshelf.smdh`
  由 build.py 的官方 smdhtool 产物 + 多语言标题补丁生成（`tools/make_smdh_from_tool.py`），
  CIA meta / ExeFS / SMDH 逐字节一致；验收断言 `smdh_*_icon_matches_smdhtool`。
- **真实 MOBI**：`source/doc_mobi.c` v1.7.2 起支持 PalmDOC 文本记录尾部附加数据（Calibre 的
  MOBI6+KF8 双格式真实书籍）；`JieYouZaHuoDian.mobi`（1.52MB，140 文本记录）实测
  `open: ok pages=527 kind=3`，WiFi 上传后 SHA256 逐字节一致。
- **MP3**：扫描根扩展 + `mp3: scan dirs=N found=M` 日志；WiFi `.mp3` 强制分流 `/music`
  （`wifi: upload audio routed to music ... (page target=books)`）；下屏播放器新增播放列表
  （`mp3: playlist open/select/close`），触摸 (273,20) 打开/关闭，行中心 y=49+22*(i-1)。
- **验收**：`tests/run_v18.py`（保留 v1.7.1 全部断言 + 真书 MOBI / WiFi 真书上传完整性 / MP3 覆盖 /
  播放列表 / SMDH 基准 / 动态 fixture 计数）；结果 `tests/REPORT-V18.md`、`tests/summary-v18.json`、
  `tests/shots/v18/`、精选 `dist/截图-v1.8/`。
- **产物**：CIA 3,269,568 B sha256 `391db769be823f55…` · 3DSX 3,424,272 B sha256 `456748b667160acb…`
  · 模拟器 171/171 项通过。
