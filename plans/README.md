# maque 模块开发计划

> 上游：`../docs/`（设计文档系列，根为 `docs/00-设计哲学与约束.md`）。
> 本目录把设计稿转成**可执行、可验收**的模块开发计划：**每个模块一个独立 owner agent，独立单测**。

## 1. 开发范式（强制）

**接口 + 测试先行，后开发**（TDD）：

```
① 接口层（完备）  → ② 测试例（红）  → ③ 实现（绿）  → ④ 重构  → ⑤ 验收
```

铁律：

1. **接口层必须完备**：公共头（C ABI）+ 类型 + 错误模型 + 版本化，**先冻结**再写实现。
   接口不完备不得进入实现阶段。
2. **测试先行**：测试**从接口**推导，先写（应失败），再实现到通过。
3. **独立单测**：每个模块的单测**只依赖本模块 + 其公共接口**；
   对上游依赖使用 **fake / stub / mock**，**不得**依赖其它模块的完整实现。
4. **游戏场景驱动**：测试用例以**真实游戏场景**为来源（如"玩家移动 / 射击 / 关卡加载"），
   既有细粒度单测，也有面向场景的集成用例。
5. **确定性可测**：凡涉及模拟的模块，测试须覆盖**确定性/回放一致性**（docs/10）。

## 2. 每个模块计划的必备章节

见 [`_template.md`](_template.md)：

1. 模块概述（职责 / 所在层 / 上游文档）
2. **接口层设计（完备）**：C ABI 头、类型、函数、错误模型、版本化
3. 依赖与边界（允许依赖谁 / 禁止做什么）
4. **测试计划**：从接口推导的用例清单（含边界 / 错误 / 确定性）
5. 开发计划：分阶段的 TDD 步骤（红→绿→重构）
6. 验收标准（DoD）：覆盖率、确定性、性能/内存预算
7. 风险
8. Owner agent（角色标识）

## 3. 模块与 Owner Agent 分派

| # | 模块 | 计划文件 | Owner agent | 主参考文档 |
|---|------|----------|-------------|-----------|
| 01 | math | [01-math.md](01-math.md) | `agent-math` | docs/06, 07 |
| 02 | core（data / 句柄 / 反射） | [02-core-reflection.md](02-core-reflection.md) | `agent-core` | docs/06, 07 |
| 03 | module host（加载 / ABI / registry） | [03-module-host.md](03-module-host.md) | `agent-host` | docs/02, 03 |
| 04 | platform（抽象 / WASM） | [04-platform.md](04-platform.md) | `agent-platform` | docs/05 |
| 05 | executor（任务 / reactor） | [05-executor.md](05-executor.md) | `agent-executor` | docs/05, 10 |
| 06 | VFS（多协议 / 挂载） | [06-vfs.md](06-vfs.md) | `agent-vfs` | docs/04 |
| 07 | persistence（codec × backend） | [07-persistence.md](07-persistence.md) | `agent-persistence` | docs/08, 06 |
| 08 | asset pipeline（ai：导入/烘焙/打包/dump） | [08-asset-ai.md](08-asset-ai.md) | `agent-asset` | docs/08 |
| 09 | observability（日志 / 指标 / 崩溃） | [09-observability.md](09-observability.md) | `agent-obs` | docs/09 |
| 10 | control plane（CDP 式 / MCP） | [10-control-plane.md](10-control-plane.md) | `agent-control` | docs/11, 16 |
| 11 | scene（节点树 / Node + Components / visit） | [11-scene.md](11-scene.md) | `agent-scene` | docs/12, 06 |
| 12 | animation | [12-animation.md](12-animation.md) | `agent-animation` | docs/15 |
| 13 | physics（Rapier FFI） | [13-physics.md](13-physics.md) | `agent-physics` | docs/15 |
| 14 | particle | [14-particle.md](14-particle.md) | `agent-particle` | docs/15 |
| 15 | renderer（WebGPU / pass 层） | [15-renderer.md](15-renderer.md) | `agent-renderer` | docs/13 |
| 16 | script（quickjs 为主） | [16-script.md](16-script.md) | `agent-script` | docs/14 |
| 18 | **PBR 材质系统与 3D 渲染（直接呈现）** | [18-pbr-3d.md](18-pbr-3d.md) | `agent-render3d` | docs/13、components/03/14、assets/01/03 |
| 19 | **three.js 材质迁移（多着色模型）** | [19-threejs-materials.md](19-threejs-materials.md) | `agent-render3d` | docs/13、assets/01、plans/18 |
| 20 | **PBR 审计修复**（normal 切线基/材质槽/sRGB mip/阴影） | [20-pbr-audit.md](20-pbr-audit.md) | `agent-render3d` | docs/13、plans/18/19 |
| 21 | **glTF 动画/蒙皮/morph 与压缩扩展评估** | [21-gltf-animation-and-compression.md](21-gltf-animation-and-compression.md) | `agent-render3d` | docs/31、plans/12 |
| 22 | **glTF 动画/蒙皮/morph 落地实现（S1+S2+S3）** | [22-gltf-animation-implementation.md](22-gltf-animation-implementation.md) | `agent-render3d` | plans/21、docs/31 |
| 23 | **运行时 glTF/GLB 直读（C++）** | [23-runtime-gltf-loading.md](23-runtime-gltf-loading.md) | `agent-render3d` | docs/20、docs/31、plans/18 |
| 24 | **运行时 glTF 能力矩阵/进度（蒙皮/动画/morph…）** | [24-runtime-gltf-capabilities.md](24-runtime-gltf-capabilities.md) | `agent-render3d` | plans/22/23、docs/31 |

