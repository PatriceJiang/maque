/* maque::gfx 内部共享头：Device / GPU 资源记录 / GfxConfig 与跨编译单元内部函数声明。
 * 原 5,799 行 gfx.cpp 按职责拆分为：
 *   gfx_device.cpp        — WGPU 实例/设备/Surface/Swapchain/回读与 GfxConfig
 *   gfx_pipelines.cpp     — 2D/3D/Shadow/Sky/ViewClear/Particles/Post 管线与深度/MSAA 附件池
 *   gfx_resources.cpp     — 纹理/Cube/RenderTexture/Mesh/UI 动态图集与显存统计
 *   gfx_shader_passes.cpp — 场景全屏 ShaderPass、多通道 ShaderGraph 与 ShaderSprite
 *   gfx_render_3d.cpp     — 3D 视锥剔除、材质/相机缓冲、阴影/主 pass、粒子批与 frame3d 编排
 *   gfx_render_2d.cpp     — 2D 实例化/网格/UiBatcher/Scissor/Alpha Mask 合成
 *   gfx_api.cpp           — mq_renderer_v4 vtable 与 mq_module_query 导出入口 */
#pragma once

#include "maque_ifaces.h"
#if !defined(__EMSCRIPTEN__)
#include "core/module/mq_module.h"
#endif
#include "builtin_shaders.h"
#include "ui_batch.h"
#include "ui_atlas.h"
#include "csm_culling.h"

#include <webgpu/webgpu.h>
#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#else
#include <webgpu/wgpu.h>
#endif
#if defined(__ANDROID__)
#include <android/log.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <print>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define SV(x) WGPUStringView { (x), WGPU_STRLEN }

