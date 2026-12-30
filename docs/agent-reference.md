# AI 协作者详细参考（按需查阅）

> 本文件由根 `AGENTS.md` 的细节段落移出，避免每次自动注入消耗上下文。
> 只在需要具体开关、功能细节或历史注记时按章节查阅；实现以源码、测试与 `docs/` 为准。
> `samples/` 与 `scenes/` 只是示例：不存在通用“标杆”，按游戏自身类型和需求取舍。

maque 是一个以 **"引擎即浏览器、游戏即资源"** 为核心理念的轻量游戏引擎（C++23）。

## 构建与测试（务必用这些命令）

```bash
# 构建（Ninja；codegen 已由零依赖 C++23 maque_codegen 内置，无需 npm install）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build

# 全部测试（CTest）
ctest --test-dir build --output-on-failure

# 只跑 codegen 校验（schema 目录/import/尺寸/引用）
./build/modules/core/data/codegen/maque_codegen --schema modules/core/data/schema --check
# （兼容别名：cd modules/core/data && node parser.js --check）

# 运行示例
./build/samples/player/maque_player scenes/ball.scn
```

- `-DMAQUE_BUILD_TESTS=ON|OFF` 控制测试（默认 ON）。

### WASM / 浏览器（P0）

```bash
# 先 source emsdk_env.sh；必须用 SDK 官方 toolchain，不要用宿主 clang 冒充
emcmake cmake -S . -B build-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DMAQUE_WASM=ON
cmake --build build-wasm --target maque_web --parallel
node tests/wasm_p0_smoke.mjs "$PWD/build-wasm/samples/web/maque_web.mjs" \
  /scenes/anim/anim.scn 60
```

- P0 是 **headless 确定性门**：静态 null renderer + MEMFS 预载，验证场景/QuickJS/物理/checksum；
  页面入口在 `build-wasm/samples/web/index.html`，必须通过 HTTP(S) 打开。
- 正式浏览器渲染 **只支持 WebGPU**：P1 使用 `emdawnwebgpu` canvas 直呈；不做 WebGL、
  SDL_Renderer 或 CPU 软件光栅回退。完整状态见 `docs/plan-wasm.md`。
- 本机无 emsdk 时可用 `-DMAQUE_HEADLESS_STUBS=ON -DMAQUE_TRACY=OFF -DMAQUE_ENABLE_LUA=OFF`
  编译相同 stub/null 后端，但这不等价于真实 WASM 构建；真实门在 GitHub Actions 的 `wasm` job。

### Android（arm64-v8a）

```bash
# 首次：固定 SDL2 源码 + 下载/校验 wgpu-native Android .so（ABI 由 MAQUE_ABIS 选，默认 arm64-v8a）
sh android/setup-deps.sh
cd android && ./gradlew :app:assembleDebug
```

- Android Studio 工程与全部平台模板只放在 `android/`；默认把仓库 `scenes/` 的全部内容作为
  APK assets 根，并在构建期生成 `maque/scenes.json`。
- 场景路径使用 `asset://<相对路径>`：VFS 后端经 SDL RWops 读取 APK AssetManager，运行时仍以
  场景目录为资源根。不要把 assets 解压复制到可写目录。
- Android 静态链接 gfx（仍复用 `mq_module_query` ABI）。SDL SurfaceView 只管输入/生命周期，独立
  Render SurfaceView 专供 wgpu；真机默认 `render_scale=1` 直接绘制到全尺寸 ANativeWindow swapchain，
  只有渲染目标与 surface 分辨率不同时才经 blit shader 缩放（纯 GPU）。acquired texture 必须在
  `wgpuSurfacePresent` **之后**释放，Surface 变化按句柄 reattach。AVD 因 wgpu-native WSI
  acquire timeout 按 `ro.kernel.qemu` 明确回退 ANativeWindow CPU 提交（自动窗口分辨率、约 15Hz），仅用于功能调试。
- Android 默认不 `SDL_StartTextInput`，避免启动即弹 IME；文本输入场景显式设 `MAQUE_TEXT_INPUT=1`。
- 当前模板固定 `arm64-v8a`、SDK 35、NDK r27d；完整依赖和构建命令见 `android/README.md`。

### Windows（clang-cl + Ninja；完整支持）

```powershell
# ① 一次性：取第三方依赖（SDL2 / zlib-ng / zstd / freetype / harfbuzz / libcurl / libwebsockets）
#    下载源码 → 用同一 clang-cl 构建 → 装到 .deps/dist → 生成 .deps/deps.cmake + 自检
powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\fetch-deps.ps1

# ② 配置 + 构建 + 测试（一条命令；默认 Debug + ASan）
tools\win\build.cmd                 # 配置 + 构建
tools\win\build.cmd -RunTests       # 再跑 ctest
tools\win\build.cmd -NoSanitize -BuildType Release -RunTests   # 不带 ASan 的 Release

# 或手工（等价）：
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Debug `
      -DCMAKE_C_COMPILER="C:/Program Files/LLVM/bin/clang-cl.exe" `
      -DCMAKE_CXX_COMPILER="C:/Program Files/LLVM/bin/clang-cl.exe" -DMAQUE_SANITIZE=address
cmake --build build-win
ctest --test-dir build-win --timeout 120 --output-on-failure
```

- **切勿加载 `vcvars64.bat`**：它会把 PATH 指向 VS 自带的 clang-cl 19.x，并让 CMake 的
  `Detecting CXX compiler ABI info` **永久挂起**（已实测）。CMake 会自行定位 MSVC/Windows SDK。
- **Clang 版本下限**：VS 2026（MSVC 14.52）的 STL 要求 Clang ≥ 22，否则 `yvals_core.h` 报
  `error STL1000: Unexpected compiler version, expected Clang 22 or newer`（`clang-cl 20.1.8`
  在 `windows-2025` runner 上构建 harfbuzz 时即踩到）。CI 固定安装 LLVM 22.1.8，并通过
  `-ClangCl <path>` 传给 `build.ps1` 与 `fetch-deps.ps1`；本机装了多个 LLVM 时同样显式指定，
  不要只依赖 PATH / 默认探测。
- **wgpu-native**：Windows 用官方 `wgpu-windows-x86_64-msvc-release.zip` 里的
  `wgpu_native.dll` + `wgpu_native.lib`（放到 `third_party/wgpu-native/lib/`，二者不入库）。
  仓库现有 `webgpu.h` 与 v29.0.1.1 发行包逐字节等价（仅行尾不同），故无需替换头文件；
  `include/webgpu/wgpu.h`（`WGPUInstanceExtras` 等扩展）已入库，**必须与 dll 同版本**。
- **wgpu 后端选择 / 启动耗时**：`maque_gfx` 默认按平台**逐后端**建实例（Windows：Vulkan→D3D12→GL，
  Linux：Vulkan→GL，macOS：Metal，Android：Vulkan），只初始化一个驱动；`MAQUE_WGPU_BACKEND=
  vulkan|d3d12|gl|metal|all|auto` 可强制（`all` = 旧的"全部后端"行为，A/B 用）。
  别再无条件用默认 `WGPUInstanceDescriptor`：那会同时初始化 Vulkan+DX12，`requestAdapter`
  再枚举全部后端（实测多付 ~0.6 s）。`MAQUE_TRACE_STARTUP=1` 打印 `[startup]` 各阶段耗时
  （VFS/反射/插件/实例/适配器/设备/场景/字体/窗口），排启动慢先看它。详见 docs/bugs/016。
- **换行策略写死在 `.gitattributes`**：`core.autocrlf=true` 的检出只按"前 8000 字节有无 NUL"猜文本，
  两类坑都只在 Windows 复现：① 平滑渐变的 `.hdr`（RGBE）恰好没有 NUL → 头部 `\n` 被改成 `\r\n`
  （65585→65589），env 解析失败并**静默回退 analytic**（实测 `scenes/pbr/env/studio_cube/` 的
  `_py/_ny`；解析器现在也容忍 CRLF 头部，但数据区一旦被插字节就无从恢复）→ 新增二进制资产类型要补
  `-text`；② `tools/gltf_import.py` 的产物是**按字节比对**的（与已入库 `*.mesh.json` `cmp`，
  render3d_scene_e2e ④ / gltf_import_e2e 的"资产漂移"门）→ 这些生成物必须 `text eol=lf` 检出，
  否则每次比对都假报漂移。排查别用 `git status`（按转换后比较，看不出差异），用
  `git cat-file -s HEAD:<path>` 对字节数；还原用 blob 字节直接写回。
- **e2e 用 Git Bash**：CMake 自动探测并把绝对路径传给 `add_test`。Windows 自带的
  `C:\WINDOWS\system32\bash.exe` 是 **WSL 启动器**，语义不一致，会被显式排除
  （`-DMAQUE_BASH=<bash.exe>` 可覆盖）。
- **UDS（`uds:`）在 Windows 明确不支持**（控制端点与 inspector 客户端都只支持 `tcp:端口`），
  调用方会得到清晰报错而非静默降级。
- `libwebsockets` 的 Windows 构建 **TLS 关闭 → 仅 `ws://`**（`wss://` 不可用）。
- 已知平台差异：模块卸载在 Windows 上**默认不调用 `FreeLibrary`**（见
  `modules/core/module/src/host.cpp` 顶部注释：wgpu 类库的 DLL 退出路径会踩已卸载内存）；
  `MAQUE_MODULE_FORCE_UNLOAD=1` 可强制打开。
- **单测临时目录**：用 `tests/maque_test_fs.h` 的 `maque_test_setup_dir()`，**不要**直接
  `fs::temp_directory_path()` + 抛异常的 `fs::create_directories`。后者在 TEMP 不可写时抛
  未捕获的 `filesystem_error` → 进程 `__fastfail`（退出码 `0xC0000409`）、**零输出**，
  完全看不出原因（实测三连崩）。helper 会探测可写性并回退到 CWD 下的 `maque-test-tmp/`，
  也可用 `MAQUE_TEST_TMPDIR` 指定。
- **e2e 需要 Python 3 解析 JSON**：脚本顶部 `. "$(dirname "$0")/maque_python.sh"` 取 `$PY`，
  **不要**直接写 `python3` —— Windows 的 `WindowsApps\python3.exe` 是 Microsoft Store
  占位程序（0 字节），裸调用会弹安装提示并挂住。helper 用 `"$cand" -c 'pass'` 探测，
  自动退回 `python` / `py -3`。

### ASan / UBSan（可选，跨平台）

```bash
# Linux（GCC/Clang）
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMAQUE_SANITIZE=address,undefined
# 跑测试：wgpu/SDL/Mesa 退出期全局单例会被 LeakSanitizer 误报；stdbuf 的 LD_PRELOAD
# 又会让 libasan 不在首位（ASan 直接 abort）——这两个开关是跑全绿的必要条件。
ASAN_OPTIONS=detect_leaks=0:verify_asan_link_order=0 ctest --test-dir build-asan --output-on-failure
# Windows（clang-cl；仅 address）
tools\win\build.cmd -Sanitize address -RunTests
```

- `-DMAQUE_SANITIZE=` 空 = 关闭。Windows 上会自动把 MSVC 运行时从 `/MDd` 改成 `/MD`
  （ASan 不支持调试版 CRT），并把 clang 的动态 ASan 运行时显式接进链接行、
  复制到各可执行文件/插件旁（否则启动即 `0xC0000135` / 链接报 `__asan_*` 未定义）。
- **Tracy 兼容**：`third_party/tracy` 的客户端配置必须带 `TRACY_NO_CRASH_HANDLER`
  （Tracy 自带崩溃处理器与 ASan 冲突；见 docs/29 §8）。
- **鉴别力自检**（别只看"能构建"）：故意越界应被报出 `heap-buffer-overflow`：
  ```bash
  printf 'int main(){int*p=new int[4];p[4]=1;return p[4];}\n' > t.cpp
  clang-cl /std:c++latest -fsanitize=address t.cpp && ./t.exe    # Windows
  clang++ -fsanitize=address t.cpp -o t && ./t                    # Linux
  ```

- **窗口（宿主启动期覆盖）**：**默认窗口 800x650（1080p 参考值；首次建窗时按逻辑屏幕尺寸自动放大，4K@1x → 1600x1300；`MAQUE_WINDOW` 覆盖）**（场景 `width/height` 是设计分辨率/世界尺寸；
  窗口内**等比缩放 + 居中留边**显示 —— 场景比窗口大就缩小、小就放大，都不裁剪；输入坐标自动映射回
  世界坐标）。`MAQUE_WINDOW=WxH` 覆盖尺寸，**`0x0` = 不建窗口**（CI/无显示环境）。
  渲染倍率：`scn.Scene.render_scale` / `MAQUE_RENDER_SCALE=N` 相对窗口 drawable 的设备像素，`1` =
  原生屏幕分辨率（默认），`0.5` = 两轴各一半、约 1/4 像素；设计分辨率只作为世界/UI 坐标参考。
  有窗口时渲染目标 = `round(drawable × render_scale)`；无窗口/截图以设计尺寸 × 视图数作为虚拟屏幕基准。
  **窗口默认可 resize / 可最大化**（用户拖拽标题栏、点最大化按钮；`MAQUE_WINDOW_MAXIMIZED=1` 启动即最大化）
  → SDL `SIZE_CHANGED` → runtime **自动重建渲染目标**并打印一行
  `runtime: window resized ...`（gfx 侧 depth/MSAA 按新尺寸重建，直呈路径 `resize_surface`）；
  `render_scale` 在 resize 后仍保持相对屏幕比例。CI 用
  `MAQUE_WINDOW_EVENT_AT="<frame>:<op>[;...]"`（op = `WxH` / `max` / `restore`）在指定帧对**真实窗口**
  下发操作（同一条 SDL 事件路径，`ctest -R window_resize_e2e`）。
  `MAQUE_TITLE=<标题>`；`MAQUE_VIEWS=n`；`MAQUE_PRESENT=off|software|accelerated`（默认 Windows accelerated=Direct3D /
  其它平台 software；两者都走统一的 SDL_Renderer 呈现 → 不建 GL/EGL 上下文，不与渲染插件的
  wgpu(EGL) 争用）；`MAQUE_CAPTURE=<前缀>` 从 **renderer 后台缓冲**回读前 3 帧为 PPM
  （= present 前用户即将看到的整帧，含 ImGui 面板；`MAQUE_CAPTURE_EVERY` / `MAQUE_CAPTURE_FRAMES` 可调；
  尺寸 = 窗口绘制区**设备像素** → resize/最大化后新抓帧跟随窗口）；`MAQUE_KEEP_OPEN=1` 忽略脚本 `quit()`。
  `MAQUE_IMGUI_POINTER="frame:x:y:type[;...]"`（type 0=move 1=down 2=up）把合成指针事件压进
  **本帧设备事件队列**，与真实鼠标同一条路径 → CI 验证 ImGui 面板拖动（`imgui_present_e2e`）。
  示例：`MAQUE_WINDOW=800x600 MAQUE_TITLE=MaqueEngine ./build/samples/player/maque_player scenes/ball.scn`
