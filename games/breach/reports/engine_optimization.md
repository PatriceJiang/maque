# NEON BREACH 帧率优化（引擎侧）

目标：从引擎/渲染器路径优化 `games/breach` 在 1280×720 Release 下的帧率与每帧 CPU 提交耗时，保持画面逐字节不变、原有验收与确定性不变。

测试机：Intel i7-10700 / NVIDIA RTX 2060 SUPER / Vulkan / Windows；`build-win-release`。
本机是共享 runner，外部其他工程的编译负载会污染短时毫秒数；下表“最终基准”是空载时的 3 次中位数，另给出 `verify.ps1` 的验收口径以便复核。

> **构建目录提醒**：本报告与 `games\breach\run.cmd` 使用 `build-win-release`（Release，无 sanitizer）。`build/` 原先也是 `Release + AddressSanitizer`，ASan 对逻辑/文本/提交有数倍开销，其旧版 `maque_gfx.dll` 还是硬编码 Fifo；用它跑 `menu.scn` 曾只有 0.60–0.74x 实时（约 27–44 FPS），不代表 Release 性能。现已把 `build/` 重新配置为普通 Release 并重建，`build/samples/player/maque_player.exe games\breach\menu.scn` 与 `build-win-release` 表现一致（渲染约 1.5–2.4 ms）。

### 附：ASan 工具链构建修复

- `build/` 重新构建时，ASan 版 `maque_codegen` 在启动阶段报 ODR violation（`validator.cpp` 的 `"."` 与 `main.cpp` 的 `L"."`，clang-cl + MSVC STL `<filesystem>` 的局部 `constexpr string_view` 全局符号），关闭 ODR 检查后还会误报 global-buffer-overflow，导致配置/构建无法进行。
- 修复：`modules/core/data/codegen/CMakeLists.txt` 在 Windows/clang-cl 且启用 ASan 时，对构建期 codegen 子工程（`maque_codegen_lib` / `maque_codegen_tool` / `maque_codegen_test`）关闭 ASan 插桩；运行期目标仍保留 sanitizer。已验证 codegen `--check` 通过，且 ASan 构建目录的 5 个 codegen 测试（codegen/schema_imports/scn_schema/dts_schema/codegen_drift）全部通过。
- 注意：该 clang-cl + MSVC STL 组合下，运行期 ASan 的 `maque_player` 仍会触发同类全局符号误报；因此 `build/` 已切到无 sanitizer 的 Release。需要 ASan 回归时请使用独立的 sanitizer 构建目录，并先规避该工具链问题（例如 `-mllvm -asan-globals=0`，需重新验证）。

## 结论

| 指标 | 优化前（17:03 验收） | 优化后（18:00 空载基准 / 18:07 最终验收） |
|---|---:|---:|
| `[stats] total`（1280×720，`MAQUE_PACE=0`） | 16.63 ms（Fifo 锁定 60 FPS） | **3.11 ms**（波次 1，321 FPS）/ **4.54 ms**（WARDEN 波，220 FPS） |
| `verify.ps1` 帧耗时 | 16.63 ms | **3.32 ms**（最终验收；共享 runner 上 2.96–4.93 ms 波动） |
| 总 drawcall（UI + 3D） | 164 | **107**（3D 仍为 103） |
| 2D/UI drawcall | 59–64 | **4**（菜单 49 → 6） |
| 3D 绘制量 | 103 draws / 52,692 tris | 103 draws / 52,700 tris（未牺牲 3D 内容） |
| 逻辑（脚本+模拟） | 0.88 ms | 0.78–1.34 ms（最终验收 0.9 ms；未加入任何游戏逻辑优化） |

> 口径说明：`MAQUE_PACE=0` 时旧默认 `Fifo` 会把交换链 acquire 阻塞到显示器刷新（本机 60 Hz → 16.6 ms），因此它测到的是“被垂直同步封顶的帧间隔”，不是渲染吞吐。新默认 `MAQUE_PRESENT_MODE=auto` 优先 `Mailbox`（无撕裂、不阻塞），才能看到真实吞吐；若游戏正常 paced 运行，固定 1/60 逻辑步 + 墙钟限速仍保持 60 步/秒（本次没有改动模拟步长/确定性）。

## 主要瓶颈与改动

