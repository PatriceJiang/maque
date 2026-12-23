/* CSM 级联阴影拟合与多维 CPU 剔除实现（纯数学，无 WGPU 依赖）。 */
#include "csm_culling.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace maque::gfx {

void mat4_mul_f(const float* a, const float* b, float* o) {
    float r[16];
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            r[c * 4 + row] = a[0 * 4 + row] * b[c * 4 + 0] + a[1 * 4 + row] * b[c * 4 + 1] +
                             a[2 * 4 + row] * b[c * 4 + 2] + a[3 * 4 + row] * b[c * 4 + 3];
    std::memcpy(o, r, sizeof r);
}

void mat4_invert_f(const float* m, float* out) {
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] +
             m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] -
             m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] +
             m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] -
              m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] -
             m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] +
             m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] -
             m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] +
              m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] +
             m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] -
             m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] +
              m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] -
              m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] -
             m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] +
             m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] -
              m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (std::fabs(det) < 1e-20F) {
        std::memset(out, 0, sizeof(float) * 16);
        out[0] = out[5] = out[10] = out[15] = 1.0F;
        return;
    }
    det = 1.0F / det;
    for (int i = 0; i < 16; ++i) out[i] = inv[i] * det;
}

void mat4_look_at_f(const float eye[3], const float ctr[3], const float up[3], float* m) {
    float f[3] = { ctr[0] - eye[0], ctr[1] - eye[1], ctr[2] - eye[2] };
    float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (fl < 1e-6F) { f[0] = 0.0F; f[1] = 0.0F; f[2] = -1.0F; fl = 1.0F; }
    f[0] /= fl; f[1] /= fl; f[2] /= fl;
    float sx = f[1] * up[2] - f[2] * up[1];
    float sy = f[2] * up[0] - f[0] * up[2];
    float sz = f[0] * up[1] - f[1] * up[0];
    float sl = std::sqrt(sx * sx + sy * sy + sz * sz);
    if (sl < 1e-6F) { sx = 1.0F; sy = 0.0F; sz = 0.0F; sl = 1.0F; }
    sx /= sl; sy /= sl; sz /= sl;
    const float ux = sy * f[2] - sz * f[1], uy = sz * f[0] - sx * f[2], uz = sx * f[1] - sy * f[0];
    m[0] = sx; m[4] = sy; m[8] = sz; m[12] = -(sx * eye[0] + sy * eye[1] + sz * eye[2]);
    m[1] = ux; m[5] = uy; m[9] = uz; m[13] = -(ux * eye[0] + uy * eye[1] + uz * eye[2]);
    m[2] = -f[0]; m[6] = -f[1]; m[10] = -f[2]; m[14] = f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2];
    m[3] = 0.0F; m[7] = 0.0F; m[11] = 0.0F; m[15] = 1.0F;
}

void mat4_ortho_f(float zn, float zf, float half, float* m) {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = 1.0F / half; m[5] = 1.0F / half;
    m[10] = 1.0F / (zf - zn); m[14] = -zn / (zf - zn); m[15] = 1.0F;
}

void mat4_ortho_box_f(float l, float r, float b, float t, float zn, float zf, float* m) {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = 2.0F / (r - l);
    m[5] = 2.0F / (t - b);
    m[10] = 1.0F / (zf - zn);
    m[12] = -(r + l) / (r - l);
    m[13] = -(t + b) / (t - b);
    m[14] = -zn / (zf - zn);
    m[15] = 1.0F;
}

void extract_camera_near_far(const float proj[16], float* out_near, float* out_far) {
    float zn = 0.1F, zf = 100.0F;
    if (std::fabs(proj[11] + 1.0F) < 1e-3F && std::fabs(proj[15]) < 1e-3F) {
        /* 透视：m[10] = zf/(zn-zf), m[14] = zn*zf/(zn-zf) */
        if (std::fabs(proj[10]) > 1e-6F && std::fabs(proj[10] + 1.0F) > 1e-7F) {
            zn = proj[14] / proj[10];
            zf = proj[14] / (proj[10] + 1.0F);
        }
    } else if (std::fabs(proj[15] - 1.0F) < 1e-3F && std::fabs(proj[10]) > 1e-7F) {
        /* 正交：m[10] = 1/(zn-zf), m[14] = zn/(zn-zf) */
        zn = proj[14] / proj[10];
        zf = (proj[14] - 1.0F) / proj[10];
    }
    if (!std::isfinite(zn) || zn <= 1e-4F) zn = 0.1F;
    if (!std::isfinite(zf) || zf <= zn + 0.1F) zf = zn + 100.0F;
    *out_near = zn;
    *out_far = zf;
}

