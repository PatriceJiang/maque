/* 引擎装配（docs/12/20）：场景来源挂载、setup / load_scene_into / teardown
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段，纯搬运）：实现与顺序不变。 */
#include "../runtime_engine.h"
#include "../render/font_page.h"


namespace maque::rt {

namespace {

/* 启动耗时诊断（MAQUE_TRACE_STARTUP=1）：从进入 Engine::setup 到首帧的装配成本，
 * 每个阶段打一行 `[startup] <累计> ms (+<本段>) <阶段名>`。常规运行零输出、零开销。 */
struct StartupTrace {
    bool on = false;
    std::chrono::steady_clock::time_point t0{};
    std::chrono::steady_clock::time_point last{};

    void begin(bool enabled) {
        on = enabled;
        if (!on) return;
        t0 = last = std::chrono::steady_clock::now();
        std::print("[startup] {:>7.1f} ms  begin\n", 0.0);
    }
    void mark(const char* name) {
        if (!on) return;
        const auto now = std::chrono::steady_clock::now();
        const double total = std::chrono::duration<double, std::milli>(now - t0).count();
        const double step = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        std::print("[startup] {:>7.1f} ms (+{:>6.1f})  {}\n", total, step, name);
    }
};
StartupTrace g_startup;

}  // namespace

/* 组件存在性标志：装配（loader）、快照恢复（decode）、动态挂载（attach_component）三处调用。
 * 只置位不清零 —— 多置位只多走一趟遍历（正确性不变），漏置位才会漏更新。 */
void Engine::note_component(const mq_type_desc* d) {
    if (!d || !d->name) return;
    if (!has_ui_components && std::strncmp(d->name, "ui.", 3) == 0) has_ui_components = true;
    if (!has_anim_components && (d->role & MQ_ROLE_ANIM_PLAYER)) has_anim_components = true;
    if (!has_audio_components && (d->role & (MQ_ROLE_AUDIO_SOURCE | MQ_ROLE_AUDIO_LISTENER)))
        has_audio_components = true;
}

bool mount_scene_source(mq_vfs* vfs, const std::string& scn_path, std::string& vfs_path, std::string& dir_out) {
    if (!vfs || scn_path.empty()) return false;
    const bool remote = scn_path.rfind("http://", 0) == 0 || scn_path.rfind("https://", 0) == 0;
    const bool asset = scn_path.rfind("asset://", 0) == 0;
    std::string dir, file, source;
    if (remote) {
        const size_t slash = scn_path.find_last_of('/');
        if (slash == std::string::npos || slash + 1 >= scn_path.size()) return false;
        dir = scn_path.substr(0, slash + 1);                  // 含结尾 '/' —— URL 基址
        file = scn_path.substr(slash + 1);
        source = dir;
    } else if (asset) {
        std::string logical = scn_path.substr(8);
        while (!logical.empty() && logical.front() == '/') logical.erase(logical.begin());
        const size_t slash = logical.find_last_of('/');
        file = slash == std::string::npos ? logical : logical.substr(slash + 1);
        if (file.empty()) return false;
        const std::string base = slash == std::string::npos ? std::string() : logical.substr(0, slash + 1);
        dir = "asset://" + base;
        source = dir;
    } else {
        const std::filesystem::path scnp(scn_path);
        dir = scnp.parent_path().empty() ? std::string(".") : scnp.parent_path().string();
        file = scnp.filename().string();
        source = "file://" + dir;
    }
    const int rc = mq_vfs_mount(vfs, "/", source.c_str());
    if (rc != MQ_VFS_OK) {
        std::print(stderr, "runtime: mount scene source '{}' failed (rc={})\n", source, rc);
        return false;
    }
    dir_out = dir;
    vfs_path = "/" + file;
    return true;
}

/* Khronos 画廊的 HDRI 在仓库 .deps/khronos-env（gitignored，体积/许可原因不入库）。
 * 场景里写的是 /khronos_env/<file>；用户直接跑 maque_player 时通常不会记得设 MAQUE_MOUNT，
 * 于是 env_texture 静默回退 analytic（Glass/金属反射明显变差）。这里按场景目录自动探测：
 *   scenes/khronos/<Model>/  -> ../../../.deps/khronos-env
 *   scenes/khronos/          -> ../../.deps/khronos-env
 *   CWD/.deps/khronos-env
 * 显式 MAQUE_MOUNT 里已有 /khronos_env= 时尊重用户设置（不覆盖）。 */
void apply_khronos_env_mount(mq_vfs* vfs, const std::string& scn_dir, const std::string& scene_text,
                             const std::string& mount_spec) {
    if (!vfs || scn_dir.empty()) return;
    if (scene_text.find("/khronos_env") == std::string::npos) return;   // 只有用到 HDRI 的场景才挂
    if (scn_dir.rfind("http://", 0) == 0 || scn_dir.rfind("https://", 0) == 0 ||
        scn_dir.rfind("asset://", 0) == 0)
        return;
    if (mount_spec.find("/khronos_env=") != std::string::npos)
        return;
    const std::filesystem::path base(scn_dir);
    const std::filesystem::path cwd = std::filesystem::current_path();
    const std::filesystem::path candidates[] = {
        base / "../../../.deps/khronos-env",
        base / "../../.deps/khronos-env",
        cwd / ".deps/khronos-env",
    };
    for (const auto& cand : candidates) {
        std::error_code ec;
        const std::filesystem::path abs = std::filesystem::weakly_canonical(cand, ec);
        if (ec || !std::filesystem::is_directory(abs, ec)) continue;
        if (mq_vfs_mount(vfs, "/khronos_env", abs.string().c_str()) == MQ_VFS_OK)
            std::print("runtime: auto-mount '/khronos_env' <- {}（Khronos HDRI；MAQUE_MOUNT 可覆盖）\n",
                       abs.string());
        return;
    }
    std::print(stderr,
               "runtime: 场景引用 '/khronos_env'，但未找到 .deps/khronos-env（可用 "
               "MAQUE_MOUNT='/khronos_env=<目录>' 指定；缺失时回退 analytic IBL）\n");
}

/* MAQUE_MOUNT="/cdn=https://host/assets/,/extra=../shared"：额外挂载（后挂载优先，docs/04 §5）。
 * 场景目录挂载之后应用：本地开发时把资源指向 CDN，或从 URL 场景挂本地补丁目录。 */
void apply_env_mounts(mq_vfs* vfs, const std::string& s) {
    if (s.empty() || !vfs) return;
    size_t i = 0;
    while (i <= s.size()) {
        const size_t comma = s.find(',', i);
        const std::string item = s.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
        const size_t eq = item.find('=');
        if (eq != std::string::npos && eq > 0) {
            const std::string mp = item.substr(0, eq), src = item.substr(eq + 1);
            const int rc = mq_vfs_mount(vfs, mp.c_str(), src.c_str());
            if (rc == MQ_VFS_OK) std::print("runtime: mount '{}' <- {}\n", mp, src);
            else std::print(stderr, "runtime: mount '{}' <- {} failed (rc={})\n", mp, src, rc);
        } else {
            std::print(stderr, "runtime: MAQUE_MOUNT item '{}' ignored (expected <mountpoint>=<source>)\n", item);
        }
        if (comma == std::string::npos) break;
        i = comma + 1;
    }
}

/* 装配引擎：VFS → 反射 → 渲染插件 → 场景 → 平台/输入 → 脚本 → 控制面。
 * 两条入口（命令行 / 嵌入宿主）共用，保证行为一致。 */
bool Engine::setup(const std::string& scn_path, const char* renderer_override) {
    MQ_TRACY_ZONE_N(runtime, "engine.setup");   // Tracy：装配阶段（VFS/反射/插件/场景/平台/脚本）
    cfg = EngineConfig::from_env();
    g_startup.begin(cfg.trace_startup);
    /* 优雅退出：**无条件**安装（宿主 kill / CI 超时清理）——
     * 注意 SDL_HINT_NO_SIGNAL_HANDLERS 已阻止 SDL 接管；这里必须在平台创建之后仍持有处理器。 */
    signal(SIGTERM, on_quit_signal);
    signal(SIGINT, on_quit_signal);
    if (!cfg.crash_report.empty()) {   // 两条入口共用
        signal(SIGSEGV, on_fatal_signal);
        signal(SIGABRT, on_fatal_signal);
        signal(SIGFPE, on_fatal_signal);
        signal(SIGINT, on_fatal_signal);
        if (g_crash_fd < 0) g_crash_fd = maque::compat::open_fd(cfg.crash_report.c_str(), maque::compat::kOpenWriteCreate);
    }
    vfs = mq_vfs_create();
    if (cfg.scene_instance_limit > 0) {
        instance_limit = cfg.scene_instance_limit;  // 实例数预算（CI/诊断可调，docs/32 §8）
    }
    std::string scn_vfs;
    if (!mount_scene_source(vfs, scn_path, scn_vfs, scn_dir)) {
        std::print("runtime: bad scene source '{}'\n", scn_path);
        return false;
    }
    apply_env_mounts(vfs, cfg.mount);

    std::string text;
    { void* d = nullptr; size_t n = 0;
      if (mq_vfs_read(vfs, scn_vfs.c_str(), &d, &n) == MQ_VFS_OK) { text.assign((char*)d, n); mq_vfs_free(d); } }
    if (text.empty()) {
        std::print("runtime: cannot read scene '{}'\n", scn_path);
        return false;
    }

    g_startup.mark("vfs mount + scene read");

    reflect = mq_reflect_create();
    mq_reflect_load_schema(reflect);
    g_startup.mark("reflect schema");
    scene_type = mq_reflect_type_by_name(reflect, "scn.Scene");
    if (!scene_type) { std::print("runtime: no scn.Scene type\n"); return false; }

#ifdef MQ_RENDERER_STATIC_NULL
    (void)renderer_override;
    const char* plugin = "static:null";
    rapi = mq_renderer_null_api();
    if (!rapi) {
        std::print("runtime: static null renderer unavailable\n");
        return false;
    }
#elif defined(MQ_RENDERER_STATIC_WEBGPU)
    const char* plugin = "static:webgpu";
    const bool force_null = renderer_override && std::strcmp(renderer_override, "null") == 0;
    if (!force_null) {
        rapi = mq_renderer_gfx_api();
    }
    if (!rapi) {
        plugin = "static:null";
        rapi = mq_renderer_null_api();
    }
    if (!rapi) {
        std::print("runtime: static webgpu/null renderer unavailable\n");
        return false;
    }
#elif defined(MQ_RENDERER_STATIC_GFX)
    (void)renderer_override;
    const char* plugin = "static:gfx";
    rapi = (const mq_renderer_v4*)mq_module_query(MQ_RENDERER_API_NAME, MQ_RENDERER_API_VERSION);
    if (!rapi) {
        std::print("runtime: static gfx renderer unavailable\n");
        return false;
    }
#else
    const char* plugin = renderer_override ? renderer_override
                       : (!cfg.renderer.empty() ? cfg.renderer.c_str() : nullptr);
#ifdef MQ_RENDERER_DEFAULT
    if (!plugin) plugin = MQ_RENDERER_DEFAULT;
#endif
    /* 平台默认插件文件名：Windows 是 maque_gfx.dll，类 UNIX 是 libmaque_gfx.so。 */
#if defined(_WIN32)
    if (!plugin) plugin = "maque_gfx.dll";
#else
    if (!plugin) plugin = "libmaque_gfx.so";
#endif
    host = mq_host_create();
    mq_loaded_module* rmod = nullptr;
    if (mq_host_load(host, plugin, &rmod) != 0 ||
        !(rapi = (const mq_renderer_v4*)mq_host_query(host, MQ_RENDERER_API_NAME, MQ_RENDERER_API_VERSION))) {
        std::print("runtime: cannot load renderer plugin '{}'\n", plugin);
        return false;
    }
#endif
    g_startup.mark("renderer plugin load");
    const char* backend = nullptr;
    rself = rapi->create(&backend);
#ifdef MQ_RENDERER_STATIC_WEBGPU
    if (!rself && rapi != mq_renderer_null_api()) {
        plugin = "static:null";
        rapi = mq_renderer_null_api();
        backend = nullptr;
        rself = rapi ? rapi->create(&backend) : nullptr;
    }
#endif
    if (!rself) {
        std::print("runtime: renderer create failed\n");
        return false;
    }
    std::print("runtime: renderer '{}' backend='{}'\n", plugin, backend ? backend : "?");
    g_startup.mark("renderer create");

    /* ---- 渲染器能力自省（**必须早于场景装配**）----
     * plans/28：GPU morph 路径决定"装配期是否上传增量、默认权重是否由每帧权重表达"，
     * 所以 caps 要在 load_scene_into 之前取；MAQUE_ANIM/SKIN/MORPH 也一并提前读，
     * 避免"装配期按默认值走、首帧才切换"的不一致。 */
    if (rapi->caps && rself) {
        mq_renderer_caps caps{};
        if (rapi->caps(rself, &caps) == 0) {
            caps_morph_max_targets = caps.morph_max_targets;
            morph_gpu = caps.morph_max_targets >= 8 && cfg.morph_gpu;
        }
    }
    read_gltf_env();
    if (render3d_info)
        std::print("runtime: gpu morph {} (caps targets={}; MAQUE_MORPH_GPU=0 可强制 CPU)\n",
                   morph_gpu ? "on" : "off", caps_morph_max_targets);

    audio_setup();                               // 音频实例先于场景：脚本 on_start 可 audio_play
    g_startup.mark("audio");
    obs = mq_obs_create();                       // 场景装配期即可能产生事件（脚本错误等）
    if (!load_scene_into(scn_path)) {
        return false;
    }
    g_startup.mark("scene load total");
    /* 窗口标题：MAQUE_TITLE 覆盖场景标题（默认用场景 title） */
    std::string win_title = scene->desc.title;
    if (!cfg.title.empty()) win_title = cfg.title;
    platform = mq_platform_create(win_title.c_str(), win_w, win_h);
    window = mq_platform_has_window(platform) != 0;
    /* 若首次 load_scene_into 的 on_start 里请求了鼠标锁定，建窗后立即落地到平台。 */
    sync_pointer_lock();
    g_startup.mark("platform create");
    /* 默认 800x650 是按 1080p/96dpi 参考屏定的：4K 屏（或 X11 下没有 OS 缩放的 4K）上只占
     * 屏幕 ~20%，看起来"窗口特别小"。首次建窗后（无 MAQUE_WINDOW / 非最大化）按**逻辑屏幕**
     * 尺寸缩放默认值，并用 content_scale 抵消 OS DPI 缩放（Windows 200% 时屏幕逻辑尺寸已是
     * 1920x1200，content_scale=2 → 仍旧 800x650 逻辑 = 1600x1300 物理，观感一致）。
     * 例：3840x2400 @1x → 1600x1300；1920x1080 @1x → 800x650（保持原默认）。 */
    if (window && !cfg.window_set && !cfg.window_maximized) {
        int32_t sw = 0, sh = 0, cw = 0, ch = 0;
        mq_platform_screen_size(platform, &sw, &sh);
        mq_platform_window_size(platform, &cw, &ch);
        const float cs = std::max(1.0F, mq_platform_content_scale(platform));
        if (sw > 0 && sh > 0 && cw > 0 && ch > 0) {
            const float ref = std::min((float)sw / 1920.0F, (float)sh / 1080.0F);
            const float scale = std::max(1.0F, ref / cs);
            int nw = (int)(800.0F * scale + 0.5F);
            int nh = (int)(650.0F * scale + 0.5F);
            nw = std::min(nw, (int)((float)sw * 0.92F));
            nh = std::min(nh, (int)((float)sh * 0.92F));
            if (nw != cw || nh != ch) {
                mq_platform_set_window_size(platform, nw, nh);
                win_w = nw; win_h = nh;
                win_last_w = nw; win_last_h = nh;   // 避免首个 poll 把自动缩放当成用户 resize
                std::print("runtime: window {}x{} (auto from screen {}x{} @{:.2f}x; "
                           "MAQUE_WINDOW=WxH 可覆盖)\n", nw, nh, sw, sh, (double)cs);
            }
        }
    }
    /* load_scene_into 发生在建窗前，只能用逻辑尺寸预估；现在用真实 drawable 校正 TW/TH。 */
    if (window) {
        mq_platform_drawable_size(platform, &drawable_last_w, &drawable_last_h);
        rebuild_render_target();
    }
    g_startup.mark("render target");
    /* ---- 3D/PBR：能力自省 + 直接呈现探测（plans/18-pbr-3d.md M0）----
     *   · caps 总是调用（记录适配器能力，MAQUE_RENDER3D_INFO/wgpu 时打印）；
     *   · 呈现模式：`auto`（默认）| `sdl` | `wgpu` | `off`
     *       - auto：没有"必须读 renderer 后台缓冲像素"的消费者时**优先** wgpu 交换链直呈，
     *         省掉每帧 GPU→CPU 回读（回读是每帧一次 GPU 同步点，桌面/浏览器抢 GPU 就抖）；
     *         attach 失败自动回退 SDL。`MAQUE_CAPTURE`（SDL 平台抓帧）只能走 SDL。
     *       - sdl：强制 SDL_Renderer 呈现（老行为，像素可抓）。
     *       - wgpu：强制直呈（render3d_present 用例）。 */
    if (rapi->caps && rself) {
        const bool want_wgpu = [&] {
            if (cfg.present == "wgpu") return true;
            if (!cfg.present.empty() && cfg.present != "auto") return false;
            return cfg.capture.empty();
        }();
        mq_renderer_caps caps{};
        if (rapi->caps(rself, &caps) == 0 && (want_wgpu || cfg.render3d_info))
            std::print("runtime: renderer caps tex={} lights={} target_fmt={} depth_fmt={} direct_present={} hdr={}\n",
                       caps.max_texture_size, caps.max_lights, caps.target_format, caps.depth_format,
                       caps.direct_present, caps.hdr);
        direct_requested = want_wgpu && window && rapi->attach_window;
        if (direct_requested) {
            mq_platform_native_window nw{};
            if (mq_platform_get_native_window(platform, &nw) != 0) {
                mq_renderer_window rw{};
                rw.kind = nw.kind;
                rw.display = nw.display;
                rw.handle = nw.handle;
                rw.extra = nw.extra;
                int32_t dw = 0, dh = 0;
                mq_platform_drawable_size(platform, &dw, &dh);
                rw.width = dw;
                rw.height = dh;
                const int rc = rapi->attach_window(rself, &rw);
                std::print("runtime: direct present attach_window kind={} size={}x{} rc={}（{}）\n",
                           rw.kind, rw.width, rw.height, rc, rc == 0 ? "wgpu swapchain" : "回退离屏+SDL");
                direct_present = (rc == 0);
                direct_window_handle = direct_present ? nw.handle : nullptr;
            } else {
                std::print("runtime: direct present 不可用（platform 未给出原生窗口句柄）\n");
            }
        }
    }
    g_startup.mark("present probe");
    input = mq_input_create();
    mq_input_set_hit_test(input, runtime_hit_test, this);
    mq_input_set_parent_fn(input, runtime_parent, this);
    mq_input_add_handler(input, runtime_input_handler, this);
    mq_input_set_pointer_lock(input, pointer_locked ? 1 : 0);
    if (cfg.trace_hits) trace_hits = true;
    if (cfg.keep_open) keep_open = true;
    if (!cfg.shot.empty()) shot_path = cfg.shot;
    if (cfg.shot_frame >= 0) shot_frame = cfg.shot_frame;
    /* 批量截图：一条命令拍多帧（动画/物理只拍首帧看不出对错）。 
     *   MAQUE_SHOT_SEQ   输出模板（`{}` → 帧号；无 `{}` 则插在扩展名前）
     *   MAQUE_SHOT_FRAMES 精确帧号，逗号分隔（如 "1,30,60"）
     *   MAQUE_SHOT_EVERY  每 N 帧拍一张；MAQUE_SHOT_COUNT 最多几张（默认到 shot_last 为止） */
    if (!cfg.shot_seq.empty()) shot_seq = cfg.shot_seq;
    if (!cfg.shot_frames.empty()) {
        const std::string& s = cfg.shot_frames;
        std::string cur;
        for (size_t i = 0; i <= s.size(); ++i) {
            if (i == s.size() || s[i] == ',') {
                if (!cur.empty()) shot_list.push_back(std::atoi(cur.c_str()));
                cur.clear();
            } else if (s[i] != ' ') cur.push_back(s[i]);
        }
    }
    if (cfg.shot_every > 0) shot_every = cfg.shot_every;
    if (cfg.shot_count > 0) shot_count = cfg.shot_count;
    snaps = mq_snapshot_pool_create(8, 1 << 16);
    if (cfg.checkpoints) cp_active = true;
    /* 场景/脚本/资源/物理装配统一走 load_scene_into（与 director.loadScene 同一条路径） */
    control = mq_control_create();
    /* 控制面方法由 DSL（schema/ control_list）声明、codegen 生成注册表 —— 引擎零手写注册
     * （docs/21 §1/§5：公开接口只声明一次）。此处只需提供实例上下文。 */
    mq_control_register_generated(control, this);
    /* MCP 工具表（含类型化 inputSchema）同样是生成物（docs/21 §6.3） */
    mq_control_set_tools_json(control, [](void*) { return mq_control_tools_json(); }, nullptr);
    std::print("runtime: platform window={} input=on\n", window ? 1 : 0);
    g_startup.mark("setup total");
    return true;
}


/* 场景装配（setup 与 director.loadScene 共用）：解析 → 实例化 → 尺寸/视图 → 物理世界
 * → 脚本 VM/绑定 → 监视 → 资源预解析 → 物理组件建体。切场景同样走此处（docs/12/20）。 */
bool Engine::load_scene_into(const std::string& scn_path) {
    MQ_TRACY_ZONE_N(runtime, "scene.load");   // Tracy：场景加载（资源/实体/脚本装配）
    /* 启动耗时只统计**首次**场景装配；director.loadScene 的切场景不混进 `[startup]`。 */
    const bool first_load = scn_full_path.empty();
    auto smark = [first_load](const char* name) { if (first_load) g_startup.mark(name); };
    /* 切到不同场景时复位轨道相机（同路径 reload 保留用户当前视角/平移）。 */
    if (scn_path != scn_full_path) {
        set_pointer_lock(false);
        orbit_enabled = false;
        orbit_dragging = false;
        orbit_panning = false;
        orbit_inited = false;
        orbit_target[0] = orbit_target[1] = orbit_target[2] = 0.0F;
        for (auto& t : orbit_touches) t = {};
        orbit_touch_count = 0;
        orbit_touch_dist = 0.0F;
        orbit_touch_mid_x = orbit_touch_mid_y = 0.0F;
    }
    /* 场景来源挂载（本地目录 / http(s) URL 目录）——后挂载者优先 → 新场景来源生效 */
    const bool remote_src = scn_path.rfind("http://", 0) == 0 || scn_path.rfind("https://", 0) == 0;
    mq_vfs_set_allow_local_file(vfs, remote_src ? 0 : 1);
    std::string scn_vfs;
    if (!mount_scene_source(vfs, scn_path, scn_vfs, scn_dir)) return false;
    apply_env_mounts(vfs, cfg.mount);   // MAQUE_MOUNT 覆盖目录保持最高优先级（幂等，不重复追加）

    std::string text;
    { void* d = nullptr; size_t n = 0;
      if (mq_vfs_read(vfs, scn_vfs.c_str(), &d, &n) == MQ_VFS_OK) {
          text.assign((char*)d, n); mq_vfs_free(d); } }
    apply_khronos_env_mount(vfs, scn_dir, text, cfg.mount);   // 场景引用 /khronos_env 时才自动挂载
    if (text.empty()) return false;
    smark("scene: mount + read");

    /* docs/34 P0：包清单决定是否走"每语言一个 VM + 模块/实例"路径（在旧实例销毁前判定）。 */
    detect_package();

    /* ---- 世界重置（切场景：旧世界全部释放；脚本状态不跨场景保留，等价  onDestroy）---- */
    reset_instances();                   // 实例树/全部实例 VM（覆盖层是独立总线，不在此列）
    spine_release();                     // Spine 实例随世界一起释放（派生数据，重建即可）
    dragonbones_release();               // DragonBones 同理（docs/36）
    clear_asset_caches();                // ⚠️ 纹理/网格缓存键是相对路径，换场景挂载点后必须清空
    weather_reset();
    systems.agent_paths.clear();
    node_events.clear();
    physics_role_bodies.clear();
    physics_role_joints.clear();
    physics_area_overlaps.clear();
    physics3d_role_bodies.clear();
    balls.clear();
    systems.particles.clear();
    systems.particles3d.clear();
    systems.particle3d_accum.clear();
    systems.emitter_accum.clear();
    systems.tweens.clear();
    systems.schedules.clear();
    systems.pending_destroy.clear();
    if (reflect && !systems.clips.empty()) {
        const mq_type_desc* ct = mq_reflect_type_by_name(reflect, "asset.AnimationClip");
        if (ct) for (auto& c : systems.clips) destroy_blob(*this, ct->type_id, c.blob);
    }
    systems.clips.clear();
    hover = -1;
    capture = -1;
    snap_last = nullptr;
    if (snap_manual) { mq_snapshot_destroy(snap_manual); snap_manual = nullptr; }
    for (auto* s : checkpoints) if (s) mq_snapshot_set_frame(s, 0);
    if (audio) {
        for (auto& kv : audio_clips) mq_audio_clip_release(kv.second);
        audio_clips.clear();
        last_listener_master = 1.0F;
    }
    director_paused = false;
    /* 实体 id 水位跨场景保留：旧场景的 id 永不复用（常驻脚本/快照引用的陈旧 id 必须
     * 保持无效，绝不能别名到新场景的同号实体）。 */
    const int preserved_entity_id = scene ? scene->next_id : 0;
    /* 热重载可能已把根场景换成堆上的 scene_owned；切场景/重装配必须释放它，
     * 否则旧的整棵 Scene 从 scene_store 之外泄漏（且下一个 reload 会再叠一层）。 */
    scene_owned.reset();
    scene_store = Scene();
    scene_store.next_id = preserved_entity_id;
    scene = &scene_store;
    has_ui_components = false;
    has_anim_components = false;
    has_audio_components = false;
    scn_vfs_path = scn_vfs;              // 根实例 source（docs/32）
    scn_full_path = scn_path;
    /* 根场景 = 0 号实例：先建记录（实体归属/嵌套实例的父链都依赖它），再装配节点树。
     * 根场景的资源基准 = VFS 根（挂载点就是场景目录）；scene_chain 用于循环实例化检测。 */
    scene_chain.clear();
    scene_chain.push_back(scn_vfs);
    building_instance = 0;
    building_base.clear();
    if (create_instance(-1, -1, scn_vfs, 0) < 0) {
        return false;
    }
    if (SceneInstanceRuntime* root = instance_at(0)) { root->state = 1; }
    if (!scene->deserialize(*this, text)) {
        return false;
    }
    smark("scene: deserialize");
    scene->instantiate(*this);
    scene_chain.pop_back();
    scene->update_world(*this);
    {
        SceneInstanceRuntime* root = instance_at(0);
        if (root) {
            for (int eid : scene->roots)
                if (entity_instance.find(eid) != entity_instance.end() && entity_instance[eid] == 0)
                    root->roots.push_back(eid);
        }
    }
    /* 窗口标题跟随场景（director.loadScene 切 demo 时标题栏同步；首次装配时 platform 尚未创建，
     * 起点标题由 setup 用场景 title 建窗）。MAQUE_TITLE 显式覆盖时不动。 */
    if (platform && cfg.title.empty()) mq_platform_set_title(platform, scene->desc.title.c_str());

    W = scene->desc.width > 0 ? scene->desc.width : 320;
    H = scene->desc.height > 0 ? scene->desc.height : 240;
    nviews = scene->desc.views > 0 ? scene->desc.views : 1;
    /* 启动期覆盖（宿主/CI 用；docs/05、docs/22）：
     *   MAQUE_WINDOW=WxH  窗口尺寸（世界坐标不变，仅改可视区）
     *   MAQUE_VIEWS=n     视图数（1 = 单视图；>1 = 并排多视图/立体） */
    /* **默认窗口 800x650**（1080p 参考值；建窗后按逻辑屏幕尺寸自动放大，见 setup 尾部）：
     * 世界/渲染目标仍是场景尺寸（W×H），
     * 窗口内等比缩放 + 居中留边显示 —— 场景比窗口大就缩小，小就放大，都不裁剪。
     * 之前的默认是"窗口 = 场景尺寸"，大场景（如 spine 的 all.scn 1600x1300）
     * 在 1080p 屏上会超出显示器，必须改成固定小窗口。
     *
     * MAQUE_WINDOW=WxH 覆盖；`0x0` 表示**不建窗口**（CI/无显示环境用），
     * 所以解析成功时原样接受（含 0），不要被"必须 >0"的校验吃掉语义。
     * `director.loadScene` 切场景时窗口已存在 → 沿用**当前**窗口逻辑尺寸
     * （用户可能刚拖拽/最大化过；默认值/MAQUE_WINDOW 只决定首次建窗）。 */
    if (platform && window) {
        int32_t ww = 0, wh = 0;
        mq_platform_window_size(platform, &ww, &wh);
        if (ww > 0 && wh > 0) { win_w = ww; win_h = wh; }
        std::print("runtime: window {}x{} (current; world {}x{}, scale {:.2f}x)\n",
                   win_w, win_h, W, H,
                   std::min((float)win_w / (float)W, (float)win_h / (float)H));
    } else {
        win_w = 800; win_h = 650;
        if (cfg.window_set) {
            const char* ws = cfg.window.c_str();
            int ow = 0, oh = 0;
            if (std::sscanf(ws, "%dx%d", &ow, &oh) == 2) {
                win_w = ow; win_h = oh;             // 只改窗口；世界/目标不变 → 窗口内等比缩放显示
                if (win_w > 0 && win_h > 0) {
                    std::print("runtime: window {}x{} (world {}x{}, scale {:.2f}x)\n",
                               win_w, win_h, W, H,
                               std::min((float)win_w / (float)W, (float)win_h / (float)H));
                } else {
                    std::print("runtime: window disabled (MAQUE_WINDOW={})\n", ws);
                }
            } else {
                std::print(stderr, "runtime: MAQUE_WINDOW='{}' 格式应为 WxH，已忽略\n", ws);
            }
        } else {
            std::print("runtime: window {}x{} (default; world {}x{}, scale {:.2f}x)\n",
                       win_w, win_h, W, H,
                       std::min((float)win_w / (float)W, (float)win_h / (float)H));
        }
    }
    if (cfg.views >= 1 && cfg.views <= 4) {
        nviews = cfg.views;
    }
    canvas_setup();                             // 先定位当前场景画布；render_scale 兼容入口依赖它
    resolve_render_scale();
    rebuild_render_target();
    win_last_w = win_w; win_last_h = win_h;   // resize 检测基线（首帧再按真实窗口校正）
    rng = scene->desc.seed * 2654435761u + 12345u;
    if (physics) { mq_physics_destroy(physics); physics = nullptr; }
    if (physics3d) { mq_physics3d_destroy(physics3d); physics3d = nullptr; }
    {
        /* 物理装配（坐标约定权威说明见 docs/15 §3.1）：
         *   · 物理世界**就是世界坐标（y 向上）**，`scn.Scene.gravity_y` 是该坐标系下的 y 分量
         *     → 直接透传，不取反；默认 -900（负 = 屏幕向下掉，正 = 向上加速）。
         *   · 边界 = 场景矩形在世界坐标下的四条平面：min=(0,0) 是**屏幕左下**、max=(W,H) 是右上。
         *     所以物体会被挡在 y ∈ [radius, H-radius]（这才是"屏幕底部的地面"）。 */
        mq_physics_config pcfg{};
        pcfg.struct_size = (uint32_t)sizeof pcfg;
        pcfg.gravity_y = scene->desc.gravity_y;
        pcfg.fixed_dt = 1.0F / 60.0F;
        pcfg.solver_iterations = 4;
        pcfg.max_bodies = 1024;
        pcfg.seed = scene->desc.seed;
        physics = mq_physics_create(&pcfg);
        mq_physics_set_bounds(physics, 0.0F, 0.0F, (float)W, (float)H);
    }
    if (nav) { mq_nav_destroy(nav); nav = nullptr; }
    smark("scene: instantiate + world");
    std::print("runtime: scene '{}' title='{}' script='{}' scripts={} {}x{} views={}\n",
               scn_path, scene->desc.title, scene->desc.script, scene->desc.scripts.size(), W, H, nviews);

    /* 多脚本（多语言）：scripts 非空则按**声明顺序**逐个装载（顺序 = 事件投递顺序）。
     * 根场景 = 0 号实例；脚本装载走统一的实例 helper（与嵌套实例同一路径，docs/32）。 */
    std::vector<std::string> load_list;
    if (!scene->desc.scripts.empty()) load_list = scene->desc.scripts;
    else if (!scene->desc.script.empty()) load_list.push_back(scene->desc.script);
    SceneInstanceRuntime* root_inst = instance_at(0);
    if (!root_inst) return false;
    if (!load_instance_scripts(*root_inst, load_list, true)) {
        return false;
    }
    smark("scene: scripts load");

    if (watcher) { mq_watcher_destroy(watcher); watcher = nullptr; }
    const bool remote_scene = scn_path.rfind("http://", 0) == 0 || scn_path.rfind("https://", 0) == 0;
    if (!cfg.watch.empty() && cfg.watch != "0") {
        if (remote_scene) {
            // 远程场景没有本地文件可监视：热重载不可用（用 MAQUE_MOUNT 挂本地覆盖目录做开发迭代）
            std::print("runtime: hot reload disabled for remote scene '{}'\n", scn_path);
        } else {
            watcher = mq_watcher_create();
            mq_watcher_add(watcher, (fs::path(scn_dir) / scn_vfs_path.substr(1)).string().c_str());
            for (const std::string& sp : script_paths)          // 监视**全部**脚本（多脚本热重载）
                mq_watcher_add(watcher, (fs::path(scn_dir) / sp).string().c_str());
            /* 嵌套场景（docs/32 §5.3）：源 .scn + 各实例脚本都纳入监视（去重由 watcher 处理）。 */
            for (auto& [iid, up] : instances) {
                (void)iid;
                if (!up || up->id == 0 || up->source.empty()) continue;
                mq_watcher_add(watcher, (fs::path(scn_dir) / up->source.substr(1)).string().c_str());
                for (const std::string& sp : up->scripts)
                    mq_watcher_add(watcher, (fs::path(scn_dir) / vfs_join(up->base, sp).substr(1)).string().c_str());
            }
            std::print("runtime: hot reload watching {} file(s)\n", mq_watcher_count(watcher));
            std::fflush(stdout);
        }
    }
    setup_render_textures();                       /* 相机离屏目标先分配：消费者预载时 URI 已可解析 */
    preload_scene_assets();
    smark("scene: preload assets");
    setup_3d();                                 /* 扫描 render.* 3D 组件 + 上传内建 cube（2D↔3D 切场景需重算） */
    setup_shader_passes();                      /* 场景资源全屏 shader（.wgsl，相对场景目录；docs/13） */
    setup_shader_graphs();                      /* 多通道 shader 图（program JSON，相对场景目录；docs/13） */
    smark("scene: setup 3d/shaders");
    spine_setup();                              // Spine：骨架/图集/页纹理装配（装配期做 IO，不在模拟帧内）
    dragonbones_setup();                        // DragonBones：骨架/图集/页纹理装配（docs/36）
    text_setup();                               // 字体（MAQUE_FONT → 系统字体 → 内置 5x7）
    smark("scene: spine/db/font");
    sim_setup();                                // 输入模拟器（MAQUE_SIM / MAQUE_SIM_CLICK）
    storage_setup();                            // 键值存储（docs/25：默认 <场景目录>/.maque）
    smark("scene: sim/storage");
    if (!cfg.safe_area.empty()) {   // "l,t,r,b"（设备像素；测试/刘海屏）
        float l = 0, t = 0, r = 0, b = 0;
        if (std::sscanf(cfg.safe_area.c_str(), "%f,%f,%f,%f", &l, &t, &r, &b) == 4) {
            canvas_safe[0] = l; canvas_safe[1] = t; canvas_safe[2] = r; canvas_safe[3] = b;
            if (platform) mq_platform_set_safe_area(platform, l, t, r, b);
        }
    }
    /* 全局脚本 / 常驻覆盖层脚本：本场景声明了就激活/切换（同一路径复用已有 VM → 状态跨场景保留）；
     * 未声明则保持现有实例 —— director.loadScene 切场景时游戏服务/外壳不消失。 */
    if (!scene->desc.global_script.empty()) (void)ensure_global_script(scene->desc.global_script);
    if (!scene->desc.overlay_script.empty()) (void)ensure_overlay_script(scene->desc.overlay_script);
    physics_components_setup();
    physics3d_components_setup();                  // 3D 物理（Rapier3D 可选；stub 时静默跳过）
    /* 生命周期：on_start **后序**（子实例先 ready，根场景最后）；然后全局脚本，最后覆盖层
     * —— 全局服务在 HUD 之前拿到本场景状态（docs/32 §16.1）。 */
    const uint32_t err0 = instance_script_errors();
    (void)dispatch_instance_on_start(0);
    (void)call_global_event("on_start", 0.0, 0.0, 0.0, nullptr);
    (void)call_overlay_event("on_start", 0.0, 0.0, 0.0, nullptr);
    {
        char ebuf[512] = { 0 };
        if (instance_script_errors() != err0) {
            if (bus) mq_script_bus_last_error(bus, ebuf, (int)sizeof ebuf);
            if (!ebuf[0] && global_bus)
                mq_script_bus_last_error(global_bus, ebuf, (int)sizeof ebuf);
            if (!ebuf[0] && overlay_bus)
                mq_script_bus_last_error(overlay_bus, ebuf, (int)sizeof ebuf);
            if (!ebuf[0])
                std::snprintf(ebuf, sizeof ebuf, "scene instance script error");
            write_crash_context(ebuf);
        }
    }
    smark("scene: physics + on_start");
    return true;
}

void Engine::teardown() {
    MQ_TRACY_ZONE_N(runtime, "engine.teardown");   // Tracy：退出清理
    /* perf：先停录制并冲刷报告（在销毁控制面/场景之前；docs/35）。未启用时一次状态查询。 */
    profile_shutdown();
    /* ImGui：先关官方后端再销毁上下文（否则退出时断言 "Forgot to shutdown Renderer backend?"）。 */
    if (imgui_inited) {
        mq_imgui_shutdown();
        if (imgui_tex >= 0 && rapi && rself && rapi->destroy_texture) rapi->destroy_texture(rself, imgui_tex);
        imgui_tex = -1;
        imgui_inited = false;
        imgui_backend = false;
    }
    /* 控制端点：统一在此销毁（含 UDS socket 文件清理）——正常退出与 MAQUE_CONTROL 路径都经过这里 */
    if (ctl_server) { mq_control_server_destroy(ctl_server); ctl_server = nullptr; }
    /* 释放顺序：先释放"依赖 reflect 的资源"（clips 的字符串成员要经反射析构），再销毁 reflect。 */
    if (control) { mq_control_destroy(control); control = nullptr; }
    reset_instances();                                                      // 实例树 + 全部主脚本 VM
    unload_global();                                                        // 全局脚本 VM
    unload_overlay();                                                       // 常驻覆盖层 VM
    shutdown_module_vm();                                                   // docs/34：包脚本的单 JS VM
    if (obs) { mq_obs_destroy(obs); obs = nullptr; }
    if (reflect) {
        const mq_type_desc* ct = mq_reflect_type_by_name(reflect, "asset.AnimationClip");
        if (ct) for (auto& c : systems.clips) destroy_blob(*this, ct->type_id, c.blob);
        systems.clips.clear();
    } else {
        systems.clips.clear();
    }
    systems.agent_paths.clear();
    for (auto* s : checkpoints) mq_snapshot_destroy(s);
    checkpoints.clear();
    mq_snapshot_destroy(snap_manual); snap_manual = nullptr;
    mq_snapshot_pool_destroy(snaps); snaps = nullptr;
    mq_watcher_destroy(watcher); watcher = nullptr;
    /* 场景 blob 的**动态成员**（string/vector）析构要查反射类型表：必须在
     * mq_reflect_destroy 之前销毁根场景，否则 destroy_blob 取不到类型描述，
     * 只 clear() 掉 blob 而**跳过 std::string 析构** —— 组件里所有路径/名字的
     * 堆缓冲在退出时泄漏（scene_owned 里的热重载场景同理，整棵对象一起释放）。 */
    if (scene == &scene_store) scene_store = Scene();
    scene_owned.reset();
    scene = nullptr;
    if (reflect) { mq_reflect_destroy(reflect); reflect = nullptr; }
    if (sim) { mq_sim_destroy(sim); sim = nullptr; }
    /* 释放全部已加载字体（含默认字体 fonts[0] 与所有按需加载的自定义字体）。 */
    bool default_freed = false;
    for (auto& fe : fonts) {
        if (fe.font) {
            if (fe.font == font) default_freed = true;
            mq_font_destroy(fe.font);
            fe.font = nullptr;
        }
    }
    fonts.clear();
    if (font && !default_freed) mq_font_destroy(font);
    font = nullptr;
    font_atlases.clear();
    font_page_reset(this);
    if (g_crash_fd >= 0) { maque::compat::close_fd(g_crash_fd); g_crash_fd = -1; g_crash_len = 0; }
    mq_nav_destroy(nav); nav = nullptr;
    mq_physics_destroy(physics); physics = nullptr;
    mq_physics3d_destroy(physics3d); physics3d = nullptr;
    spine_release();                     // Spine 实例/骨架数据（纹理归 tex_cache → 随渲染器销毁）
    dragonbones_release();               // DragonBones 实例/骨架数据（docs/36）
    mq_input_destroy(input); input = nullptr;
    destroy_render_textures();           // 相机离屏目标（公共纹理句柄）
    destroy_shader_passes();             // 场景资源 shader pass（句柄归渲染器，先于销毁渲染器释放）
    destroy_shader_graphs();             // 多通道 shader 图（阶段句柄 + 中间缓冲纹理）
    audio_teardown();                    // 先停设备/join 回调，再拆平台（SDL）
    if (rapi && rself) { rapi->destroy(rself); rself = nullptr; }
    set_pointer_lock(false);
    mq_platform_destroy(platform); platform = nullptr;
#if !defined(MQ_RENDERER_STATIC_NULL) && !defined(MQ_RENDERER_STATIC_GFX) && !defined(MQ_RENDERER_STATIC_WEBGPU)
    mq_host_destroy(host);
#endif
    host = nullptr;
    mq_vfs_destroy(vfs); vfs = nullptr;
    if (storage) { mq_storage_destroy(storage); storage = nullptr; }
}


}  // namespace maque::rt
