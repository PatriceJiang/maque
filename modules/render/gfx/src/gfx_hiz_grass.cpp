/* maque::gfx GPU Hi-Z 深度金字塔与 GPU-Driven 3D 草地（Compute Culling + LOD0/1/2 + Indirect Draw）*/
#include "gfx_internal.h"

namespace maque::gfx {
namespace {

struct HizParamsGpu {
    uint32_t src_w, src_h, dst_w, dst_h;
};
static_assert(sizeof(HizParamsGpu) == 16);

struct GrassChunkGpu {
    float origin_x;
    float origin_z;
    float chunk_size;
    uint32_t grid_n;
};
static_assert(sizeof(GrassChunkGpu) == 16);

struct GrassBladeGpu {
    float pos_h[4];
    float extra[4];
};
static_assert(sizeof(GrassBladeGpu) == 32);

struct DrawIndexedIndirectGpu {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t first_index;
    int32_t  base_vertex;
    uint32_t first_instance;
};
static_assert(sizeof(DrawIndexedIndirectGpu) == 20);

/* 与 assets/builtin/shaders/grass_cull/00_cull.wgsl & grass/00_types.wgsl 逐字节对齐（496B = 124 floats） */
struct GrassParamsGpu {
    float planes[6][4];
    float prev_vp[16];
    float eye_time[4];
    float field_center[4];
    float blade_dim[4];
    float lod_dist[4];
    float terrain_seed[4];
    float hiz_info[4];
    float cull_flags[4];
    float base_color[4];
    float tip_color[4];
    float dry_color[4];
    float sss_color[4];
    float wind_info[4];
    float wind_extra[4];
    float interactors[8][4];
};
static_assert(sizeof(GrassParamsGpu) == 496, "GrassParamsGpu 必须为 496B 与 WGSL 对齐");

int32_t floor_pow2(int32_t v) {
    int32_t p = 1;
    while ((p << 1) <= v) p <<= 1;
    return p;
}

void release_hiz_target(Device* dv) {
    for (auto v : dv->hizMipViews) if (v) wgpuTextureViewRelease(v);
    dv->hizMipViews.clear();
    for (auto b : dv->hizParamBufs) if (b) wgpuBufferRelease(b);
    dv->hizParamBufs.clear();
    if (dv->hizFullView) { wgpuTextureViewRelease(dv->hizFullView); dv->hizFullView = nullptr; }
    if (dv->hizTex) { wgpuTextureRelease(dv->hizTex); dv->hizTex = nullptr; }
    dv->hizW = dv->hizH = dv->hizMips = 0;
    dv->hizValid = false;
}

void release_grass_slot(Device::GrassFieldSlot& s) {
    if (s.cullBg) { wgpuBindGroupRelease(s.cullBg); s.cullBg = nullptr; }
    for (int i = 0; i < 3; ++i) {
        if (s.renderBg[i]) { wgpuBindGroupRelease(s.renderBg[i]); s.renderBg[i] = nullptr; }
        if (s.lodBuf[i]) { wgpuBufferRelease(s.lodBuf[i]); s.lodBuf[i] = nullptr; }
    }
    if (s.indirectBuf) { wgpuBufferRelease(s.indirectBuf); s.indirectBuf = nullptr; }
    if (s.chunkBuf) { wgpuBufferRelease(s.chunkBuf); s.chunkBuf = nullptr; }
    if (s.paramsBuf) { wgpuBufferRelease(s.paramsBuf); s.paramsBuf = nullptr; }
    s.chunkCap = 0;
    s.bladeCap = 0;
    s.cullBgHiz = nullptr;
    s.ready = false;
}

/* 生成程序化草叶静态网格（每顶点 vec4f(side∈[-1,1], t∈[0,1], taper_width, curve_weight)）。
 * segments: LOD0=5（11 顶点 9 三角）, LOD1=3（7 顶点 5 三角）, LOD2=1（3 顶点 1 三角）。 */
bool build_grass_lod_mesh(Device* dv, int lod, int segments) {
    if (dv->grassVbo[lod] && dv->grassIbo[lod]) return true;
    std::vector<float> verts;
    std::vector<uint32_t> indices;
    verts.reserve((size_t)(segments * 2 + 1) * 4u);
    indices.reserve((size_t)(segments * 2 - 1) * 3u);
    for (int i = 0; i < segments; ++i) {
        const float t = (float)i / (float)segments;
        const float taper = std::pow(1.0F - t, 0.72F);
        verts.insert(verts.end(), { -1.0F, t, taper, t * t });
        verts.insert(verts.end(), {  1.0F, t, taper, t * t });
    }
    /* 草叶尖端单顶点 */
    verts.insert(verts.end(), { 0.0F, 1.0F, 0.0F, 1.0F });
    const uint32_t tip = (uint32_t)(segments * 2);
    for (int i = 0; i < segments - 1; ++i) {
        const uint32_t b0 = (uint32_t)(i * 2);
        const uint32_t b1 = b0 + 1;
        const uint32_t t0 = b0 + 2;
        const uint32_t t1 = b0 + 3;
        indices.insert(indices.end(), { b0, b1, t1, b0, t1, t0 });
    }
    const uint32_t last0 = (uint32_t)((segments - 1) * 2);
    indices.insert(indices.end(), { last0, last0 + 1, tip });

    WGPUBufferDescriptor vbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    vbd.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
    vbd.size = (uint64_t)verts.size() * sizeof(float);
    dv->grassVbo[lod] = wgpuDeviceCreateBuffer(dv->device, &vbd);
    if (!dv->grassVbo[lod]) return false;
    wgpuQueueWriteBuffer(dv->queue, dv->grassVbo[lod], 0, verts.data(), (size_t)vbd.size);

    WGPUBufferDescriptor ibd = WGPU_BUFFER_DESCRIPTOR_INIT;
    ibd.usage = WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst;
    ibd.size = (uint64_t)indices.size() * sizeof(uint32_t);
    dv->grassIbo[lod] = wgpuDeviceCreateBuffer(dv->device, &ibd);
    if (!dv->grassIbo[lod]) return false;
    wgpuQueueWriteBuffer(dv->queue, dv->grassIbo[lod], 0, indices.data(), (size_t)ibd.size);
    dv->grassIndexCount[lod] = (uint32_t)indices.size();
    return true;
}

bool ensure_hiz_dummy(Device* dv) {
    if (dv->hizDummyTex && dv->hizDummyView) return true;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ 1, 1, 1 };
    td.format = WGPUTextureFormat_R32Float;
    td.mipLevelCount = 1; td.sampleCount = 1;
    dv->hizDummyTex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!dv->hizDummyTex) return false;
    dv->hizDummyView = wgpuTextureCreateView(dv->hizDummyTex, nullptr);
    const float one = 1.0F;
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = dv->hizDummyTex; dst.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout ly = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    ly.bytesPerRow = 4; ly.rowsPerImage = 1;
    WGPUExtent3D sz = WGPUExtent3D{ 1, 1, 1 };
    wgpuQueueWriteTexture(dv->queue, &dst, &one, sizeof one, &ly, &sz);
    return dv->hizDummyView != nullptr;
}