## 4. 交付顺序（依赖驱动）

```
阶段 A（地基）：math → core → module host → platform → executor
阶段 B（IO）：  VFS → persistence → asset pipeline
阶段 C（AI 力）：observability → control plane
阶段 D（世界）：scene → animation → physics → particle
阶段 E（呈现）：renderer → script
```

## 5. 状态

> 计划文档 16 篇已全部生成。状态按**当前代码与 CTest 实际覆盖**更新（`ctest --test-dir build`）。

| # | 模块 | 计划 | 接口冻结 | 单测通过 | 实现完成 | 对应目标/测试 |
|---|------|------|----------|----------|----------|----------------|
| 01 | math | ✅ | ✅ | ✅ | ✅ | `math`（Vec/Quat/Mat4/Transform + 纯函数） |
| 02 | core（data/句柄/反射） | ✅ | ✅ | ✅ | ✅ | `reflect` `handle` `snapshot` + codegen 235 类型 |
| 03 | module host | ✅ | ✅ | ✅ | ✅ | `module`（dlopen/registry/版本校验）+ gfx 为真 `.so` |
| 04 | platform | ✅ | ✅ | ✅ | ✅ | `platform`（SDL2 归一化指针/键盘/文本 + 注入） |
| 05 | executor（任务/reactor） | ✅ | ⬜ | ⬜ | ⬜ | 未开始（帧内无异步约束下优先级低） |
| 06 | VFS | ✅ | ✅ | ✅ | ✅ | `vfs`（file/mem/zip/builtin/URL + 内容哈希） |
| 07 | persistence | ✅ | ✅ | ✅ | ✅ | `persist`（JSON + 二进制 codec）+ 快照池 |
| 08 | asset pipeline（ai） | ✅ | ✅ | ✅ | ✅ | `asset`（导入/依赖/拓扑/烘焙/打包/dump） |
| 09 | observability | ✅ | ✅ | ✅ | ✅ | `obs`（结构化事件 + 指标 + dump_json） |
| 10 | control plane | ✅ | ✅ | ✅ | ✅ | `control`（JSON-RPC + MCP 包装 + 方法枚举） |
| 11 | scene | ✅ | ✅ | ✅ | ✅ | runtime 实体/组件 + UI 命中 + 世界快照 |
| 12 | animation | ✅ | ✅ | 🟡 | 🟡 | glTF 动画/蒙皮/morph 子集已落地（[plans/22](22-gltf-animation-implementation.md)：`scn.AnimationPlayer.clips`、骨骼调色板、CPU morph）；完整 `mq_anim` 模块/状态机未做（[plans/12](12-animation.md)） |
| 13 | physics | ✅ | ✅ | 🟡 | 🟡 | native 确定性 2D 求解器（默认）+ **Rapier 2D 可选后端**（`MAQUE_PHYSICS_BACKEND=rapier`；旋转/冲量/过滤/sensor/capsule/关节扩展接口）+ **3D 独立模块**（`maque.physics3d.v1`/Rapier3D 可选，组件 + 脚本 API + 样例/测试；3D 关节/角色/三角网格/快照回滚未做） |
| 14 | particle | ✅ | ✅ | ⬜ | ⬜ | 类型已入 schema；发射器未实现 |
| 15 | renderer（WebGPU/pass 层） | ✅ | ✅ | ✅ | 🟡 | 相机/分层/批处理/alpha 合成已落地；pass 图待做 |
| 16 | script（quickjs） | ✅ | ✅ | ✅ | 🟡 | 绑定生成 + 事件回调 + 热重载；capability 沙箱待做 |
| 18 | PBR/3D 渲染（直接呈现） | ✅ | ✅ M4g | 🟡 | 🟡 | M0 接口 · M1 直呈 · M2 3D pass+`render.*` · M3 PBR · M4a albedo · M4b glTF 导入 · M4c 运行时加载 .mesh.json · M4d MR/AO 贴图槽；阴影/法线贴图待做 |
| 19 | three.js 材质迁移（多着色模型） | ✅ | ✅ M1 | 🟡 | 🟡 | M1 schema/ABI/管线/10 个 fragment entry；M2/M3 场景+Physical 扩展+importer 扩展；Points/Line/Sprite 未做 |
| 23 | 运行时 glTF/GLB 直读（C++，[plans/23](23-runtime-gltf-loading.md)） | ✅ | — | ✅ | ✅ | `render.MeshRenderer.mesh_path` 直接吃 `.gltf`/`.glb`（外部 bin/data URI/GLB BIN）；静态网格 + 核心 PBR；蒙皮/动画/压缩扩展未做 |
| 24 | 运行时 glTF 蒙皮/动画/morph+材质+灯光（[plans/24](24-runtime-gltf-capabilities.md)） | ✅ | — | ✅ | 🟡 | P1–P5 已落地；P6 instancing/sparse/node_visibility/materials_variants 已做，animation_pointer 材质数值子集；KTX2/BasisU 已接入；贴图/节点 pointer、块格式 KTX2 与压缩未做 |
| 26 | C/C++ 脚本（native guest，[plans/26](26-cpp-scripts.md)） | ✅ | ✅ P0 | ✅ | 🟡 | 桌面 native 动态 guest P0（API 表/SDK/后端/manifest/e2e）；桌面 static E2E 已落地；Android/iOS/WASM 平台集成与 wasm guest 待做 |
| 27 | **three.js 常用功能迁移评估**（能力矩阵/命名对照/路线图，[plans/27](27-threejs-feature-migration.md)） | ✅ | — | ✅ M1-1/M1-2/M1-3/M1-4 | 🟡 | 几何图元、雾、色调映射、3D 粒子（实例化批次）、**变换/朝向 typed API** 已落地；Boids JS 参考 + 全 shader 版（`boids_e2e`）；Billboard 待做 |
| 28 | **GPU morph / 3D 粒子批渲染**（[plans/28](28-gpu-morph-and-particles.md)） | ✅ | ✅ M1/M2 | ✅ morph/粒子 | 🟡 | GPU morph（morph 增量 storage + 逐 draw 权重，`gltf_morph_e2e`）与粒子实例化批次 ABI/管线已落地；GPU 解析模拟（非确定性、默认关）未做 |
| 29 | **脚本 props 与 SceneInstance 属性覆盖**（[plans/29](29-script-props-and-instance-overrides.md)） | ✅ | — | — | ⬜ | 设计稿：现状 `SceneInstance` 无覆盖字段、`Script.exposed`(map) 不可序列化、`script.Script` 未实例化；方案 B（组件字段覆盖）+ A1–A3（props/实例覆盖）分阶段 |
| 36 | **赛车方向引擎补强**（[plans/36](36-racing-engine-hardening.md)） | ✅ | ✅ | ✅ | 🟡 | 3D 变换 typed API、手柄模拟量、orbit 开关、视锥剔除、阴影相机附近拟合、3D 音频 listener/Doppler、3D 碰撞查询、静态网格合并工具；3D 刚体/InstancedMesh 未做 |

