/* maque::gfx 2D 实例化图元、网格、UiBatcher 合批与 Alpha Mask 合成 */
#include "gfx_internal.h"
#include "gfx_profile.h"

namespace maque::gfx {

namespace {

/* 2D 成帧的 CPU 暂存：跨帧复用 order / 实例 / 合批器桶的堆容量，避免每帧重新分配
 *（breach 每帧 ~2000 图元：order 8KB、item_insts 163KB、item_keys 49KB、桶实例 163KB）。
 * 用 thread_local + in_use 守卫：不同线程互不干扰；若同线程发生递归（当前路径不会，
 * 属防御），内层退回栈上独立暂存，不破坏外层状态。begin() 每次重置全部逻辑状态。 */
struct Render2DScratch {
    UiBatcher batcher;
    std::vector<uint32_t> order;
    std::vector<uint32_t> morder;
    std::vector<GpuInst> item_insts;
    std::vector<BatchKey> item_keys;
    std::vector<int32_t> mesh_tex;
    std::vector<MeshVertex> mverts;
    std::vector<uint32_t> midx;
    std::vector<uint32_t> vbase;
    std::vector<uint32_t> ibase;
    std::vector<uint8_t> mvalid;
    bool in_use = false;
};

}  // namespace


/* 重叠判定的外扩量（设计单位）：snap 把四边形吸附到整数**目标**像素，位移 < 1 目标像素，
 * 换算回设计坐标是 1/zoom。zoom ≥ 1 时 1 就够；缩小显示时按最小 zoom 放大余量。 */
static float ui_batch_bleed(const mq_renderer_view* views, uint32_t nviews) {
    float min_zoom = 1.0F;
    for (uint32_t i = 0; i < nviews && views; ++i) {
        const float z = views[i].zoom > 0.0F ? views[i].zoom : 1.0F;
        const float zy = views[i].zoom_y > 0.0F ? views[i].zoom_y : z;
        min_zoom = std::min(min_zoom, std::min(z, zy));
    }
    return std::clamp(1.0F / std::max(0.05F, min_zoom), 1.0F, 32.0F);
}

/* `MAQUE_TRACE_BATCH=1`：打印本次 2D 提交的合批结果（drawcall 数 = 真实 GPU 批次）。
 * `=2` 额外逐条打印批次（贴图/采样/实例数），用于排查"为什么没有并起来"。
 * `atlas` = 已并进 UI 图集的贴图数；`atlas_items` = 本帧重映射到图集的图元数。 */
static void trace_ui_batch(const UiBatcher& b, const Device* dv, uint32_t atlas_items) {
    if (dv->cfg.trace_batch <= 0) return;
    const UiBatchStats& st = b.stats();
    std::print("[ui_batch] items={} meshes={} draws={} merges={} segments={} layers={} "
               "atlas={} atlas_items={}\n",
               st.items, st.meshes, st.draws, st.merges, st.segments, st.layers,
               (uint32_t)dv->uiAtlasEntries.size(), atlas_items);
    if (dv->cfg.trace_batch < 2) return;
    for (const BatchDraw& d : b.draws()) {
        if (d.kind == BatchDraw::Kind::Mesh)
            std::print("[ui_batch]   mesh #{} tex={}\n", d.mesh, d.key.texture);
        else
            std::print("[ui_batch]   inst tex={} nearest={} clip=({:.0f},{:.0f},{:.0f},{:.0f}) first={} count={}\n",
                       d.key.texture, d.key.nearest ? 1 : 0,
                       d.key.clip[0], d.key.clip[1], d.key.clip[2], d.key.clip[3], d.first, d.count);
    }
}

/* 成帧主路径：图元 + 网格 → 同一渲染目标（render_views 是其 meshes == nullptr 的特例）。 */
/* item 的裁剪矩形是**设计坐标**（屏幕 y 向下），与顶点同空间；这里用与 shader 完全相同的
 * view 变换把四角映射到目标像素，取 AABB 后与视图 scissor 求交。轴对齐视图精确；
 * 旋转视图退化为保守 AABB（不会少裁）。w/h<=0 = 不裁剪。 */
static bool scissor_for_item_clip(const float clip[4], const mq_renderer_view& v,
                                  int32_t TW, int32_t TH,
                                  int view_x0, int view_y0, int view_w, int view_h,
                                  int& sx, int& sy, int& sw, int& sh) {
    sx = view_x0; sy = view_y0; sw = view_w; sh = view_h;
    if (!(clip[2] > 0.0F) || !(clip[3] > 0.0F)) return sw > 0 && sh > 0;
    if (!std::isfinite(clip[0]) || !std::isfinite(clip[1]) ||
        !std::isfinite(clip[2]) || !std::isfinite(clip[3])) return sw > 0 && sh > 0;
    const float zoom = v.zoom > 0.0F ? v.zoom : 1.0F;
    const float zoom_y = v.zoom_y > 0.0F ? v.zoom_y : zoom;
    const float view_tx = v.vx + v.vw * 0.5F - (float)TW * 0.5F;
    const float view_ty = v.vy + v.vh * 0.5F - (float)TH * 0.5F;
    const float cs = std::cos(-v.rot), sn = std::sin(-v.rot);
    const float xs[4] = { clip[0], clip[0] + clip[2], clip[0], clip[0] + clip[2] };
    const float ys[4] = { clip[1], clip[1], clip[1] + clip[3], clip[1] + clip[3] };
    float minx = 3.4e38F, miny = 3.4e38F, maxx = -3.4e38F, maxy = -3.4e38F;
    for (int i = 0; i < 4; ++i) {
        const float cx = xs[i] - v.cx, cy = ys[i] - v.cy;
        const float rx = cx * cs - cy * sn, ry = cx * sn + cy * cs;
        const float px = rx * zoom + (float)TW * 0.5F + v.pan + view_tx;
        const float py = ry * zoom_y + (float)TH * 0.5F + v.eye + view_ty;
        minx = std::min(minx, px); maxx = std::max(maxx, px);
        miny = std::min(miny, py); maxy = std::max(maxy, py);
    }
    const int cx0 = (int)std::floor(minx), cy0 = (int)std::floor(miny);
    const int cx1 = (int)std::ceil(maxx),  cy1 = (int)std::ceil(maxy);
    sx = std::max(view_x0, cx0);
    sy = std::max(view_y0, cy0);
    const int ex = std::min(view_x0 + view_w, cx1);
    const int ey = std::min(view_y0 + view_h, cy1);
    sw = std::max(0, ex - sx);
    sh = std::max(0, ey - sy);
    return sw > 0 && sh > 0;
}

int32_t render_impl(void* self, int32_t TW, int32_t TH,
                           const mq_renderer_view* views, uint32_t nviews,
                           const mq_renderer_item* items, uint32_t count,
                           const mq_renderer_mesh* meshes, uint32_t mesh_count,
                           const mq_renderer_mask* masks, uint32_t mask_count,
                           const float* bg, uint8_t* out, uint32_t out_size,
                           WGPUTexture target,
                           WGPUTextureFormat target_format,
                           bool clear_first) {

    Device* dv = (Device*)self;
    if (!dv) return 1;
    if (!target && !out) return 1;                        /* 离屏必须给回读缓冲；直呈用 target */
    if (!target && (uint64_t)TW * TH * 4 > out_size) return 2;
    if (target && out) return 1;                          /* 二者互斥：直呈不回读（截图走离屏） */
    /* 目标格式变了（窗口 swapchain vs 离屏 RGBA8）→ 按需重建 2D 管线。 */
    ensure_2d_pipelines(dv, target ? target_format : WGPUTextureFormat_RGBA8Unorm);
    if (count && !items) return 1;
    if (mesh_count && !meshes) return 1;
    if (mask_count && !masks) return 1;
    if (nviews == 0 || !views) {
        static mq_renderer_view def{ 0, 0, 0, 0, 0, 0 };
        def.vw = (float)TW; def.vh = (float)TH;
        views = &def; nviews = 1;
    }
    auto prof_t = std::chrono::steady_clock::now();
    auto prof_mark = [&](int slot) {
        if (!prof().on) return;
        const auto now = std::chrono::steady_clock::now();
        prof().add(slot, std::chrono::duration<double, std::milli>(now - prof_t).count());
        prof_t = now;
    };
    static thread_local Render2DScratch tls_scratch;
    Render2DScratch local_scratch;          /* 仅同线程递归时使用；正常路径不触碰其容量 */
    Render2DScratch& sc = tls_scratch.in_use ? local_scratch : tls_scratch;
    sc.in_use = true;
    struct ScratchRelease {
        Render2DScratch* s;
        ~ScratchRelease() { if (s) s->in_use = false; }
    } scratch_release{ &sc };

    /* 排序：layer → z → 原始下标（禁地址/哈希序，docs/10 D4、docs/13 §分层）。
     * 比较器包含原始下标 → 严格全序，不存在相等元素；std::sort 与 stable_sort 的结果
     * 逐元素相同，同时省去稳定排序的临时缓冲分配。 */
    std::vector<uint32_t>& order = sc.order;
    order.resize(count);
    for (uint32_t i = 0; i < count; ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        const mq_renderer_item& ia = items[a];
        const mq_renderer_item& ib = items[b];
        if (ia.layer != ib.layer) return ia.layer < ib.layer;
        if (ia.z != ib.z) return ia.z < ib.z;
        return a < b;
    });
    std::vector<uint32_t>& morder = sc.morder;
    morder.resize(mesh_count);
    for (uint32_t i = 0; i < mesh_count; ++i) morder[i] = i;
    std::sort(morder.begin(), morder.end(), [&](uint32_t a, uint32_t b) {
        const mq_renderer_mesh& ia = meshes[a];
        const mq_renderer_mesh& ib = meshes[b];
        if (ia.layer != ib.layer) return ia.layer < ib.layer;
        if (ia.z != ib.z) return ia.z < ib.z;
        return a < b;
    });
    prof_mark(PROF_UI_SORT);

