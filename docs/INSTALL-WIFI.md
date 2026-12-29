# BookShelf 3DS · WiFi 安装 / 更新 / 调试指南

> 像旧 iPhone Duo 项目一样：PC 上跑一个终端程序（局域网 HTTP 服务）并显示二维码，
> 3DS 打开 **FBI → Remote Install → 扫码**，直接从 PC 下载安装 CIA。
> 以后每次更新/调试只需 **重跑服务 + 重扫二维码**，全程无线。
>
> **3DS 的数据线只供电、不传数据**；安装/更新/调试都走 2.4GHz WiFi，电脑和 3DS 必须连同一个 WiFi。

---

## 0. 关键结论（先看这里）

| 问题 | 结论 |
| --- | --- |
| 安装/更新怎么走 | CIA → FBI Remote Install 扫码；3DSX → HBL 运行或 netloader 调试推送 |
| PC 侧要做什么 | 双击 `启动安装服务.bat`，保持窗口打开，显示二维码即可 |
| 3DS 侧要做什么 | FBI → Remote Install → Scan QR Code → 确认安装（**必须在 3DS 上手动确认**，PC 无法全自动推送） |
| 需要数据线吗 | 不需要。数据线只供电 |
| 每次更新 | 重新打包 → `dist` 里文件被覆盖 → 服务自动列最新文件 → 3DS 重扫同一张二维码即可 |
| 本机实测（2026-11-09） | PC IP `192.168.1.112`，3DS 在 `192.168.1.116`（任天堂 OUI `e0-0c-7f`），当时停在 HOME 界面（无端口开放、netloader 未监听），所以本次用 **CIA 扫码**通道，最稳 |

---

## 1. 前置条件

1. **3DS 已破解**，装有 **Luma3DS**（自定义固件，已打签名补丁，否则自制 CIA 装不上）和 **FBI**（Homebrew 安装器）。
2. **3DS 与 PC 连同一个 WiFi**：
   - 3DS 只支持 **2.4GHz** WiFi（5GHz 热点连不上）；
   - 路由器不要开 **AP 隔离 / 访客网络**，否则两台设备互相访问不到。
3. **PC**：
   - Windows，已装 Python：`python`；
   - 依赖库：`qrcode`、`Pillow`（本项目环境已装好；缺了服务会自动退化为“打印 URL + 生成 PNG 二维码”）。
4. 3DS 保持开机（合盖待机时 WiFi 会断开，安装时请保持开盖/亮屏）。

---

## 2. 一键启动安装服务（PC 侧）

### 2.1 双击启动

在 `.\` 下双击 **`启动安装服务.bat`**，窗口会保持打开。

窗口里会依次显示：

```
 BookShelf 3DS · WiFi 安装/更新服务
 服务目录 : .\dist
 本机 IP  : 192.168.1.112
 访问地址 : http://192.168.1.112:8000/

 [安装包]（自动扫描 .\dist）
   [CIA ] http://192.168.1.112:8000/BookShelf-3DS.cia
           2.72 MiB · 2026-11-09 01:48:46
   [3DSX] http://192.168.1.112:8000/BookShelf-3DS.3dsx
           2.84 MiB · 2026-11-09 01:44:04

 [FBI 扫码安装] 3DS：FBI -> Remote Install -> Scan QR Code，扫描下方二维码：
         URL: http://192.168.1.112:8000/BookShelf-3DS.cia
         （终端里直接打印的可扫描二维码）

 [install 产物]
   .\dist\install\安装二维码-BookShelf.png  (629×629)
   .\dist\install\index.html
 [防火墙] 检测到可能的入站放行（python.exe 的入站放行），3DS 一般可直接访问。
