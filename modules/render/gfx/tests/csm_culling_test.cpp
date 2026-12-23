/* CSM 级联阴影与多维 CPU Culling 单元测试（plans/39；无 WGPU/窗口依赖）。 */
#include "../src/csm_culling.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <print>

namespace {

int g_fail = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::print(stderr, "FAIL {}:{} ({})\n", __FILE__, __LINE__, #cond); \
        ++g_fail; \
    } \
} while (0)

void make_persp(float fovy_deg, float aspect, float zn, float zf, float m[16]) {
    std::memset(m, 0, sizeof(float) * 16);
    const float f = 1.0F / std::tan(fovy_deg * 3.14159265F / 360.0F);
    m[0] = f / aspect; m[5] = f;
    m[10] = zf / (zn - zf); m[11] = -1.0F; m[14] = (zn * zf) / (zn - zf);
}

void make_model(float x, float y, float z, float sx, float sy, float sz, float m[16]) {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = sx; m[5] = sy; m[10] = sz; m[15] = 1.0F;
    m[12] = x; m[13] = y; m[14] = z;
}

void test_near_far_extract() {
    float p[16];
    make_persp(60.0F, 16.0F / 9.0F, 0.25F, 250.0F, p);
    float zn = 0, zf = 0;
    maque::gfx::extract_camera_near_far(p, &zn, &zf);
    CHECK(std::fabs(zn - 0.25F) < 1e-3F);
    CHECK(std::fabs(zf - 250.0F) < 0.2F);
}

void test_csm_splits_and_rotation_stability() {
    using namespace maque::gfx;
    float proj[16], view0[16], view1[16];
    make_persp(60.0F, 16.0F / 9.0F, 0.1F, 200.0F, proj);
    const float eye[3] = { 0.0F, 4.0F, 10.0F };
    const float ctr0[3] = { 0.0F, 2.0F, 0.0F };
    const float ctr1[3] = { 7.0F, 1.0F, 3.0F };   /* 相机原地大幅旋转 */
    const float up[3] = { 0.0F, 1.0F, 0.0F };
    const float ldir[3] = { -0.45F, -0.75F, -0.48F };
    mat4_look_at_f(eye, ctr0, up, view0);
    mat4_look_at_f(eye, ctr1, up, view1);

    const CsmPlan p0 = compute_csm_plan(view0, proj, ldir, 4, 1024, 0.65F, 80.0F, 0.15F, 0.02F, 0.15F, 0.0F);
    const CsmPlan p1 = compute_csm_plan(view1, proj, ldir, 4, 1024, 0.65F, 80.0F, 0.15F, 0.02F, 0.15F, 0.0F);
    CHECK(p0.count == 4);
    CHECK(p0.cascades[0].split_near > 0.05F);
    for (int i = 0; i < 4; ++i) {
        CHECK(p0.cascades[i].split_far > p0.cascades[i].split_near);
        if (i > 0) CHECK(p0.cascades[i].split_far > p0.cascades[i - 1].split_far);
        /* 外接球拟合保证相机旋转时每级联纹素尺寸严格不变（彻底消除旋转抖动） */
        CHECK(std::fabs(p0.cascades[i].texel_world - p1.cascades[i].texel_world) < 1e-4F);
        CHECK(p0.cascades[i].texel_world > 0.0F);
        CHECK(p0.cascades[i].bias > 0.0F);
    }
    CHECK(std::fabs(p0.cascades[3].split_far - 80.0F) < 1e-2F);
    /* 级联 0 应远精细于级联 3 */
    CHECK(p0.cascades[0].texel_world * 3.0F < p0.cascades[3].texel_world);
}

