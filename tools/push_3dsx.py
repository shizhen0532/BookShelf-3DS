# -*- coding: utf-8 -*-
"""push_3dsx.py — 用 devkitPro 的 3dslink 把 .3dsx 推到 3DS 真机运行（netloader 调试通道）

前提（3DS 侧）：
  3DS 上打开 Homebrew Launcher（HBL）-> 进入 netloader 等待界面（有些版本叫
  "Remote Play / 3dslink 接收"），此时 3DS 会监听 UDP 17491；
  PC 与 3DS 必须在同一 WiFi（2.4GHz）。

注意：
  * 这是"调试通道"，会替换 3DS 上当前运行的 homebrew（不会覆盖已安装的 CIA 程序）；
  * 3DS 只是停在 HOME 桌面 / 运行普通程序时，netloader 不监听，本工具会提示并退出；
  * 3dslink 只支持 -a 指定 IP（端口固定 17491），没有 --port 参数。

用法：
    python tools\\push_3dsx.py                    # 自动找 3DS + 推 dist/BookShelf-3DS.3dsx
    python tools\\push_3dsx.py --ip 192.168.1.116
    python tools\\push_3dsx.py --check            # 只检测 netloader 是否在线
    python tools\\push_3dsx.py some.3dsx
"""
import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_DIR = os.path.dirname(SCRIPT_DIR)
DEFAULT_3DSX = os.path.join(PROJECT_DIR, "dist", "BookShelf-3DS.3dsx")
TOOLCHAIN_3DSLINK = r"C:\devkitPro\tools\bin\3dslink.exe"

NINTENDO_OUI = {
    "00-09-bf", "00-16-56", "00-17-ab", "00-19-1d", "00-1a-e9", "00-1b-ea",
    "00-1e-35", "00-1f-32", "00-21-bd", "00-22-4c", "00-22-aa", "00-23-31",
    "00-23-cc", "00-24-44", "00-24-f1", "00-25-a0", "00-25-a9", "00-26-59",
    "00-26-82", "00-27-09", "00-27-0a", "2c-10-c1", "34-af-2c", "40-d2-8a",
    "58-12-4c", "58-bd-a3", "5c-52-1f", "70-2c-1f", "78-a2-a0", "8c-56-c5",
    "88-36-6b", "98-b6-e9", "a4-5c-27", "a4-c0-e1", "b8-8a-ec", "b8-88-e3",
    "cc-9e-00", "d8-6b-f7", "e0-0c-7f", "e0-e7-51", "f8-2a-53",
}

NETLOADER_PORTS = [17491, 17463]
NETLOADER_PAYLOADS = [b"\x00", b"3dslink", b"NETL"]


def enable_utf8_console():
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except Exception:
            pass


def local_prefix():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect(("223.5.5.5", 80))
            ip = s.getsockname()[0]
        finally:
            s.close()
        return ".".join(ip.split(".")[:3]) + "."
    except Exception:
        return None


def find_3ds_from_scan_json():
    """优先读 tools/lan_scan_3ds.py 生成的探测结果。"""
    for path in (os.path.join(PROJECT_DIR, "dist", "install", "lan_scan.json"),
                 os.path.join(PROJECT_DIR, "dist", "install", "lan_scan.json")):
        if not os.path.isfile(path):
            continue
        try:
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
            return data.get("most_likely_3ds")
        except Exception:
            pass
    return None


def find_3ds_from_arp():
    """ARP 表里找任天堂 OUI 的主机（最快的兜底方式）。"""
    try:
        out = subprocess.run(["arp", "-a"], capture_output=True, text=True,
                             errors="replace", timeout=15).stdout
    except Exception:
        return None
    pat = re.compile(
        r"^\s*(\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3})\s+([0-9a-fA-F]{2}(?:-[0-9a-fA-F]{2}){5})"
    )
    prefix = local_prefix()
    for line in out.splitlines():
        m = pat.match(line)
        if not m:
            continue
        ip, mac = m.group(1), m.group(2).lower()
        if prefix and not ip.startswith(prefix):
            continue
        if mac[:8] in NINTENDO_OUI:
            return ip
    return None


def udp_netloader_alive(ip, timeout=0.8):
    """探测 netloader UDP 端口是否有回包/端口是否被主动拒绝。"""
    for port in NETLOADER_PORTS:
        for payload in NETLOADER_PAYLOADS:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.settimeout(timeout)
            try:
                s.connect((ip, port))
                s.send(payload)
                try:
                    data, _addr = s.recvfrom(256)
                    if data:
                        return port, data
                except socket.timeout:
                    pass
                except (ConnectionResetError, ConnectionAbortedError):
                    # 端口被主动拒绝 -> 主机在线但没有 netloader
                    break
                except OSError as exc:
                    if getattr(exc, "winerror", None) == 10054:
                        break
            except Exception:
                pass
            finally:
                try:
                    s.close()
                except Exception:
                    pass
    return None, None


