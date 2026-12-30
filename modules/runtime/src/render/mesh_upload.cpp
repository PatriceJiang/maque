/* 运行时程序化网格上传（host.mesh_upload / host.mesh_upload_batch / host.mesh_morph_set，docs/41）的引擎侧实现：
 *   单网格：校验（render/mesh_upload.h）→ gfx create_mesh（48B/顶点布局 0）→ 记录句柄/AABB/统计。
 *   批量：解析/校验（render/mesh_batch.h，含 vertex_layout 0..3 与 morph）→ 能力/句柄/预算预检 →
 *         准备上传副本（蒙皮权重归一化）/morph 数据 → 逐个 create_mesh → 预构建本地材质（纹理进
 *         tex_cache，材质里只存 id）→ 原子提交句柄/预算/统计/morph_meshes → CPU 回退应用默认权重。
 *   mesh_morph_set：校验实体可达的上传 morph → 记录/清除 uploaded_morph_weights 覆盖。
 * 渲染通过 render.MeshRenderer.mesh_path = "runtime://<handle>" 走 load_mesh / extract_3d；
 * 拾取（pick.cpp）用同一份本地 AABB 做 OBB 测试；阴影/CSM/视锥剔除由 gfx 按 create_mesh
 * 传入的 bounds 计算。clear_asset_caches 里与 primitive_meshes 一起销毁。 */
