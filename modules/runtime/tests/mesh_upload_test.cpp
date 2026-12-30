/* 运行时程序化网格上传单测（host.mesh_upload / host.mesh_upload_batch 的解析/校验；
 * 不依赖 wgpu/Engine）。覆盖：单网格 AABB/统计/尺寸/越界/非有限值/上限/句柄解析；
 * 批量 spec JSON 解析、材质字段/枚举/默认值、切片范围、submesh 连续覆盖与材质引用、
 * 顶点布局 0..3（蒙皮权重归一化/max_joint）、morph（偏移/长度/默认权重/法线自动检测/预算）、
 * 限额（mesh/material/submesh 数量与几何上限）、失败不写产物。 */
#include "render/mesh_batch.h"
#include "render/mesh_upload.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <print>
#include <string>
#include <utility>
#include <vector>

using namespace maque::rt;

namespace {

int g_fail = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::print("FAIL {}:{}  {}\n", __FILE__, __LINE__, #cond);  \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

/* 追加一个顶点：pos, normal(0,1,0), tangent(1,0,0,1), uv(0,0)。 */
void push_vertex(std::vector<uint8_t>& vb, float x, float y, float z) {
    const float v[12] = { x, y, z, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.5F, 0.25F };
    const auto* p = reinterpret_cast<const uint8_t*>(v);
    vb.insert(vb.end(), p, p + sizeof v);
}

void push_index(std::vector<uint8_t>& ib, uint32_t i) {
    const auto* p = reinterpret_cast<const uint8_t*>(&i);
    ib.insert(ib.end(), p, p + sizeof i);
}

void append_raw(std::vector<uint8_t>& out, const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    out.insert(out.end(), b, b + n);
}

/* 布局 1（56B）：pos3|normal3|color4|uv0 2|uv1 2。 */
void push_vertex_56(std::vector<uint8_t>& vb, float x, float y, float z) {
    const float v[14] = { x, y, z, 0.0F, 1.0F, 0.0F, 1.0F, 0.5F, 0.25F,
                          1.0F, 0.5F, 0.25F, 0.1F, 0.2F };
    append_raw(vb, v, sizeof v);
}

/* 布局 2（72B）：48B 基础 + joints u16×4 + weights f32×4。 */
void push_vertex_72(std::vector<uint8_t>& vb, float x, float y, float z,
                    uint16_t j0, uint16_t j1, uint16_t j2, uint16_t j3,
                    float w0, float w1, float w2, float w3) {
    const float base[12] = { x, y, z, 0.0F, 1.0F, 0.0F, 1.0F, 0.5F, 0.25F,
                             1.0F, 0.5F, 0.25F };
    append_raw(vb, base, sizeof base);
    const uint16_t j[4] = { j0, j1, j2, j3 };
    append_raw(vb, j, sizeof j);
    const float w[4] = { w0, w1, w2, w3 };
    append_raw(vb, w, sizeof w);
}

/* 布局 3（80B）：56B 布局 1 基础 + joints u16×4 + weights f32×4。 */
void push_vertex_80(std::vector<uint8_t>& vb, float x, float y, float z,
                    uint16_t j0, uint16_t j1, uint16_t j2, uint16_t j3,
                    float w0, float w1, float w2, float w3) {
    const float base[14] = { x, y, z, 0.0F, 1.0F, 0.0F, 1.0F, 0.5F, 0.25F,
                             1.0F, 0.5F, 0.25F, 0.1F, 0.2F };
    append_raw(vb, base, sizeof base);
    const uint16_t j[4] = { j0, j1, j2, j3 };
    append_raw(vb, j, sizeof j);
    const float w[4] = { w0, w1, w2, w3 };
    append_raw(vb, w, sizeof w);
}

/* 追加一个 32B morph 行：[pos3, pad, nrm3, pad]。 */
void push_morph_row(std::vector<uint8_t>& mb, float px, float py, float pz,
                    float nx, float ny, float nz) {
    const float row[8] = { px, py, pz, 0.0F, nx, ny, nz, 0.0F };
    append_raw(mb, row, sizeof row);
}

/* 4 顶点网格的 morphs：target_count 个 target，每个顶点 pos 增量 = (t+1)*(0.1,0.2,0.3)；
 * normals=true 时法线增量非零。prefix 字节用于测试 byte_first 偏移（任意对齐）。 */
std::vector<uint8_t> make_quad_morphs(uint32_t target_count, bool normals, size_t prefix = 0) {
    std::vector<uint8_t> mb(prefix, 0x5A);
    for (uint32_t t = 0; t < target_count; ++t) {
        for (int v = 0; v < 4; ++v) {
            push_morph_row(mb, 0.1F * (float)(t + 1), 0.2F * (float)(t + 1),
                           0.3F * (float)(t + 1), normals ? 0.5F : 0.0F,
                           normals ? -0.25F : 0.0F, normals ? 0.125F : 0.0F);
        }
    }
    return mb;
}

std::vector<uint8_t> sample_quad(std::vector<uint8_t>& ib) {
    std::vector<uint8_t> vb;
    push_vertex(vb, -1.0F, -0.5F, 0.25F);
    push_vertex(vb, 2.0F, -0.5F, 0.25F);
    push_vertex(vb, 2.0F, 3.0F, 0.25F);
    push_vertex(vb, -1.0F, 3.0F, -4.0F);
    push_index(ib, 0); push_index(ib, 1); push_index(ib, 2);
    push_index(ib, 0); push_index(ib, 2); push_index(ib, 3);
    return vb;
}

bool rejects(const std::vector<uint8_t>& vb, const std::vector<uint8_t>& ib, const char** err = nullptr) {
    RuntimeMeshUploadInfo info;
    return !validate_mesh_upload(vb.data(), vb.size(), ib.data(), ib.size(), &info, err);
}

/* ---- 批量上传（mesh_upload_batch）测试辅助 ---- */

/* 两个四边形拼在同一缓冲：mesh0 用顶点 0..3 / 索引 0..5；mesh1 用顶点 4..7 / 索引 6..11。 */
std::vector<uint8_t> make_pair_quads(std::vector<uint8_t>& ib) {
    std::vector<uint8_t> vb;
    push_vertex(vb, -1.0F, -0.5F, 0.25F);
    push_vertex(vb, 0.0F, -0.5F, 0.25F);
    push_vertex(vb, 0.0F, 0.5F, 0.25F);
    push_vertex(vb, -1.0F, 0.5F, -0.25F);
    push_vertex(vb, 1.0F, 2.0F, 0.0F);
    push_vertex(vb, 3.0F, 2.0F, 0.0F);
    push_vertex(vb, 3.0F, 4.0F, 1.0F);
    push_vertex(vb, 1.0F, 4.0F, 1.0F);
    push_index(ib, 0); push_index(ib, 1); push_index(ib, 2);
    push_index(ib, 0); push_index(ib, 2); push_index(ib, 3);
    /* 第二个网格的索引相对本网格顶点切片（vertex_first=4）→ 仍为 0..3。 */
    push_index(ib, 0); push_index(ib, 1); push_index(ib, 2);
    push_index(ib, 0); push_index(ib, 2); push_index(ib, 3);
    return vb;
}

bool parse_batch(const std::vector<uint8_t>& vb, const std::vector<uint8_t>& ib,
                 const std::string& spec, MeshBatchSpec* out, std::string* err = nullptr,
                 const std::vector<uint8_t>& morphs = {}) {
    std::string e;
    const bool ok = parse_mesh_batch(vb.data(), vb.size(), ib.data(), ib.size(),
                                     reinterpret_cast<const uint8_t*>(spec.data()), spec.size(),
                                     morphs.data(), morphs.size(), out, &e);
    if (err) *err = std::move(e);
    return ok;
}

bool batch_rejects(const std::vector<uint8_t>& vb, const std::vector<uint8_t>& ib,
                   const std::string& spec, std::string* err = nullptr,
                   const std::vector<uint8_t>& morphs = {}) {
    MeshBatchSpec out;
    return !parse_batch(vb, ib, spec, &out, err, morphs);
}

std::string repeat_join(const std::string& item, size_t count) {
    std::string s = "[";
    for (size_t i = 0; i < count; ++i) {
        if (i) s += ',';
        s += item;
    }
    s += ']';
    return s;
}

}  // namespace

int main() {
    /* ---- 合法网格：顶点/索引计数 + 本地 AABB ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        RuntimeMeshUploadInfo info;
        const char* err = nullptr;
        CHECK(validate_mesh_upload(vb.data(), vb.size(), ib.data(), ib.size(), &info, &err));
        CHECK(info.vertex_count == 4);
        CHECK(info.index_count == 6);
        CHECK(info.bounds_min[0] == -1.0F && info.bounds_min[1] == -0.5F && info.bounds_min[2] == -4.0F);
        CHECK(info.bounds_max[0] == 2.0F && info.bounds_max[1] == 3.0F && info.bounds_max[2] == 0.25F);
        CHECK(err == nullptr);
    }
    /* ---- 未给 out 也可只校验 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        CHECK(validate_mesh_upload(vb.data(), vb.size(), ib.data(), ib.size(), nullptr));
    }
    /* ---- 空/尺寸不对齐 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        CHECK(rejects({}, ib));
        CHECK(rejects(vb, {}));
        std::vector<uint8_t> short_v(vb.begin(), vb.end() - 1);
        CHECK(rejects(short_v, ib));
        std::vector<uint8_t> short_i(ib.begin(), ib.end() - 1);
        CHECK(rejects(vb, short_i));
        CHECK(!validate_mesh_upload(nullptr, vb.size(), ib.data(), ib.size(), nullptr));
        CHECK(!validate_mesh_upload(vb.data(), vb.size(), nullptr, ib.size(), nullptr));
    }
    /* ---- 索引必须是三角形列表（3 的倍数）且在顶点范围内 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        std::vector<uint8_t> bad = ib;
        bad.resize(bad.size() - 4);                  /* 2 个索引 → 非三角列表 */
        CHECK(rejects(vb, bad));
        bad = ib;
        bad[0] = 4;                                   /* 索引 == vertex_count → 越界 */
        CHECK(rejects(vb, bad));
        bad = ib;
        bad[0] = 0xFF; bad[1] = 0xFF; bad[2] = 0xFF; bad[3] = 0xFF;   /* 0xFFFFFFFF */
        CHECK(rejects(vb, bad));
    }
    /* ---- 顶点数 < 3 / 索引数 < 3 ---- */
    {
        std::vector<uint8_t> vb;
        push_vertex(vb, 0, 0, 0);
        push_vertex(vb, 1, 0, 0);
        std::vector<uint8_t> ib;
        push_index(ib, 0); push_index(ib, 1); push_index(ib, 0);
        CHECK(rejects(vb, ib));
        std::vector<uint8_t> vb3;
        push_vertex(vb3, 0, 0, 0); push_vertex(vb3, 1, 0, 0); push_vertex(vb3, 0, 1, 0);
        std::vector<uint8_t> ib2;
        push_index(ib2, 0);
        CHECK(rejects(vb3, ib2));
    }
    /* ---- 非有限 / 超大分量：拒绝（否则 AABB 与剔除会被 NaN 污染） ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        std::vector<uint8_t> nan_v = vb;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(nan_v.data() + kMeshUploadVertexStride + 12, &nan, 4);   /* 顶点 1 normal.x */
        CHECK(rejects(nan_v, ib));
        std::vector<uint8_t> inf_v = vb;
        const float inf = std::numeric_limits<float>::infinity();
        std::memcpy(inf_v.data() + 4, &inf, 4);                             /* 顶点 0 pos.y */
        CHECK(rejects(inf_v, ib));
        std::vector<uint8_t> huge_v = vb;
        const float huge = 2.0F * kMeshUploadRangeLimit;
        std::memcpy(huge_v.data() + 0, &huge, 4);                           /* 顶点 0 pos.x */
        CHECK(rejects(huge_v, ib));
    }
    /* ---- 上限：超 2M 顶点 / 6M 索引在读取前就被拒绝（用假尺寸指针，不分配） ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        const uint8_t dummy = 0;
        const size_t over_v = (kMeshUploadMaxVertices + 1) * kMeshUploadVertexStride;
        CHECK(!validate_mesh_upload(&dummy, over_v, ib.data(), ib.size(), nullptr));
        const size_t over_i = (kMeshUploadMaxIndices + 3) * sizeof(uint32_t);
        CHECK(!validate_mesh_upload(vb.data(), vb.size(), &dummy, over_i, nullptr));
        const size_t max_v = kMeshUploadMaxVertices * kMeshUploadVertexStride;
        CHECK(max_v == 96000000u);
        CHECK(kMeshUploadMaxHandles == 1024u);
        CHECK(kMeshUploadMaxTotalBytes == 512ull * 1024ull * 1024ull);
    }
    /* ---- 失败原因可读（err 非空） ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        std::vector<uint8_t> bad = ib;
        bad[0] = 4;
        const char* err = nullptr;
        CHECK(rejects(vb, bad, &err));
        CHECK(err != nullptr && err[0] != '\0');
    }
    /* ---- runtime:// 句柄解析 ---- */
    {
        CHECK(is_runtime_mesh_path("runtime://1"));
        CHECK(is_runtime_mesh_path("runtime://999"));
        CHECK(!is_runtime_mesh_path("runtime:/1"));
        CHECK(!is_runtime_mesh_path("assets/runtime://1"));
        CHECK(!is_runtime_mesh_path(""));
        CHECK(parse_runtime_mesh_path("runtime://1") == 1);
        CHECK(parse_runtime_mesh_path("runtime://42") == 42);
        CHECK(parse_runtime_mesh_path("runtime://00042") == 42);
        CHECK(parse_runtime_mesh_path("runtime://2147483647") == 2147483647);
        CHECK(parse_runtime_mesh_path("runtime://0") == -1);
        CHECK(parse_runtime_mesh_path("runtime://") == -1);
        CHECK(parse_runtime_mesh_path("runtime://abc") == -1);
        CHECK(parse_runtime_mesh_path("runtime://12x") == -1);
        CHECK(parse_runtime_mesh_path("runtime://-1") == -1);
        CHECK(parse_runtime_mesh_path("runtime://2147483648") == -1);
        CHECK(parse_runtime_mesh_path("assets/cube.mesh.json") == -1);
    }

    /* ====================== 批量上传（host.mesh_upload_batch）解析/校验 ====================== */
    /* ---- 合法批次：2 材质 + 2 网格（网格 0 两个 submesh，网格 1 单个 material 覆盖全网格）---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = make_pair_quads(ib);
        const std::string spec = R"JSON({
          "materials": [
            {"name":"red","base_color":[1.0,0.0,0.0,1.0],"metallic":0.25,"roughness":0.25,
             "emissive":[0.1,0.2,0.3],"emissive_intensity":2.0,"alpha_mode":"mask","alpha_cutoff":0.4,
             "double_sided":true,"side":"back","shading_model":"basic","opacity":0.9,
             "clearcoat":0.3,"clearcoat_roughness":0.2,"transmission":0.5,"ior":1.4,"env_intensity":0.7,
             "normal_scale":0.8,"occlusion_strength":0.6,"shininess":12.0,"specular":[0.2,0.3,0.4],
             "specular_intensity":0.5,"uv_scale":[2.0,3.0],"uv_offset":[0.1,0.2],
             "normal_uv_scale":[0.5,0.6],"normal_uv_offset":[0.05,0.06],"flat_shading":true,
             "base_color_texture":"tex/a.png","metallic_roughness_texture":"tex/mr.png",
             "normal_texture":"tex/n.png","occlusion_texture":"tex/ao.png",
             "emissive_texture":"tex/e.png","unknown_field":{"x":[1,2,3]}},
            {"name":"green","shading_model":2,"alpha_mode":1,"side":2}
          ],
          "meshes": [
            {"name":"panels","vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
             "submeshes":[{"first_index":0,"index_count":3,"material":0},
                          {"first_index":3,"index_count":3,"material":1}]},
            {"name":"prop","vertex_first":4,"vertex_count":4,"index_first":6,"index_count":6,
             "material":1,"another_unknown":[1,2,3]}
          ],
          "unknown_root": {"ignored": true}
        })JSON";
        MeshBatchSpec out;
        std::string err = "sentinel";
        CHECK(parse_batch(vb, ib, spec, &out, &err));
        CHECK(err.empty());
        CHECK(out.materials.size() == 2);
        CHECK(out.meshes.size() == 2);
        CHECK(out.total_vertices == 8 && out.total_indices == 12);
        CHECK(out.total_submeshes == 3);
        CHECK(out.total_bytes == 8u * 48u + 12u * 4u);
        /* 材质 0：全部字段解析 */
        {
            const BatchMaterialSpec& m = out.materials[0];
            CHECK(m.name == "red");
            CHECK(m.base_color[0] == 1.0F && m.base_color[1] == 0.0F && m.base_color[2] == 0.0F && m.base_color[3] == 1.0F);
            CHECK(m.metallic == 0.25F && m.roughness == 0.25F);
            CHECK(std::fabs(m.emissive[0] - 0.1F) < 1e-6F && std::fabs(m.emissive[1] - 0.2F) < 1e-6F &&
                  std::fabs(m.emissive[2] - 0.3F) < 1e-6F);
            CHECK(m.emissive_intensity == 2.0F);
            CHECK(m.alpha_mode == 2);                 /* "mask" + transmission → 强制 blend */
            CHECK(m.alpha_mask_in_blend);             /* 保留 mask 镂空（flags2 bit19） */
            CHECK(m.alpha_cutoff == 0.4F);
            CHECK(m.double_sided);                    /* true，但显式 "side":"back" 覆盖 → 1 */
            CHECK(m.side == 1);
            CHECK(m.shading_model == 2);              /* "basic" */
            CHECK(std::fabs(m.opacity - 0.575F) < 1e-6F);   /* min(0.9, 1-0.85*0.5=0.575) */
            CHECK(std::fabs(m.clearcoat - 0.3F) < 1e-6F && std::fabs(m.clearcoat_roughness - 0.2F) < 1e-6F);
            CHECK(std::fabs(m.transmission - 0.5F) < 1e-6F && std::fabs(m.ior - 1.4F) < 1e-6F);
            CHECK(std::fabs(m.env_intensity - 0.7F) < 1e-6F);
            CHECK(std::fabs(m.normal_scale - 0.8F) < 1e-6F && std::fabs(m.occlusion_strength - 0.6F) < 1e-6F);
            CHECK(m.shininess == 12.0F);
            CHECK(std::fabs(m.specular[0] - 0.2F) < 1e-6F && std::fabs(m.specular[1] - 0.3F) < 1e-6F &&
                  std::fabs(m.specular[2] - 0.4F) < 1e-6F);
            CHECK(m.specular_intensity == 0.5F);
            CHECK(m.uv_scale[0] == 2.0F && m.uv_scale[1] == 3.0F);
            CHECK(std::fabs(m.uv_offset[0] - 0.1F) < 1e-6F && std::fabs(m.uv_offset[1] - 0.2F) < 1e-6F);
            CHECK(std::fabs(m.normal_uv_scale[0] - 0.5F) < 1e-6F && std::fabs(m.normal_uv_scale[1] - 0.6F) < 1e-6F);
            CHECK(std::fabs(m.normal_uv_offset[0] - 0.05F) < 1e-6F && std::fabs(m.normal_uv_offset[1] - 0.06F) < 1e-6F);
            CHECK(m.flat_shading);
            CHECK(m.base_color_texture == "tex/a.png");
            CHECK(m.metallic_roughness_texture == "tex/mr.png");
            CHECK(m.normal_texture == "tex/n.png");
            CHECK(m.occlusion_texture == "tex/ao.png");
            CHECK(m.emissive_texture == "tex/e.png");
        }
        /* 网格 0：切片 AABB + submesh 表 */
        {
            const BatchMeshSpec& m = out.meshes[0];
            CHECK(m.name == "panels");
            CHECK(m.vertex_first == 0 && m.vertex_count == 4);
            CHECK(m.index_first == 0 && m.index_count == 6);
            CHECK(m.bounds_min[0] == -1.0F && m.bounds_min[1] == -0.5F && m.bounds_min[2] == -0.25F);
            CHECK(m.bounds_max[0] == 0.0F && m.bounds_max[1] == 0.5F && m.bounds_max[2] == 0.25F);
            CHECK(m.bytes == 4u * 48u + 6u * 4u);
            CHECK(m.submeshes.size() == 2);
            CHECK(m.submeshes[0].first_index == 0 && m.submeshes[0].index_count == 3 && m.submeshes[0].material == 0);
            CHECK(m.submeshes[1].first_index == 3 && m.submeshes[1].index_count == 3 && m.submeshes[1].material == 1);
        }
        /* 网格 1：单个 material=1 等价于覆盖全网格的 submesh；AABB 只按本切片计算 */
        {
            const BatchMeshSpec& m = out.meshes[1];
            CHECK(m.name == "prop");
            CHECK(m.vertex_first == 4 && m.vertex_count == 4);
            CHECK(m.index_first == 6 && m.index_count == 6);
            CHECK(m.bounds_min[0] == 1.0F && m.bounds_min[1] == 2.0F && m.bounds_min[2] == 0.0F);
            CHECK(m.bounds_max[0] == 3.0F && m.bounds_max[1] == 4.0F && m.bounds_max[2] == 1.0F);
            CHECK(m.submeshes.size() == 1);
            CHECK(m.submeshes[0].first_index == 0 && m.submeshes[0].index_count == 6 && m.submeshes[0].material == 1);
        }
    }
    /* ---- 材质默认值、枚举整数形式、double_sided → side 推导 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        const std::string spec = R"JSON({
          "materials": [
            {},
            {"double_sided":true},
            {"double_sided":true,"side":"front"},
            {"alpha_mode":2,"shading_model":9,"side":1,"double_sided":false,"flat_shading":true},
            {"alpha_mode":"blend","shading_model":"physical","side":"double"},
            {"shading_model":"lambert"}, {"shading_model":"phong"}, {"shading_model":"toon"},
            {"shading_model":"normal"}, {"shading_model":"matcap"}, {"shading_model":"depth"},
            {"shading_model":"shadow"}, {"shading_model":"standard"}
          ],
          "meshes": [{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]
        })JSON";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out));
        CHECK(out.materials.size() == 13);
        {
            const BatchMaterialSpec& m = out.materials[0];
            CHECK(m.name.empty());
            CHECK(m.base_color[0] == 1.0F && m.base_color[1] == 1.0F && m.base_color[2] == 1.0F && m.base_color[3] == 1.0F);
            CHECK(m.metallic == 0.0F && m.roughness == 0.5F);
            CHECK(m.emissive[0] == 0.0F && m.emissive[1] == 0.0F && m.emissive[2] == 0.0F);
            CHECK(m.emissive_intensity == 1.0F);
            CHECK(m.alpha_mode == 0 && m.alpha_cutoff == 0.5F);
            CHECK(!m.double_sided && m.side == 0);       /* 缺省 side = front */
            CHECK(m.shading_model == 0 && m.opacity == 1.0F);
            CHECK(m.clearcoat == 0.0F && m.clearcoat_roughness == 0.03F);
            CHECK(m.transmission == 0.0F && m.ior == 1.5F && m.env_intensity == 1.0F);
            CHECK(m.normal_scale == 1.0F && m.occlusion_strength == 1.0F);
            CHECK(m.shininess == 30.0F && m.specular[0] == 1.0F && m.specular[1] == 1.0F && m.specular[2] == 1.0F);
            CHECK(m.specular_intensity == 1.0F);
            CHECK(m.uv_scale[0] == 1.0F && m.uv_scale[1] == 1.0F && m.uv_offset[0] == 0.0F && m.uv_offset[1] == 0.0F);
            CHECK(m.normal_uv_scale[0] == 1.0F && m.normal_uv_scale[1] == 1.0F &&
                  m.normal_uv_offset[0] == 0.0F && m.normal_uv_offset[1] == 0.0F);
            CHECK(!m.flat_shading);
            CHECK(m.base_color_texture.empty() && m.metallic_roughness_texture.empty() &&
                  m.normal_texture.empty() && m.occlusion_texture.empty() && m.emissive_texture.empty());
        }
        CHECK(out.materials[1].double_sided && out.materials[1].side == 2);       /* true → double */
        CHECK(out.materials[2].double_sided && out.materials[2].side == 0);       /* 显式 side 覆盖 */
        CHECK(out.materials[3].alpha_mode == 2 && out.materials[3].shading_model == 9 &&
              out.materials[3].side == 1 && !out.materials[3].double_sided && out.materials[3].flat_shading);
        CHECK(out.materials[4].alpha_mode == 2 && out.materials[4].shading_model == 1 && out.materials[4].side == 2);
        CHECK(out.materials[5].shading_model == 3 && out.materials[6].shading_model == 4 &&
              out.materials[7].shading_model == 5 && out.materials[8].shading_model == 6 &&
              out.materials[9].shading_model == 7 && out.materials[10].shading_model == 8 &&
              out.materials[11].shading_model == 9 && out.materials[12].shading_model == 0);
        CHECK(out.meshes[0].submeshes.empty());       /* 未给 material/submeshes → 旧单 draw 路径 */
    }
    /* ---- 材质归一化：side=double 同步 double_sided；transmission 强制 BLEND/压 opacity/保留 MASK 镂空 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        const std::string spec = R"JSON({
          "materials": [
            {"side":"double"},
            {"transmission":0.8},
            {"alpha_mode":"mask","alpha_cutoff":0.25,"transmission":0.5},
            {"transmission":0.5,"opacity":0.2},
            {"alpha_mode":"mask","alpha_cutoff":0.25}
          ],
          "meshes": [{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]
        })JSON";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out));
        CHECK(out.materials.size() == 5);
        if (out.materials.size() == 5) {
            CHECK(out.materials[0].side == 2 && out.materials[0].double_sided);      /* explicit double → flags */
            CHECK(out.materials[1].alpha_mode == 2 && !out.materials[1].alpha_mask_in_blend);
            CHECK(std::fabs(out.materials[1].opacity - 0.32F) < 1e-5F);              /* 1 - 0.85*0.8 */
            CHECK(out.materials[2].alpha_mode == 2 && out.materials[2].alpha_mask_in_blend &&   /* MASK 保留镂空 */
                  out.materials[2].alpha_cutoff == 0.25F);
            CHECK(std::fabs(out.materials[2].opacity - 0.575F) < 1e-5F);             /* 1 - 0.85*0.5 */
            CHECK(out.materials[3].alpha_mode == 2 && std::fabs(out.materials[3].opacity - 0.2F) < 1e-5F);
            CHECK(out.materials[4].alpha_mode == 1 && !out.materials[4].alpha_mask_in_blend &&
                  out.materials[4].opacity == 1.0F);                                  /* 无 transmission 不改 MASK */
        }
    }
    /* ---- mesh.material=-1（回退节点材质）保留旧整网格单 draw；省略 materials 且全部 -1 的 submesh 合法 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib,
                          R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":-1}]})",
                          &out));
        CHECK(out.materials.empty());
        CHECK(out.meshes.size() == 1 && out.meshes[0].submeshes.empty());
        CHECK(parse_batch(vb, ib,
                          R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                               "submeshes":[{"first_index":0,"index_count":3,"material":-1},
                                            {"first_index":3,"index_count":3,"material":-1}]}]})",
                          &out));
        CHECK(out.materials.empty());
        CHECK(out.meshes[0].submeshes.size() == 2);
        CHECK(out.meshes[0].submeshes[0].material == -1 && out.meshes[0].submeshes[1].material == -1);
        CHECK(out.total_submeshes == 2);
    }
    /* ---- 切片可相邻/留空隙；拼接缓冲的未用字节不参与校验、不计预算；多网格可引用同一切片 ---- */
    {
        std::vector<uint8_t> quad_ib;
        std::vector<uint8_t> quad_vb = sample_quad(quad_ib);
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::vector<uint8_t> vb2;
        push_vertex(vb2, nan, nan, nan);                  /* 未引用间隙顶点：NaN 也不影响 */
        vb2.insert(vb2.end(), quad_vb.begin(), quad_vb.end());
        vb2.push_back(0xAA); vb2.push_back(0xBB);          /* 尾部未用字节（非 48 倍数） */
        std::vector<uint8_t> ib2;
        push_index(ib2, 0); push_index(ib2, 1); push_index(ib2, 2);   /* 未引用间隙索引 */
        ib2.insert(ib2.end(), quad_ib.begin(), quad_ib.end());
        ib2.push_back(0xCC);                               /* 尾部未用字节（非 4 倍数） */
        MeshBatchSpec out;
        CHECK(parse_batch(vb2, ib2,
                          R"({"meshes":[{"vertex_first":1,"vertex_count":4,"index_first":3,"index_count":6}]})",
                          &out));
        CHECK(out.total_vertices == 4 && out.total_indices == 6);
        CHECK(out.total_bytes == 4u * 48u + 6u * 4u);
        CHECK(out.meshes[0].bounds_min[0] == -1.0F && out.meshes[0].bounds_min[2] == -4.0F);
        CHECK(out.meshes[0].bounds_max[0] == 2.0F && out.meshes[0].bounds_max[2] == 0.25F);
    }
    /* ---- 限额：256 材质/256 网格/256 submesh 通过，超出拒绝 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        MeshBatchSpec out;
        const std::string mat256 = R"({"materials":)" + repeat_join("{}", 256) +
            R"(,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        CHECK(parse_batch(vb, ib, mat256, &out));
        CHECK(out.materials.size() == 256);
        const std::string mat257 = R"({"materials":)" + repeat_join("{}", 257) +
            R"(,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        CHECK(batch_rejects(vb, ib, mat257));
        const std::string mesh_obj = R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6})";
        const std::string mesh256 = R"({"meshes":)" + repeat_join(mesh_obj, 256) + "}";
        CHECK(parse_batch(vb, ib, mesh256, &out));
        CHECK(out.meshes.size() == 256);
        const std::string mesh257 = R"({"meshes":)" + repeat_join(mesh_obj, 257) + "}";
        CHECK(batch_rejects(vb, ib, mesh257));
    }
    {
        /* 256 个 submesh（768 索引 / 3 顶点）通过；257 个拒绝。 */
        std::vector<uint8_t> vb;
        push_vertex(vb, 0.0F, 0.0F, 0.0F);
        push_vertex(vb, 1.0F, 0.0F, 0.0F);
        push_vertex(vb, 0.0F, 1.0F, 0.0F);
        std::vector<uint8_t> ib;
        for (int i = 0; i < 256 * 3; ++i) push_index(ib, (uint32_t)(i % 3));
        std::string subs;
        for (int i = 0; i < 256; ++i) {
            if (i) subs += ',';
            subs += "{\"first_index\":" + std::to_string(i * 3) + ",\"index_count\":3,\"material\":-1}";
        }
        const std::string spec =
            "{\"meshes\":[{\"vertex_first\":0,\"vertex_count\":3,\"index_first\":0,\"index_count\":768,\"submeshes\":[" +
            subs + "]}]}";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out));
        CHECK(out.meshes.size() == 1 && out.meshes[0].submeshes.size() == 256);
        CHECK(out.total_submeshes == 256 && out.total_indices == 768);
        const std::string spec257 =
            "{\"meshes\":[{\"vertex_first\":0,\"vertex_count\":3,\"index_first\":0,\"index_count\":768,\"submeshes\":[" +
            subs + ",{\"first_index\":768,\"index_count\":3,\"material\":-1}]}]}";
        CHECK(batch_rejects(vb, ib, spec257));
    }

    /* ====================== 顶点布局 1/2/3（蒙皮）与 morph ====================== */
    /* ---- 布局常量：stride / 蒙皮判定 / morph 常量 ---- */
    {
        CHECK(mesh_upload_vertex_stride(0) == 48 && mesh_upload_vertex_stride(1) == 56 &&
              mesh_upload_vertex_stride(2) == 72 && mesh_upload_vertex_stride(3) == 80);
        CHECK(mesh_upload_vertex_stride(-1) == 0 && mesh_upload_vertex_stride(4) == 0);
        CHECK(mesh_upload_layout_skinned(2) && mesh_upload_layout_skinned(3));
        CHECK(!mesh_upload_layout_skinned(0) && !mesh_upload_layout_skinned(1));
        CHECK(mesh_upload_layout_base_bytes(0) == 48 && mesh_upload_layout_base_bytes(1) == 56 &&
              mesh_upload_layout_base_bytes(2) == 48 && mesh_upload_layout_base_bytes(3) == 56);
        CHECK(kMeshUploadMorphStride == 32 && kMeshUploadMaxMorphTargets == 8);
    }
    /* ---- 布局 1（56B）：pos3|nor3|color4|uv0|uv1；bounds 取 pos；chunk 额外分量也校验 ---- */
    {
        std::vector<uint8_t> vb;
        push_vertex_56(vb, -1.0F, -0.5F, 0.25F);
        push_vertex_56(vb, 1.0F, -0.5F, 0.25F);
        push_vertex_56(vb, 1.0F, 0.5F, 0.25F);
        push_vertex_56(vb, -1.0F, 0.5F, -0.25F);
        std::vector<uint8_t> ib;
        push_index(ib, 0); push_index(ib, 1); push_index(ib, 2);
        push_index(ib, 0); push_index(ib, 2); push_index(ib, 3);
        const std::string spec = R"({"vertex_layout":1,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out));
        CHECK(out.vertex_layout == 1 && out.meshes.size() == 1);
        if (out.meshes.size() == 1) {
            const BatchMeshSpec& m = out.meshes[0];
            CHECK(m.vertex_layout == 1);
            CHECK(m.bytes == 4u * 56u + 6u * 4u);
            CHECK(m.max_joint == 0);
            CHECK(m.bounds_min[0] == -1.0F && m.bounds_min[1] == -0.5F && m.bounds_min[2] == -0.25F);
            CHECK(m.bounds_max[0] == 1.0F && m.bounds_max[1] == 0.5F && m.bounds_max[2] == 0.25F);
            CHECK(!m.morph.present && m.morph.bytes == 0);
        }
        CHECK(out.total_bytes == 4u * 56u + 6u * 4u);
        CHECK(out.total_vertices == 4 && out.total_indices == 6 && out.total_morph_meshes == 0);
        /* 48B 缓冲按布局 1 解释（192 不是 56 的倍数）→ 拒绝 */
        {
            std::vector<uint8_t> ib48;
            std::vector<uint8_t> vb48 = sample_quad(ib48);
            CHECK(batch_rejects(vb48, ib48, spec));
            RuntimeMeshUploadInfo info;
            CHECK(!validate_mesh_upload_layout(vb48.data(), vb48.size(), ib48.data(), ib48.size(), 1, &info, nullptr));
        }
        /* 布局 1 的额外分量（color/uv1）任何 NaN/超限都要拒绝 */
        {
            std::vector<uint8_t> bad = vb;
            const float nan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(bad.data() + 56 + 52, &nan, 4);          /* 顶点 1 的 float[13]（uv1.y） */
            CHECK(batch_rejects(bad, ib, spec));
            bad = vb;
            const float huge = 2.0F * kMeshUploadRangeLimit;
            std::memcpy(bad.data() + 24, &huge, 4);              /* 顶点 0 color.r */
            CHECK(batch_rejects(bad, ib, spec));
            bad = ib;
            bad[0] = 4;                                          /* 索引仍须 < 本网格 vertex_count */
            CHECK(batch_rejects(vb, bad, spec));
        }
    }
    /* ---- 布局 2（72B）：蒙皮权重非负/和>0、上传副本归一化、max_joint、bounds 取 pos ---- */
    {
        std::vector<uint8_t> vb;
        push_vertex_72(vb, -1.0F, -0.5F, 0.25F, 0, 1, 4, 7, 1.0F, 3.0F, 0.0F, 0.0F);
        push_vertex_72(vb, 1.0F, -0.5F, 0.25F, 2, 3, 5, 8, 0.5F, 0.5F, 0.0F, 0.0F);
        push_vertex_72(vb, 1.0F, 0.5F, 0.25F, 6, 9, 10, 11, 2.0F, 2.0F, 0.0F, 0.0F);
        push_vertex_72(vb, -1.0F, 0.5F, -0.25F, 12, 13, 14, 15, 1.0F, 0.0F, 0.0F, 0.0F);
        std::vector<uint8_t> ib;
        push_index(ib, 0); push_index(ib, 1); push_index(ib, 2);
        push_index(ib, 0); push_index(ib, 2); push_index(ib, 3);
        const std::string spec = R"({"vertex_layout":2,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out));
        CHECK(out.vertex_layout == 2 && out.meshes.size() == 1);
        if (out.meshes.size() == 1) {
            const BatchMeshSpec& m = out.meshes[0];
            CHECK(m.vertex_layout == 2);
            CHECK(m.max_joint == 15);
            CHECK(m.bytes == 4u * 72u + 6u * 4u);
            CHECK(m.bounds_min[0] == -1.0F && m.bounds_min[1] == -0.5F && m.bounds_min[2] == -0.25F);
            CHECK(m.bounds_max[0] == 1.0F && m.bounds_max[1] == 0.5F && m.bounds_max[2] == 0.25F);
        }
        CHECK(out.total_bytes == 4u * 72u + 6u * 4u);
        RuntimeMeshUploadInfo info;
        CHECK(validate_mesh_upload_layout(vb.data(), vb.size(), ib.data(), ib.size(), 2, &info));
        CHECK(info.vertex_layout == 2 && info.max_joint == 15);
        CHECK(info.vertex_count == 4 && info.index_count == 6);
        CHECK(!validate_mesh_upload_layout(vb.data(), vb.size(), ib.data(), ib.size(), 1, &info));
        CHECK(!validate_mesh_upload_layout(vb.data(), vb.size(), ib.data(), ib.size(), 4, &info));
        /* 上传副本：权重归一化，基础块/joints 不变 */
        std::vector<uint8_t> norm;
        CHECK(normalize_mesh_upload_weights(vb.data(), vb.size(), 2, norm));
        CHECK(norm.size() == vb.size());
        if (norm.size() == vb.size()) {
            float w[4];
            std::memcpy(w, norm.data() + 56, sizeof w);          /* 顶点 0：1/4, 3/4 */
            CHECK(std::fabs(w[0] - 0.25F) < 1e-6F && std::fabs(w[1] - 0.75F) < 1e-6F &&
                  w[2] == 0.0F && w[3] == 0.0F);
            std::memcpy(w, norm.data() + 72 + 56, sizeof w);     /* 顶点 1：0.5, 0.5 */
            CHECK(std::fabs(w[0] - 0.5F) < 1e-6F && std::fabs(w[1] - 0.5F) < 1e-6F &&
                  w[2] == 0.0F && w[3] == 0.0F);
            std::memcpy(w, norm.data() + 144 + 56, sizeof w);    /* 顶点 2：2,2 → 0.5,0.5 */
            CHECK(std::fabs(w[0] - 0.5F) < 1e-6F && std::fabs(w[1] - 0.5F) < 1e-6F);
            CHECK(std::memcmp(norm.data(), vb.data(), 48) == 0);          /* 基础块不变 */
            CHECK(std::memcmp(norm.data() + 48, vb.data() + 48, 8) == 0); /* joints 不变 */
        }
        {
            std::vector<uint8_t> ib0;
            std::vector<uint8_t> vb0 = sample_quad(ib0);
            std::vector<uint8_t> copy0;
            CHECK(normalize_mesh_upload_weights(vb0.data(), vb0.size(), 0, copy0));
            CHECK(copy0 == vb0);                                  /* 布局 0 等价整段复制 */
            CHECK(!normalize_mesh_upload_weights(vb0.data(), vb0.size(), 9, copy0));
        }
        /* 权重非法：全零/负数/NaN/Inf → 解析拒绝；归一化 helper 也拒绝 */
        {
            std::vector<uint8_t> bad = vb;
            for (int k = 0; k < 4; ++k) {
                const float zero = 0.0F;
                std::memcpy(bad.data() + 56 + k * 4, &zero, 4);
            }
            CHECK(batch_rejects(bad, ib, spec));
            std::vector<uint8_t> n;
            CHECK(!normalize_mesh_upload_weights(bad.data(), bad.size(), 2, n));
            const float neg = -0.5F;
            bad = vb;
            std::memcpy(bad.data() + 56, &neg, 4);
            CHECK(batch_rejects(bad, ib, spec));
            const float nan = std::numeric_limits<float>::quiet_NaN();
            bad = vb;
            std::memcpy(bad.data() + 72 + 56, &nan, 4);           /* 顶点 1 w0 */
            CHECK(batch_rejects(bad, ib, spec));
            const float inf = std::numeric_limits<float>::infinity();
            bad = vb;
            std::memcpy(bad.data() + 144 + 56, &inf, 4);          /* 顶点 2 w0 */
            CHECK(batch_rejects(bad, ib, spec));
            bad = vb;
            std::memcpy(bad.data() + 12, &nan, 4);                /* 顶点 0 normal.x */
            CHECK(batch_rejects(bad, ib, spec));
            const float huge = 2.0F * kMeshUploadRangeLimit;
            bad = vb;
            std::memcpy(bad.data(), &huge, 4);                    /* 顶点 0 pos.x */
            CHECK(batch_rejects(bad, ib, spec));
        }
        /* 极大但有限的权重：归一化用 double 求和，避免 float 和溢出 */
        {
            std::vector<uint8_t> vbh;
            push_vertex_72(vbh, 0, 0, 0, 0, 0, 0, 0, 3.0e38F, 3.0e38F, 0.0F, 0.0F);
            push_vertex_72(vbh, 1, 0, 0, 0, 0, 0, 0, 1.0F, 0.0F, 0.0F, 0.0F);
            push_vertex_72(vbh, 0, 1, 0, 0, 0, 0, 0, 1.0F, 0.0F, 0.0F, 0.0F);
            std::vector<uint8_t> ibt;
            push_index(ibt, 0); push_index(ibt, 1); push_index(ibt, 2);
            MeshBatchSpec oh;
            CHECK(parse_batch(vbh, ibt,
                              R"({"vertex_layout":2,"meshes":[{"vertex_first":0,"vertex_count":3,"index_first":0,"index_count":3}]})",
                              &oh));
            std::vector<uint8_t> nh;
            CHECK(normalize_mesh_upload_weights(vbh.data(), vbh.size(), 2, nh));
            float wh[4];
            std::memcpy(wh, nh.data() + 56, sizeof wh);
            CHECK(std::fabs(wh[0] - 0.5F) < 1e-6F && std::fabs(wh[1] - 0.5F) < 1e-6F);
        }
        /* max_joint 上限：255 合法；256/65535 必须拒绝（gfx palette 只有 256 个 mat4，越界会塌缩） */
        {
            std::vector<uint8_t> vbj;
            push_vertex_72(vbj, 0, 0, 0, 255, 0, 0, 0, 1, 0, 0, 0);
            push_vertex_72(vbj, 1, 0, 0, 0, 2, 3, 4, 0, 1, 0, 0);
            push_vertex_72(vbj, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0);
            std::vector<uint8_t> ibj;
            push_index(ibj, 0); push_index(ibj, 1); push_index(ibj, 2);
            MeshBatchSpec oj;
            CHECK(parse_batch(vbj, ibj,
                              R"({"vertex_layout":2,"meshes":[{"vertex_first":0,"vertex_count":3,"index_first":0,"index_count":3}]})",
                              &oj));
            CHECK(oj.meshes.size() == 1 && oj.meshes[0].max_joint == 255);
            for (int bad_joint : { 256, 65535 }) {
                std::vector<uint8_t> vbb;
                push_vertex_72(vbb, 0, 0, 0, (uint16_t)bad_joint, 0, 0, 0, 1, 0, 0, 0);
                push_vertex_72(vbb, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0);
                push_vertex_72(vbb, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0);
                CHECK(batch_rejects(vbb, ibj,
                                    R"({"vertex_layout":2,"meshes":[{"vertex_first":0,"vertex_count":3,"index_first":0,"index_count":3}]})"));
            }
        }
    }
    /* ---- 布局 3（80B）：56B 基础 + joints/weights；归一化偏移在 64B ---- */
    {
        std::vector<uint8_t> vb;
        push_vertex_80(vb, -1.0F, -0.5F, 0.25F, 0, 2, 5, 9, 2.0F, 6.0F, 0.0F, 0.0F);
        push_vertex_80(vb, 1.0F, -0.5F, 0.25F, 10, 11, 12, 13, 0.0F, 0.0F, 4.0F, 4.0F);
        push_vertex_80(vb, 1.0F, 0.5F, 0.25F, 1, 1, 1, 1, 1.0F, 0.0F, 0.0F, 0.0F);
        push_vertex_80(vb, -1.0F, 0.5F, -0.25F, 3, 4, 5, 6, 1.0F, 3.0F, 0.0F, 0.0F);
        std::vector<uint8_t> ib;
        push_index(ib, 0); push_index(ib, 1); push_index(ib, 2);
        push_index(ib, 0); push_index(ib, 2); push_index(ib, 3);
        const std::string spec = R"({"vertex_layout":3,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out));
        CHECK(out.vertex_layout == 3 && out.meshes.size() == 1);
        if (out.meshes.size() == 1) {
            const BatchMeshSpec& m = out.meshes[0];
            CHECK(m.vertex_layout == 3 && m.max_joint == 13);
            CHECK(m.bytes == 4u * 80u + 6u * 4u);
            CHECK(m.bounds_min[0] == -1.0F && m.bounds_min[1] == -0.5F && m.bounds_min[2] == -0.25F);
            CHECK(m.bounds_max[0] == 1.0F && m.bounds_max[1] == 0.5F && m.bounds_max[2] == 0.25F);
        }
        CHECK(out.total_bytes == 4u * 80u + 6u * 4u);
        RuntimeMeshUploadInfo info;
        CHECK(validate_mesh_upload_layout(vb.data(), vb.size(), ib.data(), ib.size(), 3, &info));
        CHECK(info.vertex_layout == 3 && info.max_joint == 13);
        CHECK(!validate_mesh_upload_layout(vb.data(), vb.size(), ib.data(), ib.size(), 2, &info));
        std::vector<uint8_t> norm;
        CHECK(normalize_mesh_upload_weights(vb.data(), vb.size(), 3, norm));
        CHECK(norm.size() == vb.size());
        if (norm.size() == vb.size()) {
            float w[4];
            std::memcpy(w, norm.data() + 64, sizeof w);           /* 顶点 0：2,6 → .25,.75 */
            CHECK(std::fabs(w[0] - 0.25F) < 1e-6F && std::fabs(w[1] - 0.75F) < 1e-6F &&
                  w[2] == 0.0F && w[3] == 0.0F);
            std::memcpy(w, norm.data() + 80 + 64, sizeof w);      /* 顶点 1：4,4 → .5,.5 */
            CHECK(w[0] == 0.0F && w[1] == 0.0F && std::fabs(w[2] - 0.5F) < 1e-6F &&
                  std::fabs(w[3] - 0.5F) < 1e-6F);
            CHECK(std::memcmp(norm.data(), vb.data(), 56) == 0);          /* 布局 1 基础块不变 */
            CHECK(std::memcmp(norm.data() + 56, vb.data() + 56, 8) == 0); /* joints 不变 */
        }
        {
            std::vector<uint8_t> bad = vb;
            const float nan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(bad.data() + 24, &nan, 4);                /* 顶点 0 color.r */
            CHECK(batch_rejects(bad, ib, spec));
            bad = vb;
            std::memcpy(bad.data() + 64, &nan, 4);                /* 顶点 0 w0 */
            CHECK(batch_rejects(bad, ib, spec));
            const float neg = -1.0F;
            bad = vb;
            std::memcpy(bad.data() + 64, &neg, 4);
            CHECK(batch_rejects(bad, ib, spec));
            const float huge = 2.0F * kMeshUploadRangeLimit;
            bad = vb;
            std::memcpy(bad.data(), &huge, 4);
            CHECK(batch_rejects(bad, ib, spec));
        }
    }
    /* ---- vertex_layout 非法值拒绝；缺省 0 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        auto rej = [&](const std::string& lv, const char* what) {
            std::string e;
            const std::string spec = R"({"vertex_layout":)" + lv +
                R"(,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
            const bool rejected = batch_rejects(vb, ib, spec, &e);
            if (!rejected) std::print("FAIL vertex_layout should reject: {}\n", what);
            CHECK(rejected);
            CHECK(!e.empty());
        };
        rej("4", "layout 4");
        rej("-1", "layout -1");
        rej("1.5", "layout 小数");
        rej("\"1\"", "layout 字符串");
        rej("null", "layout null");
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib,
                          R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})",
                          &out));
        CHECK(out.vertex_layout == 0 && out.meshes[0].vertex_layout == 0);
        CHECK(out.meshes[0].max_joint == 0 && !out.meshes[0].morph.present);
        CHECK(out.total_morph_meshes == 0 && out.total_morph_bytes == 0);
    }

    /* ---- morph：偏移/长度/默认权重/法线自动检测/预算（layout 0 与 2；多 mesh 偏移累加）---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        /* byte_first=16、2 个 target、默认权重 [0.5,0.25]；数据法线非零 → 自动置 flags bit0 */
        std::vector<uint8_t> mb = make_quad_morphs(2, true, 16);
        const std::string spec = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
            "morph":{"byte_first":16,"target_count":2,"default_weights":[0.5,0.25]}}]})";
        MeshBatchSpec out;
        CHECK(parse_batch(vb, ib, spec, &out, nullptr, mb));
        CHECK(out.meshes.size() == 1);
        if (out.meshes.size() == 1) {
            const BatchMeshSpec& m = out.meshes[0];
            CHECK(m.morph.present && m.morph.target_count == 2 && m.morph.byte_first == 16);
            CHECK(m.morph.flags == 1);                            /* 数据里法线非零 → 自动置位 */
            CHECK(m.morph.default_weights.size() == 2 &&
                  m.morph.default_weights[0] == 0.5F && m.morph.default_weights[1] == 0.25F);
            CHECK(m.morph.bytes == 2u * 4u * 32u);
            CHECK(m.bytes == 4u * 48u + 6u * 4u + 256u);
            CHECK(m.max_joint == 0);
        }
        CHECK(out.total_morph_meshes == 1 && out.total_morph_bytes == 256);
        CHECK(out.total_bytes == 4u * 48u + 6u * 4u + 256u);
        CHECK(out.total_vertices == 4 && out.total_indices == 6);
        /* 缺省：byte_first=0、default_weights 全 0、无 normal → flags 0 */
        {
            std::vector<uint8_t> mb0 = make_quad_morphs(1, false, 0);
            const std::string s0 = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"target_count":1}}]})";
            MeshBatchSpec o0;
            CHECK(parse_batch(vb, ib, s0, &o0, nullptr, mb0));
            CHECK(o0.meshes[0].morph.present && o0.meshes[0].morph.byte_first == 0);
            CHECK(o0.meshes[0].morph.flags == 0);
            CHECK(o0.meshes[0].morph.default_weights.size() == 1 &&
                  o0.meshes[0].morph.default_weights[0] == 0.0F);
            CHECK(o0.total_morph_bytes == 1u * 4u * 32u);
        }
        /* 显式 flags=1（数据法线全 0 也保留）；default_weights 长度不符拒绝、有限负值可接受 */
        {
            std::vector<uint8_t> mb0 = make_quad_morphs(1, false, 0);
            const std::string bad_len = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"target_count":1,"flags":1,"default_weights":[-0.5,0.25]}}]})";
            CHECK(batch_rejects(vb, ib, bad_len, nullptr, mb0));
            const std::string ok = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"target_count":1,"flags":1,"default_weights":[-0.5]}}]})";
            MeshBatchSpec o1;
            CHECK(parse_batch(vb, ib, ok, &o1, nullptr, mb0));
            CHECK(o1.meshes[0].morph.flags == 1 && o1.meshes[0].morph.default_weights[0] == -0.5F);
        }
        /* target 上限 8；9 拒绝 */
        {
            std::vector<uint8_t> mb8 = make_quad_morphs(8, false, 0);
            const std::string s8 = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"target_count":8}}]})";
            MeshBatchSpec o8;
            CHECK(parse_batch(vb, ib, s8, &o8, nullptr, mb8));
            CHECK(o8.meshes[0].morph.target_count == 8 && o8.meshes[0].morph.bytes == 8u * 4u * 32u);
            CHECK(o8.total_bytes == 4u * 48u + 6u * 4u + 8u * 4u * 32u);
            const std::string s9 = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"target_count":9}}]})";
            CHECK(batch_rejects(vb, ib, s9, nullptr, mb8));
        }
        /* morphs 尾部未用字节：不校验、不计入预算 */
        {
            std::vector<uint8_t> padded = mb;
            padded.insert(padded.end(), 64, 0xCC);
            const std::string sp = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"byte_first":16,"target_count":2}}]})";
            MeshBatchSpec op;
            CHECK(parse_batch(vb, ib, sp, &op, nullptr, padded));
            CHECK(op.total_bytes == 4u * 48u + 6u * 4u + 256u);
            CHECK(op.total_morph_bytes == 256);
            CHECK(op.meshes[0].morph.default_weights[0] == 0.0F &&
                  op.meshes[0].morph.default_weights[1] == 0.0F);
        }
        /* 布局 2 + morph：bytes = 72B/顶点 + 32B/目标/顶点（morph 计入预算） */
        {
            std::vector<uint8_t> vb2;
            push_vertex_72(vb2, -1, -0.5, 0.25, 1, 2, 3, 4, 1, 1, 0, 0);
            push_vertex_72(vb2, 1, -0.5, 0.25, 1, 2, 3, 4, 1, 1, 0, 0);
            push_vertex_72(vb2, 1, 0.5, 0.25, 1, 2, 3, 4, 1, 1, 0, 0);
            push_vertex_72(vb2, -1, 0.5, -0.25, 1, 2, 3, 4, 1, 1, 0, 0);
            std::vector<uint8_t> mb2 = make_quad_morphs(2, false, 0);
            const std::string sm = R"({"vertex_layout":2,"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"target_count":2,"default_weights":[1.0,0.0]}}]})";
            MeshBatchSpec om;
            CHECK(parse_batch(vb2, ib, sm, &om, nullptr, mb2));
            CHECK(om.vertex_layout == 2);
            CHECK(om.meshes[0].vertex_layout == 2 && om.meshes[0].max_joint == 4);
            CHECK(om.meshes[0].morph.flags == 0 && om.meshes[0].morph.target_count == 2);
            CHECK(om.meshes[0].bytes == 4u * 72u + 6u * 4u + 2u * 4u * 32u);
            CHECK(om.total_bytes == om.meshes[0].bytes);
            CHECK(om.total_morph_meshes == 1 && om.total_morph_bytes == 256);
        }
        /* 不要求 4B 对齐：byte_first=3 的 morphs 同样可读（内部逐行 memcpy） */
        {
            std::vector<uint8_t> mu = make_quad_morphs(2, true, 3);
            const std::string su = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                "morph":{"byte_first":3,"target_count":2}}]})";
            MeshBatchSpec ou;
            CHECK(parse_batch(vb, ib, su, &ou, nullptr, mu));
            CHECK(ou.meshes[0].morph.byte_first == 3 && ou.meshes[0].morph.flags == 1);
            CHECK(ou.meshes[0].bytes == 4u * 48u + 6u * 4u + 256u);
        }
        /* 两个 mesh 各自的 morph 偏移/大小累加；第三个无 morph 不建条目 */
        {
            std::vector<uint8_t> ibp;
            std::vector<uint8_t> vbp = make_pair_quads(ibp);
            std::vector<uint8_t> mbp;
            for (int v = 0; v < 4; ++v) push_morph_row(mbp, 1, 2, 3, 0, 0, 0);       /* mesh0: 1 target */
            for (int t = 0; t < 2; ++t)
                for (int v = 0; v < 4; ++v) push_morph_row(mbp, 4, 5, 6, 0.5F, 0.5F, 0.5F);  /* mesh1: 2 targets */
            const std::string sp = R"({"meshes":[
                {"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"morph":{"target_count":1}},
                {"vertex_first":4,"vertex_count":4,"index_first":6,"index_count":6,"morph":{"byte_first":128,"target_count":2}},
                {"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
            MeshBatchSpec op;
            CHECK(parse_batch(vbp, ibp, sp, &op, nullptr, mbp));
            CHECK(op.meshes.size() == 3);
            CHECK(op.meshes[0].morph.present && op.meshes[0].morph.byte_first == 0);
            CHECK(op.meshes[0].morph.flags == 0 && op.meshes[0].morph.bytes == 128);
            CHECK(op.meshes[1].morph.present && op.meshes[1].morph.byte_first == 128);
            CHECK(op.meshes[1].morph.flags == 1 && op.meshes[1].morph.bytes == 256);
            CHECK(!op.meshes[2].morph.present && op.meshes[2].morph.bytes == 0);
            CHECK(op.total_morph_meshes == 2 && op.total_morph_bytes == 384);
            CHECK(op.total_bytes == 3u * (4u * 48u + 6u * 4u) + 384u);
        }
    }
    /* ---- morph 校验失败：类型/范围/默认权重/偏移长度/增量非法/缺 morphs ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        std::vector<uint8_t> mb = make_quad_morphs(2, false, 0);
        auto rej = [&](const std::string& morph_json, const char* what) {
            std::string e;
            const std::string spec =
                R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"morph":)" +
                morph_json + "}]}";
            const bool rejected = batch_rejects(vb, ib, spec, &e, mb);
            if (!rejected) std::print("FAIL morph should reject: {}\n", what);
            CHECK(rejected);
            CHECK(!e.empty());
        };
        rej("5", "morph 非对象");
        rej("\"x\"", "morph 字符串");
        rej("[]", "morph 空数组");
        rej("{}", "morph 缺 target_count");
        rej(R"({"byte_first":0})", "缺 target_count 2");
        rej(R"({"target_count":0})", "target_count 0");
        rej(R"({"target_count":9})", "target_count 9");
        rej(R"({"target_count":-1})", "target_count 负");
        rej(R"({"target_count":1.5})", "target_count 小数");
        rej(R"({"target_count":"2"})", "target_count 字符串");
        rej(R"({"target_count":2,"byte_first":-1})", "byte_first 负");
        rej(R"({"target_count":2,"byte_first":1.5})", "byte_first 小数");
        rej(R"({"target_count":2,"byte_first":257})", "byte_first 越界");
        rej(R"({"target_count":2,"flags":2})", "flags bit1");
        rej(R"({"target_count":2,"flags":-1})", "flags 负");
        rej(R"({"target_count":2,"flags":1.5})", "flags 小数");
        rej(R"({"target_count":2,"default_weights":[1]})", "default_weights 长度短");
        rej(R"({"target_count":2,"default_weights":[1,0,0]})", "default_weights 长度长");
        rej(R"({"target_count":2,"default_weights":"x"})", "default_weights 非数组");
        rej(R"({"target_count":2,"default_weights":[1,1e999]})", "default_weights 非有限");
        /* 缺 morphs 缓冲 / 缓冲不足 / 恰好足够 */
        {
            MeshBatchSpec o;
            const std::string s = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"morph":{"target_count":1}}]})";
            CHECK(!parse_batch(vb, ib, s, &o));
            CHECK(batch_rejects(vb, ib, s, nullptr, std::vector<uint8_t>(127, 0)));
            CHECK(parse_batch(vb, ib, s, &o, nullptr, std::vector<uint8_t>(128, 0)));
        }
        /* 增量 8 个 float 全部校验（pos / normal / 两个 pad）：NaN 与超 ±1e6 均拒绝 */
        {
            const std::string s = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"morph":{"target_count":1}}]})";
            const float nan = std::numeric_limits<float>::quiet_NaN();
            const float inf = std::numeric_limits<float>::infinity();
            const float huge = 2.0F * kMeshUploadRangeLimit;
            for (int fi = 0; fi < 8; ++fi) {
                std::vector<uint8_t> bad = make_quad_morphs(1, false, 0);
                std::memcpy(bad.data() + fi * 4, &nan, 4);                    /* 顶点 0 target 0 float[fi] */
                CHECK(batch_rejects(vb, ib, s, nullptr, bad));
                bad = make_quad_morphs(1, false, 0);
                std::memcpy(bad.data() + 3u * 32u + fi * 4, &huge, 4);        /* 顶点 3 target 0 */
                CHECK(batch_rejects(vb, ib, s, nullptr, bad));
            }
            const std::string s2 = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"morph":{"target_count":2}}]})";
            std::vector<uint8_t> bad = make_quad_morphs(2, false, 0);
            std::memcpy(bad.data() + 7u * 32u + 4, &inf, 4);                  /* target 1 顶点 3 的 normal.x */
            CHECK(batch_rejects(vb, ib, s2, nullptr, bad));
        }
    }
    /* ---- 旧 3 参行为：无 morphs 参数（nullptr/0）仍接受无 morph 批次，morph 字段为空 ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = sample_quad(ib);
        const std::string spec = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        MeshBatchSpec out;
        CHECK(parse_mesh_batch(vb.data(), vb.size(), ib.data(), ib.size(),
                               reinterpret_cast<const uint8_t*>(spec.data()), spec.size(),
                               nullptr, 0, &out));
        CHECK(!out.meshes[0].morph.present && out.meshes[0].bytes == 4u * 48u + 6u * 4u);
        CHECK(out.total_bytes == 4u * 48u + 6u * 4u && out.total_morph_meshes == 0);
    }

    /* ---- 校验失败：JSON/字段/类型/范围/submesh 覆盖/几何；失败不写 out ---- */
    {
        std::vector<uint8_t> ib;
        std::vector<uint8_t> vb = make_pair_quads(ib);
        auto rej = [&](const std::string& spec, const char* what) {
            std::string e;
            const bool rejected = batch_rejects(vb, ib, spec, &e);
            if (!rejected) std::print("FAIL batch should reject: {}\n", what);
            CHECK(rejected);
            CHECK(!e.empty());
        };
        auto ok = [&](const std::string& spec, const char* what) {
            MeshBatchSpec out;
            const bool accepted = parse_batch(vb, ib, spec, &out);
            if (!accepted) std::print("FAIL batch should accept: {}\n", what);
            CHECK(accepted);
        };
        auto mat_spec = [](const std::string& body) {
            return std::string(R"({"materials":[)") + body +
                   R"(],"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
        };
        auto mesh_spec = [](const std::string& body) {
            return std::string(R"({"materials":[{}],"meshes":[)") + body + "]}";
        };
        /* JSON 形状 / 顶层 */
        rej("", "空 spec");
        rej("   ", "空白 spec");
        rej("{", "非法 JSON");
        rej(R"({"meshes":[})", "非法 JSON 2");
        rej("[]", "顶层数组");
        rej("42", "顶层数字");
        rej("\"x\"", "顶层字符串");
        rej("{}", "缺 meshes");
        rej(R"({"meshes":[]})", "meshes 为空");
        rej(R"({"meshes":5})", "meshes 非数组");
        rej(R"({"meshes":[1]})", "mesh 元素非对象");
        rej(R"({"materials":5,"meshes":[]})", "materials 非数组");
        rej(R"({"materials":{"x":1},"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})",
            "materials 非空对象");
        rej(R"({"materials":["x"],"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})",
            "material 元素字符串");
        /* mesh 字段缺失/类型/计数/切片 */
        rej(mesh_spec(R"({"vertex_first":0,"index_first":0,"index_count":6})"), "缺 vertex_count");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0})"), "缺 index_count");
        rej(mesh_spec(R"({"vertex_count":4,"index_first":0,"index_count":6})"), "缺 vertex_first");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_count":6})"), "缺 index_first");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":"4","index_first":0,"index_count":6})"), "vertex_count 字符串");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4.5,"index_first":0,"index_count":6})"), "vertex_count 非整数");
        rej(mesh_spec(R"({"vertex_first":-1,"vertex_count":4,"index_first":0,"index_count":6})"), "vertex_first 负数");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":4})"), "index_count 非 3 倍数");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":0})"), "index_count 0");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":2,"index_first":0,"index_count":6})"), "vertex_count 2");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":2000001,"index_first":0,"index_count":6})"), "vertex_count 超 2M");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6000003})"), "index_count 超 6M");
        rej(mesh_spec(R"({"vertex_first":5,"vertex_count":4,"index_first":0,"index_count":6})"), "顶点切片越界");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":9,"index_first":0,"index_count":6})"), "顶点切片越界 2");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":7,"index_count":6})"), "索引切片越界");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":15})"), "索引切片越界 2");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"name":5})"), "name 非字符串");
        /* 材质字段类型/枚举/范围/非有限数 */
        rej(mat_spec(R"({"metallic":1.5})"), "metallic 1.5");
        rej(mat_spec(R"({"metallic":-0.1})"), "metallic -0.1");
        rej(mat_spec(R"({"metallic":"0.5"})"), "metallic 字符串");
        rej(mat_spec(R"({"metallic":1e999})"), "metallic 非有限");
        rej(mat_spec(R"({"roughness":-0.1})"), "roughness -0.1");
        rej(mat_spec(R"({"roughness":1.1})"), "roughness 1.1");
        rej(mat_spec(R"({"roughness":1e999})"), "roughness 非有限");
        rej(mat_spec(R"({"base_color":[1,0,0]})"), "base_color 长度");
        rej(mat_spec(R"({"base_color":"red"})"), "base_color 非数组");
        rej(mat_spec(R"({"base_color":[1,0,0,1e999]})"), "base_color 非有限");
        rej(mat_spec(R"({"base_color":[1,0,"x",1]})"), "base_color 元素字符串");
        rej(mat_spec(R"({"alpha_mode":"Opaque"})"), "alpha_mode 大写");
        rej(mat_spec(R"({"alpha_mode":"foo"})"), "alpha_mode 未知");
        rej(mat_spec(R"({"alpha_mode":3})"), "alpha_mode 越界");
        rej(mat_spec(R"({"alpha_mode":1.5})"), "alpha_mode 非整数");
        rej(mat_spec(R"({"side":3})"), "side 越界");
        rej(mat_spec(R"({"side":"Double"})"), "side 大写");
        rej(mat_spec(R"({"side":-1})"), "side 负数");
        rej(mat_spec(R"({"shading_model":10})"), "shading_model 越界");
        rej(mat_spec(R"({"shading_model":"blinn"})"), "shading_model 未知");
        rej(mat_spec(R"({"double_sided":"yes"})"), "double_sided 字符串");
        rej(mat_spec(R"({"double_sided":2})"), "double_sided 数字 2");
        rej(mat_spec(R"({"flat_shading":2})"), "flat_shading 数字 2");
        rej(mat_spec(R"({"alpha_cutoff":1.5})"), "alpha_cutoff 越界");
        rej(mat_spec(R"({"opacity":1.1})"), "opacity 越界");
        rej(mat_spec(R"({"opacity":-0.1})"), "opacity 负数");
        rej(mat_spec(R"({"clearcoat":1.1})"), "clearcoat 越界");
        rej(mat_spec(R"({"clearcoat_roughness":1.1})"), "clearcoat_roughness 越界");
        rej(mat_spec(R"({"transmission":1.1})"), "transmission 越界");
        rej(mat_spec(R"({"ior":0})"), "ior 0");
        rej(mat_spec(R"({"ior":-1})"), "ior 负数");
        rej(mat_spec(R"({"env_intensity":-1})"), "env_intensity 负数");
        rej(mat_spec(R"({"occlusion_strength":1.1})"), "occlusion_strength 越界");
        rej(mat_spec(R"({"shininess":-1})"), "shininess 负数");
        rej(mat_spec(R"({"specular_intensity":-1})"), "specular_intensity 负数");
        rej(mat_spec(R"({"emissive_intensity":-1})"), "emissive_intensity 负数");
        rej(mat_spec(R"({"emissive":[0,0]})"), "emissive 长度");
        rej(mat_spec(R"({"specular":[1,1]})"), "specular 长度");
        rej(mat_spec(R"({"uv_scale":[1]})"), "uv_scale 长度");
        rej(mat_spec(R"({"uv_offset":[1]})"), "uv_offset 长度");
        rej(mat_spec(R"({"normal_uv_scale":[1]})"), "normal_uv_scale 长度");
        rej(mat_spec(R"({"normal_uv_offset":[1]})"), "normal_uv_offset 长度");
        rej(mat_spec(R"({"name":5})"), "材质 name 非字符串");
        rej(mat_spec(R"({"base_color_texture":5})"), "贴图路径非字符串");
        /* mesh.material 便捷写法与 submeshes 互斥/越界 */
        rej(R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":0}]})",
            "无 materials 时 material 0 越界");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":1})"),
            "mesh.material 越界");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":-2})"),
            "mesh.material -2");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":1.5})"),
            "mesh.material 小数");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":"0"})"),
            "mesh.material 字符串");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":0,
                           "submeshes":[{"first_index":0,"index_count":6,"material":0}]})"),
            "material 与 submeshes 同时出现");
        /* submesh 覆盖：必须按顺序连续覆盖全部 index_count */
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"submeshes":[]})"),
            "submeshes 为空");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"submeshes":5})"),
            "submeshes 非数组");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"submeshes":[1]})"),
            "submesh 非对象");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":3}]})"), "submesh 缺 material");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"material":0}]})"), "submesh 缺 index_count");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"index_count":6,"material":0}]})"), "submesh 缺 first_index");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":3,"material":1}]})"), "submesh material 越界");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":6,"material":-2}]})"), "submesh material -2");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":6,"material":0.5}]})"), "submesh material 小数");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":6,"material":"0"}]})"), "submesh material 字符串");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":3,"material":0}]})"), "submesh 未覆盖全部");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":3,"index_count":3,"material":0},
                                        {"first_index":0,"index_count":3,"material":0}]})"), "submesh 非顺序");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":3,"material":0},
                                        {"first_index":6,"index_count":3,"material":0}]})"), "submesh 有间隙");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":6,"material":0},
                                        {"first_index":3,"index_count":3,"material":0}]})"), "submesh 重叠");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":6,"material":0},
                                        {"first_index":6,"index_count":3,"material":0}]})"), "submesh 越界");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":0,"material":0}]})"), "submesh index_count 0");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":4,"material":0}]})"), "submesh index_count 非 3 倍数");
        rej(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                           "submeshes":[{"first_index":0,"index_count":3,"material":0},
                                        {"first_index":3,"index_count":4,"material":0}]})"),
            "submesh 第二项非 3 倍数");
        /* 允许的边界写法 */
        ok(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,
                         "submeshes":[{"first_index":0,"index_count":6,"material":-1}]})"),
           "单个 -1 submesh 覆盖全网格");
        ok(mesh_spec(R"({"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6,"material":0.0})"),
           "mesh.material 0.0 等价整数 0");
        ok(mat_spec(R"({"unknown":1,"base_color":[1,0,0,1]})"), "未知材质字段忽略");
        /* 几何非法：NaN / 超 ±1e6 / 索引越界（只校验本网格切片） */
        {
            std::vector<uint8_t> bad = vb;
            const float nan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(bad.data() + 12, &nan, 4);
            MeshBatchSpec out;
            CHECK(!parse_batch(bad, ib,
                               R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})",
                               &out));
        }
        {
            std::vector<uint8_t> bad = vb;
            const float huge = 2.0F * kMeshUploadRangeLimit;
            std::memcpy(bad.data(), &huge, 4);
            MeshBatchSpec out;
            CHECK(!parse_batch(bad, ib,
                               R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})",
                               &out));
        }
        {
            std::vector<uint8_t> bad = ib;
            const uint32_t oob = 4;                 /* mesh0 只有 4 个顶点 → 索引 4 越界 */
            std::memcpy(bad.data(), &oob, 4);
            MeshBatchSpec out;
            CHECK(!parse_batch(vb, bad,
                               R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})",
                               &out));
        }
        /* 索引必须相对本网格顶点切片（局部 0..vertex_count-1）：mesh1 的 vertex_first=4，
         * 绝对顶点 4（= 本网格局部 0）写成索引 4 必须被拒绝，不能因落在全局顶点区间就放行。 */
        {
            MeshBatchSpec out;
            CHECK(parse_batch(vb, ib,
                              R"({"meshes":[{"vertex_first":4,"vertex_count":4,"index_first":6,"index_count":6}]})",
                              &out));
            CHECK(out.meshes.size() == 1 && out.meshes[0].bounds_min[0] == 1.0F);
            std::vector<uint8_t> absolute = ib;
            const uint32_t global_index = 4;        /* 绝对下标 4 = mesh1 的局部 0 */
            std::memcpy(absolute.data() + 6u * sizeof(uint32_t), &global_index, sizeof global_index);
            std::string e;
            CHECK(batch_rejects(vb, absolute,
                                R"({"meshes":[{"vertex_first":4,"vertex_count":4,"index_first":6,"index_count":6}]})",
                                &e));
            CHECK(!e.empty());
            /* 局部下标 4..7 同样越界（本网格只有 4 个顶点）；用 5 再验证一次。 */
            const uint32_t local_oob = 5;
            std::memcpy(absolute.data() + 6u * sizeof(uint32_t), &local_oob, sizeof local_oob);
            CHECK(batch_rejects(vb, absolute,
                                R"({"meshes":[{"vertex_first":4,"vertex_count":4,"index_first":6,"index_count":6}]})",
                                nullptr));
        }
        /* 空指针参数 */
        {
            MeshBatchSpec out;
            const std::string one = R"({"meshes":[{"vertex_first":0,"vertex_count":4,"index_first":0,"index_count":6}]})";
            CHECK(!parse_mesh_batch(nullptr, vb.size(), ib.data(), ib.size(),
                                    reinterpret_cast<const uint8_t*>(one.data()), one.size(),
                                    nullptr, 0, &out));
            CHECK(!parse_mesh_batch(vb.data(), vb.size(), nullptr, ib.size(),
                                    reinterpret_cast<const uint8_t*>(one.data()), one.size(),
                                    nullptr, 0, &out));
            CHECK(!parse_mesh_batch(vb.data(), vb.size(), ib.data(), ib.size(), nullptr, 0,
                                    nullptr, 0, &out));
            CHECK(parse_mesh_batch(vb.data(), vb.size(), ib.data(), ib.size(),
                                   reinterpret_cast<const uint8_t*>(one.data()), one.size(),
                                   nullptr, 0, nullptr, nullptr));
        }
        /* 校验失败不改写 *out（不产生部分产物） */
        {
            MeshBatchSpec out;
            out.meshes.resize(1);
            out.meshes[0].name = "keep";
            out.total_submeshes = 12345;
            std::string e;
            CHECK(!parse_batch(vb, ib, R"({"meshes":[]})", &out, &e));
            CHECK(out.meshes.size() == 1 && out.meshes[0].name == "keep");
            CHECK(out.total_submeshes == 12345);
        }
    }

    if (g_fail != 0) {
        std::print("mesh_upload_test: {} FAILED\n", g_fail);
        return 1;
    }
    std::print("mesh_upload_test: PASS\n");
    return 0;
}
