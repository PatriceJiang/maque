// gfx 冒烟测试：经模块宿主 dlopen 渲染插件，走生成的 C ABI vtable（docs/13）。
// 覆盖：相机（中心/缩放/旋转）、分层 z 序、批处理正确性。
#include "maque_ifaces.h"
#include "core/module/mq_module.h"

#include <print>
#include <vector>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstddef>
#include <cstdlib>

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::print("FAIL {}:{}  {}\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

namespace {

struct Canvas {
    int W = 320, H = 240;
    std::vector<uint8_t> px = std::vector<uint8_t>(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u);
    int at(int x, int y, int c) const { return (int)px[((size_t)y * W + x) * 4 + c]; }
    void clear() { std::fill(px.begin(), px.end(), (uint8_t)0); }
};

mq_renderer_item sprite(float x, float y, float size, float r, float g, float b,
                        int layer = 0, int z = 0, float rot = 0.0F) {
    mq_renderer_item it{};
    it.x = x; it.y = y; it.size = size;
    it.r = r; it.g = g; it.b = b; it.a = 1.0F;
    it.texture = -1; it.rotation = rot; it.layer = layer; it.z = z;
    return it;
}

} // namespace

int main() {
    mq_host* host = mq_host_create();
    mq_loaded_module* mod = nullptr;
    if (mq_host_load(host, MQ_GFX_PATH, &mod) != 0) { std::print("gfx_test: SKIP (no plugin)\n"); return 0; }
    auto* api = (const mq_renderer_v4*)mq_host_query(host, MQ_RENDERER_API_NAME, MQ_RENDERER_API_VERSION);
    CHECK(api != nullptr);
    if (!api) return 1;

    /* 阴影断言依赖默认开关：显式锁死，避免开发机上的 MAQUE_SHADOW=0 / CASCADES=2..4 让 gfx_test 假失败。 */
#if defined(_WIN32)
    _putenv_s("MAQUE_SHADOW", "1");
    _putenv_s("MAQUE_SHADOW_CASCADES", "1");
#else
    setenv("MAQUE_SHADOW", "1", 1);
    setenv("MAQUE_SHADOW_CASCADES", "1", 1);
#endif
    const char* backend = nullptr;
    void* self = api->create(&backend);
    CHECK(self != nullptr);
    std::print("gfx_test: plugin backend='{}'\n", backend ? backend : "?");

    float bg[4] = { 0.06F, 0.06F, 0.09F, 1.0F };
    Canvas cv;

    // ---- 1) 默认相机（中心 = 视口中心，1:1）：世界坐标 = 像素坐标 ----
    {
        mq_renderer_item items[2] = {
            sprite(160.0F, 120.0F, 40.0F, 1.0F, 0.4F, 0.2F),     // 红球在中心
            sprite(60.0F, 60.0F, 20.0F, 0.2F, 1.0F, 0.4F),       // 绿球在左上
        };
        mq_renderer_view v{};
        v.vx = 0; v.vy = 0; v.vw = 320; v.vh = 240;
        v.cx = 160; v.cy = 120; v.zoom = 1.0F;                   // 相机中心 = 视口中心
        cv.clear();
        int rc = api->render_views(self, 320, 240, &v, 1, items, 2, bg, cv.px.data(), (uint32_t)cv.px.size());
        CHECK(rc == 0);
        CHECK(cv.at(160, 120, 0) > 200 && cv.at(160, 120, 1) < 150);
        CHECK(cv.at(60, 60, 1) > 200);
        CHECK(cv.at(2, 2, 0) < 40);
        CHECK(cv.at(160, 120, 2) > 40 && cv.at(160, 120, 2) < 70);   // b=0.2 → ~51（预乘 alpha 合成）
    }

    // ---- 2) 相机平移：中心右移 40 → 图元在屏幕上左移 40 ----
    {
        mq_renderer_item items[1] = { sprite(160.0F, 120.0F, 30.0F, 1.0F, 1.0F, 1.0F) };
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 200; v.cy = 120; v.zoom = 1.0F;
        cv.clear();
        api->render_views(self, 320, 240, &v, 1, items, 1, bg, cv.px.data(), (uint32_t)cv.px.size());
        CHECK(cv.at(120, 120, 0) > 200);                          // 160 - 40
        CHECK(cv.at(160, 120, 0) < 40);                           // 原位置已空
    }

    // ---- 3) 缩放 2×：半径 30 的图元覆盖 ±60 像素 ----
    {
        mq_renderer_item items[1] = { sprite(160.0F, 120.0F, 30.0F, 1.0F, 1.0F, 1.0F) };
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 2.0F;
        cv.clear();
        api->render_views(self, 320, 240, &v, 1, items, 1, bg, cv.px.data(), (uint32_t)cv.px.size());
        CHECK(cv.at(160, 120, 0) > 200);
        CHECK(cv.at(160 + 50, 120, 0) > 200);                     // 2× 后仍在圆内
        CHECK(cv.at(160 + 70, 120, 0) < 40);                      // 2× 后（>60px）已在圆外
    }

    // ---- 4) 分层：layer 大者后绘制（覆盖小者）----
    {
        mq_renderer_item items[2] = {
            sprite(160.0F, 120.0F, 30.0F, 1.0F, 0.0F, 0.0F, /*layer*/5),   // 红在下
            sprite(160.0F, 120.0F, 30.0F, 0.0F, 0.0F, 1.0F, /*layer*/1),   // 蓝在上（layer 小 → 先画）
        };
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 1.0F;
        cv.clear();
        api->render_views(self, 320, 240, &v, 1, items, 2, bg, cv.px.data(), (uint32_t)cv.px.size());
        // 先 layer=1（蓝）后 layer=5（红）→ 中心为红
        CHECK(cv.at(160, 120, 0) > 200 && cv.at(160, 120, 2) < 150);
    }

    // ---- 4b) alpha 合成：半透明图元按预乘 alpha 与背景混合（不再直接替换）----
    {
        mq_renderer_item items[1] = { sprite(160.0F, 120.0F, 30.0F, 1.0F, 1.0F, 1.0F) };
        items[0].a = 0.5F;
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 1.0F;
        cv.clear();
        api->render_views(self, 320, 240, &v, 1, items, 1, bg, cv.px.data(), (uint32_t)cv.px.size());
        const int r = cv.at(160, 120, 0);
        CHECK(r > 120 && r < 150);                                // 0.5*255 + 0.5*15 ≈ 135
    }

    // ---- 4c) 相机旋转 90°：偏离中心的图元绕相机中心旋转到新位置 ----
    {
        mq_renderer_item items[1] = { sprite(160.0F + 60.0F, 120.0F, 12.0F, 1.0F, 1.0F, 1.0F) };
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 1.0F;
        v.rot = 1.5707963F;                                   // 90°
        cv.clear();
        api->render_views(self, 320, 240, &v, 1, items, 1, bg, cv.px.data(), (uint32_t)cv.px.size());
        // 逆旋转 90°：世界 (+60, 0) 的相对位置 → 屏幕 (0, -60) 方向 → (160, 60)
        CHECK(cv.at(160, 60, 0) > 200);
        CHECK(cv.at(220, 120, 0) < 40);
    }

    // ---- 5) 旋转：把方形贴图旋转 90° 仍是同一图元（位置不变），仅检查不崩溃且中心着色 ----
    {
        mq_renderer_item items[1] = { sprite(160.0F, 120.0F, 25.0F, 0.3F, 0.9F, 0.9F, 0, 0, 1.5707963F) };
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 1.0F;
        cv.clear();
        api->render_views(self, 320, 240, &v, 1, items, 1, bg, cv.px.data(), (uint32_t)cv.px.size());
        CHECK(cv.at(160, 120, 1) > 200);
    }

    // ---- 6) 网格图元（render_mesh_views）：逐顶点 UV 的四边形 + 索引绘制 + 页纹理 ----
    //        这是骨骼动画（spine）走的路径：任意四边形网格，不能退化成"实例化矩形"。
    {
        // 2x2 纹理：左上红、右上绿、左下蓝、右下黄（行列 = 屏幕顺序，y 向下）
        const uint8_t texels[16] = { 255,0,0,255,   0,255,0,255,
                                     0,0,255,255,   255,255,0,255 };
        const int tex = api->create_texture(self, texels, 2, 2);
        CHECK(tex >= 0);
        // 顶点（渲染目标像素空间，y 向下）：覆盖 (60,60)-(260,180)
        const float verts[8] = { 60.0F,60.0F,  260.0F,60.0F,  60.0F,180.0F,  260.0F,180.0F };
        const float uvs[8]   = { 0.0F,0.0F,    1.0F,0.0F,     0.0F,1.0F,     1.0F,1.0F };
        const float cols[16] = { 1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1 };
        const uint32_t idx[6] = { 0,1,2, 2,1,3 };
        mq_renderer_mesh m{};
        m.vertices = verts; m.uvs = uvs; m.colors = cols; m.indices = idx;
        m.vertex_count = 4; m.index_count = 6; m.first_index = 0; m.base_vertex = 0;
        m.texture = tex; m.blend = 0; m.pma = 0; m.layer = 0; m.z = 0;
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 1.0F;
        cv.clear();
        const int rc = api->render_mesh_views(self, 320, 240, &v, 1, nullptr, 0, &m, 1,
                                              bg, cv.px.data(), (uint32_t)cv.px.size());
        CHECK(rc == 0);
        CHECK(cv.at(70, 70, 0) > 180 && cv.at(70, 70, 1) < 80);      // 左上 = 红
        CHECK(cv.at(250, 70, 1) > 180 && cv.at(250, 70, 0) < 80);    // 右上 = 绿
        CHECK(cv.at(70, 170, 2) > 180 && cv.at(70, 170, 0) < 80);    // 左下 = 蓝
        CHECK(cv.at(20, 20, 0) < 40 && cv.at(20, 20, 2) < 60);       // 四边形外 = 背景
        // 图元 + 网格同帧：网格 layer/z 参与统一排序（z 大的后画）
        {
            mq_renderer_item cover[1] = { sprite(160.0F, 120.0F, 40.0F, 1.0F, 1.0F, 1.0F, 0, /*z*/5) };
            cv.clear();
            api->render_mesh_views(self, 320, 240, &v, 1, cover, 1, &m, 1,
                                   bg, cv.px.data(), (uint32_t)cv.px.size());
            CHECK(cv.at(70, 70, 0) > 180);                            // 网格 z=0 先画 → 白块盖不住四角
            CHECK(cv.at(160, 120, 0) > 200 && cv.at(160, 120, 1) > 200);   // 中心被 z=5 的白块覆盖
        }
        api->destroy_texture(self, tex);
    }

    // ---- 6b) 网格 + **预乘 alpha 页纹理**（spine 图集的 pma: true 场景）+ 1024x256 大页 ----
    {
        const int W = 1024, H = 256;
        std::vector<uint8_t> texels((size_t)W * H * 4);
        for (size_t i = 0; i < texels.size(); i += 4) {          // 不透明洋红（预乘后仍是 255,0,255,255）
            texels[i] = 255; texels[i + 1] = 0; texels[i + 2] = 255; texels[i + 3] = 255;
        }
        const int tex = api->create_texture(self, texels.data(), W, H);
        CHECK(tex >= 0);
        const float verts[8] = { 60.0F,60.0F,  260.0F,60.0F,  60.0F,180.0F,  260.0F,180.0F };
        const float uvs[8]   = { 0.0F,0.0F,    1.0F,0.0F,     0.0F,1.0F,     1.0F,1.0F };
        const float cols[16] = { 1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1 };
        const uint32_t idx[6] = { 0,1,2, 2,1,3 };
        mq_renderer_mesh m{};
        m.vertices = verts; m.uvs = uvs; m.colors = cols; m.indices = idx;
        m.vertex_count = 4; m.index_count = 6; m.texture = tex;
        m.blend = 0; m.pma = 1; m.layer = 0; m.z = 0;
        mq_renderer_view v{};
        v.vw = 320; v.vh = 240; v.cx = 160; v.cy = 120; v.zoom = 1.0F;
        cv.clear();
        const int rc = api->render_mesh_views(self, 320, 240, &v, 1, nullptr, 0, &m, 1,
                                              bg, cv.px.data(), (uint32_t)cv.px.size());
        CHECK(rc == 0);
        CHECK(cv.at(160, 120, 0) > 200 && cv.at(160, 120, 2) > 200 && cv.at(160, 120, 1) < 60);
        api->destroy_texture(self, tex);
    }

    // ---- 7) 3D/PBR 资源层（plans/18-pbr-3d.md M0）：caps / 纹理 v2 / 网格上传 ----
    //     这些方法只在表尾追加；老插件的 struct_size 更小 → 调用前用 struct_size 守卫。
    const bool has_3d_api = api->header.struct_size >=
        offsetof(mq_renderer_v4, present) + sizeof(api->present);
    CHECK(has_3d_api);
    if (has_3d_api) {
        mq_renderer_caps caps{};
        CHECK(api->caps(self, &caps) == 0);
        CHECK(caps.max_texture_size >= 2048);
        CHECK(caps.max_lights >= 1);
        CHECK(caps.target_format == 0);            // 未 attach_window → 离屏 RGBA8
        CHECK(caps.direct_present == 0);           // 无 surface
        std::print("gfx_test: caps tex={} lights={} fmt={} direct_present={}\n",
                   caps.max_texture_size, caps.max_lights, caps.target_format, caps.direct_present);

        // 纹理 v2：RGBA8 + 2 级 mip（2x2 → 1x1），带 sampler
        const uint8_t mip0[16] = { 255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,0,255 };
        const uint8_t mip1[4]  = { 128,128,128,255 };
        uint8_t mips[20];
        std::memcpy(mips, mip0, sizeof mip0);
        std::memcpy(mips + sizeof mip0, mip1, sizeof mip1);
        mq_renderer_texture_desc td{};
        td.width = 2; td.height = 2; td.pixel_format = 0; td.kind = 0;
        td.mip_levels = 2; td.filter = 1; td.wrap_u = 1; td.wrap_v = 1;
        td.data = mips; td.data_size = sizeof mips;
        int32_t tex2 = -1;
        CHECK(api->create_texture2(self, &td, &tex2) == 0);
        CHECK(tex2 >= 0 && api->has_texture(self, tex2) == 1);
        api->destroy_texture(self, tex2);
        CHECK(api->has_texture(self, tex2) == 0);

        // RenderTexture：pass A 画红色目标，pass B 把同一句柄当普通 Texture 显示（首帧即生效）。
        const bool has_rt_api = api->header.struct_size >=
            offsetof(mq_renderer_v4, read_texture) + sizeof(api->read_texture);
        CHECK(has_rt_api);
        if (has_rt_api) {
            mq_renderer_render_texture_desc rd{};
            rd.struct_size = sizeof rd;
            rd.width = 64; rd.height = 64; rd.pixel_format = 0;
            rd.filter = 1; rd.wrap_u = rd.wrap_v = 1;
            rd.clear_color[0] = 0.0F; rd.clear_color[1] = 0.0F;
            rd.clear_color[2] = 0.0F; rd.clear_color[3] = 0.0F;
            int32_t rt = -1;
            const uint64_t bytes0 = api->resource_bytes ? api->resource_bytes(self) : 0;
            CHECK(api->create_render_texture(self, &rd, &rt) == 0);
            CHECK(rt >= 0 && api->has_texture(self, rt) == 1);
            mq_renderer_item red = sprite(32.0F, 32.0F, 30.0F, 1.0F, 0.0F, 0.0F);
            mq_renderer_view rv{};
            rv.vw = 64; rv.vh = 64; rv.cx = 32; rv.cy = 32; rv.zoom = 1.0F;
            mq_renderer_frame3d rf{};
            rf.width = 64; rf.height = 64;
            rf.views2d = &rv; rf.view2d_count = 1;
            rf.items = &red; rf.item_count = 1;
            rf.bg[3] = 1.0F;
            CHECK(api->render_to_texture(self, rt, &rf) == 0);
            std::vector<uint8_t> rtpx(64u * 64u * 4u);
            CHECK(api->read_texture(self, rt, rtpx.data(), (uint32_t)rtpx.size()) == 0);
            CHECK(rtpx[(32u * 64u + 32u) * 4u] > 220);

            mq_renderer_item display = sprite(160.0F, 120.0F, 50.0F, 1.0F, 1.0F, 1.0F);
            display.texture = rt;
            display.half_w = 50.0F; display.half_h = 50.0F;
            mq_renderer_view mainv{};
            mainv.vw = 320; mainv.vh = 240; mainv.cx = 160; mainv.cy = 120; mainv.zoom = 1.0F;
            cv.clear();
            CHECK(api->render_views(self, 320, 240, &mainv, 1, &display, 1, bg,
                                    cv.px.data(), (uint32_t)cv.px.size()) == 0);
            CHECK(cv.at(160, 120, 0) > 220 && cv.at(160, 120, 1) < 40 && cv.at(160, 120, 2) < 40);

            // 目标直接采样自身：后端必须剔除该批次，只留下蓝色 clear，不能触发 WebGPU validation。
            mq_renderer_item self_sample = display;
            self_sample.x = 32; self_sample.y = 32; self_sample.half_w = 30; self_sample.half_h = 30;
            rf.items = &self_sample; rf.item_count = 1;
            rf.bg[0] = 0.0F; rf.bg[1] = 0.0F; rf.bg[2] = 1.0F; rf.bg[3] = 1.0F;
            CHECK(api->render_to_texture(self, rt, &rf) == 0);
            CHECK(api->read_texture(self, rt, rtpx.data(), (uint32_t)rtpx.size()) == 0);
            const size_t center = (32u * 64u + 32u) * 4u;
            CHECK(rtpx[center] < 30 && rtpx[center + 1] < 30 && rtpx[center + 2] > 220);

            rd.width = 32; rd.height = 16;
            CHECK(api->configure_render_texture(self, rt, &rd) == 0);
            CHECK(api->has_texture(self, rt) == 1);                    // 原位替换，句柄不变
            rf.width = 32; rf.height = 16;
            rv.vw = 32; rv.vh = 16; rv.cx = 16; rv.cy = 8;
            red.x = 16; red.y = 8; red.size = 7;
            rf.items = &red; rf.item_count = 1;
            CHECK(api->render_to_texture(self, rt, &rf) == 0);
            api->destroy_texture(self, rt);
            CHECK(api->has_texture(self, rt) == 0);
            if (api->resource_bytes) CHECK(api->resource_bytes(self) == bytes0);
        }

        // 网格上传：单三角形，规范布局 pos3/normal3/tangent4/uv2 = 48B
        const float verts48[36] = {
            // pos3              normal3          tangent4           uv2
             0.0F,  0.5F, 0.0F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.5F, 1.0F,
            -0.5F, -0.5F, 0.0F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
             0.5F, -0.5F, 0.0F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  1.0F, 0.0F,
        };
        const uint32_t idx[3] = { 0, 1, 2 };
        mq_renderer_mesh_gpu md{};
        md.vertices = verts48; md.vertex_bytes = sizeof verts48; md.vertex_stride = 48; md.vertex_layout = 0;
        md.indices = idx; md.index_count = 3;
        md.bounds_min[0] = -0.5F; md.bounds_min[1] = -0.5F; md.bounds_min[2] = 0.0F;
        md.bounds_max[0] =  0.5F; md.bounds_max[1] =  0.5F; md.bounds_max[2] = 0.0F;
        int32_t mesh = -1;
        CHECK(api->create_mesh(self, &md, &mesh) == 0);
        CHECK(mesh >= 0);
        api->destroy_mesh(self, mesh);
        // 非法布局/数据：明确失败（不静默）
        mq_renderer_mesh_gpu bad = md;
        bad.vertex_stride = 32;
        int32_t dummy = -1;
        CHECK(api->create_mesh(self, &bad, &dummy) != 0);
        bad = md; bad.vertices = nullptr;
        CHECK(api->create_mesh(self, &bad, &dummy) != 0);

        // ---- submesh 表（renderer.yaml）：合法表上传成功；非法范围必须拒绝且不分配 GPU buffer ----
        {
            const bool has_submesh_api = api->header.struct_size >=
                offsetof(mq_renderer_v4, supports_submesh_materials) +
                    sizeof(api->supports_submesh_materials);
            CHECK(has_submesh_api);
            if (has_submesh_api) CHECK(api->supports_submesh_materials(self) == 1);

            const uint32_t sub_idx[6] = { 0, 1, 2, 0, 2, 1 };   // 两个三角形
            const mq_renderer_submesh subs[2] = {
                { 0, 3, 0 },                                    // 三角形 0 → 材质槽 0
                { 3, 3, 1 },                                    // 三角形 1 → 材质槽 1
            };
            mq_renderer_mesh_gpu smd = md;
            smd.indices = sub_idx; smd.index_count = 6;
            smd.submeshes = subs; smd.submesh_count = 2;
            int32_t smesh = -1;
            CHECK(api->create_mesh(self, &smd, &smesh) == 0);
            CHECK(smesh >= 0);
            if (smesh >= 0) api->destroy_mesh(self, smesh);

            // 旧调用：submesh_count==0（零初始化）仍成功；submeshes 指针即使非空也被忽略。
            mq_renderer_mesh_gpu legacy = md;
            legacy.submeshes = nullptr; legacy.submesh_count = 0;
            int32_t legacy_id = -1;
            CHECK(api->create_mesh(self, &legacy, &legacy_id) == 0);
            if (legacy_id >= 0) api->destroy_mesh(self, legacy_id);
            legacy.submeshes = subs; legacy.submesh_count = 0;
            legacy_id = -1;
            CHECK(api->create_mesh(self, &legacy, &legacy_id) == 0);
            if (legacy_id >= 0) api->destroy_mesh(self, legacy_id);

            // 上限 256 本身合法（257 个三角形 = 771 索引，每项恰好一个三角形）。
            std::vector<uint32_t> big_idx(771);
            for (uint32_t i = 0; i < big_idx.size(); ++i) big_idx[i] = i % 3u;
            std::vector<mq_renderer_submesh> max_subs(256);
            for (uint32_t i = 0; i < max_subs.size(); ++i) max_subs[i] = { i * 3u, 3u, i };
            mq_renderer_mesh_gpu max_mesh = md;
            max_mesh.indices = big_idx.data(); max_mesh.index_count = (uint32_t)big_idx.size();
            max_mesh.submeshes = max_subs.data(); max_mesh.submesh_count = (uint32_t)max_subs.size();
            int32_t max_id = -1;
            CHECK(api->create_mesh(self, &max_mesh, &max_id) == 0);
            if (max_id >= 0) api->destroy_mesh(self, max_id);

            // 以下全部非法：返回非 0，且不能留下 GPU buffer 占用。
            const uint64_t bytes_before_bad_submesh = api->resource_bytes(self);
            int32_t bad_id = -1;
            mq_renderer_mesh_gpu bad_sub = smd;
            bad_sub.submeshes = nullptr; bad_sub.submesh_count = 2;        // 空指针 + count>0
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            bad_sub.submeshes = nullptr; bad_sub.submesh_count = 1;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);

            const mq_renderer_submesh past_end[1] = { { 6, 3, 0 } };       // first+count=9 > 6
            bad_sub = smd; bad_sub.submeshes = past_end; bad_sub.submesh_count = 1;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            const mq_renderer_submesh count_overflow[1] = { { 3, 6, 0 } };  // 3+6 > 6
            bad_sub = smd; bad_sub.submeshes = count_overflow; bad_sub.submesh_count = 1;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            const mq_renderer_submesh zero_count[1] = { { 0, 0, 0 } };     // index_count==0
            bad_sub = smd; bad_sub.submeshes = zero_count; bad_sub.submesh_count = 1;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            const mq_renderer_submesh not_tri_count[1] = { { 0, 4, 0 } };  // count 非 3 的倍数
            bad_sub = smd; bad_sub.submeshes = not_tri_count; bad_sub.submesh_count = 1;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            const mq_renderer_submesh not_tri_first[1] = { { 1, 3, 0 } };  // first 非 3 的倍数
            bad_sub = smd; bad_sub.submeshes = not_tri_first; bad_sub.submesh_count = 1;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            const mq_renderer_submesh overlap[2] = { { 0, 6, 0 }, { 3, 3, 1 } };  // 重叠
            bad_sub = smd; bad_sub.submeshes = overlap; bad_sub.submesh_count = 2;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);
            const mq_renderer_submesh unsorted[2] = { { 3, 3, 0 }, { 0, 3, 1 } }; // 乱序
            bad_sub = smd; bad_sub.submeshes = unsorted; bad_sub.submesh_count = 2;
            CHECK(api->create_mesh(self, &bad_sub, &bad_id) != 0);

            // 257 > 上限：范围本身合法（覆盖 771 索引），仅 count 超限被拒。
            std::vector<mq_renderer_submesh> over_subs = max_subs;
            over_subs.push_back({ 768, 3, 256 });
            max_mesh.submeshes = over_subs.data(); max_mesh.submesh_count = (uint32_t)over_subs.size();
            CHECK(api->create_mesh(self, &max_mesh, &bad_id) != 0);
            CHECK(api->resource_bytes(self) == bytes_before_bad_submesh);

            // 真实绘制：submesh 选择只画对应范围（Basic 无光照红材质；左/右各一个 NDC 三角形）。
            {
                const float tri[2 * 3 * 12] = {
                    // 左三角形（NDC）
                    -0.9F, -0.7F, 0.5F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
                    -0.1F, -0.7F, 0.5F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
                    -0.5F,  0.7F, 0.5F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
                    // 右三角形（NDC）
                     0.1F, -0.7F, 0.5F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
                     0.9F, -0.7F, 0.5F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
                     0.5F,  0.7F, 0.5F,  0.0F, 0.0F, 1.0F,  1.0F, 0.0F, 0.0F, 1.0F,  0.0F, 0.0F,
                };
                const uint32_t tri_idx[6] = { 0, 1, 2, 3, 4, 5 };
                mq_renderer_mesh_gpu rmd{};
                rmd.vertices = tri; rmd.vertex_bytes = sizeof tri; rmd.vertex_stride = 48;
                rmd.vertex_layout = 0; rmd.indices = tri_idx; rmd.index_count = 6;
                rmd.bounds_min[0] = -0.9F; rmd.bounds_min[1] = -0.7F; rmd.bounds_min[2] = 0.5F;
                rmd.bounds_max[0] =  0.9F; rmd.bounds_max[1] =  0.7F; rmd.bounds_max[2] = 0.5F;
                rmd.submeshes = subs; rmd.submesh_count = 2;   // 左=submesh 0，右=submesh 1
                int32_t rmesh = -1;
                CHECK(api->create_mesh(self, &rmd, &rmesh) == 0);
                if (rmesh >= 0) {
                    mq_renderer_pbr_material mat{};
                    mat.base_color[0] = 1.0F; mat.base_color[1] = 0.0F;
                    mat.base_color[2] = 0.0F; mat.base_color[3] = 1.0F;
                    mat.metallic = 0.0F; mat.roughness = 0.6F;
                    mat.normal_scale = 1.0F; mat.occlusion_strength = 1.0F; mat.alpha_cutoff = 0.5F;
                    mat.alpha_mode = 0; mat.shading_model = 2 /* Basic */; mat.side = 2 /* Double */;
                    mat.opacity = 1.0F; mat.emissive_intensity = 1.0F; mat.env_intensity = 1.0F;
                    mat.ior = 1.5F;
                    for (auto& t : mat.textures) t = -1;
                    for (auto& t : mat.textures2) t = -1;
                    for (auto& t : mat.textures3) t = -1;
                    for (auto& t : mat.textures4) t = -1;
                    for (auto& t : mat.textures5) t = -1;
                    for (auto& t : mat.textures6) t = -1;
                    for (auto& t : mat.textures7) t = -1;
                    mq_renderer_view3d v3{};
                    v3.view[0] = v3.view[5] = v3.view[10] = v3.view[15] = 1.0F;
                    v3.proj[0] = v3.proj[5] = v3.proj[10] = v3.proj[15] = 1.0F;
                    v3.eye[2] = 1.0F;
                    v3.viewport[2] = 320.0F; v3.viewport[3] = 240.0F;
                    v3.exposure = 1.0F;
                    v3.clear_mode = 1; v3.clear_color[3] = 1.0F;
                    v3.layer_mask = -1;
                    auto render3d = [&](int32_t first, int32_t count) {
                        mq_renderer_draw3d dr{};
                        dr.mesh = rmesh; dr.material = 0;
                        dr.model[0] = dr.model[5] = dr.model[10] = dr.model[15] = 1.0F;
                        dr.submesh_first = first; dr.submesh_count = count;
                        dr.layer = 0; dr.skin = -1;
                        mq_renderer_frame3d fr{};
                        fr.width = 320; fr.height = 240;
                        fr.views = &v3; fr.view_count = 1;
                        fr.materials = &mat; fr.material_count = 1;
                        fr.draws = &dr; fr.draw_count = 1;
                        fr.out = cv.px.data(); fr.out_size = (uint32_t)cv.px.size();
                        cv.clear();
                        CHECK(api->render_frame3d(self, &fr) == 0);
                    };
                    // submesh 0 → 只画左三角形；submesh 1 → 只画右三角形
                    render3d(0, 1);
                    CHECK(cv.at(80, 120, 0) > 200 && cv.at(80, 120, 1) < 60);
                    CHECK(cv.at(240, 120, 0) < 40);
                    render3d(1, 1);
                    CHECK(cv.at(80, 120, 0) < 40);
                    CHECK(cv.at(240, 120, 0) > 200 && cv.at(240, 120, 1) < 60);
                    // 选中两个 submesh → 左右都画
                    render3d(0, 2);
                    CHECK(cv.at(80, 120, 0) > 200 && cv.at(240, 120, 0) > 200);
                    // 旧语义：submesh_count==0 → 整网格（与旧调用逐字节同一绘制范围）
                    render3d(0, 0);
                    CHECK(cv.at(80, 120, 0) > 200 && cv.at(240, 120, 0) > 200);
                    // 越界选择（网格只有 2 个 submesh）→ 跳过，不越界、不崩
                    render3d(2, 1);
                    CHECK(cv.at(80, 120, 0) < 40 && cv.at(240, 120, 0) < 40);
                    // wireframe：子网格范围映射到 wire_ibo 的 first*2 / count*2（只画右三角形边线）
                    {
                        mq_renderer_draw3d dr{};
                        dr.mesh = rmesh; dr.material = 0;
                        dr.model[0] = dr.model[5] = dr.model[10] = dr.model[15] = 1.0F;
                        dr.submesh_first = 1; dr.submesh_count = 1;
                        dr.layer = 0; dr.skin = -1;
                        mq_renderer_frame3d fr{};
                        fr.width = 320; fr.height = 240;
                        fr.views = &v3; fr.view_count = 1;
                        fr.materials = &mat; fr.material_count = 1;
                        fr.draws = &dr; fr.draw_count = 1;
                        fr.render_mode = 2;   // wireframe
                        fr.out = cv.px.data(); fr.out_size = (uint32_t)cv.px.size();
                        cv.clear();
                        CHECK(api->render_frame3d(self, &fr) == 0);
                        int left_red = 0, right_red = 0;
                        for (int y = 0; y < 240; ++y) {
                            for (int x = 0; x < 320; ++x) {
                                if (cv.at(x, y, 0) > 150 && cv.at(x, y, 1) < 100) {
                                    if (x < 160) ++left_red; else ++right_red;
                                }
                            }
                        }
                        CHECK(left_red == 0);
                        CHECK(right_red > 0);
                    }
                    // 阴影 pass 也按 submesh 范围绘制：用有向光（flags bit0 = cast_shadow）触发深度 pass，
                    // 断言 shadow_draws = 选中的范围数（1 个 submesh → 1；2 个 → 2；旧整网格 → 1；非法 → 0）。
                    {
                        mq_renderer_light L{};
                        L.type = 0; L.dir[0] = -0.3F; L.dir[1] = -1.0F; L.dir[2] = -0.4F;
                        L.color[0] = L.color[1] = L.color[2] = 1.0F;
                        L.intensity = 1.0F; L.flags = 1; L.shadow_slot = 0;
                        auto shadow_draws_for = [&](int32_t first, int32_t count) {
                            mq_renderer_draw3d dr{};
                            dr.mesh = rmesh; dr.material = 0;
                            dr.model[0] = dr.model[5] = dr.model[10] = dr.model[15] = 1.0F;
                            dr.submesh_first = first; dr.submesh_count = count;
                            dr.layer = 0; dr.skin = -1;
                            mq_renderer_frame3d fr{};
                            fr.width = 320; fr.height = 240;
                            fr.views = &v3; fr.view_count = 1;
                            fr.lights = &L; fr.light_count = 1;
                            fr.materials = &mat; fr.material_count = 1;
                            fr.draws = &dr; fr.draw_count = 1;
                            fr.out = cv.px.data(); fr.out_size = (uint32_t)cv.px.size();
                            cv.clear();
                            CHECK(api->render_frame3d(self, &fr) == 0);
                            mq_renderer_cull_stats st{};
                            st.struct_size = (uint32_t)sizeof st;
                            CHECK(api->last_3d_stats(self, &st) == 0);
                            return st.shadow_draws;
                        };
                        CHECK(shadow_draws_for(0, 1) == 1);
                        CHECK(shadow_draws_for(1, 1) == 1);
                        CHECK(shadow_draws_for(0, 2) == 2);
                        CHECK(shadow_draws_for(0, 0) == 1);   // 旧整网格语义
                        CHECK(shadow_draws_for(2, 1) == 0);   // 非法选择：主 pass 与阴影都跳过

                        // 低模 shadow_mesh（无 submesh 表）：
                        //   同 model 的多条 submesh draw → 整张低模只投一次（去重）；
                        //   不同 model 的两个节点共用低模 → 各投一次（键含 model，不互吞）；
                        //   主网格选择非法 → 主/阴影都跳过（不再回退整张低模）；旧 count=0 → 整张低模一次。
                        mq_renderer_mesh_gpu lmd = rmd;
                        lmd.submeshes = nullptr;
                        lmd.submesh_count = 0;
                        int32_t lmesh = -1;
                        CHECK(api->create_mesh(self, &lmd, &lmesh) == 0);
                        if (lmesh >= 0) {
                            auto shadow_draws_custom = [&](const mq_renderer_draw3d* draws, uint32_t nd,
                                                           const mq_renderer_draw3d_ext* exts) {
                                mq_renderer_frame3d fr{};
                                fr.width = 320; fr.height = 240;
                                fr.views = &v3; fr.view_count = 1;
                                fr.lights = &L; fr.light_count = 1;
                                fr.materials = &mat; fr.material_count = 1;
                                fr.draws = draws; fr.draw_count = nd;
                                fr.draw_exts = exts; fr.draw_ext_count = exts ? nd : 0;
                                fr.out = cv.px.data(); fr.out_size = (uint32_t)cv.px.size();
                                cv.clear();
                                CHECK(api->render_frame3d(self, &fr) == 0);
                                mq_renderer_cull_stats st{};
                                st.struct_size = (uint32_t)sizeof st;
                                CHECK(api->last_3d_stats(self, &st) == 0);
                                return st.shadow_draws;
                            };
                            mq_renderer_draw3d two[2] = {};
                            mq_renderer_draw3d_ext two_ext[2] = {};
                            for (int i = 0; i < 2; ++i) {
                                two[i].mesh = rmesh; two[i].material = 0;
                                two[i].model[0] = two[i].model[5] = two[i].model[10] = two[i].model[15] = 1.0F;
                                two[i].submesh_first = i; two[i].submesh_count = 1;
                                two[i].layer = 0; two[i].skin = -1;
                                two_ext[i].shadow_mesh = lmesh;
                                two_ext[i].cull_flags = 0;
                            }
                            CHECK(shadow_draws_custom(two, 2, two_ext) == 1);
                            two[1].model[12] = 0.5F;
                            CHECK(shadow_draws_custom(two, 2, two_ext) == 2);
                            mq_renderer_draw3d invalid[1] = { two[0] };
                            mq_renderer_draw3d_ext invalid_ext[1] = { two_ext[0] };
                            invalid[0].submesh_first = 2; invalid[0].submesh_count = 1;
                            CHECK(shadow_draws_custom(invalid, 1, invalid_ext) == 0);
                            mq_renderer_draw3d legacy = two[0];
                            legacy.submesh_first = 0; legacy.submesh_count = 0;
                            CHECK(shadow_draws_custom(&legacy, 1, invalid_ext) == 1);

                            // 低模自带 submesh 表但数量与主网格不一致（主 2 / 低模 1）：
                            // 不能按主 submesh 下标错位映射；整张低模按 (smesh, model) 去重只投一次。
                            // 旧逻辑会先映射低模 submesh 0、再对下标 1 回退整张低模 → 2，这里必须为 1。
                            const mq_renderer_submesh one_sub[1] = { { 0, 6, 0 } };   // 低模整网格仅 1 个 submesh
                            mq_renderer_mesh_gpu low1 = rmd;
                            low1.submeshes = one_sub;
                            low1.submesh_count = 1;
                            int32_t lmesh_one = -1;
                            CHECK(api->create_mesh(self, &low1, &lmesh_one) == 0);
                            if (lmesh_one >= 0) {
                                mq_renderer_draw3d mismatch[2] = {};
                                mq_renderer_draw3d_ext mismatch_ext[2] = {};
                                for (int i = 0; i < 2; ++i) {
                                    mismatch[i].mesh = rmesh; mismatch[i].material = 0;
                                    mismatch[i].model[0] = mismatch[i].model[5] = mismatch[i].model[10] =
                                        mismatch[i].model[15] = 1.0F;
                                    mismatch[i].submesh_first = i; mismatch[i].submesh_count = 1;
                                    mismatch[i].layer = 0; mismatch[i].skin = -1;
                                    mismatch_ext[i].shadow_mesh = lmesh_one;
                                    mismatch_ext[i].cull_flags = 0;
                                }
                                CHECK(shadow_draws_custom(mismatch, 2, mismatch_ext) == 1);
                                // 一次选两个主 submesh 同样回退整张低模，只投一次（不是 2 次）。
                                mq_renderer_draw3d both[1] = { mismatch[0] };
                                mq_renderer_draw3d_ext both_ext[1] = { mismatch_ext[0] };
                                both[0].submesh_first = 0; both[0].submesh_count = 2;
                                CHECK(shadow_draws_custom(both, 1, both_ext) == 1);
                                api->destroy_mesh(self, lmesh_one);
                            }

                            // 低模 2 submesh 与主网格数量一致：按相同下标映射到低模各自范围（2 次而非整张 1 次）。
                            mq_renderer_mesh_gpu low2 = rmd;
                            low2.submeshes = subs;
                            low2.submesh_count = 2;
                            int32_t lmesh_two = -1;
                            CHECK(api->create_mesh(self, &low2, &lmesh_two) == 0);
                            if (lmesh_two >= 0) {
                                mq_renderer_draw3d match[2] = {};
                                mq_renderer_draw3d_ext match_ext[2] = {};
                                for (int i = 0; i < 2; ++i) {
                                    match[i].mesh = rmesh; match[i].material = 0;
                                    match[i].model[0] = match[i].model[5] = match[i].model[10] =
                                        match[i].model[15] = 1.0F;
                                    match[i].submesh_first = i; match[i].submesh_count = 1;
                                    match[i].layer = 0; match[i].skin = -1;
                                    match_ext[i].shadow_mesh = lmesh_two;
                                    match_ext[i].cull_flags = 0;
                                }
                                CHECK(shadow_draws_custom(match, 2, match_ext) == 2);
                                // 兼容表下主网格选择非法仍跳过（不错误回退整张低模）。
                                mq_renderer_draw3d bad_match[1] = { match[0] };
                                mq_renderer_draw3d_ext bad_match_ext[1] = { match_ext[0] };
                                bad_match[0].submesh_first = 2; bad_match[0].submesh_count = 1;
                                CHECK(shadow_draws_custom(bad_match, 1, bad_match_ext) == 0);
                                // 单条 draw 选中两个 submesh → 低模对应范围各画一次，共 2 次。
                                mq_renderer_draw3d all_match[1] = { match[0] };
                                mq_renderer_draw3d_ext all_match_ext[1] = { match_ext[0] };
                                all_match[0].submesh_first = 0; all_match[0].submesh_count = 2;
                                CHECK(shadow_draws_custom(all_match, 1, all_match_ext) == 2);
                                api->destroy_mesh(self, lmesh_two);
                            }
                            api->destroy_mesh(self, lmesh);
                        }
                    }
                    api->destroy_mesh(self, rmesh);
                }
            }
        }

        // GPU 资源按类拆分（docs/29 §10.4）：texture + buffer 必须等于旧 resource_bytes 总量。
        const bool has_res2 = api->header.struct_size >=
            offsetof(mq_renderer_v4, resource_bytes2) + sizeof(api->resource_bytes2);
        CHECK(has_res2);
        if (has_res2) {
            mq_renderer_resource_usage usage{};
            usage.struct_size = (uint32_t)sizeof usage;
            CHECK(api->resource_bytes2(self, &usage) == 0);
            CHECK(usage.other_bytes == 0);
            CHECK(usage.texture_bytes + usage.buffer_bytes == api->resource_bytes(self));
        }

        // kind=0 是显式 detach：无 surface 时也应幂等成功，runtime 用它从直呈回退离屏。
        mq_renderer_window win{};
        CHECK(api->attach_window(self, &win) == 0);
    }

    api->destroy(self);
    mq_host_destroy(host);
    if (g_failures == 0) { std::print("gfx_test: all checks passed\n"); return 0; }
    std::print("gfx_test: {} failure(s)\n", g_failures);
    return 1;
}
