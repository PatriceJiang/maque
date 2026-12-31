/* maque::gfx 2D/3D/Shadow/Sky/ViewClear/Particles/Post 管线与深度/MSAA 附件池 */
#include "gfx_internal.h"

namespace maque::gfx {

/* 释放一个场景全屏 pass 的 GPU 对象（槽位由调用方决定是否保留）。 */
WGPURenderPipeline view_clear_pipeline(Device* dv, WGPUTextureFormat format,
                                                bool with_depth, bool msaa4) {
    const int di = with_depth ? 1 : 0;
    const int mi = msaa4 ? 1 : 0;
    if (dv->viewClearPipeline[di][mi] && dv->viewClearFormat[di][mi] == format)
        return dv->viewClearPipeline[di][mi];
    if (dv->viewClearPipeline[di][mi]) {
        wgpuRenderPipelineRelease(dv->viewClearPipeline[di][mi]);
        dv->viewClearPipeline[di][mi] = nullptr;
    }
    if (!dv->viewClearShader) {
        static const char* kWgsl = R"(
struct O { @builtin(position) p: vec4f };
@vertex fn vs(@builtin(vertex_index) i: u32) -> O {
  var ps = array<vec2f, 3>(vec2f(-1.0,-1.0), vec2f(3.0,-1.0), vec2f(-1.0,3.0));
  var o: O; o.p = vec4f(ps[i], 0.0, 1.0); return o;
}
@group(0) @binding(0) var<uniform> color: vec4f;
@fragment fn fs() -> @location(0) vec4f { return color; }
)";
        dv->viewClearShader = make_shader(dv->device, kWgsl);
        WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e.binding = 0; e.visibility = WGPUShaderStage_Fragment;
        e.buffer.type = WGPUBufferBindingType_Uniform; e.buffer.minBindingSize = 16;
        WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        bd.entryCount = 1; bd.entries = &e;
        dv->viewClearBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pl.bindGroupLayoutCount = 1; pl.bindGroupLayouts = &dv->viewClearBgl;
        dv->viewClearPl = wgpuDeviceCreatePipelineLayout(dv->device, &pl);
    }
    if (!dv->viewClearShader || !dv->viewClearPl) return nullptr;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format; target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = dv->viewClearShader; frag.entryPoint = SV("fs"); frag.targetCount = 1; frag.targets = &target;
    WGPUVertexState vert = WGPU_VERTEX_STATE_INIT;
    vert.module = dv->viewClearShader; vert.entryPoint = SV("vs");
    WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rp.layout = dv->viewClearPl; rp.vertex = vert; rp.fragment = &frag;
    rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    if (with_depth) {
        ds.format = WGPUTextureFormat_Depth32Float;
        ds.depthWriteEnabled = WGPUOptionalBool_False;
        ds.depthCompare = WGPUCompareFunction_Always;
        rp.depthStencil = &ds;
    }
    rp.multisample.count = msaa4 ? 4u : 1u;
    dv->viewClearPipeline[di][mi] = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    dv->viewClearFormat[di][mi] = format;
    return dv->viewClearPipeline[di][mi];
}

/* ---- 2D 管线：按**目标格式**创建/重建（plans/18-pbr-3d.md §4.1）------------
 * 直接呈现时目标 = swapchain 纹理（格式可能是 BGRA8/SRGB），离屏/截图 = RGBA8Unorm。
 * 管线状态（blend/topology）与格式无关，随格式变化的只有 ColorTargetState.format；
 * 切换目标格式时释放重建（最多两套，只在 attach/首次离屏发生，不在热循环里）。 */
void release_2d_pipelines(Device* dv) {
    if (dv->solidPipeline) { wgpuRenderPipelineRelease(dv->solidPipeline); dv->solidPipeline = nullptr; }
    if (dv->texPipeline) { wgpuRenderPipelineRelease(dv->texPipeline); dv->texPipeline = nullptr; }
    for (int b = 0; b < 4; ++b)
        for (int p = 0; p < 2; ++p)
            if (dv->meshPipeline[b][p]) { wgpuRenderPipelineRelease(dv->meshPipeline[b][p]); dv->meshPipeline[b][p] = nullptr; }
}

void create_2d_pipelines(Device* dv, WGPUTextureFormat format) {
    release_2d_pipelines(dv);
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;                // 直通 alpha 合成
    blend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend.color.operation = WGPUBlendOperation_Add;
    blend.alpha.srcFactor = WGPUBlendFactor_One;
    blend.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend.alpha.operation = WGPUBlendOperation_Add;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format;
    target.writeMask = WGPUColorWriteMask_All;
    target.blend = &blend;

    if (dv->solidShader && dv->solidPl) {
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT; frag.module = dv->solidShader; frag.entryPoint = SV("fs"); frag.targetCount = 1; frag.targets = &target;
        WGPUVertexState vert = WGPU_VERTEX_STATE_INIT; vert.module = dv->solidShader; vert.entryPoint = SV("vs");
        WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rp.layout = dv->solidPl; rp.vertex = vert; rp.fragment = &frag; rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        dv->solidPipeline = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    }
    if (dv->texShader && dv->texPl) {
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT; frag.module = dv->texShader; frag.entryPoint = SV("fs"); frag.targetCount = 1; frag.targets = &target;
        WGPUVertexState vert = WGPU_VERTEX_STATE_INIT; vert.module = dv->texShader; vert.entryPoint = SV("vs");
        WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rp.layout = dv->texPl; rp.vertex = vert; rp.fragment = &frag; rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        dv->texPipeline = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    }
    if (dv->meshShader && dv->meshPl) {
        /* 顶点布局：交错 stride 48B（pos.xy | uv.xy | color.rgba | darkColor.rgba），与 CPU 侧 MeshVertex 一一对应。 */
        WGPUVertexAttribute mattrs[4] = {};
        mattrs[0].format = WGPUVertexFormat_Float32x2; mattrs[0].offset = 0;  mattrs[0].shaderLocation = 0;
        mattrs[1].format = WGPUVertexFormat_Float32x2; mattrs[1].offset = 8;  mattrs[1].shaderLocation = 1;
        mattrs[2].format = WGPUVertexFormat_Float32x4; mattrs[2].offset = 16; mattrs[2].shaderLocation = 2;
        mattrs[3].format = WGPUVertexFormat_Float32x4; mattrs[3].offset = 32; mattrs[3].shaderLocation = 3;
        WGPUVertexBufferLayout mvbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        mvbl.stepMode = WGPUVertexStepMode_Vertex; mvbl.arrayStride = 48;
        mvbl.attributeCount = 4; mvbl.attributes = mattrs;
        for (int blendIdx = 0; blendIdx < 4; ++blendIdx) {
            for (int pma = 0; pma < 2; ++pma) {
                WGPUBlendState mb = WGPU_BLEND_STATE_INIT;
                if (blendIdx == 1) {                        /* additive */
                    mb.color.srcFactor = pma ? WGPUBlendFactor_One : WGPUBlendFactor_SrcAlpha;
                    mb.color.dstFactor = WGPUBlendFactor_One;
                } else if (blendIdx == 2) {                 /* multiply：src * dst + dst * (1 - src.a) */
                    mb.color.srcFactor = WGPUBlendFactor_Dst;
                    mb.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
                } else if (blendIdx == 3) {                 /* screen：src + dst * (1 - src) */
                    mb.color.srcFactor = pma ? WGPUBlendFactor_One : WGPUBlendFactor_SrcAlpha;
                    mb.color.dstFactor = WGPUBlendFactor_OneMinusSrc;
                } else {                                    /* normal */
                    /* pma=1：纹理已预乘 → 源因子必须 ONE，否则 alpha 被乘两次（边缘发暗） */
                    mb.color.srcFactor = pma ? WGPUBlendFactor_One : WGPUBlendFactor_SrcAlpha;
                    mb.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
                }
                mb.color.operation = WGPUBlendOperation_Add;
                mb.alpha.srcFactor = WGPUBlendFactor_One; mb.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
                mb.alpha.operation = WGPUBlendOperation_Add;
                WGPUColorTargetState mt = WGPU_COLOR_TARGET_STATE_INIT;
                mt.format = format; mt.writeMask = WGPUColorWriteMask_All;
                mt.blend = &mb;
                WGPUFragmentState mfrag = WGPU_FRAGMENT_STATE_INIT;
                mfrag.module = dv->meshShader; mfrag.entryPoint = SV("fs"); mfrag.targetCount = 1; mfrag.targets = &mt;
                WGPUVertexState mvert = WGPU_VERTEX_STATE_INIT;
                mvert.module = dv->meshShader; mvert.entryPoint = SV("vs");
                mvert.bufferCount = 1; mvert.buffers = &mvbl;
                WGPURenderPipelineDescriptor mrp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
                mrp.layout = dv->meshPl; mrp.vertex = mvert; mrp.fragment = &mfrag;
                mrp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
                dv->meshPipeline[blendIdx][pma] = wgpuDeviceCreateRenderPipeline(dv->device, &mrp);
            }
        }
    }
    dv->pipelineFormat = format;
}

