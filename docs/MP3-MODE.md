# MP3 同步阅读模式（v1.7 / v1.8）

> 模块：`source/mp3_player.c` + `include/mp3_player.h`（audio 负责）
> 解码器：`include/dr_mp3.h`（dr_mp3 v0.7.4，PUBLIC DOMAIN / MIT-0，从 duo3ds 工程原样拷贝）
> v1.8 新增：**扫描覆盖修复**（更多目录/子目录/中文名，日志目录清单）与
> **下屏播放列表选歌**（列表按钮 / SELECT 键，点行或 A 立即播放）。本文面向使用者，
> 末尾附排障、日志与集成说明。

## 1. 这是什么

打开「MP3 同步阅读」后，**上屏继续正常阅读小说**（切换为单屏排版，翻页不丢字），
**下屏变成 MP3 播放器**：曲名、进度条、时间、上一首 / 播放·暂停 / 下一首，
右上角还有 **「列表」按钮** 可随时打开播放列表选歌。
音乐在后台流式解码播放，翻页、换字体、换分类都不打断；一首放完自动播下一首。

## 2. 放歌目录（v1.8 已扩大扫描范围）

把 `.mp3` 文件放到 SD 卡以下**任意位置**即可（没有的目录会跳过）：

| 目录 | 扫描方式 | 说明 |
|---|---|---|
| `sdmc:/music` | 第一层 + **一层子目录** | 推荐；WiFi 传书上传的 MP3 也会落到这里 |
| `sdmc:/mp3` | 第一层 | 兼容老习惯 |
| `sdmc:/3ds/Reader/music` | 第一层 | 阅读器自己的目录 |
| `sdmc:/books/传书` | 第一层（按扩展名识别） | **v1.8 新增**：WiFi 传书原来的兜底目录，很多“主机可见但 App 里没有”的 MP3 就在这里 |
| SD 卡根目录 `sdmc:/` | 第一层 | **v1.8 新增**：直接拷到 SD 根下的 MP3 也能识别 |

规则：

- 只识别扩展名 `.mp3`，**大小写不敏感**（`.MP3`、`.Mp3` 都可以）。
- **中文文件名**正常识别（UTF-8，只用于显示；日志里过滤成 ASCII）。
- 最多 64 首（总量上限），按**文件名**排序（A→Z，忽略大小写）。想控制顺序就在文件名前加
  `01-`、`02-`。
- 只有 `/music` 会再进一层子目录（例如 `/music/周杰伦/xxx.mp3`）；不会无限递归，避免老 3DS 扫描变慢。
- 隐藏文件（以 `.` 开头）跳过；断点续传临时文件（`.part`）不会被误收。
- 文件在播放中不要删除/覆盖，否则可能出现一次播放错误（重新选歌即可）。

> 真机经验（v1.8 排查）：用户把 MP3 拖进 SD 卡后「主机（FTPD/电脑）能看到」，但阅读器里
> 没有 —— 实际文件落在 `/books/传书` 或 SD 根目录等旧版本不扫描的位置，而不是播放器坏了。
> v1.8 的空状态页会直接列出「已扫描目录」，日志会输出扫描目录数与候选曲目数，便于确认。

## 3. 开启 / 关闭

由标题界面或阅读界面的菜单控制（Lead 集成）：

- **书架 START 菜单** →「MP3 同步模式：开 / 关」
- **阅读菜单** →「MP3 同步：开 / 关」

开启条件：

- 有可见的曲目（`mp3HasTracks()`）才会显示下屏播放器；没有歌时下屏会显示
  「没有找到 MP3」并**列出已扫描目录**。
- 音频服务初始化失败（极少数模拟器环境）时下屏显示「音频不可用」卡片，
  阅读本身不受影响。

开启后：

- 上屏自动切换为**单屏排版**（`rvSetSingleTop(true)`），上屏显示完整一页，不再双屏连读；
- 下屏由播放器接管，**触摸优先给播放器**，其余按键照常翻页；
- 关闭后恢复双屏连读，下屏回到阅读内容（MP3 同步模式下 `SELECT` 被播放列表占用，
  书签划选在关闭 MP3 同步后仍是 `SELECT`）。

## 4. 下屏操作（触摸 / 按键）