bool ensure_hiz_pipelines(Device* dv) {
    if (dv->hizDepthPipe && dv->hizDownPipe) return true;
    if (!dv->hizShader) {
        const char* wgsl = mq_builtin_shader_text("hiz");
        if (!wgsl) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: 内建 shader 'hiz' 不可用 → 跳过 GPU Hi-Z 构建\n");
            }
            return false;
        }
        dv->hizShader = make_shader(dv->device, wgsl);
        if (!dv->hizShader) return false;
    }
    auto make_pipe = [&](uint32_t src_binding, WGPUTextureSampleType stype, bool multisampled,
                         const char* entry, WGPUBindGroupLayout& bgl, WGPUPipelineLayout& pl,
                         WGPUComputePipeline& pipe) -> bool {
        if (pipe) return true;
        WGPUBindGroupLayoutEntry e[3] = {};
        e[0].binding = 0; e[0].visibility = WGPUShaderStage_Compute;
        e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = sizeof(HizParamsGpu);
        e[1].binding = src_binding; e[1].visibility = WGPUShaderStage_Compute;
        e[1].texture.sampleType = stype;
        e[1].texture.viewDimension = WGPUTextureViewDimension_2D;
        e[1].texture.multisampled = multisampled;
        e[2].binding = 2; e[2].visibility = WGPUShaderStage_Compute;
        e[2].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
        e[2].storageTexture.format = WGPUTextureFormat_R32Float;
        e[2].storageTexture.viewDimension = WGPUTextureViewDimension_2D;
        WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        bd.entryCount = 3; bd.entries = e;
        bgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        if (!bgl) return false;
        WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pd.bindGroupLayoutCount = 1; pd.bindGroupLayouts = &bgl;
        pl = wgpuDeviceCreatePipelineLayout(dv->device, &pd);
        if (!pl) return false;
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.layout = pl;
        cd.compute.module = dv->hizShader;
        cd.compute.entryPoint = SV(entry);
        pipe = wgpuDeviceCreateComputePipeline(dv->device, &cd);
        return pipe != nullptr;
    };
    const bool ok0 = make_pipe(1, WGPUTextureSampleType_Depth, false, "cs_hiz_from_depth",
                               dv->hizDepthBgl, dv->hizDepthPl, dv->hizDepthPipe);
    (void)make_pipe(3, WGPUTextureSampleType_Depth, true, "cs_hiz_from_depth_msaa",
                    dv->hizMsaaBgl, dv->hizMsaaPl, dv->hizMsaaPipe);
    const bool ok2 = make_pipe(4, WGPUTextureSampleType_UnfilterableFloat, false, "cs_hiz_downsample",
                               dv->hizDownBgl, dv->hizDownPl, dv->hizDownPipe);
    return ok0 && ok2;
}

bool ensure_hiz_target(Device* dv, int32_t depth_w, int32_t depth_h) {
    /* Mip0 取不超过 512×256 的 2 的幂尺寸（覆盖全屏、Compute 成本 < 0.08ms） */
    const int32_t tw = std::clamp(floor_pow2(std::max(depth_w / 2, 16)), 16, 512);
    const int32_t th = std::clamp(floor_pow2(std::max(depth_h / 2, 16)), 16, 256);
    if (dv->hizTex && dv->hizFullView && dv->hizW == tw && dv->hizH == th) return true;
    release_hiz_target(dv);
    int32_t mips = 1;
    for (int32_t s = std::max(tw, th); s > 1; s >>= 1) ++mips;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)tw, (uint32_t)th, 1 };
    td.format = WGPUTextureFormat_R32Float;
    td.mipLevelCount = (uint32_t)mips;
    td.sampleCount = 1;
    dv->hizTex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!dv->hizTex) return false;
    WGPUTextureViewDescriptor fvd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    fvd.format = WGPUTextureFormat_R32Float;
    fvd.dimension = WGPUTextureViewDimension_2D;
    fvd.baseMipLevel = 0; fvd.mipLevelCount = (uint32_t)mips;
    fvd.baseArrayLayer = 0; fvd.arrayLayerCount = 1;
    dv->hizFullView = wgpuTextureCreateView(dv->hizTex, &fvd);
    dv->hizMipViews.resize((size_t)mips, nullptr);
    dv->hizParamBufs.resize((size_t)mips, nullptr);
    for (int32_t m = 0; m < mips; ++m) {
        WGPUTextureViewDescriptor mvd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        mvd.format = WGPUTextureFormat_R32Float;
        mvd.dimension = WGPUTextureViewDimension_2D;
        mvd.baseMipLevel = (uint32_t)m; mvd.mipLevelCount = 1;
        mvd.baseArrayLayer = 0; mvd.arrayLayerCount = 1;
        dv->hizMipViews[(size_t)m] = wgpuTextureCreateView(dv->hizTex, &mvd);
        WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
        ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        ubd.size = sizeof(HizParamsGpu);
        dv->hizParamBufs[(size_t)m] = wgpuDeviceCreateBuffer(dv->device, &ubd);
        if (!dv->hizMipViews[(size_t)m] || !dv->hizParamBufs[(size_t)m]) {
            release_hiz_target(dv);
            return false;
        }
    }
    dv->hizW = tw; dv->hizH = th; dv->hizMips = mips;
    return dv->hizFullView != nullptr;
}