- **3D/PBR 与直接呈现（plans/18-pbr-3d.md）**：`MAQUE_PRESENT=wgpu` → 渲染插件建 **wgpu swapchain 直呈**。
  渲染目标与 surface 同尺寸时直接以 acquired texture 为颜色附件（无最终 blit）；`render_scale != 1` 或整帧
  回读/后效需要中间目标时才引入离屏纹理和 blit。该模式不建 SDL_Renderer、不走常态 CPU readback，
  ImGui 面板走 CPU 像素→2D 网格链叠加。
  **呈现模式 `MAQUE_PRESENT=auto`（默认）| `sdl` | `wgpu` | `off`**：`auto` 在没有像素消费者时**优先直呈**
  （省掉每帧一次 GPU→CPU 回读与随之而来的抖动），`attach_window` 失败自动回退 SDL；
  `MAQUE_CAPTURE`（从 SDL renderer 后台缓冲抓帧）会强制 `sdl`，`MAQUE_CAPTURE_WGPU` 仍走直呈。
  控制面 `Capture.screen` 只在请求的下一帧回读（`frame_capture_requested`），不再"开着 inspector 就每帧回读"。
  `MAQUE_CAPTURE_WGPU=<前缀>` + `MAQUE_CAPTURE_FRAMES=N` 从**交换链纹理**回读前 N 帧 PPM
  （要求 surface 支持 CopySrc）→ CI 直呈像素断言（`ctest -R render3d_present_e2e`）；`MAQUE_RENDER3D_INFO=1`
  打印 renderer caps；`--shot/--shot-seq` 在直呈模式下仍走离屏回读。3D pass/PBR 尚未实现（M2–M4）。
- **3D 组件（plans/18 M2）**：**已声明接口直接可用**——节点挂 `scene.Transform3D` + `render.Camera3D` /
  `render.MeshRenderer` / `render.Light` 即渲染 3D（`.scn` 的 `components[].type` 写全名；实体按 id 排序保证确定性）。
  M2 光照 = 方向光 Lambert + 环境色（`assets/builtin/shaders/unlit3d/`，`MAQUE_SHADER_UNLIT3D=OFF` 可剔除）；
  **所有网格共用内建 cube**（M2 尚无 mesh 资产管线，M4 接 glTF）；PBR/贴图/阴影在 M3–M4。
  样例 `scenes/pbr/cube.scn`；测试 `ctest -R 'render3d_scene_e2e|render3d_present_e2e'`
  （离屏结构断言：非背景占比/中心可见/顶部为空/明暗面颜色多样性 + 直呈交换链抓帧）。
  **M3 PBR**：材质写在节点上——`asset.PbrMaterial` 组件（`base_color`=math.Color(rgba)、`metallic`、
  `roughness`、`emissive`、`normal_scale`、`occlusion_strength`、`alpha_mode`、5 个贴图路径槽（M4 接））；
  shader `assets/builtin/shaders/pbr/`（GGX + ACES + gamma，环境项暂用常量环境色）。
  样例 `scenes/pbr/materials.scn`（光滑 vs 粗糙金属，e2e 断言粗糙度能量分布差异）。
  **M4a 贴图**：`base_color_texture` 写 `builtin:/textures/checker` 或 VFS 图片路径 → 运行时
  `create_texture` 句柄绑到 draw bind group（无贴图缺省 1×1 白，不改变基色）；uv 走 48B 顶点布局 offset40。
  **M4b 离线导入**：`python tools/gltf_import.py <model.gltf|model.glb> --out <dir> [--name x]`
  → `<name>.mesh.json`（48B 顶点布局 + indices + bounds + `asset.PbrMaterial` 材质数组 + 贴图引用）
  与 `textures/*.png`；输出排序键、固定缩进（同一输入逐字节确定），测试 `ctest -R gltf_import_e2e`。
  运行时加载 `.mesh.json` 与阴影/MR·normal 贴图槽在 M4b 后续。
  **M4c 运行时消费**：`render.MeshRenderer.mesh_path`（如 `"assets/cube.mesh.json"`，
  **相对场景目录**——运行时 VFS 根 = 场景目录）→ `load_mesh()` 解析并 `create_mesh`
  （按路径缓存，失败缓存 -1）；为空回退内建 cube。样例 `scenes/pbr/imported.scn`（含地面）
  与导入资产 `scenes/pbr/assets/cube.mesh.json`；e2e ④ 校验「importer 输出 = 已入库资产」逐字节一致（漂移）
  + 断言网格加载成功（`mesh=-1` 视为失败）。
  **程序化图元（plans/27 M1-1）**：`render.MeshRenderer.geometry`（Cube/Sphere/Plane/Cylinder/Cone/
  Torus/Capsule）+ `geometry_size`/`geometry_segments`；`mesh_path` 为空时生效，缺省 Cube(1.2) 仍走
  内建 cube（旧场景零变化）；拾取用同一解析包围盒。样例 `scenes/pbr/primitives.scn`，
  测试 `ctest -R 'primitives|geometry_primitives_e2e'`。
  **场景大气（plans/27 M1-2/M1-3）**：`scn.Scene.fog_mode/fog_color/fog_near/fog_far/fog_density` +
  `tone_mapping`（None/Linear/Reinhard/Cineon/ACES，数值对齐 three.js）；经 `frame3d.atmosphere`
  尾部追加 → camera uniform `atmos0/atmos1` → pbr shader。样例 `scenes/pbr/atmosphere*.scn`，
  测试 `ctest -R atmosphere_e2e`。
  **3D 粒子（plans/27 M1-4）**：`render.ParticleEmitter3D`（CPU 确定性模拟 → 48B/粒子实例 →
  gfx 实例化 billboard quad，每系统一次 draw；`blend/facing/sort/culling_mask`；`MAQUE_PARTICLES=0`
  关闭渲染）；`render.ParticleField3D` + `particles3d_upload` 供脚本每帧上传外部粒子。
  内置软边纹理 `builtin:/textures/particle_soft`。样例 `scenes/pbr/particles3d.scn`，
  测试 `ctest -R particles3d_e2e`；GPU 解析模拟方案见 [plans/28](plans/28-gpu-morph-and-particles.md)。
  **Boids 示例**：`scenes/boids/boids.scn`（JS 参考：空间网格 + `ParticleField3D`，`BOIDS_N` 默认 300）
  与 `scenes/boids/boids-webgpu.scn`（全 shader：ShaderGraph 4 pass，pos/vel 反馈 + O(N²) 力 + splat，
  N=256）；测试 `ctest -R boids_e2e`（两版可见性/确定性 + GPU 240 帧性能预算）。
  **环境光（M5d）**：`scn.Scene.env_color/env_intensity` 按场景配置影棚环境（默认值 = 引擎原硬编码，老场景零回归）；
  ToyCar 用暖灰环境 + 车漆 clearcoat 出镜面感。
  **清漆层（M5e）**：`asset.PbrMaterial.clearcoat/clearcoat_roughness`（KHR_materials_clearcoat 对齐）——
  独立 F0=0.04 的窄高光（roughness 独立于底材），方向光逐灯叠加。
  **阴影（M5c）**：方向光 **1024² shadow map + 3×3 PCF**（`MAQUE_SHADOW=0` 可关闭用于对照）；
  shadow map 仅作深度附件、采样用独立 view（camera uniform 当前 944B：+light_vp/shadow_params+view+env IBL+env4 cubemap 标志+atmosphere）。
  样例 `scenes/pbr/shadows.scn`，e2e ⑨ 用开/关同场景像素差断言。
  **多光源（M5b）**：`render.Light.type` 支持 **Directional(0)/Point(1)/Spot(2)**，最多 8 盏同时生效（点光/聚光带范围衰减与锥角平滑衰减；相机 uniform 640B：8×{pos,dir,color,params}）；样例 `scenes/pbr/lights.scn`，e2e ⑧ 断言红点光/绿聚光的投影差异。
  **M4d 贴图槽**：`base_color_texture` / `metallic_roughness_texture`（G=roughness、B=metallic）/
  `occlusion_texture`（R）/ `normal_texture`（切线空间，shader 用屏幕空间导数构造切线基，无需 TANGENT 属性）四条路径 → 运行时加载为纹理句柄；材质未给的槽默认 **-1** → 渲染器绑 1×1 白纹理/中性法线
  （参数乘 1、法线不扰动）。
- **glTF/GLB 运行时直读（plans/23/24，C++）**：`render.MeshRenderer.mesh_path` 可直接写 `.gltf`/`.glb`
  （**相对场景目录**）：外部 `.bin` / `data:` URI / GLB 内嵌 BIN、外部或 bufferView 贴图、核心 PBR 材质
  与 5 个贴图槽；多 primitive → 多 draw（每个 primitive 一份 `mq_renderer_pbr_material`）。
  **蒙皮/动画/morph 已支持**：节点层级逐帧世界矩阵、`skins`+JOINTS/WEIGHTS+IBM 调色板
  （`stride 72/80`）、动画 T/R/S + `weights` 通道（STEP/LINEAR/CUBICSPLINE，自动播放首个 clip）、
  morph targets（默认权重 + 动画权重）；`render.MeshRenderer` 追加
  `clip/playing/loop/speed/time/duration` 字段控制播放（`time` 运行期回写，可脚本读写/跳转）。
  **GPU morph（plans/28 §3）**：morph 增量在装配期打包成 **32B/目标/顶点**（target 主序）→
  `mesh_gpu.morph` → group1 `binding 24` 只读 storage；每帧按 **draw 下标**填
  `frame3d.morph_weights`（8 float/draw），顶点/阴影入口用 `base + Σw·Δ` 累加（先 morph 后蒙皮）。
  默认 GPU；`caps.morph_max_targets==0`（旧插件/null）或 >8 target 回退 CPU `update_mesh`；
  `MAQUE_MORPH_GPU=0` 强制 CPU 做 A/B（像素等价），`MAQUE_MORPH=0` 画基础网格。
  节点 TRS 动画**仍留在 CPU**（plans/28 §3.10）。样例 `scenes/pbr/morph_gpu/`，
  测试 `ctest -R 'morph_layout|morph_gpu_e2e'`。
  **材质 KHR 扩展已支持（P4）**：clearcoat/sheen/iridescence/specular/ior/anisotropy 因子 + 7 扩展贴图槽，
  transmission/volume/diffuse_transmission/dispersion 近似（与离线 importer 同语义）；
  `runtime: gltf material[...]` 诊断日志（shading/factors/tex 槽）。
  **灯光/相机（P5）已支持**：`KHR_lights_punctual` → frame3d 灯光（方向/点/聚光，观感归一化、方向光优先、≤8）；
  场景无 `render.Camera3D` 时用模型首个 perspective 相机（ortho 回退自动机位）。
  **场景已有 `render.Light` 时不再追加模型自带 KHR 灯光**（场景显式覆盖；否则 bin 场景的
  「迁移灯光 + 模型灯光」会叠加过曝，PlaysetLightTest 是典型）。
  **EXT_mesh_gpu_instancing（P6 部分）**：实例 accessor 展开为合成子节点 + N 份 primitive。
  **sparse accessor（P6 部分）**：indices/values 覆盖 base（含无 bufferView 的零基数据）。
  **KHR_node_visibility（P6 部分）**：静态 `visible=false` 隐藏整棵子树（mesh/灯/相机）；动画可见性未做。
  **KHR_materials_variants（P6 部分）**：`render.MeshRenderer.variant` 按变体名替换 primitive 材质。
  **KHR_animation_pointer（P6 部分）**：材质数值属性（baseColor/metallic/roughness/emissive/alphaCutoff +
  KHR 材质扩展因子）逐帧更新；节点/贴图/可见性指针跳过。
  **KTX2 / Basis Universal 贴图**：image 模块接入 `third_party/basisu`，支持 ETC1S、UASTC(+Zstd)、
  未压缩 RGBA/RGB/BGRA（统一转 RGBA8）；glTF `KHR_texture_basisu.source` 已解析。
  **剩余能力见 [plans/24](plans/24-runtime-gltf-capabilities.md) 能力矩阵**：贴图/节点 pointer、动画可见性，
  KTX2 块格式/cubemap 未做；Draco/meshopt/WebP/AVIF 无解码依赖（运行时直读不支持；
  离线 importer 用 PIL 把 WebP 转 PNG/JPEG）。
  诊断开关：`MAQUE_ANIM=0`（不采样动画）、`MAQUE_SKIN=0`（identity palette）、`MAQUE_MORPH=0`（基础网格）、
  `MAQUE_RENDER3D_INFO=1`（模型/skin/clip/morph/材质扩展/灯光相机/首帧动画状态日志）。解析/解码/上传全部在装配期
  （`setup_gltf_assets`），模拟帧内只读 `gltf_models`/`gltf_states` 缓存；切场景统一销毁。外部 URI 按
  **模型文件所在目录**经 VFS 解析（远程挂载同样适用）。测试：`ctest -R 'gltf_runtime(_anim|_material|_light|_instancing|_sparse|_variants|_pointer|_ktx2)?_e2e'`。
