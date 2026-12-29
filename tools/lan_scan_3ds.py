# -*- coding: utf-8 -*-
"""lan_scan_3ds.py — 局域网 Nintendo 3DS 探测工具（BookShelf 3DS 真机调试用）

做三件事：
  1. ARP 预热 + arp -a 解析，找出局域网在线主机，并粗匹配任天堂 OUI（3DS 常见 MAC 前缀）；
  2. 对每台在线主机做 TCP 端口探测（FTPD 5000、HTTP 80/8080/8000/9000、
     旧 iPhone Duo 调试台 15677、4000 等）；
  3. UDP 探测 netloader（17491 默认 / 17463 旧端口），判断 3dslink 能否直接推 3dsx。

用法（Windows，Python 3.14）：
    python tools\\lan_scan_3ds.py
    python tools\\lan_scan_3ds.py --subnet 192.168.1.0/24
    python tools\\lan_scan_3ds.py --ports 5000,80,8000 --timeout 0.25

注意：
  - 3DS 若停在 HOME 桌面 / 只运行普通程序，netloader 端口不会响应，这是正常的；
    要在 3DS 上进入 Homebrew Launcher（HBL）的 netloader 界面后才会监听 UDP 17491。
  - FTPD(5000) 只有 3DS 正在运行 FTPD 类 homebrew 时才开放（可读写 SD 卡）。
  - 旧 iPhone Duo 调试台 TCP 15677 / UDP 15678 只在运行旧项目程序时存在，BookShelf 不含该协议。

本脚本只读探测，不修改 3DS、不启动模拟器。
"""
import argparse
import os
import re
import socket
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

# ----------------------------------------------------------------------------
# 任天堂 OUI（Nintendo Co., Ltd. 及其 3DS/WiiU 代工前缀），小写、带连字符
# 旧脚本 .\duo3ds\_lan_scan2.py 的列表 + 常见补充
# ----------------------------------------------------------------------------
NINTENDO_OUI = {
    "00-09-bf", "00-16-56", "00-17-ab", "00-19-1d", "00-1a-e9", "00-1b-ea",
    "00-1e-35", "00-1f-32", "00-21-bd", "00-22-4c", "00-22-aa", "00-23-31",
    "00-23-cc", "00-24-44", "00-24-f1", "00-25-a0", "00-25-a9", "00-26-59",
    "00-26-82", "00-27-09", "00-27-0a", "2c-10-c1", "34-af-2c", "40-d2-8a",
    "58-12-4c", "58-bd-a3", "5c-52-1f", "70-2c-1f", "78-a2-a0", "8c-56-c5",
    "88-36-6b", "98-b6-e9", "a4-5c-27", "a4-c0-e1", "b8-8a-ec", "b8-88-e3",
    "cc-9e-00", "d8-6b-f7", "e0-0c-7f", "e0-e7-51", "f8-2a-53",
}

# TCP 端口 -> 说明（3DS homebrew 生态常用）
TCP_PORTS = {
    5000: "FTPD（3DS FTP 服务，可读写 SD 卡）",
    21: "FTP（明文 FTP）",
    80: "HTTP",
    8080: "HTTP 备用",
    8000: "HTTP（安装服务 / 旧 iPhone Duo 安装端口）",
    9000: "HTTP 备用",
    4000: "HTTP 备用（部分 homebrew）",
    15677: "旧 iPhone Duo PC 调试台 TCP",
    2979: "3DS 旧 nettool",
    17491: "netloader（UDP，若出现在 TCP 是误报）",
}

UDP_NETLOADER_PORTS = [17491, 17463, 17492]
UDP_DEBUG_PORTS = [15678, 4000]