void test_frustum_distance_small_culling() {
    using namespace maque::gfx;
    float proj[16], view[16], vp[16];
    make_persp(60.0F, 16.0F / 9.0F, 0.1F, 100.0F, proj);
    const float eye[3] = { 0.0F, 2.0F, 10.0F };
    const float ctr[3] = { 0.0F, 2.0F, 0.0F };
    const float up[3] = { 0.0F, 1.0F, 0.0F };
    mat4_look_at_f(eye, ctr, up, view);
    mat4_mul_f(proj, view, vp);
    CullPlane planes[6];
    cull_planes_from_vp(vp, planes);

    const float bmin[3] = { -0.5F, -0.5F, -0.5F };
    const float bmax[3] = {  0.5F,  0.5F,  0.5F };
    float m_vis[16], m_left[16], m_behind[16], m_far[16], m_tiny[16];
    make_model(0.0F, 2.0F, 0.0F, 1.0F, 1.0F, 1.0F, m_vis);
    make_model(-40.0F, 2.0F, 0.0F, 1.0F, 1.0F, 1.0F, m_left);
    make_model(0.0F, 2.0F, 25.0F, 1.0F, 1.0F, 1.0F, m_behind);
    make_model(0.0F, 2.0F, -50.0F, 1.0F, 1.0F, 1.0F, m_far);
    make_model(0.0F, 2.0F, -70.0F, 0.04F, 0.04F, 0.04F, m_tiny);

    const WorldBounds wb_vis = compute_world_bounds(bmin, bmax, m_vis);
    const WorldBounds wb_left = compute_world_bounds(bmin, bmax, m_left);
    const WorldBounds wb_behind = compute_world_bounds(bmin, bmax, m_behind);
    const WorldBounds wb_far = compute_world_bounds(bmin, bmax, m_far);
    const WorldBounds wb_tiny = compute_world_bounds(bmin, bmax, m_tiny);

    CHECK(!bounds_outside_frustum(wb_vis, planes));
    CHECK(bounds_outside_frustum(wb_left, planes));
    CHECK(bounds_outside_frustum(wb_behind, planes));
    CHECK(!bounds_beyond_distance(wb_vis, eye, 30.0F));
    CHECK(bounds_beyond_distance(wb_far, eye, 30.0F));

    const float px_vis = projected_sphere_diameter_px(wb_vis, view, proj, 720.0F);
    const float px_tiny = projected_sphere_diameter_px(wb_tiny, view, proj, 720.0F);
    CHECK(px_vis > 40.0F);
    CHECK(px_tiny < 2.0F);
}

void test_coarse_occluder_conservative() {
    using namespace maque::gfx;
    float proj[16], view[16], vp[16];
    make_persp(60.0F, 16.0F / 9.0F, 0.1F, 100.0F, proj);
    const float eye[3] = { 0.0F, 2.0F, 12.0F };
    const float ctr[3] = { 0.0F, 2.0F, 0.0F };
    const float up[3] = { 0.0F, 1.0F, 0.0F };
    mat4_look_at_f(eye, ctr, up, view);
    mat4_mul_f(proj, view, vp);

    const float bmin[3] = { -0.5F, -0.5F, -0.5F };
    const float bmax[3] = {  0.5F,  0.5F,  0.5F };
    /* 宽大遮挡墙：z=4，宽 12m，高 8m */
    float m_wall[16];
    make_model(0.0F, 2.0F, 4.0F, 12.0F, 8.0F, 0.6F, m_wall);
    const WorldBounds wb_wall = compute_world_bounds(bmin, bmax, m_wall);

    CoarseOccluderZBuffer zbuf;
    zbuf.clear();
    CHECK(zbuf.occluder_count() == 0);

    float m_hidden[16], m_front[16], m_peeking[16];
    make_model(0.0F, 2.0F, -4.0F, 1.2F, 1.2F, 1.2F, m_hidden);     /* 完全躲在墙正后方 */
    make_model(0.0F, 2.0F,  7.0F, 1.0F, 1.0F, 1.0F, m_front);      /* 在墙前方 */
    /* 墙在 z=4（距相机 8m，x=±6），透视投影到 z=-2（距相机 14m）右边界在 x=10.5 → 放 x=10.8 半探出 */
    make_model(10.8F, 2.0F, -2.0F, 2.0F, 2.0F, 2.0F, m_peeking);   /* 从墙右侧探出，绝不能误剔 */
    const WorldBounds wb_hidden = compute_world_bounds(bmin, bmax, m_hidden);
    const WorldBounds wb_front = compute_world_bounds(bmin, bmax, m_front);
    const WorldBounds wb_peeking = compute_world_bounds(bmin, bmax, m_peeking);

    /* 无遮挡体时永不剔除 */
    CHECK(!zbuf.is_occluded(wb_hidden, vp));

    zbuf.rasterize_occluder_box(wb_wall, vp);
    CHECK(zbuf.occluder_count() == 1);
    CHECK(zbuf.is_occluded(wb_hidden, vp));
    CHECK(!zbuf.is_occluded(wb_front, vp));
    CHECK(!zbuf.is_occluded(wb_peeking, vp));
}

}  // namespace

int main() {
    test_near_far_extract();
    test_csm_splits_and_rotation_stability();
    test_frustum_distance_small_culling();
    test_coarse_occluder_conservative();
    if (g_fail) {
        std::print(stderr, "csm_culling_test: {} FAILED\n", g_fail);
        return 1;
    }
    std::print("csm_culling_test: PASS\n");
    return 0;
}
