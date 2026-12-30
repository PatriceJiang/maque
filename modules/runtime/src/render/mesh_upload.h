/* 运行时程序化网格上传（host.mesh_upload）的纯校验/包围盒逻辑。
 *
 * 顶点布局与 runtime 内建 cube / 程序化图元完全一致（48B = 12×f32）：
 *   pos.xyz, normal.xyz, tangent.xyzw, uv.xy
 * 索引 uint32、三角列表。校验通过后由 Engine::upload_runtime_mesh 交给 gfx create_mesh，
 * 返回 4 字节小端 int32 句柄（JS 侧 DataView.getInt32(0, true) 解码，-1 = 失败）。
 *
 * 本头不依赖 gfx/Engine（单测直接包含），只做尺寸/范围/索引/有限性检查 + 本地 AABB。 */
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace maque::rt {

inline constexpr const char* kRuntimeMeshPrefix = "runtime://";
inline constexpr size_t kMeshUploadVertexStride = 48;          /* 12 × f32 */
inline constexpr size_t kMeshUploadMaxVertices = 2000000;      /* 2M 顶点（96 MB） */
inline constexpr size_t kMeshUploadMaxIndices = 6000000;       /* 6M 索引（24 MB / 2M 三角） */
inline constexpr size_t kMeshUploadMaxHandles = 1024;          /* 每场景句柄上限（切场景释放） */
inline constexpr uint64_t kMeshUploadMaxTotalBytes = 512ull * 1024ull * 1024ull;   /* 每场景上传总字节上限 */
inline constexpr float  kMeshUploadRangeLimit = 1.0e6F;        /* 单分量合理上限（防 NaN/Inf/溢出） */

/* 一次上传的概要：顶点/索引数量 + 本地 AABB（拾取 OBB、阴影拟合、视锥剔除共用）。 */
struct RuntimeMeshUploadInfo {
    uint32_t vertex_count = 0;
    uint32_t index_count = 0;
    float bounds_min[3] = { 0.0F, 0.0F, 0.0F };
    float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
};

/* mesh_path 是否指向运行时上传网格（"runtime://<handle>"）。 */
inline bool is_runtime_mesh_path(const std::string& path) {
    return path.rfind(kRuntimeMeshPrefix, 0) == 0;
}

/* 解析 "runtime://<handle>"：仅接受正整数句柄（无符号、无前后缀）；非法返回 -1。
 * 句柄单调递增、场景重载不回退 → 旧 runtime:// 不会别名到新上传的网格。 */
inline int32_t parse_runtime_mesh_path(const std::string& path) {
    constexpr std::string_view prefix = "runtime://";
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) return -1;
    uint64_t value = 0;
    for (size_t i = prefix.size(); i < path.size(); ++i) {
        const char c = path[i];
        if (c < '0' || c > '9') return -1;
        value = value * 10u + (uint64_t)(c - '0');
        if (value > 0x7FFFFFFFu) return -1;
    }
    return value >= 1 ? (int32_t)value : -1;
}

/* 校验一次 mesh_upload 输入并计算本地 AABB。失败返回 false 并（可选）给出原因。
 * 规则：顶点 48B 对齐、≥3 且 ≤2M；全部 12 个 float 有限且 |v| ≤ 1e6；
 *       索引 4B 对齐、3 的倍数（三角列表）、≥3 且 ≤6M、每项 < vertex_count。 */
inline bool validate_mesh_upload(const uint8_t* vertices, size_t vertex_bytes,
                                 const uint8_t* indices, size_t index_bytes,
                                 RuntimeMeshUploadInfo* out, const char** error = nullptr) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (!vertices || vertex_bytes == 0) return fail("vertices 为空");
    if (vertex_bytes % kMeshUploadVertexStride != 0) return fail("vertices 字节数不是 48 的倍数");
    const size_t nv = vertex_bytes / kMeshUploadVertexStride;
    if (nv < 3) return fail("顶点数少于 3");
    if (nv > kMeshUploadMaxVertices) return fail("顶点数超过上限 2000000");
    if (!indices || index_bytes == 0) return fail("indices 为空");
    if (index_bytes % sizeof(uint32_t) != 0) return fail("indices 字节数不是 4 的倍数");
    const size_t ni = index_bytes / sizeof(uint32_t);
    if (ni < 3) return fail("索引数少于 3");
    if (ni % 3 != 0) return fail("索引数不是 3 的倍数（三角列表）");
    if (ni > kMeshUploadMaxIndices) return fail("索引数超过上限 6000000");

    float mn[3] = { 1.0e30F, 1.0e30F, 1.0e30F };
    float mx[3] = { -1.0e30F, -1.0e30F, -1.0e30F };
    for (size_t i = 0; i < nv; ++i) {
        float f[12];
        std::memcpy(f, vertices + i * kMeshUploadVertexStride, sizeof f);
        for (int k = 0; k < 12; ++k) {
            if (!std::isfinite(f[k])) return fail("顶点含 NaN/Inf");
            if (std::fabs(f[k]) > kMeshUploadRangeLimit) return fail("顶点分量超出 ±1e6");
        }
        for (int k = 0; k < 3; ++k) {
            if (f[k] < mn[k]) mn[k] = f[k];
            if (f[k] > mx[k]) mx[k] = f[k];
        }
    }
    for (size_t i = 0; i < ni; ++i) {
        uint32_t idx = 0;
        std::memcpy(&idx, indices + i * sizeof(uint32_t), sizeof idx);
        if (idx >= (uint32_t)nv) return fail("索引越界（>= vertex_count）");
    }
    if (out) {
        out->vertex_count = (uint32_t)nv;
        out->index_count = (uint32_t)ni;
        for (int k = 0; k < 3; ++k) {
            out->bounds_min[k] = mn[k];
            out->bounds_max[k] = mx[k];
        }
    }
    return true;
}

}  // namespace maque::rt
