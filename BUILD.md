# BookShelf 3DS / 轻书架 — Build, Package & Smoke-Test Guide

Owner: **builder** teammate. This document is the single source of truth for producing
`<target>.elf` / `.smdh` / `.3dsx` / installable `.cia` and for booting the result in
Azahar with a screenshot proof. No `make`, no `sh`/bash: everything is driven by plain
Python 3.14 + native Windows toolchain exes.

Project root: `.`
Python:       `python`
devkitPro:    `C:\devkitPro`

---

## 0. TL;DR (copy-paste, proven working)

```bat
:: 1) build 3dsx + smdh + elf
python .\build.py ^
    --devkitpro C:\devkitPro ^
    --src . --target bookshelf --jobs 8 ^
    --title "BookShelf 3DS" --desc "E-book reader for old Nintendo 3DS" --author "deepseek"

:: 2) package the installable CIA (makerom + ctrtool verification)
::    NOTE: final release uses the Lead's custom multilingual SMDH + custom banner
::    (build-assets\bookshelf.smdh = JP 本棚 / EN BookShelf / ZH 轻书架, banner.bnr = custom art).
::    The bookshelf.smdh produced by build.py in the project root is a generic fallback.
python .\package.py ^
    --elf    .\bookshelf.elf ^
    --smdh   .\build-assets\bookshelf.smdh ^
    --romfs  .\romfs ^
    --rsf    .\app.rsf ^
    --banner .\build-assets\banner.bnr ^
    --out    .\dist\BookShelf-3DS.cia ^
    --makerom %DEVKITPRO%\tools\bin\makerom.exe ^
    --ctrtool %DEVKITPRO%\tools\bin\ctrtool.exe

:: 3) dual-screen reader acceptance (real sample books + touch/swipe/rotation)
python .\tests\run_dual_screen.py
::    -> tests\REPORT-DUAL.md + tests\summary-dual.json + tests\shots\dual\

:: 4) smoke project: build + package + boot in Azahar with RPC screenshot proof
python .\build.py --devkitpro C:\devkitPro --src .\_smoke --target smoke --jobs 8
python .\package.py --elf .\_smoke\smoke.elf --smdh .\_smoke\smoke.smdh --romfs .\_smoke\romfs --rsf .\app.rsf --banner .\build-assets\banner.bnr --out .\_smoke\dist\smoke.cia --makerom %DEVKITPRO%\tools\bin\makerom.exe --ctrtool %DEVKITPRO%\tools\bin\ctrtool.exe
python .\_smoke\capture_proof.py
```

Expected final lines: `BUILD OK`, `PACKAGE OK`, `PROOF OK`.

---

## 1. Files owned by the builder

| File | What it does |
|---|---|
| `build.py` | generic build driver: tex3ds → compile (`source/*.c`, depfiles, threaded) → link → smdhtool → 3dsxtool |
| `package.py` | generic makerom wrapper: emits a concrete RSF, builds the `.cia`, verifies it with ctrtool, writes `<out>.build-info.json` |
| `app.rsf` | CIA metadata/permissions. Copied from the proven `.\build-assets\iphone-duo.rsf`; only `Title=Bookshelf`, `ProductCode=CTR-N-EBK1`, `UniqueId=0xE0B10` changed (v1.7.1) (Old3DS settings kept: 64MB, 268MHz, no L2, no Core2). TitleId = `0x000400000E0B1000` (v1.7.1). |
| `build-assets/` | generated `banner.png` (256x128), `banner.wav` (22050 Hz 16-bit mono), `banner.bnr` (`CBMD`) |
| `tools/make_banner.py` | generates the placeholder banner art + chime and runs `bannertool makebanner` |
| `_smoke/` | self-contained smoke project proving the whole pipeline (citro2d + romfs, no font/format deps) |
| `_smoke/capture_proof.py` | launches the Lead's Azahar copy, waits for RPC, screenshots, validates pixels, kills the emulator |
| `icon.png` | 48x48 PNG SMDH icon for the main project (smoke: `_smoke/icon.png`) |
| `dist/` | final artifacts (`BookShelf-3DS.cia`, build-info, concrete RSF) |

`build.py` **only creates/overwrites `romfs/gfx/*.t3x`** — static files already in
`romfs/` (e.g. `gbk.bin`) are preserved and packaged automatically.

---

## 2. `build.py` in detail