bool ensure_grass_pipelines(Device* dv, WGPUTextureFormat format, int fi, bool msaa4) {
    if (!dv || !dv->p3dCamBgl) return false;
    if (!ensure_hiz_dummy(dv)) return false;
    if (!build_grass_lod_mesh(dv, 0, 5) || !build_grass_lod_mesh(dv, 1, 3) || !build_grass_lod_mesh(dv, 2, 1))
        return false;

    if (!dv->grassCullPipe) {
        const char* cwgsl = mq_builtin_shader_text("grass_cull");
        if (!cwgsl) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: 内建 shader 'grass_cull' 不可用 → 3D 草地跳过\n");
            }
            return false;
        }
        if (!dv->grassCullShader) dv->grassCullShader = make_shader(dv->device, cwgsl);
        if (!dv->grassCullShader) return false;
        WGPUBindGroupLayoutEntry ce[7] = {};
        ce[0].binding = 0; ce[0].visibility = WGPUShaderStage_Compute;
        ce[0].buffer.type = WGPUBufferBindingType_Uniform; ce[0].buffer.minBindingSize = sizeof(GrassParamsGpu);
        ce[1].binding = 1; ce[1].visibility = WGPUShaderStage_Compute;
        ce[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage; ce[1].buffer.minBindingSize = sizeof(GrassChunkGpu);
        ce[2].binding = 2; ce[2].visibility = WGPUShaderStage_Compute;
        ce[2].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
        ce[2].texture.viewDimension = WGPUTextureViewDimension_2D;
        for (int i = 0; i < 3; ++i) {
            ce[3 + i].binding = (uint32_t)(3 + i); ce[3 + i].visibility = WGPUShaderStage_Compute;
            ce[3 + i].buffer.type = WGPUBufferBindingType_Storage;
            ce[3 + i].buffer.minBindingSize = sizeof(GrassBladeGpu);
        }
        ce[6].binding = 6; ce[6].visibility = WGPUShaderStage_Compute;
        ce[6].buffer.type = WGPUBufferBindingType_Storage;
        ce[6].buffer.minBindingSize = sizeof(DrawIndexedIndirectGpu) * 3;
        WGPUBindGroupLayoutDescriptor cbd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        cbd.entryCount = 7; cbd.entries = ce;
        dv->grassCullBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &cbd);
        WGPUPipelineLayoutDescriptor cpd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        cpd.bindGroupLayoutCount = 1; cpd.bindGroupLayouts = &dv->grassCullBgl;
        dv->grassCullPl = wgpuDeviceCreatePipelineLayout(dv->device, &cpd);
        WGPUComputePipelineDescriptor ccd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        ccd.layout = dv->grassCullPl;
        ccd.compute.module = dv->grassCullShader;
        ccd.compute.entryPoint = SV("cs_grass_cull");
        dv->grassCullPipe = wgpuDeviceCreateComputePipeline(dv->device, &ccd);
        if (!dv->grassCullPipe) return false;
    }

    if (!dv->grassRenderShader) {
        const char* rwgsl = mq_builtin_shader_text("grass");
        if (!rwgsl) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: 内建 shader 'grass' 不可用 → 3D 草地跳过\n");
            }
            return false;
        }
        dv->grassRenderShader = make_shader(dv->device, rwgsl);
        if (!dv->grassRenderShader) return false;
        WGPUBindGroupLayoutEntry re[2] = {};
        re[0].binding = 0; re[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
        re[0].buffer.type = WGPUBufferBindingType_Uniform; re[0].buffer.minBindingSize = sizeof(GrassParamsGpu);
        re[1].binding = 1; re[1].visibility = WGPUShaderStage_Vertex;
        re[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage; re[1].buffer.minBindingSize = sizeof(GrassBladeGpu);
        WGPUBindGroupLayoutDescriptor rbd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        rbd.entryCount = 2; rbd.entries = re;
        dv->grassRenderBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &rbd);
        WGPUBindGroupLayout bls[2] = { dv->p3dCamBgl, dv->grassRenderBgl };
        WGPUPipelineLayoutDescriptor rpd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        rpd.bindGroupLayoutCount = 2; rpd.bindGroupLayouts = bls;
        dv->grassRenderPl = wgpuDeviceCreatePipelineLayout(dv->device, &rpd);
        if (!dv->grassRenderPl) return false;
    }

    WGPUVertexAttribute gattr = {};
    gattr.format = WGPUVertexFormat_Float32x4; gattr.offset = 0; gattr.shaderLocation = 0;
    WGPUVertexBufferLayout gvbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    gvbl.stepMode = WGPUVertexStepMode_Vertex;
    gvbl.arrayStride = 16;
    gvbl.attributeCount = 1; gvbl.attributes = &gattr;

    const int mi = msaa4 ? 1 : 0;
    if (!dv->grassMainPipe[fi][mi]) {
        WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
        ct.format = format; ct.writeMask = WGPUColorWriteMask_All;
        WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
        ds.format = WGPUTextureFormat_Depth32Float;
        ds.depthWriteEnabled = WGPUOptionalBool_True;
        ds.depthCompare = WGPUCompareFunction_Less;
        WGPUVertexState vs = WGPU_VERTEX_STATE_INIT;
        vs.module = dv->grassRenderShader; vs.entryPoint = SV("vs_grass");
        vs.bufferCount = 1; vs.buffers = &gvbl;
        WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
        fs.module = dv->grassRenderShader; fs.entryPoint = SV("fs_grass");
        fs.targetCount = 1; fs.targets = &ct;
        WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rp.layout = dv->grassRenderPl; rp.vertex = vs; rp.fragment = &fs;
        rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        rp.primitive.frontFace = WGPUFrontFace_CCW;
        rp.primitive.cullMode = WGPUCullMode_None;      /* 薄草叶双面渲染 */
        rp.depthStencil = &ds;
        rp.multisample.count = msaa4 ? 4u : 1u;
        dv->grassMainPipe[fi][mi] = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    }
    if (!dv->grassShadowPipe) {
        WGPUDepthStencilState sds = WGPU_DEPTH_STENCIL_STATE_INIT;
        sds.format = WGPUTextureFormat_Depth32Float;
        sds.depthWriteEnabled = WGPUOptionalBool_True;
        sds.depthCompare = WGPUCompareFunction_Less;
        WGPUVertexState svs = WGPU_VERTEX_STATE_INIT;
        svs.module = dv->grassRenderShader; svs.entryPoint = SV("vs_grass_shadow");
        svs.bufferCount = 1; svs.buffers = &gvbl;
        WGPURenderPipelineDescriptor srp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        srp.layout = dv->grassRenderPl; srp.vertex = svs; srp.fragment = nullptr;
        srp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        srp.primitive.frontFace = WGPUFrontFace_CCW;
        srp.primitive.cullMode = WGPUCullMode_None;
        srp.depthStencil = &sds;
        dv->grassShadowPipe = wgpuDeviceCreateRenderPipeline(dv->device, &srp);
    }
    return dv->grassMainPipe[fi][mi] != nullptr;
}

