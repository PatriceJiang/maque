# 38 · Rust 迁移与「AI 开发优势」验证（实验设计 + 迁移方案）

> 上游：[docs/00](../docs/00-设计哲学与约束.md)（A1–A5、ADR-0012/0013/0028）、
> [docs/02](../docs/02-模块系统-ABI与多实例.md)（C ABI 规则 R1–R8）、
> [docs/10](../docs/10-确定性快照与回放.md)（L1/L2/L3、D1–D8）、
> [docs/21](../docs/21-接口声明与绑定生成.md)（声明一次）、
> [plans/README](README.md)（TDD、接口先行、独立单测）。
> 状态：**设计稿（未执行）** · Owner agent：`agent-rust` · 本文不改动任何产品代码。

---

## 0. 结论先行（TL;DR）

1. **不要现在就"把引擎迁移到 Rust"。** 先把「Rust 在 AI 开发下是否真的有优势」变成**可证伪的实验**；
   只有实验过关，迁移才值得投入。否则最可能的结局是：花了 6 个月，得到一个"混合代码库 + 两套平台构建"，
   而 AI 迭代速度没有变快。
2. **这个仓库其实已经具备做该实验的最佳条件**（这是少见的好消息）：
   - 38 个公开头 + `schema/` 单一声明 + 生成器（`parser.js`）→ 接口是**语言无关**的；
   - 渲染器已是真 `.so` 插件（`mq_module_query` + `mq_renderer_v4` 全 POD + `void* self`），
     且 `mq_renderer_window{kind,display,handle,extra,w,h}` 只传原生窗口句柄 → **Rust 插件可以自己持有 wgpu**，
     不需要 wgpu-native 的 C 封装；
   - 173 个 `add_test`、逐帧 checksum、PPM 对比、WASM P0 确定性门 → 有现成的**客观判决器**。
   所以"逐模块替换"在技术上是通的，**主要成本不在语法，而在平台矩阵与构建集成**。
3. **两个硬约束必须先摆到桌面上**：
   - **WASM 是一等目标，而它是部分迁移的死结**：Emscripten 编译的 C++ 与 `wasm32-unknown-unknown` 的 Rust
     无法链进同一个 wasm 模块。只要浏览器目标还在，部分迁移就交不出浏览器产物；
     **"全 Rust wasm 能过 P0 门并出图"必须作为迁移完成判据**（§5.6）。
   - **ASan 在 Rust 侧没有稳定等价物**（`-Zsanitizer` 仅 nightly，Miri 覆盖不到 FFI）。
     Rust 不是"不需要 ASan"，而是"需要 ASan 的面积变小"——这件事本身要**量化**（`unsafe` 密度），不要假设。
4. **判定阈值预注册**（§8）：单位已验证变更成本 ≤ C++ 的 **0.8×** 且逃逸缺陷 ≤ **0.6×** 且平台全绿 → 扩大迁移；
   否则进入混合或停止。**"无显著差异"是一等结果**：那就写 ADR 停手，并把省下的钱投到 C++ 工具链上。
5. **最小可判定实验包 ≈ 15 人日（约 2 周）**：装工具链 + 度量基线（G0）、E0 回顾分类（1 天）、
   E1-T1 绿地对拍（1 周）。这一步**不碰产品代码**就能回答"H1 编译期栅栏 / H2 反馈环 / H3 上下文税"三个问题。
6. 先验概率（我的主观估计，供事后校准）：**P(最终形态是混合) ≈ 0.75**、**P(Rust 在"防缺陷"维度显著更好) ≈ 0.7**、
   **P(Rust 在"迭代速度"维度显著更好) ≈ 0.4**、**P(全量迁移 12 个月内完成且不损平台) ≈ 0.2**。

> 一句话：**这不是一份"怎么重写"的计划，而是一份"怎么用最小代价证明该不该重写"的计划。**
> 迁移方案（§5–§6）只在实验过关后才按门推进。

---

## 1. 问题定义

### 1.1 要回答的四个可判定问题

| # | 问题 | 判定口径 |
|---|---|---|
| Q1 | 在**单位已验证行为变更**上，Rust 是否更便宜？ | 到绿灯时间 / 工具调用 / token / 编译轮次（配对中位数） |
| Q2 | Rust 是否**少产生逃逸缺陷**？ | 缺陷注入拦截率 + 隐藏测试通过率 + 回顾性分类 |
| Q3 | 平台交付（Win/Linux/Android/WASM）能否在可接受成本内保住？ | 各平台构建/测试绿灯 + WASM P0 门 + 冷构建时间 |
| Q4 | AI 的**自主性**是否提升？ | 首次 CI 通过率、需人工/二次介入次数、diff 规模、`unsafe` 密度 |

### 1.2 非目标（写下来防止跑偏）

- 不改 **资产格式**（`.scn`/`.mesh.json`/`.gltf` 语义不动）、不改 **schema**、不改 **ABI 名称/版本**、不改 **脚本 API**。
  游戏（`scenes/`、`samples/tank`）必须零改动可跑——这是迁移的**行为契约**。
- 不改 **shader**（WGSL 原样复用）、不重写 **third_party**（见 §5.7）。
- **不追求性能提升**：性能只做回归门（回退 >5% 即失败），不做优化目标。
- 不为"更 Rust"而改架构（例如把节点树改成 ECS、把 C ABI 改成 Rust trait 对象）。
- 不新增第二个宿主：`samples/player` 只有一个；Rust host 若出现，是**替换**它，不是并列。

### 1.3 「优势」的操作化：成本分解模型

AI 完成一次变更的成本可拆成：

```
C_task = C_read + C_write + Σ_i C_feedback(i) + C_debug + C_review
```

| 项 | 含义 | 语言相关性 | 本仓库里的观测手段 |
|---|---|---|---|
| `C_read` | 读多少上下文才能动手 | C++ **头/实现分离 + 宏 + 隐式转换**；Rust 单文件但 trait 分散 | 每任务读取的文件数/字节（agent 工具日志） |
| `C_write` | 写对第一版 | Rust 借用检查前期摩擦；C++ 生命周期靠人 | 首版 diff 的编译错误数 |
| `C_feedback` | 每次"改→验"的往返 | `cargo check` 增量快、诊断结构化；C++ 编译慢、模板错误难读 | 单文件改动→首诊断时间；每任务编译轮次 |
| `C_debug` | 编译过了但行为错 | Rust 少了内存类；C++ 需要 ASan 专门构建 | 逃逸缺陷数、隐藏测试失败数 |
| `C_review` | 人/评审 agent 的负担 | Rust `unsafe` 面小；C++ 生命周期面大 | diff 行数、`unsafe`/`#[allow]` 密度 |

**"单位已验证变更"（1 VBCC）** = 一个通过**隐藏验收测试**的行为变更。所有成本都除以 VBCC 再做比较，
避免"写得快但写错"被算成优势。

### 1.4 三因素分解：语言 ≠ 工具链 ≠ 架构

这是本计划最重要的一条方法论。候选因果有三层，**必须尽量归因**，否则会得出错误结论
（"Rust 更快"可能其实是"cargo 的诊断更好"，而 C++ 也能通过 clangd/SARIF/固定构建脚本拿到类似收益）：

| 因素 | 具体内容 | 能否在不换语言的情况下获得 | 本计划的归因手段 |
|---|---|---|---|
| **语言** | 所有权/借用、`enum`+`match` 穷尽、`Send/Sync`、无隐式转换、`Result` | 否 | E4 缺陷注入（同一缺陷在两侧的结局） |
| **工具链** | `cargo check` 增量、结构化 JSON 诊断、`clippy`、`nextest`、`miri`、`rust-analyzer` | **大部分可以**（clangd/clang-tidy/ASan/SARIF/自建脚本） | E1/E3 的"每轮反馈成本"与"诊断可执行率" |
| **架构** | schema 单一真相、生成绑定、C ABI 边界、173 个测试、确定性 checksum | 已经具备（与语言无关） | H0：若 E1/E3 差异 <10%，说明架构才是主因 |

> 推论：如果实验显示优势主要来自**工具链**，正确动作是**改进 C++ 侧工具链**，而不是迁移 5 万行代码。
> 这是本计划最有价值的可能产出之一。

### 1.5 现有架构对 Rust 的"地形"（先看清楚再谈难度）

