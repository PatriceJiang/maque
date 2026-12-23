/* 引擎统一配置解析实现（EngineConfig::from_env）。 */
#include "config.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace maque::rt {
namespace {

const char* raw_env(const char* name) { return std::getenv(name); }

std::string str_env(const char* name, const char* def = "") {
    const char* v = raw_env(name);
    return (v && *v) ? std::string(v) : std::string(def);
}

bool set_env_flag(const char* name) { return raw_env(name) != nullptr; }

/* 非空且不为 '0' 即为真（用于 MAQUE_HITS / MAQUE_KEEP_OPEN / MAQUE_TRACE_STATS 等）。 */
bool truthy_nz(const char* name) {
    const char* v = raw_env(name);
    return v && *v && *v != '0';
}

/* 非空且不为 0 / off / false（用于 MAQUE_PROFILE / MAQUE_CHECKSUM_INFO 等）。 */
bool truthy_word(const char* name) {
    const char* v = raw_env(name);
    if (!v || !*v) return false;
    return std::strcmp(v, "0") != 0 && std::strcmp(v, "off") != 0 && std::strcmp(v, "false") != 0;
}

/* 默认开启的开关：遇到 0 / off / false / no（首字母 0/o/O/n/N/f/F）关闭。 */
bool default_on_flag(const char* name) {
    const char* v = raw_env(name);
    if (!v || !*v) return true;
    return !(v[0] == '0' || v[0] == 'o' || v[0] == 'O' ||
             v[0] == 'n' || v[0] == 'N' || v[0] == 'f' || v[0] == 'F');
}

/* 默认开启的 0/off 开关（用于 MAQUE_TEX_PRELOAD / MAQUE_MESH_PRELOAD / MAQUE_MORPH_GPU 等）。 */
bool default_on_zero_off(const char* name) {
    const char* v = raw_env(name);
    if (!v || !*v) return true;
    return std::strcmp(v, "0") != 0 && std::strcmp(v, "off") != 0 && std::strcmp(v, "false") != 0;
}

uint64_t u64_env(const char* name, uint64_t def) {
    const char* v = raw_env(name);
    if (!v || !*v) return def;
    char* end = nullptr;
    errno = 0;
    const unsigned long long n = std::strtoull(v, &end, 10);
    if (end == v || errno != 0) return def;
    return (uint64_t)n;
}

int int_env(const char* name, int def) {
    const char* v = raw_env(name);
    return (v && *v) ? std::atoi(v) : def;
}

float float_env(const char* name, float def) {
    const char* v = raw_env(name);
    return (v && *v) ? (float)std::atof(v) : def;
}

}  // namespace

