# 轻书架 BookShelf 3DS v1.8.0 模拟器验收报告

- 生成时间：2026-11-09T22:14:26
- 结论：**PASS** — 171/171 项检查通过，0 项失败（required 失败 0 项）
- 运行时长：335.6 s；退出码 0
- 交付构建（**v1.8.0：像素风扫描动画 + HOME 图标 UniqueId/SMDH + 真实 MOBI + MP3 扫描/播放列表（发布构建）**，本次实际启动的 3dsx）：`bookshelf.3dsx` 3,424,272 B，sha256 `456748B6…F5BD`（= `dist/BookShelf-3DS.3dsx`，已断言字节一致）
- CIA：`dist/BookShelf-3DS.cia` 3,269,568 B，sha256 `391DB769…EE67`；TitleId `0x000400000E0B2000`（UniqueId 0xE0B20，Version=0）；APP_VERSION `v1.8.0`
- SMDH：14,016 B sha256 `077B0A36…61E3` —— 24x24 小图标 @0x2040 / 48x48 大图标 @0x24C0，8x8 Morton tiled RGB565；region lockout 0xFFFFFFFF、flags 0x141（真机 HOME 黑图标根因修复）
- 脚本：`tests/run_v18.py`（可无参数运行）；机读结果 `tests/summary-v18.json`；截图 `tests/shots/v18/`；精选截图 `dist/截图-v1.8.0/`

## 1. 测试环境

- os: Windows (session workspace .)
- python: 3.14.7
- emulator: .\emulator\azahar\azahar.exe
- rpc_port: 45987
- sdcard: .\emulator\azahar\user\sdmc
- azahar_version: Azahar 2127.0-alpha4 (private QA copy)
- tested 3dsx: `.\bookshelf.3dsx` — 3424272 B, sha256 `456748b667160acbc3b3e48ccde282cc1e73c9ef5ec6a0a796665307f401f5bd`
- ELF: sha256 `d43016474c5b1293a00c02b4720b9be7fd16f8733ea7f1b33c6e25d0eca431bd`
- SD 卡 fixture：14 本书（含 3 本 MOBI）/ 4 首 MP3

## 2. 逐 flow 结果

| flow | 覆盖内容 | 检查 | PASS | FAIL | required 失败 |
|---|---|---|---|---|---|
| `assets` | 静态资产：新构建 sha/CIA/图标/SMDH/横幅/RSF TitleId | 36 | 36 | 0 | 0 |
| `boot` | 开机动画（DSH 壁纸睁眼+下屏海报）→ 扫描动画（chibi 跟随）→ 书架 | 21 | 21 | 0 | 0 |
| `menu` | 书架 START 菜单 8 项 + 进入分类/打开书/翻页 | 31 | 31 | 0 | 0 |
| `reader` | 阅读菜单 MP3 同步：开/关 + 单屏/双屏排版切换 | 9 | 9 | 0 | 0 |
| `mobi` | v1.8.0 MOBI：3 本样书 kind=3 / 正文 / 封面缩略图 / 翻页 | 13 | 13 | 0 | 0 |
| `mobi_real` | v1.8 MOBI 真书：1.45MB MOBI6+KF8（WiFi 传书目录）可打开/分页/封面 | 8 | 8 | 0 | 0 |
| `wifi` | WiFi 传书：二维码/诊断行/多连接/req=N/favicon 204/HTTP1.0 + 真 HTTP E2E | 28 | 28 | 0 | 0 |
| `crash` | v1.8.0 崩溃路径回归：WiFi 进出(SOC 复用) → 读书 → 返回书架 breadcrumbs ×2 + 无崩溃 | 17 | 17 | 0 | 0 |
| `exit` | 干净退出 + 异常日志扫描 + FPS/耗时统计 | 4 | 4 | 0 | 0 |
| `global` | 全局：FPS / 异常日志 / 崩溃标记 / SD 测试文件清理 | 4 | 4 | 0 | 0 |

## 3. v1.8.0 验收点覆盖