| 现有设计 | 对 Rust 的影响 |
|---|---|
| 句柄 `{index, generation}` + 槽表，**永不暴露裸指针**（ADR-0002） | ✅ 天然避开"引用图"；Rust 侧就是 `Vec<Option<Slot>>` + 世代校验 |
| **零全局可变状态**（ADR-0014），状态全在 instance context | ✅ Rust 默认禁止可变全局，这条铁律几乎免费 |
| 单线程模拟（ADR-0018），worker 显式 | ✅ 不需要 `async` 运行时污染模拟路径 |
| 跨边界仅 C ABI + POD + 分配者释放（ADR-0013 R1–R8） | ✅ 与 Rust 的 FFI 规则高度同构（§5.2） |
| 反射/schema 为中枢，"声明即真相" | ✅ Rust 类型可由同一 IR 生成，不需要 bindgen |
| 组件 blob 是 `memcpy` 式 POD（`Scene::destroy_blob` 依赖反射表） | ⚠️ Rust 侧必须用**显式 drop**或 arena，不能照搬"按字节拷 + 手工析构"（bug 001 的根源） |
| 热重载 = `dlclose` + 状态序列化恢复 | ⚠️ Rust dylib 卸载有 TLS/panic runtime 残留风险；沿用"Windows 不 `FreeLibrary`"策略 |
| 头文件 + 生成头 + 前置声明 | ⚠️ 直译会得到大量 `pub use` 与 `mod` 噪音；应**按职责**切 crate，不按头文件切 |

---

## 2. 基线事实（2026-11-25 快照）

### 2.1 规模

| 项 | 数值 | 备注 |
|---|---:|---|
| 手写 C++（`modules/`，不含 `generated/`、`tests/`） | **182 文件 / 49,303 行** | 迁移的真实分母 |
| 全部模块源文件（含生成/测试） | 271 / 82,924 | |
| `runtime/src` | 74 / 24,727 | 最大单体，引擎"浏览器" |
| `render/gfx` | 7 / 5,729 | 单文件 `gfx.cpp` 5,206 行 |
| `script/src` | 7 / 2,547 | quickjs + Lua 绑定 |
| `anim/{dragonbones,spine2d}` | 4 / 2,607 | 纯解析/求值，数值可对拍 |
| `world/{audio,physics,nav}` | 14 / 2,480 | |
| `io/{vfs,storage,watcher}` | 20 / 1,631 | |
| `schema/`（IDL） | 28 YAML / 4,469 行 | 语言无关的单一真相 |
| 生成物 | `maque_schema.json` 39,118 行 · `maque_desc.cpp` 14,681 · `maque_types.h` 2,889 · `maque_bindings.cpp` 1,604 · `abi/*.h` 28 个 | 生成器 `parser.js` ≈ 3.6k 行 JS |
| 测试 | **173 个 `add_test`**（`samples/player` 占 102） | 含 e2e/像素/确定性门 |
| 场景资产 | `scenes/` 1,157 个跟踪文件 | 游戏零改动是硬约束 |
| 第三方 | `third_party/` 898 个文件；wgpu-native 二进制不入库 | |

### 2.2 接缝（为什么可以逐模块换语言）

| 事实 | 含义 |
|---|---|
| 每个模块只导出 `mq_module_query(name, min_version)`，返回带 `mq_api_header{struct_size, abi_version}` 的 vtable | Rust `cdylib` 可直接实现；宿主加载逻辑（`dlopen`/`GetProcAddress`）零改动 |
| `mq_renderer_v4` 全 POD、`void* self`、`int32_t` 返回码、无异常无 STL | 不存在"跨语言对象模型"问题 |
| 模块**内部**分配、对外只给 `int32_t` 资源 id；`read_texture` 写调用方缓冲 | 没有跨边界 `free` → Rust 用自己的分配器也安全（R7 天然满足） |
| `attach_window(void*, const mq_renderer_window*)` 只传 `kind/display/handle/extra/w/h` | Rust 插件可自建 `wgpu::Instance` + `Surface`，**不需要** wgpu-native C shim |
| 桌面 gfx 已是真 `.so`（`MODULE`），Android 走 `STATIC`（WASM P0 用 null renderer，不编 gfx） | 双实现可切换：改加载路径或链接目标即可 |

> **结论**：迁移的接口成本被 ADR-0013 提前付掉了。真正的成本在
> ① 平台构建矩阵（MSVC/NDK/Emscripten）；② 像素/浮点**对拍**；③ 生成器要多吐一门语言。

### 2.3 判决器（实验可用的客观信号）

| 门 | 命令/机制 | 能判定什么 |
|---|---|---|
| 单测/e2e | `ctest --test-dir build --output-on-failure`（173 项） | 行为是否保持 |
| 确定性 | `MAQUE_CHECKSUM=1` + `determinism`/`MAQUE_TRAIL_OUT` | 逐帧世界指纹是否一致 |
| 像素 | `--shot` PPM/PNG、`mean_abs_diff`、`cmp` | 渲染是否等价（有的 e2e 就是逐字节） |
| WASM P0 | `node tests/wasm_p0_smoke.mjs ... 60` | headless 确定性（浏览器路径的最低门） |
| 性能 | `tools/perf/maque_perf.py bench/compare --fail-on-regression` | 性能回归门 |
| 脚本/控制面 | `bindings_e2e`、`control_plane`、`host_multi_instance` | API 未漂移、多实例仍隔离 |

### 2.4 工具链与既有 Rust 接触面

- **本机没有 `cargo`/`rustc`**（实测）。这不是小事：**ADR-0028 的 Rapier 后端就是因为"本机无 Rust 工具链"
  而降级成自研求解器**（`docs/milestones/00 §M6`、`README §M6`）。同一个坑不能踩第二次:
  **G0 的第一交付物是"可复现的 Rust 工具链 + CI job"，不是任何 Rust 代码。**
- 仓内 **0 行 Rust**，`third_party/` 无 Rust 依赖；因此"AI 对 Rust 的熟练度"是**纯模型能力**，不受本仓历史影响
  （这反而是好事：E1 绿地实验的对照更干净）。

---

## 3. 假设与反驳条件（预注册）

> 规则：每条假设在开跑前写死"什么算成立、什么算不成立"。跑完再改口径 = 实验作废。

| ID | 主张 | 观测指标 | 判**不成立**（反驳） | 实验 |
|---|---|---|---|---|
| **H0** | 语言不是瓶颈：差异被 schema/测试/架构掩盖 | 1 VBCC 成本差异 <10% | 差异 >25% 且方向稳定 | E1/E3 |
| **H1** | 编译期栅栏：Rust 把内存/别名/并发缺陷前移到编译期 | 注入缺陷的编译期拦截率；回顾分类率 | 拦截率 < C++ 的 1.5×，或拦下的都是"跑不到"的死代码 | E0/E4 |
| **H2** | 反馈环更快且诊断更可执行 | 单文件改动→首诊断时间；每 VBCC 编译轮次 | Rust 中位 ≥ C++ 的 1.1× | E1/E3 |
| **H3** | C++ 的"头文件税"显著更贵 | 每 VBCC 读取文件数/字节；token | 差异 <10% | E1/E3 |
| **H4** | 重构安全：跨模块改签名/重命名更省 | 遗漏数、返工轮次、时间 | 无差异或更差 | E3-T4 |
| **H5** | 所有权让并行化更安全 | 并行化任务首过正确率、数据竞争数 | 更多 `RefCell` panic/死锁，或明显更慢 | E3-T5/E4 |
| **H6** | 生态可直接"删代码"（Rapier/wgpu/mlua…） | 删除的自研 LOC、新增依赖/胶水 LOC | 胶水 ≥ 被删代码的 50% | E2-M3/§5.7 |
| **H7** | 交付代价可接受 | 冷构建、CI 时长、`.so` 体积、交叉编译成功率 | 冷构建 >3×，或 WASM 不可达 | G2/G3 |
| **H8** | codegen 双语言不会引入漂移 | schema 变更任务的改动面/漂移缺陷 | Rust 侧漂移 > C++ 侧 | E3-T1 |

**H0 的重要性**：如果 H0 成立（语言差异 <10%），那么"迁移"在经济学上就不成立，
正确动作是把资源投向**测试/工具链/控制面**——这与本仓 A1–A5 的方向一致。

---

## 4. 实验设计

### 4.1 通则（先写死，避免事后解释）

