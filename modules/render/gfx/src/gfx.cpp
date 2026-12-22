/* WebGPU 渲染后端：作为插件 .so 实现 DSL 生成的 mq_renderer_v4（maque_ifaces.h）。
 * 仅导出 mq_module_query；运行时经 maque::module(dlopen) 加载。 */
#include "maque_ifaces.h"
#include "core/module/mq_module.h"
#include "builtin_shaders.h"   // 内建 shader 注册表（配置期由流水线生成）
#include "ui_batch.h"          // 2D/UI drawcall 合批（独立类；顺序安全规则见文件头）
#include "ui_atlas.h"          // UI 动态合图（1024² 预分配；与字体图集分开）

#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>   // wgpu-native 扩展：WGPUInstanceExtras（启动期按后端建实例）
#if defined(__ANDROID__)
#include <android/log.h>
#endif

#include <cstdio>
#include <print>
#include <algorithm>   // std::stable_sort（缺它时 clang 会连带把排序 lambda 报成捕获错误，误导性极强）
#include <cstring>
#include <chrono>
#include <thread>
#include <vector>
#include <unordered_map>
#include <cstdlib>
#include <cmath>

namespace maque::gfx {

namespace {

/* 渲染器装配耗时诊断（MAQUE_TRACE_STARTUP=1）：与 runtime 侧同一开关，
 * 把 wgpu 实例/适配器/设备/内建 shader/管线拆开打点，定位"启动慢"在驱动还是编译。 */
struct GfxInitTrace {
    bool on = false;
    std::chrono::steady_clock::time_point t0{};
    std::chrono::steady_clock::time_point last{};

    void begin() {
        const char* e = std::getenv("MAQUE_TRACE_STARTUP");
        on = e && *e && std::strcmp(e, "0") != 0;
        if (!on) return;
        t0 = last = std::chrono::steady_clock::now();
        std::print("[startup][gfx] {:>7.1f} ms  create_device begin\n", 0.0);
    }
    void mark(const char* name) {
        if (!on) return;
        const auto now = std::chrono::steady_clock::now();
        const double total = std::chrono::duration<double, std::milli>(now - t0).count();
        const double step = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        std::print("[startup][gfx] {:>7.1f} ms (+{:>6.1f})  {}\n", total, step, name);
    }
};
GfxInitTrace g_init_trace;

}  // namespace

#define SV(x) WGPUStringView { (x), WGPU_STRLEN }

/* ---- 3D/PBR 记录布局守卫（plans/18-pbr-3d.md §2.2）----
 * 这些记录**不含指针**，尺寸与平台/字长无关 → 可直接 static_assert；
 * C 定义与 WGSL uniform 布局逐字段对齐（M2/M3 的 PBR shader 按此打包）。 */
static_assert(sizeof(mq_renderer_caps) == 36, "mq_renderer_caps 布局漂移（8×int32 + morph_max_targets）");
/* 3D 粒子批（plans/28 §4.4）：两个记录都**不含指针**，可直接按字节断言 ——
 * particle 的 48B 必须与 WGSL 实例缓冲 stride 逐字节一致（gfx 直接 memcpy 上传）。 */
static_assert(sizeof(mq_renderer_particle) == 48, "mq_renderer_particle 必须为 48B（GPU 实例 stride）");
static_assert(sizeof(mq_renderer_particle_system) == 32, "mq_renderer_particle_system 必须为 32B");
static_assert(offsetof(mq_renderer_particle, color) == 16, "particle.color 必须在 offset 16");
static_assert(offsetof(mq_renderer_particle, misc) == 32, "particle.misc 必须在 offset 32");
static_assert(offsetof(mq_renderer_particle_system, first) == 16, "particle_system.first 必须在 offset 16");
/* morph 记录含指针 → 只能断言其前缀偏移（C 头需要完整类型，记录声明在 mesh_gpu 之前）。 */
static_assert(offsetof(mq_renderer_morph, target_count) == sizeof(void*), "morph.target_count 必须在 deltas 之后");
static_assert(offsetof(mq_renderer_mesh_gpu, morph) > 0, "mesh_gpu.morph 必须在尾部");
static_assert(sizeof(mq_renderer_view3d) == 184, "mq_renderer_view3d 布局漂移（view/proj 各 64B + 后段）");
static_assert(sizeof(mq_renderer_light) == 64, "mq_renderer_light 布局漂移");
static_assert(sizeof(mq_renderer_pbr_material) == 352, "mq_renderer_pbr_material 布局漂移（5 贴图槽 + clearcoat + 多材质模型 + 贴图 UV 变换 + uv1_mask + textures3[7] + textures4[2] + transmission 三字段 + diffuse_transmission factor/color + textures6[2] + volume attenuation/multiscatter + textures7[1]）");
static_assert(sizeof(mq_renderer_environment) == 100, "mq_renderer_environment 布局漂移（+analytic studio IBL 参数 + PMREM irradiance + cubemap env/irradiance）");
static_assert(sizeof(mq_renderer_post) == 52,
              "mq_renderer_post 布局漂移（exposure/tonemap + PostEffect：enabled/effects/6 个参数 + 色彩分级 + include_2d）");
static_assert(sizeof(mq_renderer_draw3d) == 104, "mq_renderer_draw3d 布局漂移（model 64B + sort_key u64 + skin）");
static_assert(offsetof(mq_renderer_draw3d, model) == 8, "draw3d.model 必须在 offset 8");
static_assert(offsetof(mq_renderer_draw3d, sort_key) == 88, "draw3d.sort_key 必须在 offset 88");
static_assert(offsetof(mq_renderer_draw3d, skin) == 96, "draw3d.skin 必须在 offset 96（帧索引，-1 = 非蒙皮）");
static_assert(sizeof(mq_renderer_skin) == 16, "mq_renderer_skin 布局漂移（palette 指针 + joint_count）");
static_assert(sizeof(mq_renderer_shader_sprite) == 56,
              "mq_renderer_shader_sprite 布局漂移（shader/z 8B + 中心/半尺寸/旋转/透明度 24B + time/frame 8B + mouse 16B）");
static_assert(offsetof(mq_renderer_shader_sprite, mouse) == 40, "shader_sprite.mouse 必须在 offset 40");
static_assert(sizeof(mq_renderer_render_texture_desc) == 44, "RenderTexture desc 布局漂移");
static_assert(offsetof(mq_renderer_render_texture_desc, clear_color) == 28, "RenderTexture clear_color 偏移漂移");

/* 内建 shader 来自**资产** assets/builtin/shaders/<name>/（不是内联字面量）：
 * 配置期由 cmake/shader_pack.cmake + tools/shader_pack.js 打包成压缩源码（zstd），
 * 这里按名字取（未编入的 shader → NULL，见 MAQUE_SHADER_<NAME>=OFF 的剔除开关）。
 *   solid    —— 无贴图图元（矩形/圆/方块）
 *   textured —— 贴图图元（图集子矩形 + 采样器），uniform 布局与 solid 一致（48B）
 *   mesh     —— 网格图元（逐顶点 pos/uv/color + 索引），uniform 布局同上（48B） */
struct Texture {
    WGPUTexture tex = nullptr;
    WGPUTextureView view = nullptr;
    WGPUSampler sampler = nullptr;                        /* create_texture2 的 filter/wrap（M3 PBR 采样用） */
    WGPUTextureFormat format = WGPUTextureFormat_RGBA8Unorm;
    uint64_t gpu_bytes = 0;                               /* 全 mip / 全 cube 面的资源字节估算 */
    int32_t width = 0, height = 0;
    int32_t mips = 1;                                     /* mip 层数（UI 图集只收 mips==1） */
    bool cube = false;                                    /* kind=1：环境 cube（6 层 + Cube view，第 26 轮） */
    bool render_target = false;                           /* RenderAttachment + TextureBinding + CopySrc */
    /* UI 动态合图的**唯一**准入标记：只有 create_texture2 的 2D RGBA8 路径置位。
     * 字体图集走旧的 create_texture → 永远不进 UI 图集（用户要求两个图集分开）。 */
    bool ui_atlas_src = false;
};

/* 3D 网格（plans/18-pbr-3d.md）：create_mesh 一次性上传，GPU 常驻。
 * 顶点布局（plans/20 §顶点布局 v1 + plans/22 §5.1 蒙皮）：
 *   layout 0（旧，stride 48B）：pos@0 / normal@12 / tangent@24(未用) / uv0@40
 *   layout 1（新，stride 56B）：pos@0 / normal@12 / color@24(RGBA) / uv0@40 / uv1@48
 *   layout 2（蒙皮，stride 72B）：layout 0 + joints u16x4@48 / weights f32x4@56
 *   layout 3（蒙皮，stride 80B）：layout 1 + joints u16x4@56 / weights f32x4@64
 * 管线按 layout 缓存（shader entry：vs / vs1 / vs_skin / vs1_skin）。 */
struct MeshGpu {
    WGPUBuffer vbo = nullptr;
    WGPUBuffer ibo = nullptr;
    WGPUBuffer wire_ibo = nullptr;                        /* F4 wireframe：每三角形展开成 3 条线段 */
    uint32_t wire_index_count = 0;
    uint32_t index_count = 0;
    int32_t vertex_layout = 0;
    uint32_t vertex_stride = 48;                          /* 48/56/72/80（管线内烘焙，绘制时不传） */
    uint64_t vertex_bytes = 0;                            /* update_mesh（CPU morph）按此校验大小 */
    uint64_t gpu_bytes = 0;                               /* vbo + ibo + wire_ibo + morph */
    /* GPU morph target 增量（plans/28 §3）：storage buffer，装配期一次上传、之后只读。
     * 0 target / 创建失败时 morph 为空 → shader 走基础网格（与旧行为逐字节一致）。 */
    WGPUBuffer morph = nullptr;
    uint32_t morph_targets = 0;
    uint32_t morph_vertices = 0;
    bool morph_normals = false;
    uint64_t morph_bytes = 0;
    float bounds_min[3] = { 0, 0, 0 };
    float bounds_max[3] = { 0, 0, 0 };
};

/* ---- 3D 视锥剔除（plans/36）----
 * draw.flags bit29（0x20000000）= runtime 要求按视锥剔除（render.MeshRenderer.frustum_culled）。
 * 用 **世界 AABB**（OBB 8 角点的包围盒）保守测试：不会误剔，只可能多画。
 * `MAQUE_CULL=0` 全局关闭（A/B 像素参考）；`MAQUE_CULL_INFO=1` 每 60 帧打印剔除计数。 */
struct CullPlane { float n[3]; float d; };

static void cull_planes_from_vp(const float* m, CullPlane out[6]) {
    /* 列主序 m：行 r = (m[r], m[4+r], m[8+r], m[12+r])。WebGPU NDC z ∈ [0,1]：
     * 左 = row3+row0，右 = row3-row0，下 = row3+row1，上 = row3-row1，近 = row2，远 = row3-row2。 */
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

static bool draw_outside_frustum(const MeshGpu& mesh, const float* model, const CullPlane planes[6]) {
    float wmin[3] = { 1e30F, 1e30F, 1e30F };
    float wmax[3] = { -1e30F, -1e30F, -1e30F };
    for (int ci = 0; ci < 8; ++ci) {
        const float p[3] = { (ci & 1) ? mesh.bounds_max[0] : mesh.bounds_min[0],
                             (ci & 2) ? mesh.bounds_max[1] : mesh.bounds_min[1],
                             (ci & 4) ? mesh.bounds_max[2] : mesh.bounds_min[2] };
        const float x = model[0] * p[0] + model[4] * p[1] + model[8] * p[2] + model[12];
        const float y = model[1] * p[0] + model[5] * p[1] + model[9] * p[2] + model[13];
        const float z = model[2] * p[0] + model[6] * p[1] + model[10] * p[2] + model[14];
        wmin[0] = std::min(wmin[0], x); wmax[0] = std::max(wmax[0], x);
        wmin[1] = std::min(wmin[1], y); wmax[1] = std::max(wmax[1], y);
        wmin[2] = std::min(wmin[2], z); wmax[2] = std::max(wmax[2], z);
    }
    for (int i = 0; i < 6; ++i) {
        const CullPlane& pl = planes[i];
        /* AABB 正向顶点：沿法线方向最远的点。全部在平面负侧 → 完全在视锥外。 */
        const float px = pl.n[0] >= 0.0F ? wmax[0] : wmin[0];
        const float py = pl.n[1] >= 0.0F ? wmax[1] : wmin[1];
        const float pz = pl.n[2] >= 0.0F ? wmax[2] : wmin[2];
        if (pl.n[0] * px + pl.n[1] * py + pl.n[2] * pz + pl.d < 0.0F) return true;
    }
    return false;
}

/* 场景资源全屏 shader pass（docs/13）：fragment 模块来自场景 .wgsl（**不是**内建 shader），
 * 顶点着色器由引擎提供（全屏三角形）。管线按目标格式懒建（离屏 RGBA8 / swapchain 格式各一份）。 */
struct ShaderPassGpu {
    WGPUShaderModule frag = nullptr;
    WGPUBindGroupLayout bgl = nullptr;
    WGPUPipelineLayout pl = nullptr;
    struct PipeEntry { WGPUTextureFormat fmt; WGPURenderPipeline pipe; };
    PipeEntry pipes[4] = {};
    int pipe_count = 0;
};

/* 场景资源多通道 shader 图的一个阶段（render.ShaderGraph；docs/13 §多通道 shader）：
 * fragment 来自场景 .wgsl（runtime 把 common 源码拼在前面），绑定面固定为
 * group0 binding0 = 64B uniform、binding1..4 = iChannel0..3、binding5 = sampler。
 * 与 ShaderPass 的区别：多了纹理通道，因此每个阶段可以读中间缓冲（含自反馈缓冲）。 */
struct ShaderGraphPassGpu {
    WGPUShaderModule frag = nullptr;
    WGPUBindGroupLayout bgl = nullptr;
    WGPUPipelineLayout pl = nullptr;
    struct PipeEntry { WGPUTextureFormat fmt; WGPURenderPipeline pipe; };
    PipeEntry pipes[4] = {};
    int pipe_count = 0;
};

struct Device {
    WGPUInstance instance = nullptr;
    WGPUAdapter  adapter = nullptr;
    WGPUDevice   device = nullptr;
    WGPUQueue    queue = nullptr;
    WGPURenderPipeline solidPipeline = nullptr;
    WGPUBindGroupLayout solidBgl = nullptr; WGPUPipelineLayout solidPl = nullptr; WGPUShaderModule solidShader = nullptr;
    WGPURenderPipeline texPipeline = nullptr;
    WGPUBindGroupLayout texBgl = nullptr; WGPUPipelineLayout texPl = nullptr; WGPUShaderModule texShader = nullptr;
    /* 网格管线：[混合模式 0..3][pma 0/1]。预乘 alpha 与直通 alpha 的混合方程不同
     * （spine 图集默认 pma: true），所以同一混合模式要两份。 */
    WGPURenderPipeline meshPipeline[4][2] = {};
    WGPUBindGroupLayout meshBgl = nullptr; WGPUPipelineLayout meshPl = nullptr; WGPUShaderModule meshShader = nullptr;
    WGPUSampler sampler = nullptr;
    WGPUSampler samplerNearest = nullptr;      /* 字形/像素画：nearest */
    std::string backend;
    /* 存活 GPU 资源的字节估算（docs/29 内存域 texture/gpu 的单一来源）：
     *   texture_bytes = 所有 Texture（含字形/ImGui 图集、RenderTexture、env cube）
     *   buffer_bytes  = 所有 MeshGpu（顶点 + 索引 + wire 索引）
     * 旧 resource_bytes = 两者之和（ABI 语义不变）。 */
    uint64_t texture_bytes = 0;
    uint64_t buffer_bytes = 0;
    std::vector<Texture*> textures;
    /* ---- UI 动态合图（ui_atlas.h）：预分配 1024²，只收 UI 图片贴图（create_texture2）----
     * 图集纹理本身也是 dv->textures 的一项（句柄 = uiAtlasTex），批次直接按普通带纹理图元绑定。
     * uiAtlasEntries: 源贴图句柄 → 图集区域（含 1px 外扩边；UV 重映射用内容矩形）。
     * uiAtlasPending: 本帧新打包所需的 GPU 拷贝，渲染命令缓冲**之前**单独提交（同一缓冲里
     * 既写又采样同一纹理会触发 WebGPU usage 冲突）。 */
    UiAtlas uiAtlas;
    int32_t uiAtlasTex = -1;
    std::unordered_map<int32_t, AtlasRegion> uiAtlasEntries;
    struct AtlasCopy {
        WGPUTexture src = nullptr;
        int32_t sx = 0, sy = 0, dx = 0, dy = 0, w = 0, h = 0;
    };
    std::vector<AtlasCopy> uiAtlasPending;
    uint32_t last2dBatches = 0;           /* 上次 2D 提交的批次总数（runtime 的 draw 统计口径） */
    /* shader 精灵（render.ShaderSprite）的离屏目标：每个精灵一张 RGBA8，尺寸跟随消费目标的像素。
     * 句柄是 dv->textures 的下标（2D 合成走既有「带纹理矩形」通路，纹理查找/绑定无需特判）。
     * 同一帧里精灵可能被画到尺寸不同的目标（主目标 zoom≠1 + 某张 RenderTexture），
     * 所以按 (精灵序号, w, h) 各留一份、LRU 复用 —— 否则两个目标交替会每帧重建纹理。 */
    struct SpriteTarget {
        int32_t id = -1;                 /* dv->textures 下标 */
        int32_t slot = -1;               /* 精灵在本帧列表里的序号 */
        int32_t w = 0, h = 0;
        uint64_t used = 0;               /* LRU 时间戳 */
    };
    std::vector<SpriteTarget> spriteTargets;
    uint64_t spriteTargetTick = 0;
    /* ---- 直接呈现（plans/18-pbr-3d.md §4.1）：attach_window 成功后非空（M1）---- */
    WGPUSurface surface = nullptr;
    WGPUTextureFormat surfaceFormat = WGPUTextureFormat_RGBA8Unorm;
    int32_t surfaceWidth = 0, surfaceHeight = 0;
    WGPUTexture surfaceTex = nullptr;              /* 本帧从 swapchain acquire 的纹理 */
    WGPUTextureView surfaceView = nullptr;
    bool surfaceCopySrc = false;                   /* surface caps 允许 CopySrc → 可抓直呈帧（CI 像素断言） */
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
    int  captureCount = 0;
    WGPUTextureFormat pipelineFormat = WGPUTextureFormat_RGBA8Unorm;  /* 2D 管线当前目标格式 */
    /* ---- M2 3D 基础：depth + unlit3d 管线（plans/18-pbr-3d.md §4.2）---- */
    /* depth/MSAA 附件按 `(w,h[,fmt,samples])` 缓存（最多 kAttachmentCacheSlots 组）。
     * 旧实现只有一组槽位：RenderTexture（128²）与主目标（320×240）交替时每帧互相驱逐，
     * 每帧创建/销毁 depth（bug 004）。除了 GPU churn，wgpu-native 在未 poll 的直呈路径上
     * 会推迟释放被销毁纹理 → 进程内存随帧数增长。缓存命中后同一尺寸只建一次。
     * 槽位 8：每张 RenderTexture 现在可以各自决定 MSAA（frame3d.msaa_samples 逐次提交生效），
     * 一组附件槽位对应一个 (尺寸,样本数) 组合 → 需要 1 个主目标 + 各 RT 尺寸。RT 越多、尺寸越杂
     * 越容易驱逐重建（每槽 = color+depth 各 w·h·4B·samples），故超出时 ensure_msaa 打印一次提示，
     * 让"把多张 RT 统一到同一尺寸"或关掉部分 msaa 成为可见的优化建议。 */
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
    /* 每帧复用的 uniform 载体：相机块（944B：+atmosphere 雾/tonemap）与 view-clear 色（16B）。
     * 直呈路径没有 readback 的 poll，逐帧 create/release 的 wgpu 对象会堆在延迟销毁队列；
     * 复用同一个 buffer（queue.writeBuffer 按提交顺序生效，前帧命令先执行）即可消除这份 churn。 */
    WGPUBuffer camBuf = nullptr;
    WGPUBuffer viewClearBuf = nullptr;
    /* 与上面两个持久 buffer 配套的 bind group（key = scene color / env 句柄 / 阴影开关）。 */
    WGPUBindGroup camBg = nullptr;
    WGPUTextureView camBgScene = nullptr;
    int32_t camBgEnv0 = -1, camBgEnv1 = -1, camBgEnv2 = -1;
    bool camBgShadow = false;
    WGPUBindGroup viewClearBg = nullptr;
    /* 逐 draw 的材质 uniform（336B）+ bind group + 蒙皮调色板：按 draw 下标缓存，
     * key = 材质贴图句柄 + 蒙皮关节数。draw 顺序/材质不变时只写 buffer，不再每帧 create/release。 */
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
    std::vector<DrawSlot> shadowDrawSlots;   /* 阴影 depth pass */
    std::vector<DrawSlot> mainDrawSlots;     /* 主 3D pass */
    int32_t depthCreates = 0, msaaCreates = 0;   // MAQUE_TRACE_GPU_ALLOC 诊断
    /* 当前选中的附件（DepthAttachment/MsaaAttachment 的别名，不拥有资源）。 */
    WGPUTexture depthTex = nullptr;
    WGPUTextureView depthView = nullptr;
    int32_t depthW = 0, depthH = 0;
    /* MSAA（M6）：4x 颜色/深度附件 + resolve 到目标纹理；按尺寸/格式/样本数缓存。
     * 设备不支持 4x 时 ensure_msaa 失败 → 自动回退 1x（不改变旧输出）。 */
    WGPUTexture msaaTex = nullptr;
    WGPUTextureView msaaView = nullptr;
    WGPUTexture msaaDepthTex = nullptr;
    WGPUTextureView msaaDepthView = nullptr;
    int32_t msaaW = 0, msaaH = 0;
    WGPUTextureFormat msaaFormat = WGPUTextureFormat_Undefined;
    int32_t msaaSamples = 0;
    bool msaa4Probed = false, msaa4Supported = false;
    /* 3D 材质管线按**目标格式**各缓存一套（最多 2 种）：RenderTexture 是 RGBA8Unorm、
     * 主 surface 可能是 BGRA8Unorm；旧实现单槽会在 RT/主 pass 之间每帧释放重建全部管线。 */
    WGPUTextureFormat p3dFormats[2] = { WGPUTextureFormat_Undefined, WGPUTextureFormat_Undefined };
    int p3dFormatCount = 0;
    int p3dFormatIndex = 0;
    WGPUBindGroupLayout p3dCamBgl = nullptr;
    WGPUBindGroupLayout p3dDrawBgl = nullptr;
    WGPUPipelineLayout p3dPl = nullptr;
    WGPUShaderModule p3dShader = nullptr;
    WGPUPipelineLayout p3dSkyPl = nullptr;       /* envmap 天空背景：仅 group0（camera） */
    WGPURenderPipeline skyPipeline[2][2] = {};   /* [格式槽][msaa4]：0=1x、1=4x（MSAA 需独立管线） */
    WGPUShaderModule viewClearShader = nullptr;
    WGPUBindGroupLayout viewClearBgl = nullptr;
    WGPUPipelineLayout viewClearPl = nullptr;
    WGPURenderPipeline viewClearPipeline[2][2] = {};       /* [with_depth][msaa4] */
    WGPUTextureFormat viewClearFormat[2][2] = {};
    /* 多材质模型管线：[shading_model 0..11][blend 0/1][cull 0..2][mirrored 0/1][layout 0..3]，按需创建。
     * 10/11 是 F4 内部 solid/wireframe 入口，不是场景材质模型。wireframe 另用 LineList 管线缓存。
     * mirrored = model 3×3 行列式 < 0（镜像缩放的 glTF 节点）：镜像把三角形绕序翻成 CW，
     * 而 WebGPU 的 frontFace 默认是 CCW，不做补偿时 side=Front 的材质会把正面剔掉/显示背面。
     * layout = 网格顶点布局（0=48B / 1=56B / 2=72B 蒙皮 / 3=80B 蒙皮+布局1），
     *          对应 shader entry vs / vs1 / vs_skin / vs1_skin。 */
    WGPURenderPipeline p3dMatPipeline[2][2][12][2][3][2][4] = {};   /* [格式槽][msaa4][model][blend][side][mir][layout] */
    WGPURenderPipeline p3dWirePipeline[2][2][4] = {};               /* [格式槽][msaa4][layout] */
    bool p3dMatWarned[12] = {};
    int32_t lastRenderMode = -1;                                 /* 诊断：仅在模式变化时打印 */
    bool p3dMatLayoutWarned[4] = {};      /* layout 级（vs/vs1/vs_skin/vs1_skin 缺失）只告警一次 */
    /* M5c 方向光阴影：1024² depth map + comparison sampler + 1×1 深度占位（避免同 pass 同纹理读写） */
    WGPUTexture shadowTex = nullptr;
    WGPUTextureView shadowView = nullptr;
    WGPUTexture dummyDepth = nullptr;
    WGPUTextureView dummyDepthView = nullptr;
    WGPUSampler shadowSampler = nullptr;
    /* 阴影管线按顶点布局四套（深度 pass 只读 pos/uv/color/uv1 + 蒙皮的 joints/weights）：
     * stride 48 / 56 / 72 / 80（plans/22 §5.1）。 */
    WGPURenderPipeline shadowPipeline[4] = {};
    WGPUBuffer shadowCamBuf = nullptr;
    WGPUBindGroup shadowCamBg = nullptr;
    /* PBR 贴图缺省：1×1 白纹理（材质没给 albedo 贴图时绑定它，基色乘 1） */
    WGPUTexture whiteTex = nullptr;
    WGPUTextureView whiteTexView = nullptr;
    /* env cube 缺省占位：1×1×6 白（Cube view），env_cubemap 缺失时绑定，shader 由 cam.env4.x=0 跳过采样 */
    WGPUTexture dummyCubeTex = nullptr;
    WGPUTextureView dummyCubeView = nullptr;
    /* 法线贴图缺省：1×1 中性法线 (0.5,0.5,1) → 解码 (0,0,1)，不扰动几何法线 */
    WGPUTexture neutralNormalTex = nullptr;
    WGPUTextureView neutralNormalView = nullptr;
    /* group1 binding23 缺省调色板：64B 单位 mat4。非蒙皮 draw（及调色板非法时）绑它 ——
     * shader 的 skin 入口不读它，但 bind group 必须始终有合法的只读 storage 绑定。 */
    WGPUBuffer dummySkinBuf = nullptr;
    /* group1 binding24 缺省 morph 增量：32B 全 0（一个 MorphDelta）。非 morph draw 绑它 ——
     * shader 由 dr.morph0.x == 0 提前返回，但 bind group 必须始终有合法的只读 storage 绑定。 */
    WGPUBuffer dummyMorphBuf = nullptr;
    /* ---- 3D 粒子批渲染（plans/28 §4.5）----
     * 专用 shader（assets/builtin/shaders/particles/）+ 实例化 billboard 管线：
     * 每粒子 48B 实例数据（3×float32x4），顶点由 @builtin(vertex_index) 生成 4 角。
     * group0 = 176B per-view globals（vp/view/eye/atmosphere），group1 = 纹理 + sampler。 */
    WGPUShaderModule partShader = nullptr;
    WGPUBindGroupLayout partGlobalsBgl = nullptr;
    WGPUBindGroupLayout partTexBgl = nullptr;
    WGPUPipelineLayout partPl = nullptr;
    /* [格式槽 0..1][msaa 0/1][blend 0=alpha/1=additive][facing 0=view-plane/1=Y-locked] */
    WGPURenderPipeline partPipeline[2][2][2][2] = {};
    WGPUBuffer partInstBuf = nullptr;                     /* grow-only 实例缓冲（48B × N） */
    uint64_t partInstCap = 0;                             /* 字节容量 */
    struct PartGlobals {
        WGPUBuffer buf = nullptr;                         /* 176B per-view（vp/view/eye/atmos） */
        WGPUBindGroup bg = nullptr;
    };
    std::vector<PartGlobals> partViewBufs;                /* 每视图一份（多视图不能共用） */
    struct PartBg {
        int32_t tex = -1;
        WGPUTextureView view = nullptr;
        WGPUSampler sampler = nullptr;
        WGPUBindGroup bg = nullptr;
    };
    std::vector<PartBg> partBgs;                          /* 纹理句柄 → bind group（id 不复用，安全） */
    /* ---- 3D GPU 资源（plans/18-pbr-3d.md §4.3）---- */
    std::vector<MeshGpu*> meshes;
    /* ---- 场景资源全屏 shader pass（docs/13）---- */
    std::vector<ShaderPassGpu*> shaderPasses;   /* 槽位 = ABI 句柄（destroy 后保留 nullptr） */
    WGPUShaderModule passVsShader = nullptr;    /* 引擎提供的全屏三角形 VS（所有 pass 共用） */
    /* ---- 场景资源多通道 shader 图（docs/13 §多通道 shader）---- */
    std::vector<ShaderGraphPassGpu*> shaderGraphPasses;   /* 槽位 = ABI 句柄（destroy 后保留 nullptr） */
    WGPUSampler graphSampler = nullptr;                   /* nearest + clamp（float32 纹理不可过滤） */
    WGPUTexture graphDummyTex = nullptr;                  /* 未绑定通道的 1×1 占位（RGBA32F 0） */
    WGPUTextureView graphDummyView = nullptr;
    /* ---- 主输出阶段后处理 PostEffect（docs/13 §后处理；docs/28 F4）----
     * frame3d.post.enabled=1 时：场景先画进 postSrcTex（RGBA8），再由一个全屏 pass 采样它写出到
     * 真正目标（swapchain / 离屏回读纹理 / 缩放中间目标）。关闭时完全不建这些资源 →
     * 旧调用方（post 全 0）逐字节不变。 */
    WGPUShaderModule postShader = nullptr;      /* 内建 shader "post" */
    WGPUBindGroupLayout postBgl = nullptr;
    WGPUPipelineLayout postPl = nullptr;
    WGPUSampler postSampler = nullptr;          /* linear + clamp */
    WGPURenderPipeline postPipe = nullptr;      /* 按目标格式缓存（RGBA8 / BGRA8 …） */
    WGPUTextureFormat postPipeFormat = WGPUTextureFormat_Undefined;
    WGPUTexture postSrcTex = nullptr;           /* 场景渲染的中间目标 */
    WGPUTextureView postSrcView = nullptr;
    int32_t postW = 0, postH = 0;
    WGPUBuffer postUbo = nullptr;               /* 64B PostUniform（每帧写入） */
    WGPUBindGroup postBg = nullptr;             /* 复用；纹理视图变化（resize）才重建 */
    WGPUTextureView postBgView = nullptr;
    int32_t postWarned = 0;                     /* 1 = 已提示"后处理不可用"（shader 被剔除等） */
};

template <class P>
static bool poll(WGPUInstance inst, P ready, int timeout_ms = 20000) {
    auto start = std::chrono::steady_clock::now();
    while (!ready()) {
        wgpuInstanceProcessEvents(inst);
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count() > timeout_ms) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
}
static void on_uncaptured(WGPUDevice const*, WGPUErrorType type, WGPUStringView msg, void*, void*) {
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_ERROR, "maque-gfx", "wgpu error %d: %.*s",
                        (int)type, (int)msg.length, msg.data ? msg.data : "");
#endif
    std::print(stderr, "[wgpu] error {}: {:.{}}\n", (int)type, msg.data ? msg.data : "", (int)msg.length);
}
/* 适配器请求是异步的：`done` 在**任何**状态（成功/失败）都置位。
 * 只等 adapter 非空会在"后端不可用"时白等到超时（默认 20s），启动直接假死。 */
struct AdapterWait {
    WGPUAdapter adapter = nullptr;
    bool done = false;
};
static void req_adapter_cb(WGPURequestAdapterStatus s, WGPUAdapter a, WGPUStringView, void* u1, void*) {
    auto* w = (AdapterWait*)u1;
    if (s == WGPURequestAdapterStatus_Success) w->adapter = a;
    w->done = true;
}
static void req_device_cb(WGPURequestDeviceStatus s, WGPUDevice d, WGPUStringView, void* u1, void*) {
    if (s == WGPURequestDeviceStatus_Success) *(WGPUDevice*)u1 = d;
}
static void map_cb(WGPUMapAsyncStatus s, WGPUStringView, void* u1, void*) { *(WGPUMapAsyncStatus*)u1 = s; }

static WGPUShaderModule make_shader(WGPUDevice dev, const char* wgsl) {
    WGPUShaderSourceWGSL src = WGPU_SHADER_SOURCE_WGSL_INIT;
    src.code = SV(wgsl);
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &src.chain;
    /* 注意：该 wgpu-native 构建未实现 wgpuShaderModuleGetCompilationInfo（会 panic），
     * 故不主动取编译信息；着色器错误经 uncapturedErrorCallback 报告。 */
    return wgpuDeviceCreateShaderModule(dev, &smd);
}

/* 释放一个场景全屏 pass 的 GPU 对象（槽位由调用方决定是否保留）。 */
static WGPURenderPipeline view_clear_pipeline(Device* dv, WGPUTextureFormat format,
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

static void release_shader_pass(ShaderPassGpu* sp) {
    if (!sp) return;
    for (int i = 0; i < sp->pipe_count; ++i)
        if (sp->pipes[i].pipe) wgpuRenderPipelineRelease(sp->pipes[i].pipe);
    if (sp->pl) wgpuPipelineLayoutRelease(sp->pl);
    if (sp->bgl) wgpuBindGroupLayoutRelease(sp->bgl);
    if (sp->frag) wgpuShaderModuleRelease(sp->frag);
    delete sp;
}

static void release_shader_graph_pass(ShaderGraphPassGpu* sp) {
    if (!sp) return;
    for (int i = 0; i < sp->pipe_count; ++i)
        if (sp->pipes[i].pipe) wgpuRenderPipelineRelease(sp->pipes[i].pipe);
    if (sp->pl) wgpuPipelineLayoutRelease(sp->pl);
    if (sp->bgl) wgpuBindGroupLayoutRelease(sp->bgl);
    if (sp->frag) wgpuShaderModuleRelease(sp->frag);
    delete sp;
}

/* ---- 2D 管线：按**目标格式**创建/重建（plans/18-pbr-3d.md §4.1）------------
 * 直接呈现时目标 = swapchain 纹理（格式可能是 BGRA8/SRGB），离屏/截图 = RGBA8Unorm。
 * 管线状态（blend/topology）与格式无关，随格式变化的只有 ColorTargetState.format；
 * 切换目标格式时释放重建（最多两套，只在 attach/首次离屏发生，不在热循环里）。 */
static void release_2d_pipelines(Device* dv) {
    if (dv->solidPipeline) { wgpuRenderPipelineRelease(dv->solidPipeline); dv->solidPipeline = nullptr; }
    if (dv->texPipeline) { wgpuRenderPipelineRelease(dv->texPipeline); dv->texPipeline = nullptr; }
    for (int b = 0; b < 4; ++b)
        for (int p = 0; p < 2; ++p)
            if (dv->meshPipeline[b][p]) { wgpuRenderPipelineRelease(dv->meshPipeline[b][p]); dv->meshPipeline[b][p] = nullptr; }
}

static void create_2d_pipelines(Device* dv, WGPUTextureFormat format) {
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
                    mb.color.srcFactor = WGPUBlendFactor_One; mb.color.dstFactor = WGPUBlendFactor_One;
                } else {                                    /* normal（含 multiply/screen 的回退，见 render_impl） */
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
static void ensure_2d_pipelines(Device* dv, WGPUTextureFormat format) {
    if (dv->pipelineFormat == format) return;
    create_2d_pipelines(dv, format);
}

/* ---- M2 3D 基础（plans/18-pbr-3d.md §4.2）：depth 纹理 / unlit3d 管线 / 离屏回读 ---- */
static void release_depth_attachment(Device::DepthAttachment& a) {
    if (a.view) { wgpuTextureViewRelease(a.view); a.view = nullptr; }
    if (a.tex) { wgpuTextureRelease(a.tex); a.tex = nullptr; }
}

static bool ensure_depth(Device* dv, int32_t w, int32_t h) {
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
    td.usage = WGPUTextureUsage_RenderAttachment;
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
    if (const char* trace = std::getenv("MAQUE_TRACE_GPU_ALLOC"); trace && *trace && std::strcmp(trace, "0") != 0)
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

static void release_msaa_attachment(Device::MsaaAttachment& a) {
    if (a.colorView) { wgpuTextureViewRelease(a.colorView); a.colorView = nullptr; }
    if (a.depthView) { wgpuTextureViewRelease(a.depthView); a.depthView = nullptr; }
    if (a.color) { wgpuTextureRelease(a.color); a.color = nullptr; }
    if (a.depth) { wgpuTextureRelease(a.depth); a.depth = nullptr; }
}

/* MSAA 附件：颜色（目标格式）+ 深度（Depth32Float）都必须是相同 sampleCount，且 resolve target
 * 由调用方（render_3d_only）指向真正要读/呈现的目标纹理。任一步失败返回 false → 调用方回退 1x。 */
static bool ensure_msaa(Device* dv, int32_t w, int32_t h, WGPUTextureFormat fmt, int32_t samples) {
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
    dd.usage = WGPUTextureUsage_RenderAttachment;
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
    if (const char* trace = std::getenv("MAQUE_TRACE_GPU_ALLOC"); trace && *trace && std::strcmp(trace, "0") != 0)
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

static void release_material_pipelines(Device* dv) {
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

static void release_sky_pipelines(Device* dv) {
    for (int fi = 0; fi < 2; ++fi)
        for (int mi = 0; mi < 2; ++mi) {
            if (dv->skyPipeline[fi][mi]) wgpuRenderPipelineRelease(dv->skyPipeline[fi][mi]);
            dv->skyPipeline[fi][mi] = nullptr;
        }
}

static void ensure_3d_pipelines(Device* dv, WGPUTextureFormat format, bool msaa4) {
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
            dv->p3dFormats[0] = format;
            dv->p3dFormatCount = 1;
            fi = 0;
        }
    }
    dv->p3dFormatIndex = fi;
    const bool have_res = dv->p3dShader && dv->p3dPl && dv->p3dCamBgl && dv->p3dDrawBgl;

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
            e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = 944;
            e[1].binding = 1; e[1].visibility = WGPUShaderStage_Fragment;
            e[1].texture.sampleType = WGPUTextureSampleType_Depth;
            e[1].texture.viewDimension = WGPUTextureViewDimension_2D;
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
        if (!dv->shadowTex) {
            WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
            td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
            td.dimension = WGPUTextureDimension_2D;
            td.size = WGPUExtent3D{ 1024, 1024, 1 };
            td.format = WGPUTextureFormat_Depth32Float;
            td.mipLevelCount = 1; td.sampleCount = 1;
            dv->shadowTex = wgpuDeviceCreateTexture(dv->device, &td);
            if (dv->shadowTex) dv->shadowView = wgpuTextureCreateView(dv->shadowTex, nullptr);
        }
        if (!dv->dummyDepth) {
            WGPUTextureDescriptor dtd = WGPU_TEXTURE_DESCRIPTOR_INIT;
            dtd.usage = WGPUTextureUsage_TextureBinding;
            dtd.dimension = WGPUTextureDimension_2D;
            dtd.size = WGPUExtent3D{ 1, 1, 1 };
            dtd.format = WGPUTextureFormat_Depth32Float;
            dtd.mipLevelCount = 1; dtd.sampleCount = 1;
            dv->dummyDepth = wgpuDeviceCreateTexture(dv->device, &dtd);
            if (dv->dummyDepth) dv->dummyDepthView = wgpuTextureCreateView(dv->dummyDepth, nullptr);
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
            WGPUBindGroupLayoutEntry e[25] = {};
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
            WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT; bd.entryCount = 25; bd.entries = e;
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
        sky_ds.depthCompare = WGPUCompareFunction_Always;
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
            if (!dv->shadowPipeline[lay]) {
                static bool warned_shadow_alpha = false;
                if (!warned_shadow_alpha) {
                    warned_shadow_alpha = true;
                    std::print(stderr, "gfx: 阴影 alpha 管线创建失败（fragment 'fs_shadow_alpha' 或 targetCount=0 不受支持）"
                                       "→ 回退 depth-only 阴影（MASK 镂空材质的投影会变成实心）\n");
                }
                srp.fragment = nullptr;
                dv->shadowPipeline[lay] = wgpuDeviceCreateRenderPipeline(dv->device, &srp);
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
static WGPURenderPipeline get_material_pipeline(Device* dv, int model, bool blend, int side, bool mirrored,
                                                int layout, bool msaa4, bool wireframe = false) {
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

/* 离屏 RGBA8 目标 → 像素缓冲（3D + 2D 合成后回读；--shot/CI 用）。 */
static int32_t readback_rgba8(Device* dv, WGPUTexture tex, int32_t W, int32_t H,
                              uint8_t* out, uint32_t out_size) {
    if (!dv || !tex || !out) return 1;
    if ((uint64_t)W * H * 4 > out_size) return 2;
    const uint32_t row = (uint32_t)W * 4u;
    const uint32_t padded = (row + 255u) & ~255u;
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    bd.size = (uint64_t)padded * (uint64_t)H;
    WGPUBuffer rb = wgpuDeviceCreateBuffer(dv->device, &bd);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = tex; src.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = rb; dst.layout.bytesPerRow = padded; dst.layout.rowsPerImage = (uint32_t)H;
    WGPUExtent3D ext = WGPUExtent3D{ (uint32_t)W, (uint32_t)H, 1 };
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &ext);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cb);
    wgpuCommandBufferRelease(cb); wgpuCommandEncoderRelease(enc);
    WGPUMapAsyncStatus st = (WGPUMapAsyncStatus)0;
    WGPUBufferMapCallbackInfo ci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    ci.mode = WGPUCallbackMode_AllowProcessEvents; ci.callback = map_cb; ci.userdata1 = &st;
    wgpuBufferMapAsync(rb, WGPUMapMode_Read, 0, bd.size, ci);
    poll(dv->instance, [&]{ return (uint32_t)st != 0; });
    if (st == WGPUMapAsyncStatus_Success) {
        const uint8_t* m = (const uint8_t*)wgpuBufferGetConstMappedRange(rb, 0, bd.size);
        for (int32_t y = 0; y < H; ++y) std::memcpy(out + (size_t)y * row, m + (size_t)y * padded, row);
        wgpuBufferUnmap(rb);
    }
    wgpuBufferRelease(rb);
    return st == WGPUMapAsyncStatus_Success ? 0 : 3;
}

/* 1×1 RGBA8 缺省纹理（白 / 中性法线等），CopyDst 写入后用于绑定。 */
static void make_1x1_texture(Device* dv, WGPUTexture* out_tex, WGPUTextureView* out_view,
                             uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ 1, 1, 1 };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    WGPUTexture tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!tex) return;
    *out_tex = tex;
    *out_view = wgpuTextureCreateView(tex, nullptr);
    const uint8_t px[4] = { r, g, b, a };
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = tex; dst.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = 4; layout.rowsPerImage = 1;
    WGPUExtent3D sz = WGPUExtent3D{ 1, 1, 1 };
    wgpuQueueWriteTexture(dv->queue, &dst, px, sizeof px, &layout, &sz);
}

/* PBR 缺省 albedo/法线：1×1 白 + 1×1 中性法线。 */
static void create_white_texture(Device* dv) {
    make_1x1_texture(dv, &dv->whiteTex, &dv->whiteTexView, 255, 255, 255, 255);
    /* env cube 缺省占位：1×1×6 白 + Cube view（group0 binding7/8 始终需要有合法 cube view）。 */
    {
        WGPUTextureDescriptor ctd = WGPU_TEXTURE_DESCRIPTOR_INIT;
        ctd.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
        ctd.dimension = WGPUTextureDimension_2D;
        ctd.size = WGPUExtent3D{ 1, 1, 6 };
        ctd.format = WGPUTextureFormat_RGBA8Unorm;
        ctd.mipLevelCount = 1;
        ctd.sampleCount = 1;
        dv->dummyCubeTex = wgpuDeviceCreateTexture(dv->device, &ctd);
        if (dv->dummyCubeTex) {
            WGPUTextureViewDescriptor cvd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
            cvd.format = WGPUTextureFormat_RGBA8Unorm;
            cvd.dimension = WGPUTextureViewDimension_Cube;
            cvd.baseMipLevel = 0; cvd.mipLevelCount = 1;
            cvd.baseArrayLayer = 0; cvd.arrayLayerCount = 6;
            cvd.aspect = WGPUTextureAspect_All;
            dv->dummyCubeView = wgpuTextureCreateView(dv->dummyCubeTex, &cvd);
            const uint8_t px[4] = { 255, 255, 255, 255 };
            for (uint32_t face = 0; face < 6; ++face) {
                WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                dst.texture = dv->dummyCubeTex;
                dst.origin = WGPUOrigin3D{ 0, 0, face };
                dst.aspect = WGPUTextureAspect_All;
                WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
                layout.bytesPerRow = 4;
                layout.rowsPerImage = 1;
                WGPUExtent3D sz = WGPUExtent3D{ 1, 1, 1 };
                wgpuQueueWriteTexture(dv->queue, &dst, px, sizeof px, &layout, &sz);
            }
        }
    }
    make_1x1_texture(dv, &dv->neutralNormalTex, &dv->neutralNormalView, 128, 128, 255, 255);
}

/* group1 binding23 缺省调色板：设备级 64B 单位 mat4（只读 storage）。
 * 非蒙皮 draw 绑它；shader 的 skin 入口不读这个占位，但 bind group 必须有合法的 storage 绑定。 */
static void create_dummy_skin_buffer(Device* dv) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    bd.size = 64;
    dv->dummySkinBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
    if (!dv->dummySkinBuf) return;
    const float identity[16] = { 1.0F, 0.0F, 0.0F, 0.0F,
                                 0.0F, 1.0F, 0.0F, 0.0F,
                                 0.0F, 0.0F, 1.0F, 0.0F,
                                 0.0F, 0.0F, 0.0F, 1.0F };
    wgpuQueueWriteBuffer(dv->queue, dv->dummySkinBuf, 0, identity, sizeof identity);
}

/* group1 binding24 缺省 morph 增量：设备级 32B 全 0（一个 MorphDelta）。
 * 非 morph draw 绑它；shader 由 dr.morph0.x == 0 提前返回，但 bind group 必须有合法 storage 绑定。 */
static void create_dummy_morph_buffer(Device* dv) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    bd.size = 32;
    dv->dummyMorphBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
    if (!dv->dummyMorphBuf) return;
    const float zero[8] = {};
    wgpuQueueWriteBuffer(dv->queue, dv->dummyMorphBuf, 0, zero, sizeof zero);
}

static void destroy_device(Device* dv);   // 定义在下方；create_device 的失败路径复用它释放半初始化资源

/* ---- wgpu 后端选择（启动耗时关键路径）----
 * 默认 `wgpuCreateInstance` 启用**全部**后端，`requestAdapter` 又会枚举全部后端的适配器：
 * Windows 上 Vulkan + D3D12 两套驱动都要初始化（实测 RTX 2060：实例 ~0.49s + 适配器 ~0.75s），
 * 但最终只用其中一个。这里按平台**逐后端**尝试（顺序与 wgpu 默认排序一致：Vulkan 优先），
 * 只付一个驱动的初始化成本（同机实测 ~0.32s）。MAQUE_WGPU_BACKEND 可强制指定。 */
static const char* wgpu_backend_name(WGPUBackendType t) {
    switch (t) {
    case WGPUBackendType_Vulkan: return "vulkan";
    case WGPUBackendType_D3D12: return "d3d12";
    case WGPUBackendType_OpenGL: return "gl";
    case WGPUBackendType_Metal: return "metal";
    case WGPUBackendType_Undefined: return "all";
    default: return "?";
    }
}
static WGPUInstanceBackend instance_backend_flag(WGPUBackendType t) {
    switch (t) {
    case WGPUBackendType_Vulkan: return WGPUInstanceBackend_Vulkan;
    case WGPUBackendType_D3D12: return WGPUInstanceBackend_DX12;
    case WGPUBackendType_OpenGL: return WGPUInstanceBackend_GL;
    case WGPUBackendType_Metal: return WGPUInstanceBackend_Metal;
    default: return WGPUInstanceBackend_All;
    }
}
/* 返回尝试顺序。`all` 用一个 Undefined 表示"不限制后端"（保持旧行为/可 A/B）。 */static std::vector<WGPUBackendType> backend_candidates() {
    if (const char* e = std::getenv("MAQUE_WGPU_BACKEND"); e && *e) {
        if (std::strcmp(e, "vulkan") == 0) return { WGPUBackendType_Vulkan };
        if (std::strcmp(e, "d3d12") == 0) return { WGPUBackendType_D3D12 };
        if (std::strcmp(e, "gl") == 0 || std::strcmp(e, "opengl") == 0) return { WGPUBackendType_OpenGL };
        if (std::strcmp(e, "metal") == 0) return { WGPUBackendType_Metal };
        if (std::strcmp(e, "all") == 0) return { WGPUBackendType_Undefined };
        if (std::strcmp(e, "auto") != 0)
            std::print(stderr, "gfx: MAQUE_WGPU_BACKEND='{}' 未知（vulkan|d3d12|gl|metal|all|auto），按 auto 处理\n", e);
    }
#if defined(__APPLE__) && !defined(__ANDROID__)
    return { WGPUBackendType_Metal };
#elif defined(__ANDROID__)
    return { WGPUBackendType_Vulkan };
#elif defined(_WIN32)
    /* Vulkan 优先 = wgpu 在 Windows 上的默认选择（Backends::all() 位序）；缺失时回退 D3D12/GL。 */
    return { WGPUBackendType_Vulkan, WGPUBackendType_D3D12, WGPUBackendType_OpenGL };
#else
    return { WGPUBackendType_Vulkan, WGPUBackendType_OpenGL };
#endif
}
static WGPUInstance create_wgpu_instance(WGPUBackendType t) {
    WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    WGPUInstanceExtras extras{};
    if (t != WGPUBackendType_Undefined) {
        extras.chain.sType = static_cast<WGPUSType>(WGPUSType_InstanceExtras);
        extras.backends = instance_backend_flag(t);
        idesc.nextInChain = &extras.chain;
    }
    return wgpuCreateInstance(&idesc);
}
/* 等适配器回调（成功/失败都返回；失败返回 nullptr）。超时只用于驱动卡死的兜底。
 * `w` 由调用方持有（必须活到实例释放之后）：超时后释放实例时 wgpu 可能回调
 * CallbackCancelled，若状态在栈上已析构就是 UAF。 */
static WGPUAdapter wait_adapter(WGPUInstance inst, WGPUBackendType type, int timeout_ms, AdapterWait& w) {
    WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    aopts.backendType = type;
    aopts.powerPreference = WGPUPowerPreference_HighPerformance;   // 离散 GPU 优先（游戏/3D 默认）
    WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    aci.mode = WGPUCallbackMode_AllowProcessEvents;
    aci.callback = req_adapter_cb;
    aci.userdata1 = &w;
    wgpuInstanceRequestAdapter(inst, &aopts, aci);
    const auto t0 = std::chrono::steady_clock::now();
    while (!w.done) {
        wgpuInstanceProcessEvents(inst);
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count() > timeout_ms) break;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return w.adapter;
}

static Device* create_device(std::string* out_backend) {
    g_init_trace.begin();
    const std::vector<WGPUBackendType> candidates = backend_candidates();
    const bool auto_select = candidates.size() > 1;
    const bool info = [] {
        const char* e = std::getenv("MAQUE_RENDER3D_INFO");
        return e && *e && *e != '0';
    }();
    WGPUInstance instance = nullptr;
    WGPUAdapter adapter = nullptr;
    WGPUBackendType chosen = WGPUBackendType_Undefined;
    double inst_ms = 0.0, adapter_ms = 0.0;
    std::vector<AdapterWait> waits(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i) {
        const WGPUBackendType t = candidates[i];
        const bool last = i + 1 == candidates.size();
        const auto t_inst = std::chrono::steady_clock::now();
        instance = create_wgpu_instance(t);
        inst_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_inst).count();
        g_init_trace.mark("wgpuCreateInstance");
        if (!instance) {
            std::print(stderr, "gfx: wgpu 实例创建失败 backend={}{}\n", wgpu_backend_name(t),
                       last ? "" : "，尝试下一个");
            continue;
        }
        const auto t_ad = std::chrono::steady_clock::now();
        adapter = wait_adapter(instance, t, last ? 20000 : 8000, waits[i]);
        adapter_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_ad).count();
        g_init_trace.mark("request adapter");
        if (adapter) { chosen = t; break; }
        wgpuInstanceRelease(instance);
        instance = nullptr;
        if (!last)
            std::print(stderr, "gfx: wgpu backend={} 不可用（实例 {:.0f} ms + 适配器 {:.0f} ms），回退 {}\n",
                       wgpu_backend_name(t), inst_ms, adapter_ms, wgpu_backend_name(candidates[i + 1]));
    }
    if (!instance || !adapter) {
        if (instance) wgpuInstanceRelease(instance);
        std::print(stderr, "gfx: wgpu 没有可用适配器（可试 MAQUE_WGPU_BACKEND=all 排查后端）\n");
        return nullptr;
    }
    if (auto_select || info || g_init_trace.on)
        std::print("gfx: wgpu backend={}（实例 {:.0f} ms + 适配器 {:.0f} ms）\n",
                   wgpu_backend_name(chosen), inst_ms, adapter_ms);

