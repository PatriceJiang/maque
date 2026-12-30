/* maque::gfx 纹理、CubeMap、RenderTexture、3D 网格与动态 UI 图集资源管理 */
#include "gfx_internal.h"

namespace maque::gfx {

/* ============================================================================
 * UI 动态合图（ui_atlas.h）：把"UI 图片"贴图并进一张**预分配**的 1024² 纹理，
 * 让不同小图共享一次 drawcall。与**字体图集**完全分开（字体走 create_texture，
 * 不进这里；README/docs/13 的「两个图集」）。
 * ========================================================================== */

/* MAQUE_UI_ATLAS=0|off 关闭；MAQUE_UI_ATLAS_SIZE=N 覆盖图集边长（默认 1024）。 */
void ui_atlas_configure(Device* dv) {
    const int32_t size = (dv->cfg.ui_atlas_size >= 64 && dv->cfg.ui_atlas_size <= 4096)
                             ? dv->cfg.ui_atlas_size : 1024;
    dv->uiAtlas.configure(size, dv->cfg.ui_atlas);
}

/* 懒创建图集纹理（预分配的固定尺寸；只在真的有 UI 图片时才占显存）。 */
static int32_t ensure_ui_atlas(Device* dv) {
    if (dv->uiAtlasTex >= 0) return dv->uiAtlasTex;
    const int32_t n = dv->uiAtlas.size();
    auto* t = new Texture();
    t->width = t->height = n;
    t->mips = 1;
    t->format = WGPUTextureFormat_RGBA8Unorm;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)n, (uint32_t)n, 1 };
    td.format = t->format;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    t->tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!t->tex) { delete t; return -1; }
    t->view = wgpuTextureCreateView(t->tex, nullptr);
    t->gpu_bytes = (uint64_t)n * (uint64_t)n * 4u;
    dv->texture_bytes += t->gpu_bytes;
    dv->textures.push_back(t);
    dv->uiAtlasTex = (int32_t)dv->textures.size() - 1;
    return dv->uiAtlasTex;
}

static void queue_atlas_copy(Device* dv, WGPUTexture src,
                             int32_t sx, int32_t sy, int32_t dx, int32_t dy, int32_t w, int32_t h) {
    if (!src || w <= 0 || h <= 0) return;
    dv->uiAtlasPending.push_back(Device::AtlasCopy{ src, sx, sy, dx, dy, w, h });
}

/* 源贴图 → 图集区域（首次使用时打包并安排 GPU 拷贝；失败 → nullptr，调用方退回原贴图）。
 * 只接受 UI 图片（create_texture2 2D / RGBA8 / 单 mip / 非 RT），大图不进图集。 */
const AtlasRegion* ui_atlas_region(Device* dv, int32_t id) {
    if (!dv->uiAtlas.enabled() || id < 0 || id >= (int)dv->textures.size()) return nullptr;
    auto it = dv->uiAtlasEntries.find(id);
    if (it != dv->uiAtlasEntries.end()) return &it->second;
    Texture* t = dv->textures[(size_t)id];
    if (!t || !t->ui_atlas_src || t->cube || t->render_target || t->mips != 1) return nullptr;
    if (t->format != WGPUTextureFormat_RGBA8Unorm) return nullptr;
    const int32_t n = dv->uiAtlas.size();
    if (t->width <= 0 || t->height <= 0) return nullptr;
    /* 大图（背景/整屏底图）不进图集：它们本来就不与别的图共享状态，还会把空间吃光。
     * 小图（图标/瓦片/角色/爆炸帧）才是合批收益来源。 */
    if (t->width > n / 4 || t->height > n / 4) return nullptr;
    if ((int64_t)t->width * t->height > (int64_t)(n / 4) * (n / 4)) return nullptr;
    const AtlasRegion r = dv->uiAtlas.pack(t->width, t->height);
    if (!r.valid()) return nullptr;
    if (ensure_ui_atlas(dv) < 0) { dv->uiAtlas.release(r); return nullptr; }
    const int32_t w = t->width, h = t->height;
    /* 内容 1:1；四周外扩 1px 复制边像素（线性采样在边缘与 clamp-to-edge 等价，不会混到邻图）。 */
    queue_atlas_copy(dv, t->tex, 0, 0, r.x, r.y, w, h);
    queue_atlas_copy(dv, t->tex, 0, 0, r.x - 1, r.y, 1, h);              /* 左 */
    queue_atlas_copy(dv, t->tex, w - 1, 0, r.x + w, r.y, 1, h);          /* 右 */
    queue_atlas_copy(dv, t->tex, 0, 0, r.x, r.y - 1, w, 1);              /* 上 */
    queue_atlas_copy(dv, t->tex, 0, h - 1, r.x, r.y + h, w, 1);          /* 下 */
    queue_atlas_copy(dv, t->tex, 0, 0, r.x - 1, r.y - 1, 1, 1);          /* 四角 */
    queue_atlas_copy(dv, t->tex, w - 1, 0, r.x + w, r.y - 1, 1, 1);
    queue_atlas_copy(dv, t->tex, 0, h - 1, r.x - 1, r.y + h, 1, 1);
    queue_atlas_copy(dv, t->tex, w - 1, h - 1, r.x + w, r.y + h, 1, 1);
    return &dv->uiAtlasEntries.emplace(id, r).first->second;
}