1. **预注册**：任务卡（§附录 B）、隐藏测试、判定阈值在开跑前入库（`plans/38/` 或 `metrics/`），跑完不改。
2. **隐藏验收测试**：被测 agent **看不到**评分测试；评分测试由另一次会话/另一个 agent 编写并保管，
   跑分时才施加。这是唯一能防止"把测试改绿"的机制。
3. **配对设计**：同一任务在 C++ 树与 Rust 树各做一次；任务顺序**交替**（甲先 C++、乙先 Rust），抵消学习效应。
4. **同预算**：同模型、同工具集（读写/搜索/shell）、同时间盒、同上下文预算；禁止额外联网查资料
   （两侧都不许，否则比的不是语言）。
5. **原始数据入库**：每次运行的 `session.json`（token/工具调用/失败命令/读文件）+ 构建日志 + 测试输出，
   存 `metrics/<exp>/<run>/`；报告由脚本生成，不手写结论。
6. **n 与统计**：每个任务格 n≥3（理想 5）。用配对差值的中位数 + 符号检验；
   n<5 时**不报 p 值**，只报原始数据与方向一致性。
7. **失败也算数据**：超时/未通过必须记录并计入分母，不能剔除。

### 4.2 E0 · 回顾性缺陷分类（0.5–1 天，现在就能做）

对 `docs/bugs/` 现有 15 条做**独立双人分类**（一个 agent 初分，另一个 agent 复核，分歧记录）：
问三个问题：① 若这段逻辑用 safe Rust 写，缺陷是否**不可能通过编译**？② 若在 `unsafe`/FFI 边界，是否会**被
Miri/clippy/类型**提示？③ 与语言无关？

| # | Bug | 类别 | 编译期可拦截（Rust） | 置信度 | 依据 |
|---|---|---|---|---|---|
| 001 | 场景生命周期泄漏 / bad-free | 内存+崩溃 | **是** | 高 | 对成员地址 `delete`、堆场景无所有者、析构序依赖反射表 → `Box`/`Option`/drop 序直接消解 |
| 002 | `node_on` 热重载泄漏/重复派发 | 内存+正确性 | 部分 | 中 | RAII 注册表可消解泄漏；重复派发需状态机/类型约束 |
| 003 | Lua 绑定参数错位 | 正确性 | **是** | 中高 | 生成绑定 + 强类型枚举；手写 trampoline 才会错位 |
| 004 | RenderTexture 附件抖动 | 性能 | 否 | 高 | 缓存键设计问题 |
| 005 | Windows 路径分隔符 | 功能 | 否 | 高 | 但 `Path` 类型可降低概率 |
| 006 | ImGui 裁剪/字形 | 正确性 | 否 | 高 | UI 逻辑 |
| 007 | 场景实例槽位泄漏 | 内存 | **是** | 高 | 槽位归还 = `Drop` |
| 008 | 直呈不排空事件队列 | 内存 | 部分 | 中 | 资源生命周期类型化可缓解 |
| 009 | 静态场景每帧重绘 | 性能 | 否 | 高 | 脏标记 |
| 010 | ImGui 指针映射 | 正确性 | 否 | 高 | 坐标换算 |
| 011 | 管线格式抖动 | 性能 | 否 | 高 | 缓存键 |
| 012 | 检出/e2e 假失败 | 测试基础设施 | 否 | 高 | 工程环境 |
| 013 | `z_index` 被静默忽略 | 正确性 | 部分 | 中 | 必填字段/类型化 API 可让"忘写"变编译错 |
| 014 | 反射热路径开销 | 性能 | 否 | 高 | 数据布局 |
| 015 | 纹理装配串行 | 性能 | 否 | 高 | 但并发安全免费（H5） |

**初步结论（待复核）**：在**已观测样本**内，**上限 4–5/15 ≈ 27–33%** 属于"Rust 编译期可拦"；
**高置信度 3 条（001/003/007）**。
**必须写进报告的偏差**：样本只含"已发现且已修"的缺陷，不含从未写出的缺陷、不含未触发的 UB、
不含 Windows 特有路径。因此这个比例**只是已观测样本的上界，不能外推为"Rust 能减少 30% 的 bug"**；
它仅作为先验，最终由 E4 的注入实验校准。

### 4.3 E1 · 绿地对拍（greenfield twin，约 5–8 人日）

在**两侧都没有现成实现**的模块上做同一份 spec，消除"熟悉度"混淆。

| 任务 | 内容 | 为什么选它 | 隐藏测试（8–12 条） |
|---|---|---|---|
| **T1** | `nav` v2：多 agent 预约 + 路径平滑 + 动态障碍 | 纯算法、确定性、无平台依赖；两侧都是新写 | 固定地图的路径长度/拐点数、预约冲突数、10k 次查询的确定性哈希、边界（空图/无路/重叠起终点） |
| **T2** | `executor`（plans/05）：任务/时间片/取消/依赖 | **语言差异最大**（C++ 协程+libuv vs Rust async）；且 plans/05 至今未实现 | FIFO 就绪序、取消传播、超时、依赖 DAG、worker 上限、帧边界 drain、无泄漏（计数） |

**评分**：隐藏测试通过率（主）+ 到绿灯时间 + 编译轮次 + token/工具调用 + diff 行数。
**注意**：T2 的 C++ 侧若用 `std::generator` + libuv，Rust 侧若用 tokio，差异里混入了"运行时选择"，
报告需单列——这正是 H6 的证据。

### 4.4 E2 · 移植对拍（port parity，按门推进）

每个模块的验收 = **既有 `ctest` 全绿 + 差分对拍**，并按 parity 分级：

| 级别 | 定义 | 判定 |
|---|---|---|
| **A 位精确** | 输出逐字节相同 | `cmp` / checksum 相等 |
| **B 数值容差** | 浮点结果在预注册 eps 内 | `max_abs ≤ 1e-6`（或按模块定） |
| **C 行为/视觉** | 行为断言 + 像素容差 | PPM `mean_abs_diff ≤ 1/255` |

| 顺序 | 模块 | LOC | parity | 差分口径 |
|---|---|---:|---|---|
| M1 | `input/simulator` | 284 | **A** | 同一 `.sim.json` → 事件流 dump + 世界 checksum 逐帧相等 |
| M2 | `data/persist` | 721 | **A** | `scenes/**/*.scn` 语料 round-trip 字节相等；`snapshot→restore→snapshot` 位相等 |
| M3 | `anim/dragonbones` | 1,417 | **B** | 逐帧骨骼世界变换 golden（1e-6）；已有官方运行时对拍测试可直接复用 |

> M3 选 dragonbones 而不是 spine2d：更小，且语义坑（`inheritScale=false` 仍继承旋转、角度制、trim）
> 正好检验"AI 能否读懂文档并写对"，是 H3/H1 的好样本。

**双实现开关**：`MAQUE_IMPL_SIM=cpp|rust`、`MAQUE_IMPL_PERSIST=...`（模块级），
以及 `MAQUE_MODULE_PATH` 指向不同 `.so`。同一进程可 A/B，diff 由脚本算。

### 4.5 E3 · 维护任务对拍（持续，最有代表性）

在**两棵都达到"测试全绿 + 等价"**的树上做同一批真实任务。任务库预注册 6 类 × 2 = 12 个：

| 类 | 任务 | 观测点 |
|---|---|---|
| T1 schema 端到端 | 给 `scn.Scene` 加一个字段：schema → 生成 → 运行时读写 → 脚本 API → 测试 | 改动文件数、生成物 diff、遗漏点（H8） |
| T2 新脚本 API | 加 `math.foo`：DSL → 头 → 实现 → JS/Lua 绑定 → `bindings_e2e` | 轮次、绑定漂移 |
| T3 缺陷修复 | 从 E4 注入池随机取 1 个（两侧同样注入，公平） | 定位时间、修复正确率 |
| T4 跨模块重构 | 重命名一个 ABI 结构 + 全仓适配（如 `mq_renderer_texture_desc` 改名） | 遗漏数、编译轮次（H4） |
| T5 并发化 | 把一段串行装配改成并行，要求输出**逐字节一致** | 首过正确率、数据竞争/死锁（H5） |
| T6 性能优化 | 给定 perf 报告热点，提升 ≥15% 且行为不变 | 轮次、回归门通过率 |