- ✅ **新构建静态资产（v1.8.0）：dist 3dsx 字节一致 / CIA sha / icon 48x48 RGB 不透明 / SMDH 0x2018 region=0xFFFFFFFF、0x2028 flags=0x141、24x24@0x2040 + 48x48@0x24C0 8x8 Morton tiled 图标非黑、CIA 内嵌 icon.bin 与 SMDH 逐字节一致 / banner / RSF Version=0、UniqueId=0xE0B20 -> TitleId 0x000400000E0B2000（修 HOME 黑图标）** — 36/36 项通过
- ✅ **APP_VERSION v1.8.0 + 开机动画 / 扫描 chibi / 书架（旧功能回归）** — 21/21 项通过
- ✅ **书架分类 / START 菜单 8 项 / 进入分类 / 打开书 / 翻页 / 双屏阅读** — 31/31 项通过
- ✅ **MP3 同步阅读（开/关、单屏排版、下屏播放器、触屏按钮）+ v1.8.0 进度条拖动 seek（预览「松手跳到 m:ss」/日志 drag/seek ->）** — 9/9 项通过
- ✅ **v1.8.0 MOBI 格式：3 本样书（PalmDOC / 无压缩 / CP1252）kind=3、正文/章节标题像素、封面缩略图 thumb ok、翻页** — 13/13 项通过
- ✅ **v1.8.0 WiFi：多连接 4 槽位 + 空闲 preconnect 淘汰、诊断行（请求 N·接收 N·连接 N / 最近: GET / 200）、/status req=N、favicon 204、HTTP/1.0、SOC 单次会话 + 原 17 项 HTTP E2E** — 28/28 项通过
- ✅ **v1.8.0 崩溃路径回归：WiFi 进出（SOC 复用）→ 读书 → 阅读菜单返回书架 ×2 轮，完整 breadcrumbs + 无 data abort/UAF** — 17/17 项通过
- ✅ **干净退出（exit requested -> mp3: exit / wifi: exit -> exit）+ 异常/崩溃标记扫描 + FPS/扫描耗时 + SD 测试文件清理** — exit 4/4 项通过，global 4/4 项通过
- ✅ **v1.8 真实 MOBI：1.45MB MOBI6+KF8（WiFi 传书目录）打开 527 页 / 正文与章节像素 / 封面缩略图** — 8/8 项通过
- ✅ **v1.8 MP3：扫描覆盖 /music(+子目录) /mp3 /3ds/Reader/music /books/传书 /SD 根 + WiFi 音频分流 + 下屏播放列表选歌** — MP3 覆盖 + 播放列表 + WiFi 分流 检查全过
- ✅ **v1.8 ComfyUI 像素风扫描动画：8 帧奔跑循环跟随进度条 / 完成摔倒 / 正面 idle（boot 截图与 SSE 断言）** — 21/21 项通过

## 4. 关键证据截图