**声明即真相（docs/21）**：公开接口全部在 `modules/core/data/schema/` 声明一次 → 生成
类型头/描述符/JSON（`class_list`）、引擎 API 声明 + JS 绑定（`api_list`）、插件 C vtable（`interface`）、
控制面方法 + MCP schema（`control_list`）、脚本事件回调路由（`callbacks`）、模块 C ABI 头（`module_abi`）。
**禁止手写公开接口**；生成的 ABI 由静态断言守卫，漂移即编译失败。

**附加模块（超出 16 篇计划，随里程碑新增）**：`input`（确定性输入流，docs/19）、
`watcher`（帧边界重载，docs/08/14）、`world/physics`（确定性 2D 物理）、
`world/nav`（确定性 2D 网格 A* + 平滑 + 追踪）、`asset`（资产管线）、
`image`（Wuffs 解码）、`net`（libwebsockets）、`api`（DSL 生成的宿主 API/绑定）、
`runtime`（引擎"浏览器" + 嵌入宿主 `mq_host_*`）。

**e2e 回归**（`samples/player`）：`player_run`、`determinism`、`control_plane`、`ui_e2e`、
`hot_reload_e2e`、`anim_e2e`、`editor_e2e`、`prefab_e2e`、`crash_context_e2e`、`nav_e2e`、
`host_tick`、`host_multi_instance`、`native_script_e2e`、`touch_orbit_e2e`、`tank_native_smoke/title/e2e_smoke/input/play/rules、tank_native_static(_smoke)`。
**附加计划**：[17](17-inspector.md) 游戏检查器（ImGui + TCP 控制面，独立进程）；
[18](18-pbr-3d.md) PBR 材质系统与 3D 渲染（直接呈现；M0 接口冻结已完成）；
[19](19-threejs-materials.md) three.js 材质迁移（多着色模型：Standard/Physical/Basic/Lambert/Phong/Toon/Normal/Matcap/Depth/Shadow）；
[20](20-pbr-audit.md) PBR 审计修复；[21](21-gltf-animation-and-compression.md) glTF 动画/蒙皮/morph 与压缩扩展评估；
[22](22-gltf-animation-implementation.md) glTF 动画/蒙皮/morph 落地实现（S1+S2+S3，已落地）；
[26](26-cpp-scripts.md) C/C++ 脚本（native guest：桌面 dynamic + static E2E 已落地；平台 static/wasm P1/P2）；
[27](27-threejs-feature-migration.md) three.js 常用功能迁移评估（能力矩阵 + 命名对照 + M1–M4 路线图，部分落地）；
[28](28-gpu-morph-and-particles.md) GPU morph 与 3D 粒子批渲染设计（设计稿，未实现）；
[29](29-script-props-and-instance-overrides.md) 脚本 props 与 SceneInstance 属性覆盖（设计稿：现状缺口 + 方案 B/A1–A3）；
[36](36-racing-engine-hardening.md) 赛车方向引擎补强（typed transform/手柄/剔除/阴影/3D 音频/碰撞查询/静态合批，已落地）。

**[38](38-rust-migration-experiment.md) Rust 迁移与「AI 开发优势」验证**（设计稿，未执行）：
不以"重写"为目标，先用 G0–G3 决策门 + 预注册阈值判定"值不值得迁移"；
含成本分解（语言/工具链/架构三因素）、E0 回顾分类、E1 绿地对拍、E2 移植对拍、E3 维护 A/B、E4 缺陷注入、
确定性适配清单、WASM 分叉决策与模块 Wave 顺序。**最小可判定包 ≈ 15 人日，不碰产品代码。**