- **glTF 动画 / 蒙皮 / morph（plans/22，第 29 轮）**：**S1 骨架蒙皮 + S2 关键帧采样 + S3 morph** 已落地。
  importer 对「有 `skins`/`animations`/morph targets」的模型输出**层级场景**（glTF 节点树 1:1；其余模型仍平级烘焙、
  逐字节不变）；派生资产 `assets/skin/*.skel.json`（joint_names + 列主序 inverse_bind）与
  `assets/anim/*.clip.json`（node/path/STEP|LINEAR/times/values）由 importer 确定性重生成、随 `assets/` 不入库。
  顶点布局 2/3 = 48/56B + 24B（joints u16x4 + weights f32x4，stride 72/80）；`gfx` group1 binding 23 = 骨骼调色板
  readonly-storage（`mq_renderer_skin`，`draw3d.skin` / `frame3d.skins`），阴影 pass 同绑；`update_mesh` 走 CPU morph。
  场景用 `scn.AnimationPlayer.clips`（glTF 片段数组，`clip_index` 选片段、自动播放首个；空 = 旧 2D 属性轨道）。
  `SceneNode::world_m` 每帧由 `Scene::update_world3d()` 的树访问 + 派生姿态累积（**不写回 Transform3D**，避免 quat→Euler 有损）。
  诊断开关：`MAQUE_ANIM=0`（保持 bind pose）、`MAQUE_SKIN=0`（identity 调色板，用于 bind pose 不变量 A/B）、
  `MAQUE_RENDER3D_INFO=1`（骨架/clip/palette/morph 装配与首帧日志）。测试：`ctest -R 'gltf_(skin|anim|morph)_e2e'`。
  已知边界：`KHR_animation_pointer`（材质/贴图/可见性指针通道）、CUBICSPLINE 精确切线、动画状态机/混合未做；
  蒙皮+动态 `scene_instantiate` 的实体不会重建名字表（skin 回退静态、morph 惰性可用）。
- **3D 材质模型（plans/19 / 材质迁移）**：`asset.PbrMaterial.shading_model` 选择 10 种 three.js 对齐模型——
  Standard(0)/Physical(1)/Basic(2)/Lambert(3)/Phong(4)/Toon(5)/Normal(6)/Matcap(7)/Depth(8)/Shadow(9)；
  同一个 `pbr` shader 模块的 10 个 fragment 入口实现（`fs_standard`/…/`fs_shadow`），
  gfx 按 `(shading_model, blend, side)` 懒建管线（`side` → cullMode，缺省 Double 兼容旧 cull=None）。
  追加字段：`opacity`/`side`/`flat_shading`/`emissive_intensity`/`env_intensity`/`normal_scale_y`/`specular`/
  `shininess`/`specular_intensity`/`ior`/`sheen`(+color/roughness)/`iridescence`(+ior/thickness)/
  `anisotropy`(+rotation；无 TANGENT 时按 glTF 规范用默认切线 +X)/`clearcoat_normal_scale`/`toon_steps`/`depth_packing` + 3 个贴图路径
  （`matcap_texture`/`gradient_texture`/`clearcoat_normal_texture`）+ KHR_texture_transform
  （`uv_scale`/`uv_offset`、`normal_uv_scale`/`normal_uv_offset`）。材质 uniform **384B（96 floats；
  plans/28 尾部追加 morph0/1/2）**，
  camera uniform **944B（+view 矩阵 + analytic studio IBL 参数 + env4 cubemap 标志 + atmosphere）**；贴图槽 8 张（+KHR 扩展槽 12 张）。
  **环境光照**：`scn.Scene.env_texture`（`.hdr` RGBE/EXR/PNG/JPEG → 装配期 CPU PMREM：GGX 粗糙度 mip 链 +
  余弦 irradiance + 天空 pass；`env_background=false` 只做 IBL 不画天空）或 `scn.Scene.env_cubemap`
  （6 面 `<基名>_px/_nx/_py/_ny/_pz/_nz.(hdr|exr|png|jpg)` → `kind=1` cube 纹理/Cube view + GGX cube mip 链 +
  irradiance cube，shader `texture_cube` 按方向采样，第 26 轮；样例 `scenes/pbr/env_cubemap.scn`）优先；无 env_texture 时用
  analytic studio IBL（天空-地面渐变 + 软光箱 + Karis env BRDF），场景用
  `scn.Scene.env_sky_color/env_ground_color/env_highlight/env_rotation`（0 色 = 由 env_color 派生）调控；
  输出用精确 sRGB OETF；PBR 贴图运行时生成 CPU mip 链（抗闪/摩尔纹）。
  内置程序化纹理 `builtin:/textures/toon_ramp`、`builtin:/textures/matcap_studio`。
  主相机交互（仅主 Camera3D）：**右键拖拽环绕、中键拖拽平移、滚轮推拉**（`MAQUE_ORBIT=yaw,pitch,dist` 供 CI）。
  样例 `scenes/pbr/material_models.scn`（9 个网格模型）、`material_shadow.scn`（shadow catcher）、
  `material_physical.scn`；测试 `ctest -R 'material_.*_e2e'`。glTF importer 支持
  KHR_materials_unlit/clearcoat/sheen/iridescence/specular/ior/anisotropy/emissive_strength
  + **KHR_materials_pbrSpecularGlossiness（旧扩展）→ MR 近似**（diffuse/spec-gloss 逐像素合成
  baseColor + metallicRoughness；运行时就地转换、离线 importer 同口径）
  以及 **transmission/volume/diffuse_transmission/dispersion 近似**：gfx 把 3D 拆成 opaque→copy scene
  color→blend 两 pass；shader 逐像素折射（thicknessFactor/thicknessTexture.G）+ transmissionTexture 掩码
  + dispersion RGB 偏移（第 20 轮）；`KHR_materials_volume` 的 attenuationColor/Distance 走 Beer-Lambert
  逐通道吸收，`KHR_materials_volume_scatter.multiscatterColorFactor` 作各向同性 in-scatter（第 24 轮）；
  **体积厚度单位（第 28 轮）**：thicknessFactor/thicknessTexture 是 **mesh 空间** 厚度，runtime 提取时乘
  节点世界缩放（`cbrt(|sx·sy·sz|)`）再交给 shader；attenuationDistance 是世界空间 —— 漏乘会让小尺度资产
  （USDShaderBall 节点 scale=0.01）光学厚度 ×100、玻璃发黑。回归 `ctest -R volume_scale_e2e`
  （`scenes/pbr/volume_scale.scn` 两个同材质 cube，scale 1.0 vs 0.1 → 亮度必须差 >0.10）；
  `KHR_materials_diffuse_transmission` 为不透明材质 + 背光 wrap/环境透射 + 透射率(A)/透射色(RGB) 贴图
  （第 22–23 轮）；仅单视图离屏目标，直呈 surface 回退 alpha 近似；无多次折射/相位函数。
  Points/Line/Sprite：离线 importer 把 strip/fan 展开为三角形、点/线展开为细四边面
  （`MeshPrimitiveModes` / `PrimitiveModeNormalsTest`）；运行时 GLB 直读仍跳过非三角 primitive
  （不新增点/线图元拓扑，见 plans/19 §1）。
  **网格朝向修复**：导入期对「闭合且法线/绕序整体朝内」的实体网格做保守翻正（法线取反 + 绕序反转；
  见 docs/31 §4.3）；`.scn` 灯光组件用**重复 `"type"` 键**（字符串组件类型 + 数值 LightType）——
  任何 Python 脚本改 `.scn` 必须保留重复键（migrate 用 `_JsonPairs` 读写并在丢灯时回滚），
  普通 `json.load/json.dump` 会把灯光组件静默丢掉。
  附带修复：无 `normal_map` 时改用 1×1 中性法线（旧版误用白纹理导致法线扰动，Standard 观感有小幅变化）。
  **PBR 审计修复（plans/20-pbr-audit.md，2026-10，批量迁移 Khronos Models 前）**：normal map 切线基
  （WebGPU `dpdy` 反号 + T/B **各自**归一化，旧实现小尺度场景法线效果被削 ~85%）；`doubleSided` →
  importer 写 `side`（true=2 / false=0；运行时剔除只认 `side`，手写 scn 必须显式写）；材质绑
  per-texture sampler（REPEAT/filter 恢复）；sRGB 贴图 CPU mip 改**线性域平均**；阴影正交盒按
  mesh bounds 拟合 + `fs_shadow_alpha`（MASK 镂空投影）+ 方向光优先灯序（≤8）；occlusion 改
  `mix(1,ao,strength)`；JPEG 贴图导入；顶点法线用逆转置、镜像缩放补 frontFace。P1 剩余：
  texCoord 集 / COLOR_0 / 体积多次散射与相位函数 / `KHR_animation_pointer` / Draco/meshopt
  （动画骨骼 morph 已由 plans/22 支持，见上；KHR 扩展贴图槽、transmission/volume/diffuse_transmission、KTX2 已接入，见上）。
  迁移侧（`docs/31`）：官方 HDRI 环境映射在 `tools/khronos_env.json`，手调表（`MANUAL_CAMERA` /
  `MANUAL_ENV` / `MANUAL_LIGHT` / `MANUAL_REFERENCE`）也在 `tools/migrate_gltf_models.py`；渲染时
  runtime 按场景目录自动探测 `<repo>/.deps/khronos-env` 挂到 `/khronos_env`（也可用 `MAQUE_MOUNT` 覆盖；HDRI 不入库，缺失回退 analytic IBL）。
  **纹理装配并行（docs/bugs/015）**：PBR 文件贴图在 setup 期按 `(ref,srgb)` 去重后并行
  decode+mip（`MAQUE_TEX_THREADS` 默认 `min(8,hw)`；1=串行，`MAQUE_TEX_PRELOAD=0` 关闭，
  `MAQUE_TEX_INFO=1` 打印统计）；`.mesh.json` 也由 `preload_mesh_refs()` 并行 parse
  （`MAQUE_MESH_PRELOAD=0` / `MAQUE_MESH_INFO=1`）。GPU 上传仍在主线程，mip/网格与旧实现逐字节一致
  （`texture_preload_e2e`）。
- **赛车方向补强（plans/36，评估 P0/P1 可落地部分）**：
  **3D 变换 typed API**——`api_list` 支持扁平 float 具名结构（`math.Vec3` 等）作为参数/返回值；
  JS 返回 `{x,y,z}`、Lua table、C guest 平铺 `float*`（`mq_script_register_value`，script ABI 5）。
  新增 `node_set_local_position/rotation/scale`、`node_local_position/rotation/scale`、
  `node_world_position/rotation`、`node_local_to_world`、`node_world_to_local`、`node_look_at`
  （世界目标、-Z 朝前、含父链补偿；缺组件自动补挂 `scene.Transform3D`）。样例 `scenes/transform_api/`，
  测试 `node_transform_api_e2e`。**手柄模拟量**：`SDL_GameController`（4 pad 热插拔）→
  `mq_input_frame.gamepad_axis/buttons` → 脚本 `input_axis/input_axis_pad/input_gamepad_button(s)/
  input_gamepad_connected`；CI 用 `MAQUE_GAMEPAD="lx,ly,rx,ry,lt,rt[,buttons]"`。**跟车相机**：
  `render.Camera3D.orbit_controls=false` 关闭主相机内建 Orbit（指针仍给脚本）。
  **视锥剔除**：`render.MeshRenderer.frustum_culled`（默认 true）→ draw.flags bit29 → gfx 主 pass
  六平面剔除（阴影 pass 不剔除）；`MAQUE_CULL=0` 关闭、`MAQUE_CULL_INFO=1` 打印计数。
  **阴影拟合**：新增相机距离过滤 `MAQUE_SHADOW_RANGE`（默认 120m，0=旧全场景）。
  **3D 音频**：listener `up_*/vel_*` + `mq_audio_set_velocity`；pan 用 `cross(dir,up)`（up=0 回退旧
  2D 语义）、Doppler `c/(c+v_rel)`（`AudioSource.doppler`）。**3D 碰撞查询**（只读无动力学）：
  `scene_sphere_overlap/scene_sphere_cast/scene_obb_overlap` + `scene_cast_distance/point_*`；
  命中几何与拾取同源（网格 OBB）。**静态网格合并**：`tools/merge_static_meshes.py <manifest> --out <dir>`
  （按 group 烘焙 TRS，输出确定性 `.mesh.json`，1 个 MeshRenderer = 1 draw）。
  平级 `.scn` 实体 `"parent": "名字"` 现在生效（整树加载后解析；嵌套 `children` 优先）；
  程序化图元缓存上限 64 → 512。测试：`node_transform_api_e2e|gamepad_e2e|collision_e2e|orbit_toggle_e2e|
  cull_e2e|merge_static_meshes_e2e|audio`。
- **DragonBones 2D 运行时（自研，docs/36）**：`anim.DragonBonesSkeleton` 组件（`skeleton` = `*_ske.json`、
  `atlas` = `*_tex.json`、`armature` 名）+ `dragonbones_*` 脚本 API（动画/皮肤/骨骼/槽/图集/诊断）。
  模块 `modules/anim/dragonbones`（C ABI 53 函数）只解析+求值+导出绘制数据，图集页由引擎
  `load_texture_raw()` 上传后经回调回填句柄/尺寸；批次转 `mq_renderer_mesh`，与 Spine/ImGui **同一通道**。
  **坐标系与 Spine 相反**：DragonBones 是 y **向下**，顶点映射 **不翻 y**（spine 必须翻）。
  ⚠️ 语义坑：`inheritScale=false` **仍继承父旋转/平移**（只是不乘父缩放）；**动画帧的 `rotate/skew` 是角度制**
  （setup transform 也是度；按弧度读会让关节反向甩）；图像只画**裁剪区**、pivot 用未裁剪帧尺寸算。
  三条都有单测锁定（`test_synthetic_inherit/deg_rotate/trim`），并与官方 C++ 运行时逐骨骼数值对拍。
  未支持（会打印计数、不静默）：带权重网格、嵌套子骨架、颜色 offset、IK/zOrder/事件、`.dbbin`、多页图集。
  样例 `samples/dragonbones/mecha.scn`（官方 mecha_1004d，素材 CC BY-NC-SA 仅示例）；诊断
  `MAQUE_TRACE_DRAGONBONES=1`；测试 `ctest -R dragonbones`（单测 + smoke/switch/determinism）。
