# -*- coding: utf-8 -*-
"""serve_install.py — BookShelf 3DS 的 WiFi 安装/更新服务（FBI Remote Install 扫码装 CIA）

像旧 iPhone Duo 项目那样：PC 上跑本脚本，开局域网 HTTP 服务并显示二维码；
3DS 打开 FBI -> Remote Install -> 扫二维码，直接从 PC 下载安装 CIA。
以后每次更新：重新打包 dist、重跑本服务、3DS 再扫一次即可（无需数据线，3DS 数据线只供电）。

特性：
  * 默认服务 .\\dist，端口 8000，绑定 0.0.0.0（局域网可访问）；
  * 自动检测本机 LAN IP；启动时列出所有 .cia/.3dsx/.zip 的完整 URL 与大小/时间；
  * 终端直接打印可扫描二维码（优先 qrcode 的 tty 块字符渲染；失败自动退化为 URL + PNG 路径）；
  * 在 dist/install/ 生成 二维码 PNG（>=600x600）与自动列出所有包链接的 HTML（浏览器/手机可看）；
  * HTTP 响应带 Access-Control-Allow-Origin:*，禁缓存（文件重新打包后刷新即拿到新包）；
  * 中文日志；支持 --dir / --port / --ip / --only；--only 只列/只出二维码，便于临时只推一个包。

用法：
    python tools\\serve_install.py
    python tools\\serve_install.py --port 8000
    python tools\\serve_install.py --only BookShelf-3DS.cia
    python tools\\serve_install.py --dir .\\dist --ip 192.168.1.112

3DS 侧只需：FBI -> Remote Install -> Scan QR Code（或手动输入打印出的 URL）。
"""
import argparse
import base64
import fnmatch
import html
import io
import json
import locale
import math
import os
import re
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

# ---------------------------------------------------------------------------
# 常量 / 路径
# ---------------------------------------------------------------------------
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJECT_DIR = os.path.dirname(SCRIPT_DIR)                 # .../3dsbook
DEFAULT_DIR = os.path.join(PROJECT_DIR, "dist")
INSTALL_SUBDIR = "install"
DEFAULT_PORT = 8000
PACKAGE_EXTS = (".cia", ".3dsx", ".zip")
EXT_PRIORITY = {".cia": 0, ".3dsx": 1, ".zip": 2}
MAIN_QR_NAME = "安装二维码-BookShelf.png"
EXT_DESC = {".cia": "CIA 安装包（FBI 扫码装）", ".3dsx": "3DSX（Homebrew Launcher 运行）",
            ".zip": "ZIP 压缩包"}
QR_CACHE = {}
_STDOUT_LOCK = threading.Lock()


