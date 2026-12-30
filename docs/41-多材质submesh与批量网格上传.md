# 41 · 多材质 submesh 与批量网格上传

> 上游：[13 渲染（WebGPU）](13-渲染（WebGPU）.md)、[20 运行时与资源模型](20-运行时与资源模型.md)、
> [31 glTF 模型迁移](31-gltf-model-migration.md)、[40 运行时模型 DSL](40-运行时模型DSL.md)。
> 实现：`modules/runtime/src/render/mesh_batch.{h,cpp}`、`render/mesh_upload.{h,cpp}`、
> `api/mesh.cpp`、`render/extract3d.cpp`、`render/lod.cpp`、
> `modules/render/gfx/src/gfx_{resources,render_3d}.cpp`、`modules/script/src/{js,lua}_backend.cpp`
> （尾部可选 bytes 绑定）；
> schema：`schema/runtime/host.yaml`、`schema/render/renderer.yaml`（已重新生成到 `generated/`）。
> 样例/回归：`scenes/submesh_materials/`、`scenes/submesh_advanced/`（蒙皮/morph/LOD 低模）、
> `tests/submesh_materials_e2e.sh`、`tests/submesh_advanced_e2e.sh`、
> `ctest -R '^(mesh_upload|gfx|submesh_materials_e2e|submesh_advanced_e2e|procedural_mesh_e2e)$'`。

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
| runtime 上传 | `host.mesh_upload_batch(vertices, indices, spec, morphs?)`：一次上传 N 个网格 + M 个 PBR 材质，每个 submesh 绑定材质或回退节点材质；统一 `vertex_layout` 0..3（含蒙皮）、可选 morph、运行时 LOD level |
| runtime 提取 | 带 submesh 的 `runtime://` 网格按 submesh 拆成多条 `draw3d`，每条 `submesh_count=1`、各自的材料 |
| 测试 | 纯校验单测 + gfx 单测 + 独立 e2e（多材质颜色区域/多网格/蒙皮/morph/LOD 低模/失败原子性/重载/确定性） |

**不做**：不改变 `asset.Mesh.submeshes` / `MeshRenderer.material_overrides` 的资产序列化与
`.mesh.json`/glTF 导入管线；不改 MQM `(group, material)` 桶编译策略（其底层仍用单网格上传，
行为保持不变）；glTF 直读本来就按 primitive 拆网格/材质，仍是独立路径。

**本轮已补齐**：批量上传支持统一 `vertex_layout` 0..3（48/56/72/80B，布局 2/3 = 蒙皮 joints/weights）、
可选 morph 增量缓冲 + 默认权重 + `mesh_morph_set` 实体级权重、以及 `render.LodGroup` 的运行时上传
LOD 主/次/阴影低模（含 submesh 材质、蒙皮、morph 的逐来源提交）。批量材质仍为只读；`.mesh.json` /
glTF 的静态 `asset.Mesh.submeshes` 仍未接入，MQM 仍未合并材质桶。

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
（因此不同 submesh 的 alpha mask / 材质参数可分别生效；`cast_shadow` 仍是节点级字段，对同一节点的
所有 submesh 一致）。若 draw 提供了不同的
`draw3d_ext.shadow_mesh`（LOD 阴影低模），gfx 优先按同样的 submesh 下标在 shadow 低模
自己的 submesh 表中取范围；低模没有兼容表时，整张低模在该级联按 `(shadow mesh, model)` 只绘制
一次（同一节点的多个材质不重复投射、不同节点/变换各投一次）。**兼容表要求主网格与低模的
submesh 表数量相同**（同数量才按相同下标映射；不同数量/无表按整张低模去重）。主网格选中的
范围非法时主/阴影都跳过，不会越界。

主 pass 的剔除/透明分类仍按 draw 的整网格 bounds 和该 draw 的材质进行；调用方按 submesh
拆 draw 后，剔除统计（`render3d_stat("total"/"rendered")` 等）以 draw 条数为准。

### 2.3 运行时提取：一个 submesh 一条 draw，LOD 各来源统一处理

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
保持原有单 draw 路径。

