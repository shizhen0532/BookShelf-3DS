# 轻书架 BookShelf 3DS · WiFi 传书（v1.7.1）

在 3DS 上临时开启一个 HTTP 服务（端口 **8080**），屏幕显示二维码和网址。
手机 / 电脑连同一个 WiFi 后扫码（或手动输入网址），即可：

- **上传**电子书 / MP3 到 3DS 的 SD 卡；
- **下载** SD 卡里已有的书（epub / txt / cbz / zip）。

不需要数据线，不需要装任何 App，3DS 关机或离开 WiFi 传书界面后服务自动关闭。

> **v1.7.1 真机修复**：支持最多 4 个并发 TCP 连接（手机浏览器的预连接/多连接不会再
> 阻塞页面请求）、SOC 会话一次初始化保持到退出应用、新增上屏诊断信息与逐请求日志
> （见 §3/§4），并接受 HTTP/1.0 与 1.1、favicon 返回 204。

---

## 1. 使用步骤

### 3DS 侧

1. 确认 3DS 已连接 WiFi（**只支持 2.4GHz**，5GHz 热点连不上）。
2. 打开轻书架，在书架界面按 **START** 打开菜单 → 选择「**WiFi 传书**」。
3. 等待上屏状态变成「**已就绪**」，会显示二维码和网址（形如 `http://192.168.1.116:8080/`）。
   下方还有一行诊断信息：`请求 N · 接收 M · 连接 K` 和 `最近: GET / 200`（见 §3.1）。
4. 用手机扫码，或在与 3DS 同一 WiFi 的电脑浏览器里手动输入这个网址。
5. 传完文件后按 **B** 返回书架（若收到过文件，书架会自动刷新并弹出提示）。
   - 下屏可以用 **↑ / ↓** 滚动接收记录，也可以点下屏右下角的「返回」按钮。

> 3DS 合盖待机/息屏时 WiFi 会断开，传书时请保持开盖亮屏。

### 手机 / 电脑侧

1. 连上和 3DS **同一个 WiFi**（手机用 4G/5G 流量不行）。
2. 扫码打开网页（或手动输入 3DS 上显示的网址）。
3. **上传**：在「上传到 3DS」卡片里选择保存位置：
   - `电子书 → /books/传书/`：epub / txt / cbz / zip（其他文件也能传，但阅读器只识别这几种）
   - `音乐 → /music/`：MP3（用于「MP3 同步阅读」模式）
   然后点「选择文件」（可多选），页面会逐个上传并显示百分比，完成后自动刷新下载列表。
4. **下载**：在「从 3DS 下载」卡片里点书名，浏览器会开始下载；中文文件名已做编码，正常保存。
5. 传书过程中不要关闭 3DS 屏幕/关机；单个文件上限 **200 MB**。

---

## 2. 文件保存位置

| 内容 | 3DS SD 卡路径 | 说明 |
|---|---|---|
| 上传的电子书 | `sdmc:/books/传书/` | 书架上「`books`」分类里能看到 |
| 上传的 MP3 | `sdmc:/music/` | 「MP3 同步阅读」模式扫描此目录 |
| 可下载的书 | `sdmc:/books`、`sdmc:/novels`、`sdmc:/小说`、`sdmc:/3ds/Reader/books` | 每个目录再扫一层子目录；epub/txt/cbz/zip，最多 200 条 |

上传时先写 `文件名.part`，完整收完才改名成正式文件名；中途断开不会留下半个文件（`xxx.part` 会被删除）。
同名文件会被覆盖（先删旧文件再改名，避免 FAT 覆盖写问题）。

---

## 3. 服务接口（给好奇/自动化测试用）

| 方法 | 路径 | 说明 |
|---|---|---|
| `GET` | `/` | 内嵌移动端 HTML 页面（上传 + 下载列表，无外部资源） |
| `GET` | `/status` | 纯文本：`ready files=N recv=M req=R ip=x.x.x.x`（`connecting` / `error` / `off` 同理；`req` 为本次进入界面后处理的请求数） |
| `GET` | `/download?p=<urlencode 绝对路径>` | 下载 SD 卡书籍；只允许 `sdmc:/` 下且在书籍根目录内的普通文件，`Connection: close` |
| `PUT` | `/upload?to=books\|music&name=<urlencode 文件名>` | 原始字节流上传，必须带 `Content-Length`（浏览器 XHR 会自动带）；不支持 `chunked` |
| `GET` | `/favicon.ico` | `204 No Content`（手机浏览器会探测它；页面里也内联了空 icon 减少请求） |

