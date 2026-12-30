# 41 · 多材质 submesh 与批量网格上传

> 上游：[13 渲染（WebGPU）](13-渲染（WebGPU）.md)、[20 运行时与资源模型](20-运行时与资源模型.md)、
> [31 glTF 模型迁移](31-gltf-model-migration.md)、[40 运行时模型 DSL](40-运行时模型DSL.md)。
> 实现：`modules/runtime/src/render/mesh_batch.{h,cpp}`、`render/mesh_upload.{h,cpp}`、
> `api/mesh.cpp`、`render/extract3d.cpp`、`modules/render/gfx/src/gfx_{resources,render_3d}.cpp`；
> schema：`schema/runtime/host.yaml`、`schema/render/renderer.yaml`（已重新生成到 `generated/`）。
> 样例/回归：`scenes/submesh_materials/`、`tests/submesh_materials_e2e.sh`、
> `ctest -R '^(mesh_upload|gfx|submesh_materials_e2e|procedural_mesh_e2e)$'`。

## 1. 目标与边界

此前一个 3D 网格只能整网格使用**一个**材质：

- `asset.Mesh.submeshes`（`first_index/index_count/material_slot`）与
  `render.MeshRenderer.material_overrides` 存在于 schema，但运行时提取和 gfx 都没有消费；
- `host.mesh_upload(vertices, indices)` 一次只接收一组顶点/索引，材质只能挂在节点的
  `asset.PbrMaterial` 组件上；
- 多材质对象只能拆成多个网格/实体，每个 (mesh, material) 一个 draw。

本切片打通 **“一个网格 → 多个 submesh → 各自不同 PBR 材质”** 与 **“一次上传多个网格和多个材质”**：

| 层 | 新增能力 |
|----|----------|
| gfx（renderer v4 追加） | `mesh_gpu.submeshes[]`；`draw3d.submesh_first/submesh_count` 选择绘制范围；表尾能力探测 `supports_submesh_materials` |
| runtime 上传 | `host.mesh_upload_batch(vertices, indices, spec)`：一次上传 N 个网格 + M 个 PBR 材质，每个 submesh 绑定材质或回退节点材质 |
| runtime 提取 | 带 submesh 的 `runtime://` 网格按 submesh 拆成多条 `draw3d`，每条 `submesh_count=1`、各自的材料 |
| 测试 | 纯校验单测 + gfx 单测 + 独立 e2e（多材质颜色区域/多网格/失败原子性/重载/确定性） |

**不做**：不改变 `asset.Mesh.submeshes` / `MeshRenderer.material_overrides` 的资产序列化与
`.mesh.json`/glTF 导入管线；不改 MQM `(group, material)` 桶编译策略（其底层仍用单网格上传，
行为保持不变）；首版批量上传只支持布局 0（48B 静态三角网格），不支持蒙皮/morph/LOD 二级几何。
glTF 直读本来就按 primitive 拆网格/材质，仍是独立路径。

## 2. 数据模型与 ABI 语义

### 2.1 网格：`mesh_gpu.submeshes`

`schema/render/renderer.yaml` 在 `mesh_gpu` 尾部追加（旧调用方零初始化 = `submesh_count == 0`）：

```c
typedef struct mq_renderer_submesh {
    uint32_t first_index;    /* 索引起点（相对本网格 indices） */
    uint32_t index_count;    /* 索引数量（三角列表：3 的倍数） */
    uint32_t material_slot;  /* 调用方材质槽；gfx 不解释 */
} mq_renderer_submesh;

typedef struct mq_renderer_mesh_gpu {
    /* ...既有字段... */
    const mq_renderer_submesh* submeshes;
    uint32_t submesh_count;
} mq_renderer_mesh_gpu;
```

gfx `create_mesh` 校验：`submesh_count > 0` 时指针非空、数量 ≤ 256；每项
`index_count > 0`、`first_index`/`index_count` 都是 3 的倍数、范围落在 `index_count` 内；
按 `first_index` 升序且互不重叠。非法输入返回非 0，且不创建 GPU 缓冲。

### 2.2 绘制：`draw3d.submesh_first/submesh_count`

这两个字段是 v4 一直保留的字段，现在赋予明确语义：

| `submesh_count` | 行为 |
|-----------------|------|
| `0`（旧调用方/旧场景） | 整网格：`DrawIndexed(index_count, 1, 0, 0, 0)`，与旧实现逐字节一致 |
| `> 0` | 只绘制 `mesh_gpu.submeshes[submesh_first .. +submesh_count)`；每个范围单独 `DrawIndexed(index_count, 1, first_index, 0, 0)` |