void cull_planes_from_vp(const float* m, CullPlane out[6]) {
    auto make = [&](float a, float b, float c, float d, CullPlane& p) {
        const float len = std::sqrt(a * a + b * b + c * c);
        const float inv = len > 1e-12F ? 1.0F / len : 0.0F;
        p.n[0] = a * inv; p.n[1] = b * inv; p.n[2] = c * inv; p.d = d * inv;
    };
    const float r0[4] = { m[0], m[4], m[8], m[12] };
    const float r1[4] = { m[1], m[5], m[9], m[13] };
    const float r2[4] = { m[2], m[6], m[10], m[14] };
    const float r3[4] = { m[3], m[7], m[11], m[15] };
    make(r3[0] + r0[0], r3[1] + r0[1], r3[2] + r0[2], r3[3] + r0[3], out[0]);
    make(r3[0] - r0[0], r3[1] - r0[1], r3[2] - r0[2], r3[3] - r0[3], out[1]);
    make(r3[0] + r1[0], r3[1] + r1[1], r3[2] + r1[2], r3[3] + r1[3], out[2]);
    make(r3[0] - r1[0], r3[1] - r1[1], r3[2] - r1[2], r3[3] - r1[3], out[3]);
    make(r2[0], r2[1], r2[2], r2[3], out[4]);
    make(r3[0] - r2[0], r3[1] - r2[1], r3[2] - r2[2], r3[3] - r2[3], out[5]);
}

WorldBounds compute_world_bounds(const float bmin[3], const float bmax[3], const float model[16]) {
    WorldBounds wb{};
    wb.min[0] = wb.min[1] = wb.min[2] = 1e30F;
    wb.max[0] = wb.max[1] = wb.max[2] = -1e30F;
    for (int ci = 0; ci < 8; ++ci) {
        const float p[3] = {
            (ci & 1) ? bmax[0] : bmin[0],
            (ci & 2) ? bmax[1] : bmin[1],
            (ci & 4) ? bmax[2] : bmin[2],
        };
        const float x = model[0] * p[0] + model[4] * p[1] + model[8] * p[2] + model[12];
        const float y = model[1] * p[0] + model[5] * p[1] + model[9] * p[2] + model[13];
        const float z = model[2] * p[0] + model[6] * p[1] + model[10] * p[2] + model[14];
        wb.corners[ci][0] = x; wb.corners[ci][1] = y; wb.corners[ci][2] = z;
        wb.min[0] = std::min(wb.min[0], x); wb.max[0] = std::max(wb.max[0], x);
        wb.min[1] = std::min(wb.min[1], y); wb.max[1] = std::max(wb.max[1], y);
        wb.min[2] = std::min(wb.min[2], z); wb.max[2] = std::max(wb.max[2], z);
    }
    wb.center[0] = 0.5F * (wb.min[0] + wb.max[0]);
    wb.center[1] = 0.5F * (wb.min[1] + wb.max[1]);
    wb.center[2] = 0.5F * (wb.min[2] + wb.max[2]);
    float r2 = 0.0F;
    for (int ci = 0; ci < 8; ++ci) {
        const float dx = wb.corners[ci][0] - wb.center[0];
        const float dy = wb.corners[ci][1] - wb.center[1];
        const float dz = wb.corners[ci][2] - wb.center[2];
        r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
    }
    wb.radius = std::sqrt(r2);
    return wb;
}

bool sphere_outside_frustum(const float center[3], float radius, const CullPlane planes[6]) {
    for (int i = 0; i < 6; ++i) {
        const CullPlane& pl = planes[i];
        const float dist = pl.n[0] * center[0] + pl.n[1] * center[1] + pl.n[2] * center[2] + pl.d;
        if (dist < -radius) return true;
    }
    return false;
}