/* 贴图销毁 → 归还图集空间（字体图集/无 mip 贴图的重建会走这里，避免碎片无界增长）。 */
void ui_atlas_forget(Device* dv, int32_t id) {
    auto it = dv->uiAtlasEntries.find(id);
    if (it == dv->uiAtlasEntries.end()) return;
    dv->uiAtlas.release(it->second);
    dv->uiAtlasEntries.erase(it);
}

/* 新打包的拷贝必须在渲染命令缓冲**之前**提交：同一缓冲里既写图集又采样它 = usage 冲突。 */
void flush_ui_atlas_copies(Device* dv) {
    if (dv->uiAtlasPending.empty()) return;
    if (dv->uiAtlasTex < 0) { dv->uiAtlasPending.clear(); return; }
    WGPUTexture atlas = dv->textures[(size_t)dv->uiAtlasTex]->tex;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    for (const Device::AtlasCopy& c : dv->uiAtlasPending) {
        WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        src.texture = c.src;
        src.origin = WGPUOrigin3D{ (uint32_t)c.sx, (uint32_t)c.sy, 0 };
        src.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = atlas;
        dst.origin = WGPUOrigin3D{ (uint32_t)c.dx, (uint32_t)c.dy, 0 };
        dst.aspect = WGPUTextureAspect_All;
        WGPUExtent3D ext = WGPUExtent3D{ (uint32_t)c.w, (uint32_t)c.h, 1 };
        wgpuCommandEncoderCopyTextureToTexture(enc, &src, &dst, &ext);
    }
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    dv->uiAtlasPending.clear();
}

/* 只估算显式上传资源的实际数据量；驱动 padding / 对齐与临时目标不在此接口范围内。 */
uint64_t mip_texture_bytes(uint32_t w, uint32_t h, int32_t mips, uint32_t layers, uint32_t bpp) {
    uint64_t bytes = 0;
    for (int32_t lvl = 0; lvl < mips; ++lvl) {
        bytes += (uint64_t)w * h * layers * bpp;
        w = std::max(1u, w >> 1);
        h = std::max(1u, h >> 1);
    }
    return bytes;
}

int32_t r_create_texture(void* self, const uint8_t* rgba, int32_t w, int32_t h) {
    auto* dv = (Device*)self;
    if (!dv || w <= 0 || h <= 0 || !rgba) return -1;
    auto* t = new Texture();
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.mipLevelCount = 1; td.sampleCount = 1;
    t->tex = wgpuDeviceCreateTexture(dv->device, &td);
    t->view = wgpuTextureCreateView(t->tex, nullptr);
    t->width = w; t->height = h;
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = t->tex; dst.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = (uint32_t)w * 4; layout.rowsPerImage = (uint32_t)h;
    WGPUExtent3D sz = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    wgpuQueueWriteTexture(dv->queue, &dst, rgba, (size_t)w * h * 4, &layout, &sz);
    t->gpu_bytes = mip_texture_bytes((uint32_t)w, (uint32_t)h, 1, 1, 4);
    dv->texture_bytes += t->gpu_bytes;
    dv->textures.push_back(t);
    return (int32_t)dv->textures.size() - 1;
}
void r_destroy_texture(void* self, int32_t id) {
    auto* dv = (Device*)self;
    if (!dv || id < 0 || id >= (int)dv->textures.size()) return;
    ui_atlas_forget(dv, id);                 /* 归还 UI 图集空间（句柄销毁后不会再被引用） */
    Texture* t = dv->textures[(size_t)id];
    if (t) {
        dv->texture_bytes -= t->gpu_bytes;
        /* per-texture sampler（create_texture2 每张贴图一个）也必须释放，否则 destroy 一次漏一个 GPU 对象。 */
        if (t->sampler) wgpuSamplerRelease(t->sampler);
        if (t->view) wgpuTextureViewRelease(t->view);
        if (t->tex) wgpuTextureRelease(t->tex);
        delete t;
    }
    dv->textures[(size_t)id] = nullptr;      /* 槽位保留（id 稳定，避免悬空引用） */
}

