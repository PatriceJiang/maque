/* 运行时程序化网格上传单测（host.mesh_upload 的校验/包围盒/句柄解析；不依赖 wgpu/Engine）。
 * 覆盖：合法三角网格的 AABB/统计、尺寸与索引越界/非有限值/超上限拒绝、runtime:// 句柄解析。 */
#include "render/mesh_upload.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <print>
#include <string>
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

    if (g_fail != 0) {
        std::print("mesh_upload_test: {} FAILED\n", g_fail);
        return 1;
    }
    std::print("mesh_upload_test: PASS\n");
    return 0;
}