提取期先建立 `GPU mesh id → UploadedMesh` 反向索引，再为每个节点解析主网格 / 次级 LOD / 阴影低模
三个来源（`gfx id + UploadedMesh* + path + vertex_layout`）：

- **LOD**：`render.LodGroup.levels[].mesh_path` 可以直接写 `"runtime://<句柄>"`（上传顺序确定时可在
  `.scn` 中预先写好）。主/次 LOD 若为上传网格，按各自 submesh 表/本地材质出 draw（`dext.lod_fade`
  各自设置，次级 `cull_flags|4` 不重复投阴影）；`shadow_lod_bias` 选中的阴影低模经
  `dext.shadow_mesh` 交给 gfx。非上传的 `.mesh.json` LOD 也走同一来源解析（蒙皮/morph 顺带可用）。
  `runtime://` LOD level 未上传/失效时该 level 不可用（不回退内建 cube）。
- **蒙皮**：上传网格按 `UploadedMesh.vertex_layout`（2/3）判定，`MeshRenderer.skin_path` 仍指向
  `.skel.json`（`joint_names` 匹配场景实体名），palette = 关节世界矩阵 × inverse_bind；蒙皮来源的
  `dr.model` 为 identity。关节下标超出骨架（`UploadedMesh.max_joint >= joints`）、骨架/关节实体缺失时，
  上传网格使用覆盖 `max_joint` 的单位调色板兜底（绑定姿态、不越界读 storage），并告警一次。
- **morph**：带 `morph` 的上传网格在提交后建立 `morph_meshes["runtime://<handle>"]`；GPU 路径把
  `frame3d.morph_weights` 填为该实体覆盖权重（`uploaded_morph_weights`）或 `default_weights`，CPU 回退
  （`MAQUE_MORPH_GPU=0`/渲染器不支持）用 `MorphMesh` + `update_mesh`。次级 LOD 用各自网格的
  morph 默认/覆盖权重；`MAQUE_MORPH=0` 时上传 morph 不参与（基础网格）。`MAQUE_SKIN=0` 时上传
  蒙皮用单位调色板（bind pose）。

### 2.4 ABI 兼容

- renderer 保持 **v4**，只在 `mesh_gpu` / vtable 表尾追加，不改 `draw3d`/`pbr_material` 等数组元素布局，
  不升 v5；`modules/core/data/generated/` 已同步。
- vtable 表尾追加 `int32_t supports_submesh_materials(void* self)`：
  gfx 与 null 渲染器返回 `1`；旧插件无此方法（`MQ_RENDERER_HAS` 为假）。
- runtime 仅在**本次上传需要 submesh**时探测该能力；不支持则拒绝批量上传（返回 `-1`），
  不会把带 submesh 的网格交给旧 gfx 画成全网格重复覆盖。纯多网格（无 submesh）的批量上传
  不依赖该能力。
- `mq_renderer_mesh_gpu` 没有 `struct_size`，与既有的 `morph` 尾部追加同模式：**新 gfx 插件要求
  runtime 用同一份新头文件构建**（旧 host 二进制 + 新 gfx 会越界读末尾字段）；反向（新 runtime +
  旧 gfx）下需要 submesh 的批次由能力探测安全拒绝（纯多网格、无 submesh 的批次仍可用）。
  `host.mesh_upload_batch` 插入 `api_list` 中段会改变后续脚本 API
  位置，旧 guest 由 `MQ_SCRIPT_API_HASH` 明确拒绝，需重新生成/编译。
- 旧 `host.mesh_upload` 的签名、返回格式、日志与渲染结果不变；既有单网格上传测试保持通过。

## 3. 脚本 API：`host.mesh_upload_batch`

声明在 `schema/runtime/host.yaml`，JS/Lua/C++ 绑定由 codegen 生成：