- HTTP/1.0 与 HTTP/1.1 请求都接受（`Host` 缺失也可以）；响应一律 `Connection: close`，
  keep-alive 客户端会自然重连。请求行也支持 absolute-form（`GET http://host/path`）。
- 最多 **4 个并发连接**；浏览器预连接（只连不发）空闲 **5 秒**自动回收，不会阻塞真正的页面请求。
- 文件名为 **URL 编码的 UTF-8**；服务端会把文件名过滤掉 `/ \ : * ? " < > |` 与控制字符、去掉 `..`、截断到 200 字节。
- 下载路径做了白名单 + 目录穿越（`..`）拦截，跨到 `sdmc:/music` 等目录会返回 `403`。
- 端口固定在 **8080**。

### 3.1 上屏诊断信息（真机排障用）

「已就绪」下方有两行小字，截图/口述就能定位问题：

| 显示 | 含义 |
|---|---|
| `请求 N · 接收 M · 连接 K` | 本次进入界面后处理的 HTTP 请求数 / 收到的文件数 / 当前还在线的 TCP 连接数 |
| `最近: GET / 200` | 最近一个请求的方法、路径、响应码 |
| `最近: req parse fail` / `resp send fail` / `upload fail` 等（橘色） | 请求处理内部失败原因（20 秒内显示） |

判断方法：
- 手机白屏且 `请求` 一直是 0 → 请求根本没到 3DS（WiFi/AP 隔离/防火墙/IP 不对）；
- `请求` 增长且 `最近: GET / 200` → 3DS 已回页面，问题在手机浏览器/页面（可再截图）；
- `最近:` 显示失败原因 → 把该行和 debug.log 的 `wifi:` 行一起反馈。

### 状态 token（日志 / 自动化测试用）

`wifiTransferStatusToken()` 返回：

| token | 含义 |
|---|---|
| `off` | 未进入 WiFi 传书界面（服务未启动） |
| `connecting` | 正在启动网络 / 已监听但还没拿到本机 IP（等待 WiFi） |
| `ready` | 服务就绪，屏幕有二维码和 URL |
| `error` | 网络不可用（模拟器无网络 / 3DS 未连 WiFi / 端口占用等），界面显示原因，可按 B 返回 |

### debug.log 日志格式

日志在 `sdmc:/3ds/Reader/debug.log`，WiFi 相关行以 `wifi:` 开头（v1.7.1 起每个连接/请求都有短日志）：

```
wifi: qr selftest ok v2=0x07AC1976 v10=0x16840A34 (sizes 25/57)
wifi: enter port=8080
wifi: soc ready (kept until app exit)
wifi: enter ip=192.168.1.116 url=http://192.168.1.116:8080/
wifi: server ready ip=192.168.1.116 url=http://192.168.1.116:8080/
wifi: conn open 192.168.1.113:52101 slot=0
wifi: conn open 192.168.1.113:52102 slot=1
wifi: req GET / hdr=482 slot=1
wifi: resp 200 bytes=13240 slot=1 ctype=html
wifi: conn close 192.168.1.113:52102 slot=1 reason=done reqrx=483 body=13240
wifi: timeout slot=0 state=header idle=5002ms
wifi: conn close 192.168.1.113:52101 slot=0 reason=idle timeout reqrx=0 body=0
wifi: upload start name=三体.epub to=books size=3145728
wifi: recv name=三体.epub size=3145728 to=books
wifi: download size=1048576 path=sdmc:/books/三体.epub
wifi: leave recv=1 soc=kept
wifi: exit recv=1
```

- `wifi: req <METHOD> <path> hdr=<字节数> slot=<槽位>`：每个请求一条。
- `wifi: resp <code> bytes=<响应体字节数> slot=<槽位>`：每个响应一条（HTML 时附加 `ctype=html`）。
- `wifi: conn open/close <ip:端口> slot=<N> reason=...`：每个连接一条；`reqrx` 为关闭时接收缓冲里剩余字节。
- `wifi: recv err slot=... errno=...`、`wifi: send err ...`、`wifi: timeout ...`：异常时出现。
- `wifi: recv name=... size=... to=...` 每成功接收一个文件打印一次（验收用）。
- `wifi: qr selftest ...` 是二维码编码器的运行时自检（在联网之前执行，模拟器无网也能看到）。`ok` 表示 3DS 上跑出的矩阵与 Python 参考一致；若为 `FAILED` 说明固件/编译差异导致编码器异常，请把该行完整反馈。
- `wifi: leave recv=N soc=kept`：离开界面只关端口/连接，SOC 会话保留到退出应用（`wifi: exit`）。
- `socInit` 本身失败时会看到 `wifi: socInit failed rc=0x...` 和 `wifi: enter state=error reason=...`。