bool ensure_grass_slot(Device* dv, Device::GrassFieldSlot& slot, uint32_t blade_cap,
                       uint64_t chunk_bytes, WGPUTextureView hiz_view) {
    bool need_bg = !slot.cullBg || slot.cullBgHiz != hiz_view;
    if (!slot.paramsBuf) {
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        bd.size = sizeof(GrassParamsGpu);
        slot.paramsBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
        need_bg = true;
    }
    if (!slot.indirectBuf) {
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_Indirect | WGPUBufferUsage_CopyDst;
        bd.size = sizeof(DrawIndexedIndirectGpu) * 3;
        slot.indirectBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
        need_bg = true;
    }
    if (!slot.chunkBuf || chunk_bytes > slot.chunkCap) {
        if (slot.chunkBuf) wgpuBufferRelease(slot.chunkBuf);
        uint64_t cap = 4096;
        while (cap < chunk_bytes) cap <<= 1;
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        bd.size = cap;
        slot.chunkBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
        slot.chunkCap = slot.chunkBuf ? cap : 0;
        need_bg = true;
    }
    if (!slot.lodBuf[0] || blade_cap > slot.bladeCap) {
        uint32_t cap = 4096;
        while (cap < blade_cap) cap <<= 1;
        cap = std::min(cap, 262144u);
        for (int i = 0; i < 3; ++i) {
            if (slot.lodBuf[i]) wgpuBufferRelease(slot.lodBuf[i]);
            if (slot.renderBg[i]) { wgpuBindGroupRelease(slot.renderBg[i]); slot.renderBg[i] = nullptr; }
            WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
            bd.usage = WGPUBufferUsage_Storage;
            bd.size = (uint64_t)cap * sizeof(GrassBladeGpu);
            slot.lodBuf[i] = wgpuDeviceCreateBuffer(dv->device, &bd);
        }
        slot.bladeCap = cap;
        need_bg = true;
    }
    if (!slot.paramsBuf || !slot.indirectBuf || !slot.chunkBuf ||
        !slot.lodBuf[0] || !slot.lodBuf[1] || !slot.lodBuf[2])
        return false;

    if (need_bg) {
        if (slot.cullBg) { wgpuBindGroupRelease(slot.cullBg); slot.cullBg = nullptr; }
        WGPUBindGroupEntry ce[7] = {};
        ce[0].binding = 0; ce[0].buffer = slot.paramsBuf; ce[0].size = sizeof(GrassParamsGpu);
        ce[1].binding = 1; ce[1].buffer = slot.chunkBuf; ce[1].size = WGPU_WHOLE_SIZE;
        ce[2].binding = 2; ce[2].textureView = hiz_view;
        ce[3].binding = 3; ce[3].buffer = slot.lodBuf[0]; ce[3].size = WGPU_WHOLE_SIZE;
        ce[4].binding = 4; ce[4].buffer = slot.lodBuf[1]; ce[4].size = WGPU_WHOLE_SIZE;
        ce[5].binding = 5; ce[5].buffer = slot.lodBuf[2]; ce[5].size = WGPU_WHOLE_SIZE;
        ce[6].binding = 6; ce[6].buffer = slot.indirectBuf; ce[6].size = sizeof(DrawIndexedIndirectGpu) * 3;
        WGPUBindGroupDescriptor cbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        cbgd.layout = dv->grassCullBgl; cbgd.entryCount = 7; cbgd.entries = ce;
        slot.cullBg = wgpuDeviceCreateBindGroup(dv->device, &cbgd);
        slot.cullBgHiz = hiz_view;
    }
    for (int i = 0; i < 3; ++i) {
        if (!slot.renderBg[i]) {
            WGPUBindGroupEntry re[2] = {};
            re[0].binding = 0; re[0].buffer = slot.paramsBuf; re[0].size = sizeof(GrassParamsGpu);
            re[1].binding = 1; re[1].buffer = slot.lodBuf[i]; re[1].size = WGPU_WHOLE_SIZE;
            WGPUBindGroupDescriptor rbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            rbgd.layout = dv->grassRenderBgl; rbgd.entryCount = 2; rbgd.entries = re;
            slot.renderBg[i] = wgpuDeviceCreateBindGroup(dv->device, &rbgd);
        }
    }
    return slot.cullBg && slot.renderBg[0] && slot.renderBg[1] && slot.renderBg[2];
}

}  // namespace

