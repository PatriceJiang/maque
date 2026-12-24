# maque

| Platform | CI status |
|---|---|
| Linux x86_64 | [![Linux CI](https://img.shields.io/github/actions/workflow/status/PatriceJiang/maque/build.yml?branch=main&label=Linux)](https://github.com/PatriceJiang/maque/actions/workflows/build.yml) |
| Windows x64 | [![Windows CI](https://img.shields.io/github/actions/workflow/status/PatriceJiang/maque/build.yml?branch=main&label=Windows)](https://github.com/PatriceJiang/maque/actions/workflows/build.yml) |
| WASM / Emscripten | [![WASM CI](https://img.shields.io/github/actions/workflow/status/PatriceJiang/maque/build.yml?branch=main&label=WASM)](https://github.com/PatriceJiang/maque/actions/workflows/build.yml) |
| Android arm64-v8a | [![Android CI](https://img.shields.io/github/actions/workflow/status/PatriceJiang/maque/android.yml?branch=main&label=Android)](https://github.com/PatriceJiang/maque/actions/workflows/android.yml) |

麻雀虽小，五脏俱全。**maque 是一个"可被 AI 自主驱动与观测"的轻量游戏引擎**，
同时服务**嵌入式**与**独立游戏**，并以 **WASM/浏览器**为一等目标平台。

> 核心理念：**引擎就是一个"浏览器"，游戏就是一堆资源**。
> 宿主零游戏逻辑，入口就一句 `mq_run_scene("ball.scn")`；玩法全在 `.scn` + `.js`/`.lua` 资源里。

## 特性

- **多实例 / 零全局可变状态 / 插件化**（原生模块即 `.so`/`.dll`，跨边界 C ABI）。
- **反射中枢**：`schema/` 一处声明 → 生成 C++ 类型 / C ABI 描述符 / JSON / **JS·Lua 脚本绑定** / `.scn` JSON Schema / `.d.ts`。
- **schema = 目录**：一个文件一个模块（目录镜像 `modules/`），入口 `schema.yaml` 登记全部文件，
  文件间 `imports` 声明依赖（合并顺序 = 依赖优先的后序遍历；结构引用必须落在 import 闭包内）。
- **声明式接口绑定**：`api_list` 一次声明，生成 C++ 头 + JS/Lua 绑定（支持 MANUAL 头内联实现）；
  `control_list` 同时生成控制面注册表与类型化 MCP 工具。
- **脚本优先**：JS（QuickJS）/ Lua 5.4 / C++ native guest 三种后端（按脚本扩展名选择，可构建期裁剪）；
  同一套 schema 生成 API；帧边界 GC；**帧边界热重载**（按文件增量 + 原子替换 + 槽位不变；状态边界见 docs/14 §7）。
- **真实 WebGPU 渲染**（wgpu-native，`maque.renderer.v4`）：2D/UI 与 3D PBR（glTF/GLB 直读、
  蒙皮/动画/morph、阴影/IBL/后处理）、离屏渲染 + readback、交换链直呈；2D 动态图集与合批。
- **输入即数据**（docs/19）：SDL2 归一化指针/键盘/文本 → 确定性事件流 → 捕获/目标/冒泡分发 →
  **可录制、可回放、可注入**；UI 控件按 role 命中（引擎不认具体组件）。
- **确定性物理**：自研 2D 求解器 + 可选 **Rapier 2D** 后端（`-DMAQUE_PHYSICS_BACKEND=rapier`；固定步长/稳定排序；同一 C ABI，扩展接口 capability-gated）；**3D 物理**为独立模块 `maque.physics3d`（`-DMAQUE_PHYSICS3D_BACKEND=rapier`，Rapier3D，组件 `physics.RigidBody3D`/`Collider3D` + `physics3d_*` 脚本 API）。
- **快照 / 回滚 / 失步定位**：反射驱动二进制 codec + 快照池；逐帧世界校验和轨迹。
- **VFS**：`file/mem/zip/builtin/asset` 后端 + `res://` 资源根别名 + Android APK `asset://` +
  **http(s) 目录挂载**（libcurl：整局游戏可经 HTTP 加载）+ 直接 URL + 内容哈希校验；
  **图像解码** Wuffs，KTX2/Basis 由 basisu 转码。
- **键值存储 / 存档**：`storage.*` 脚本 API，模式可配（`file://`（默认 `<场景目录>/.maque`）/`mem://`/`http(s)://`/`ws(s)://`）
  + `(uid,session)` 命名空间；控制面可读写（AI/CI 可核对存档）。见 docs/25。
- **场景 → 图片**：`maque_player --shot out.png [--shot-frame N] scene.scn`（离屏渲染一张图；VSCode 预览插件在 `editors/vscode/`）。
- **资产管线**：导入 / 依赖图 / 拓扑序 / 校验 / 烘焙 / 打包 / dump JSON（内容寻址 ID）。
- **控制平面**：JSON-RPC domain.method + **MCP 包装**（tools/list、tools/call）→ AI/CI 可加载、
  逐帧驱动、注入输入、截帧、取校验和、热重载。
- **嵌入宿主接口**（`runtime/mq_host.h`）：主循环归宿主（浏览器 rAF / 自研循环）；
  `mq_host_scene_create` / `mq_host_step` / `mq_host_tick` 支持多实例并存且逐帧确定；WASM 目标见 `docs/plan-wasm.md`。
- **编辑器/AI 编辑面**：`Scene.get/set(dry_run)/spawn/destroy/save`（反射驱动，落盘可再次加载）。

## 快速开始

```bash
# 0) 准备依赖：node、wgpu-native 二进制与系统库（见下「依赖」）

# 1) 构建（codegen 是内置零依赖 C++23 工具，无需 npm install）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build

# 2) 测试
ctest --test-dir build --output-on-failure

# 3) 运行示例（加载 .scn + .js/.lua，经 WebGPU 渲染）
./build/samples/player/maque_player scenes/ball.scn        # 弹跳球（点击生成球）
./build/samples/player/maque_player scenes/sokoban/sokoban.scn   # 推箱子（WASD/箭头 · R 重开 · Z 撤销 · N 下一关）
./build/samples/player/maque_player scenes/td/menu.scn     # 小小塔防（场景组合：3 塔 / 4 敌人 / 3 关卡 + 全局脚本）
./build/samples/player/maque_player scenes/lua/lua.scn     # 同一份逻辑的 Lua 版弹跳球
./build/samples/player/maque_player samples/tank/tank.scn  # FC 坦克大战（Lua + scn 嵌套/prefab 复用示例）
./samples/jumps/run.sh                                     # 微信小游戏《跳一跳》3D 等距复刻（首页→游戏 · 蓄力起跳 · 完美连击 · 音效/存档）
```

> **`samples/tank/`**：场景组织/嵌套/prefab 复用示例（非标准模板；按游戏自身类型与需求取舍），
> 详见 `samples/tank/README.md`。
>
> **`samples/jumps/`**：480×800 竖屏 3D 等距跳跃游戏示例（双场景切换、prefab、存档与音效），
> 详见 `samples/jumps/README.md`。

### 示例浏览

| 场景 | 演示内容 |
|------|----------|
| `ball.scn` | 下落弹跳 + 点击生成（物理直觉、输入、确定性） |
| `sokoban/sokoban.scn` | **推箱子**：网格关卡、键盘驱动、撤销、关卡推进（JS） |
| `td/menu.scn` | **小小塔防**：菜单 + 3 关卡 + 3 塔/4 敌人独立 `.scn` + 全局脚本/全局状态（scn 组合示例） |
| `ui.scn` | UI 控件（按钮/进度条/滑杆/复选）与命中测试 |
| `ui_list/list.scn` | **ListView**：120 行大文本，滚轮/拖拽 + 滚动条 + 视口裁剪 |
| `ui_list/items.scn` | **ListView**：20 行 Button+Sprite+Label，滚动 + 视口裁剪 + 程序化边缘淡出 |
| `ui_list/fade.scn` | **ListView**：Percent 边缘 fade + 一次性 `content_alpha` 淡入 |
| `ui_list/fade_mix.scn` | **ListView fade 测试**：12 行 Sprite + Button + Label，Percent 上下边缘淡出 |
| `text/text.scn` | 文本：Label / TextLabel / RichText（富文本标记、换行、像素级精确） |
| `nodes/nodes.scn` | 节点/组件/事件/补间/定时器 API |
| `canvas/canvas.scn` | 画布与分辨率策略（同一 UI 适配不同窗口/显示器） |
| `lua/lua.scn` | Lua 脚本后端（与 JS 版**同一份语义**，世界演化逐帧一致） |
| `multilang/multilang.scn` | **多语言协作**：JS 玩法 + Lua AI，只通过事件总线互相调用 |
| `anim/` · `nav/` | 动画采样/物理粒子 · A* 导航与追踪 |

**Inspector（独立进程检查器，plans/17）**：

```bash
MAQUE_INSPECT=7777 ./build/samples/player/maque_player scenes/sokoban/sokoban.scn   # 游戏开端点（默认只读）
./build/samples/inspector/maque_inspector --connect 7777                          # attach（场景树/属性/控制台）
```

### 依赖

- 构建工具：CMake、Ninja，以及支持 C++23 的编译器（Linux 的 `<print>` 需要 GCC 14+ 或新版 Clang）。
- `node`：配置期打包内建 shader、生成绑定探针（**无需 `npm install`**；codegen 是内置零依赖 C++23 `maque_codegen`）。
- WebGPU：把匹配版本的 wgpu-native 二进制放入 `third_party/wgpu-native/lib/`（**二进制不入库**；
  当前版本 `v29.0.1.1`，Linux 取法见 `.github/workflows/build.yml`，Windows 见 `tools/win/fetch-deps.ps1`）。
- Linux 系统依赖（CI 同款）：`libsdl2-dev libcurl4-openssl-dev libwebsockets-dev libcap-dev
  zlib1g-dev libzstd-dev libfreetype-dev libharfbuzz-dev`，另需 `pkg-config`、`zstd`；
  缺失的可选库会让对应功能降级或关闭。
- 已 vendored：`quickjs-ng`、`lua`、`wuffs`、`basisu`、`libunibreak`、`imgui`、`spine-cpp`、`stb_vorbis`、`dr_mp3`、`tracy`。

### Windows 构建（clang-cl + ASan）

```powershell
# 一次性：取/构建第三方依赖（SDL2 · zlib-ng · zstd · freetype · libcurl · libwebsockets）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\fetch-deps.ps1

# 配置 + 构建 + 测试（默认 Debug + AddressSanitizer）
tools\win\build.cmd -RunTests
tools\win\build.cmd -NoSanitize -BuildType Release -RunTests   # 不带 ASan 的 Release
```

- 依赖装到 `.deps/dist`（**不入库**），并按同一 clang-cl + `/MD` 构建，避免运行时不匹配；
  `.deps/deps.cmake` 由脚本生成，根 CMake 自动 include。
- wgpu-native 用官方 Windows x64 MSVC 包（`wgpu_native.dll` + `.lib` 放入
  `third_party/wgpu-native/lib/`，**不入库**）。
- 细节与已知平台差异（UDS 仅 Linux、`wss://` 需要 TLS 版 lws、Windows 上模块不 `FreeLibrary` 等）
  见 [`docs/agent-reference.md`](docs/agent-reference.md)。

## 目录结构

```
modules/
  core/data       schema/ + C++23 maque_codegen → generated/（类型/API/绑定/控制面/ABI）
  core/           reflect / handle / module / profile / tracy
  api             引擎 API 实现 + 生成绑定
  runtime         引擎运行时（场景树、固定步循环、实例、快照）
  script          QuickJS / Lua 5.4 / C++ native 脚本后端
  render/gfx      WebGPU 渲染插件（mq_renderer_v4）
  platform · input · io · net · asset · image
  world           physics / physics3d / audio / nav
  anim            spine2d / dragonbones
  ui              canvas / imgui
  control · observability · math · data/persist
samples/          示例（player 是唯一宿主；另有 tank / jumps / spine / flappy 等）
android/          Android Studio 工程与模板（SDLActivity + scenes 全量 APK assets）
editors/vscode    .scn 预览插件（本地安装，见该目录 README）
scenes/           游戏资源示例（.scn + .js/.lua + 资源）
assets/builtin/   内建 shader/纹理（shaders/<name>/：一个 shader 一个目录 → 配置期打包）
third_party/      第三方源码（quickjs-ng、lua、wuffs、basisu、imgui、spine-cpp、tracy…）
docs/             设计文档（索引 docs/README.md）
plans/            各模块开发计划
tests/            端到端测试与测试数据
tools/            构建、导入、性能分析等工具
```

## 文档

- **用户指南（最佳实践）**：[`USER_GUIDE.md`](USER_GUIDE.md)：按“稳定面 → 场景/脚本/确定性 →
  渲染/资源/调试/测试/发布”的顺序给出可执行的做法与反模式。
- 设计文档系列：`docs/README.md`（根为 `docs/00-设计哲学与约束.md`）。
- 里程碑与路线图：`docs/milestones/00-路线图.md`。
- 模块开发计划：`plans/README.md`。
- 面向 AI 协作者：`AGENTS.md`；详细实现参考：`docs/agent-reference.md`。

## 状态

**平台**：Linux（GCC 14+/Clang）、**Windows x64**（clang-cl + Ninja）与 **Android arm64**
均为支持目标；Android Studio 模板、APK 场景打包和场景浏览器见 [`android/README.md`](android/README.md)。
WASM/浏览器目前是 P0 确定性构建（静态 null renderer，无可见画面），浏览器 WebGPU 直呈待实现。

M0–M5、M7、M8 与 P1（AI 五指标）已完成；未完成项（细节见
[`docs/milestones/README.md`](docs/milestones/README.md)）：

- **M6** 🟡 2D 物理默认自研确定性求解器，Rapier 2D 可选后端（`-DMAQUE_PHYSICS_BACKEND=rapier`）；
  3D 物理为独立模块，默认 stub，启用 `-DMAQUE_PHYSICS3D_BACKEND=rapier` 使用 Rapier3D
  （WASM/Android 保持 stub）。
- **M9** 🟡 帧边界热重载（脚本/场景，`Reload.*` + `dry_run`）与场景序列化/实例化已落地；编辑器壳待做。
- **P3（WASM/浏览器）** 🟡 浏览器 P0 确定性构建已接线（Emscripten toolchain、MEMFS 预载、静态 null renderer、
  多实例 checksum CI）；浏览器 WebGPU-only 直呈待实现，见 `docs/plan-wasm.md`。

回归：`ctest --test-dir build --output-on-failure`。测试数量随构建选项变化；涉及真实 GPU/窗口/字体的用例
需要相应环境（CI 只跑无需 GPU 的子集，见 `.github/workflows/build.yml`）。