EngineConfig EngineConfig::from_env() {
    EngineConfig c;

    /* 启动、窗口与呈现 */
    c.title = str_env("MAQUE_TITLE");
    c.window_set = set_env_flag("MAQUE_WINDOW");
    c.window = str_env("MAQUE_WINDOW");
    c.window_maximized = truthy_nz("MAQUE_WINDOW_MAXIMIZED");
    c.headless = set_env_flag("MAQUE_HEADLESS");
    c.present = str_env("MAQUE_PRESENT");
    c.render_scale = float_env("MAQUE_RENDER_SCALE", 0.0F);
    c.views = int_env("MAQUE_VIEWS", 0);
    c.safe_area = str_env("MAQUE_SAFE_AREA");
    c.keep_open = truthy_nz("MAQUE_KEEP_OPEN");
    c.window_event_at = str_env("MAQUE_WINDOW_EVENT_AT");

    /* 渲染器插件、抓帧与截图 */
    c.renderer = str_env("MAQUE_RENDERER");
    c.capture_set = set_env_flag("MAQUE_CAPTURE");
    c.capture = str_env("MAQUE_CAPTURE");
    c.capture_wgpu_set = set_env_flag("MAQUE_CAPTURE_WGPU");
    c.capture_wgpu = str_env("MAQUE_CAPTURE_WGPU");
    c.shot_set = set_env_flag("MAQUE_SHOT");
    c.shot = str_env("MAQUE_SHOT");
    c.shot_frame = int_env("MAQUE_SHOT_FRAME", -1);
    c.shot_seq = str_env("MAQUE_SHOT_SEQ");
    c.shot_frames = str_env("MAQUE_SHOT_FRAMES");
    c.shot_every = int_env("MAQUE_SHOT_EVERY", 0);
    c.shot_count = int_env("MAQUE_SHOT_COUNT", 0);

    /* 渲染 / 3D / PBR / 动画 / 文本 / 拾取 */
    if (const char* r3 = raw_env("MAQUE_RENDER3D_INFO")) {
        c.render3d_info_set = true;
        c.render3d_info = (*r3 != '\0' && *r3 != '0');
        c.render3d_info_one = (r3[0] == '1');
    }
    c.msaa = str_env("MAQUE_MSAA");
    c.env_ibl = str_env("MAQUE_ENV_IBL");
    c.morph_gpu = default_on_zero_off("MAQUE_MORPH_GPU");
    c.anim_enabled = default_on_flag("MAQUE_ANIM");
    c.skin_enabled = default_on_flag("MAQUE_SKIN");
    c.morph_enabled = default_on_flag("MAQUE_MORPH");
    c.particles_enabled = default_on_zero_off("MAQUE_PARTICLES");
    c.ui_alpha_mask = default_on_zero_off("MAQUE_UI_ALPHA_MASK");
    c.orbit = str_env("MAQUE_ORBIT");
    c.font = str_env("MAQUE_FONT");
    c.text_dump = str_env("MAQUE_TEXT_DUMP");
    c.pick_info = set_env_flag("MAQUE_PICK_INFO");
    c.lod_bias = float_env("MAQUE_LOD_BIAS", 0.0F);
    c.lod_force = int_env("MAQUE_LOD_FORCE", -1);
    c.lod_info = truthy_nz("MAQUE_LOD_INFO");
    c.weather_enabled = default_on_zero_off("MAQUE_WEATHER");
    c.grass_enabled = default_on_zero_off("MAQUE_GRASS");
    c.csm_debug = truthy_nz("MAQUE_CSM_DEBUG");

    /* 资产挂载、并发预加载与预算 */
    c.mount = str_env("MAQUE_MOUNT");
    c.tex_threads = int_env("MAQUE_TEX_THREADS", 0);
    c.tex_preload = default_on_zero_off("MAQUE_TEX_PRELOAD");
    c.tex_info = set_env_flag("MAQUE_TEX_INFO");
    c.mesh_preload = default_on_zero_off("MAQUE_MESH_PRELOAD");
    c.mesh_info = set_env_flag("MAQUE_MESH_INFO");
    c.scene_instance_limit = int_env("MAQUE_SCENE_INSTANCE_LIMIT", 0);

    /* 模拟循环、回放、快照、校验和与限速 */
    if (const char* mf = raw_env("MAQUE_MAX_FRAMES")) {
        const long v = std::strtol(mf, nullptr, 10);
        if (v > 0) c.max_frames = (uint64_t)v;
    }
    if (const char* sf = raw_env("MAQUE_STOP_FRAME")) {
        const long v = std::strtol(sf, nullptr, 10);
        if (v > 0) c.stop_frame = (uint64_t)v;
    }
    c.pace = str_env("MAQUE_PACE");
    c.replay = str_env("MAQUE_REPLAY");
    c.record_set = set_env_flag("MAQUE_RECORD");
    c.record = str_env("MAQUE_RECORD");
    c.snapshot = str_env("MAQUE_SNAPSHOT");
    c.trail_out = str_env("MAQUE_TRAIL_OUT");
    c.crash_report = str_env("MAQUE_CRASH_REPORT");
    c.checksum = str_env("MAQUE_CHECKSUM");
    c.checksum_info = truthy_word("MAQUE_CHECKSUM_INFO");
    c.checkpoints = truthy_nz("MAQUE_CHECKPOINTS");

    /* 输入模拟 */
    c.sim = str_env("MAQUE_SIM");
    c.sim_click = str_env("MAQUE_SIM_CLICK");
    c.sim_pointer_at = str_env("MAQUE_SIM_POINTER_AT");
    c.sim_touch_at = str_env("MAQUE_SIM_TOUCH_AT");
    c.sim_key_at = str_env("MAQUE_SIM_KEY_AT");

    /* 音频 */
    c.audio = str_env("MAQUE_AUDIO");
    c.audio_device = str_env("MAQUE_AUDIO_DEVICE");
    c.audio_buffer = int_env("MAQUE_AUDIO_BUFFER", 0);
    c.audio_capture = str_env("MAQUE_AUDIO_CAPTURE");

    /* 存储 */
    c.storage = str_env("MAQUE_STORAGE");
    c.uid = str_env("MAQUE_UID");
    c.session = str_env("MAQUE_SESSION");
    c.storage_root = str_env("MAQUE_STORAGE_ROOT");

    /* 控制面、热重载与 Native 脚本 */
    c.inspect = str_env("MAQUE_INSPECT");
    c.inspect_rw = set_env_flag("MAQUE_INSPECT_RW");
    c.control_set = set_env_flag("MAQUE_CONTROL");
    c.control = str_env("MAQUE_CONTROL");
    c.watch = str_env("MAQUE_WATCH");
    c.native_mode = str_env("MAQUE_NATIVE");
    c.native_manifest = str_env("MAQUE_NATIVE_MANIFEST");
    c.native_info = truthy_nz("MAQUE_NATIVE_INFO");

    /* ImGui 调试面板与引擎选项 */
    c.imgui = str_env("MAQUE_IMGUI");
    c.imgui_scale = float_env("MAQUE_IMGUI_SCALE", 0.0F);
    c.imgui_font_size = float_env("MAQUE_IMGUI_FONT_SIZE", 0.0F);
    c.imgui_pointer = str_env("MAQUE_IMGUI_POINTER");
    c.imgui_dump_atlas = str_env("MAQUE_IMGUI_DUMP_ATLAS");
    c.engine_options_file = str_env("MAQUE_ENGINE_OPTIONS_FILE");
    c.engine_options = str_env("MAQUE_ENGINE_OPTIONS");

    /* 性能剖析（Tracy / Linux perf） */
    c.tracy_auto = truthy_nz("MAQUE_TRACY");
    c.tracy_profiler = str_env("MAQUE_TRACY_PROFILER");
    c.tracy_port = str_env("MAQUE_TRACY_PORT");
    c.profile_auto = truthy_word("MAQUE_PROFILE");
    c.profile_dir = str_env("MAQUE_PROFILE_DIR");
    c.profile_perf = str_env("MAQUE_PROFILE_PERF");
    c.profile_freq = u64_env("MAQUE_PROFILE_FREQ", 999);
    c.profile_callgraph = str_env("MAQUE_PROFILE_CALLGRAPH", "fp");
    if (c.profile_callgraph != "fp" && c.profile_callgraph != "dwarf" &&
        c.profile_callgraph != "none" && c.profile_callgraph != "lbr") {
        c.profile_callgraph = "fp";
    }
    c.profile_exclude_kernel = (u64_env("MAQUE_PROFILE_KERNEL", 1) == 0);
    c.profile_start = u64_env("MAQUE_PROFILE_START", 0);
    c.profile_frames = u64_env("MAQUE_PROFILE_FRAMES", 0);
    c.profile_report_on_exit = truthy_nz("MAQUE_PROFILE_REPORT_ON_EXIT");

    /* 诊断追踪开关 */
    c.trace_startup = truthy_nz("MAQUE_TRACE_STARTUP");
    c.trace_stats = truthy_nz("MAQUE_TRACE_STATS");
    c.trace_pace = set_env_flag("MAQUE_TRACE_PACE");
    c.trace_input = set_env_flag("MAQUE_TRACE_INPUT");
    c.trace_hits = truthy_nz("MAQUE_HITS");
    c.trace_ui = set_env_flag("MAQUE_TRACE_UI");
    c.trace_text = set_env_flag("MAQUE_TRACE_TEXT");
    c.trace_canvas = set_env_flag("MAQUE_TRACE_CANVAS");
    c.trace_orbit = set_env_flag("MAQUE_TRACE_ORBIT");
    c.trace_spine = set_env_flag("MAQUE_TRACE_SPINE");
    c.trace_dragonbones = set_env_flag("MAQUE_TRACE_DRAGONBONES");
    c.trace_audio = set_env_flag("MAQUE_TRACE_AUDIO");
    c.trace_physics = set_env_flag("MAQUE_TRACE_PHYSICS");
    c.trace_flatten = truthy_nz("MAQUE_TRACE_FLATTEN");

    return c;
}

}  // namespace maque::rt