```
python .\build.py --devkitpro <dkp> --src <project> --target <name> [--jobs N] [--skip-3dsx] [--title T] [--desc D] [--author A] [--force]
```

Steps (each fails loudly with the compiler output + first error lines):

1. **[1/5] tex3ds** — for every `gfx/*.t3s`: `tex3ds -i file.t3s -H build/file.h -d build/file.d -o romfs/gfx/file.t3x`.
   Skipped when `romfs/gfx/*.t3x` + `build/*.h` are newer than the `.t3s` and every `.png` it references.
2. **[2/5] compile** — every `source/*.c` → `build/*.o` with `-MMD -MP` depfiles, threaded (`--jobs`).
   Incremental: an object is rebuilt when its source **or any dependency in its `.d` file** is newer.
   A flags stamp (`build/.buildflags`) forces a full recompile when flags/includes/source list change.
   Flags: `-g -Wall -Wextra -O2 -mword-relocations -ffunction-sections -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__`.
   Includes: `<src>/include`, `<dkp>/libctru/include`, `<dkp>/portlibs/3ds/include`, `<src>/build`.
3. **[3/5] link** — `-specs=3dsx.specs`, `-Wl,-Map,<target>.map`,
   libs `-lcitro2d -lcitro3d -lctru -ljpeg -lpng -lminizip -lz -lm`
   (`-lminizip` before `-lz` on purpose: static archive symbol resolution order).
4. **[4/5] smdh** — `smdhtool --create "<title>" "<desc>" "<author>" icon.png <target>.smdh`.
   `icon.png` must be exactly **48x48**. Defaults: title = `--target`, desc = `Homebrew e-book reader`, author = `deepseek`.
5. **[5/5] 3dsx** — `3dsxtool <target>.elf <target>.3dsx --smdh=<target>.smdh --romfs=<src>/romfs`
   (skip with `--skip-3dsx`).

End of a good run:

```
=== outputs ===
  bookshelf.elf   ... bytes  sha256=...
  bookshelf.smdh  ... bytes  sha256=...
  bookshelf.map   ... bytes  sha256=...
  bookshelf.3dsx  ... bytes  sha256=...
  romfs/: N file(s), M bytes (gfx: K .t3x)
BUILD OK
```

Notes:
* Outputs land in `<src>` (`<target>.elf/.smdh/.map/.3dsx`), objects/headers in `<src>/build/`.
* `TMP`/`TEMP`/`TMPDIR` are forced to `<src>/build/tmp` for every tool (the sandbox TEMP is unreliable for child processes).
* Diagnostics are designed for integration debugging: `FAIL: file.c` plus up to 10
  `file:line:error:` lines immediately, then the full output for failed files at the end.
* If the main tree has WIP files from other teammates (missing headers, contract mismatches),
  the compile step exits 1 with those per-file diagnostics — this is expected during integration,
  not a build-script problem.

---

## 3. `package.py` in detail

```
python .\package.py --elf <t>.elf --smdh <t>.smdh --romfs <src>\romfs ^
    --rsf app.rsf --banner build-assets\banner.bnr --out dist\Name.cia ^
    --makerom %DEVKITPRO%\tools\bin\makerom.exe ^
    --ctrtool %DEVKITPRO%\tools\bin\ctrtool.exe
```

What it does:
1. validates inputs (ELF exists, SMDH starts with `SMDH`, banner starts with `CBMD`, romfs dir exists);
2. writes a **concrete RSF** next to the output (`<out>.rsf`): `RomFs: RootPath` is replaced with the
   absolute romfs directory, so **no literal `$(ROMFS_ROOT)` is ever passed to makerom**;
3. parses `ProductCode` / `UniqueId` / `Version` from the RSF and prints the expected TitleId;
4. runs makerom:
   `makerom -f cia -o OUT.cia -rsf <concrete>.rsf -target t -exefslogo -elf ELF -icon SMDH -banner BNR -DROMFS_ROOT=<abs romfs>`
   (ROMFS is embedded by makerom from the RSF `RootPath`; there is **no `-romfs` argument**);