int32_t r_has_texture(void* self, int32_t id) {
    auto* dv = (Device*)self;
    if (!dv || id < 0 || id >= (int)dv->textures.size()) return 0;
    return dv->textures[(size_t)id] != nullptr ? 1 : 0;   /* 已 destroy 的槽位 → 0（调用方据此丢弃悬空句柄） */
}

/* ============================================================================
 * 3D / PBR 资源层（plans/18-pbr-3d.md §2.2/§4）
 *   M0（本次）：纹理 v2（sRGB/mip/wrap/filter）、网格上传、caps —— 只加资源，不改 2D 路径。
 *   M1+：attach_window（wgpu surface 直呈）、3D pass、PBR 管线。
 * 未实现的方法**明确返回非 0**（不静默降级），调用方（runtime）在帧边界按返回值回退。
 * ========================================================================== */
static WGPUTextureFormat format_from_code(int32_t code) {
    switch (code) {
    case 1: return WGPUTextureFormat_RGBA8UnormSrgb;
    case 2: return WGPUTextureFormat_RGBA16Float;
    default: return WGPUTextureFormat_RGBA8Unorm;
    }
}
static int32_t format_code(WGPUTextureFormat f) {
    switch (f) {
    case WGPUTextureFormat_BGRA8Unorm: return 1;
    case WGPUTextureFormat_RGBA8UnormSrgb: return 2;
    case WGPUTextureFormat_BGRA8UnormSrgb: return 3;
    case WGPUTextureFormat_RGBA16Float: return 4;
    default: return 0;
    }
}
static WGPUAddressMode wrap_from_code(int32_t c) {
    switch (c) {
    case 1: return WGPUAddressMode_ClampToEdge;
    case 2: return WGPUAddressMode_MirrorRepeat;
    default: return WGPUAddressMode_Repeat;
    }
}

/* 适配器与目标能力：提取/资产 cook 据此选择（不做静默降级）。 */
int32_t r_caps(void* self, mq_renderer_caps* out) {
    auto* dv = (Device*)self;
    if (!dv || !out) return -1;
    std::memset(out, 0, sizeof *out);
    WGPULimits lim = WGPU_LIMITS_INIT;
    if (wgpuDeviceGetLimits(dv->device, &lim) == WGPUStatus_Success)
        out->max_texture_size = (int32_t)lim.maxTextureDimension2D;
    if (out->max_texture_size <= 0) out->max_texture_size = 2048;
    out->max_lights = 8;       /* 与 shader 的 lights: array<GpuLight,8> 一致（超出部分 runtime 侧应截断并告警） */
    out->max_samples = 1;
    if (!dv->msaa4Probed) {
        dv->msaa4Probed = true;
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment;
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{ 1, 1, 1 };
        td.format = WGPUTextureFormat_RGBA8Unorm;
        td.mipLevelCount = 1; td.sampleCount = 4;
        WGPUTexture probe = wgpuDeviceCreateTexture(dv->device, &td);
        dv->msaa4Supported = probe != nullptr;
        if (probe) wgpuTextureRelease(probe);
    }
    if (dv->msaa4Supported) out->max_samples = 4;   /* 4x MSAA（WebGPU 规范的 sampleCount=4） */
    out->target_format = dv->surface ? format_code(dv->surfaceFormat) : 0;
    out->depth_format = 0;     /* Depth32Float（M2） */
    out->direct_present = dv->surface ? 1 : 0;
    out->hdr = 0;              /* M3 用 RGBA16F 之前按设备特性探测 */
    /* GPU morph target 能力（plans/28 §3）：顶点着色器最多累加 8 个 target，与离线 importer
     * 的 MORPH_TARGET_LIMIT 一致；runtime 据此决定走 GPU 还是 CPU update_mesh 回退。 */
    out->morph_max_targets = 8;
    /* 诊断（MAQUE_RENDER3D_INFO=1）：每 stage 采样纹理/采样器上限是 PBR 贴图槽数量的硬约束
     *（group0 env 3 张 + group1 材质 15 张 = 18；加 specular 两槽 → 20）。 */
    if (dv->cfg.render3d_info_one) {
        std::print(stderr, "gfx: limits sampledTex/stage={} samplers/stage={} colorAttachmentBytes/sample={} max_samples={}\n",
                   lim.maxSampledTexturesPerShaderStage, lim.maxSamplersPerShaderStage,
                   lim.maxColorAttachmentBytesPerSample, out->max_samples);
    }
    return 0;
}