    /* ---- 2D 图元 → 64B 实例，交给 UiBatcher 合批（ui_batch.h）----
     * 旧实现只合并"相邻 + 同贴图 + 同采样"的图元；UI（layer=1）是"控件矩形(solid) + 字形(图集)"
     * 交替出现 → 状态一切换就断批，一个 HUD 有多少控件就有多少次 drawcall。UiBatcher 在
     * **不改变像素结果**的前提下把 UI 层按状态分组（顺序安全规则见 ui_batch.h 顶部）。 */
    const float bleed = ui_batch_bleed(views, nviews);
    std::vector<GpuInst>& item_insts = sc.item_insts;
    std::vector<BatchKey>& item_keys = sc.item_keys;
    item_insts.resize(count);
    item_keys.resize(count);
    float bb_x0 = 0.0F, bb_y0 = 0.0F, bb_x1 = 0.0F, bb_y1 = 0.0F;
    bool bb_any = false;
    uint32_t atlas_items = 0;                 /* 诊断：被并进 UI 图集的图元数 */
    /* 网格图元（spine / ImGui / 任意 mesh）的页纹理**不参与自动合图**（明确约定）：
     * mesh 命令直接绑源纹理；即便某个 2D 图元引用了同一张贴图也不打包，
     * 避免把骨骼/UI 面板的整页大图吸进 2D 图集、挤掉真正的小图。 */
    std::vector<int32_t>& mesh_tex = sc.mesh_tex;
    mesh_tex.clear();
    mesh_tex.reserve(mesh_count);
    for (uint32_t i = 0; i < mesh_count; ++i)
        if (meshes[i].texture >= 0) mesh_tex.push_back(meshes[i].texture);
    std::sort(mesh_tex.begin(), mesh_tex.end());
    mesh_tex.erase(std::unique(mesh_tex.begin(), mesh_tex.end()), mesh_tex.end());
    auto mesh_uses_tex = [&](int32_t t) {
        return std::binary_search(mesh_tex.begin(), mesh_tex.end(), t);
    };
    for (uint32_t i = 0; i < count; ++i) {
        const mq_renderer_item& s = items[i];
        const bool has_tex = s.texture >= 0 && s.texture < (int)dv->textures.size() &&
                             dv->textures[s.texture] != nullptr &&          /* 槽位可能已释放（destroy_texture） */
                             dv->textures[s.texture]->view != nullptr;
        const bool rect = s.half_w > 0.0F && s.half_h > 0.0F;
        item_insts[i] = GpuInst{ { s.x, s.y }, s.size, s.rotation, { s.r, s.g, s.b, s.a },
                                 { s.uv0, s.uv1, s.uv2, s.uv3 },
                                 { rect ? s.half_w : 0.0F, rect ? s.half_h : 0.0F },
                                 rect ? 1.0F : 0.0F, s.snap ? 1.0F : 0.0F,
                                 s.mask, { 0, 0, 0 } };
        /* 字形/像素画：1 纹素 = 1 像素（nearest）；其余 linear。裁剪矩形是状态键的一部分
         * （不同 scissor 不能共享一次 drawcall）；w/h<=0 表示不裁剪。 */
        BatchKey key{ has_tex ? s.texture : -1, s.filter == 1 };
        key.clip[0] = s.clip_x; key.clip[1] = s.clip_y;
        key.clip[2] = s.clip_w; key.clip[3] = s.clip_h;
        item_keys[i] = key;
        /* ---- UI 动态合图：UI 层里的"UI 图片"贴图并进预分配的 1024² 图集 ----
         * 字体图集不满足 ui_atlas_src（走 create_texture）→ 文字仍用字体自己的图集，
         * 两个图集完全分开。UV 是归一化的，映射到图集内容矩形（含 1px 外扩边）。 */
        if (has_tex && dv->uiAtlas.enabled()) {
            const Texture* src_tex = dv->textures[(size_t)s.texture];
            /* 先判最廉价的标志位（字体图集恒为 false）→ 跳过 mesh_uses_tex 的二分查找。 */
            if (src_tex->ui_atlas_src && !src_tex->cube && !src_tex->render_target &&
                !mesh_uses_tex(s.texture)) {
                if (const AtlasRegion* reg = ui_atlas_region(dv, s.texture)) {
                    const float A = (float)dv->uiAtlas.size();
                    const float sw = (float)src_tex->width, sh = (float)src_tex->height;
                    float u0 = s.uv0, v0 = s.uv1, u1 = s.uv2, v1 = s.uv3;
                    /* 退化 = 零尺寸；反向 UV（u1<u0）是合法的 flip，不能当“整图”重置。 */
                    if (u1 == u0 || v1 == v0) { u0 = 0.0F; v0 = 0.0F; u1 = 1.0F; v1 = 1.0F; }
                    GpuInst& in = item_insts[i];
                    in.uv[0] = ((float)reg->x + u0 * sw) / A;
                    in.uv[1] = ((float)reg->y + v0 * sh) / A;
                    in.uv[2] = ((float)reg->x + u1 * sw) / A;
                    in.uv[3] = ((float)reg->y + v1 * sh) / A;
                    item_keys[i].texture = dv->uiAtlasTex;
                    ++atlas_items;
                }
            }
        }
        float x0, y0, x1, y1;
        if (!UiBatcher::item_bounds(item_insts[i], x0, y0, x1, y1, bleed, item_keys[i].clip)) continue;
        if (!bb_any) { bb_x0 = x0; bb_y0 = y0; bb_x1 = x1; bb_y1 = y1; bb_any = true; }
        else {
            if (x0 < bb_x0) bb_x0 = x0;
            if (y0 < bb_y0) bb_y0 = y0;
            if (x1 > bb_x1) bb_x1 = x1;
            if (y1 > bb_y1) bb_y1 = y1;
        }
    }
    prof_mark(PROF_UI_ITEMS);
    flush_ui_atlas_copies(dv);                /* 新打包的拷贝先于渲染提交（usage 不冲突） */
    UiBatcher& batcher = sc.batcher;
    batcher.begin(bb_x0, bb_y0, bb_x1, bb_y1, bleed);