#include "../runtime_engine.h"
#include "mesh_batch.h"
#include "mesh_upload.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace maque::rt {
namespace {

/* 批量上传材质 → 预构建 mq_renderer_pbr_material（字段映射与 extract3d 节点 PbrMaterial 相同）：
 *   - textures/textures2..7 全部先置 -1（无贴图 → 渲染器绑 1×1 白/默认）；批量路径不启用
 *     matcap/toon/KHR 扩展槽，只有 5 个基础槽（albedo/MR/AO/normal/emissive）可给图。
 *   - side/flags：BatchMaterialSpec 已在解析期归一化（side="double" → double_sided）；flags bit0
 *     驱动 shader 背面法线翻转（flip_back），管线剔除读 side；默认 side="front"，不同于节点
 *     asset.PbrMaterial 的默认 Double。
 *   - transmission：解析期已按 glTF importer 近似归一化（强制 alpha BLEND、压 opacity、保留 MASK
 *     镂空位）；这里写 flags2 bit20/0x80000 与 anisotropy_rotation 槽。
 *   - 贴图经 load_texture_srgb（albedo/emissive）/load_texture_mips（MR/AO/normal）解析并进
 *     tex_cache；缺图/解码失败只告警，材质仍上传（对应槽保持 -1）。
 * 注意：材质里只存纹理 id；切场景/重载由 clear_asset_caches 统一销毁 tex_cache。 */
mq_renderer_pbr_material build_batch_material(const BatchMaterialSpec& spec, Engine& eng) {
    mq_renderer_pbr_material mat{};
    for (int ti = 0; ti < 5; ++ti) mat.textures[ti] = -1;
    for (int ti = 0; ti < 3; ++ti) mat.textures2[ti] = -1;
    for (int ti = 0; ti < 7; ++ti) mat.textures3[ti] = -1;
    for (int ti = 0; ti < 2; ++ti) mat.textures4[ti] = -1;
    mat.textures5[0] = -1;
    for (int ti = 0; ti < 2; ++ti) mat.textures6[ti] = -1;
    mat.textures7[0] = -1;
    for (int ti = 0; ti < 2; ++ti) {
        mat.uv_scale[ti] = spec.uv_scale[ti];
        mat.uv_offset[ti] = spec.uv_offset[ti];
        mat.normal_uv_scale[ti] = spec.normal_uv_scale[ti];
        mat.normal_uv_offset[ti] = spec.normal_uv_offset[ti];
    }
    mat.shading_model = spec.shading_model;
    mat.side = spec.side;
    mat.opacity = spec.opacity;
    mat.emissive_intensity = spec.emissive_intensity;
    mat.env_intensity = spec.env_intensity;
    mat.normal_scale_y = 1.0F;
    mat.shininess = spec.shininess;
    mat.specular_intensity = spec.specular_intensity;
    mat.ior = spec.ior;
    for (int i = 0; i < 3; ++i) {
        mat.emissive[i] = spec.emissive[i];
        mat.specular[i] = spec.specular[i];
    }
    mat.sheen_roughness = 0.5F;
    mat.iridescence_ior = 1.3F;
    mat.iridescence_thickness_min = 100.0F;
    mat.iridescence_thickness_max = 400.0F;
    mat.clearcoat_normal_scale = 1.0F;
    mat.toon_steps = 3;
    mat.depth_packing = 0;
    for (int i = 0; i < 4; ++i) mat.base_color[i] = spec.base_color[i];
    mat.metallic = spec.metallic;
    mat.roughness = spec.roughness;
    mat.normal_scale = spec.normal_scale;
    mat.occlusion_strength = spec.occlusion_strength;
    mat.alpha_cutoff = spec.alpha_cutoff;
    mat.alpha_mode = spec.alpha_mode;
    mat.flags = spec.double_sided ? 1 : 0;
    mat.clearcoat = spec.clearcoat;
    mat.clearcoat_roughness = spec.clearcoat_roughness;
    mat.flags2 = spec.flat_shading ? 1 : 0;
    /* transmission 近似（与 glTF importer 一致）：factor 复用 anisotropy_rotation 槽 + flags2 bit20；
     * alpha_mode/opacity 已在解析期归一化（强制 blend + 压 opacity）；原 MASK 置 alpha_mask_in_blend
     * （flags2 bit19），shader 在 BLEND 管线里仍按 alpha_cutoff discard。 */
    if (spec.transmission > 0.001F) {
        mat.anisotropy_rotation = spec.transmission;
        mat.flags2 |= 0x100000;
        if (spec.alpha_mask_in_blend) mat.flags2 |= 0x80000;
    }
    auto load_tex = [&](const std::string& path, int slot, bool srgb, const char* kind) {
        if (path.empty()) return;
        const int tid = srgb ? eng.load_texture_srgb(path) : eng.load_texture_mips(path);
        if (tid >= 0) {
            mat.textures[slot] = tid;
        } else {
            std::print(stderr, "runtime: mesh_upload_batch 材质 '{}' 的 {} 贴图 '{}' 加载失败，按无贴图处理\n",
                       spec.name, kind, path);
        }
    };
    load_tex(spec.base_color_texture, 0, true, "base_color");
    load_tex(spec.metallic_roughness_texture, 1, false, "metallic_roughness");
    load_tex(spec.occlusion_texture, 2, false, "occlusion");
    load_tex(spec.normal_texture, 3, false, "normal");
    load_tex(spec.emissive_texture, 4, true, "emissive");
    return mat;
}

/* 一个网格的本地材质映射：只保留被 submesh 引用的批材质，并按首次引用顺序 remap。 */
struct BatchMeshPlan {
    std::vector<UploadedSubmesh> submeshes;   /* material = local index 或 -1（节点材质） */
    std::vector<int32_t> local_to_batch;      /* local index → 批 materials 下标 */
};

/* GPU 规范化增量：target 主序、8 f32/目标/顶点 = [pos3, pad=0, nrm3, pad=0]；无 normal 时 nrm=0。
 * 原始 morphs 数据可以是任意字节偏移（不要求 4B 对齐）→ 逐行 memcpy，绝不直接按 float* 解引用。 */
std::vector<float> canonical_morph_deltas(const uint8_t* morphs, const BatchMeshSpec& m) {
    std::vector<float> out((size_t)m.morph.target_count * m.vertex_count * 8u, 0.0F);
    const bool has_normals = (m.morph.flags & 1u) != 0;
    const uint8_t* data = morphs + m.morph.byte_first;
    for (uint32_t t = 0; t < m.morph.target_count; ++t) {
        for (uint32_t v = 0; v < m.vertex_count; ++v) {
            const size_t row_off = ((size_t)t * m.vertex_count + v) * kMeshUploadMorphStride;
            float row[8];
            std::memcpy(row, data + row_off, sizeof row);
            float* dst = out.data() + ((size_t)t * m.vertex_count + v) * 8u;
            dst[0] = row[0];
            dst[1] = row[1];
            dst[2] = row[2];
            if (has_normals) {
                dst[4] = row[4];
                dst[5] = row[5];
                dst[6] = row[6];
            }
        }
    }
    return out;
}

/* CPU 回退用的 MorphTarget 列表：positions 始终 3/顶点；flags bit0 时 normals 3/顶点（否则为空）。 */
std::vector<MorphTarget> extract_morph_targets(const uint8_t* morphs, const BatchMeshSpec& m) {
    std::vector<MorphTarget> targets(m.morph.target_count);
    const bool has_normals = (m.morph.flags & 1u) != 0;
    const uint8_t* data = morphs + m.morph.byte_first;
    for (uint32_t t = 0; t < m.morph.target_count; ++t) {
        MorphTarget& tgt = targets[t];
        tgt.positions.resize((size_t)m.vertex_count * 3u);
        if (has_normals) tgt.normals.resize((size_t)m.vertex_count * 3u);
        for (uint32_t v = 0; v < m.vertex_count; ++v) {
            const size_t row_off = ((size_t)t * m.vertex_count + v) * kMeshUploadMorphStride;
            float row[8];
            std::memcpy(row, data + row_off, sizeof row);
            const size_t o = (size_t)v * 3u;
            tgt.positions[o + 0] = row[0];
            tgt.positions[o + 1] = row[1];
            tgt.positions[o + 2] = row[2];
            if (has_normals) {
                tgt.normals[o + 0] = row[4];
                tgt.normals[o + 1] = row[5];
                tgt.normals[o + 2] = row[6];
            }
        }
    }
    return targets;
}

}  // namespace