    Device* dv = new Device();
    dv->instance = instance;
    dv->adapter = adapter;

    {
        WGPUAdapterInfo inf = WGPU_ADAPTER_INFO_INIT;
        wgpuAdapterGetInfo(dv->adapter, &inf);
        dv->backend = std::string(inf.device.data ? inf.device.data : "", inf.device.length);
        wgpuAdapterInfoFreeMembers(inf);
        if (out_backend) *out_backend = dv->backend;
    }
    g_init_trace.mark("adapter info");

    WGPUDeviceDescriptor ddesc = WGPU_DEVICE_DESCRIPTOR_INIT;
    ddesc.uncapturedErrorCallbackInfo.callback = on_uncaptured;
    /* envmap/IBL：group0 需要额外 1 张环境贴图，采样纹理总数变成 17（旧上限 16）。
     * 向适配器请求其支持的上限；桌面 GPU 通常 ≥128。若适配器不支持则保留默认（env 绑定仍会创建但可能校验失败）。 */
    WGPULimits adapter_limits = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(dv->adapter, &adapter_limits) == WGPUStatus_Success) {
        ddesc.requiredLimits = &adapter_limits;
    }
    WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dci.mode = WGPUCallbackMode_AllowProcessEvents; dci.callback = req_device_cb; dci.userdata1 = &dv->device;
    wgpuAdapterRequestDevice(dv->adapter, &ddesc, dci);
    if (!poll(dv->instance, [&]{ return dv->device != nullptr; })) { destroy_device(dv); return nullptr; }
    g_init_trace.mark("request device");

    dv->queue = wgpuDeviceGetQueue(dv->device);

    /* 内建 shader（按名字查注册表）：某个被剔除（-DMAQUE_SHADER_<NAME>=OFF）或解压失败时
     * 打印一行说明、跳过该管线 —— 渲染循环对空管线会跳过对应批次（不崩、不静默）。 */
    const char* solid_wgsl = mq_builtin_shader_text("solid");
    const char* tex_wgsl = mq_builtin_shader_text("textured");
    const char* blit_wgsl = mq_builtin_shader_text("blit");
    if (!solid_wgsl) std::print(stderr, "gfx: 内建 shader 'solid' 不可用 → 无贴图图元不渲染"
                                       "（剔除开关 MAQUE_SHADER_SOLID=ON 可编回）\n");
    if (!tex_wgsl) std::print(stderr, "gfx: 内建 shader 'textured' 不可用 → 贴图图元不渲染"
                                     "（剔除开关 MAQUE_SHADER_TEXTURED=ON 可编回）\n");

    if (solid_wgsl) dv->solidShader = make_shader(dv->device, solid_wgsl);
    if (dv->solidShader) {
        WGPUBindGroupLayoutEntry e[3] = {};
        e[0].binding = 0; e[0].visibility = WGPUShaderStage_Vertex; e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = 48;
        e[1].binding = 1; e[1].visibility = WGPUShaderStage_Vertex; e[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        e[2].binding = 2; e[2].visibility = WGPUShaderStage_Fragment; e[2].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT; bd.entryCount = 3; bd.entries = e;
        dv->solidBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT; pl.bindGroupLayoutCount = 1; pl.bindGroupLayouts = &dv->solidBgl;
        dv->solidPl = wgpuDeviceCreatePipelineLayout(dv->device, &pl);
    }
    if (tex_wgsl) dv->texShader = make_shader(dv->device, tex_wgsl);
    if (blit_wgsl) dv->blitShader = make_shader(dv->device, blit_wgsl);
    if (dv->blitShader) {
        WGPUBindGroupLayoutEntry e[2] = {};
        e[0].binding = 0; e[0].visibility = WGPUShaderStage_Fragment;
        e[0].texture.sampleType = WGPUTextureSampleType_Float;
        e[0].texture.viewDimension = WGPUTextureViewDimension_2D;
        e[1].binding = 1; e[1].visibility = WGPUShaderStage_Fragment;
        e[1].sampler.type = WGPUSamplerBindingType_Filtering;
        WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        bd.entryCount = 2; bd.entries = e;
        dv->blitBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pl.bindGroupLayoutCount = 1; pl.bindGroupLayouts = &dv->blitBgl;
        dv->blitPl = wgpuDeviceCreatePipelineLayout(dv->device, &pl);
        WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        sd.magFilter = WGPUFilterMode_Linear; sd.minFilter = WGPUFilterMode_Linear;
        sd.addressModeU = WGPUAddressMode_ClampToEdge; sd.addressModeV = WGPUAddressMode_ClampToEdge;
        dv->blitSampler = wgpuDeviceCreateSampler(dv->device, &sd);
    }
    if (dv->texShader) {
        WGPUBindGroupLayoutEntry e[5] = {};
        e[0].binding = 0; e[0].visibility = WGPUShaderStage_Vertex; e[0].buffer.type = WGPUBufferBindingType_Uniform; e[0].buffer.minBindingSize = 48;
        e[1].binding = 1; e[1].visibility = WGPUShaderStage_Vertex; e[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        e[2].binding = 2; e[2].visibility = WGPUShaderStage_Fragment; e[2].texture.sampleType = WGPUTextureSampleType_Float; e[2].texture.viewDimension = WGPUTextureViewDimension_2D;
        e[3].binding = 3; e[3].visibility = WGPUShaderStage_Fragment; e[3].sampler.type = WGPUSamplerBindingType_Filtering;
        e[4].binding = 4; e[4].visibility = WGPUShaderStage_Fragment; e[4].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        WGPUBindGroupLayoutDescriptor bd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT; bd.entryCount = 5; bd.entries = e;
        dv->texBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bd);
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT; pl.bindGroupLayoutCount = 1; pl.bindGroupLayouts = &dv->texBgl;
        dv->texPl = wgpuDeviceCreatePipelineLayout(dv->device, &pl);
    }
    /* 全局采样器与 2D 贴图管线无关地创建：PBR 材质 bind group 在"材质无任何贴图"时回退到 dv->sampler，
     * 若只在 textured shader 存在时才建，`MAQUE_SHADER_TEXTURED=OFF` 的构建里 3D 材质 bind group 会拿到
     * null sampler（创建失败）；且 material_sampler() 的兜底也依赖它。 */
    {
        WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        sd.magFilter = WGPUFilterMode_Linear; sd.minFilter = WGPUFilterMode_Linear; sd.mipmapFilter = WGPUMipmapFilterMode_Linear;
        sd.addressModeU = WGPUAddressMode_ClampToEdge; sd.addressModeV = WGPUAddressMode_ClampToEdge; sd.addressModeW = WGPUAddressMode_ClampToEdge;
        dv->sampler = wgpuDeviceCreateSampler(dv->device, &sd);
        /* 最近邻采样器：字形/像素画 1:1 呈现（线性过滤会糊掉像素网格） */
        WGPUSamplerDescriptor nd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        nd.magFilter = WGPUFilterMode_Nearest; nd.minFilter = WGPUFilterMode_Nearest;
        nd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        nd.addressModeU = WGPUAddressMode_ClampToEdge; nd.addressModeV = WGPUAddressMode_ClampToEdge;
        nd.addressModeW = WGPUAddressMode_ClampToEdge;
        dv->samplerNearest = wgpuDeviceCreateSampler(dv->device, &nd);
    }

    /* ---- 网格管线（mesh）：顶点缓冲 + 索引 + 页纹理 + 逐顶点颜色（骨骼动画/任意三角网格）---- */
    const char* mesh_wgsl = mq_builtin_shader_text("mesh");
    if (!mesh_wgsl) std::print(stderr, "gfx: 内建 shader 'mesh' 不可用 → 网格图元（spine 等）不渲染"
                                       "（剔除开关 MAQUE_SHADER_MESH=ON 可编回）\n");
    if (mesh_wgsl) dv->meshShader = make_shader(dv->device, mesh_wgsl);
    if (dv->meshShader) {
        WGPUBindGroupLayoutEntry me[3] = {};
        me[0].binding = 0; me[0].visibility = WGPUShaderStage_Vertex;   me[0].buffer.type = WGPUBufferBindingType_Uniform; me[0].buffer.minBindingSize = 48;
        me[1].binding = 1; me[1].visibility = WGPUShaderStage_Fragment; me[1].texture.sampleType = WGPUTextureSampleType_Float; me[1].texture.viewDimension = WGPUTextureViewDimension_2D;
        me[2].binding = 2; me[2].visibility = WGPUShaderStage_Fragment; me[2].sampler.type = WGPUSamplerBindingType_Filtering;
        WGPUBindGroupLayoutDescriptor mbd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT; mbd.entryCount = 3; mbd.entries = me;
        dv->meshBgl = wgpuDeviceCreateBindGroupLayout(dv->device, &mbd);
        WGPUPipelineLayoutDescriptor mpl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT; mpl.bindGroupLayoutCount = 1; mpl.bindGroupLayouts = &dv->meshBgl;
        dv->meshPl = wgpuDeviceCreatePipelineLayout(dv->device, &mpl);
    }
    /* 初始 2D 管线 = **离屏 RGBA8** 目标；窗口直接呈现在 attach_window 时按 swapchain 格式重建。 */
    create_white_texture(dv);
    create_dummy_skin_buffer(dv);
    create_dummy_morph_buffer(dv);
    g_init_trace.mark("builtin shaders + layouts");
    create_2d_pipelines(dv, WGPUTextureFormat_RGBA8Unorm);
    g_init_trace.mark("2d pipelines");
    g_init_trace.mark("create_device total");
    return dv;
}