```ts
declare function mesh_upload_batch(
  vertices: Uint8Array | ArrayBuffer | string,
  indices: Uint8Array | ArrayBuffer | string,
  spec: Uint8Array | ArrayBuffer | string,
  morphs?: Uint8Array | ArrayBuffer | string): Uint8Array;   // 第 4 参可省略（旧 3 参调用）
declare function mesh_morph_set(entity: number,
  weights: Uint8Array | ArrayBuffer | string): Uint8Array;
```

- `vertices`：所有网格拼接后的顶点字节，统一由 `spec.vertex_layout` 指定行布局（0..3）：
  - `0`（缺省）：**48B = 12×f32**，`pos.xyz | normal.xyz | tangent.xyzw | uv.xy`；
  - `1`：**56B**，`pos3 | normal3 | color4 | uv0 2 | uv1 2`（glTF COLOR_0/TEXCOORD_1）；
  - `2`：**72B** = 布局 0 + `joints u16×4 | weights f32×4`（蒙皮）；
  - `3`：**80B** = 布局 1 + `joints u16×4 | weights f32×4`（蒙皮 + 颜色/双 UV）。
- `indices`：所有网格拼接后的 `uint32_t` 三角索引（3 的倍数）。
- `spec`：UTF-8 JSON（JS 可直接传字符串；也可传 `Uint8Array`）。
- `morphs`（第 4 参，可省略）：所有带 `morph` 的网格的增量数据拼接缓冲。每个 target 每顶点
  **32B**：`[pos.xyz, pad, normal.xyz, pad]`（8×f32，target 主序：`(t * vertex_count + v) * 32`）；
  `spec.meshes[].morph.byte_first` 指向本网格起始字节。该参数在 schema 标为 `optional: true`：
  旧 3 参调用在 JS/Lua 绑定层补空 bytes（`maque.d.ts` 生成 `morphs?:`）；其余 bytes API 的必填参数
  语义不变。
- **返回**：
  - 成功：`4 × mesh_count` 字节的**小端 int32 句柄数组**，顺序与 `spec.meshes` 一致；
    每个句柄用 `"runtime://<句柄>"` 赋给 `render.MeshRenderer.mesh_path` 即可渲染。
  - 失败：单个 4 字节 int32 `-1`（与旧 `mesh_upload` 失败格式一致）。
  - **原子性**：校验失败不创建任何 GPU 网格；GPU 创建中途失败会回收本批已建网格；
    失败不推进句柄计数器、不占用句柄/字节预算、不登记任何 `uploaded_meshes`。

### 3.1 `spec` 结构