# ---------------------------------------------------------------------------
# 小工具
# ---------------------------------------------------------------------------
def enable_utf8_console():
    """让中文输出在 GBK / UTF-8 控制台都不至于抛异常。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except Exception:
            pass


def format_size(num):
    if num is None:
        return "?"
    units = ["B", "KiB", "MiB", "GiB"]
    value = float(num)
    for unit in units:
        if value < 1024 or unit == units[-1]:
            return ("%d %s" % (int(value), unit)) if unit == "B" else ("%.2f %s" % (value, unit))
        value /= 1024.0
    return "%d B" % num


def format_mtime(ts):
    try:
        return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(ts))
    except Exception:
        return "?"


def local_ipv4s():
    """列出本机可能的局域网 IPv4（优先默认路由那块网卡）。"""
    cands = []
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect(("223.5.5.5", 80))
            first = s.getsockname()[0]
            if first and not first.startswith("127."):
                cands.append(first)
        finally:
            s.close()
    except Exception:
        pass
    try:
        for ip in socket.gethostbyname_ex(socket.gethostname())[2]:
            if ip not in cands and not ip.startswith("127."):
                cands.append(ip)
    except Exception:
        pass
    return cands


def pick_lan_ip(override=None):
    if override:
        return override
    cands = local_ipv4s()
    return cands[0] if cands else "127.0.0.1"


def scan_packages(directory, only=None):
    """扫描目录下的 .cia/.3dsx/.zip，返回列表（CIA 优先、再按修改时间倒序）。"""
    patterns = None
    if only:
        patterns = [p.strip().lower() for p in only.split(",") if p.strip()]
    items = []
    try:
        names = os.listdir(directory)
    except OSError as exc:
        print("[错误] 无法读取目录 %s：%s" % (directory, exc), file=sys.stderr)
        return []
    for name in names:
        path = os.path.join(directory, name)
        if not os.path.isfile(path):
            continue
        low = name.lower()
        ext = os.path.splitext(low)[1]
        if ext not in PACKAGE_EXTS:
            continue
        if patterns and not any((p in low) or fnmatch.fnmatch(low, p) for p in patterns):
            continue
        try:
            st = os.stat(path)
        except OSError:
            continue
        items.append({
            "name": name,
            "path": path,
            "ext": ext,
            "size": st.st_size,
            "mtime": st.st_mtime,
        })
    items.sort(key=lambda it: (EXT_PRIORITY.get(it["ext"], 9), -it["mtime"], it["name"].lower()))
    return items


def pick_primary(packages):
    """优先选 FBI 能装的 CIA（BookShelf-3DS.cia 优先），否则第一个 3dsx。"""
    if not packages:
        return None
    for pkg in packages:
        if pkg["ext"] == ".cia" and "bookshelf" in pkg["name"].lower():
            return pkg
    for pkg in packages:
        if pkg["ext"] == ".cia":
            return pkg
    for pkg in packages:
        if pkg["ext"] == ".3dsx":
            return pkg
    return packages[0]


def read_build_info(directory):
    """读取 dist 里的打包信息（v1.0 打包脚本产出），用于网页上显示版本证据。"""
    candidates = [
        os.path.join(directory, "BookShelf-3DS.cia.build-info.json"),
        os.path.join(directory, "build-info.json"),
    ]
    for path in candidates:
        if not os.path.isfile(path):
            continue
        try:
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
            info = {}
            checks = data.get("checks") or {}
            info["title_id"] = checks.get("title_id") or data.get("expected_title_id")
            info["product_code"] = checks.get("product_code") or data.get("product_code")
            info["created"] = time.strftime(
                "%Y-%m-%d %H:%M:%S", time.localtime(data.get("created_unix"))
            ) if data.get("created_unix") else None
            info["sha256"] = (data.get("sha256") or "")[:16]
            info["checks_ok"] = checks.get("ok")
            info["size"] = data.get("size")
            return info
        except Exception:
            continue
    return {}


# ---------------------------------------------------------------------------
# 二维码
# ---------------------------------------------------------------------------
def qr_png_bytes(url, min_px=600):
    """生成黑白二维码 PNG 字节（最小边 >= min_px），带缓存。"""
    cached = QR_CACHE.get(url)
    if cached is not None:
        return cached
    import qrcode
    qr = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_M, box_size=10, border=4)
    qr.add_data(url)
    qr.make(fit=True)
    modules = qr.modules_count
    # 选一个 box_size 让图像 >= min_px（保持模块整数倍，扫描最清晰）
    box = max(10, int(math.ceil(float(min_px) / (modules + 8))))
    qr.box_size = box
    img = qr.make_image(fill_color="black", back_color="white")
    pil = img.get_image() if hasattr(img, "get_image") else img
    if pil.mode != "RGB":
        pil = pil.convert("RGB")
    buf = io.BytesIO()
    pil.save(buf, format="PNG")
    result = (buf.getvalue(), pil.size)
    QR_CACHE[url] = result
    return result


def _qr_matrix(url, border=4):
    import qrcode
    qr = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_M, border=border)
    qr.add_data(url)
    qr.make(fit=True)
    return qr, qr.get_matrix()


def _encoding_supports(text):
    enc = getattr(sys.stdout, "encoding", None) or "ascii"
    try:
        text.encode(enc)
        return True
    except Exception:
        return False


def render_qr_fullblock(url, border=4):
    """用整块字符 '██' 渲染二维码（GBK / UTF-8 控制台都能显示，方块比例接近 1:1）。

    返回字符串；当前输出编码连 '█' 都表示不了时返回 None。
    """
    if not _encoding_supports("\u2588"):
        return None
    _qr, matrix = _qr_matrix(url, border)
    lines = []
    for row in matrix:
        lines.append("".join("\u2588\u2588" if cell else "  " for cell in row))
    return "\n".join(lines)


def print_terminal_qr(url):
    """在终端打印可扫描二维码；成功返回 True。

    策略：真控制台优先 qrcode 的 print_tty（半块字符，最紧凑）；
    管道/重定向或编码不支持半块字符时，退回自带的 '██' 整块渲染；
    都不行就只打印 URL（PNG 二维码已生成在 dist/install/）。
    """
    try:
        import qrcode  # noqa: F401
    except Exception as exc:
        print("  [二维码] 未安装 qrcode 库（%s），请在终端手动输入上面的 URL，"
              "或扫 dist/install/%s。" % (exc, MAIN_QR_NAME))
        return False
    # 1) 真控制台 + 编码能表示半块字符 -> qrcode.print_tty
    try:
        if sys.stdout.isatty() and _encoding_supports("\u2580\u2584\u2588"):
            qr, _matrix = _qr_matrix(url, border=2)
            with _STDOUT_LOCK:
                qr.print_tty(sys.stdout)
            return True
    except Exception:
        pass
    # 2) '██' 整块渲染（GBK/UTF-8 均可）
    try:
        art = render_qr_fullblock(url)
        if art:
            with _STDOUT_LOCK:
                print()
                for line in art.splitlines():
                    print(line)
                print()
            return True
    except Exception:
        pass
    # 3) 实在不行：打印 PNG 路径提示
    print("  [二维码] 终端无法渲染（输出编码 %s），请扫 dist/install/%s，"
          "或手动输入上面的 URL。" % (getattr(sys.stdout, "encoding", "?"), MAIN_QR_NAME))
    return False


# ---------------------------------------------------------------------------
# HTML 页面 + install 产物
# ---------------------------------------------------------------------------
PAGE_CSS = """
:root{color-scheme:light}
*{box-sizing:border-box}
body{margin:0;font-family:-apple-system,"Segoe UI","Microsoft YaHei",sans-serif;
     background:#f3f5f9;color:#1e2430}
header{background:linear-gradient(120deg,#15243c,#24476f);color:#fff;padding:26px 22px 20px}
header h1{margin:0 0 6px;font-size:22px;letter-spacing:.5px}
header p{margin:2px 0;font-size:13px;opacity:.85}
main{max-width:880px;margin:0 auto;padding:18px 14px 60px}
.card{background:#fff;border-radius:14px;box-shadow:0 2px 10px rgba(20,35,60,.08);
      padding:18px;margin:14px 0}
.primary{display:flex;gap:22px;align-items:center;flex-wrap:wrap}
.primary .qr{flex:0 0 auto;text-align:center}
.primary .qr img{width:260px;height:260px;image-rendering:pixelated;
                 border:1px solid #e3e8f0;border-radius:10px;background:#fff}
.primary .meta{flex:1 1 300px;min-width:240px}
h2{font-size:16px;margin:0 0 10px;color:#15243c}
.badge{display:inline-block;font-size:12px;padding:2px 9px;border-radius:99px;
       background:#e8f0fb;color:#1d5fa8;margin-left:8px;vertical-align:middle}
.url{font-family:Consolas,monospace;font-size:12.5px;background:#f4f7fb;border:1px solid #e3e8f0;
     border-radius:8px;padding:8px 10px;word-break:break-all;color:#24476f}
.btns{margin:12px 0 4px;display:flex;gap:10px;flex-wrap:wrap}
.btn{display:inline-block;background:#1d5fa8;color:#fff;text-decoration:none;
     padding:9px 18px;border-radius:9px;font-size:14px}
.btn.alt{background:#eef3fa;color:#1d5fa8}
table{width:100%;border-collapse:collapse;font-size:13.5px}
th,td{text-align:left;padding:9px 8px;border-bottom:1px solid #eef1f6}
th{color:#5a6b82;font-weight:600;font-size:12px;text-transform:uppercase;letter-spacing:.4px}
td.name{font-family:Consolas,monospace;font-size:12.5px;word-break:break-all}
.small{font-size:12px;color:#6b7a90}
ol,ul{margin:8px 0 0;padding-left:22px;line-height:1.85;font-size:13.5px}
details summary{cursor:pointer;color:#1d5fa8;font-size:13px}
pre{background:#0f1a2b;color:#d7e3f4;padding:12px;border-radius:8px;overflow:auto;font-size:12px}
footer{text-align:center;color:#8a97a8;font-size:12px;padding:10px 0 30px}
@media (max-width:560px){.primary .qr img{width:220px;height:220px}}
"""


def _esc(text):
    return html.escape("" if text is None else str(text))


def build_page_html(packages, ip, port, started_at, build_info, only_note=""):
    """生成安装页 HTML：主包大二维码 + 全部包链接表 + 3DS/FBI 操作说明。"""
    primary = pick_primary(packages)
    base = "http://%s:%d" % (ip, port)
    now = time.strftime("%Y-%m-%d %H:%M:%S")

    def pkg_url(pkg):
        return "%s/%s" % (base, urllib.parse.quote(pkg["name"]))

    # 主安装包卡片
    if primary:
        purl = pkg_url(primary)
        png, psize = qr_png_bytes(purl)
        b64 = base64.b64encode(png).decode("ascii")
        primary_html = """
    <div class="card primary">
      <div class="qr">
        <img src="data:image/png;base64,{b64}" alt="安装二维码 {url}" width="260" height="260">
        <div class="small" style="margin-top:6px">{w}×{h} 二维码</div>
      </div>
      <div class="meta">
        <h2>主安装包<span class="badge">{ext}</span></h2>
        <div class="url">{url}</div>
        <p class="small">大小 {size} · 更新于 {mtime}</p>
        <div class="btns">
          <a class="btn" href="{url}">下载 / 安装</a>
          <a class="btn alt" href="{install_png}" download>保存二维码 PNG</a>
        </div>
        <p class="small">3DS 操作：打开 <b>FBI</b> → <b>Remote Install</b> → <b>Scan QR Code</b>，扫描左边二维码即可。</p>
      </div>
    </div>""".format(b64=b64, url=_esc(purl), w=psize[0], h=psize[1],
                      ext=_esc(primary["ext"][1:].upper()),
                      size=format_size(primary["size"]),
                      mtime=format_mtime(primary["mtime"]),
                      install_png=_esc(urllib.parse.quote(MAIN_QR_NAME)))
    else:
        primary_html = ('<div class="card"><h2>没有找到安装包</h2>'
                        '<p class="small">请先把 .cia / .3dsx 放进 dist 目录，然后刷新本页。</p></div>')

    # 包列表
    rows = []
    for pkg in packages:
        purl = pkg_url(pkg)
        rows.append(
            "<tr><td class=\"name\"><a href=\"{url}\">{name}</a></td>"
            "<td>{desc}</td><td>{size}</td><td>{mtime}</td></tr>".format(
                url=_esc(purl), name=_esc(pkg["name"]),
                desc=_esc(EXT_DESC.get(pkg["ext"], "")),
                size=format_size(pkg["size"]), mtime=format_mtime(pkg["mtime"])))
    table_html = ("<table><tr><th>文件</th><th>类型</th><th>大小</th><th>更新时间</th></tr>"
                  + "".join(rows) + "</table>") if rows else \
        "<p class=\"small\">当前过滤条件下没有包。</p>"

    # 构建信息
    info_html = ""
    if build_info:
        parts = []
        if build_info.get("created"):
            parts.append("打包时间 " + build_info["created"])
        if build_info.get("title_id"):
            parts.append("Title ID " + build_info["title_id"])
        if build_info.get("product_code"):
            parts.append("产品代码 " + build_info["product_code"])
        if build_info.get("sha256"):
            parts.append("SHA256 " + build_info["sha256"] + "…")
        if parts:
            info_html = '<p class="small">当前 CIA：' + " · ".join(_esc(p) for p in parts) + "</p>"

    note_html = ""
    if only_note:
        note_html = '<p class="small">[过滤] 只列/只出二维码：%s</p>' % _esc(only_note)

    return """<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>BookShelf 3DS · WiFi 安装/更新</title>
<style>{css}</style></head>
<body>
<header>
  <h1>BookShelf 3DS · WiFi 安装 / 更新服务</h1>
  <p>服务地址 <b>{base}</b> · 运行在 {ip} · 端口 {port}</p>
  <p>启动于 {started} · 页面生成于 {now} · 刷新本页总是显示 dist 目录里的最新文件</p>
</header>
<main>
{primary}
<hr style="border:none;border-top:1px solid #e3e8f0;margin:18px 0">
<h2>全部安装包<span class="badge">自动列出</span></h2>
{table}
{info}
{note}
<div class="card">
  <h2>3DS 侧操作（每次更新都一样）</h2>
  <ol>
    <li>确认 3DS 与电脑连在<b>同一个 WiFi</b>（3DS 只支持 2.4GHz；数据线只供电不传数据）。</li>
    <li>3DS 打开 <b>FBI</b> → <b>Remote Install</b> → <b>Scan QR Code</b>，扫描本页二维码。</li>
    <li>在 FBI 里确认 <b>Install</b> / <b>Install &amp; Delete</b>，装完回 HOME 启动 <b>BookShelf</b>。</li>
    <li>以后重新打包后，保持本服务窗口运行，回到本页刷新（或重新扫同一张二维码）即可拿新包。</li>
  </ol>
  <details><summary>连不上怎么办？（点开）</summary>
    <ul>
      <li>检查电脑 IP 是否变了：本页地址栏里的 IP 必须与 3DS 能访问的同一网段一致（当前 {ip}）。</li>
      <li>Windows 防火墙：以管理员身份放行 TCP {port}（<code>netsh advfirewall firewall add rule name="BookShelf 3DS Install {port}" dir=in action=allow protocol=TCP localport={port}</code>）。</li>
      <li>路由器若开了 AP 隔离 / 访客网络，3DS 与电脑无法互访，请连主网络。</li>
      <li>CIA 装不上（提示签名错误）：3DS 需已安装 <b>Luma3DS</b> 签名补丁（FBI 装自制 CIA 的标准前置条件）。</li>
      <li>用 3dsx 调试见 <code>docs/INSTALL-WIFI.md</code>：<code>tools/push_3dsx.py</code>（需 3DS 在 HBL netloader 界面）。</li>
    </ul>
  </details>
</div>
<footer>BookShelf 3DS · 本页由 tools/serve_install.py 生成 · 文件直接来自 {dir}</footer>
</main></body></html>
""".format(css=PAGE_CSS, base=_esc(base), ip=_esc(ip), port=port,
           started=_esc(started_at), now=_esc(now), primary=primary_html,
           table=table_html, info=info_html, note=note_html,
           dir=_esc(os.path.dirname(packages[0]["path"]) if packages else ""))


def write_install_artifacts(directory, ip, port, started_at, build_info, only=None):
    """在 <dir>/install/ 生成二维码 PNG 和 HTML 页面；返回产物路径信息。"""
    install_dir = os.path.join(directory, INSTALL_SUBDIR)
    os.makedirs(install_dir, exist_ok=True)
    packages = scan_packages(directory, only)
    primary = pick_primary(packages)
    base = "http://%s:%d" % (ip, port)
    written = []

    # 主二维码 PNG（FBI 扫码装 CIA；若没有 CIA 则指向 3dsx 并提示）
    if primary:
        purl = "%s/%s" % (base, urllib.parse.quote(primary["name"]))
        png, size = qr_png_bytes(purl)
        main_path = os.path.join(install_dir, MAIN_QR_NAME)
        with open(main_path, "wb") as f:
            f.write(png)
        written.append((main_path, os.path.getsize(main_path)))

    # 其它包的二维码 PNG
    keep = set()
    if primary:
        keep.add(MAIN_QR_NAME)
    for pkg in packages:
        if primary and pkg is primary:
            continue
        stem = os.path.splitext(pkg["name"])[0]
        qr_name = "二维码-%s.png" % stem
        purl = "%s/%s" % (base, urllib.parse.quote(pkg["name"]))
        png, size = qr_png_bytes(purl)
        path = os.path.join(install_dir, qr_name)
        with open(path, "wb") as f:
            f.write(png)
        keep.add(qr_name)
        written.append((path, os.path.getsize(path)))

    # 清理旧的（已删包的）二维码文件，避免扫到过期包
    if not only:
        for name in os.listdir(install_dir):
            if name in keep or name == "index.html" or not name.endswith(".png"):
                continue
            if name.startswith("二维码-") or name.startswith("安装二维码-"):
                try:
                    os.remove(os.path.join(install_dir, name))
                except OSError:
                    pass

    # HTML 页面
    page = build_page_html(packages, ip, port, started_at, build_info, only_note=only or "")
    index_path = os.path.join(install_dir, "index.html")
    tmp = index_path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(page)
    os.replace(tmp, index_path)
    written.append((index_path, os.path.getsize(index_path)))
    return {"install_dir": install_dir, "index": index_path, "written": written,
            "packages": packages, "primary": primary}


# ---------------------------------------------------------------------------
# HTTP 服务
# ---------------------------------------------------------------------------
class InstallHandler(SimpleHTTPRequestHandler):
    server_version = "BookShelfInstall/1.0"

    # 日志由 handle_request 自己输出（中文），关掉英文默认日志
    def log_message(self, fmt, *args):
        pass

    def end_headers(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "*")
        self.send_header("Cache-Control", "no-cache, no-store, must-revalidate")
        super().end_headers()

    def do_OPTIONS(self):
        self.send_response(204)
        self.end_headers()

    # -- 路由 ---------------------------------------------------------------
    def _route_path(self):
        parsed = urllib.parse.urlsplit(self.path)
        return urllib.parse.unquote(parsed.path)

    def do_GET(self):
        t0 = time.time()
        path = self._route_path()
        status = 200
        try:
            if path in ("/", "/index.html", "/install/", "/install"):
                self._serve_dynamic_page()
            elif path == "/api/packages":
                self._serve_api()
            elif path == "/health":
                self._serve_text("ok\n")
            else:
                translated = self.translate_path(path)
                if not os.path.isfile(translated):
                    status = 404
                super().do_GET()
        except (ConnectionResetError, BrokenPipeError, ConnectionAbortedError):
            return
        finally:
            self._log_access(path, status, t0)

    def do_HEAD(self):
        path = self._route_path()
        if path in ("/", "/index.html", "/install/", "/install"):
            # HEAD 也回页面头，不发 body
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        super().do_HEAD()

    # -- 动态页面 -----------------------------------------------------------
    def _serve_dynamic_page(self):
        cfg = self.server.app
        sig = tuple((p["name"], p["size"], int(p["mtime"])) for p in
                    scan_packages(cfg["directory"], cfg["only"]))
        with cfg["lock"]:
            if sig != cfg["page_sig"]:
                try:
                    write_install_artifacts(cfg["directory"], cfg["ip"], cfg["port"],
                                            cfg["started_at"], cfg["build_info"], cfg["only"])
                except Exception as exc:
                    print("[警告] 刷新 install/ 页面失败：%s" % exc, flush=True)
                cfg["page_sig"] = sig
            packages = scan_packages(cfg["directory"], cfg["only"])
            page = build_page_html(packages, cfg["ip"], cfg["port"],
                                   cfg["started_at"], cfg["build_info"],
                                   only_note=cfg["only"] or "")
        data = page.encode("utf-8", "replace")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def _serve_api(self):
        cfg = self.server.app
        packages = scan_packages(cfg["directory"], cfg["only"])
        base = "http://%s:%d" % (cfg["ip"], cfg["port"])
        payload = {
            "ip": cfg["ip"],
            "port": cfg["port"],
            "started_at": cfg["started_at"],
            "packages": [{
                "name": p["name"],
                "url": "%s/%s" % (base, urllib.parse.quote(p["name"])),
                "size": p["size"],
                "mtime": format_mtime(p["mtime"]),
                "ext": p["ext"],
            } for p in packages],
        }
        data = json.dumps(payload, ensure_ascii=False, indent=2).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _serve_text(self, text):
        data = text.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    # -- 中文访问日志 -------------------------------------------------------
    def _log_access(self, path, status, t0):
        client = self.client_address[0] if self.client_address else "?"
        elapsed = (time.time() - t0) * 1000.0
        translated = self.translate_path(path)
        size = None
        if os.path.isfile(translated):
            try:
                size = os.path.getsize(translated)
            except OSError:
                size = None
        what = path if path not in ("", "/") else "/（安装页面）"
        size_text = ("  %s" % format_size(size)) if size is not None else ""
        stamp = time.strftime("%H:%M:%S")
        print("[%s] %-15s GET %s  %d%s  (%.0f ms)"
              % (stamp, client, what, status, size_text, elapsed), flush=True)


def check_firewall_hint(port):
    """尽量检查 Windows 防火墙现状，返回可打印的中文提示行列表。"""
    lines = []
    try:
        out = subprocess.run(["netsh", "advfirewall", "show", "allprofiles", "state"],
                             capture_output=True, timeout=8)
        text = (out.stdout or b"").decode(locale.getpreferredencoding(False), "replace")
        low = text.lower()
        if "off" in low and "on" not in low.replace("off", ""):
            lines.append("[防火墙] 三个配置文件似乎都已关闭，3DS 可直接访问。")
            return lines
    except Exception:
        pass
    try:
        out = subprocess.run(["netsh", "advfirewall", "firewall", "show", "rule", "name=all", "dir=in"],
                             capture_output=True, timeout=12)
        text = (out.stdout or b"").decode(locale.getpreferredencoding(False), "replace")
        low = text.lower()
        hits = []
        if "python" in low:
            hits.append("python.exe 的入站放行")
        if str(port) in low:
            hits.append("端口 %d 的入站放行" % port)
        if hits:
            lines.append("[防火墙] 检测到可能的入站放行（%s），3DS 一般可直接访问。"
                         % "、".join(hits))
        else:
            lines.append("[防火墙] 未检测到明显的入站放行；若 3DS 打不开页面，请以管理员身份执行：")
            lines.append('           netsh advfirewall firewall add rule name="BookShelf 3DS Install %d" '
                         'dir=in action=allow protocol=TCP localport=%d' % (port, port))
    except Exception:
        lines.append("[防火墙] 无法检测防火墙；若 3DS 打不开页面，请管理员放行 TCP %d。" % port)
    return lines


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main():
    enable_utf8_console()
    ap = argparse.ArgumentParser(
        description="BookShelf 3DS WiFi 安装/更新服务（FBI 扫码装 CIA）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="示例：\n"
               "  python tools/serve_install.py\n"
               "  python tools/serve_install.py --port 8000 --only BookShelf-3DS.cia\n")
    ap.add_argument("--dir", default=DEFAULT_DIR, help="要服务的目录（默认 3dsbook/dist）")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT, help="端口（默认 8000）")
    ap.add_argument("--ip", default=None, help="对外广播的本机 IP（默认自动检测）")
    ap.add_argument("--only", default=None,
                    help="只列/只生成二维码的包：文件名子串或通配符，逗号分隔（服务仍可下载全部文件）")
    ap.add_argument("--no-qr", action="store_true", help="不在终端打印二维码")
    args = ap.parse_args()

    directory = os.path.abspath(args.dir)
    if not os.path.isdir(directory):
        print("[错误] 目录不存在：%s" % directory, file=sys.stderr)
        return 2

    ip = pick_lan_ip(args.ip)
    all_ips = local_ipv4s()
    if args.ip and args.ip not in all_ips:
        print("[提示] --ip %s 不在本机检测到的 IPv4 列表 %s 里，仍按它广播。"
              % (args.ip, all_ips or "[]"))
    port = args.port
    started_at = time.strftime("%Y-%m-%d %H:%M:%S")
    build_info = read_build_info(directory)

    # 启动前先出一份 install/ 产物（PNG + HTML），保证 dist/install 总有最新二维码
    try:
        art = write_install_artifacts(directory, ip, port, started_at, build_info, args.only)
    except Exception as exc:
        print("[警告] 生成 install/ 二维码产物失败：%s" % exc, flush=True)
        art = {"install_dir": os.path.join(directory, INSTALL_SUBDIR), "index": "",
               "written": [], "packages": [], "primary": None}

    packages = art["packages"]
    primary = art["primary"]
    base = "http://%s:%d" % (ip, port)

    print("=" * 68)
    print(" BookShelf 3DS · WiFi 安装/更新服务")
    print("=" * 68)
    print(" 服务目录 : %s" % directory)
    print(" 本机 IP  : %s%s" % (ip, ("（检测到多块网卡：%s）" % "、".join(all_ips))
                                if len(all_ips) > 1 else ""))
    print(" 访问地址 : %s/" % base)
    print(" 绑定     : 0.0.0.0:%d（局域网可访问）" % port)
    if args.only:
        print(" 过滤(--only): %s（只列/只出二维码，服务仍可下载全部文件）" % args.only)
    print()

    print(" [安装包]（自动扫描 %s）" % directory)
    if packages:
        for pkg in packages:
            purl = "%s/%s" % (base, urllib.parse.quote(pkg["name"]))
            print("   [%-4s] %s" % (pkg["ext"][1:].upper(), purl))
            print("           %s · %s" % (format_size(pkg["size"]), format_mtime(pkg["mtime"])))
    else:
        print("   （当前没有 .cia/.3dsx/.zip，等 Lead 重新打包后刷新即可）")
    print()

    if primary:
        purl = "%s/%s" % (base, urllib.parse.quote(primary["name"]))
        if primary["ext"] == ".cia":
            print(" [FBI 扫码安装] 3DS：FBI -> Remote Install -> Scan QR Code，扫描下方二维码：")
        else:
            print(" [注意] 主包是 .3dsx，FBI 不能装；请用 tools/push_3dsx.py / 3dslink 推送调试。")
            print("        下方二维码指向 %s" % primary["name"])
        print("         URL: %s" % purl)
        print()
        if not args.no_qr:
            if print_terminal_qr(purl):
                print()
            else:
                print("         （终端二维码渲染失败，请扫 dist/install/%s）" % MAIN_QR_NAME)
        print()
    else:
        print(" [提示] 没有可安装的包，二维码等打包后再生成。")
        print()

    print(" [install 产物]")
    for path, size in art["written"]:
        print("   %s  (%s)" % (path, format_size(size)))
    if art["index"]:
        print("   浏览器打开安装页：%s/" % base)
        print("   静态页面文件    ：%s" % art["index"])
    print()

    for line in check_firewall_hint(port):
        print(" " + line)
    hint = os.path.join(directory, INSTALL_SUBDIR, "lan_scan.json")
    if os.path.isfile(hint):
        try:
            with open(hint, "r", encoding="utf-8") as f:
                scan = json.load(f)
            if scan.get("most_likely_3ds"):
                print(" [3DS 探测] 上次 lan_scan_3ds.py 结果：最可能的 3DS = %s"
                      % scan["most_likely_3ds"])
        except Exception:
            pass
    print()

    # 启动 HTTP 服务
    app = {
        "directory": directory,
        "port": port,
        "ip": ip,
        "started_at": started_at,
        "build_info": build_info,
        "only": args.only,
        "page_sig": tuple((p["name"], p["size"], int(p["mtime"])) for p in packages),
        "lock": threading.Lock(),
    }

    def handler_factory(*a, **kw):
        return InstallHandler(*a, directory=directory, **kw)

    try:
        server = ThreadingHTTPServer(("0.0.0.0", port), handler_factory)
    except OSError as exc:
        print("[错误] 无法监听 0.0.0.0:%d：%s" % (port, exc), file=sys.stderr)
        print("       端口可能被占用，试试：python tools/serve_install.py --port 8001", file=sys.stderr)
        return 1
    server.daemon_threads = True
    server.app = app
    print(" [就绪] 服务已启动，保持本窗口运行；3DS 侧看到“下载/安装”后按 Ctrl+C 可停止。")
    print("=" * 68, flush=True)
    try:
        server.serve_forever(poll_interval=0.25)
    except KeyboardInterrupt:
        print("\n[退出] 收到 Ctrl+C，服务已停止。")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
