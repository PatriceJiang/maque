/* CSM 级联阴影拟合 + 多维 CPU 剔除（视锥 / 距离 / 小物体屏幕尺寸 / 粗粒度保守软深度遮挡）。
 * 纯数学模块，无 WGPU 依赖，可独立单元测试。 */
#pragma once

#include <cstdint>

namespace maque::gfx {

struct CullPlane {
    float n[3];
    float d;
};

struct WorldBounds {
    float min[3];
    float max[3];
    float center[3];
    float radius;
    float corners[8][3];
};

struct CsmCascade {
    float vp[16];
    float split_near;
    float split_far;
    float texel_world;
    float depth_range;
    float bias;
    CullPlane planes[6];
};

struct CsmPlan {
    int32_t count = 0;
    int32_t resolution = 1024;
    float max_distance = 80.0F;
    float blend_ratio = 0.15F;
    float normal_bias = 0.02F;
    float fade_ratio = 0.15F;
    CsmCascade cascades[4] = {};
};

/* 列主序 4×4 矩阵运算与投影解析 */
void mat4_mul_f(const float* a, const float* b, float* out);
void mat4_invert_f(const float* m, float* out);
void mat4_look_at_f(const float eye[3], const float ctr[3], const float up[3], float* out);
void mat4_ortho_f(float zn, float zf, float half, float* out);
void mat4_ortho_box_f(float l, float r, float b, float t, float zn, float zf, float* out);
void extract_camera_near_far(const float proj[16], float* out_near, float* out_far);

/* 视锥 / 包围盒 / 距离 / 小物体剔除 */
void cull_planes_from_vp(const float* m, CullPlane out[6]);
WorldBounds compute_world_bounds(const float bmin[3], const float bmax[3], const float model[16]);
bool sphere_outside_frustum(const float center[3], float radius, const CullPlane planes[6]);
bool aabb_outside_frustum(const float wmin[3], const float wmax[3], const CullPlane planes[6]);
bool bounds_outside_frustum(const WorldBounds& wb, const CullPlane planes[6]);
bool bounds_beyond_distance(const WorldBounds& wb, const float eye[3], float max_dist);
float projected_sphere_diameter_px(const WorldBounds& wb, const float view[16], const float proj[16],
                                   float viewport_h);

/* 4 级 CSM 计算：Practical Split Scheme + 子视锥外接球 + 世界纹素对齐（Texel Snapping） */
CsmPlan compute_csm_plan(const float cam_view[16], const float cam_proj[16],
                         const float light_dir[3], int32_t cascade_count, int32_t resolution,
                         float split_lambda, float max_distance, float cascade_blend,
                         float normal_bias, float fade_ratio, float base_bias_override);

/* 保守软深度遮挡缓冲（64×32）：
 *   · rasterize_occluder_box：光栅化标记为遮挡体的 OBB 6 个面，只覆盖完全落在三角形内部的粗像素，
 *     并记录该像素内三角形的最大深度（严格保守，不产生假遮挡误剔）。
 *   · is_occluded：将待测 OBB 8 角点投影到 NDC，与覆盖区域的最深缓冲比较，仅当物体最近点严格
 *     位于遮挡体之后才返回 true。 */
class CoarseOccluderZBuffer {
public:
    static constexpr int kW = 64;
    static constexpr int kH = 32;

    void clear();
    void rasterize_occluder_box(const WorldBounds& wb, const float vp[16]);
    bool is_occluded(const WorldBounds& wb, const float vp[16]) const;
    uint32_t occluder_count() const { return occluders_; }
    const float* data() const { return depth_; }

private:
    float depth_[kW * kH] = {};
    uint32_t occluders_ = 0;

    void rasterize_quad_conservative(const float p0[3], const float p1[3],
                                     const float p2[3], const float p3[3]);
};

}  // namespace maque::gfx