```json
{
  "vertex_layout": 0,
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
      "material": 1,
      "morph": { "byte_first": 0, "target_count": 2, "default_weights": [0.5, 0.0] }
    }
  ]
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `vertex_layout` | int，可省略 | 0..3，默认 0；**全批统一**的顶点行布局（见 §3 开头） |
| `materials` | array，可省略 | 0..256 个 PBR 材质定义；下标即 `submeshes[].material` 的引用值 |
| `materials[].name` | string | 诊断名，缺省 `""` |
| `meshes` | array，必填 | 1..256 个网格；每个网格成功时占 1 个运行期句柄 |
| `meshes[].name` | string | 诊断名，缺省 `""` |
| `meshes[].vertex_first` / `vertex_count` | uint | 本网格在 `vertices` 中的**行下标/行数**（不是字节偏移；行宽 = 本批 `vertex_layout` stride）；`vertex_count ≥ 3` |
| `meshes[].index_first` / `index_count` | uint | 本网格在 `indices` 中的**索引下标/数量**；`index_count ≥ 3` 且为 3 的倍数 |
| `meshes[].submeshes` | array，可省略 | 本网格的材质槽划分；缺省 = 无内嵌材质（整网格用节点 `asset.PbrMaterial`，旧单 draw 语义） |
| `meshes[].submeshes[].first_index` / `index_count` | uint | 相对**本网格**索引切片的范围；须为 3 的倍数、按顺序连续覆盖整个 `index_count`（首项从 0 开始，末项恰好到头） |
| `meshes[].submeshes[].material` | int | `-1` = 回退节点 `asset.PbrMaterial`；`0..materials.size-1` = 使用上传材质 |
| `meshes[].material` | int，可省略 | 便捷写法：给出 ≥0 的材质下标时等价于一个覆盖全网格的 submesh；`-1` 等同未给（无内嵌材质、旧整网格单 draw）；不可与 `submeshes` 同时出现 |
| `meshes[].morph` | object，可省略 | 该网格的 morph targets（见下）；缺省无 morph |
| `meshes[].morph.byte_first` | uint，缺省 0 | 在 `morphs` 缓冲中的字节偏移 |
| `meshes[].morph.target_count` | uint | 1..8（GPU morph 上限；超过拒绝） |
| `meshes[].morph.default_weights` | number[]，可省略 | 长度必须 = `target_count`；缺省全 0；可由 `mesh_morph_set` 实体级覆盖 |
| `meshes[].morph.flags` | uint，可省略 | bit0=含法线增量；数据里法线非零也会自动置位；其它位拒绝 |

- **索引是网格局部的**：每个网格的索引项是 `0 .. vertex_count-1`（相对该网格的顶点切片，
  不是拼接缓冲里的绝对顶点下标），与旧 `mesh_upload` 的索引语义一致。跨 mesh 拼接时请在写入
  `indices` 前把顶点下标减去本网格的 `vertex_first`（或分别构建各网格后拼接）。
- 每个网格切片独立按 `vertex_layout` 校验：行字节数 = stride 整数倍、≥3 顶点、≤2M 顶点；基础块
  （布局 0/2：12×f32；布局 1/3：14×f32）全部有限且 `|v| ≤ 1e6`；索引 4B 对齐、3 的倍数、≥3、≤6M、
  每项 `< 本网格 vertex_count`。
- **蒙皮布局 2/3**：每顶点 `weights` 4×f32 必须有限、非负、和 > 0；上传副本中归一化（和=1），
  `joints` 4×u16 记录 `max_joint` 供提取期校验骨架范围；未归一化输入可直接上传。
- **morph 数据**：`byte_first + target_count × vertex_count × 32 ≤ morphs.size()`；8×f32 全部有限且
  `|v| ≤ 1e6`；`default_weights` 长度=target_count 且有限；target_count 1..8。带 morph 的网格
  `bytes` 与整批预算计入 morph 字节。
- 各网格的顶点/索引切片可相邻或留空隙，但都必须在传入缓冲范围内；拼接缓冲的额外未用字节不参与上传、
  不计入预算。
- 每个 mesh 的 `submesh_count` 上限 256；整批沿用每场景 **1024 个运行时网格句柄**、**512 MiB**
  上传总量预算（字节 = 被引用顶点切片 + 索引切片 + morph 字节）。
- 理论上限（256 mesh × 256 submesh、每场景 1024 句柄）最坏会产生约 26 万条 draw/帧；实际资产应
  按需控制 submesh 数（通常每个对象几个到几十个），本切片未设“每批/每场景总 submesh 数”上限。
- 成功日志：

```text
runtime: mesh_upload_batch handles=[1,2] meshes=2 materials=2 submeshes=4 verts=36 tris=18 bytes=... layout=0 morph_meshes=1
```

- 失败日志：

```text
runtime: mesh_upload_batch 校验失败：<原因>    # JSON/字段/范围/覆盖/材质/几何校验失败
runtime: mesh_upload_batch 失败：<原因>        # 渲染器未就绪/能力缺失/句柄或预算超限/GPU 创建失败
```

### 3.3 蒙皮 / morph / LOD 低模

**蒙皮（vertex_layout 2/3）**：

- 节点仍使用现有 `render.MeshRenderer.skin_path` 指向 `.skel.json`（`joint_names` 与场景中同名实体
  对应；`inverse_bind` 每关节 16 个列主序矩阵）。关节实体必须在装配期存在（场景静态节点）。
- 提取期按 `UploadedMesh.vertex_layout >= 2` 判定；palette = `world(joint) × inverse_bind`，蒙皮
  来源 `dr.model = identity`（忽略节点世界变换，符合 glTF 规范）；`MAQUE_SKIN=0` 用单位调色板
  （绑定姿态 A/B）。
- 上传网格记录 `max_joint`；若 `max_joint >= 骨架关节数`、骨架/关节实体缺失，使用覆盖 `max_joint`
  的单位调色板兜底（绑定姿态、不越界）并告警；文件资产仍按原逻辑回退静态。

**morph（第 4 参 `morphs` + `spec.meshes[].morph`）**：

- GPU 路径（默认，`caps.morph_max_targets >= 8` 且 `MAQUE_MORPH_GPU!=0`）：增量在 `create_mesh`
  时上传到 `mesh_gpu.morph`，逐 draw 权重进 `frame3d.morph_weights`；与蒙皮同时使用时 shader 顺序为
  **先 morph 再蒙皮**（glTF 同顺序）。
- CPU 回退（`MAQUE_MORPH_GPU=0` 或渲染器不支持）：仍保留 `MorphMesh`（基础顶点 + targets），由
  `apply_morph` 经 `update_mesh` 重算；共享网格仍只取首实体驱动并告警一次。`MAQUE_MORPH=0` 时
  上传 morph 不参与（基础网格）。
- 权重：默认 `default_weights`；脚本用 `mesh_morph_set(entity, weights)` 设实体级覆盖（1..8 个
  **小端 f32**，不足补 0、超出按目标数截断；返回 4B LE int32 `1/0`）；空 bytes 清除覆盖回默认。
  实体可达的上传 morph 由 `MeshRenderer.mesh_path` 或 `LodGroup.levels[].mesh_path` 判定。
- 例：

```js
const weights = new Uint8Array(new Float32Array([1.0]).buffer);   // target 0 权重 1
const rc = mesh_morph_set(entity, weights);                       // bytes(4)
const ok = new DataView(rc.buffer, rc.byteOffset, 4).getInt32(0, true) === 1;
```

**LOD / 阴影低模**：

- `render.LodGroup.levels[].mesh_path` 支持 `"runtime://<句柄>"`。**推荐**：脚本在上传后调用
  `lod_set_mesh_path(entity, level, "runtime://"+handle)` 动态绑定（重载/此前有其它上传导致句柄递增时
  仍正确）。`.scn` 静态写死预期句柄（如 `[1,2,3]`）只在“同一进程、首次上传且不重载”时可靠；句柄
  进程内单调不回退，缺失的 runtime level 会告警并跳过（不回退 cube）。
- 主/次 LOD 若为上传网格，各自按 submesh 表与本地材质出 draw；`dext.lod_fade` 分别设置，次级交叉淡入
  `cull_flags|4` 不重复投影。morph 覆盖按实体作用到各 level 的网格（按各自 `target_count` 截断）。
- 阴影低模（`shadow_lod_bias` 选中）经 `dext.shadow_mesh` 交给 gfx：低模无 submesh 表或子网格表数量
  与主网格不同 → 整张低模按 `(shadow mesh, model)` 每级联首次投一次；数量相同 → 按对应子网格范围。
- `runtime://` LOD level 未上传/句柄失效时该 level 不可用（不回退内建 cube，告警一次）；场景重载后
  需重新上传并用 `lod_set_mesh_path` 重新绑定（或按新句柄更新静态 `.scn`）。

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
| `double_sided` | `false` | true → 双面（`side="double"`，并开启背面法线翻转）；false 且未给 `side` → `"front"` |
| `side` | 按上项 | `"front"` / `"back"` / `"double"` 或 0/1/2（显式给出时覆盖由 `double_sided` 推导的 `side`；`double_sided:true` 与 `side:"double"` 均开启背面法线翻转，即使 `side:"back"` 覆盖了剔除） |
| `shading_model` | `"standard"` | `"standard"` / `"physical"` / `"basic"` / `"lambert"` / `"phong"` / `"toon"` / `"normal"` / `"matcap"` / `"depth"` / `"shadow"` 或 0..9 |
| `opacity` | `1.0` | 不透明度乘子 |
| `clearcoat` / `clearcoat_roughness` | `0.0` / `0.03` | 清漆层 |
| `transmission` / `ior` | `0.0` / `1.5` | 透射近似 / 折射率；`transmission>0.001` 时自动强制 `alpha_mode="blend"` 并压 `opacity=min(opacity, clamp(1-0.85*t,0.15,1))`（与 glTF importer 同一近似），并启用 flags2 bit20/两遍/折射路径；“只写 transmission”即可得到半透 |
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
- **默认朝向与节点组件不同**：批量材质缺省 `side="front"`（单面）；`asset.PbrMaterial` 组件缺省
  `side=Double`。开放面片（单层平面、旗子）请显式 `double_sided=true` 或 `side="double"`，否则背面被剔除。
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

