/* 运行时程序化网格上传（host.mesh_upload）的引擎侧实现：
 *   校验（render/mesh_upload.h）→ gfx create_mesh（48B/顶点布局 0）→ 记录句柄/AABB/统计。
 * 渲染通过 render.MeshRenderer.mesh_path = "runtime://<handle>" 走 load_mesh / extract_3d；
 * 拾取（pick.cpp）用同一份本地 AABB 做 OBB 测试；阴影/CSM/视锥剔除由 gfx 按 create_mesh
 * 传入的 bounds 计算。clear_asset_caches 里与 primitive_meshes 一起销毁。 */
#include "../runtime_engine.h"
#include "mesh_upload.h"

namespace maque::rt {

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

int32_t Engine::resolve_runtime_mesh(const std::string& path) const {
    const int32_t handle = parse_runtime_mesh_path(path);
    if (handle <= 0) return -1;
    auto it = uploaded_meshes.find(handle);
    return it == uploaded_meshes.end() ? -1 : it->second.mesh;
}

}  // namespace maque::rt