/* 保证当前目标格式的 2D 管线已建好（离屏 RGBA8 ↔ 窗口 swapchain 格式切换时重建）。 */
void ensure_2d_pipelines(Device* dv, WGPUTextureFormat format) {
    if (dv->pipelineFormat == format) return;
    create_2d_pipelines(dv, format);
}

/* ---- M2 3D 基础（plans/18-pbr-3d.md §4.2）：depth 纹理 / unlit3d 管线 / 离屏回读 ---- */
void release_depth_attachment(Device::DepthAttachment& a) {
    if (a.view) { wgpuTextureViewRelease(a.view); a.view = nullptr; }
    if (a.tex) { wgpuTextureRelease(a.tex); a.tex = nullptr; }
}

bool ensure_depth(Device* dv, int32_t w, int32_t h) {
    if (!dv || w <= 0 || h <= 0) return false;
    const uint64_t tick = ++dv->attachmentTick;
    for (auto& a : dv->depthCache) {
        if (a.tex && a.w == w && a.h == h) {
            a.used = tick;
            dv->depthTex = a.tex; dv->depthView = a.view; dv->depthW = w; dv->depthH = h;
            return a.view != nullptr;
        }
    }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = WGPUTextureFormat_Depth32Float;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    WGPUTexture tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!tex) return false;
    WGPUTextureView view = wgpuTextureCreateView(tex, nullptr);
    if (!view) { wgpuTextureRelease(tex); return false; }
    ++dv->depthCreates;
    if (dv->cfg.trace_gpu_alloc)
        std::print("gfx: gpu attachment create depth {}x{} (#{})\n", w, h, dv->depthCreates);
    if (dv->depthCache.size() >= Device::kAttachmentCacheSlots) {
        auto victim = std::min_element(dv->depthCache.begin(), dv->depthCache.end(),
                                       [](const Device::DepthAttachment& a, const Device::DepthAttachment& b) {
                                           return a.used < b.used;
                                       });
        release_depth_attachment(*victim);
        dv->depthCache.erase(victim);
    }
    dv->depthCache.push_back(Device::DepthAttachment{ w, h, tex, view, tick });
    dv->depthTex = tex; dv->depthView = view; dv->depthW = w; dv->depthH = h;
    return true;
}

void release_msaa_attachment(Device::MsaaAttachment& a) {
    if (a.colorView) { wgpuTextureViewRelease(a.colorView); a.colorView = nullptr; }
    if (a.depthView) { wgpuTextureViewRelease(a.depthView); a.depthView = nullptr; }
    if (a.color) { wgpuTextureRelease(a.color); a.color = nullptr; }
    if (a.depth) { wgpuTextureRelease(a.depth); a.depth = nullptr; }
}

/* MSAA 附件：颜色（目标格式）+ 深度（Depth32Float）都必须是相同 sampleCount，且 resolve target
 * 由调用方（render_3d_only）指向真正要读/呈现的目标纹理。任一步失败返回 false → 调用方回退 1x。 */
bool ensure_msaa(Device* dv, int32_t w, int32_t h, WGPUTextureFormat fmt, int32_t samples) {
    if (!dv || w <= 0 || h <= 0 || samples <= 1) return false;
    const uint64_t tick = ++dv->attachmentTick;
    for (auto& a : dv->msaaCache) {
        if (a.color && a.depth && a.w == w && a.h == h && a.format == fmt && a.samples == samples) {
            a.used = tick;
            dv->msaaTex = a.color; dv->msaaView = a.colorView;
            dv->msaaDepthTex = a.depth; dv->msaaDepthView = a.depthView;
            dv->msaaW = w; dv->msaaH = h; dv->msaaFormat = fmt; dv->msaaSamples = samples;
            return a.colorView && a.depthView;
        }
    }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = fmt;
    td.mipLevelCount = 1; td.sampleCount = (uint32_t)samples;
    WGPUTexture color = wgpuDeviceCreateTexture(dv->device, &td);
    if (!color) return false;
    WGPUTextureView colorView = wgpuTextureCreateView(color, nullptr);
    WGPUTextureDescriptor dd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    dd.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    dd.dimension = WGPUTextureDimension_2D;
    dd.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    dd.format = WGPUTextureFormat_Depth32Float;
    dd.mipLevelCount = 1; dd.sampleCount = (uint32_t)samples;
    WGPUTexture depth = wgpuDeviceCreateTexture(dv->device, &dd);
    WGPUTextureView depthView = depth ? wgpuTextureCreateView(depth, nullptr) : nullptr;
    if (!colorView || !depth || !depthView) {
        if (colorView) wgpuTextureViewRelease(colorView);
        if (depthView) wgpuTextureViewRelease(depthView);
        if (depth) wgpuTextureRelease(depth);
        wgpuTextureRelease(color);
        return false;
    }
    ++dv->msaaCreates;
    if (dv->cfg.trace_gpu_alloc)
        std::print("gfx: gpu attachment create msaa {}x{} fmt={} samples={} (#{})\n",
                   w, h, (int)fmt, samples, dv->msaaCreates);
    /* 每张 RenderTexture 可各自开 MSAA → 每个 (尺寸,样本数) 占一个缓存槽。槽位用完后
     * 相邻目标互相驱逐 = 每帧重建 4x 附件（bug 004 的同型问题，只是触发条件变成"多尺寸 + msaa"）。
     * 打印一次，给出可执行的收敛办法，而不是逐帧刷屏。 */
    if (dv->msaaCreates >= 4 * (int)Device::kAttachmentCacheSlots && !dv->msaaChurnWarned) {
        dv->msaaChurnWarned = true;
        std::print(stderr, "gfx: 多采样附件已创建 {} 次（缓存 {} 组）→ 目标尺寸过多正在互相驱逐重建；"
                           "把各 RenderTexture 统一到相同尺寸，或只对需要的目标开 msaa\n",
                   dv->msaaCreates, (int)Device::kAttachmentCacheSlots);
    }
    if (dv->msaaCache.size() >= Device::kAttachmentCacheSlots) {
        auto victim = std::min_element(dv->msaaCache.begin(), dv->msaaCache.end(),
                                       [](const Device::MsaaAttachment& a, const Device::MsaaAttachment& b) {
                                           return a.used < b.used;
                                       });
        release_msaa_attachment(*victim);
        dv->msaaCache.erase(victim);
    }
    dv->msaaCache.push_back(Device::MsaaAttachment{ w, h, fmt, samples, color, depth,
                                                    colorView, depthView, tick });
    dv->msaaTex = color; dv->msaaView = colorView;
    dv->msaaDepthTex = depth; dv->msaaDepthView = depthView;
    dv->msaaW = w; dv->msaaH = h; dv->msaaFormat = fmt; dv->msaaSamples = samples;
    return true;
}