- **输入（真实设备事件）**：`MAQUE_TRACE_INPUT=1` 打印 SDL 事件与平台队列；`MAQUE_HITS=1` 打印命中测试；
  `MAQUE_SIM_CLICK="frame:x:y[;...]"` 把指针事件压入 **SDL 事件队列**（与真实鼠标同一条翻译路径：
  SDL → 平台 → 输入模块 → 命中测试 → 脚本回调），用于 CI 验证输入通路。
  手动/脚本点击真实窗口：`python3 tools/xclick.py <窗口类名|标题> <窗口内 x> <窗口内 y>`
  （⚠️ 本机 Wayland 会话下 **XTest 注入无效**：指针不动，故 CI 用 `MAQUE_SIM_CLICK`）。
  演示时窗口易被其它窗口遮挡 → `MAQUE_ALWAYS_ON_TOP=1`、`MAQUE_WINDOW_POS=x,y`。
- **物理后端（docs/15 §3.3）**：默认 `MAQUE_PHYSICS_BACKEND=native`（自研确定性 2D 求解器，零 Rust 依赖，
  WASM/Android 用它）；`-DMAQUE_PHYSICS_BACKEND=rapier` 构建 Rapier 2D staticlib 并链接同一
  `maque.physics.v1` C ABI（Rust ≥1.86；桌面 only）。扩展接口用 `mq_physics_features()` 能力位门控：
  旋转/角速度、质量/阻尼/重力缩放、CCD/睡眠、力/冲量、layer/mask、sensor、capsule、
  Collider offset/rotation + 合并规则、Fixed/Revolute/Prismatic 关节、带过滤 raycast、
  形状重叠查询（Area）、质量查询、角色控制器；native 返回 0/NOT_SUPPORTED。
  脚本新增 `physics_process(dt)` 相位（step 之后、提取之前）、`physics_set_velocity` /
  `physics_apply_impulse/force` / `physics_get/set_rotation` / `physics_set_sensor` /
  `physics_set_character_velocity` / `physics_character_on_floor` / `physics_character_velocity_x/y`。
  runtime 组件映射：`RigidBody`、`Collider`、`ConstantForce`、`DampingOverride`、
  `LinearVelocityLimit`、`Joint`（Fixed/Revolute/Prismatic）、`Area`（重叠 + Area-Area 互检测 +
  重力/阻尼覆盖 + 脚本查询）、`CharacterBody`（2D Kinematic 角色控制器）。
  测试：`ctest -R '^physics(_rapier)?$|physics2d'`（native 单测 + Rapier 后端测试 + 2D demo e2e）。
  样例：`scenes/physics2d/stack.scn`（native/Rapier 通用：堆叠/弹跳/Kinematic 平台/射线，自检
  `physics2d: PASS`；`ctest -R physics2d_e2e`）、`scenes/physics2d/rapier_features.scn`
  （关节摆/电机轮/角色/Area，需 Rapier 2D，`physics2d_rapier: PASS`；`ctest -R physics2d_rapier_e2e`）。
- **3D 物理（maque.physics3d，docs/15 §3.4）**：**独立模块/ABI**（2D `maque.physics.v1` 已冻结），
  `modules/world/physics3d` + Rust crate `rapier3d = 0.36.1`（`enhanced-determinism`，桌面 only）。
  默认 `-DMAQUE_PHYSICS3D_BACKEND=none` = stub（链接面齐全、`mq_physics3d_features()==0`，runtime 不建世界）；
  启用：`-DMAQUE_PHYSICS3D_BACKEND=rapier -DMAQUE_PHYSICS3D_CARGO_HOME=<cargo home>`，
  且 `cargo` 在 PATH（Windows 用 `.deps/cargo/bin`）。单位**米/秒/千克**、y 向上；世界重力
  `scn.Scene.gravity_3d`（默认 `(0,-9.81,0)`；与 2D 像素重力 `gravity_y` 无关）。
  组件：`physics.RigidBody3D`（role `physics_body3d`）+ `physics.Collider3D`（role `physics_collider3d`，
  Sphere/Cuboid/Capsule/Cylinder；Convex/TriMesh 暂 NOT_SUPPORTED）；装配期用 node **世界矩阵**建体，
  帧内 step 后把 Dynamic 体世界位姿经父链逆变换写回 `scene.Transform3D.local`（rotation=Euler 弧度）
  并 `update_world3d`；Kinematic 由实体驱动、Static 不动；运行期 spawn/destroy 增量同步。
  ABI：`mq_physics3d_{create,destroy,add_body,remove_body,get/set_transform,get/set_velocity,
  apply_force/impulse/torque/angular_impulse,set_body_properties/type/ccd/sleeping,
  set_collider_material/filter/sensor/offset,step,contacts,raycast[_filter],overlap_sphere,stats,checksum}`，
  句柄 `(index,generation)`；脚本 `physics3d_{body_count,apply_impulse,apply_force,set_velocity,
  get_velocity,get_angular_velocity,teleport,raycast,hit_point,hit_normal,contact_count,contact_pair,
  contact_a/b,contact_normal}`（stub 返回 -1/0）。
  样例 `scenes/physics3d/balls.scn`（JS 自检 `physics3d: PASS`）与 `scenes/physics3d/shapes.scn`
  （Sphere/Cuboid/Capsule/Cylinder + 三层方块塔，`physics3d_shapes: PASS`；
  `ctest -R physics3d_shapes_e2e`），
  测试 `ctest -R physics3d`（C++ 后端单测 + `physics3d_e2e` + `physics3d_shapes_e2e`；默认 stub 构建不注册 e2e）。
  ⚠️ 地面视觉：`render.MeshRenderer.geometry=2`（Plane）是 **XY 平面**（法线 +Z），要水平必须绕 X
  转 −90°，且**只放在子实体上**（父节点给 physics.Collider3D）——直接转物理根节点会把 Collider 一起
  转成竖墙（3D 建体用节点世界矩阵）。
  后续项：3D 关节/角色控制器/三角网格/物理快照回滚；WASM/Android 保持 stub。
- **2D raycast / 3D 拾取（docs/15 §3.2、docs/19 §4）**：物理 `mq_physics_raycast`（2D 球/盒精确求交，
  `dir` 必须已归一化、`max_toi>0`；只读，不改模拟状态/checksum）；脚本 `physics_raycast(x,y,dx,dy,max)`
  → 实体 id。3D 拾取**不走物理**：脚本 `scene_pick(x,y)`（主 Camera3D 屏幕射线，坐标同 `input_x/input_y`）/
  `scene_raycast(ox,oy,oz,dx,dy,dz,max)`，控制面 `Scene.pick` / `Scene.raycast`（返回 name/distance/point）。
  命中几何 = `render.MeshRenderer` 网格**本地包围盒**（glTF primitive bounds / `.mesh.json` bounds / 内建 cube ±0.6）
  经节点世界矩阵的 **OBB**，**不是三角形级**；蒙皮/morph 用绑定姿态 bounds。相机矩阵取 `extract_3d` 缓存的
  **最近成帧** view/proj（首帧前 -1）。`scene_pick` 收**设计坐标**（同 `input_x/input_y`；2D 场景里即世界坐标），
  `scene_raycast` 收 **3D 世界坐标**。样例 `scenes/pick/`、`scenes/pick_demo/`（4x4 点击换色 demo）、
  `scenes/pbr/pick_imported.scn`；回归 `ctest -R 'pick_e2e|pick_demo_e2e|physics'`。
  `input.InputTarget.pickable/pick_layer` 仍是声明（自动 hit-test 未接）。
  诊断：`MAQUE_PICK_INFO=1` 打印屏幕→NDC→世界射线的中间量（tx/ty、视口、near/far）。
- **输入模拟器（一等机制，docs/19）**：`modules/input/simulator`（接口 DSL 声明 → `abi/sim.h`）。
  场景文件 `.sim.json`（帧索引事件：pointer_move/down/up、click、wheel、key_down/up、text；
  `frame` 绝对或 `delay` 相对；`space` window/world；`loop` 循环），样例见
  `tests/data/sim/ball_clicks.sim.json`。驱动方式：启动期 `MAQUE_SIM=<file>`、简写
  `MAQUE_SIM_CLICK="frame:x:y[;...]"`、控制面 `Input.sim_load/sim_status/sim_events/sim_stop`。
  语义：`mq_sim_due` 取"到期或已过期"事件（按块步进不漏）；模拟事件与设备事件**同一条路径**
  并被录制覆盖 → 录制/回放等价；引擎内部一律世界坐标（设备事件在平台边界转换）。
- **输入帧缓冲必须预分配**：`mq_input_frame.pointers/pointer_cap`（step_frame 内静态缓冲）——
  容量为 0 时平台会静默丢弃**全部**设备事件（曾导致"真实鼠标点击永远到不了脚本"）。
- **VFS / 远程加载（docs/04）**：VFS 支持 `http(s)://` **目录挂载**（libcurl；逐段 percent-encode、
  404→`MQ_VFS_ERR_NOTFOUND`、同 URL 会话内只抓一次）。运行 `./build/samples/player/maque_player https://host/game.scn`
  即"远程游戏即资源"（场景/脚本/资源全走 VFS）；`MAQUE_MOUNT="/cdn=https://cdn.example.com/assets/,/x=../shared"`
  额外挂载（后挂载优先 → 可遮蔽远程目录，是"远程游戏 + 本地覆盖"的开发路径）；远程场景无文件监视热重载。
  **协议实现按目录分**：`modules/io/vfs/src/{file,asset,mem,zip,url,builtin}/backend.cpp`（核心 `vfs.cpp`
  只做实例状态 + 最长前缀匹配 + 分发；共享工具 `util.cpp`，内部接口 `vfs_internal.h`）。
  测试：`ctest -R 'vfs|remote_e2e'`（本地 127.0.0.1 HTTP 服务器，不依赖外网）。
- **键值存储 / 存档（docs/25、storage 模块）**：`storage.set/get/exists/remove/keys/info`（脚本，JS/Lua 同一套绑定）
  —— 模式由 spec 决定：`file://<目录>`（默认 **`<场景目录>/.maque`**，场景在 CWD 时为 `<CWD>/.maque`）、
  `mem://`（不落盘）、`http(s)://`（REST：`GET/PUT/DELETE <base>/<uid>/<session>/<key>` + `GET <base>/<uid>/<session>?keys=1`）、
  `ws(s)://`（JSON 文本帧，协议名 `maque.storage.v1`）。命名空间 `MAQUE_UID`（默认 `default`）/
  `MAQUE_SESSION`（默认持久档 `main`；给运行期 id 即临时档）；`MAQUE_STORAGE` 覆盖模式。
  控制面：`Storage.info/list/get`（只读）· `Storage.put/remove`（变更类）。样例 `scenes/storage/`（JS 与 Lua 同逻辑）；
  测试：`ctest -R storage`（四模式单测，http/ws 用测试内建服务端）。
- **只有一个宿主：`samples/player`**。`samples/**` 里的游戏（flappy/tank/spine/scenes/**）**都没有自己的
  `main.cpp`**，一律用 `maque_player <场景>` 打开 —— 之前每个 sample 各带一份 main、彼此只差默认场景名，
  属于纯复制（已删除）。需要"默认场景/默认参数"就在脚本或 CI 命令里写，不要新增宿主。
- **场景 → 图片（截图/预览）**：`./build/samples/player/maque_player --shot <out.png|.ppm> [--shot-frame N] <scene.scn>`
  （`MAQUE_SHOT` / `MAQUE_SHOT_FRAME` 同义；默认第 1 帧；**截图后即退出**，一条命令得一张图）。
  **批量截图**（动画/物理"随时间变化"，只拍首帧看不出对错）：
  - `--shot-seq <tmpl> --shot-frames 1,30,60`：tmpl 里 `{}` → 帧号（无 `{}` 则插到扩展名前）；
    拍完最大帧即退出。等价环境变量 `MAQUE_SHOT_SEQ` / `MAQUE_SHOT_FRAMES`。
  - `--shot-every 20 --shot-count 4`：每 20 帧一张、共 4 张后退出（`MAQUE_SHOT_EVERY`/`MAQUE_SHOT_COUNT`）。
  - `--frames N`：最多跑 N 帧（`MAQUE_MAX_FRAMES`；**默认不限制**，普通运行直到窗口关闭/脚本 quit/信号；只有测试/回归显式给上限）。**到上限属于正常结束（退出码 0）**，
    不是失败 —— 之前返回 1，在脚本里看起来像出错。
  PNG 由 image 模块写出（zlib 可用则真压缩，否则 stored deflate）；无窗口截图尺寸 = 虚拟屏幕
  （设计分辨率 × 视图数）× `render_scale`，默认 1；有窗口的普通渲染目标 = drawable × `render_scale`。
  测试：`ctest -R shot_e2e`（PNG 有效性/确定性/PPM/错误路径/**批量截图**/`--frames` 退出码）。VSCode 预览插件：`editors/vscode/`（`install.sh` 装到本地扩展目录；
  文档在该目录 README）。绑定面一致性：`ctest -R bindings_e2e`（schema → JS/Lua 探针，逐条检查可调用性）。
- **内建 shader（assets/builtin/shaders/）**：**一个 shader 一个目录**（目录名 = shader 名，
  目录内 `*.wgsl` 按文件名排序拼接），源码是唯一真相；配置期由 `cmake/shader_pack.cmake` +
  `tools/shader_pack.js` 打包成构建目录里的**压缩源码**（zstd -19；生成物不入库，改资产自动重打包）。
  运行时由 libzstd 解压并缓存（`MAQUE_BUILTIN_SHADER_COMPRESS=OFF` → 直嵌原文）。
  **可按 shader 剔除**（默认全部）：`cmake -S . -B build -DMAQUE_SHADER_TEXTURED=OFF`
  → 不生成/不链接/不进二进制（gfx 取不到时打印原因并跳过该批次）；手动重打包 `--target maque_shaders`。
  测试：`ctest -R builtin_shaders`（注册表 = 开关 + 解压文本与磁盘资产逐字节一致）。