namespace maque::gfx {

/* ---- 3D/PBR 记录布局守卫（plans/18-pbr-3d.md §2.2）---- */
static_assert(sizeof(mq_renderer_caps) == 36, "mq_renderer_caps 布局漂移");
static_assert(sizeof(mq_renderer_particle) == 48, "mq_renderer_particle 必须为 48B");
static_assert(sizeof(mq_renderer_particle_system) == 32, "mq_renderer_particle_system 必须为 32B");
static_assert(offsetof(mq_renderer_particle, color) == 16, "particle.color 必须在 offset 16");
static_assert(offsetof(mq_renderer_particle, misc) == 32, "particle.misc 必须在 offset 32");
static_assert(offsetof(mq_renderer_particle_system, first) == 16, "particle_system.first 必须在 offset 16");
static_assert(offsetof(mq_renderer_morph, target_count) == sizeof(void*), "morph.target_count 必须在 deltas 之后");
static_assert(sizeof(mq_renderer_submesh) == 12, "mq_renderer_submesh 必须为 12B");
static_assert(offsetof(mq_renderer_submesh, first_index) == 0, "submesh.first_index 必须在 offset 0");
static_assert(offsetof(mq_renderer_submesh, index_count) == 4, "submesh.index_count 必须在 offset 4");
static_assert(offsetof(mq_renderer_submesh, material_slot) == 8, "submesh.material_slot 必须在 offset 8");
static_assert(offsetof(mq_renderer_mesh_gpu, morph) > 0, "mesh_gpu.morph 必须在 bounds 之后");
/* submesh 表为尾部追加字段：旧调用方零初始化（count=0）→ 整网格旧行为。 */
static_assert(offsetof(mq_renderer_mesh_gpu, submeshes) ==
                  offsetof(mq_renderer_mesh_gpu, morph) + sizeof(mq_renderer_morph),
              "mesh_gpu.submeshes 必须紧跟 morph（尾部追加）");
static_assert(offsetof(mq_renderer_mesh_gpu, submesh_count) ==
                  offsetof(mq_renderer_mesh_gpu, submeshes) + sizeof(const mq_renderer_submesh*),
              "mesh_gpu.submesh_count 必须紧跟 submeshes（尾部追加）");
static_assert(sizeof(mq_renderer_view3d) == 184, "mq_renderer_view3d 布局漂移");
static_assert(sizeof(mq_renderer_light) == 64, "mq_renderer_light 布局漂移");
static_assert(sizeof(mq_renderer_pbr_material) == 352, "mq_renderer_pbr_material 布局漂移");
static_assert(sizeof(mq_renderer_environment) == 100, "mq_renderer_environment 布局漂移");
static_assert(sizeof(mq_renderer_post) == 52, "mq_renderer_post 布局漂移");
static_assert(sizeof(mq_renderer_draw3d) == 104, "mq_renderer_draw3d 布局漂移");
static_assert(offsetof(mq_renderer_draw3d, model) == 8, "draw3d.model 必须在 offset 8");
static_assert(offsetof(mq_renderer_draw3d, sort_key) == 88, "draw3d.sort_key 必须在 offset 88");
static_assert(offsetof(mq_renderer_draw3d, skin) == 96, "draw3d.skin 必须在 offset 96");
static_assert(sizeof(mq_renderer_skin) == sizeof(void*) * 2, "mq_renderer_skin 布局漂移");
static_assert(sizeof(mq_renderer_shader_sprite) == 56, "mq_renderer_shader_sprite 布局漂移");
static_assert(offsetof(mq_renderer_shader_sprite, mouse) == 40, "shader_sprite.mouse 必须在 offset 40");
static_assert(sizeof(mq_renderer_render_texture_desc) == 44, "RenderTexture desc 布局漂移");
static_assert(offsetof(mq_renderer_render_texture_desc, clear_color) == 28, "RenderTexture clear_color 偏移漂移");

/* ---- 渲染器统一配置（收口 gfx 侧全部 MAQUE_* 环境变量，设备创建时一次性解析）---- */
struct GfxConfig {
    bool        trace_startup = false;      /* MAQUE_TRACE_STARTUP */
    bool        trace_gpu_alloc = false;    /* MAQUE_TRACE_GPU_ALLOC */
    std::string wgpu_backend;               /* MAQUE_WGPU_BACKEND */
    /* MAQUE_PRESENT_MODE=auto(默认，Mailbox→Fifo)|fifo|mailbox|immediate；
     * MAQUE_VSYNC=0 -> immediate（显式无同步，可能撕裂），=1 -> fifo。 */
    std::string present_mode = "auto";
    bool        render3d_info = false;      /* MAQUE_RENDER3D_INFO != '0' */
    bool        render3d_info_one = false;  /* MAQUE_RENDER3D_INFO[0] == '1' */
    bool        ui_atlas = true;            /* MAQUE_UI_ATLAS (0/off 关闭) */
    int32_t     ui_atlas_size = 1024;       /* MAQUE_UI_ATLAS_SIZE */
    bool        ui_batch = true;            /* MAQUE_UI_BATCH (0/off 关闭) */
    int         trace_batch = 0;            /* MAQUE_TRACE_BATCH (0/1/2) */
    std::string capture_wgpu;               /* MAQUE_CAPTURE_WGPU */
    int         capture_frames = 3;         /* MAQUE_CAPTURE_FRAMES */
    bool        shadow = true;              /* MAQUE_SHADOW (0/off 关闭) */
    float       shadow_range = 120.0F;      /* MAQUE_SHADOW_RANGE (0 = 全场景) */
    int32_t     shadow_cascades = 0;        /* MAQUE_SHADOW_CASCADES (0 = 跟随灯光组件; 1..4 覆盖) */
    int32_t     shadow_res = 0;             /* MAQUE_SHADOW_RES (0 = 跟随灯光组件; 256..2048 覆盖) */
    bool        csm_debug = false;          /* MAQUE_CSM_DEBUG (1 = 级联色彩调试) */
    bool        cull = true;                /* MAQUE_CULL (0/off 关闭) */
    bool        cull_frustum = true;        /* MAQUE_CULL_FRUSTUM */
    bool        cull_distance = true;       /* MAQUE_CULL_DISTANCE */
    bool        cull_small = true;          /* MAQUE_CULL_SMALL */
    bool        cull_occlusion = true;      /* MAQUE_CULL_OCCLUSION */
    bool        cull_shadow = true;         /* MAQUE_CULL_SHADOW */
    bool        cull_hiz = true;            /* MAQUE_CULL_HIZ */
    float       small_cull_px = 0.0F;       /* MAQUE_SMALL_CULL_PX (>0 全局覆盖) */
    bool        cull_info = false;          /* MAQUE_CULL_INFO */
    bool        grass = true;               /* MAQUE_GRASS (0/off 关闭草地渲染) */
    bool        sky_early_z = true;         /* MAQUE_SKY_EARLYZ (0 = 旧：先画天空/Always) */
    bool        skip_3d_clear = true;       /* MAQUE_SKIP_3D_CLEAR (0 = 旧：发车前清屏) */
    bool        refraction_cache = true;    /* MAQUE_REFRACTION_CACHE (0 = 旧：逐帧建 scene color) */
    bool        instancing_3d = true;       /* MAQUE_3D_INSTANCING (0 = 禁用 3D 自动合批) */

    static GfxConfig from_env();
};

/* 渲染器装配耗时诊断（MAQUE_TRACE_STARTUP=1）。 */
struct GfxInitTrace {
    bool on = false;
    std::chrono::steady_clock::time_point t0{};
    std::chrono::steady_clock::time_point last{};