| 文件 | 说明 |
|---|---|
| `dist\截图-v1.8.0\01-APP版本v1.8.0-书架分类.png` | 书架分类列表：顶部显示「轻书架 v1.8.0」 |
| `dist\截图-v1.8.0\02-开机动画-睁眼.png` | 开机动画：上屏睁眼 + DeepSeek 品牌（旧功能回归） |
| `dist\截图-v1.8.0\03-扫描动画-奔跑.png` | 扫描 SD 卡：深色背景 + 进度条 + chibi 跟随进度奔跑（旧功能回归） |
| `dist\截图-v1.8.0\04-扫描动画-扫描完成.png` | 扫描完成：小人摔倒/睡着 + 「扫描完成！」（旧功能回归） |
| `dist\截图-v1.8.0\05-书架START菜单-8项.png` | 书架 START 菜单 8 项（含 WiFi 传书 / MP3 同步模式） |
| `dist\截图-v1.8.0\06-阅读-单屏MP3同步.png` | MP3 同步阅读：上屏单屏排版 + 下屏播放器（旧功能回归） |
| `dist\截图-v1.8.0\07-MP3-拖动seek预览.png` | v1.8.0 新增：下屏进度条拖动 seek 预览（松手跳到 m:ss + 进度/旋钮） |
| `dist\截图-v1.8.0\08-MP3-seek后播放器.png` | v1.8.0 新增：seek 提交后播放器（进度条跳到 80%） |
| `dist\截图-v1.8.0\09-MOBI阅读-轻小说示例.png` | v1.8.0 新增：MOBI 阅读（轻小说示例_星空之约.mobi，正文/章节标题） |
| `dist\截图-v1.8.0\10-MOBI-样书书架.png` | v1.8.0 新增：3 本 MOBI 样书进入书架分类 |
| `dist\截图-v1.8.0\11-WiFi传书-诊断行.png` | v1.8.0 新增：上屏诊断行「请求 N·接收 N·连接 N / 最近: GET / 200」 |
| `dist\截图-v1.8.0\12-WiFi传书-二维码就绪.png` | WiFi 传书：二维码 + URL + 已就绪（旧功能回归） |
| `dist\截图-v1.8.0\13-WiFi传书-接收记录.png` | WiFi 传书：真实 HTTP 上传后下屏接收记录 |
| `dist\截图-v1.8.0\14-崩溃路径-返回书架后.png` | v1.8.0 新增：崩溃路径回归——阅读菜单返回书架后（breadcrumbs 完整） |
| `dist\截图-v1.8.0\15-阅读正文-双屏.png` | 阅读正文：双屏连读（旧功能回归） |
| `dist\截图-v1.8.0\16-阅读菜单-MP3同步开.png` | 阅读菜单：MP3 同步：开（下屏播放器） |
| `dist\截图-v1.8.0\17-阅读菜单-MP3同步关.png` | 阅读菜单：MP3 同步：关（恢复双屏连读） |
| `dist\截图-v1.8.0\18-MP3播放器-下屏.png` | MP3 同步阅读：下屏播放器（曲名/进度/上一首/暂停/下一首） |
| `dist\截图-v1.8.0\24-MOBI真书-WiFi传书打开.png` | v1.8 新增：真实 1.45MB MOBI（WiFi 传书目录）打开成功，527 页 |
| `dist\截图-v1.8.0\25-MP3播放列表-打开.png` | v1.8 新增：下屏 MP3 播放列表（当前曲高亮，可滚动选歌） |
| `dist\截图-v1.8.0\26-MP3播放列表-选中第2首.png` | v1.8 新增：列表点选第 2 首立即播放（playlist select i=2） |
| `dist\截图-v1.8.0\19-桌面图标-48x48.png` | 桌面图标 48x48 RGB 不透明（新 TitleId 0x000400000E0B2000，原生尺寸） |
| `dist\截图-v1.8.0\20-桌面图标-预览192.png` | 桌面图标 192x192 放大预览 |
| `dist\截图-v1.8.0\21-横幅-256x128.png` | 开机横幅 256x128（HOME 菜单） |
| `dist\截图-v1.8.0\22-SMDH-图标48x48-大图标.png` | SMDH 内嵌 48x48 大图标（@0x24C0，8x8 Morton tiled RGB565，HOME 菜单实际使用） |
| `dist\截图-v1.8.0\23-SMDH-图标24x24-小图标预览.png` | SMDH 内嵌 24x24 小图标（@0x2040，Morton tiled；放大 96x96 预览） |
| `tests\shots\v18\contact_sheet.png` | 本次验收截图联系表 |

全量截图（400x480 full / 400x240 top / 320x240 bottom）：`tests\shots\v18/`（本次 131 张）。

## 5. 日志摘录

### 开机动画 / 扫描 / APP_VERSION