static void destroy_device(Device* dv) {
    if (!dv) return;
    for (auto* m : dv->meshes) {
        if (!m) continue;
        if (m->vbo) wgpuBufferRelease(m->vbo);
        if (m->ibo) wgpuBufferRelease(m->ibo);
        if (m->wire_ibo) wgpuBufferRelease(m->wire_ibo);
        if (m->morph) wgpuBufferRelease(m->morph);
        delete m;
    }
    for (auto* sp : dv->shaderPasses) release_shader_pass(sp);
    for (auto* sp : dv->shaderGraphPasses) release_shader_graph_pass(sp);
    if (dv->graphSampler) wgpuSamplerRelease(dv->graphSampler);
    if (dv->graphDummyView) wgpuTextureViewRelease(dv->graphDummyView);
    if (dv->graphDummyTex) wgpuTextureRelease(dv->graphDummyTex);
    if (dv->passVsShader) wgpuShaderModuleRelease(dv->passVsShader);
    for (auto* t : dv->textures) {
        if (!t) continue;                  /* 已由 destroy_texture 释放（槽位保留但指针为空） */
        if (t->sampler) wgpuSamplerRelease(t->sampler);
        if (t->view) wgpuTextureViewRelease(t->view);
        if (t->tex) wgpuTextureRelease(t->tex);
        delete t;
    }
    if (dv->surfaceView) wgpuTextureViewRelease(dv->surfaceView);
    if (dv->surfaceTex) wgpuTextureRelease(dv->surfaceTex);
    if (dv->surface) wgpuSurfaceRelease(dv->surface);
    if (dv->blitView) wgpuTextureViewRelease(dv->blitView);
    if (dv->blitTex) wgpuTextureRelease(dv->blitTex);
    if (dv->blitPipeline) wgpuRenderPipelineRelease(dv->blitPipeline);
    if (dv->blitSampler) wgpuSamplerRelease(dv->blitSampler);
    if (dv->blitPl) wgpuPipelineLayoutRelease(dv->blitPl);
    if (dv->blitBgl) wgpuBindGroupLayoutRelease(dv->blitBgl);
    if (dv->blitShader) wgpuShaderModuleRelease(dv->blitShader);
    /* PostEffect（附在 render_frame_to_target 上的主输出阶段后处理）。 */
    if (dv->postBg) wgpuBindGroupRelease(dv->postBg);
    if (dv->postUbo) wgpuBufferRelease(dv->postUbo);
    if (dv->postPipe) wgpuRenderPipelineRelease(dv->postPipe);
    if (dv->postSampler) wgpuSamplerRelease(dv->postSampler);
    if (dv->postPl) wgpuPipelineLayoutRelease(dv->postPl);
    if (dv->postBgl) wgpuBindGroupLayoutRelease(dv->postBgl);
    if (dv->postShader) wgpuShaderModuleRelease(dv->postShader);
    if (dv->postSrcView) wgpuTextureViewRelease(dv->postSrcView);
    if (dv->postSrcTex) wgpuTextureRelease(dv->postSrcTex);
    if (dv->sampler) wgpuSamplerRelease(dv->sampler);
    if (dv->samplerNearest) wgpuSamplerRelease(dv->samplerNearest);
    if (dv->whiteTexView) wgpuTextureViewRelease(dv->whiteTexView);
    if (dv->whiteTex) wgpuTextureRelease(dv->whiteTex);
    if (dv->dummyCubeView) wgpuTextureViewRelease(dv->dummyCubeView);
    if (dv->dummyCubeTex) wgpuTextureRelease(dv->dummyCubeTex);
    if (dv->neutralNormalView) wgpuTextureViewRelease(dv->neutralNormalView);
    if (dv->neutralNormalTex) wgpuTextureRelease(dv->neutralNormalTex);
    if (dv->dummySkinBuf) wgpuBufferRelease(dv->dummySkinBuf);
    if (dv->dummyMorphBuf) wgpuBufferRelease(dv->dummyMorphBuf);
    /* 3D 粒子批资源。 */
    for (auto& e : dv->partBgs)
        if (e.bg) wgpuBindGroupRelease(e.bg);
    dv->partBgs.clear();
    if (dv->partInstBuf) wgpuBufferRelease(dv->partInstBuf);
    for (auto& g : dv->partViewBufs) {
        if (g.bg) wgpuBindGroupRelease(g.bg);
        if (g.buf) wgpuBufferRelease(g.buf);
    }
    dv->partViewBufs.clear();
    for (int fi = 0; fi < 2; ++fi)
        for (int mi = 0; mi < 2; ++mi)
            for (int b = 0; b < 2; ++b)
                for (int f = 0; f < 2; ++f)
                    if (dv->partPipeline[fi][mi][b][f]) wgpuRenderPipelineRelease(dv->partPipeline[fi][mi][b][f]);
    if (dv->partPl) wgpuPipelineLayoutRelease(dv->partPl);
    if (dv->partTexBgl) wgpuBindGroupLayoutRelease(dv->partTexBgl);
    if (dv->partGlobalsBgl) wgpuBindGroupLayoutRelease(dv->partGlobalsBgl);
    if (dv->partShader) wgpuShaderModuleRelease(dv->partShader);
    for (auto& s : dv->shadowDrawSlots) Device::releaseSlot(s);
    dv->shadowDrawSlots.clear();
    for (auto& s : dv->mainDrawSlots) Device::releaseSlot(s);
    dv->mainDrawSlots.clear();
    if (dv->camBg) wgpuBindGroupRelease(dv->camBg);
    if (dv->shadowCamBg) wgpuBindGroupRelease(dv->shadowCamBg);
    if (dv->viewClearBg) wgpuBindGroupRelease(dv->viewClearBg);
    if (dv->camBuf) wgpuBufferRelease(dv->camBuf);
    if (dv->viewClearBuf) wgpuBufferRelease(dv->viewClearBuf);
    /* M2 3D 资源：depth/MSAA 附件缓存（每项拥有自己的纹理/view）。 */
    for (auto& a : dv->depthCache) release_depth_attachment(a);
    dv->depthCache.clear();
    for (auto& a : dv->msaaCache) release_msaa_attachment(a);
    dv->msaaCache.clear();
    dv->depthTex = nullptr;
    dv->depthView = nullptr;
    dv->msaaTex = nullptr;
    dv->msaaView = nullptr;
    dv->msaaDepthTex = nullptr;
    dv->msaaDepthView = nullptr;
    if (const char* trace = std::getenv("MAQUE_TRACE_GPU_ALLOC"); trace && *trace && std::strcmp(trace, "0") != 0)
        std::print("gfx: gpu attachment creates depth={} msaa={} (cache={}/{} slots)\n",
                   dv->depthCreates, dv->msaaCreates, Device::kAttachmentCacheSlots,
                   Device::kAttachmentCacheSlots);
    release_material_pipelines(dv);
    for (int lay = 0; lay < 4; ++lay)
        if (dv->shadowPipeline[lay]) wgpuRenderPipelineRelease(dv->shadowPipeline[lay]);
    if (dv->shadowSampler) wgpuSamplerRelease(dv->shadowSampler);
    if (dv->dummyDepthView) wgpuTextureViewRelease(dv->dummyDepthView);
    if (dv->dummyDepth) wgpuTextureRelease(dv->dummyDepth);
    if (dv->shadowView) wgpuTextureViewRelease(dv->shadowView);
    if (dv->shadowTex) wgpuTextureRelease(dv->shadowTex);
    release_sky_pipelines(dv);
    for (int di = 0; di < 2; ++di)
        for (int mi = 0; mi < 2; ++mi)
            if (dv->viewClearPipeline[di][mi]) wgpuRenderPipelineRelease(dv->viewClearPipeline[di][mi]);
    if (dv->viewClearPl) wgpuPipelineLayoutRelease(dv->viewClearPl);
    if (dv->viewClearBgl) wgpuBindGroupLayoutRelease(dv->viewClearBgl);
    if (dv->viewClearShader) wgpuShaderModuleRelease(dv->viewClearShader);
    if (dv->p3dSkyPl) wgpuPipelineLayoutRelease(dv->p3dSkyPl);
    if (dv->p3dPl) wgpuPipelineLayoutRelease(dv->p3dPl);
    if (dv->p3dCamBgl) wgpuBindGroupLayoutRelease(dv->p3dCamBgl);
    if (dv->p3dDrawBgl) wgpuBindGroupLayoutRelease(dv->p3dDrawBgl);
    if (dv->p3dShader) wgpuShaderModuleRelease(dv->p3dShader);
    for (int b = 0; b < 4; ++b)
        for (int p = 0; p < 2; ++p)
            if (dv->meshPipeline[b][p]) wgpuRenderPipelineRelease(dv->meshPipeline[b][p]);
    if (dv->meshPl) wgpuPipelineLayoutRelease(dv->meshPl);
    if (dv->meshBgl) wgpuBindGroupLayoutRelease(dv->meshBgl);
    if (dv->meshShader) wgpuShaderModuleRelease(dv->meshShader);
    if (dv->solidPipeline) wgpuRenderPipelineRelease(dv->solidPipeline);
    if (dv->solidPl) wgpuPipelineLayoutRelease(dv->solidPl);
    if (dv->solidBgl) wgpuBindGroupLayoutRelease(dv->solidBgl);
    if (dv->solidShader) wgpuShaderModuleRelease(dv->solidShader);
    if (dv->texPipeline) wgpuRenderPipelineRelease(dv->texPipeline);
    if (dv->texPl) wgpuPipelineLayoutRelease(dv->texPl);
    if (dv->texBgl) wgpuBindGroupLayoutRelease(dv->texBgl);
    if (dv->texShader) wgpuShaderModuleRelease(dv->texShader);
    if (dv->queue) wgpuQueueRelease(dv->queue);
    if (dv->device) wgpuDeviceRelease(dv->device);
    if (dv->adapter) wgpuAdapterRelease(dv->adapter);
    if (dv->instance) wgpuInstanceRelease(dv->instance);
    delete dv;
}

/* 实例数据（80B）：与 WGSL `struct Inst` 严格对齐 —— 定义在 ui_batch.h（合批器同用一份）。 */
using GpuInst = BatchInstance;
static_assert(sizeof(GpuInst) == 80, "GpuInst 必须与 WGSL Inst 布局一致（stride 80）");

static WGPUBuffer make_ibuf(Device* dv, const std::vector<GpuInst>& v) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    bd.size = (uint64_t)(v.empty() ? 1 : v.size()) * sizeof(GpuInst);
    WGPUBuffer b = wgpuDeviceCreateBuffer(dv->device, &bd);
    if (!v.empty()) wgpuQueueWriteBuffer(dv->queue, b, 0, v.data(), v.size() * sizeof(GpuInst));
    return b;
}
static void begin_pass(WGPUCommandEncoder enc, WGPUTextureView view, WGPULoadOp load, const float bg[4], WGPURenderPassEncoder* out) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view; ca.loadOp = load; ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = WGPUColor{ bg[0], bg[1], bg[2], bg[3] };
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1; rp.colorAttachments = &ca;
    *out = wgpuCommandEncoderBeginRenderPass(enc, &rp);
}

static int32_t clear_texture(Device* dv, WGPUTexture texture, const float color[4]) {
    WGPUTextureView view = wgpuTextureCreateView(texture, nullptr);
    if (!view) return -1;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    WGPURenderPassEncoder pass = nullptr;
    begin_pass(enc, view, WGPULoadOp_Clear, color, &pass);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    wgpuTextureViewRelease(view);
    return 0;
}

} // namespace maque::gfx

using namespace maque::gfx;