一个 `draw3d` 仍只有一个 `material`（`frame3d.materials` 下标）。不同 submesh 使用不同材质时，
由调用方按 submesh 发多条 draw（见 §2.3）。wireframe 模式使用预展开的 `wire_ibo`：
范围 `[first, count)` 映射到 wire 索引 `[first*2, count*2)`；transmission 玻璃的两遍绘制
（背面→正面）也在同一范围上执行。阴影 pass 同样按范围绘制，材质仍用该 draw 的材质
（因此不同 submesh 的 alpha mask/cast_shadow 可分别生效）。若 draw 提供了不同的
`draw3d_ext.shadow_mesh`（LOD 阴影低模），gfx 优先用与主网格一致的 submesh 范围，
不匹配时回退为整张 shadow mesh，不会越界。

主 pass 的剔除/透明分类仍按 draw 的整网格 bounds 和该 draw 的材质进行；调用方按 submesh
拆 draw 后，剔除统计（`render3d_stat("total"/"rendered")` 等）以 draw 条数为准。

### 2.3 运行时提取：一个 submesh 一条 draw

runtime `extract_3d` 遇到 `mesh_path == "runtime://<handle>"` 且该上传网格带 submeshes 时：

1. 仍为节点构建一次 `asset.PbrMaterial` 对应的 `mq_renderer_pbr_material`（作为回退材质，
   也保持旧节点材质编辑行为）；
2. 对每个 submesh `i` 发一条 `draw3d`：`mesh` 相同、`model/flags/layer/ext` 复制自该节点，
   `submesh_first = i`、`submesh_count = 1`；
3. 材质选择：submesh 的 `material == -1` → 节点 `asset.PbrMaterial`（缺省灰/节点上改过的值）；
   否则使用上传时预构建的材质。**同一个本地材质**被多个 submesh 引用时复用同一个
   `frame3d.materials` 下标（不会重复塞入材质表）；
4. `out_mats` 先 `push_back` 再记录下标，绘制的材质索引不持有临时指针。

没有 submeshes 的旧 `mesh_upload` 网格、glTF 直读、`.mesh.json`、程序化图元、MQM 模型
保持原有单 draw 路径；LOD 次级网格（`secondary_mesh_id`）只在旧单 draw 分支提交。

### 2.4 ABI 兼容

- renderer 保持 **v4**，只在 `mesh_gpu` / vtable 表尾追加，不改 `draw3d`/`pbr_material` 等数组元素布局，
  不升 v5；`resources/generated` 已同步。
- vtable 表尾追加 `int32_t supports_submesh_materials(void* self)`：
  gfx 与 null 渲染器返回 `1`；旧插件无此方法（`MQ_RENDERER_HAS` 为假）。
- runtime 仅在**本次上传需要 submesh**时探测该能力；不支持则拒绝批量上传（返回 `-1`），
  不会把带 submesh 的网格交给旧 gfx 画成全网格重复覆盖。纯多网格（无 submesh）的批量上传
  不依赖该能力。
- 旧 `host.mesh_upload` 的签名、返回格式、日志与渲染结果不变；`sidecar` 字节级旧测试保持通过。

## 3. 脚本 API：`host.mesh_upload_batch`

声明在 `schema/runtime/host.yaml`，JS/Lua/C++ 绑定由 codegen 生成：

```ts
declare function mesh_upload_batch(
  vertices: Uint8Array | ArrayBuffer | string,
  indices: Uint8Array | ArrayBuffer | string,
  spec: Uint8Array | ArrayBuffer | string): Uint8Array;
```

- `vertices`：所有网格拼接后的顶点字节，顶点仍为 **48B = 12×f32**：
  `pos.xyz | normal.xyz | tangent.xyzw | uv.xy`（布局 0，与 `mesh_upload`/程序化图元一致）。
- `indices`：所有网格拼接后的 `uint32_t` 三角索引（3 的倍数）。
- `spec`：UTF-8 JSON（JS 可直接传字符串；也可传 `Uint8Array`）。
- **返回**：
  - 成功：`4 × mesh_count` 字节的**小端 int32 句柄数组**，顺序与 `spec.meshes` 一致；
    每个句柄用 `"runtime://<句柄>"` 赋给 `render.MeshRenderer.mesh_path` 即可渲染。
  - 失败：单个 4 字节 int32 `-1`（与旧 `mesh_upload` 失败格式一致）。
  - **原子性**：校验失败不创建任何 GPU 网格；GPU 创建中途失败会回收本批已建网格；
    失败不推进句柄计数器、不占用句柄/字节预算、不登记任何 `uploaded_meshes`。