/* pbr 管线：按**目标颜色格式**创建（swapchain/离屏各一），depth32 + Cook-Torrance。 */
/* 材质模型 → fragment entry point / 诊断名（与 assets/builtin/shaders/pbr/ 的入口名一致） */
static const char* const kMatFsEntry[12] = {
    "fs_standard", "fs_physical", "fs_basic", "fs_lambert", "fs_phong",
    "fs_toon", "fs_normal", "fs_matcap", "fs_depth", "fs_shadow",
    "fs_debug_solid", "fs_debug_wireframe",
};
static const char* const kMatName[12] = {
    "Standard", "Physical", "Basic", "Lambert", "Phong", "Toon", "Normal", "Matcap", "Depth", "Shadow",
    "DebugSolid", "DebugWireframe",
};
/* 顶点布局 → vertex entry（plans/20/22）：0=48B（vs）/ 1=56B COLOR_0+TEXCOORD_1（vs1）/
 * 2=72B 蒙皮（vs_skin）/ 3=80B 蒙皮+布局1（vs1_skin）。 */
static const char* const kMatVsEntry[4] = { "vs", "vs1", "vs_skin", "vs1_skin" };
/* 阴影深度 pass 的顶点入口（属性集见 plans/22 §5.1）。 */
static const char* const kShadowVsEntry[4] = { "vs_shadow", "vs_shadow1", "vs_shadow_skin", "vs_shadow1_skin" };

void release_material_pipelines(Device* dv) {
    for (int fi = 0; fi < 2; ++fi)
        for (int mi = 0; mi < 2; ++mi) {
            for (int m = 0; m < 12; ++m)
                for (int b = 0; b < 2; ++b)
                    for (int c = 0; c < 3; ++c)
                        for (int mir = 0; mir < 2; ++mir)
                            for (int lay = 0; lay < 4; ++lay)
                                if (dv->p3dMatPipeline[fi][mi][m][b][c][mir][lay]) {
                                    wgpuRenderPipelineRelease(dv->p3dMatPipeline[fi][mi][m][b][c][mir][lay]);
                                    dv->p3dMatPipeline[fi][mi][m][b][c][mir][lay] = nullptr;
                                }
            for (int lay = 0; lay < 4; ++lay) {
                if (dv->p3dWirePipeline[fi][mi][lay]) wgpuRenderPipelineRelease(dv->p3dWirePipeline[fi][mi][lay]);
                dv->p3dWirePipeline[fi][mi][lay] = nullptr;
            }
            for (int b = 0; b < 2; ++b)
                for (int f = 0; f < 2; ++f)
                    if (dv->partPipeline[fi][mi][b][f]) {
                        wgpuRenderPipelineRelease(dv->partPipeline[fi][mi][b][f]);
                        dv->partPipeline[fi][mi][b][f] = nullptr;
                    }
        }
}

void release_sky_pipelines(Device* dv) {
    for (int fi = 0; fi < 2; ++fi)
        for (int mi = 0; mi < 2; ++mi) {
            if (dv->skyPipeline[fi][mi]) wgpuRenderPipelineRelease(dv->skyPipeline[fi][mi]);
            dv->skyPipeline[fi][mi] = nullptr;
        }
}

/* 4 级 CSM 深度纹理数组（Depth32Float, res × res × 4）。
 * 分辨率变化时重建并清理主相机缓存的 camBg，确保所有绑定指向新 shadowView。 */
bool ensure_shadow_resources(Device* dv, int32_t resolution) {
    if (!dv) return false;
    const int32_t res = std::clamp(resolution > 0 ? resolution : 1024, 256, 2048);
    if (dv->shadowTex && dv->shadowView && dv->shadowRes == res) return true;
    for (auto& vc : dv->camViews) {
        if (vc.camBg) { wgpuBindGroupRelease(vc.camBg); vc.camBg = nullptr; }
        if (vc.camBgAux) { wgpuBindGroupRelease(vc.camBgAux); vc.camBgAux = nullptr; }
        vc.camBgAuxScene = nullptr;
    }
    for (int ci = 0; ci < 4; ++ci) {
        if (dv->shadowLayerView[ci]) { wgpuTextureViewRelease(dv->shadowLayerView[ci]); dv->shadowLayerView[ci] = nullptr; }
    }
    if (dv->shadowView) { wgpuTextureViewRelease(dv->shadowView); dv->shadowView = nullptr; }
    if (dv->shadowTex) { wgpuTextureRelease(dv->shadowTex); dv->shadowTex = nullptr; }
    dv->shadowRes = 0;

    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)res, (uint32_t)res, 4 };
    td.format = WGPUTextureFormat_Depth32Float;
    td.mipLevelCount = 1; td.sampleCount = 1;
    dv->shadowTex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!dv->shadowTex) return false;

    WGPUTextureViewDescriptor avd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    avd.format = WGPUTextureFormat_Depth32Float;
    avd.dimension = WGPUTextureViewDimension_2DArray;
    avd.baseMipLevel = 0; avd.mipLevelCount = 1;
    avd.baseArrayLayer = 0; avd.arrayLayerCount = 4;
    avd.aspect = WGPUTextureAspect_DepthOnly;
    dv->shadowView = wgpuTextureCreateView(dv->shadowTex, &avd);
    if (!dv->shadowView) return false;

    for (int ci = 0; ci < 4; ++ci) {
        WGPUTextureViewDescriptor lvd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        lvd.format = WGPUTextureFormat_Depth32Float;
        lvd.dimension = WGPUTextureViewDimension_2D;
        lvd.baseMipLevel = 0; lvd.mipLevelCount = 1;
        lvd.baseArrayLayer = (uint32_t)ci; lvd.arrayLayerCount = 1;
        lvd.aspect = WGPUTextureAspect_DepthOnly;
        dv->shadowLayerView[ci] = wgpuTextureCreateView(dv->shadowTex, &lvd);
        if (!dv->shadowLayerView[ci]) return false;
    }
    dv->shadowRes = res;
    return true;
}