/* 纹理 v2：RGBA8 / RGBA8_SRGB + mip 链 + per-texture sampler（PBR 用）。
 * data 里各 mip 紧排（mip0..mipN）；data 为空 = 只建资源（M3 里给 runtime 上传用）。 */
int32_t r_create_texture2(void* self, const mq_renderer_texture_desc* d, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (!dv || !d || !out_id) return -1;
    if (d->width <= 0 || d->height <= 0) return -2;
    if (d->kind != 0 && d->kind != 1) return -3;                  /* 0=2D（equirect 也走 2D）1=cube（第 26 轮） */
    if (d->pixel_format != 0 && d->pixel_format != 1 && d->pixel_format != 2) return -4;  /* RGBA8 / RGBA8_SRGB / RGBA16F */
    int32_t max_mips = 1;
    for (uint32_t s = (uint32_t)std::max(d->width, d->height); s > 1; s >>= 1) ++max_mips;
    int32_t mips = d->mip_levels <= 0 ? 1 : d->mip_levels;
    if (mips > max_mips) mips = max_mips;

    if (d->kind == 1) {
        /* 立方体环境贴图（第 26 轮）：2D 纹理 6 层 + Cube view；data 布局 = mip0 的 6 面 → mip1 的 6 面 …
         * 面序由 runtime 决定（0=+X 1=-X 2=+Y 3=-Y 4=+Z 5=-Z）。采样一律 clamp（方向采样跨面由硬件处理）。 */
        if (d->width != d->height) return -6;
        auto* tc = new Texture();
        tc->cube = true;
        tc->width = d->width; tc->height = d->height;
        tc->format = format_from_code(d->pixel_format);
        WGPUTextureDescriptor ctd = WGPU_TEXTURE_DESCRIPTOR_INIT;
        ctd.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
        ctd.dimension = WGPUTextureDimension_2D;
        ctd.size = WGPUExtent3D{ (uint32_t)d->width, (uint32_t)d->height, 6 };
        ctd.format = tc->format;
        ctd.mipLevelCount = (uint32_t)mips;
        ctd.sampleCount = 1;
        tc->tex = wgpuDeviceCreateTexture(dv->device, &ctd);
        if (!tc->tex) { delete tc; return -5; }
        WGPUTextureViewDescriptor cvd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        cvd.format = tc->format;
        cvd.dimension = WGPUTextureViewDimension_Cube;
        cvd.baseMipLevel = 0; cvd.mipLevelCount = (uint32_t)mips;
        cvd.baseArrayLayer = 0; cvd.arrayLayerCount = 6;
        cvd.aspect = WGPUTextureAspect_All;
        tc->view = wgpuTextureCreateView(tc->tex, &cvd);
        WGPUSamplerDescriptor csd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        csd.addressModeU = WGPUAddressMode_ClampToEdge;
        csd.addressModeV = WGPUAddressMode_ClampToEdge;
        csd.addressModeW = WGPUAddressMode_ClampToEdge;
        csd.magFilter = WGPUFilterMode_Linear;
        csd.minFilter = WGPUFilterMode_Linear;
        csd.mipmapFilter = WGPUMipmapFilterMode_Linear;
        csd.maxAnisotropy = 1;
        tc->sampler = wgpuDeviceCreateSampler(dv->device, &csd);
        if (d->data && d->data_size) {
            const uint8_t* p = d->data;
            size_t remain = (size_t)d->data_size;
            uint32_t w = (uint32_t)d->width, h = (uint32_t)d->height;
            for (int32_t lvl = 0; lvl < mips; ++lvl) {
                const uint32_t bpp = (tc->format == WGPUTextureFormat_RGBA16Float) ? 8u : 4u;
                const size_t face_bytes = (size_t)w * h * bpp;
                for (uint32_t face = 0; face < 6; ++face) {
                    if (remain < face_bytes) break;
                    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                    dst.texture = tc->tex;
                    dst.mipLevel = (uint32_t)lvl;
                    dst.origin = WGPUOrigin3D{ 0, 0, face };
                    dst.aspect = WGPUTextureAspect_All;
                    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
                    layout.bytesPerRow = w * bpp;
                    layout.rowsPerImage = h;
                    WGPUExtent3D sz = WGPUExtent3D{ w, h, 1 };
                    wgpuQueueWriteTexture(dv->queue, &dst, p, face_bytes, &layout, &sz);
                    p += face_bytes;
                    remain -= face_bytes;
                }
                w = std::max(1u, w >> 1);
                h = std::max(1u, h >> 1);
            }
        }
        tc->gpu_bytes = mip_texture_bytes((uint32_t)d->width, (uint32_t)d->height, mips, 6,
                                          tc->format == WGPUTextureFormat_RGBA16Float ? 8u : 4u);
        dv->texture_bytes += tc->gpu_bytes;
        dv->textures.push_back(tc);
        *out_id = (int32_t)dv->textures.size() - 1;
        return 0;
    }

    auto* t = new Texture();
    t->width = d->width; t->height = d->height;
    t->format = format_from_code(d->pixel_format);
    t->mips = mips;
    /* UI/2D 动态合图准入：只有 2D / RGBA8（线性）/ 单 mip / **clamp** 的贴图能进
     * （UV 重映射以 clamped UV 为前提）。字体图集走旧的 create_texture（永不置位）→ 两个图集天然分开。 */
    t->ui_atlas_src = (d->kind == 0 && t->format == WGPUTextureFormat_RGBA8Unorm && mips == 1 &&
                       (wrap_from_code(d->wrap_u) == WGPUAddressMode_ClampToEdge) &&
                       (wrap_from_code(d->wrap_v) == WGPUAddressMode_ClampToEdge));
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)d->width, (uint32_t)d->height, 1 };
    td.format = t->format;
    td.mipLevelCount = (uint32_t)mips;
    td.sampleCount = 1;
    t->tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!t->tex) { delete t; return -5; }
    t->view = wgpuTextureCreateView(t->tex, nullptr);

    const bool nearest = d->filter == 0;
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.addressModeU = wrap_from_code(d->wrap_u);
    sd.addressModeV = wrap_from_code(d->wrap_v);
    sd.addressModeW = sd.addressModeU;
    sd.magFilter = nearest ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    sd.minFilter = sd.magFilter;
    sd.mipmapFilter = nearest ? WGPUMipmapFilterMode_Nearest : WGPUMipmapFilterMode_Linear;
    /* 各向异性 4：PBR 地面/车漆等斜视纹理靠它保锐度。WebGPU 采样器校验要求
     * maxAnisotropy>1 时三个 filter 都是 linear —— nearest（像素画/数据图）保持 1。
     * 实际生效取决于该贴图绑定到材质 bind group 时用的是这个 per-texture sampler（见 material_sampler）。 */
    sd.maxAnisotropy = nearest ? 1 : 4;
    t->sampler = wgpuDeviceCreateSampler(dv->device, &sd);

    if (d->data && d->data_size) {
        const uint8_t* p = d->data;
        size_t remain = (size_t)d->data_size;
        uint32_t w = (uint32_t)d->width, h = (uint32_t)d->height;
        for (int32_t lvl = 0; lvl < mips; ++lvl) {
            const uint32_t bpp = (t->format == WGPUTextureFormat_RGBA16Float) ? 8u : 4u;
            const size_t bytes = (size_t)w * h * bpp;
            if (remain < bytes) break;                    /* 数据不足：后续 mip 留空（不越界） */
            WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            dst.texture = t->tex;
            dst.mipLevel = (uint32_t)lvl;
            dst.aspect = WGPUTextureAspect_All;
            WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
            layout.bytesPerRow = w * bpp;
            layout.rowsPerImage = h;
            WGPUExtent3D sz = WGPUExtent3D{ w, h, 1 };
            wgpuQueueWriteTexture(dv->queue, &dst, p, bytes, &layout, &sz);
            p += bytes;
            remain -= bytes;
            w = std::max(1u, w >> 1);
            h = std::max(1u, h >> 1);
        }
    }
    t->gpu_bytes = mip_texture_bytes((uint32_t)d->width, (uint32_t)d->height, mips, 1,
                                     t->format == WGPUTextureFormat_RGBA16Float ? 8u : 4u);
    dv->texture_bytes += t->gpu_bytes;
    dv->textures.push_back(t);
    *out_id = (int32_t)dv->textures.size() - 1;
    return 0;
}