bool aabb_outside_frustum(const float wmin[3], const float wmax[3], const CullPlane planes[6]) {
    for (int i = 0; i < 6; ++i) {
        const CullPlane& pl = planes[i];
        const float px = pl.n[0] >= 0.0F ? wmax[0] : wmin[0];
        const float py = pl.n[1] >= 0.0F ? wmax[1] : wmin[1];
        const float pz = pl.n[2] >= 0.0F ? wmax[2] : wmin[2];
        if (pl.n[0] * px + pl.n[1] * py + pl.n[2] * pz + pl.d < 0.0F) return true;
    }
    return false;
}

bool bounds_outside_frustum(const WorldBounds& wb, const CullPlane planes[6]) {
    /* 两阶段：先用球体 O(1) 快速拒绝，再做 AABB 精确测试 */
    if (sphere_outside_frustum(wb.center, wb.radius, planes)) return true;
    return aabb_outside_frustum(wb.min, wb.max, planes);
}

bool bounds_beyond_distance(const WorldBounds& wb, const float eye[3], float max_dist) {
    if (!(max_dist > 0.0F)) return false;
    const float dx = wb.center[0] - eye[0];
    const float dy = wb.center[1] - eye[1];
    const float dz = wb.center[2] - eye[2];
    const float limit = max_dist + wb.radius;
    return (dx * dx + dy * dy + dz * dz) > limit * limit;
}

float projected_sphere_diameter_px(const WorldBounds& wb, const float view[16], const float proj[16],
                                   float viewport_h) {
    if (viewport_h <= 0.0F) return 1e9F;
    /* 正交投影（proj[15] ≈ 1）：屏幕高度占比恒为 radius * proj[5] */
    if (std::fabs(proj[15] - 1.0F) < 1e-3F) {
        return wb.radius * std::fabs(proj[5]) * viewport_h;
    }
    const float vz = view[2] * wb.center[0] + view[6] * wb.center[1] + view[10] * wb.center[2] + view[14];
    const float dist = -vz;
    /* 包围球穿透相机近平面时恒视为足够大，防止误剔 */
    if (dist <= wb.radius + 1e-3F) return viewport_h;
    /* 球投影到屏幕的直径（像素）= (2*R / (2*dist*tan(fov/2))) * H = R * proj[5] * H / dist */
    return (wb.radius * std::fabs(proj[5]) * viewport_h) / dist;
}

