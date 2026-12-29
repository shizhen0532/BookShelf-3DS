# BookShelf 3DS v1.8 · 扫描动画像素小人（art 交付说明）

本目录是 SD 卡扫描 Busy 画面「跟随进度条奔跑小人」的全部 art 资产与可复现管线。
最终帧已集成到 `gfx/chibi_0..9.png` + `gfx/chibi.t3s`，由 `source/chibi.c` 加载
`romfs:/gfx/chibi.t3x`（build.py 第 1 步 tex3ds `--atlas -f rgba4444` 生成）。

## 1. 交付帧（全部 128×116 RGBA，原生 64×58 整数 2×）

| 帧 | 文件 | 内容 |
|---|---|---|
| 0–7 | `gfx/chibi_0.png` … `chibi_7.png` | 侧视向右奔跑循环（8 帧无缝，0/8 同相） |
| 8 | `gfx/chibi_8.png` | 扫描完成「摔倒/睡着」姿（+Zzz） |
| 9 | `gfx/chibi_9.png` | 正面 idle |

- 原生 64×58 像素 → 纹理 128×116：`chibiNaturalHeight()=116.0f` ⇒ app.c 的
  `scale = 116.0f/nh = 1.0` ⇒ 每个 art 像素正好 2×2 屏幕像素，像素网格无插值。
- 每帧脚底贴图像底边、身体水平居中、帧尺寸一致（tex3ds atlas 要求）。
- 20 色共享调色板（`work/palette_v18.json`，取自用户参考：47×61 像素画 + 三视图）：
  深海军蓝描边 `#1a162e`、海军蓝/蓝渐变 `#133458→#265587→#26609d→#5362a2`、
  白/米白 `#f2eaec`/`#fcf7f9`、肤色 `#fcf1ed`/`#f3d7cd`、腮红 `#f2b9b6`。
- 角色特征：蓝渐变态长直发 + 呆毛、白色蕾丝女仆头饰（荷叶边）、鲸鱼鳍耳、
  海军蓝女仆裙、白围裙（鲸鱼图案）、大蓝眼、腮红、白色过膝袜 + 深色鞋。

## 2. ComfyUI 生成（本地，未用云端）

- 环境：ComfyUI Desktop 安装（`G:\Comfy-Desktop\ComfyUI-Installs\幻小络\ComfyUI`），
  headless 启动脚本 `tools/comfy_v18/start-comfy.ps1`（只白名单 `ComfyUI_IPAdapter_plus`，
  `--lowvram`；8GB 显存下 normal 模式会掉到 ~30s/step）。
- 模型：`animagine-xl-4.0.safetensors`（SDXL 动漫底模）、
  `ip-adapter-plus_sdxl_vit-h` + `CLIP-ViT-H-14`、`controlnet-union-sdxl-promax`（openpose）。
- 输入参考：三视图裁切（正面/侧视镜像）、还原的 47×61 像素画（`work/v18_ref_*.png`）。
- 姿势控制：`tools/comfy_v18/make_pose_sheet.py` 程序化绘制 COCO-18 OpenPose 骨架，
  4 列 × 2 行 @1024×1024（每格 256×512），2-bone IK 保证站姿脚踩地、
  8 帧跑姿相位连续、全身入格、头/脚留边。
- 工作流（4 次采样，均留 JSON + 原始 PNG）：
  - `workflow/run_sheet_180180.json` → `raw/run_sheet_180180.png`（初版 4×2@1024×512，脚被裁，弃用）
  - `workflow/run_sheet_180181.json` → `raw/run_sheet_180181.png`（4×2 竖版格，全身 OK，配色偏淡）
  - `workflow/run_sheet_180182.json` → `raw/run_sheet_180182.png`（最终设计参考：深蓝发/跨步更明显）
  - `workflow/fallen_180190.json` → `raw/fallen_180190.png`（睡姿参考）
  - `workflow/idle_180197.json` → `raw/idle_180197.png`（正面参考）
- 采样参数：SDXL 1024×1024（run sheet）`euler_ancestral`, 26 steps, CFG 5.5；
  IPAdapter（角色侧视参考, weight 0.85）+ ControlNet Union(openpose, strength 0.72)。

## 3. 后处理（确定性像素化）

`tools/comfy_v18/postprocess_v18.py` 已实现完整转换链：
切格 → 自适应白底 floodfill 去背 → 最大连通域 → bbox 统一高度 → BOX 缩放 →
共享 20 色语义重映射（按色相/明度把 AI 的蓝/白/肤色分配到参考调色板）→
2×2 多数表决降采样到原生 64×58 → 深色描边强制 → 整数 2× 放大。
（`work/post_v3_contact.png` 是 AI 方案像素化结果，用于对比评估。）

## 4. 为什么最终帧是「AI 设计参考 + 原生像素重绘」

一次性 SDXL 拼图在 58px 原生高度下会把五官/头饰糊成一团（见上面对比图），
无法满足「关键特征在 3DS 小尺寸下可辨认」+「8 帧无缝循环」+「像素网格精确」的验收。
因此最终帧由 `tools/comfy_v18/author_v18.py` 在原生 64×58 网格上确定性绘制：
以 ComfyUI 出图作为角色设计/配色/比例参考，按同一 20 色调色板、深色描边、
2× 整数放大输出，保证 3DS 上的清晰度与循环一致性。

