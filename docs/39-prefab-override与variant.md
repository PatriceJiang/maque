# 39 · Prefab override 与 variant

> 上游：`12`（Scene = Node = Prefab）、`08`（资源持久化）、`32`（SceneInstance 行为单元）。
> 实现：`modules/runtime/src/scene/prefab.cpp`、`loader.cpp`；测试：`tests/prefab_override_e2e.sh`。

## 1. 结论

Prefab 仍是**纯数据模板**（`.prefab.json`，无脚本/无 VM）；行为单元请用 `.scn` + `SceneInstance`（`32`）。
本次把 `scn.PrefabInstance` 从“只能引用 source”扩展为完整的**局部覆盖 + 变体继承**能力，加载期合并：

```text
base prefab 实体 JSON
  → 逐层 variant_of 的 overrides（可选追加 entities）
  → 实例 scn.PrefabInstance.overrides（或实体级 source 简写的 overrides）
  → 合并后的实体树交给 load_entity 展开
```

每个实例独立解析/合并，互不共享可变状态；合并结果确定（按声明顺序叠加），不依赖哈希序。

## 2. 数据格式

### 2.1 基础 prefab（格式不变）

```json
{
  "name": "base_actor",
  "entities": [
    {
      "name": "Actor",
      "components": [
        { "type": "scn.Sprite", "radius": 5.0, "r": 0.2, "g": 0.4, "b": 0.6 }
      ],
      "children": [ /* ... */ ]
    }
  ]
}
```

### 2.2 变体 prefab（base + diff）

```json
{
  "name": "ball_1",
  "variant_of": "ball_base.prefab.json",
  "overrides": [
    { "node": "Visual", "component": "asset.PbrMaterial",
      "field": "base_color_texture", "value_json": "\"assets/tex/ball_1.png\"" }
  ]
}
```

- `variant_of`：相对**当前 prefab 文件所在目录**解析（以 `/` 开头或带协议的路径按 VFS 绝对路径处理）。
- `overrides`：在 base（及其自身 variant 链）之上叠加；可多层继承。
- `entities`（可选）：变体可以**追加**新的根实体（在 base 实体之后）；不支持删除/重排 base 实体。
- 变体继承链禁止循环（如 A→B→A），与嵌套 prefab 共用深度上限 64；循环/超深会报结构化诊断并跳过该实例。

### 2.3 实例覆盖

`scn.PrefabInstance` 字段：

| 字段 | 说明 |
|---|---|
| `source` | prefab 路径（相对场景目录；与原语义一致） |
| `detached` | `true` = 已 bake，重载时不再按 source 展开 |
| `overrides` | 实例级 `PrefabOverride[]` |

实体级 `source` 简写（平级展开、不套壳）同样支持 `overrides`：

```json
{ "source": "prefabs/base.prefab.json", "name_prefix": "inl_", "overrides": [ /* ... */ ] }
```

每条 `PrefabOverride`（schema：`world/scn.yaml` → `scn.PrefabOverride`）：

| 字段 | 说明 |
|---|---|
| `node` | prefab 内节点路径；空路径仅当 prefab 恰有一个根实体时合法 |
| `component` | 组件全名，如 `render.MeshRenderer` / `asset.PbrMaterial` / `scn.Sprite` |
| `field` | 组件字段路径，`.` 分隔（如 `base_color.r`、`local.position.x`、`material_overrides.0`） |
| `value_json` | **JSON 文本**：数字 `"0.5"`、字符串 `"\"tex.png\""`、bool `"true"`、对象 `"{\"r\":1}"` |

> `value_json` 采用 JSON 文本是因为 schema 反射没有任意值 union，同时要保证
> `.scn` 保存/重载与脚本/控制面读写是同一种可序列化表示。解析后会做注释字段类型校验，
> 类型不匹配（如给 float 字段写 `"\"red\""`）会被拒绝而不是静默无效。

## 3. 选择器与合并语义

### 3.1 节点路径

- 以 `/` 分段，从 prefab 的 `entities` 根列表开始，逐层进入 `children`（如 `Actor/Body`）。
- `name[n]` 选同名兄弟的第 n 个（0 起）；`#n` 选当前层第 n 个实体（不一定同名）。
- 空路径：唯一根实体的快捷写法；多根 prefab 使用空路径会报错。
- 只解析**当前 prefab 文档中声明的实体**；不会穿透嵌套 `PrefabInstance` 的展开结果
  （需要改嵌套内容时，改嵌套 prefab / 用它的 variant，或覆盖嵌套实例组件的 `overrides` 字段）。