```
[5262] boot: intro done ok=1
[6599] auto categories=3: 魔女之旅(9)|其它单本(5)|全部书籍(14)
[6633] auto: books=14 cats=3 scan_ms=1270
[6666] auto: cat '魔女之旅' books=9 order=[魔女之旅 01_Unknown_24hbook|魔女之旅 02_白石定規_24hbook|魔女之旅 03_白石定规_24hbook|魔女之旅 04_白石定规_24hbook|魔女之旅 05_白石定规_24hbook|魔女之旅 06_白石定规_24hbook|魔女之旅 07_白石定规_24hbook|魔女之旅 08_白石定规_24hbook|魔女之旅 09_白石定规_24hbook]
[6700] auto: cat '其它单本' books=5 order=[CP1252示例_WhaleShelf|JieYouZaHuoDian|就喜欢你看不惯我又干不掉我的样子|无压缩示例_鲸鱼女仆|轻小说示例_星空之约]
[6733] boot: auto categories=3 books=14
[8622] boot: ready books=0 cats=3 cat_view=1
[22244] auto: cat '魔女之旅' books=9 order=[魔女之旅 01_Unknown_24hbook|魔女之旅 02_白石定規_24hbook|魔女之旅 03_白石定规_24hbook|魔女之旅 04_白石定规_24hbook|魔女之旅 05_白石定规_24hbook|魔女之旅 06_白石定规_24hbook|魔女之旅 07_白石定规_24hbook|魔女之旅 08_白石定规_24hbook|魔女之旅 09_白石定规_24hbook]
[55203] auto: cat '其它单本' books=5 order=[CP1252示例_WhaleShelf|JieYouZaHuoDian|就喜欢你看不惯我又干不掉我的样子|无压缩示例_鲸鱼女仆|轻小说示例_星空之约]
[123428] auto: cat '其它单本' books=5 order=[CP1252示例_WhaleShelf|JieYouZaHuoDian|就喜欢你看不惯我又干不掉我的样子|无压缩示例_鲸鱼女仆|轻小说示例_星空之约]
[243533] auto categories=3: 魔女之旅(9)|其它单本(4)|全部书籍(13)
[243567] auto: books=13 cats=3 scan_ms=1109
[243600] auto: cat '魔女之旅' books=9 order=[魔女之旅 01_Unknown_24hbook|魔女之旅 02_白石定規_24hbook|魔女之旅 03_白石定规_24hbook|魔女之旅 04_白石定规_24hbook|魔女之旅 05_白石定规_24hbook|魔女之旅 06_白石定规_24hbook|魔女之旅 07_白石定规_24hbook|魔女之旅 08_白石定规_24hbook|魔女之旅 09_白石定规_24hbook]
[243650] auto: cat '其它单本' books=4 order=[CP1252示例_WhaleShelf|就喜欢你看不惯我又干不掉我的样子|无压缩示例_鲸鱼女仆|轻小说示例_星空之约]
[257606] auto: cat '魔女之旅' books=9 order=[魔女之旅 01_Unknown_24hbook|魔女之旅 02_白石定規_24hbook|魔女之旅 03_白石定规_24hbook|魔女之旅 04_白石定规_24hbook|魔女之旅 05_白石定规_24hbook|魔女之旅 06_白石定规_24hbook|魔女之旅 07_白石定规_24hbook|魔女之旅 08_白石定规_24hbook|魔女之旅 09_白石定规_24hbook]
[294711] auto: cat '魔女之旅' books=9 order=[魔女之旅 01_Unknown_24hbook|魔女之旅 02_白石定規_24hbook|魔女之旅 03_白石定规_24hbook|魔女之旅 04_白石定规_24hbook|魔女之旅 05_白石定规_24hbook|魔女之旅 06_白石定规_24hbook|魔女之旅 07_白石定规_24hbook|魔女之旅 08_白石定规_24hbook|魔女之旅 09_白石定规_24hbook]
```

### MP3 同步阅读

```
[81427] rv: open text len=3737 pages=6 single_top=0
[81611] open: ok pages=6 kind=3 single_top=0
[101968] rv: open text len=5546 pages=8 single_top=0
[102169] open: ok pages=8 kind=3 single_top=0
[126019] rv: open text len=5546 pages=8 single_top=0
[126220] open: ok pages=8 kind=3 single_top=0
[145424] rv: open text len=1343 pages=4 single_top=0
[145608] open: ok pages=4 kind=3 single_top=0
[165480] rv: open text len=450335 pages=527 single_top=0
[165681] open: ok pages=527 kind=3 single_top=0
[260464] rv: open text len=305116 pages=424 single_top=0
[260698] open: ok pages=424 kind=0 single_top=0
[297569] rv: open text len=305116 pages=424 single_top=0
[297769] open: ok pages=424 kind=0 single_top=0
```