    /* 合并两条有序序列 → 一条绘制命令序列（网格插在它该在的位置）。 */
    int cur_layer = 0;
    bool have_layer = false;
    size_t ii = 0, mi = 0;
    while (ii < count || mi < mesh_count) {
        bool take_item;
        if (ii >= count) take_item = false;
        else if (mi >= mesh_count) take_item = true;
        else {
            const mq_renderer_item& a = items[order[ii]];
            const mq_renderer_mesh& b = meshes[morder[mi]];
            if (a.layer != b.layer) take_item = a.layer < b.layer;
            else if (a.z != b.z) take_item = a.z < b.z;
            else take_item = order[ii] <= morder[mi];       /* 同键：图元在前（稳定、可复现） */
        }
        if (take_item) {
            const mq_renderer_item& s = items[order[ii]];
            if (!have_layer || s.layer != cur_layer) {
                /* UI 层（layer=1）按状态分组；其它图层保持画家序（与旧实现一致）。 */
                batcher.begin_layer(s.layer, dv->cfg.ui_batch);
                cur_layer = s.layer;
                have_layer = true;
            }
            batcher.add_item(item_insts[order[ii]], item_keys[order[ii]]);
            ++ii;
        } else {
            const mq_renderer_mesh& m = meshes[morder[mi]];
            if (!have_layer || m.layer != cur_layer) {
                batcher.begin_layer(m.layer, dv->cfg.ui_batch);
                cur_layer = m.layer;
                have_layer = true;
            }
            batcher.add_mesh(morder[mi], m.texture);
            ++mi;
        }
    }
    batcher.end();
    prof_mark(PROF_UI_BATCH);
    const std::vector<GpuInst>& insts = batcher.instances();
    const std::vector<BatchDraw>& cmds = batcher.draws();
    dv->last2dBatches = (uint32_t)cmds.size();   /* 统计口径 = 真实 drawcall（不是图元数） */
    trace_ui_batch(batcher, dv, atlas_items);
    prof_mark(PROF_UI_PREP);

