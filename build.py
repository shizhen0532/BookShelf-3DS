#!/usr/bin/env python3
"""Generic pure-Python build driver for Nintendo 3DS homebrew (devkitARM + libctru).

Why this exists: this environment has no `make`, no `sh`/bash and no named pipes,
so MSYS2/Cygwin cannot run here.  devkitPro's Windows binaries are native Win32
PE executables, therefore we drive arm-none-eabi-gcc / tex3ds / smdhtool /
3dsxtool directly from Python.  This is the pipeline used by the BookShelf 3DS
e-book reader (轻书架), adapted from the proven .\\duo3ds\\build_native.py.

Usage (from anywhere):
  python .\\build.py ^
      --devkitpro C:\\devkitPro ^
      --src . --target bookshelf --jobs 8

Project layout expected under --src:
  source\\*.c        -> compiled to build\\*.o (with .d depfiles)
  gfx\\*.t3s         -> tex3ds -> romfs\\gfx\\*.t3x + build\\*.h
  include\\          -> added with -I
  icon.png          -> 48x48 PNG for smdhtool (SMDH icon)
  romfs\\            -> embedded in the .3dsx (and later the .cia); static files
                       in it are preserved (build.py only writes romfs\\gfx)

Outputs (inside --src): <target>.elf, <target>.smdh, <target>.map, <target>.3dsx
Steps: [1/5] tex3ds, [2/5] compile, [3/5] link, [4/5] smdh, [5/5] 3dsx.
"""
import argparse
import concurrent.futures
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time

ARCH = ["-march=armv6k", "-mtune=mpcore", "-mfloat-abi=hard", "-mtp=soft"]
CFLAGS = ["-g", "-Wall", "-Wextra", "-O2", "-mword-relocations",
          "-ffunction-sections"] + ARCH


class BuildError(Exception):
    pass


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return None


def compiler_error_summary(output, limit=10):
    """Extract the most useful lines (file:line: error: ...) from gcc output."""
    lines = []
    for line in (output or "").splitlines():
        low = line.lower()
        if "error:" in low or "fatal error" in low or "undefined reference" in low \
                or re.search(r"\bld returned \d+ exit status\b", low):
            lines.append(line.rstrip())
            if len(lines) >= limit:
                break
    return lines


def run(cmd, what, env=None, cwd=None, timeout=1800):
    """Run a tool; raise BuildError with clear diagnostics on non-zero exit."""
    cmd = [str(c) for c in cmd]
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=timeout)
    except OSError as e:
        raise BuildError(f"{what}: cannot execute {cmd[0]}: {e}")
    except subprocess.TimeoutExpired:
        raise BuildError(f"{what}: timed out after {timeout}s: {' '.join(cmd)}")
    dt = time.time() - t0
    out = ((p.stdout or "") + (p.stderr or "")).strip()
    if p.returncode != 0:
        msg = [f"{what} FAILED (rc={p.returncode}, {dt:.1f}s)",
               f"  cmd: {' '.join(cmd)}"]
        errs = compiler_error_summary(out)
        if errs:
            msg.append("  errors:")
            msg.extend("    " + e for e in errs)
        if out:
            msg.append("  output (tail):")
            msg.append("    " + "\n    ".join(out[-6000:].splitlines()))
        raise BuildError("\n".join(msg))
    return p, out, dt


def parse_depfile(path):
    """Parse a gcc -MMD Makefile fragment into the list of dependency paths.

    Windows caveat: the target token starts with a drive letter ("F:\\..."), so
    the target/deps separator must be a colon followed by whitespace, not simply
    the first colon.  -MP also appends "header:" phony rules after a blank line;
    those are not dependencies and must be ignored.
    """
    raw = read_text(path)
    if not raw:
        return None
    raw = raw.replace("\\\r\n", " ").replace("\\\n", " ")
    sep = None
    for i, ch in enumerate(raw):
        if ch == ":" and i + 1 < len(raw) and raw[i + 1].isspace():
            sep = i
            break
    if sep is None:
        return None
    # the dependency list ends at the first blank line or phony "header:" rule
    # (-MP appends those without a guaranteed blank line)
    dep_lines = []
    for line in raw[sep + 1:].splitlines():
        s = line.strip()
        if not s or s.endswith(":"):
            break
        dep_lines.append(line)
    deps_txt = " ".join(dep_lines)
    tokens = deps_txt.replace("\\ ", "\x00").split()
    deps = []
    for t in tokens:
        t = t.replace("\x00", " ")
        if not t or t == "\\":
            continue
        deps.append(t)
    return deps


