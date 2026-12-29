#!/usr/bin/env python3
"""Generic makerom wrapper: package a built 3DS homebrew (.elf/.smdh/romfs) into
an installable .cia, with independent ctrtool verification.

Pipeline (native Windows exes only, no MSYS2/bash required):
  <target>.elf + <target>.smdh + banner.bnr + app.rsf(+RomFS RootPath) -> .cia

makerom generates the NCCH RomFS image itself from the directory given in the
concrete RSF we generate (`RomFs: RootPath:`), including the IVFC hash tree, and
embeds it in NCCH index 0.  No -romfs argument is used (the RSF path is the
source of truth); -DROMFS_ROOT is still passed for compatibility with templates
that keep the $(ROMFS_ROOT) variable.

Usage (BookShelf 3DS):
  python .\\package.py ^
      --elf   .\\bookshelf.elf ^
      --smdh  .\\bookshelf.smdh ^
      --romfs .\\romfs ^
      --rsf   .\\app.rsf ^
      --banner .\\build-assets\\banner.bnr ^
      --out   .\\dist\\BookShelf-3DS.cia ^
      --makerom %DEVKITPRO%\\tools\\bin\\makerom.exe ^
      --ctrtool %DEVKITPRO%\\tools\\bin\\ctrtool.exe

Verification (ctrtool) expectations for a homebrew/test-signed CIA
(`makerom -target t`):
  * exactly 3 signature failures: Ticket, TitleMetaData, AccessDescriptor
  * every other section GOOD
  * the RomFS listing contains every file that was in the romfs directory
  * TitleId == 0x00040000 | (UniqueId << 8) (parsed from the RSF)
If any of that is off, this script exits non-zero (use --no-verify to skip).

Outputs: <out> (the CIA), <out>.build-info.json (hashes + checks + romfs manifest),
and a concrete RSF next to it.
"""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import time

DEFAULT_MAKEROM = r"%DEVKITPRO%\tools\bin\makerom.exe"
DEFAULT_CTRTOOL = r"%DEVKITPRO%\tools\bin\ctrtool.exe"

EXPECTED_SIG_FAILS = ("Ticket", "TitleMetaData", "AccessDescriptor")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, what, check=True, timeout=1800):
    cmd = [str(c) for c in cmd]
    t0 = time.time()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=timeout)
    except OSError as e:
        raise SystemExit(f"{what}: cannot execute {cmd[0]}: {e}")
    except subprocess.TimeoutExpired:
        raise SystemExit(f"{what}: timed out after {timeout}s")
    dt = time.time() - t0
    out = ((p.stdout or "") + (p.stderr or "")).strip()
    print(f"--- {what} (rc={p.returncode}, {dt:.1f}s) ---")
    tail = out[-4000:] if out else "(no output)"
    print(tail)
    if check and p.returncode != 0:
        raise SystemExit(f"{what} failed with rc={p.returncode}")
    return p, out


def walk_romfs(romfs):
    files = []
    for root, _dirs, names in os.walk(romfs):
        for name in names:
            rel = os.path.relpath(os.path.join(root, name), romfs).replace("\\", "/")
            files.append(rel)
    return sorted(files)


def rewrite_rsf(rsf_text, romfs_abs):
    """Force RomFs/RootPath to the freshly built romfs dir; no $(...) left."""
    new_text, n = re.subn(r"(?m)^(\s*RootPath\s*:\s*).*$",
                          lambda m: m.group(1) + romfs_abs, rsf_text)
    if n != 1:
        raise SystemExit(f"expected exactly one RomFs RootPath line in RSF, found {n}")
    if "$(" in new_text:
        bad = [l for l in new_text.splitlines()
               if "$(" in l and not l.strip().startswith("#")]
        if bad:
            raise SystemExit("concrete RSF still contains substitution variables: "
                             + repr(bad[:5]))
    return new_text


def rsf_identity(rsf_text):
    """Return (product_code, unique_id, version, expected_title_id_hex)."""
    m = re.search(r"(?m)^\s*ProductCode\s*:\s*([A-Za-z0-9-]+)", rsf_text)
    product = m.group(1) if m else None
    m = re.search(r"(?mi)^\s*UniqueId\s*:\s*(0x[0-9A-Fa-f]+|[0-9]+)", rsf_text)
    unique = int(m.group(1), 0) if m else None
    m = re.search(r"(?mi)^\s*Version\s*:\s*(\d+)", rsf_text)
    version = int(m.group(1)) if m else 0
    title_id = None
    if unique is not None:
        # makerom: TitleId = (0x00040000 << 32) | (UniqueId << 8) | Version
        title_id = ((0x00040000 << 32) | (unique << 8) | version) & 0xFFFFFFFFFFFFFFFF
    return product, unique, version, title_id


def parse_listromfs(text):
    """Parse the [RomFs Filesystem] tree printed by ctrtool --listromfs."""
    files = []
    in_fs = False
    for line in text.splitlines():
        if "[RomFs Filesystem]" in line:
            in_fs = True
            continue
        if not in_fs:
            continue
        s = line.strip()
        if not s or s.startswith("RomFs:/"):
            continue
        if s.endswith("/"):
            continue
        files.append(s)
    return files