### 3.2 字段路径

- `.` 分隔；中间段必须是已存在的对象字段或数组元素（数组段为数字下标）。
- 叶子字段必须存在于该组件的**反射 schema** 中；即使基础 prefab 没写该键（使用默认值）也允许写入。
- 合并采用**值替换**：把该路径上的 JSON 值整体替换为 `value_json` 的解析结果；
  要改嵌套的一个分量请直接写深路径（如 `local.position.x`），不做隐式深合并。

### 3.3 优先级与错误

优先级从低到高：`base` 默认值 → 最远祖先 variant → 近层 variant → 实例 `overrides`；
同一层的多条 override 按数组顺序依次应用（后者覆盖前者）。

单条 override 失败（节点不存在、组件类型未知/不在该实体、字段不存在、`value_json` 非法/类型不符）
**不会**让整个 prefab 展开失败：记录诊断并跳过该条，其余覆盖/base 值继续生效：

```text
runtime: prefab override ignored (<prefab source>): <原因> [node='...' component='...' field='...']
```

同时发出观测事件 `runtime / prefab_override_invalid`（level 2）。缺少 variant base、循环 variant、
prefab JSON 解析失败会跳过整个实例并记录对应诊断（循环为 `prefab_cycle`，level 3）。

## 4. 生命周期与序列化

- **加载期合并**：`Scene::instantiate` → `expand_prefab` → `build_prefab_instance_json` → 合并后的实体 JSON
  → 原有 `load_entity` 展开。override 是声明式加载数据，运行期改它不会自动重建实例（需重载场景）。
- **未 bake（`detached=false`）保存**：`Scene.save` 只写壳实体及其 `PrefabInstance`（含 `source` / `overrides`），
  **不写展开子树**（由 source + overrides 在重载时重建），因此重载不会重复实体。
  该实例节点下的 `children` 视为派生内容，不应手写作者子节点。
- **已 bake（`detached=true`）保存**：写壳实体 + 展开子树（字段值已固化，包括 override 结果），
  重载时不再展开。`Scene.expand_prefabs` 批量把实例标记为 detached（幂等；旧名 `Scene.bake` 为兼容别名）。
- 内联 `source` 简写没有壳/组件，加载时直接把展开结果并入父树；保存时按普通实体落盘（等同 bake）。
- 快照/回滚（`World.snapshot` / `World.restore`）编码的是当前展开后的节点树，不受本机制影响。

## 5. 非目标 / 当前边界

- 不做运行期实时重建、结构删除/重排、按覆盖新增或移除组件、改节点名/层级（variant 只能追加根实体）。
- 不以稳定 ID 定位节点（当前是路径选择器；字段路径类型校验防止拼写静默失效）。
- 不把行为/脚本引入 `.prefab.json`；需要行为与生命周期请用 `.scn` 的 `SceneInstance`（`32`）。
- 嵌套 prefab 的深层节点覆盖不在路径解析范围内（见 §3.1）。

## 6. 差分 prefab 的用法（后续）

“base prefab + diff 变体”适合把同构对象的少量差异（贴图、颜色、材质参数、数值）收敛为模板：

```json
{
  "name": "ball_8",
  "variant_of": "ball_base.prefab.json",
  "overrides": [
    { "node": "Visual", "component": "asset.PbrMaterial",
      "field": "base_color_texture", "value_json": "\"assets/tex/ball_8.png\"" }
  ]
}
```

是否把某个游戏对象改成 variant 需单独评估（静态装载收益 vs 生成器/运行期动态创建路径的复杂度）；
通用引擎能力不依赖具体游戏采用。

## 7. 验证

- `tests/prefab_override_e2e.sh`（夹具 `tests/data/prefab_override/`）：
  实例 override（路径/空路径/重名 `[n]`/嵌套字段/字符串/类型校验）、variant 链与追加实体、
  内联 `source` 简写、诊断（6 类非法 override、循环 variant、缺失 base）、
  未 bake 保存只写实例并重载同构、bake 保存固化嵌套字段且重载不重复展开、两次保存逐字节一致。
- 既有 `prefab_e2e` / `nested_prefab_e2e` / `inline_prefab_e2e` 保持通过。
