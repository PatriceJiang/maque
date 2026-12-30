# maque 设计文档

> maque（麻雀虽小）：一个**可被 AI 自主驱动与观测**的轻量游戏引擎，同时服务**嵌入式**与**独立游戏**，
> 并**以 WASM/浏览器为一等目标平台**。
> 起点请先读 [`00-设计哲学与约束`](00-设计哲学与约束.md) —— 它是整套文档的根，其余文档均须可追溯至此。
> 想直接上手做游戏，先看 [`USER_GUIDE.md`](../USER_GUIDE.md)（稳定面、最佳实践、常用配方）。

## 阅读顺序

| 编号 | 主题 |
|------|------|
| [00](00-设计哲学与约束.md) | 设计哲学与约束（**根文档**） |
| [01](01-技术选型与模块划分.md) | 技术选型与模块划分 |
| [02](02-模块系统-ABI与多实例.md) | 模块系统、跨 `.so` ABI 与多实例 |
| [03](03-参考架构与溯源（Our Machinery）.md) | 参考架构与溯源（Our Machinery） |
| [04](04-虚拟文件系统与多协议.md) | 虚拟文件系统、多协议与挂载 |
| [05](05-平台抽象与WASM.md) | 平台抽象与 WASM |
| [06](06-反射与代码生成.md) | 反射与代码生成（中枢） |
| [07](07-内存与数据模型.md) | 内存与数据模型 |
| [08](08-资源持久化与资产管线.md) | 资源、持久化与资产管线 |
| [09](09-可观测性与诊断.md) | 可观测性与诊断 |
| [10](10-确定性快照与回放.md) | 确定性、快照与回放 |
| [11](11-控制平面与AI接口.md) | 控制平面与 AI 接口 |
| [12](12-场景与世界.md) | 场景与世界（Scene=Node=Prefab / 双视图） |
| [13](13-渲染（WebGPU）.md) | 渲染（WebGPU） |
| [14](14-脚本.md) | 脚本（quickjs 为主 + 可选 VM） |
| [15](15-动画物理粒子.md) | 动画 / 物理 / 粒子 |
| [16](16-与浏览器架构对照.md) | 与浏览器架构对照 |
| [17](17-内置组件设计.md) | 内置组件设计（约 44 个组件索引与逐组件详设） |
| [18](18-节点与组件API对照.md) | 节点/组件 API 对照与完备性差距 |
| [19](19-输入与事件分发系统.md) | 输入与事件分发系统（指针/触摸/焦点/命中/传播） |
| [20](20-运行时与资源模型.md) | 运行时与资源模型（引擎即浏览器，游戏即资源） |
| [21](21-接口声明与绑定生成.md) | 接口声明与绑定生成（声明一次，生成 C++/脚本绑定） |
| [23](23-实现与设计差距审查.md) | 实现与设计差距审查（历史快照 + §0 现况对照） |
| [24](24-设计遵循度审查.md) | **设计遵循度审查（现况记分：符合/部分/违背/未实现 + 逐条证据）** |
| [25](25-本地存储与远程存档.md) | 本地/远程**键值存储**（localStorage 类比）：模式可配 + `(uid,session)` 命名空间 |
| [26](26-用真实游戏驱动引擎（flappy）.md) | 用真实游戏驱动引擎（flappy 全流程示例） |
| [27](27-Spine运行时接入.md) | Spine 2D 运行时接入（骨骼动画网格 + 官方 13 个 demo） |
| [28](28-ImGui调试面板.md) | 引擎侧 ImGui 调试面板：stats 面板（**默认不显示，F2 / `MAQUE_IMGUI=1` 打开**；可拖动、屏幕分辨率固定大小）、74 个脚本控件、统一 renderer 呈现（游戏帧 + 面板同屏、单次 present） |
| [29](29-Tracy性能分析.md) | Tracy 性能分析：**手动启动零开销**（F3 / `MAQUE_TRACY=1`）、按模块上色 zone（核心循环/事件派发/脚本入口/各子系统）、frametime·logic·render·present·CPU·内存曲线、`tracy-capture` 无 GUI 抓取与 CI |
| [30](30-音频集成方案.md) | 音频集成方案：**SDL2 设备 + 自研离线混音器**、WAV/OGG/MP3 解码、无锁音频线程、模拟时间 playhead、WASM/桌面跨平台矩阵与分期 |
| [31](31-gltf-model-migration.md) | **Khronos glTF 模型批量迁移经验**：149 个 glTF-Sample-Assets 模型的导入流水线、产物入库策略、特性支持矩阵与差距、自动机位/灯光/env 手调、参考图对比方法与归因、踩坑清单与排查手册、`scenes/khronos/` 统计 |
| [32](32-场景实例与事件作用域.md) | **场景实例（重新设计）**：Scene = 节点树 + 行为；SceneInstance 实例树 + 每实例 VM/生命周期/事件作用域；`.scn` v2 保真序列化；动态实例化脚本/控制面 API |
| [33](33-RenderTexture相机离屏纹理.md) | **RenderTexture 相机离屏纹理**：2D/3D 相机挂载、纹理 URI、依赖顺序、截图脚本/控制面、生命周期、性能与排错 |
| [34](34-脚本模块与实例上下文.md) | **脚本模块、包与实例上下文（重新设计）**：每语言一个 VM；`maque.package.json` 包清单 + 模块键；原生 ESM / Lua `require`；模块定义 + 每挂载点 `this`/`self` 上下文；`props` 持久化；包作用域 `global_*`；模块级热重载与迁移/测试影响面 |
| [35](35-Linux采样剖析（perf）.md) | **Linux 采样剖析（perf）**：为什么选 perf 不选 oprofile；`MAQUE_PROFILE` 构建/环境/F5/控制面；`tools/perf/maque_perf.py` 的 check/record/report/parse/bench/compare；agent 的“采集→归因→改一处→回归门”自动优化闭环与权限/排错 |
| [36](36-DragonBones运行时接入.md) | **DragonBones 2D 运行时接入**：自研 runtime（`*_ske.json` + `*_tex.json` 解析/求值/绘制数据）、`anim.DragonBonesSkeleton` 组件 + `dragonbones_*` 脚本 API、与 spine 的分层同构与 y 轴差异、`inheritScale=false` 等语义坑、官方运行时数值对拍与测试 |
| [37](37-C++代码生成器架构与性能优化.md) | **C++23 代码生成器架构与性能优化（`maque_codegen`）**：将 `parser.js` 重构为零外部依赖的 5 层模块化 C++23 架构（自研 YAML 1.2 解析器 + 只读 IR + 11 个独立领域生成器 + 可复用线程池），7 大性能优化与实测基准（49/49 文件逐字节一致、纯计算 ~50× 加速、峰值内存降 7.2×） |
| [38](38-游戏开发协作流程与验收清单.md) | **游戏开发协作流程与验收清单（含跳一跳复盘）**：先验收单 → 最小可玩切片 → 结构冻结 → 批量打磨 → 测试/文档收口；prefab/页面拆分/单一数据源、测试锁行为、引擎问题先根因、AI 工具纪律与验收清单 |
| [39](39-prefab-override与variant.md) | **Prefab override 与 variant**：`scn.PrefabInstance` 实例字段覆盖；`.prefab.json` 的 `variant_of` 继承与追加实体；节点/字段路径选择器、类型校验与诊断；加载期合并、未 bake 不写展开子树、bake 后固化；差分 prefab 用法与边界 |
| [40](40-运行时模型DSL.md) | **运行时模型 DSL（MQM v1 / Sculta 风格）**：`.mqm` 图元/变换/材质调色板/分组枢轴/`array`/`radial`/`inst` 调色板桶；`model.load/compile/instantiate/release` 与查询 API；Y-up/sRGB→线性/自动平滑/贴图预载；生命周期与场景重载；与离线 Sculta→GLB 的分工、限额与已知边界 |
| [41](41-多材质submesh与批量网格上传.md) | **多材质 submesh 与批量网格上传**：`mesh_gpu.submeshes` + `draw3d.submesh_first/count` 分段绘制；`host.mesh_upload_batch` 一次上传多网格/多 PBR 材质；每 submesh 不同材质、节点材质回退、失败原子性；批量蒙皮布局/morph（`mesh_morph_set`）/LOD 主次与阴影低模、ABI 兼容与限制 |
| [agent-reference](agent-reference.md) | **AI 协作者详细参考（按需查阅）**：由根 `AGENTS.md` 的细节段落移出（命令 / 环境变量 / 历史坑），只在需要具体细节时查阅；设计入口仍从本页开始 |
| [bugs/](bugs/README.md) | **Bug 档案（内存/崩溃/性能必录）**：症状、最小复现、根因、修复/状态、回归与证据 |
| [api/](api/README.md) | **API 参考（自动生成，随仓库提交）**：脚本 API / 控制面 / 事件 / 插件 vtable / 模块 C ABI / 数据类型 |
| [assets/00](assets/00-index.md) | 资产系列索引（Effect/Material/Mesh/Texture/Font/AnimationClip/Skeleton/Spine） |
| [assets/01](assets/01-material.md) | 资产详设：材质（Material / Effect / MaterialInstance） |