- **墙钟限速（游戏速度 = 真实时间）**：主循环是固定步长（`dt = 1/60`），
  **真窗口**下按墙钟推进游戏时间 —— 机器比实时快就 `sleep` 压到 1x，
  比实时慢（渲染重，实测每帧 ~29 ms）就一轮补几步（上限 8 步，超出重锚丢弃 → 变慢而不卡死）。
  **时间基准是绝对的**：目标墙钟时刻 = `pace_start + frame×dt`，跑完睡到"下一帧应开始"的时刻，
  睡眠过冲下一轮用更短睡眠吸收（不累积漂移）。补步有**预算**：按上一轮实测单步成本，一轮最多多做
  ≈1 帧的工作量；单步成本已 ≥ dt（机器本来就跑不动 1x）时不补步、直接丢弃积压 → 游戏时间变慢，而不是
  "越补越慢 + 突发卡顿"。落后 >8 步（卡顿/断点）也重锚（丢弃积压）；`MAQUE_TRACE_PACE` 的"重锚定"
  只在真卡顿时增长（Debug+ASan 下 `scenes/label/label.scn` 实测 0.53x / 0 次重锚）。
  **补步只让最后一步成帧**：中间步只推进模拟（`step_frame(false)`，不渲染/present/不刷 FPS/不发 Tracy FrameMark），
  所以一屏一帧最多渲染一次 —— 旧实现每步都 render+present，补 2 步 = 渲染两帧 → 越补越慢，
  Tracy 里就是 22/15/21/11 ms 长短帧成对抖动。逐帧输出（`--shot-seq`/`MAQUE_CAPTURE`/`MAQUE_FRAMES`）自动退回
  "每步都成帧"（否则帧号与画面对不上）。
  以下情形**不限速**（保持"尽快出结果"，测试/CI 依赖它）：无窗口（`MAQUE_HEADLESS=1` 等）、
  `--shot`/`MAQUE_SHOT`、录制/回放。显式覆盖 `MAQUE_PACE=0|off` / `1|on`；
  诊断 `MAQUE_TRACE_PACE=1` 打印"墙钟 / 仿真 / 速率 / 睡觉 / 重锚定次数"。
  **Tracy 的 Frame 时间 = 上一轮 sleep + 本轮成帧工作量**（FrameMark 在 present 之后），不是纯场景耗时。
  （历史坑：完全不限速时动画跟着机器速度跑，实测窗口下 **2.7 倍速**；
  只 sleep 不补步时，渲染慢的机器上又变成 **0.58 倍速**。）
- **两类图元：textured（实例化矩形/圆）与 mesh（任意三角网格）**：
  - `textured`：一个实例 = 一个矩形/圆，逐实例一次变换 —— 精灵/字形/UI 用。
  - `mesh`：**逐顶点** pos/uv/color + 索引缓冲 —— 骨骼动画（Spine）那种"一帧一变形的网格"用。
    顶点缓冲 stride 32B（pos.xy / uv.xy / col.rgba，见 `assets/builtin/shaders/mesh/shader.wgsl` 顶部），
    提交走 `mq_renderer_v4::render_ui_views(self, tw, th, views, nviews, items, count, meshes, mesh_count, masks, mask_count, bg, out, out_size)`。
  - 两者**共用同一份相机 uniform 布局**（48B：size/view/cam/zoom/rot/pan/eye），且顶点都已是
    "渲染目标像素空间、y 向下"→ 变换逐项一致（**不要再翻 y**）。
  - 剔除开关：`-DMAQUE_SHADER_MESH=OFF` 时不生成/不链接，gfx 取不到时打印原因并跳过网格图元。
  - **成帧性能（勿回退）**：gfx 每视图只开**一个 render pass**，图元/网格命令在同一 pass 内切
    pipeline/bind group/scissor 完成（bind group 按 solid/textured/mesh 状态缓存）。
    ⚠️ 曾按"每条命令一个 pass"实现 → `all.scn` 331 条命令 = 331 次 BeginRenderPass，
    render 从 8.4ms 涨到 12.5ms；改成单 pass 后 Debug+ASan ~8.4ms / Release ~5.1ms。
  - **帧预算诊断**：`MAQUE_TRACE_STATS=1` 每 30 帧打印 `logic/render/present/draws/tris/target`。
    主循环每个模拟步都渲染+present 一次 → **屏幕 FPS ≈ 1000 / (logic+render+present) ms**；
    单步 >16.7ms 就上不了 60fps（Debug+ASan 构建比 Release 慢 ~2 倍，属预期）。
  - **2D/UI drawcall 合批（`modules/render/gfx/src/ui_batch.{h,cpp}`，类 `UiBatcher`）**：2D 图元按
    渲染状态分组（solid 一批 + 每个贴图/字体图集一批），把 O(控件数) 的绘制降到 O(状态数)；
    顺序安全用"8 设计单位粗网格占位 + 不安全就切段（段间保持画家序）"保证
    → 分组/画家序两种模式的 PPM **逐字节一致**（`ui_batch_e2e`）。**所有 2D 图层**都参与分组
    （layer 0 精灵 / layer 1 UI），网格图元（spine/ImGui）作屏障。
    `MAQUE_UI_BATCH=0` 关分组（A/B 参考）、`MAQUE_TRACE_BATCH=1|2` 打印 `[ui_batch]` 批次数/逐批明细。
    回归：`ctest -R 'ui_batch|ui_atlas'`（单测 + `scenes/ui_batch/*.scn` 端到端）。
  - **2D/UI 动态图集（`modules/render/gfx/src/ui_atlas.{h,cpp}`，类 `UiAtlas`）**：2D **小图**
    （`scn.Sprite` / `ui.Image`）并进**预分配 1024²** 纹理（shelf 打包 + 1px 外扩边 +
    `copyTextureToTexture`），UV 重映射后交给 `UiBatcher` 合并（示例场景：119 图元 110 → 3 draws）。
    准入 = `create_texture2` 的 2D / RGBA8 / 单 mip / clamp 且任一边 ≤ 图集/4（`Texture::ui_atlas_src`）。
    **与字体图集分开**（字体走旧 `create_texture` → 永不进图集）；**spine / ImGui / 任意 mesh
    图元不参与自动合图**（渲染器排除本帧 mesh 页纹理；spine 页另走 `load_texture_raw()`，
    从源头不置可打包标记）。
    `MAQUE_UI_ATLAS=0` 关闭（A/B 像素逐字节一致）、`MAQUE_UI_ATLAS_SIZE=N` 改边长（默认 1024）；
    `MAQUE_TRACE_BATCH=1` 的 `atlas=<张数> atlas_items=<重映射图元数>` 是诊断口径。
    改 `load_texture` 语义（2D 贴图统一 create_texture2，默认 clamp）时**必须**跑
    `ctest -R 'ui_atlas|spine|label|twocolor|text_pixel'` + 相关 2D 场景的 PPM A/B。
  - **draw 统计口径**：F4 面板 / `[stats] ui_draws` / `mq_frame_stats.draws` 取渲染器的
    `last_2d_batches()`（真实 2D 批次 = 实例化批次 + 网格），**不是图元数**；老插件没有该函数
    （`MQ_RENDERER_HAS` 回退图元数）。
  - **`ui.Image` 渲染**：`texture` 是**字符串路径**（与 `scn.Sprite.texture` 同一套约定，
    支持 `#filter=nearest`），**不是** asset_ref；尺寸取 `ui.Control.offset_max`、缺省用装配期缓存的
    贴图尺寸；`region` = 归一化 UV、`modulate`/`flip_h/flip_v` 生效；layer=1、z=`Control.z_index`
    （默认 0，在文字 z=100+ 之下）。**九宫格已实现**：`nine_patch_margin` `{左,上,右,下}` 按
    **源图像素**解释，提取期展开成最多 9 个同贴图/同裁剪图元 → 原子级合批（9 块仍是一次
    drawcall；进 UI 图集后也一样）。目标过小时边距按比例压缩，角不重叠；`flip_h/v` 镜像
    中心与 UV（textured shader 允许 `uv.z < uv.x` 表示反向采样，不再把 flip 当“整图”）。
    `KeepAspect* / Tile` 仍未实现（按 Scale）。
  - **UIMask / ClippingNode（`ui.Mask`，与 `ui.Control` 同挂）**：P0 支持 `MaskMode::Rect` +
    `clip_children` + **`invert`（reverse）**。裁剪不是 stencil：提取期把可见区表示为**矩形集合**
    （普通 Mask 求交；reverse 把矩形差集切成上/下/左/右最多 4 块），每个图元只带一个裁剪矩形，
    gfx 用 scissor 绘制；只把与该带相交的 9-patch 块放进该带（按可见 AABB 求交），
    因此同一裁剪区的 9-patch 块仍合批；reverse 的 4 条带各成一批（总 draw = 背景 + 4，
    而不是图元数）。嵌套 reverse 也精确（块数上限 64，超出退化为包围盒）。
    命中测试用同一矩形集合：洞内 `ui_hit_at=-1`。`mask_mode` 的圆角/纹理/stencil、`feather`
    尚未实现（当前按矩形处理）。图元 ABI 追加 `clip_x/y/w/h`（设计坐标，屏幕 y 向下）+ v4
    的 `mask` 索引/`mq_renderer_mask` 链；渲染器 **v2 → v3 → v4**（`maque.renderer.v4`）。
    测试场景**按特性独立**：
    `scenes/ui_patch/{nine_patch,nine_patch_gallery,mask_normal,mask_reverse,mask_gallery,nine_patch_mask,mask_hit}.scn`，
    mask 子图统一用本目录的 `girl.png`（1024×1536 大图，不进 UI 图集）；
    CTest 分别为 `nine_patch_scene_e2e` / `ui_mask_{normal,reverse}_scene_e2e` /
    `nine_patch_mask_scene_e2e` / `ui_mask_hit_scene_e2e`；另有用法对比
    `nine_patch_gallery_scene_e2e`（尺寸/翻转/region/无 Control/合批）与
    `ui_mask_gallery_scene_e2e`（normal/reverse/nested/clip_self/button/text）；
    `ui_batch.scn` / `ui_atlas.scn` 也各挂一张本目录的 `girl.png`（大图不进图集）。
    聚合回归 `ui_mask_nine_e2e`。
  - **ui.ListView（大文本 + 任意 UI 子节点）**：与 `ui.Control` 同挂，`Control.offset_max` 为视口；
    运行时创建 **content_root**，把直接子节点（Button/Sprite/Label/Image/子树）收拢到其下，
    滚动只移动 content_root；`text` 非空时自动生成 `scn.Label` 承载全文。纯子节点模式用
    `item_count/item_extent/spacing` 定义内容高度。滚轮（指针在视口内）+ 视口内拖拽
    （`dragging`/`drag_start_*`）改 `scroll_pos`（归一化），释放后 `inertia`/`friction` 惯性滑动；
    滚动条**可触摸**（thumb 拖动/轨道跳转+拖动），thumb 长度=视口/内容，右下角
    `show_scroll_percent` 胶囊显示百分比；`scroll_offset/content_height/scroll_velocity` 为派生像素/速度。
    `clip_content=true` 时 `compute_ui_clip` 把子树裁到视口（与 `ui.Mask` 矩形集合求交），
    提取期剔除视口外图元/字形/Label 节点（`ui_batch` items 可验证）。**程序化 alpha mask**：
    `fade_top/bottom/left/right` + `fade_curve` 生成 mask 记录链，图元携带 `mask` 索引；
    `fade_unit` 可选 Pixels / Percent；`solid`/`textured` shader 逐片元算四边 smoothstep，
    嵌套 ListView 相乘；`content_alpha` 可 tween 做整体淡入/淡出；滚动条/百分比不受内容
    fade 影响。`frame3d.masks/mask_count` 让直呈路径也走同一 mask。样例
    `scenes/ui_list/{list,items}.scn`，回归 `ctest -R 'ui_list_e2e|ui_list_items_e2e'`
    （滚轮/拖拽/滚动条/惯性、视口外零像素变化、子节点剔除、fade A/B）。样例
    `scenes/ui_list/fade.scn` 演示 Percent 边缘 fade + 一次性 `content_alpha` 淡入。`item_template`
    模板虚拟化仍是后续项。
- **性能分析 Tracy（docs/29）**：默认**零开销**（客户端手动启动，普通运行不监听端口/不占线程）；
  游戏里 **F3** 启动客户端并拉起 profiler GUI，或 `MAQUE_TRACY=1` 启动即开（等外部连）。
  GUI/CLI 二进制不入库：Windows 跑 `tools/tracy/get-profiler.ps1` 下载官方包；
  Linux/macOS 跑 `tools/tracy/build-profiler.sh`（F3 的 GUI）与 `build-capture.sh`（CI 抓 trace），
  都装到 `.deps/tracy/`
  （`MAQUE_TRACY_PROFILER=<exe>` 可覆盖路径；`MAQUE_TRACY_PORT` 改端口，默认 8086）。
  Linux GUI 默认 X11 后端（XWayland 有标准标题栏）；Tracy 的 Wayland 后端在只支持 CSD 的
  GNOME 下没有窗口头部，纯 Wayland 会话用 `build-profiler.sh --wayland` 显式构建。
  埋点**只用** `modules/core/tracy` 的 `MQ_TRACY_*` 宏（模块颜色/命名/开关一处管理，
  `#include "core/tracy/mq_tracy.h"`）；只加在**外层入口**，不要进热内循环；新增模块色改
  `mq_tracy.h` 的 `Module`/`color()`。`-DMAQUE_TRACY=OFF` 时全部宏 no-op。
  **内存域（docs/29 §10）**：`script / node / texture / gpu / font / heap` 六条曲线 + `mem/area/*`
  （UI/3D 暖色、System/Script 冷色）；`MAQUE_TRACY_MEM_REPORT=1` 打印文本表（无 GUI 也能看），
  `MAQUE_TRACY_MEM=0` 运行时关闭；`-DMAQUE_TRACY_MEMORY=OFF` 编译期剔除；
  `-DMAQUE_TRACY_ALLOC=ON` 才启用全局 new/delete 拦截（+16B/块，Windows+ASan 不兼容）。
  `MQ_TRACY_MEM_ADD/SUB/SET/ZONE/DELTA`、`MQ_TRACY_ALLOC_EVENT/FREE_EVENT`、`MQ_TRACY_LOCKABLE` 等宏
  见 `mq_tracy.h`；测试 `ctest -R 'tracy|tracy_mem'`。
  ⚠️ Tracy 客户端配置必须含 **`TRACY_NO_CRASH_HANDLER`**（与 ASan 冲突：不关时 Debug+ASan 下
  `tracy-capture` 只能收到 3 帧/0 zone，关掉才正常）。
  无 GUI 抓 trace：`MAQUE_TRACY=1 MAQUE_WINDOW=0x0 ./maque_player <scene> &` +
  `.deps/tracy/tracy-capture.exe -o out.tracy -a 127.0.0.1 -p 8086 -s 2`；测试 `ctest -R tracy`。