**关键控制**：T3/T4 必须**先让 Rust 树成熟**（否则测的是"新手不熟"）。做法：每个任务前先做一个
同类的"热身任务"，只计第二个的结果（within-subject，抵消首次熟悉成本）。

### 4.6 E4 · 缺陷注入（defect injection，约 5 天）

把 8 类缺陷**同时**注入两棵树的对应位置，记录结局（编译期拒绝 / 测试发现 / 静默逃逸）：

| 类 | 注入方式 | Rust 侧注意 |
|---|---|---|
| 越界写 | 数组下标 +1 | 必须落在 `unsafe`/FFI 边界，否则根本写不出（**这本身是结论**） |
| use-after-free | 释放后读 | 同上；safe 代码里 `Drop` 后无法引用 |
| 双重释放 | 两次释放 | safe 代码里 `Box` 只能 move 一次 |
| 数据竞争 | 两线程写同一缓冲 | safe 代码需 `unsafe impl Sync` 才可能 |
| 别名违规 | 同时持有 `&mut`/`&`（C++ 用 `restrict`/裸指针模拟） | safe 代码编译期拒绝 |
| 资源泄漏 | 错误路径提前 return | Rust 有 `Drop`，需用 `mem::forget`/`ManuallyDrop` 才可注入 |
| 整数溢出/坏转换 | `INT_MAX+1`、`-1 → size_t` | Rust debug 会 panic，release 会 wrap（要显式 `wrapping_*` 才等价） |
| 未初始化读 | `malloc` 后直接读 | Rust `MaybeUninit` 才能构造 |

**公平性说明**：Rust 的"拦截"很多来自"safe 代码里根本写不出这个 bug"。
报告必须同时给出**`unsafe`/FFI 面积**（`cargo-geiger`），否则会把"语言禁止"误读为"编译器更聪明"。

### 4.7 E5 · 多 agent 并行（可选，n 很小，只作定性）

同一模块上两个 agent 并行做两个不冲突的功能（git worktree 隔离），度量：
合并冲突数、构建断裂次数、互相破坏语义的次数。
**先验**：Rust 的 crate 边界 + `Send/Sync` 应更安全；C++ 的头文件/ODR/宏污染更危险。
但 n=2 只能给方向，不写进判定矩阵。

### 4.8 效度威胁与控制（必须写进报告）

| 威胁 | 影响 | 控制 |
|---|---|---|
| **代码库熟悉度不对称**（C++ 成熟 vs Rust 从零） | 系统性高估 C++ | E1 绿地；E3 热身任务 + 交替顺序；只在"Rust 树全绿"后测 |
| **模型训练数据偏差**（C++ 语料 > Rust？） | 方向不定 | 记录 Rust 特有错误（E0502/E0382 计数、`.clone()` 密度、`#[allow]` 数）作为"熟练度指纹" |
| **任务选择偏差** | 结论不可外推 | 任务库预注册、覆盖 6 类；报告按类分列，不给单一总分掩盖 |
| **测试覆盖不均**（Rust 侧"通过"可能因为测试弱） | 高估 Rust | 隐藏测试 + 差分对拍 + 变异测试（可选） |
| **工具链差异**（cargo vs cmake+ninja） | 混淆 H2 | 把"每轮反馈成本"拆成"编译器时间"与"工具编排时间"分别计时 |
| **实现者自评** | 偏差 | 质量只由隐藏测试/评审 agent 打分；实现 agent 不参与评分 |

---

## 5. 迁移技术方案

### 5.1 总原则：Strangler + 双实现 + 契约不变

```
         ┌──────────────── C++ 宿主/运行时（先不动） ────────────────┐
 .scn →  │  runtime ──C ABI──▶ gfx.so        （可换 Rust+wgpu 实现） │
 .js  →  │     │                                                  │
         │     ├──C ABI──▶ sim.so / persist.so （Rust 实现，可切回）  │
         │     └──C ABI──▶ physics.so         （Rust + Rapier）      │
         └──────────────────────────────────────────────────────────┘
```

三条铁律：

1. **一次只换一个模块**，且该模块必须能**一键切回** C++（`MAQUE_IMPL_*`）。
2. **契约先行**：先冻结接口（生成的 `abi/*.h` 不动），再写实现；接口变更必须先改 schema。
3. **不留永久双实现**：每个 Rust 模块的计划里必须写"何时删除 C++ 实现"（默认：该模块进入默认路径后 2 个迭代）。

### 5.2 接缝协议（Rust 侧）

```rust
// crates/maque-abi/src/render.rs（由 schema 生成，勿手改）
#[repr(C)]
pub struct MqApiHeader { pub struct_size: u32, pub abi_version: u32 }

#[repr(C)]
pub struct MqRendererWindow {
    pub kind: i32,
    pub display: *mut core::ffi::c_void,
    pub handle: *mut core::ffi::c_void,
    pub extra: *mut core::ffi::c_void,
    pub width: i32,
    pub height: i32,
}

pub type AttachWindowFn = unsafe extern "C" fn(
    self_: *mut core::ffi::c_void,
    win: *const MqRendererWindow,
) -> i32;

#[repr(C)]
pub struct MqRendererV4 {
    pub header: MqApiHeader,
    pub create: Option<unsafe extern "C" fn(out_backend: *mut *const core::ffi::c_char) -> *mut core::ffi::c_void>,
    /* … 与生成头逐字段同序 … */
    pub attach_window: Option<AttachWindowFn>,
    pub last_2d_batches: Option<unsafe extern "C" fn(self_: *mut core::ffi::c_void) -> u32>,
}

#[no_mangle]
pub extern "C" fn mq_module_query(name: *const core::ffi::c_char, min_version: u32) -> *mut core::ffi::c_void {
    // 名字比较用 CStr；版本不满足返回 null（与 C++ 侧语义一致）
    unsafe { maque_abi::query(name, min_version, &VTABLE) }
}

static VTABLE: MqRendererV4 = MqRendererV4 { /* … */ };
```

> 注：`c_char` 在 x86 是 `i8`、在 aarch64 Linux/Android 是 `u8` —— **不要写死 `i8`**，否则 Android 端口
> 只是"看起来能编"。另：若用 edition 2024，属性写作 `#[unsafe(no_mangle)]`（生成器按 edition 输出）。

**边界规则（与 docs/02 R1–R8 一一对应）**：

| 规则 | Rust 做法 | 反例（禁止） |
|---|---|---|
| R1 只暴露 `extern "C"` | `#[no_mangle] pub extern "C"` | `pub fn` 导出 Rust ABI |
| R2 禁异常跨边界 | 每个入口 `catch_unwind`，panic → `MQ_ERR_PANIC` | 让 panic 穿过 `extern "C"`（1.71+ 直接 abort） |
| R3 禁 RTTI | 用 `#[repr(i32)]` 枚举 + `TryFrom` | `Any`/`dyn Trait` 跨边界 |
| R4 句柄非指针 | `#[repr(C)] struct Handle { index: u32, gen: u32 }` | `Box::into_raw` 裸指针外泄 |
| R5 分配者释放 | 模块内分配、对外只给 id；字符串走"调用方缓冲 + 长度"或 `(ptr,len,free_fn)` | 跨边界 `CString` 交付让 C++ `free` |
| R6 POD 参数 | 生成类型全 `#[repr(C)]`、固定宽度整数、UTF-8 `*const u8 + len` | `String`/`Vec`/`serde` 类型跨边界 |
| R7 版本化 | 每版本一个 `#[repr(C)]` 结构，字段只尾部追加；`struct_size` 校验 | 改字段顺序/类型 |
| R8 符号收敛 | `cdylib` 默认只导出 `#[no_mangle]`；其余 `pub(crate)` | `pub` 遍地 |

**panic 策略**：`panic = "unwind"`（桌面/Android），入口 `catch_unwind` → 记日志 + 返回错误码；
WASM/嵌入式可切 `abort`（体积/确定性优先）。**不要**用 `panic = "abort"` 掩盖问题：
引擎需要"一个模块出错不拖死宿主"的能力，这正是 C++ 侧 `noexcept` 纪律的对应物。

**热重载**：沿用现有策略——Windows 永不 `FreeLibrary`（见 `modules/core/module/src/host.cpp` 顶部注释）；
Linux 卸载前确保无 detached 线程 / 无 TLS 析构回调持有宿主指针；Rust 侧禁止在 `static`/`thread_local`
里缓存宿主回调。