    /* ---- 网格几何：所有网格的顶点**交错**打进一个顶点缓冲 + 一个索引缓冲，
     *      每个批次用 (vbase, ibase, base_vertex) 定位 —— 避免逐批创建 GPU 缓冲。 ---- */
    std::vector<MeshVertex>& mverts = sc.mverts;
    std::vector<uint32_t>& midx = sc.midx;
    std::vector<uint32_t>& vbase = sc.vbase;
    std::vector<uint32_t>& ibase = sc.ibase;
    std::vector<uint8_t>& mvalid = sc.mvalid;
    mverts.clear();
    midx.clear();
    vbase.assign(mesh_count, 0);
    ibase.assign(mesh_count, 0);
    mvalid.assign(mesh_count, 0);
    for (uint32_t k = 0; k < mesh_count; ++k) {
        const mq_renderer_mesh& m = meshes[k];
        if (!m.vertices || !m.indices || m.vertex_count == 0 || m.index_count == 0) continue;
        vbase[k] = (uint32_t)mverts.size();
        ibase[k] = (uint32_t)midx.size();
        for (uint32_t i = 0; i < m.vertex_count; ++i) {
            MeshVertex mv{};
            mv.x = m.vertices[(size_t)i * 2]; mv.y = m.vertices[(size_t)i * 2 + 1];
            mv.u = m.uvs ? m.uvs[(size_t)i * 2] : 0.0F;
            mv.v = m.uvs ? m.uvs[(size_t)i * 2 + 1] : 0.0F;
            if (m.colors) {
                mv.r = m.colors[(size_t)i * 4]; mv.g = m.colors[(size_t)i * 4 + 1];
                mv.b = m.colors[(size_t)i * 4 + 2]; mv.a = m.colors[(size_t)i * 4 + 3];
            } else { mv.r = mv.g = mv.b = mv.a = 1.0F; }
            /* 两色着色（TintBlack）：dark 一路。
             * 语义与默认值取自官方参考实现 third_party/spine-cpp/src/spine/SkeletonRenderer.cpp:217
             * （`uint32_t darkColor = 0xff000000;` 即 rgba(0,0,0,1) —— "暗色=黑"）。
             * 调用方不给 dark_colors（例如纯色/非 spine 的网格）时用该默认值，
             * 着色公式随即退化为 `tex * light`，与加两色着色之前逐字节一致。 */
            if (m.dark_colors) {
                mv.d0 = m.dark_colors[(size_t)i * 4]; mv.d1 = m.dark_colors[(size_t)i * 4 + 1];
                mv.d2 = m.dark_colors[(size_t)i * 4 + 2]; mv.d3 = m.dark_colors[(size_t)i * 4 + 3];
            } else { mv.d0 = 0.0F; mv.d1 = 0.0F; mv.d2 = 0.0F; mv.d3 = 1.0F; }
            mverts.push_back(mv);
        }
        for (uint32_t t = 0; t < m.index_count; ++t) midx.push_back(m.indices[(size_t)m.first_index + t]);
        mvalid[k] = 1;
    }

    /* 目标纹理：离屏路径自建 RGBA8（+CopySrc 供回读）；直接呈现用 swapchain 纹理（不拥有）。 */
    WGPUTexture tex = target;
    if (!tex) {
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{ (uint32_t)TW, (uint32_t)TH, 1 };
        td.format = WGPUTextureFormat_RGBA8Unorm;
        td.mipLevelCount = 1; td.sampleCount = 1;
        tex = wgpuDeviceCreateTexture(dv->device, &td);
        if (!tex) return 3;
    }
    WGPUTextureView view = wgpuTextureCreateView(tex, nullptr);

    WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
    ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    ubd.size = 48;
    WGPUBuffer ibuf = insts.empty() ? nullptr : make_ibuf(dv, insts);
    /* mask 数组：0 号恒为 identity（item.mask=0 表示无 mask）；无 mask 时也绑 1 条 dummy。 */
    const uint32_t mask_n = mask_count ? mask_count : 1;
    WGPUBuffer maskbuf = nullptr;
    {
        WGPUBufferDescriptor mbd = WGPU_BUFFER_DESCRIPTOR_INIT;
        mbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        mbd.size = (uint64_t)mask_n * sizeof(mq_renderer_mask);
        maskbuf = wgpuDeviceCreateBuffer(dv->device, &mbd);
        if (mask_count) {
            wgpuQueueWriteBuffer(dv->queue, maskbuf, 0, masks, (uint64_t)mask_count * sizeof(mq_renderer_mask));
        } else {
            mq_renderer_mask dummy{};
            dummy.x0 = 0; dummy.y0 = 0; dummy.x1 = (float)TW; dummy.y1 = (float)TH;
            dummy.opacity = 1.0F; dummy.curve = 1; dummy.next = -1;
            wgpuQueueWriteBuffer(dv->queue, maskbuf, 0, &dummy, sizeof dummy);
        }
    }

    WGPUBuffer mvbuf = nullptr, mibuf = nullptr;
    if (!mverts.empty() && !midx.empty()) {
        WGPUBufferDescriptor vbd = WGPU_BUFFER_DESCRIPTOR_INIT;
        vbd.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
        vbd.size = (uint64_t)mverts.size() * sizeof(MeshVertex);
        mvbuf = wgpuDeviceCreateBuffer(dv->device, &vbd);
        wgpuQueueWriteBuffer(dv->queue, mvbuf, 0, mverts.data(), vbd.size);
        WGPUBufferDescriptor ibd = WGPU_BUFFER_DESCRIPTOR_INIT;
        ibd.usage = WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst;
        ibd.size = (uint64_t)midx.size() * sizeof(uint32_t);
        mibuf = wgpuDeviceCreateBuffer(dv->device, &ibd);
        wgpuQueueWriteBuffer(dv->queue, mibuf, 0, midx.data(), ibd.size);
    }