- **Linux 采样剖析 perf（docs/35，Linux only；不接 oprofile）**：Tracy 看“一帧内各段 zone”，
  perf 看“几百帧里 CPU 花在哪些函数/源码行”。Linux 默认 `MAQUE_PROFILE=ON`（只加 `-g -fno-omit-frame-pointer`，
  不改优化级别）；`-DMAQUE_PROFILE=OFF` → stub（控制面 `supported:false`），其它平台自动关闭。
  启用：`MAQUE_PROFILE=1 [MAQUE_PROFILE_FRAMES=N] [MAQUE_PROFILE_START=N] [MAQUE_PROFILE_DIR=…]`
  （默认 `.maque/profile/run-<时间戳>`，不入库）；录制中 **F5** 开关（引擎热键，不下发给脚本）；
  **F4 → 性能分析（perf，Linux）** 也可开始/停止（停止同步生成报告，可能阻塞数秒）。
  控制面 `Perf.profile_status/start/stop/report/mark`；`start/stop/mark` 是变更类（启动外部进程/
  写产物）→ 只读会话被 `-32001` 拒绝，启动期 `MAQUE_PROFILE=1` 不需要写权限。
  产物：`perf.data` / `perf.log` / `perf-report.txt` / `hotspots.json` / `meta.json`（+ Python `report.md`）。
  **退出默认只停 perf、不跑 `perf report`**（长录制会让关窗口看起来卡死；2s 后 SIGKILL）；
  `MAQUE_PROFILE_REPORT_ON_EXIT=1` 才在退出时出报告，或事后 `maque_perf.py report --data <dir>`。
  **agent 自动优化闭环（唯一支持方式；引擎不自动改代码）**：
  ```bash
  python3 tools/perf/maque_perf.py check --binary <player>
  python3 tools/perf/maque_perf.py record --out .maque/perf/base --frames 600 -- <player> <scene>
  # 读 report.md / hotspots.json 的 source+module+percent，一次只改一个热点
  python3 tools/perf/maque_perf.py record --out .maque/perf/cand --frames 600 -- <player> <scene>
  python3 tools/perf/maque_perf.py compare --baseline .maque/perf/base --candidate .maque/perf/cand --fail-on-regression
  python3 tools/perf/maque_perf.py bench --out .maque/bench/base --frames 600 --reps 3 -- <player> <scene>
  ctest --test-dir build --output-on-failure
  ```
  阈值：每侧 ≥2000 samples、热点变化 >3% 相对值且 >0.5pp、bench 用 3 次中位数；不要在 Debug/ASan
  上比绝对毫秒。权限：`perf_event_paranoid<=1`（`sudo sysctl kernel.perf_event_paranoid=1`）或
  `CAP_PERFMON`；容器 `--cap-add=PERFMON`。无权限的 CI 用 `tests/data/perf/fake_perf.py` 跑
  `profile_e2e`（生命周期/控制面），固定文本跑 `perf_report_e2e`（解析/回归门）；测试
  `ctest -R 'profile|perf_report'`。禁止把 `perf.data` 入库（大且不可复现）。
- **节点属性对渲染生效（含层级累积）**：`node_set_angle`（度）/`node_set_scale`/`node_set_opacity`
  影响**自身与子树** —— 提取时沿父链累积（角度相加、缩放相乘、透明度相乘并夹 [0,1]），
  `node_set_active(id,0)` 隐藏整棵子树。所以"炮塔挂在车体下、各自转向"这类层级结构直接可用：
  子节点的角度是**相对父节点**的局部角。
  （历史坑：这些字段曾被提取整个忽略 → 四个 API 静默无效；渲染项 ABI 本来就有
  `rotation`/`a`/`half_w`/`half_h`，只是没填。）
- **脚本键码是"引擎规范键空间"**：`MQ_KEY_*`（空格=2、回车=3、Tab=4、退格=5、左右=6/7、上下=8/9）
  + **大写 ASCII**（'w' → 87）。真实设备事件在平台边界经 `key_from_sdl` 归一化，
  `.sim.json` 注入经 `mq_sim_normalize_key` 归一化 —— **两条路径同一套码**，脚本只需认一套。
  写 `.sim.json` 时用 SDL 风格码（空格 32、'w' 119、方向键 0x40000052 等）也可以，会被自动转换。
  （历史坑：两条路径语义不同 → 回放/热更/CI 与真机不一致；按 raw SDL 码判断按键的脚本永不触发。）
- **控制端点 / Inspector（plans/17、docs/09/11）**：`MAQUE_INSPECT=7777`（或 `tcp:7777` / `uds:/tmp/maque.sock`）
  在游戏内开一个**单线程、非阻塞、帧边界轮询**的 JSON-RPC 端点（与 stdin 控制面同一 dispatch，无线程 → 不改确定性）；
  默认**只读**（D2）：变更类方法（`control_list` 里 `control_mutating` 列出的）返回 `-32001` 并计入 `Control.info.rejected`；
  加 `MAQUE_INSPECT_RW=1` 才允许编辑。inspector 工具（独立进程，ImGui + SDL2 软件渲染）：
  `./build/samples/inspector/maque_inspector --connect 7777`（`--headless <方法…>` 用于 CI，无需显示器）。
  面板：场景树 / 属性（反射驱动，`Scene.get(id,"")` dump 组件全字段）/ 控制台（手写任意方法，与 MCP 同源）/
  **字体图集**（`Font.info`/`Font.glyphs`/`Font.atlas`：看动态图集的实时状态、缩放查看、悬浮显示码点与图集矩形）/
  **预览**（`Capture.screen`：分块传 PPM，可调刷新间隔与缩略图尺寸）/ 模式。
  界面字号：`--font-size`（默认 42px）、`--ui-scale`（连样式一起缩放）、`--tab <面板名>` 直接打开某面板；
  **键盘切页**：`1`~`5` 直选、`Ctrl+Tab` 循环（鼠标不便时用；状态栏有提示）；
  窗口默认**置顶**（`--no-on-top` / `MAQUE_INSPECTOR_ON_TOP=0` 关闭）与 `--pos x,y` 定位 ——
  否则容易被游戏窗口盖住（点击落到游戏上，表现为"tab 点不动"）。配对着用时游戏侧**不要**加 `MAQUE_ALWAYS_ON_TOP`。
  环境变量：`MAQUE_INSPECTOR_FONT_SIZE` / `MAQUE_INSPECTOR_UI_SCALE` / `MAQUE_INSPECTOR_ON_TOP` / `MAQUE_INSPECTOR_POS`；
  诊断/自测注入（本机 XTest 无法移动指针，故用这两条；两者都走真实事件路径）：
  `MAQUE_INSPECTOR_FAKE_KEY=3`（按键切页）、`MAQUE_INSPECTOR_FAKE_CLICK=x,y`（真实挪指针 + 三段式点击）、
  `MAQUE_INSPECTOR_FAKE_CLICK=sweep`（沿 tab 栏扫描点击，验证所有标签页可点）；
  配合 `MAQUE_INSPECTOR_TRACE=1` 打印鼠标 pos/down/clicked/悬停控件/悬停 tab/当前页。
  **点击被"抢回"的坑**：给标签页长期传 `ImGuiTabItemFlags_SetSelected` 会每帧强制选中，
  鼠标点选会被立刻覆盖；请求必须"满足后即清空"（请求页 / 当前页分离）。
  **二进制传输**：控制面是行分隔 JSON → 图集/画面走 **base64 分块**（`offset`/`max`，单块 ≤48KB，客户端在途上限 4 且偏移递增）；
  自建纹理必须 `ImGui::RegisterUserTexture()`（1.92+ 的外部纹理 API），否则后端不创建 SDL_Texture（白图）。
- **引擎侧 ImGui 调试面板（docs/28）**：`modules/ui/imgui` + `modules/runtime`。**默认不显示**（`MAQUE_IMGUI=1`
  或游戏内 **F2** 打开）；打开后 stats 面板（FPS/logic/render/draws/tris/frame/target）+ 74 个 `imgui_*` 脚本函数。
  **F4** 弹出**引擎选项**面板（rendered/textured/solid/wireframe、3D/2D 图层、MSAA（主输出）与
  RenderTexture MSAA（相机离屏纹理，`rt_msaa`，逐目标解析见 docs/33 §11）、默认太阳光、
  主相机 near·far、**后处理 PostEffect**：曝光/ACES、Bloom、暗角、色差、色彩分级——gfx 内建
  shader `post`，**默认只叠加 3D 层**（2D/UI 在 post 结果之上叠加；`post_2d=1` 才整帧），
  默认关闭，见 docs/13 §后处理；其中 textured = base-color 贴图且无光照；
  `MAQUE_ENGINE_OPTIONS` 给启动初值，
  只在成帧时生效的视图层覆盖，不写场景/不进快照）。**F2/F4 互不干扰**且作为引擎热键**不再下发给脚本**
  （避免开关面板时双触发游戏键）；F4 自己打开的 ImGui 在收起面板时恢复关闭。**帧时序**：脚本阶段只
  **录制** ImGui draw list → 引擎渲染到 CPU 像素 → `mq_platform_draw_rect` 游戏帧进 `SDL_Renderer` 后台缓冲 →
  `mq_imgui_backend_render` 官方后端单独一趟 pass 叠画 → `mq_platform_present_ui` **只 present 一次**。
  **窗口呈现唯一通道 = SDL_Renderer，禁止 `SDL_GetWindowSurface`**（SDL2 不允许与 renderer 混用；
  混用会导致"imgui 一开、游戏画面不上屏"——已踩过）。面板拖动/缩放交给官方后端，**不要**再加
  `NoMove|NoResize`。无窗口/`MAQUE_PRESENT=off` 时回退自研网格链（面板进 `--shot` 像素缓冲）。
  **UI 度量固定 = 屏幕分辨率派生**（`imgui_resolve_metrics`：`ui_scale = 屏幕逻辑高/1080`，
  正文 15、标题 = 正文×4/3，面板 = 正文×16×正文×10；`MAQUE_IMGUI_SCALE` / `MAQUE_IMGUI_FONT_SIZE`
  = 正文字号 覆盖）：**窗口大小/场景分辨率/视图数不参与**，别再用 `win_w/TW` 当字体倍率
  （会把面板大小绑到窗口 → "标题太大/有的窗口又偏小"）。**显示空间 = 实际画到的像素空间**：
  官方后端 = 绘制区**设备像素**，网格链（直呈/无窗口）= **渲染目标像素 TW×TH**（gfx 对
  `MQ_IMGUI_LAYER` 用恒等视图）；鼠标事件是窗口**逻辑**像素 → 统一乘 `imgui_show_scale()`
  （显示/逻辑），**不要**按 Canvas 的 offset/scale 反算（那样直呈下点击/拖动会整体偏移，
  见 docs/bugs/010）。
  测试：`ctest -R 'imgui|imgui_present_e2e'`（后者断言游戏上屏 + 拖动后位置变化 +
  换窗口后 UI 度量逐字一致 + software 回退 + 直呈的 F4 对照与拖动）。
- **音频（docs/30）**：`modules/world/audio` **分层**——`maque_audio_core`（Mixer/解码，无 SDL）
  + `maque_audio`（C ABI 门面 + **可替换设备后端**）。只有 `src/backend_sdl.cpp` / `backend_null.cpp`
  碰设备；换 miniaudio/SoLoud 只需实现 `AudioDevice` 接口 + CMake 加一个源文件，核心/解码/ABI/runtime 不动。
  **默认 null 后端**（逻辑与脚本可用、CI 静音）；`MAQUE_AUDIO=sdl|auto|1` 开设备
  （CI 可 `SDL_AUDIODRIVER=dummy`）。脚本：`audio_play(path, volume, loop, bus)` /
  `audio_stop/pause/set_volume/set_pitch/state/playhead`、`audio_set_listener`、`audio_master_volume`、
  `audio_bus_volume`；`playhead` 按**模拟 dt** 推进（不进 checksum，docs/30 §5）。
  **组件**：`AudioSource`（`autoplay`、每帧 volume/pitch/空间化同步、`state/playhead/voice` transient 回写）与
  `AudioListener`（世界位置 + 节点 angle；`master_volume` 变化才下发）；字段用 **string 路径**（`clip/bus/curve`，
  不是 `asset_ref`，见 docs/27 §6）。`MQ_ASSET_KIND_AUDIO`（`.wav/.ogg/.mp3`）已加；
  **解码**：WAV/OGG（vendored `third_party/stb_vorbis`）/MP3（`third_party/dr_mp3`），解码器表在
  `modules/world/audio/src/decode_wav.cpp`。
  **离线抓音**：`MAQUE_AUDIO_CAPTURE=<wav>` → 强制 null 后端，每模拟步 `mq_audio_mix` 后写 PCM16 WAV
  （确定性；e2e 断言 RMS 非静音）。
  **控制面**：`Audio.info/voices`（只读）、`Audio.play/stop/set_master/set_bus`（变更类；voice 用字符串句柄）。
  测试：`ctest -R 'audio'`（单测 + `audio_e2e`：null/OGG/组件/抓音 + SDL dummy + `audio_control_e2e`）。
