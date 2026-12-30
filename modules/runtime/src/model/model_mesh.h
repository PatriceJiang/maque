/* MQM v1 几何构建核心：图元 / 变换 / 法线自动平滑 / 48B 顶点打包。
 *
 * 纯 CPU、无 Engine 依赖；坐标 Y-up、右手系，尺寸单位与 DSL 一致（单位换算在
 * mesh_finalize 中一次性完成）。图元顶点只存 pos + uv；法线在 finalize 时按
 * 二面角阈值自动平滑（默认 35°），与 Sculta 的观感接近：
 *   - box 各面 90° → 硬边；24 段圆柱/球 → 侧面平滑、端盖硬边；
 *   - 低段数（如 6 段）圆柱的二面角 > 35° → 自然呈现多边形硬边；
 *   - 需要更平滑时用 smooth(60)，需要全平面时用 flat()。
 *
 * 变换约定：矩阵列主序，M * v；mat_mul(a,b) 表示先 b 后 a；rot 欧拉角为度，Rz·Ry·Rx。
 * 仅支持正缩放（镜像/负缩放不在 v1，脚本侧请用节点变换翻面并自行处理材质 side）。 */
#pragma once

#include <cstdint>
#include <vector>

namespace maque::rt::mdl {

struct MeshData {
    struct Vertex {
        float x = 0.0F, y = 0.0F, z = 0.0F;
        float u = 0.0F, v = 0.0F;
    };
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;  /* 三角列表，CCW 朝外 */
};

struct Mat4f {
    float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
};

struct MeshBounds {
    float min[3] = { 0.0F, 0.0F, 0.0F };
    float max[3] = { 0.0F, 0.0F, 0.0F };
};

struct FinalMesh {
    std::vector<float> vertices;    /* 12 floats/顶点：pos3 normal3 tangent4 uv2 */
    std::vector<uint32_t> indices;
    MeshBounds bounds;
    uint32_t vertex_count = 0;
    uint32_t triangle_count = 0;
};

Mat4f mat_identity();
Mat4f mat_translate(float x, float y, float z);
Mat4f mat_rotate_deg(float rx, float ry, float rz);
Mat4f mat_scale(float sx, float sy, float sz);
Mat4f mat_mul(const Mat4f& a, const Mat4f& b);

/* 图元（Y-up，居中于原点；尺寸为 DSL 单位）。segs/rings 由调用方夹好。 */
MeshData mesh_box(float sx, float sy, float sz);
MeshData mesh_cyl(float r, float h, int segs);
MeshData mesh_cone(float r0, float r1, float h, int segs);
MeshData mesh_sphere(float r, int segs, int rings);
MeshData mesh_capsule(float r, float h, int segs, int rings);  /* h = 总高，要求 h >= 2r */
MeshData mesh_torus(float major_r, float minor_r, int segs, int rings);
MeshData mesh_pipe(float r_out, float r_in, float h, int segs);

void mesh_transform(MeshData& mesh, const Mat4f& xf);
MeshData mesh_copy_transformed(const MeshData& mesh, const Mat4f& xf);
/* 把 src 经 xf 变换后追加到 dst（索引自动加偏移）。 */
void mesh_append(MeshData& dst, const MeshData& src, const Mat4f& xf);
MeshBounds mesh_bounds(const MeshData& mesh);

/* 自动平滑 + 单位换算 + 打包。smooth_angle_deg: 0=全平面，180=尽量平滑；非法值按 0 处理。
 * unit_scale 乘到位置与 UV（UV 以模型单位生成，最终统一为米）。三角形按最终绕序计算法线。 */
FinalMesh mesh_finalize(const MeshData& mesh, float smooth_angle_deg, float unit_scale);

}  // namespace maque::rt::mdl