### 3.1 `spec` 结构

```json
{
  "materials": [
    {
      "name": "red_basic",
      "base_color": [1.0, 0.05, 0.05, 1.0],
      "metallic": 0.0,
      "roughness": 0.5,
      "shading_model": "basic"
    },
    {
      "name": "green_pbr",
      "base_color": [0.05, 0.8, 0.1, 1.0],
      "metallic": 0.2,
      "roughness": 0.35,
      "double_sided": true
    }
  ],
  "meshes": [
    {
      "name": "panels",
      "vertex_first": 0,
      "vertex_count": 12,
      "index_first": 0,
      "index_count": 18,
      "submeshes": [
        { "first_index": 0,  "index_count": 6, "material": 0 },
        { "first_index": 6,  "index_count": 6, "material": 1 },
        { "first_index": 12, "index_count": 6, "material": -1 }
      ]
    },
    {
      "name": "capsule",
      "vertex_first": 12,
      "vertex_count": 24,
      "index_first": 18,
      "index_count": 36,
      "material": 1
    }
  ]
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `materials` | array，可省略 | 0..256 个 PBR 材质定义；下标即 `submeshes[].material` 的引用值 |
| `materials[].name` | string | 诊断名，缺省 `""` |
| `meshes` | array，必填 | 1..256 个网格；每个网格成功时占 1 个运行期句柄 |
| `meshes[].name` | string | 诊断名，缺省 `""` |
| `meshes[].vertex_first` / `vertex_count` | uint | 本网格在 `vertices` 中的**顶点下标/数量**（不是字节偏移）；`vertex_count ≥ 3` |
| `meshes[].index_first` / `index_count` | uint | 本网格在 `indices` 中的**索引下标/数量**；`index_count ≥ 3` 且为 3 的倍数 |
| `meshes[].submeshes` | array，可省略 | 本网格的材质槽划分；缺省 = 无内嵌材质（整网格用节点 `asset.PbrMaterial`，旧单 draw 语义） |
| `meshes[].submeshes[].first_index` / `index_count` | uint | 相对**本网格**索引切片的范围；须为 3 的倍数、按顺序连续覆盖整个 `index_count`（首项从 0 开始，末项恰好到头） |
| `meshes[].submeshes[].material` | int | `-1` = 回退节点 `asset.PbrMaterial`；`0..materials.size-1` = 使用上传材质 |
| `meshes[].material` | int，可省略 | 便捷写法：给出 ≥0 的材质下标时等价于一个覆盖全网格的 submesh；不可与 `submeshes` 同时出现 |

- 每个网格切片独立做原有 `mesh_upload` 校验：48B 对齐、≥3 顶点、≤2M 顶点；索引 4B 对齐、
  3 的倍数、≥3、≤6M、每项 `< 本网格 vertex_count`；顶点 12 个 float 有限且 `|v| ≤ 1e6`。
- 各网格的顶点/索引切片可相邻或留空隙，但都必须在传入缓冲范围内；拼接缓冲的额外未用字节不参与上传、
  不计入预算。
- 每个 mesh 的 `submesh_count` 上限 256；整批沿用每场景 **1024 个运行时网格句柄**、**512 MiB**
  上传总量预算（字节 = 被引用顶点切片 + 索引切片，与旧 `mesh_upload` 同口径）。
- 成功日志：

```text
runtime: mesh_upload_batch handles=[1,2] meshes=2 materials=2 submeshes=4 verts=36 tris=18 bytes=...
```

- 失败日志：

```text
runtime: mesh_upload_batch 校验失败：<原因>    # JSON/字段/范围/覆盖/材质/几何校验失败
runtime: mesh_upload_batch 失败：<原因>        # 渲染器未就绪/能力缺失/句柄或预算超限/GPU 创建失败
```

### 3.2 材质字段

`materials[]` 的字段对应 `asset.PbrMaterial`（见 `schema/asset.yaml`）；全部可省略。颜色是**线性**
RGBA（与 `asset.PbrMaterial.base_color` 一致，不是 sRGB；若从设计稿 sRGB 十六进制取色请先转线性）。

| 字段 | 默认 | 说明 |
|------|------|------|
| `name` | `""` | 诊断名 |
| `base_color` | `[1,1,1,1]` | 线性 RGBA |
| `metallic` / `roughness` | `0.0` / `0.5` | 0..1；roughness 建议 ≥0.02 |
| `emissive` / `emissive_intensity` | `[0,0,0]` / `1.0` | 线性自发光 + 强度 |
| `alpha_mode` | `"opaque"` | `"opaque"` / `"mask"` / `"blend"` 或 0/1/2 |
| `alpha_cutoff` | `0.5` | mask 阈值 |
| `double_sided` | `false` | true → `side="double"`；false 且未给 `side` → `"front"` |
| `side` | 按上项 | `"front"` / `"back"` / `"double"` 或 0/1/2（显式给出时覆盖 `double_sided`） |
| `shading_model` | `"standard"` | `"standard"` / `"physical"` / `"basic"` / `"lambert"` / `"phong"` / `"toon"` / `"normal"` / `"matcap"` / `"depth"` / `"shadow"` 或 0..9 |
| `opacity` | `1.0` | 不透明度乘子 |
| `clearcoat` / `clearcoat_roughness` | `0.0` / `0.03` | 清漆层 |
| `transmission` / `ior` | `0.0` / `1.5` | 透射近似 / 折射率 |
| `env_intensity` | `1.0` | 环境反射强度 |
| `normal_scale` / `occlusion_strength` | `1.0` / `1.0` | 法线/遮蔽强度 |
| `specular` / `specular_intensity` / `shininess` | `[1,1,1]` / `1.0` / `30.0` | Phong/Physical 高光参数 |
| `uv_scale` / `uv_offset` | `[1,1]` / `[0,0]` | 基础贴图 UV 变换 |
| `normal_uv_scale` / `normal_uv_offset` | `[1,1]` / `[0,0]` | 法线贴图单独 UV 变换 |
| `flat_shading` | `false` | 平直着色标记 |
| `base_color_texture` | `""` | sRGB 贴图（VFS 路径） |
| `metallic_roughness_texture` / `normal_texture` / `occlusion_texture` | `""` | 线性数据贴图（mip 链） |
| `emissive_texture` | `""` | sRGB 贴图 |

- 贴图路径按 **VFS 路径**直接解析（相对场景目录，与节点 `asset.PbrMaterial` 的路径一致）；
  `builtin:/...` 同样可用。缺图打印告警并按无贴图继续（不使整个批次失败）。
- 不支持的扩展材质槽（`textures2..7`）在批量上传材质中保持 `-1`（不启用 matcap/toon/KHR 扩展贴图）；
  需要这些扩展的资产请继续用 glTF 直读或节点 `asset.PbrMaterial`。
- 枚举字符串用小写；未知字段忽略；非法枚举值、非有限数、越界材质下标会在校验阶段拒绝。
- 上传材质是**预构建的只读 `mq_renderer_pbr_material`**：可在上传时解析/缓存贴图，渲染期零转换；
  当前没有脚本 API 修改上传材质（想逐实例改材质，用 `material:-1` 回退节点 `asset.PbrMaterial`，
  或调整后重新上传）。材质对象不单独返回句柄，随所属网格在切场景/重载时释放（贴图仍由
  `tex_cache` 统一销毁）。

## 4. 用法示例

```js
/* 3 个并排面片 = 一个 mesh 的 3 个 submesh；另一个 mesh 用同一个材质定义。 */
function on_start() {
  const verts = new Float32Array(buildVertices());   // 48B/顶点
  const idx = new Uint32Array(buildIndices());
  const spec = {
    materials: [
      { name: 'red',   base_color: [1.0, 0.05, 0.05, 1.0], shading_model: 'basic' },
      { name: 'green', base_color: [0.05, 0.9, 0.1, 1.0],  shading_model: 'basic' },
      { name: 'blue',  base_color: [0.05, 0.1, 1.0, 1.0],  shading_model: 'basic' },
    ],
    meshes: [
      { name: 'panels', vertex_first: 0, vertex_count: 12, index_first: 0, index_count: 18,
        submeshes: [
          { first_index: 0,  index_count: 6, material: 0 },
          { first_index: 6,  index_count: 6, material: 1 },
          { first_index: 12, index_count: 6, material: 2 },
        ] },
      { name: 'prop', vertex_first: 12, vertex_count: 12, index_first: 18, index_count: 6,
        material: 2 },
    ],
  };
  const raw = mesh_upload_batch(new Uint8Array(verts.buffer), new Uint8Array(idx.buffer),
                                JSON.stringify(spec));
  if (!(raw instanceof Uint8Array) || raw.byteLength !== 8) {
    log('mesh_upload_batch failed');
    return;
  }
  const handles = [new DataView(raw.buffer, raw.byteOffset, raw.byteLength).getInt32(0, true),
                   new DataView(raw.buffer, raw.byteOffset, raw.byteLength).getInt32(4, true)];
  if (handles[0] < 1 || handles[1] < 1) { log('batch rejected'); return; }
  node_set_string(entity_find('panels'), 'render.MeshRenderer', 'mesh_path', 'runtime://' + handles[0]);
  node_set_string(entity_find('prop'),   'render.MeshRenderer', 'mesh_path', 'runtime://' + handles[1]);
}
```

完整可运行样例见 `scenes/submesh_materials/`，e2e 回归见 `tests/submesh_materials_e2e.sh`。

## 5. 渲染行为与限制

- **材质独立**：同一网格的三个面可以分别是 Basic 红 / PBR 绿 / 节点回退色；每个 submesh 独立走
  gfx 的材质管线（着色模型、alpha 模式、side、贴图、transmission 两遍等均按各自材质）。
- **阴影/CSM**：每个 submesh draw 按各自材质与 `cast_shadow` 状态投/不投影；bounds 用整网格 AABB
  （submesh 不单独算 AABB，属于保守剔除）。`shadow_mesh` 低模路径与 submesh 网格组合见 §2.2。
- **剔除/遮挡/LOD**：按 draw 计；一个三 submesh 对象会占 3 条 draw（剔除统计/Draw 数量相应增加），
  但只有一个 mesh 缓冲区、一个节点、一个拾取 OBB（整网格 bounds）。这是“减少实体/mesh 数量、
  接受按材质拆 draw”的折中；若需要逐 submesh AABB 剔除或遮挡，后续可在 `mesh_gpu` 加 submesh bounds。
- **拾取**：命中仍返回节点实体，OBB = 整网格 bounds；不返回 submesh/材质信息。
- **蒙皮/morph/实例化**：批量上传仅 48B 静态布局；蒙皮/morph 仍走 glTF / `.mesh.json` 既有路径。
  同一上传网格可被多个节点 `runtime://` 复用（共享 GPU buffer；节点材质回退可各不相同）。