---

## 4. 排障（按概率排序）

| 现象 | 原因 / 解决 |
|---|---|
| 3DS 上显示「**WiFi 暂时不可用**」 | 3DS 没连上 WiFi；或用了 5GHz 热点（老 3DS 只支持 2.4GHz）；或模拟器（Azahar 等）没有可用网络。连好 WiFi 后重新进入「WiFi 传书」。 |
| 显示「连接中 / 正在等待 WiFi 连接…」很久 | 已监听 8080 但没拿到 IP：检查 3DS 的 WiFi 设置、路由器是否正常分配 IP（可先退出到 HOME 测一下 WiFi）。 |
| 手机扫码后网页打不开（白屏） | 先看 3DS 上屏诊断行：① `请求 0 · 连接 0` → 请求没到（同一 WiFi？路由器 **AP 隔离/访客网络**？防火墙？IP 是否过期）；② `请求 N · 最近: GET / 200` → 3DS 已回页面，问题在手机浏览器，可截图 `最近:` 行反馈；③ `最近:` 是橙色失败原因 → 把该行 + debug.log 里对应的 `wifi: req/resp/conn` 行反馈。v1.7.1 已支持手机浏览器的预连接/多连接，不会再被空闲连接卡住。 |
| 电脑浏览器打不开 | 本机防火墙可能拦了 3DS→PC？此服务是 PC→3DS 入站，一般不受影响；请检查 PC 是否在别的网段（如 192.168.1.x vs 192.168.0.x）。 |
| 网页能开、上传卡在 0% / 网络错误 | 3DS 侧空间不足、SD 卡写保护、或传书过程中 3DS 息屏断网；保持开盖重试。超过 200MB 的文件会返回 413 拒绝。 |
| 上传成功但书架里没有 | 电子书要放到「`books`」分类下查看；只支持 epub/txt/cbz/zip。若刚传完，回到书架会自动刷新一次；不行就重启应用或重新扫描。 |
| 上次的 IP 变了 | 路由器 DHCP 重新分配了地址；以屏幕二维码/网址为准重新扫码。 |
| 3DS 模拟器里没有二维码 / 状态 error | 模拟器的 SOC（网络服务）通常不可用，这是**预期降级**：界面显示错误且可按 B 返回，不会崩溃。实测 Azahar 可以启动 SOC 并拿到宿主 IP（如 192.168.1.112），此时 PC 可直接访问 `http://<该IP>:8080/` 做端到端测试；换模拟器/SOC 行为不同的话按降级路径验收。 |
| 端口 8080 被占用 | 本应用独占 8080；若真机上显示 error，关闭可能占用该端口的其他 homebrew 后重进。 |

---

## 5. 安全说明

- 这个服务**只设计用于家庭/个人局域网**：没有登录、没有密码、传输是明文 HTTP。
- **不要**在公共 WiFi、酒店、公司访客网络里长期开启；传完书请按 B 关闭（离开界面即关闭监听端口与所有连接，SOC 会话在退出应用时释放）。
- 服务端只接受：
  - 上传到 `sdmc:/books/传书/` 或 `sdmc:/music/`（文件名过滤 + `.part` 临时文件）；
  - 下载 `sdmc:/books`、`sdmc:/novels`、`sdmc:/小说`、`sdmc:/3ds/Reader/books` 内的普通文件（白名单 + `..` 拦截）。
- 它**不能**读取/写入 SD 卡的其他目录，也不会执行上传内容。
- 单文件 200MB 上限、最多 4 个并发连接，降低内存/带宽风险。

---

## 6. 已知限制

- 最多同时服务 **4 个连接**；超过的会被短暂排队或拒绝（v1.7.1 起手机浏览器的预连接不会阻塞页面）。
- 不支持断点续传；上传中断需要重新传整个文件。
- 不支持 `Transfer-Encoding: chunked` 上传（主流浏览器上传文件会带 `Content-Length`，正常）。
- 二维码固定使用掩码 0（合法 QR，已验证可扫）；编码器支持 URL 最多 213 字节，实际 URL 约 26 字节（版本 2）。
- 下载列表不做排序（按 SD 卡目录枚举顺序），最多 200 条。
- 3DS 休眠/合盖会断网，长传请保持屏幕常亮。

---

## 7. 开发自测（本模块验收）