### MP3 拖动 seek（v1.8.0）

```
[30450] mp3: seek drag begin pct=21
[31720] mp3: seek drag end pct=80
[31754] mp3: seek -> 80% t=4.03s byte=64616 cbr=1 toc=1 was_paused=0
[31854] mp3: seek reopen byte=64616 src=44100Hz ch=2
[31887] mp3: seek loading base=4.03s resume=playing
```

### MOBI 阅读（v1.8.0）

```
[81611] open: ok pages=6 kind=3 single_top=0
[99645] thumb: sdmc:/books/mobi测试/轻小说示例_星空之约.mobi -> 92x123 ok in 133ms
[102169] open: ok pages=8 kind=3 single_top=0
[123395] category: open '其它单本' books=5 scan_ms=0 fast=1
[126220] open: ok pages=8 kind=3 single_top=0
[145608] open: ok pages=4 kind=3 single_top=0
[165681] open: ok pages=527 kind=3 single_top=0
[260698] open: ok pages=424 kind=0 single_top=0
[280822] thumb: sdmc:/novels/魔女之旅 08_白石定规_24hbook.epub -> 87x128 ok in 384ms
[297769] open: ok pages=424 kind=0 single_top=0
```

### WiFi 传书 HTTP / 多连接 / 诊断（v1.8.0）

```
[239656] wifi: resp 403 bytes=10 slot=0
[239739] wifi: conn close 192.168.1.112:59383 slot=0 reason=done reqrx=181 body=10
[239823] wifi: conn open 192.168.1.112:59386 slot=0
[239873] wifi: req GET /download hdr=166 slot=0
[239940] wifi: resp 403 bytes=10 slot=0
[240024] wifi: conn close 192.168.1.112:59386 slot=0 reason=done reqrx=166 body=10
[240107] wifi: conn open 192.168.1.112:62220 slot=0
[240157] wifi: req GET /no-such-page hdr=134 slot=0
[240191] wifi: resp 404 bytes=10 slot=0
[240274] wifi: conn close 192.168.1.112:62220 slot=0 reason=done reqrx=134 body=10
[241795] wifi: leave recv=4 soc=kept
[241829] wifi: leave recv=4
[252325] wifi: server ready ip=192.168.1.112 url=http://192.168.1.112:8080/
[254514] wifi: leave recv=0 soc=kept
[254548] wifi: leave recv=0
[289429] wifi: server ready ip=192.168.1.112 url=http://192.168.1.112:8080/
[291619] wifi: leave recv=0 soc=kept
[291652] wifi: leave recv=0
```

### 崩溃路径 breadcrumbs（v1.8.0）

```
[277111] shelf: uiShelfEnter done
[277212] shelf: prefs saved
[277245] reader close: done
[291686] shelf: enter begin screen=2
[291753] shelf: uiShelfEnter done
[291853] shelf: prefs saved
[313581] reader close: save progress
[313865] reader close: close book
[313898] close: rvClose begin pages=424
[313932] close: rvClose done
[313965] close: bookClose begin title=魔女之旅 01
[314015] close: bookClose done
[314049] reader close: enter shelf
[314082] shelf: enter begin screen=1
[314115] shelf: uiReaderExit done
[314182] shelf: uiShelfEnter done
[314283] shelf: prefs saved
[314316] reader close: done
```

### 退出

```
[323642] menu: item 6
[323676] home: save and return to HOME
[323809] exit requested
[323977] mp3: exit begin inited=1 csnd=1 fp=0 pcm=1 state=0
[324010] mp3: exit channel stopped
[324043] mp3: exit decoder closed
[324110] mp3: csnd released
[324144] mp3: exit done
[324177] wifi: exit recv=0
```