/* RenderTexture：公共纹理句柄同时作为颜色附件和后续 pass 的 sampled texture。
 * 物理纹理始终单采样；frame.msaa_samples=4 时 render_3d_only 使用临时 MSAA 附件 resolve 到这里。 */
static bool valid_render_texture_desc(const mq_renderer_render_texture_desc* d) {
    return d && d->struct_size >= sizeof(mq_renderer_render_texture_desc) &&
           d->width > 0 && d->height > 0 && d->pixel_format == 0;
}

void release_texture_resources(Texture* t) {
    if (!t) return;
    if (t->sampler) { wgpuSamplerRelease(t->sampler); t->sampler = nullptr; }
    if (t->view) { wgpuTextureViewRelease(t->view); t->view = nullptr; }
    if (t->tex) { wgpuTextureRelease(t->tex); t->tex = nullptr; }
}

static bool build_render_texture(Device* dv, const mq_renderer_render_texture_desc* d, Texture& out) {
    if (!dv || !valid_render_texture_desc(d)) return false;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding |
               WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)d->width, (uint32_t)d->height, 1 };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    out.tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!out.tex) return false;
    out.view = wgpuTextureCreateView(out.tex, nullptr);
    if (!out.view) { release_texture_resources(&out); return false; }
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.addressModeU = wrap_from_code(d->wrap_u);
    sd.addressModeV = wrap_from_code(d->wrap_v);
    sd.addressModeW = WGPUAddressMode_ClampToEdge;
    const bool nearest = d->filter == 0;
    sd.magFilter = nearest ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    sd.minFilter = sd.magFilter;
    sd.mipmapFilter = nearest ? WGPUMipmapFilterMode_Nearest : WGPUMipmapFilterMode_Linear;
    sd.maxAnisotropy = 1;
    out.sampler = wgpuDeviceCreateSampler(dv->device, &sd);
    if (!out.sampler) { release_texture_resources(&out); return false; }
    out.format = WGPUTextureFormat_RGBA8Unorm;
    out.width = d->width;
    out.height = d->height;
    out.render_target = true;
    out.gpu_bytes = (uint64_t)d->width * (uint64_t)d->height * 4u;

    /* 首次被另一目标采样前必须有确定内容，不能依赖未初始化 GPU 内存。 */
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = out.view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = WGPUColor{ d->clear_color[0], d->clear_color[1], d->clear_color[2], d->clear_color[3] };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    return true;
}