    void begin(bool enabled);
    void mark(const char* name);
};
extern GfxInitTrace g_init_trace;

using GpuInst = BatchInstance;
static_assert(sizeof(GpuInst) == 80, "GpuInst 必须与 WGSL Inst 布局一致（stride 80）");

/* 网格顶点（stride 48B：pos.xy | uv.xy | light.rgba | dark.rgba）。 */
struct MeshVertex { float x, y, u, v, r, g, b, a, d0, d1, d2, d3; };
static_assert(sizeof(MeshVertex) == 48, "MeshVertex 必须与 WGSL 顶点布局一致（stride 48）");
static_assert(offsetof(MeshVertex, r) == 16, "col 必须在 offset 16（location 2）");
static_assert(offsetof(MeshVertex, d0) == 32, "dark 必须在 offset 32（location 3）");

struct Texture {
    WGPUTexture tex = nullptr;
    WGPUTextureView view = nullptr;
    WGPUSampler sampler = nullptr;
    WGPUTextureFormat format = WGPUTextureFormat_RGBA8Unorm;
    uint64_t gpu_bytes = 0;
    int32_t width = 0, height = 0;
    int32_t mips = 1;
    bool cube = false;
    bool render_target = false;
    uint32_t version = 1;
    bool ui_atlas_src = false;
};

/* 每网格 submesh 表上限（create_mesh 校验；渲染侧范围列表也按此定长，避免逐 draw 分配）。 */
inline constexpr uint32_t kMaxSubmeshes = 256;

struct MeshGpu {
    WGPUBuffer vbo = nullptr;
    WGPUBuffer ibo = nullptr;
    WGPUBuffer wire_ibo = nullptr;
    uint32_t index_count = 0;
    uint32_t wire_index_count = 0;
    int32_t vertex_layout = 0;
    uint32_t vertex_stride = 48;
    uint64_t vertex_bytes = 0;
    uint64_t gpu_bytes = 0;
    float bounds_min[3] = { 0.0F, 0.0F, 0.0F };
    float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
    bool has_bounds = false;
    WGPUBuffer morph = nullptr;
    uint32_t morph_targets = 0;
    uint32_t morph_vertices = 0;
    bool morph_normals = false;
    uint64_t morph_bytes = 0;
    /* create_mesh 校验后拷贝的 submesh 表；空 = 旧调用整网格语义（draw3d.submesh_count==0）。 */
    std::vector<mq_renderer_submesh> submeshes;
};

struct ShaderPassGpu {
    WGPUShaderModule frag = nullptr;
    WGPUBindGroupLayout bgl = nullptr;
    WGPUPipelineLayout pl = nullptr;
    struct PipeEntry { WGPUTextureFormat fmt; WGPURenderPipeline pipe; };
    PipeEntry pipes[4] = {};
    int pipe_count = 0;
};

struct ShaderGraphPassGpu {
    WGPUShaderModule frag = nullptr;
    WGPUBindGroupLayout bgl = nullptr;
    WGPUPipelineLayout pl = nullptr;
    struct PipeEntry { WGPUTextureFormat fmt; WGPURenderPipeline pipe; };
    PipeEntry pipes[4] = {};
    int pipe_count = 0;
};

struct Device {
    GfxConfig cfg;
    WGPUInstance instance = nullptr;
    WGPUAdapter  adapter = nullptr;
    WGPUDevice   device = nullptr;
    WGPUQueue    queue = nullptr;
    WGPURenderPipeline solidPipeline = nullptr;
    WGPUBindGroupLayout solidBgl = nullptr; WGPUPipelineLayout solidPl = nullptr; WGPUShaderModule solidShader = nullptr;
    WGPURenderPipeline texPipeline = nullptr;
    WGPUBindGroupLayout texBgl = nullptr; WGPUPipelineLayout texPl = nullptr; WGPUShaderModule texShader = nullptr;
    WGPURenderPipeline meshPipeline[4][2] = {};
    WGPUBindGroupLayout meshBgl = nullptr; WGPUPipelineLayout meshPl = nullptr; WGPUShaderModule meshShader = nullptr;
    WGPUSampler sampler = nullptr;
    WGPUSampler samplerNearest = nullptr;
    std::string backend;
    uint64_t texture_bytes = 0;
    uint64_t buffer_bytes = 0;
    std::vector<Texture*> textures;

    /* ---- UI 动态合图 ---- */
    UiAtlas uiAtlas;
    int32_t uiAtlasTex = -1;
    std::unordered_map<int32_t, AtlasRegion> uiAtlasEntries;
    struct AtlasCopy {
        WGPUTexture src = nullptr;
        int32_t sx = 0, sy = 0, dx = 0, dy = 0, w = 0, h = 0;
    };
    std::vector<AtlasCopy> uiAtlasPending;
    uint32_t last2dBatches = 0;

    /* ---- ShaderSprite 离屏目标 LRU ---- */
    struct SpriteTarget {
        int32_t id = -1;
        int32_t slot = -1;
        int32_t w = 0, h = 0;
        uint64_t used = 0;
    };
    std::vector<SpriteTarget> spriteTargets;
    uint64_t spriteTargetTick = 0;