### 5.3 代码生成：扩 `parser.js`，不引入 bindgen

**为什么不用 bindgen**：bindgen 需要 libclang，Windows/Android/Emscripten 三套 sysroot 都要配；
而且它会吃掉"生成头"里的 `struct_size` 语义与宏，产出不可控。**我们已经有 IR**（`parser.js` 解析 YAML 后的
`namespaces/interfaces`），直接加一个 emitter 最省。

产物（与现有生成物并列，进 `build/.../generated/rust/`）：

| 文件 | 内容 | 规模估计 |
|---|---|---|
| `mq_types.rs` | `#[repr(C)]` 结构/枚举/常量；`const _: () = assert!(size_of::<T>() == N);` | ~2–3k 行（对应 `maque_types.h` 2,889 行） |
| `mq_ifaces.rs` | vtable 结构 + 函数指针类型 + `API_NAME`/`API_VERSION` | ~500 行 |
| `mq_abi_layout.json` | 每个结构的 size/align/字段 offset | 供**双语言**对拍 |
| 可选 `mq_handles.rs` | 句柄 newtype + 世代校验 | ~100 行 |

**布局对拍**（防 H8 漂移）——现状有一个可直接补的缺口：

- C++ 侧：`maque_types.h` 已有 32 处 `static_assert(sizeof(T) == N)`；但**字段 offset 没有编译期断言**，
  只有 `maque_desc.cpp` 的 1,226 处 `offsetof` 在**运行期**进描述符表（`mq_schema_types[]`）。
- Rust 侧：`#[repr(C)]` + `core::mem::offset_of!`（1.77+）+ `size_of` 断言（**编译期**）。
- 双语言对拍：生成器同时吐 `mq_abi_layout.json`；C++ 测试用它比自己运行期的描述符，
  Rust 测试用它比 `offset_of!` —— `ctest -R abi_layout` 一处红就说明 ABI 漂移。
- 可选（生产期自检，A1）：Rust 模块导出 `mq_abi_layout()`，宿主与自身描述符表逐字段比对。

### 5.4 构建集成：三阶段，先把风险隔离