## 5. 复现

```powershell
# 1) 启动本地 ComfyUI（低显存，本机 G 盘既有安装；脚本会自动找到安装目录）
powershell -ExecutionPolicy Bypass -File .\tools\comfy_v18\start-comfy.ps1
# 2) 生成骨架图 + 出图（原始 sheet 会落到 assets/comfy/v18/raw/）
python .\tools\comfy_v18\make_pose_sheet.py
python .\tools\comfy_v18\gen_v18.py --job run_sheet --seed 180182
#    可选：像素风 prompt 版本（v2_pixel 对比）
python .\tools\comfy_v18\gen_v18.py --job run_sheet --seed 180183 --style pixel
# 3) （可选）对 AI sheet 做像素化对比
python .\tools\comfy_v18\postprocess_v18.py --sheet assets\comfy\v18\raw\run_sheet_180182.png --tag v3
python .\tools\comfy_v18\make_ai_compare.py
# 4) 生成最终像素帧（写 work/frames_native + gfx 拷贝源）
python .\tools\comfy_v18\author_v18.py
# 5) 预览条带/GIF
python .\tools\comfy_v18\make_preview.py
```

## 5b. 可选 A/B：纯 AI 像素化版本（不计入交付）

`tools/comfy_v18/make_ai_compare.py` 把归档的 AI sheet 直接走像素化链路，
产出与正式帧同规格（128×116 RGBA / 64×58 原生网格）的备选帧：

- `ai_pixelated/v1_painterly/` — 普通动漫 prompt 的 sheet（`run_sheet_180182.png`）像素化
- `ai_pixelated/v2_pixel/` — 像素风 prompt 的 sheet（`run_sheet_pixel_180183.png`，workflow 同目录）像素化
- `ai_pixelated/ai_compare_strip.png` — 三行对比：正式交付帧 / v1 / v2（2× 浅底）
- `ai_pixelated/v1_run_loop.gif`、`v2_run_loop.gif` — 备选循环 GIF

结论：58px 原生高度下纯 AI 像素化仍无法保留五官/头饰细节（发团占据主要面积），
v2_pixel 的腿部跑姿更夸张但整体辨识度仍低于正式帧；正式交付仍用 §4 的混合方案。

## 5c. 可选 run 变体 v2（更大跨步/抬腿，等 Lead 决策）

`tools/comfy_v18/author_v18.py --variant v2` 生成一份更「跑起来」的 8 帧 run
（fallen/idle 不变、与正式版逐字节一致），输出在 `candidate_run_v2/`：

- `candidate_run_v2/frames_native/chibi_0..7.png` — 128×116 RGBA（同规格，未进 gfx/）
- `candidate_run_v2/frames_native_1x/chibi_0..7.png` — 64×58 原生
- `candidate_run_v2/run_v1_vs_v2_strip.png` — v1/v2 两行对比（2× 浅底）
- `candidate_run_v2/run_v1_vs_v2_loop.gif` — 左 v1 / 右 v2 循环对照 GIF
- `candidate_run_v2/run_v1_loop.gif` / `run_v2_loop.gif` — 各自循环 GIF（256×232）
- `candidate_run_v2/author_contact_6x_v2.png` — 6× 联系表（含 fallen/idle）

v2 改动：跨步 x 幅度 +8/-6 → +11/-6→-11；摆动腿抬升 2px → 6px；身体上下 bob
±1 → ±2px；腿长 16 → 20px；手臂改为与同侧腿反向摆动（更接近真人跑步）。
每帧仍保证恰好一只脚 lift=0（最低像素落在图像底行），0-7 相位连续。

**换帧步骤**（若 Lead 决定采用）：把 `candidate_run_v2/frames_native/chibi_0..7.png`
覆盖到 `gfx/chibi_0..7.png`（`gfx/chibi.t3s` 不变，10 帧顺序不变），重建即可。
回滚：`assets/comfy/v18/shipped_run_v1/chibi_0..7.png` 就是当前正式版。

## 6. 预览

- `preview/chibi_run_strip.png` — 8 帧奔跑循环条带（2×，浅色底）
- `preview/chibi_all_strip.png` — 8 run + fallen + idle 条带
- `preview/chibi_run_loop.gif` — 12.5fps 无缝循环 GIF（2×）
- `preview/chibi_contact_4x.png` — 4× 联系表（逐帧检查）
- `preview/chibi_idle_4x.png` / `chibi_fallen_4x.png` — 正面 idle / 摔倒特写
- `ai_pixelated/ai_compare_strip.png` — 正式帧 vs 纯 AI 像素化 A/B 对比

## 7. 已知风险

- 原生 58px 高度下脸部只有 ~6px 宽度，远看以「蓝发 + 白头饰 + 深蓝裙」剪影辨识为主；
  如需更大脸/更复杂细节需把原生高度提到 64px（纹理 128px，需同步改 chibi.h 的 116）。
- gfx 帧由 author_v18.py 生成而非 AI 直接像素化（原因见 §4）；AI 原始图与 workflow 已全部入库。
- 尚未跑 build.py/模拟器（由 Lead 独占）：需确认 tex3ds atlas 生成 512×512 RGBA4444、
  `C2D_SpriteSheetCount` 读到 10 帧、app.c 扫描段 640ms 周期手感。