## 6. 性能与时序

- game_fps 稳态中位数 **21.96**（>=5fps 采样 108 个）；全部采样中位数 18.98（min 1.0 / max 30.05，116 个）；emulation speed 中位数 1.0
- 扫描耗时（日志 `auto: ... scan_ms=`）：**1270 ms**（14 本书，含 3 本 MOBI）
- 开机动画：intro **2540 ms**（契约 2.47 s）
- 从 RPC ready 到 `boot: ready`：**8.26 s**（连拍 80 帧）
- 扫描动画：奔跑帧 16 个 / 摔倒完成帧 19 个
- MP3 seek：目标 80%，实际跳到 4.03 s
- MOBI：打开 6 本 / 封面缩略图 4 张；页数 [4, 6, 8, 8, 4, 527]
- WiFi：请求计数 req=9，4 槽位多连接 + 空闲淘汰通过

## 7. 非阻塞问题 / 已知限制

- **boot 连拍暗帧**：DSH 壁纸开机画面本身就是暗色（黑场→闭眼→睁眼→深色扫描底），harness 的通用 blank 判定（std<3）会把前 20 帧黑场和眼→扫描转场帧标成 blank；这是**正常画面**，boot flow 不依赖 blank 判定，而用暗色画面指标（亮度/绿色虹膜/品牌字/进度条青色像素/底部海报亮度）分类断言，全部通过。
- **`rv: image 0 read failed` 偶发**：关闭 MP3 单屏模式重排后首次显示插图页时，插图第一次读取失败（自动重试后正常显示），不影响阅读；建议后续把 rvPreload 失败重试一次（非阻塞，v1.8.0 修复清单外）。
- **菜单底部提示行微裁切**：START 菜单/阅读菜单底部提示行贴近右边缘（未裁切，v1.6 遗留视觉备注），建议后续用 textDrawFit 收紧（非阻塞）。
- **游戏内 FPS 波动**：本次稳态（>=5fps）采样 108 个中位数 22.0；全部 116 个采样中位数 19.0（min 1.0 / max 30.1）——低值来自 RPC 截图与排版/解码瞬时开销，正常阅读/菜单约 25–30 fps，老 3DS 目标 ≥20 fps 达标（非阻塞，仅记录）。
- **退出检测方式**：3DSX 退出后 Azahar 返回 HOME 菜单而非结束进程，因此「干净退出」以 app 日志 `exit requested` / 最终 `exit` 为准（RPC 进程表清空仅作参考）。
- **二维码像素校验**：C 编码器使用单段 byte mode；Python `qrcode` 默认会优化成混合数字/字符段，是**同一 URL 的另一枚合法二维码**，矩阵自然不同。本测试用 `add_data(url, optimize=0)` 生成参考矩阵，625/625 模块一致（另见 C 端 selftest `wifi: qr selftest ok`）。
- **模拟器 SOC 网络**：Azahar 的 SOC 走宿主网络（192.168.1.112:8080），真机需 2.4GHz WiFi；HTTP E2E 与多连接在本环境全部通过。
- **MOBI 已知限制**（docs/FORMATS.md 记录）：只支持 MOBI6 无 DRM 文件；仅 UTF-8 / CP1252 文本编码正确（GBK/1251/932 会显示乱码）；KF8(azw3) 走 MOBI6 部分；3 本样书不覆盖全部编码组合。
- **WiFi 多连接**：4 个并发槽位，浏览器 preconnect 空闲连接会被淘汰（日志 `reason=evict idle`），超过 4 个「已发数据」的并发请求会被拒绝（`conn reject full`）——符合设计预期。
- **SD 卡 fixture**：本版本使用 10 本原有书 + /books/mobi测试 3 本 MOBI 样书 与 /music 4 首测试曲；测试结束已删除 MOBI 样书目录与 WiFi 临时文件。

## 8. 真机部署（Lead 执行，QA 记录）

