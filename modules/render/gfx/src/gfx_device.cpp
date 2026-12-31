/* maque::gfx 设备生命周期、WGPU 后端探测、Surface/Swapchain 直呈、回读与 GfxConfig */
#include "gfx_internal.h"

#if defined(__EMSCRIPTEN__)
extern "C" WGPUDevice emscripten_webgpu_get_device(void);
EM_JS(int, maque_has_preinitialized_webgpu_device, (), {
    return (typeof Module !== 'undefined' && !!Module['preinitializedWebGPUDevice']) ? 1 : 0;
});
#endif

namespace maque::gfx {

GfxInitTrace g_init_trace;

void GfxInitTrace::begin(bool enabled) {
    on = enabled;
    if (!on) return;
    t0 = last = std::chrono::steady_clock::now();
    std::print("[startup][gfx] {:>7.1f} ms  create_device begin\n", 0.0);
}

void GfxInitTrace::mark(const char* name) {
    if (!on) return;
    const auto now = std::chrono::steady_clock::now();
    const double total = std::chrono::duration<double, std::milli>(now - t0).count();
    const double step = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    std::print("[startup][gfx] {:>7.1f} ms (+{:>6.1f})  {}\n", total, step, name);
}

GfxConfig GfxConfig::from_env() {
    GfxConfig c;
    auto nz = [](const char* n) {
        const char* v = std::getenv(n);
        return v && *v && std::strcmp(v, "0") != 0;
    };
    auto default_on = [](const char* n) {
        const char* v = std::getenv(n);
        if (!v || !*v) return true;
        return !(v[0] == '0' || v[0] == 'o' || v[0] == 'O');
    };
    c.trace_startup = nz("MAQUE_TRACE_STARTUP");
    c.trace_gpu_alloc = nz("MAQUE_TRACE_GPU_ALLOC");
    if (const char* e = std::getenv("MAQUE_WGPU_BACKEND"); e && *e) c.wgpu_backend = e;
    if (const char* e = std::getenv("MAQUE_PRESENT_MODE"); e && *e) {
        if (std::strcmp(e, "fifo") == 0 || std::strcmp(e, "mailbox") == 0 ||
            std::strcmp(e, "immediate") == 0 || std::strcmp(e, "auto") == 0)
            c.present_mode = e;
    }
    if (const char* e = std::getenv("MAQUE_VSYNC"); e && *e) {
        c.present_mode = (e[0] == '0' || e[0] == 'o' || e[0] == 'O') ? "immediate" : "fifo";
    }
    if (const char* info = std::getenv("MAQUE_RENDER3D_INFO"); info && *info) {
        c.render3d_info = std::strcmp(info, "0") != 0;
        c.render3d_info_one = (info[0] == '1');
    }
    if (const char* v = std::getenv("MAQUE_UI_ATLAS"); v && *v &&
        (std::strcmp(v, "0") == 0 || std::strcmp(v, "off") == 0))
        c.ui_atlas = false;
    if (const char* v = std::getenv("MAQUE_UI_ATLAS_SIZE"); v && *v) {
        const int s = std::atoi(v);
        if (s > 0) c.ui_atlas_size = s;
    }
    c.ui_batch = default_on("MAQUE_UI_BATCH");
    if (const char* v = std::getenv("MAQUE_TRACE_BATCH"); v && *v) {
        c.trace_batch = std::atoi(v);
        if (c.trace_batch == 0 && std::strcmp(v, "0") != 0) c.trace_batch = 1;
    }
    if (const char* v = std::getenv("MAQUE_CAPTURE_WGPU"); v && *v) c.capture_wgpu = v;
    if (const char* v = std::getenv("MAQUE_CAPTURE_FRAMES"); v && *v) {
        const int n = std::atoi(v);
        if (n > 0) c.capture_frames = n;
    }
    c.shadow = default_on("MAQUE_SHADOW");
    if (const char* e = std::getenv("MAQUE_SHADOW_RANGE"); e && *e) {
        const float r = (float)std::atof(e);
        if (r >= 0.0F) c.shadow_range = r;
    }
    if (const char* e = std::getenv("MAQUE_SHADOW_CASCADES"); e && *e) {
        const int n = std::atoi(e);
        if (n >= 1 && n <= 4) c.shadow_cascades = n;
    }
    if (const char* e = std::getenv("MAQUE_SHADOW_RES"); e && *e) {
        const int n = std::atoi(e);
        if (n >= 256 && n <= 2048) c.shadow_res = n;
    }
    c.csm_debug = nz("MAQUE_CSM_DEBUG");
    c.cull = default_on("MAQUE_CULL");
    c.cull_frustum = default_on("MAQUE_CULL_FRUSTUM");
    c.cull_distance = default_on("MAQUE_CULL_DISTANCE");
    c.cull_small = default_on("MAQUE_CULL_SMALL");
    c.cull_occlusion = default_on("MAQUE_CULL_OCCLUSION");
    c.cull_shadow = default_on("MAQUE_CULL_SHADOW");
    c.cull_hiz = default_on("MAQUE_CULL_HIZ");
    if (const char* e = std::getenv("MAQUE_SMALL_CULL_PX"); e && *e) {
        const float p = (float)std::atof(e);
        if (p >= 0.0F) c.small_cull_px = p;
    }
    c.cull_info = std::getenv("MAQUE_CULL_INFO") != nullptr;
    c.grass = default_on("MAQUE_GRASS");
    c.sky_early_z = default_on("MAQUE_SKY_EARLYZ");
    c.skip_3d_clear = default_on("MAQUE_SKIP_3D_CLEAR");
    c.refraction_cache = default_on("MAQUE_REFRACTION_CACHE");
    c.instancing_3d = default_on("MAQUE_3D_INSTANCING");
    return c;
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
struct DeviceWait {
    WGPUDevice device = nullptr;
    bool done = false;
};
static void req_device_cb(WGPURequestDeviceStatus s, WGPUDevice d, WGPUStringView, void* u1, void*) {
    auto* w = (DeviceWait*)u1;
    if (s == WGPURequestDeviceStatus_Success) w->device = d;
    w->done = true;
}
void map_cb(WGPUMapAsyncStatus s, WGPUStringView, void* u1, void*) { *(WGPUMapAsyncStatus*)u1 = s; }

WGPUShaderModule make_shader(WGPUDevice dev, const char* wgsl) {
    WGPUShaderSourceWGSL src = WGPU_SHADER_SOURCE_WGSL_INIT;
    src.code = SV(wgsl);
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &src.chain;
    /* 注意：该 wgpu-native 构建未实现 wgpuShaderModuleGetCompilationInfo（会 panic），
     * 故不主动取编译信息；着色器错误经 uncapturedErrorCallback 报告。 */
    return wgpuDeviceCreateShaderModule(dev, &smd);
}

/* 离屏 RGBA8 目标 → 像素缓冲（3D + 2D 合成后回读；--shot/CI 用）。 */
int32_t readback_rgba8(Device* dv, WGPUTexture tex, int32_t W, int32_t H,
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

/* group1 binding25 缺省实例占位：设备级 96B（1 个单位 InstanceData）。
 * 非合批 draw 绑它（dr.scatter.w == 0，shader 不读它，但 bind group 必须合法）。 */
static void create_dummy_inst_buffer(Device* dv) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    bd.size = sizeof(Device::InstanceData3D);
    dv->dummyInstBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
    if (!dv->dummyInstBuf) return;
    Device::InstanceData3D id{};
    id.model[0] = id.model[5] = id.model[10] = id.model[15] = 1.0F;
    id.base_color[0] = id.base_color[1] = id.base_color[2] = id.base_color[3] = 1.0F;
    id.emissive[3] = 1.0F;
    wgpuQueueWriteBuffer(dv->queue, dv->dummyInstBuf, 0, &id, sizeof id);
}

void destroy_device(Device* dv);   // 定义在下方；create_device 的失败路径复用它释放半初始化资源

#if !defined(__EMSCRIPTEN__)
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
/* 返回尝试顺序。`all` 用一个 Undefined 表示"不限制后端"（保持旧行为/可 A/B）。 */
static std::vector<WGPUBackendType> backend_candidates(const std::string& pref) {
    if (!pref.empty()) {
        if (pref == "vulkan") return { WGPUBackendType_Vulkan };
        if (pref == "d3d12") return { WGPUBackendType_D3D12 };
        if (pref == "gl" || pref == "opengl") return { WGPUBackendType_OpenGL };
        if (pref == "metal") return { WGPUBackendType_Metal };
        if (pref == "all") return { WGPUBackendType_Undefined };
        if (pref != "auto")
            std::print(stderr, "gfx: MAQUE_WGPU_BACKEND='{}' 未知（vulkan|d3d12|gl|metal|all|auto），按 auto 处理\n", pref);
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
#endif

Device* create_device(std::string* out_backend) {
    const GfxConfig cfg = GfxConfig::from_env();
    g_init_trace.begin(cfg.trace_startup);
#if defined(__EMSCRIPTEN__)
    if (!maque_has_preinitialized_webgpu_device()) {
        return nullptr;
    }
    WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    WGPUInstance instance = wgpuCreateInstance(&idesc);
    if (!instance) {
        std::print(stderr, "gfx: wgpuCreateInstance failed on Emscripten\n");
        return nullptr;
    }
    WGPUDevice device = emscripten_webgpu_get_device();
    if (!device) {
        wgpuInstanceRelease(instance);
        std::print(stderr, "gfx: emscripten_webgpu_get_device returned null\n");
        return nullptr;
    }
    Device* dv = new Device();
    dv->cfg = cfg;
    dv->instance = instance;
    dv->adapter = nullptr;
    dv->device = device;
    {
        WGPUAdapterInfo inf = WGPU_ADAPTER_INFO_INIT;
        if (wgpuDeviceGetAdapterInfo(dv->device, &inf) == WGPUStatus_Success && inf.device.data && inf.device.length > 0) {
            dv->backend = std::string(inf.device.data, inf.device.length);
        } else {
            dv->backend = "webgpu";
        }
        wgpuAdapterInfoFreeMembers(inf);
        if (out_backend) *out_backend = dv->backend;
    }
#else
    const std::vector<WGPUBackendType> candidates = backend_candidates(cfg.wgpu_backend);
    const bool auto_select = candidates.size() > 1;
    const bool info = cfg.render3d_info;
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
    dv->cfg = cfg;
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
    DeviceWait dwait{};
    WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dci.mode = WGPUCallbackMode_AllowProcessEvents; dci.callback = req_device_cb; dci.userdata1 = &dwait;
    wgpuAdapterRequestDevice(dv->adapter, &ddesc, dci);
    if (!poll(dv->instance, [&]{ return dwait.done; }) || !dwait.device) { destroy_device(dv); return nullptr; }
    dv->device = dwait.device;
    g_init_trace.mark("request device");
#endif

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
    create_dummy_inst_buffer(dv);
    g_init_trace.mark("builtin shaders + layouts");
    create_2d_pipelines(dv, WGPUTextureFormat_RGBA8Unorm);
    g_init_trace.mark("2d pipelines");
    g_init_trace.mark("create_device total");
    return dv;
}

void destroy_device(Device* dv) {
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
    if (dv->dummyInstBuf) wgpuBufferRelease(dv->dummyInstBuf);
    if (dv->instBuf3d) wgpuBufferRelease(dv->instBuf3d);
    if (dv->shadowInstBuf3d) wgpuBufferRelease(dv->shadowInstBuf3d);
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
                    if (dv->partPipeline[fi][mi][b][f]) {
                        wgpuRenderPipelineRelease(dv->partPipeline[fi][mi][b][f]);
                        dv->partPipeline[fi][mi][b][f] = nullptr;   /* 后面 release_material_pipelines 还会再扫一次，必须置空避免二次释放 */
                    }
    if (dv->partPl) wgpuPipelineLayoutRelease(dv->partPl);
    if (dv->partTexBgl) wgpuBindGroupLayoutRelease(dv->partTexBgl);
    if (dv->partGlobalsBgl) wgpuBindGroupLayoutRelease(dv->partGlobalsBgl);
    if (dv->partShader) wgpuShaderModuleRelease(dv->partShader);
    for (auto& s : dv->shadowDrawSlots) Device::releaseSlot(s);
    dv->shadowDrawSlots.clear();
    for (auto& s : dv->mainDrawSlots) Device::releaseSlot(s);
    dv->mainDrawSlots.clear();
    for (auto& vc : dv->camViews) Device::releaseViewCam(vc);
    dv->camViews.clear();
    if (dv->refractionView) wgpuTextureViewRelease(dv->refractionView);
    if (dv->refractionTex) wgpuTextureRelease(dv->refractionTex);
    dv->refractionView = nullptr;
    dv->refractionTex = nullptr;
    if (dv->shadowCamBg) wgpuBindGroupRelease(dv->shadowCamBg);
    for (int ci = 0; ci < 4; ++ci) {
        if (dv->shadowCascadeCamBg[ci]) wgpuBindGroupRelease(dv->shadowCascadeCamBg[ci]);
        if (dv->shadowCascadeCamBuf[ci]) wgpuBufferRelease(dv->shadowCascadeCamBuf[ci]);
    }
    release_hiz_grass_resources(dv);
    if (dv->viewClearBg) wgpuBindGroupRelease(dv->viewClearBg);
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
    if (dv->cfg.trace_gpu_alloc)
        std::print("gfx: gpu attachment creates depth={} msaa={} (cache={}/{} slots)\n",
                   dv->depthCreates, dv->msaaCreates, Device::kAttachmentCacheSlots,
                   Device::kAttachmentCacheSlots);
    release_material_pipelines(dv);
    for (int lay = 0; lay < 4; ++lay) {
        if (dv->shadowPipeline[lay]) wgpuRenderPipelineRelease(dv->shadowPipeline[lay]);
        if (dv->shadowOpaquePipeline[lay]) wgpuRenderPipelineRelease(dv->shadowOpaquePipeline[lay]);
    }
    if (dv->shadowSampler) wgpuSamplerRelease(dv->shadowSampler);
    if (dv->dummyDepthView) wgpuTextureViewRelease(dv->dummyDepthView);
    if (dv->dummyDepth) wgpuTextureRelease(dv->dummyDepth);
    for (int ci = 0; ci < 4; ++ci)
        if (dv->shadowLayerView[ci]) wgpuTextureViewRelease(dv->shadowLayerView[ci]);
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

WGPUBuffer make_ibuf(Device* dv, const std::vector<GpuInst>& v) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    bd.size = (uint64_t)(v.empty() ? 1 : v.size()) * sizeof(GpuInst);
    WGPUBuffer b = wgpuDeviceCreateBuffer(dv->device, &bd);
    if (!v.empty()) wgpuQueueWriteBuffer(dv->queue, b, 0, v.data(), v.size() * sizeof(GpuInst));
    return b;
}
void begin_pass(WGPUCommandEncoder enc, WGPUTextureView view, WGPULoadOp load, const float bg[4], WGPURenderPassEncoder* out) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view; ca.loadOp = load; ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = WGPUColor{ bg[0], bg[1], bg[2], bg[3] };
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1; rp.colorAttachments = &ca;
    *out = wgpuCommandEncoderBeginRenderPass(enc, &rp);
}

int32_t clear_texture(Device* dv, WGPUTexture texture, const float color[4]) {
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

void* r_create(const char** out_backend) {
    std::string b;
    Device* d = create_device(&b);
    if (d) ui_atlas_configure(d);
    if (out_backend) *out_backend = d ? d->backend.c_str() : nullptr;
    return d;
}
void r_destroy(void* self) { destroy_device((Device*)self); }

/* ---- M1 直接呈现：wgpu surface + swapchain（plans/18-pbr-3d.md §4.1）----
 * 窗口由 platform 提供原生句柄（Win32 HWND / X11 Window / Wayland wl_surface）；
 * swapchain 格式由 surface caps 决定（优先非 sRGB 的 RGBA8/BGRA8，保持既有 2D 输出观感），
 * 2D 管线按该格式重建；离屏/截图仍是 RGBA8（切换时 ensure_2d_pipelines 处理）。 */
void release_surface_frame(Device* dv) {
    if (!dv) return;
    if (dv->surfaceView) { wgpuTextureViewRelease(dv->surfaceView); dv->surfaceView = nullptr; }
    if (dv->surfaceTex) { wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr; }
}

static bool configure_surface(Device* dv, int32_t w, int32_t h) {
    if (!dv->surface || w <= 0 || h <= 0) return false;
    WGPUPresentMode want = WGPUPresentMode_Fifo;
    WGPUPresentMode fallback = WGPUPresentMode_Fifo;
    if (dv->cfg.present_mode == "auto" || dv->cfg.present_mode == "mailbox")
        want = WGPUPresentMode_Mailbox;
    else if (dv->cfg.present_mode == "immediate") want = WGPUPresentMode_Immediate;
    /* auto (default): tear-free non-blocking mailbox, fall back to Fifo.
     * The engine already paces fixed steps on the wall clock; keep Fifo only
     * as a compatibility fallback when mailbox is unavailable. */
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(dv->surface, dv->adapter, &caps) == WGPUStatus_Success) {
        auto has = [&](WGPUPresentMode m) {
            for (size_t i = 0; i < caps.presentModeCount; ++i)
                if (caps.presentModes[i] == m) return true;
            return false;
        };
        if (!has(want)) want = has(fallback) ? fallback : WGPUPresentMode_Fifo;
        wgpuSurfaceCapabilitiesFreeMembers(caps);
    } else {
        want = WGPUPresentMode_Fifo;
    }
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = dv->device;
    cfg.format = dv->surfaceFormat;
    cfg.usage = WGPUTextureUsage_RenderAttachment |
                (dv->surfaceCopySrc ? WGPUTextureUsage_CopySrc : WGPUTextureUsage_None);
    cfg.width = (uint32_t)w;
    cfg.height = (uint32_t)h;
    cfg.presentMode = want;
    cfg.alphaMode = dv->surfaceAlphaMode;
    wgpuSurfaceConfigure(dv->surface, &cfg);
    dv->surfaceWidth = w;
    dv->surfaceHeight = h;
    return true;
}

int32_t r_attach_window(void* self, const mq_renderer_window* win) {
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
#if defined(__EMSCRIPTEN__)
    if (win->kind == 5) {                       /* Emscripten HTML Canvas selector */
        const char* sel = win->handle ? static_cast<const char*>(win->handle) : "#canvas";
        WGPUEmscriptenSurfaceSourceCanvasHTMLSelector src =
            WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
        src.selector = SV(sel);
        desc.nextInChain = &src.chain;
        dv->surface = wgpuInstanceCreateSurface(dv->instance, &desc);
    } else {
        return -3;
    }
#else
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
#endif
    if (!dv->surface) return -4;

    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(dv->surface, dv->adapter, &caps) != WGPUStatus_Success || caps.formatCount == 0) {
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        wgpuSurfaceRelease(dv->surface);
        dv->surface = nullptr;
        return -5;
    }
#if defined(__EMSCRIPTEN__)
    /* emdawnwebgpu's wgpuSurfaceGetCapabilities leaves caps.usages at 0,
     * while HTML canvas WebGPU contexts always support RenderAttachment. */
    if (caps.usages == WGPUTextureUsage_None) {
        caps.usages = WGPUTextureUsage_RenderAttachment;
    }
#endif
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
    dv->surfaceCopySrc = (caps.usages & WGPUTextureUsage_CopySrc) != 0 &&
                         !dv->cfg.capture_wgpu.empty();   /* 只有抓帧 CI 才申请 CopySrc，减少 swapchain 配置风险 */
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

void capture_surface(Device* dv, int32_t w, int32_t h);

bool ensure_blit_target(Device* dv, int32_t w, int32_t h) {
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

int32_t acquire_surface(Device* dv) {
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

int32_t blit_to_surface(Device* dv, const mq_renderer_frame3d* f, WGPUTextureView source_view) {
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
    if (!dv->surfaceView) {
        wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr;
        return -5;
    }

    WGPUBindGroupEntry entries[2] = {};
    entries[0].binding = 0; entries[0].textureView = source_view;
    entries[1].binding = 1; entries[1].sampler = dv->blitSampler;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = dv->blitBgl; bgd.entryCount = 2; bgd.entries = entries;
    WGPUBindGroup bind = wgpuDeviceCreateBindGroup(dv->device, &bgd);
    if (!bind) {
        wgpuTextureViewRelease(dv->surfaceView); dv->surfaceView = nullptr;
        wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr;
        return -5;
    }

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
void capture_surface(Device* dv, int32_t w, int32_t h) {
    if (dv->cfg.capture_wgpu.empty() || !dv->surfaceTex) return;
    const char* prefix = dv->cfg.capture_wgpu.c_str();
    const int cap_max = dv->cfg.capture_frames;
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

int32_t r_resize_surface(void* self, int32_t w, int32_t h) {
    auto* dv = (Device*)self;
    if (!dv || !dv->surface) return -1;
    if (w <= 0 || h <= 0) return -2;
    if (w == dv->surfaceWidth && h == dv->surfaceHeight) return 0;
    release_surface_frame(dv);
    return configure_surface(dv, w, h) ? 0 : -3;
}

int32_t r_present(void* self) {
    auto* dv = (Device*)self;
    if (!dv) return -1;
    if (!dv->surface) return 0;               /* 离屏路径：空操作 */
    if (dv->surfaceView) { wgpuTextureViewRelease(dv->surfaceView); dv->surfaceView = nullptr; }
#if defined(__EMSCRIPTEN__)
    /* Browser WebGPU submits the canvas swapchain automatically at the end of rAF;
     * calling wgpuSurfacePresent in emdawnwebgpu aborts by design. */
    if (dv->surfaceTex) { wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr; }
    if (dv->instance) wgpuInstanceProcessEvents(dv->instance);
    return 0;
#else
    const WGPUStatus status = wgpuSurfacePresent(dv->surface);
    if (dv->surfaceTex) { wgpuTextureRelease(dv->surfaceTex); dv->surfaceTex = nullptr; }
    /* 直呈路径没有 readback 的 map/poll 同步：每帧把 wgpu 的事件队列排空一次，
     * 让 `wgpuTextureRelease`/`wgpuBufferRelease` 的延迟销毁真正回收（否则长跑 RSS/VRAM 缓慢增长）。
     * 只做非阻塞 ProcessEvents（该构建的 WaitAny 未实现，见 AGENTS）。 */
    if (status == WGPUStatus_Success && dv->instance) wgpuInstanceProcessEvents(dv->instance);
    return status == WGPUStatus_Success ? 0 : -2;
#endif
}

}  // namespace maque::gfx