完整可运行样例见 `scenes/submesh_materials/`（静态多材质/批量/回退/重载）与
`scenes/submesh_advanced/`（蒙皮 / morph / LOD 低模）；e2e 回归见
`tests/submesh_materials_e2e.sh`、`tests/submesh_advanced_e2e.sh`。

## 5. 渲染行为与限制

- **材质独立**：同一网格的三个面可以分别是 Basic 红 / PBR 绿 / 节点回退色；每个 submesh 独立走
  gfx 的材质管线（着色模型、alpha 模式、side、贴图、transmission 两遍等均按各自材质）。
- **阴影/CSM**：每个 submesh draw 按各自材质与节点级 `cast_shadow` 状态投/不投影；bounds 用整网格 AABB
  （submesh 不单独算 AABB，属于保守剔除）。`shadow_mesh` 低模路径与 submesh 网格组合见 §2.2。
- **剔除/遮挡/LOD**：按 draw 计；一个三 submesh 对象会占 3 条 draw（剔除统计/Draw 数量相应增加），
  但只有一个 mesh 缓冲区、一个节点、一个拾取 OBB（整网格 bounds）。这是“减少实体/mesh 数量、
  接受按材质拆 draw”的折中；若需要逐 submesh AABB 剔除或遮挡，后续可在 `mesh_gpu` 加 submesh bounds。