int32_t Engine::upload_runtime_mesh(const uint8_t* vertices, size_t vertex_bytes,
                                    const uint8_t* indices, size_t index_bytes) {
    RuntimeMeshUploadInfo info;
    const char* err = nullptr;
    if (!validate_mesh_upload(vertices, vertex_bytes, indices, index_bytes, &info, &err)) {
        std::print(stderr, "runtime: mesh_upload 校验失败：{}\n", err ? err : "invalid");
        return -1;
    }
    if (!rapi || !rself || !rapi->create_mesh) {
        std::print(stderr, "runtime: mesh_upload 失败：渲染器未就绪（无 create_mesh）\n");
        return -1;
    }
    if (next_uploaded_mesh <= 0 || next_uploaded_mesh >= 0x7FFFFFFF) {
        std::print(stderr, "runtime: mesh_upload 失败：句柄空间耗尽\n");
        return -1;
    }
    if (uploaded_meshes.size() >= kMeshUploadMaxHandles) {
        std::print(stderr, "runtime: mesh_upload 失败：每场景句柄上限 {}（切场景自动释放）\n",
                   kMeshUploadMaxHandles);
        return -1;
    }
    const uint64_t upload_bytes = (uint64_t)vertex_bytes + (uint64_t)index_bytes;
    uint64_t used_bytes = 0;
    for (const auto& entry : uploaded_meshes) used_bytes += entry.second.bytes;
    if (used_bytes + upload_bytes > kMeshUploadMaxTotalBytes) {
        std::print(stderr, "runtime: mesh_upload 失败：每场景上传总量超过上限 {} MB（当前 {} MB）\n",
                   (unsigned long long)(kMeshUploadMaxTotalBytes >> 20),
                   (unsigned long long)(used_bytes >> 20));
        return -1;
    }
    /* JS 传入的 Uint8Array 不保证 4 字节对齐，而 gfx 直接按 uint32_t* 读索引 → 复制一份。 */
    std::vector<uint32_t> idx(info.index_count);
    std::memcpy(idx.data(), indices, (size_t)info.index_count * sizeof(uint32_t));

    mq_renderer_mesh_gpu md{};
    md.vertices = vertices;
    md.vertex_bytes = (uint64_t)vertex_bytes;
    md.vertex_stride = (uint32_t)kMeshUploadVertexStride;
    md.vertex_layout = 0;                     /* pos3/normal3/tangent4/uv2（48B） */
    md.indices = idx.data();
    md.index_count = info.index_count;
    for (int a = 0; a < 3; ++a) {
        md.bounds_min[a] = info.bounds_min[a];
        md.bounds_max[a] = info.bounds_max[a];
    }
    int32_t mesh_id = -1;
    if (rapi->create_mesh(rself, &md, &mesh_id) != 0 || mesh_id < 0) {
        std::print(stderr, "runtime: mesh_upload 创建 GPU 网格失败（verts={} indices={}）\n",
                   (long long)info.vertex_count, (long long)info.index_count);
        return -1;
    }
    const int32_t handle = next_uploaded_mesh++;
    UploadedMesh um;
    um.mesh = mesh_id;
    um.handle = handle;
    um.vertex_layout = 0;
    um.vertex_stride = (uint32_t)kMeshUploadVertexStride;
    um.max_joint = 0;
    for (int a = 0; a < 3; ++a) {
        um.bounds.min[a] = info.bounds_min[a];
        um.bounds.max[a] = info.bounds_max[a];
    }
    um.stats = { info.vertex_count, info.index_count };
    um.bytes = upload_bytes;
    uploaded_meshes.emplace(handle, um);
    mesh_stats[mesh_id] = um.stats;
    std::print("runtime: mesh_upload handle={} mesh={} verts={} tris={} "
               "bounds=({:.3f},{:.3f},{:.3f})..({:.3f},{:.3f},{:.3f})\n",
               handle, mesh_id, (long long)info.vertex_count, (long long)(info.index_count / 3),
               (double)info.bounds_min[0], (double)info.bounds_min[1], (double)info.bounds_min[2],
               (double)info.bounds_max[0], (double)info.bounds_max[1], (double)info.bounds_max[2]);
    return handle;
}