- **LOD 二级 draw**：批量上传网格不支持 `LodGroup` 二级（无 LOD 数据）；若有 LOD 组件，走旧单 mesh 分支。
- **不改变**：`host.mesh_upload`、`.mesh.json` 的 `submeshes`/`material_overrides` 语义（仍未接入；
  多材质静态资产继续由 glTF 直读的多 primitive 或多实体承担）。

## 6. 测试与诊断

```bash
ctest --test-dir build -R '^(mesh_upload|gfx|submesh_materials_e2e|procedural_mesh_e2e)$' --output-on-failure
```

- `mesh_upload`：纯 CPU 校验单测（原有单网格 + 批量 JSON 解析、切片范围、submesh 覆盖/材质引用、
  材质字段/枚举、限额、失败原子性相关边界）。
- `gfx`：`create_mesh` 的 submesh 表校验（合法/空指针/越界/非三角/重叠）。
- `submesh_materials_e2e`：960×540 截图结构（同网格红/绿/蓝区域、第二网格颜色、节点回退色）、
  非法批次返回 -1 且不占句柄、句柄解码、重复渲染一致、场景重载/拾取（如启用）。
- `procedural_mesh_e2e` / `runtime_model_e2e` / `road_scene_e2e`：旧单网格上传、MQM、道路场景回归。

诊断：`MAQUE_RENDER3D_INFO=1` 的 `runtime: mesh renderer node=...` / gfx 剔除日志仍可定位 draw；
`render3d_stat("total"/"rendered")` 会反映按 submesh 拆分后的 draw 数。上传日志见 §3.1。

## 7. 后续可扩展

- `mesh_gpu` 加逐 submesh AABB，让剔除/遮挡按范围而非整网格；
- 批量上传材质可编辑（返回材质句柄或按句柄设置参数），以及 matcap/toon/KHR 扩展槽；
- `.mesh.json`/`asset.Mesh.submeshes` 与 `MeshRenderer.material_overrides` 接入同一 submesh 绘制路径；
- MQM 将同组多材质桶编译成一个多 submesh 网格（当前保持按桶单网格，先保证不回归）。