CsmPlan compute_csm_plan(const float cam_view[16], const float cam_proj[16],
                         const float light_dir[3], int32_t cascade_count, int32_t resolution,
                         float split_lambda, float max_distance, float cascade_blend,
                         float normal_bias, float fade_ratio, float base_bias_override) {
    CsmPlan plan{};
    plan.count = std::clamp(cascade_count, 1, 4);
    plan.resolution = std::clamp(resolution > 0 ? resolution : 1024, 256, 2048);
    plan.blend_ratio = std::clamp(cascade_blend, 0.0F, 0.45F);
    plan.normal_bias = std::max(normal_bias, 0.0F);
    plan.fade_ratio = std::clamp(fade_ratio, 0.0F, 0.45F);

    float cam_near = 0.1F, cam_far = 100.0F;
    extract_camera_near_far(cam_proj, &cam_near, &cam_far);
    const float shadow_far = (max_distance > 0.0F) ? std::min(cam_far, std::max(cam_near + 1.0F, max_distance))
                                                   : std::min(cam_far, 100.0F);
    plan.max_distance = shadow_far;
    const float lambda = std::clamp(split_lambda, 0.0F, 1.0F);

    /* Practical Split Scheme（GPU Gems 3 / Zhang et al.）：对数与均匀混合 */
    float splits[5] = {};
    splits[0] = cam_near;
    const float ratio = shadow_far / std::max(cam_near, 1e-3F);
    for (int i = 1; i <= plan.count; ++i) {
        const float p = (float)i / (float)plan.count;
        const float log_s = cam_near * std::pow(ratio, p);
        const float uni_s = cam_near + (shadow_far - cam_near) * p;
        splits[i] = lambda * log_s + (1.0F - lambda) * uni_s;
    }
    splits[plan.count] = shadow_far;

    /* 反求主相机完整视锥 8 角点（世界空间） */
    float vp[16], inv_vp[16];
    mat4_mul_f(cam_proj, cam_view, vp);
    mat4_invert_f(vp, inv_vp);
    auto unproject = [&](float nx, float ny, float nz, float out[3]) {
        const float x = inv_vp[0] * nx + inv_vp[4] * ny + inv_vp[8] * nz + inv_vp[12];
        const float y = inv_vp[1] * nx + inv_vp[5] * ny + inv_vp[9] * nz + inv_vp[13];
        const float z = inv_vp[2] * nx + inv_vp[6] * ny + inv_vp[10] * nz + inv_vp[14];
        const float w = inv_vp[3] * nx + inv_vp[7] * ny + inv_vp[11] * nz + inv_vp[15];
        const float inv_w = (std::fabs(w) > 1e-7F) ? (1.0F / w) : 1.0F;
        out[0] = x * inv_w; out[1] = y * inv_w; out[2] = z * inv_w;
    };
    float near_pts[4][3], far_pts[4][3];
    static constexpr float kNdcXY[4][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
    for (int i = 0; i < 4; ++i) {
        unproject(kNdcXY[i][0], kNdcXY[i][1], 0.0F, near_pts[i]);
        unproject(kNdcXY[i][0], kNdcXY[i][1], 1.0F, far_pts[i]);
    }

    /* 光源固定世界朝向视矩阵（参考点恒为原点 → 相机移动/旋转时光源旋转基不变，Texel Snapping 严格稳定） */
    float ldir[3] = { light_dir[0], light_dir[1], light_dir[2] };
    float ll = std::sqrt(ldir[0] * ldir[0] + ldir[1] * ldir[1] + ldir[2] * ldir[2]);
    if (ll < 1e-6F) { ldir[0] = 0.0F; ldir[1] = -1.0F; ldir[2] = 0.0F; ll = 1.0F; }
    ldir[0] /= ll; ldir[1] /= ll; ldir[2] /= ll;
    const float up[3] = { (std::fabs(ldir[1]) > 0.99F) ? 1.0F : 0.0F,
                          (std::fabs(ldir[1]) > 0.99F) ? 0.0F : 1.0F, 0.0F };
    const float origin[3] = { 0.0F, 0.0F, 0.0F };
    const float ref_eye[3] = { -ldir[0] * 100.0F, -ldir[1] * 100.0F, -ldir[2] * 100.0F };
    float lview[16];
    mat4_look_at_f(ref_eye, origin, up, lview);

    const float denom = std::max(cam_far - cam_near, 1e-4F);
    for (int ci = 0; ci < plan.count; ++ci) {
        CsmCascade& c = plan.cascades[ci];
        c.split_near = splits[ci];
        c.split_far = splits[ci + 1];
        const float t0 = std::clamp((c.split_near - cam_near) / denom, 0.0F, 1.0F);
        const float t1 = std::clamp((c.split_far - cam_near) / denom, 0.0F, 1.0F);

        float corners[8][3];
        float center[3] = { 0.0F, 0.0F, 0.0F };
        for (int i = 0; i < 4; ++i) {
            for (int k = 0; k < 3; ++k) {
                corners[i][k] = near_pts[i][k] + (far_pts[i][k] - near_pts[i][k]) * t0;
                corners[i + 4][k] = near_pts[i][k] + (far_pts[i][k] - near_pts[i][k]) * t1;
                center[k] += corners[i][k] + corners[i + 4][k];
            }
        }
        center[0] *= 0.125F; center[1] *= 0.125F; center[2] *= 0.125F;

        /* 外接球半径：相机旋转时保持恒定，杜绝级联尺寸抖动。 */
        float radius = 0.0F;
        for (int i = 0; i < 8; ++i) {
            const float dx = corners[i][0] - center[0];
            const float dy = corners[i][1] - center[1];
            const float dz = corners[i][2] - center[2];
            radius = std::max(radius, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
        radius = std::max(std::ceil(radius * 16.0F) / 16.0F, 0.5F);

        /* 球心变换到光源视空间后按世界纹素尺寸对齐（Texel Snapping） */
        float lcx = lview[0] * center[0] + lview[4] * center[1] + lview[8] * center[2] + lview[12];
        float lcy = lview[1] * center[0] + lview[5] * center[1] + lview[9] * center[2] + lview[13];
        const float lcz = lview[2] * center[0] + lview[6] * center[1] + lview[10] * center[2] + lview[14];
        const float texel = (2.0F * radius) / (float)plan.resolution;
        lcx = std::floor(lcx / texel) * texel;
        lcy = std::floor(lcy / texel) * texel;

        /* 向光源后方拉长 zn 捕获视锥外的投影物体（高塔/山峰/树冠） */
        const float pullback = std::max(radius * 3.0F, 60.0F);
        const float zn = lcz + radius + pullback;
        const float zf = lcz - radius - 12.0F;
        float lproj[16];
        mat4_ortho_box_f(lcx - radius, lcx + radius, lcy - radius, lcy + radius, zn, zf, lproj);
        mat4_mul_f(lproj, lview, c.vp);
        c.texel_world = texel;
        c.depth_range = zn - zf;
        if (base_bias_override > 0.0F) {
            c.bias = base_bias_override;
        } else {
            c.bias = std::clamp(texel * 1.35F / std::max(c.depth_range, 1e-3F), 1e-5F, 0.008F);
        }
        cull_planes_from_vp(c.vp, c.planes);
    }
    return plan;
}

/* ==================== 保守软深度遮挡缓冲（64×32） ==================== */

void CoarseOccluderZBuffer::clear() {
    for (int i = 0; i < kW * kH; ++i) depth_[i] = 1.0F;
    occluders_ = 0;
}

void CoarseOccluderZBuffer::rasterize_quad_conservative(const float p0[3], const float p1[3],
                                                        const float p2[3], const float p3[3]) {
    const float xs[4] = {
        (p0[0] * 0.5F + 0.5F) * (float)kW, (p1[0] * 0.5F + 0.5F) * (float)kW,
        (p2[0] * 0.5F + 0.5F) * (float)kW, (p3[0] * 0.5F + 0.5F) * (float)kW,
    };
    const float ys[4] = {
        (0.5F - p0[1] * 0.5F) * (float)kH, (0.5F - p1[1] * 0.5F) * (float)kH,
        (0.5F - p2[1] * 0.5F) * (float)kH, (0.5F - p3[1] * 0.5F) * (float)kH,
    };
    const float area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0]);
    if (std::fabs(area) < 1e-5F) return;

    const float quad_max_z = std::clamp(std::max({ p0[2], p1[2], p2[2], p3[2] }), 0.0F, 1.0F);
    const int minx = std::max(0, (int)std::floor(std::min({ xs[0], xs[1], xs[2], xs[3] })));
    const int maxx = std::min(kW - 1, (int)std::ceil(std::max({ xs[0], xs[1], xs[2], xs[3] })));
    const int miny = std::max(0, (int)std::floor(std::min({ ys[0], ys[1], ys[2], ys[3] })));
    const int maxy = std::min(kH - 1, (int)std::ceil(std::max({ ys[0], ys[1], ys[2], ys[3] })));
    const float sign = (area > 0.0F) ? 1.0F : -1.0F;

    auto inside_pt = [&](float px, float py) {
        for (int e = 0; e < 4; ++e) {
            const int n = (e + 1) & 3;
            const float c = ((xs[n] - xs[e]) * (py - ys[e]) - (ys[n] - ys[e]) * (px - xs[e])) * sign;
            if (c < 0.0F) return false;
        }
        return true;
    };

    for (int py = miny; py <= maxy; ++py) {
        for (int px = minx; px <= maxx; ++px) {
            const float fx0 = (float)px, fx1 = (float)(px + 1);
            const float fy0 = (float)py, fy1 = (float)(py + 1);
            if (inside_pt(fx0, fy0) && inside_pt(fx1, fy0) &&
                inside_pt(fx0, fy1) && inside_pt(fx1, fy1)) {
                float& dst = depth_[py * kW + px];
                if (quad_max_z < dst) dst = quad_max_z;
            }
        }
    }
}

void CoarseOccluderZBuffer::rasterize_occluder_box(const WorldBounds& wb, const float vp[16]) {
    float ndc[8][3];
    for (int i = 0; i < 8; ++i) {
        const float* p = wb.corners[i];
        const float cx = vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12];
        const float cy = vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13];
        const float cz = vp[2] * p[0] + vp[6] * p[1] + vp[10] * p[2] + vp[14];
        const float cw = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
        /* 任意角点穿越相机近平面时跳过该遮挡体（简化且严格保守，不产生反转投影） */
        if (cw <= 1e-3F) return;
        const float iw = 1.0F / cw;
        ndc[i][0] = cx * iw;
        ndc[i][1] = cy * iw;
        ndc[i][2] = cz * iw;
    }
    /* OBB 8 角点索引约定（见 compute_world_bounds）：
     * bit0=x, bit1=y, bit2=z → 6 个凸四边形面 */
    static constexpr int kFaces[6][4] = {
        { 0, 1, 3, 2 }, /* -Z */
        { 4, 6, 7, 5 }, /* +Z */
        { 0, 2, 6, 4 }, /* -X */
        { 1, 5, 7, 3 }, /* +X */
        { 0, 4, 5, 1 }, /* -Y */
        { 2, 3, 7, 6 }, /* +Y */
    };
    for (int f = 0; f < 6; ++f) {
        const int a = kFaces[f][0], b = kFaces[f][1], c = kFaces[f][2], d = kFaces[f][3];
        rasterize_quad_conservative(ndc[a], ndc[b], ndc[c], ndc[d]);
    }
    ++occluders_;
}

