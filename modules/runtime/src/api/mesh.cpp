/* 宿主 API · 运行时程序化网格上传（host.mesh_upload）：
 *   mesh_upload(vertices: bytes, indices: bytes) -> bytes
 * 返回 4 字节小端 int32 网格句柄（-1 = 校验失败/GPU 创建失败）。JS 侧用
 *   const h = new DataView(mesh_upload(new Uint8Array(vbuf), new Uint8Array(ibuf)).buffer)
 *               .getInt32(0, true);
 * 解码后把 render.MeshRenderer.mesh_path 设成 "runtime://" + h 即可渲染。
 * 顶点布局与 runtime 程序化图元一致（48B：pos3|normal3|tangent4|uv2），索引 uint32 三角列表。 */
#include "../runtime_engine.h"

#include <cstdint>
#include <cstdlib>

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

}  // namespace host