```

**保持这个窗口打开**，装完/不用时按 `Ctrl+C` 或直接关窗口即可。

### 2.2 命令行方式（可选）

```bat
cd /d .
python tools\serve_install.py
```

参数：

| 参数 | 说明 | 默认 |
| --- | --- | --- |
| `--dir DIR` | 要服务的目录 | `.\dist` |
| `--port PORT` | HTTP 端口 | `8000` |
| `--ip IP` | 对外广播的本机 IP（多网卡时指定） | 自动检测 |
| `--only 关键字` | 只列/只生成二维码的包（文件名子串或通配符，逗号分隔）；服务仍可下载全部文件 | 不过滤 |
| `--no-qr` | 不在终端打印二维码 | 打印 |

示例：

```bat
:: 端口被占时换一个
python tools\serve_install.py --port 8001

:: 只推 CIA（调试时只关心安装包）
python tools\serve_install.py --only BookShelf-3DS.cia
```

### 2.3 浏览器上的安装页（推荐手机/电脑打开看一眼）

服务同时提供网页版安装页（自动列出所有包、带二维码、带操作说明）：

- 电脑浏览器：<http://192.168.1.112:8000/>（IP 以窗口打印为准）
- 手机浏览器：连同一 WiFi 后打开同一地址
- 也可以直接打开文件：`.\dist\install\index.html`

页面上每个包都可直接点击下载，二维码也可以右键“保存图片”。

---

## 3. 3DS 侧：FBI 扫码安装 CIA

1. 3DS 回 HOME，打开 **FBI**。
2. 选 **Remote Install** → **Scan QR Code**（部分版本叫 `Scan QR code from PC`）。
3. 用 3DS 相机对准 PC 窗口里的二维码（或 `dist\install\安装二维码-BookShelf.png`）。
4. FBI 会显示解析出的 URL（如 `http://192.168.1.112:8000/BookShelf-3DS.cia`），选择下载。
5. 下载完成后在 FBI 中确认 **Install**（或 **Install & Delete**），等进度条走完。
6. 回 HOME，点 **BookShelf** 图标启动。

> **更新**：重新打包后 `dist\BookShelf-3DS.cia` 被覆盖；服务不用重启、二维码内容不变，
> 3DS 再走一遍第 2~5 步就是覆盖安装新版本（同一个 Title ID）。
> 想确认是否装到新版：安装页 / 服务窗口会显示 CIA 的更新时间与大小。

### 3.1 扫不出来 / 不想扫码：手动输入 URL

FBI → Remote Install → **Enter URL**（或 `Manual entry`），输入：

```
http://192.168.1.112:8000/BookShelf-3DS.cia
```

### 3.2 用 3DS 自带浏览器下载

3DS 上打开浏览器，访问 <http://192.168.1.112:8000/>，点 cia 链接下载到 SD 卡，
再回 FBI 从 `SD` 里选中安装（**FBI Remote Install 的扫码/URL 方式更方便**，推荐）。

---

## 4. 更新 / 调试流程（日常最快路径）

```text
改源码/资源  →  build.py 重新打包  →  dist/BookShelf-3DS.cia 被覆盖
                                        │
                    PC: 启动安装服务.bat（首次启动后保持窗口不关即可）
                                        │
                    3DS: FBI → Remote Install → 扫同一张二维码 → 安装
```

要点：

- 服务**启动时和每次页面刷新时**都重新扫描 `dist`，**不要写死文件名/大小**；新包一出现就自动列出。
- HTTP 响应设置了 `Cache-Control: no-cache`，浏览器刷新即可拿到新文件；FBI 每次都重新下载。
- 二维码内容是**下载 URL**，不随 CIA 内容变化；只要 PC IP 和端口不变，同一张二维码可一直用。
- 如果换了端口（`--port 8001`），URL 会变，需要重新出二维码（脚本会自动生成新二维码，直接扫新窗口的即可）。

---

## 5. Windows 防火墙（入站 8000）

3DS 是从 **3DS → PC** 发起连接下载，所以 **PC 的入站规则**必须放行 8000/TCP。

### 5.1 本机现状（2026-11-09 实测）

