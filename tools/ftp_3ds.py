# -*- coding: utf-8 -*-
"""ftp_3ds.py — 通过 3DS 上运行的 FTPD（默认端口 5000）上传/下载/查看 SD 卡。

用法（在 . 下）：
    :: 自动发现 3DS（扫描 ARP 主机 + FTP 220 Hello! 横幅）
    python tools\\ftp_3ds.py discover
    :: 列出目录
    python tools\\ftp_3ds.py ls /books
    :: 拉取调试材料（debug.log/library/config/progress + 书库清单）到 _hw/ftp_pull/
    python tools\\ftp_3ds.py pull-logs
    :: 部署新版本（3dsx + cia）并可选上传样书
    python tools\\ftp_3ds.py deploy
    python tools\\ftp_3ds.py deploy --books "F:\\SANXING512G\\学习\\魔女之旅 01_Unknown_24hbook.epub"
    :: 上传/下载单个文件
    python tools\\ftp_3ds.py push dist\\BookShelf-3DS.cia /3ds/BookShelf-3DS-v1.2.cia
    python tools\\ftp_3ds.py pull /3ds/Reader/debug.log _hw/debug.log

说明：FTPD（mtheall ftpd）是 UTF-8 文件名、匿名登录（anonymous / 任意密码）。
3DS 同时只能运行一个程序：FTPD 运行时不能同时跑阅读器；测试阅读器时 FTPD 会退出，
测完重新打开 FTPD 再跑一次 pull-logs 取新日志即可。
"""
import argparse
import ftplib
import io
import os
import re
import socket
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_HOST = "192.168.1.116"
DEFAULT_PORT = 5000
BANNER = "220 Hello!"


def utf8_stdout():
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


def discover(hosts=None):
    """Find the 3DS FTPD: try every ARP host on port 5000 and check banner."""
    found = []
    if hosts is None:
        hosts = []
        try:
            out = subprocess.run(["arp", "-a"], capture_output=True, text=True,
                                 errors="replace").stdout
            for line in out.splitlines():
                m = re.match(r"\s*(192\.168\.\d+\.\d+)\s+([0-9a-f-]{17})", line)
                if m:
                    hosts.append((m.group(1), m.group(2)))
        except Exception:
            pass
    for ip, mac in hosts:
        try:
            s = socket.create_connection((ip, DEFAULT_PORT), timeout=1.0)
            s.settimeout(1.5)
            data = s.recv(64)
            s.close()
            if data.startswith(b"220"):
                found.append((ip, mac, data.decode("latin-1", "replace").strip()))
        except Exception:
            pass
    return found


def connect(host=DEFAULT_HOST, port=DEFAULT_PORT):
    f = ftplib.FTP()
    f.encoding = "utf-8"
    f.connect(host, port, timeout=10)
    welcome = f.getwelcome()
    if not welcome.startswith("220"):
        raise SystemExit(f"not an FTPD server: {welcome!r}")
    f.login("anonymous", "anonymous@")
    f.set_pasv(True)
    return f


def ls(f, path="/"):
    try:
        f.cwd(path)
    except ftplib.error_perm:
        pass
    entries = []
    try:
        for name, facts in f.mlsd():
            if name in (".", ".."):
                continue
            entries.append((name, facts.get("type", "?"), int(facts.get("size", -1))
                            if str(facts.get("size", "-1")).isdigit() else -1))
    except Exception:
        for name in f.nlst():
            base = name.rstrip("/").split("/")[-1]
            entries.append((base, "?", -1))
    return entries


def human(n):
    if n < 0:
        return "?"
    if n < 1024:
        return f"{n}B"
    for unit in ("KB", "MB", "GB"):
        n /= 1024.0
        if n < 1024 or unit == "GB":
            return f"{n:.1f}{unit}"
    return "?"


def cmd_ls(args):
    f = connect(args.host, args.port)
    entries = ls(f, args.path)
    print(f"# {args.path}  ({len(entries)} entries)")
    for name, kind, size in sorted(entries, key=lambda e: (e[1], e[0])):
        print(f"  [{kind:4s}] {human(size):>12s}  {name}")
    f.quit()


def _mkdirs(f, path):
    parts = [p for p in path.strip("/").split("/") if p]
    cur = ""
    for p in parts:
        cur += "/" + p
        try:
            f.mkd(cur)
        except ftplib.error_perm:
            pass


def _storbuf(f, data: bytes, remote: str):
    """Upload bytes; create remote parent dirs as needed."""
    parent = remote.rsplit("/", 1)[0]
    if parent:
        _mkdirs(f, parent)
    f.storbinary(f"STOR {remote}", io.BytesIO(data))
    return len(data)


def _retrbuf(f, remote: str) -> bytes:
    buf = io.BytesIO()
    f.retrbinary(f"RETR {remote}", buf.write)
    return buf.getvalue()