    /* ---- 直接呈现 Surface / Swapchain / Blit ---- */
    WGPUSurface surface = nullptr;
    WGPUTextureFormat surfaceFormat = WGPUTextureFormat_RGBA8Unorm;
    int32_t surfaceWidth = 0, surfaceHeight = 0;
    WGPUTexture surfaceTex = nullptr;
    WGPUTextureView surfaceView = nullptr;
    bool surfaceCopySrc = false;
    WGPUCompositeAlphaMode surfaceAlphaMode = WGPUCompositeAlphaMode_Auto;
    WGPUTexture blitTex = nullptr;
    WGPUTextureView blitView = nullptr;
    int32_t blitW = 0, blitH = 0;
    WGPUShaderModule blitShader = nullptr;
    WGPUBindGroupLayout blitBgl = nullptr;
    WGPUPipelineLayout blitPl = nullptr;
    WGPURenderPipeline blitPipeline = nullptr;
    WGPUTextureFormat blitPipelineFormat = WGPUTextureFormat_Undefined;
    WGPUSampler blitSampler = nullptr;
    int captureCount = 0;
    WGPUTextureFormat pipelineFormat = WGPUTextureFormat_RGBA8Unorm;

    /* ---- Depth / MSAA 附件缓存池 ---- */
    static constexpr size_t kAttachmentCacheSlots = 8;
    bool msaaChurnWarned = false;
    struct DepthAttachment {
        int32_t w = 0, h = 0;
        WGPUTexture tex = nullptr;
        WGPUTextureView view = nullptr;
        uint64_t used = 0;
    };
    struct MsaaAttachment {
        int32_t w = 0, h = 0;
        WGPUTextureFormat format = WGPUTextureFormat_Undefined;
        int32_t samples = 0;
        WGPUTexture color = nullptr, depth = nullptr;
        WGPUTextureView colorView = nullptr, depthView = nullptr;
        uint64_t used = 0;
    };
    std::vector<DepthAttachment> depthCache;
    std::vector<MsaaAttachment> msaaCache;
    uint64_t attachmentTick = 0;

    /* ---- 每视图独立 3D 相机 & 视口清屏 uniform 槽（支持单帧统一 CommandEncoder 一次 Submit）---- */
    struct ViewCamSlot {
        WGPUBuffer camBuf = nullptr;
        WGPUBindGroup camBg = nullptr;
        WGPUTextureView camBgScene = nullptr;
        int32_t camBgEnv0 = -1, camBgEnv1 = -1, camBgEnv2 = -1, camBgEnv3 = -1;
        bool camBgShadow = false;
        /* Second cached camera bind group for the refraction scene-color
         * texture (pass B). Kept separate from the opaque pass cache. */
        WGPUBindGroup camBgAux = nullptr;
        WGPUTextureView camBgAuxScene = nullptr;
        int32_t camBgAuxEnv0 = -1, camBgAuxEnv1 = -1, camBgAuxEnv2 = -1, camBgAuxEnv3 = -1;
        bool camBgAuxShadow = false;
        WGPUBuffer clearBuf = nullptr;
        WGPUBindGroup clearBg = nullptr;
    };
    static void releaseViewCam(ViewCamSlot& s) {
        if (s.camBg) { wgpuBindGroupRelease(s.camBg); s.camBg = nullptr; }
        if (s.camBgAux) { wgpuBindGroupRelease(s.camBgAux); s.camBgAux = nullptr; }
        if (s.camBuf) { wgpuBufferRelease(s.camBuf); s.camBuf = nullptr; }
        if (s.clearBg) { wgpuBindGroupRelease(s.clearBg); s.clearBg = nullptr; }
        if (s.clearBuf) { wgpuBufferRelease(s.clearBuf); s.clearBuf = nullptr; }
        s.camBgScene = nullptr;
        s.camBgEnv0 = s.camBgEnv1 = s.camBgEnv2 = s.camBgEnv3 = -1;
        s.camBgShadow = false;
        s.camBgAuxScene = nullptr;
        s.camBgAuxEnv0 = s.camBgAuxEnv1 = s.camBgAuxEnv2 = s.camBgAuxEnv3 = -1;
        s.camBgAuxShadow = false;
    }
    std::vector<ViewCamSlot> camViews;
    /* Refraction scene-color copy target, reused across frames (owned). */
    WGPUTexture refractionTex = nullptr;
    WGPUTextureView refractionView = nullptr;
    int32_t refractionW = 0, refractionH = 0;
    WGPUTextureFormat refractionFormat = WGPUTextureFormat_Undefined;
    /* 2D view-clear 复用槽 */
    WGPUBuffer viewClearBuf = nullptr;
    WGPUBindGroup viewClearBg = nullptr;