- WebGPU 需 `third_party/wgpu-native/lib/libwgpu_native.so`（二进制**不入库**）。
- 系统依赖：SDL2 / libcurl / libwebsockets / HarfBuzz（`libsdl2-dev libcurl4-openssl-dev libwebsockets-dev libharfbuzz-dev`）。
- 已 vendored：`third_party/quickjs-ng`（JS 后端）、`third_party/lua`（Lua 5.4 后端）、`third_party/wuffs`、
  `third_party/basisu`（KTX2/Basis Universal 转码，Apache-2.0）、
  `third_party/libunibreak`（UAX #14/29 换行与字素边界，zlib）、
  `third_party/imgui`（master；**inspector 与引擎侧 `modules/ui/imgui` 共用**，见 docs/28）。

## 硬约定（改代码前先读）

1. **语言**：C++23（`CXX_STANDARD 23`）；纯 C 模块用 C11。
2. **输出**：一律 `std::print`（`#include <print>`），**不要 `std::printf`**；stderr 用 `std::print(stderr, ...)`；`FILE*` 场景用 `std::print(f, ...)`。
3. **跨模块接口**：只暴露 **C ABI**（`extern "C"` + 版本化 vtable，见 `docs/02`）。
   禁跨边界异常/RTTI/STL；**分配者释放**；引用用**句柄**（`{index,generation}`）而非裸指针。
4. **无全局可变状态**（多实例，不同实例各持一份）。
5. **确定性**：模拟单线程、固定步长、引擎 RNG、帧内不发异步、**脚本 cycle GC 仅帧边界**（`docs/10/14`）。
6. **不做无关注释**；不改与本任务无关的文件。
7. **构建产物不入库，但生成物入库**：
   - 不入库：`build/`、`third_party/wgpu-native/lib/*`。
   - **入库**：`modules/core/data/generated/`（生成的头/绑定/描述符/JSON/**API.md**/**TYPES.md**）
     —— 生成的公开接口是交付物，改 `schema/` 后必须重新生成并提交（`ctest -R codegen_drift` 会抓漂移）。

## 架构核心

- **声明 + 生成（单一真相 = `modules/core/data/schema/` 目录）**——**引擎的一切公开接口只声明一次**
  （`docs/21` §1；手写公开接口 = 漂移之源）：
  | DSL 段 | 声明内容 | 生成产物 | 编译目标 |
  |--------|----------|----------|----------|
  | `class_list` | 数据类型（struct/enum） | `maque_types.h` + `maque_desc.*`（含 `init_defaults` 默认构造器）+ `maque_schema.json` | `maque::schema` |
  | `api_list` | 引擎函数接口 | `maque_api.h`（声明）+ `maque_bindings.cpp`（**JS 绑定**） | `maque::api` / `maque::genbind` |
  | `interface` | 插件接口 | `maque_ifaces.h`（C vtable + 名称/版本宏） | 各模块 |
  | `control_list` | 控制面方法（AI 面，docs/11 §3） | `maque_control.h`（处理器声明）+ `maque_control_gen.cpp`（注册表 + 类型化 MCP `inputSchema`） | `maque::gencontrol` |
  | `callbacks` | 脚本事件回调（docs/14/19） | `maque_events.h` + `maque_events_gen.cpp`（回调枚举 + `on:` 输入映射 + 精确派发） | `maque::genevents` |
  | `module_abi` | 模块 C/C++ ABI（跨模块公开面，**20 个模块全覆盖**） | `abi/<module>.h`（纯 C 头 + `MQ_<MOD>_ABI_VERSION/IFACE_NAME` 宏；`language: cxx` + `namespace:` 时生成 C++ 命名空间声明） | 各模块（原手写头退化为 `#include` shim） |
  - 生成物在 `modules/core/data/generated/`（**源码树、随仓库提交**；构建配置期自动生成）；
    **改接口一律改 `schema/`（一个文件一个 namespace，目录镜像 `modules/`），不要改生成物或 shim 头**。
    人读文档：`generated/API.md`、`generated/TYPES.md`；schema 目录/import 规范：`modules/core/data/SCHEMA.md`。
  - 加一个 schema 文件 = 在 `schema/<区>/<模块>.yaml` 新建（目录层级镜像 `modules/`）+ 在入口
    `schema/schema.yaml` 登记；有依赖就写 `- imports: [./x.yaml]`（结构引用必须落在 import 闭包内，
    `ctest -R schema_imports` / `node parser.js --check` 会校验）。
  - **MANUAL**：`api_list` 项可带 `manual: "<header>"` → 生成器只 `#include` 该头（实现内联于头，不重复声明）。
  - 加控制面方法 = 在 `control_list` 加一条 + 实现 `mq_control_<Domain>_<method>`（签名见生成头）。
  - 加模块 C ABI 函数 = 在 `module_abi.fns` 加一条；结构体/枚举/宏同理（`structs`/`enums`/`macros`）。
  - ABI 由静态断言守卫（如 `modules/world/physics/tests/physics_test.cpp` 的尺寸/偏移断言），漂移即编译失败。
  - `module_abi` 支持 `opaque/typedefs/consts/macros(值/`value_cxx`/`raw`)/code/structs/enums/fns`；
    迁移工具：`tools/hdr2abi.py`（头 → DSL）、`tools/migrate_abi.py`（转换 + 合并进 `schema/`）。
    **改接口只改 `schema/`，不要改 shim 头或生成物**。
- **反射中枢**：`mq::reflect`（id/名/路径查询、标量读写、visitor）；持久化 `maque::persist` 反射驱动。
- **运行时（浏览器）**：`modules/runtime` 的 `mq_run_scene(path)`：加载 `.scn` → 反序列化 → 加载 `.js` → 固定步长循环 → WebGPU 渲染 → 退出。
  宿主 `samples/player` 仅一行；**游戏逻辑全在资源**（`scenes/*.scn`、`scenes/*.js`）。
- **渲染**：`maque::gfx`（wgpu-native）。注意：该构建的 `wgpuInstanceWaitAny` **未实现**，异步统一用 `wgpuInstanceProcessEvents` 轮询。
- **场景模型（Scene Tree · Node + Components）**：**节点树是唯一模型**，`SceneNode` 显式持有
  `parent + children[]`（有序 = 声明/id 序）与**组件槽表**（`type_id → {desc 缓存, 反射 blob}`）；`id` 只是脚本/快照/控制面的稳定句柄，
  **不是存储槽**。runtime 里**没有 ECS/archetype/系统调度**：全树遍历只有 `Scene::visit()`（前序 DFS），
  每帧一趟 `Scene::update_world()` 把局部 Transform 累积成世界坐标/矩阵，并把
  `active/angle/scale/opacity` 沿树累积成 `visible/world_*` 派生缓存。
  位置真相在 Transform 组件（无 Transform2D 的节点用 `local_x/local_y` 兜底），改 `world_*` 会被下一帧覆盖。
  渲染/物理/UI/命中都按**组件角色**从树访问结果只读提取（高基数仍用专用数组，如粒子）。
  **内置组件不查字段名**：schema 生成 `mq::schema::type_id_v<T>`，runtime 用 `as_component<T>` 判型后
  直接读写生成 struct 的成员（`scn.Sprite`/`ui.Control`/`render.*`/`physics.*`/`audio.*`/…）；
  `mq_reflect_field` 只用于自定义组件、脚本按名访问、序列化与编辑器路径。
  脚本两面同一模型：`node_*` 是树语义规范面，`entity_*` 是**按 id 寻址的兼容别名**。
  `.scn` 的 `children`/`parent` 语义不变（加载时经 `Scene::attach` 建树，快照只存 parent、恢复后重建 children）。
  控制面 `Scene.expand_prefabs` = 展开 PrefabInstance（旧名 `Scene.bake` 为兼容别名，已弃用）。
- **场景实例（docs/32，P0–P2 已落地）**：`.scn` = 节点树 + 行为（`script`/`scripts`）；节点挂
  `scn.SceneInstance{source}` 即加载期实例化**带行为的子场景**（每实例独立 `mq_script_bus`/VM、生命周期与事件作用域；
  根场景 = 0 号实例）。`on_start` 后序（子先父）、`update` 前序（父先子，paused 跳过）、`on_destroy` 后序；
  `node_on` 记录 owner_instance（子实例只能注册自己子树；越界拒绝），`node_emit` 冒泡但只调处理器所属实例的 VM。
  动态接口（脚本 / 控制面）：`scene_instantiate(parent,path,params)`（句柄立即分配、帧边界构建）、
  `scene_unload/reload`、`scene_set_instance_paused/active`、`scene_instance_*` 查询、`scene_self/self_root`、
  `scene_emit`；控制面 `Scene.instances/instance_info/instantiate/unload_instance/reload_instance/bake_instances`。
  **实例参数（docs/32 §16.2）**：`scn.SceneInstance.params`（JSON）+ `scene_instantiate` 第三参数 →
  子场景 `scene_self_params()` 读取；`scene_instance_params` / `scene_set_instance_params`（构建前生效）。
  **全局脚本（§16.1）**：`scn.Scene.global_script` 独立 VM/总线，跨 `director_load_scene` 保留，
  派发在实例之后、overlay 之前；`global_emit(event,value)` 显式调用其命名处理器（跨场景服务入口）。
  **全局状态（§16.3）**：`global_set/get/set_text/get_text/has/remove/clear/keys`，Engine 内唯一一份、
  所有 VM 共享、跨场景保留；空状态不进 `world_checksum`；快照 `MQGL` 块先于实例表恢复。
  动态实例自动建的挂载壳由 `owns_shell` 在卸载时删除（§16.4）；实体 id 水位跨场景/热重载/回滚保留
  （常驻脚本持有的陈旧 id 绝不别名新场景实体）。
  预算：实例数默认 256（`MAQUE_SCENE_INSTANCE_LIMIT`）、嵌套深度 16；循环源链报错不崩。
  样例 `scenes/nested/` 与 **`scenes/td/`（小小塔防：3 塔/4 敌人/3 关卡/菜单 + 全局脚本/状态）**，
  测试 `ctest -R 'scene_instance|scene_serialization|td_e2e'`。
  **序列化（docs/32 §6/§15，已落地）**：`Scene.save` 反射写全部场景字段（`version:2`，旧文件兼容）；
  未烘焙实例只写 `SceneInstance` 引用、不落子树；`bake_instances`/`detached` 才写自包含内容；
  连续保存逐字节一致；`load(save(scene))` 的 12 帧 `world_trail` 与原始一致；`World.snapshot/restore`
  含实例表（VM 状态不落盘，restore 后 on_start 重注册）。
  快照恢复在**实例结构相同**时保留现有 VM/脚本状态（仅刷新归属/paused/active），结构变化才重建；
  `scene_set_instance_paused/active` 同步挂载壳组件（`Scene.save` 可持久化）。
  **热重载**：嵌套脚本按文件只重建**所有使用该文件的存活实例**的槽位；嵌套 `.scn` 源变化帧边界重建实例；
  嵌套实例实体的组件资源路径按实例 base 改写（prefab/脚本/SceneInstance 路径也按 base）。
  **切场景资源缓存**：`director.load_scene` 换 VFS 根挂载点前必须 `spine_release()` + `clear_asset_caches()`
  （tex/material/mesh/env 缓存的键是相对路径，不清会串到上一个场景——khronos gallery 贴图错）；
  回归 `ctest -R texture_switch`。
  ⚠️ 剩余：`Meta.stable_id/source_scene` 未赋值；材质文件内部贴图仍按根场景解析；子实例脚本全树可读（D4）。
  （见 docs/32 §14）

## 脚本可见 API（docs/18）

`api_list` 中的 `host` 命名空间即脚本全局函数（`global: true` → 无前缀）。本轮按参考实现的惯例补齐（对照见 docs/18）：

- **Node**：`node_set_parent/parent/child_count/child_at/find_child/find_path/set_name`、
  `node_set_position/position_x/position_y`、`node_set_scale/scale`、`node_set_angle/angle`、
  `node_set_opacity/opacity`、`node_set_z_index/z_index`、`node_width/height/set_content_size/set_anchor`、
  `node_set_active/active`、`node_destroy`（帧末生效；**连带整棵子树**）、`node_valid`
- **Component**：`node_has_component/add_component/remove_component/component_count/component_at/child_with_component`、
  `node_get_number/set_number/get_bool/set_bool/get_string/set_string`（`comp` **必须是全名 `ns.Type`**，
  短名不再解析；**慢路径**：每次按名反射，只给脚本/自定义组件用 —— 引擎内部与逐帧系统一律 `component<T>` 直读）
- **事件**：`node_on(id, event, handler)` / `node_off` / `node_emit` / `node_emit_number`；emit 沿父链冒泡，
  处理器是脚本里的全局函数名（引擎按名字回调）
- **UI 值**：`ui_set_value/ui_get_value`（ProgressBar/Slider）、`ui_set_checked/ui_get_checked`（CheckBox）
- **Director**：`director_pause/resume/paused/frame/load_scene`
- **动作/定时**：`tween_start(id, "scn.Sprite.radius", to, duration, easing)`、`tween_stop/count/progress`、
  `schedule_once/schedule/unschedule/schedule_count`

**多脚本 / 跨语言（事件总线，docs/14 §多 VM）**：`scn.Scene.scripts: ["game.js", "ai.lua"]` →
每个脚本一个 VM，由**事件总线**统一投递：**顺序 = 声明顺序**、**只投给订阅者**、**载荷只有标量/字符串**、
**错误隔离**（`mq_script_bus_error_count` 增量判定 → 写崩溃上下文）、GC 逐 VM 在帧边界。