def run_3dslink(link_path, ip, three_dsx, retries=None, timeout=60):
    cmd = [link_path, "-a", ip]
    if retries is not None:
        cmd += ["-r", str(retries)]
    cmd.append(three_dsx)
    print("[3dslink] 执行：%s" % " ".join(cmd), flush=True)
    t0 = time.time()
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, errors="replace",
                              timeout=timeout)
        out = (proc.stdout or "").strip()
        err = (proc.stderr or "").strip()
        if out:
            print(out)
        if err:
            print(err)
        elapsed = time.time() - t0
        if proc.returncode == 0 and "failed" not in (out + err).lower():
            print("[成功] 已推送并在 3DS 上启动（%.1f 秒）。" % elapsed)
            return 0
        print("[失败] 3dslink 返回码 %s（%.1f 秒）。" % (proc.returncode, elapsed))
        return 1
    except subprocess.TimeoutExpired:
        print("[超时] %.0f 秒内没有收到 3DS 响应；3DS 可能不在 netloader 界面。" % timeout)
        return 2


def main():
    enable_utf8_console()
    ap = argparse.ArgumentParser(
        description="用 3dslink 把 .3dsx 推送到 3DS 真机（netloader 调试通道）")
    ap.add_argument("three_dsx", nargs="?", default=DEFAULT_3DSX,
                    help="要推送的 .3dsx（默认 dist/BookShelf-3DS.3dsx）")
    ap.add_argument("--ip", default=None, help="3DS 的 IP（默认自动从扫描结果/ARP 表推断）")
    ap.add_argument("--check", action="store_true", help="只检测 netloader 是否在线，不推送")
    ap.add_argument("--force", action="store_true", help="检测不到 netloader 也强行尝试 3dslink")
    ap.add_argument("--retries", type=int, default=None, help="传给 3dslink -r 的重试次数")
    ap.add_argument("--timeout", type=float, default=60.0, help="3dslink 总超时秒（默认 60）")
    ap.add_argument("--3dslink", dest="link_path", default=TOOLCHAIN_3DSLINK,
                    help="3dslink.exe 路径")
    args = ap.parse_args()

    print("=" * 64)
    print(" BookShelf 3DS · 3dsx 真机调试推送（netloader / 3dslink）")
    print("=" * 64)

    if not os.path.isfile(args.link_path):
        print("[错误] 找不到 3dslink：%s" % args.link_path)
        print("       可用 --3dslink 指定 devkitPro 工具路径。")
        return 2
    if not os.path.isfile(args.three_dsx):
        print("[错误] 找不到要推送的 3dsx：%s" % args.three_dsx)
        print("       先运行 build.py 生成 dist/BookShelf-3DS.3dsx。")
        return 2
    print(" 3dsx 文件 : %s (%s)" % (args.three_dsx,
                                    "%.2f MiB" % (os.path.getsize(args.three_dsx) / 1048576.0)))
    print(" 3dslink   : %s" % args.link_path)

    ip = args.ip or find_3ds_from_scan_json() or find_3ds_from_arp()
    if not ip:
        print("\n[错误] 没能自动找到 3DS IP。")
        print("       1) 先跑 tools/lan_scan_3ds.py 探测；或")
        print("       2) 手动指定：--ip 192.168.0.xxx")
        return 3
    print(" 3DS IP    : %s" % ip)

    port, reply = udp_netloader_alive(ip)
    if port:
        print("\n[预检] UDP %d 有回包：netloader 在线！" % port)
    else:
        print("\n[预检] UDP 17491/17463 没有回包：3DS 当前大概率不在 Homebrew Launcher 的 netloader 界面。")
        print("       请到 3DS 上：Homebrew Launcher -> netloader（等待 PC 连接）后重试。")
        if args.check:
            return 1
        if not args.force:
            print("       （如确认 3DS 已在 netloader 界面，可加 --force 忽略预检结果。）")
            return 1
        print("       --force 已指定，继续尝试 3dslink ...")

    if args.check:
        print("[完成] netloader 预检结束（端口 %s）。" % (port or "无响应"))
        return 0 if port else 1

    rc = run_3dslink(args.link_path, ip, os.path.abspath(args.three_dsx),
                     retries=args.retries, timeout=args.timeout)
    if rc != 0:
        print()
        print("排查建议：")
        print("  1) 3DS 是否在 Homebrew Launcher 的 netloader 界面（不是 HOME 桌面）；")
        print("  2) PC 与 3DS 是否同一 WiFi（2.4GHz），路由器是否开了 AP 隔离；")
        print("  3) Windows 防火墙一般不影响本机发出的 UDP，但会拦 3DS 主动连 PC；")
        print("  4) 也可改用 CIA + FBI 扫码安装（tools/serve_install.py），更稳。")
    return rc


if __name__ == "__main__":
    sys.exit(main())