5. verifies the CIA with ctrtool (unless `--no-verify` / empty `--ctrtool`):
   * `ctrtool --intype=cia -y OUT.cia` → **exactly 3 FAILs** are expected (`Ticket`, `TitleMetaData`,
     `AccessDescriptor` signatures — normal for `makerom -target t` homebrew, Luma3DS sigpatches required on device),
     everything else must be `(GOOD)`;
   * TitleId must equal the RSF-derived value (`0x000400000E0B1000` for v1.7.1 `app.rsf`);
   * ProductCode must match the RSF (`CTR-N-EBK1`);
   * RomFS/ExeFS must be non-empty;
   * `ctrtool --intype=cia --listromfs OUT.cia` must list every file that was in `romfs/`;
6. writes `<out>.build-info.json` (sizes, sha256s, romfs manifest, ctrtool checks, title id, tool target).

Exit codes: `0` + `PACKAGE OK` on success; non-zero with the failing check printed otherwise.

### 3.1 Final main-app CIA (v1.7.1: WiFi fixes + MP3 seek + crash fix + MOBI, produced & verified)

Command: the §0 step 2 (custom `build-assets\bookshelf.smdh` + custom `banner.bnr`).
For v1.7.1 the art tools are only needed when the source art changes:

```bat
python .\tools\make_chibi_art.py    :: icon.png + banner.png + chibi_8frames
python .\tools\make_boot_art.py     :: boot_eye_*.png + boot_poster.png (from the local DSH wallpaper video)
python .\tools\make_smdh.py .\build-assets\icon.png .\build-assets\bookshelf.smdh
python .\tools\make_banner.py --png .\build-assets\banner.png --wav .\build-assets\banner.wav --out .\build-assets\banner.bnr
```

`app.rsf` **UniqueId = 0xE0B10, Version = 0** for v1.7.1 (UniqueId was 0xE0B00):
makerom derives `TitleId = (0x00040000 << 32) | (UniqueId << 8) | Version`, so the v1.7.1
TitleId is **`0x000400000E0B1000`**. This is the real HOME-icon fix: the HOME menu icon cache
is keyed by the *version-stripped* program id, so v1.7's Version 0->1 bump (`…0E0B0001`) kept
showing the old black cached icon. A brand-new UniqueId makes HOME treat the app as a new title
and read the new SMDH icon/banner. `package.py` derives the expected TitleId from the RSF and
verifies it with ctrtool automatically.

```
.\dist\BookShelf-3DS.cia                 3,290,048 B
  sha256 1850613f233a028c0ad06e274d1f31cfc842011c248625801b50944761797873
  built from bookshelf.elf sha256
    d42f91e318bf5dc9761ef0ab0ba83009a9463105da80de74cebc1f9c668a51b4
  TitleId 0x000400000E0B1000   ProductCode CTR-N-EBK1   -target t
  RomFS 2,580,480 B / 8 files: gbk.bin, gfx/cjk_0.t3x, gfx/cjk_1.t3x, gfx/chibi.t3x,
    gfx/boot_eye_closed.t3x, gfx/boot_eye_half.t3x, gfx/boot_eye_open.t3x, gfx/boot_poster.t3x
  ExeFS 676,352 B, ExeHeader 1,024 B
  ctrtool -y: 27 GOOD + exactly 3 expected signature FAILs; all other sections GOOD
  embedded ExeFS icon.bin == build-assets\bookshelf.smdh (14,016 B, sha 2b69feef…):
    small 24x24 icon @0x2040, large 48x48 icon @0x24C0, **8x8 Morton-tiled RGB565**,
    region lockout@0x2018=0xFFFFFFFF, flags@0x2028=0x141 — decoded large icon is the
    bright chibi front face (this layout is the actual HOME-black-icon fix)
  embedded banner section == sha256(build-assets\banner.bnr) (73,220 B, sha 0fa1a495…, CBMD)
.\dist\BookShelf-3DS.3dsx                3,445,084 B
  sha256 e55b7a95f5e839ff704508fdcad522278f5c8fd171327aa58565deea0a2629be
  (same build as the packaged elf; v1.7.1 acceptance suite in tests\REPORT-V171.md)
.\dist\BookShelf-3DS.cia.rsf              (concrete RSF used)
.\dist\BookShelf-3DS.cia.build-info.json  (hashes + romfs manifest + checks)
.\dist\proof\                             (CIA install + boot proof, see §5)
```

Rebuild rule: the CIA embeds `bookshelf.elf` at package time. Whenever `bookshelf.elf` is
rebuilt, re-run §0 step 2 (2 s) — otherwise the CIA is stale. **Art assets changed?** also
regenerate SMDH/banner.bnr first (icon.png -> SMDH, banner.png+wav -> banner.bnr).