- 当前 WiFi 网络 `MERCURY_7697`（WLAN）被 Windows 归类为 **“公用网络 (Public)”**；
- Windows 防火墙三个配置文件均为 **开启**；
- 已存在 **python.exe 的入站放行规则**（`C:\python314\python.exe`，TCP/UDP，Public，Allow）——
  本项目的 `启动安装服务.bat` 正是用 `python` 启动服务，所以**本次一般无需再改防火墙**；
- 若 3DS 仍打不开页面，再按下面处理。

### 5.2 管理员放行 8000（推荐）

以管理员身份打开 PowerShell / CMD，执行：

```bat
netsh advfirewall firewall add rule name="BookShelf 3DS Install 8000" dir=in action=allow protocol=TCP localport=8000
```

删除规则：

```bat
netsh advfirewall firewall delete rule name="BookShelf 3DS Install 8000"
```

查看规则 / 端口监听：

```bat
netsh advfirewall firewall show rule name="BookShelf 3DS Install 8000"
netstat -ano | findstr :8000
```

### 5.3 临时关闭防火墙（仅排查用，用完记得恢复）

```bat
:: 管理员
netsh advfirewall set allprofiles state off
:: 排查完恢复
netsh advfirewall set allprofiles state on
```

### 5.4 其他可能挡住的情况

- 第三方安全软件（360/火绒等）的“局域网防护”会拦 8000，放行 `python.exe` 即可；
- 路由器开了 **AP 隔离 / 访客 WiFi**，设备间无法互访 —— 换到主 WiFi；
- 公司/校园网常限制设备互访，建议用家用路由器。

---

## 6. 3DSX 调试通道（netloader / 3dslink）

CIA 扫码是“安装通道”，**3DSX 调试**是另一条路：不用重装 CIA，直接把新编译的 `.3dsx`
推到 3DS 上运行（会替换当前运行的 homebrew，但不会覆盖已安装的 CIA 程序）。

### 6.1 前提：3DS 进入 Homebrew Launcher 的 netloader 界面

1. 3DS 上打开 **Homebrew Launcher（HBL）**；
2. 进入 **netloader**（有些版本显示为 `Remote Play` / “等待 PC 连接”）；
3. 此时 3DS 监听 **UDP 17491**，PC 才能推 3dsx。

> 3DS 停在 HOME 桌面 / 运行普通程序时，netloader **不监听**，这是正常现象，不是坏了。

### 6.2 推送命令

```bat
:: 自动找 3DS IP（优先读 lan_scan 结果 / ARP 里的任天堂 OUI 主机），并预检 netloader
python tools\push_3dsx.py

:: 手动指定 IP
python tools\push_3dsx.py --ip 192.168.1.116

:: 只检查 netloader 是否在线
python tools\push_3dsx.py --check --ip 192.168.1.116

:: 直接调 devkitPro 工具（等价方式，默认 UDP 17491）
C:\devkitPro\tools\bin\3dslink.exe -a 192.168.1.116 dist\BookShelf-3DS.3dsx
```

**本次实测（2026-11-09）**：3DS `192.168.1.116` 当时停在 HOME 界面，
`3dslink -a 192.168.1.116 ...` 返回 `Connection to 192.168.1.116 failed`（约 2.3 秒），
即 **netloader 当前不可用**；需要先在 3DS 上打开 HBL 的 netloader 界面再推。详见第 10 节。

### 6.3 备选：SD 卡 + HBL

把 `dist\BookShelf-3DS.3dsx` 拷到 SD 卡（如 `SD:/3ds/`），HBL 里选中运行。适合网络不通时。

---

## 7. 局域网探测工具：`tools/lan_scan_3ds.py`

用途：扫 `192.168.1.0/24`，找出 3DS 的 IP 和它当前开着的服务（netloader / FTPD / 旧调试台等）。

```bat
:: 默认按本机 IP 推断网段，ARP 预热 + 端口扫描 + UDP netloader 探测
python tools\lan_scan_3ds.py

:: 指定网段 / 调超时 / 结果存 JSON
python tools\lan_scan_3ds.py --subnet 192.168.1.0/24 --json dist\install\lan_scan.json

:: 对找到的 3DS 直接尝试 3dslink 推送
python tools\lan_scan_3ds.py --try-3dslink dist\BookShelf-3DS.3dsx
```