bool Engine::upload_runtime_mesh_batch(const uint8_t* vertices, size_t vertex_bytes,
                                       const uint8_t* indices, size_t index_bytes,
                                       const uint8_t* spec, size_t spec_bytes,
                                       const uint8_t* morphs, size_t morphs_bytes,
                                       std::vector<int32_t>& out_handles) {
    out_handles.clear();
    /* ---- 1) 纯解析/校验（失败不触碰任何 GPU/句柄/预算状态）---- */
    MeshBatchSpec batch;
    std::string err;
    if (!parse_mesh_batch(vertices, vertex_bytes, indices, index_bytes, spec, spec_bytes,
                          morphs, morphs_bytes, &batch, &err)) {
        std::print(stderr, "runtime: mesh_upload_batch 校验失败：{}\n", err.empty() ? "invalid" : err);
        return false;
    }
    auto fail = [&](const std::string& msg) {
        std::print(stderr, "runtime: mesh_upload_batch 失败：{}\n", msg);
        return false;
    };
    const size_t mesh_count = batch.meshes.size();
    const size_t stride = mesh_upload_vertex_stride(batch.vertex_layout);
    bool needs_submesh = false;
    for (const BatchMeshSpec& m : batch.meshes) {
        if (!m.submeshes.empty()) {
            needs_submesh = true;
            break;
        }
    }

    /* ---- 2) 预检：渲染器/多材质能力/句柄空间/预算（全部在建 GPU 资源之前）---- */
    if (!rapi || !rself || !rapi->create_mesh)
        return fail("渲染器未就绪（无 create_mesh）");
    if (needs_submesh &&
        !(MQ_RENDERER_HAS(rapi, supports_submesh_materials) &&
          rapi->supports_submesh_materials(rself) != 0))
        return fail("当前渲染器不支持多材质 submesh（supports_submesh_materials）；请升级 renderer 或移除 submeshes");
    if (next_uploaded_mesh <= 0 || next_uploaded_mesh >= 0x7FFFFFFF)
        return fail("句柄空间耗尽");
    if ((int64_t)next_uploaded_mesh + (int64_t)mesh_count - 1 > 0x7FFFFFFE)
        return fail("句柄空间不足（本批需要 " + std::to_string(mesh_count) + " 个句柄）");
    if (uploaded_meshes.size() + mesh_count > kMeshUploadMaxHandles)
        return fail("每场景句柄上限 " + std::to_string(kMeshUploadMaxHandles) + "（当前 " +
                    std::to_string(uploaded_meshes.size()) + "，本批 " + std::to_string(mesh_count) +
                    "；切场景自动释放）");
    uint64_t used_bytes = 0;
    for (const auto& entry : uploaded_meshes) used_bytes += entry.second.bytes;
    if (used_bytes + batch.total_bytes > kMeshUploadMaxTotalBytes)
        return fail("每场景上传总量超过上限 " + std::to_string(kMeshUploadMaxTotalBytes >> 20) + " MB（当前 " +
                    std::to_string(used_bytes >> 20) + " MB，本批 " + std::to_string(batch.total_bytes >> 20) + " MB）");

    /* ---- 3) 本地材质映射：每网格只保留被 submesh 引用的批材质，remap 下标（-1 保持 -1）---- */
    std::vector<BatchMeshPlan> plans(mesh_count);
    for (size_t i = 0; i < mesh_count; ++i) {
        BatchMeshPlan& plan = plans[i];
        const auto& subs = batch.meshes[i].submeshes;
        plan.submeshes.reserve(subs.size());
        for (const BatchSubmeshSpec& sm : subs) {
            int32_t local = -1;
            if (sm.material >= 0) {
                const size_t bi = (size_t)sm.material;
                if (bi >= batch.materials.size())
                    return fail("内部错误：submesh 材质下标越界");
                auto it = std::find(plan.local_to_batch.begin(), plan.local_to_batch.end(), sm.material);
                if (it == plan.local_to_batch.end()) {
                    local = (int32_t)plan.local_to_batch.size();
                    plan.local_to_batch.push_back(sm.material);
                } else {
                    local = (int32_t)(it - plan.local_to_batch.begin());
                }
            }
            plan.submeshes.push_back(UploadedSubmesh{ sm.first_index, sm.index_count, local });
        }
    }

    /* ---- 3.5) 准备上传副本与 morph 数据（全部在创建 GPU 资源前完成）----
     * 布局 2/3：蒙皮权重归一化到上传副本（MorphMesh.base 也用归一化副本；0/1 用原切片副本）；
     * 带 morph 的网格：morph_gpu && morph_enabled 时仅规范化增量给 md.morph（不常驻 CPU base/targets）；
     * 否则提取 CPU base+MorphTarget 供回退（md.morph 清零）。morph 字节预算已在 parse 阶段计入。 */
    read_gltf_env();
    const bool gpu_morph_requested = morph_gpu && morph_enabled;
    std::vector<std::vector<uint8_t>> vertex_copies(mesh_count);      /* 仅布局 2/3 的上传副本 */
    std::vector<std::vector<uint8_t>> morph_bases(mesh_count);        /* 仅布局 0/1 的 morph 网格基础副本 */
    std::vector<std::vector<float>> morph_deltas(mesh_count);
    std::vector<std::vector<MorphTarget>> morph_targets(mesh_count);
    std::vector<uint8_t> morph_gpu_active(mesh_count, 0);
    for (size_t i = 0; i < mesh_count; ++i) {
        const BatchMeshSpec& m = batch.meshes[i];
        const uint8_t* slice = vertices + (size_t)m.vertex_first * stride;
        if (mesh_upload_layout_skinned(batch.vertex_layout)) {
            if (!normalize_mesh_upload_weights(slice, (size_t)m.vertex_count * stride,
                                               batch.vertex_layout, vertex_copies[i]))
                return fail("内部错误：meshes[" + std::to_string(i) + "] 蒙皮权重归一化失败");
        }
        if (!m.morph.present) continue;
        if (!morphs) return fail("内部错误：meshes[" + std::to_string(i) + "] 缺少 morphs 数据");
        if (gpu_morph_requested) {
            morph_deltas[i] = canonical_morph_deltas(morphs, m);
            if (!morph_deltas[i].empty()) morph_gpu_active[i] = 1;
        }
        /* 仅 CPU 回退需要 base+targets；GPU 路径只保留增量，避免常驻一份用不到的 CPU 副本。 */
        if (!morph_gpu_active[i]) {
            morph_targets[i] = extract_morph_targets(morphs, m);
            if (!mesh_upload_layout_skinned(batch.vertex_layout)) {
                const size_t nbytes = (size_t)m.vertex_count * stride;
                morph_bases[i].assign(slice, slice + nbytes);
            }
        }
    }

    /* ---- 4) 逐个创建 GPU 网格（索引复制为对齐 uint32 缓冲；中途失败回收本批已建）----
     * 只上传本网格顶点切片 `vertices + vertex_first * stride`（布局 2/3 为归一化副本）；索引值按
     * 契约已是本切片局部下标（0..vertex_count-1，解析阶段已校验），直接原样复制，不做 base 重定位。 */
    std::vector<std::vector<uint32_t>> index_copies(mesh_count);
    std::vector<std::vector<mq_renderer_submesh>> gpu_submeshes(mesh_count);
    std::vector<int32_t> gpu_meshes;
    gpu_meshes.reserve(mesh_count);
    auto destroy_created = [&]() {
        if (rapi && rself && rapi->destroy_mesh)
            for (int32_t id : gpu_meshes)
                if (id >= 0) rapi->destroy_mesh(rself, id);
        gpu_meshes.clear();
    };
    for (size_t i = 0; i < mesh_count; ++i) {
        const BatchMeshSpec& m = batch.meshes[i];
        const BatchMeshPlan& plan = plans[i];
        index_copies[i].resize(m.index_count);
        std::memcpy(index_copies[i].data(), indices + (size_t)m.index_first * sizeof(uint32_t),
                    (size_t)m.index_count * sizeof(uint32_t));
        /* gfx 只用 submesh 的 first_index/index_count 选绘制范围；material_slot 存本网格本地材质下标
         * （-1 = 节点材质，写成 0xFFFFFFFF），与 UploadedMesh::submeshes 保持同一语义。 */
        gpu_submeshes[i].resize(plan.submeshes.size());
        for (size_t si = 0; si < plan.submeshes.size(); ++si) {
            mq_renderer_submesh gs{};
            gs.first_index = plan.submeshes[si].first_index;
            gs.index_count = plan.submeshes[si].index_count;
            gs.material_slot = plan.submeshes[si].material >= 0
                                   ? (uint32_t)plan.submeshes[si].material : 0xFFFFFFFFu;
            gpu_submeshes[i][si] = gs;
        }
        mq_renderer_mesh_gpu md{};
        md.vertices = mesh_upload_layout_skinned(batch.vertex_layout)
                          ? vertex_copies[i].data()
                          : vertices + (size_t)m.vertex_first * stride;
        md.vertex_bytes = (uint64_t)m.vertex_count * stride;
        md.vertex_stride = (uint32_t)stride;
        md.vertex_layout = batch.vertex_layout;
        md.indices = index_copies[i].data();
        md.index_count = m.index_count;
        if (m.morph.present && morph_gpu_active[i]) {
            md.morph.deltas = morph_deltas[i].data();
            md.morph.target_count = m.morph.target_count;
            md.morph.vertex_count = m.vertex_count;
            md.morph.flags = (int32_t)m.morph.flags;
        }                                     /* 否则 md.morph 零初始化 = CPU 回退（GPU 不建 buffer） */
        for (int a = 0; a < 3; ++a) {
            md.bounds_min[a] = m.bounds_min[a];
            md.bounds_max[a] = m.bounds_max[a];
        }
        if (!plan.submeshes.empty()) {
            md.submeshes = gpu_submeshes[i].data();
            md.submesh_count = (uint32_t)gpu_submeshes[i].size();
        }
        int32_t gpu_id = -1;
        if (rapi->create_mesh(rself, &md, &gpu_id) != 0 || gpu_id < 0) {
            destroy_created();
            return fail("创建 GPU 网格失败（meshes[" + std::to_string(i) + "]" +
                        (m.name.empty() ? std::string() : " '" + m.name + "'") + " verts=" +
                        std::to_string(m.vertex_count) + " indices=" + std::to_string(m.index_count) + "）");
        }
        gpu_meshes.push_back(gpu_id);
    }

    /* ---- 5) 预构建本批被引用的材质（纹理经 tex_cache；同一批材质只构建一次）---- */
    std::vector<mq_renderer_pbr_material> batch_mats(batch.materials.size());
    std::vector<uint8_t> batch_built(batch.materials.size(), 0);
    std::vector<std::vector<mq_renderer_pbr_material>> local_mats(mesh_count);
    for (size_t i = 0; i < mesh_count; ++i) {
        const BatchMeshPlan& plan = plans[i];
        local_mats[i].reserve(plan.local_to_batch.size());
        for (int32_t bi : plan.local_to_batch) {
            const size_t idx = (size_t)bi;
            if (!batch_built[idx]) {
                batch_mats[idx] = build_batch_material(batch.materials[idx], *this);
                batch_built[idx] = 1;
            }
            local_mats[i].push_back(batch_mats[idx]);
        }
    }

    /* ---- 6) 原子提交：句柄/预算/统计一起落下（此前任何失败都没有推进 next_uploaded_mesh）---- */
    const int32_t first_handle = next_uploaded_mesh;
    std::vector<int32_t> handles(mesh_count);
    for (size_t i = 0; i < mesh_count; ++i) {
        const BatchMeshSpec& m = batch.meshes[i];
        UploadedMesh um;
        handles[i] = first_handle + (int32_t)i;
        um.mesh = gpu_meshes[i];
        um.handle = handles[i];
        um.vertex_layout = batch.vertex_layout;
        um.vertex_stride = (uint32_t)stride;
        um.max_joint = m.max_joint;
        for (int a = 0; a < 3; ++a) {
            um.bounds.min[a] = m.bounds_min[a];
            um.bounds.max[a] = m.bounds_max[a];
        }
        um.stats = MeshStats{ m.vertex_count, m.index_count };
        um.bytes = m.bytes;
        um.submeshes = std::move(plans[i].submeshes);
        um.materials = std::move(local_mats[i]);
        uploaded_meshes.emplace(handles[i], std::move(um));
        /* 带 morph 的网格建立 runtime://<handle> 的 MorphMesh（与 glTF/.mesh.json 同一结构）：
         * base 用上传用基础顶点（布局 2/3 = 归一化副本；0/1 = 原切片副本），targets 从原始
         * 32B/目标/顶点增量提取；GPU 路径 applied_weights 置空（权重逐 draw 表达），CPU 回退
         * 初始 applied_weights=default_weights。旧无 morph 网格不建条目。 */
        if (m.morph.present) {
            const std::string path = std::string(kRuntimeMeshPrefix) + std::to_string(handles[i]);
            MorphMesh mm;
            mm.mesh = gpu_meshes[i];
            mm.vertex_count = m.vertex_count;
            mm.stride = (uint32_t)stride;
            mm.layout = batch.vertex_layout;
            mm.default_weights = m.morph.default_weights;
            mm.gpu_ok = morph_gpu_active[i] != 0;
            mm.gpu_normals = mm.gpu_ok && (m.morph.flags & 1u) != 0;
            mm.applied_weights = mm.gpu_ok ? std::vector<float>{} : m.morph.default_weights;
            /* GPU morph：增量已进 gfx storage buffer；CPU base/targets 不需要（也不常驻内存）。
             * CPU 回退：base 用 2/3 归一化副本、0/1 原切片副本，targets 用于 update_mesh 重算。 */
            if (!mm.gpu_ok) {
                mm.base = mesh_upload_layout_skinned(batch.vertex_layout)
                              ? std::move(vertex_copies[i])
                              : std::move(morph_bases[i]);
                mm.targets = std::move(morph_targets[i]);
            }
            morph_meshes.emplace(path, std::move(mm));
        }
    }
    next_uploaded_mesh = first_handle + (int32_t)mesh_count;
    for (size_t i = 0; i < mesh_count; ++i)
        mesh_stats[gpu_meshes[i]] = MeshStats{ batch.meshes[i].vertex_count, batch.meshes[i].index_count };

    std::string handle_list;
    handle_list.reserve(handles.size() * 4);
    for (size_t i = 0; i < handles.size(); ++i) {
        if (i) handle_list += ',';
        handle_list += std::to_string(handles[i]);
    }
    std::print("runtime: mesh_upload_batch handles=[{}] meshes={} materials={} submeshes={} "
               "verts={} tris={} bytes={} layout={} morph_meshes={}\n",
               handle_list, (long long)mesh_count, (long long)batch.materials.size(),
               (long long)batch.total_submeshes, (long long)batch.total_vertices,
               (long long)(batch.total_indices / 3), (unsigned long long)batch.total_bytes,
               (long long)batch.vertex_layout, (long long)batch.total_morph_meshes);
    /* CPU 回退：默认权重非零的 morph 网格在提交后应用一次；GPU 路径由逐 draw 权重表达，
     * 不在上传期应用（否则 GPU 再乘一遍 = 双重形变）。MAQUE_MORPH=0（!morph_enabled）时上传
     * morph 不参与（基础网格，与 glTF 路径一致）。apply_morph 失败只告警、不回滚上传。 */
    for (size_t i = 0; i < mesh_count; ++i) {
        const BatchMeshSpec& m = batch.meshes[i];
        if (!m.morph.present || morph_gpu_active[i] || !morph_enabled) continue;
        bool any_w = false;
        for (float w : m.morph.default_weights) {
            if (w != 0.0F) {
                any_w = true;
                break;
            }
        }
        if (!any_w) continue;
        const std::string path = std::string(kRuntimeMeshPrefix) + std::to_string(handles[i]);
        (void)apply_morph(path, m.morph.default_weights);
    }
    if (render3d_info) {
        for (size_t i = 0; i < mesh_count; ++i) {
            if (!batch.meshes[i].morph.present) continue;
            const std::string path = std::string(kRuntimeMeshPrefix) + std::to_string(handles[i]);
            auto mit = morph_meshes.find(path);
            if (mit == morph_meshes.end()) continue;
            std::print("runtime: morph mesh '{}' targets={} vertices={} stride={} gpu={}\n", path,
                       (int)batch.meshes[i].morph.target_count,
                       (long long)mit->second.vertex_count,
                       (long long)mit->second.stride, mit->second.gpu_ok ? 1 : 0);
        }
    }
    out_handles = std::move(handles);
    return true;
}

