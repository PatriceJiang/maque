/* 引擎统一配置（EngineConfig）：
 * 把原本散落在 26 个 runtime 源文件、130+ 处的 std::getenv("MAQUE_*") 收口到单一类型安全结构。
 *
 * 约定：
 *   · 每个 Engine 实例在 setup() 开头通过 EngineConfig::from_env() 一次性解析，热路径零 getenv；
 *   · 所有既有 MAQUE_* 环境变量名、默认值与开关语义（0/off/false 等）100% 向后兼容；
 *   · 嵌入宿主未来可直接构造/修改 EngineConfig，无需改写进程全局环境。 */
#pragma once

#include <cstdint>
#include <string>

namespace maque::rt {

struct EngineConfig {
    /* ---- 启动、窗口与呈现 ---- */
    std::string title;                   /* MAQUE_TITLE */
    std::string window;                  /* MAQUE_WINDOW ("WxH" / "0x0") */
    bool        window_set = false;      /* MAQUE_WINDOW != nullptr */
    bool        window_maximized = false;/* MAQUE_WINDOW_MAXIMIZED (!= '0') */
    bool        headless = false;        /* MAQUE_HEADLESS != nullptr */
    std::string present;                 /* MAQUE_PRESENT ("auto"|"wgpu"|"sdl"|"off"|...) */
    float       render_scale = 0.0F;     /* MAQUE_RENDER_SCALE (>0 生效) */
    int         views = 0;               /* MAQUE_VIEWS (>0 生效) */
    std::string safe_area;               /* MAQUE_SAFE_AREA ("l,t,r,b") */
    bool        keep_open = false;       /* MAQUE_KEEP_OPEN */
    std::string window_event_at;         /* MAQUE_WINDOW_EVENT_AT */

    /* ---- 渲染器插件、抓帧与截图 ---- */
    std::string renderer;                /* MAQUE_RENDERER */
    std::string capture;                 /* MAQUE_CAPTURE (SDL 后台抓帧前缀) */
    bool        capture_set = false;     /* MAQUE_CAPTURE != nullptr */
    std::string capture_wgpu;            /* MAQUE_CAPTURE_WGPU (直呈交换链抓帧前缀) */
    bool        capture_wgpu_set = false;/* MAQUE_CAPTURE_WGPU != nullptr */
    std::string shot;                    /* MAQUE_SHOT */
    bool        shot_set = false;        /* MAQUE_SHOT != nullptr */
    int         shot_frame = -1;         /* MAQUE_SHOT_FRAME (-1 = 未设) */
    std::string shot_seq;                /* MAQUE_SHOT_SEQ */
    std::string shot_frames;             /* MAQUE_SHOT_FRAMES */
    int         shot_every = 0;          /* MAQUE_SHOT_EVERY */
    int         shot_count = 0;          /* MAQUE_SHOT_COUNT */

    /* ---- 渲染 / 3D / PBR / 动画 / 文本 / 拾取 ---- */
    bool        render3d_info = false;       /* MAQUE_RENDER3D_INFO 非空且 != '0' */
    bool        render3d_info_set = false;   /* MAQUE_RENDER3D_INFO != nullptr */
    bool        render3d_info_one = false;   /* MAQUE_RENDER3D_INFO[0] == '1' */
    std::string msaa;                        /* MAQUE_MSAA */
    std::string env_ibl;                     /* MAQUE_ENV_IBL */
    bool        morph_gpu = true;            /* MAQUE_MORPH_GPU (0/off 关闭) */
    bool        anim_enabled = true;         /* MAQUE_ANIM */
    bool        skin_enabled = true;         /* MAQUE_SKIN */
    bool        morph_enabled = true;        /* MAQUE_MORPH */
    bool        particles_enabled = true;    /* MAQUE_PARTICLES */
    bool        ui_alpha_mask = true;        /* MAQUE_UI_ALPHA_MASK */
    std::string orbit;                       /* MAQUE_ORBIT ("yaw,pitch,dist") */
    std::string font;                        /* MAQUE_FONT */
    std::string text_dump;                   /* MAQUE_TEXT_DUMP */
    bool        pick_info = false;           /* MAQUE_PICK_INFO */
    /* ---- plans/39：LOD / 天气 / 3D 草地 / CSM 调试 ---- */
    float       lod_bias = 0.0F;             /* MAQUE_LOD_BIAS */
    int         lod_force = -1;              /* MAQUE_LOD_FORCE (-1 = 自动) */
    bool        lod_info = false;            /* MAQUE_LOD_INFO */
    bool        weather_enabled = true;      /* MAQUE_WEATHER (0/off 关闭) */
    bool        grass_enabled = true;        /* MAQUE_GRASS (0/off 关闭) */
    bool        csm_debug = false;           /* MAQUE_CSM_DEBUG */

    /* ---- 资产挂载、并发预加载与预算 ---- */
    std::string mount;                       /* MAQUE_MOUNT */
    int         tex_threads = 0;             /* MAQUE_TEX_THREADS (0 = 自动) */
    bool        tex_preload = true;          /* MAQUE_TEX_PRELOAD (0/off 关闭) */
    bool        tex_info = false;            /* MAQUE_TEX_INFO */
    bool        mesh_preload = true;         /* MAQUE_MESH_PRELOAD (0/off 关闭) */
    bool        mesh_info = false;           /* MAQUE_MESH_INFO */
    int         scene_instance_limit = 0;    /* MAQUE_SCENE_INSTANCE_LIMIT (0 = 默认) */