void release_grass_render_pipelines(Device* dv) {
    for (int fi = 0; fi < 2; ++fi)
        for (int mi = 0; mi < 2; ++mi)
            if (dv->grassMainPipe[fi][mi]) {
                wgpuRenderPipelineRelease(dv->grassMainPipe[fi][mi]);
                dv->grassMainPipe[fi][mi] = nullptr;
            }
}

void release_hiz_grass_resources(Device* dv) {
    for (auto& s : dv->grassSlots) release_grass_slot(s);
    dv->grassSlots.clear();
    for (int i = 0; i < 3; ++i) {
        if (dv->grassVbo[i]) { wgpuBufferRelease(dv->grassVbo[i]); dv->grassVbo[i] = nullptr; }
        if (dv->grassIbo[i]) { wgpuBufferRelease(dv->grassIbo[i]); dv->grassIbo[i] = nullptr; }
    }
    release_grass_render_pipelines(dv);
    if (dv->grassShadowPipe) { wgpuRenderPipelineRelease(dv->grassShadowPipe); dv->grassShadowPipe = nullptr; }
    if (dv->grassRenderPl) { wgpuPipelineLayoutRelease(dv->grassRenderPl); dv->grassRenderPl = nullptr; }
    if (dv->grassRenderBgl) { wgpuBindGroupLayoutRelease(dv->grassRenderBgl); dv->grassRenderBgl = nullptr; }
    if (dv->grassRenderShader) { wgpuShaderModuleRelease(dv->grassRenderShader); dv->grassRenderShader = nullptr; }
    if (dv->grassCullPipe) { wgpuComputePipelineRelease(dv->grassCullPipe); dv->grassCullPipe = nullptr; }
    if (dv->grassCullPl) { wgpuPipelineLayoutRelease(dv->grassCullPl); dv->grassCullPl = nullptr; }
    if (dv->grassCullBgl) { wgpuBindGroupLayoutRelease(dv->grassCullBgl); dv->grassCullBgl = nullptr; }
    if (dv->grassCullShader) { wgpuShaderModuleRelease(dv->grassCullShader); dv->grassCullShader = nullptr; }

    release_hiz_target(dv);
    if (dv->hizDummyView) { wgpuTextureViewRelease(dv->hizDummyView); dv->hizDummyView = nullptr; }
    if (dv->hizDummyTex) { wgpuTextureRelease(dv->hizDummyTex); dv->hizDummyTex = nullptr; }
    if (dv->hizDepthPipe) { wgpuComputePipelineRelease(dv->hizDepthPipe); dv->hizDepthPipe = nullptr; }
    if (dv->hizMsaaPipe) { wgpuComputePipelineRelease(dv->hizMsaaPipe); dv->hizMsaaPipe = nullptr; }
    if (dv->hizDownPipe) { wgpuComputePipelineRelease(dv->hizDownPipe); dv->hizDownPipe = nullptr; }
    if (dv->hizDepthPl) { wgpuPipelineLayoutRelease(dv->hizDepthPl); dv->hizDepthPl = nullptr; }
    if (dv->hizMsaaPl) { wgpuPipelineLayoutRelease(dv->hizMsaaPl); dv->hizMsaaPl = nullptr; }
    if (dv->hizDownPl) { wgpuPipelineLayoutRelease(dv->hizDownPl); dv->hizDownPl = nullptr; }
    if (dv->hizDepthBgl) { wgpuBindGroupLayoutRelease(dv->hizDepthBgl); dv->hizDepthBgl = nullptr; }
    if (dv->hizMsaaBgl) { wgpuBindGroupLayoutRelease(dv->hizMsaaBgl); dv->hizMsaaBgl = nullptr; }
    if (dv->hizDownBgl) { wgpuBindGroupLayoutRelease(dv->hizDownBgl); dv->hizDownBgl = nullptr; }
    if (dv->hizShader) { wgpuShaderModuleRelease(dv->hizShader); dv->hizShader = nullptr; }
}