int32_t r_create_render_texture(void* self, const mq_renderer_render_texture_desc* d, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (out_id) *out_id = -1;
    if (!dv || !out_id || !valid_render_texture_desc(d)) return -1;
    auto* t = new Texture();
    if (!build_render_texture(dv, d, *t)) { delete t; return -2; }
    dv->texture_bytes += t->gpu_bytes;
    dv->textures.push_back(t);
    *out_id = (int32_t)dv->textures.size() - 1;
    return 0;
}

int32_t r_configure_render_texture(void* self, int32_t id,
                                          const mq_renderer_render_texture_desc* d) {
    auto* dv = (Device*)self;
    if (!dv || !valid_render_texture_desc(d) || id < 0 || id >= (int32_t)dv->textures.size()) return -1;
    Texture* current = dv->textures[(size_t)id];
    if (!current || !current->render_target) return -2;
    Texture next;
    if (!build_render_texture(dv, d, next)) return -3;   /* 失败保留旧目标和句柄内容 */
    dv->texture_bytes -= current->gpu_bytes;
    const uint32_t next_ver = current->version + 1u;
    release_texture_resources(current);
    *current = next;
    current->version = next_ver;
    dv->texture_bytes += current->gpu_bytes;
    return 0;
}

/* 3D 网格上传（GPU 常驻）：layout 0 = pos3/normal3/tangent4/uv2（stride 48B）；
 * layout 1 = pos3/normal3/color4/uv0 2/uv1 2（stride 56B，plans/20 COLOR_0+TEXCOORD_1）；
 * layout 2 = 48B + joints u16x4/weights f32x4（stride 72B，plans/22 蒙皮）；
 * layout 3 = 56B + joints u16x4/weights f32x4（stride 80B，plans/22 蒙皮+布局1）。 */