- **拾取**：命中仍返回节点实体，OBB = 整网格 bounds；不返回 submesh/材质信息。
- **蒙皮/morph/实例化**：批量上传支持布局 2/3（蒙皮，需节点 `skin_path` + 静态关节实体/骨架文件）
  与 morph（`morphs` + `spec.meshes[].morph`，1..8 targets，GPU 优先/CPU 回退，`mesh_morph_set`
  实体级权重）；细节见 §3.3。同一上传网格可被多个节点 `runtime://` 复用（共享 GPU buffer；节点材质
  回退可各不相同；morph 覆盖按实体独立，CPU 回退共享网格仍只取首实体驱动）。
- **LOD / 阴影低模**：`LodGroup.levels[].mesh_path` 支持 `runtime://<句柄>`；主/次 LOD 各自按 submesh
  材质、蒙皮/morph 提交，阴影低模经 `dext.shadow_mesh` 交给 gfx（子网格表数量相同按范围、否则整张
  低模去重）。`runtime://` level 句柄失效/未上传时该 level 不参与，不回退 cube；详见 §3.3。
- **约束**：morph target 上限 8（超过在解析期拒绝）；蒙皮每顶点最多 4 关节（u16×4），上传期校验
  **关节下标 0..255**（gfx palette 上限 256，越界拒绝）；骨架/关节实体缺失或 `max_joint` 越界时
  上传蒙皮用单位调色板兜底并告警（调色板长度上限 256，骨架 >256 关节时只用前 256 个）；批量上传
  材质仍只读（逐实例改材质用 `material:-1` 回退节点 `asset.PbrMaterial`）；批量上传不支持逐 submesh
  AABB / 独立拾取。
- **内存**：GPU morph 路径只保留增量（临时）与顶点；CPU 回退（`MAQUE_MORPH_GPU=0`/渲染器不支持）
  才保留 base+targets。预算仍按上传原始字节（顶点+索引+morph）计，上传峰值还可能含增量/归一化
  副本；大 target 数/大顶点数资产需留余量。布局 2/3 上传时另有一份归一化顶点副本用于 GPU 上传。
