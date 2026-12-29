<div align="center">

# 轻书架 · BookShelf 3DS

**老款 Nintendo 3DS 上的中文电子书阅读器** — 仿书架选书 · 上下双屏连读 · WiFi 扫码传书 · MP3 同步听歌 · EPUB / TXT / MOBI / CBZ 全支持

[![release](https://img.shields.io/badge/release-v1.8.0-blue)](https://github.com/shizhen0532/BookShelf-3DS/releases/tag/v1.8.0)
![platform](https://img.shields.io/badge/platform-Old%203DS%20%7C%203DS%20LL%20%7C%202DS%20%7C%20New%203DS-lightgrey)
![QA](https://img.shields.io/badge/QA-171%2F171%20PASS-brightgreen)

<img src="screenshots/03-scan-run.png" width="300" alt="扫描动画 · 像素小人跟随进度条奔跑"> <img src="screenshots/15-reader-dual-screen.png" width="300" alt="上下双屏连读">

</div>

> 面向原装小 3DS（CTR-001，268MHz / 64MB 内存）优化的老机器电子书阅读器，主打带插图的轻小说：
> 按书名自动识别系列生成书架、书脊选书、上下双屏连续阅读、竖屏旋转看图、WiFi 扫码传书、
> 边看书边听歌。v1.8.0 换上 **ComfyUI 像素风奔跑小人扫描动画**，并修复了
> **真实 MOBI 打开报「文件损坏」**、**HOME 图标黑**、**MP3 歌曲找不到** 与 **缺少播放列表** 等问题。

---

## ✨ 功能一览

| 模块 | 功能 |
|---|---|
| **开机动画** | 上屏壁纸眼部特写「闭眼 → 睁眼」（2.47 s，任意键跳过），下屏壁纸海报；随后进入 SD 卡扫描动画 |
| **扫描动画（v1.8）** | 像素风蓝发女仆小人（8 帧奔跑循环 + 摔倒/睡着 + 正面 idle）跟随进度条从左到右奔跑，流畅优先（12.5 fps，640 ms/循环），完成后摔倒显示「扫描完成」再进书架 |
| **书架与分类** | 按书名自动识别系列生成虚拟文件夹（「魔女之旅 01…24 + 番外」→ 一个分类），卷号/书名自然排序；可切「文件夹」分类；3 排木书架 + 书脊陈列（21 本/页）；封面按需解码并缓存；底部显示已读进度；START 菜单「继续上次阅读」 |
| **双屏连读** | 上屏当前页前半段 + 下屏后半段连续排版（一页两屏，不漏字），一次翻页两屏同步前进；插图页、漫画页专用排版；上屏细进度条 |
| **竖屏 / 单屏** | 阅读中 L 向右 / R 向左旋转 90°，两屏按竖屏重新排版并保持阅读位置；MP3 同步模式下上屏切回单屏阅读 |
| **触摸 & 按键翻页** | 下屏左右滑动翻页（方向随旋转自适应）；点按左/右 1/3 翻页；A/→/↓ 下一页，B/←/↑ 上一页；长按连续翻页 |
| **章节 / 目录 / 字号** | X 下一章、Y 上一章；L+R 或 START 阅读菜单：目录、字号 12–20px、屏幕方向复位、MP3 同步开关、返回书架 |
| **书签（v1.5）** | SELECT 进入划线模式：下屏触摸划选，或上屏 ↑↓ 选行、A=起点、B=终点；保存为「书签」分类，打开即跳页并高亮，X 删除；最多 256 条 |
| **进度记忆** | 翻页自动保存页码 + 百分比，返回书架/退出/重启后恢复；旋转、改字号后保持阅读位置 |
| **EPUB** | EPUB2 / EPUB3：元数据、封面、目录（NCX/nav）、章节 XHTML、插图（`<img>` / SVG image） |
| **TXT** | UTF-8 / UTF-16 / GBK(GB18030) 自动识别，章节标题识别（第X章/节/序章/后记…），上限 24MB |
| **MOBI（v1.7.1 / v1.8）** | `.mobi` / `.prc` / `.azw` 无 DRM：MOBI6 文本流、PalmDOC/无压缩、EXTH 标题作者、封面、章节、`recindex` 内嵌图片；v1.8 起支持 Calibre 输出的 MOBI6+KF8 双格式/PalmDOC 多记录/记录尾部附加数据（实测 1.45MB《解忧杂货店》527 页）；HUFF/CDIC、KF8-only、DRM 给出中文提示 |
| **漫画 / 图集** | `.cbz` / 含图片的 `.zip` / 含 ≥3 张图片的文件夹，按文件名自然排序；上屏整幅图、下屏页码 |
| **WiFi 扫码传书（v1.7）** | 3DS 自建 HTTP 服务（:8080）并在上屏显示二维码 + URL + 诊断行；手机/电脑连同一 WiFi 扫码即可上传 EPUB/TXT/CBZ/MP3 或下载 SD 卡里的书；最多 4 并发连接，上传完成自动刷新书架/曲库 |
| **MP3 同步阅读（v1.7 / v1.7.1）** | 下屏播放器（曲名/进度/时间/上一首/播放暂停/下一首/列表），上屏继续阅读；按住进度条拖动 seek（松手跳转，预览「松手跳到 m:ss」）；三首切歌自动下一首，最多 64 首 |
| **播放列表（v1.8）** | 播放器右上角「列表」按钮或 SELECT：序号 + 曲名、当前曲高亮、↑↓/滑动滚动、点行立即播放，再点/B 关闭 |
| **MP3 扫描（v1.8）** | `/music`（含一层子目录）、`/mp3`、`/3ds/Reader/music`、`/books/传书`、SD 根目录一层；大小写不敏感、中文名可用；WiFi 上传的 `.mp3` 自动存 `/music` |
| **主题 & 图标** | 浅色「温馨书房」界面（奶油底 + 白卡片 + 淡蓝紫强调色，暖白纸张）；HOME 图标为蓝发女仆正脸 48×48 + 256×128 横幅；v1.8 使用全新 TitleId `0x000400000E0B2000`（UniqueId `0xE0B20`），SMDH 用官方 smdhtool 图标 + 多语言标题（JP 本棚 / ZH 轻书架 / EN BookShelf） |
| **老 3DS 优化** | 位图字体图集（GB2312 6763 汉字 + 假名 + 符号 = 7793 字）；文字页单帧翻页；插图按需解码；POT 纹理；封面懒加载；分类零解析秒开 |
| **系统** | 正常退出回 HOME（扫描/排版中也响应 HOME）；SELECT 快速退出；进度/书签/设置/封面缓存/日志都在 `sdmc:/3ds/Reader/` |

## 📸 截图

| 书架分类（v1.8.0） | 开机动画（睁眼） | 扫描动画 · 像素小人奔跑 |
|---|---|---|
| ![shelf](screenshots/01-shelf-categories-v1.8.0.png) | ![boot](screenshots/02-boot-wallpaper-open.png) | ![run](screenshots/03-scan-run.png) |

| 扫描完成（摔倒） | 双屏阅读正文 | 阅读菜单（MP3 同步） |
|---|---|---|
| ![done](screenshots/04-scan-done.png) | ![reader](screenshots/15-reader-dual-screen.png) | ![menu](screenshots/16-reader-menu-mp3-on.png) |

| MP3 同步阅读（上屏单屏） | MP3 播放列表 | 播放列表选中第 2 首 |
|---|---|---|
| ![mp3sync](screenshots/06-reader-mp3-sync.png) | ![playlist](screenshots/25-mp3-playlist.png) | ![playlist2](screenshots/26-mp3-playlist-select.png) |

| MP3 拖动 seek 预览 | 播放器（列表后） | MOBI 阅读 |
|---|---|---|
| ![seek](screenshots/07-mp3-seek-drag.png) | ![player](screenshots/08-mp3-player.png) | ![mobi](screenshots/09-mobi-reader.png) |

| 真实 MOBI（WiFi 传书打开） | WiFi 传书（二维码就绪） | WiFi 接收记录 |
|---|---|---|
| ![mobi-real](screenshots/24-mobi-real-book.png) | ![wifi](screenshots/12-wifi-qr.png) | ![recv](screenshots/13-wifi-recv.png) |

| HOME 图标 48×48 | 横幅 256×128 | 书架 START 菜单（8 项） |
|---|---|---|
| ![icon](screenshots/19-home-icon-48.png) | ![banner](screenshots/21-banner.png) | ![start](screenshots/05-shelf-start-menu.png) |

更多截图：`screenshots/`（27 张游戏截图 + 联系表 `24-contact-sheet.png` + 安装二维码/分享卡 + 奔跑 GIF `scan-chibi-run.gif`）。

## 📥 下载与安装

### 下载（GitHub Releases）

前往 **[Releases · v1.8.0](https://github.com/shizhen0532/BookShelf-3DS/releases/tag/v1.8.0)**，或直接下载：

| 文件 | 说明 |
|---|---|
| [`BookShelf-3DS.cia`](https://github.com/shizhen0532/BookShelf-3DS/releases/download/v1.8.0/BookShelf-3DS.cia) | 可安装 CIA（TitleId `0x000400000E0B2000`），推荐 |
| [`BookShelf-3DS.3dsx`](https://github.com/shizhen0532/BookShelf-3DS/releases/download/v1.8.0/BookShelf-3DS.3dsx) | Homebrew Launcher 用 3DSX（无 HOME 图标） |
| [`INSTALL-v1.8.0.md`](https://github.com/shizhen0532/BookShelf-3DS/releases/download/v1.8.0/INSTALL-v1.8.0.md) | 安装与使用说明（含 FAQ） |
| [`QUICK-TEST-v1.8.0.txt`](https://github.com/shizhen0532/BookShelf-3DS/releases/download/v1.8.0/QUICK-TEST-v1.8.0.txt) | 升级后 5 项快速检查清单 |

SHA-256（v1.8.0）：
- CIA：`391db769be823f5543caf2e6f30c245c56a03b5296838a6e4b97b2587d56ee67`（3,269,568 B）
- 3DSX：`456748b667160acbc3b3e48ccde282cc1e73c9ef5ec6a0a796665307f401f5bd`（3,424,272 B）

### 扫码安装（FBI）

<img src="screenshots/install-card.png" width="430" alt="FBI 扫码安装 · 轻书架 BookShelf 3DS v1.8.0">

3DS 打开 **FBI → Remote Install → Scan QR Code**，扫描上方二维码即可安装最新版 CIA（链接指向 Release 的 `latest` 资产，永久有效，**不需要和电脑在同一个 WiFi**）：

`https://github.com/shizhen0532/BookShelf-3DS/releases/latest/download/BookShelf-3DS.cia`

> 需要 FBI 2.6.x（走 3DS 系统 HTTPS）；若扫码报错或提示 `failed to install from URL`，请用电脑下载 `BookShelf-3DS.cia` 拷到 SD 卡，按下面「方法 A」用 FBI 安装。
> 安装前先删除 HOME 里旧版「轻书架」图标（见方法 A 第 2 步）。纯二维码图片：[`screenshots/install-qr.png`](screenshots/install-qr.png)。

### 安装方法

**方法 A：SD 卡 + CIA（推荐）**

1. 确认机器已装 **Luma3DS**（CIA 使用 makerom 测试签名 `-target t`，需要 Luma3DS 的签名补丁；绝大多数破解机默认开启）。
2. **若 HOME 里已有旧版「轻书架 / 本棚」图标：先长按删除**（旧 TitleId 的黑色图标不会自己消失；删除图标不会丢阅读进度/书签/设置）。
3. 把 `BookShelf-3DS.cia` 拷到 SD 卡任意位置 → **FBI → SD** → 选中它 → **Install CIA**。
4. 回 HOME 启动：图标应为蓝发女仆正脸，横幅为 256×128 新图；书架左上角显示「轻书架 v1.8.0」。

**方法 B：3DSX（Homebrew Launcher，无需安装）**

把 `BookShelf-3DS.3dsx` 复制到 SD 卡 `3ds/` 目录 → 打开 Homebrew Launcher → 运行 `BookShelf`。
功能与 CIA 版相同，但 **HOME 图标/横幅不会出现**。

**方法 C：WiFi 扫码安装（局域网，PC 上运行）**

```bat
python tools\serve_install.py
```

PC 终端会起 HTTP 服务（:8000）并显示二维码；3DS 打开 **FBI → Remote Install → Scan QR Code** 扫描即可安装，
适合反复调试/更新。详见 [`docs/INSTALL-WIFI.md`](docs/INSTALL-WIFI.md)。

> 若安装时报 `invalid signature`，请检查 Luma3DS 设置里的签名补丁（`Enable game patching` 等）是否开启。
> 若 HOME 图标仍是黑的：删除 HOME 里**所有**旧的「轻书架」条目后重启 HOME，再装一次本 CIA。

## 🎮 操作速查

| 场景 | 按键 / 触摸 |
|---|---|
| **分类列表** | ←→↑↓ 选择；A / 触摸 进入；X 重新扫描；START 菜单；SELECT 退出程序 |
| **书架** | ←→↑↓ 选书；A / 触摸「开始阅读」打开；**B 返回分类**；X 重新扫描；START 菜单；SELECT 退出 |
| **START 菜单（8 项）** | 分类方式（自动/文件夹）/ 继续上次阅读 / 重新扫描 / WiFi 传书（扫码）/ MP3 同步模式：开·关 / 关于 / 退出程序 / 关闭菜单 |
| **阅读正文** | A / → / ↓ 下一页；B / ← / ↑ 上一页；下屏左右滑动翻页；点按左/右 1/3 翻页；长按连续翻页 |
| **旋转** | L 向右转 90°；R 向左转 90°（竖屏重排、位置保持）；START / L+R 菜单「屏幕方向复位」 |
| **阅读菜单** | L+R 或 START：目录 / 字号 12–20px / 屏幕方向复位 / MP3 同步开·关 / 返回书架 |
| **章节** | X 下一章；Y 上一章 |
| **书签** | SELECT 进入划线模式：下屏触摸划选；或 ↑↓ 选行、A=起点、B=终点；返回书架走菜单 |
| **WiFi 传书** | 手机/电脑打开上屏二维码 URL（同一 WiFi）：上传书/MP3，或下载 SD 卡书籍；B 返回书架 |
| **MP3 播放器（下屏）** | 触摸：上一首 / 播放暂停 / 下一首 / 进度条拖动 seek / 右上角「列表」；播放列表内 ↑↓ 或滑动滚动、点行播放、B 关闭 |

## 📁 SD 卡目录与分类

```
sdmc:/books/               ← 主书库（自动递归发现分类）
  ├─ Reader/               ← 直接放有书的文件夹 = 一个分类
  │    ├─ 散书.epub
  │    └─ 魔女之旅/        ← 另一分类（含书的子文件夹）
  │         ├─ 魔女之旅 - 01.epub …
  ├─ 医学教材/             ← 分类
  └─ 散书.epub             ← 书库根目录的书归入「books（根目录）」
sdmc:/novels/  sdmc:/小说/  sdmc:/3ds/Reader/books/   ← 备用书库目录
sdmc:/music/               ← MP3 歌曲（v1.8 还扫 /mp3、/3ds/Reader/music、/books/传书、SD 根一层）
sdmc:/books/传书/          ← WiFi 传书上传的电子书默认落这里（自动刷新）
sdmc:/3ds/Reader/          ← 程序自动创建：进度/书签/设置/封面缓存/日志
```

- **自动分类（默认）**：启动只扫文件名，按书名识别系列（`01 / 第2卷 / 第二十四卷 / （4）/ - 03 / 番外` 等写法）生成虚拟文件夹，进入后按卷号自然排序，「其它单本」收落单的书，「全部书籍」列全部；30 本书启动约 1–2 秒。
- **文件夹分类（可选）**：凡是直接放有书的文件夹自动成为一个分类（最多向下找 4 层，以相对路径区分）。
- **书签分类**：主列表里的「书签（N 条）」，按书名分组显示摘录 + 页码，A 跳转、X 删除。

**支持格式**

| 格式 | 说明 |
|---|---|
| `.epub` | 轻小说首选：封面、目录、正文、插图 |
| `.txt` | UTF-8 / UTF-16 / GBK(GB18030)，章节识别 |
| `.mobi` / `.prc` / `.azw` | 无 DRM 的 MOBI6（PalmDOC/无压缩）；v1.8 修复真实 MOBI6+KF8 双格式书籍 |
| `.cbz` / `.zip` | 内含 jpg/png 的压缩包（漫画/图集） |
| 图片文件夹 | 含 ≥3 张 jpg/png 的文件夹作为一册 |

## ⚠️ 已知限制

- **字体**：内置 GB2312（6763 汉字）+ 假名 + ASCII + 标点，共 7793 字；生僻字/繁体/扩展汉字显示为方框（封面/插图不受影响）。
- **EPUB 排版**：不支持内嵌 CSS 精细排版（字体、缩进、竖排、分栏），按纯文本流 + 插图页渲染；ruby 保留正文、忽略注音。
- **图片**：等比缩放适配屏幕；暂不支持缩放与双页对开。
- **TXT 上限**：24MB。
- **MOBI**：仅无 DRM 的 MOBI6 文本流（PalmDOC 或无压缩）+ UTF-8/CP1252；HUFF/CDIC、KF8/AZW3-only、DRM 会给出中文提示（用 Calibre 转 EPUB 即可）；不解析 CSS/NCX，章节取自 `<h1>`–`<h6>`。
- **WiFi 传书**：HTTP 明文、仅限同一局域网；单文件上限 200MB；不支持断点续传/chunked；下载列表最多 200 条；3DS 在传书界面时不能同时阅读。
- **MP3**：曲名取文件名（不读 ID3）；最多 64 首；seek 对 CBR 精度约 1 个 MPEG 帧（VBR ±0.4%–数秒）；播放时固定横屏；退出书本即停止。
- **真机性能（Old 3DS）**：插图解码约 0.4–2.6 s、封面生成约 0.1–3.1 s（模拟器更快）；开机动画到书架约 6–9 秒。
- **HOME 图标**：图标缓存按去掉版本号的 TitleId 命中；v1.8 用新 TitleId `0x000400000E0B2000`，装前删旧条目可避免黑图标残留。
- 仅用于阅读**自有版权**的电子书；测试样书由脚本生成，不随仓库分发。

## 🔧 构建（开发者）

开发环境：devkitPro（devkitARM、libctru 2.7.x、citro3d、citro2d、tex3ds、smdhtool）、`makerom`、`ctrtool`、Python 3（构建脚本为纯 Python，不需要 make/bash）。

```bash
# 1) 编译：输出 bookshelf.elf / .3dsx / .smdh / .map
python build.py --devkitpro C:\devkitPro --src . --target bookshelf --jobs 8 \
    --title "BookShelf 3DS" --desc "E-book reader for old Nintendo 3DS" --author "deepseek"

# 2) 用官方 smdhtool 的图标数据 + 多语言标题生成最终 SMDH（build.py 已在根目录生成 bookshelf.smdh）
python tools/make_smdh_from_tool.py

# 3) 打包 CIA 并做结构校验
python package.py --elf bookshelf.elf --smdh build-assets/bookshelf.smdh \
    --romfs romfs --rsf app.rsf --banner build-assets/banner.bnr \
    --out dist/BookShelf-3DS.cia \
    --makerom %DEVKITPRO%\tools\bin\makerom.exe --ctrtool %DEVKITPRO%\tools\bin\ctrtool.exe
```

- `app.rsf`：`UniqueId 0xE0B20` + `Version 0` → TitleId `0x000400000E0B2000`；替换图书/字体/素材需要改 `gfx/` 后重新用 `tex3ds` 生成 `romfs/gfx/*.t3x`（`build.py` 会自动调用，源为 `gfx/*.t3s`）。
- 开机动画/图标/横幅素材可用 `tools/make_boot_art.py`、`tools/make_chibi_art.py`、`tools/make_banner.py` 重新生成（开机动画默认从本机 DSH 壁纸视频抽帧，可用环境变量覆盖；已有成品在 `gfx/` 与 `build-assets/`）。
- 扫描动画素材生成（ComfyUI 管线）见 [`assets/comfy/v18/README.md`](assets/comfy/v18/README.md) 与 `tools/comfy_v18/`。
- 说明文档见 [`BUILD.md`](BUILD.md)、[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)、[`docs/FORMATS.md`](docs/FORMATS.md)、[`docs/MP3-MODE.md`](docs/MP3-MODE.md)、[`docs/WIFI-TRANSFER.md`](docs/WIFI-TRANSFER.md)。

## 🧪 自动验收

`tests/run_v18.py` 为 v1.8.0 模拟器自动验收脚本（Azahar RPC 驱动 + 截图 + 日志断言）：

- **171 / 171 项通过（required 失败 0）**，覆盖 assets（36）/ boot（21）/ menu（31）/ reader（9）/ mobi（13）/ mobi_real（8）/ wifi（28）/ crash（17）/ exit（4）/ global（4）。
- 关键断言：SMDH 图标与官方 smdhtool 逐字节一致；8 帧像素动画跟随进度条；真实 MOBI（1.45MB MOBI6+KF8）打开 527 页；WiFi 上传真实 MOBI 回读 SHA-256 一致；MP3 扫描覆盖 + WiFi 音频分流；下屏播放列表打开/点选/切歌/关闭；崩溃路径 2 轮无 UAF；干净退出；FPS 中位约 22。
- 报告与证据：[`tests/REPORT-V18.md`](tests/REPORT-V18.md)、[`tests/summary-v18.json`](tests/summary-v18.json)、截图 `screenshots/`。
- 运行需要本机已配置 Azahar 模拟器与 RPC 端口（见 `tests/harness.py` 顶部常量）/ devkitPro；路径请按本机环境修改。

## 🗂️ 项目结构

```
BookShelf-3DS/
├─ source/ include/        应用源码（C，libctru/citro2d/citro3d）
│                          app / ui_shelf / ui_reader / reader_view / render / textdraw /
│                          doc_epub / doc_txt / doc_mobi / doc_img / zipwrap / img_decode /
│                          scan / thumb / bookmark / prefs / chibi / boot_intro / qr /
│                          wifi_transfer / mp3_player (+ dr_mp3.h)
├─ gfx/ romfs/             位图字体图集、GBK 码表、chibi 图集、开机动画、POT 纹理
├─ build-assets/           icon / banner / 多语言 SMDH（smdh + bnr + 源图）
├─ tools/                  素材生成（make_*）、字体烘焙、测试书生成（make_testdata / make_mobi_testdata）、
│                          WiFi 安装服务（serve_install.py）、FTPD 部署（ftp_3ds.py）、
│                          ComfyUI 像素动画管线（comfy_v18/）
├─ assets/comfy/v18/       像素风奔跑小人素材：ComfyUI 原始 sheet、workflow JSON、调色板、预览、对比
├─ docs/                   安装（INSTALL.md）、架构、格式、字体、MP3、WiFi 传输、快速测试
├─ tests/                  自动验收脚本 run_v18.py / harness.py、REPORT-V18.md、summary
├─ screenshots/            README 与验收截图（27 张 + 联系表 + 奔跑 GIF）
├─ build.py package.py app.rsf  构建 / CIA 打包 / TitleId 配置
├─ icon.png BUILD.md 启动安装服务.bat
└─ CHANGELOG.md
```

## 🎨 扫描动画：ComfyUI 像素风管线

v1.8 的奔跑小人是「AI 设计参考 + 原生像素定稿」的混合方案，全部素材与工作流都在仓库里可复现：

1. **ComfyUI 本地生成**（Animagine XL 4.0 + IPAdapter 角色参考 + ControlNet Union OpenPose）：
   由 `tools/comfy_v18/make_pose_sheet.py` 程序化绘制 8 帧 COCO-18 跑姿骨架 → 生成 4×2 分镜 sheet
   （`workflow/*.json`、`raw/*.png` 全部保留，5 次采样）。
2. **后处理**：`postprocess_v18.py` 完成切格、去背、20 色语义映射、2×2 多数表决降采样、描边与整数放大。
3. **定稿**：一次性 AI 图在 64×58 原生尺寸下五官/头饰会糊，最终 10 帧由 `author_v18.py`
   在原生 64×58 网格上按同一 20 色调色板确定性绘制（AI 出图作角色/配色/姿态参考），保证 3DS 小屏可辨认、
   8 帧无缝循环、像素网格精确、每帧脚底贴底行。取舍与对比见 `assets/comfy/v18/README.md`。

**诚实说明**：交付帧不是 AI 直出像素图，而是上述混合方案；`assets/comfy/v18/` 中保留了 AI 原始输出、
纯 AI 像素化对比（`ai_pixelated/`）与 v2 跑姿候选，供你自行评估或继续调参。

## 📜 版本历史

完整记录见 [`CHANGELOG.md`](CHANGELOG.md)。最近几个版本：

- **v1.8.0**（2026-11-09）：ComfyUI 像素风扫描动画；新 TitleId `0x000400000E0B2000` + 官方 smdhtool SMDH；真实 MOBI（MOBI6+KF8 / PalmDOC 尾部数据）修复；MP3 扫描目录扩展 + WiFi 音频自动分流 `/music`；下屏播放列表；验收 171/171。
- **v1.7.1**：MOBI 新格式；HOME 图标缓存修复（UniqueId 改号）；WiFi 传书多连接 + 诊断；MP3 拖动 seek；修复返回书架 data abort。
- **v1.7**：DSH 壁纸开机动画；WiFi 扫码传书；MP3 同步阅读；图标/横幅更新。
- **v1.6**：浅色书房界面；像素女仆扫描动画。
- **v1.5**：书签（划线模式）；进度持久化修复；L/R 旋转方向调整。
- **v1.4**：自动系列分类 + 继续上次阅读。
- **v1.3 / v1.2 / v1.1 / v1.0**：文件夹分类、双屏连读、书架选书、EPUB/TXT/CBZ、竖屏旋转、进度记忆、CIA 安装等基础能力。

## 🙏 许可与致谢

- 本项目为个人爱好作品，**未声明开源许可证**（代码与素材版权归作者所有；仅用于学习交流与阅读自有版权电子书）。
  如需转载/二次分发二进制或素材，请先联系作者。
- 依赖与素材：
  - **libctru / citro2d / citro3d**、**libjpeg**、**libpng**、**minizip**、**zlib**（devkitPro，各自许可）
  - **dr_mp3**（dr_libs，Public Domain / MIT-0 单头文件 MP3 解码器）
  - 字体：**Noto Sans SC**（SIL Open Font License 1.1），图集为离线烘焙位图，不随附字体文件
  - 开机动画壁纸来自本机 DeepSeek Harness 主题视频（`deepseek-cyberpunk-intro.mp4`）离线抽帧合成
  - 角色「蓝发女仆」造型基于作者提供的三视图参考图；Q 版像素帧与图标/横幅由项目脚本绘制
  - 图形生成：本地 ComfyUI + **Animagine XL 4.0**、**IPAdapter**、**ControlNet Union**（模型各自许可）；
    二维码编码器为项目内自实现（已与 Python `qrcode` 逐位校验）
  - MOBI 解析（PalmDOC LZ77 / EXTH / HTML 清理）为项目内自实现，无外部库
- 特别感谢所有在真机测试中反馈日志与截图的朋友。

---

<sub>BookShelf 3DS · v1.8.0 · 为老 3DS 而生 📖</sub>