bool Engine::set_uploaded_morph_weights(int32_t entity, const float* weights, uint32_t count) {
    if (!scene) return false;
    SceneNode* node = scene->at(entity);
    if (!node) return false;
    if (count > 8) return false;
    if (count > 0 && !weights) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!std::isfinite(weights[i])) return false;
    /* 实体可达的上传 morph：MeshRenderer.mesh_path 或 LodGroup.levels[].mesh_path 是
     * "runtime://<handle>"，且该 handle 对应 UploadedMesh 已建立 MorphMesh。 */
    auto has_uploaded_morph = [this](const std::string& mesh_path) {
        if (!is_runtime_mesh_path(mesh_path)) return false;
        const int32_t handle = parse_runtime_mesh_path(mesh_path);
        if (handle <= 0) return false;
        auto uit = uploaded_meshes.find(handle);
        if (uit == uploaded_meshes.end()) return false;
        auto mit = morph_meshes.find(std::string(kRuntimeMeshPrefix) + std::to_string(handle));
        if (mit == morph_meshes.end()) return false;
        const MorphMesh& mm = mit->second;
        return mm.mesh >= 0 && mm.mesh == uit->second.mesh && (mm.gpu_ok || !mm.targets.empty());
    };
    bool reachable = false;
    if (const auto* mr = component<render::MeshRenderer>(*node))
        reachable = has_uploaded_morph(mr->mesh_path);
    if (!reachable) {
        if (const auto* lg = component<render::LodGroup>(*node)) {
            for (const render::LodLevel& lv : lg->levels) {
                if (has_uploaded_morph(lv.mesh_path)) {
                    reachable = true;
                    break;
                }
            }
        }
    }
    if (!reachable) return false;
    if (count == 0) {
        uploaded_morph_weights.erase(entity);
        return true;
    }
    uploaded_morph_weights[entity] = std::vector<float>(weights, weights + count);
    return true;
}

int32_t Engine::resolve_runtime_mesh(const std::string& path) const {
    const int32_t handle = parse_runtime_mesh_path(path);
    if (handle <= 0) return -1;
    auto it = uploaded_meshes.find(handle);
    return it == uploaded_meshes.end() ? -1 : it->second.mesh;
}

}  // namespace maque::rt