它做什么：

1. 并发 ping 全网段 + UDP 微探，把在线设备赶进 ARP 表，解析 `arp -a`；
2. 用**任天堂 OUI 前缀**粗匹配（如 `e0-0c-7f`、`98-b6-e9`、`58-bd-a3` 等）标出可能是 3DS 的主机；
3. 对在线主机探测 TCP：`5000`(FTPD)、`80/8080/8000/9000`(HTTP)、`4000`、`21`、**`15677`(旧 iPhone Duo 调试台)** 等；
4. UDP 探测 **`17491`（netloader 默认）**、`17463`（旧端口）、`17492`、`15678`（旧调试台），
   区分“有回包（服务在线）/ 端口关闭（ICMP 不可达）/ 无响应”；
5. 输出结论：最可能的 3DS IP、开放端口、netloader 是否可用、建议命令。

### 7.1 本次实测结论（2026-11-09）

| 项目 | 结果 |
| --- | --- |
| PC（本机） | `192.168.1.112/24`，网关 `192.168.1.1`，WLAN 网络 `MERCURY_7697` |
| 3DS | **`192.168.1.116`**，MAC `e0-0c-7f-71-b8-59`（任天堂 OUI，粗匹配命中） |
| ICMP | 通（`ping` 有回复，TTL=64） |
| 开放 TCP 端口 | **无**（5000/80/8080/8000/9000/4000/21/15677 全部关闭） |
| UDP 17491/17463/17492 | **无回包**（不在 HBL/netloader 界面时正常） |
| 3dslink 实测 | `Connection to 192.168.1.116 failed`（约 2.3s）→ netloader 当前不可用 |
| 旧调试台 15677/15678 | 未开放（BookShelf 项目本身没有该协议） |
| 另一台设备 `192.168.1.108` | MAC `08-ea-40-...`（非任天堂），TCP 5000 可连但 FTP/HTTP 均无应答，判断**不是** 3DS FTPD，忽略 |
| 结论 | 3DS 在线、WiFi 正常，但停在 HOME/普通程序界面：**扫码装 CIA 不受影响**（是 3DS 主动连 PC）；要推 3dsx 需先在 3DS 打开 HBL 的 netloader |

> 如果以后 3DS 上运行了 FTPD 类 homebrew（TCP 5000 会回 `220 ...` 横幅），
> 扫描器会明确报 “FTPD 在线”，此时可以用任意 FTP 客户端读写 3DS SD 卡。

---

## 8. 常见问题 FAQ

**Q1：能用 USB 数据线安装吗？**
不能。3DS 数据线只供电、不传数据，安装/调试必须走 WiFi（或用读卡器拷 SD 卡 + FBI 本地安装）。

**Q2：3DS 必须和电脑同一个 WiFi 吗？**
是，而且 3DS 只支持 **2.4GHz**；电脑连 5GHz、3DS 连 2.4GHz 时也要确认两者在**同一路由器/同一网段**（部分路由器双频分开会隔离，需关闭 AP 隔离或让电脑也连 2.4G）。

**Q3：电脑 IP 变了怎么办？**
服务每次启动都会打印当前 LAN IP 并生成新二维码，按新窗口扫即可。想固定 IP：路由器里给 PC 做 DHCP 静态绑定，或 `--ip` 手动指定（注意必须真实绑定在该网卡上）。

**Q4：FBI 扫二维码没反应 / 一直转圈？**
1. 先确认 PC 上 `serve_install.py` 窗口还开着；
2. 用手机/电脑浏览器打开 `http://<PC-IP>:8000/` 验证服务可访问（同一 WiFi 下用手机测最直接）；
3. 检查 Windows 防火墙入站 8000（见第 5 节）和路由器 AP 隔离；
4. 扫不出来就手动输入 URL（见 3.1）。