    /* ---- 逐 draw 材质 uniform / bind group / 蒙皮调色板槽 ---- */
    struct DrawSlot {
        uint64_t key = 0;
        WGPUBuffer ub = nullptr;
        WGPUBuffer skin = nullptr;
        WGPUBindGroup bg = nullptr;
        uint32_t skinBytes = 0;
    };
    static void releaseSlot(DrawSlot& s) {
        if (s.bg) { wgpuBindGroupRelease(s.bg); s.bg = nullptr; }
        if (s.ub) { wgpuBufferRelease(s.ub); s.ub = nullptr; }
        if (s.skin) { wgpuBufferRelease(s.skin); s.skin = nullptr; }
        s.skinBytes = 0;
        s.key = 0;
    }
    std::vector<DrawSlot> shadowDrawSlots;
    std::vector<DrawSlot> mainDrawSlots;

    /* ---- 通用 3D GPU Instancing 资源（group1 binding25） ---- */
    struct InstanceData3D {
        float model[16];
        float base_color[4];
        float emissive[4];
    };
    static_assert(sizeof(InstanceData3D) == 96, "InstanceData3D 必须与 WGSL InstanceData (96B) 一致");
    WGPUBuffer dummyInstBuf = nullptr;
    WGPUBuffer instBuf3d = nullptr;
    uint64_t   instBuf3dCap = 0;
    uint64_t   instBuf3dVer = 0;
    WGPUBuffer shadowInstBuf3d = nullptr;
    uint64_t   shadowInstBuf3dCap = 0;
    uint64_t   shadowInstBuf3dVer = 0;

    int32_t depthCreates = 0, msaaCreates = 0;
    WGPUTexture depthTex = nullptr;
    WGPUTextureView depthView = nullptr;
    int32_t depthW = 0, depthH = 0;
    WGPUTexture msaaTex = nullptr;
    WGPUTextureView msaaView = nullptr;
    WGPUTexture msaaDepthTex = nullptr;
    WGPUTextureView msaaDepthView = nullptr;
    int32_t msaaW = 0, msaaH = 0;
    WGPUTextureFormat msaaFormat = WGPUTextureFormat_Undefined;
    int32_t msaaSamples = 0;
    bool msaa4Probed = false, msaa4Supported = false;

    /* ---- 3D 管线缓存 ---- */
    WGPUTextureFormat p3dFormats[2] = { WGPUTextureFormat_Undefined, WGPUTextureFormat_Undefined };
    int p3dFormatCount = 0;
    int p3dFormatIndex = 0;
    WGPUBindGroupLayout p3dCamBgl = nullptr;
    WGPUBindGroupLayout p3dDrawBgl = nullptr;
    WGPUPipelineLayout p3dPl = nullptr;
    WGPUShaderModule p3dShader = nullptr;
    WGPUPipelineLayout p3dSkyPl = nullptr;
    WGPURenderPipeline skyPipeline[2][2] = {};
    WGPUShaderModule viewClearShader = nullptr;
    WGPUBindGroupLayout viewClearBgl = nullptr;
    WGPUPipelineLayout viewClearPl = nullptr;
    WGPURenderPipeline viewClearPipeline[2][2] = {};
    WGPUTextureFormat viewClearFormat[2][2] = {};
    WGPURenderPipeline p3dMatPipeline[2][2][12][2][3][2][4] = {};
    WGPURenderPipeline p3dWirePipeline[2][2][4] = {};
    bool p3dMatWarned[12] = {};
    int32_t lastRenderMode = -1;
    bool p3dMatLayoutWarned[4] = {};

    /* ---- 阴影与缺省占位资源 ---- */
    WGPUTexture shadowTex = nullptr;
    WGPUTextureView shadowView = nullptr;           /* 2DArray view (4 layers) 供主 pass/草地采样 */
    WGPUTextureView shadowLayerView[4] = {};        /* 每级联独立 2D view 供深度附件写入 */
    int32_t shadowRes = 0;                          /* 当前 shadowTex 边长 */
    WGPUTexture dummyDepth = nullptr;
    WGPUTextureView dummyDepthView = nullptr;
    WGPUSampler shadowSampler = nullptr;
    WGPURenderPipeline shadowPipeline[4] = {};
    WGPURenderPipeline shadowOpaquePipeline[4] = {};
    WGPUBuffer shadowCamBuf = nullptr;
    WGPUBindGroup shadowCamBg = nullptr;
    WGPUBuffer shadowCascadeCamBuf[4] = {};
    WGPUBindGroup shadowCascadeCamBg[4] = {};
    WGPUTexture whiteTex = nullptr;
    WGPUTextureView whiteTexView = nullptr;
    WGPUTexture dummyCubeTex = nullptr;
    WGPUTextureView dummyCubeView = nullptr;
    WGPUTexture neutralNormalTex = nullptr;
    WGPUTextureView neutralNormalView = nullptr;
    WGPUBuffer dummySkinBuf = nullptr;
    WGPUBuffer dummyMorphBuf = nullptr;