extern "C" {

static void ui_atlas_configure(Device* dv);   /* 定义在下方（UI 动态合图一节） */

static void* r_create(const char** out_backend) {
    std::string b;
    Device* d = create_device(&b);
    if (d) ui_atlas_configure(d);
    if (out_backend) *out_backend = d ? d->backend.c_str() : nullptr;
    return d;
}
static void r_destroy(void* self) { destroy_device((Device*)self); }

/* ============================================================================
 * UI 动态合图（ui_atlas.h）：把"UI 图片"贴图并进一张**预分配**的 1024² 纹理，
 * 让不同小图共享一次 drawcall。与**字体图集**完全分开（字体走 create_texture，
 * 不进这里；README/docs/13 的「两个图集」）。
 * ========================================================================== */

/* MAQUE_UI_ATLAS=0|off 关闭；MAQUE_UI_ATLAS_SIZE=N 覆盖图集边长（默认 1024）。 */
static void ui_atlas_configure(Device* dv) {
    bool on = true;
    int32_t size = 1024;
    if (const char* v = std::getenv("MAQUE_UI_ATLAS"); v && *v &&
        (v[0] == '0' || v[0] == 'o' || v[0] == 'O')) on = false;
    if (const char* v = std::getenv("MAQUE_UI_ATLAS_SIZE"); v && *v) {
        const int parsed = std::atoi(v);
        if (parsed >= 64 && parsed <= 4096) size = parsed;
    }
    dv->uiAtlas.configure(size, on);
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
static const AtlasRegion* ui_atlas_region(Device* dv, int32_t id) {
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
static void ui_atlas_forget(Device* dv, int32_t id) {
    auto it = dv->uiAtlasEntries.find(id);
    if (it == dv->uiAtlasEntries.end()) return;
    dv->uiAtlas.release(it->second);
    dv->uiAtlasEntries.erase(it);
}

/* 新打包的拷贝必须在渲染命令缓冲**之前**提交：同一缓冲里既写图集又采样它 = usage 冲突。 */
static void flush_ui_atlas_copies(Device* dv) {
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
static uint64_t mip_texture_bytes(uint32_t w, uint32_t h, int32_t mips, uint32_t layers, uint32_t bpp) {
    uint64_t bytes = 0;
    for (int32_t lvl = 0; lvl < mips; ++lvl) {
        bytes += (uint64_t)w * h * layers * bpp;
        w = std::max(1u, w >> 1);
        h = std::max(1u, h >> 1);
    }
    return bytes;
}

static int32_t r_create_texture(void* self, const uint8_t* rgba, int32_t w, int32_t h) {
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
static void r_destroy_texture(void* self, int32_t id) {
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

static int32_t r_has_texture(void* self, int32_t id) {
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
static int32_t r_caps(void* self, mq_renderer_caps* out) {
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
    if (const char* info = std::getenv("MAQUE_RENDER3D_INFO"); info && info[0] == '1') {
        std::print(stderr, "gfx: limits sampledTex/stage={} samplers/stage={} colorAttachmentBytes/sample={} max_samples={}\n",
                   lim.maxSampledTexturesPerShaderStage, lim.maxSamplersPerShaderStage,
                   lim.maxColorAttachmentBytesPerSample, out->max_samples);
    }
    return 0;
}

/* 纹理 v2：RGBA8 / RGBA8_SRGB + mip 链 + per-texture sampler（PBR 用）。
 * data 里各 mip 紧排（mip0..mipN）；data 为空 = 只建资源（M3 里给 runtime 上传用）。 */
static int32_t r_create_texture2(void* self, const mq_renderer_texture_desc* d, int32_t* out_id) {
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

static void release_texture_resources(Texture* t) {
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

static int32_t r_create_render_texture(void* self, const mq_renderer_render_texture_desc* d, int32_t* out_id) {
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

static int32_t r_configure_render_texture(void* self, int32_t id,
                                          const mq_renderer_render_texture_desc* d) {
    auto* dv = (Device*)self;
    if (!dv || !valid_render_texture_desc(d) || id < 0 || id >= (int32_t)dv->textures.size()) return -1;
    Texture* current = dv->textures[(size_t)id];
    if (!current || !current->render_target) return -2;
    Texture next;
    if (!build_render_texture(dv, d, next)) return -3;   /* 失败保留旧目标和句柄内容 */
    dv->texture_bytes -= current->gpu_bytes;
    release_texture_resources(current);
    *current = next;
    dv->texture_bytes += current->gpu_bytes;
    return 0;
}

/* 3D 网格上传（GPU 常驻）：layout 0 = pos3/normal3/tangent4/uv2（stride 48B）；
 * layout 1 = pos3/normal3/color4/uv0 2/uv1 2（stride 56B，plans/20 COLOR_0+TEXCOORD_1）；
 * layout 2 = 48B + joints u16x4/weights f32x4（stride 72B，plans/22 蒙皮）；
 * layout 3 = 56B + joints u16x4/weights f32x4（stride 80B，plans/22 蒙皮+布局1）。 */
static int32_t r_create_mesh(void* self, const mq_renderer_mesh_gpu* data, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (!dv || !data || !out_id) return -1;
    if (!data->vertices || data->vertex_bytes == 0) return -2;
    if (!data->indices || data->index_count == 0) return -3;
    if (data->vertex_layout < 0 || data->vertex_layout > 3) return -4;     /* 仅布局 0/1/2/3 */
    const uint32_t want_stride = (data->vertex_layout == 3) ? 80u
                              : (data->vertex_layout == 2) ? 72u
                              : (data->vertex_layout == 1) ? 56u : 48u;
    if (data->vertex_stride != want_stride) return -4;                     /* stride 必须与布局匹配 */

    auto* m = new MeshGpu();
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
static void r_destroy_mesh(void* self, int32_t id) {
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

static uint64_t r_resource_bytes(void* self) {
    const auto* dv = (const Device*)self;
    return dv ? (dv->texture_bytes + dv->buffer_bytes) : 0;
}

/* 按类拆分（docs/29 内存域 texture/gpu；旧 resource_bytes = 两者之和）。 */
static int32_t r_resource_bytes2(void* self, mq_renderer_resource_usage* out) {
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
static int32_t r_update_mesh(void* self, int32_t id, const void* vertices, uint64_t vertex_bytes) {
    auto* dv = (Device*)self;
    if (!dv || !vertices || vertex_bytes == 0) return -1;
    if (id < 0 || id >= (int)dv->meshes.size()) return -2;
    MeshGpu* m = dv->meshes[(size_t)id];
    if (!m || !m->vbo) return -2;
    if (vertex_bytes != m->vertex_bytes) return -3;
    wgpuQueueWriteBuffer(dv->queue, m->vbo, 0, vertices, (size_t)vertex_bytes);
    return 0;
}

/* ==========================================================================
 * 场景资源全屏 shader pass（docs/13）
 *   · 资源 = 场景目录里的 .wgsl（不是内建 shader）；引擎只提供全屏三角形 VS；
 *   · 资源约定：@fragment fn fs_main(@builtin(position) frag_coord: vec4f) -> @location(0) vec4f
 *     + group0 binding0 的 32B uniform：resolution(vec2f) / time(f32) / frame(f32) / mouse(vec4f)；
 *   · 绘制在 3D/2D 之前（背景层），纯 shader 场景（无 3D 组件）也走 frame3d 通路。
 * ========================================================================== */
static const char* kShaderPassVs = R"(
struct MqPassVsOut { @builtin(position) pos: vec4f };
@vertex
fn mq_pass_vs(@builtin(vertex_index) vi: u32) -> MqPassVsOut {
    var o: MqPassVsOut;
    let x = f32((vi << 1u) & 2u);
    let y = f32(vi & 2u);
    o.pos = vec4f(x * 2.0 - 1.0, y * 2.0 - 1.0, 0.0, 1.0);
    return o;
}
)";

/* CPU 侧 uniform 布局（32B，与 WGSL MqShaderPass 严格一致）。 */
struct ShaderPassUniform {
    float resolution[2];
    float time;
    float frame;
    float mouse[4];
};
static_assert(sizeof(ShaderPassUniform) == 32, "shader pass uniform 必须与 WGSL 布局一致（32B）");

static WGPURenderPipeline shader_pass_pipeline(Device* dv, ShaderPassGpu* sp, WGPUTextureFormat fmt) {
    for (int i = 0; i < sp->pipe_count; ++i)
        if (sp->pipes[i].fmt == fmt) return sp->pipes[i].pipe;
    WGPUVertexState vs = WGPU_VERTEX_STATE_INIT;
    vs.module = dv->passVsShader; vs.entryPoint = SV("mq_pass_vs");
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = fmt; target.writeMask = WGPUColorWriteMask_All;   /* 不混合：全屏覆盖 */
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = sp->frag; fs.entryPoint = SV("fs_main"); fs.targetCount = 1; fs.targets = &target;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = sp->pl; pd.vertex = vs; pd.fragment = &fs;
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.multisample.count = 1;
    WGPURenderPipeline pipe = wgpuDeviceCreateRenderPipeline(dv->device, &pd);
    if (!pipe) return nullptr;
    if (sp->pipe_count < 4) sp->pipes[sp->pipe_count++] = { fmt, pipe };
    return pipe;
}

static int32_t r_create_shader_pass(void* self, const char* wgsl, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (!dv || !wgsl || !wgsl[0] || !out_id) return -1;
    if (!dv->passVsShader) dv->passVsShader = make_shader(dv->device, kShaderPassVs);
    if (!dv->passVsShader) return -2;
    auto* sp = new ShaderPassGpu();
    sp->frag = make_shader(dv->device, wgsl);
    if (!sp->frag) { delete sp; return -2; }
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = 0;
    e.visibility = WGPUShaderStage_Fragment;
    e.buffer.type = WGPUBufferBindingType_Uniform;
    e.buffer.minBindingSize = sizeof(ShaderPassUniform);
    WGPUBindGroupLayoutDescriptor bgl_d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bgl_d.entryCount = 1; bgl_d.entries = &e;
    sp->bgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bgl_d);
    if (!sp->bgl) { release_shader_pass(sp); return -3; }
    WGPUPipelineLayoutDescriptor pl_d = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl_d.bindGroupLayoutCount = 1; pl_d.bindGroupLayouts = &sp->bgl;
    sp->pl = wgpuDeviceCreatePipelineLayout(dv->device, &pl_d);
    if (!sp->pl) { release_shader_pass(sp); return -3; }
    /* 加载期就用离屏格式试建管线：WGSL 语法/入口缺失在场景加载时暴露（不拖到首帧）。 */
    if (!shader_pass_pipeline(dv, sp, WGPUTextureFormat_RGBA8Unorm)) {
        std::print(stderr, "gfx: 场景 shader pass 编译/管线创建失败（需 @fragment fs_main + group0 binding0 的 32B uniform）\n");
        release_shader_pass(sp);
        return -4;
    }
    dv->shaderPasses.push_back(sp);
    *out_id = (int32_t)dv->shaderPasses.size() - 1;
    return 0;
}

static void r_destroy_shader_pass(void* self, int32_t id) {
    auto* dv = (Device*)self;
    if (!dv || id < 0 || id >= (int)dv->shaderPasses.size()) return;
    release_shader_pass(dv->shaderPasses[(size_t)id]);
    dv->shaderPasses[(size_t)id] = nullptr;   /* 槽位保留（句柄稳定） */
}

/* 画一帧的所有场景 shader pass（背景层）。返回 0 = 至少画了一个；<0 = 全部失败。 */
static int32_t render_shader_passes(Device* dv, WGPUTexture target, WGPUTextureFormat fmt,
                                    int32_t W, int32_t H, const mq_renderer_frame3d* f) {
    if (!target || !f) return -1;
    WGPUTextureView view = wgpuTextureCreateView(target, nullptr);
    if (!view) return -1;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    const float clear[4] = { 0.0F, 0.0F, 0.0F, 1.0F };
    WGPURenderPassEncoder pass = nullptr;
    begin_pass(enc, view, WGPULoadOp_Clear, clear, &pass);
    int32_t drawn = 0;
    int32_t first_error = 0;
    for (uint32_t i = 0; i < f->pass_count; ++i) {
        const mq_renderer_shader_pass& ps = f->passes[i];
        if (ps.shader < 0 || ps.shader >= (int)dv->shaderPasses.size()) continue;
        ShaderPassGpu* sp = dv->shaderPasses[(size_t)ps.shader];
        if (!sp) continue;
        WGPURenderPipeline pipe = shader_pass_pipeline(dv, sp, fmt);
        if (!pipe) { if (!first_error) first_error = -2; continue; }
        ShaderPassUniform u{};
        u.resolution[0] = (float)W; u.resolution[1] = (float)H;
        u.time = ps.time; u.frame = ps.frame;
        for (int k = 0; k < 4; ++k) u.mouse[k] = ps.mouse[k];
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        bd.size = sizeof(ShaderPassUniform);
        WGPUBuffer ub = wgpuDeviceCreateBuffer(dv->device, &bd);
        if (!ub) { if (!first_error) first_error = -3; continue; }
        wgpuQueueWriteBuffer(dv->queue, ub, 0, &u, sizeof u);
        WGPUBindGroupEntry be = WGPU_BIND_GROUP_ENTRY_INIT;
        be.binding = 0; be.buffer = ub; be.size = sizeof(ShaderPassUniform);
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = sp->bgl; bgd.entryCount = 1; bgd.entries = &be;
        WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        if (bg) {
            wgpuRenderPassEncoderSetPipeline(pass, pipe);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, bg, 0, nullptr);
            wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
            wgpuBindGroupRelease(bg);
            ++drawn;
        } else if (!first_error) first_error = -3;
        wgpuBufferRelease(ub);
    }
    wgpuRenderPassEncoderEnd(pass); wgpuRenderPassEncoderRelease(pass);
    if (drawn > 0) {
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
        wgpuQueueSubmit(dv->queue, 1, &cmd);
        wgpuCommandBufferRelease(cmd);
    }
    wgpuCommandEncoderRelease(enc);
    wgpuTextureViewRelease(view);
    return drawn > 0 ? 0 : (first_error ? first_error : -4);
}

/* ---- 多通道 shader 图（render.ShaderGraph；docs/13 §多通道 shader）-------------
 * 语义：一个 program = 有序阶段列表。阶段写中间缓冲（RGBA32F，可采样 + 可作颜色附件）
 * 或主渲染目标；绑定面固定：group0 binding0 = 64B uniform、binding1..4 = iChannel0..3、
 * binding5 = 采样器。float32 纹理在 WebGPU 里不可硬件过滤，所以采样器是 nearest，
 * 需要双线性的 shader 自己用 textureLoad 插值（场景资源侧已按此约定移植）。
 * 阶段在**同一个 command encoder** 里各自开一个 render pass：同一队列提交内的 pass 有先后
 * 可见性，后面的阶段能读到前面刚写的缓冲（自反馈缓冲由 runtime 做 ping-pong，
 * 同一帧内读的是另一张纹理，不会出现同 pass 同纹理读写）。 */

/* CPU 侧 uniform 布局（64B；与 WGSL MqShaderGraphPass 严格一致）。 */
struct ShaderGraphUniform {
    float resolution[2];        /* 本阶段渲染尺寸（像素） */
    float time;                 /* 组件 time（秒） */
    float frame;                /* 帧号 */
    float mouse[4];             /* xy = 指针像素（原点左上，**屏幕空间**）；z = 按下；w 预留 */
    float keys[4];              /* x=Backspace y=Shift z=Enter；w 预留 */
    float screen_resolution[2]; /* 主目标尺寸：mouse.xy 所在的屏幕空间（中间缓冲阶段据此还原射线） */
    float pad[2];               /* 对齐到 16B，保持 64B */
};
static_assert(sizeof(ShaderGraphUniform) == 64, "shader graph uniform 必须与 WGSL 布局一致（64B）");

static WGPURenderPipeline shader_graph_pipeline(Device* dv, ShaderGraphPassGpu* sp, WGPUTextureFormat fmt) {
    for (int i = 0; i < sp->pipe_count; ++i)
        if (sp->pipes[i].fmt == fmt) return sp->pipes[i].pipe;
    WGPUVertexState vs = WGPU_VERTEX_STATE_INIT;
    vs.module = dv->passVsShader; vs.entryPoint = SV("mq_pass_vs");
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = fmt; target.writeMask = WGPUColorWriteMask_All;   /* 不混合：全屏覆盖 */
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = sp->frag; fs.entryPoint = SV("fs_main"); fs.targetCount = 1; fs.targets = &target;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = sp->pl; pd.vertex = vs; pd.fragment = &fs;
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.multisample.count = 1;
    WGPURenderPipeline pipe = wgpuDeviceCreateRenderPipeline(dv->device, &pd);
    if (!pipe) return nullptr;
    if (sp->pipe_count < 4) sp->pipes[sp->pipe_count++] = { fmt, pipe };
    return pipe;
}

/* 采样器 + 未绑定通道的 1×1 占位纹理（RGBA32F 0）。 */
static bool ensure_graph_resources(Device* dv) {
    if (!dv->graphSampler) {
        WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        sd.addressModeU = WGPUAddressMode_ClampToEdge;
        sd.addressModeV = WGPUAddressMode_ClampToEdge;
        sd.addressModeW = WGPUAddressMode_ClampToEdge;
        sd.magFilter = WGPUFilterMode_Nearest;
        sd.minFilter = WGPUFilterMode_Nearest;
        sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        sd.maxAnisotropy = 1;
        dv->graphSampler = wgpuDeviceCreateSampler(dv->device, &sd);
        if (!dv->graphSampler) return false;
    }
    if (!dv->graphDummyTex) {
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{ 1, 1, 1 };
        td.format = WGPUTextureFormat_RGBA32Float;
        td.mipLevelCount = 1; td.sampleCount = 1;
        dv->graphDummyTex = wgpuDeviceCreateTexture(dv->device, &td);
        if (!dv->graphDummyTex) return false;
        dv->graphDummyView = wgpuTextureCreateView(dv->graphDummyTex, nullptr);
        if (!dv->graphDummyView) return false;
        const float zero[4] = { 0.0F, 0.0F, 0.0F, 0.0F };
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = dv->graphDummyTex; dst.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = 16; layout.rowsPerImage = 1;
        WGPUExtent3D sz = WGPUExtent3D{ 1, 1, 1 };
        wgpuQueueWriteTexture(dv->queue, &dst, zero, sizeof zero, &layout, &sz);
    }
    return true;
}

static int32_t r_create_shader_graph_pass(void* self, const char* wgsl, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (!dv || !wgsl || !wgsl[0] || !out_id) return -1;
    if (!dv->passVsShader) dv->passVsShader = make_shader(dv->device, kShaderPassVs);
    if (!dv->passVsShader) return -2;
    auto* sp = new ShaderGraphPassGpu();
    sp->frag = make_shader(dv->device, wgsl);
    if (!sp->frag) { delete sp; return -2; }

    WGPUBindGroupLayoutEntry e[6] = {};
    e[0].binding = 0;
    e[0].visibility = WGPUShaderStage_Fragment;
    e[0].buffer.type = WGPUBufferBindingType_Uniform;
    e[0].buffer.minBindingSize = sizeof(ShaderGraphUniform);
    for (int k = 0; k < 4; ++k) {
        e[1 + k].binding = (uint32_t)(1 + k);
        e[1 + k].visibility = WGPUShaderStage_Fragment;
        /* 中间缓冲是 RGBA32F（不可过滤）→ 必须声明 UnfilterableFloat，否则 bind group 校验拒绝。 */
        e[1 + k].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
        e[1 + k].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    e[5].binding = 5;
    e[5].visibility = WGPUShaderStage_Fragment;
    /* RGBA32F 不可过滤 → 布局必须是 NonFiltering（否则 bind group 校验拒绝 float 纹理）。 */
    e[5].sampler.type = WGPUSamplerBindingType_NonFiltering;

    WGPUBindGroupLayoutDescriptor bgl_d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bgl_d.entryCount = 6; bgl_d.entries = e;
    sp->bgl = wgpuDeviceCreateBindGroupLayout(dv->device, &bgl_d);
    if (!sp->bgl) { release_shader_graph_pass(sp); return -3; }
    WGPUPipelineLayoutDescriptor pl_d = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl_d.bindGroupLayoutCount = 1; pl_d.bindGroupLayouts = &sp->bgl;
    sp->pl = wgpuDeviceCreatePipelineLayout(dv->device, &pl_d);
    if (!sp->pl) { release_shader_graph_pass(sp); return -3; }
    /* 加载期就用中间缓冲格式试建管线：WGSL 语法/入口/绑定面问题在场景加载时暴露。 */
    if (!shader_graph_pipeline(dv, sp, WGPUTextureFormat_RGBA32Float)) {
        std::print(stderr, "gfx: shader graph 阶段编译/管线创建失败"
                           "（需 @fragment fs_main + group0 binding0 的 64B uniform + binding1..4 纹理 + binding5 sampler）\n");
        release_shader_graph_pass(sp);
        return -4;
    }
    dv->shaderGraphPasses.push_back(sp);
    *out_id = (int32_t)dv->shaderGraphPasses.size() - 1;
    return 0;
}

static void r_destroy_shader_graph_pass(void* self, int32_t id) {
    auto* dv = (Device*)self;
    if (!dv || id < 0 || id >= (int)dv->shaderGraphPasses.size()) return;
    release_shader_graph_pass(dv->shaderGraphPasses[(size_t)id]);
    dv->shaderGraphPasses[(size_t)id] = nullptr;   /* 槽位保留（句柄稳定） */
}

/* 中间缓冲：RGBA32F、可采样 + 可作颜色附件 + 可回读。创建时清 0（首帧采样有确定值）。 */
static int32_t r_create_shader_graph_target(void* self, int32_t w, int32_t h, int32_t* out_id) {
    auto* dv = (Device*)self;
    if (out_id) *out_id = -1;
    if (!dv || !out_id || w <= 0 || h <= 0) return -1;
    auto* t = new Texture();
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding |
               WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = WGPUTextureFormat_RGBA32Float;
    td.mipLevelCount = 1; td.sampleCount = 1;
    t->tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!t->tex) { delete t; return -2; }
    t->view = wgpuTextureCreateView(t->tex, nullptr);
    if (!t->view) { wgpuTextureRelease(t->tex); delete t; return -2; }
    t->format = WGPUTextureFormat_RGBA32Float;
    t->width = w; t->height = h;
    t->render_target = true;
    t->gpu_bytes = (uint64_t)w * (uint64_t)h * 16u;

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = t->view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = WGPUColor{ 0.0, 0.0, 0.0, 0.0 };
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

    dv->texture_bytes += t->gpu_bytes;
    dv->textures.push_back(t);
    *out_id = (int32_t)dv->textures.size() - 1;
    return 0;
}

/* 按顺序执行一条阶段链；target<0 的阶段画到 target。返回 0 = 至少画了一个阶段。
 * override_w/h > 0：精灵模式 —— 把"主目标阶段"的 resolution/screen_resolution 换成离屏纹理
 * 像素尺寸，并按同一比例缩放 mouse（uniform 三个字段必须处在同一像素空间）。 */
static int32_t render_shader_graph_passes(Device* dv, WGPUTexture target, WGPUTextureFormat fmt,
                                          const mq_renderer_shader_graph_pass* passes, uint32_t count,
                                          int32_t override_w, int32_t override_h) {
    if (!dv || !target || !passes || count == 0) return -1;
    if (!ensure_graph_resources(dv)) return -2;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    int32_t drawn = 0;
    int32_t first_error = 0;
    /* 为"主目标阶段"临时创建的 view 必须活到 submit 之后（命令缓冲引用它）。 */
    std::vector<WGPUTextureView> own_views;
    for (uint32_t i = 0; i < count; ++i) {
        const mq_renderer_shader_graph_pass& ps = passes[i];
        if (ps.shader < 0 || ps.shader >= (int)dv->shaderGraphPasses.size()) continue;
        ShaderGraphPassGpu* sp = dv->shaderGraphPasses[(size_t)ps.shader];
        if (!sp) continue;

        WGPUTexture dst = target;
        WGPUTextureFormat dfmt = fmt;
        WGPUTextureView dst_view = nullptr;
        bool own_view = false;
        if (ps.target < 0) {
            dst_view = wgpuTextureCreateView(target, nullptr);
            own_view = true;
        } else {
            if (ps.target >= (int)dv->textures.size() || !dv->textures[(size_t)ps.target]) continue;
            Texture* tt = dv->textures[(size_t)ps.target];
            if (!tt->render_target || !tt->view) continue;
            dst = tt->tex; dfmt = tt->format; dst_view = tt->view;
        }
        if (!dst_view) { if (!first_error) first_error = -3; continue; }
        WGPURenderPipeline pipe = shader_graph_pipeline(dv, sp, dfmt);
        if (!pipe) {
            if (!first_error) first_error = -2;
            if (own_view) wgpuTextureViewRelease(dst_view);
            continue;
        }

        ShaderGraphUniform u{};
        const bool sprite_stage = ps.target < 0 && override_w > 0 && override_h > 0;
        if (sprite_stage) {
            /* 精灵模式：uniform 全部换到离屏纹理的像素空间（与 frag_coord 同空间）。 */
            u.resolution[0] = (float)override_w;
            u.resolution[1] = (float)override_h;
            u.screen_resolution[0] = (float)override_w;
            u.screen_resolution[1] = (float)override_h;
            const float sx = ps.resolution[0] > 0.0F ? (float)override_w / ps.resolution[0] : 1.0F;
            const float sy = ps.resolution[1] > 0.0F ? (float)override_h / ps.resolution[1] : 1.0F;
            u.mouse[0] = ps.mouse[0] * sx;
            u.mouse[1] = ps.mouse[1] * sy;
        } else {
            u.resolution[0] = ps.resolution[0];
            u.resolution[1] = ps.resolution[1];
            u.screen_resolution[0] = ps.screen_resolution[0];
            u.screen_resolution[1] = ps.screen_resolution[1];
            u.mouse[0] = ps.mouse[0];
            u.mouse[1] = ps.mouse[1];
        }
        u.time = ps.time;
        u.frame = ps.frame;
        u.mouse[2] = ps.mouse[2];
        u.mouse[3] = ps.mouse[3];
        for (int k = 0; k < 4; ++k) u.keys[k] = ps.keys[k];
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        bd.size = sizeof(ShaderGraphUniform);
        WGPUBuffer ub = wgpuDeviceCreateBuffer(dv->device, &bd);
        if (!ub) {
            if (!first_error) first_error = -3;
            if (own_view) wgpuTextureViewRelease(dst_view);
            continue;
        }
        wgpuQueueWriteBuffer(dv->queue, ub, 0, &u, sizeof u);

        WGPUBindGroupEntry be[6] = {};
        be[0].binding = 0; be[0].buffer = ub; be[0].size = sizeof(ShaderGraphUniform);
        for (int k = 0; k < 4; ++k) {
            be[1 + k].binding = (uint32_t)(1 + k);
            be[1 + k].textureView = dv->graphDummyView;
            const int32_t cid = ps.channels[k];
            if (cid >= 0 && cid < (int)dv->textures.size() && dv->textures[(size_t)cid])
                be[1 + k].textureView = dv->textures[(size_t)cid]->view;
        }
        be[5].binding = 5; be[5].sampler = dv->graphSampler;
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = sp->bgl; bgd.entryCount = 6; bgd.entries = be;
        WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        if (!bg) {
            if (!first_error) first_error = -3;
            wgpuBufferRelease(ub);
            if (own_view) wgpuTextureViewRelease(dst_view);
            continue;
        }

        const float clear[4] = { 0.0F, 0.0F, 0.0F, 0.0F };
        WGPURenderPassEncoder pass = nullptr;
        begin_pass(enc, dst_view, WGPULoadOp_Clear, clear, &pass);
        wgpuRenderPassEncoderSetPipeline(pass, pipe);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, bg, 0, nullptr);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
        wgpuBindGroupRelease(bg);
        wgpuBufferRelease(ub);
        if (own_view) own_views.push_back(dst_view);
        ++drawn;
    }
    if (drawn > 0) {
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
        wgpuQueueSubmit(dv->queue, 1, &cmd);
        wgpuCommandBufferRelease(cmd);
    }
    for (WGPUTextureView v : own_views) wgpuTextureViewRelease(v);
    wgpuCommandEncoderRelease(enc);
    return drawn > 0 ? 0 : (first_error ? first_error : -4);
}

/* 背景层形态：阶段链直接画到主渲染目标（target<0 的阶段 = 背景层）。 */
static int32_t render_shader_graphs(Device* dv, WGPUTexture target, WGPUTextureFormat fmt,
                                    const mq_renderer_frame3d* f) {
    if (!f) return -1;
    return render_shader_graph_passes(dv, target, fmt, f->graph_passes, f->graph_pass_count, 0, 0);
}

/* ---- shader 精灵（render.ShaderSprite；docs/13）--------------------------------
 * 语义：一个 2D 精灵矩形，画面由场景 .wgsl 生成。实现分两步，**不改 WGSL 契约**：
 *   ① 把该精灵的 fragment 渲染到一张 w×h 的离屏纹理（resolution = 纹理尺寸、
 *      frag_coord 从 (0,0) 开始 —— 与全屏 pass 完全同一份 shader 源码与 uniform）；
 *   ② 把这张纹理当作普通 2D 图元（带纹理矩形）合成 → 位置/旋转/缩放/letterbox/图层
 *      全部复用既有 2D 通路，不需要第二套顶点/相机变换。
 * 纹理尺寸 = 设计尺寸 × 2D 视图缩放（屏幕上实际像素），所以窗口放大不会糊。 */

/* 精灵离屏目标的池上限：正常情况下 = 精灵数 × 消费目标数（主目标 + 各 RenderTexture）。
 * 超过就淘汰最久未用的一份，保证长跑不会无限增长。 */
static constexpr size_t kSpriteTargetCap = 16;

/* 取/建 (slot, w, h) 的精灵目标。同一精灵在不同尺寸的目标里各留一份 → 不逐帧重建纹理。
 * 返回 dv->textures 下标（-1 = 失败）。 */
static int32_t ensure_sprite_target(Device* dv, int32_t slot, int32_t w, int32_t h) {
    const uint64_t tick = ++dv->spriteTargetTick;
    for (auto& st : dv->spriteTargets) {
        if (st.slot == slot && st.w == w && st.h == h) {
            st.used = tick;
            return st.id;
        }
    }
    /* 新尺寸：先找可复用槽位（池满 → 淘汰最久未用）。 */
    Device::SpriteTarget* target = nullptr;
    if (dv->spriteTargets.size() >= kSpriteTargetCap) {
        size_t victim = 0;
        for (size_t i = 1; i < dv->spriteTargets.size(); ++i)
            if (dv->spriteTargets[i].used < dv->spriteTargets[victim].used) victim = i;
        Device::SpriteTarget& st = dv->spriteTargets[victim];
        Texture* old = dv->textures[(size_t)st.id];
        if (old) {
            dv->texture_bytes -= old->gpu_bytes;
            old->gpu_bytes = 0;
            if (old->view) { wgpuTextureViewRelease(old->view); old->view = nullptr; }
            if (old->tex) { wgpuTextureRelease(old->tex); old->tex = nullptr; }
            old->width = old->height = 0;
        }
        target = &st;
    } else {
        auto* t = new Texture();
        dv->textures.push_back(t);
        dv->spriteTargets.push_back(Device::SpriteTarget{ (int32_t)dv->textures.size() - 1, -1, 0, 0, 0 });
        target = &dv->spriteTargets.back();
    }
    target->slot = slot; target->w = w; target->h = h; target->used = tick;
    Texture* t = dv->textures[(size_t)target->id];
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.mipLevelCount = 1; td.sampleCount = 1;
    t->tex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!t->tex) return -1;
    t->view = wgpuTextureCreateView(t->tex, nullptr);
    if (!t->view) { wgpuTextureRelease(t->tex); t->tex = nullptr; return -1; }
    t->width = w; t->height = h;
    t->render_target = true;
    t->gpu_bytes = mip_texture_bytes((uint32_t)w, (uint32_t)h, 1, 1, 4);
    dv->texture_bytes += t->gpu_bytes;
    return target->id;
}

/* 把每个精灵渲染到离屏纹理，并把"带纹理矩形"追加进 2D 图元表（与普通 sprite 同层排序）。
 * 返回追加的图元数；失败（资源/管线）跳过该精灵并继续其余图层。 */
static uint32_t append_shader_sprite_items(Device* dv, const mq_renderer_frame3d* f,
                                           std::vector<mq_renderer_item>& items) {
    if (!f->shader_sprites || f->shader_sprite_count == 0) return 0;
    /* 2D 视图缩放（设计像素 → 目标像素）：决定离屏纹理分辨率，保证放大后仍清晰。 */
    float zoom = 1.0F;
    if (f->views2d && f->view2d_count > 0 && f->views2d[0].zoom > 0.0F) zoom = f->views2d[0].zoom;
    if (!(zoom > 0.0F)) zoom = 1.0F;
    uint32_t added = 0;
    for (uint32_t i = 0; i < f->shader_sprite_count; ++i) {
        const mq_renderer_shader_sprite& s = f->shader_sprites[i];
        if (s.shader < 0 || s.half_w <= 0.0F || s.half_h <= 0.0F || s.a <= 0.0F) continue;
        const int32_t w = std::clamp((int32_t)std::lround(2.0F * s.half_w * zoom), 1, 4096);
        const int32_t h = std::clamp((int32_t)std::lround(2.0F * s.half_h * zoom), 1, 4096);
        const int32_t tex_id = ensure_sprite_target(dv, (int32_t)i, w, h);
        if (tex_id < 0) continue;
        mq_renderer_shader_pass ps{};
        ps.shader = s.shader;
        ps.time = s.time;
        ps.frame = s.frame;
        /* 指针：设计像素 → 该离屏目标像素（shader 的 mouse 语义 = 目标像素，原点左上）。 */
        ps.mouse[0] = s.mouse[0] * (float)w / std::max(1.0F, 2.0F * s.half_w);
        ps.mouse[1] = s.mouse[1] * (float)h / std::max(1.0F, 2.0F * s.half_h);
        mq_renderer_frame3d one{};
        one.passes = &ps; one.pass_count = 1;
        if (render_shader_passes(dv, dv->textures[(size_t)tex_id]->tex,
                                 WGPUTextureFormat_RGBA8Unorm, w, h, &one) != 0) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: shader 精灵绘制失败（本帧跳过该精灵，其余图层照常）\n");
            }
            continue;
        }
        mq_renderer_item it{};
        it.x = s.x; it.y = s.y;
        it.size = std::max(s.half_w, s.half_h);
        it.r = it.g = it.b = 1.0F;
        it.a = s.a;
        it.texture = tex_id;
        it.rotation = s.rotation;
        it.half_w = s.half_w;
        it.half_h = s.half_h;
        it.filter = 0;                        /* 线性（精灵缩放/非整数倍窗口） */
        it.layer = 0;                         /* 世界层：与 scn.Sprite 相同 */
        it.z = s.z;
        items.push_back(it);
        ++added;
    }
    return added;
}

/* 多通道 shader 图的**精灵**形态（render.ShaderGraph 且 width/height>0）：
 * 与 shader 精灵同一套 2D 语义，区别是每张精灵自带一条完整阶段链（中间缓冲 + 主目标阶段），
 * 主目标阶段渲染到该精灵的离屏纹理（RGBA8），再当普通带纹理矩形合成。 */
static uint32_t append_shader_graph_sprite_items(Device* dv, const mq_renderer_frame3d* f,
                                                 std::vector<mq_renderer_item>& items) {
    if (!f->graph_sprites || f->graph_sprite_count == 0) return 0;
    float zoom = 1.0F;
    if (f->views2d && f->view2d_count > 0 && f->views2d[0].zoom > 0.0F) zoom = f->views2d[0].zoom;
    if (!(zoom > 0.0F)) zoom = 1.0F;
    uint32_t added = 0;
    for (uint32_t i = 0; i < f->graph_sprite_count; ++i) {
        const mq_renderer_shader_graph_sprite& s = f->graph_sprites[i];
        if (!s.passes || s.pass_count == 0 || s.half_w <= 0.0F || s.half_h <= 0.0F || s.a <= 0.0F) continue;
        const int32_t w = std::clamp((int32_t)std::lround(2.0F * s.half_w * zoom), 1, 4096);
        const int32_t h = std::clamp((int32_t)std::lround(2.0F * s.half_h * zoom), 1, 4096);
        /* 槽位与 shader 精灵（0..count）分开，避免两种精灵互相驱逐离屏纹理。 */
        const int32_t tex_id = ensure_sprite_target(dv, (int32_t)(0x100000 + i), w, h);
        if (tex_id < 0) continue;
        if (render_shader_graph_passes(dv, dv->textures[(size_t)tex_id]->tex,
                                       WGPUTextureFormat_RGBA8Unorm,
                                       s.passes, s.pass_count, w, h) != 0) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: shader 图精灵绘制失败（本帧跳过该精灵，其余图层照常）\n");
            }
            continue;
        }
        mq_renderer_item it{};
        it.x = s.x; it.y = s.y;
        it.size = std::max(s.half_w, s.half_h);
        it.r = it.g = it.b = 1.0F;
        it.a = s.a;
        it.texture = tex_id;
        it.rotation = s.rotation;
        it.half_w = s.half_w;
        it.half_h = s.half_h;
        it.filter = 0;                        /* 线性（精灵缩放/非整数倍窗口） */
        it.layer = 0;                         /* 世界层：与 scn.Sprite 相同 */
        it.z = s.z;
        items.push_back(it);
        ++added;
    }
    return added;
}

/* 前向声明：成帧主路径定义在下方（图元 + 网格 + 可选外部目标纹理）。 */
static int32_t render_impl(void* self, int32_t TW, int32_t TH,
                           const mq_renderer_view* views, uint32_t nviews,
                           const mq_renderer_item* items, uint32_t count,
                           const mq_renderer_mesh* meshes, uint32_t mesh_count,
                           const mq_renderer_mask* masks, uint32_t mask_count,
                           const float* bg, uint8_t* out, uint32_t out_size,
                           WGPUTexture target = nullptr,
                           WGPUTextureFormat target_format = WGPUTextureFormat_RGBA8Unorm,
                           bool clear_first = true);

/* 前向声明：3D pass（depth + unlit3d），定义在 begin_pass 之后。 */
static int32_t render_3d_only(Device* dv, WGPUTexture target, WGPUTextureFormat target_format,
                              const mq_renderer_frame3d* f, bool allow_scene_copy);

/* ---- M1 直接呈现：wgpu surface + swapchain（plans/18-pbr-3d.md §4.1）----
 * 窗口由 platform 提供原生句柄（Win32 HWND / X11 Window / Wayland wl_surface）；
 * swapchain 格式由 surface caps 决定（优先非 sRGB 的 RGBA8/BGRA8，保持既有 2D 输出观感），
 * 2D 管线按该格式重建；离屏/截图仍是 RGBA8（切换时 ensure_2d_pipelines 处理）。 */
static void release_surface_frame(Device* dv) {
    if (!dv) return;
    if (dv->surfaceView) { wgpuTextureViewRelease(dv->surfaceView); dv->surfaceView = nullptr; }
    if (dv->surfaceTex) { wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr; }
}

static bool configure_surface(Device* dv, int32_t w, int32_t h) {
    if (!dv->surface || w <= 0 || h <= 0) return false;
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = dv->device;
    cfg.format = dv->surfaceFormat;
    cfg.usage = WGPUTextureUsage_RenderAttachment |
                (dv->surfaceCopySrc ? WGPUTextureUsage_CopySrc : WGPUTextureUsage_None);
    cfg.width = (uint32_t)w;
    cfg.height = (uint32_t)h;
    cfg.presentMode = WGPUPresentMode_Fifo;
    cfg.alphaMode = dv->surfaceAlphaMode;
    wgpuSurfaceConfigure(dv->surface, &cfg);
    dv->surfaceWidth = w;
    dv->surfaceHeight = h;
    return true;
}

static int32_t r_attach_window(void* self, const mq_renderer_window* win) {
    auto* dv = (Device*)self;
    if (!dv || !win) return -1;
    if (win->kind == 0) {
        release_surface_frame(dv);
        if (dv->surface) {
            wgpuSurfaceUnconfigure(dv->surface);
            wgpuSurfaceRelease(dv->surface);
            dv->surface = nullptr;
        }
        dv->surfaceWidth = dv->surfaceHeight = 0;
        return 0;
    }
    if (win->width <= 0 || win->height <= 0) return -2;
    release_surface_frame(dv);
    if (dv->surface) {
        wgpuSurfaceUnconfigure(dv->surface);
        wgpuSurfaceRelease(dv->surface);
        dv->surface = nullptr;
    }
    WGPUSurfaceDescriptor desc = WGPU_SURFACE_DESCRIPTOR_INIT;
    if (win->kind == 1) {                       /* Win32 */
        WGPUSurfaceSourceWindowsHWND src = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
        src.hinstance = win->display;
        src.hwnd = win->handle;
        desc.nextInChain = &src.chain;
        dv->surface = wgpuInstanceCreateSurface(dv->instance, &desc);
    } else if (win->kind == 2) {                /* X11 */
        WGPUSurfaceSourceXlibWindow src = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
        src.display = win->display;
        src.window = (uint64_t)(uintptr_t)win->handle;
        desc.nextInChain = &src.chain;
        dv->surface = wgpuInstanceCreateSurface(dv->instance, &desc);
    } else if (win->kind == 3) {                /* Wayland */
        WGPUSurfaceSourceWaylandSurface src = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
        src.display = win->display;
        src.surface = win->handle;
        desc.nextInChain = &src.chain;
        dv->surface = wgpuInstanceCreateSurface(dv->instance, &desc);
    } else if (win->kind == 4) {                /* Android ANativeWindow */
        WGPUSurfaceSourceAndroidNativeWindow src = WGPU_SURFACE_SOURCE_ANDROID_NATIVE_WINDOW_INIT;
        src.window = win->handle;
        desc.nextInChain = &src.chain;
        dv->surface = wgpuInstanceCreateSurface(dv->instance, &desc);
    } else {
        return -3;                              /* 不支持的窗口系统 */
    }
    if (!dv->surface) return -4;

    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(dv->surface, dv->adapter, &caps) != WGPUStatus_Success || caps.formatCount == 0) {
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        wgpuSurfaceRelease(dv->surface);
        dv->surface = nullptr;
        return -5;
    }
    if (!(caps.usages & WGPUTextureUsage_RenderAttachment)) {
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        wgpuSurfaceRelease(dv->surface);
        dv->surface = nullptr;
        return -5;
    }
    WGPUTextureFormat chosen = caps.formats[0];
    for (size_t i = 0; i < caps.formatCount; ++i) {
        const WGPUTextureFormat f = caps.formats[i];
        if (f == WGPUTextureFormat_RGBA8Unorm || f == WGPUTextureFormat_BGRA8Unorm) { chosen = f; break; }
    }
    dv->surfaceFormat = chosen;
    const char* cap_env = std::getenv("MAQUE_CAPTURE_WGPU");
    dv->surfaceCopySrc = (caps.usages & WGPUTextureUsage_CopySrc) != 0 &&
                         cap_env && *cap_env;   /* 只有抓帧 CI 才申请 CopySrc，减少 swapchain 配置风险 */
    dv->surfaceAlphaMode = caps.alphaModeCount > 0 ? caps.alphaModes[0] : WGPUCompositeAlphaMode_Auto;
    for (size_t i = 0; i < caps.alphaModeCount; ++i)
        if (caps.alphaModes[i] == WGPUCompositeAlphaMode_Opaque) {
            dv->surfaceAlphaMode = WGPUCompositeAlphaMode_Opaque;
            break;
        }
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    if (!configure_surface(dv, win->width, win->height)) return -6;
    return 0;
}

static void capture_surface(Device* dv, int32_t w, int32_t h);

static bool ensure_blit_target(Device* dv, int32_t w, int32_t h) {
    if (dv->blitTex && dv->blitW == w && dv->blitH == h) return true;
    if (dv->blitView) { wgpuTextureViewRelease(dv->blitView); dv->blitView = nullptr; }
    if (dv->blitTex) { wgpuTextureRelease(dv->blitTex); dv->blitTex = nullptr; }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc;
    td.dimension = WGPUTextureDimension_2D;
    td.size = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.mipLevelCount = 1; td.sampleCount = 1;
    dv->blitTex = wgpuDeviceCreateTexture(dv->device, &td);
    if (!dv->blitTex) return false;
    dv->blitView = wgpuTextureCreateView(dv->blitTex, nullptr);
    dv->blitW = w; dv->blitH = h;
    return dv->blitView != nullptr;
}

static bool ensure_blit_pipeline(Device* dv, WGPUTextureFormat format) {
    if (dv->blitPipeline && dv->blitPipelineFormat == format) return true;
    if (dv->blitPipeline) { wgpuRenderPipelineRelease(dv->blitPipeline); dv->blitPipeline = nullptr; }
    if (!dv->blitShader || !dv->blitPl) return false;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format; target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = dv->blitShader; frag.entryPoint = SV("fs"); frag.targetCount = 1; frag.targets = &target;
    WGPUVertexState vert = WGPU_VERTEX_STATE_INIT;
    vert.module = dv->blitShader; vert.entryPoint = SV("vs");
    WGPURenderPipelineDescriptor rp = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rp.layout = dv->blitPl; rp.vertex = vert; rp.fragment = &frag;
    rp.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    dv->blitPipeline = wgpuDeviceCreateRenderPipeline(dv->device, &rp);
    dv->blitPipelineFormat = format;
    return dv->blitPipeline != nullptr;
}

static int32_t acquire_surface(Device* dv) {
    if (!dv || !dv->surface) return -3;
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(dv->surface, &st);
    if (st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
        st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
        if (st.texture) wgpuTextureRelease(st.texture);
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_Outdated ||
            st.status == WGPUSurfaceGetCurrentTextureStatus_Lost) {
            release_surface_frame(dv);
            configure_surface(dv, dv->surfaceWidth, dv->surfaceHeight);
        }
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "maque-gfx", "surface acquire failed status=%d", (int)st.status);
#endif
        return st.status == WGPUSurfaceGetCurrentTextureStatus_Timeout ? -7 : -4;
    }
    dv->surfaceTex = st.texture;
    return 0;
}

static int32_t blit_to_surface(Device* dv, const mq_renderer_frame3d* f, WGPUTextureView source_view) {
    if (!dv->surface || !source_view || !ensure_blit_pipeline(dv, dv->surfaceFormat)) {
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "maque-gfx", "blit setup failed surface=%p view=%p pipeline=%p",
                            (void*)dv->surface, (void*)source_view, (void*)dv->blitPipeline);
#endif
        return -3;
    }
    const int32_t acquire_rc = acquire_surface(dv);
    if (acquire_rc != 0) return acquire_rc;
    dv->surfaceView = wgpuTextureCreateView(dv->surfaceTex, nullptr);
    if (!dv->surfaceView) return -5;

    WGPUBindGroupEntry entries[2] = {};
    entries[0].binding = 0; entries[0].textureView = source_view;
    entries[1].binding = 1; entries[1].sampler = dv->blitSampler;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = dv->blitBgl; bgd.entryCount = 2; bgd.entries = entries;
    WGPUBindGroup bind = wgpuDeviceCreateBindGroup(dv->device, &bgd);
    if (!bind) return -5;

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    const float black[4] = { 0, 0, 0, 1 };
    WGPURenderPassEncoder pass = nullptr;
    begin_pass(enc, dv->surfaceView, WGPULoadOp_Clear, black, &pass);
    int x = f->present_w > 0 ? f->present_x : 0;
    int y = f->present_h > 0 ? f->present_y : 0;
    int w = f->present_w > 0 ? f->present_w : dv->surfaceWidth;
    int h = f->present_h > 0 ? f->present_h : dv->surfaceHeight;
    x = std::clamp(x, 0, dv->surfaceWidth);
    y = std::clamp(y, 0, dv->surfaceHeight);
    w = std::clamp(w, 0, dv->surfaceWidth - x);
    h = std::clamp(h, 0, dv->surfaceHeight - y);
    wgpuRenderPassEncoderSetViewport(pass, (float)x, (float)y, (float)w, (float)h, 0.0F, 1.0F);
    wgpuRenderPassEncoderSetScissorRect(pass, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
    wgpuRenderPassEncoderSetPipeline(pass, dv->blitPipeline);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, bind, 0, nullptr);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    wgpuBindGroupRelease(bind);
    capture_surface(dv, dv->surfaceWidth, dv->surfaceHeight);
    return 0;
}