void ensure_3d_pipelines(Device* dv, WGPUTextureFormat format, bool msaa4) {
    if (!dv) return;
    /* group1 binding23（蒙皮调色板）在**每条** 3D draw 的 bind group 里都必须有合法 buffer；
     * 设备级 64B 单位 mat4 占位创建失败时 3D 无法成帧（明确跳过并说明，不做静默降级）。 */
    if (!dv->dummySkinBuf) {
        static bool warned_skin_dummy = false;
        if (!warned_skin_dummy) {
            warned_skin_dummy = true;
            std::print(stderr, "gfx: 64B 蒙皮调色板占位 buffer 创建失败 → 3D 跳过本帧（group1 binding23 无合法绑定）\n");
        }
        return;
    }
    if (!dv->dummyMorphBuf) {
        static bool warned_morph_dummy = false;
        if (!warned_morph_dummy) {
            warned_morph_dummy = true;
            std::print(stderr, "gfx: 32B morph 增量占位 buffer 创建失败 → 3D 跳过本帧（group1 binding24 无合法绑定）\n");
        }
        return;
    }
    if (!dv->dummyInstBuf) {
        static bool warned_inst_dummy = false;
        if (!warned_inst_dummy) {
            warned_inst_dummy = true;
            std::print(stderr, "gfx: 96B 实例占位 buffer 创建失败 → 3D 跳过本帧（group1 binding25 无合法绑定）\n");
        }
        return;
    }
    int fi = -1;
    for (int i = 0; i < dv->p3dFormatCount; ++i)
        if (dv->p3dFormats[i] == format) { fi = i; break; }
    if (fi < 0) {
        if (dv->p3dFormatCount < 2) {
            fi = dv->p3dFormatCount++;
            dv->p3dFormats[fi] = format;
        } else {
            /* 第三种目标格式（理论上只有 RT RGBA8 + surface + 极少离屏格式）：整体重建。 */
            release_material_pipelines(dv);
            release_sky_pipelines(dv);
            release_grass_render_pipelines(dv);
            dv->p3dFormats[0] = format;
            dv->p3dFormatCount = 1;
            fi = 0;
        }
    }
    dv->p3dFormatIndex = fi;

    if (!dv->p3dShader) {
        const char* wgsl = mq_builtin_shader_text("pbr");
        if (!wgsl) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: 内建 shader 'pbr' 不可用 → 3D 网格不渲染（MAQUE_SHADER_PBR=ON 可编回）\n");
            }
            return;
        }
        dv->p3dShader = make_shader(dv->device, wgsl);
        if (!dv->p3dShader) return;
        {
            WGPUBindGroupLayoutEntry e[9] = {};
            e[0].binding = 0; e[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
            e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = 1328;
            e[1].binding = 1; e[1].visibility = WGPUShaderStage_Fragment;
            e[1].texture.sampleType = WGPUTextureSampleType_Depth;
            e[1].texture.viewDimension = WGPUTextureViewDimension_2DArray;
            e[2].binding = 2; e[2].visibility = WGPUShaderStage_Fragment;
            e[2].sampler.type = WGPUSamplerBindingType_Comparison;
            e[3].binding = 3; e[3].visibility = WGPUShaderStage_Fragment;      /* equirect env map（GGX 预过滤 mip 链） */
            e[3].texture.sampleType = WGPUTextureSampleType_Float;
            e[3].texture.viewDimension = WGPUTextureViewDimension_2D;
            e[4].binding = 4; e[4].visibility = WGPUShaderStage_Fragment;      /* env sampler */
            e[4].sampler.type = WGPUSamplerBindingType_Filtering;
            e[5].binding = 5; e[5].visibility = WGPUShaderStage_Fragment;      /* 漫反射 irradiance（PMREM 卷积） */
            e[5].texture.sampleType = WGPUTextureSampleType_Float;
            e[5].texture.viewDimension = WGPUTextureViewDimension_2D;
            /* binding6：opaque pass 的颜色拷贝（屏幕空间折射采样源；不可用时绑 1×1 白 + env_info.w=0）。 */
            e[6].binding = 6; e[6].visibility = WGPUShaderStage_Fragment;
            e[6].texture.sampleType = WGPUTextureSampleType_Float;
            e[6].texture.viewDimension = WGPUTextureViewDimension_2D;
            /* binding7/8：cubemap env（GGX 预过滤 mip 链）/ irradiance cube（第 26 轮；缺失绑 1×1×6 dummy）。 */
            e[7].binding = 7; e[7].visibility = WGPUShaderStage_Fragment;
            e[7].texture.sampleType = WGPUTextureSampleType_Float;
            e[7].texture.viewDimension = WGPUTextureViewDimension_Cube;
            e[8].binding = 8; e[8].visibility = WGPUShaderStage_Fragment;
            e[8].texture.sampleType = WGPUTextureSampleType_Float;
            e[8].texture.viewDimension = WGPUTextureViewDimension_Cube;
            WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT; bd.entryCount = 9; bd.entries = e;
            dv->p3dCamBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        }
        /* ---- 阴影资源（plans/18 §4.2 / R2/R19 修复）----
         * shadowTex 缺失时仍必须建好 dummyDepth 与比较采样器：
         *  · dummyDepth 给"主 pass 采样阴影图"的同时避免同 pass 读写的 1×1 深度占位（既有的正确设计）；
         *  · comparison sampler 是 group0 binding2 的唯一合法类型（Filtering sampler 绑上去会 bind-group 校验失败）。
         * 因此三者分开建；任一下降为 null 时 render_3d_only 会自动关闭 shadow（shadow_params.z=0），而不是绑错类型。 */
        if (!dv->shadowTex) (void)ensure_shadow_resources(dv, dv->cfg.shadow_res > 0 ? dv->cfg.shadow_res : 1024);
        if (!dv->dummyDepth) {
            WGPUTextureDescriptor dtd = WGPU_TEXTURE_DESCRIPTOR_INIT;
            dtd.usage = WGPUTextureUsage_TextureBinding;
            dtd.dimension = WGPUTextureDimension_2D;
            dtd.size = WGPUExtent3D{ 1, 1, 4 };
            dtd.format = WGPUTextureFormat_Depth32Float;
            dtd.mipLevelCount = 1; dtd.sampleCount = 1;
            dv->dummyDepth = wgpuDeviceCreateTexture(dv->device, &dtd);
            if (dv->dummyDepth) {
                WGPUTextureViewDescriptor dvd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
                dvd.format = WGPUTextureFormat_Depth32Float;
                dvd.dimension = WGPUTextureViewDimension_2DArray;
                dvd.baseMipLevel = 0; dvd.mipLevelCount = 1;
                dvd.baseArrayLayer = 0; dvd.arrayLayerCount = 4;
                dvd.aspect = WGPUTextureAspect_DepthOnly;
                dv->dummyDepthView = wgpuTextureCreateView(dv->dummyDepth, &dvd);
            }
        }
        if (!dv->shadowSampler) {
            WGPUSamplerDescriptor smp = WGPU_SAMPLER_DESCRIPTOR_INIT;
            smp.addressModeU = WGPUAddressMode_ClampToEdge;
            smp.addressModeV = WGPUAddressMode_ClampToEdge;
            smp.addressModeW = WGPUAddressMode_ClampToEdge;
            smp.magFilter = WGPUFilterMode_Linear;
            smp.minFilter = WGPUFilterMode_Linear;
            smp.mipmapFilter = WGPUMipmapFilterMode_Nearest;
            smp.compare = WGPUCompareFunction_LessEqual;
            smp.maxAnisotropy = 1;
            dv->shadowSampler = wgpuDeviceCreateSampler(dv->device, &smp);
        }
        {
            /* group1：材质 uniform（384B = 96 floats）+ **17 张 sampled 贴图** + 1 sampler +
             * 2 个只读 storage（蒙皮调色板 / morph 增量；plans/19/20/21/22/28）。
             * 绑定布局：0=uniform，1=albedo，2=sampler，3=mr，4=ao，5=normal，6=emissive，7=matcap，8=gradient，
             * 9=clearcoat_normal（旧 8 槽），10..16 = KHR 扩展 7 槽（textures3），17/18 = specular 2 槽（textures4），
             * 19..22 = transmission/volume 4 槽，23 = 蒙皮调色板（只读 storage，Vertex 阶段），
             * 24 = morph target 增量（只读 storage，Vertex 阶段；32B/元素）。
             * 采样纹理总数：group1 17 + group0 shadow/env/irradiance 3 = 20。
             * WebGPU 默认 maxSampledTexturesPerShaderStage=16，gfx 创建 device 时向适配器请求其上限
             * （桌面 GPU 通常 ≥128）；低于 20 的后端会在 bind group 校验时报错。 */
            WGPUBindGroupLayoutEntry e[26] = {};
            e[0].binding = 0; e[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
            e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = 384;
            for (int ti = 1; ti <= 22; ++ti) {
                if (ti == 2) continue;                       /* binding2 = sampler */
                e[ti].binding = (uint32_t)ti;
                e[ti].visibility = WGPUShaderStage_Fragment;
                e[ti].texture.sampleType = WGPUTextureSampleType_Float;
                e[ti].texture.viewDimension = WGPUTextureViewDimension_2D;
            }
            e[2].binding = 2; e[2].visibility = WGPUShaderStage_Fragment;
            e[2].sampler.type = WGPUSamplerBindingType_Filtering;
            /* binding23：蒙皮调色板（joint_count 个列主序 mat4）。Vertex 阶段只读；minBindingSize=64
             * 对应最小调色板（1 关节）；非蒙皮 draw 绑设备级单位 mat4 占位（shader 不读）。 */
            e[23].binding = 23; e[23].visibility = WGPUShaderStage_Vertex;
            e[23].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
            e[23].buffer.minBindingSize = 64;
            /* binding24：morph 增量（MorphDelta = 32B/元素）。Vertex 阶段只读；
             * 非 morph draw 绑设备级 32B 全 0 占位（shader 由 dr.morph0.x==0 提前返回）。 */
            e[24].binding = 24; e[24].visibility = WGPUShaderStage_Vertex;
            e[24].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
            e[24].buffer.minBindingSize = 32;
            /* binding25：通用 3D GPU Instancing 实例数组（InstanceData = 96B/实例）。Vertex 阶段只读；
             * 非合批 draw 绑设备级 96B 占位（dr.scatter.w == 0 时 shader 不读）。 */
            e[25].binding = 25; e[25].visibility = WGPUShaderStage_Vertex;
            e[25].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
            e[25].buffer.minBindingSize = sizeof(Device::InstanceData3D);
            WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT; bd.entryCount = 26; bd.entries = e;
            dv->p3dDrawBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        }
        WGPUBindGroupLayout bl[2] = { dv->p3dCamBgl, dv->p3dDrawBgl };
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pl.bindGroupLayoutCount = 2; pl.bindGroupLayouts = bl;
        dv->p3dPl = wgpuDeviceCreatePipelineLayout(dv->device, &pl);
        /* envmap 天空背景：独立 pipeline layout（只有 group0 camera），全屏三角形。 */
        WGPUBindGroupLayout skyBl[1] = { dv->p3dCamBgl };
        WGPUPipelineLayoutDescriptor spl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        spl.bindGroupLayoutCount = 1; spl.bindGroupLayouts = skyBl;
        dv->p3dSkyPl = wgpuDeviceCreatePipelineLayout(dv->device, &spl);
    }
    if (!dv->p3dShader || !dv->p3dPl) return;
    const int msaa_idx = msaa4 ? 1 : 0;
    if (!dv->skyPipeline[fi][msaa_idx] && dv->p3dSkyPl && dv->p3dShader) {
        WGPUDepthStencilState sky_ds = WGPU_DEPTH_STENCIL_STATE_INIT;
        sky_ds.format = WGPUTextureFormat_Depth32Float;
        sky_ds.depthWriteEnabled = WGPUOptionalBool_False;
        /* Sky is drawn after opaque geometry at z=1: pass only where depth is
         * still cleared (LessEqual), skip pixels already covered. */
        sky_ds.depthCompare = dv->cfg.sky_early_z ? WGPUCompareFunction_LessEqual
                                                  : WGPUCompareFunction_Always;
        WGPUColorTargetState sky_ct = WGPU_COLOR_TARGET_STATE_INIT;
        sky_ct.format = format; sky_ct.writeMask = WGPUColorWriteMask_All; sky_ct.blend = nullptr;
        WGPUVertexState sky_vs = WGPU_VERTEX_STATE_INIT;
        sky_vs.module = dv->p3dShader; sky_vs.entryPoint = SV("vs_sky");
        WGPUFragmentState sky_fs = WGPU_FRAGMENT_STATE_INIT;
        sky_fs.module = dv->p3dShader; sky_fs.entryPoint = SV("fs_sky");
        sky_fs.targetCount = 1; sky_fs.targets = &sky_ct;
        WGPURenderPipelineDescriptor sky_rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        sky_rp.layout = dv->p3dSkyPl;
        sky_rp.vertex = sky_vs;
        sky_rp.fragment = &sky_fs;
        sky_rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        sky_rp.primitive.frontFace = WGPUFrontFace_CCW;
        sky_rp.primitive.cullMode = WGPUCullMode_None;
        sky_rp.depthStencil = &sky_ds;
        sky_rp.multisample.count = msaa4 ? 4u : 1u;
        dv->skyPipeline[fi][msaa_idx] = wgpuDeviceCreateRenderPipeline(dv->device, &sky_rp);
        if (!dv->skyPipeline[fi][msaa_idx]) {
            static bool warned_sky = false;
            if (!warned_sky) {
                warned_sky = true;
                std::print(stderr, "gfx: 天空背景管线创建失败（shader entry vs_sky/fs_sky 缺失）→ 不画 env 天空\n");
            }
        }
    }
    /* ---- 3D 粒子批渲染（plans/28 §4.5）：专用 shader + 实例化 billboard 管线 ----
     * 资源只建一次；管线按 [格式槽][msaa][blend][facing] 懒建（≤16 个）。shader 被
     * MAQUE_SHADER_PARTICLES=OFF 剔除时打印一行原因并跳过粒子批次（其余 3D 照常）。 */
    if (!dv->partShader) {
        const char* wgsl = mq_builtin_shader_text("particles");
        if (!wgsl) {
            static bool warned_part = false;
            if (!warned_part) {
                warned_part = true;
                std::print(stderr, "gfx: 内建 shader 'particles' 不可用 → 3D 粒子不渲染"
                                   "（MAQUE_SHADER_PARTICLES=ON 可编回）\n");
            }
        } else {
            dv->partShader = make_shader(dv->device, wgsl);
        }
        if (dv->partShader) {
            /* group0 binding0：176B per-view globals（vp/view/eye/atmosphere）；
             * shader 的 fog 在 fragment 里读 eye/atmosphere，两阶段都要可见。 */
            WGPUBindGroupLayoutEntry ge = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
            ge.binding = 0; ge.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
            ge.buffer.type = WGPUBufferBindingType_Uniform; ge.buffer.minBindingSize = 176;
            WGPUBindGroupLayoutDescriptor gbd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
            gbd.entryCount = 1; gbd.entries = &ge;
            dv->partGlobalsBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &gbd);
            /* group1：粒子纹理 + sampler（Fragment）。 */
            WGPUBindGroupLayoutEntry te[2] = {};
            te[0].binding = 0; te[0].visibility = WGPUShaderStage_Fragment;
            te[0].texture.sampleType = WGPUTextureSampleType_Float;
            te[0].texture.viewDimension = WGPUTextureViewDimension_2D;
            te[1].binding = 1; te[1].visibility = WGPUShaderStage_Fragment;
            te[1].sampler.type = WGPUSamplerBindingType_Filtering;
            WGPUBindGroupLayoutDescriptor tbd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
            tbd.entryCount = 2; tbd.entries = te;
            dv->partTexBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &tbd);
            if (dv->partGlobalsBgl && dv->partTexBgl) {
                WGPUBindGroupLayout bl[2] = { dv->partGlobalsBgl, dv->partTexBgl };
                WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
                pld.bindGroupLayoutCount = 2; pld.bindGroupLayouts = bl;
                dv->partPl = wgpuDeviceCreatePipelineLayout(dv->device, &pld);
            }
        }
    }
    if (dv->partShader && dv->partPl) {
        /* 实例布局（48B，stepMode=Instance）：pos_size / color / misc 各 float32x4。
         * 无顶点缓冲：4 个角由 @builtin(vertex_index) 生成（TriangleStrip）。 */
        WGPUVertexAttribute pattrs[3] = {};
        pattrs[0].format = WGPUVertexFormat_Float32x4; pattrs[0].offset = 0;  pattrs[0].shaderLocation = 0;
        pattrs[1].format = WGPUVertexFormat_Float32x4; pattrs[1].offset = 16; pattrs[1].shaderLocation = 1;
        pattrs[2].format = WGPUVertexFormat_Float32x4; pattrs[2].offset = 32; pattrs[2].shaderLocation = 2;
        WGPUVertexBufferLayout pvbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        pvbl.stepMode = WGPUVertexStepMode_Instance;
        pvbl.arrayStride = 48;
        pvbl.attributeCount = 3; pvbl.attributes = pattrs;
        for (int blend = 0; blend < 2; ++blend) {
            for (int facing = 0; facing < 2; ++facing) {
                if (dv->partPipeline[fi][msaa_idx][blend][facing]) continue;
                WGPUBlendState pb = WGPU_BLEND_STATE_INIT;
                if (blend == 1) {                         /* additive：src × srcAlpha + dst × 1 */
                    pb.color.srcFactor = WGPUBlendFactor_SrcAlpha;
                    pb.color.dstFactor = WGPUBlendFactor_One;
                } else {                                  /* alpha（multiply 暂按 alpha） */
                    pb.color.srcFactor = WGPUBlendFactor_SrcAlpha;
                    pb.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
                }
                pb.color.operation = WGPUBlendOperation_Add;
                pb.alpha.srcFactor = WGPUBlendFactor_One;
                pb.alpha.dstFactor = blend == 1 ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
                pb.alpha.operation = WGPUBlendOperation_Add;
                WGPUColorTargetState pt = WGPU_COLOR_TARGET_STATE_INIT;
                pt.format = format; pt.writeMask = WGPUColorWriteMask_All; pt.blend = &pb;
                WGPUFragmentState pfrag = WGPU_FRAGMENT_STATE_INIT;
                pfrag.module = dv->partShader; pfrag.entryPoint = SV("fs_particle");
                pfrag.targetCount = 1; pfrag.targets = &pt;
                WGPUVertexState pvert = WGPU_VERTEX_STATE_INIT;
                pvert.module = dv->partShader;
                pvert.entryPoint = SV(facing == 1 ? "vs_particle_y" : "vs_particle");
                pvert.bufferCount = 1; pvert.buffers = &pvbl;
                WGPURenderPipelineDescriptor prp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
                prp.layout = dv->partPl; prp.vertex = pvert; prp.fragment = &pfrag;
                prp.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;
                prp.primitive.frontFace = WGPUFrontFace_CCW;
                prp.primitive.cullMode = WGPUCullMode_None;      /* billboard 双面可见 */
                WGPUDepthStencilState pds = WGPU_DEPTH_STENCIL_STATE_INIT;
                pds.format = WGPUTextureFormat_Depth32Float;
                pds.depthWriteEnabled = WGPUOptionalBool_False;  /* 透明粒子不写深度 */
                pds.depthCompare = WGPUCompareFunction_LessEqual;/* 允许与地面共面 */
                prp.depthStencil = &pds;
                prp.multisample.count = msaa4 ? 4u : 1u;
                dv->partPipeline[fi][msaa_idx][blend][facing] =
                    wgpuDeviceCreateRenderPipeline(dv->device, &prp);
                if (!dv->partPipeline[fi][msaa_idx][blend][facing]) {
                    static bool warned_part_pipe = false;
                    if (!warned_part_pipe) {
                        warned_part_pipe = true;
                        std::print(stderr, "gfx: 粒子管线创建失败（shader entry vs_particle/fs_particle 缺失）→ 粒子批次跳过\n");
                    }
                }
            }
        }
    }
    if (dv->shadowTex && dv->dummyDepthView && dv->shadowSampler) {
        WGPUDepthStencilState sds = WGPU_DEPTH_STENCIL_STATE_INIT;
        sds.format = WGPUTextureFormat_Depth32Float;
        sds.depthWriteEnabled = WGPUOptionalBool_True;
        sds.depthCompare = WGPUCompareFunction_Less;
        /* 顶点布局四套（plans/22 §5.1）：阴影只读 pos / uv0（+布局1 的 color/uv1，+蒙皮的 joints/weights）。
         * 阴影 fragment 要用 uv 采样 albedo 做 MASK alpha test（见 fs_shadow_alpha）。 */
        for (int lay = 0; lay < 4; ++lay) {
            if (dv->shadowPipeline[lay]) continue;
            const bool v1 = (lay == 1 || lay == 3);        /* 布局 1/3：+color@24 / uv1@48 */
            const bool skinned = (lay >= 2);               /* 布局 2/3：+joints/weights（尾部 24B） */
            WGPUVertexAttribute sattrs[6] = {};
            uint32_t sattr_count = 0;
            sattrs[sattr_count].format = WGPUVertexFormat_Float32x3; sattrs[sattr_count].offset = 0; sattrs[sattr_count].shaderLocation = 0;  /* pos */
            ++sattr_count;
            if (v1) {
                /* 布局 v1：阴影 alpha mask 也需要顶点色 alpha 与 TEXCOORD_1（baseColor 贴图可能用 uv1） */
                sattrs[sattr_count].format = WGPUVertexFormat_Float32x4; sattrs[sattr_count].offset = 24; sattrs[sattr_count].shaderLocation = 1;  /* color */
                ++sattr_count;
            }
            sattrs[sattr_count].format = WGPUVertexFormat_Float32x2; sattrs[sattr_count].offset = 40; sattrs[sattr_count].shaderLocation = 2;  /* uv0 */
            ++sattr_count;
            if (v1) {
                sattrs[sattr_count].format = WGPUVertexFormat_Float32x2; sattrs[sattr_count].offset = 48; sattrs[sattr_count].shaderLocation = 3;  /* uv1 */
                ++sattr_count;
            }
            if (skinned) {
                sattrs[sattr_count].format = WGPUVertexFormat_Uint16x4; sattrs[sattr_count].offset = v1 ? 56u : 48u; sattrs[sattr_count].shaderLocation = 5;  /* joints */
                ++sattr_count;
                sattrs[sattr_count].format = WGPUVertexFormat_Float32x4; sattrs[sattr_count].offset = v1 ? 64u : 56u; sattrs[sattr_count].shaderLocation = 6;  /* weights */
                ++sattr_count;
            }
            WGPUVertexBufferLayout svbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
            svbl.stepMode = WGPUVertexStepMode_Vertex;
            svbl.arrayStride = skinned ? (v1 ? 80u : 72u) : (v1 ? 56u : 48u);
            svbl.attributeCount = sattr_count; svbl.attributes = sattrs;
            WGPUVertexState svs = WGPU_VERTEX_STATE_INIT;
            svs.module = dv->p3dShader; svs.entryPoint = SV(kShadowVsEntry[lay]);
            svs.bufferCount = 1; svs.buffers = &svbl;
            /* 阴影 pass 只有深度附件（colorAttachmentCount=0）。WebGPU 允许 fragment 阶段 targetCount=0
             * （无颜色输出、仅用于 discard）：glTF alphaMode=MASK 的镂空几何要靠它执行 alpha test，
             * 否则树叶/栅栏/发卡的投影会是整块实心（R3）。若该后端拒绝零 target，回退 depth-only 并提示。 */
            WGPUFragmentState sfrag = WGPU_FRAGMENT_STATE_INIT;
            sfrag.module = dv->p3dShader; sfrag.entryPoint = SV("fs_shadow_alpha");
            sfrag.targetCount = 0; sfrag.targets = nullptr;
            WGPURenderPipelineDescriptor srp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
            srp.layout = dv->p3dPl;
            srp.vertex = svs;
            srp.fragment = &sfrag;                 /* 首试：depth-only + MASK alpha discard */
            srp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            srp.primitive.frontFace = WGPUFrontFace_CCW;    /* 阴影 pass 不剔面，显式写清 WebGPU 默认 CCW */
            srp.primitive.cullMode = WGPUCullMode_None;
            srp.depthStencil = &sds;
            dv->shadowPipeline[lay] = wgpuDeviceCreateRenderPipeline(dv->device, &srp);
            /* 不透明投影专用纯 depth-only 管线（无 fragment/discard，保留硬件 Early-Z 优化）。 */
            srp.fragment = nullptr;
            dv->shadowOpaquePipeline[lay] = wgpuDeviceCreateRenderPipeline(dv->device, &srp);
            if (!dv->shadowPipeline[lay]) {
                static bool warned_shadow_alpha = false;
                if (!warned_shadow_alpha) {
                    warned_shadow_alpha = true;
                    std::print(stderr, "gfx: 阴影 alpha 管线创建失败（fragment 'fs_shadow_alpha' 或 targetCount=0 不受支持）"
                                       "→ 回退 depth-only 阴影（MASK 镂空材质的投影会变成实心）\n");
                }
                dv->shadowPipeline[lay] = dv->shadowOpaquePipeline[lay];
                dv->shadowOpaquePipeline[lay] = nullptr;
                if (!dv->shadowPipeline[lay]) {
                    static bool warned_shadow_off = false;
                    if (!warned_shadow_off) {
                        warned_shadow_off = true;
                        std::print(stderr, "gfx: depth-only 阴影管线也创建失败（布局 {}，vs_shadow 输出了 varying？）"
                                           "→ 该顶点布局不投阴影\n", lay);
                    }
                }
            }
        }
    }
}