def enable_utf8_console():
    """尽量让中文在 GBK / UTF-8 控制台都不崩。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except Exception:
            pass


def local_ipv4():
    """返回本机当前上网网卡的 IPv4；用 UDP connect 技巧，不实际发包。"""
    best = None
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect(("223.5.5.5", 80))  # 不会真的发包，只为路由选择
            ip = s.getsockname()[0]
            if ip and not ip.startswith("127."):
                best = ip
        finally:
            s.close()
    except Exception:
        pass
    if best:
        return best
    try:
        for ip in socket.gethostbyname_ex(socket.gethostname())[2]:
            if not ip.startswith("127."):
                return ip
    except Exception:
        pass
    return "127.0.0.1"


def parse_subnet(text):
    """解析 '192.168.1.0/24' / '192.168.1.112/24' / '192.168.0.'，返回前缀。"""
    text = (text or "").strip()
    m = re.match(r"^(\d{1,3}\.\d{1,3}\.\d{1,3})\.\d{1,3}(?:/\d{1,2})?$", text)
    if m:
        return m.group(1) + "."
    m = re.match(r"^(\d{1,3}\.\d{1,3}\.\d{1,3})$", text)
    if m:
        return m.group(1) + "."
    raise ValueError("无法解析网段: %r" % text)


def ping(ip, timeout_ms=300):
    """单台主机 ICMP 探测。

    注意：Windows 的 ping 在收到网关的 “Destination host unreachable” 时也可能返回 0，
    所以必须看输出里有没有 TTL= 才算真正收到 echo reply。
    """
    try:
        proc = subprocess.run(
            ["ping", "-n", "1", "-w", str(timeout_ms), ip],
            capture_output=True,
            text=True,
            errors="replace",
            timeout=max(2.0, timeout_ms / 1000.0 + 1.5),
        )
        out = (proc.stdout or "") + (proc.stderr or "")
        return ("TTL=" in out.upper()) and (proc.returncode == 0)
    except Exception:
        return False


def arp_warmup(prefix, verbose=True):
    """对全网段做 ICMP + UDP 微探，把在线主机赶进 ARP 缓存。"""
    hosts = [prefix + str(i) for i in range(1, 255)]
    if verbose:
        print("[1/4] ARP 预热：并发 ping %d 台主机（约 2~6 秒）..." % len(hosts), flush=True)
    # UDP 报文便宜，先铺一层
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    for ip in hosts:
        for port in (9, 7):
            try:
                sock.sendto(b"\x00", (ip, port))
            except Exception:
                pass
    sock.close()
    alive = []
    with ThreadPoolExecutor(max_workers=64) as pool:
        futures = {pool.submit(ping, ip): ip for ip in hosts}
        for fut in as_completed(futures):
            try:
                if fut.result():
                    alive.append(futures[fut])
            except Exception:
                pass
    time.sleep(1.2)  # 等 ARP 收敛
    return sorted(alive, key=lambda x: int(x.rsplit(".", 1)[1]))


def read_arp_table(prefix):
    """解析 `arp -a`，返回 {ip: mac小写连字符}。"""
    table = {}
    try:
        out = subprocess.run(
            ["arp", "-a"], capture_output=True, text=True, errors="replace", timeout=15
        ).stdout
    except Exception:
        return table
    pat = re.compile(
        r"^\s*(\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3})\s+([0-9a-fA-F]{2}(?:-[0-9a-fA-F]{2}){5})"
    )
    for line in out.splitlines():
        m = pat.match(line)
        if not m:
            continue
        ip, mac = m.group(1), m.group(2).lower()
        if ip.startswith(prefix):
            table[ip] = mac
    return table


def tcp_check(ip, port, timeout):
    """TCP connect 探测；返回 True/False。"""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        return s.connect_ex((ip, port)) == 0
    except Exception:
        return False
    finally:
        try:
            s.close()
        except Exception:
            pass


def tcp_scan_host(ip, ports, timeout):
    open_ports = []
    with ThreadPoolExecutor(max_workers=min(16, len(ports))) as pool:
        futures = {pool.submit(tcp_check, ip, p, timeout): p for p in ports}
        for fut in as_completed(futures):
            try:
                if fut.result():
                    open_ports.append(futures[fut])
            except Exception:
                pass
    return sorted(open_ports)


def ftp_banner(ip, port, timeout=1.0):
    """FTP 类服务指纹：先等欢迎横幅，再发 USER；3DS ftpd 正常会回 220/331。"""
    try:
        s = socket.create_connection((ip, port), timeout=timeout)
        try:
            s.settimeout(timeout)
            try:
                early = s.recv(256)
            except socket.timeout:
                early = b""
            if early:
                s.close()
                return "FTP 欢迎横幅: " + early[:100].decode("latin-1", "replace").strip()
            s.sendall(b"USER anonymous\r\n")
            try:
                resp = s.recv(256)
            except socket.timeout:
                resp = b""
            if resp:
                return "FTP 应答: " + resp[:100].decode("latin-1", "replace").strip()
            return "TCP 可连但 3 秒内无 FTP/HTTP 应答（不像 3DS ftpd）"
        finally:
            try:
                s.close()
            except Exception:
                pass
    except Exception as exc:
        return "连接失败: %s" % exc


def http_banner(ip, port, timeout=0.8):
    """给开放 HTTP 端口取一行 Server 头，辅助判断是什么服务。"""
    try:
        s = socket.create_connection((ip, port), timeout=timeout)
        try:
            s.settimeout(timeout)
            s.sendall(b"GET / HTTP/1.0\r\nHost: %s\r\n\r\n" % ip.encode())
            data = b""
            while len(data) < 4096:
                chunk = s.recv(1024)
                if not chunk:
                    break
                data += chunk
                if b"\r\n\r\n" in data:
                    break
        finally:
            s.close()
        first = data.split(b"\r\n", 1)[0].decode("latin-1", "replace")
        server = ""
        for line in data.split(b"\r\n")[1:]:
            if line.lower().startswith(b"server:"):
                server = line.decode("latin-1", "replace")
                break
        return (first + " " + server).strip()
    except Exception:
        return ""


def udp_probe(ip, port, payloads, timeout, broadcast=False):
    """向 UDP 端口发几种探测载荷，返回 (状态, 收到的回包列表)。

    状态:
      "reply"     有数据回包  -> 服务活着
      "refused"   收到 ICMP 端口不可达（Windows 映射成 ECONNRESET） -> 端口关闭
      "silent"    无响应 -> 端口可能开放（服务不匹配载荷），也可能被过滤/主机不理
    """
    replies = []
    refused = False
    target = "255.255.255.255" if broadcast else ip
    for payload in payloads:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(timeout)
        try:
            if broadcast:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            # connect 后 send/recv，Windows 才能收到 ICMP 端口不可达 -> ECONNRESET
            s.connect((target, port))
            s.send(payload)
            deadline = time.time() + timeout
            while time.time() < deadline:
                try:
                    data, addr = s.recvfrom(512)
                    replies.append((data, addr))
                except socket.timeout:
                    break
                except ConnectionResetError:
                    refused = True
                    break
                except OSError as exc:
                    if getattr(exc, "winerror", None) == 10054:
                        refused = True
                    break
        except (ConnectionResetError, ConnectionAbortedError):
            refused = True
        except OSError as exc:
            if getattr(exc, "winerror", None) == 10054:
                refused = True
        finally:
            try:
                s.close()
            except Exception:
                pass
    if replies:
        return "reply", replies
    if refused:
        return "refused", []
    return "silent", []


def main():
    enable_utf8_console()
    ap = argparse.ArgumentParser(description="局域网 3DS 探测（ARP + 端口 + netloader）")
    ap.add_argument("--subnet", default=None, help="网段，如 192.168.1.0/24；默认按本机 IP 自动推断")
    ap.add_argument("--timeout", type=float, default=0.35, help="单端口探测超时秒，默认 0.35")
    ap.add_argument("--udp-timeout", type=float, default=0.8, help="UDP 探测等待秒，默认 0.8")
    ap.add_argument("--ports", default=None, help="自定义 TCP 端口，逗号分隔；默认用内置 3DS 常用表")
    ap.add_argument("--no-ping", action="store_true", help="跳过 ARP 预热（快但可能漏掉睡着的主机）")
    ap.add_argument("--try-3dslink", default=None, help="对候选 3DS 直接跑 3dslink 推送（参数为 .3dsx 路径）")
    ap.add_argument("--json", default=None, help="把结果写入 JSON 文件")
    args = ap.parse_args()

    local = local_ipv4()
    if args.subnet:
        prefix = parse_subnet(args.subnet)
        subnet_label = prefix + "0/24"
    else:
        parts = local.split(".")
        if len(parts) != 4:
            print("无法确定本机 IP，请用 --subnet 指定网段", file=sys.stderr)
            return 2
        prefix = ".".join(parts[:3]) + "."
        subnet_label = prefix + "0/24"

    print("=" * 64)
    print(" 3DS 局域网探测")
    print(" 本机 IP : %s" % local)
    print(" 扫描网段: %s" % subnet_label)
    print("=" * 64)
    t0 = time.time()

    pinged = []
    if not args.no_ping:
        pinged = arp_warmup(prefix)
        print("      ICMP 存活: %d 台" % len(pinged))

    arp = read_arp_table(prefix)
    print("\n[2/4] ARP 表在线主机：%d 台" % len(arp), flush=True)
    candidates = []
    others = []
    for ip in sorted(arp, key=lambda x: int(x.rsplit(".", 1)[1])):
        mac = arp[ip]
        is_nintendo = mac[:8] in NINTENDO_OUI
        tag = "  <== 任天堂 OUI，3DS 可能" if is_nintendo else ""
        print("  %-15s %s%s" % (ip, mac, tag))
        (candidates if is_nintendo else others).append(ip)
    # ICMP 通但 ARP 表没抓到（极少见）也算在线
    for ip in pinged:
        if ip not in arp and ip not in others:
            others.append(ip)
            print("  %-15s %s" % (ip, "(ICMP 通，ARP 未见)"))

    if not arp and not pinged:
        print("\n[!] 没发现任何在线主机。请确认本机 WiFi 已连接、3DS 已开机并连同一 WiFi。")
        print("    （本机 IP %s，网关通常是 %s1）" % (local, prefix))
        return 1

    hosts = candidates + [ip for ip in others if ip not in candidates]
    # 端口/UDP 探测只对 ARP 里有 MAC 的主机做（ICMP-only 的条目常常是网关 unreachable 假阳性）
    probe_hosts = [ip for ip in hosts if ip in arp]
    if not candidates:
        print("\n[!] 未发现任天堂 OUI 的主机；仍对全部在线主机做端口探测（3DS MAC 可能是随机/未知前缀）")

    ports = [int(p) for p in args.ports.split(",")] if args.ports else sorted(TCP_PORTS)
    print("\n[3/4] TCP 端口探测（%d 个端口/主机）..." % len(ports), flush=True)
    results = {}
    for ip in probe_hosts:
        open_ports = tcp_scan_host(ip, ports, args.timeout)
        results[ip] = {"open_ports": open_ports, "udp": {}, "http": {}}
        if open_ports:
            print("  %s : %s" % (ip, ", ".join(str(p) for p in open_ports)))
            for p in open_ports:
                desc = TCP_PORTS.get(p, "")
                if p in (5000, 21):
                    banner = ftp_banner(ip, p)
                    if banner:
                        results[ip]["http"][p] = banner
                    print("        %d %s  [%s]" % (p, desc, banner))
                elif p in (80, 8080, 8000, 9000, 4000):
                    banner = http_banner(ip, p)
                    if banner:
                        results[ip]["http"][p] = banner
                        print("        %d %s  [%s]" % (p, desc, banner))
                    else:
                        print("        %d %s（TCP 可连，无 HTTP 应答）" % (p, desc))
                else:
                    print("        %d %s" % (p, desc))
        else:
            print("  %s : 无开放 TCP 端口" % ip)

    print("\n[4/4] UDP 探测（netloader 17491/17463/17492、旧调试台 15678）...", flush=True)
    # netloader 可能的探测载荷：空包（旧脚本做法）、"3dslink"、NETL 魔数
    net_payloads = [b"\x00", b"3dslink", b"NETL"]
    jobs = {}
    silent_non_candidates = 0
    with ThreadPoolExecutor(max_workers=32) as pool:
        for ip in probe_hosts:
            for port in UDP_NETLOADER_PORTS:
                jobs[pool.submit(udp_probe, ip, port, net_payloads, args.udp_timeout)] = (ip, "net", port)
            for port in UDP_DEBUG_PORTS:
                jobs[pool.submit(udp_probe, ip, port, [b"\x00", b"HELLO"], args.udp_timeout)] = (ip, "dbg", port)
        for fut in as_completed(jobs):
            ip, kind, port = jobs[fut]
            try:
                status, replies = fut.result()
            except Exception:
                status, replies = "silent", []
            results[ip]["udp"][port] = {
                "status": status, "replies": [r[0][:32].hex() for r in replies]
            }
            if status == "silent" and ip not in candidates:
                silent_non_candidates += 1
                continue
            if kind == "net":
                label = {17491: "netloader 默认", 17463: "netloader 旧端口",
                         17492: "netloader 备用"}.get(port, "UDP")
                if status == "reply":
                    print("  %s UDP %d %s : 有回包! %s"
                          % (ip, port, label, [r[0][:32] for r in replies]))
                elif status == "refused":
                    print("  %s UDP %d %s : 关闭（收到 ICMP 端口不可达）" % (ip, port, label))
                else:
                    print("  %s UDP %d %s : 无响应（未启动 netloader / 被过滤 / 不匹配探测载荷）"
                          % (ip, port, label))
            else:
                if status == "reply":
                    print("  %s UDP %d : 有回包! %s" % (ip, port, [r[0][:32] for r in replies]))
                elif status == "refused":
                    print("  %s UDP %d : 关闭" % (ip, port))
    if silent_non_candidates:
        print("  （其余非候选主机的 netloader/调试台 UDP 探针无回包，已省略 %d 行）"
              % silent_non_candidates)

    # ---------------- 结论 ----------------
    print("\n" + "=" * 64)
    print(" 结论")
    print("=" * 64)
    best = None
    for ip in probe_hosts:
        info = results[ip]
        net_ok = [p for p in UDP_NETLOADER_PORTS
                  if info["udp"].get(p, {}).get("status") == "reply"]
        # 只有真正回了 FTP 协议横幅/应答，才认为是 FTPD；端口开着不应答的不算
        ftpd = (5000 in info["open_ports"]
                and str(info["http"].get(5000, "")).startswith("FTP"))
        http_ports = [p for p in info["open_ports"] if p in (80, 8080, 8000, 9000, 4000)]
        olddbg = [p for p in info["open_ports"] if p in (15677, 2979)]
        score = 0
        if ip in candidates:
            score += 6
        if net_ok:
            score += 5
        if ftpd:
            score += 3
        if http_ports:
            score += 1
        if olddbg:
            score += 4
        if ip == prefix + "109":
            score += 1  # 旧 iPhone Duo 项目里 3DS 曾是 .109
        if score > 0 and (best is None or score > best[0]):
            best = (score, ip)
        # 只展开有 3DS 特征的强候选（任天堂 OUI / 真 FTPD / 旧调试台 / netloader），
        # 路由器、手机等普通在线设备上面的 TCP 段已经列过，不再重复结论。
        if score < 3:
            continue
        print("\n主机 %s%s" % (ip, "（任天堂 OUI）" if ip in candidates else ""))
        print("  MAC        : %s" % arp.get(ip, "未知"))
        print("  TCP 开放   : %s" % (", ".join(str(p) for p in info["open_ports"]) or "无"))
        if ftpd:
            print("  -> FTPD 在线：可用 FTP 客户端读写 3DS SD 卡（真机验证很关键！）")
        if olddbg:
            print("  -> 旧 iPhone Duo 调试台端口在线（仅旧项目程序会开）")
        if net_ok:
            print("  -> netloader UDP %s 有回包：3dslink 可直接推送 3dsx！" % net_ok)
        else:
            print("  -> netloader 未响应：3DS 可能不在 HBL/netloader 界面（正常现象）")

    print()
    if best:
        ip = best[1]
        info = results[ip]
        net_ok = [p for p in UDP_NETLOADER_PORTS
                  if info["udp"].get(p, {}).get("status") == "reply"]
        print("最可能的 3DS : %s" % ip)
        print("netloader 3dsx 推送通道 : %s"
              % ("可用（UDP %s 有回包）" % net_ok if net_ok
                 else "当前不可用（3DS 不在 Homebrew Launcher/netloader 界面时正常如此）"))
        if ftpd:
            print("FTPD 5000 : 开放 -> 可尝试 FTP 客户端读写 SD 卡")
        if ip == prefix + "109":
            print("（提示：该 IP 与旧 iPhone Duo 项目里的 3DS 地址一致）")
        if args.try_3dslink:
            print("\n[3dslink] 尝试推送 %s -> %s" % (args.try_3dslink, ip))
            link = r"C:\devkitPro\tools\bin\3dslink.exe"
            try:
                proc = subprocess.run(
                    [link, "-a", ip, args.try_3dslink],
                    capture_output=True, text=True, errors="replace", timeout=60,
                )
                print(proc.stdout.strip())
                if proc.stderr.strip():
                    print(proc.stderr.strip())
                print("3dslink 退出码:", proc.returncode)
            except subprocess.TimeoutExpired:
                print("3dslink 超时（60 秒无果）——3DS 大概率不在 netloader 状态")
        else:
            print("建议: 3dslink.exe -a %s dist\\BookShelf-3DS.3dsx" % ip)
    else:
        print("未发现明显的 3DS 在线特征。")
        print("排查建议：")
        print("  1) 3DS 需开机、WiFi 连到同一路由器（2.4GHz），且没有被路由器 AP 隔离；")
        print("  2) 若要用 3dslink 推 3dsx：3DS 上先打开 Homebrew Launcher 并进入 netloader 等待界面；")
        print("  3) 若要用 FBI 扫码装 CIA：只要本机 HTTP 服务可访问即可，无需 3DS 开任何端口。")

    print("\n耗时 %.1f 秒" % (time.time() - t0))

    if args.json:
        import json
        out = {
            "local_ip": local,
            "subnet": subnet_label,
            "arp": arp,
            "nintendo_candidates": candidates,
            "hosts": results,
            "most_likely_3ds": best[1] if best else None,
        }
        json_dir = os.path.dirname(os.path.abspath(args.json))
        if json_dir:
            os.makedirs(json_dir, exist_ok=True)
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(out, f, ensure_ascii=False, indent=2)
        print("结果已写入 %s" % args.json)
    return 0


if __name__ == "__main__":
    sys.exit(main())