/* 抓直呈帧（CI 像素断言用）：MAQUE_CAPTURE_WGPU=<前缀> 前 N 帧从 swapchain 纹理回读 PPM。
 * 需要 surface 支持 CopySrc；不支持时打印一次原因（不静默）。 */
static void capture_surface(Device* dv, int32_t w, int32_t h) {
    const char* prefix = std::getenv("MAQUE_CAPTURE_WGPU");
    if (!prefix || !*prefix || !dv->surfaceTex) return;
    int cap_max = 3;
    if (const char* v = std::getenv("MAQUE_CAPTURE_FRAMES")) cap_max = std::atoi(v);
    if (dv->captureCount >= cap_max) return;
    if (!dv->surfaceCopySrc) {
        static bool warned = false;
        if (!warned) { warned = true; std::print(stderr, "gfx: surface 不支持 CopySrc → 无法抓直呈帧\n"); }
        return;
    }
    const uint32_t row = (uint32_t)w * 4u;
    const uint32_t padded = (row + 255u) & ~255u;
    WGPUBufferDescriptor rbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    rbd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    rbd.size = (uint64_t)padded * (uint64_t)h;
    WGPUBuffer rb = wgpuDeviceCreateBuffer(dv->device, &rbd);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = dv->surfaceTex; src.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = rb; dst.layout.bytesPerRow = padded; dst.layout.rowsPerImage = (uint32_t)h;
    WGPUExtent3D ext = WGPUExtent3D{ (uint32_t)w, (uint32_t)h, 1 };
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &ext);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd); wgpuCommandEncoderRelease(enc);

    WGPUMapAsyncStatus st = (WGPUMapAsyncStatus)0;
    WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mci.mode = WGPUCallbackMode_AllowProcessEvents; mci.callback = map_cb; mci.userdata1 = &st;
    wgpuBufferMapAsync(rb, WGPUMapMode_Read, 0, rbd.size, mci);
    poll(dv->instance, [&]{ return (uint32_t)st != 0; });
    if (st == WGPUMapAsyncStatus_Success) {
        const uint8_t* m = (const uint8_t*)wgpuBufferGetConstMappedRange(rb, 0, rbd.size);
        char path[512];
        std::snprintf(path, sizeof path, "%s_%d.ppm", prefix, dv->captureCount);
        if (FILE* f = std::fopen(path, "wb")) {
            std::fprintf(f, "P6\n%d %d\n255\n", w, h);
            const bool bgra = dv->surfaceFormat == WGPUTextureFormat_BGRA8Unorm ||
                              dv->surfaceFormat == WGPUTextureFormat_BGRA8UnormSrgb;
            for (int y = 0; y < h; ++y) {
                const uint8_t* p = m + (size_t)y * padded;
                for (int x = 0; x < w; ++x) {
                    const uint8_t* q = p + (size_t)x * 4;
                    const uint8_t rgb[3] = { bgra ? q[2] : q[0], q[1], bgra ? q[0] : q[2] };
                    std::fwrite(rgb, 1, 3, f);
                }
            }
            std::fclose(f);
            std::print("gfx: capture(wgpu surface) '{}' {}x{} frame#{}\n", path, w, h, dv->captureCount);
        }
        wgpuBufferUnmap(rb);
        ++dv->captureCount;
    }
    wgpuBufferRelease(rb);
}

