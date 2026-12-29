# 轻书架 (BookShelf 3DS) — Architecture & Team Contract

Target: Nintendo 3DS **original small model (old 3DS / CTR-001)**, 268 MHz, 64 MB app memory.
Deliverable: an installable `.cia` e-book reader (EPUB / TXT / CBZ / image-folder light novels).

Project root: `.`
Emulator SD root (tests): `.\emulator\azahar\user\sdmc` (created by QA teammate)

## 1. Hard environment facts

- No `make`, no `sh`, no bash. Everything is driven by plain Python 3.14 (`python`)
  and native Windows `.exe` toolchain binaries. Named pipes do not work; use `subprocess.run` only.
- devkitPro: `C:\devkitPro` (devkitARM 16.1, libctru 2.7.1, citro2d, citro3d,
  portlibs 3ds: libjpeg, libpng, libz, libminizip).
- CIA tools: `%DEVKITPRO%\tools\bin\makerom.exe`, `.\tools-cia\bin\bannertool.exe`,
  `%DEVKITPRO%\tools\bin\ctrtool.exe`.
- Emulator: copy of Azahar 2127.0-alpha4 with RPC enabled (`enable_rpc_server=true`), **one instance per user dir**.
  Boot 3dsx: `azahar.exe -w <file>.3dsx`. RPC client: `<emulator copy>\scripting\AzaharRPC.py`.
- Reusable prior-project code (read/copy from, do not modify):
  `.\duo3ds\src\iphone-duo-3ds-main\iphone-duo-3ds-native\` — `build_native.py` pattern,
  `include/cjk_text.h`, `source/cjk_text.c` (proven atlas text drawing), `source/photos_sd.c` (SD scan +
  libjpeg/libpng decode → C3D_Tex), `source/layout_storage.c` (checksummed atomic config), `include/app_ui.h`.

## 2. Build / package / test (owner: builder, then QA)

```
# build 3dsx + smdh + elf (project root has source/, include/, gfx/, romfs/, icon.png)
python .\build.py --devkitpro C:\devkitPro --src . --target bookshelf --jobs 8

# package installable CIA
python .\package.py --elf ...\bookshelf.elf --smdh ...\bookshelf.smdh --romfs ...\romfs \
    --rsf ...\app.rsf --banner ...\build-assets\banner.bnr --out ...\dist\BookShelf-3DS.cia