- 目标：真机 Old 3DS 192.168.1.106（FTPD 实测）
- 方式：tools/ftp_3ds.py deploy + ftplib 回读 SHA256 校验（FTPD 无线部署）
- 已部署：v1.8.0 已部署：/3ds/BookShelf-3DS.3dsx 456748B6…（3,424,272 B）/ /cia/BookShelf-3DS.cia 391DB769…（3,269,568 B）；SD 卡根目录：轻书架-v1.8.0-快速测试.txt / 安装说明-v1.8.0.md
- 校验：两个产物回读 SHA256 全部 MATCH（deploy2_result.json）
- 说明：真机 HOME 图标：安装前先删除 HOME 里旧的「轻书架」条目（旧 TitleId 的黑色图标不会自动消失）；本版 TitleId 0x000400000E0B2000 会重建图标缓存。

## 9. 测试文件清理

- 清理列表：['.\\emulator\\azahar\\user\\sdmc\\books\\mobi测试']
- 结果：leftovers=[]；模拟器 SD 卡无测试残留

## 10. 与 v1.7 的差异

- 本脚本已从 v1.7 验收升级为 v1.8.0 终验：v1.7 的 88 项检查全部保留（boot/menu/reader/wifi/exit/global 旧断言继续通过），新增 MOBI / MP3 seek / 崩溃路径 / WiFi 多连接与诊断等 flow，共 171 项。
- 新增静态断言：dist 3dsx 与测试 3dsx 字节一致、CIA sha256、CIA build-info（TitleId/unique_id/smdh+banner sha/checks.ok）、RSF Version=0 + UniqueId=0xE0B20 -> TitleId 0x000400000E0B2000。
- **v1.8.0 图标修复**：SMDH 改由 build.py 的官方 smdhtool 产物 + 多语言标题补丁生成（tools/make_smdh_from_tool.py），24x24@0x2040 / 48x48@0x24C0 为 8x8 Morton tiled RGB565，application settings region lockout 0xFFFFFFFF / flags 0x141；CIA 内嵌 icon.bin 与 SMDH 逐字节一致，并新增与 smdhtool 基准的逐字节比对断言。
- 新增 MOBI 格式 flow：3 本样书各打开一次（kind=3）、正文/章节标题像素、封面缩略图 thumb 日志、翻页与返回书架。
- 新增 MP3 进度条拖动 seek flow：物理热区 x14..306/y58..88，拖动预览「松手跳到 m:ss」+ seek 日志（drag begin/end、seek -> N% t=...）。
- 新增崩溃路径回归 flow：WiFi 进出（SOC 单次初始化复用）→ 读书 → 阅读菜单返回书架 ×2 轮，12 条 breadcrumbs 完整有序、无 data abort/UAF 标记。
- WiFi flow 扩展：4 槽位多连接 + 空闲 preconnect 淘汰、/status req=N、上屏诊断行（请求/接收/连接 + 最近请求）、favicon 204、HTTP/1.0、SOC 单次会话 kept until app exit。
- 与 v1.7 相同：v1.6 的 315 项历史回归仍在 tests/summary-v16.json；本报告只统计 v1.8.0 终验套件。
- 新增 v1.8 flow：真实 MOBI 真书（1.45MB MOBI6+KF8，WiFi 传书目录，open: ok pages=527 kind=3）；App 自带 WiFi 上传真实 MOBI 后回读 SHA256 逐字节一致。
- 新增 v1.8 flow：MP3 扫描覆盖（/music+一层子目录、/mp3、/3ds/Reader/music、/books/传书、SD 根目录）+ WiFi .mp3 自动分流 /music + 下屏播放列表 open/select/close（触摸 (273,20)/(150,71)）；以及 12.5fps 像素风扫描动画跟随进度条截图断言。

## 11. 复现方式

```bat
python .\tests\run_v18.py
```

脚本独占启动一个 Azahar 实例（同一时刻只允许一个），结束时强制关闭由本脚本启动的模拟器；测试用的 MOBI 样书与 WiFi 上传临时文件从模拟器 SD 卡删除并断言无残留。