    /* ---- 3D 粒子批渲染 ---- */
    WGPUShaderModule partShader = nullptr;
    WGPUBindGroupLayout partGlobalsBgl = nullptr;
    WGPUBindGroupLayout partTexBgl = nullptr;
    WGPUPipelineLayout partPl = nullptr;
    WGPURenderPipeline partPipeline[2][2][2][2] = {};
    WGPUBuffer partInstBuf = nullptr;
    uint64_t partInstCap = 0;
    struct PartGlobals {
        WGPUBuffer buf = nullptr;
        WGPUBindGroup bg = nullptr;
    };
    std::vector<PartGlobals> partViewBufs;
    struct PartBg {
        int32_t tex = -1;
        WGPUTextureView view = nullptr;
        WGPUSampler sampler = nullptr;
        WGPUBindGroup bg = nullptr;
    };
    std::vector<PartBg> partBgs;

    /* ---- 3D 网格与场景 ShaderPass / ShaderGraph ---- */
    std::vector<MeshGpu*> meshes;
    std::vector<ShaderPassGpu*> shaderPasses;
    WGPUShaderModule passVsShader = nullptr;
    std::vector<ShaderGraphPassGpu*> shaderGraphPasses;
    WGPUSampler graphSampler = nullptr;
    WGPUTexture graphDummyTex = nullptr;
    WGPUTextureView graphDummyView = nullptr;

    /* ---- 主输出后处理 PostEffect ---- */
    WGPUShaderModule postShader = nullptr;
    WGPUBindGroupLayout postBgl = nullptr;
    WGPUPipelineLayout postPl = nullptr;
    WGPUSampler postSampler = nullptr;
    WGPURenderPipeline postPipe = nullptr;
    WGPUTextureFormat postPipeFormat = WGPUTextureFormat_Undefined;
    WGPUTexture postSrcTex = nullptr;
    WGPUTextureView postSrcView = nullptr;
    int32_t postW = 0, postH = 0;
    WGPUBuffer postUbo = nullptr;
    WGPUBindGroup postBg = nullptr;
    WGPUTextureView postBgView = nullptr;
    int32_t postWarned = 0;

    /* ---- GPU Hi-Z 深度金字塔（plans/39：Temporal Hi-Z Occlusion Culling）---- */
    WGPUShaderModule hizShader = nullptr;
    WGPUBindGroupLayout hizDepthBgl = nullptr;
    WGPUBindGroupLayout hizMsaaBgl = nullptr;
    WGPUBindGroupLayout hizDownBgl = nullptr;
    WGPUPipelineLayout hizDepthPl = nullptr;
    WGPUPipelineLayout hizMsaaPl = nullptr;
    WGPUPipelineLayout hizDownPl = nullptr;
    WGPUComputePipeline hizDepthPipe = nullptr;
    WGPUComputePipeline hizMsaaPipe = nullptr;
    WGPUComputePipeline hizDownPipe = nullptr;
    WGPUTexture hizTex = nullptr;
    WGPUTextureView hizFullView = nullptr;
    std::vector<WGPUTextureView> hizMipViews;
    std::vector<WGPUBuffer> hizParamBufs;
    int32_t hizW = 0, hizH = 0, hizMips = 0;
    WGPUTexture hizDummyTex = nullptr;
    WGPUTextureView hizDummyView = nullptr;
    bool hizValid = false;
    float prevMainVp[16] = {};
    float prevMainEye[3] = {};

    /* ---- GPU-Driven 3D 草地（plans/39：Compute Culling + LOD0/1/2 + Indirect Draw）---- */
    WGPUShaderModule grassCullShader = nullptr;
    WGPUBindGroupLayout grassCullBgl = nullptr;
    WGPUPipelineLayout grassCullPl = nullptr;
    WGPUComputePipeline grassCullPipe = nullptr;
    WGPUShaderModule grassRenderShader = nullptr;
    WGPUBindGroupLayout grassRenderBgl = nullptr;
    WGPUPipelineLayout grassRenderPl = nullptr;
    WGPURenderPipeline grassMainPipe[2][2] = {};    /* [formatSlot][msaa4] */
    WGPURenderPipeline grassShadowPipe = nullptr;
    WGPUBuffer grassVbo[3] = {};                    /* LOD0/1/2 静态草叶网格 */
    WGPUBuffer grassIbo[3] = {};
    uint32_t grassIndexCount[3] = {};
    struct GrassFieldSlot {
        WGPUBuffer paramsBuf = nullptr;
        WGPUBuffer chunkBuf = nullptr;
        uint64_t chunkCap = 0;
        WGPUBuffer lodBuf[3] = {};
        uint32_t bladeCap = 0;
        WGPUBuffer indirectBuf = nullptr;
        WGPUBindGroup cullBg = nullptr;
        WGPUTextureView cullBgHiz = nullptr;
        WGPUBindGroup renderBg[3] = {};
        uint32_t visibleChunks = 0;
        uint32_t totalChunks = 0;
        uint32_t candidateBlades = 0;
        bool ready = false;
    };
    std::vector<GrassFieldSlot> grassSlots;