```bat
:: 主机侧自测（不跑 C 代码；QR 矩阵与 qrcode 库逐位比对 + HTTP 解析镜像测试 + C 源码一致性扫描）
python .\tools\wifi_transfer_test.py
```

- 期望最后一行：`PASSED: 684 checks`。
- 二维码预览图会写到 `cache\v17\wifi\qr_preview*.png`（含 4 模块 quiet zone，可直接用手机扫）。
- C 侧语法检查：
  ```
  C:\devkitPro\devkitARM\bin\arm-none-eabi-gcc.exe -fsyntax-only -std=gnu11 ^
    -I .\include ^
    -I C:\devkitPro\libctru\include ^
    -I C:\devkitPro\portlibs\3ds\include ^
    -I C:\devkitPro\3ds\include ^
    -D__3DS__ -march=armv6k -mfloat-abi=hard -mtp=soft ^
    .\source\wifi_transfer.c
  ```

### 7.1 真机 / 模拟器 HTTP 端到端测试（推荐）

3DS 停在「WiFi 传书」界面（状态 ready）时，在 PC 上运行：

```bat
python .\tools\wifi_transfer_test.py --live http://192.168.1.116:8080
```

脚本会真实执行：`GET /status` 格式与计数 → **空闲预连接 + 第二个连接取页面**（v1.7.1
多连接验证，页面必须在预连接存在时立刻返回）→ `GET /` HTML → favicon 204 → `PUT /upload`
上传一个小 txt 到 `/books/传书/` → 再 `GET /status` 确认 `recv`/`req` 增加 →
`GET /download` 取回并逐字节比对 → 越权下载（`/music`、`../`、前缀欺骗 → 403，不存在 →
404）→ 超 200MB 声明 → 413。注意它会在 SD 卡上留下一个 `wifi_live_test_*.txt`。

### 7.2 已验证记录

**v1.7（2026-11-09，Azahar 模拟器）**

- `wifi: qr selftest ok v2=0x07AC1976 v10=0x16840A34 (sizes 25/57)`：3DS 上真实 C 编码器与
  Python 参考（再与本机 `qrcode` 库逐位比对）完全一致。
- 从模拟器截图 `wifi-174427/wifi_ready_top.png` 逐模块还原二维码，与 Python 参考矩阵
  **625/625 模块一致（0 diff）**，三个定位角齐全，可被手机扫描。
- 真实 HTTP：上传 `v17-probe-upload.txt`(275B) → `/books/传书/`，回读下载 275B 一致；
  上传 `v17-probe-D1.mp3`(3294B) → `/music/`；下屏接收记录与计数正确，离开后书架自动刷新。

**v1.7.1（真机修复）**

- 真机 v1.7 症状：3DS 显示就绪/二维码正常，手机连上后白屏。根因：单客户端状态机会被
  手机浏览器的预连接（TCP 连上但不发请求）占住，真正的页面请求被排到后面。
- 修复：4 连接槽位（每槽独立 header/tx/upload 状态）、accept 每帧收干净、全槽占满时优先
  淘汰"未发任何字节"的最老空闲连接、空闲 5s/上传 20s/发送 30s 超时；请求完成即 close。
- SOC 生命周期：`socInit` 只做一次并保持到 `wifiTransferExit`（appExit），`Leave` 只关
  监听/连接，避免真机反复 SOC 初始化导致的不稳定。
- 诊断：上屏 `请求 N · 接收 M · 连接 K` / `最近: GET / 200`（失败显示橙色原因），日志
  `wifi: req`/`wifi: resp`/`wifi: conn open/close`，`/status` 增加 `req=N`。
- 模拟器复验命令：`wifi_transfer_test.py --live http://<IP>:8080`（含预连接 + 双连接场景）。


---

## 8. 文件

| 文件 | 说明 |
|---|---|
| `include/wifi_transfer.h` | 对 app.c 的公开接口（Lead 的集成契约） |
| `source/wifi_transfer.c` | HTTP 服务 + 上传/下载 + 双屏 UI + 降级处理 |
| `include/qr.h` / `source/qr.c` | 自实现 QR Code Model 2 编码器（byte 模式 / ECC M / 版本 1–10 / 掩码 0）+ `qrDraw()` 程序化绘制 |
| `tools/wifi_transfer_test.py` | QR 矩阵交叉校验 + HTTP 解析镜像测试 + C 源码一致性扫描 |
| `docs/WIFI-TRANSFER.md` | 本文档 |

> 二维码内容就是 `wifiTransferUrl()`（`http://<3DS IP>:8080/`），不额外附带其他参数。