Manual verification (equivalent):

```bat
%DEVKITPRO%\tools\bin\ctrtool.exe --intype=cia -y .\dist\BookShelf-3DS.cia
%DEVKITPRO%\tools\bin\ctrtool.exe --intype=cia --listromfs .\dist\BookShelf-3DS.cia
```

Expected tail of the `-y` run (stderr):

```
[ctrtool::CiaProcess ERROR] Signature for Ticket was invalid.
[ctrtool::CiaProcess ERROR] Signature for TitleMetaData was invalid.
[ctrtool::ExHeaderProcess ERROR] Signature for AccessDescriptor was invalid.
```

...and `(GOOD)` on Certificate/NCCH/ExeFS/IVFC/RomFS hashes, plus a `[RomFs Filesystem]` tree
listing every packaged romfs file.

---

## 4. Banner (`build-assets/banner.bnr`)

`bannertool 1.2.3` needs **both** a 256x128 PNG and a WAV; a banner alone is not accepted.

```bat
:: regenerate placeholder art + 2-note chime + .bnr (reproducible from a clean tree)
python .\tools\make_banner.py

:: or with final art from the Lead
python .\tools\make_banner.py --png art\banner.png --wav art\chime.wav --out build-assets\banner.bnr
```

Outputs `build-assets/banner.png` (256x128 RGB), `banner.wav` (22050 Hz, 16-bit mono, ~1.25 s),
`banner.bnr` (validated magic `CBMD`). Placeholder art: warm wood bookshelf, "轻书架" + "BOOKSHELF 3DS".
The Lead may replace the art later — keep the 256x128 size and re-run.

---

## 5. Smoke project — end-to-end proof (already passing)

`_smoke/` is independent of the app modules: it renders with citro2d and reads `romfs:/smoke.txt`
(hand-coded 5x7 bitmap font, no font/format deps). It also carries a small
`gfx/smoke_atlas.t3s` + `gfx/smoke_atlas.png` test atlas so the tex3ds step
(`[1/5]`, including PNG-dependency-triggered regeneration) is exercised by the smoke pipeline
too — the generated `romfs/gfx/smoke_atlas.t3x` is what gets packaged into the CIA.

Build + package (commands in §0). Current artifacts:

```
.\_smoke\smoke.elf      ~1.24 MB
.\_smoke\smoke.smdh     14,016 B
.\_smoke\smoke.3dsx     110,660 B (romfs: smoke.txt + gfx/smoke_atlas.t3x)
.\_smoke\dist\smoke.cia 209,856 B   (title id 0x000400000E0B0000, 2 romfs files)
.\_smoke\dist\smoke.cia.build-info.json
.\_smoke\dist\smoke.cia.rsf
```

Boot + screenshot proof:

```bat
python .\_smoke\capture_proof.py
:: -> .\_smoke\proof\boot.png         (400x480 full screenshot)
:: -> .\_smoke\proof\boot_top.png     (400x240 top screen)
:: -> .\_smoke\proof\boot_bottom.png  (320x240 bottom screen)
:: -> .\_smoke\proof\proof.json       (pixel checks, fps, paths)
```

`capture_proof.py`:
* refuses to start if any `azahar.exe` is already running (only ONE emulator instance at a time;
  the RPC server listens on UDP `45987`, so two instances would collide);