```
┌────────────────────────────────────┐
│ MP3 播放器            2/4  ┌──────┐ │  ← 右上角「列表」按钮（触摸打开播放列表）
│ ───────────────────────────│ 列表 │ │
│ 01-Sine-440                └──────┘ │  ← 曲名（过长自动省略号，UTF-8 安全）
│                                    │
│ ▓▓▓▓▓▓▓▓▓▓▓░░░░░░░░░░░░░░░░░░░░░░  │  ← TH_ACCENT 进度条（可触摸拖动）
│ 0:12                        0:05   │  ← 当前时间 / 总时长
│                                    │
│  ┌────────┐ ┌────────┐ ┌────────┐  │
│  │ 上一首 │ │  暂停  │ │ 下一首 │  │
│  └────────┘ └────────┘ └────────┘  │
│                                    │
│   MP3 同步阅读 · 上屏继续阅读      │
│ ────────────────────────────────── │
└────────────────────────────────────┘
 触摸按钮播放/暂停 · 拖动进度条调节
 列表 / SELECT 选歌 · 关闭 MP3 同步恢复双屏连读
```

| 操作 | 效果 |
|---|---|
| 触摸「上一首」 | 切到上一首（到第一首后从最后一首继续，循环） |
| 触摸「播放 / 暂停」 | 播放中→暂停（约 0.12 s 淡出）；暂停中→继续（淡入）；停止/出错→从当前曲目重新播放 |
| 触摸「下一首」 | 切到下一首（最后一首后回到第一首） |
| 触摸右上角「列表」/ 按 **SELECT** | 打开**播放列表**覆盖层（见 §4.2） |
| **按住进度条左右拖动** | 预览跳转（进度条填充 + 大圆点 thumb + 左侧预览时间，状态行显示「松手跳到 m:ss」）；**松手后**才真正跳转。拖动中音乐继续播，松手时停 CSND、定位后从新位置继续（原来暂停的仍保持暂停） |
| 不触摸 | 一首放完自动下一首；读小说时无需操作 |

进度条触摸热区（物理下屏像素，rotation 0）：x 14–306、y 58–88
（视觉条本身 x 20–300、y 70–76，热区上下左右各放宽一点方便手指）。三个按钮热区不变：
上一首 x 22–110、播放/暂停 x 116–204、下一首 x 210–298，y 均为 104–148。
**「列表」按钮热区：x 242–304、y 7–33**（视觉按钮 x 246–300、y 10–30），
与进度条/三按钮热区不重叠。

### 4.1 播放列表覆盖层（v1.8 新增）

按下「列表」按钮或 **SELECT** 打开，覆盖下屏显示全部曲目（上屏继续显示小说正文，播放不中断）：

```
┌────────────────────────────────────┐
│ 播放列表 (2/12)            ┌──────┐ │  ← 当前播放序号 / 曲目总数；右上角「列表」=关闭
│ ───────────────────────────│ 列表 │ │
│  1. 01-Opening                     │
│ ▌2. 02-Part-Time  ◀── 当前播放/选中行（薰衣草底 + accent 竖条，当前曲 accent 字色）
│  3. 03-Summer                      │
│  4. 04-夜幕                        │  ← 序号 + 曲名（过长省略号，UTF-8 安全）
│  5. ...                            │
│  6.                                │
│  7.                                │  ← 一次显示 7 行；右侧细滚动条
│ ────────────────────────────────── │
│   A/点行 播放 · B 关闭 · ↑↓ 滚动    │
└────────────────────────────────────┘
```

| 操作 | 效果 |
|---|---|
| 十字键 **↑ / ↓** | 高亮行上/下移一行（到头停住，不循环），列表自动跟随滚动 |
| 十字键 **← / →** | 上/下一页（每页 7 行） |
| **A** | 立即播放高亮曲目（列表保持打开，可继续选歌） |
| **触摸点某一行** | 立即播放该行曲目（列表保持打开） |
| **触摸上下滑动** | 高亮行跟随手指滚动（每滑约 3/4 行高移动一行） |
| **B / SELECT / 再点「列表」按钮** | 关闭列表，返回播放器界面（播放不中断） |
| **START** | 关闭列表并打开阅读菜单（列表不消费 START） |

播放列表期间：

- 上屏阅读、翻页按键之外的阅读菜单/旋转等行为不变；触摸事件全部由列表消费。
- 当前播放曲目滚出可见区域时高亮仍在（选择行与播放曲目可能不同），
  当前曲目那一行始终用 accent 字色标出；标题栏的 `(当前/总数)` 始终反映播放器状态。