- **混用限制**：LOD 主/次网格各自按自己的蒙皮/静态状态选 model，可混合；但阴影低模沿用主 draw 的
  model，**主网格与阴影低模蒙皮状态不一致时回退用主网格投阴影**（不支持独立 shadow model）。
  整张低模兜底阴影按 `(shadow mesh, model, skin)` 去重，材质/alpha mask 以首次命中 draw 为准（近似）。
- **诊断统计**：`render3d_stat("total"/"rendered")`/`[stats]` 的 draw 数按拆后的 draw 计；`[stats]`
  的 verts/tris 是 `mesh_stats` 按 draw 的累加，多 submesh draw 会重复计整网格的顶点/三角形，
  仅作量级参考（精确值看上传日志的 `verts=`/`tris=`）。
- **不改变**：`host.mesh_upload`、`.mesh.json` 的 `submeshes`/`material_overrides` 语义（仍未接入；
  多材质静态资产继续由 glTF 直读的多 primitive 或多实体承担）。

## 6. 测试与诊断

```bash
ctest --test-dir build -R '^(mesh_upload|gfx|submesh_materials_e2e|submesh_advanced_e2e|procedural_mesh_e2e)$' --output-on-failure
```

- `mesh_upload`：纯 CPU 校验单测（原有单网格 + 批量 JSON 解析、切片范围、submesh 覆盖/材质引用、
  材质字段/枚举、限额、失败原子性相关边界；本轮增加布局 1/2/3、权重归一化/max_joint、morph 偏移/
  长度/默认权重/法线自动检测/预算）。
- `gfx`：`create_mesh` 的 submesh 表校验（合法/空指针/越界/非三角/重叠）；分段绘制像素（单选/多选/
  整网格回退/非法选择/wireframe）；阴影 pass 的 `shadow_draws` 计数（范围、`shadow_mesh` 低模去重、
  不同 model/skin、主选择非法）。
- `submesh_materials_e2e`：960×540 截图结构（同网格红/绿/蓝区域、第二网格颜色、节点回退色）、
  非法批次返回 -1 且不占句柄、句柄解码、重复渲染一致、场景重载/拾取（如启用）。
- `submesh_advanced_e2e`：批量上传蒙皮（layout 2 + skeleton + 关节实体，关节世界×IBM 使绿色面板上移，
  节点 local 被忽略，`MAQUE_SKIN=0` 对照）、morph（默认权重、`mesh_morph_set` 改权重前后、
  `MAQUE_MORPH=0` 基础网格对照）、LOD 主/次/阴影低模（`LodGroup` + `runtime://` levels +
  `lod_set_mesh_path` 动态绑定 + `shadow_lod_bias`，LOD force 与阴影开/关对照）及失败路径/确定性。
  另经 `MAQUE_MORPH_GPU=0` 复跑同脚本验证 CPU 回退（15 张截图与 GPU 路径 SHA256 一致）。
- `procedural_mesh_e2e` / `runtime_model_e2e` / `road_scene_e2e`：旧单网格上传、MQM、道路场景回归。

诊断：`MAQUE_RENDER3D_INFO=1` 的 `runtime: mesh renderer node=...` / gfx 剔除日志仍可定位 draw；
`render3d_stat("total"/"rendered")` 会反映按 submesh 拆分后的 draw 数。上传日志见 §3.1。

## 7. 后续可扩展

- `mesh_gpu` 加逐 submesh AABB，让剔除/遮挡按范围而非整网格；
- 批量上传材质可编辑（返回材质句柄或按句柄设置参数），以及 matcap/toon/KHR 扩展槽；
- `.mesh.json`/`asset.Mesh.submeshes` 与 `MeshRenderer.material_overrides` 接入同一 submesh 绘制路径；
- MQM 将同组多材质桶编译成一个多 submesh 网格（当前保持按桶单网格，先保证不回归）；MQM 也可复用
  本轮新增的蒙皮/morph/LOD 批量路径。