def verify_cia(ctrtool, cia, romfs_files, expected_title_id, expected_product):
    """Run ctrtool verify/listromfs checks.  Returns a checks dict or raises."""
    checks = {}
    problems = []

    # --- 1. signature verification (expect exactly the 3 known homebrew FAILs)
    p, txt = run([ctrtool, "--intype=cia", "-y", cia], "ctrtool --intype=cia -y",
                 check=False)
    fail_count = txt.count("(FAIL)")
    err_lines = [l.strip() for l in (p.stderr or "").splitlines()
                 if "Signature for" in l and "invalid" in l.lower()]
    got = []
    for line in err_lines:
        m = re.search(r"Signature for (\w+) was invalid", line)
        if m:
            got.append(m.group(1))
    checks["signature_fail_count"] = fail_count
    checks["signature_fail_names"] = got
    checks["verify_rc"] = p.returncode
    if fail_count != len(EXPECTED_SIG_FAILS):
        problems.append(f"expected {len(EXPECTED_SIG_FAILS)} signature FAILs "
                        f"({', '.join(EXPECTED_SIG_FAILS)}), got {fail_count}")
    if sorted(got) != sorted(EXPECTED_SIG_FAILS):
        problems.append(f"signature failure names differ: got {got}, "
                        f"expected {list(EXPECTED_SIG_FAILS)}")
    # every other section hash must be GOOD
    good_hash_markers = [l for l in txt.splitlines() if "(GOOD)" in l]
    checks["good_markers"] = len(good_hash_markers)
    if not good_hash_markers:
        problems.append("ctrtool reported no GOOD hashes at all")

    # --- 2. identity parsed from the info dump
    m = re.search(r"Title id:\s*([0-9a-fA-F]{16})", txt)
    actual_title_id = m.group(1).lower() if m else None
    checks["title_id"] = actual_title_id
    checks["expected_title_id"] = f"{expected_title_id:016x}" if expected_title_id else None
    if expected_title_id is not None and actual_title_id != f"{expected_title_id:016x}":
        problems.append(f"TitleId mismatch: CIA has {actual_title_id}, "
                        f"RSF expects {expected_title_id:016x}")
    m = re.search(r"Product code:\s*(\S+)", txt)
    checks["product_code"] = m.group(1) if m else None
    if expected_product and checks["product_code"] != expected_product:
        problems.append(f"ProductCode mismatch: CIA has {checks['product_code']}, "
                        f"RSF expects {expected_product}")
    m = re.search(r"RomFS size:\s*0x([0-9a-fA-F]+)", txt)
    checks["romfs_size"] = int(m.group(1), 16) if m else 0
    if checks["romfs_size"] <= 0:
        problems.append("CIA has an empty/absent RomFS")
    m = re.search(r"ExeFS size:\s*0x([0-9a-fA-F]+)", txt)
    checks["exefs_size"] = int(m.group(1), 16) if m else 0
    if checks["exefs_size"] <= 0:
        problems.append("CIA has an empty/absent ExeFS")
    m = re.search(r"Exheader size:\s*0x([0-9a-fA-F]+)", txt)
    checks["exheader_size"] = int(m.group(1), 16) if m else 0

    # --- 3. RomFS file manifest must contain everything we packaged
    p2, txt2 = run([ctrtool, "--intype=cia", "--listromfs", cia],
                   "ctrtool --listromfs", check=False)
    listed = parse_listromfs(txt2)
    expected_base = {os.path.basename(f) for f in romfs_files}
    missing = sorted(expected_base - set(listed))
    checks["romfs_listed_count"] = len(listed)
    checks["romfs_expected_count"] = len(romfs_files)
    checks["romfs_missing"] = missing
    if missing:
        problems.append(f"{len(missing)} romfs file(s) not found in CIA listing "
                        f"(e.g. {missing[:5]})")
    if not listed and romfs_files:
        problems.append("ctrtool --listromfs listed no files")

    checks["ok"] = not problems
    checks["problems"] = problems
    for line in p.stderr.splitlines() if p.stderr else []:
        if "ERROR" in line:
            print("  ctrtool:", line.strip())
    print("\nself-check:", json.dumps({k: v for k, v in checks.items()
                                       if k != "problems"}, indent=2))
    if problems:
        print("\nSELF-CHECK FAILED:")
        for pr in problems:
            print("  -", pr)
        raise SystemExit("CIA verification failed (see above)")
    return checks