## 三条主线（速览）

1. **AI 可用性五指标**（[00 §4](00-设计哲学与约束.md)）：
   A1 可自省 · A2 可观测 · A3 可复现 · A4 可操作 · A5 快迭代。
2. **数据即真相**：反射（[06](06-反射与代码生成.md)）是中枢，序列化（[08](08-资源持久化与资产管线.md)）／脚本绑定（[14](14-脚本.md)）／场景（[12](12-场景与世界.md)）／AI 全部由它派生。
3. **架构 ≈ 浏览器同构体**（[16](16-与浏览器架构对照.md)）：`DOM⇄节点树`、`CDP⇄控制平面`、`Web Worker⇄worker/job`。

## 关键架构决策（ADR）

详见 [00 §7](00-设计哲学与约束.md)。摘要：插件化 `.so`+C ABI（0013）、零全局状态多实例（0014）、VFS（0015）、
WASM 一等平台（0016）、反射中枢（0001/0011）、开发期文本优先（0021）、结构化可观测（0022）、
快照回放（0023）、CDP 式控制平面（0024）、WebGPU+T1 pass 层（0025）、反射生成绑定+帧边界 GC（0026）、
世界层 ECS 权威（0027）。

## 开放问题（Open Decisions）

**目前已全部收敛。** 结论：

| ID | 结论 | 决策 |
|----|------|------|
| OD-1 | 控制平面 = JSON-RPC 对齐 CDP + MCP 包装 | ADR-0024 |
| OD-2 | 双视图（节点树 → bake → ECS） | ADR-0003 |
| OD-3 | 嵌入式**不降级**，限定有 Vulkan/Metal/D3D12 的目标 | ADR-0029 |
| OD-4 | 跨 `.so` 仅 C ABI + 句柄 + 分配者释放 | ADR-0013 |
| OD-5 | quickjs 主 + refcount；cycle GC 仅帧边界 | ADR-0026 |
| OD-6 | persistence = 序列化中枢 | ADR-0011 |
| OD-7 | C++23 | ADR-0012 |
| OD-8 | WASM/浏览器为一等目标平台 | ADR-0016 |
| OD-9 | 远程资产 = 内容哈希校验 + 能力沙箱（暂不签名） | ADR-0030 |
| OD-10 | 物理集成 Rapier（Rust，C ABI FFI） | ADR-0028 |
| OD-11 | 维持 T1 pass 层，T2 按硬指标再评估 | 见文档 13 |