def needs_compile(src, obj, dep):
    if not os.path.isfile(obj):
        return True
    obj_mtime = os.path.getmtime(obj)
    if os.path.getmtime(src) > obj_mtime:
        return True
    deps = parse_depfile(dep)
    if deps is None:
        return True
    for d in deps:
        if not os.path.exists(d):
            return True
        try:
            if os.path.getmtime(d) > obj_mtime:
                return True
        except OSError:
            return True
    return False


def png_size(path):
    try:
        with open(path, "rb") as f:
            head = f.read(33)
        if head[:8] != b"\x89PNG\r\n\x1a\n":
            return None
        w = int.from_bytes(head[16:20], "big")
        h = int.from_bytes(head[20:24], "big")
        return w, h
    except OSError:
        return None


def main(argv=None):
    # compiler output may contain source-file bytes that are not valid in the
    # console code page (e.g. GBK Chinese in a teammate's file).  Never let a
    # diagnostics print crash the driver.
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except Exception:
            pass

    ap = argparse.ArgumentParser(
        description="Build a 3DS homebrew project (elf/smdh/map/3dsx) without make.")
    ap.add_argument("--devkitpro", required=True,
                    help="devkitPro root (contains devkitARM/, libctru/, tools/bin/, portlibs/)")
    ap.add_argument("--src", required=True, help="project directory (contains source/, gfx/, romfs/, icon.png)")
    ap.add_argument("--target", default=None,
                    help="output base name (default: name of the --src directory)")
    ap.add_argument("--jobs", type=int, default=max(2, os.cpu_count() or 4),
                    help="parallel compile jobs (default: CPU count)")
    ap.add_argument("--skip-3dsx", action="store_true", help="stop after .elf/.smdh/.map")
    ap.add_argument("--title", default=None, help="SMDH title (default: target name)")
    ap.add_argument("--desc", default="Homebrew e-book reader",
                    help="SMDH description (default: %(default)r)")
    ap.add_argument("--author", default="deepseek", help="SMDH author")
    ap.add_argument("--force", action="store_true", help="recompile every source file")
    args = ap.parse_args(argv)

    DEVKITPRO = os.path.abspath(args.devkitpro)
    DEVKITARM = os.path.join(DEVKITPRO, "devkitARM")
    CTRULIB = os.path.join(DEVKITPRO, "libctru")
    TOOLS = os.path.join(DEVKITPRO, "tools", "bin")
    SRC = os.path.abspath(args.src)
    target = args.target or os.path.basename(SRC.rstrip("\\/"))
    if not re.match(r"^[A-Za-z0-9_.-]+$", target):
        raise SystemExit(f"invalid --target name: {target!r}")

    gcc = os.path.join(DEVKITARM, "bin", "arm-none-eabi-gcc.exe")
    tex3ds = os.path.join(TOOLS, "tex3ds.exe")
    smdhtool = os.path.join(TOOLS, "smdhtool.exe")
    x3dsxtool = os.path.join(TOOLS, "3dsxtool.exe")
    for label, p in (("gcc", gcc), ("tex3ds", tex3ds), ("smdhtool", smdhtool)):
        if not os.path.isfile(p):
            raise SystemExit(f"missing required tool ({label}): {p}")
    if not args.skip_3dsx and not os.path.isfile(x3dsxtool):
        raise SystemExit(f"missing required tool (3dsxtool): {x3dsxtool}")
    if not os.path.isdir(SRC):
        raise SystemExit(f"--src is not a directory: {SRC}")

    build = os.path.join(SRC, "build")
    romfs = os.path.join(SRC, "romfs")
    gfxdir = os.path.join(SRC, "gfx")
    srcdir = os.path.join(SRC, "source")
    incdir = os.path.join(SRC, "include")
    for d in (build, romfs, os.path.join(romfs, "gfx")):
        os.makedirs(d, exist_ok=True)

    # gcc/as need a writable TMP; force temp files into the project workspace.
    tmpdir = os.path.join(build, "tmp")
    os.makedirs(tmpdir, exist_ok=True)
    env = dict(os.environ)
    env["TMP"] = tmpdir
    env["TEMP"] = tmpdir
    env["TMPDIR"] = tmpdir
    env["PATH"] = os.pathsep.join([os.path.join(DEVKITARM, "bin"), TOOLS,
                                   env.get("PATH", "")])
    env["DEVKITPRO"] = DEVKITPRO
    env["DEVKITARM"] = DEVKITARM

    print(f"DEVKITPRO = {DEVKITPRO}")
    print(f"DEVKITARM = {DEVKITARM}")
    print(f"SRC       = {SRC}")
    print(f"TARGET    = {target}")
    try:
        _, gccver, _ = run([gcc, "--version"], "gcc --version", env=env)
        print("COMPILER  =", gccver.splitlines()[0] if gccver else "?")
    except BuildError as e:
        print(str(e))
        return 1

    include_flags = []
    for inc in (incdir, os.path.join(CTRULIB, "include"),
                os.path.join(DEVKITPRO, "portlibs", "3ds", "include"), build):
        if os.path.isdir(inc):
            include_flags.append("-I" + inc)
        elif inc in (incdir, build):
            print(f"  [warn] include dir missing (skipped): {inc}")

    t_start = time.time()

    # ---------------------------------------------------------------- [1/5] tex3ds
    print(f"\n[1/5] texture atlases (gfx/*.t3s -> romfs/gfx/*.t3x)")
    t3s_files = []
    if os.path.isdir(gfxdir):
        t3s_files = sorted(f for f in os.listdir(gfxdir) if f.endswith(".t3s"))
    tex_made = 0
    for name in t3s_files:
        stem = name[:-4]
        t3s = os.path.join(gfxdir, name)
        t3x = os.path.join(romfs, "gfx", stem + ".t3x")
        hdr = os.path.join(build, stem + ".h")
        dep = os.path.join(build, stem + ".d")
        # regenerate when the .t3s or any .png it references is newer than the outputs
        regen = args.force or not os.path.isfile(t3x) or not os.path.isfile(hdr)
        if not regen:
            out_mtime = os.path.getmtime(t3x)
            regen = os.path.getmtime(t3s) > out_mtime
            if not regen:
                txt = read_text(t3s) or ""
                for token in re.findall(r"[^\s\"']+\.png", txt):
                    png = token if os.path.isabs(token) else os.path.join(gfxdir, token)
                    if not os.path.isfile(png) or os.path.getmtime(png) > out_mtime:
                        regen = True
                        break
        if not regen:
            print(f"  up-to-date: {name}")
            continue
        print(f"  {name} -> romfs/gfx/{stem}.t3x")
        try:
            run([tex3ds, "-i", t3s, "-H", hdr, "-d", dep, "-o", t3x],
                f"tex3ds {name}", env=env, cwd=SRC)
        except BuildError as e:
            print(str(e))
            return 1
        tex_made += 1
    if not t3s_files:
        print("  (no gfx/*.t3s - skipped)")

    # --------------------------------------------------------------- [2/5] compile
    if not os.path.isdir(srcdir):
        raise SystemExit(f"missing source directory: {srcdir}")
    csrc = sorted(f for f in os.listdir(srcdir) if f.endswith(".c"))
    if not csrc:
        print(f"\n[2/5] compiling: ERROR - no .c files in {srcdir}")
        return 1
    print(f"\n[2/5] compiling {len(csrc)} C file(s) with {args.jobs} job(s)")

    # a flags stamp forces a full recompile when flags/includes change
    stamp = hashlib.sha256((" ".join(CFLAGS + include_flags + [gcc])
                            + "|" + " ".join(sorted(csrc))).encode()).hexdigest()
    stamp_path = os.path.join(build, ".buildflags")
    prev_stamp = read_text(stamp_path)
    force_all = args.force or (prev_stamp is not None and prev_stamp.strip() != stamp)

    def compile_one(name):
        src = os.path.join(srcdir, name)
        obj = os.path.join(build, name[:-2] + ".o")
        dep = os.path.join(build, name[:-2] + ".d")
        if not force_all and not needs_compile(src, obj, dep):
            return name, True, 0.0, "", True
        cmd = [gcc, "-MMD", "-MP", "-MF", dep, "-c", src, "-o", obj] + \
            CFLAGS + include_flags + ["-D__3DS__"]
        t0 = time.time()
        try:
            p = subprocess.run(cmd, cwd=SRC, env=env, capture_output=True, text=True,
                               encoding="utf-8", errors="replace", timeout=600)
        except OSError as e:
            return name, False, time.time() - t0, f"cannot execute gcc: {e}", False
        out = ((p.stdout or "") + (p.stderr or "")).strip()
        return name, p.returncode == 0, time.time() - t0, out, False

    failures = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        futures = {ex.submit(compile_one, n): n for n in csrc}
        for fut in concurrent.futures.as_completed(futures):
            try:
                name, ok, dt, out, cached = fut.result()
            except Exception as e:  # defensive: never let a worker kill the driver
                name = futures[fut]
                ok, dt, out, cached = False, 0.0, f"internal error: {e}", False
            if ok:
                print(f"  ok: {name} ({dt:.1f}s)" if not cached else f"  up-to-date: {name}")
            else:
                failures.append((name, out))
                print(f"  FAIL: {name}")
                for line in compiler_error_summary(out):
                    print(f"        {line}")
    if failures:
        print(f"\n[2/5] COMPILE FAILED: {len(failures)} of {len(csrc)} file(s)")
        for name, out in failures:
            print(f"\n----- {name}: full compiler output -----")
            print(out[-8000:] if out else "(no output)")
        return 1
    with open(stamp_path, "w", encoding="utf-8") as f:
        f.write(stamp)

    ofiles = [os.path.join(build, n[:-2] + ".o") for n in csrc]
    missing_obj = [o for o in ofiles if not os.path.isfile(o)]
    if missing_obj:
        print(f"\n[2/5] ERROR: object files missing after compile: {missing_obj}")
        return 1

    # ------------------------------------------------------------------ [3/5] link
    elf = os.path.join(SRC, target + ".elf")
    mapfile = os.path.join(SRC, target + ".map")
    print(f"\n[3/5] linking {os.path.basename(elf)}")
    link = [gcc, "-specs=3dsx.specs", "-g"] + ARCH + \
        [f"-Wl,-Map,{mapfile}"] + ofiles + \
        ["-L" + os.path.join(CTRULIB, "lib"),
         "-L" + os.path.join(DEVKITPRO, "portlibs", "3ds", "lib"),
         "-lcitro2d", "-lcitro3d", "-lctru",
         "-ljpeg", "-lpng", "-lminizip", "-lz", "-lm",
         "-o", elf]
    try:
        run(link, "link", env=env, cwd=SRC)
    except BuildError as e:
        print(str(e))
        return 1

    # ------------------------------------------------------------------- [4/5] smdh
    smdh = os.path.join(SRC, target + ".smdh")
    icon = os.path.join(SRC, "icon.png")
    print(f"\n[4/5] smdh ({os.path.basename(smdh)})")
    if not os.path.isfile(icon):
        print(f"  ERROR: missing icon: {icon}")
        print("         smdhtool needs a 48x48 PNG icon (project root icon.png).")
        return 1
    size = png_size(icon)
    if size != (48, 48):
        print(f"  ERROR: icon.png must be exactly 48x48, got {size}")
        return 1
    if os.path.isfile(smdh):
        os.remove(smdh)
    title = args.title or target
    try:
        _, smdh_out, _ = run([smdhtool, "--create", title, args.desc, args.author,
                              icon, smdh], "smdhtool", env=env, cwd=SRC)
    except BuildError as e:
        print(str(e))
        return 1
    if not os.path.isfile(smdh) or os.path.getsize(smdh) == 0:
        print("  ERROR: smdhtool did not produce a .smdh")
        print(smdh_out[-2000:] if smdh_out else "")
        return 1
    print(f"  SMDH: {title!r} / {args.desc!r} / {args.author!r}")

    # ------------------------------------------------------------------- [5/5] 3dsx
    d3dsx = os.path.join(SRC, target + ".3dsx")
    if args.skip_3dsx:
        print("\n[5/5] 3dsx: skipped (--skip-3dsx)")
    else:
        print(f"\n[5/5] 3dsx ({os.path.basename(d3dsx)})")
        try:
            run([x3dsxtool, elf, d3dsx, f"--smdh={smdh}", f"--romfs={romfs}"],
                "3dsxtool", env=env, cwd=SRC)
        except BuildError as e:
            print(str(e))
            return 1

    # -------------------------------------------------------------- final summary
    print("\n=== outputs ===")
    ok = True
    for name in (target + ".elf", target + ".smdh", target + ".map",
                 target + ".3dsx"):
        p = os.path.join(SRC, name)
        if os.path.isfile(p) and os.path.getsize(p) > 0:
            print(f"  {name:<28s} {os.path.getsize(p):>12,d} bytes  "
                  f"sha256={sha256_file(p)}")
        elif name != target + ".3dsx" or not args.skip_3dsx:
            print(f"  {name:<28s} MISSING")
            ok = False

    romfs_files = []
    for root, _dirs, files in os.walk(romfs):
        for f in files:
            rel = os.path.relpath(os.path.join(root, f), romfs).replace("\\", "/")
            romfs_files.append(rel)
    romfs_total = sum(os.path.getsize(os.path.join(romfs, f)) for f in romfs_files)
    print(f"  romfs/: {len(romfs_files)} file(s), {romfs_total:,d} bytes"
          f" (gfx: {sum(1 for f in romfs_files if f.endswith('.t3x'))} .t3x)")
    for f in sorted(romfs_files):
        print(f"    romfs/{f}")
    print(f"\ntotal build time: {time.time() - t_start:.1f}s")

    if not ok:
        print("BUILD FAILED")
        return 1
    print("BUILD OK")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BuildError as e:
        print(str(e))
        sys.exit(1)