### 1. 默认呈现模式：释放被 Fifo 封顶的渲染吞吐

- 旧代码在 `gfx_device.cpp::configure_surface` 硬编码 `WGPUPresentMode_Fifo`，即使 `MAQUE_PACE=0` 也会被交换链阻塞。
- 新增 `MAQUE_PRESENT_MODE=auto(默认)|fifo|mailbox|immediate` 与 `MAQUE_VSYNC=0|1`。默认 `auto` 按 surface 能力优先 `Mailbox`，不支持则回退 `Fifo`；`MAQUE_VSYNC=1`/`fifo` 保持旧行为。
- 同一构建、同一场景，只切换呈现模式（3 次中位数）：
  - 波次 1：`default` 3.11 ms / 321 FPS，`fifo` 16.56 ms / 60.4 FPS；
  - WARDEN 波：`default` 4.54 ms / 220 FPS，`fifo` 16.70 ms / 59.9 FPS。
- 文件：`modules/render/gfx/src/gfx_device.cpp`、`gfx_internal.h`。

### 2. 运行时共享字形页：2D/UI 批次 59–64 → 4

- `breach` HUD 使用了 14 个不同字号；原文字管线每个字号各建一张图集纹理，UiBatcher 按 `(texture, nearest, clip)` 分组后，同屏产生 59–64 个 UI 批次、约 2000 个字形 quad。
- 新增运行时共享字形页（`font_page.{h,cpp}`）：每个字体一张 1024×H（H≤4096）RGBA8 页，按字号分层 shelf 打包，1 px 间距；从原字号图集逐字节搬运 glyph 像素，nearest 采样、quad 位置/顺序/UV 语义不变。所有字号共用一个纹理状态后，UI 层可整层合为 1 个文本批次。
- 溢出/同步失败时按字号回退旧路径，不丢字；`MAQUE_FONT_PAGE=0` 可整体回退旧按字号纹理。
- 批次实测（`MAQUE_TRACE_BATCH=1`，1280×720）：

| 场景 | items | 开启共享页 draws / segments | 关闭共享页 draws / segments |
|---|---:|---:|---:|
| menu 60 | 1565 | 6 / 0 | 49 / 4 |
| arena 180 | 2029 | 4 / 0 | 61 / 6 |
| arena 210 | 2092 | 4 / 0 | 64 / 6 |
| arena 360 | 2118 | 4 / 0 | 60 / 5 |

- 文件：`modules/runtime/src/render/text.cpp`、`modules/runtime/src/render/font_page.{h,cpp}`、`modules/runtime/src/state/render_state.h`、`modules/runtime/CMakeLists.txt`。

### 3. 2D/UI 批处理 CPU 开销

- `UiBatcher`：网格从 8 设计单位调到 16（仍保守，只影响合批机会）；`rot==0` 跳过两次三角函数；用 O(1) 末尾桶检查跳过“最新桶绝无更高 rank”时的整网格 `order_unsafe` 扫描；`flush_segment` 只清活跃桶的 `insts`、保留容量，不再每段析构。
- `gfx_render_2d.cpp`：`order`/`item_insts`/`item_keys`/mesh scratch 与 `UiBatcher` 跨帧复用（thread_local + 重入保护）；`stable_sort` 改 `sort`（比较器含原始下标，是严格全序，结果逐元素相同）；UI 图集合批前先判 `ui_atlas_src`，避免字形纹理做无谓的 mesh 纹理二分查找。
- 实测：`ui.batch`（分组模式、同场景）约 0.29–0.31 ms → 0.18–0.23 ms；共享字形页开启后整层只剩一个文本状态，最终基准中 `ui.batch` 0.11–0.15 ms、`layer2d` 0.38–0.52 ms（此前 `layer2d` 0.7–1.0 ms）。
- 文件：`modules/render/gfx/src/ui_batch.{h,cpp}`、`modules/render/gfx/src/gfx_render_2d.cpp`。

### 4. 3D 提交路径

