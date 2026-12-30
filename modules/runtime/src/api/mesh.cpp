/* 宿主 API · 运行时程序化网格上传与 morph 权重（host.mesh_upload / mesh_upload_batch / mesh_morph_set）：
 *   mesh_upload(vertices: bytes, indices: bytes) -> bytes
 *   mesh_upload_batch(vertices: bytes, indices: bytes, spec: bytes, morphs?: bytes) -> bytes
 *   mesh_morph_set(entity: float, weights: bytes) -> bytes
 * 单网格返回 4 字节小端 int32 网格句柄（-1 = 校验失败/GPU 创建失败）；批量成功返回
 * 4 * mesh_count 字节小端 int32 句柄数组（与 spec.meshes 同序），任何失败返回单个 -1（4B）。
 * mesh_morph_set：weights 为 1..8 个小端 f32（空 bytes 清除覆盖），返回 4B 小端 int32 1/0。
 * JS 侧用
 *   const h = new DataView(mesh_upload(new Uint8Array(vbuf), new Uint8Array(ibuf)).buffer)
 *               .getInt32(0, true);
 * 解码后把 render.MeshRenderer.mesh_path 设成 "runtime://" + h 即可渲染（批量见 docs/41）。
 * 顶点布局 0..3（48/56/72/80B，见 docs/41），索引 uint32 三角列表。 */
#include "../runtime_engine.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace maque::rt;

namespace {

void release_bytes(void*, void* data) { std::free(data); }

/* 固定 4 字节小端 int32 结果（VM 复制后经 release 释放）。 */
mq_script_bytes_result handle_result(int32_t handle) {
    mq_script_bytes_result out{};
    out.data = std::malloc(4);
    if (!out.data) return out;
    auto* p = static_cast<uint8_t*>(out.data);
    const uint32_t u = static_cast<uint32_t>(handle);
    p[0] = static_cast<uint8_t>(u & 0xFFu);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((u >> 24) & 0xFFu);
    out.size = 4;
    out.release = release_bytes;
    return out;
}

/* 句柄数组 → 4 * count 字节小端 int32（失败/空返回单个 -1）。 */
mq_script_bytes_result handles_result(const std::vector<int32_t>& handles) {
    if (handles.empty()) return handle_result(-1);
    mq_script_bytes_result out{};
    const size_t nbytes = handles.size() * 4u;
    out.data = std::malloc(nbytes);
    if (!out.data) return out;
    auto* p = static_cast<uint8_t*>(out.data);
    for (size_t i = 0; i < handles.size(); ++i) {
        const uint32_t u = static_cast<uint32_t>(handles[i]);
        p[i * 4 + 0] = static_cast<uint8_t>(u & 0xFFu);
        p[i * 4 + 1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
        p[i * 4 + 2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
        p[i * 4 + 3] = static_cast<uint8_t>((u >> 24) & 0xFFu);
    }
    out.size = nbytes;
    out.release = release_bytes;
    return out;
}

}  // namespace

namespace host {

mq_script_bytes_result mesh_upload(void* ctx, mq_script_bytes_view vertices,
                                   mq_script_bytes_view indices) {
    auto* eng = static_cast<Engine*>(ctx);
    if (!eng) return handle_result(-1);
    const auto* vb = static_cast<const uint8_t*>(vertices.data);
    const auto* ib = static_cast<const uint8_t*>(indices.data);
    const int32_t handle = eng->upload_runtime_mesh(vb, vertices.size, ib, indices.size);
    return handle_result(handle);
}

mq_script_bytes_result mesh_upload_batch(void* ctx, mq_script_bytes_view vertices,
                                         mq_script_bytes_view indices,
                                         mq_script_bytes_view spec,
                                         mq_script_bytes_view morphs) {
    auto* eng = static_cast<Engine*>(ctx);
    if (!eng) return handle_result(-1);
    const auto* vb = static_cast<const uint8_t*>(vertices.data);
    const auto* ib = static_cast<const uint8_t*>(indices.data);
    const auto* sb = static_cast<const uint8_t*>(spec.data);
    const auto* mb = static_cast<const uint8_t*>(morphs.data);
    std::vector<int32_t> handles;
    if (!eng->upload_runtime_mesh_batch(vb, vertices.size, ib, indices.size, sb, spec.size,
                                        mb, morphs.size, handles) || handles.empty())
        return handle_result(-1);
    return handles_result(handles);
}

/* weights = 0/4/…/32 字节小端 f32（0 个 = 清除覆盖，1..8 个 = 设置覆盖）；其余一律 0。 */
mq_script_bytes_result mesh_morph_set(void* ctx, float entity, mq_script_bytes_view weights) {
    auto* eng = static_cast<Engine*>(ctx);
    if (!eng) return handle_result(0);
    if (!std::isfinite(entity) || entity < 0.0F ||
        static_cast<double>(entity) > 2147483647.0 || std::floor(entity) != entity)
        return handle_result(0);
    const int32_t eid = static_cast<int32_t>(entity);
    const auto* wb = static_cast<const uint8_t*>(weights.data);
    if (weights.size == 0) {
        return handle_result(eng->set_uploaded_morph_weights(eid, nullptr, 0) ? 1 : 0);
    }
    if (!wb || weights.size % sizeof(float) != 0) return handle_result(0);
    const size_t count = weights.size / sizeof(float);
    if (count > 8) return handle_result(0);
    float w[8] = {};
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = wb + i * 4u;
        const uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
                           ((uint32_t)p[3] << 24);
        std::memcpy(&w[i], &u, sizeof(float));
    }
    return handle_result(eng->set_uploaded_morph_weights(eid, w, (uint32_t)count) ? 1 : 0);
}

}  // namespace host