/* 按材质模型 / 透明混合 / 面朝向 / 镜像（负行列式）/ 顶点布局懒创建 3D 管线（plans/19/20/22）。
 * shading_model 直接选择 fragment entry point；cull 由 side 决定（Front 剔背面 / Back 剔正面 / Double 不剔）。
 * mirrored = model 3×3 det<0：镜像变换把三角形绕序从 CCW 翻成 CW → 管线必须显式 frontFace=CW，
 * 否则 WebGPU 默认 CCW 会把正反面判反（side=Front 时正面被剔掉）。
 * layout = 网格顶点布局：0=48B / 1=56B COLOR_0+TEXCOORD_1 / 2=72B 蒙皮 / 3=80B 蒙皮+布局1。 */
WGPURenderPipeline get_material_pipeline(Device* dv, int model, bool blend, int side, bool mirrored,
                                         int layout, bool msaa4, bool wireframe) {
    if (!dv || !dv->p3dShader || !dv->p3dPl) return nullptr;
    model = (model < 0) ? 0 : (model > 11 ? 11 : model);
    side = (side < 0) ? 2 : (side > 2 ? 2 : side);
    layout = (layout < 0 || layout > 3) ? 0 : layout;
    const int b = blend ? 1 : 0;
    const int mir = mirrored ? 1 : 0;
    const int mi = msaa4 ? 1 : 0;
    const int fi = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
    WGPURenderPipeline* cache = wireframe ? &dv->p3dWirePipeline[fi][mi][layout]
                                         : &dv->p3dMatPipeline[fi][mi][model][b][side][mir][layout];
    if (*cache) return *cache;
    WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
    ct.format = dv->p3dFormats[fi]; ct.writeMask = WGPUColorWriteMask_All;
    WGPUBlendState blend_state = WGPU_BLEND_STATE_INIT;
    blend_state.color.srcFactor = WGPUBlendFactor_SrcAlpha;
    blend_state.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend_state.color.operation = WGPUBlendOperation_Add;
    blend_state.alpha.srcFactor = WGPUBlendFactor_One;
    blend_state.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend_state.alpha.operation = WGPUBlendOperation_Add;
    if (blend) ct.blend = &blend_state;
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = blend ? WGPUOptionalBool_False : WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = dv->p3dShader; frag.entryPoint = SV(kMatFsEntry[model]);
    frag.targetCount = 1; frag.targets = &ct;
    /* 顶点布局（plans/22 §5.1）：
     *   layout 0（48B）= pos@0/normal@12/uv0@40（tangent@24 未用），entry vs
     *   layout 1（56B）= +color@24(RGBA)/uv1@48，entry vs1
     *   layout 2（72B）= 布局 0 + joints u16x4@48/weights f32x4@56，entry vs_skin
     *   layout 3（80B）= 布局 1 + joints u16x4@56/weights f32x4@64，entry vs1_skin */
    WGPUVertexAttribute attrs[7] = {};
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0;  attrs[0].shaderLocation = 0;   /* pos */
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12; attrs[1].shaderLocation = 1;   /* normal */
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 40; attrs[2].shaderLocation = 2;   /* uv0 */
    attrs[3].format = WGPUVertexFormat_Float32x4; attrs[3].offset = 24; attrs[3].shaderLocation = 3;   /* color */
    attrs[4].format = WGPUVertexFormat_Float32x2; attrs[4].offset = 48; attrs[4].shaderLocation = 4;   /* uv1 */
    const bool v1 = (layout == 1 || layout == 3);
    const bool skinned = (layout >= 2);
    uint32_t attr_count = v1 ? 5u : 3u;
    uint32_t stride = v1 ? 56u : 48u;
    if (skinned) {
        attrs[attr_count].format = WGPUVertexFormat_Uint16x4;                     /* joints */
        attrs[attr_count].offset = v1 ? 56u : 48u;
        attrs[attr_count].shaderLocation = 5;
        ++attr_count;
        attrs[attr_count].format = WGPUVertexFormat_Float32x4;                    /* weights */
        attrs[attr_count].offset = v1 ? 64u : 56u;
        attrs[attr_count].shaderLocation = 6;
        ++attr_count;
        stride += 24u;
    }
    WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.arrayStride = stride;
    vbl.attributeCount = attr_count;
    vbl.attributes = attrs;
    WGPUVertexState vs = WGPU_VERTEX_STATE_INIT;
    vs.module = dv->p3dShader; vs.entryPoint = SV(kMatVsEntry[layout]);
    vs.bufferCount = 1; vs.buffers = &vbl;
    WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rp.layout = dv->p3dPl; rp.vertex = vs; rp.fragment = &frag;
    rp.primitive.topology = wireframe ? WGPUPrimitiveTopology_LineList : WGPUPrimitiveTopology_TriangleList;
    rp.multisample.count = msaa4 ? 4u : 1u;
    /* WebGPU 约定：frontFace 默认 CCW（glTF 正面的绕序也是 CCW）；负行列式 model 翻转绕序 →
     * 显式改成 CW，让 cullMode 的"正面/背面"语义仍然成立。 */
    rp.primitive.frontFace = mirrored ? WGPUFrontFace_CW : WGPUFrontFace_CCW;
    rp.primitive.cullMode = wireframe ? WGPUCullMode_None
                          : (side == 0) ? WGPUCullMode_Back
                          : (side == 1) ? WGPUCullMode_Front : WGPUCullMode_None;
    rp.depthStencil = &ds;
    WGPURenderPipeline pipe = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    *cache = pipe;
    if (!pipe) {
        if (layout != 0) {
            if (!dv->p3dMatLayoutWarned[layout]) {
                dv->p3dMatLayoutWarned[layout] = true;
                std::print(stderr, "gfx: 顶点布局 {} 管线创建失败（shader entry '{}' 缺失/校验失败）"
                                   "→ vertex_layout={} 的网格不渲染（布局 0 不受影响）\n",
                           layout, kMatVsEntry[layout], layout);
            }
        } else if (!dv->p3dMatWarned[model]) {
            dv->p3dMatWarned[model] = true;
            std::print(stderr, "gfx: 材质模型 '{}' 管线创建失败（shader entry '{}' 缺失/校验失败）→ 该模型不渲染\n",
                       kMatName[model], kMatFsEntry[model]);
        }
    }
    return pipe;
}