- 清单/选中状态不做磁盘持久化：退出阅读或关闭 MP3 同步后重新打开即为默认（当前曲目）。

### 4.2 seek 精度

- **CBR（固定码率）MP3**：按 MPEG 帧大小精确换算字节位置，误差 ≤ 1 个 MPEG 帧
  （44.1 kHz 时约 26 ms），实测 5 s / 60 s / 120 s 测试曲全部 < 26 ms。
- **VBR 且带 Xing/Info TOC**：用 TOC 百分比插值定位，误差约曲长的 0.4%（4 分钟约 1 s）。
- **没有 Xing/TOC 的 VBR**：按 时间/字节 比例估算，可能有 1–3 s 误差（不影响功能）。
- 定位后 decoder 从目标帧重新开始，**不重头解码整首**：老 3DS 上 seek 通常在几十毫秒内完成，
  不会出现几秒的卡顿。

## 5. 关于时长与进度

- 曲目时长优先用 MP3 首帧里的 Xing/Info 帧数精确计算；没有 Xing 信息时按
  文件大小 ÷ 码率估算，误差一般 < 1%。
- 解码到文件结尾后，时长会用真实解码样本数修正一次（进度条随即精确）。
- 进度每帧按 CSND 定时器真实播放率换算，不依赖解码进度，所以暂停/恢复/seek 后依然准确。
- 播放中每 5 s 写一条 `mp3: pos=…` 日志（排障用）。

## 6. 日志（SD：`sdmc:/3ds/Reader/debug.log`）

关键行（自动测试/排障可 grep `mp3:`）：

```
mp3: csnd ready mask=0x… ch=0 timer=0x1DB5 rate=22055.93
mp3: scan dirs=6 found=4                        ← v1.8：扫描了多少目录、找到多少候选（放进列表前）
mp3: scan tracks=4 dirs=6 no_sd=0               ← 最终列表曲目数 / 成功打开的目录数
mp3: init csnd=1 ch=0 tracks=4 dirs=6 no_sd=0
mp3: play i=1/4 name=01-Sine-440 src=music      ← src 说明文件来自哪个扫描根（music/mp3/books/传书/sd/...）
mp3: state=loading
mp3: open i=1 src=44100Hz ch=2 data=81083 bytes est=5.0s
mp3: decode first block ready (32768 samples)
mp3: state=playing i=1/4 name=01-Sine-440 block0=32768 samples oneshot=0
mp3: pos=5.01/5.04 csnd_active=1 ch=0
mp3: decoded all 110880 samples dur=5.03s
mp3: state=ended i=1/4 name=01-Sine-440 pos=5.03s
mp3: auto next -> 2/4
mp3: state=paused at 3.21s
mp3: state=playing (resume at 3.21s)
mp3: seek drag begin pct=42               ← 下屏进度条按住拖动
mp3: seek drag end pct=67                 ← 松手
mp3: seek -> 67% t=3.37s byte=30748 cbr=1 toc=1 was_paused=0
mp3: seek reopen byte=30748 src=44100Hz ch=2
mp3: seek loading base=3.37s resume=playing
mp3: state=playing ... pos=3.37s
mp3: playlist open count=4                ← v1.8：打开播放列表（曲目数）
mp3: playlist select i=2/name=03-Sine-880 ← v1.8：选中第 2 首立即播放（1 基序号 / ASCII 过滤名）
mp3: playlist close                       ← v1.8：关闭播放列表
mp3: stop begin state=2 ch_on=1 fp=1      ← mp3Stop 分步日志（清理排查用）
mp3: csnd stop ch=0
mp3: stop done state=0 was_active=1
mp3: exit begin inited=1 csnd=1 fp=0 pcm=1 state=0
mp3: exit channel stopped
mp3: exit decoder closed
mp3: stream mem free phys=0x1Fxxxxxx bytes=131072
mp3: csnd released
mp3: exit done
mp3: error: CSND init failed 0x…            ← 音频不可用
mp3: error: Not a decodable MP3             ← 坏文件
```

v1.8 自动化断言可直接使用：