> ⚠️ **P0 新路径（docs/34）**：带 `maque.package.json` 的 JS 场景改为**每 Engine 一个 JS VM + 每挂载点实例**
>（`this`/`self`，模块只求值一次）；`scenes/nested`、`scenes/td` 已迁移。无清单场景仍走上段旧路径（每脚本一个 VM）。

事件按**处理器名**路由（`node_on(id,"evt","on_evt")` + `node_emit_number(id,"evt",v)`）→ 语言无关，
JS 注册的处理器可由 Lua 触发，反之亦然。宿主/工具用控制面 **`Scene.emit`**（变更类方法，只读会话拒绝）。
样例：`scenes/multilang/`（JS 玩法 + Lua AI）；测试 `ctest -R multilang`。
**热重载（按文件、原子，docs/14 §热重载）**：`MAQUE_WATCH=1` 监视场景 + **全部脚本**；
只重建**改动的那一个** VM（其它脚本状态保留）、**槽位不变**（投递顺序不变）、
新 VM eval **成功才换入**（失败保留旧 VM → 热更出错不致命），换入后只对新 VM 派发一次 `on_start`
（重新注册事件处理器）。测试 `ctest -R hot_reload`。
⚠️ 长跑进程的日志在重定向到文件时是**全缓冲**：测试里要 `stdbuf -oL`，否则会误判"脚本没生效"。

**脚本后端（`.js` / `.lua`）**：语言按脚本扩展名选择（`"script": "game.lua"` → Lua 后端，
docs/14）。两后端**同一套 API 面与回调**（DSL 生成绑定；`math.clamp` 等在 Lua 侧合并进 `math` 标准库）。
Lua 为沙箱运行（无 `io/os/package/debug/require/collectgarbage`），`math.random` 由引擎 RNG 接管，
GC 仅在帧边界推进（`mq_script_frame_boundary`）。加后端见 docs/14「脚本后端」一节。

**文本**：`ui_set_text/ui_get_text/ui_text_width/ui_text_height/ui_text_lines`（对 `scn.Label` /
`ui.TextLabel` / `render.RichText` 通用，按 role 定位）。排版字段：`font_size` / `align`（或 `align_h`）/
`wrap`（或 `wrap_mode`）/ `max_width` / `max_height`（高度限制；`overflow=ui::TextOverflow::Clip|Shrink`，
Shrink 二分找「能装下的最大字号」并写回 transient `fit_font_size`）/ `line_spacing`；实测结果写回 transient
字段（`text_w`/`text_h`/`line_count` 或 `text_size`/`content_size`），有宽/高限制时夹到限制值
（`wrap=None` + `max_width` 时按宽度整字形裁剪）。
**装饰（`scn.Label`）**：`bold` / `italic`（text 模块合成：FreeType 轮廓膨胀 / 0.25 剪切；图集按
(字号,码点,bold,italic) 缓存，普通样式路径逐字节不变）/ `outline_size`+`outline_r/g/b/a`（8 方向多环偏移描边）/
`shadow_x/y`+`shadow_r/g/b/a`（**文本空间像素、+y 向下**，先于字形绘制）；`ui.TextLabel`/`render.RichText`
用 `outline_color` Vec4。专用回归：`ctest -R 'label_layout_e2e|label_style_e2e'`
（换行/对齐 Begin·Center·End/宽度限制/高度限制 Clip+Shrink/颜色/透明 alpha/粗斜体/阴影/描边，含像素断言）。
富文本标记：`<color=#RRGGBB>`、`<size=NN>`、`<b>`、`<i>`、`<br/>`；`parse_tags=false` 时按纯文本渲染。
**字体解析顺序**：`MAQUE_FONT=<ttf>` → **`scenes/fonts/` 下首个 `.ttf`（仓库自带，含中文）** →
常见系统字体 → 内置 5x7 位图字体（`tools/font_gen.py` 生成）。组件级覆盖：`scn.Label` /
`ui.TextLabel` / `render.RichText` 的 `font` 字段（相对工作目录或场景目录解析）。
**字形图集按需增长**（任意 Unicode/CJK）：ASCII 预热 95 字形，其余码点排版时惰性栅格化并打包；
`mq_font_atlas_generation` 变化 → 宿主刷新纹理（**旧纹理延迟到下一帧释放**，避免帧内悬空）；
排版按 **UTF-8 码点**（非字节），CJK 逐字可断行；文本图元**两阶段**提交：先全部排版（预热图集），
再按**最终图集尺寸**算 UV（否则先排的标签会用过期 UV 采样 → 错位/重叠）。

**HarfBuzz shaping（可选依赖，默认开启）**：每个 run 用 **hb-ft**（`hb_ft_font_create_referenced`，
face 尺寸设置**之后**创建，否则 hb scale=0）做一次 shape —— 得到 GPOS kerning、GSUB 连字（fi/fl/ffi）、
combining marks/复杂脚本 shaping 的 **glyph id + design-px advance**；字形仍由 FreeType 按
`(gid, 设备 ppem, 合成 bold/italic)` 栅格化，**图集查找键从码点改为 gid**（`mq_text_glyph.codepoint`
对连字取 cluster 首码点）。`text_w/text_h/折行`按 shaped advance 计算；关闭方式：
`-DMAQUE_HARFBUZZ=OFF`（构建期）或 `MAQUE_TEXT_SHAPING=0`（运行期）→ 退回逐码点旧路径（逐字节不变）。
依赖：Windows 由 `tools/win/fetch-deps.ps1` 构建 harfbuzz 10.2.0；Linux 装 `libharfbuzz-dev`。
已知边界（P0）：不做 bidi；UAX #14 换行由 vendored libunibreak 提供（见下一段）；无字体 fallback、
每帧每 run 重新 shape（暂未做 shaping cache）；`MAQUE_TRACE_SHAPE=1` 打印每个 run 的 gid/advance/cluster。
回归：`text_test[shape]`（fi 连字 glyph_count=1、AV kerning 宽度 < A+V、关 shaping 后恢复 2/逐码点和）。

**UAX #14 换行 + UAX #29 字素边界（vendored libunibreak）**：`WORD` wrap 的断行机会来自
libunibreak（`set_linebreaks_utf32` + `set_graphemebreaks_utf32`），覆盖空格/连字符/ZWSP/CJK/
禁则/组合字等；`CHAR` wrap 仍逐 cell 断，但不会拆字素（emoji ZWJ/combining marks）。
`MAQUE_TEXT_LINEBREAK=0` 回退旧的“空格 + CJK 逐字”规则；第三方源码在 `third_party/libunibreak/`（zlib）。
回归：`text_test[uax14]`（`a-b`/ZWSP 可断，NBSP/`a(b`/`e◌́` 不可断，CJK>=3 行；关闭后 hyphen/ZWSP 各 1 行）。

**跨 run 换行与行尾空格（布局）**：先对每个 run shape，再把所有 `ShapedCell` 拼成**全局流**统一换行
（富文本标签切开的词不会在 run 边界断开；UAX #14 对**拼接后的整段文本**计算，空格断行点能看到下个 run 的首字符）；
行宽/对齐/metrics **不含行尾空格/制表符**（Center/End 不再被尾随空格推偏）。回归 `text_test[layout]`
（`A ` 与 `A` 居中位置相同/w 相同；`x <b>hel</b>lo` 与 `x hello` 都在词边界换行；`aaa bbb` 首行宽=aaa）。

**文本 pixel-perfect（FreeType 集成）**：**排版在「设计像素」空间进行** —— 与窗口大小/渲染倍率无关
（窗口 resize 只改字形位图分辨率，**不改**折行、行数、text_w/text_h/fit_font_size 与文字相对画布的大小）。
`mq_text_style.device_scale` 现在只是**栅格化倍率**（`round(font_size × scale)` 设备 ppem →
笔画落在像素网格），`pixel_snap=1` 只把字形位图左上角吸附到设备像素网格（不影响布局推进）；
`mq_text_glyph` 的 `x/y/x0/y0` 为**设计像素**（x0/y0 已按设备网格吸附），`w/h` 与 `bearing_x/y` 为设备像素；
`mq_text_metrics` 的 width/height/baseline/ascent 也全部是设计像素。
**行内混排字号共享基线**：行基线 = 行顶 + 行内 max(run ascent)，各字形 `y0 = 行顶 + 行基线 − bitmap_top/scale`
（此前每个 run 用自身 ascent → 大字号字形整体下移、基线错位，已修）。
**非整数倍缩放的字距/基线精度**：`pixel_snap` 下横向按**设备整数 advance 累计**推进、每行基线只吸附**一次**
（不是把「设计位置×倍率」逐字取整）；否则 1.25×/0.83× 等倍率会出现 14/14/13/14 的字距抖动与逐字基线抖动
（肉眼"歪歪扭扭"）。同字形设备字距必须完全相等，回归 `label_glyph_grid_e2e`。
**渲染器 snap 必须用目标像素半尺寸**：textured shader 里 `tl = floor(pc - hw*zoom + 0.5)` 再
`pc = tl + hw*zoom`（`hw` 是设计空间半宽高）。若误用 `hw` 吸附，ss≠1 时每个图元会按自身半高被平移
`half*(1-zoom)` → 不同高度字形的 baseline 相差 1px、字距也会抖（这是 khronos 标题 baseline 不齐的根因）。
**字形基线归一**：FreeType hinted 位图在低 ppem 会把直笔/圆笔的“可见墨迹底行”（alpha ≥ 128）舍入到
baseline-1/-2；栅格化后把贴近基线的字形统一吸附到 baseline-1（标点/重音/降部不动），避免肉眼 1px 基线抖动。
回归：`label_glyph_grid_e2e` 新增 `1.1×` 与 `mixbase`（"Kho" 不同字高同行）断言，以及 `text_test[baseline-norm]`。
渲染侧固定用 **矩形图元 + `filter=nearest` + `snap=1`**（方形会拉伸字形，线性会糊）。
硬证据：`ctest -R text_pixel` —— 渲染结果与字体模块位图**逐像素一致**（渗出 0、max_diff 0），
且内置"线性 + 半像素偏移"对照组证明测试有鉴别力；窗口 resize 布局不变性回归见 `label_resize_e2e`。

**画布 / 分辨率策略（`ui.Canvas`）**：UI 按**设计分辨率**排版，运行时适配任意窗口与显示器。
`fit_mode`（None/FitWidth/FitHeight/ShowAll/NoBorder/Exact）+ `align` + `min/max_scale` + 安全区；
解析结果写回 transient（`scale/scale_x/scale_y/offset_x/offset_y/viewport_*/window_*/device_scale`）。
呈现、输入映射、文字栅格化**共用同一份映射**（错一处就错位）；策略数学在 `modules/ui/canvas`（纯函数 + 单测）。
脚本：`screen_w/h()`=设计分辨率，`window_w/h()`=设备像素，`canvas_scale()/canvas_offset_x/y()/canvas_device_scale()`。
测试/CI：`MAQUE_DPI_SCALE=2` 模拟 HiDPI，`MAQUE_SAFE_AREA="l,t,r,b"` 模拟刘海；`ctest -R 'canvas'` 覆盖。

**坐标约定**：节点位置、**输入事件、脚本可见坐标统一为世界坐标（y 向上）**；
设备事件在平台边界做一次"窗口 → 世界"转换（等比缩放 + 居中留边 + y 翻转），注入/模拟事件按世界坐标给出。
渲染时再翻到屏幕坐标（`y_screen = H - y_world`）。UI 控件（`ui.Control`）以**中心**为锚点。
文本排版坐标 y 向下，屏幕映射为 `y_screen = H - (node_y + label_y) + glyph_y`。

## 常见改动怎么做

- **加一个数据类型/组件**：编辑 `modules/core/data/schema/<模块>.yaml` 的 `class_list` → 重构建（自动重生成）。
- **加一个引擎接口**：在 `api_list` 加 `fn/args/returns`（标量/string/bytes）；实现放 `modules/api/src/`；
  要内联实现则用 `manual: "<header>"` 并把头放到 `modules/api/include/`。
- **加一个模块**：`modules/<area>/<name>/`，含 `include/`、`src/`、`tests/`、`CMakeLists.txt`；
  在根 `CMakeLists.txt` `add_subdirectory`；导出 `maque::<name>` 静态库 + `add_test`。
- **脚本里调用引擎**：用生成绑定（如 `math.clamp(...)`）；宿主 `log/cfg/draw_sprite/entity_*` 由 runtime 注册。

## 测试与代码风格

- 每个模块自带**独立单测**（`tests/`），用简易 `CHECK` 宏，经 `add_test` 挂到 CTest。
- 格式/静态检查：`.clang-format`、`.clang-tidy`（导出 `compile_commands.json`）。
- 经典用法：先加/改接口与测试，再实现。

## Bug 记录（docs/bugs/）

- **内存 / 崩溃 / 性能**类 bug 一旦发现（无论是否已修）都必须建档：`docs/bugs/NNN-短名.md`
  （三位递增、不复用编号），并在 `docs/bugs/README.md` 的索引里登记；模板/字段见该 README。
- 必填：症状与影响面、类型、状态（`open` / `fixed` / `wontfix`）、最小复现、根因、
  修复或临时规避、回归测试与证据。
- 修复提交引用 bug 编号；修复后状态改 `fixed` 并写 `ctest -R ...`；未修标 `open`，
  写清下一步与已知边界（禁止用猜测填空；未量化要标明）。
- 其它类型（功能/正确性）bug **建议**记录，尤其是跨语言、跨平台、热重载、序列化这类难复现问题。

## 文档地图

- 设计文档：`docs/`（根文档 `docs/00-设计哲学与约束.md`；索引 `docs/README.md`）。
- Bug 档案：`docs/bugs/`（内存/崩溃/性能必录；索引 `docs/bugs/README.md`）。
- 接口绑定机制：`docs/21-接口声明与绑定生成.md`；**API 参考（自动生成）**：`docs/api/README.md` → `modules/core/data/generated/API.md`。
- 运行时/资源模型：`docs/20-运行时与资源模型.md`。
- 里程碑/路线图：`docs/milestones/00-路线图.md`。
- 各模块开发计划：`plans/`（`plans/README.md`）。
