/* host.mesh_upload_batch（docs/41）的纯解析/校验实现。
 *
 * 只依赖 persist 的 mq_json C API（JSON DOM）与 mesh_upload.h 的几何校验原语：
 *   1) 解析 spec（vertex_layout + materials + meshes + submeshes + morph）并按字段语义校验
 *      类型/枚举/范围；
 *   2) 每个 mesh 切片按 vertex_layout 做 validate_mesh_upload_layout（0..3 布局、有限值、
 *      蒙皮权重非负且和>0、max_joint、索引越界、AABB）。索引值必须相对本网格顶点切片
 *      （局部 0..vertex_count-1），不能写拼接缓冲的绝对下标；
 *   3) submesh 必须按顺序连续覆盖本网格全部 index_count（首项 0、末项到头、3 的倍数）；
 *   4) material 为 -1（节点 PbrMaterial）或批 materials 下标；mesh 的单个 material ≥0
 *      等价于覆盖全网格的一个 submesh，且不能与 submeshes 同时给出。
 *   5) morph 可选：target_count 1..8，byte_first/长度落在 morphs 内，32B/目标/顶点增量
 *      全部 float 有限且 |v| ≤ 1e6，法线非零自动置 flags bit0；morph 字节计入预算。
 * 任何失败都不写 *out、不创建任何 GPU 资源（GPU 相关逻辑在 mesh_upload.cpp）。 */
#include "mesh_batch.h"

#include "mesh_upload.h"

#include "core/persist/mq_persist.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace maque::rt {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

struct ParseCtx {
    std::string* error = nullptr;
    bool fail(const std::string& msg) {
        if (error) *error = msg;
        return false;
    }
};

/* mq_json C API 不暴露值类型枚举：按可观察行为区分——
 *   字符串：mq_json_str 非空；数字/布尔：mq_json_num 有限；数组/对象/null：默认值 NaN。 */
bool json_is_array_like(const mq_json* v) {
    if (!v) return false;
    if (mq_json_str(v, nullptr) != nullptr) return false;
    if (!std::isnan(mq_json_num(v, kNaN))) return false;
    /* 非空对象（至少一个标量键）不是数组：mq_json C API 没有类型查询，用键值遍历区分。
     * 空对象 {} 与空数组 [] 在该 API 下仍不可区分（按空数组处理，随后由必填/非空检查拒绝）。 */
    if (mq_json_object_each(v, [](void*, const char*, const char*) { return 0; }, nullptr) > 0)
        return false;
    return true;
}

/* 对象元素校验：字符串/数字/布尔/非空数组都明确拒绝；{}、[]、null 在此层不可区分（mq_json 限制）。 */
bool json_looks_object(const mq_json* v) {
    if (!v) return false;
    if (mq_json_str(v, nullptr) != nullptr) return false;
    if (!std::isnan(mq_json_num(v, kNaN))) return false;
    if (mq_json_len(v) > 0) return false;
    return true;
}

bool read_number(const mq_json* v, const std::string& path, double* out, ParseCtx& ctx) {
    if (!v) return ctx.fail(path + " 缺失");
    if (mq_json_str(v, nullptr) != nullptr) return ctx.fail(path + " 必须是数字");
    const double d = mq_json_num(v, kNaN);
    if (std::isnan(d)) return ctx.fail(path + " 必须是数字");
    if (!std::isfinite(d)) return ctx.fail(path + " 必须是有限数");
    *out = d;
    return true;
}

bool read_uint(const mq_json* obj, const char* key, const std::string& base, bool required,
               uint32_t* out, ParseCtx& ctx) {
    const mq_json* v = mq_json_get(obj, key);
    if (!v) {
        if (required) return ctx.fail(base + "." + key + " 缺失");
        return true;
    }
    double d = 0.0;
    if (!read_number(v, base + "." + key, &d, ctx)) return false;
    if (d < 0.0 || d > 4294967295.0 || std::floor(d) != d)
        return ctx.fail(base + "." + key + " 必须是非负整数");
    *out = (uint32_t)d;
    return true;
}