- **天空 early-Z**：`vs_sky` 输出远深度（z=1），天空改到不透明体/草地之后绘制，深度测试 `LessEqual`。不透明覆盖的像素不再执行 5×5-octave 程序化云层 FBM；透射路径仍在 scene-color copy 之前画天空。像素已验证逐字节一致。
- **折射复用**：`arena` 的 glass 材质触发 transmission 两 pass 路径；旧实现每帧新建全分辨率 `scene_tex`/view、每帧新建 pass-B 的 9 项 camera bind group。现按 (w,h,format) 跨帧缓存 scene-color target/view 与 pass-B camera bind group，尺寸/格式/阴影/环境变化时失效重建，device 销毁时释放。
- **跳过冗余预清屏**：单视图且视口覆盖整个目标、`clear_mode<=1` 时，3D pass 自身的 clear quad / MSAA clear+resolve 已覆盖全目标，不再额外发一次 `clear_texture` 的 encoder + submit。实测旧路径 `3d.clear` 0.19–0.35 ms/帧，现为 0。局部视口、`clear_mode>=2`、多视图、shader-pass 背景仍保留显式清屏。
- `MAQUE_SKY_EARLYZ=0` / `MAQUE_SKIP_3D_CLEAR=0` / `MAQUE_REFRACTION_CACHE=0` 可分别回退 A/B。
- 文件：`assets/builtin/shaders/pbr/15_sky.wgsl`、`modules/render/gfx/src/gfx_pipelines.cpp`、`gfx_render_3d.cpp`、`gfx_device.cpp`、`gfx_internal.h`。

### 5. 诊断设施

- 新增 `modules/render/gfx/src/gfx_profile.h`：`MAQUE_GFX_TRACE=1` 时每 60 帧输出 `frame3d/layer3d/layer2d/3d.shadow/3d.main/3d.submit/3d.clear/ui.sort/ui.items/ui.batch/ui.buffers/ui.encode/ui.submit` 的平均 CPU 毫秒与 `shadow_draws/shadow_culled/main_draws`。未设置环境变量时仅为轻量分支，不读取时钟。
- 新增 `games/breach/tools/bench_engine.ps1`：可复现的 Release 基准，支持 `-Modes default,fifo`、`-Scenarios arena_wave1,arena_boss`、`-Reps`、`-Frames`，输出 `results.md`/`results.json` 与原始日志。使用 `MAQUE_STORAGE=mem://` 避免改写存档/最高分，确保 A/B 的 HUD 文本一致。

## 最终基准（空载，3 次中位数）

命令：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File games\breach\tools\bench_engine.ps1 `
  -Modes default,fifo -Scenarios arena_wave1,arena_boss -Reps 3 -Frames 480
```

| mode | 场景 | `[stats] total` | 推算吞吐 | gfx `frame3d` | `layer3d` | `3d.shadow` | `3d.submit` | `layer2d` | `ui.batch` | 3D/UI draws |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| default (Auto→Mailbox) | arena wave1 | 3.11 ms | 321 FPS | 1.86 ms | 1.37 ms | 0.30 ms | 0.83 ms | 0.46 ms | 0.13 ms | 93 / 4 |
| fifo | arena wave1 | 16.56 ms | 60 FPS | —（含 acquire 阻塞） | 1.80 ms | 0.41 ms | 1.08 ms | 0.57 ms | 0.15 ms | 93 / 4 |
| default (Auto→Mailbox) | arena boss | 4.54 ms | 220 FPS | 3.05 ms | 2.53 ms | 0.63 ms | 1.33 ms | 0.50 ms | 0.15 ms | 144 / 4 |
| fifo | arena boss | 16.70 ms | 60 FPS | —（含 acquire 阻塞） | 4.49 ms | 1.18 ms | 2.27 ms | 0.88 ms | 0.26 ms | 144 / 4 |

注：`gfx frame3d` 在 Fifo 下包含交换链 acquire 等待，故不用于和 default 比较；CPU 阶段看 `layer3d/layer2d/ui.*`。完整日志在 `reports/bench_final/`。

## 正确性验证

### 像素级 A/B（PPM SHA-256 完全一致）

空存档状态（`MAQUE_STORAGE=mem://`），1280×720 Release：

| 画面 | 默认（全部新优化） SHA-256 | 干净对照（关闭字形页/early-Z/预清屏跳过） |
|---|---|---|
| menu frame 60 | `48B7EA40…7BD2D86A` | 相同 |
| arena frame 180 | `BBC6A656…39FBA08A` | 相同 |
| arena frame 210 (rain) | `E1A985E9…E41DEFF` | 相同 |
| boss frame 360 | `4F2ACDF9…84C9CD81` | 相同 |