* uses the **Lead's** emulator copy `.\azahar\lead-azahar\azahar.exe -w <game>.3dsx`
  (QA's copy `.\emulator` is theirs — never launch it here);
* polls `scripting/AzaharRPC.py` `process_list()` until the RPC server answers (up to 120 s);
* retries `save_screenshot()` until a frame matches the smoke app (navy top / teal bottom);
* asserts non-blank screens, expected background colours, white "SMOKE OK" pixels, green "ROMS OK" pixels;
* **always** kills the emulator it started (via `taskkill /PID <pid> /T /F`).

Minimal manual screenshot snippet (same RPC, if you need it inline):

```python
import sys, time
sys.path.insert(0, r".\azahar\lead-azahar\scripting")
from AzaharRPC import AzaharRPC
c = AzaharRPC(timeout=2.0, retries=1)
while True:                                   # wait for the RPC server
    try:
        c.process_list(); break
    except Exception:
        time.sleep(1)
time.sleep(3)                                 # let the app draw a few frames
c.save_screenshot(r".\_smoke\proof\boot.png")   # 400x480 PNG
# top = crop(0,0,400,240); bottom = crop(40,240,360,480)
```

Screenshot pixel layout returned by Azahar RPC (`save_screenshot`): a single **400x480** PNG,
top screen at `(0,0)-(400,240)`, bottom screen centred at `(40,240)-(360,480)`.

### Main app boot proof (once the tree links)

The same script boots any 3dsx; use the generic profile (it only asserts the emulator shows a
real rendered, non-blank frame because the app palette is not hardcoded here):

```bat
python .\_smoke\capture_proof.py ^
    --game .\bookshelf.3dsx ^
    --out  .\dist\proof ^
    --profile generic
:: -> dist\proof\boot.png (400x480) + boot_top.png + boot_bottom.png + proof.json
```

For a richer main-app acceptance flow (navigation, opening books, rotation) use the QA
teammate's `tests\harness.py` / `tests\run_reader_flow.py` instead; this builder script is the
build-pipeline boot check only.

### CIA install / boot proof (`_smoke/boot_cia.py`)

`capture_proof.py` boots a `.3dsx`. To prove the **packaged CIA** is installable and that the
installed program boots:

```bat
:: 1) install the CIA into Azahar's SDMC title store (azahar.exe -i) and verify .tmd/.app on disk
python .\_smoke\boot_cia.py install
::    -> user\sdmc\Nintendo 3DS\...\title\00040000\0e0b0000\content\00000000.tmd + <id>.app
::    -> prints INSTALL OK and writes dist\proof\install.json

:: 2) boot the installed title content and screenshot it (proves the installed program runs)
python .\_smoke\boot_cia.py probe ^
    --rom ".\azahar\lead-azahar\user\sdmc\Nintendo 3DS\*\*\title\00040000\0e0b0000\content\*.app" ^
    --out .\dist\proof
::    (pick the actual .app path; 400x480 screenshot + generic non-blank checks)
::    -> dist\proof\probe.png, proof\cia-boot.png

:: planning aid / pre-existing modes:
python .\_smoke\boot_cia.py home
python .\_smoke\boot_cia.py launch
```

Important Azahar limitation (verified): there is **no CLI option to boot the HOME menu**.
`azahar.exe -w` without a game opens the Qt game list and never starts emulation, so the RPC
server never comes up (an earlier `launch`-mode idea of driving the HOME menu with RPC input is
not usable). The practical CIA boot proof is therefore: install with `-i`, then boot the
installed content `.app` directly (`probe`) — this is exactly the program the CIA installed;
together with the `install.json` title-store evidence it proves the CIA is installable and boots.

All modes obey the single-emulator rule (abort if another `azahar.exe` runs, kill only the
process they started). Note the installed title's `.app`/`.tmd` filename changes per build
(content id), so always glob the title dir instead of hardcoding.

For a **populated** shelf screenshot, copy the testdata into the emulator SD card first
(the Lead's emulator copy shown here; create/clean it while no emulator is running):

```bat
:: populated SD: books/, novels/ fixtures + fresh reader state
python -c "import shutil,os; src=r'.\testdata'; dst=r'.\azahar\lead-azahar\user\sdmc\books'; os.makedirs(dst,exist_ok=True); [shutil.copytree(os.path.join(src,n),os.path.join(dst,n)) if os.path.isdir(os.path.join(src,n)) else shutil.copy2(os.path.join(src,n),os.path.join(dst,n)) for n in os.listdir(src)]"
```

Then `boot_cia.py full --interact book` (probe after install) captures:
`dist\proof\cia-boot.png` (populated shelf) and `dist\proof\cia-open-book.png` (EPUB reader page
after an RPC `A` press), plus `cia-boot.json` with both screenshots and hashes.

**Final delivered proof (v1.3 SHIP BUILD, verified 2026-11-09 12:1x, Azahar 2127.0-alpha4, Lead's emulator copy):**

```
build   : bookshelf.elf sha256 ddc721b4…  bookshelf.3dsx sha256 afc9cc20…
          (acceptance: tests\run_dual_screen.py 184/184 checks, 3 flows, 0 required failures)
command : python _smoke\boot_cia.py full --interact book --interact-steps 1 --boot-wait 9 --out dist\proof
install : azahar.exe -i dist\BookShelf-3DS.cia  -> INSTALL OK
          user\sdmc\Nintendo 3DS\...\title\00040000\0e0b0000\content\<id>.tmd + <id>.app
boot    : azahar.exe -w <installed .app> -> process_list 'Bookshel' (0x000400000E0B0000)
shelf   : dist\proof\cia-boot.png       -> 轻书架 shelf (populated SD, real covers)
reader  : dist\proof\cia-open-book.png  -> RPC RIGHT + A: DUAL-SCREEN reader page
json    : dist\proof\proof.json + install.json, azahar stdout/stderr logs
```

At the same time the acceptance suite passed on the matching 3dsx (`bookshelf.3dsx` sha256
`afc9cc20…`, same build as the packaged elf `ddc721b4…`): 184/184 checks
(epub 93 / extra 52 / category 39) — see `tests\REPORT-DUAL.md` and
`tests\shots\dual\contact_sheet.png`. The same build was also deployed to the real 3DS SD via
FTPD (`tools/ftp_3ds.py deploy`) for hardware testing (see `docs\REAL-DEVICE.md`).

---

## 6. Rebuilding after source changes

* Just re-run `build.py`: depfiles (`build/*.d`) rebuild only changed `.c`/`.h` files; `gfx`/`smdhtool`/link/3dsx are cheap.
* `.t3s` or a referenced `.png` changed → that atlas is regenerated automatically.
* Build flags changed → `build/.buildflags` mismatch forces a full recompile.
* Force everything: `--force` (or delete `build\` then rebuild).
* Link errors after adding a module: check the undefined symbol; libraries are already listed in §2.
* New `.c` file: just drop it into `source/` (no build-script edit); new atlas: drop `gfx/<name>.t3s`.
* Non-ASCII literals in `.c` files must be **UTF-8** (gcc default input charset); GBK bytes in a
  source file show up as `?`/mojibake on screen even when it compiles.

---

## 7. Pitfalls / gotchas (learned the hard way)

1. **No make/sh/bash/named pipes.** Use `build.py`/`package.py` (Python `subprocess` + native exes only).
2. **`C2D_Color32()` is a function, not a constant macro.** It cannot be used in a *static/global*
   initializer: `static const u32 palette[] = { C2D_Color32(...) };` fails with
   `initializer element is not constant`. Fix: keep palettes local (`const u32 p[] = {...}` inside a
   function) or use an `RGB32(r,g,b)` bit-macro (`r | g<<8 | b<<16 | 0xFF<<24`).
   (This hit `_smoke/source/main.c` and currently `ui_shelf.c`/`thumb.c` in the main tree.)
3. **smdhtool icon size:** exactly 48x48, or smdhtool fails/embeds garbage. Icons are generated by
   `_smoke/make_smoke_assets.py` (also writes the main project's `icon.png`).
4. **Banner needs audio + image.** A PNG-only banner is rejected by bannertool 1.2.3.
5. **`makerom` embeds RomFS through the RSF `RomFs: RootPath`, not `-romfs`.** `package.py` writes a
   concrete RSF with the absolute path and also passes `-DROMFS_ROOT` for template compatibility.
   Never leave a literal `$(ROMFS_ROOT)` in a hand-written concrete RSF.
6. **3 expected ctrtool signature FAILs are normal** for `-target t` CIAs (Ticket/TMD/AccessDescriptor).
   Any *other* FAIL means the package is broken. On a real console these CIAs need
   Luma3DS signature patches; install with FBI.
7. **TitleId derivation:** `TitleId = (0x00040000 << 32) | (UniqueId << 8) | Version`;
   `app.rsf` UniqueId `0xE0B10` → `0x000400000E0B1000`. UniqueId must be ≤ `0xFFFFF`.
8. **Link order matters:** `-lminizip` must appear before `-lz` (static archives resolve left to right);
   citro2d → citro3d → ctru.
9. **`romfs/` is shared:** build/package must never delete or rewrite static romfs files
   (`gbk.bin`, test fixtures). `build.py` only writes `romfs/gfx/*.t3x`.
10. **One Azahar instance only.** Two processes (Lead's + QA's) both binding RPC UDP 45987 will
    confuse clients. `capture_proof.py` checks `tasklist` first and kills only the process it started.
    The QA teammate owns `.\emulator` — never launch or kill it from here.
11. **3dsx title-id warning in the Azahar log is normal.** Look for real `error`/`crash` lines instead.
12. **If `build.py` prints `FAIL: x.c` with `initializer element is not constant`,** see #2;
    if it prints `No such file or directory` for a header, the owning teammate has not landed
    `include/` or the generated `build/*.h` yet (e.g. `cjk_font_map.h` from the font pipeline).
13. **`--jobs 8`** is a good default (8-16 fine); compile jobs are independent processes.

---

## 8. Acceptance checklist

- [x] `_smoke` `build.py` run → `BUILD OK`, elf/smdh/map/3dsx produced (hashes printed).
- [x] `_smoke` `package.py` run → `PACKAGE OK`, CIA present, ctrtool verify = exactly 3 expected FAILs,
      TitleId `000400000e0b0000`, ProductCode `CTR-N-EBK1`, RomFS listing contains `smoke.txt`.
- [x] `_smoke` `capture_proof.py` → `PROOF OK`, `proof/boot.png` + top/bottom crops + `proof.json`.
- [x] banner `CBMD` generated reproducibly, validated.
- [x] `app.rsf` Old3DS settings preserved (64MB / 268MHz / no L2 / no Core2 / SD access / services / deps).
- [x] main-project build attempted through `build.py`; per-file diagnostics written to
      `_smoke/main-build-attempt.log`. Full tree compiles, links and produces
      `bookshelf.elf` / `.smdh` / `.map` / `.3dsx` (final elf sha256 `325873fb...`).
- [x] main-project **CIA built + verified** with the custom SMDH/banner (see §3.1):
      2,859,968 B, sha256 `beb626bd...` (elf `ddc721b4...`), TitleId `000400000E0B0000`,
      exactly 3 expected FAILs, RomFS 3/3 files listed.
- [x] main app boots and renders: acceptance suite passed 184/184 checks (epub/extra/category) on the
      matching `.3dsx` (`afc9cc20...`, `tests\REPORT-DUAL.md`, `tests\shots\dual\contact_sheet.png`).
- [x] v1.2/v1.3 category flow: nested book folders become categories (Reader / Reader/魔女之旅), the list
      shows at boot without a full scan, entering a category uses a filename-level fast scan, the book
      title/author is refined lazily, B returns to the list, title-series classification, quit via the
      shelf menu (process ends cleanly; the v1.1 exit hang is fixed by the quit flag + no APT teardown).
- [x] real-device debug channel: FTPD discovery + log pull + deploy via `tools/ftp_3ds.py`
      (`docs/REAL-DEVICE.md`); v1.3 3dsx/cia uploaded to the 3DS SD and verified by remote size.
- [x] final **CIA install + boot** proof with populated SD: `boot_cia.py full --interact book` ->
      `dist\proof\cia-boot.png` (shelf) + `dist\proof\cia-open-book.png` (dual-screen reader page),
      `dist\proof\proof.json`, `install.json` (see §5).
- [x] WiFi install channel ready: `tools\serve_install.py` + `启动安装服务.bat` (HTTP 8000 + terminal/PNG
      QR code for FBI Remote Install), LAN 3DS discovery in `tools\lan_scan_3ds.py`,
      3dsx netloader push in `tools\push_3dsx.py` — see `docs\INSTALL-WIFI.md`.

---

## 9. Environment facts used

| Tool | Path |
|---|---|
| gcc | `C:\devkitPro\devkitARM\bin\arm-none-eabi-gcc.exe` (devkitARM 16.1.0) |
| tex3ds / smdhtool / 3dsxtool | `C:\devkitPro\tools\bin\` |
| libs | `...\devkitpro\libctru\lib`, `...\devkitpro\portlibs\3ds\lib` |
| makerom | `%DEVKITPRO%\tools\bin\makerom.exe` (v0.19.0) |
| bannertool | `.\tools-cia\bin\bannertool.exe` (v1.2.3) |
| ctrtool | `%DEVKITPRO%\tools\bin\ctrtool.exe` |
| Azahar (Lead's, CIA proof) | `.\azahar\lead-azahar\azahar.exe` (+ `scripting\AzaharRPC.py`, UDP 45987) |
| Azahar (tests/harness) | `.\emulator\azahar\` (RPC screenshot + input injection) |
| Install service | `python tools\serve_install.py` (HTTP 8000) + `启动安装服务.bat` |