| 日志关键字 | 含义 |
|---|---|
| `mp3: scan dirs=<N> found=<M>` | 扫描覆盖：成功打开的目录数 / 候选曲目数 |
| `mp3: scan tracks=<N> dirs=<N> no_sd=<0|1>` | 最终列表曲目数（v1.7 已有断言保持兼容） |
| `mp3: init csnd=… tracks=… dirs=…` | 启动时扫描结果 |
| `mp3: playlist open count=<N>` | 播放列表打开 |
| `mp3: playlist select i=<K>/name=<ASCII名>` | 列表选歌（K 从 1 开始） |
| `mp3: playlist close` | 播放列表关闭 |
| `wifi: upload audio routed to music name=<名> (page target=books)` | WiFi：选 books 上传的 MP3 被强制分流到 `/music` |

`mp3StateToken()` 返回值（ASCII，给测试断言用）：

| token | 含义 |
|---|---|
| `off` | 模块还没初始化 / 已退出 |
| `empty` | 初始化了但没扫到 MP3 |
| `error` | 音频服务不可用或播放出错 |
| `idle:曲名` | 有曲目但未播放 |
| `loading:曲名` | 正在解码首块 |
| `playing:曲名` | 正在播放 |
| `paused:曲名` | 暂停中 |

曲名会被过滤成 `[A-Za-z0-9_.+-]`（空格变 `_`），中文名显示为 `none`/过滤后的部分，
这是为了保证测试日志是纯 ASCII；UI 上仍显示完整中文名。

## 7. 已知限制

1. **seek 精度**：CBR 精确到 1 帧（<26 ms）；VBR 带 Xing/Info TOC 约 ±0.4% 曲长
   （4 分钟约 1 s）；无 TOC 的 VBR 按比例估算，可能 1–3 s 误差。拖动只在有曲目
   播放/暂停/载入时生效。
2. **旋转阅读时播放器固定竖屏布局**：播放器/播放列表都按物理 320x240、rotation 0 绘制；
   上屏可以转 90/180/270 阅读，下屏保持正向（Lead 集成时在切到下屏场景前
   `rdSetRotation(0)`）。
3. **曲目上限 64 首**，显示名最多 95 字节（超长文件名会截断，UTF-8 安全不会乱码）。
4. **子目录只扫 `/music` 的一层**：`/mp3/子目录`、SD 根目录的子目录不会被递归扫描
   （避免老 3DS 扫整张卡变慢）；如需要请把文件移到上表任一目录的第一层。
5. **不读 ID3 标签**：曲名 = 文件名（去扩展名），不是 ID3 Title；播放列表同样显示文件名。
6. **播放中删/改文件**可能触发一次解码错误，切下一首即恢复。
7. **睡眠/合盖**：未接 APT 睡眠回调，合盖时音频可能在外层系统暂停，开盖后继续；
   HOME 退出时 `mp3Exit()` 会正常释放 CSND 和 128 KB 线性内存。
8. 模拟器（Azahar）对 CSND 的支持视版本而定；若下屏显示「音频不可用」、
   日志有 `mp3: error: CSND init failed`，属环境问题，不代表真机不能放音。
9. 播放列表选中状态不持久化（见 §4.1），重新打开列表默认定位到当前播放曲目。

## 8. 排障

| 现象 | 检查 |
|---|---|
| 下屏显示「没有找到 MP3」 | 文件名是否 `.mp3`（大小写不敏感）；是否在 `/music`（含一层子目录）、`/mp3`、`/3ds/Reader/music`、`/books/传书` 或 SD 根目录第一层；数量是否 >64。空状态页会列出全部扫描目录 |
| 电脑/FTPD 能看到 MP3 但 App 里没有 | 看日志 `mp3: scan dirs=… found=…`（是否 0）；确认文件不在未覆盖的深层子目录；把文件移到 `/music` 或 `/books/传书` 后重进 WiFi 传书或重启 App（`mp3Rescan()`） |
| 下屏显示「音频不可用」 | 日志搜 `mp3: error`；模拟器换真机复测 |
| 有声音但进度条不动 | 看 `mp3: pos=` 日志是否递增；检查 `mp3Update()` 是否每帧被调用 |
| 唱着突然换歌 | 正常：上一首放完自动下一首（`mp3: auto next`） |
| 切 WiFi 传书后新歌不出现 | 调用 `mp3Rescan()`（集成方在传书完成后调用；实现里 `mp3Rescan` 不会中断正在播的歌） |
| 播放列表打不开 | 需要播放器可见（MP3 同步开 + 至少 1 首曲）；日志应有 `mp3: playlist open count=N`；若音频服务不可用则打不开 |
| 列表点歌后没声音 | 看紧跟的 `mp3: playlist select i=…/name=…` 与 `mp3: play i=…` / `mp3: error`；坏文件会进 ERROR 状态 |
| 播放卡顿/爆音 | 检查是否同时有别的程序占 CSND 通道；老 3DS 上解码预算 20 ms/帧、约 7–30× 实时 |