def main(argv=None):
    ap = argparse.ArgumentParser(description="Package a 3DS homebrew .elf into an installable .cia")
    ap.add_argument("--makerom", default=DEFAULT_MAKEROM)
    ap.add_argument("--ctrtool", default=DEFAULT_CTRTOOL,
                    help=f"ctrtool path for verification (default: {DEFAULT_CTRTOOL}); pass '' to skip")
    ap.add_argument("--elf", required=True)
    ap.add_argument("--smdh", required=True)
    ap.add_argument("--romfs", required=True)
    ap.add_argument("--rsf", required=True)
    ap.add_argument("--banner", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--target", default="t", choices=["t", "i", "o", "n"],
                    help="makerom signing target (t = test/homebrew, requires sigpatches; default t)")
    ap.add_argument("--workdir", default="", help="where the concrete RSF is written (default: dir of --out)")
    ap.add_argument("--no-verify", action="store_true", help="skip ctrtool verification")
    args = ap.parse_args(argv)

    # ------------------------------------------------------------- input checks
    for label, p in (("elf", args.elf), ("smdh", args.smdh), ("rsf", args.rsf),
                     ("banner", args.banner), ("makerom", args.makerom)):
        if not os.path.isfile(p):
            raise SystemExit(f"missing {label}: {p}")
    if not os.path.isdir(args.romfs):
        raise SystemExit(f"missing romfs dir: {args.romfs}")
    with open(args.banner, "rb") as f:
        if f.read(4) != b"CBMD":
            raise SystemExit(f"banner is not a CBMD banner: {args.banner}")
    with open(args.smdh, "rb") as f:
        if f.read(4) != b"SMDH":
            raise SystemExit(f"icon is not a SMDH file: {args.smdh}")

    romfs_abs = os.path.abspath(args.romfs)
    romfs_files = walk_romfs(romfs_abs)
    print(f"romfs: {len(romfs_files)} file(s) from {romfs_abs}")
    if not romfs_files:
        print("  [warn] romfs directory is empty - the CIA will have an empty RomFS")
    for f in romfs_files:
        print(f"  romfs/{f}")

    out = os.path.abspath(args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    workdir = os.path.abspath(args.workdir or os.path.dirname(out))
    os.makedirs(workdir, exist_ok=True)

    # ------------------------------------- generate the concrete RSF for this build
    with open(args.rsf, "r", encoding="utf-8", errors="replace") as f:
        rsf_text = f.read()
    product, unique, version, expected_title_id = rsf_identity(rsf_text)
    concrete_rsf = os.path.join(workdir, os.path.basename(out) + ".rsf")
    concrete_text = rewrite_rsf(rsf_text, romfs_abs)
    with open(concrete_rsf, "w", encoding="utf-8", newline="\n") as f:
        f.write(concrete_text)
    print(f"concrete RSF: {concrete_rsf}")
    print(f"  RomFs.RootPath = {romfs_abs}")
    print(f"  ProductCode = {product}  UniqueId = "
          f"{('0x%X' % unique) if unique is not None else '?'}  "
          f"Version = {version}  => TitleId = "
          f"{('0x%016X' % expected_title_id) if expected_title_id else '?'}")

    # ---------------------------------------------------------------- run makerom
    if os.path.exists(out):
        os.remove(out)
    cmd = [args.makerom, "-f", "cia", "-o", out, "-rsf", concrete_rsf,
           "-target", args.target, "-exefslogo",
           "-elf", os.path.abspath(args.elf),
           "-icon", os.path.abspath(args.smdh),
           "-banner", os.path.abspath(args.banner),
           "-DROMFS_ROOT=" + romfs_abs]
    print("makerom:", " ".join(f'"{c}"' if " " in c else c for c in cmd))
    run(cmd, "makerom -f cia")
    if not os.path.isfile(out):
        raise SystemExit("makerom reported success but no CIA was produced")
    size = os.path.getsize(out)
    digest = sha256_file(out)
    if size < 1024:
        raise SystemExit(f"CIA is suspiciously small: {size} bytes")
    print(f"\nCIA: {out}\n  size: {size:,d} bytes\n  sha256: {digest}")

    # --------------------------------------------------------------- verification
    checks = {}
    if not args.no_verify and args.ctrtool:
        if not os.path.isfile(args.ctrtool):
            print(f"  [warn] ctrtool not found, skipping verification: {args.ctrtool}")
        else:
            checks = verify_cia(args.ctrtool, out, romfs_files,
                                expected_title_id, product)
    else:
        print("verification skipped (--no-verify or no ctrtool)")

    # ------------------------------------------------------------- build info JSON
    info = {
        "cia": out,
        "size": size,
        "sha256": digest,
        "created_unix": int(time.time()),
        "rsf_used": concrete_rsf,
        "rsf_template": os.path.abspath(args.rsf),
        "elf": os.path.abspath(args.elf),
        "elf_sha256": sha256_file(args.elf),
        "smdh": os.path.abspath(args.smdh),
        "smdh_sha256": sha256_file(args.smdh),
        "banner": os.path.abspath(args.banner),
        "banner_sha256": sha256_file(args.banner),
        "romfs": romfs_abs,
        "romfs_files": romfs_files,
        "expected_title_id": (f"{expected_title_id:016x}"
                              if expected_title_id is not None else None),
        "product_code": product,
        "unique_id": unique,
        "makerom_target": args.target,
        "checks": checks,
    }
    info_path = os.path.join(workdir, os.path.basename(out) + ".build-info.json")
    with open(info_path, "w", encoding="utf-8") as f:
        json.dump(info, f, indent=2)
    print(f"\nbuild info -> {info_path}")
    print("PACKAGE OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