bool CoarseOccluderZBuffer::is_occluded(const WorldBounds& wb, const float vp[16]) const {
    if (occluders_ == 0) return false;
    float min_nx = 1e9F, max_nx = -1e9F;
    float min_ny = 1e9F, max_ny = -1e9F;
    float min_z = 1e9F;
    for (int i = 0; i < 8; ++i) {
        const float* p = wb.corners[i];
        const float cx = vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12];
        const float cy = vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13];
        const float cz = vp[2] * p[0] + vp[6] * p[1] + vp[10] * p[2] + vp[14];
        const float cw = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
        if (cw <= 1e-3F) return false;        /* 靠近/跨越近平面 → 不遮挡剔除 */
        const float iw = 1.0F / cw;
        const float nx = cx * iw;
        const float ny = cy * iw;
        const float nz = cz * iw;
        min_nx = std::min(min_nx, nx); max_nx = std::max(max_nx, nx);
        min_ny = std::min(min_ny, ny); max_ny = std::max(max_ny, ny);
        min_z = std::min(min_z, nz);
    }
    if (min_z <= 0.0F) return false;
    const float sx0 = (min_nx * 0.5F + 0.5F) * (float)kW;
    const float sx1 = (max_nx * 0.5F + 0.5F) * (float)kW;
    const float sy0 = (0.5F - max_ny * 0.5F) * (float)kH;
    const float sy1 = (0.5F - min_ny * 0.5F) * (float)kH;
    const int x0 = std::clamp((int)std::floor(sx0), 0, kW - 1);
    const int x1 = std::max(x0, std::clamp((int)std::floor(sx1), 0, kW - 1));
    const int y0 = std::clamp((int)std::floor(sy0), 0, kH - 1);
    const int y1 = std::max(y0, std::clamp((int)std::floor(sy1), 0, kH - 1));

    float max_occ_z = 0.0F;
    for (int py = y0; py <= y1; ++py) {
        for (int px = x0; px <= x1; ++px) {
            const float z = depth_[py * kW + px];
            if (z > max_occ_z) max_occ_z = z;
            /* 快速提前退出：发现未遮挡或更远像素即立即可见 */
            if (min_z <= max_occ_z + 0.0005F) return false;
        }
    }
    return min_z > max_occ_z + 0.0005F;
}

}  // namespace maque::gfx
