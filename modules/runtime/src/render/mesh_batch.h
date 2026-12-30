/* 批量网格/材质上传（host.mesh_upload_batch，docs/41）的纯解析/校验逻辑。
 *
 * 输入：拼接顶点缓冲、拼接 uint32 三角索引、UTF-8 JSON spec、可选拼接 morph 增量缓冲：
 *   { "vertex_layout": 0,              // 0=48B / 1=56B / 2=72B 蒙皮 / 3=80B 蒙皮+布局1
 *     "materials": [ { ...PBR 材质... } ],
 *     "meshes": [ { "name", "vertex_first", "vertex_count", "index_first", "index_count",
 *                   "submeshes": [ {"first_index","index_count","material"} ],
 *                   "material": 0,
 *                   "morph": { "byte_first": 0, "target_count": 1..8,
 *                              "default_weights": [...], "flags": 0 } } ] }
 *   morphs 数据：target_count × vertex_count × 8×f32（32B/目标/顶点，target 主序），
 *   每顶点 [pos3, pad, nrm3, pad]（与 mq_renderer_morph 一致）；flags bit0=含法线
 *   （数据里法线非零自动置位）。morph 字节计入 mesh.bytes / total_bytes。
 *
 * 本模块不依赖 Engine/gfx：只用 persist 的 mq_json C API 解析 JSON，输出 BatchSpec
 * （材质参数、各网格切片、相对本网格索引切片的子网格表 + 切片本地 AABB）。
 * 贴图路径只保留字符串；load_texture_srgb/mips 与 mq_renderer_pbr_material 的预构建在
 * render/mesh_upload.cpp（需要 Engine 的纹理缓存）。
 *
 * 限额：每批 mesh 1..256、material 0..256、每 mesh submesh 1..256、morph target 1..8；
 * 每个 mesh 切片按 vertex_layout 校验（≥3 且 ≤2M 顶点、基础块浮点有限且 |v| ≤ 1e6；
 * 布局 2/3 权重有限/非负/和>0，记录 max_joint 且要求 0..255（gfx palette 上限 256）；索引 ≥3、3 的倍数、≤6M、每项 < 本网格
 * vertex_count）。每场景 1024 句柄与 512 MiB 字节预算由 Engine::upload_runtime_mesh_batch
 * 在创建任何 GPU 资源前检查（morph 字节计入预算）。
 *
 * ⚠️ 索引基准（docs/41 §3.1 裁定）：索引值必须相对**本网格顶点切片**（局部 0..vertex_count-1）。
 * 即使某顶点在拼接缓冲中的绝对位置是 vertex_first+i，索引里也不能写绝对下标——GPU 只上传
 * `vertices + vertex_first * stride` 这一段切片，`index < vertex_count` 是硬校验。顶点/索引切片
 * 之间可以留空隙，未引用的字节不参与校验、上传与预算。
 *
 * 校验失败不改写 *out、不产生任何产物；*out 仅在返回 true 时被填充。 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace maque::rt {

inline constexpr size_t kMeshBatchMaxMeshes = 256;       /* 每批网格数上限 */
inline constexpr size_t kMeshBatchMaxMaterials = 256;    /* 每批材质数上限 */
inline constexpr size_t kMeshBatchMaxSubmeshes = 256;    /* 每网格 submesh 数上限 */

/* 已解析的 PBR 材质参数（语义对应 asset.PbrMaterial；颜色为线性 RGBA）。全部字段可省略。
 * 解析结果已做跨字段归一化：`side="double"` 会置 double_sided=true；`transmission>0.001` 会强制
 * alpha_mode=2（blend）、按 glTF 近似压 opacity，并在原 alpha_mode=mask 时置 alpha_mask_in_blend。 */