/* ==========================================================================
 * 主输出阶段后处理（PostEffect；docs/13 §后处理 / docs/28 F4 面板）
 *
 * 语义：`frame3d.post.enabled != 0` 时，先把场景（shader pass / 3D / 2D）画进一张**中间目标**
 * postSrcTex，再用一个全屏 pass 采样它、按参数出效果写到真正目标。因此：
 *   · 关闭（默认，旧调用方）→ 这条通路完全不参与，输出逐字节不变；
 *   · 开启 → 目标尺寸多一张 RGBA8 纹理 + 一次全屏 draw（RGB 采样，alpha 固定 1）。
 *
 * 中间目标始终是 RGBA8Unorm + CopySrc：transmission 的 scene-color 拷贝、离屏回读、缩放 blit
 * 都从它拿源。色彩空间 = 场景已经成像的**显示空间**（3D 已在自己的 fragment 里做过 ACES+sRGB，
 * 2D/UI 本来就是显示值），所以这里的曝光/ACES 是在成片上再叠一层（F4 调试语义，非 HDR 管线）。
 * ========================================================================== */
struct PostUniform {
    float exposure;              // 0
    int32_t tonemap;             // 4
    int32_t enabled;             // 8
    uint32_t effects;            // 12
    float bloom_intensity;       // 16
    float bloom_threshold;       // 20
    float bloom_radius;          // 24
    float vignette;              // 28
    float aberration;            // 32
    float saturation;            // 36
    float contrast;              // 40
    float grayscale;             // 44
    float resolution[2];         // 48
    float texel[2];              // 56
};
static_assert(sizeof(PostUniform) == 64, "PostUniform 必须与 post/shader.wgsl 的 64B 布局一致");