void prepare_grass_for_view(Device* dv, WGPUCommandEncoder enc, const mq_renderer_frame3d* f,
                            const mq_renderer_view3d& v, const float vp[16],
                            const CullPlane planes[6], bool allow_hiz,
                            uint32_t* out_chunks_total, uint32_t* out_chunks_vis,
                            uint32_t* out_blades_total) {
    (void)vp;
    *out_chunks_total = 0; *out_chunks_vis = 0; *out_blades_total = 0;
    if (!dv || !enc || !f || !dv->cfg.grass || f->grass_field_count == 0 || !f->grass_fields)
        return;
    const int fi = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
    const bool msaa4 = (f->msaa_samples == 4) && dv->msaaView != nullptr;
    if (!ensure_grass_pipelines(dv, dv->p3dFormats[fi], fi, msaa4)) return;

    while (dv->grassSlots.size() < f->grass_field_count)
        dv->grassSlots.emplace_back();
    for (size_t i = f->grass_field_count; i < dv->grassSlots.size(); ++i)
        release_grass_slot(dv->grassSlots[i]);
    if (dv->grassSlots.size() > f->grass_field_count)
        dv->grassSlots.resize(f->grass_field_count);

    const bool use_hiz = allow_hiz && dv->cfg.cull && dv->cfg.cull_occlusion && dv->cfg.cull_hiz &&
                         (f->occlusion_culling >= 0) && dv->hizValid && dv->hizFullView != nullptr;
    WGPUTextureView hiz_view = use_hiz ? dv->hizFullView : dv->hizDummyView;

    for (uint32_t gi = 0; gi < f->grass_field_count; ++gi) {
        const mq_renderer_grass_field& gf = f->grass_fields[gi];
        Device::GrassFieldSlot& slot = dv->grassSlots[gi];
        slot.ready = false;
        slot.visibleChunks = 0;
        slot.totalChunks = 0;
        slot.candidateBlades = 0;
        if (((uint32_t)gf.layer & (uint32_t)v.layer_mask) == 0) continue;
        const float ax = std::max(gf.area_x, 1.0F);
        const float az = std::max(gf.area_z, 1.0F);
        const float csz = std::clamp(gf.chunk_size > 0.5F ? gf.chunk_size : 8.0F, 2.0F, 32.0F);
        const int nx = std::max(1, (int)std::ceil(ax / csz));
        const int nz = std::max(1, (int)std::ceil(az / csz));
        const uint32_t total_chunks = (uint32_t)(nx * nz);
        const float density = std::clamp(gf.density > 0.0F ? gf.density : 25.0F, 0.25F, 256.0F);
        const uint32_t max_blades = std::clamp(gf.max_blades > 0 ? gf.max_blades : 65536u, 64u, 262144u);
        uint32_t grid_n = std::max(1u, (uint32_t)std::lround(std::sqrt((double)density) * (double)csz));
        /* 确保整场候选草叶总数控制在预算内 */
        while (grid_n > 1u && (uint64_t)total_chunks * grid_n * grid_n > (uint64_t)max_blades * 2u)
            --grid_n;

        const float min_x = gf.center[0] - ax * 0.5F;
        const float min_z = gf.center[2] - az * 0.5F;
        const float max_d = std::max(gf.max_distance > 1.0F ? gf.max_distance : 78.0F, 2.0F);
        const float y_lo = gf.center[1] - std::fabs(gf.terrain_amplitude) - 0.2F;
        const float y_hi = gf.center[1] + std::fabs(gf.terrain_amplitude) + gf.blade_height * 1.5F + 0.5F;

        /* ① CPU 层次化分块粗剔除（区块世界 AABB 视锥 + 距离剔除） */
        std::vector<GrassChunkGpu> vis_chunks;
        vis_chunks.reserve(total_chunks);
        const bool do_frustum = dv->cfg.cull && dv->cfg.cull_frustum;
        const bool do_dist = dv->cfg.cull && dv->cfg.cull_distance;
        for (int iz = 0; iz < nz; ++iz) {
            for (int ix = 0; ix < nx; ++ix) {
                const float ox = min_x + (float)ix * csz;
                const float oz = min_z + (float)iz * csz;
                const float wmin[3] = { ox, y_lo, oz };
                const float wmax[3] = { ox + csz, y_hi, oz + csz };
                if (do_dist) {
                    const float cx = ox + csz * 0.5F;
                    const float cy = 0.5F * (y_lo + y_hi);
                    const float cz = oz + csz * 0.5F;
                    const float cr = std::sqrt(csz * csz * 0.5F + (y_hi - y_lo) * (y_hi - y_lo) * 0.25F);
                    const float dx = cx - v.eye[0], dy = cy - v.eye[1], dz = cz - v.eye[2];
                    if (dx * dx + dy * dy + dz * dz > (max_d + cr) * (max_d + cr)) continue;
                }
                if (do_frustum && aabb_outside_frustum(wmin, wmax, planes)) continue;
                vis_chunks.push_back(GrassChunkGpu{ ox, oz, csz, grid_n });
            }
        }
        slot.totalChunks = total_chunks;
        slot.visibleChunks = (uint32_t)vis_chunks.size();
        slot.candidateBlades = slot.visibleChunks * grid_n * grid_n;
        *out_chunks_total += slot.totalChunks;
        *out_chunks_vis += slot.visibleChunks;
        *out_blades_total += slot.candidateBlades;
        if (vis_chunks.empty()) continue;

        const uint64_t chunk_bytes = (uint64_t)vis_chunks.size() * sizeof(GrassChunkGpu);
        if (!ensure_grass_slot(dv, slot, max_blades, chunk_bytes, hiz_view)) continue;

        wgpuQueueWriteBuffer(dv->queue, slot.chunkBuf, 0, vis_chunks.data(), (size_t)chunk_bytes);

        /* 清零 3 级 LOD 的 DrawIndexedIndirect 参数（instance_count = 0） */
        DrawIndexedIndirectGpu init_args[3] = {};
        for (int li = 0; li < 3; ++li) {
            init_args[li].index_count = dv->grassIndexCount[li];
            init_args[li].instance_count = 0;
            init_args[li].first_index = 0;
            init_args[li].base_vertex = 0;
            init_args[li].first_instance = 0;
        }
        wgpuQueueWriteBuffer(dv->queue, slot.indirectBuf, 0, init_args, sizeof init_args);

        GrassParamsGpu gp{};
        for (int p = 0; p < 6; ++p) {
            gp.planes[p][0] = planes[p].n[0]; gp.planes[p][1] = planes[p].n[1];
            gp.planes[p][2] = planes[p].n[2]; gp.planes[p][3] = planes[p].d;
        }
        std::memcpy(gp.prev_vp, dv->prevMainVp, sizeof gp.prev_vp);
        gp.eye_time[0] = v.eye[0]; gp.eye_time[1] = v.eye[1]; gp.eye_time[2] = v.eye[2];
        gp.eye_time[3] = f->weather.time;
        gp.field_center[0] = gf.center[0]; gp.field_center[1] = gf.center[1];
        gp.field_center[2] = gf.center[2]; gp.field_center[3] = (float)vis_chunks.size();
        gp.blade_dim[0] = gf.blade_width > 1e-3F ? gf.blade_width : 0.075F;
        gp.blade_dim[1] = gf.blade_height > 1e-2F ? gf.blade_height : 0.55F;
        gp.blade_dim[2] = std::clamp(gf.blade_height_var, 0.0F, 0.95F);
        gp.blade_dim[3] = std::clamp(gf.blade_curvature, 0.0F, 2.0F);
        gp.lod_dist[0] = std::max(gf.lod0_distance > 0.5F ? gf.lod0_distance : 16.0F, 1.0F);
        gp.lod_dist[1] = std::max(gf.lod1_distance > gp.lod_dist[0] ? gf.lod1_distance : gp.lod_dist[0] + 18.0F, gp.lod_dist[0] + 1.0F);
        gp.lod_dist[2] = std::max(max_d, gp.lod_dist[1] + 2.0F);
        gp.lod_dist[3] = gf.wind_strength;
        gp.terrain_seed[0] = gf.terrain_amplitude;
        gp.terrain_seed[1] = gf.terrain_frequency;
        gp.terrain_seed[2] = (float)(gf.seed & 0x00FFFFFFu);
        gp.terrain_seed[3] = (float)slot.bladeCap;
        gp.hiz_info[0] = use_hiz ? 1.0F : 0.0F;
        gp.hiz_info[1] = (float)std::max(dv->hizW, 1);
        gp.hiz_info[2] = (float)std::max(dv->hizH, 1);
        gp.hiz_info[3] = (float)std::max(dv->hizMips, 1);
        gp.cull_flags[0] = do_frustum ? 1.0F : 0.0F;
        gp.cull_flags[1] = do_dist ? 1.0F : 0.0F;
        gp.cull_flags[2] = dv->cfg.cull ? 1.0F : 0.0F;
        gp.cull_flags[3] = (gf.flags & 2) ? 1.0F : 0.0F;   /* bit1 = receive_shadow */
        for (int k = 0; k < 4; ++k) {
            gp.base_color[k] = gf.base_color[k];
            gp.tip_color[k] = gf.tip_color[k];
            gp.dry_color[k] = gf.dry_color[k];
            gp.sss_color[k] = gf.subsurface_color[k];
        }
        gp.sss_color[3] = gf.subsurface_strength;
        if (f->weather.enabled) {
            gp.wind_info[0] = f->weather.wind_dir[0];
            gp.wind_info[1] = f->weather.wind_dir[1];
            gp.wind_info[2] = f->weather.wind_speed;
            gp.wind_info[3] = f->weather.wind_gust;
            gp.wind_extra[0] = f->weather.wind_gust_freq;
            gp.wind_extra[1] = f->weather.wind_turbulence;
        } else {
            gp.wind_info[0] = 1.0F; gp.wind_info[1] = 0.35F;
            gp.wind_info[2] = 2.2F; gp.wind_info[3] = 0.5F;
            gp.wind_extra[0] = 0.45F; gp.wind_extra[1] = 0.45F;
        }
        const uint32_t icnt = std::min(gf.interactor_count, 8u);
        gp.wind_extra[2] = (float)icnt;
        for (uint32_t ii = 0; ii < icnt; ++ii)
            std::memcpy(gp.interactors[ii], gf.interactors[ii].pos_radius, sizeof(float) * 4);
        wgpuQueueWriteBuffer(dv->queue, slot.paramsBuf, 0, &gp, sizeof gp);

        /* ② GPU Compute Pass：逐株草叶视锥/距离/密度/Hi-Z 剔除 + LOD0/1/2 分桶 */
        WGPUComputePassEncoder cpass = wgpuCommandEncoderBeginComputePass(enc, nullptr);
        wgpuComputePassEncoderSetPipeline(cpass, dv->grassCullPipe);
        wgpuComputePassEncoderSetBindGroup(cpass, 0, slot.cullBg, 0, nullptr);
        const uint32_t groups = (slot.candidateBlades + 63u) / 64u;
        wgpuComputePassEncoderDispatchWorkgroups(cpass, groups, 1, 1);
        wgpuComputePassEncoderEnd(cpass);
        wgpuComputePassEncoderRelease(cpass);
        slot.ready = true;
    }
}