# emulator run + RPC screenshot/input: see tests/harness.py (owner: QA)
```

Output artifacts: `bookshelf.elf`, `bookshelf.3dsx`, `bookshelf.smdh`, `dist/BookShelf-3DS.cia`.

## 3. SD card layout (in-app paths)

```
sdmc:/books/            <- primary book drop folder (recursive scan, depth <= 3)
sdmc:/novels/           <- secondary (recursive)
sdmc:/小说/             <- secondary (recursive)
sdmc:/3ds/Reader/books/ <- tertiary
sdmc:/3ds/Reader/config.txt      <- reader settings (owner: Lead)
sdmc:/3ds/Reader/library.txt     <- scan cache (owner: formats)
sdmc:/3ds/Reader/progress.txt    <- per-book last position (owner: formats/Lead)
sdmc:/3ds/Reader/thumbs/*.rgb    <- cover thumbnail cache: 8-byte header "THB1"+u16 w+u16 h + w*h u16 RGB565 (owner: Lead)
sdmc:/3ds/Reader/tmp/            <- scratch (image decode temp if needed)
```
Recognized formats: `.epub` (EPUB2/3 zip), `.txt` (UTF-8/UTF-16/GBK/GB18030), `.cbz`/`.zip` of images,
directory with >= 3 `.jpg/.jpeg/.png/.bmp?` images (image book). Empty `library.txt` => full scan with
progress screen; users can force rescan from the shelf menu.

## 4. Module ownership (write scopes — do not edit outside your scope)

| Owner | Files |
|---|---|
| Lead | `source/main.c`, `source/app.c`, `source/render.c`, `source/ui_shelf.c`, `source/ui_reader.c`, `source/reader_view.c`, `source/thumb.c`, `source/prefs.c`, `include/app.h`, `include/render.h`, `include/theme.h`, `README.md`, `docs/*` |
| builder | `build.py`, `package.py`, `app.rsf`, `_smoke/**`, `tools/make_banner.py`, `BUILD.md`, `dist/**` (build/package only) |
| engine | `source/textdraw.c`, `source/cjk_font_map.c`(generated), `include/textdraw.h`, `include/cjk_font_map.h`, `tools/make_font_atlas.py`, `gfx/cjk_*.png`, `gfx/cjk_*.t3s`, `romfs/gfx/cjk_*.t3x` |
| formats | `source/doc.c`, `source/doc_epub.c`, `source/doc_txt.c`, `source/doc_img.c`, `source/scan.c`, `source/img_decode.c`, `source/zipwrap.c`, `include/doc.h`, `include/img_decode.h`, `tools/make_testdata.py`, `testdata/**`, `romfs/gbk.bin` |
| qa | `tests/**`, `emulator/**` |
| hw/install (v1.1) | `tools/serve_install.py`, `tools/lan_scan_3ds.py`, `tools/push_3dsx.py`, `启动安装服务.bat`, `docs/INSTALL-WIFI.md`, `dist/install/**` |

Contracts: `include/render.h`, `include/textdraw.h`, `include/doc.h`, `include/img_decode.h`, `include/theme.h`
are frozen; the owner may extend a contract header only by appending (message the Lead first).
Add new `.c` files under `source/` freely — `build.py` globs `source/*.c`; add `.t3s` under `gfx/` freely.

## 5. Rendering & rotation model

- GPU: citro3d + citro2d, two render targets (top 400x240, bottom 320x240), no 3D, no shaders.
- **Reading rotation** is a global content transform (0/90/180/270 deg clockwise) applied by `rd*` draw
  helpers and by text drawing. Logical screen size: top `400x240` (rot 0/180) or `240x400` (rot 90/270);
  bottom `320x240` or `240x320`. v1.2: **L = rotate +90° (turn right), R = rotate -90° (turn left)**;
  both work for text pages and image pages. A single L/R has a 120 ms deferral so that a simultaneous
  L+R press can open the menu instead of rotating twice (`ui_reader.c`).
  Rotated draw = transform rect coords (axis aligned) for solid quads, and rotate textured quads around
  their center via `C2D_DrawImage` params angle. See `include/render.h` for exact mapping.
- Text: fixed bitmap atlas (16 px cell) generated from Noto Sans SC (OFL) covering GB2312 + kana + ASCII +
  punctuation + fullwidth forms; 2 atlas textures (1024x1024 RGBA4444) + generated C map. Sizes are
  produced by scaling the atlas (12/14/16/18/20 px, default 16). Monospace CJK advance, proportional
  ASCII advance from the generated map. No TTF rasterizer on device.
- Images (illustrations, covers): decode JPEG (libjpeg DCT scaled) / PNG (libpng) to RGB565 POT texture
  (<= 1024x1024, decode target max side 768 for page display, 256 for thumbnails). One page texture alive
  at a time. Never decode while the user is scrolling the shelf: thumbnail decoding happens lazily after
  the selection settles, then is cached to SD.
- Frame budget: 60 fps UI; page turn <= 1 frame for text (glyphs are pre-rasterized); image page turn may
  show a distinct "loading" frame then render. Avoid per-frame mallocs, avoid decoding in the render path.

### 5.1 Dual-screen reading model (v1.1)

- A "page" spans **both screens**: the top screen renders its first text chunk and the bottom screen the
  continuation, so a page turn advances both screens together (≈2× text per turn, no skipped sentences).
- Geometry per rotation (include/app.h):
  - top: header 18 px + text area (`x=10, y=20, wrap=Wtop-20`) + 4 px progress bar at the very bottom;
  - bottom: text area (`x=10, y=8, wrap=Wbot-20`, 10 lines landscape / 14 lines portrait) + 30 px hint footer.
- Pagination (`source/reader_view.c`) stores a two-part byte range per page (`top_start/end`,
  `bot_start/end`); each part is measured with its own wrap width, so drawing re-walks the same bytes with
  the same widths and always matches. Illustration pages put the image on the top screen and continue the
  text on the bottom; consecutive images leave the bottom blank (image-only books show an `i / n` counter).
- Rotation/font changes re-paginate and restore the reading position by **byte offset** (`rvPageForOffset`)
  instead of page number, so L/R round-trips keep the same text (illustrations are tracked by image index).
- Touch (bottom screen only, `rdTouchToLogical` = rotation-aware): a drag of ≥30 logical px turns the page
  (logical left = next, logical right = previous — the physical gesture direction therefore adapts when the
  console is held in portrait after L/R); a tap in the left/right third turns a page. The middle tap no longer
  opens the menu (v1.2): the reading menu is opened by **L+R together** or START. Keys A/B/dpad still turn
  pages; START menu/TOC keep the v1.0 layout on the bottom screen.

### 5.2 Category browsing model (v1.4: automatic series folders)

- The shelf has two levels: `cat_view == true` shows category cards; `false` shows the classic book shelf
  of the selected category (`g_app.lib` always holds the books currently displayed, so the reader/open book
  code is unchanged).
- **Automatic mode** (default, v1.4): `appBuildAutoCategories()` calls `libScanFastAll()` (fast file-name
  scan of every SD root; EPUB metadata is peeked only when the file name is a bare volume token such as
  `1.epub` / `24.epub`), then `libBuildAutoCategories()` derives per-book `series/volume/vol_rank` with
  `autoParseSeries()`:
  - volume token forms: `第N卷/册/集/部/篇/章/回/话/季`, `N卷`, a delimited 1–4 digit run (`- 03`, `01_作者`),
    bracketed numbers `（4）`/`(4)`/`【4】`, Chinese numerals (十/二十四/一百零三) and fullwidth digits;
  - the series key is the text before that token (trailing separators trimmed); bare-number titles fall back
    to the parent folder name, and short suffix words (番外/短篇/外传/后记/特别篇/设定集/前传/后日谈…) inherit
    the parent folder as their series;
  - books are grouped by key, single-book sub-groups are merged into an existing base series when the key is
    a separator-delimited prefix/suffix (`魔女之旅 番外` → `魔女之旅`, `学园物语` → `魔女之旅 学园物语`),
    every `BookMeta` gets `cat_id`, then categories are built: series with >=2 books (sorted by
    `libNaturalCompare`), `其它单本`, and `全部书籍` last.
  Entering a category is an in-memory filter (`libAutoCategoryBooks()`) sorted by rank/volume/natural title:
  numbered volumes ascending first (`01 < 02 < 10`), extras (番外/短篇) after them.
- **Folder mode** (optional, START menu → 分类方式): `libScanCategories()` walks the SD roots (depth <= 4) and
  turns **every directory that directly contains books** into a category (nested folders are named by their
  relative path, e.g. `Reader` and `Reader/魔女之旅`). Counts come from directory entries only, so the list
  appears immediately; root-level books become a `（根目录）` category. `libScanCategoryFast()` lists a
  category's books by file name/size/ext only; the selected book's real title/author is refined lazily by
  `libPeekBookMeta()`. If no directory below a root contains books, the app falls back to the v1.0 flat scan.
- Category counts are known immediately in auto mode; in folder mode they show `-1` (unknown) until the
  category has been entered once (`appEnterCategory()` records the count).
- `cat_mode` / `last_cat` / `last_path` are persisted in `config.txt` (format version 3; old configs migrate
  to auto mode). B in the book view calls `appBackToCategories()`, X rescans, START menu item 0 toggles the
  classification mode, item 1 = 继续上次阅读 (continues `last_path` with its saved progress).


### 5.3 Exit / HOME handling (v1.2 fix)

- Old bug: the shelf SELECT path called `aptExit()` (which tears down the APT service) and the main loop kept
  drawing/using APT → the console could hang instead of returning to HOME.
- v1.2: `appRequestQuit()` only sets `g_app.quit`; `main.c` breaks the loop immediately, skips the last frame
  and runs cleanup (`appExit` → `rdExit` → `romfsExit` → `gfxExit`) before returning from `main()`.
  No `aptExit()` is called mid-run. Blocking operations (library scan, pagination) call `appServiceHome()`
  which pumps `aptMainLoop()`; a pending close request sets the quit/abort flags and the scan/layout loop
  exits early. The shelf menu has an explicit `退出程序` item; SELECT in the shelf also exits.

## 6. Document model (formats owner) — see include/doc.h

`Book` holds the whole decoded text in RAM as UTF-8 with markers:
- `'\n'` paragraph break; `0x01` at line start = heading; `0x02` = inline image (consume next image ref).
- TXT is transcoded to UTF-8 (BOM / UTF-8 validation / GB18030 fallback) and capped at
  `BOOK_MAX_TEXT_BYTES` (24 MiB); larger files fail with a clear error message.
- EPUB: minizip + OPF/spine/NCX parsing, XHTML → text/markers; images referenced by zip entry name.
- CBZ/ZIP image books and image folders: `bookText()` is NULL, page i = image i.
- Cover: `bookReadCover()` bytes (JPEG/PNG) for the shelf/thumbnail; NULL if none.

Pagination, page rendering, chapter jumping and progress are implemented by the Lead in `reader_view.c`
against this model + `textdraw.h` metrics.

## 7. Feature checklist (acceptance)

v1.0 (single-screen baseline, historical):

- [x] Bookshelf UI on top screen (3 shelf rows, spines, cached covers only; no per-frame decode).
- [x] Bottom screen: selected book details (cover thumbnail, title, author, format, size, progress) + hints.
- [x] L/R rotates reading content ±90° (text and image pages), status shows 竖屏/横屏.
- [x] D-pad / A / B turn pages (hold = repeat); SELECT saves progress + returns to shelf.
- [x] EPUB text + illustration pages, TXT (GBK/UTF-8), CBZ/image folders.
- [x] Cover thumbnails cached under `sdmc:/3ds/Reader/thumbs`, generated only when a book is selected.
- [x] Auto-detected SD library + progress restore; settings persisted.
- [x] Runs at 60 fps on original 3DS budgets (no dynamic allocation per frame, textures <= ~6 MB total).
- [x] Installable CIA (makerom `-target t`), verified with ctrtool, boots in Azahar, docs + test files.

v1.1 (dual-screen reading; verified by `tests/run_dual_screen.py` 140/140):

- [x] Bottom screen shows the page continuation (top = first chunk) with a 30 px hint footer.
- [x] Slim 4 px progress bar at the bottom edge of the top screen; header keeps chapter/page/pct.
- [x] Touch: swipe left/right turns the page (rotation-aware direction), tap thirds turn/prev/menu.
- [x] L/R portrait re-pagination of both screens (top 240x400, bottom 240x320) keeps reading position.
- [x] Illustration pages: top illustration + bottom text continuation; image books show `i / n` counter.
- [x] WiFi QR install channel (`tools/serve_install.py` + FBI Remote Install) and 3dsx netloader push tool.

v1.2 (categories / input / exit; verified by `tests/run_dual_screen.py` **180/180**, 3 flows):

- [x] Two-level shelf: folder categories (fast boot: directory list only) and title-series categories,
      switchable from the START menu; B returns to the category list; counts after first open.
- [x] Reader menu opened by **L+R together** (or START); middle tap no longer opens the menu.
- [x] L rotates the content to the right (+90°), R to the left (-90°), verified by the test suite.
- [x] Clean exit: shelf SELECT / menu 退出程序 returns to HOME; HOME requests during scan/pagination abort
      the blocking operation; no APT teardown mid-run (v1.1 hang fixed).
- [x] Category flow automation: fast boot category list, enter folder category, open book, back, toggle title
      mode, quit-via-menu (process ends, log has `exit`).

## 8. Verification protocol

1. `python build.py ...` exits 0, no warnings that indicate UB.
2. `ctrtool --intype=cia -y` => 3 expected FAILs only (Ticket/TMD/AccessDescriptor signatures).
3. Azahar 3dsx boot: no `Error`/`unknown` lines beyond the 3dsx title-id warning.
4. `python tests/run_dual_screen.py --expected-sha256 <build sha>`: 180/180 checks across the
   `epub` / `extra` / `category` flows (screenshots, pixel assertions, app log, exit check).
5. `python _smoke/boot_cia.py full --interact book` installs the packaged CIA and boots the installed title.

5. Real-device instructions in README (FBI install, Luma3DS sigpatches, SD layout).

## 9. v1.7 additions (DSH-wallpaper boot intro, WiFi transfer, MP3 sync reading)

### 9.1 New modules / files (all auto-globbed by build.py)

| Module | Files | Purpose |
|---|---|---|
| boot intro art | `source/boot_intro.c`, `include/boot_intro.h`, `gfx/boot_*.png/.t3s` | DSH-wallpaper boot animation: top-screen eye close-up (closed -> half -> open, 2470 ms, skippable, HOME-safe), bottom-screen wallpaper poster with a status line, and the dark scan-stage backdrop (`bootIntroDrawScanBg`). Textures: 4 x 512x256 RGB565 ~ 1.0 MB VRAM, released by `bootIntroExit()` after the boot scan. |
| scan chibi | `source/chibi.c`, `include/chibi.h`, `gfx/chibi_0..7.png`, `gfx/chibi.t3s` | 8-frame anime chibi-maid sprite (6 run + fallen + idle), one textured quad per frame, 256x512 rgba4444 ~256 KB VRAM. The boot scan draws the run frame at the tip of the progress fill so she "runs along the progress bar" from left to right, then the fallen frame at 100%. |
| QR encoder | `source/qr.c`, `include/qr.h` | Self-contained QR Code Model 2 encoder (byte mode, ECC-M, versions 1..10, fixed mask 0) + `qrDraw` + runtime `qrSelfTest`. Verified bit-identically against the local Python `qrcode` library. |
| WiFi transfer | `source/wifi_transfer.c`, `include/wifi_transfer.h` | `socInit` (1 MB memalign buffer, graceful no-network fallback) + non-blocking HTTP :8080 server: `GET /` (UTF-8 mobile page: book list + JS PUT upload), `PUT /upload?to=books|music&name=`, `GET /download?p=`, `GET /status`. Top screen: QR + URL + status; bottom: receive list/progress. Single client, 64 KB chunked writes, `.part` + rename. |
| MP3 player | `source/mp3_player.c`, `include/mp3_player.h`, `include/dr_mp3.h` | dr_mp3 streaming decode (2x64 KiB linear ping-pong, mono 22050 Hz), CSND playback with fade / auto-next, scans `sdmc:/music`, `sdmc:/3ds/Reader/music`, `sdmc:/mp3`; draws the bottom-screen player (track/progress/prev-play-next buttons, physical 320x240) and handles touch. |

### 9.2 App state changes

- `AppScreen` gained `APP_SCREEN_WIFI` (2): `app.c` dispatches update/draw to the WiFi module; the
  shelf START menu item 3 enters it (`appEnterWifi`), B (`wifiTransferWantsExit`) leaves it
  (`appLeaveWifi` -> shelf, auto-rescan + `mp3Rescan()` when files were received).
- Boot flow (`appInit`): `chibiInit()` + `wifiTransferInit()` + `bootIntroInit()` ->
  `bootIntroPlay()` (2.47 s, any key skips) -> initial SD scan with the dark scan backdrop,
  progress bar and running chibi (minimum on-screen time 1.4 s so the animation is visible even
  on a fast SD) -> `appDrawScanDone()` (fallen chibi, ~0.9 s) -> `bootIntroExit()` (frees 1 MB
  VRAM) -> `mp3Init()` -> shelf.
- Busy/progress screen (`appDrawBusy`) uses the time-based progress fill and draws the chibi at the
  fill tip; during the boot scan the bottom screen keeps the wallpaper poster + status line.
  `appDrawBusy` also pumps `mp3Update()` so long pagination does not starve the CSND stream.
- Prefs v4 adds `mp3_mode` (`config.txt`, default 0). The shelf and reader menus toggle it via
  `appToggleMp3Mode()`; it is persisted and applied on the next book open.
- **MP3 sync reading layout**: `reader_view.c` gained `single_top` mode (`rvSetSingleTop`,
  `rvOpenMode(..., true)`): the page table is built from the top screen only so the bottom screen
  can host the player without page turns skipping hidden text. The reading position survives the
  dual/single switch via `rvCurrentOffset`/`rvPageForOffset`. In MP3 mode the reader forces
  rotation 0 (the player is a fixed landscape panel); closing the book stops playback.
- `app.rsf` Version bumped 0 -> 1 => TitleId `0x000400000E0B0001` (HOME icon-cache refresh).

### 9.3 Build / test

- New textures are regular `gfx/*.png` + `*.t3s` inputs: `build.py` runs tex3ds for every `.t3s`
  and packages `romfs/gfx/*.t3x`; no extra link libraries are needed (sockets + CSND live in
  libctru, `dr_mp3` is header-only and uses `-lm` which is already linked).
- New acceptance script: `tests/run_v17.py` (boot intro / scan animation / shelf / menus / WiFi
  HTTP E2E / MP3 sync / static icon-SMDH-banner checks / clean exit) -> `tests/REPORT-V17.md`,
  `tests/summary-v17.json`, `tests/shots/v17/`. Historical v1.6 suite (`tests/run_v14.py`) is
  kept for reference but its pixel assertions target the v1.6 animation.

## 10. v1.7.1 changes (real-device feedback fixes + MOBI)

- **HOME icon**: two independent bugs, both fixed:
  1. `app.rsf` UniqueId `0xE0B00` -> **`0xE0B10`** (Version 0) => TitleId `0x000400000E0B1000`. The HOME
     menu icon cache is keyed by the version-stripped program id, so v1.7's Version-only bump
     (`…0E0B0001`) kept showing the old black cached icon; a brand-new UniqueId forces a fresh cache entry.
  2. **The hand-written SMDH had the wrong icon layout.** SMDH stores the small 24x24 icon first at
     `0x2040` (0x480 B) and the large 48x48 icon at `0x24C0` (0x1200 B), and the pixels are stored as
     **8x8 Morton-tiled RGB565** (not linear rows); the settings block needs
     `region_lockout@0x2018=0xFFFFFFFF` and `flags@0x2028=0x141` (Visible|RatingRequired|RecordUsage).
     Our old writer swapped large/small, wrote linear pixels and left the settings block zeroed, so HOME
     read an invalid icon and drew a black tile. `tools/make_smdh.py` now writes the correct format; the
     tile encoder/decoder was validated byte-exactly against the known-good `dist/iphone-duo.smdh`, and
     the packaged CIA ExeFS `icon.bin` decodes to the bright chibi face at both sizes.
     Install instructions still tell the user to delete the old duplicate icons once.
- **WiFi transfer robustness** (`wifi_transfer.c`): client handling rewritten for up to 4 concurrent
  clients (`WIFI_MAX_CLIENTS`), pending accepts drained every frame, idle "preconnect" sockets evicted
  when slots are full, per-connection header/tx/upload state machines, HTML cached and ref-counted so
  parallel GETs share one body; per-request diagnostics (`wifi: conn open/close`, `wifi: req`,
  `wifi: resp`) plus on-screen counters (requests/received/connections, last request) and `/status`
  gains `req=N`. SOC is initialized **once** (`ensureSoc`) and kept until `wifiTransferExit()` (app
  exit); `wifiTransferLeave()` only closes listener/clients (`soc=kept`), so repeated enter/leave no
  longer re-inits SOC (also removes a suspected source of the real-device instability).
  favicon -> 204, HTTP/1.0 and 1.1 accepted, absolute-form target, HEAD -> 204, keep-alive answered
  with `Connection: close`, Content-Length always matches the real body.
- **MP3 seek** (`mp3_player.c`): new `mp3TouchDown/Move/Up` + `mp3SeekPercent`. The bottom player's
  progress bar hitbox (physical x14..306, y58..88) starts a drag preview; release commits the seek.
  Seek is implemented by stopping CSND + execCmds, computing the target source frame byte offset
  (time * source sample rate, works for 44.1k/48k), reopening the decoder at that offset, resetting the
  resampler/double buffer and refilling the first block, restoring the previous play/pause state.
  (`drmp3_seek_to_pcm_frame` was rejected: without a seek table it decodes from the start, far too slow
  on an old 3DS.) CBR accuracy ~1 MPEG frame; VBR+TOC ~0.4%; no-TOC VBR is byte-proportional.
  `mp3Stop/Exit` were hardened (stop channel + execCmds before closing/freeing; idempotent exit;
  step logs).
- **Real-device crash fix** (`ui_reader.c`): `uiReaderUpdate` cached `ReaderView *rv = g_app.rv;` but
  the reader menu ("返回书架") and menu touches call `closeReader()` -> `appCloseBook()` -> `rvClose()`,
  which frees the ReaderView; the function then kept using the stale pointer for page bookkeeping /
  `rvPageIsImage` / `rvPreload` — a use-after-free that v1.7's new 128 KB linear MP3 buffer and 1 MB
  WiFi SOC allocation made reproducible (heap layout change). Guards were added after `menuActivate()`
  and after `handleTouch()` (`if (!g_app.rv || g_app.screen != APP_SCREEN_READER) return;`), and the
  close path now writes breadcrumb logs (`reader close:/close:/shelf:`) so a future real-device crash
  pinpoints the last completed step.
- **MOBI format** (`doc_mobi.c`, `doc.c`, `doc.h`, `scan.c`): BOOK_MOBI = 3; PalmDB -> MOBI header +
  EXTH -> PalmDOC LZ77 or uncompressed text records -> streaming HTML-to-text (paragraphs `\n`,
  headings 0x01, `<img recindex>` -> 0x02 + PDB record refs); title/author/cover via EXTH; lazy image
  and cover reads from PDB records (no whole-book decode); .mobi/.prc/.azw discovered by all scan
  modes; HUFF/CDIC, KF8-only and DRM return clear Chinese errors. Also fixed `libLoad`'s old
  `kind > 2` cache validation which would have discarded any library containing a MOBI book.
- **Build/test**: new acceptance expectations for the new hashes/TitleId; the v1.7.1 QA suite adds
  MOBI and MP3-seek flows plus the WiFi diagnostics/multi-connection checks. All dev caches stay on
  the F: drive (build/tmp, cache/v18/...).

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
