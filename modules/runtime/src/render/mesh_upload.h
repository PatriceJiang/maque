/* 运行时程序化网格上传（host.mesh_upload）的纯校验/包围盒逻辑。
 *
 * 布局 0（默认，48B = 12×f32）：pos.xyz, normal.xyz, tangent.xyzw, uv.xy
 * 批量上传额外支持（docs/41）：
 *   1 = 56B：pos3 + normal3 + color4 + uv0 2 + uv1 2
 *   2 = 72B：布局 0 + joints u16×4 + weights f32×4
 *   3 = 80B：布局 1 + joints u16×4 + weights f32×4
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
#include <vector>

namespace maque::rt {

inline constexpr const char* kRuntimeMeshPrefix = "runtime://";
inline constexpr size_t kMeshUploadVertexStride = 48;          /* 12 × f32 */
inline constexpr size_t kMeshUploadMorphStride = 32;           /* 8 × f32 / target / vertex */
inline constexpr uint32_t kMeshUploadMaxMorphTargets = 8;
inline constexpr size_t kMeshUploadMaxVertices = 2000000;      /* 2M 顶点（96 MB） */
inline constexpr size_t kMeshUploadMaxIndices = 6000000;       /* 6M 索引（24 MB / 2M 三角） */
inline constexpr size_t kMeshUploadMaxHandles = 1024;          /* 每场景句柄上限（切场景释放） */
inline constexpr uint64_t kMeshUploadMaxTotalBytes = 512ull * 1024ull * 1024ull;   /* 每场景上传总字节上限 */
inline constexpr float  kMeshUploadRangeLimit = 1.0e6F;        /* 单分量合理上限（防 NaN/Inf/溢出） */
inline constexpr uint32_t kMeshUploadMaxJoints = 256;          /* gfx 蒙皮 palette 上限（关节下标 0..255） */

/* 顶点布局 0..3 → 每顶点字节数（非法布局返回 0）。布局 2/3 尾部是 joints u16×4 + weights f32×4。 */
inline constexpr size_t mesh_upload_vertex_stride(int32_t layout) {
    switch (layout) {
        case 0: return 48;
        case 1: return 56;
        case 2: return 72;
        case 3: return 80;
        default: return 0;
    }
}
inline constexpr bool mesh_upload_layout_skinned(int32_t layout) { return layout == 2 || layout == 3; }
/* 布局 0/2 的基础块 48B（pos3/nrm3/tan4/uv2）；布局 1/3 的基础块 56B（pos3/nrm3/color4/uv2+uv2）。 */
inline constexpr size_t mesh_upload_layout_base_bytes(int32_t layout) {
    return (layout == 1 || layout == 3) ? 56 : 48;
}

/* 一次上传的概要：顶点/索引数量 + 本地 AABB（拾取 OBB、阴影拟合、视锥剔除共用）。 */
struct RuntimeMeshUploadInfo {
    uint32_t vertex_count = 0;
    uint32_t index_count = 0;
    float bounds_min[3] = { 0.0F, 0.0F, 0.0F };
    float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
    int32_t vertex_layout = 0;
    uint32_t max_joint = 0;         /* 布局 2/3：本切片 joints u16 的最大值；其它布局为 0 */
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

/* 按 vertex_layout（0..3）校验一次 batch 切片并计算本地 AABB / max_joint：
 *   - 顶点字节数必须是布局 stride 的倍数、≥3 且 ≤2M；索引规则同 validate_mesh_upload；
 *   - 基础块（布局 0/2：12×f32；布局 1/3：14×f32）全部有限且 |v| ≤ 1e6（bounds 取 pos.xyz）；
 *   - 布局 2/3 额外校验 weights 4×f32 有限、非负、和 > 0（不在此处归一化；上传副本用
 *     normalize_mesh_upload_weights），并记录 joints u16 的最大值到 max_joint。
 * 索引值相对本次传入的顶点切片（局部 0..vertex_count-1）。 */
inline bool validate_mesh_upload_layout(const uint8_t* vertices, size_t vertex_bytes,
                                        const uint8_t* indices, size_t index_bytes,
                                        int32_t vertex_layout, RuntimeMeshUploadInfo* out,
                                        const char** error = nullptr) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    const size_t stride = mesh_upload_vertex_stride(vertex_layout);
    if (stride == 0) return fail("vertex_layout 必须为 0..3");
    if (!vertices || vertex_bytes == 0) return fail("vertices 为空");
    if (vertex_bytes % stride != 0) return fail("vertices 字节数不是顶点布局 stride 的倍数");
    const size_t nv = vertex_bytes / stride;
    if (nv < 3) return fail("顶点数少于 3");
    if (nv > kMeshUploadMaxVertices) return fail("顶点数超过上限 2000000");
    if (!indices || index_bytes == 0) return fail("indices 为空");
    if (index_bytes % sizeof(uint32_t) != 0) return fail("indices 字节数不是 4 的倍数");
    const size_t ni = index_bytes / sizeof(uint32_t);
    if (ni < 3) return fail("索引数少于 3");
    if (ni % 3 != 0) return fail("索引数不是 3 的倍数（三角列表）");
    if (ni > kMeshUploadMaxIndices) return fail("索引数超过上限 6000000");