bool read_float_field(const mq_json* obj, const char* key, const std::string& base,
                      float* out, ParseCtx& ctx, double lo, double hi, const char* range_desc) {
    const mq_json* v = mq_json_get(obj, key);
    if (!v) return true;
    double d = 0.0;
    if (!read_number(v, base + "." + key, &d, ctx)) return false;
    if (d < lo || d > hi) return ctx.fail(base + "." + key + " " + range_desc);
    const float f = (float)d;
    if (!std::isfinite(f)) return ctx.fail(base + "." + key + " 超出 float 范围");
    *out = f;
    return true;
}

bool read_float_array(const mq_json* obj, const char* key, const std::string& base,
                      float* out, size_t count, ParseCtx& ctx, double lo, double hi) {
    const mq_json* v = mq_json_get(obj, key);
    if (!v) return true;
    if (!json_is_array_like(v)) return ctx.fail(base + "." + key + " 必须是数组");
    if ((size_t)mq_json_len(v) != count)
        return ctx.fail(base + "." + key + " 长度必须为 " + std::to_string(count));
    for (size_t i = 0; i < count; ++i) {
        const std::string item = base + "." + key + "[" + std::to_string(i) + "]";
        double d = 0.0;
        if (!read_number(mq_json_at(v, (uint32_t)i), item, &d, ctx)) return false;
        if (d < lo || d > hi) return ctx.fail(item + " 超出范围");
        const float f = (float)d;
        if (!std::isfinite(f)) return ctx.fail(item + " 超出 float 范围");
        out[i] = f;
    }
    return true;
}

struct EnumEntry {
    const char* name;
    int32_t value;
};

constexpr EnumEntry kAlphaModes[] = { { "opaque", 0 }, { "mask", 1 }, { "blend", 2 } };
constexpr EnumEntry kSides[] = { { "front", 0 }, { "back", 1 }, { "double", 2 } };
constexpr EnumEntry kShadingModels[] = {
    { "standard", 0 }, { "physical", 1 }, { "basic", 2 }, { "lambert", 3 }, { "phong", 4 },
    { "toon", 5 }, { "normal", 6 }, { "matcap", 7 }, { "depth", 8 }, { "shadow", 9 },
};

/* 枚举：小写字符串或整数；缺省不改写 *out。present（可选）记录字段是否出现。 */
bool read_enum(const mq_json* obj, const char* key, const std::string& base,
               const EnumEntry* entries, size_t entry_count, int32_t max_value,
               bool* present, int32_t* out, ParseCtx& ctx) {
    const mq_json* v = mq_json_get(obj, key);
    if (!v) return true;
    if (present) *present = true;
    if (const char* s = mq_json_str(v, nullptr)) {
        for (size_t i = 0; i < entry_count; ++i) {
            if (std::strcmp(s, entries[i].name) == 0) {
                *out = entries[i].value;
                return true;
            }
        }
        return ctx.fail(base + "." + key + " 非法枚举值 '" + s + "'");
    }
    double d = 0.0;
    if (!read_number(v, base + "." + key, &d, ctx)) return false;
    if (d < 0.0 || d > (double)max_value || std::floor(d) != d)
        return ctx.fail(base + "." + key + " 枚举整数超出范围 0.." + std::to_string(max_value));
    *out = (int32_t)d;
    return true;
}

bool read_bool(const mq_json* obj, const char* key, const std::string& base,
               bool* out, ParseCtx& ctx) {
    const mq_json* v = mq_json_get(obj, key);
    if (!v) return true;
    if (mq_json_str(v, nullptr) != nullptr) return ctx.fail(base + "." + key + " 必须是布尔值");
    double d = 0.0;
    if (!read_number(v, base + "." + key, &d, ctx)) return false;
    if (d != 0.0 && d != 1.0) return ctx.fail(base + "." + key + " 必须是 true/false");
    *out = d != 0.0;
    return true;
}