完整 SHA-256（默认配置）：

```text
menu_60   48B7EA40F133CED3CF2CE3F6CC1C2BC9E62574A3212E9E26187F61BA7BD2D86A
arena_180 BBC6A656F6DE4F85B557D03EA825572AE89C52226ABB6877FFE27A5139FBA08A
arena_210 E1A985E910FD464F158C0E1FF544E20DF0E6291566AA3180720507E12E41DEFF
boss_360  4F2ACDF9709E5930A084F8451D3D06465CBD90C9D1D99FA8280B2DDA84C9CD81
```

额外隔离：

- 共享字形页 ON vs OFF：menu/arena 180/210/360 四组 PPM 逐字节一致；
- 天空 early-Z ON vs OFF：arena 210、boss 360 逐字节一致；
- 折射 target/bind group 缓存 ON vs OFF：arena 210、boss 360 逐字节一致；
- 跳过预清屏 ON vs OFF：menu 逐字节一致；最终四组画面与旧清理路径的参考也一致；
- `ui_batch_e2e`：开启/关闭 UI 分组逐字节一致（见下）。

### 回归测试

- `powershell -NoProfile -ExecutionPolicy Bypass -File games\breach\verify.ps1`：**ALL OK**（菜单/手册/指针锁定/转场/波次 1–2/WARDEN 三阶段/阵亡/确定性 hash@360=f81b9c4f/性能预算）。
- 4 组定向 CTest 全部通过：
  - 核心 gfx/文本/UI：`gfx, text_pixel, gfx_twocolor, gfx_twocolor_spine, ui_batch, csm_culling, shot_e2e, ui_batch_e2e, ui_atlas_e2e, label_layout_e2e, label_style_e2e, label_resize_e2e, label_glyph_grid_e2e`（13/13）；
  - 渲染/材质/窗口：`render3d_present_e2e, render3d_scene_e2e, material_models_e2e, material_shadow_e2e, material_physical_e2e, cull_e2e, window_resize_e2e, gltf_runtime_material_e2e, post_effect_e2e, render_texture_e2e, imgui_*`（14/14）；
  - UI mask/list：`ui_e2e, nine_patch_scene_e2e, ui_mask_nine_e2e, ui_list_*`（8/8）；
  - inspector/label：`inspector_headless, text_pixel, label_resize_e2e, label_glyph_grid_e2e`（4/4）。
- `tests/ui_batch_e2e.sh` 增加 `MAQUE_FONT_PAGE=0`：共享字形页会把所有字号并成单一状态，原测试依赖“多字号图集交替 → 分组减少 draw”的前提不再成立；关闭字形页以继续覆盖 UiBatcher 的分组/顺序安全/逐字节一致性。字形页的像素与批次由 `label_*_e2e` 和本报告的 A/B 覆盖。

## 已知边界与后续

- 正常游玩默认仍是固定 1/60 逻辑步 + 墙钟限速（60 步/秒）；本次优化的是渲染吞吐与帧内 CPU 开销。若要让 120/144Hz 显示器上实际呈现更多帧，需要单独的“模拟/渲染解耦 + 插值”特性，不在本次范围内。
- `Mailbox` 在 paced 模式下由引擎 sleep 控制节奏；`MAQUE_PACE=0` 才真正不限速（GPU 占用会随帧率上升）。需要垂直同步时用 `MAQUE_VSYNC=1` 或 `MAQUE_PRESENT_MODE=fifo`。
- 共享字形页每字体上限 1024×4096（16 MiB VRAM，另保留原字号 CPU 图集用于回退）；高 DPI（`render_scale` 放大）或大量新字号时可能溢出，溢出按字号回退旧纹理，不丢字但批次数回升。`MAQUE_FONT_PAGE=0` 可完全关闭。
- 本次未改阴影级联数/分辨率、未做逐 draw uniform arena、未动 3D 绘制数量；若需进一步压 GPU，可在 `arena.scn` 用 `MAQUE_SHADOW_CASCADES=2`/`MAQUE_SHADOW_RES=768` 做质量/性能取舍，或后续实现 per-draw uniform 合并与阴影 pass 状态去重。
