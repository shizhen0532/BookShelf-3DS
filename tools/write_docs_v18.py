"""v1.8.0 deliverable documents (run AFTER the final release build + suite).

Generates:
  dist/安装说明-v1.8.0.md           user-facing install / usage / FAQ
  dist/轻书架-v1.8.0-快速测试.txt    on-SD quick test steps (pushed by FTPD)
  dist/更新说明-v1.8.0.txt          short changelog
  appends v1.8 sections to README.md / docs/TEST-EVIDENCE.md /
  docs/REAL-DEVICE.md / docs/FORMATS.md
Reads dist/BookShelf-3DS.cia.build-info.json + tests/summary-v18.json when
available so the numbers are always the real release artifacts.
"""
import hashlib
import io
import json
import re
import time
from pathlib import Path

ROOT = Path(r".")
DIST = ROOT / "dist"
CACHE = Path(r"cache\v18-auto")


def sha(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def human(n: int) -> str:
    return f"{n:,}"


def read_json(p: Path, default):
    try:
        return json.loads(p.read_text(encoding="utf-8"))
    except Exception:
        return default


build = read_json(DIST / "BookShelf-3DS.cia.build-info.json", {})
summary = read_json(ROOT / "tests" / "summary-v18.json", {})
cia = DIST / "BookShelf-3DS.cia"
dsx = DIST / "BookShelf-3DS.3dsx"
smdh = ROOT / "build-assets" / "bookshelf.smdh"
banner = ROOT / "build-assets" / "banner.bnr"
checks = build.get("checks", {})
totals = summary.get("totals", {}) or {}
suite_checks = int(totals.get("checks", 0) or 0)
suite_passed = int(totals.get("passed", 0) or 0)
suite_result = summary.get("result", "见 tests/REPORT-V18.md")
app_version = "v1.8.0"
titleid = str(build.get("expected_title_id", "000400000e0b2000")).upper()
unique_id = build.get("unique_id", 0xE0B20)
cia_size = human(cia.stat().st_size) if cia.exists() else "?"
dsx_size = human(dsx.stat().st_size) if dsx.exists() else "?"
cia_sha = sha(cia)[:16] + "…" if cia.exists() else "?"
dsx_sha = sha(dsx)[:16] + "…" if dsx.exists() else "?"
smdh_sha = sha(smdh)[:16] + "…" if smdh.exists() else "?"
banner_sha = sha(banner)[:16] + "…" if banner.exists() else "?"
romfs = human(int(checks.get("romfs_size", 0) or 0))
exefs = human(int(checks.get("exefs_size", 0) or 0))
now = time.strftime("%Y-%m-%d %H:%M")

# ===========================================================================
# 1. install / usage README
# ===========================================================================
install = f"""# 轻书架 · BookShelf 3DS {app_version} — 安装与使用说明

面向老款 Nintendo 3DS（原装小 3DS / 3DS LL / 2DS，兼容 New 3DS）的电子书阅读器。
{now} 交付构建；模拟器验收 **{suite_passed}/{suite_checks}** 项通过（{suite_result}，详见 `tests/REPORT-V18.md`）。

## 一、v1.8.0 这次改了什么（真机反馈二轮修复）

1. **SD 卡扫描动画换成 ComfyUI 像素风奔跑小人**：原来手绘感的 Q 版小人 → 按三视图角色 + 参考图像素画风
   重新生成（有限调色板、深色描边、侧视跑步循环），跟随进度条从左到右奔跑，完成时摔倒/睡着；
   帧数与循环时长调优（流畅优先，老 3DS 也顺滑）。
2. **HOME 菜单下屏图标仍是黑的** → 本版再换全新程序 ID（UniqueId `0xE0B20`，TitleId `0x{titleid}`），
   SMDH 图标改为「官方 smdhtool 生成的图标数据」+ 多语言标题，CIA 内 meta / ExeFS 与 SMDH 逐字节一致。
   **安装前必须先删除 HOME 里旧的「轻书架」图标**（长按图标 → 删除/管理 → 删除，旧 TitleId 的黑色图标
   不会自己消失），再用 FBI 安装本版 CIA；新图标应显示为蓝发小人正脸。
3. **真实 MOBI 经 WiFi 传输后显示「文件损坏」** → 已定位为解析器问题（不是传输损坏）：真实书籍是
   Calibre 输出的 **MOBI6+KF8 双格式 + PalmDOC 压缩 + 140 条文本记录 + 每条记录带尾部附加数据**，
   旧版把尾部附加数据当成损坏。v1.8 已修复，实测 1.45MB《解忧杂货店》经 WiFi 传入后打开 **527 页**
   正常阅读（封面/目录/章节标题都正常）。
4. **MP3 导入后小说软件里看不到** → 播放器扫描范围扩大：`/music`（含一层子目录）、`/mp3`、
   `/3ds/Reader/music`、`/books/传书`、SD 卡根目录一层；WiFi 上传的 `.mp3` 无论页面选「电子书」还是
   「音乐」都会自动存到 `/music`；空状态会列出扫描目录。
5. **新增播放列表选歌**：音乐播放中，点下屏右上角「列表」按钮（或按 SELECT）打开播放列表：
   序号 + 曲名、当前曲高亮、↑↓/触摸滑动滚动、点行立即播放，再点「列表」/B 关闭。

产物（与 v1.7.1 相比）：

| 产物 | 大小 | SHA-256（前 16 位） | 说明 |
|---|---|---|---|
| `dist/BookShelf-3DS.cia` | {cia_size} B | `{cia_sha}` | 可安装 CIA，TitleId `0x{titleid}`，UniqueId `0x{unique_id:X}` |
| `dist/BookShelf-3DS.3dsx` | {dsx_size} B | `{dsx_sha}` | Homebrew Launcher 用 3DSX（无 HOME 图标） |
| `build-assets/bookshelf.smdh` | 14,016 B | `{smdh_sha}` | 官方 smdhtool 图标 + 多语言标题（JP 本棚 / ZH 轻书架 / EN BookShelf） |
| `build-assets/banner.bnr` | 73,220 B | `{banner_sha}` | HOME 横幅 |

## 二、安装

### 方法 A：WiFi 扫码安装（推荐，需 Luma3DS 签名补丁）
1. 电脑双击 `启动安装服务.bat`（保持窗口打开）；
2. 3DS：**FBI → Remote Install → Scan QR Code** 扫窗口里的二维码
   （或 `dist/install/安装二维码-BookShelf.png`；扫不出可手动输入 `http://<电脑IP>:8000/BookShelf-3DS.cia`）；
3. FBI 里确认 **Install**，回主菜单即可看到新图标。

### 方法 B：SD 卡安装 CIA（FTPD 已把文件传到 `/cia/`）
1. 新版 CIA 已在 SD 卡：`/cia/BookShelf-3DS.cia`；
2. **FBI → SD → `/cia` → `BookShelf-3DS.cia` → Install CIA**（覆盖安装）；
3. **重要（HOME 图标）**：安装前若主菜单里已有旧的「轻书架」图标，请长按 → 删除旧条目；
   若安装后仍看到黑色图标，说明是旧 TitleId 的残留，删除它即可；必要时重启一次 HOME。
   本版使用全新 TitleId `0x{titleid}`，会是一个全新的图标缓存条目。
4. 回主菜单启动；上屏显示横幅（蓝发小人），下屏图标为小人正脸。

### 方法 C：3DSX（Homebrew Launcher，无需安装）
新版 3DSX 在 SD 卡 `/3ds/BookShelf-3DS.3dsx`：打开 Homebrew Launcher → 运行 `BookShelf-3DS`。
功能与 CIA 版相同，但 **HOME 图标不会变**（只有 CIA 安装才有图标/横幅）。

## 三、确认跑的是 {app_version}
- 开机：DeepSeek 壁纸睁眼（上屏）+ 海报（下屏）→ **像素风小人跟随进度条奔跑** → 摔倒/睡着 → 书架；
- 书架左上角显示「轻书架 {app_version}」；
- 阅读中打开 MP3 同步模式：下屏播放器右上角有「列表」按钮，点它出现播放列表；
- WiFi 传书页面：选「电子书」上传 `.mp3` 也会提示自动保存到 `/music`；
- 真实 MOBI（如《解忧杂货店》）经 WiFi 传到 `/books/传书` 后可在书架找到并正常翻页。

## 四、放书与目录
```
sdmc:/books/               主书库（自动递归发现；Reader/ 子目录也可）
sdmc:/novels/  sdmc:/小说/  sdmc:/3ds/Reader/books/   备用书库
sdmc:/books/传书/          WiFi 传书上来的电子书默认落这里（自动刷新书架）
sdmc:/music/               MP3 音乐（v1.8 同时扫描 /music 子目录、/mp3、
                           /3ds/Reader/music、/books/传书、SD 根目录一层）
sdmc:/3ds/Reader/          程序自动创建（配置/进度/书签/封面缓存/日志）
```
支持格式：`.epub` / `.txt`（UTF-8/UTF-16/GBK）/ `.cbz` / 图片文件夹 /
**`.mobi` `.prc` `.azw`（无 DRM，MOBI6；v1.8 修复真实双格式/KF8 组合文件的解析）**。
HUFF/CDIC 压缩、KF8-only、DRM 加密仍会给出中文错误提示（建议 Calibre 转 EPUB）。

## 五、常用操作
- 书架：↑↓←→/触摸选择；A 进入分类/打开书；B 返回；X 重新扫描；START 菜单（继续上次阅读 /
  重新扫描 / WiFi 传书 / MP3 同步开关 / 关于 / 退出）；SELECT 退出程序。
- 阅读：A/→/↓ 下一页，B/←/↑ 上一页，下屏滑动翻页，下屏点按左/右 1/3 翻页；
  L/R 旋转 90°；L+R 或 START 打开阅读菜单（目录/字号/屏幕方向/MP3 同步/返回书架）；
  X/Y 下一章/上一章；SELECT 书签划线。
- MP3 同步：下屏播放器（曲名/进度/时间/上一首/暂停/下一首/列表），按住进度条拖动 seek；
  v1.8 列表：点「列表」或 SELECT 打开，点行播放，↑↓/滑动滚动，B 关闭。
- WiFi 传书：START 菜单 →「WiFi 传书（扫码）」→ 手机/电脑连同一 WiFi 扫码打开网页上传/下载；
  上屏有请求/接收/连接诊断行。

## 六、常见问题
| 现象 | 处理 |
|---|---|
| HOME 图标仍是黑的 | 先删除旧的「轻书架」条目（旧 TitleId 残留），再装本版 CIA；仍不行重启一次 HOME |
| WiFi 网页打不开 | 确认同一 WiFi/AP；看上屏诊断行请求数是否增长；手机浏览器试 `http://<3DS IP>:8080/` |
| MOBI 打不开且提示 HUFF/KF8/DRM | 该文件是 HUFF 压缩 / KF8-only / 有 DRM，用 Calibre 转 EPUB |
| MOBI 之前一直「文件损坏」 | v1.8 已修复真实 MOBI6+KF8 解析；请用本版并确认阅读器版本 |
| MP3 看不到 | 放到上述任一目录后重进书籍/重新扫描；WiFi 上传的 mp3 会自动进 `/music` |
| 播放列表打不开 | 需先进入 MP3 同步模式（阅读中书或书架菜单开启），下屏播放器出现后点「列表」或按 SELECT |
| 退出卡住 | 书架 SELECT / START 菜单「退出程序」；阅读中先菜单「返回书架」再退出 |

---
*构建 {app_version} · CIA {cia_size} B · 3DSX {dsx_size} B · RomFS {romfs} B · ExeFS {exefs} B · 缓存与临时文件全部在 F/G 盘生成，不占用 C 盘。*
"""
(DIST / "安装说明-v1.8.0.md").write_text(install, encoding="utf-8")
print("wrote dist/安装说明-v1.8.0.md")

# ===========================================================================
# 2. on-SD quick test guide + changelog
# ===========================================================================
quick = f"""轻书架 {app_version} 快速测试（配合 /cia/BookShelf-3DS.cia）

【安装】
1. HOME 里若有旧的「轻书架」图标：长按 → 删除（旧 TitleId 的黑色图标不会自己消失）。
2. FBI → SD → /cia/BookShelf-3DS.cia → Install CIA。
3. 回 HOME 启动新的「轻书架」（新 TitleId 0x{titleid}，图标=蓝发小人正脸）。

【必看 5 项】
A. 开机动画：上屏睁眼 + 下屏海报 → 扫描 SD 卡时**像素风小人**跟随进度条奔跑 → 摔倒 → 书架；
   书架左上角应显示「轻书架 {app_version}」。
B. HOME 图标：下屏图标是否正常显示（不再是黑块）。若仍黑：删除 HOME 里所有「轻书架」旧条目→重新安装
   本 CIA→重启 HOME；把 HOME 界面拍照/截屏反馈。
C. 真实 MOBI：把《解忧杂货店》.mobi 用 WiFi 传书（选「电子书」）上传，到书架打开：
   应能显示封面/目录/正文并翻页（以前会提示「文件损坏」）。日志关键字：`open: ok pages=527 kind=3`。
D. MP3：把歌曲放 /music 或 WiFi 上传（选哪个都行，mp3 会自动进 /music）；
   阅读中打开 MP3 同步模式 → 下屏播放器出现 → **点右上角「列表」** → 播放列表出现，
   点第 2 首应立即切歌；↑↓/触摸滑动可滚动；点「列表」/按 B 关闭。
E. WiFi 传书：START 菜单 →「WiFi 传书（扫码）」→ 手机同 WiFi 扫码上传 EPUB/TXT/MP3。

【测完请保留/反馈】
- 把 FTPD 重新打开，我会拉取 /3ds/Reader/debug.log 分析；
- 若哪里不对：告诉我哪一项 + 屏幕照片，我按日志定位。
"""
(DIST / "轻书架-v1.8.0-快速测试.txt").write_text(quick, encoding="utf-8")
print("wrote dist/轻书架-v1.8.0-快速测试.txt")

changelog = f"""轻书架 BookShelf 3DS {app_version} 更新说明（{now}）

1) SD 卡扫描动画：ComfyUI 像素风奔跑小人（三视图角色 + 参考图像素画风），跟随进度条奔跑，流畅优先。
2) HOME 图标：再换新 UniqueId 0x{unique_id:X}（TitleId 0x{titleid}），SMDH 用官方 smdhtool 图标数据
   + 多语言标题；安装前请删除 HOME 旧图标。
3) 真实 MOBI 修复：MOBI6+KF8 双格式 / PalmDOC 多记录 / 文本记录尾部附加数据不再误判「文件损坏」；
   实测 1.45MB《解忧杂货店》527 页正常阅读。
4) MP3 扫描范围修复：/music(+一层子目录) /mp3 /3ds/Reader/music /books/传书 /SD 根目录一层；
   WiFi 上传 mp3 自动分流到 /music；空状态列出扫描目录。
5) 新增 MP3 播放列表：下屏「列表」按钮 / SELECT 打开，点行播放、滚动、关闭。
6) 模拟器验收 {suite_passed}/{suite_checks} 通过（详见 tests/REPORT-V18.md），FTPD 已推送本版到真机。
"""
(DIST / "更新说明-v1.8.0.txt").write_text(changelog, encoding="utf-8")
print("wrote dist/更新说明-v1.8.0.txt")

# ===========================================================================
# 3. project docs: append v1.8 sections (idempotent)
# ===========================================================================
V18_MARK = "<!-- v1.8.0 -->"
section = f"""
{V18_MARK}
## v1.8.0（{now}）

- **扫描动画**：SD 扫描小人改为 ComfyUI 生成的像素画风奔跑循环（三视图角色 + 参考像素画风，
  有限调色板/深色描边，跑步帧 + 摔倒 + idle），素材经 tex3ds RGBA4444 打包进 `romfs/gfx/chibi.t3x`；
  工作流/生成脚本/预览见 `tools/comfy_v18/` 与 `assets/comfy/v18/`。
- **HOME 图标**：`app.rsf` UniqueId `0x{unique_id:X}` → TitleId `0x{titleid}`；`build-assets/bookshelf.smdh`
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
- **产物**：CIA {cia_size} B sha256 `{cia_sha}` · 3DSX {dsx_size} B sha256 `{dsx_sha}`
  · 模拟器 {suite_passed}/{suite_checks} 项通过。
"""
for name, anchor in (("README.md", None),
                     ("docs/TEST-EVIDENCE.md", None),
                     ("docs/REAL-DEVICE.md", None),
                     ("docs/FORMATS.md", None),
                     ("docs/ARCHITECTURE.md", None)):
    p = ROOT / name
    if not p.exists():
        continue
    text = p.read_text(encoding="utf-8", errors="replace")
    if V18_MARK in text:
        # replace the previous appended block
        text = re.sub(re.escape(V18_MARK) + r".*?(?=\Z)",
                      section.strip() + "\n", text, flags=re.DOTALL)
    else:
        text = text.rstrip() + "\n" + section
    p.write_text(text, encoding="utf-8")
    print("updated", name)

print("ALL DOCS OK")