int32_t r_create_mesh(void* self, const mq_renderer_mesh_gpu* data, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (!dv || !data || !out_id) return -1;
    if (!data->vertices || data->vertex_bytes == 0) return -2;
    if (!data->indices || data->index_count == 0) return -3;
    if (data->vertex_layout < 0 || data->vertex_layout > 3) return -4;     /* 仅布局 0/1/2/3 */
    const uint32_t want_stride = (data->vertex_layout == 3) ? 80u
                              : (data->vertex_layout == 2) ? 72u
                              : (data->vertex_layout == 1) ? 56u : 48u;
    if (data->vertex_stride != want_stride) return -4;                     /* stride 必须与布局匹配 */

    /* submesh 表校验（尾部追加）：必须在分配任何 GPU buffer 之前返回，失败不留半分配资源。
     * 旧调用方零初始化 → submesh_count==0，忽略 submeshes 指针（即便非空也按整网格绘制）。
     * 约束：count<=kMaxSubmeshes；指针非空；每项 index_count>0 且 first/index_count 均为 3 的倍数、
     *       范围落在 [0, index_count] 内；按 first 升序且互不重叠（允许首尾相邻）。 */
    if (data->submesh_count > 0) {
        if (data->submesh_count > kMaxSubmeshes) return -8;
        if (!data->submeshes) return -9;
        uint64_t prev_end = 0;
        for (uint32_t si = 0; si < data->submesh_count; ++si) {
            const mq_renderer_submesh& sm = data->submeshes[si];
            if (sm.index_count == 0 || (sm.first_index % 3u) != 0 || (sm.index_count % 3u) != 0)
                return -10;
            if ((uint64_t)sm.first_index > data->index_count ||
                (uint64_t)sm.index_count > (uint64_t)data->index_count - sm.first_index)
                return -11;
            if (si > 0 && (uint64_t)sm.first_index < prev_end) return -12;   /* 乱序或重叠 */
            prev_end = (uint64_t)sm.first_index + sm.index_count;
        }
    }

    auto* m = new MeshGpu();
    if (data->submesh_count > 0)
        m->submeshes.assign(data->submeshes, data->submeshes + data->submesh_count);
    {
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
        bd.size = data->vertex_bytes;
        m->vbo = wgpuDeviceCreateBuffer(dv->device, &bd);
        if (!m->vbo) { delete m; return -5; }
        wgpuQueueWriteBuffer(dv->queue, m->vbo, 0, data->vertices, (size_t)data->vertex_bytes);
    }
    {
        const uint64_t bytes = (uint64_t)data->index_count * sizeof(uint32_t);
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst;
        bd.size = bytes;
        m->ibo = wgpuDeviceCreateBuffer(dv->device, &bd);
        if (!m->ibo) { wgpuBufferRelease(m->vbo); delete m; return -6; }
        wgpuQueueWriteBuffer(dv->queue, m->ibo, 0, data->indices, (size_t)bytes);
    }
    /* WebGPU 核心没有 polygon-mode=line：预展开三角形的 3 条边，wireframe 时用 LineList 绘制。 */
    {
        std::vector<uint32_t> wire;
        wire.reserve((size_t)(data->index_count / 3u) * 6u);
        for (uint32_t i = 0; i + 2 < data->index_count; i += 3) {
            const uint32_t a = data->indices[i], b = data->indices[i + 1], c = data->indices[i + 2];
            wire.insert(wire.end(), { a, b, b, c, c, a });
        }
        if (!wire.empty()) {
            WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
            bd.usage = WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst;
            bd.size = wire.size() * sizeof(uint32_t);
            m->wire_ibo = wgpuDeviceCreateBuffer(dv->device, &bd);
            if (!m->wire_ibo) {
                wgpuBufferRelease(m->ibo); wgpuBufferRelease(m->vbo); delete m; return -7;
            }
            wgpuQueueWriteBuffer(dv->queue, m->wire_ibo, 0, wire.data(), (size_t)bd.size);
            m->wire_index_count = (uint32_t)wire.size();
        }
    }
    m->index_count = data->index_count;
    m->vertex_layout = data->vertex_layout;
    m->vertex_stride = want_stride;
    m->vertex_bytes = data->vertex_bytes;
    m->gpu_bytes = data->vertex_bytes
                 + (uint64_t)(m->index_count + m->wire_index_count) * sizeof(uint32_t);
    /* GPU morph 增量（plans/28 §3.2）：target_count × vertex_count × 8 float（32B/目标/顶点）。
     * 校验失败（target 数越界 / 顶点数不符 / 无数据）→ 不建 buffer（morph_targets=0，画基础网格）
     * 并告警一次；CPU 回退路径与旧插件语义不变。 */
    if (data->morph.target_count > 0) {
        const uint32_t mt = data->morph.target_count;
        const bool ok = mt <= 8 && data->morph.deltas &&
                        data->morph.vertex_count > 0 &&
                        (uint64_t)data->morph.vertex_count * want_stride == data->vertex_bytes;
        if (!ok) {
            static bool warned_morph = false;
            if (!warned_morph) {
                warned_morph = true;
                std::print(stderr, "gfx: morph 增量校验失败（targets={} vertices={} stride={} bytes={}）→ 画基础网格\n",
                           (int)mt, (int)data->morph.vertex_count, (int)want_stride,
                           (long long)data->vertex_bytes);
            }
        } else {
            const uint64_t bytes = (uint64_t)mt * data->morph.vertex_count * 8u * sizeof(float);
            WGPUBufferDescriptor mbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            mbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
            mbd.size = bytes;
            m->morph = wgpuDeviceCreateBuffer(dv->device, &mbd);
            if (m->morph) {
                wgpuQueueWriteBuffer(dv->queue, m->morph, 0, data->morph.deltas, (size_t)bytes);
                m->morph_targets = mt;
                m->morph_vertices = data->morph.vertex_count;
                m->morph_normals = (data->morph.flags & 1) != 0;
                m->morph_bytes = bytes;
                m->gpu_bytes += bytes;
            } else {
                static bool warned_morph_buf = false;
                if (!warned_morph_buf) {
                    warned_morph_buf = true;
                    std::print(stderr, "gfx: morph 增量 storage buffer 创建失败 → 画基础网格\n");
                }
            }
        }
    }
    std::memcpy(m->bounds_min, data->bounds_min, sizeof m->bounds_min);
    std::memcpy(m->bounds_max, data->bounds_max, sizeof m->bounds_max);
    dv->buffer_bytes += m->gpu_bytes;
    dv->meshes.push_back(m);
    *out_id = (int32_t)dv->meshes.size() - 1;
    return 0;
}
void r_destroy_mesh(void* self, int32_t id) {
    auto* dv = (Device*)self;
    if (!dv || id < 0 || id >= (int)dv->meshes.size()) return;
    MeshGpu* m = dv->meshes[(size_t)id];
    if (m) {
        dv->buffer_bytes -= m->gpu_bytes;
        if (m->vbo) wgpuBufferRelease(m->vbo);
        if (m->ibo) wgpuBufferRelease(m->ibo);
        if (m->wire_ibo) wgpuBufferRelease(m->wire_ibo);
        if (m->morph) wgpuBufferRelease(m->morph);
        delete m;
    }
    dv->meshes[(size_t)id] = nullptr;   /* 槽位保留（id 稳定） */
}