| 阶段 | 形态 | 优点 | 缺点 | 何时用 |
|---|---|---|---|---|
| **A** | CMake 主导 + `add_custom_command` 调 `cargo build --target ...`，产物作为 imported target | 复用现有平台探测/工具链/依赖；改动最小 | 手写样板多；IDE 支持一般 | **G1 起步（推荐）** |
| **B** | [Corrosion](https://github.com/corrosion-rs/corrosion)（`corrosion_import_crate`） | 自动处理 target/链接/测试 | 对 Emscripten/Android 的支持需实测 | G2/G3 若 A 太痛 |
| **C** | Cargo 主导 + `cc`/`cxx` 编 C++ | 增量/诊断最好 | 要重做平台矩阵（NDK/Emscripten/Gradle） | 仅当整树 Rust 化 |

**平台要点**：

| 平台 | 做法 | 坑 |
|---|---|---|
| Windows | `x86_64-pc-windows-msvc`（与 clang-cl 同 ABI/COFF，可互链）；`maque_gfx.dll` 旁放 Rust DLL | 需要 MSVC `link.exe`（VS Build Tools 已有）；否则 `-C linker=rust-lld` 需实测 |
| Linux | `x86_64-unknown-linux-gnu`；ASan 构建下 C++ 插桩 + Rust 不插桩可共存 | 混合 ASan 只能抓 C++ 侧；Rust 侧靠 Miri/审查 |
| Android | `cargo-ndk` 出 `aarch64-linux-android`；**staticlib 聚合**成单个 `libmaque_rs.a` 再链进现有 JNI 共享库（`android/` 模板） | 多个 Rust staticlib 会符号冲突 → 一个聚合 crate |
| WASM | 见 §5.6 | Emscripten 与 unknown-unknown **不可混链** |

**可复现**：`rust-toolchain.toml` 固定版本、`Cargo.lock` 入库、`cargo vendor` + `.cargo/config.toml`
源替换（离线/CI 同构）、CI 一律 `--locked`。

### 5.5 确定性适配清单（D1–D8 的 Rust 对照）

现有 C++ 侧靠 `-ffp-contract=off`（`/fp:precise`）+ 固定步长 + id 排序保证 L1/L2（docs/10 §6）。
Rust 侧**默认值不等于保证**，必须逐条落成测试：

| 风险 | C++ 现状 | Rust 风险 | 措施 | 验证 |
|---|---|---|---|---|
| **FMA 收缩** | `-ffp-contract=off` | rustc **当前**不收缩，但这是"继承默认"不是契约；`-Zfp-contract` 仅 nightly | 把 `a*b+c` 写成两步并加注释；关键公式加 golden bits 测试；升级 toolchain 时重跑 | `fp_bits` 单测（跨 arch） |
| **HashMap 迭代序** | `std::unordered_map`（模拟路径靠 id 排序规避，D4） | `HashMap` 随机 seed，**每进程不同** | 模拟路径一律 `BTreeMap`/`IndexMap`/排序后输出 | 同场景两进程 checksum 相等 |
| **整数溢出** | UB（release 常 wrap） | debug **panic**、release wrap | 模拟代码显式 `wrapping_add/mul`；release 开 `overflow-checks` 用于测试 | 边界用例 |
| **浮点→整数** | UB / 平台相关 | **饱和**转换（Rust 1.45+） | 先 `clamp` 再 `as`；加 NaN/负值用例 | 单测 |
| **libm/超越函数** | 系统 libm | 同平台同 libm，但常量折叠可能不同 | 关键值用 golden；跨平台不承诺 L3 | `sin/cos/exp` 对拍 |
| **排序稳定性** | `std::sort` 不稳定 | `sort_unstable` 明确不稳定 | 用 `sort_by` + 唯一键；或 `sort_unstable_by` 但键必须全序 | 打乱输入 → 输出一致 |
| **RNG** | 引擎自带 seeded RNG | `rand::thread_rng` 是禁品 | 只用显式 PCG/自定义，种子来自实例 | checksum |
| **target-cpu** | 未指定 → 通用 x86-64 | 默认也通用，但可能被 `RUSTFLAGS` 改动 | `rustflags` 写死 `-C target-cpu=x86-64`；禁止 `-C target-feature=+fma` | CI 双跑对比 |
| **线程调度** | 单线程模拟 | 同上 | 模拟路径禁止 `rayon`；并行只用于装配期且结果按索引收集 | `MAQUE_TEX_THREADS=1` 与 `N` 像素相等 |

> 判定标准（务实）：**同平台同构建 L1 必须成立；同平台跨构建 L2 力争；跨语言/跨平台 L3 不承诺**
> （与 docs/10 §6 一致）。跨语言**位精确**只在 A 级模块要求（§4.4），B/C 级用容差。

### 5.6 WASM 决策（本计划最大的架构分叉）

现状：`MAQUE_WASM=ON` → Emscripten 工具链编译**全部** C++，P0 = 静态 null renderer + MEMFS 预载 +
`mq_host_step` + checksum；P1 计划用 `emdawnwebgpu` 直呈。

Rust 侧：`wgpu` crate 在 `wasm32-unknown-unknown` 上直连浏览器 WebGPU（`web-sys`），
**不需要** emdawnwebgpu，也不需要 Emscripten 的 GL/WebGPU 绑定。但：

> **Emscripten 的 C++ 与 `wasm32-unknown-unknown` 的 Rust 不能链进同一个 wasm 模块**
> （不同 libc/sysroot、不同 wasm 导入约定）。因此**部分迁移 = 无法交付浏览器目标**。

三条路线：

| 路线 | 做法 | 代价 | 判定 |
|---|---|---|---|
| **A** | Rust 也编 `wasm32-unknown-emscripten` | 保住混链；但 `wgpu`/wasm-bindgen 生态在 emscripten target 上基本不可用 → 渲染仍得 C++ | 只适合逻辑模块；**不解决 gfx** |
| **B** | 整树 Rust + `wasm32-unknown-unknown` + `wgpu` | 一次性重写；但产物最干净、体积最小、与浏览器 WebGPU 最贴 | **终局方案** |
| **C** | 冻结 WASM 在 C++ 树（保持 P0 绿），Rust 树只做桌面/Android；等 Rust 覆盖到可独立出 wasm 再切 | 短期可行、风险最低；但"一等目标"长期分裂 | **过渡方案（推荐起步）** |

**推荐**：C 起步 + B 作为完成判据。具体门：

- G2 出口：Rust 树能产出 `wasm32-unknown-unknown` 的 **P0 等价物**（null renderer + 内存 VFS + 脚本 + 场景 +
  checksum 60 帧一致）→ 说明"核心已 Rust 化"，B 路线可行；
- 若 G2 时仍不可达，则**明确记录**："部分迁移不覆盖浏览器"，并由人决定是继续投 B 还是冻结。

**不要**做的事：为了"保住 wasm"而把 gfx 继续留在 C++、把 runtime 留在 C++——那样 Rust 只剩边角料，
实验也测不出任何东西。

### 5.7 第三方依赖：绑定，不替换（白名单例外）

| 依赖 | 策略 | 理由 |
|---|---|---|
| SDL2 / libcurl / libwebsockets / freetype / harfbuzz / zlib-ng / zstd | **保留 C，Rust 侧 `-sys` 绑定**（`sdl2`、`curl`、`freetype-sys`…） | 行为/像素对拍优先；换实现=引入 C 级差异 |
| QuickJS / Lua | **保留 C**（`rquickjs`/`mlua` 直接嵌 quickjs-ng / lua 5.4） | 脚本语义必须一致；换 VM = 换语义 |
| ImGui / Tracy | **保留 C++**（tracy 用 `tracy-client` 桥接亦可） | `imgui-rs` 版本 churn；ImGui 布局像素级对拍成本高 |
| **wgpu-native** | **替换**为 `wgpu` crate（Rust 侧自持） | wgpu-native 本就是 wgpu 的 C 封装；Rust 版少一层 |
| **Rapier** | **新增**（physics 模块原计划） | 这正是 ADR-0028 的未竟事项；用 `enhanced-determinism` 特性 + plans/13 的 D-02 门决定是否作为默认真后端 |
| 自研 spine/dragonbones | **移植**（不是"绑定 + 替换"：它们本来就是自研） | 纯逻辑，可数值对拍；且无第三方 SDK 许可问题 |

> **白名单规则**：只有"删除的自研代码 ≥ 新增胶水代码 × 2"才允许替换实现（H6 的量化门）。

### 5.8 分层迁移顺序（Wave）

排序原则：`(测试覆盖 × A 级确定性) / 依赖扇入`，且每波结束时**两棵树都能构建**。

| Wave | 模块 | LOC | 依赖 | parity | 风险 | 出口 |
|---|---|---:|---|---|---|---|
| **W0** | 工具链 / codegen / CI / 度量 | — | — | — | 低 | `cargo check` + 布局对拍 + CI job 绿 |
| **W1** | `input/simulator`、`world/nav`、`core/handle`、`math`（各语言自带）、`render/null`（桩） | ~1.1k | 无 | A | 低 | 既有 e2e 绿 + 双实现可切 |
| **W2** | `data/persist`、`io/vfs`、`io/storage`、`input/src`、`world/audio`（mixer 部分） | ~3.5k | curl/lws/zlib（绑定） | A/B | 中 | 快照/存储/音频抓音对拍 |
| **W3** | `anim/dragonbones`、`anim/spine2d`、`render/text`、`world/physics`(+Rapier) | ~4.9k | C 绑定 | B | 中 | 数值 golden + 渲染像素门 |
| **W4** | `runtime/src`（场景树/世界/快照/帧循环/extract） | 24.7k | 全部 | B/C | **高** | `determinism`/`host_*`/场景 e2e 全绿 + checksum |
| **W5** | `script`、`api`、`control`、`asset`、`platform`、`samples/player` | ~6k | quickjs/Lua/SDL | B | 中高 | 脚本/控制面/宿主 e2e |
| **W6** | `render/gfx`（`wgpu` crate） | 5.7k | wgpu | **C** | **最高** | PPM 门 + 直呈 + Android/WASM |
| **W7** | `ui/imgui`、`core/tracy`、`core/profile` | ~3k | C++ 保留或桥接 | C | 中 | 面板/剖析不回归 |

> W4 之所以在 W6 之前：**gfx 是像素对拍最贵的部分，必须放在"其他都对"之后**，
> 否则任何一处像素差异都分不清是 gfx 还是 extract/材质/相机的问题。

### 5.9 反模式（明确禁止）

- ❌ 用 `bindgen` 绑 ABI（§5.3）。
- ❌ 头文件一一对应地切 `mod`（会得到 38 个空壳 crate）。
- ❌ 用 `Rc<RefCell<Scene>>` 当场景树（运行时 panic + 与"句柄+槽表"铁律冲突）；
  用 `Vec<Option<Slot>>` + 世代句柄 + 两阶段（先收集再改）。
- ❌ 为了绕借用检查而无脑 `.clone()`（用 `clone` 密度作为评审指标，>5/100 行要解释）。
- ❌ 在 `unsafe` 块里不写 `// SAFETY:` 理由；`unsafe` 行必须可被 Miri/loom 覆盖或有明确不可覆盖理由。
- ❌ 先把 gfx/platform 迁了"练手"。
- ❌ 在没有隐藏测试的情况下比较"快不快"。
- ❌ 长期双实现（每模块必须有退场日期）。

### 5.10 目标 crate 结构：薄壳 + 纯逻辑（这是 AI 迭代的真实收益点）

crate 按**职责与依赖方向**切，不按头文件切。**每个模块 = 一个纯逻辑 lib + 一个薄 cdylib 壳**：

```
rust/
  Cargo.toml                  # workspace，统一 profile / rustflags / edition
  crates/
    maque-abi/                # 由 schema 生成：#[repr(C)] 类型 + vtable + 布局断言
    maque-core/               # handle / reflect / math（无平台依赖）
    maque-io/                 # vfs / persist / storage
    maque-world/              # scene / physics / nav / particles / audio-mixer
    maque-script/             # quickjs / lua 绑定（C 依赖在 feature 后）
    maque-render/             # wgpu 渲染（feature = "wgpu"）
    maque-runtime/            # engine / frame / setup / control
    maque-modules-<name>/     # cdylib 薄壳：只实现 mq_module_query + 参数校验 + catch_unwind
    maque-host/               # samples/player 的替代（最后一个迁）
```

**收益（可测）**：纯逻辑 crate 的单测不需要链 SDL/wgpu/quickjs，`cargo test -p maque-world` 是秒级；
而现有 C++ 单测要链模块 + 依赖。**这直接改善 H2 的反馈环**，也是"AI 一次改动要跑多少测试"的关键。
**纪律**：`cdylib` 壳里只允许"解包 → 调 lib → 打包错误码"，不允许业务逻辑（否则又回到不可测）。

---

## 6. 路线图与预算

### 6.1 决策门

| 门 | 内容 | 人日 | 产出 | 出口判据 | 回滚 |
|---|---|---:|---|---|---|
| **G0** | 工具链+度量（W0）+ E0 + E1-T1 | **12–18** | 可复现 cargo/CI、度量基线、E0 分类表、T1 双实现 | H2/H3 有可用数据；T1 两侧都跑通 | 删 `rust/`，零产品影响 |
| **G1** | 接缝验证（W1/W2）+ E2-M1/M2 + E4 | **30–45** | `sim.so`/`persist.so` 双实现、缺陷注入报告 | 相关 e2e（173 项中的对应子集）全绿；A 级对拍通过 | 关 `MAQUE_IMPL_*`，回 C++ |
| **G2** | E2-M3 + E3（6 类）+ 平台（Win/Android） | **60–90** | dragonbones Rust、12 个维护任务数据、平台绿灯 | 成本/质量/平台三维度过阈值（§8） | 保留已换模块，其余停 |
| **G3** | WASM 判据 + 全量/混合/停止决定 | **20–30** | wasm P0 等价物或明确冻结结论、ADR | — | — |

**G0 是最小可判定包**：约 2 周、15 人日，**不碰产品代码**，就能回答"值不值得继续"。

### 6.2 吞吐模型与全量估算

```
Rust LOC ≈ 手写 C++ LOC × 语言比（逻辑 1.0 / FFI 密集 1.1 / 图形 1.2，±20%）
          ≈ 49.3k × 1.1 ≈ 54k，加平台/胶水 ≈ 62k
工期 ≈ 62k / 日吞吐 + 平台硬化（20–40）+ 对拍调试（15–30）
```

| 情景 | 日吞吐（已验证 LOC/agent-day） | 全量人日 | 说明 |
|---|---:|---:|---|
| 乐观 | 500 | ~180 | 与现有测试/生成器高度契合时可能 |
| **基准** | **300** | **~270** | 用 G1/G2 实测值替换；**这是计划里唯一要校准的数字** |
| 悲观 | 150 | ~450 | 大量像素/浮点对拍返工 |

> **不要在 G1 之前承诺全量日期。** 表里的数字是"用来做预算量级"的，不是承诺。
> 若基准成立：2–3 个 agent 并行 → **4–6 个月**；单 agent → **≥12 个月**（270 人日 ≈ 13 个工作月）。

### 6.3 现在就能做的 6 件事（不需要任何批准）

1. **装工具链并写死版本**（G0 第一交付物）：
   ```powershell
   winget install --id Rustlang.Rustup -e     # 或下 rustup-init.exe
   rustup toolchain install stable-x86_64-pc-windows-msvc
   rustup component add rustfmt clippy rust-src llvm-tools
   cargo install cargo-nextest cargo-geiger cargo-deny sccache
   ```
   `rust/rust-toolchain.toml` 里写死 `channel = "<安装当日版本>"`，并提交 `Cargo.lock`。
2. **建最小 workspace**：`rust/Cargo.toml`（workspace）+ `crates/maque-abi`（先手写
   `MqApiHeader`/`MqRendererWindow`/`Handle` 三个结构 + 布局断言）。
3. **量基线**：`cargo check` 单文件改动耗时 vs Ninja 单文件增量耗时（各 20 次，取中位数），
   存 `metrics/baseline/build.json`。
4. **冻结 T1 接口**：`abi/nav2.h` 草案（纯 C、无实现）+ 8 条隐藏测试（放在 `plans/38/hidden/`，
   不进被测分支）。
5. **E0 双人分类**：两个 agent 独立给 15 条 bug 打标，记录分歧。
6. **CI 加 `rust` job**：只跑 `fmt --check` / `clippy -D warnings` / `check`，**不阻塞主线**
   （`continue-on-error: true`，G1 后转阻塞）。

---

## 7. 度量与仪表

### 7.1 指标定义（每个都要有采集方式，否则不测）

| 指标 | 定义 | 采集 | 频率 |
|---|---|---|---|
| `t_first_diag` | 单文件改动 → 首个编译诊断（ms） | `cargo check --message-format=json` 首条 / Ninja 日志时间戳 | 每任务 20 次 |
| `rounds_to_green` | 从首次编辑到测试全绿的编译轮次 | 统计 shell 调用 | 每任务 |
| `err_codes` | 错误码直方图（Rust `E0xxx`；C++ 按类别正则） | JSON 诊断 / 日志解析 | 每任务 |
| `tokens` / `tool_calls` / `failed_cmds` | agent 成本 | 运行时 session 导出 | 每任务 |
| `files_read` / `bytes_read` | 上下文税 | agent 工具日志 | 每任务 |
| `diff_loc` / `unsafe_loc` / `clone_count` / `allow_count` | 变更面与风险面 | `git diff --numstat`、`cargo-geiger`、正则 | 每任务 |
| `hidden_pass` | 隐藏测试通过率 | 评分脚本（被测 agent 不可见） | 每任务 |
| `escaped_defects` | 隐藏测试失败 + 注入后静默 | E4 | 每波 |
| `cold_build` / `ci_time` | 交付代价 | CI 计时 | 每周 |
| `binary_size` | `.so`/`.dll` 体积 | `ls` | 每里程碑 |

### 7.2 报告格式

```
metrics/<exp>/<date>-<task>/
  session.json        # token/工具调用/失败命令/读文件
  build.json          # 构建/检查耗时序列
  tests.xml           # ctest/cargo junit
  diff.patch          # 变更
  report.md           # 脚本生成：表格 + 中位数 + 原始数据链接
```

**防作弊**：报告由脚本从原始文件生成；`report.md` 里每个数字必须能指回一个文件；
评分脚本与隐藏测试在独立目录、不随被测树分发。

### 7.3 度量本身的不对称（要写进结论）

- Rust 有 `--message-format=json`（带 error code）；C++ 侧没有稳定的结构化诊断
  （clang 的 JSON/SARIF 输出需额外配置，且 CMake 传递复杂）。**这本身就是 H2 的一部分**：
  若"C++ 侧诊断不可结构化"导致 AI 修复更慢，那是**工具链**的锅，不是语言的锅（§1.4）。
- C++ 的 ASan 构建是"另一个构建"；Rust 的 Miri 是"另一个测试运行器"。两者都要计入成本。

---

## 8. 判定规则（预注册决策矩阵）

| 维度 | 权重 | 数据来源 | **GO**（扩大迁移） | **PARTIAL**（有限采用） | **NO-GO**（停止） |
|---|---:|---|---|---|---|
| 成本（1 VBCC 到绿灯） | 30% | E3 配对中位数 | ≤ 0.8× | 0.8–1.1× | > 1.1× |
| 质量（逃逸缺陷） | 25% | E4 + 隐藏测试 | ≤ 0.6× | 0.6–1.0× | > 1.0× |
| 自主性（首次 CI 通过率） | 15% | E3 | +15pp | ±15pp | -15pp |
| 平台交付 | 20% | G2/G3 | 四平台全绿 **且** wasm 可达 | 桌面/Android 绿，wasm 冻结 | 任一平台不可交付 |
| 维护（双实现漂移） | 10% | 周报 | 0 | ≤2/月 | >2/月 |

**判定组合**：

| 结局 | 条件 | 动作 |
|---|---|---|
| **GO** | 成本 ≤0.8× **且** 平台全绿 **且** 质量 ≤0.6× | 按 Wave 推进；G3 后全量 |
| **PARTIAL** | 质量达标但成本/平台不达标，或反之 | 只在"生态收益明确"的模块用 Rust（physics+rapier、gfx+wgpu、新增子系统）；**冻结存量重写** |
| **NO-GO** | 成本 >1.1× 或平台不可交付 | 写 ADR 停止；把资源转投 C++ 工具链（结构化诊断/ASan/CI 加速） |
| **无显著差异** | 所有维度在 ±10% 内 | 视同 NO-GO（迁移无收益），但把 E1–E4 的方法沉淀为"语言选型评估"资产 |

**注意**：GO 要求**"成本"与"平台"同时满足**。只快不绿 = 不可交付；只绿不快 = 白花钱。
"自主性"与"维护"是**加分项**（不设为 GO 的否决条件，但任一为 NO-GO 时要写进 ADR 的保留意见）。

---

## 9. 风险登记

| # | 风险 | 概率 | 影响 | 缓解 | 触发信号 |
|---|---|---|---|---|---|
| R1 | 借用检查 vs 场景树/热路径（`RefCell` panic、`.clone()` 泛滥） | 中 | 高 | 索引 arena + 两阶段；把 `clone` 密度写进评审门 | borrow panic >0/周；clone >5/100 行 |
| R2 | WASM 部分迁移死结 | **高** | **高** | §5.6 三路线 + G2 判据；不承诺"部分迁移能上浏览器" | G2 时 wasm 仍不可达 |
| R3 | 热重载/`dlclose` 残留（TLS/panic runtime） | 中 | 中 | 沿用不卸载策略；Linux 检查线程；禁止 static 缓存宿主指针 | 重载后崩溃/泄漏 |
| R4 | **ASan 缺位**（`-Zsanitizer` 仅 nightly；Miri 不覆盖 FFI） | 中 | 中 | `unsafe` 密度门 + `// SAFETY:` + 可选 nightly ASan job | unsafe 增长但无对应测试 |
| R5 | wgpu 版本/像素对拍失败（gfx 5.7k 行） | **高** | 中 | gfx 放最后；先 `caps` 探针 + 单场景像素门；逐 pass 对拍 | mean_abs 反复 >1/255 |
| R6 | 文本 shaping 差异（freetype/harfbuzz） | 中 | 低 | 绑定原 C 库，不换 rustybuzz | 字形/字距像素差 |
| R7 | 构建时间/CI 变慢（冷构建 + 双语言） | **高** | 中 | `sccache`、workspace 拆分、`cargo check` 为门、缓存 | 冷构建 >3× 基线 |
| R8 | LLM 对 Rust 的熟练度不足（E0502/E0382 高发） | 中 | 中 | 记录错误码分布；写 `AGENTS-rust.md`（idioms/反模式） | 每任务 borrow 错误 >5 |
| R9 | 双实现长期并存（认知/维护负担） | **高** | 中 | 每模块退场日期；`MAQUE_IMPL_*` 只允许存在 2 个迭代 | 三个月后两套都活着 |
| R10 | schema→Rust 生成漂移（布局/字段） | 中 | 高 | §5.3 布局对拍 + 生成物 diff 门 | `abi_layout` 测试红 |
| R11 | 性能回退 | 中 | 低 | `maque_perf bench --fail-on-regression` | >5% 回退 |
| R12 | 供应链（crates 数量/许可/审计） | 中 | 中 | `cargo vendor`、`Cargo.lock`、`cargo-deny`、许可证清单 | 新增 GPL/未审计依赖 |

---

## 10. 结论与建议

1. **立刻做 G0（约 15 人日，2 周）**，不要先写任何产品 Rust 代码。它的产出是"该不该继续"的证据，
   而不是"Rust 版引擎"。
2. **把"语言 / 工具链 / 架构"分开归因**（§1.4）。如果优势主要来自 cargo/clippy 的诊断与增量，
   那么正确动作可能是**给 C++ 侧补结构化诊断与增量构建**，成本只有迁移的 1/20。
3. **WASM 是最终裁判**：它决定了"混合"能否成为长期形态。G2 之前不要对外承诺任何浏览器路线图。
4. **先验最可能的终局是混合**（0.75）：`physics`（Rapier）、`gfx`（wgpu）、**新增子系统**用 Rust；
   存量 C++ 按"是否被改动"逐步替换，而不是按"目录"重写。
5. **若只允许做一件事**：做 E0 + E1-T1（约 4–6 人日）。它不会给你最终答案，但会告诉你
   "这个仓库里 AI 写 Rust 的第一版正确率与反馈成本"——这是后面所有决策的分母。

**成功判据（本计划自身）**：G2 结束时，仓库里有一份**带原始数据的报告**，能明确回答 Q1–Q4，
并给出 GO/PARTIAL/NO-GO 三者之一；**而不是**一个"看起来更像 Rust"的仓库。

---

## 附录 A · 模块明细（手写 LOC，不含 generated/tests）

| 模块 | 文件 | LOC | Wave | parity | 备注 |
|---|---:|---:|---|---|---|
| `runtime/src` | 74 | 24,727 | W4 | B/C | 场景树/世界/快照/帧循环/extract/gltf |
| `render/gfx` | 7 | 5,729 | W6 | C | `gfx.cpp` 5,206 行单文件；wgpu |
| `script/src` | 7 | 2,547 | W5 | B | quickjs/Lua 绑定 |
| `anim/dragonbones` | 2 | 1,417 | W3 | B | 纯解析/求值 |
| `render/text` | 2 | 1,214 | W3 | C | freetype/harfbuzz 绑定 |
| `platform/src` | 2 | 1,200 | W5 | B | SDL2；可保留 C++ |
| `anim/spine2d` | 2 | 1,190 | W3 | B | 与 dragonbones 同构 |
| `world/audio` | 10 | 1,177 | W2 | A/B | mixer 可位精确；解码器用 C |
| `core/tracy` | 3 | 1,067 | W7 | C | 可保留 C++ |
| `ui/imgui` | 6 | 1,061 | W7 | C | 建议保留 C++ |
| `world/physics` | 2 | 1,050 | W3 | B | Rapier 接入点（ADR-0028） |
| `io/storage` | 8 | 923 | W2 | A | 四模式 |
| `core/profile` | 2 | 819 | W7 | C | Linux perf；可保留 |
| `data/persist` | 4 | 721 | W2 | A | 位精确 codec |
| `io/vfs` | 10 | 616 | W2 | A | 路径语义是坑（bug 005） |
| `asset/src` | 1 | 551 | W5 | A | 依赖图/拓扑 |
| `control/src` | 3 | 491 | W5 | B | JSON-RPC/MCP |
| `input/src` | 1 | 458 | W2 | A | 事件归一化 |
| `render/null` | 2 | 287 | W1 | A | 测试用 |
| `input/simulator` | 2 | 284 | **W1** | A | **首个移植（M1）** |
| `world/nav` | 2 | 253 | W1 | A | T1 用地 |
| `image/src` | 1 | 218 | W3 | B | Wuffs 绑定 |
| `api/src` | 2 | 201 | W5 | A | 生成绑定落点 |
| `core/reflect` | 2 | 190 | W4 | A | 依赖 `maque_desc` |
| `math` | 1 | 156 | W1 | A | 各语言自带，测试对拍 |
| `core/module` | 2 | 138 | W5 | B | `dlopen` |
| `core/compat` | 2 | 119 | W5 | A | |
| `core/handle` | 2 | 108 | W1 | A | 世代槽表 |
| `ui/canvas` | 2 | 107 | W5 | B | |
| `io/watcher` | 2 | 92 | W5 | A | |
| `observability/src` | 1 | 77 | W5 | A | |
| `net/src` | 1 | 31 | W5 | B | |
| 各模块公开头 shim（`*/include/*`，每头 7 行） | 12 | 84 | — | — | 仅 `#include "abi/<mod>.h"`，生成物 |
| **合计** | **182** | **49,303** | | | |

---

## 附录 B · 任务卡模板（E1/E3 通用）

```markdown
# 任务：<编号> · <一句话目标>

## 上下文（只给这么多）
- 仓库：<cpp|rust> 树，commit <sha>
- 接口：<冻结的 C 头 / 生成的 abi>（不得修改）
- 允许修改的路径：<...>
- 禁止：改测试、加 #[allow]/#[ignore]、改 ABI/schema、联网

## 目标（行为规格，不提实现）
<3–8 条可观察行为>

## 完成定义
- 命令：`<build>` + `<test>` 全绿
- 不新增编译警告（`-Werror` / `clippy -D warnings`）
- 不留 TODO/FIXME

## 预算
- 时间盒：<N> 分钟；工具调用上限：<M>

## 交付
- 变更 diff + 一句话说明；不得修改隐藏测试
```

**隐藏测试要求**：≥8 条，覆盖正常/边界/错误/确定性；不得依赖实现细节；
评分时施加到两侧构建产物上。

---

## 附录 C · 确定性 checklist（评审用）

```
[ ] 模拟路径无 HashMap/HashSet 迭代
[ ] 无 rand::thread_rng / 系统时间 / 环境变量
[ ] 整数运算显式 wrapping_*（或证明不会溢出）
[ ] 浮点→整数先 clamp；NaN/±Inf 用例存在
[ ] 无 mul_add/FMA 依赖；关键公式有 golden bits 测试
[ ] 排序有全序键（或明确不稳定且结果与序无关）
[ ] 迭代按 id/句柄排序，不按指针/地址
[ ] 并行只用于装配期，且结果按索引收集（与串行逐字节一致）
[ ] 新增 unsafe：有 // SAFETY: 理由 + 覆盖测试（Miri/loom/对拍三选一）
[ ] 跨边界无 panic/unwind；入口 catch_unwind
[ ] 新增类型有 #[repr(C)] + size/offset 断言
```

---

## 附录 D · 参考资料

- wgpu 的 Web 平台说明（`wasm32-unknown-unknown` + WebGPU/WebGL2）：<https://wgpu.rs/doc/wgpu/documentation/platforms/web/index.html>
- Rust 浮点收缩默认值属于"继承默认"而非契约（需 golden 位测试钉住）：
  <https://github.com/NoeFontana/vernier/commit/49ede440d87a744682739e88b67ba13a4c9977ed>
- "Rust 对 LLM 生成代码更友好"的产业观点（**未经独立验证，仅作假设来源**）：
  <https://runmat.com/blog/rust-llm-training-distribution>
- 反方/存疑证据（LLM 的语言差异可能不显著）：
  <https://daily.dev/posts/the-programming-languages-ai-still-gets-surprisingly-wrong-lbxoqyzy8>
- 本仓相关：`docs/02`（R1–R8）、`docs/10`（L1–L3）、`docs/21`（生成）、`plans/05`（executor）、
  `plans/13`（physics/Rapier 决策门）、`docs/bugs/001`（内存生命周期样本）。