    const size_t base_bytes = mesh_upload_layout_base_bytes(vertex_layout);
    const size_t base_floats = base_bytes / sizeof(float);
    const bool skinned = mesh_upload_layout_skinned(vertex_layout);
    float mn[3] = { 1.0e30F, 1.0e30F, 1.0e30F };
    float mx[3] = { -1.0e30F, -1.0e30F, -1.0e30F };
    uint32_t max_joint = 0;
    for (size_t i = 0; i < nv; ++i) {
        const uint8_t* row = vertices + i * stride;
        float f[14];
        std::memcpy(f, row, base_bytes);
        for (size_t k = 0; k < base_floats; ++k) {
            if (!std::isfinite(f[k])) return fail("顶点基础分量含 NaN/Inf");
            if (std::fabs(f[k]) > kMeshUploadRangeLimit) return fail("顶点基础分量超出 ±1e6");
        }
        for (int k = 0; k < 3; ++k) {
            if (f[k] < mn[k]) mn[k] = f[k];
            if (f[k] > mx[k]) mx[k] = f[k];
        }
        if (skinned) {
            uint16_t joints[4];
            std::memcpy(joints, row + base_bytes, sizeof joints);
            for (int k = 0; k < 4; ++k)
                if ((uint32_t)joints[k] > max_joint) max_joint = (uint32_t)joints[k];
            float w[4];
            std::memcpy(w, row + base_bytes + sizeof joints, sizeof w);
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) {
                if (!std::isfinite(w[k])) return fail("蒙皮权重含 NaN/Inf");
                if (w[k] < 0.0F) return fail("蒙皮权重不能为负数");
                sum += (double)w[k];
            }
            if (!(sum > 0.0)) return fail("蒙皮权重和必须大于 0");
        }
    }
    for (size_t i = 0; i < ni; ++i) {
        uint32_t idx = 0;
        std::memcpy(&idx, indices + i * sizeof(uint32_t), sizeof idx);
        if (idx >= (uint32_t)nv) return fail("索引越界（>= vertex_count）");
    }
    if (skinned && max_joint >= kMeshUploadMaxJoints)
        return fail("关节下标超出上限 255（gfx 蒙皮 palette 上限 256）");
    if (out) {
        out->vertex_count = (uint32_t)nv;
        out->index_count = (uint32_t)ni;
        for (int k = 0; k < 3; ++k) {
            out->bounds_min[k] = mn[k];
            out->bounds_max[k] = mx[k];
        }
        out->vertex_layout = vertex_layout;
        out->max_joint = max_joint;
    }
    return true;
}

/* 复制一份上传用顶点缓冲并归一化布局 2/3 的蒙皮权重（每顶点 weights / sum，和变为 1；
 * 基础块与 joints 原样保留）。布局 0/1 等价于整段复制。调用前应已通过
 * validate_mesh_upload_layout；权重非法（非有限/负/零和）返回 false。 */
inline bool normalize_mesh_upload_weights(const uint8_t* vertices, size_t vertex_bytes,
                                          int32_t vertex_layout, std::vector<uint8_t>& out) {
    out.clear();
    const size_t stride = mesh_upload_vertex_stride(vertex_layout);
    if (!vertices || stride == 0 || vertex_bytes % stride != 0) return false;
    out.assign(vertices, vertices + vertex_bytes);
    if (!mesh_upload_layout_skinned(vertex_layout)) return true;
    const size_t woff = mesh_upload_layout_base_bytes(vertex_layout) + 8;   /* 跳过 joints u16×4 */
    const size_t nv = vertex_bytes / stride;
    for (size_t i = 0; i < nv; ++i) {
        uint8_t* row = out.data() + i * stride;
        float w[4];
        std::memcpy(w, row + woff, sizeof w);
        double sum = 0.0;
        for (int k = 0; k < 4; ++k) {
            if (!std::isfinite(w[k]) || w[k] < 0.0F) return false;
            sum += (double)w[k];
        }
        if (!(sum > 0.0)) return false;
        for (int k = 0; k < 4; ++k) w[k] = (float)((double)w[k] / sum);
        std::memcpy(row + woff, w, sizeof w);
    }
    return true;
}

}  // namespace maque::rt