    /* ---- 模拟循环、回放、快照、校验和与限速 ---- */
    uint64_t    max_frames = 0;              /* MAQUE_MAX_FRAMES */
    uint64_t    stop_frame = 0;              /* MAQUE_STOP_FRAME */
    std::string pace;                        /* MAQUE_PACE ("0"|"off"|"1"|"on") */
    std::string replay;                      /* MAQUE_REPLAY */
    std::string record;                      /* MAQUE_RECORD */
    bool        record_set = false;          /* MAQUE_RECORD != nullptr */
    std::string snapshot;                    /* MAQUE_SNAPSHOT */
    std::string trail_out;                   /* MAQUE_TRAIL_OUT */
    std::string crash_report;                /* MAQUE_CRASH_REPORT */
    std::string checksum;                    /* MAQUE_CHECKSUM */
    bool        checksum_info = false;       /* MAQUE_CHECKSUM_INFO */
    bool        checkpoints = false;         /* MAQUE_CHECKPOINTS */

    /* ---- 输入模拟 ---- */
    std::string sim;                         /* MAQUE_SIM */
    std::string sim_click;                   /* MAQUE_SIM_CLICK */
    std::string sim_pointer_at;              /* MAQUE_SIM_POINTER_AT */
    std::string sim_touch_at;                /* MAQUE_SIM_TOUCH_AT */
    std::string sim_key_at;                  /* MAQUE_SIM_KEY_AT */

    /* ---- 音频 ---- */
    std::string audio;                       /* MAQUE_AUDIO */
    std::string audio_device;                /* MAQUE_AUDIO_DEVICE */
    int         audio_buffer = 0;            /* MAQUE_AUDIO_BUFFER */
    std::string audio_capture;               /* MAQUE_AUDIO_CAPTURE */

    /* ---- 存储 ---- */
    std::string storage;                     /* MAQUE_STORAGE */
    std::string uid;                         /* MAQUE_UID */
    std::string session;                     /* MAQUE_SESSION */
    std::string storage_root;                /* MAQUE_STORAGE_ROOT */

    /* ---- 控制面、热重载与 Native 脚本 ---- */
    std::string inspect;                     /* MAQUE_INSPECT */
    bool        inspect_rw = false;          /* MAQUE_INSPECT_RW */
    std::string control;                     /* MAQUE_CONTROL */
    bool        control_set = false;         /* MAQUE_CONTROL != nullptr */
    std::string watch;                       /* MAQUE_WATCH */
    std::string native_mode;                 /* MAQUE_NATIVE */
    std::string native_manifest;             /* MAQUE_NATIVE_MANIFEST */
    bool        native_info = false;         /* MAQUE_NATIVE_INFO */

    /* ---- ImGui 调试面板与引擎选项 ---- */
    std::string imgui;                       /* MAQUE_IMGUI */
    float       imgui_scale = 0.0F;          /* MAQUE_IMGUI_SCALE */
    float       imgui_font_size = 0.0F;      /* MAQUE_IMGUI_FONT_SIZE */
    std::string imgui_pointer;               /* MAQUE_IMGUI_POINTER */
    std::string imgui_dump_atlas;            /* MAQUE_IMGUI_DUMP_ATLAS */
    std::string engine_options_file;         /* MAQUE_ENGINE_OPTIONS_FILE */
    std::string engine_options;              /* MAQUE_ENGINE_OPTIONS */

    /* ---- 性能剖析（Tracy / Linux perf）---- */
    bool        tracy_auto = false;          /* MAQUE_TRACY */
    std::string tracy_profiler;              /* MAQUE_TRACY_PROFILER */
    std::string tracy_port;                  /* MAQUE_TRACY_PORT */
    bool        profile_auto = false;        /* MAQUE_PROFILE */
    std::string profile_dir;                 /* MAQUE_PROFILE_DIR */
    std::string profile_perf;                /* MAQUE_PROFILE_PERF */
    uint64_t    profile_freq = 999;          /* MAQUE_PROFILE_FREQ */
    std::string profile_callgraph = "fp";    /* MAQUE_PROFILE_CALLGRAPH */
    bool        profile_exclude_kernel = false; /* MAQUE_PROFILE_KERNEL == 0 */
    uint64_t    profile_start = 0;           /* MAQUE_PROFILE_START */
    uint64_t    profile_frames = 0;          /* MAQUE_PROFILE_FRAMES */
    bool        profile_report_on_exit = false; /* MAQUE_PROFILE_REPORT_ON_EXIT */

    /* ---- 诊断追踪开关（热路径零 getenv）---- */
    bool trace_startup = false;              /* MAQUE_TRACE_STARTUP */
    bool trace_stats = false;                /* MAQUE_TRACE_STATS */
    bool trace_pace = false;                 /* MAQUE_TRACE_PACE */
    bool trace_input = false;                /* MAQUE_TRACE_INPUT */
    bool trace_hits = false;                 /* MAQUE_HITS */
    bool trace_ui = false;                   /* MAQUE_TRACE_UI */
    bool trace_text = false;                 /* MAQUE_TRACE_TEXT */
    bool trace_canvas = false;               /* MAQUE_TRACE_CANVAS */
    bool trace_orbit = false;                /* MAQUE_TRACE_ORBIT */
    bool trace_spine = false;                /* MAQUE_TRACE_SPINE */
    bool trace_dragonbones = false;          /* MAQUE_TRACE_DRAGONBONES */
    bool trace_audio = false;                /* MAQUE_TRACE_AUDIO */
    bool trace_physics = false;              /* MAQUE_TRACE_PHYSICS */
    bool trace_flatten = false;              /* MAQUE_TRACE_FLATTEN */

    /* 从当前进程环境变量一次性构建完整配置。 */
    static EngineConfig from_env();
};

}  // namespace maque::rt