    prof_mark(PROF_UI_BUFFER);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    /* **一个视图一个 render pass**：所有绘制命令（图元 + 网格）都在同一 pass 内完成。
     * 旧实现是"每条命令一个 pass"（all.scn 有 331 条命令 → 331 次 Begin/EndRenderPass
     * + 331 个 bind group），wgpu 的 pass 建立/校验开销让 render 多花约 6-8ms（实测）。
     * 同一 pass 内本来就允许改 pipeline / bind group / scissor / vertex buffer，
     * 命令顺序不变 → 绘制结果与旧实现完全一致；bind group 按"同纹理+同采样"缓存复用。 */
    bool cleared = false;
    for (uint32_t vi = 0; vi < nviews; ++vi) {
        const mq_renderer_view& v = views[vi];
        const float zoom = v.zoom > 0.0F ? v.zoom : 1.0F;
        const float zoom_y = v.zoom_y > 0.0F ? v.zoom_y : zoom;
        /* shader 在整个目标中心建立设计坐标；view 平移量是 viewport 中心相对目标中心。
         * viewport 左上角只用于 scissor，不能直接作为平移，否则 letterbox/multiview 会重复偏移。 */
        const float view_tx = v.vx + v.vw * 0.5F - (float)TW * 0.5F;
        const float view_ty = v.vy + v.vh * 0.5F - (float)TH * 0.5F;
        float uni[12] = { (float)TW, (float)TH, view_tx, view_ty, v.cx, v.cy,
                          zoom, v.rot, v.pan, v.eye, zoom_y, 0.0F };
        const int view_x0 = std::clamp((int)std::floor(v.vx), 0, TW);
        const int view_y0 = std::clamp((int)std::floor(v.vy), 0, TH);
        const int view_x1 = std::clamp((int)std::ceil(v.vx + v.vw), 0, TW);
        const int view_y1 = std::clamp((int)std::ceil(v.vy + v.vh), 0, TH);
        const int view_sw = std::max(0, view_x1 - view_x0);
        const int view_sh = std::max(0, view_y1 - view_y0);
        WGPUBuffer ubuf = wgpuDeviceCreateBuffer(dv->device, &ubd);
        wgpuQueueWriteBuffer(dv->queue, ubuf, 0, uni, sizeof uni);

        WGPURenderPassEncoder pass = nullptr;
        const float black[4] = { 0.0F, 0.0F, 0.0F, 1.0F };
        begin_pass(enc, view, cleared ? WGPULoadOp_Load : (clear_first ? WGPULoadOp_Clear : WGPULoadOp_Load),
                   black, &pass);
        cleared = true;
        if (clear_first && view_sw > 0 && view_sh > 0) {
            WGPURenderPipeline clear_pipe = view_clear_pipeline(
                dv, target ? target_format : WGPUTextureFormat_RGBA8Unorm, false, false);
            if (clear_pipe) {
                WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
                bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
                bd.size = 16;
                WGPUBuffer clear_ub = wgpuDeviceCreateBuffer(dv->device, &bd);
                wgpuQueueWriteBuffer(dv->queue, clear_ub, 0, bg, 16);
                WGPUBindGroupEntry be = WGPU_BIND_GROUP_ENTRY_INIT;
                be.binding = 0; be.buffer = clear_ub; be.size = 16;
                WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bgd.layout = dv->viewClearBgl; bgd.entryCount = 1; bgd.entries = &be;
                WGPUBindGroup clear_bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
                if (clear_bg) {
                    wgpuRenderPassEncoderSetScissorRect(pass, (uint32_t)view_x0, (uint32_t)view_y0,
                                                        (uint32_t)view_sw, (uint32_t)view_sh);
                    wgpuRenderPassEncoderSetPipeline(pass, clear_pipe);
                    wgpuRenderPassEncoderSetBindGroup(pass, 0, clear_bg, 0, nullptr);
                    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
                    wgpuBindGroupRelease(clear_bg);
                }
                wgpuBufferRelease(clear_ub);
            }
        }

        /* 每视图 bind group 缓存（uniform buffer 每视图一个，所以不能跨视图复用）。
         * key: 0 = solid；1<<32 | tex<<1 | nearest = textured；2<<32 | tex = mesh。 */
        struct BgEntry { uint64_t key; WGPUBindGroup bg; };
        std::vector<BgEntry> bg_cache;
        /* ImGui（MQ_IMGUI_LAYER=100）的顶点和 clip 都已经是渲染目标像素空间。
         * 游戏视图 uniform 不能把 Canvas 的 zoom/camera 再应用到这一层；按需建恒等视图，
         * 避免普通 Spine/游戏网格的既有变换与 bind-group 缓存发生变化。 */
        WGPUBuffer screen_ubuf = nullptr;
        auto find_bg = [&](uint64_t key) -> WGPUBindGroup {
            for (const BgEntry& e : bg_cache)
                if (e.key == key) return e.bg;
            return nullptr;
        };

        for (const BatchDraw& c : cmds) {
            /* ---- 网格批次 ---- */
            if (c.kind == BatchDraw::Kind::Mesh) {
                if (!mvbuf || !mibuf || !mvalid[c.mesh]) continue;
                const mq_renderer_mesh& m = meshes[c.mesh];
                int blend = (m.blend >= 0 && m.blend < 4) ? m.blend : 0;
                const bool has_tex = c.key.texture >= 0 && c.key.texture < (int)dv->textures.size() &&
                                     dv->textures[c.key.texture] != nullptr && dv->textures[c.key.texture]->view != nullptr;
                const int pma = m.pma ? 1 : 0;
                WGPURenderPipeline pipe = dv->meshPipeline[blend][pma];
                if (!pipe) {
                    static bool warned_mesh_pipe = false;
                    if (!warned_mesh_pipe) {
                        warned_mesh_pipe = true;
                        std::print(stderr, "gfx: 跳过网格批次（内建 shader 'mesh' 未编入；见 MAQUE_SHADER_* 开关）\n");
                    }
                    continue;
                }
                if (!has_tex) continue;          /* 无页纹理 → 无法采样（不静默画错颜色） */
                const bool screen_space = m.layer == 100;   // MQ_IMGUI_LAYER（ui/mq_imgui.h）
                if (screen_space && vi != 0) continue;      // 全目标覆盖层只画一次，不在每个游戏视图重复叠画
                if (screen_space && !screen_ubuf) {
                    /* mesh shader 的世界原点在目标中心；ImGui 原点在左上角。
                     * cam=目标中心 + zoom=1 → vertex/clip 都逐像素落在原 ImGui 坐标。 */
                    const float screen_uni[12] = { (float)TW, (float)TH, 0.0F, 0.0F,
                                                   (float)TW * 0.5F, (float)TH * 0.5F,
                                                   1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F };
                    screen_ubuf = wgpuDeviceCreateBuffer(dv->device, &ubd);
                    wgpuQueueWriteBuffer(dv->queue, screen_ubuf, 0, screen_uni, sizeof screen_uni);
                }
                /* key 必须包含坐标空间：同一纹理也可能同时用于世界网格与 ImGui。 */
                const uint64_t bkey = (uint64_t{ 2 } << 32) |
                                      ((uint64_t)(uint32_t)c.key.texture << 1) | (screen_space ? 1ull : 0ull);
                WGPUBindGroup bgroup = find_bg(bkey);
                if (!bgroup) {
                    WGPUBindGroupEntry be[3] = {};
                    be[0].binding = 0; be[0].buffer = screen_space ? screen_ubuf : ubuf; be[0].size = sizeof uni;
                    be[1].binding = 1; be[1].textureView = dv->textures[c.key.texture]->view;
                    be[2].binding = 2;
                    be[2].sampler = dv->textures[c.key.texture]->sampler
                                        ? dv->textures[c.key.texture]->sampler : dv->sampler;
                    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                    bgd.layout = dv->meshBgl; bgd.entryCount = 3; bgd.entries = be;
                    bgroup = wgpuDeviceCreateBindGroup(dv->device, &bgd);
                    bg_cache.push_back({ bkey, bgroup });
                }
                /* 裁剪矩形：`clip_w/h > 0` 时用网格自带的（ImGui 的 scissor），否则用整个视图。
                 * ImGui 的 clip 与恒等视图顶点同属全目标空间，不能再与游戏 viewport 求交。 */
                int sx = screen_space ? 0 : view_x0;
                int sy = screen_space ? 0 : view_y0;
                int sw = screen_space ? TW : view_sw;
                int sh = screen_space ? TH : view_sh;
                if (sw <= 0 || sh <= 0) continue;
                if (m.clip_w > 0.0F && m.clip_h > 0.0F) {
                    const int cx = (int)(m.clip_x + 0.5F), cy = (int)(m.clip_y + 0.5F);
                    const int cw = (int)(m.clip_w + 0.5F), ch = (int)(m.clip_h + 0.5F);
                    const int x0 = std::max(sx, cx), y0 = std::max(sy, cy);
                    const int x1 = std::min(sx + sw, cx + cw), y1 = std::min(sy + sh, cy + ch);
                    sx = x0; sy = y0; sw = std::max(0, x1 - x0); sh = std::max(0, y1 - y0);
                    if (sw <= 0 || sh <= 0) continue;
                }
                wgpuRenderPassEncoderSetScissorRect(pass, (uint32_t)sx, (uint32_t)sy, (uint32_t)sw, (uint32_t)sh);
                wgpuRenderPassEncoderSetPipeline(pass, pipe);
                wgpuRenderPassEncoderSetBindGroup(pass, 0, bgroup, 0, nullptr);
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, mvbuf, 0, (uint64_t)mverts.size() * sizeof(MeshVertex));
                wgpuRenderPassEncoderSetIndexBuffer(pass, mibuf, WGPUIndexFormat_Uint32, 0,
                                                    (uint64_t)midx.size() * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(pass, m.index_count, 1, ibase[c.mesh],
                                                 (int32_t)(vbase[c.mesh] + m.base_vertex), 0);
                continue;
            }
            /* ---- 图元批次（实例化矩形/圆） ---- */
            if (!ibuf) continue;
            const bool textured = c.key.texture >= 0;
            /* 该批次的管线不可用（对应内建 shader 被剔除 / 解压失败）→ 跳过该批次。
             * 只提示一次，避免逐帧刷屏；不崩、不静默（初始化时已打印原因）。 */
            if (!(textured ? dv->texPipeline : dv->solidPipeline)) {
                static bool warned_solid = false, warned_tex = false;
                bool& warned = textured ? warned_tex : warned_solid;
                if (!warned) {
                    warned = true;
                    std::print(stderr, "gfx: 跳过批次（内建 shader '{}' 未编入；见 MAQUE_SHADER_* 开关）\n",
                               textured ? "textured" : "solid");
                }
                continue;
            }
            const uint64_t bkey = textured
                ? ((uint64_t{ 1 } << 32) | ((uint64_t)(uint32_t)c.key.texture << 1) | (c.key.nearest ? 1ull : 0ull))
                : 0ull;
            WGPUBindGroup bgroup = find_bg(bkey);
            if (!bgroup) {
                WGPUBindGroupEntry be[5] = {};
                be[0].binding = 0; be[0].buffer = ubuf; be[0].size = sizeof uni;
                be[1].binding = 1; be[1].buffer = ibuf;
                be[1].size = (uint64_t)insts.size() * sizeof(GpuInst);
                be[4].binding = 4; be[4].buffer = maskbuf;
                be[4].size = (uint64_t)mask_n * sizeof(mq_renderer_mask);
                WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                if (textured) {
                    be[2].binding = 2; be[2].textureView = dv->textures[c.key.texture]->view;
                    be[3].binding = 3;
                    be[3].sampler = c.key.nearest && dv->samplerNearest ? dv->samplerNearest : dv->sampler;
                    bgd.layout = dv->texBgl; bgd.entryCount = 5; bgd.entries = be;
                } else {
                    be[2].binding = 2; be[2].buffer = maskbuf;
                    be[2].size = (uint64_t)mask_n * sizeof(mq_renderer_mask);
                    bgd.layout = dv->solidBgl; bgd.entryCount = 3; bgd.entries = be;
                }
                bgroup = wgpuDeviceCreateBindGroup(dv->device, &bgd);
                bg_cache.push_back({ bkey, bgroup });
            }
            if (view_sw <= 0 || view_sh <= 0) continue;
            int dsx = view_x0, dsy = view_y0, dsw = view_sw, dsh = view_sh;
            if (!scissor_for_item_clip(c.key.clip, v, TW, TH, view_x0, view_y0, view_sw, view_sh,
                                       dsx, dsy, dsw, dsh)) continue;
            wgpuRenderPassEncoderSetScissorRect(pass, (uint32_t)dsx, (uint32_t)dsy,
                                                (uint32_t)dsw, (uint32_t)dsh);
            wgpuRenderPassEncoderSetPipeline(pass, textured ? dv->texPipeline : dv->solidPipeline);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, bgroup, 0, nullptr);
            wgpuRenderPassEncoderDraw(pass, 6, c.count, 0, c.first);
        }
        wgpuRenderPassEncoderEnd(pass); wgpuRenderPassEncoderRelease(pass);
        for (const BgEntry& e : bg_cache)
            if (e.bg) wgpuBindGroupRelease(e.bg);
        if (screen_ubuf) wgpuBufferRelease(screen_ubuf);
        wgpuBufferRelease(ubuf);
    }

    prof_mark(PROF_UI_ENCODE);
    /* 离屏路径：编码回读拷贝（必须在 finish 之前）；直呈路径跳过（present 由 ABI 的 present 完成）。 */
    const uint32_t bytes_per_row = TW * 4;
    const uint32_t padded = (bytes_per_row + 255u) & ~255u;
    WGPUBuffer rbuf = nullptr;
    WGPUBufferDescriptor rbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    if (!target) {
        rbd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
        rbd.size = (uint64_t)padded * TH;
        rbuf = wgpuDeviceCreateBuffer(dv->device, &rbd);
        WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT; src.texture = tex; src.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT; dst.buffer = rbuf; dst.layout.bytesPerRow = padded; dst.layout.rowsPerImage = TH;
        WGPUExtent3D extent = WGPUExtent3D{ (uint32_t)TW, (uint32_t)TH, 1 };
        wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &extent);
    }
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cmd);
    prof_mark(PROF_UI_SUBMIT);
    wgpuCommandBufferRelease(cmd); wgpuCommandEncoderRelease(enc);

    int32_t rc = 0;
    if (!target) {
        WGPUMapAsyncStatus st = (WGPUMapAsyncStatus)0;
        WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        mci.mode = WGPUCallbackMode_AllowProcessEvents; mci.callback = map_cb; mci.userdata1 = &st;
        wgpuBufferMapAsync(rbuf, WGPUMapMode_Read, 0, rbd.size, mci);
        poll(dv->instance, [&]{ return (uint32_t)st != 0; });
        if (st == WGPUMapAsyncStatus_Success) {
            const uint8_t* mapped = (const uint8_t*)wgpuBufferGetConstMappedRange(rbuf, 0, rbd.size);
            for (int y = 0; y < TH; ++y)
                std::memcpy(out + (size_t)y * TW * 4, mapped + (size_t)y * padded, bytes_per_row);
            wgpuBufferUnmap(rbuf);
        }
        wgpuBufferRelease(rbuf);
        rc = st == WGPUMapAsyncStatus_Success ? 0 : 3;
    }
    if (mibuf) wgpuBufferRelease(mibuf);
    if (mvbuf) wgpuBufferRelease(mvbuf);
    if (maskbuf) wgpuBufferRelease(maskbuf);
    if (ibuf) wgpuBufferRelease(ibuf);
    wgpuTextureViewRelease(view);
    if (!target) wgpuTextureRelease(tex);   /* 外部 target（swapchain 纹理）归调用方所有 */
    prof_mark(PROF_UI_RELEASE);
    return rc;
}

