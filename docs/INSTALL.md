# 轻书架 · BookShelf 3DS v1.8.0 — 安装与使用说明

面向老款 Nintendo 3DS（原装小 3DS / 3DS LL / 2DS，兼容 New 3DS）的电子书阅读器。
2026-11-09 22:14 交付构建；模拟器验收 **171/171** 项通过（PASS，详见 `tests/REPORT-V18.md`）。

## 一、v1.8.0 这次改了什么（真机反馈二轮修复）

1. **SD 卡扫描动画换成 ComfyUI 像素风奔跑小人**：原来手绘感的 Q 版小人 → 按三视图角色 + 参考图像素画风
   重新生成（有限调色板、深色描边、侧视跑步循环），跟随进度条从左到右奔跑，完成时摔倒/睡着；
   帧数与循环时长调优（流畅优先，老 3DS 也顺滑）。
2. **HOME 菜单下屏图标仍是黑的** → 本版再换全新程序 ID（UniqueId `0xE0B20`，TitleId `0x000400000E0B2000`），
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
| `dist/BookShelf-3DS.cia` | 3,269,568 B | `391db769be823f55…` | 可安装 CIA，TitleId `0x000400000E0B2000`，UniqueId `0xE0B20` |
| `dist/BookShelf-3DS.3dsx` | 3,424,272 B | `456748b667160acb…` | Homebrew Launcher 用 3DSX（无 HOME 图标） |
| `build-assets/bookshelf.smdh` | 14,016 B | `077b0a36c84beb29…` | 官方 smdhtool 图标 + 多语言标题（JP 本棚 / ZH 轻书架 / EN BookShelf） |
| `build-assets/banner.bnr` | 73,220 B | `0fa1a495a780bc61…` | HOME 横幅 |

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
   本版使用全新 TitleId `0x000400000E0B2000`，会是一个全新的图标缓存条目。
4. 回主菜单启动；上屏显示横幅（蓝发小人），下屏图标为小人正脸。

### 方法 C：3DSX（Homebrew Launcher，无需安装）
新版 3DSX 在 SD 卡 `/3ds/BookShelf-3DS.3dsx`：打开 Homebrew Launcher → 运行 `BookShelf-3DS`。
功能与 CIA 版相同，但 **HOME 图标不会变**（只有 CIA 安装才有图标/横幅）。

## 三、确认跑的是 v1.8.0
- 开机：DeepSeek 壁纸睁眼（上屏）+ 海报（下屏）→ **像素风小人跟随进度条奔跑** → 摔倒/睡着 → 书架；
- 书架左上角显示「轻书架 v1.8.0」；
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
*构建 v1.8.0 · CIA 3,269,568 B · 3DSX 3,424,272 B · RomFS 2,555,904 B · ExeFS 679,424 B · 缓存与临时文件全部在 F/G 盘生成，不占用 C 盘。*
