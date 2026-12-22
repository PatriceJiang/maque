# 017 · 系统性审计发现的内存泄漏、越界、UAF、安全绕过与热路径性能缺陷

- **类型**：内存 / 崩溃 / 安全 / 性能 / 正确性
- **状态**：fixed
- **影响面**：反射/持久化、世界快照、脚本绑定与沙箱、VFS/Storage/控制面、3D/PBR 渲染、2D/3D 物理、文本排版、导航与平台输入

## 症状与根因汇总

1. **反射组件析构内存泄漏（`destroy_blob`）**：`mq_type_desc` 缺少析构器回调，`destroy_blob` 对 `std::vector` 仅调用 `clear()` 随后丢弃原始字节缓冲，每次组件/场景销毁确定性泄漏动态数组堆内存；且未递归析构嵌套 struct。
2. **持久化与快照截断/丢失/越界**：
   - `MQ_TK_ARRAY_FIXED` 标量数组（`Mat3`/`Mat4`/`char[N]`）缺少 `elem_kind` → `kind_width(MQ_TK_ARRAY_FIXED)==0`，二进制与 JSON 静默全丢/归零；
   - `Scene::encode` 硬编码 `blob.size() + 64`，含长字符串/数组组件编码溢出返回 `0` 并在回滚时静默清零；
   - `persist_binary.cpp` `pos + n > size` 可加法溢出回绕，动态数组缺剩余字节上限校验（4B 畸形输入 OOM 放大）；
   - `world_state.cpp` 2D 粒子快照边界检查少算 4 字节（40B 检查 / 44B 读取）触发堆越界读；`systems/anim.cpp` `load_clip` 按 `sizeof(AnimationClip)` 读 VFS 文本缓冲触发堆越界读；
   - `Scene::checksum` 漏判 `I32`/`U32` 高 3 字节并跳过嵌套 `struct`/`enum`；`restore_instances` `parent > 0` 丢失根实例 `0` 的全部子实例。
3. **回调重入 UAF 与场景热重载蒸发**：`node_emit_number` / `step_tweens` / `step_schedules` 边遍历 `std::vector` 边调脚本回调存在重入 UAF；`reload_scene` 把嵌套 `SceneInstance` 实体装配进即将销毁的旧 `Scene`；`text_font_for` 失败缓存永不命中每帧读盘并无限增长 `fonts`；`teardown` 漏释放自定义字体。
4. **安全边界缺口**：
   - 控制面只读会话可经 `Control.mcp` 内层 `tools/call` 或 `params` 内伪造 `"method"` 绕过；
   - VFS `file://` 跳过安全检查、Windows 盘符覆盖挂载根、libcurl 未限 `http,https` 协议与响应体上限、ZIP 中央目录 `name_len` 越界读；
   - JS 生成绑定忽略 `argc` 导致缺参空指针/越界读；Lua 允许加载未校验二进制字节码（`"bt"`）；JS/Lua 缺内存/指令预算；远程场景可调用 `env()`/`camera_capture()`/跨源共享 Storage。
5. **渲染 / 物理 / 文本 / 导航热路径与正确性缺陷**：
   - PBR `flags2` 以 `float32` 传递 28-bit 掩码截断低位；`diffuse_transmission` 背光死代码；`transmission` 双次 tonemap+sRGB；蒙皮法线漏乘 `dr.model`；Cubemap PMREM 负面 UV 180° 翻转；glTF 旋转缺 SLERP 与共享材质污染；`gfx.cpp` 粒子 `partBgs` 返回 null、RT 重建无版本号、多视图 `camBuf`/MSAA 覆盖；
   - 3D 物理欧拉角三套约定冲突 + `physics3d_components_sync` 为死代码导致幽灵刚体；2D `ConstantForce::Impulse` 错调 `apply_force`；
   - 文本排版每帧重复 HarfBuzz shaping 2~19 次且无缓存、字形线性查找 `O(G)`；`nav` 长路径扩容丢返回值且容量参数错 2 倍、对角墙穿墙平滑。

## 修复

- `parser.js` + `reflect`/`persist`/`persist_binary`：补齐 `mq_type_desc::destroy`、`mq_field_desc::elem_kind`、标量定长/动态数组与 `string[]` 编解码、`mq_persist_encode` 测量模式、防溢出边界检查与 JSON 递归深度/转义/`strtod` 保护；
- 控制面/VFS/Storage/脚本：DOM 解析后统一只读门控、VFS/ZIP/libcurl/Storage 沙箱收口、JS 绑定全量 `argc` 检查 + QuickJS/Lua 内存与死循环预算 + Lua `"t"` 源码模式 + 64KB 返回缓冲；
- Runtime/渲染/物理/玩法：修复全部生命周期/UAF/Shader/PMREM/glTF/`gfx` 缓存/多视图/Early-Z/欧拉角/物理同步/文本排版缓存/音频 2D 声像/导航/平台队列与 CI CPU 测试门禁。

## 回归与证据

- 新增与扩展单测：`reflect`、`persist`、`snapshot`、`control`、`vfs`、`storage`、`script`、`lua`、`math`、`nav`、`input`；
- 本地 Debug+ASan（`build-win` + `build-3d-asan`）全量构建与 CTest 回归验证通过；GitHub Actions Linux/Windows CI 已接入纯 CPU `ctest` 门禁。
