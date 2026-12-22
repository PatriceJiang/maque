# 016 · wgpu 启动期枚举全部后端：驱动初始化把首帧拖到 ~1.0 s

- **类型**：性能（启动期 / wgpu）
- **状态**：fixed
- **影响面**：所有带 `maque_gfx` 插件的启动（Windows 最明显；Linux / Android / macOS 同样按平台逐一尝试）
- **发现版本**：`scenes/ball.scn`，Release（`-DMAQUE_BUILD_TESTS=OFF -DMAQUE_SANITIZE=`），
  `MAQUE_WINDOW=0x0 MAQUE_PRESENT=off MAQUE_TRACE_STARTUP=1`

## 症状

`maque_player` 冷启动到首帧约 **1.2 s**（Release）/ **1.4 s**（Debug+ASan），其中 `Engine::setup`
占 1.04 s / 1.37 s。`MAQUE_TRACE_STARTUP=1` 显示时间几乎全在渲染器装配：

| 阶段 | 修复前 | 修复后 |
|---|---:|---:|
| `wgpuCreateInstance` | 370 ms | 302 ms |
| `wgpuInstanceRequestAdapter` | 606 ms | 5 ms |
| `requestDevice` | 39 ms | 49 ms |
| **`create_device` 合计** | **1021 ms** | **362 ms** |
| `Engine::setup` 合计 | 1043 ms | 389 ms |
| 进程墙钟（headless，1 帧） | 1.17–1.22 s | 0.52–0.58 s |
| 进程墙钟（默认窗口，1 帧） | 1.68–1.74 s | 0.97–1.02 s |

（Windows 11 / RTX 2060 SUPER / 1920×1080；Debug+ASan 同机 setup 1.37 s → 0.50 s。）

场景本身（VFS/反射/实例化/脚本/资源预载/字体/物理/窗口）合计只有 **~25 ms**，不是瓶颈。

## 最小复现

```bash
MAQUE_TRACE_STARTUP=1 MAQUE_WINDOW=0x0 MAQUE_PRESENT=off \
  ./build/samples/player/maque_player scenes/ball.scn --frames 1
# 修复前：create_device ~1020 ms；修复后：~360 ms
# A/B：MAQUE_WGPU_BACKEND=all 强制旧行为
```

## 根因

1. `WGPUInstanceDescriptor` 未带 `WGPUInstanceExtras` → wgpu-native 默认 **`backends = All`**。
   在 Windows 上创建实例时同时初始化 **Vulkan + D3D12 + GL** 三套后端（加载 Vulkan loader/ICD、
   DXGI/D3D12、OpenGL），其中 Vulkan 实例创建本身就 ~300 ms。
2. `WGPURequestAdapterOptions.backendType = Undefined` → 适配器枚举会遍历**全部已初始化后端**。
   即使 wgpu 的排序最终选中的是 Vulkan（`Backends::all()` 位序 Vulkan 在前），枚举 DX12 仍要付
   **D3D12 驱动初始化** ~600 ms。两套驱动都付一遍，但最后只用一个。
3. 因此"把全部后端打开"在多后端平台上等于：**初始化所有驱动 + 只使用一个**。这不是场景/资源问题，
   纯粹是后端选择策略问题。

## 修复

- **按平台逐后端建实例**（`modules/render/gfx/src/gfx.cpp`）：
  - Windows：`Vulkan → D3D12 → GL`；Linux：`Vulkan → GL`；macOS/iOS：`Metal`；Android：`Vulkan`。
  - 用 vendored `third_party/wgpu-native/include/webgpu/wgpu.h` 的 `WGPUInstanceExtras`
    （`WGPUSType_InstanceExtras` + `backends`）让实例只启用一个后端；适配器请求也带对应
    `backendType`。首个可用后端成功后不再尝试后续后端，**只付一个驱动**的初始化成本。
  - 失败/超时（`AdapterWait::done` 在任何状态都置位，不再等 20 s）才回退下一个后端；
    `MAQUE_WGPU_BACKEND=vulkan|d3d12|gl|metal|all|auto` 可强制/复现旧行为（`all` = 全部后端）。
  - `powerPreference = HighPerformance`：离散 GPU 优先（原默认是 `Undefined`）。
- **`MAQUE_TRACE_STARTUP=1`**：runtime 与 gfx 两侧打 `[startup]` 行，拆出
  VFS/反射/插件/实例/适配器/设备/内建 shader/2D 管线/场景/字体/窗口/呈现各段耗时。
- **`third_party/wgpu-native/include/webgpu/wgpu.h`** 入库（v29.0.1.1，与 `webgpu.h` 同发行包）；
  后端选择需要 `WGPUInstanceExtras`，且必须与 `wgpu_native.dll` 版本一致。

## 边界 / 注意

- Vulkan 优先与 wgpu 默认排序一致（`Backends::all()` 位序），所以同机观感/像素不变；
  但若某台机器上 **Vulkan 只暴露核显**、而 D3D12 才是独显，`auto` 可能选到较弱的 GPU →
  用 `MAQUE_WGPU_BACKEND=d3d12` 强制（`powerPreference=HighPerformance` 已尽量选独显）。
- Vulkan 不可用时回退 D3D12 仍要付 DX12 驱动初始化（本机 ~0.75 s），总启动会回到 ~1.0 s 量级；
  这是驱动成本，不是本 bug 的回退。
- `third_party/wgpu-native/include/webgpu/wgpu.h` 必须与 `wgpu_native.dll` 同版本（当前 v29.0.1.1）；
  升级 dll 时同步替换。

## 回归与证据
- `--shot` 像素 A/B（`auto` vs `MAQUE_WGPU_BACKEND=all`）：`scenes/ball.scn`、`scenes/pbr/imported.scn`、
  `scenes/label/label.scn` 逐字节一致；`materials.scn` 在同一模式下重复运行也一致。
- 直呈路径：`MAQUE_CAPTURE_WGPU` 在 `auto` 下抓帧成功（`attach_window rc=0`），与 `all` 逐字节一致。
- `ctest -R '^(gfx|text_pixel|gfx_twocolor|gfx_twocolor_spine|ui_batch|shot_e2e|render_texture_e2e|
  render3d_present_e2e|render3d_scene_e2e|texture_preload_e2e|ui_batch_e2e|texture_switch_e2e|text_e2e|
  spine_smoke|spine_e2e)$'`：15/15 通过。
- 显式后端：`MAQUE_WGPU_BACKEND=d3d12|gl|vulkan` 均能启动并出帧；未知值回退 `auto` 并打印提示。

## 相关

- `docs/13`（渲染）、`docs/29`（Tracy/perf）、[`015-texture-load-parallel`](015-texture-load-parallel.md)
  （另一个"装配期初始化"类热点的处理方式）。
- 不要把 `MAQUE_TRACE_STARTUP` 的绝对毫秒当 CI 门限：驱动/机器差异大，只用于定位阶段。