bool read_string(const mq_json* obj, const char* key, const std::string& base,
                 std::string* out, ParseCtx& ctx) {
    const mq_json* v = mq_json_get(obj, key);
    if (!v) return true;
    const char* s = mq_json_str(v, nullptr);
    if (!s) return ctx.fail(base + "." + key + " 必须是字符串");
    *out = s;
    return true;
}

std::string material_range_desc(size_t material_count) {
    if (material_count == 0) return "-1（未定义 materials）";
    return "-1 或 0.." + std::to_string(material_count - 1);
}

bool parse_material(const mq_json* obj, const std::string& base, BatchMaterialSpec* out,
                    ParseCtx& ctx) {
    BatchMaterialSpec m;
    if (!read_string(obj, "name", base, &m.name, ctx)) return false;
    if (!read_float_array(obj, "base_color", base, m.base_color, 4, ctx, -kInf, kInf)) return false;
    if (!read_float_field(obj, "metallic", base, &m.metallic, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_field(obj, "roughness", base, &m.roughness, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_array(obj, "emissive", base, m.emissive, 3, ctx, -kInf, kInf)) return false;
    if (!read_float_field(obj, "emissive_intensity", base, &m.emissive_intensity, ctx, 0.0, kInf, "不能为负数")) return false;
    if (!read_enum(obj, "alpha_mode", base, kAlphaModes, 3, 2, nullptr, &m.alpha_mode, ctx)) return false;
    if (!read_float_field(obj, "alpha_cutoff", base, &m.alpha_cutoff, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_bool(obj, "double_sided", base, &m.double_sided, ctx)) return false;
    {
        bool side_present = false;
        int32_t side = 0;
        if (!read_enum(obj, "side", base, kSides, 3, 2, &side_present, &side, ctx)) return false;
        m.side = side_present ? side : (m.double_sided ? 2 : 0);
    }
    if (!read_enum(obj, "shading_model", base, kShadingModels, 10, 9, nullptr, &m.shading_model, ctx)) return false;
    if (!read_float_field(obj, "opacity", base, &m.opacity, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_field(obj, "clearcoat", base, &m.clearcoat, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_field(obj, "clearcoat_roughness", base, &m.clearcoat_roughness, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_field(obj, "transmission", base, &m.transmission, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_field(obj, "ior", base, &m.ior, ctx, 0.0, kInf, "必须大于 0")) return false;
    if (m.ior <= 0.0F) return ctx.fail(base + ".ior 必须大于 0");
    if (!read_float_field(obj, "env_intensity", base, &m.env_intensity, ctx, 0.0, kInf, "不能为负数")) return false;
    if (!read_float_field(obj, "normal_scale", base, &m.normal_scale, ctx, -kInf, kInf, "超出范围")) return false;
    if (!read_float_field(obj, "occlusion_strength", base, &m.occlusion_strength, ctx, 0.0, 1.0, "超出范围 [0,1]")) return false;
    if (!read_float_field(obj, "shininess", base, &m.shininess, ctx, 0.0, kInf, "不能为负数")) return false;
    if (!read_float_array(obj, "specular", base, m.specular, 3, ctx, -kInf, kInf)) return false;
    if (!read_float_field(obj, "specular_intensity", base, &m.specular_intensity, ctx, 0.0, kInf, "不能为负数")) return false;
    if (!read_float_array(obj, "uv_scale", base, m.uv_scale, 2, ctx, -kInf, kInf)) return false;
    if (!read_float_array(obj, "uv_offset", base, m.uv_offset, 2, ctx, -kInf, kInf)) return false;
    if (!read_float_array(obj, "normal_uv_scale", base, m.normal_uv_scale, 2, ctx, -kInf, kInf)) return false;
    if (!read_float_array(obj, "normal_uv_offset", base, m.normal_uv_offset, 2, ctx, -kInf, kInf)) return false;
    if (!read_bool(obj, "flat_shading", base, &m.flat_shading, ctx)) return false;
    if (!read_string(obj, "base_color_texture", base, &m.base_color_texture, ctx)) return false;
    if (!read_string(obj, "metallic_roughness_texture", base, &m.metallic_roughness_texture, ctx)) return false;
    if (!read_string(obj, "normal_texture", base, &m.normal_texture, ctx)) return false;
    if (!read_string(obj, "occlusion_texture", base, &m.occlusion_texture, ctx)) return false;
    if (!read_string(obj, "emissive_texture", base, &m.emissive_texture, ctx)) return false;
    /* 跨字段归一化（与 glTF importer / 节点材质语义对齐）：
     *   transmission>0.001 → 强制 BLEND（默认 opaque 时 shader 的 Fresnel alpha 不混合）、
     *   opacity=min(opacity, clamp(1-0.85*t,0.15,1))、原 MASK 保留 alpha_cutoff 镂空；
     *   side="double" → double_sided=true（shader 背面法线翻转读 double_sided/flags）。 */
    if (m.transmission > 0.001F) {
        if (m.alpha_mode == 1) m.alpha_mask_in_blend = true;
        m.alpha_mode = 2;
        m.opacity = std::min(m.opacity, std::clamp(1.0F - 0.85F * m.transmission, 0.15F, 1.0F));
    }
    m.double_sided = m.double_sided || m.side == 2;
    *out = std::move(m);
    return true;
}

/* 解析一个 mesh 的子网格表（已通过几何校验，materials.size() 已知）。 */
bool parse_submeshes(const mq_json* item, const std::string& base, uint32_t index_count,
                     size_t material_count, std::vector<BatchSubmeshSpec>* out, ParseCtx& ctx) {
    const mq_json* subs = mq_json_get(item, "submeshes");
    const mq_json* single = mq_json_get(item, "material");
    if (subs && single) return ctx.fail(base + " 的 material 与 submeshes 不能同时出现");
    if (subs) {
        if (!json_is_array_like(subs)) return ctx.fail(base + ".submeshes 必须是数组");
        const uint32_t sn = mq_json_len(subs);
        if (sn == 0) return ctx.fail(base + ".submeshes 不能为空（必须覆盖全部 index_count）");
        if (sn > kMeshBatchMaxSubmeshes)
            return ctx.fail(base + ".submeshes 数量超过上限 " + std::to_string(kMeshBatchMaxSubmeshes));
        std::vector<BatchSubmeshSpec> list;
        list.reserve(sn);
        uint64_t cursor = 0;
        for (uint32_t j = 0; j < sn; ++j) {
            const std::string sb = base + ".submeshes[" + std::to_string(j) + "]";
            const mq_json* sj = mq_json_at(subs, j);
            if (!json_looks_object(sj)) return ctx.fail(sb + " 必须是对象");
            BatchSubmeshSpec sm;
            if (!read_uint(sj, "first_index", sb, true, &sm.first_index, ctx)) return false;
            if (!read_uint(sj, "index_count", sb, true, &sm.index_count, ctx)) return false;
            const mq_json* mv = mq_json_get(sj, "material");
            if (!mv) return ctx.fail(sb + ".material 缺失");
            double md = 0.0;
            if (!read_number(mv, sb + ".material", &md, ctx)) return false;
            if (std::floor(md) != md) return ctx.fail(sb + ".material 必须是整数");
            if (md < -1.0 || md >= (double)material_count)
                return ctx.fail(sb + ".material 越界（必须为 " + material_range_desc(material_count) + "）");
            sm.material = (int32_t)md;
            if (sm.index_count == 0 || sm.index_count % 3 != 0)
                return ctx.fail(sb + ".index_count 必须为正的 3 的倍数");
            if (sm.first_index != cursor)
                return ctx.fail(sb + ".first_index 必须等于 " + std::to_string(cursor) +
                                "（submesh 必须按顺序连续覆盖全部索引）");
            if ((uint64_t)sm.first_index + (uint64_t)sm.index_count > index_count)
                return ctx.fail(sb + " 范围越界（first_index+index_count 超过网格 index_count=" +
                                std::to_string(index_count) + "）");
            cursor += sm.index_count;
            list.push_back(sm);
        }
        if (cursor != index_count)
            return ctx.fail(base + ".submeshes 未覆盖全部 index_count（覆盖 " + std::to_string(cursor) +
                            " / " + std::to_string(index_count) + "）");
        *out = std::move(list);
    } else if (single) {
        double md = 0.0;
        if (!read_number(single, base + ".material", &md, ctx)) return false;
        if (std::floor(md) != md) return ctx.fail(base + ".material 必须是整数");
        if (md < -1.0 || md >= (double)material_count)
            return ctx.fail(base + ".material 越界（必须为 " + material_range_desc(material_count) + "）");
        /* ≥0：等价于一个覆盖全网格的 submesh；-1：无内嵌材质，保留旧整网格单 draw 语义。 */
        if (md >= 0.0) out->push_back(BatchSubmeshSpec{ 0, index_count, (int32_t)md });
    }
    return true;
}

/* 解析/校验 mesh.morph（可选）。morphs 缓冲指向整批 morph 字节（可空）。
 * 校验失败不写 *out；成功时 flags 已合并「显式 bit0 | 数据里法线非零自动置位」。 */
bool parse_morph(const mq_json* item, const std::string& base, uint32_t vertex_count,
                 const uint8_t* morphs, size_t morphs_bytes, BatchMorphSpec* out, ParseCtx& ctx) {
    const mq_json* mv = mq_json_get(item, "morph");
    if (!mv) return true;
    const std::string mb = base + ".morph";
    if (!json_looks_object(mv)) return ctx.fail(mb + " 必须是对象");
    BatchMorphSpec m;
    m.present = true;
    uint32_t flags_in = 0;
    if (!read_uint(mv, "byte_first", mb, false, &m.byte_first, ctx)) return false;
    if (!read_uint(mv, "target_count", mb, true, &m.target_count, ctx)) return false;
    if (m.target_count < 1 || m.target_count > kMeshUploadMaxMorphTargets)
        return ctx.fail(mb + ".target_count 必须在 1.." +
                        std::to_string(kMeshUploadMaxMorphTargets) + " 之间");
    m.default_weights.assign(m.target_count, 0.0F);
    if (!read_float_array(mv, "default_weights", mb, m.default_weights.data(), m.target_count,
                          ctx, -kInf, kInf))
        return false;
    if (!read_uint(mv, "flags", mb, false, &flags_in, ctx)) return false;
    if ((flags_in & ~1u) != 0) return ctx.fail(mb + ".flags 仅支持 bit0（含法线）");
    const uint64_t need = (uint64_t)m.target_count * (uint64_t)vertex_count *
                          (uint64_t)kMeshUploadMorphStride;
    if (!morphs || morphs_bytes == 0)
        return ctx.fail(mb + " 需要 morphs 字节（morphs 为空）");
    if ((uint64_t)m.byte_first + need > (uint64_t)morphs_bytes)
        return ctx.fail(mb + " 范围越界（byte_first=" + std::to_string(m.byte_first) +
                        " 需要 " + std::to_string((unsigned long long)need) + " 字节；morphs 仅 " +
                        std::to_string((unsigned long long)morphs_bytes) + " 字节）");
    const uint8_t* data = morphs + m.byte_first;
    bool normals_nonzero = false;
    for (uint32_t t = 0; t < m.target_count; ++t) {
        for (uint32_t v = 0; v < vertex_count; ++v) {
            const size_t off = ((size_t)t * vertex_count + v) * kMeshUploadMorphStride;
            float f[8];
            std::memcpy(f, data + off, sizeof f);
            for (int k = 0; k < 8; ++k) {
                if (!std::isfinite(f[k])) return ctx.fail(mb + " 增量含 NaN/Inf");
                if (std::fabs(f[k]) > kMeshUploadRangeLimit) return ctx.fail(mb + " 增量分量超出 ±1e6");
            }
            if (f[4] != 0.0F || f[5] != 0.0F || f[6] != 0.0F) normals_nonzero = true;
        }
    }
    m.flags = (flags_in | (normals_nonzero ? 1u : 0u)) & 1u;
    m.bytes = need;
    *out = std::move(m);
    return true;
}

}  // namespace

bool parse_mesh_batch(const uint8_t* vertices, size_t vertex_bytes,
                      const uint8_t* indices, size_t index_bytes,
                      const uint8_t* spec, size_t spec_bytes,
                      const uint8_t* morphs, size_t morphs_bytes,
                      MeshBatchSpec* out, std::string* error) {
    ParseCtx ctx{ error };
    if (error) error->clear();
    if (!spec || spec_bytes == 0) return ctx.fail("spec 为空");
    if (!vertices || vertex_bytes == 0) return ctx.fail("vertices 为空");
    if (!indices || index_bytes == 0) return ctx.fail("indices 为空");
    if (morphs_bytes > 0 && !morphs) return ctx.fail("morphs 为空");
    mq_json* root = mq_json_parse(reinterpret_cast<const char*>(spec), spec_bytes);
    if (!root) return ctx.fail("spec 不是合法 JSON");
    struct Guard {
        mq_json* doc;
        ~Guard() { mq_json_free(doc); }
    } guard{ root };
    if (!json_looks_object(root)) return ctx.fail("spec 顶层必须是对象");

    MeshBatchSpec parsed;

    /* ---- vertex_layout：可选，0..3，默认 0，全批统一 ---- */
    {
        uint32_t layout = 0;
        if (!read_uint(root, "vertex_layout", "spec", false, &layout, ctx)) return false;
        if (layout > 3) return ctx.fail("spec.vertex_layout 必须为 0..3");
        parsed.vertex_layout = (int32_t)layout;
    }
    const size_t stride = mesh_upload_vertex_stride(parsed.vertex_layout);

    /* ---- materials：可选，0..256 个 ---- */
    if (const mq_json* mats = mq_json_get(root, "materials")) {
        if (!json_is_array_like(mats)) return ctx.fail("materials 必须是数组");
        const uint32_t mn = mq_json_len(mats);
        if (mn > kMeshBatchMaxMaterials)
            return ctx.fail("materials 数量超过上限 " + std::to_string(kMeshBatchMaxMaterials));
        parsed.materials.reserve(mn);
        for (uint32_t i = 0; i < mn; ++i) {
            const std::string base = "materials[" + std::to_string(i) + "]";
            const mq_json* item = mq_json_at(mats, i);
            if (!json_looks_object(item)) return ctx.fail(base + " 必须是对象");
            BatchMaterialSpec m;
            if (!parse_material(item, base, &m, ctx)) return false;
            parsed.materials.push_back(std::move(m));
        }
    }

    /* ---- meshes：必填，1..256 个 ---- */
    const mq_json* meshes = mq_json_get(root, "meshes");
    if (!meshes) return ctx.fail("缺少 meshes 数组");
    if (!json_is_array_like(meshes)) return ctx.fail("meshes 必须是数组");
    const uint32_t n = mq_json_len(meshes);
    if (n == 0) return ctx.fail("meshes 至少需要 1 个网格");
    if (n > kMeshBatchMaxMeshes)
        return ctx.fail("meshes 数量超过上限 " + std::to_string(kMeshBatchMaxMeshes));
    parsed.meshes.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        const std::string base = "meshes[" + std::to_string(i) + "]";
        const mq_json* item = mq_json_at(meshes, i);
        if (!json_looks_object(item)) return ctx.fail(base + " 必须是对象");
        BatchMeshSpec m;
        m.vertex_layout = parsed.vertex_layout;
        if (!read_string(item, "name", base, &m.name, ctx)) return false;
        if (!read_uint(item, "vertex_first", base, true, &m.vertex_first, ctx)) return false;
        if (!read_uint(item, "vertex_count", base, true, &m.vertex_count, ctx)) return false;
        if (!read_uint(item, "index_first", base, true, &m.index_first, ctx)) return false;
        if (!read_uint(item, "index_count", base, true, &m.index_count, ctx)) return false;
        /* 限额（沿用 mesh_upload 的 2M 顶点 / 6M 索引；先于切片范围检查，便于诊断）。 */
        if (m.vertex_count < 3) return ctx.fail(base + ".vertex_count 必须 ≥ 3");
        if (m.vertex_count > kMeshUploadMaxVertices)
            return ctx.fail(base + ".vertex_count 超过上限 " + std::to_string(kMeshUploadMaxVertices));
        if (m.index_count < 3) return ctx.fail(base + ".index_count 必须 ≥ 3");
        if (m.index_count % 3 != 0) return ctx.fail(base + ".index_count 必须是 3 的倍数（三角列表）");
        if (m.index_count > kMeshUploadMaxIndices)
            return ctx.fail(base + ".index_count 超过上限 " + std::to_string(kMeshUploadMaxIndices));
        /* 切片必须在拼接缓冲范围内（额外未用字节可留空隙；不计入预算）。 */
        const uint64_t vbyte_first = (uint64_t)m.vertex_first * stride;
        const uint64_t vbyte_count = (uint64_t)m.vertex_count * stride;
        if (vbyte_first + vbyte_count > (uint64_t)vertex_bytes)
            return ctx.fail(base + " 顶点切片越界（vertex_first=" + std::to_string(m.vertex_first) +
                            " vertex_count=" + std::to_string(m.vertex_count) + "；vertices 仅 " +
                            std::to_string(vertex_bytes / stride) + " 个顶点）");
        const uint64_t ibyte_first = (uint64_t)m.index_first * sizeof(uint32_t);
        const uint64_t ibyte_count = (uint64_t)m.index_count * sizeof(uint32_t);
        if (ibyte_first + ibyte_count > (uint64_t)index_bytes)
            return ctx.fail(base + " 索引切片越界（index_first=" + std::to_string(m.index_first) +
                            " index_count=" + std::to_string(m.index_count) + "；indices 仅 " +
                            std::to_string(index_bytes / sizeof(uint32_t)) + " 个索引）");
        /* 按 vertex_layout 做逐切片几何校验（有限值 ±1e6、蒙皮权重、索引范围、AABB、max_joint）。 */
        RuntimeMeshUploadInfo info;
        const char* verr = nullptr;
        if (!validate_mesh_upload_layout(vertices + (size_t)vbyte_first, (size_t)vbyte_count,
                                         indices + (size_t)ibyte_first, (size_t)ibyte_count,
                                         parsed.vertex_layout, &info, &verr))
            return ctx.fail(base + " 几何非法：" + (verr ? verr : "invalid"));
        for (int a = 0; a < 3; ++a) {
            m.bounds_min[a] = info.bounds_min[a];
            m.bounds_max[a] = info.bounds_max[a];
        }
        m.max_joint = info.max_joint;
        if (!parse_submeshes(item, base, m.index_count, parsed.materials.size(), &m.submeshes, ctx))
            return false;
        if (!parse_morph(item, base, m.vertex_count, morphs, morphs_bytes, &m.morph, ctx))
            return false;
        m.bytes = vbyte_count + ibyte_count + m.morph.bytes;
        parsed.total_vertices += m.vertex_count;
        parsed.total_indices += m.index_count;
        parsed.total_submeshes += (uint32_t)m.submeshes.size();
        if (m.morph.present) {
            parsed.total_morph_meshes += 1;
            parsed.total_morph_bytes += m.morph.bytes;
        }
        parsed.total_bytes += m.bytes;
        parsed.meshes.push_back(std::move(m));
    }

    if (out) *out = std::move(parsed);
    return true;
}

}  // namespace maque::rt
