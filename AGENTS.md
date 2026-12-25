# AGENTS.md — 面向 AI 协作者

maque 是 **"引擎即浏览器、游戏即资源"** 的轻量游戏引擎（C++23，WASM/浏览器为一等目标）。
本文件只保留每次都需要的高信号：工作原则、构建/测试命令、硬约定和架构入口。
人读概览见 [`README.md`](README.md)，设计索引见 [`docs/README.md`](docs/README.md)，
使用指南见 [`USER_GUIDE.md`](USER_GUIDE.md)，自动生成 API 见
[`modules/core/data/generated/API.md`](modules/core/data/generated/API.md)。
具体环境变量、功能细节和历史坑按需查 [`docs/agent-reference.md`](docs/agent-reference.md)；不要凭记忆猜接口。

## 工作原则

- **先核对实现**：改代码或写场景前，读相关源码、文档和测试；本文件不替代它们。
- **示例不是标准**：`samples/` 与 `scenes/` 只是示例，不存在通用"标杆"或标准结构。
  场景组织、脚本划分、性能目标按**游戏自身类型与需求**决定，不要照搬某个示例（包括 tank）。
- **最小改动**：只改与任务相关的文件；不做无关重构或注释。
- **单一真相**：公开接口只声明在 `modules/core/data/schema/`；不要手改生成物或 shim 头。
- **有证据收尾**：跑对应 `ctest`；内存/崩溃/性能类 bug 必须建档（见下）。
- **做游戏/样例先过流程**：新游戏、新样例或大改玩法前，先按
  [`docs/38-游戏开发协作流程与验收清单.md`](docs/38-游戏开发协作流程与验收清单.md) 写验收单、做最小可玩切片、
  冻结 prefab/场景结构，再批量打磨与补测试/文档，减少返工与大输出消耗。

## 构建与测试

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
./build/samples/player/maque_player scenes/ball.scn

# codegen / schema 校验
./build/modules/core/data/codegen/maque_codegen --schema modules/core/data/schema --check
```

- `-DMAQUE_BUILD_TESTS=ON|OFF` 控制测试（默认 ON）。
- WASM（需 emsdk；正式浏览器渲染只支持 WebGPU，P0 是 headless 确定性门，详见
  [`docs/plan-wasm.md`](docs/plan-wasm.md)）：
  ```bash
  emcmake cmake -S . -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release -DMAQUE_WASM=ON
  cmake --build build-wasm --target maque_web --parallel
  node tests/wasm_p0_smoke.mjs "$PWD/build-wasm/samples/web/maque_web.mjs" /scenes/anim/anim.scn 60
  ```
- Android：`sh android/setup-deps.sh`，再 `cd android && ./gradlew :app:assembleDebug`；详见
  [`android/README.md`](android/README.md)。
- Windows（clang-cl + Ninja）：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\fetch-deps.ps1`，
  再 `tools\win\build.cmd [-RunTests]`；**切勿加载 `vcvars64.bat`**（会让 CMake 挂起）。
- ASan（Linux）：`cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMAQUE_SANITIZE=address,undefined`；
  跑测试时加 `ASAN_OPTIONS=detect_leaks=0:verify_asan_link_order=0`。
- 单测临时目录用 `tests/maque_test_fs.h` 的 `maque_test_setup_dir()`；e2e 脚本用
  `tests/maque_python.sh` 取 `$PY`。
- 各平台细节、诊断开关、性能剖析（Tracy/perf）等见 [`docs/agent-reference.md`](docs/agent-reference.md)。

## 硬约定（改代码前先读）

1. **语言**：C++23；纯 C 模块用 C11。
2. **输出**：用 `std::print`（`#include <print>`），不要 `std::printf`；stderr 用 `std::print(stderr, ...)`。
3. **跨模块接口**：只走 C ABI（`extern "C"` + 版本化 vtable）；禁跨边界异常/RTTI/STL；
   分配者释放；用句柄 `{index,generation}`，不暴露裸指针。
4. **无全局可变状态**：支持多实例，状态归实例所有。
5. **确定性**：模拟单线程、固定步长、引擎 RNG、帧内不发异步；脚本 cycle GC 仅在帧边界。
6. **生成物入库**：`modules/core/data/generated/` 是交付物（含 `API.md`/`TYPES.md`）；
   `build/`、`third_party/wgpu-native/lib/*` 不入库。改 `schema/` 后重新生成并提交。
7. **唯一宿主**：`samples/player`；`samples/**` 不再自带 `main.cpp`，游戏逻辑放在 `.scn`/脚本资源。
8. **Bug 建档**：内存/崩溃/性能类 bug 必须写 `docs/bugs/NNN-短名.md` 并登记到
   `docs/bugs/README.md`；模板和必填字段见该 README。