**Q5：FBI 提示签名无效 / 安装失败？**
- 3DS 必须已装 **Luma3DS 签名补丁**（自制 CIA 的前置条件）；
- CIA 没下载完整：对比安装页/服务窗口显示的大小，或重新打包后再装；
- SD 卡空间不足；或旧版系统/FBI 版本过旧。

**Q6：8000 端口被占用？**
改用 `--port 8001` 启动（3DS 侧 URL 端口随之变化，扫新二维码）；或 `netstat -ano | findstr :8000` 找到占用进程结束它。

**Q7：终端窗口中文乱码？**
`启动安装服务.bat` 里已执行 `chcp 65001`；仍乱码可换 Windows Terminal 打开，或改用命令行方式。乱码不影响服务功能（URL/二维码仍正确）。

**Q8：服务窗口关了，3DS 还能安装吗？**
不能，下载需要服务在跑。装完就可以关。

**Q9：这个服务安全吗？**
它**只读**地把 `dist` 目录通过局域网 HTTP 暴露出来，无密码、无上传能力；仅在家庭局域网使用，不要在公共/不可信网络长期开着。

**Q10：3DS 合盖/待机时能装吗？**
睡眠时 WiFi 会断，安装前请把 3DS 打开到 FBI 界面。

**Q11：更新会不会丢数据？**
覆盖安装同一个 Title ID 的 CIA 一般不会清掉 SD 卡上的书籍/设置类数据；但**卸载（uninstall）再装会**清数据，更新请直接覆盖装，不要先卸载。

**Q12：CIA 和 3DSX 有什么区别？**

| | CIA | 3DSX |
| --- | --- | --- |
| 安装方式 | FBI Remote Install 扫码/URL | HBL 运行，或 netloader 推送 |
| 快捷方式 | 有 HOME 图标 | 无（从 HBL 进） |
| 适合 | 日常使用/更新 | 快速调试新编译版本 |

---

## 9. 文件清单（本项目与 WiFi 安装/调试相关）

| 路径 | 作用 |
| --- | --- |
| `3dsbook\启动安装服务.bat` | 双击启动安装服务（窗口保持，端口 8000） |
| `3dsbook\tools\serve_install.py` | WiFi 安装/更新服务：HTTP 8000 + 终端二维码 + 安装页 |
| `3dsbook\tools\lan_scan_3ds.py` | 局域网 3DS 探测（ARP/OUI/端口/netloader） |
| `3dsbook\tools\push_3dsx.py` | 3dsx 真机调试推送（3dslink / netloader 预检） |
| `3dsbook\dist\install\安装二维码-BookShelf.png` | FBI 扫码安装二维码（≥600×600） |
| `3dsbook\dist\install\index.html` | 浏览器安装页（自动列出全部包） |
| `3dsbook\dist\install\lan_scan.json` | 最近一次局域网探测结果（JSON） |
| `3dsbook\dist\BookShelf-3DS.cia` | 3DS 安装包（主） |
| `3dsbook\dist\BookShelf-3DS.3dsx` | Homebrew Launcher 版 |

---

## 10. 实测记录（2026-11-09，本机）

| 测试 | 命令/方式 | 结果 |
| --- | --- | --- |
| 服务启动 | `启动安装服务.bat` | 绑定 `0.0.0.0:8000`，打印 IP/URL/二维码/产物，窗口保持 |
| HTTP 下载 CIA | `GET http://192.168.1.112:8000/BookShelf-3DS.cia` | `200`，`Content-Length=2847680`，与实际文件字节数一致 |
| HTTP 下载 3DSX | `GET .../BookShelf-3DS.3dsx` | `200`，`Content-Length=2979784`，一致 |
| 安装页 | `GET /` | `200`，`text/html`，含二维码 data URI 与全部包链接 |
| 包列表 API | `GET /api/packages` | `200`，JSON 列出 `BookShelf-3DS.cia`、`BookShelf-3DS.3dsx` |
| CORS | 响应头 | `Access-Control-Allow-Origin: *` |
| 404 | `GET /no-such-file.cia` | `404`（带 CORS 头） |
| 二维码 PNG | `dist\install\安装二维码-BookShelf.png` | `629×629` 黑白二维码，可扫码 |
| 终端二维码 | 启动窗口 | 直接打印 `██` 整块二维码（真控制台自动用更紧凑的半块字符） |
| 局域网探测 | `tools\lan_scan_3ds.py` | 3DS = `192.168.1.116`（任天堂 OUI），无开放端口、netloader 无响应 |
| 3dslink 推送 | `3dslink.exe -a 192.168.1.116 dist\BookShelf-3DS.3dsx` | `Connection to 192.168.1.116 failed`（3DS 不在 netloader 界面，2.3s 失败） |
| 防火墙 | `netsh advfirewall ...` | Public 网络、防火墙开启；已有 `C:\python314\python.exe` 入站放行规则 |