/* 兼容入口：只有图元（render_views 语义不变）。 */
int32_t r_render_views(void* self, int32_t TW, int32_t TH,
                              const mq_renderer_view* views, uint32_t nviews,
                              const mq_renderer_item* items, uint32_t count,
                              const float* bg, uint8_t* out, uint32_t out_size) {
    return render_impl(self, TW, TH, views, nviews, items, count, nullptr, 0, nullptr, 0, bg, out, out_size);
}

/* 图元 + 网格一次成帧（骨骼动画等任意三角网格走这里）。 */
int32_t r_render_mesh_views(void* self, int32_t TW, int32_t TH,
                                   const mq_renderer_view* views, uint32_t nviews,
                                   const mq_renderer_item* items, uint32_t count,
                                   const mq_renderer_mesh* meshes, uint32_t mesh_count,
                                   const float* bg, uint8_t* out, uint32_t out_size) {
    return render_impl(self, TW, TH, views, nviews, items, count, meshes, mesh_count, nullptr, 0, bg, out, out_size);
}

/* v4：图元 + 网格 + 程序化 alpha mask。 */
int32_t r_render_ui_views(void* self, int32_t TW, int32_t TH,
                                 const mq_renderer_view* views, uint32_t nviews,
                                 const mq_renderer_item* items, uint32_t count,
                                 const mq_renderer_mesh* meshes, uint32_t mesh_count,
                                 const mq_renderer_mask* masks, uint32_t mask_count,
                                 const float* bg, uint8_t* out, uint32_t out_size) {
    return render_impl(self, TW, TH, views, nviews, items, count, meshes, mesh_count,
                       masks, mask_count, bg, out, out_size);
}