## 架构入口

| 位置 | 职责 | 先看 |
|------|------|------|
| `modules/core/data/schema/` → `generated/` | 类型/API/控制面/事件/模块 ABI 的声明与生成 | [`docs/21`](docs/21-接口声明与绑定生成.md) |
| `modules/core/reflect` · `data/persist` · `core/module` | 反射、持久化、模块宿主 | [`docs/02`](docs/02-模块系统-ABI与多实例.md)、[`docs/06`](docs/06-反射与代码生成.md) |
| `modules/runtime` | 加载 `.scn`、固定步长循环、场景树与实例 | [`docs/12`](docs/12-场景与世界.md)、[`docs/20`](docs/20-运行时与资源模型.md)、[`docs/32`](docs/32-场景实例与事件作用域.md) |
| `modules/api` · `modules/script` | 脚本可见 API 与 JS/Lua 后端 | [`docs/14`](docs/14-脚本.md)、[`docs/34`](docs/34-脚本模块与实例上下文.md) |
| `modules/render/{gfx,null,text}` | WebGPU 渲染、2D/3D、PBR、文字 | [`docs/13`](docs/13-渲染（WebGPU）.md) |
| `modules/{platform,input,io,net}` | 平台、输入（含模拟器）、VFS/存储、网络 | [`docs/04`](docs/04-虚拟文件系统与多协议.md)、[`docs/19`](docs/19-输入与事件分发系统.md) |
| `modules/world/{physics,physics3d,audio,nav}` | 2D/3D 物理、音频、导航 | [`docs/15`](docs/15-动画物理粒子.md)、[`docs/30`](docs/30-音频集成方案.md) |
| `modules/anim` · `modules/ui` · `modules/image` | Spine/DragonBones、Canvas/ImGui、图像 | [`docs/36`](docs/36-DragonBones运行时接入.md)、[`docs/28`](docs/28-ImGui调试面板.md) |
| `modules/control` · `modules/observability` | 控制面（AI/Inspector）与诊断 | [`docs/11`](docs/11-控制平面与AI接口.md)、[`docs/09`](docs/09-可观测性与诊断.md) |
| `samples/player` · `scenes/` · `assets/builtin/` | 唯一宿主、示例资源、内建 shader/纹理 | [`README.md`](README.md)、[`USER_GUIDE.md`](USER_GUIDE.md) |

- 场景模型是**节点树 + 组件**，没有 ECS/archetype/系统调度；每帧经 `Scene::update_world()` 累积变换。
- 高基数/逐帧系统直接读组件 struct；`mq_reflect_field` 只用于自定义组件、脚本按名访问、序列化和编辑器。
- 改接口只改 `schema/`，不要改 `generated/` 或 shim 头；`ctest -R codegen_drift` 校验漂移。
- 3D/glTF/材质/后效/性能分析等细节见 [`docs/agent-reference.md`](docs/agent-reference.md) 以及 `docs/`、`plans/`。

## 常见改动怎么做

- **加数据类型/组件**：编辑 `modules/core/data/schema/<区>/<模块>.yaml` 的 `class_list` → 重新构建自动生成。
- **加引擎脚本 API**：在 `api_list` 加 `fn/args/returns`；实现放 `modules/api/src/`（或用 `manual:` 头文件内联）。
- **加控制面方法**：在 `control_list` 加一条 + 实现 `mq_control_<Domain>_<method>`。
- **加模块 ABI**：在 `module_abi.fns` / `structs` / `enums` / `macros` 加声明；尺寸/偏移由静态断言守卫。
- **加模块**：`modules/<area>/<name>/`（`include/ src/ tests/ CMakeLists.txt`）→ 根 `CMakeLists.txt` 加
  `add_subdirectory`，挂 `add_test`。
- **加/改测试**：模块自带独立单测（`CHECK` 宏 + CTest）；e2e 场景测试放 `tests/` 并复用现有脚本约定。

## 调试、文档与提交

- 测试：`ctest --test-dir build --output-on-failure`；格式/静态检查用 `.clang-format`、`.clang-tidy`。
- 诊断环境变量很多（如 `MAQUE_TRACE_STARTUP`、`MAQUE_TRACE_STATS`、`MAQUE_RENDER3D_INFO`），按需查参考，
  不要把开关硬编码进逻辑。
- 文档地图：[`docs/README.md`](docs/README.md)（设计/架构）、[`docs/bugs/README.md`](docs/bugs/README.md)、
  [`plans/README.md`](plans/README.md)、[`modules/core/data/generated/API.md`](modules/core/data/generated/API.md)。
- 详细实现笔记与历史坑：[`docs/agent-reference.md`](docs/agent-reference.md)（按需读，非每次必读）。