> 说明：上表的“CIA/3DSX 大小、修改时间”会随每次重新打包变化，安装服务页面会自动显示最新值，
> 本文件不写死这些数字（除本次实测记录外）。

---

## 附：命令速查

```bat
:: 1) 启动安装服务（双击也行）
cd /d .
python tools\serve_install.py

:: 2) 探测 3DS
python tools\lan_scan_3ds.py --json dist\install\lan_scan.json

:: 3) 推 3dsx 调试（3DS 需先打开 HBL -> netloader）
python tools\push_3dsx.py --ip 192.168.1.116

:: 4) 手动推（devkitPro 原生工具）
C:\devkitPro\tools\bin\3dslink.exe -a 192.168.1.116 dist\BookShelf-3DS.3dsx
```

---

## 11. 真机 FTPD 调试 / 文件传输（v1.3 新增）

如果 3DS 上装了 **FTPD**（TCP 5000，匿名登录），PC 可以直接读写 3DS SD 卡，用于快速部署与抓日志：

```bat
:: 自动发现 3DS（ARP + FTP 220 Hello! 横幅）
python .\tools\ftp_3ds.py discover

:: 列目录 / 拉取 debug.log、library、config、progress 与 SD 清单到 _hw/ftp_pull/
python .\tools\ftp_3ds.py ls /books
python .\tools\ftp_3ds.py pull-logs

:: 部署新版：3dsx -> /3ds/BookShelf-3DS.3dsx，cia -> /cia/BookShelf-3DS.cia
python .\tools\ftp_3ds.py deploy
```

注意：
- 3DS 同一时刻只能运行一个程序：FTPD 开着时不能跑阅读器。传完文件后关掉 FTPD，
  用 **HBL 运行 `/3ds/BookShelf-3DS.3dsx`**（最快）或 **FBI → SD → `/cia/BookShelf-3DS.cia` 安装**；
- 测完重新打开 FTPD，再跑一次 `pull-logs` 即可把新的 `debug.log` 拉到 PC 分析；
- FTPD 只能传文件，不能启动程序（3DS 系统限制）。

真机实测与日志分析见 `docs/REAL-DEVICE.md`。

---

## v1.7：软件内也有 WiFi 传书（不是安装通道）

上面介绍的是「FBI 扫码安装 CIA」的 PC 端安装服务。v1.7 起，**软件内部也带一个 WiFi 传书通道**：

- 3DS 打开 轻书架 → 书架 START 菜单 →「WiFi 传书（扫码）」；
- 3DS 上屏显示二维码 + `http://<3DS的IP>:8080/`，手机/电脑连同一 WiFi 扫码打开网页；
- 网页可上传 EPUB/TXT/CBZ/ZIP（→ `sdmc:/books/传书/`）和 MP3（→ `sdmc:/music/`），
  也可下载 SD 卡书库里的书；B 返回书架。

注意两者端口不同：**安装服务 8000**（PC 端，FBI 扫码装 CIA），**软件内传书 8080**（3DS 端）。
软件内传书的手机操作、接口、排障见 `docs/WIFI-TRANSFER.md`。