static int32_t r_resize_surface(void* self, int32_t w, int32_t h) {
    auto* dv = (Device*)self;
    if (!dv || !dv->surface) return -1;
    if (w <= 0 || h <= 0) return -2;
    if (w == dv->surfaceWidth && h == dv->surfaceHeight) return 0;
    release_surface_frame(dv);
    return configure_surface(dv, w, h) ? 0 : -3;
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

static bool ensure_post_resources(Device* dv) {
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
static bool ensure_post_source(Device* dv, int32_t w, int32_t h) {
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
static int32_t apply_post(Device* dv, WGPUTexture target, WGPUTextureFormat format,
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

/* 3D 层（场景 shader pass → 3D）画进 target；不含 2D 覆盖层。
 * 返回 0 表示成功（没有 3D/passes 时也是 0，只是没画东西）。 */
static int32_t render_3d_layer(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                               const mq_renderer_frame3d* f, bool allow_scene_copy) {
    const bool has3d = f->view_count > 0 && f->views != nullptr;
    const bool has_passes = f->pass_count > 0 && f->passes != nullptr;
    const bool has_graph = f->graph_pass_count > 0 && f->graph_passes != nullptr;
    bool target_initialized = false;
    /* 多通道 shader 图先跑（其中 target<0 的阶段就是背景层），单 pass 全屏 shader 叠加在其上。 */
    if (has_graph) {
        const int32_t grc = render_shader_graphs(dv, target, format, f);
        target_initialized = grc == 0;
        if (grc != 0) {
            static bool warned_graph = false;
            if (!warned_graph) {
                warned_graph = true;
                std::print(stderr, "gfx: 场景 shader 图绘制失败 rc={}（本帧继续渲染其余图层）\n", grc);
            }
        }
    }
    if (has_passes) {
        const int32_t prc = render_shader_passes(dv, target, format, f->width, f->height, f);
        target_initialized = prc == 0;
        if (prc != 0) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: 场景 shader pass 绘制失败 rc={}（本帧继续渲染其余图层）\n", prc);
            }
        }
    }
    if (has3d) {
        if (!target_initialized) {
            const float black[4] = { 0.0F, 0.0F, 0.0F, 1.0F };
            if (clear_texture(dv, target, black) != 0) return -2;
        }
        const int32_t rc = render_3d_only(dv, target, format, f, allow_scene_copy);
        if (rc != 0) return rc;
    }
    return 0;
}

/* 2D/UI 覆盖层（图元 + 网格）画进 target。clear_first：先用 bg 清屏（没有 3D 层时）。
 * shader 精灵先各自渲染到离屏纹理，再以「带纹理矩形」追加进图元表 —— 与普通 2D 图元同一次
 * 排序/pass 绘制（图层顺序、旋转、画布缩放全部走既有通路）。 */
static int32_t render_2d_layer(Device* dv, WGPUTexture target, WGPUTextureFormat format,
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

/* 场景本体（shader pass → 3D → 2D 覆盖层）画进给定目标；不含后处理。 */
static int32_t render_scene_to_target(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                                      const mq_renderer_frame3d* f, bool allow_scene_copy) {
    const bool has3d = f->view_count > 0 && f->views != nullptr;
    const bool has_passes = (f->pass_count > 0 && f->passes != nullptr) ||
                            (f->graph_pass_count > 0 && f->graph_passes != nullptr);
    const int32_t rc = render_3d_layer(dv, target, format, f, allow_scene_copy);
    if (rc != 0) return rc;
    return render_2d_layer(dv, target, format, f, !(has3d || has_passes));
}

/* 把统一 frame3d（也可只有 2D）画进调用方给定的颜色目标；不回读、不 present。
 * queue submit 的先后顺序就是 RenderTexture 生产者→消费者的可见性顺序。
 * allow_post=false：RenderTexture（场景相机离屏纹理）不参与整帧后处理 —— 后处理是**主输出**阶段
 * 的效果，把它叠到每张相机纹理上会让同帧采样链出现"效果被采样两次"。
 *
 * 后处理的作用范围（frame3d.post.include_2d）：
 *   · 0（默认）= **只作用于 3D 层**（shader pass + 3D + 天空）：3D 先画进中间目标 → post → 目标，
 *     再把 2D/UI 原样叠在 post 结果之上（UI 颜色/清晰度不受后处理影响）；纯 2D 场景不跑 post。
 *   · 1 = 整帧（3D + 2D/UI 一起）后处理。 */
static int32_t render_frame_to_target(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                                      const mq_renderer_frame3d* f, bool allow_scene_copy = true,
                                      bool allow_post = true) {
    if (!dv || !target || !f || f->width <= 0 || f->height <= 0) return -1;
    if (!allow_post || f->post.enabled == 0)
        return render_scene_to_target(dv, target, format, f, allow_scene_copy);
    const bool has3d = f->view_count > 0 && f->views != nullptr;
    const bool has_passes = (f->pass_count > 0 && f->passes != nullptr) ||
                            (f->graph_pass_count > 0 && f->graph_passes != nullptr);
    const bool include_2d = f->post.include_2d != 0;
    /* 默认只处理 3D 层：没有 3D 层（纯 2D 场景）→ 后处理无作用对象，直接走原路径（零成本）。 */
    if (!has3d && !has_passes && !include_2d)
        return render_scene_to_target(dv, target, format, f, allow_scene_copy);
    if (!ensure_post_resources(dv) || !ensure_post_source(dv, f->width, f->height)) {
        /* 后处理不可用（shader 被剔除/OOM）→ 明确回退到无后处理画面，而不是黑屏。 */
        if (!dv->postWarned) {
            dv->postWarned = 1;
            std::print(stderr, "gfx: PostEffect 资源创建失败 → 本帧回退无后处理\n");
        }
        return render_scene_to_target(dv, target, format, f, allow_scene_copy);
    }
    /* 中间目标一定支持 CopySrc → transmission 的 scene-color 拷贝总能开启。 */
    int32_t rc;
    if (include_2d) {
        rc = render_scene_to_target(dv, dv->postSrcTex, WGPUTextureFormat_RGBA8Unorm, f, true);
    } else {
        rc = render_3d_layer(dv, dv->postSrcTex, WGPUTextureFormat_RGBA8Unorm, f, true);
    }
    if (rc != 0) return rc;
    rc = apply_post(dv, target, format, f->post, f->width, f->height);
    if (rc != 0) return rc;
    if (include_2d) return 0;
    /* 2D/UI 叠在 post 结果之上：不清屏（保留后处理后的 3D 层）。 */
    return render_2d_layer(dv, target, format, f, false);
}

/* 一帧：out 非空 → 离屏回读（--shot/CI）；空 → 直接呈现。 */
static int32_t r_render_frame3d(void* self, const mq_renderer_frame3d* f) {
    auto* dv = (Device*)self;
    if (!dv || !f) return -1;
    if (f->width <= 0 || f->height <= 0) return -2;
    if (f->out) {
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc |
                   WGPUTextureUsage_TextureBinding;
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{ (uint32_t)f->width, (uint32_t)f->height, 1 };
        td.format = WGPUTextureFormat_RGBA8Unorm;
        td.mipLevelCount = 1; td.sampleCount = 1;
        WGPUTexture ctex = wgpuDeviceCreateTexture(dv->device, &td);
        if (!ctex) return -5;
        const int32_t rc = render_frame_to_target(dv, ctex, WGPUTextureFormat_RGBA8Unorm, f);
        int32_t out_rc = rc == 0
            ? readback_rgba8(dv, ctex, f->width, f->height, f->out, f->out_size) : -6;
        if (out_rc == 0 && f->present_after_readback && dv->surface) {
            WGPUTextureView source_view = wgpuTextureCreateView(ctex, nullptr);
            out_rc = source_view ? blit_to_surface(dv, f, source_view) : -5;
            if (source_view) wgpuTextureViewRelease(source_view);
        }
        wgpuTextureRelease(ctex);
        return out_rc;
    }
    if (!dv->surface) return -3;
    const bool full_surface =
        f->width == dv->surfaceWidth && f->height == dv->surfaceHeight &&
        (f->present_w <= 0 ||
         (f->present_x == 0 && f->present_y == 0 &&
          f->present_w == dv->surfaceWidth && f->present_h == dv->surfaceHeight));
    if (full_surface) {
        const int32_t acquire_rc = acquire_surface(dv);
        if (acquire_rc != 0) return acquire_rc;
        /* surface 只有声明 CopySrc 时才能作为 transmission 的 scene-color copy 源。 */
        const int32_t rc = render_frame_to_target(dv, dv->surfaceTex, dv->surfaceFormat, f,
                                                  dv->surfaceCopySrc);
        if (rc != 0) {
            wgpuTextureRelease(dv->surfaceTex);
            dv->surfaceTex = nullptr;
            return rc;
        }
        capture_surface(dv, dv->surfaceWidth, dv->surfaceHeight);
        if (const char* info = std::getenv("MAQUE_RENDER3D_INFO"); info && info[0] == '1') {
            static bool logged_direct = false;
            if (!logged_direct) {
                logged_direct = true;
                std::print("gfx: present path direct-to-surface {}x{} (blit=0)\n",
                           f->width, f->height);
            }
        }
        return 0;
    }

    /* 输出倍率 != 1（或调用方显式给子矩形）时才被动引入中间目标与缩放 blit。 */
    if (!ensure_blit_target(dv, f->width, f->height)) return -3;
    ensure_2d_pipelines(dv, WGPUTextureFormat_RGBA8Unorm);
    const int32_t rc = render_frame_to_target(dv, dv->blitTex, WGPUTextureFormat_RGBA8Unorm, f);
    if (rc != 0) {
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "maque-gfx", "offscreen render failed rc=%d", rc);
#endif
        return rc;
    }
    if (const char* info = std::getenv("MAQUE_RENDER3D_INFO"); info && info[0] == '1') {
        static bool logged_blit = false;
        if (!logged_blit) {
            logged_blit = true;
            std::print("gfx: present path scaled {}x{} -> {}x{} (blit=1)\n",
                       f->width, f->height, dv->surfaceWidth, dv->surfaceHeight);
        }
    }
    return blit_to_surface(dv, f, dv->blitView);
}

/* 持久 RenderTexture 成帧。直接反馈（目标同时出现在 sampled 槽）在后端再做一层防护：
 * 2D/mesh 自引用批次剔除；PBR/env 自引用槽替换为缺省纹理。跨目标依赖顺序由 runtime 校验。 */
static int32_t r_render_to_texture(void* self, int32_t id, const mq_renderer_frame3d* f) {
    auto* dv = (Device*)self;
    if (!dv || !f || id < 0 || id >= (int32_t)dv->textures.size()) return -1;
    Texture* target = dv->textures[(size_t)id];
    if (!target || !target->render_target || !target->tex) return -2;
    if (f->width != target->width || f->height != target->height || f->out) return -3;

    mq_renderer_frame3d safe = *f;
    std::vector<mq_renderer_item> items;
    if (f->items && f->item_count) {
        items.reserve(f->item_count);
        for (uint32_t i = 0; i < f->item_count; ++i)
            if (f->items[i].texture != id) items.push_back(f->items[i]);
        safe.items = items.data();
        safe.item_count = (uint32_t)items.size();
    }
    std::vector<mq_renderer_mesh> meshes;
    if (f->meshes && f->mesh_count) {
        meshes.reserve(f->mesh_count);
        for (uint32_t i = 0; i < f->mesh_count; ++i)
            if (f->meshes[i].texture != id) meshes.push_back(f->meshes[i]);
        safe.meshes = meshes.data();
        safe.mesh_count = (uint32_t)meshes.size();
    }
    std::vector<mq_renderer_pbr_material> materials;
    if (f->materials && f->material_count) {
        materials.assign(f->materials, f->materials + f->material_count);
        for (auto& m : materials) {
            auto clear_slots = [&](int32_t* slots, int n) {
                for (int i = 0; i < n; ++i) if (slots[i] == id) slots[i] = -1;
            };
            clear_slots(m.textures, 5);
            clear_slots(m.textures2, 3);
            clear_slots(m.textures3, 7);
            clear_slots(m.textures4, 2);
            clear_slots(m.textures5, 1);
            clear_slots(m.textures6, 2);
            clear_slots(m.textures7, 1);
        }
        safe.materials = materials.data();
    }
    if (safe.env.sky_texture == id) safe.env.sky_texture = -1;
    if (safe.env.env_texture == id) safe.env.env_texture = -1;
    if (safe.env.env_irradiance_texture == id) safe.env.env_irradiance_texture = -1;
    if (safe.env.env_cubemap == id) safe.env.env_cubemap = -1;
    if (safe.env.env_cubemap_irradiance == id) safe.env.env_cubemap_irradiance = -1;
    /* RenderTexture = 场景相机离屏纹理：不叠整帧后处理（见 render_frame_to_target 说明）。 */
    return render_frame_to_target(dv, target->tex, target->format, &safe, true, false);
}

static int32_t r_read_texture(void* self, int32_t id, uint8_t* out, uint32_t out_size) {
    auto* dv = (Device*)self;
    if (!dv || !out || id < 0 || id >= (int32_t)dv->textures.size()) return -1;
    Texture* t = dv->textures[(size_t)id];
    if (!t || !t->render_target || t->format != WGPUTextureFormat_RGBA8Unorm) return -2;
    const uint64_t needed = (uint64_t)t->width * (uint64_t)t->height * 4u;
    if (needed > out_size) return -3;
    return readback_rgba8(dv, t->tex, t->width, t->height, out, out_size);
}

static int32_t r_present(void* self) {
    auto* dv = (Device*)self;
    if (!dv) return -1;
    if (!dv->surface) return 0;               /* 离屏路径：空操作 */
    if (dv->surfaceView) { wgpuTextureViewRelease(dv->surfaceView); dv->surfaceView = nullptr; }
    const WGPUStatus status = wgpuSurfacePresent(dv->surface);
    if (dv->surfaceTex) { wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr; }
    /* 直呈路径没有 readback 的 map/poll 同步：每帧把 wgpu 的事件队列排空一次，
     * 让 `wgpuTextureRelease`/`wgpuBufferRelease` 的延迟销毁真正回收（否则长跑 RSS/VRAM 缓慢增长）。
     * 只做非阻塞 ProcessEvents（该构建的 WaitAny 未实现，见 AGENTS）。 */
    if (status == WGPUStatus_Success && dv->instance) wgpuInstanceProcessEvents(dv->instance);
    return status == WGPUStatus_Success ? 0 : -2;
}

/* 网格顶点（与 assets/builtin/shaders/mesh/shader.wgsl 的顶点布局严格一致：stride 48B）
 * col  = light 色（骨骼 × 槽位 × 附件）；col2 = dark 色（两色着色 TintBlack）。
 * dark 缺省 = (0,0,0,1)：此时着色公式**精确退化**为旧的 `tex * light`，未启用该特性的素材不回归。 */
struct MeshVertex { float x, y, u, v, r, g, b, a, d0, d1, d2, d3; };
static_assert(sizeof(MeshVertex) == 48, "MeshVertex 必须与 WGSL 顶点布局一致（stride 48）");
static_assert(offsetof(MeshVertex, r) == 16, "col 必须在 offset 16（location 2）");
static_assert(offsetof(MeshVertex, d0) == 32, "dark 必须在 offset 32（location 3）");

/* 一条绘制命令：**图元批次**（实例化 6 顶点）或**网格批次**（索引绘制）。
 * 定义在 ui_batch.h 的 BatchDraw（合批器输出）；两者在同一序列里按 (layer, z, 原始序)
 * 排序 → 网格与精灵可以正确互相遮挡。 */

/* 列主序 4×4 乘法：o = a * b（与 WGSL/WebGPU 的列主序约定一致）。 */
static void mat4_mul(const float* a, const float* b, float* o) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            o[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1] +
                           a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
}

/* 4x4 逆（列主序；天空背景由 NDC 反推世界射线）。 */
static void mat4_invert(const float* m, float* out) {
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

static void mat4_look_at(const float eye[3], const float ctr[3], const float up[3], float* m) {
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
static void mat4_ortho(float zn, float zf, float half, float* m) {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = 1.0F / half; m[5] = 1.0F / half;
    m[10] = 1.0F / (zf - zn); m[14] = -zn / (zf - zn); m[15] = 1.0F;
}
/* 任意正交盒（视空间 x∈[l,r]、y∈[b,t]、z∈[zn,zf]，zn > zf 且都为负=相机前方）。
 * 与 mat4_ortho 的 WebGPU NDC 约定完全一致（z∈[0,1]：near→0、far→1），只是 x/y 各自缩放+平移。
 * 用于按场景 mesh bounds 拟合方向光阴影视锥（审计 R2：旧实现固定原点+半径启发式、忽略 bounds）。 */
static void mat4_ortho_box(float l, float r, float b, float t, float zn, float zf, float* m) {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = 2.0F / (r - l);
    m[5] = 2.0F / (t - b);
    m[10] = 1.0F / (zf - zn);
    m[12] = -(r + l) / (r - l);
    m[13] = -(t + b) / (t - b);
    m[14] = -zn / (zf - zn);
    m[15] = 1.0F;
}
/* model 矩阵左上 3×3 的行列式（列主序）：<0 = 镜像缩放 → 三角形绕序翻转，材质管线需 frontFace=CW。 */
static float mat3_det(const float m[16]) {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) -
           m[4] * (m[1] * m[10] - m[2] * m[9]) +
           m[8] * (m[1] * m[6] - m[2] * m[5]);
}
/* 材质 uniform 打包（plans/19/24/28）：96 floats / 384B，与 pbr shader 的 Draw 结构逐项对应
 * （第 22 轮追加 trans vec4 = diffuse transmission factor/color；plans/28 追加 morph0/1/2 三个 vec4）。
 * 阴影 pass 与主 pass 共用同一函数，避免两处字段漂移。 */
static constexpr int kMatUniformFloats = 96;
static void pack_draw_uniform(float* du, const float model[16], const mq_renderer_pbr_material* mat,
                              const float* morph_weights, uint32_t morph_count,
                              uint32_t morph_vertices, bool morph_normals) {
    std::memset(du, 0, sizeof(float) * (size_t)kMatUniformFloats);
    std::memcpy(du, model, sizeof(float) * 16);                    /* 0..15：模型矩阵 */
    /* morph（plans/28 §3.4；Draw 尾部 3 个 vec4，与材质无关 = 每 draw 的实例数据）：
     *   morph0 = (target_count, w0, w1, w2)
     *   morph1 = (w3, w4, w5, w6)
     *   morph2 = (w7, vertex_count, has_normals, 0)
     * 非 morph draw：count=0 → 顶点着色器一次比较后走基础网格（与旧画面逐字节一致）。 */
    du[84] = (float)morph_count;
    for (int i = 0; i < 7; ++i)
        du[85 + i] = (morph_weights && (uint32_t)i < morph_count) ? morph_weights[i] : 0.0F;
    du[92] = (morph_weights && morph_count > 7) ? morph_weights[7] : 0.0F;
    du[93] = (float)morph_vertices;
    du[94] = morph_normals ? 1.0F : 0.0F;
    if (!mat) {
        /* 无材质：沿用历史默认灰（基色白/粗糙度 0.6/无 clearcoat） */
        du[16] = du[17] = du[18] = du[19] = 1.0F;
        du[23] = 1.0F;                                             /* emissive_intensity */
        du[25] = 0.6F;                                             /* roughness */
        du[26] = 1.0F;                                             /* normal_scale */
        du[27] = 1.0F;                                             /* occlusion */
        du[28] = 0.5F;                                             /* alpha_cutoff */
        du[32] = 0.0F; du[33] = 0.03F;                             /* clearcoat */
        du[36] = 0.0F; du[37] = 2.0F; du[38] = 0.0F; du[39] = 1.0F;/* model/side/flags2/opacity */
        du[40] = 1.0F; du[41] = 1.5F; du[42] = 30.0F; du[43] = 1.0F;
        du[44] = 0.0F; du[45] = 0.5F; du[46] = 0.0F; du[47] = 1.3F;
        du[48] = 100.0F; du[49] = 400.0F; du[50] = 0.0F; du[51] = 0.0F;
        du[52] = 0.0F; du[53] = 1.0F; du[54] = 1.0F; du[55] = 3.0F;
        du[56] = du[57] = du[58] = 1.0F;                           /* specular */
        du[59] = 0.0F; du[63] = 0.0F;                              /* uv_rotation / normal_uv_rotation */
        du[64] = du[65] = 1.0F; du[66] = du[67] = 0.0F;             /* uv scale/offset */
        du[68] = du[69] = 1.0F; du[70] = du[71] = 0.0F;             /* normal uv scale/offset */
        return;
    }
    du[16] = mat->base_color[0]; du[17] = mat->base_color[1];
    du[18] = mat->base_color[2]; du[19] = mat->base_color[3];
    du[20] = mat->emissive[0]; du[21] = mat->emissive[1]; du[22] = mat->emissive[2];
    du[23] = mat->emissive_intensity;
    du[24] = mat->metallic; du[25] = mat->roughness;
    du[26] = mat->normal_scale; du[27] = mat->occlusion_strength;
    du[28] = mat->alpha_cutoff; du[29] = (float)mat->alpha_mode; du[30] = (float)mat->flags;
    du[32] = mat->clearcoat; du[33] = mat->clearcoat_roughness;
    du[36] = (float)mat->shading_model; du[37] = (float)mat->side;
    du[38] = (float)mat->flags2; du[39] = mat->opacity;
    du[40] = mat->specular_intensity; du[41] = mat->ior;
    du[42] = mat->shininess; du[43] = mat->env_intensity;
    du[44] = mat->sheen; du[45] = mat->sheen_roughness;
    du[46] = mat->iridescence; du[47] = mat->iridescence_ior;
    du[48] = mat->iridescence_thickness_min; du[49] = mat->iridescence_thickness_max;
    du[50] = mat->anisotropy; du[51] = mat->anisotropy_rotation;
    /* transmission：dispersion → Draw.alpha.w（alpha vec4 的 w 旧未用）；volume_thickness → Draw.clearcoat.z。 */
    du[31] = mat->dispersion;
    du[34] = mat->volume_thickness;
    /* diffuse transmission（第 22 轮）：Draw.trans = (factor, color.rgb)，材质 uniform 尾部追加一个 vec4。 */
    du[72] = mat->diffuse_transmission_factor;
    du[73] = mat->diffuse_transmission_color[0];
    du[74] = mat->diffuse_transmission_color[1];
    du[75] = mat->diffuse_transmission_color[2];
    /* KHR_materials_volume（第 24 轮）：Draw.vol = (attenuation_color.rgb, attenuation_distance)、
     * Draw.scatter = (multiscatter_color.rgb, 0)。 */
    du[76] = mat->attenuation_color[0]; du[77] = mat->attenuation_color[1];
    du[78] = mat->attenuation_color[2]; du[79] = mat->attenuation_distance;
    du[80] = mat->multiscatter_color[0]; du[81] = mat->multiscatter_color[1];
    du[82] = mat->multiscatter_color[2];
    du[52] = (float)mat->depth_packing; du[53] = mat->normal_scale_y;
    du[54] = mat->clearcoat_normal_scale; du[55] = (float)mat->toon_steps;
    du[56] = mat->specular[0]; du[57] = mat->specular[1]; du[58] = mat->specular[2];
    du[59] = mat->uv_rotation;                                   /* specular.w = 基础贴图 UV 旋转 */
    du[60] = mat->sheen_color[0]; du[61] = mat->sheen_color[1]; du[62] = mat->sheen_color[2];
    du[63] = mat->normal_uv_rotation;                            /* sheen_color.w = 法线贴图 UV 旋转 */
    du[64] = mat->uv_scale[0]; du[65] = mat->uv_scale[1];
    du[66] = mat->uv_offset[0]; du[67] = mat->uv_offset[1];
    du[68] = mat->normal_uv_scale[0]; du[69] = mat->normal_uv_scale[1];
    du[70] = mat->normal_uv_offset[0]; du[71] = mat->normal_uv_offset[1];
}

/* 材质贴图句柄 → 纹理 view（非法/未给 → fallback 缺省纹理） */
static WGPUTextureView material_tex_view(Device* dv, int32_t handle, WGPUTextureView fallback) {
    if (dv && handle >= 0 && (size_t)handle < dv->textures.size()) {
        Texture* t = dv->textures[(size_t)handle];
        if (t && t->view) return t->view;
    }
    return fallback;
}

/* 材质贴图采样器：RenderTexture sampler 优先，否则用**第一张有效静态贴图**的 sampler。
 * create_texture2 / create_render_texture 都按描述符创建独立 sampler；PBR 当前 bind layout 只有一个
 * sampler，无法逐槽绑定。优先 RT 可保证动态画面的 nearest/linear 与声明一致；没有 RT 时继续采用
 * 第一张静态贴图的 wrap/filter，避免旧的全局 ClampToEdge+linear 让 UV>1 拉伸或 NEAREST 变糊。 */
static WGPUSampler material_sampler(Device* dv, const mq_renderer_pbr_material* mat) {
    if (dv && mat) {
        /* 当前 PBR bind layout 只有一个 sampler；若材质含 RenderTexture，优先采用它的过滤设置，
         * 不让槽位顺序决定 RT 的 nearest/linear。其余静态贴图沿用同一材质 sampler 约定。 */
        auto render_target_sampler = [&](int32_t h) -> WGPUSampler {
            if (h < 0 || (size_t)h >= dv->textures.size()) return nullptr;
            Texture* t = dv->textures[(size_t)h];
            return t && t->render_target ? t->sampler : nullptr;
        };
        auto scan_rt = [&](const int32_t* slots, int count) -> WGPUSampler {
            for (int i = 0; i < count; ++i)
                if (WGPUSampler s = render_target_sampler(slots[i])) return s;
            return nullptr;
        };
        if (WGPUSampler s = scan_rt(mat->textures, 5)) return s;
        if (WGPUSampler s = scan_rt(mat->textures2, 3)) return s;
        if (WGPUSampler s = scan_rt(mat->textures3, 7)) return s;
        if (WGPUSampler s = scan_rt(mat->textures4, 2)) return s;
        if (WGPUSampler s = scan_rt(mat->textures5, 1)) return s;
        if (WGPUSampler s = scan_rt(mat->textures6, 2)) return s;
        if (WGPUSampler s = scan_rt(mat->textures7, 1)) return s;
        for (int i = 0; i < 5; ++i) {                       /* albedo→mr→ao→normal→emissive */
            const int32_t h = mat->textures[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        for (int i = 0; i < 3; ++i) {                       /* matcap / gradient / clearcoat-normal */
            const int32_t h = mat->textures2[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        for (int i = 0; i < 7; ++i) {                       /* KHR 扩展 7 槽（textures3） */
            const int32_t h = mat->textures3[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        for (int i = 0; i < 2; ++i) {                       /* KHR_materials_specular 2 槽（textures4） */
            const int32_t h = mat->textures4[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        {                                                   /* transmission 贴图槽（textures5） */
            const int32_t h = mat->textures5[0];
            if (h >= 0 && (size_t)h < dv->textures.size()) {
                Texture* t = dv->textures[(size_t)h];
                if (t && t->sampler) return t->sampler;
            }
        }
        for (int i = 0; i < 2; ++i) {                       /* diffuse transmission 两槽（textures6） */
            const int32_t h = mat->textures6[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        {                                                   /* volume thickness 槽（textures7） */
            const int32_t h = mat->textures7[0];
            if (h >= 0 && (size_t)h < dv->textures.size()) {
                Texture* t = dv->textures[(size_t)h];
                if (t && t->sampler) return t->sampler;
            }
        }
    }
    return dv ? dv->sampler : nullptr;
}

static void fill_material_bind_entries(Device* dv, WGPUBindGroupEntry (&e)[25], WGPUBuffer buf, size_t buf_size,
                                       const mq_renderer_pbr_material* mat, WGPUBuffer skin_buf,
                                       WGPUBuffer morph_buf) {
    const WGPUTextureView white = dv->whiteTexView;
    const WGPUTextureView neutral = dv->neutralNormalView ? dv->neutralNormalView : dv->whiteTexView;
    std::memset(e, 0, sizeof(e));
    e[0].binding = 0; e[0].buffer = buf; e[0].size = buf_size;
    e[1].binding = 1; e[1].textureView = material_tex_view(dv, mat ? mat->textures[0] : -1, white);
    e[2].binding = 2; e[2].sampler = material_sampler(dv, mat);   /* R1：per-texture wrap/filter 恢复 */
    e[3].binding = 3; e[3].textureView = material_tex_view(dv, mat ? mat->textures[1] : -1, white);
    e[4].binding = 4; e[4].textureView = material_tex_view(dv, mat ? mat->textures[2] : -1, white);
    e[5].binding = 5; e[5].textureView = material_tex_view(dv, mat ? mat->textures[3] : -1, neutral);
    e[6].binding = 6; e[6].textureView = material_tex_view(dv, mat ? mat->textures[4] : -1, white);
    e[7].binding = 7; e[7].textureView = material_tex_view(dv, mat ? mat->textures2[0] : -1, white);
    e[8].binding = 8; e[8].textureView = material_tex_view(dv, mat ? mat->textures2[1] : -1, white);
    e[9].binding = 9; e[9].textureView = material_tex_view(dv, mat ? mat->textures2[2] : -1, neutral);
    /* KHR 扩展 7 槽（plans/20）：绑定 10..16 对应 textures3[0..6]。
     * 缺失槽绑 1×1 白 —— shader 侧用 flags2 presence bit12..18 决定是否采样/参与计算，
     * 所以白色不会污染旧材质（presence=0 时根本不读数）。
     * 注：iridescence_thickness 缺失绑 white → 采样 G=1，shader 按 bit17 决定是否 mix。 */
    for (int i = 0; i < 7; ++i) {
        WGPUBindGroupEntry& en = e[10 + i];
        en.binding = (uint32_t)(10 + i);
        en.textureView = material_tex_view(dv, mat ? mat->textures3[i] : -1, white);
    }
    /* KHR_materials_specular 两槽（binding 17/18；缺失绑 white，presence=0 不采样）。 */
    for (int i = 0; i < 2; ++i) {
        WGPUBindGroupEntry& en = e[17 + i];
        en.binding = (uint32_t)(17 + i);
        en.textureView = material_tex_view(dv, mat ? mat->textures4[i] : -1, white);
    }
    /* transmissionTexture（binding 19；缺失绑 white，flags2 bit23 presence=0 时不采样）。
     * R 通道 = 透射率掩码（0=不透、1=全透，线性数据）。 */
    e[19].binding = 19;
    e[19].textureView = material_tex_view(dv, mat ? mat->textures5[0] : -1, white);
    /* diffuse transmission 两槽（binding 20/21；缺失绑 white，presence=flags2 bit25/26）。
     * 20 = diffuseTransmissionTexture（A 乘子，线性）、21 = diffuseTransmissionColorTexture（RGB，sRGB）。 */
    e[20].binding = 20;
    e[20].textureView = material_tex_view(dv, mat ? mat->textures6[0] : -1, white);
    e[21].binding = 21;
    e[21].textureView = material_tex_view(dv, mat ? mat->textures6[1] : -1, white);
    /* volume thicknessTexture.G（binding 22；presence = flags2 bit27） */
    e[22].binding = 22;
    e[22].textureView = material_tex_view(dv, mat ? mat->textures7[0] : -1, white);
    /* 蒙皮调色板（binding 23，只读 storage）：蒙皮 draw 传本帧调色板 buffer，
     * 非蒙皮 / 调色板非法 → 绑设备级 64B 单位 mat4 占位（shader 的旧入口不读它）。
     * size 用 WGPU_WHOLE_SIZE（= 绑定到 buffer 末尾；本头文件里 INIT 默认值，0 是非法绑定大小）。 */
    e[23].binding = 23;
    e[23].buffer = skin_buf ? skin_buf : dv->dummySkinBuf;
    e[23].size = WGPU_WHOLE_SIZE;
    /* morph target 增量（binding 24，只读 storage，Vertex 阶段）：morph draw 传本网格的增量
     * buffer（装配期一次性上传）；非 morph draw 绑设备级 32B 全 0 占位（shader 由
     * dr.morph0.x == 0 提前返回，不读占位内容）。 */
    e[24].binding = 24;
    e[24].buffer = morph_buf ? morph_buf : dv->dummyMorphBuf;
    e[24].size = WGPU_WHOLE_SIZE;
}

/* 蒙皮调色板（group1 binding23）：joint_count 个列主序 mat4 的只读 storage buffer。
 * 逐 draw 槽位复用（见 DrawSlot）；非法 skin 返回 nullptr，调用方绑单位 mat4 占位。 */
static constexpr uint32_t kSkinMaxJoints = 256;
static const mq_renderer_skin* frame_skin(const mq_renderer_frame3d* f, int32_t skin_idx) {
    const mq_renderer_skin* sk = nullptr;
    const char* why = nullptr;
    if (!f->skins || skin_idx < 0 || (uint32_t)skin_idx >= f->skin_count) {
        why = "draw.skin 越界或 frame3d.skins 为空";
    } else {
        sk = &f->skins[skin_idx];
        if (!sk->palette) why = "skin.palette 为空";
        else if (sk->joint_count == 0) why = "joint_count=0";
        else if (sk->joint_count > kSkinMaxJoints) why = "joint_count > 256";
    }
    if (why) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::print(stderr, "gfx: 蒙皮调色板不可用（{}）→ 该 draw 绑单位 mat4 占位（退回非蒙皮）\n", why);
        }
        return nullptr;
    }
    return sk;
}

/* GPU morph 权重（plans/28 §3.2）：frame3d.morph_weights 按 **draw 下标** 连续 8 float。
 * 只有 morph_weight_count == draw_count 且该网格真有增量 buffer 时才生效；否则视为无 morph
 * （旧调用方零初始化 → 基础网格，与历史像素一致）。 */
static bool frame_morph(const mq_renderer_frame3d* f, size_t di, const MeshGpu* m,
                        const float** out_weights, uint32_t* out_count,
                        uint32_t* out_vertices, bool* out_normals) {
    *out_weights = nullptr; *out_count = 0; *out_vertices = 0; *out_normals = false;
    if (!f || !m || !m->morph || m->morph_targets == 0) return false;
    if (!f->morph_weights || f->morph_weight_count != f->draw_count) return false;
    if (di >= (size_t)f->draw_count) return false;
    *out_weights = f->morph_weights + di * 8u;
    *out_count = m->morph_targets;
    *out_vertices = m->morph_vertices;
    *out_normals = m->morph_normals;
    return true;
}

/* draw 槽位 key：只包含 bind group 依赖的材质贴图句柄 + 蒙皮关节数 + morph buffer
 *（模型矩阵/颜色/权重等只写 uniform）。morph buffer 必须混入：否则跨帧/换场景后会绑到
 * 上一个 draw 的网格增量（同材质不同网格的 morph 会串）。 */
static uint64_t draw_slot_key(const mq_renderer_pbr_material* mat, uint32_t joints, WGPUBuffer morph) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
    mix(mat ? 1u : 0u);
    if (mat) {
        for (int32_t v : mat->textures) mix((uint32_t)v);
        for (int32_t v : mat->textures2) mix((uint32_t)v);
        for (int32_t v : mat->textures3) mix((uint32_t)v);
        for (int32_t v : mat->textures4) mix((uint32_t)v);
        for (int32_t v : mat->textures5) mix((uint32_t)v);
        for (int32_t v : mat->textures6) mix((uint32_t)v);
        for (int32_t v : mat->textures7) mix((uint32_t)v);
    }
    mix(joints);
    mix((uint64_t)(uintptr_t)morph);
    return h;
}

static void trim_draw_slots(std::vector<Device::DrawSlot>& slots, size_t n) {
    for (size_t i = n; i < slots.size(); ++i) Device::releaseSlot(slots[i]);
    if (slots.size() > n) slots.resize(n);
}

/* 取（必要时创建）一个逐 draw 槽位：复用 ub/bind group/skin buffer，只写本帧数据。 */
static Device::DrawSlot& ensure_draw_slot(Device* dv, std::vector<Device::DrawSlot>& slots, size_t idx,
                                          const mq_renderer_pbr_material* mat, const void* uniform,
                                          size_t uniform_size, const mq_renderer_skin* skin,
                                          WGPUBuffer morph_buf) {
    if (slots.size() <= idx) slots.resize(idx + 1);
    Device::DrawSlot& s = slots[idx];
    const uint32_t joints = skin ? skin->joint_count : 0;
    const uint64_t key = draw_slot_key(mat, joints, morph_buf);
    const bool reuse = s.bg && s.ub && s.key == key &&
                       (!skin || (s.skin && s.skinBytes >= (uint64_t)joints * 64u));
    if (!reuse) {
        Device::releaseSlot(s);
        WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
        ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        ubd.size = uniform_size;
        s.ub = wgpuDeviceCreateBuffer(dv->device, &ubd);
        if (skin) {
            WGPUBufferDescriptor sbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            sbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
            sbd.size = (uint64_t)joints * 64u;
            s.skin = wgpuDeviceCreateBuffer(dv->device, &sbd);
            s.skinBytes = (uint32_t)((uint64_t)joints * 64u);
        }
        WGPUBindGroupEntry e[25] = {};
        fill_material_bind_entries(dv, e, s.ub, uniform_size, mat, s.skin, morph_buf);
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = dv->p3dDrawBgl; bgd.entryCount = 25; bgd.entries = e;
        s.bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        s.key = key;
    }
    if (s.ub && uniform) wgpuQueueWriteBuffer(dv->queue, s.ub, 0, uniform, uniform_size);
    if (s.skin && skin) wgpuQueueWriteBuffer(dv->queue, s.skin, 0, skin->palette, (size_t)joints * 64u);
    return s;
}

/* 粒子纹理 bind group（group1）：按 (纹理句柄, view, sampler) 缓存。
 * 句柄在 gfx 里只追加不复用；RenderTexture 原位配置会换 view → 旧条目替换而非累积。 */
static WGPUBindGroup part_texture_bg(Device* dv, int32_t tex) {
    if (!dv || !dv->partTexBgl) return nullptr;
    WGPUTextureView view = dv->whiteTexView;
    WGPUSampler sampler = dv->sampler;
    if (tex >= 0 && (size_t)tex < dv->textures.size() && dv->textures[(size_t)tex]) {
        const Texture* t = dv->textures[(size_t)tex];
        if (t->view) view = t->view;
        if (t->sampler) sampler = t->sampler;
    }
    if (!view || !sampler) return nullptr;
    for (auto& e : dv->partBgs) {
        if (e.tex != tex) continue;
        if (e.view == view && e.sampler == sampler) return e.bg;
        if (e.bg) wgpuBindGroupRelease(e.bg);
        e.view = view; e.sampler = sampler; e.bg = nullptr;
    }
    WGPUBindGroupEntry be[2] = {};
    be[0].binding = 0; be[0].textureView = view;
    be[1].binding = 1; be[1].sampler = sampler;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = dv->partTexBgl; bgd.entryCount = 2; bgd.entries = be;
    WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
    if (bg) dv->partBgs.push_back(Device::PartBg{ tex, view, sampler, bg });
    return bg;
}

/* M2：3D pass（depth + unlit3d）渲染进 target；2D 覆盖层由调用方随后
 * 用 render_impl(target, clear_first=false) 叠加（保持 2D 像素路径完全不变）。 */
static int32_t render_3d_only(Device* dv, WGPUTexture target, WGPUTextureFormat target_format,
                              const mq_renderer_frame3d* f, bool allow_scene_copy) {
    if (!dv || !target || !f) return 1;
    static const bool shadow_on = [] {
        const char* e = std::getenv("MAQUE_SHADOW");
        return !e || (std::strcmp(e, "0") != 0 && std::strcmp(e, "off") != 0);
    }();
    if (f->view_count == 0 || !f->views) return 0;
    if (f->draw_count > 0 && !f->draws) return 1;     /* 防御：非法帧描述（不做静默降级） */
    trim_draw_slots(dv->shadowDrawSlots, f->draw_count);
    trim_draw_slots(dv->mainDrawSlots, f->draw_count);
    const int render_mode =
        (f->render_mode == 1 || f->render_mode == 2 || f->render_mode == 3) ? f->render_mode : 0;
    if (dv->lastRenderMode != render_mode) {
        dv->lastRenderMode = render_mode;
        if (const char* info = std::getenv("MAQUE_RENDER3D_INFO"); info && info[0] == '1') {
            static const char* const names[4] = { "rendered", "solid", "wireframe", "textured" };
            std::print("gfx: 3D render mode {}\n", names[render_mode]);
        }
    }
    /* MSAA：仅接受 1/4（WebGPU 规范允许的 sampleCount）；创建失败自动回退 1x。
     * 管线按 sampleCount 分两份缓存（rp.multisample.count），所以先定样本数再建管线。 */
    int32_t msaa = (f->msaa_samples == 4) ? 4 : 1;
    for (uint32_t i = 0; i < f->view_count; ++i)
        if (f->views[i].clear_mode >= 2) { msaa = 1; break; }
    ensure_3d_pipelines(dv, target_format, msaa > 1);
    if (!dv->p3dShader || !dv->p3dPl) return 0;      /* shader 剔除：3D 跳过（原因已打印） */
    if (!ensure_depth(dv, f->width, f->height)) return 2;
    if (msaa > 1) {
        static bool logged_msaa = false;
        if (!logged_msaa) {
            logged_msaa = true;
            if (const char* info = std::getenv("MAQUE_RENDER3D_INFO"); info && info[0] == '1')
                std::print(stderr, "gfx: 3D MSAA 4x（{}x{}，pass resolve 到目标）\n", f->width, f->height);
        }
    }
    if (msaa > 1 && !ensure_msaa(dv, f->width, f->height, target_format, msaa)) {
        static bool warned_msaa = false;
        if (!warned_msaa) {
            warned_msaa = true;
            std::print(stderr, "gfx: 4x MSAA 附件创建失败 → 本帧回退 1x（{}x{} fmt={}）\n",
                       f->width, f->height, (int)target_format);
        }
        msaa = 1;
    }
    /* group0 的 binding1/2 分别是 depth 纹理与 comparison sampler：主 pass 无论如何都要能绑一组合法资源
     * （未启用阴影时绑 1×1 dummy depth + comparison sampler，z=0 让 shader 提前返回）。
     * 任一缺失只可能来自 GPU 资源创建失败 → 明确跳过 3D 并打印一次（R19：绝不把 filtering sampler 绑到
     * comparison 槽，那会让整个 bind group 校验失败）。 */
    if (!dv->dummyDepthView || !dv->shadowSampler) {
        static bool warned_shadow_res = false;
        if (!warned_shadow_res) {
            warned_shadow_res = true;
            std::print(stderr, "gfx: 阴影占位深度纹理/比较采样器不可用 → 3D 跳过本帧\n");
        }
        return 3;
    }
    WGPUTextureView view = wgpuTextureCreateView(target, nullptr);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    /* ---- 光源顺序（R4）：方向光在前、其余在后，各自保持原相对序 ----
     * shader 的阴影固定乘在 lights[0]（30_lighting.wgsl: `if (li == 0)`），而 runtime 的灯序 = 实体 id 序，
     * 不保证方向光最先（例如先创建点光）。这里做一次确定性重排，保证 0 号就是方向光；超过 8 盏按
     * "方向光优先"截断并打印一次告警（shader 的数组上限是 8）。 */
    uint32_t light_order[8] = {};
    uint32_t light_count = 0;
    {
        auto push_lights = [&](bool want_dir) {
            if (!f->lights) return;                        /* 防御：light_count>0 但指针为空 */
            for (uint32_t i = 0; i < f->light_count && light_count < 8; ++i)
                if ((f->lights[i].type == 0) == want_dir) light_order[light_count++] = i;
        };
        push_lights(true);
        push_lights(false);
        if (f->light_count > 8) {
            static bool warned_many_lights = false;
            if (!warned_many_lights) {
                warned_many_lights = true;
                std::print(stderr, "gfx: 光源 {} 盏 > shader 上限 8 → 按「方向光优先」截断（其余忽略）\n",
                           f->light_count);
            }
        }
    }
    /* 光源 0 = 方向光（若无方向光则 has_shadow_light=false → 关闭阴影：light_vp 与 li==0 的约定不成立）。 */
    float ldir[3] = { 0.0F, -1.0F, 0.0F };
    float lcol[3] = { 1.0F, 1.0F, 1.0F };
    bool has_shadow_light = false;
    if (light_count > 0) {
        const mq_renderer_light& L0 = f->lights[light_order[0]];
        if (L0.type == 0) {
            /* render.Light.shadow_mode=Off → 不建 shadow map（光照仍生效）。 */
            has_shadow_light = (L0.flags & 1) != 0;
            ldir[0] = L0.dir[0]; ldir[1] = L0.dir[1]; ldir[2] = L0.dir[2];
            lcol[0] = L0.color[0] * L0.intensity;
            lcol[1] = L0.color[1] * L0.intensity;
            lcol[2] = L0.color[2] * L0.intensity;
        }
    }
    float ll = std::sqrt(ldir[0] * ldir[0] + ldir[1] * ldir[1] + ldir[2] * ldir[2]);
    if (ll < 1e-6F) { ldir[0] = 0.0F; ldir[1] = -1.0F; ldir[2] = 0.0F; ll = 1.0F; }
    ldir[0] /= ll; ldir[1] /= ll; ldir[2] /= ll;

    /* ---- 方向光阴影视锥拟合（R2）----
     * 旧实现：中心固定世界原点、半径 = max(4, |model 平移|₁ + 2.5) 封顶 12，mesh bounds 上传后从未使用
     * → 小尺度资产（如 ToyCar，scale=1e-4）阴影只剩几像素且 bias 大于物体；大/偏移资产阴影被裁掉。
     * 现在：把每个可绘制 draw 的 mesh 局部 bounds 8 角点 × model 变换到世界，再变换到光源视空间求 AABB，
     * 用 AABB 的 x/y 当作正交盒、z 当作 near/far。视锥随场景走，与模型尺度无关。
     * 无任何有效 mesh（bounds 非法/网格缺失）时回退旧启发式，保证老场景仍有合理阴影。 */
    const bool shadow_ready = render_mode == 0 && shadow_on && has_shadow_light && dv->shadowView &&
                              (dv->shadowPipeline[0] || dv->shadowPipeline[1] ||
                               dv->shadowPipeline[2] || dv->shadowPipeline[3]);
    float shadow_vp[16] = {};
    shadow_vp[0] = shadow_vp[5] = shadow_vp[10] = shadow_vp[15] = 1.0F;   /* 未启用：单位矩阵（shader 不会用） */
    float shadow_bias = 0.0012F;
    if (shadow_ready) {
        std::vector<float> corners;                    /* 每个有效 draw 8 个世界点（xyz 紧排） */
        corners.reserve((size_t)f->draw_count * 24u);
        /* plans/36：阴影只拟合**相机附近**的可投影物（长赛道上避免全场景包围盒把车影摊成几像素）。
         * 默认 120 世界单位；MAQUE_SHADOW_RANGE=0 关闭（旧行为 = 全场景）。跳过的是
         * 距离相机 > range 且包围球完全不进入 range 的 draw；蒙皮网格（model=identity）不参与距离过滤。 */
        static const float shadow_range = [] {
            const char* e = std::getenv("MAQUE_SHADOW_RANGE");
            const float v = (e && *e) ? (float)std::atof(e) : 0.0F;
            return v > 0.0F ? v : (e && *e ? 0.0F : 120.0F);
        }();
        const float* cam_eye = f->views[0].eye;
        for (uint32_t di = 0; di < f->draw_count; ++di) {
            const mq_renderer_draw3d& d = f->draws[di];
            if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size()) continue;
            MeshGpu* m = dv->meshes[(size_t)d.mesh];
            if (!m || !m->vbo || !m->ibo || m->index_count == 0) continue;
            if (shadow_range > 0.0F && d.skin < 0) {
                const float hx = 0.5F * (m->bounds_max[0] - m->bounds_min[0]);
                const float hy = 0.5F * (m->bounds_max[1] - m->bounds_min[1]);
                const float hz = 0.5F * (m->bounds_max[2] - m->bounds_min[2]);
                const float sx = std::sqrt(d.model[0] * d.model[0] + d.model[1] * d.model[1] + d.model[2] * d.model[2]);
                const float sy = std::sqrt(d.model[4] * d.model[4] + d.model[5] * d.model[5] + d.model[6] * d.model[6]);
                const float sz = std::sqrt(d.model[8] * d.model[8] + d.model[9] * d.model[9] + d.model[10] * d.model[10]);
                const float radius = std::sqrt(hx * hx * sx * sx + hy * hy * sy * sy + hz * hz * sz * sz);
                const float dx = d.model[12] - cam_eye[0];
                const float dy = d.model[13] - cam_eye[1];
                const float dz = d.model[14] - cam_eye[2];
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist - radius > shadow_range) continue;
            }
            for (int ci = 0; ci < 8; ++ci) {
                const float p[3] = { (ci & 1) ? m->bounds_max[0] : m->bounds_min[0],
                                     (ci & 2) ? m->bounds_max[1] : m->bounds_min[1],
                                     (ci & 4) ? m->bounds_max[2] : m->bounds_min[2] };
                corners.push_back(d.model[0] * p[0] + d.model[4] * p[1] + d.model[8] * p[2] + d.model[12]);
                corners.push_back(d.model[1] * p[0] + d.model[5] * p[1] + d.model[9] * p[2] + d.model[13]);
                corners.push_back(d.model[2] * p[0] + d.model[6] * p[1] + d.model[10] * p[2] + d.model[14]);
            }
        }
        /* look_at 的 up：光方向接近 ±Y 时换 X 轴，避免退化 */
        const float up[3] = { (std::fabs(ldir[1]) > 0.99F) ? 1.0F : 0.0F,
                              (std::fabs(ldir[1]) > 0.99F) ? 0.0F : 1.0F, 0.0F };
        float lview[16];
        if (!corners.empty()) {
            float max_r2 = 0.0F;
            for (size_t i = 0; i + 2 < corners.size(); i += 3) {
                const float x = corners[i], y = corners[i + 1], z = corners[i + 2];
                max_r2 = std::max(max_r2, x * x + y * y + z * z);
            }
            /* 视点放在包围球外侧（方向光无位置，只需要一个不产生除零的 look_at 参考点） */
            const float dist = std::max(1.0F, std::sqrt(max_r2) + 1.0F);
            const float eye[3] = { -ldir[0] * dist, -ldir[1] * dist, -ldir[2] * dist };
            const float ctr[3] = { 0.0F, 0.0F, 0.0F };
            mat4_look_at(eye, ctr, up, lview);
            float xmin = 1e30F, xmax = -1e30F, ymin = 1e30F, ymax = -1e30F;
            float znear = -1e30F, zfar = 1e30F;        /* 视空间 z：相机前方为负 → 近 = 较大值，远 = 较小值 */
            for (size_t i = 0; i + 2 < corners.size(); i += 3) {
                const float x = corners[i], y = corners[i + 1], z = corners[i + 2];
                const float vx = lview[0] * x + lview[4] * y + lview[8] * z + lview[12];
                const float vy = lview[1] * x + lview[5] * y + lview[9] * z + lview[13];
                const float vz = lview[2] * x + lview[6] * y + lview[10] * z + lview[14];
                xmin = std::min(xmin, vx); xmax = std::max(xmax, vx);
                ymin = std::min(ymin, vy); ymax = std::max(ymax, vy);
                znear = std::max(znear, vz); zfar = std::min(zfar, vz);
            }
            /* padding：xy 取 2% 尺寸（保证平面/边界片元不会被裁）、z 取范围 2% */
            const float extent = std::max(xmax - xmin, ymax - ymin);
            const float pad_xy = std::max(extent * 0.02F, 1e-4F);
            const float pad_z = std::max((znear - zfar) * 0.02F, 1e-4F);
            const float l = xmin - pad_xy, r = xmax + pad_xy;
            const float b = ymin - pad_xy, t = ymax + pad_xy;
            float zn = znear + pad_z, zf = zfar - pad_z;
            if (zn - zf < 1e-3F) zf = zn - 1e-3F;      /* 退化保护：极扁平场景仍给出稳定的深度范围 */
            float lproj[16];
            mat4_ortho_box(l, r, b, t, zn, zf, lproj);
            mat4_mul(lproj, lview, shadow_vp);
            /* NDC z 常数偏置按"纹素在世界空间的大小 / 深度范围"派生：
             * 1024² 贴图覆盖 max(宽,高) → texel_world = max(r-l, t-b)/1024；乘 1.5 texel 安全边际。
             * 旧值 0.0012 是固定 NDC（= 世界 0.0012*(zf-zn)，随场景尺度失真）→ R2/R15。 */
            const float depth_range = zn - zf;
            const float texel_world = std::max(r - l, t - b) / 1024.0F;
            shadow_bias = std::clamp(texel_world * 1.5F / depth_range, 1e-6F, 0.01F);
        } else {
            /* fallback：旧半径启发式（无 mesh bounds 可用时保持历史行为） */
            float radius = 4.0F;
            for (uint32_t di = 0; di < f->draw_count; ++di) {
                const float* mm = f->draws[di].model;
                const float reach = std::fabs(mm[12]) + std::fabs(mm[13]) + std::fabs(mm[14]) + 2.5F;
                if (reach > radius) radius = reach;
            }
            if (radius > 12.0F) radius = 12.0F;
            const float dist = radius * 2.0F;
            const float ctr[3] = { 0.0F, 0.0F, 0.0F };
            const float eye[3] = { -ldir[0] * dist, -ldir[1] * dist, -ldir[2] * dist };
            float lview2[16], lproj2[16];
            mat4_look_at(eye, ctr, up, lview2);
            mat4_ortho(-dist + radius * 1.5F, -dist - radius * 1.5F, radius * 1.2F, lproj2);
            mat4_mul(lproj2, lview2, shadow_vp);
            shadow_bias = 0.0012F;
        }
    }

    /* ---- 3D 粒子实例缓冲（plans/28 §4.5）----
     * 一次性上传本帧全部实例（48B × particle_count）；排序由 runtime 决定（gfx 不改顺序，
     * 保证同一帧多视图看到同一批实例）。每视图 globals（vp/view）各一份 buffer →
     * 多视图下不会互相覆盖（wgpuQueueWriteBuffer 立即生效，命令缓冲里引用同一 buffer）。 */
    const bool particles_ready = render_mode == 0 && f->particles && f->particle_systems &&
                                 f->particle_count > 0 && f->particle_system_count > 0 &&
                                 dv->partShader && dv->partPl;
    if (particles_ready) {
        const uint64_t need = (uint64_t)f->particle_count * sizeof(mq_renderer_particle);
        if (need > dv->partInstCap) {
            if (dv->partInstBuf) { wgpuBufferRelease(dv->partInstBuf); dv->partInstBuf = nullptr; }
            uint64_t cap = 4096;
            while (cap < need) cap <<= 1;
            WGPUBufferDescriptor pbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            pbd.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
            pbd.size = cap;
            dv->partInstBuf = wgpuDeviceCreateBuffer(dv->device, &pbd);
            dv->partInstCap = dv->partInstBuf ? cap : 0;
            if (!dv->partInstBuf) {
                static bool warned_part_buf = false;
                if (!warned_part_buf) {
                    warned_part_buf = true;
                    std::print(stderr, "gfx: 粒子实例缓冲创建失败 → 本帧跳过粒子批次\n");
                }
            }
        }
        if (dv->partInstBuf)
            wgpuQueueWriteBuffer(dv->queue, dv->partInstBuf, 0, f->particles, (size_t)need);
        while (dv->partViewBufs.size() < f->view_count) {
            Device::PartGlobals g;
            WGPUBufferDescriptor pbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            pbd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            pbd.size = 176;
            g.buf = wgpuDeviceCreateBuffer(dv->device, &pbd);
            if (g.buf) {
                WGPUBindGroupEntry be = WGPU_BIND_GROUP_ENTRY_INIT;
                be.binding = 0; be.buffer = g.buf; be.size = 176;
                WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bgd.layout = dv->partGlobalsBgl; bgd.entryCount = 1; bgd.entries = &be;
                g.bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
            }
            dv->partViewBufs.push_back(g);
        }
    }

    for (uint32_t vi = 0; vi < f->view_count; ++vi) {
        const mq_renderer_view3d& v = f->views[vi];
        float viewport[4] = { v.viewport[0], v.viewport[1], v.viewport[2], v.viewport[3] };
        if (viewport[2] <= 0.0F || viewport[3] <= 0.0F) {
            viewport[0] = viewport[1] = 0.0F;
            viewport[2] = (float)f->width; viewport[3] = (float)f->height;
        }
        viewport[0] = std::clamp(viewport[0], 0.0F, (float)f->width);
        viewport[1] = std::clamp(viewport[1], 0.0F, (float)f->height);
        viewport[2] = std::clamp(viewport[2], 0.0F, (float)f->width - viewport[0]);
        viewport[3] = std::clamp(viewport[3], 0.0F, (float)f->height - viewport[1]);
        if (viewport[2] <= 0.0F || viewport[3] <= 0.0F) continue;
        const uint32_t sx = (uint32_t)std::floor(viewport[0]);
        const uint32_t sy = (uint32_t)std::floor(viewport[1]);
        const uint32_t ex = (uint32_t)std::ceil(viewport[0] + viewport[2]);
        const uint32_t ey = (uint32_t)std::ceil(viewport[1] + viewport[3]);
        auto apply_viewport = [&](WGPURenderPassEncoder pass) {
            wgpuRenderPassEncoderSetViewport(pass, viewport[0], viewport[1], viewport[2], viewport[3], 0.0F, 1.0F);
            wgpuRenderPassEncoderSetScissorRect(pass, sx, sy, ex - sx, ey - sy);
        };
        float vp[16];
        mat4_mul(v.proj, v.view, vp);                /* vp = proj * view */
        CullPlane cull_planes[6];
        cull_planes_from_vp(vp, cull_planes);
        uint32_t culled_draws = 0;
        /* ---- 透明/折射拆分准备（plans/19 P1 transmission）----
         * 不透明先画；transmission 近似材质需要采样"位于其背后的不透明场景"做折射近似 →
         * opaque 画完把颜色 copy 成 scene color 纹理，再开第二个 pass 画 blend 列表（screen-space 折射）。
         * 普通离屏目标始终允许；直呈 surface 仅在 capabilities 声明 CopySrc 时允许，否则回退旧 alpha。 */
        std::vector<const mq_renderer_draw3d*> opaque_list, blend_list;
        opaque_list.reserve(f->draw_count);
        blend_list.reserve(f->draw_count);
        for (uint32_t di = 0; di < f->draw_count; ++di) {
            const mq_renderer_draw3d& d = f->draws[di];
            const uint32_t draw_mask = (d.flags & 0x40000000) ? (uint32_t)d.layer : 0xFFFFFFFFu;
            if ((draw_mask & (uint32_t)v.layer_mask) == 0) continue;
            /* plans/36：视锥剔除（runtime 按 MeshRenderer.frustum_culled 置 bit29）。
             * 阴影 pass 不剔除（视外物体的投影仍应落进画面）。 */
            static const bool cull_enabled = [] {
                const char* e = std::getenv("MAQUE_CULL");
                return !(e && *e && (e[0] == '0' || e[0] == 'o' || e[0] == 'O'));
            }();
            if (cull_enabled && (d.flags & 0x20000000) && d.skin < 0 && d.mesh >= 0 &&
                (size_t)d.mesh < dv->meshes.size() && dv->meshes[(size_t)d.mesh] &&
                dv->meshes[(size_t)d.mesh]->morph_targets == 0 &&
                draw_outside_frustum(*dv->meshes[(size_t)d.mesh], d.model, cull_planes)) {
                ++culled_draws;
                continue;
            }
            const mq_renderer_pbr_material* mm =
                (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                    ? &f->materials[d.material] : nullptr;
            if (mm && mm->alpha_mode == 2) blend_list.push_back(&d);
            else opaque_list.push_back(&d);
        }
        if (culled_draws > 0 && std::getenv("MAQUE_CULL_INFO")) {
            static uint64_t cull_frame = 0;
            if ((cull_frame++ % 60) == 0)
                std::print("gfx: culled draws {}/{} view={}\n", culled_draws, f->draw_count, vi);
        }
        {
            const float ex = v.eye[0], ey = v.eye[1], ez = v.eye[2];
            auto dist2 = [&](const mq_renderer_draw3d* d) {
                const float dx = d->model[12] - ex, dy = d->model[13] - ey, dz = d->model[14] - ez;
                return dx * dx + dy * dy + dz * dz;
            };
            std::stable_sort(blend_list.begin(), blend_list.end(),
                             [&](const mq_renderer_draw3d* a, const mq_renderer_draw3d* b) {
                                 return dist2(a) > dist2(b);
                             });
        }
        bool has_transmission = false;
        for (const mq_renderer_draw3d* d : blend_list) {
            const mq_renderer_pbr_material* mm =
                (f->materials && d->material >= 0 && (uint32_t)d->material < f->material_count)
                    ? &f->materials[d->material] : nullptr;
            if (mm && (mm->flags2 & 0x100000)) { has_transmission = true; break; }
        }
        /* 折射只在「单视图 + 离屏目标 + 至少一个 transmission 材质」时启用（多视图下整目标 copy 语义不成立）。 */
        bool refraction = render_mode == 0 && allow_scene_copy && has_transmission &&
                          f->view_count == 1 && dv->whiteTexView;
        WGPUTexture scene_tex = nullptr;
        WGPUTextureView scene_view = nullptr;
        if (refraction) {
            WGPUTextureDescriptor sctd = WGPU_TEXTURE_DESCRIPTOR_INIT;
            sctd.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
            sctd.dimension = WGPUTextureDimension_2D;
            sctd.size = WGPUExtent3D{ (uint32_t)f->width, (uint32_t)f->height, 1 };
            sctd.format = target_format;
            sctd.mipLevelCount = 1; sctd.sampleCount = 1;
            scene_tex = wgpuDeviceCreateTexture(dv->device, &sctd);
            if (scene_tex) scene_view = wgpuTextureCreateView(scene_tex, nullptr);
            if (!scene_view) {
                if (scene_tex) { wgpuTextureRelease(scene_tex); scene_tex = nullptr; }
                refraction = false;
            }
        }
        float cam[236] = {};
        std::memcpy(cam, vp, sizeof vp);
        cam[16] = v.eye[0]; cam[17] = v.eye[1]; cam[18] = v.eye[2]; cam[19] = v.exposure;
        cam[20] = ldir[0]; cam[21] = ldir[1]; cam[22] = ldir[2]; cam[23] = 0.0F;
        cam[24] = lcol[0]; cam[25] = lcol[1]; cam[26] = lcol[2]; cam[27] = 0.0F;
        cam[28] = f->env.env_color[0] * f->env.intensity;
        cam[29] = f->env.env_color[1] * f->env.intensity;
        cam[30] = f->env.env_color[2] * f->env.intensity;
        /* ambient.w = 1/像素宽（折射 pass 里 fragCoord→uv 用；旧未用）。 */
        cam[31] = (f->width > 0) ? 1.0F / (float)f->width : 1.0F;
        /* 阴影：light_vp 是按场景 mesh bounds 在光源视空间拟合的正交盒（R2，见循环外），
         * 对每个视图相同（方向光与相机无关）；未启用时为单位阵 + z=0（shader 直接返回 1）。 */
        std::memcpy(cam + 160, shadow_vp, sizeof shadow_vp);
        cam[176] = shadow_bias;
        cam[177] = 1.0F / 1024.0F;          /* 斜率项用的纹素尺寸（UV 单位；shader 现有公式保留） */
        cam[178] = shadow_ready ? 1.0F : 0.0F;
        /* shadow_params.w = 1/像素高（折射 uv 用；旧未用）。 */
        cam[179] = (f->height > 0) ? 1.0F / (float)f->height : 1.0F;
        /* 视矩阵（matcap 用 view-space 法线；plans/19）：camera uniform 尾部 16 floats */
        std::memcpy(cam + 180, v.view, sizeof(float) * 16);
        /* analytic studio IBL（plans/19）：天空/地面色（已乘环境强度）+ 软光箱强度 + 旋转（弧度） */
        cam[196] = f->env.env_sky_color[0] * f->env.intensity;
        cam[197] = f->env.env_sky_color[1] * f->env.intensity;
        cam[198] = f->env.env_sky_color[2] * f->env.intensity;
        cam[199] = f->env.env_highlight;
        cam[200] = f->env.env_ground_color[0] * f->env.intensity;
        cam[201] = f->env.env_ground_color[1] * f->env.intensity;
        cam[202] = f->env.env_ground_color[2] * f->env.intensity;
        cam[203] = f->env.env_rotation;
        /* env_info：x=env_intensity y=has_env_texture z=has_env_irradiance w=预留 */
        cam[204] = f->env.intensity;
        cam[205] = (f->env.env_texture >= 0) ? 1.0F : 0.0F;
        cam[206] = (f->env.env_irradiance_texture >= 0) ? 1.0F : 0.0F;
        /* env_info.w = 1 → transmission 材质走屏幕空间折射（scene color 已绑定）；0 → 旧 alpha 回退。 */
        cam[207] = refraction ? 1.0F : 0.0F;
        /* env4.x = 1 → cubemap env 生效（第 26 轮；shader 走 cube 采样路径） */
        cam[224] = (f->env.env_cubemap >= 0) ? 1.0F : 0.0F;
        /* plans/27 M1-2/M1-3：场景大气（雾 + 色调映射）→ shader Camera.atmos0/atmos1。
         * atmos0 = (fog_mode, fog_near, fog_far, fog_density)；
         * atmos1 = (fog_color.rgb, tone_mapping)。旧调用方零初始化 = 雾关 / tone None。 */
        cam[228] = (float)f->atmosphere.fog_mode;
        cam[229] = f->atmosphere.fog_near;
        cam[230] = f->atmosphere.fog_far;
        cam[231] = f->atmosphere.fog_density;
        cam[232] = f->atmosphere.fog_color[0];
        cam[233] = f->atmosphere.fog_color[1];
        cam[234] = f->atmosphere.fog_color[2];
        cam[235] = (float)f->atmosphere.tone_mapping;
        /* inv_vp（208..223）：天空背景全屏 pass 由 NDC 反推世界射线 */
        float inv_vp[16];
        mat4_invert(vp, inv_vp);
        std::memcpy(cam + 208, inv_vp, sizeof inv_vp);
        /* 光照数组（8 盏）：按 light_order 重排后的顺序（方向光在前，保证 0 号是方向光/阴影灯）。
         * 每盏 16 float = pos(4, w=类型) + dir(4) + color(4) + params(4)。 */
        for (uint32_t li = 0; li < 8; ++li) {
            float* dst = cam + 32 + li * 16;
            if (li < light_count) {
                const mq_renderer_light& L = f->lights[light_order[li]];
                dst[0] = L.pos[0]; dst[1] = L.pos[1]; dst[2] = L.pos[2];
                dst[3] = (L.type == 0) ? 1.0F : ((L.type == 1) ? 2.0F : 3.0F);
                dst[4] = L.dir[0]; dst[5] = L.dir[1]; dst[6] = L.dir[2]; dst[7] = 1.0F;
                dst[8] = L.color[0] * L.intensity;
                dst[9] = L.color[1] * L.intensity;
                dst[10] = L.color[2] * L.intensity;
                dst[11] = 1.0F;
                dst[12] = L.range; dst[13] = L.inner_cos; dst[14] = L.outer_cos; dst[15] = 0.0F;
            } else {
                dst[3] = 0.0F;                                   /* w=0 → 未启用 */
            }
        }
        WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
        ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        ubd.size = sizeof cam;
        if (!dv->camBuf) dv->camBuf = wgpuDeviceCreateBuffer(dv->device, &ubd);
        WGPUBuffer cbuf = dv->camBuf;
        if (cbuf) wgpuQueueWriteBuffer(dv->queue, cbuf, 0, cam, sizeof cam);
        /* 相机 bind group：binding6 = opacity pass 颜色拷贝（scene color）。不透明 pass 与直呈回退绑 1×1 白。 */
        auto make_cam_bg = [&](WGPUTextureView scene_col) {
            const int32_t env0 = f->env.env_texture;
            const int32_t env1 = f->env.env_cubemap;
            const int32_t env2 = f->env.env_irradiance_texture;
            /* 只缓存“白底”主 pass 的 bind group；refraction 的 scene-color 绑定随 pass 变化，
             * 保持每次新建（调用方负责 release）。 */
            const bool cacheable = (scene_col == nullptr || scene_col == dv->whiteTexView);
            if (cacheable && dv->camBg && dv->camBgScene == scene_col && dv->camBgEnv0 == env0 &&
                dv->camBgEnv1 == env1 && dv->camBgEnv2 == env2 && dv->camBgShadow == shadow_ready)
                return dv->camBg;
            if (cacheable && dv->camBg) { wgpuBindGroupRelease(dv->camBg); dv->camBg = nullptr; }
            WGPUBindGroupEntry cbe[9] = {};
            cbe[0].binding = 0; cbe[0].buffer = cbuf; cbe[0].size = sizeof cam;
            /* 主 pass 采样阴影图；阴影未启用时绑 1×1 dummy depth（z=0 → shader 不采样）。
             * binding2 必须是 Comparison sampler（BGL 如此声明），绝不拿 filtering sampler 兜底（R19）。 */
            cbe[1].binding = 1; cbe[1].textureView = shadow_ready ? dv->shadowView : dv->dummyDepthView;
            cbe[2].binding = 2; cbe[2].sampler = dv->shadowSampler;
            auto tex_entry = [&](uint32_t binding, int32_t id, bool want_sampler) {
                WGPUBindGroupEntry& e = cbe[binding];
                e.binding = binding;
                const bool valid = id >= 0 && (size_t)id < dv->textures.size() && dv->textures[(size_t)id];
                if (want_sampler)
                    e.sampler = (valid && dv->textures[(size_t)id]->sampler)
                                    ? dv->textures[(size_t)id]->sampler : dv->sampler;
                else
                    e.textureView = (valid && dv->textures[(size_t)id]->view)
                                        ? dv->textures[(size_t)id]->view : dv->whiteTexView;
            };
            tex_entry(3, f->env.env_texture, /*want_sampler=*/false);
            /* env sampler：equirect 优先，其次 cube 的 clamp sampler（两者都无 → dv->sampler） */
            tex_entry(4, f->env.env_texture >= 0 ? f->env.env_texture : f->env.env_cubemap, /*want_sampler=*/true);
            tex_entry(5, f->env.env_irradiance_texture, /*want_sampler=*/false);
            auto cube_entry = [&](uint32_t binding, int32_t id) {
                WGPUBindGroupEntry& e = cbe[binding];
                e.binding = binding;
                const bool valid = id >= 0 && (size_t)id < dv->textures.size() && dv->textures[(size_t)id];
                e.textureView = (valid && dv->textures[(size_t)id]->view)
                                    ? dv->textures[(size_t)id]->view : dv->dummyCubeView;
            };
            cube_entry(7, f->env.env_cubemap);
            cube_entry(8, f->env.env_cubemap_irradiance);
            cbe[6].binding = 6;
            cbe[6].textureView = (scene_col != nullptr) ? scene_col : dv->whiteTexView;
            WGPUBindGroupDescriptor cbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            cbgd.layout = dv->p3dCamBgl; cbgd.entryCount = 9; cbgd.entries = cbe;
            WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &cbgd);
            if (!cacheable) return bg;
            dv->camBg = bg;
            dv->camBgScene = scene_col;
            dv->camBgEnv0 = env0; dv->camBgEnv1 = env1; dv->camBgEnv2 = env2;
            dv->camBgShadow = shadow_ready;
            return bg;
        };
        WGPUBindGroup camBg = make_cam_bg(dv->whiteTexView);
        /* 阴影深度 pass（仅首视图）：用同一个相机块（light_vp 在 float 160 起）；group0 绑 dummy depth
         * 避免与本 pass 写入的 shadowView 同纹理读写。 */
        if (shadow_ready && vi == 0) {
            if (!dv->shadowCamBg) {
                WGPUBindGroupEntry sbe[9] = {};
                sbe[0].binding = 0; sbe[0].buffer = cbuf; sbe[0].size = sizeof cam;
                sbe[1].binding = 1; sbe[1].textureView = dv->dummyDepthView;
                sbe[2].binding = 2; sbe[2].sampler = dv->shadowSampler;
                sbe[3].binding = 3; sbe[3].textureView = dv->whiteTexView;
                sbe[4].binding = 4; sbe[4].sampler = dv->sampler;
                sbe[5].binding = 5; sbe[5].textureView = dv->whiteTexView;
                sbe[6].binding = 6; sbe[6].textureView = dv->whiteTexView;
                sbe[7].binding = 7; sbe[7].textureView = dv->dummyCubeView;
                sbe[8].binding = 8; sbe[8].textureView = dv->dummyCubeView;
                WGPUBindGroupDescriptor sbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                sbgd.layout = dv->p3dCamBgl; sbgd.entryCount = 9; sbgd.entries = sbe;
                dv->shadowCamBg = wgpuDeviceCreateBindGroup(dv->device, &sbgd);
            }
            WGPUBindGroup sbg = dv->shadowCamBg;
            WGPUCommandEncoder senc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
            WGPURenderPassDepthStencilAttachment sda = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            sda.view = dv->shadowView;
            sda.depthLoadOp = WGPULoadOp_Clear;
            sda.depthStoreOp = WGPUStoreOp_Store;
            sda.depthClearValue = 1.0F;
            WGPURenderPassDescriptor srpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            srpd.depthStencilAttachment = &sda;
            WGPURenderPassEncoder spass = wgpuCommandEncoderBeginRenderPass(senc, &srpd);
            /* pipeline 按 draw 的顶点布局选择（stride 烘焙在管线里），所以不在这里统一 SetPipeline。 */
            wgpuRenderPassEncoderSetBindGroup(spass, 0, sbg, 0, nullptr);
            for (uint32_t di = 0; di < f->draw_count; ++di) {
                const mq_renderer_draw3d& d = f->draws[di];
                const uint32_t draw_mask = (d.flags & 0x40000000) ? (uint32_t)d.layer : 0xFFFFFFFFu;
                if ((draw_mask & (uint32_t)v.layer_mask) == 0) continue;
                const mq_renderer_pbr_material* smat =
                    (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                        ? &f->materials[d.material] : nullptr;
                if (smat && smat->shading_model == 9) continue;   /* ShadowMaterial 只接收阴影，不投射 */
                /* alpha_mode==2（BLEND）不投影：透明玻璃/薄片投实心影在多数资产上明显错误；
                 * MASK(1) 仍然投影——阴影 fragment 用 albedo alpha 做镂空。 */
                if (smat && smat->alpha_mode == 2) continue;
                if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size()) continue;
                MeshGpu* m = dv->meshes[(size_t)d.mesh];
                if (!m || !m->vbo || !m->ibo || m->index_count == 0) continue;
                const int lay = (m->vertex_layout >= 0 && m->vertex_layout <= 3) ? m->vertex_layout : 0;
                WGPURenderPipeline spipe = dv->shadowPipeline[lay];
                if (!spipe) continue;                    /* 该布局阴影管线不可用（entry 缺失/创建失败） */
                wgpuRenderPassEncoderSetPipeline(spass, spipe);
                float du[kMatUniformFloats] = {};
                /* 传真实材质：阴影 fragment（fs_shadow_alpha）要用 dr.alpha（cutoff/mode）、
                 * dr.base_color.a、dr.model_params.w(opacity) 与 albedo 贴图做 MASK alpha test（R3）。
                 * morph 权重同样传给阴影顶点入口 → 影子随形变（plans/28 §3.9 ④）。 */
                const float* mw = nullptr;
                uint32_t mc = 0, mv = 0;
                bool mn = false;
                (void)frame_morph(f, di, m, &mw, &mc, &mv, &mn);
                pack_draw_uniform(du, d.model, smat, mw, mc, mv, mn);
                /* 蒙皮 draw（布局 2/3）在阴影 pass 也要绑调色板；非蒙皮绑 dummy（skin=-1 → 不建 buffer）。 */
                const mq_renderer_skin* sk = (lay >= 2) ? frame_skin(f, d.skin) : nullptr;
                Device::DrawSlot& slot = ensure_draw_slot(dv, dv->shadowDrawSlots, di, smat, du, sizeof du, sk,
                                                          m->morph);
                if (slot.bg) {
                    wgpuRenderPassEncoderSetBindGroup(spass, 1, slot.bg, 0, nullptr);
                    wgpuRenderPassEncoderSetVertexBuffer(spass, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
                    wgpuRenderPassEncoderSetIndexBuffer(spass, m->ibo, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                    wgpuRenderPassEncoderDrawIndexed(spass, m->index_count, 1, 0, 0, 0);
                }
            }
            wgpuRenderPassEncoderEnd(spass);
            wgpuRenderPassEncoderRelease(spass);
            WGPUCommandBuffer scb = wgpuCommandEncoderFinish(senc, nullptr);
            wgpuQueueSubmit(dv->queue, 1, &scb);
            wgpuCommandBufferRelease(scb);
            wgpuCommandEncoderRelease(senc);
        }

        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca.view = (msaa > 1) ? dv->msaaView : view;
        ca.resolveTarget = (msaa > 1) ? view : nullptr;
        ca.loadOp = (msaa > 1) ? WGPULoadOp_Clear : WGPULoadOp_Load;
        ca.storeOp = WGPUStoreOp_Store;
        ca.clearValue = WGPUColor{ 0.0, 0.0, 0.0, 1.0 };
        WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        da.view = (msaa > 1) ? dv->msaaDepthView : dv->depthView;
        da.depthLoadOp = v.clear_mode == 3 ? WGPULoadOp_Load : WGPULoadOp_Clear;
        da.depthStoreOp = WGPUStoreOp_Store;
        da.depthClearValue = 1.0F;
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = 1; rpd.colorAttachments = &ca;
        rpd.depthStencilAttachment = &da;
        /* 一条 draw：材质 uniform/bind group + 按需管线。
         * allow_two_pass = 旧的"玻璃背面→正面"两遍（仅无折射回退路径用；有折射时 transmission 单遍绘制，
         * 由 shader 采样 scene color 得到透过内容）。 */
        auto draw_one = [&](WGPURenderPassEncoder p, const mq_renderer_draw3d* dpp, bool allow_two_pass) {
            const mq_renderer_draw3d& d = *dpp;
            if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size()) return;
            MeshGpu* m = dv->meshes[(size_t)d.mesh];
            if (!m || !m->vbo || !m->ibo || m->index_count == 0) return;
            const bool use_wire = render_mode == 2;
            if (use_wire && (!m->wire_ibo || m->wire_index_count == 0)) return;
            const mq_renderer_pbr_material* mat =
                (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                    ? &f->materials[d.material] : nullptr;
            float du[kMatUniformFloats] = {};
            const float* mw = nullptr;
            uint32_t mc = 0, mv = 0;
            bool mn = false;
            (void)frame_morph(f, (size_t)(dpp - f->draws), m, &mw, &mc, &mv, &mn);
            pack_draw_uniform(du, d.model, mat, mw, mc, mv, mn);
            if (render_mode == 1 || render_mode == 2)
                du[19] = 1.0F;                 /* solid/wireframe 统一按不透明基色显示；textured 保留贴图 alpha */
            /* 顶点布局由网格决定（0=48B / 1=56B / 2=72B 蒙皮 / 3=80B 蒙皮+布局1），stride 烘焙在管线里。 */
            const int layout = (m->vertex_layout >= 0 && m->vertex_layout <= 3) ? m->vertex_layout : 0;
            /* 蒙皮 draw（布局 2/3）用逐 draw 槽位的调色板 buffer；非蒙皮绑设备级 dummy。 */
            const mq_renderer_skin* sk = (layout >= 2) ? frame_skin(f, d.skin) : nullptr;
            const size_t di = (size_t)(dpp - f->draws);
            Device::DrawSlot& slot = ensure_draw_slot(dv, dv->mainDrawSlots, di, mat, du, sizeof du, sk, m->morph);
            WGPUBindGroup drawBg = slot.bg;
            if (!drawBg) return;
            const bool keep_material_alpha = render_mode == 0 || render_mode == 3;
            const bool is_blend = keep_material_alpha && mat && mat->alpha_mode == 2;
            const int model = render_mode == 1 ? 10
                            : render_mode == 2 ? 11
                            : render_mode == 3 ? 2
                            : (mat ? mat->shading_model : 0);
            const int side = render_mode != 0 ? 2 : (mat ? mat->side : 2);
            /* 负行列式（镜像缩放）：NDC 绕序翻转，管线用 frontFace=CW 补偿（R9）。 */
            const bool mirrored = mat3_det(d.model) < 0.0F;
            WGPURenderPipeline pipe =
                get_material_pipeline(dv, model, is_blend, side, mirrored, layout, msaa > 1, use_wire);
            /* 玻璃/transmission 近似（无折射回退）：同一网格画两遍（先背面 cull front，再正面 cull back），
             * 让单层玻璃也看到背面层，混合后更接近"有厚度的透明体"。 */
            if (render_mode == 0 && allow_two_pass && is_blend && mat && (mat->flags2 & 0x100000)) {
                WGPURenderPipeline back_pipe =
                    get_material_pipeline(dv, model, is_blend, 1, mirrored, layout, msaa > 1);
                if (back_pipe) {
                    wgpuRenderPassEncoderSetPipeline(p, back_pipe);
                    wgpuRenderPassEncoderSetBindGroup(p, 1, drawBg, 0, nullptr);
                    wgpuRenderPassEncoderSetVertexBuffer(p, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
                    wgpuRenderPassEncoderSetIndexBuffer(p, m->ibo, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                    wgpuRenderPassEncoderDrawIndexed(p, m->index_count, 1, 0, 0, 0);
                }
                WGPURenderPipeline front_pipe =
                    get_material_pipeline(dv, model, is_blend, 0, mirrored, layout, msaa > 1);
                if (front_pipe) pipe = front_pipe;
            }
            if (!pipe) return;
            wgpuRenderPassEncoderSetPipeline(p, pipe);
            wgpuRenderPassEncoderSetBindGroup(p, 1, drawBg, 0, nullptr);
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetIndexBuffer(p, use_wire ? m->wire_ibo : m->ibo,
                                                WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDrawIndexed(p, use_wire ? m->wire_index_count : m->index_count, 1, 0, 0, 0);
        };
        auto draw_view_clear = [&](WGPURenderPassEncoder p) {
            if (v.clear_mode > 1) return;
            WGPURenderPipeline pipe = view_clear_pipeline(dv, target_format, true, msaa > 1);
            if (!pipe) return;
            WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
            bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            bd.size = 16;
            if (!dv->viewClearBuf) dv->viewClearBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
            WGPUBuffer ub = dv->viewClearBuf;
            if (ub) wgpuQueueWriteBuffer(dv->queue, ub, 0, v.clear_color, 16);
            if (!dv->viewClearBg) {
                WGPUBindGroupEntry be = WGPU_BIND_GROUP_ENTRY_INIT;
                be.binding = 0; be.buffer = ub; be.size = 16;
                WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bgd.layout = dv->viewClearBgl; bgd.entryCount = 1; bgd.entries = &be;
                dv->viewClearBg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
            }
            if (dv->viewClearBg) {
                wgpuRenderPassEncoderSetPipeline(p, pipe);
                wgpuRenderPassEncoderSetBindGroup(p, 0, dv->viewClearBg, 0, nullptr);
                wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            }
        };
        /* envmap 天空背景：在 opaque 之前画全屏三角形（不写深度；opaque 会覆盖它）。 */
        auto draw_sky = [&](WGPURenderPassEncoder p) {
            const int sky_fi = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
            if (v.clear_mode == 0 && dv->skyPipeline[sky_fi][msaa > 1 ? 1 : 0] &&
                ((f->env.sky_mode == 3 && f->env.env_texture >= 0) ||
                 (f->env.sky_mode == 2 && f->env.env_cubemap >= 0))) {
                wgpuRenderPassEncoderSetPipeline(p, dv->skyPipeline[sky_fi][msaa > 1 ? 1 : 0]);
                wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            }
        };
        /* 粒子批（plans/28 §4.5）：3D pass 的 blend 列表之后（同一 render pass，深度沿用）。
         * 透明粒子永远叠在透明物体之上、被不透明物体正确遮挡；与透明物体的前后关系固定为
         * "粒子后画"（已知限制，写进 docs/13）。 */
        auto draw_particles = [&](WGPURenderPassEncoder p) {
            if (!particles_ready || vi >= dv->partViewBufs.size()) return;
            Device::PartGlobals& pg = dv->partViewBufs[vi];
            if (!pg.buf || !pg.bg || !dv->partInstBuf) return;
            /* 176B：vp（64B）+ view（64B）+ eye（16B）+ atmos0（16B）+ atmos1（16B）。
             * 每视图一份 buffer（见上）。粒子只做雾 + sRGB（与 Basic unlit 同口径）。 */
            float globals[44] = {};
            std::memcpy(globals, vp, sizeof vp);
            std::memcpy(globals + 16, v.view, sizeof v.view);
            globals[32] = v.eye[0]; globals[33] = v.eye[1]; globals[34] = v.eye[2];
            globals[36] = (float)f->atmosphere.fog_mode;
            globals[37] = f->atmosphere.fog_near;
            globals[38] = f->atmosphere.fog_far;
            globals[39] = f->atmosphere.fog_density;
            globals[40] = f->atmosphere.fog_color[0];
            globals[41] = f->atmosphere.fog_color[1];
            globals[42] = f->atmosphere.fog_color[2];
            globals[43] = (float)f->atmosphere.tone_mapping;
            wgpuQueueWriteBuffer(dv->queue, pg.buf, 0, globals, sizeof globals);
            const int fi2 = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
            const int mi2 = msaa > 1 ? 1 : 0;
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, dv->partInstBuf, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetBindGroup(p, 0, pg.bg, 0, nullptr);
            /* 合并相邻且状态相同（texture/blend/facing/layer）且实例区间连续的 systems 为一次 draw；
             * 提取期按实体序生成系统，同材质批次通常相邻（plans/28 §4.5 draw 预算）。 */
            auto system_valid = [&](const mq_renderer_particle_system& s) {
                return s.count > 0 && s.first < f->particle_count &&
                       (uint64_t)s.first + s.count <= f->particle_count &&
                       ((uint32_t)s.layer & (uint32_t)v.layer_mask) != 0;
            };
            uint32_t si = 0;
            while (si < f->particle_system_count) {
                const mq_renderer_particle_system& ps = f->particle_systems[si];
                if (!system_valid(ps)) { ++si; continue; }
                const int blend = (ps.blend == 1) ? 1 : 0;     /* multiply 暂按 alpha */
                const int facing = (ps.facing == 1) ? 1 : 0;
                WGPURenderPipeline pipe = dv->partPipeline[fi2][mi2][blend][facing];
                WGPUBindGroup tbg = pipe ? part_texture_bg(dv, ps.texture) : nullptr;
                if (!pipe || !tbg) { ++si; continue; }
                uint32_t first = ps.first;
                uint32_t count = ps.count;
                uint32_t sj = si + 1;
                while (sj < f->particle_system_count) {
                    const mq_renderer_particle_system& nx = f->particle_systems[sj];
                    if (nx.texture != ps.texture || nx.blend != ps.blend ||
                        nx.facing != ps.facing || nx.layer != ps.layer ||
                        nx.count == 0 || nx.first != first + count)
                        break;
                    if (!system_valid(nx)) break;
                    count += nx.count;
                    ++sj;
                }
                wgpuRenderPassEncoderSetPipeline(p, pipe);
                wgpuRenderPassEncoderSetBindGroup(p, 1, tbg, 0, nullptr);
                wgpuRenderPassEncoderDraw(p, 4, count, 0, first);
                si = sj;
            }
        };
        if (!refraction) {
            /* 旧路径：单 pass，opaque → blend（不透明先画；透明按"相机→物体"远→近，不写深度、混合管线）。 */
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            apply_viewport(pass);
            draw_view_clear(pass);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, camBg, 0, nullptr);
            draw_sky(pass);
            for (const mq_renderer_draw3d* dpp : opaque_list) draw_one(pass, dpp, /*allow_two_pass=*/true);
            for (const mq_renderer_draw3d* dpp : blend_list) draw_one(pass, dpp, /*allow_two_pass=*/true);
            draw_particles(pass);
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
        } else {
            /* pass A：不透明（clear）→ 拷成 scene color → pass B（load）画 blend/transmission。 */
            WGPURenderPassEncoder passA = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            apply_viewport(passA);
            draw_view_clear(passA);
            wgpuRenderPassEncoderSetBindGroup(passA, 0, camBg, 0, nullptr);
            draw_sky(passA);
            for (const mq_renderer_draw3d* dpp : opaque_list) draw_one(passA, dpp, /*allow_two_pass=*/true);
            wgpuRenderPassEncoderEnd(passA);
            wgpuRenderPassEncoderRelease(passA);
            WGPUTexelCopyTextureInfo csrc = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            csrc.texture = target; csrc.mipLevel = 0;
            csrc.origin = WGPUOrigin3D{ 0, 0, 0 };
            csrc.aspect = WGPUTextureAspect_All;
            WGPUTexelCopyTextureInfo cdst = csrc;
            cdst.texture = scene_tex;
            WGPUExtent3D csz{ (uint32_t)f->width, (uint32_t)f->height, 1 };
            wgpuCommandEncoderCopyTextureToTexture(enc, &csrc, &cdst, &csz);
            ca.loadOp = WGPULoadOp_Load;
            da.depthLoadOp = WGPULoadOp_Load;
            WGPUBindGroup camBgB = make_cam_bg(scene_view);
            WGPURenderPassEncoder passB = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            apply_viewport(passB);
            wgpuRenderPassEncoderSetBindGroup(passB, 0, camBgB, 0, nullptr);
            for (const mq_renderer_draw3d* dpp : blend_list) draw_one(passB, dpp, /*allow_two_pass=*/false);
            draw_particles(passB);
            wgpuRenderPassEncoderEnd(passB);
            wgpuRenderPassEncoderRelease(passB);
            if (camBgB) wgpuBindGroupRelease(camBgB);
        }

        if (scene_view) wgpuTextureViewRelease(scene_view);
        if (scene_tex) wgpuTextureRelease(scene_tex);
    }
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    wgpuTextureViewRelease(view);
    return 0;
}

/* 引擎 UI 图层（runtime 的 scn.Button / scn.Label / ui.TextLabel 都写 layer=1；
 * 世界层=0，ImGui=100 —— 见 ui/mq_imgui.h 的 MQ_IMGUI_LAYER）。 */
constexpr int32_t kUiLayer = 1;

/* UI 分组开关：`MAQUE_UI_BATCH=0|off` 关闭（退回画家序 = 旧行为，用于 A/B 像素对照）。 */
static bool ui_batch_grouping_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("MAQUE_UI_BATCH");
        if (!v || !*v) return true;
        return !(v[0] == '0' || v[0] == 'o' || v[0] == 'O');
    }();
    return on;
}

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
    const char* env = std::getenv("MAQUE_TRACE_BATCH");
    if (!env || !*env || *env == '0') return;
    const UiBatchStats& st = b.stats();
    std::print("[ui_batch] items={} meshes={} draws={} merges={} segments={} layers={} "
               "atlas={} atlas_items={}\n",
               st.items, st.meshes, st.draws, st.merges, st.segments, st.layers,
               (uint32_t)dv->uiAtlasEntries.size(), atlas_items);
    if (*env != '2') return;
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

static int32_t render_impl(void* self, int32_t TW, int32_t TH,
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

    /* 稳定排序：layer → z → 原始下标（禁地址/哈希序，docs/10 D4、docs/13 §分层）。 */
    std::vector<uint32_t> order(count);
    for (uint32_t i = 0; i < count; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        const mq_renderer_item& ia = items[a];
        const mq_renderer_item& ib = items[b];
        if (ia.layer != ib.layer) return ia.layer < ib.layer;
        if (ia.z != ib.z) return ia.z < ib.z;
        return a < b;
    });
    std::vector<uint32_t> morder(mesh_count);
    for (uint32_t i = 0; i < mesh_count; ++i) morder[i] = i;
    std::stable_sort(morder.begin(), morder.end(), [&](uint32_t a, uint32_t b) {
        const mq_renderer_mesh& ia = meshes[a];
        const mq_renderer_mesh& ib = meshes[b];
        if (ia.layer != ib.layer) return ia.layer < ib.layer;
        if (ia.z != ib.z) return ia.z < ib.z;
        return a < b;
    });

    /* ---- 2D 图元 → 64B 实例，交给 UiBatcher 合批（ui_batch.h）----
     * 旧实现只合并"相邻 + 同贴图 + 同采样"的图元；UI（layer=1）是"控件矩形(solid) + 字形(图集)"
     * 交替出现 → 状态一切换就断批，一个 HUD 有多少控件就有多少次 drawcall。UiBatcher 在
     * **不改变像素结果**的前提下把 UI 层按状态分组（顺序安全规则见 ui_batch.h 顶部）。 */
    const float bleed = ui_batch_bleed(views, nviews);
    std::vector<GpuInst> item_insts(count);
    std::vector<BatchKey> item_keys(count);
    float bb_x0 = 0.0F, bb_y0 = 0.0F, bb_x1 = 0.0F, bb_y1 = 0.0F;
    bool bb_any = false;
    uint32_t atlas_items = 0;                 /* 诊断：被并进 UI 图集的图元数 */
    /* 网格图元（spine / ImGui / 任意 mesh）的页纹理**不参与自动合图**（明确约定）：
     * mesh 命令直接绑源纹理；即便某个 2D 图元引用了同一张贴图也不打包，
     * 避免把骨骼/UI 面板的整页大图吸进 2D 图集、挤掉真正的小图。 */
    std::vector<int32_t> mesh_tex;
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
        if (has_tex && dv->uiAtlas.enabled() && !mesh_uses_tex(s.texture)) {
            const Texture* src_tex = dv->textures[(size_t)s.texture];
            if (src_tex->ui_atlas_src && !src_tex->cube && !src_tex->render_target) {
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
    flush_ui_atlas_copies(dv);                /* 新打包的拷贝先于渲染提交（usage 不冲突） */
    UiBatcher batcher;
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
                batcher.begin_layer(s.layer, ui_batch_grouping_enabled());
                cur_layer = s.layer;
                have_layer = true;
            }
            batcher.add_item(item_insts[order[ii]], item_keys[order[ii]]);
            ++ii;
        } else {
            const mq_renderer_mesh& m = meshes[morder[mi]];
            if (!have_layer || m.layer != cur_layer) {
                batcher.begin_layer(m.layer, ui_batch_grouping_enabled());
                cur_layer = m.layer;
                have_layer = true;
            }
            batcher.add_mesh(morder[mi], m.texture);
            ++mi;
        }
    }
    batcher.end();
    const std::vector<GpuInst>& insts = batcher.instances();
    const std::vector<BatchDraw>& cmds = batcher.draws();
    dv->last2dBatches = (uint32_t)cmds.size();   /* 统计口径 = 真实 drawcall（不是图元数） */
    trace_ui_batch(batcher, dv, atlas_items);

    /* ---- 网格几何：所有网格的顶点**交错**打进一个顶点缓冲 + 一个索引缓冲，
     *      每个批次用 (vbase, ibase, base_vertex) 定位 —— 避免逐批创建 GPU 缓冲。 ---- */
    std::vector<MeshVertex> mverts;
    std::vector<uint32_t> midx;
    std::vector<uint32_t> vbase(mesh_count, 0), ibase(mesh_count, 0);
    std::vector<uint8_t> mvalid(mesh_count, 0);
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
                if (blend >= 2) {
                    /* multiply / screen 需要 dst-color 类 blend factor，本 wgpu-native 构建的
                     * WGPUBlendFactor 里没有（只有 zero/one/src/dst/*alpha）→ 回退 normal 并提示一次。
                     * 不静默假装支持（docs/27 已知限制同样记录这一点）。 */
                    static bool warned_mul = false, warned_screen = false;
                    bool& warned = (blend == 2) ? warned_mul : warned_screen;
                    if (!warned) {
                        warned = true;
                        std::print(stderr, "gfx: 网格混合模式 {}（multiply/screen）无对应 blend factor → 回退 normal\n",
                                   (int)m.blend);
                    }
                    blend = 0;
                }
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
    return rc;
}

/* 兼容入口：只有图元（render_views 语义不变）。 */
static int32_t r_render_views(void* self, int32_t TW, int32_t TH,
                              const mq_renderer_view* views, uint32_t nviews,
                              const mq_renderer_item* items, uint32_t count,
                              const float* bg, uint8_t* out, uint32_t out_size) {
    return render_impl(self, TW, TH, views, nviews, items, count, nullptr, 0, nullptr, 0, bg, out, out_size);
}

/* 图元 + 网格一次成帧（骨骼动画等任意三角网格走这里）。 */
static int32_t r_render_mesh_views(void* self, int32_t TW, int32_t TH,
                                   const mq_renderer_view* views, uint32_t nviews,
                                   const mq_renderer_item* items, uint32_t count,
                                   const mq_renderer_mesh* meshes, uint32_t mesh_count,
                                   const float* bg, uint8_t* out, uint32_t out_size) {
    return render_impl(self, TW, TH, views, nviews, items, count, meshes, mesh_count, nullptr, 0, bg, out, out_size);
}

/* v4：图元 + 网格 + 程序化 alpha mask。 */
static int32_t r_render_ui_views(void* self, int32_t TW, int32_t TH,
                                 const mq_renderer_view* views, uint32_t nviews,
                                 const mq_renderer_item* items, uint32_t count,
                                 const mq_renderer_mesh* meshes, uint32_t mesh_count,
                                 const mq_renderer_mask* masks, uint32_t mask_count,
                                 const float* bg, uint8_t* out, uint32_t out_size) {
    return render_impl(self, TW, TH, views, nviews, items, count, meshes, mesh_count,
                       masks, mask_count, bg, out, out_size);
}

} // extern "C"

/* 上次 2D 提交的真实批次总数（合批/图集后与图元数解耦；runtime 的 draw 统计用）。 */
static uint32_t r_last_2d_batches(void* self) {
    auto* dv = (Device*)self;
    return dv ? dv->last2dBatches : 0;
}

static const mq_renderer_v4 g_api = {
    { (uint32_t)sizeof(mq_renderer_v4), MQ_RENDERER_API_VERSION },
    r_create, r_destroy, r_destroy_texture, r_create_texture, r_has_texture, r_render_views, r_render_mesh_views, r_render_ui_views,
    /* ---- 3D / 直接呈现（追加；plans/18-pbr-3d.md）---- */
    r_attach_window, r_resize_surface, r_caps, r_create_texture2, r_create_mesh, r_destroy_mesh,
    r_render_frame3d, r_present,
    /* ---- 场景资源全屏 shader pass（追加；docs/13）---- */
    r_create_shader_pass, r_destroy_shader_pass,
    /* ---- CPU morph 顶点更新（追加；plans/22 §5.4）---- */
    r_update_mesh,
    /* ---- GPU 资源占用估算（追加）---- */
    r_resource_bytes,
    /* ---- RenderTexture（追加）---- */
    r_create_render_texture, r_configure_render_texture, r_render_to_texture, r_read_texture,
    /* ---- GPU 资源按类拆分（追加；docs/29）---- */
    r_resource_bytes2,
    /* ---- 场景资源多通道 shader 图（追加）---- */
    r_create_shader_graph_pass, r_destroy_shader_graph_pass, r_create_shader_graph_target,
    /* ---- 2D drawcall 统计（追加；合批/图集后图元数 ≠ drawcall）---- */
    r_last_2d_batches
};

extern "C" MQ_MODULE_EXPORT void* mq_module_query(const char* name, uint32_t min_version) {
    if (min_version > MQ_RENDERER_API_VERSION) return nullptr;
    if (name && std::strcmp(name, MQ_RENDERER_API_NAME) == 0) return (void*)&g_api;
    return nullptr;
}