struct BatchMaterialSpec {
    std::string name;
    float base_color[4] = { 1.0F, 1.0F, 1.0F, 1.0F };
    float metallic = 0.0F;
    float roughness = 0.5F;
    float emissive[3] = { 0.0F, 0.0F, 0.0F };
    float emissive_intensity = 1.0F;
    int32_t alpha_mode = 0;              /* 0=opaque 1=mask 2=blend */
    float alpha_cutoff = 0.5F;
    bool double_sided = false;
    int32_t side = 0;                    /* 0=front 1=back 2=double（缺省由 double_sided 推导） */
    int32_t shading_model = 0;           /* 0..9：standard/physical/basic/lambert/phong/toon/normal/matcap/depth/shadow */
    float opacity = 1.0F;
    float clearcoat = 0.0F;
    float clearcoat_roughness = 0.03F;
    float transmission = 0.0F;
    float ior = 1.5F;
    float env_intensity = 1.0F;
    float normal_scale = 1.0F;
    float occlusion_strength = 1.0F;
    float shininess = 30.0F;
    float specular[3] = { 1.0F, 1.0F, 1.0F };
    float specular_intensity = 1.0F;
    float uv_scale[2] = { 1.0F, 1.0F };
    float uv_offset[2] = { 0.0F, 0.0F };
    float normal_uv_scale[2] = { 1.0F, 1.0F };
    float normal_uv_offset[2] = { 0.0F, 0.0F };
    bool flat_shading = false;
    bool alpha_mask_in_blend = false;    /* transmission 把 MASK 转 BLEND 时保留 alpha_cutoff 镂空 */
    std::string base_color_texture;          /* sRGB */
    std::string metallic_roughness_texture;  /* 线性 mip 链 */
    std::string normal_texture;              /* 线性 mip 链 */
    std::string occlusion_texture;           /* 线性 mip 链 */
    std::string emissive_texture;            /* sRGB */
};

/* 一个 submesh 的范围（相对所属网格的索引切片）与批材质下标（-1 = 回退节点 PbrMaterial）。 */
struct BatchSubmeshSpec {
    uint32_t first_index = 0;
    uint32_t index_count = 0;
    int32_t material = -1;
};

/* 一个网格的 morph 增量切片（可选）。present=false 时其它字段无意义。 */
struct BatchMorphSpec {
    bool present = false;
    uint32_t byte_first = 0;        /* morphs 字节偏移 */
    uint32_t target_count = 0;      /* 1..8 */
    uint32_t flags = 0;             /* 有效 flags：bit0=含法线（显式置位或数据里法线非零自动置位） */
    std::vector<float> default_weights;   /* target_count 个；缺省全 0 */
    uint64_t bytes = 0;             /* target_count × vertex_count × 32 */
};

/* 一个网格：在拼接缓冲里的顶点/索引切片 + 子网格表 + 切片本地 AABB/字节。 */
struct BatchMeshSpec {
    std::string name;
    int32_t vertex_layout = 0;           /* 全批统一（来自 spec 顶层） */
    uint32_t vertex_first = 0;           /* 顶点下标（不是字节偏移） */
    uint32_t vertex_count = 0;
    uint32_t index_first = 0;            /* 索引下标（不是字节偏移） */
    uint32_t index_count = 0;
    std::vector<BatchSubmeshSpec> submeshes;
    float bounds_min[3] = { 0.0F, 0.0F, 0.0F };
    float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
    uint32_t max_joint = 0;              /* 布局 2/3：本网格 joints u16 最大值 */
    BatchMorphSpec morph;
    uint64_t bytes = 0;                  /* 本网格被引用切片字节（顶点 + 索引 + morph） */
};

/* 一整批解析结果（成功时 totals 已按被引用切片累计；拼接缓冲里的空隙/尾部字节不计）。 */
struct MeshBatchSpec {
    int32_t vertex_layout = 0;           /* 0..3（默认 0） */
    std::vector<BatchMaterialSpec> materials;
    std::vector<BatchMeshSpec> meshes;
    uint32_t total_vertices = 0;
    uint32_t total_indices = 0;
    uint32_t total_submeshes = 0;
    uint32_t total_morph_meshes = 0;
    uint64_t total_morph_bytes = 0;
    uint64_t total_bytes = 0;
};

/* 解析并校验一次 mesh_upload_batch 输入：
 *   vertices/indices/morphs 为拼接缓冲（morphs 可为 nullptr/0，仅当无 morph 必需时）；
 *   spec 为 UTF-8 JSON 字节。
 * 未知字段忽略；非法 JSON/字段类型/枚举/非有限数/越界/非连续覆盖/几何非法均返回 false
 * 并通过 error（若非空）给出可读原因。成功返回 true 并写 *out（若 out 非空）。 */
bool parse_mesh_batch(const uint8_t* vertices, size_t vertex_bytes,
                      const uint8_t* indices, size_t index_bytes,
                      const uint8_t* spec, size_t spec_bytes,
                      const uint8_t* morphs, size_t morphs_bytes,
                      MeshBatchSpec* out, std::string* error = nullptr);

}  // namespace maque::rt