    /* ---- 上一帧 3D 剔除/CSM/Hi-Z/草地统计 ---- */
    mq_renderer_cull_stats last3dStats{};
};

template <class P>
inline bool poll(WGPUInstance inst, P ready, int timeout_ms = 20000) {
#if defined(__EMSCRIPTEN__)
    (void)timeout_ms;
    if (inst) wgpuInstanceProcessEvents(inst);
    return ready();
#else
    auto start = std::chrono::steady_clock::now();
    while (!ready()) {
        wgpuInstanceProcessEvents(inst);
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count() > timeout_ms) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
#endif
}

/* ==================== 跨编译单元内部函数声明 ==================== */

/* gfx_device.cpp */
void map_cb(WGPUMapAsyncStatus s, WGPUStringView, void* u1, void*);
WGPUShaderModule make_shader(WGPUDevice dev, const char* wgsl);
int32_t readback_rgba8(Device* dv, WGPUTexture tex, int32_t W, int32_t H, uint8_t* out, uint32_t out_size);
Device* create_device(std::string* out_backend);
void destroy_device(Device* dv);
WGPUBuffer make_ibuf(Device* dv, const std::vector<GpuInst>& v);
void begin_pass(WGPUCommandEncoder enc, WGPUTextureView view, WGPULoadOp load,
                const float bg[4], WGPURenderPassEncoder* out);
int32_t clear_texture(Device* dv, WGPUTexture texture, const float color[4]);
void release_surface_frame(Device* dv);
bool ensure_blit_target(Device* dv, int32_t w, int32_t h);
int32_t acquire_surface(Device* dv);
int32_t blit_to_surface(Device* dv, const mq_renderer_frame3d* f, WGPUTextureView source_view);
void capture_surface(Device* dv, int32_t w, int32_t h);
void* r_create(const char** out_backend);
void r_destroy(void* self);
int32_t r_attach_window(void* self, const mq_renderer_window* win);
int32_t r_resize_surface(void* self, int32_t w, int32_t h);
int32_t r_present(void* self);

/* gfx_pipelines.cpp */
WGPURenderPipeline view_clear_pipeline(Device* dv, WGPUTextureFormat format, bool with_depth, bool msaa4);
void release_2d_pipelines(Device* dv);
void create_2d_pipelines(Device* dv, WGPUTextureFormat format);
void ensure_2d_pipelines(Device* dv, WGPUTextureFormat format);
void release_depth_attachment(Device::DepthAttachment& a);
bool ensure_depth(Device* dv, int32_t w, int32_t h);
void release_msaa_attachment(Device::MsaaAttachment& a);
bool ensure_msaa(Device* dv, int32_t w, int32_t h, WGPUTextureFormat fmt, int32_t samples);
void release_material_pipelines(Device* dv);
void release_sky_pipelines(Device* dv);
bool ensure_shadow_resources(Device* dv, int32_t resolution);
void ensure_3d_pipelines(Device* dv, WGPUTextureFormat format, bool msaa4);
WGPURenderPipeline get_material_pipeline(Device* dv, int model, bool blend, int side, bool mirrored,
                                         int layout, bool msaa4, bool wireframe = false);
bool ensure_post_resources(Device* dv);
bool ensure_post_source(Device* dv, int32_t w, int32_t h);
int32_t apply_post(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                   const mq_renderer_post& post, int32_t w, int32_t h);

/* gfx_resources.cpp */
uint64_t mip_texture_bytes(uint32_t w, uint32_t h, int32_t mips, uint32_t layers, uint32_t bpp);
void ui_atlas_configure(Device* dv);
const AtlasRegion* ui_atlas_region(Device* dv, int32_t id);
void ui_atlas_forget(Device* dv, int32_t id);
void flush_ui_atlas_copies(Device* dv);
void release_texture_resources(Texture* t);
int32_t r_create_texture(void* self, const uint8_t* rgba, int32_t w, int32_t h);
void r_destroy_texture(void* self, int32_t id);
int32_t r_has_texture(void* self, int32_t id);
int32_t r_caps(void* self, mq_renderer_caps* out);
int32_t r_create_texture2(void* self, const mq_renderer_texture_desc* d, int32_t* out_id);
int32_t r_create_render_texture(void* self, const mq_renderer_render_texture_desc* d, int32_t* out_id);
int32_t r_configure_render_texture(void* self, int32_t id, const mq_renderer_render_texture_desc* d);
int32_t r_create_mesh(void* self, const mq_renderer_mesh_gpu* data, int32_t* out_id);
void r_destroy_mesh(void* self, int32_t id);
int32_t r_update_mesh(void* self, int32_t id, const void* vertices, uint64_t vertex_bytes);
uint64_t r_resource_bytes(void* self);
int32_t r_resource_bytes2(void* self, mq_renderer_resource_usage* out);

/* gfx_shader_passes.cpp */
void release_shader_pass(ShaderPassGpu* sp);
void release_shader_graph_pass(ShaderGraphPassGpu* sp);
int32_t r_create_shader_pass(void* self, const char* wgsl, int32_t* out_id);
void r_destroy_shader_pass(void* self, int32_t id);
int32_t render_shader_passes(Device* dv, WGPUTexture target, WGPUTextureFormat fmt,
                             int32_t w, int32_t h, const mq_renderer_frame3d* f);
int32_t r_create_shader_graph_pass(void* self, const char* wgsl, int32_t* out_id);
void r_destroy_shader_graph_pass(void* self, int32_t id);
int32_t r_create_shader_graph_target(void* self, int32_t w, int32_t h, int32_t* out_id);
int32_t render_shader_graphs(Device* dv, WGPUTexture target, WGPUTextureFormat fmt,
                             const mq_renderer_frame3d* f);
uint32_t append_shader_sprite_items(Device* dv, const mq_renderer_frame3d* f,
                                    std::vector<mq_renderer_item>& items);
uint32_t append_shader_graph_sprite_items(Device* dv, const mq_renderer_frame3d* f,
                                          std::vector<mq_renderer_item>& items);

/* gfx_render_3d.cpp */
int32_t render_3d_only(Device* dv, WGPUTexture target, WGPUTextureFormat target_format,
                       const mq_renderer_frame3d* f, bool allow_scene_copy);
int32_t r_render_frame3d(void* self, const mq_renderer_frame3d* f);
int32_t r_render_to_texture(void* self, int32_t id, const mq_renderer_frame3d* f);
int32_t r_read_texture(void* self, int32_t id, uint8_t* out, uint32_t out_size);
int32_t r_last_3d_stats(void* self, mq_renderer_cull_stats* out);

/* gfx_api.cpp */
int32_t r_supports_submesh_materials(void* self);

/* gfx_hiz_grass.cpp */
void release_hiz_grass_resources(Device* dv);
void release_grass_render_pipelines(Device* dv);
void prepare_grass_for_view(Device* dv, WGPUCommandEncoder enc, const mq_renderer_frame3d* f,
                            const mq_renderer_view3d& v, const float vp[16],
                            const CullPlane planes[6], bool allow_hiz,
                            uint32_t* out_chunks_total, uint32_t* out_chunks_vis,
                            uint32_t* out_blades_total);
void draw_grass_main(Device* dv, WGPURenderPassEncoder pass, const mq_renderer_frame3d* f,
                     const mq_renderer_view3d& v, int fi, bool msaa4);
void draw_grass_shadow(Device* dv, WGPURenderPassEncoder spass, const mq_renderer_frame3d* f,
                       const mq_renderer_view3d& v);
bool build_hiz_pyramid(Device* dv, WGPUCommandEncoder enc, int32_t depth_w, int32_t depth_h,
                       WGPUTextureView depth_view, bool msaa4);

/* gfx_render_2d.cpp */
int32_t render_impl(void* self, int32_t TW, int32_t TH,
                    const mq_renderer_view* views, uint32_t nviews,
                    const mq_renderer_item* items, uint32_t count,
                    const mq_renderer_mesh* meshes, uint32_t mesh_count,
                    const mq_renderer_mask* masks, uint32_t mask_count,
                    const float* bg, uint8_t* out, uint32_t out_size,
                    WGPUTexture target = nullptr,
                    WGPUTextureFormat target_format = WGPUTextureFormat_RGBA8Unorm,
                    bool clear_first = true);
int32_t render_2d_layer(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                        const mq_renderer_frame3d* f, bool clear_first);
int32_t r_render_views(void* self, int32_t TW, int32_t TH,
                       const mq_renderer_view* views, uint32_t nviews,
                       const mq_renderer_item* items, uint32_t count,
                       const float* bg, uint8_t* out, uint32_t out_size);
int32_t r_render_mesh_views(void* self, int32_t TW, int32_t TH,
                            const mq_renderer_view* views, uint32_t nviews,
                            const mq_renderer_item* items, uint32_t count,
                            const mq_renderer_mesh* meshes, uint32_t mesh_count,
                            const float* bg, uint8_t* out, uint32_t out_size);
int32_t r_render_ui_views(void* self, int32_t TW, int32_t TH,
                          const mq_renderer_view* views, uint32_t nviews,
                          const mq_renderer_item* items, uint32_t count,
                          const mq_renderer_mesh* meshes, uint32_t mesh_count,
                          const mq_renderer_mask* masks, uint32_t mask_count,
                          const float* bg, uint8_t* out, uint32_t out_size);
uint32_t r_last_2d_batches(void* self);

}  // namespace maque::gfx