bool ensure_post_resources(Device* dv) {
    if (dv->postShader && dv->postBgl && dv->postPl && dv->postUbo && dv->postSampler) return true;
    const char* wgsl = mq_builtin_shader_text("post");
    if (!wgsl) {
        if (!dv->postWarned) {
            dv->postWarned = 1;
            std::print(stderr, "gfx: 后处理不可用（内建 shader 'post' 未编入；见 MAQUE_SHADER_POST 开关）→ 本帧跳过 PostEffect\n");
        }
        return false;
    }
    if (!dv->postShader) dv->postShader = make_shader(dv->device, wgsl);
    if (!dv->postShader) return false;
    WGPUBindGroupLayoutEntry e[3] = {};
    e[0].binding = 0; e[0].visibility = WGPUShaderStage_Fragment;
    e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = sizeof(PostUniform);
    e[1].binding = 1; e[1].visibility = WGPUShaderStage_Fragment;
    e[1].texture.sampleType = WGPUTextureSampleType_Float;
    e[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    e[2].binding = 2; e[2].visibility = WGPUShaderStage_Fragment;
    e[2].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bd.entryCount = 3; bd.entries = e;
    dv->postBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 1; pl.bindGroupLayouts = &dv->postBgl;
    dv->postPl = wgpuDeviceCreatePipelineLayout(dv->device, &pl);
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.magFilter = WGPUFilterMode_Linear; sd.minFilter = WGPUFilterMode_Linear;
    sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    sd.addressModeU = WGPUAddressMode_ClampToEdge;
    sd.addressModeV = WGPUAddressMode_ClampToEdge;
    dv->postSampler = wgpuDeviceCreateSampler(dv->device, &sd);
    WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
    ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    ubd.size = sizeof(PostUniform);
    dv->postUbo = wgpuDeviceCreateBuffer(dv->device, &ubd);
    return dv->postBgl && dv->postPl && dv->postSampler && dv->postUbo;
}

/* 场景中间目标（尺寸跟随渲染目标；resize 时重建）。始终带 CopySrc：
 * transmission 的 scene-color 拷贝、离屏回读、缩放 blit 都以它为源。 */
bool ensure_post_source(Device* dv, int32_t w, int32_t h) {
    if (dv->postSrcTex && dv->postSrcView && dv->postW == w && dv->postH == h) return true;
    if (dv->postBg) { wgpuBindGroupRelease(dv->postBg); dv->postBg = nullptr; }
    if (dv->postSrcView) { wgpuTextureViewRelease(dv->postSrcView); dv->postSrcView = nullptr; }
    if (dv->postSrcTex) { wgpuTextureRelease(dv->postSrcTex); dv->postSrcTex = nullptr; }
    dv->postBgView = nullptr;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.mipLevelCount = 1; td.sampleCount = 1;
    dv->postSrcTex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!dv->postSrcTex) return false;
    dv->postSrcView = wgpuTextureCreateView(dv->postSrcTex, nullptr);
    if (!dv->postSrcView) return false;
    dv->postW = w; dv->postH = h;
    return true;
}