/* 2D/UI 覆盖层（图元 + 网格）画进 target。clear_first：先用 bg 清屏（没有 3D 层时）。
 * shader 精灵先各自渲染到离屏纹理，再以「带纹理矩形」追加进图元表 —— 与普通 2D 图元同一次
 * 排序/pass 绘制（图层顺序、旋转、画布缩放全部走既有通路）。 */
int32_t render_2d_layer(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                               const mq_renderer_frame3d* f, bool clear_first) {
    float bg[4];
    std::memcpy(bg, f->bg, sizeof bg);
    const bool has_sprites = f->shader_sprites && f->shader_sprite_count > 0;
    const bool has_graph_sprites = f->graph_sprites && f->graph_sprite_count > 0;
    if (has_sprites || has_graph_sprites) {
        std::vector<mq_renderer_item> items;
        if (f->items && f->item_count > 0) items.assign(f->items, f->items + f->item_count);
        append_shader_sprite_items(dv, f, items);
        append_shader_graph_sprite_items(dv, f, items);
        return render_impl(dv, f->width, f->height, f->views2d, f->view2d_count,
                           items.data(), (uint32_t)items.size(), f->meshes, f->mesh_count,
                           f->masks, f->mask_count, bg, nullptr, 0, target, format, clear_first);
    }
    return render_impl(dv, f->width, f->height, f->views2d, f->view2d_count,
                       f->items, f->item_count, f->meshes, f->mesh_count,
                       f->masks, f->mask_count, bg, nullptr, 0, target, format, clear_first);
}

/* 上次 2D 提交的真实批次总数（合批/图集后与图元数解耦；runtime 的 draw 统计用）。 */
uint32_t r_last_2d_batches(void* self) {
    auto* dv = (Device*)self;
    return dv ? dv->last2dBatches : 0;
}

}  // namespace maque::gfx