void draw_grass_main(Device* dv, WGPURenderPassEncoder pass, const mq_renderer_frame3d* f,
                     const mq_renderer_view3d& v, int fi, bool msaa4) {
    if (!dv || !pass || !f || !dv->cfg.grass || f->grass_field_count == 0) return;
    WGPURenderPipeline pipe = dv->grassMainPipe[fi][msaa4 ? 1 : 0];
    if (!pipe) return;
    wgpuRenderPassEncoderSetPipeline(pass, pipe);
    for (uint32_t gi = 0; gi < f->grass_field_count && gi < dv->grassSlots.size(); ++gi) {
        const mq_renderer_grass_field& gf = f->grass_fields[gi];
        const Device::GrassFieldSlot& slot = dv->grassSlots[gi];
        if (!slot.ready || ((uint32_t)gf.layer & (uint32_t)v.layer_mask) == 0) continue;
        /* LOD0 → LOD1 → LOD2：每级仅 1 次 GPU Indirect Draw Call！ */
        for (int li = 0; li < 3; ++li) {
            if (!slot.renderBg[li] || !dv->grassVbo[li] || !dv->grassIbo[li]) continue;
            wgpuRenderPassEncoderSetBindGroup(pass, 1, slot.renderBg[li], 0, nullptr);
            wgpuRenderPassEncoderSetVertexBuffer(pass, 0, dv->grassVbo[li], 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetIndexBuffer(pass, dv->grassIbo[li], WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDrawIndexedIndirect(pass, slot.indirectBuf,
                                                     (uint64_t)li * sizeof(DrawIndexedIndirectGpu));
        }
    }
}

void draw_grass_shadow(Device* dv, WGPURenderPassEncoder spass, const mq_renderer_frame3d* f,
                       const mq_renderer_view3d& v) {
    if (!dv || !spass || !f || !dv->cfg.grass || !dv->grassShadowPipe || f->grass_field_count == 0)
        return;
    wgpuRenderPassEncoderSetPipeline(spass, dv->grassShadowPipe);
    for (uint32_t gi = 0; gi < f->grass_field_count && gi < dv->grassSlots.size(); ++gi) {
        const mq_renderer_grass_field& gf = f->grass_fields[gi];
        const Device::GrassFieldSlot& slot = dv->grassSlots[gi];
        if (!slot.ready || (gf.flags & 1) == 0 || ((uint32_t)gf.layer & (uint32_t)v.layer_mask) == 0)
            continue;
        /* 近景 LOD0 草叶向 CSM 级联 0 投射真实草叶剪影阴影 */
        if (!slot.renderBg[0] || !dv->grassVbo[0] || !dv->grassIbo[0]) continue;
        wgpuRenderPassEncoderSetBindGroup(spass, 1, slot.renderBg[0], 0, nullptr);
        wgpuRenderPassEncoderSetVertexBuffer(spass, 0, dv->grassVbo[0], 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderSetIndexBuffer(spass, dv->grassIbo[0], WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderDrawIndexedIndirect(spass, slot.indirectBuf, 0);
    }
}

bool build_hiz_pyramid(Device* dv, WGPUCommandEncoder enc, int32_t depth_w, int32_t depth_h,
                       WGPUTextureView depth_view, bool msaa4) {
    if (!dv || !enc || !depth_view || depth_w <= 0 || depth_h <= 0) return false;
    if (!dv->cfg.cull || !dv->cfg.cull_occlusion || !dv->cfg.cull_hiz) return false;
    if (!ensure_hiz_pipelines(dv)) return false;
    if (msaa4 && !dv->hizMsaaPipe) return false;
    if (!ensure_hiz_target(dv, depth_w, depth_h)) return false;

    std::vector<WGPUBindGroup> tmp_bgs;
    tmp_bgs.reserve((size_t)dv->hizMips);

    /* Mip 0：从主 pass Depth32Float（单采样或 4x MSAA）保守 MAX 抽取 */
    {
        const HizParamsGpu hp{ (uint32_t)depth_w, (uint32_t)depth_h, (uint32_t)dv->hizW, (uint32_t)dv->hizH };
        wgpuQueueWriteBuffer(dv->queue, dv->hizParamBufs[0], 0, &hp, sizeof hp);
        WGPUBindGroupEntry e[3] = {};
        e[0].binding = 0; e[0].buffer = dv->hizParamBufs[0]; e[0].size = sizeof hp;
        e[1].binding = msaa4 ? 3u : 1u; e[1].textureView = depth_view;
        e[2].binding = 2; e[2].textureView = dv->hizMipViews[0];
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = msaa4 ? dv->hizMsaaBgl : dv->hizDepthBgl;
        bgd.entryCount = 3; bgd.entries = e;
        WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        if (!bg) return false;
        tmp_bgs.push_back(bg);
        WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, nullptr);
        wgpuComputePassEncoderSetPipeline(cp, msaa4 ? dv->hizMsaaPipe : dv->hizDepthPipe);
        wgpuComputePassEncoderSetBindGroup(cp, 0, bg, 0, nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(cp, ((uint32_t)dv->hizW + 7u) / 8u,
                                                 ((uint32_t)dv->hizH + 7u) / 8u, 1);
        wgpuComputePassEncoderEnd(cp);
        wgpuComputePassEncoderRelease(cp);
    }

    /* Mip 1..K：逐级 2×2 MAX Reduction */
    int32_t sw = dv->hizW, sh = dv->hizH;
    for (int32_t m = 1; m < dv->hizMips; ++m) {
        const int32_t dw = std::max(1, sw >> 1);
        const int32_t dh = std::max(1, sh >> 1);
        const HizParamsGpu hp{ (uint32_t)sw, (uint32_t)sh, (uint32_t)dw, (uint32_t)dh };
        wgpuQueueWriteBuffer(dv->queue, dv->hizParamBufs[(size_t)m], 0, &hp, sizeof hp);
        WGPUBindGroupEntry e[3] = {};
        e[0].binding = 0; e[0].buffer = dv->hizParamBufs[(size_t)m]; e[0].size = sizeof hp;
        e[1].binding = 4; e[1].textureView = dv->hizMipViews[(size_t)(m - 1)];
        e[2].binding = 2; e[2].textureView = dv->hizMipViews[(size_t)m];
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = dv->hizDownBgl; bgd.entryCount = 3; bgd.entries = e;
        WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        if (!bg) break;
        tmp_bgs.push_back(bg);
        WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, nullptr);
        wgpuComputePassEncoderSetPipeline(cp, dv->hizDownPipe);
        wgpuComputePassEncoderSetBindGroup(cp, 0, bg, 0, nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(cp, ((uint32_t)dw + 7u) / 8u,
                                                 ((uint32_t)dh + 7u) / 8u, 1);
        wgpuComputePassEncoderEnd(cp);
        wgpuComputePassEncoderRelease(cp);
        sw = dw; sh = dh;
    }

    for (auto bg : tmp_bgs) wgpuBindGroupRelease(bg);
    return true;
}

}  // namespace maque::gfx