## 9. 维护/集成说明（给 Lead 与后续维护者）

- `appInit()` → `mp3Init()`；`appUpdate()` 每帧 → `mp3Update()`；`appExit()` → `mp3Exit()`；
  WiFi 传书完成 → `mp3Rescan()`（v1.7 逻辑保持）。
- 下屏绘制顺序（rotation 关键）：

  ```c
  rdSetRotation(g_app.prefs.rotation);
  rdFrameBegin();
  rdSceneTop(TH_PAPER);
  uiReaderDrawTop();
  if (mp3On) rdSetRotation(0);        /* 必须在 rdSceneBottom 之前 */
  rdSceneBottom(TH_BG);
  if (mp3On) mp3DrawBottom();         /* 列表打开时内部改画列表覆盖层 */
  else       uiReaderDrawBottom();
  rdFrameEnd();
  ```

- 触摸：用**物理坐标**（`touch->px/py`，不要传 `rdTouchToLogical()` 的结果）。
  - 按钮：`mp3TouchDown()` 命中按钮（含「列表」按钮）立即执行并返回 true（旧
    `mp3HandleTouch()` 保留，但只处理上一首/播放/下一首，不启动拖动也不处理列表）。
  - 进度条拖动需要转发三个事件（按下/按住移动/松开）：
    ```c
    if (s_mp3_touch_down && touch && touch->px > 0) {
        mp3TouchMove((int)touch->px, (int)touch->py);
    } else if (touch && touch->px > 0) {
        s_mp3_touch_down = true;
        mp3TouchDown((int)touch->px, (int)touch->py);
    } else if (s_mp3_touch_down) {
        s_mp3_touch_down = false;
        mp3TouchUp(0, 0);   /* px<=0 表示松开：提交最后一次预览位置 */
    }
    ```
    `mp3TouchUp(0,0)` 是安全的：px<=0 时沿用最近的拖动预览百分比（libctru 松开时
    上报 0,0），调用方不必自己缓存坐标。
  - **播放列表**（v1.8）：列表打开时触摸/按键优先给列表，ui_reader 的转发逻辑如下
    （物理坐标，松开用 `px<=0` 约定）：
    ```c
    if (touch && touch->px > 0) {
        if (!s_mp3_touch_down) {
            s_mp3_touch_down = true;
            if (mp3PlaylistVisible()) mp3PlaylistHandleTouch((int)touch->px, (int)touch->py);
            else                       mp3TouchDown((int)touch->px, (int)touch->py);
        } else if (mp3PlaylistVisible()) {
            mp3PlaylistHandleTouch((int)touch->px, (int)touch->py);
        } else {
            mp3TouchMove((int)touch->px, (int)touch->py);
        }
    } else if (s_mp3_touch_down) {
        s_mp3_touch_down = false;
        if (mp3PlaylistVisible()) mp3PlaylistHandleTouch(0, 0);
        else                       mp3TouchUp(0, 0);
    }
    ```
    按键（阅读模式、播放器可见时）：列表打开 → `mp3PlaylistHandleKey(down)` 消费
    ↑↓←→/A/B/SELECT（START 不消费，仍打开阅读菜单并自动关闭列表）；列表关闭时
    SELECT → `mp3PlaylistOpen()`（失败时回退到 v1.5 书签划选）。
- 音频资源：本模块自己 `csndInit()/csndExit()` 一次，取 `csndChannels` 里最低的通道；
  128 KB 线性内存在第一次播放时 `linearAlloc`，`mp3Exit()` 释放，**不每帧 malloc**。
- 状态机：IDLE → LOADING（解码首块）→ PLAYING ⇄ PAUSED；播完自动 `mp3PlayIndex(next)`；
  seek 会从目标帧重新进入 LOADING，然后恢复原播放/暂停状态；任何失败都进 ERROR 并写日志。