uint64_t r_resource_bytes(void* self) {
    const auto* dv = (const Device*)self;
    return dv ? (dv->texture_bytes + dv->buffer_bytes) : 0;
}

/* 按类拆分（docs/29 内存域 texture/gpu；旧 resource_bytes = 两者之和）。 */
int32_t r_resource_bytes2(void* self, mq_renderer_resource_usage* out) {
    const auto* dv = (const Device*)self;
    if (!dv || !out) return -1;
    std::memset(out, 0, sizeof *out);
    out->struct_size = (uint32_t)sizeof *out;
    out->texture_bytes = dv->texture_bytes;
    out->buffer_bytes = dv->buffer_bytes;
    out->other_bytes = 0;
    return 0;
}

/* CPU morph（plans/22 §5.4）：更新现有网格的顶点缓冲 —— 大小必须与创建时**逐字节一致**
 * （stride/layout 不变，只换顶点数据）；index/布局不重建，仅 wgpuQueueWriteBuffer。
 * 返回 0=成功；-1=参数非法；-2=句柄无效；-3=大小不匹配。 */
int32_t r_update_mesh(void* self, int32_t id, const void* vertices, uint64_t vertex_bytes) {
    auto* dv = (Device*)self;
    if (!dv || !vertices || vertex_bytes == 0) return -1;
    if (id < 0 || id >= (int)dv->meshes.size()) return -2;
    MeshGpu* m = dv->meshes[(size_t)id];
    if (!m || !m->vbo) return -2;
    if (vertex_bytes != m->vertex_bytes) return -3;
    wgpuQueueWriteBuffer(dv->queue, m->vbo, 0, vertices, (size_t)vertex_bytes);
    return 0;
}

}  // namespace maque::gfx