static bool ensure_post_pipeline(Device* dv, WGPUTextureFormat format) {
    if (dv->postPipe && dv->postPipeFormat == format) return true;
    if (dv->postPipe) { wgpuRenderPipelineRelease(dv->postPipe); dv->postPipe = nullptr; }
    dv->postPipeFormat = WGPUTextureFormat_Undefined;
    if (!dv->postShader || !dv->postPl) return false;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format; target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = dv->postShader; frag.entryPoint = SV("fs"); frag.targetCount = 1; frag.targets = &target;
    WGPUVertexState vert = WGPU_VERTEX_STATE_INIT;
    vert.module = dv->postShader; vert.entryPoint = SV("vs");
    WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rp.layout = dv->postPl; rp.vertex = vert; rp.fragment = &frag;
    rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    dv->postPipe = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    dv->postPipeFormat = dv->postPipe ? format : WGPUTextureFormat_Undefined;
    return dv->postPipe != nullptr;
}

/* 中间目标 → 真正目标：一次全屏 draw（不读回、不 present）。 */
int32_t apply_post(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                          const mq_renderer_post& p, int32_t w, int32_t h) {
    if (!dv->postSrcView || !target) return -1;
    if (!ensure_post_pipeline(dv, format)) return -2;

    PostUniform u{};
    u.exposure = p.exposure;
    u.tonemap = p.tonemap;
    u.enabled = p.enabled;
    u.effects = p.effects;
    u.bloom_intensity = p.bloom_intensity;
    u.bloom_threshold = p.bloom_threshold;
    u.bloom_radius = p.bloom_radius;
    u.vignette = p.vignette;
    u.aberration = p.aberration;
    u.saturation = p.saturation;
    u.contrast = p.contrast;
    u.grayscale = p.grayscale;
    u.resolution[0] = (float)w; u.resolution[1] = (float)h;
    u.texel[0] = w > 0 ? 1.0F / (float)w : 0.0F;
    u.texel[1] = h > 0 ? 1.0F / (float)h : 0.0F;
    wgpuQueueWriteBuffer(dv->queue, dv->postUbo, 0, &u, sizeof u);

    if (!dv->postBg || dv->postBgView != dv->postSrcView) {
        if (dv->postBg) { wgpuBindGroupRelease(dv->postBg); dv->postBg = nullptr; }
        WGPUBindGroupEntry be[3] = {};
        be[0].binding = 0; be[0].buffer = dv->postUbo; be[0].size = sizeof(PostUniform);
        be[1].binding = 1; be[1].textureView = dv->postSrcView;
        be[2].binding = 2; be[2].sampler = dv->postSampler;
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = dv->postBgl; bgd.entryCount = 3; bgd.entries = be;
        dv->postBg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        if (!dv->postBg) return -3;
        dv->postBgView = dv->postSrcView;
    }

    WGPUTextureView dst = wgpuTextureCreateView(target, nullptr);
    if (!dst) return -4;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    const float black[4] = { 0.0F, 0.0F, 0.0F, 1.0F };
    WGPURenderPassEncoder pass = nullptr;
    begin_pass(enc, dst, WGPULoadOp_Clear, black, &pass);
    wgpuRenderPassEncoderSetPipeline(pass, dv->postPipe);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, dv->postBg, 0, nullptr);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    wgpuTextureViewRelease(dst);
    return 0;
}

}  // namespace maque::gfx