- 播放列表状态全部在模块内（`s_playlistVisible/Sel/Scroll` + 触摸手势状态），
  不占用堆内存；`mp3Exit()`/`mp3Rescan()` 到空列表时会自动关闭/复位。
- 清理顺序（真机 data abort 排查要点，v1.7.1）：
  1. `mp3StopChannelNow()`：`CSND_SetPlayStateR(0)` + `csndExecCmds(true)`，等命令队列清空
     （此时硬件不再 DMA 读缓冲）；
  2. `mp3CloseDecoder()`：只在 `drmp3_init` 成功过时 `drmp3_uninit`，`fclose` 只做一次；
  3. `mp3FreeStreamMem()`：NULL 安全、幂等，释放后再清零物理地址/双缓冲标记；
  4. `mp3ResetStreamState()` → 清状态；
  5. 只有 `s_csndReady` 为真才 `csndExit()`（`mp3Exit()` 可重复调用）。
  `mp3Stop` / `mp3FinishTrack` / seek 都遵循「先停硬件，再关文件/释放内存」的顺序，
  并输出 `mp3: stop begin/done`、`mp3: exit begin/…done` 分步日志。
- 文件与符号：全部内部状态 `static`，对外只有 `include/mp3_player.h` 里的契约 API
  （v1.8 只追加 `mp3Playlist*` 五个函数，旧签名未改）。
- WiFi 上传分流（`source/wifi_transfer.c`）：`PUT /upload` 按扩展名判断，`.mp3`
  （大小写不敏感）**强制**落到 `sdmc:/music`，即使页面选的是 books；网页的
  「保存到」选择器只对电子书生效，页面 JS 也按扩展名显示「→ /music」提示，
  服务端日志输出 `wifi: upload audio routed to music name=...`。

## 10. v1.8 验收步骤（模拟器 / 真机）

准备（模拟器 SD 或真机 FTPD 上传，可同时覆盖多种情况）：

1. 在 SD 卡上准备：
   - `/music/01-Test.MP3`（大写扩展名）
   - `/music/中文 歌名.mp3`（中文名 + 空格）
   - `/music/专辑/02-Sub.mp3`（`/music` 一层子目录）
   - `/mp3/03-Old.mp3`、`/3ds/Reader/music/04-App.mp3`
   - `/books/传书/05-Upload.mp3`（旧版漏扫目录）
   - `/06-Root.mp3`（SD 根目录）
2. 启动 App，进书架 START 菜单 →「MP3 同步模式：开」，打开任意书；日志应出现
   `mp3: scan dirs=<≥6> found=6`，`mp3: scan tracks=6`。

播放列表：

3. 下屏右上角点「列表」（或按 SELECT）→ 日志 `mp3: playlist open count=6`，
   下屏出现「播放列表 (1/6)」+ 6 行曲名，当前曲高亮；
4. 按 ↓/↑ 或触摸上下滑动 → 高亮行移动、超过 7 首时列表滚动；
5. 按 A 或点某一行 → 日志 `mp3: playlist select i=K/name=...`，紧接着
   `mp3: play i=K/6`、`mp3: state=playing`，声音切到该曲；列表保持打开；
6. 按 B / SELECT / 再点「列表」→ 日志 `mp3: playlist close`，回到播放器界面，
   进度条/按钮/拖动 seek 热区照旧可用（上一首/暂停/下一首各测一次）；
7. 上屏在列表打开前后都保持小说正文显示（翻页正常）。

扫描覆盖：

8. 用 WiFi 传书页面上传一个 `.mp3`（**「保存到」保持「电子书」**）→ 日志
   `wifi: upload audio routed to music name=... (page target=books)`，SD 上文件确实在
   `/music/`；退出 WiFi 传书回书架时会自动 `mp3Rescan()`，日志出现新的
   `mp3: scan tracks=…`，再进阅读打开列表能看到新歌。
9. 把某首 MP3 从 `/music` 移到未扫描的深层目录（如 `/music/a/b/`）后重新扫描：
   该曲应从列表消失（符合“只扫一层子目录”的限制说明）。

验收日志 grep 建议：`mp3: scan dirs=`、`mp3: scan tracks=`、`mp3: playlist open`、
`mp3: playlist select`、`mp3: playlist close`、`mp3: play i=`、`wifi: upload audio routed`。