def cmd_pull_logs(args):
    f = connect(args.host, args.port)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    remote_dir = "/3ds/Reader"
    files = ["debug.log", "library.txt", "config.txt", "progress.txt"]
    got = []
    for name in files:
        try:
            data = _retrbuf(f, f"{remote_dir}/{name}")
            (out / name).write_bytes(data)
            got.append((name, len(data)))
            print(f"  pulled {remote_dir}/{name} -> {out/name} ({len(data)} B)")
        except ftplib.error_perm as e:
            print(f"  skip {remote_dir}/{name}: {e}")
    # manifest of books /3ds and /3ds/Reader
    lines = []
    for path in ("/books", "/novels", "/小说", "/3ds", "/3ds/Reader"):
        try:
            entries = ls(f, path)
        except Exception as e:
            lines.append(f"## {path}: ERROR {e}\n")
            continue
        lines.append(f"## {path}  ({len(entries)} entries)\n")
        for name, kind, size in sorted(entries, key=lambda e: e[0]):
            lines.append(f"  [{kind:4s}] {human(size):>10s}  {name}\n")
    (out / "sd_manifest.txt").write_text("".join(lines), encoding="utf-8")
    print(f"  manifest -> {out/'sd_manifest.txt'}")
    # root listing (for CIA install path suggestions)
    f.quit()
    print(f"PULL OK: {len(got)} file(s) -> {out}")
    return 0


def cmd_push(args):
    f = connect(args.host, args.port)
    src = Path(args.src)
    data = src.read_bytes()
    n = _storbuf(f, data, args.dst)
    f.quit()
    print(f"PUSH OK: {src} ({n} B) -> {args.dst}")
    return 0


def cmd_pull(args):
    f = connect(args.host, args.port)
    data = _retrbuf(f, args.remote)
    f.quit()
    dst = Path(args.local)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)
    print(f"PULL OK: {args.remote} ({len(data)} B) -> {dst}")
    return 0


def cmd_deploy(args):
    f = connect(args.host, args.port)
    up = []
    # .3dsx -> /3ds/<name>
    for p in [Path(x) for x in (args.three_dsx or [])]:
        remote = "/3ds/" + p.name
        n = _storbuf(f, p.read_bytes(), remote)
        up.append((str(p), remote, n))
    # .cia -> /cia/<name> (FBI can browse SD for local install)
    for p in [Path(x) for x in (args.cia or [])]:
        remote = "/cia/" + p.name
        n = _storbuf(f, p.read_bytes(), remote)
        up.append((str(p), remote, n))
    # books -> /books/<name>
    for pattern in (args.books or []):
        p = Path(pattern)
        candidates = [p] if p.is_file() else sorted(p.glob("*"))
        for src in candidates:
            if not src.is_file():
                continue
            remote = "/books/" + src.name
            n = _storbuf(f, src.read_bytes(), remote)
            up.append((str(src), remote, n))
    f.quit()
    for src, remote, n in up:
        print(f"  {human(n):>10s}  {src} -> {remote}")
    print(f"DEPLOY OK: {len(up)} file(s) -> {args.host}")
    return 0


def cmd_discover(args):
    found = discover()
    if not found:
        print("no FTPD found on the LAN (is FTPD running on the 3DS?)")
        return 2
    for ip, mac, banner in found:
        print(f"FTPD: {ip}  {mac}  banner={banner!r}")
    return 0


def main(argv=None):
    utf8_stdout()
    ap = argparse.ArgumentParser(description="3DS FTPD helper")
    ap.add_argument("--host", default=DEFAULT_HOST)
    ap.add_argument("--port", type=int, default=DEFAULT_PORT)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("discover")
    p.set_defaults(func=cmd_discover)

    p = sub.add_parser("ls")
    p.add_argument("path", nargs="?", default="/")
    p.set_defaults(func=cmd_ls)

    p = sub.add_parser("pull-logs")
    p.add_argument("--out", default=str(ROOT / "_hw" / "ftp_pull"))
    p.set_defaults(func=cmd_pull_logs)

    p = sub.add_parser("push")
    p.add_argument("src")
    p.add_argument("dst")
    p.set_defaults(func=cmd_push)

    p = sub.add_parser("pull")
    p.add_argument("remote")
    p.add_argument("local")
    p.set_defaults(func=cmd_pull)

    p = sub.add_parser("deploy")
    p.add_argument("--3dsx", dest="three_dsx", action="append",
                   default=[str(ROOT / "dist" / "BookShelf-3DS.3dsx")])
    p.add_argument("--cia", action="append",
                   default=[str(ROOT / "dist" / "BookShelf-3DS.cia")])
    p.add_argument("--books", action="append", default=[])
    p.set_defaults(func=cmd_deploy)

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
