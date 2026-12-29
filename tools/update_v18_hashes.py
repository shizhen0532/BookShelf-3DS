"""Fill the v1.8.0 release hashes/sizes into tests/run_v18.py.

Run AFTER the final `build.py` + `package.py` (so bookshelf.3dsx / elf /
build-assets/bookshelf.smdh / build-assets/banner.bnr / dist/BookShelf-3DS.*
are the release artifacts). It patches only the EXPECT_* constants; every
other assertion stays untouched, so the generated report pins the exact
release build.
"""
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(r".")
RUN = ROOT / "tests" / "run_v18.py"


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    rom = ROOT / "bookshelf.3dsx"
    elf = ROOT / "bookshelf.elf"
    cia = ROOT / "dist" / "BookShelf-3DS.cia"
    smdh = ROOT / "build-assets" / "bookshelf.smdh"
    bnr = ROOT / "build-assets" / "banner.bnr"
    missing = [str(p) for p in (rom, elf, cia, smdh, bnr) if not p.exists()]
    if missing:
        print("missing artifacts:", missing, file=sys.stderr)
        return 2

    vals = {
        "EXPECT_ROM_SHA": sha256_file(rom),
        "EXPECT_ROM_SIZE": rom.stat().st_size,
        "EXPECT_ELF_SHA": sha256_file(elf),
        "EXPECT_CIA_SHA": sha256_file(cia),
        "EXPECT_CIA_SIZE": cia.stat().st_size,
        "EXPECT_SMDH_SHA": sha256_file(smdh),
        "EXPECT_BANNER_SHA": sha256_file(bnr),
    }
    text = RUN.read_text(encoding="utf-8")
    for name, value in vals.items():
        if isinstance(value, str):
            pattern = rf'^{name} = ".*"$'
            repl = f'{name} = "{value}"'
        else:
            pattern = rf'^{name} = .*$'
            repl = f'{name} = {value}'
        text, n = re.subn(pattern, repl, text, count=1, flags=re.MULTILINE)
        if n != 1:
            print(f"FAILED to patch {name}", file=sys.stderr)
            return 3
        print(f"{name} = {value}")
    RUN.write_text(text, encoding="utf-8")
    print("patched", RUN)
    return 0


if __name__ == "__main__":
    sys.exit(main())
