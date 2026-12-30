/* Engine：运行时组合根（设备/VFS/脚本/场景/资源缓存/渲染目标）。
 * 各子系统的数据结构定义已按关注点拆出至 state/{anim,systems,physics,script,assets,render}_state.h
 * 与 engine/config.h；本文件只保留组合根成员与方法声明。 */
#pragma once

#include "runtime_scene.h"
#include "runtime_math3d.h"
#include "engine/config.h"
#include "state/anim_state.h"
#include "state/systems_state.h"
#include "state/physics_state.h"
#include "state/script_state.h"
#include "state/assets_state.h"
#include "state/render_state.h"
#include "state/model_state.h"

namespace maque::rt {

/* 启动期资源加载并行度（0/未设 = auto，1 = 关闭；MAQUE_TEX_THREADS 覆盖）。
 * 只用于 **装配期** decode/mip，模拟帧内仍单线程（确定性，docs/10）。 */
int asset_worker_count(int override_threads = 0);

struct Engine {
    /* 兼容性别名：原有 Engine::Xxx 用法无需逐文件改写，同时允许子模块单独包含 state/*.h。 */
    using ModulePackage            = maque::rt::ModulePackage;
    using Ball                     = maque::rt::PhysicsBall;
    using NodeHandler              = maque::rt::NodeHandler;
    using MsgListener              = maque::rt::MsgListener;
    using PhysicsJointBinding      = maque::rt::PhysicsJointBinding;
    using PhysicsAreaOverlap       = maque::rt::PhysicsAreaOverlap;
    using Physics3dContactEntities = maque::rt::Physics3dContactEntities;
    using Physics3dLastHit         = maque::rt::Physics3dLastHit;
    using ImguiFakePointer         = maque::rt::ImguiFakePointer;
    using FontEntry                = maque::rt::FontEntry;
    using FontAtlas                = maque::rt::FontAtlas;
    using TextCacheKey             = maque::rt::TextCacheKey;
    using TextCacheEntry           = maque::rt::TextCacheEntry;
    using PendingQuad              = maque::rt::PendingQuad;
    using InstanceOp               = maque::rt::InstanceOp;
    using AudioPrevPos             = maque::rt::AudioPrevPos;
    using RenderTextureState       = maque::rt::RenderTextureState;
    using CameraCaptureRequest     = maque::rt::CameraCaptureRequest;
    using PrimitiveKey             = maque::rt::PrimitiveKey;
    using ParticleField            = maque::rt::ParticleField;
    using MeshStats                = maque::rt::MeshStats;
    using MeshBounds               = maque::rt::MeshBounds;
    using UploadedMesh             = maque::rt::UploadedMesh;
    using ModelRuntime             = maque::rt::ModelRuntime;
    using ModelInstanceRuntime     = maque::rt::ModelInstanceRuntime;
    using GltfGpuModel             = maque::rt::GltfGpuModel;
    using GltfEntityState          = maque::rt::GltfEntityState;
    using LoadedShaderPass         = maque::rt::LoadedShaderPass;
    using ShaderGraphBuffer        = maque::rt::ShaderGraphBuffer;
    using ShaderGraphPass          = maque::rt::ShaderGraphPass;
    using LoadedShaderGraph        = maque::rt::LoadedShaderGraph;
    using OrbitTouch               = maque::rt::OrbitTouch;
    using PickHit                  = maque::rt::PickHit;

    /* ---- 统一配置与核心设备/模块句柄 ---- */
    EngineConfig          cfg;                    // 统一启动/运行配置（setup 开头一次性从环境解析）
    mq_host*              host = nullptr;         // 模块宿主（加载渲染插件）
    const mq_renderer_v4* rapi = nullptr;         // 渲染器插件接口
    void*                 rself = nullptr;        // 渲染器实例
    mq_vfs*               vfs = nullptr;
    mq_reflect_ctx*       reflect = nullptr;      // per-instance
    mq_obs_ctx*           obs = nullptr;          // 可观测（事件/指标）
    mq_control*           control = nullptr;      // 控制平面（JSON-RPC）
    mq_control_server*    ctl_server = nullptr;   // 控制端点（inspector attach；plans/17 §3）
    mq_platform*          platform = nullptr;     // 窗口/设备输入（headless 时 dummy）
    mq_input*             input = nullptr;        // 确定性输入流（录制/回放）
    mq_watcher*           watcher = nullptr;      // 资源热重载监视（docs/08）
    mq_storage*           storage = nullptr;      // 键值存储（docs/25）

    /* ---- 脚本总线、常驻覆盖层/全局脚本与 docs/34 模块包 ---- */
    mq_script_bus*           bus = nullptr;
    mq_script_vm*            vm = nullptr;
    std::vector<std::string> script_paths;
    std::vector<uint64_t>    script_hashes;
    mq_script_bus*           overlay_bus = nullptr;
    std::string              overlay_rel, overlay_abs;
    uint64_t                 overlay_hash = 0;
    mq_script_bus*           global_bus = nullptr;
    std::string              global_rel, global_abs;
    uint64_t                 global_hash = 0;
    std::map<std::string, double>      global_nums;
    std::map<std::string, std::string> global_texts;
    std::string              global_ret;
    std::string              script_path;
    uint64_t                 script_hash = 0;
    ModulePackage            module_pkg;
    mq_script_vm*            module_vm = nullptr;
    mq_script_instance*      active_script_instance = nullptr;
    mq_script_instance*      global_script_instance = nullptr;
    mq_script_instance*      overlay_script_instance = nullptr;
    std::deque<std::string>  module_src_pool;
    std::deque<std::string>  module_resolved_pool;
    uint32_t                 module_errors = 0;
    std::string              script_ret;
    std::unordered_map<int, std::vector<NodeHandler>> node_events;
    std::vector<MsgListener> msg_listeners;
    int                      msg_next_id = 1;
    int                      msg_depth = 0;
    int                      next_vm_id = 1;
    /* 脚本组件句柄指针缓存纪元（任意组件/节点销毁或重建均递增，保证零 UAF）。 */
    uint64_t                 comp_storage_epoch = 1;

    /* ---- 帧回读、快照与检查点 ---- */
    std::vector<uint8_t>      frame_pixels;
    int                       frame_w = 0, frame_h = 0;
    bool                      frame_capture_requested = false;
    bool                      inspect_read_only = true;
    mq_snapshot_pool*         snaps = nullptr;
    mq_snapshot*              snap_last = nullptr;
    mq_snapshot*              snap_manual = nullptr;
    std::vector<mq_snapshot*> checkpoints;
    uint32_t                  cp_cursor = 0;
    uint32_t                  cp_interval = 30;
    uint32_t                  cp_count = 8;
    bool                      cp_active = false;

    /* ---- 场景路径、截图、校验和与主循环控制 ---- */
    std::string      scn_vfs_path;
    std::string      scn_full_path;
    std::string      scn_dir;
    std::string      shot_path;
    int              shot_frame = 1;
    std::string      shot_seq;
    std::vector<int> shot_list;
    int              shot_every = 0;
    int              shot_count = 0;
    int              shots_taken = 0;
    int              shot_last_frame = -1;
    uint32_t         reloads = 0;
    uint64_t         frame = 0;
    uint64_t         last_checksum = 0;
    std::vector<std::pair<uint64_t, uint64_t>> trail;
    bool             checksum_checked = false;
    bool             checksum_track = false;
    bool             window = false;
    bool             pace_wall_clock = false;
    bool             trace_hits = false;
    bool             keep_open = false;
    bool             director_paused = false;
    uint64_t         script_frames = 0;
    uint64_t         stop_frame = 0;
    bool             frames_capped = false;
    std::string      frames_dir;
    std::string      name;
    std::string      pending_scene;
    uint32_t         rng = 0;
    bool             quit = false;
    float            bg[4] = { 0.06f, 0.06f, 0.09f, 1.0f };

    /* ---- Tracy 与 Linux perf 性能剖析 ---- */
    bool     tracy_env_checked = false;
    bool     tracy_f3_held = false;
    bool     tracy_gui_launched = false;
    bool     profile_env_checked = false;
    bool     profile_armed = false;
    bool     profile_auto_started = false;
    bool     profile_f5_held = false;
    uint64_t profile_auto_start_frame = 0;
    uint64_t profile_stop_frame = 0;

    /* ---- 输入、画布、模拟器与窗口/渲染目标 ---- */
    int                 hover = -1;
    int                 capture = -1;
    float               mouse_x = 0, mouse_y = 0;
    float               wheel_dx = 0, wheel_dy = 0;
    const mq_input_event* ev = nullptr;
    int                 last_ev_target = -1;
    bool                pointer_lock_requested = false;
    bool                pointer_locked = false;
    mq_canvas_metrics   canvas{};
    float               canvas_safe[4] = { 0, 0, 0, 0 };
    int                 canvas_entity = -1;
    bool                canvas_active = false;
    bool                canvas_use_dpi = true;
    bool                canvas_design_warned = false;
    mq_sim*             sim = nullptr;
    bool                sim_active = false;
    std::string         sim_path;
    int                 W = 0, H = 0, nviews = 1, TW = 0, TH = 0;
    float               render_scale_req = 1.0F;
    float               ss = 1.0F;
    bool                window_intent = false;
    int                 win_last_w = 0, win_last_h = 0;
    int                 drawable_last_w = 0, drawable_last_h = 0;
    int                 win_w = 0, win_h = 0;
    std::vector<mq_renderer_view> views;

    /* ---- 玩法子系统、2D/3D 物理与导航 ---- */
    SystemsRuntime systems;
    std::vector<Ball> balls;
    mq_physics_world* physics = nullptr;
    mq_nav_world*     nav = nullptr;
    std::vector<std::pair<int, mq_physics_body>> physics_role_bodies;
    std::vector<PhysicsJointBinding>  physics_role_joints;
    std::vector<PhysicsAreaOverlap>   physics_area_overlaps;
    uint32_t                          physics_features = 0;
    bool                              physics_stepped_frame = false;
    std::vector<std::pair<int, int>>  contact_entities;
    bool                              contacts_dirty = false;
    mq_physics3d_world*               physics3d = nullptr;
    uint32_t                          physics3d_features = 0;
    bool                              physics3d_stepped_frame = false;
    std::vector<std::pair<int, mq_physics3d_body>> physics3d_role_bodies;
    std::vector<Physics3dContactEntities>          physics3d_contacts;
    bool                                           physics3d_contacts_dirty = true;
    Physics3dLastHit                               physics3d_last_hit;

    /* ---- 2D 骨骼动画（Spine / DragonBones）---- */
    SpineRuntime       spine_rt;
    int                spine_event_depth = 0;
    DragonBonesRuntime dragonbones_rt;

    /* ---- 引擎侧 ImGui 调试面板、统计与直呈 ---- */
    bool     imgui_on = false;
    bool     imgui_stats = false;
    bool     imgui_inited = false;
    int      imgui_tex = -1;
    uint32_t imgui_tex_gen = 0;
    uint64_t imgui_frames = 0;
    int      imgui_last_cmds = 0;
    std::vector<mq_renderer_mesh> imgui_meshes;
    std::vector<float>            imgui_pos, imgui_uv, imgui_col;
    std::vector<uint32_t>         imgui_idx;
    std::vector<mq_imgui_cmd>     imgui_cmds;
    std::unordered_map<std::string, std::string>        imgui_text;
    std::unordered_map<std::string, std::vector<float>> imgui_plots;
    std::vector<std::string>                            imgui_id_stack;
    bool     imgui_demo = false;
    float    imgui_ptr_x = 0, imgui_ptr_y = 0;
    bool     imgui_ptr_down = false;
    bool     imgui_env_checked = false;
    bool     imgui_frame_active = false;
    bool     imgui_f2_held = false;
    float    imgui_ui_scale = 1.0F;
    float    imgui_pixel_scale = 1.0F;
    float    imgui_effective_factor = 1.0F;
    bool     imgui_pending_up = false;
    float    imgui_content_scale = 1.0F;
    int      imgui_screen_w = 0, imgui_screen_h = 0;
    float    imgui_title_size = 0.0F;
    float    imgui_body_size = 0.0F;
    float    imgui_panel_w = 0, imgui_panel_h = 0;
    std::vector<ImguiFakePointer> imgui_fake_ptr;
    bool     imgui_fake_parsed = false;
    float    stat_logic_ms = 0, stat_render_ms = 0, stat_present_ms = 0, stat_fps = 0;
    int      stat_calls = 0, stat_ui_calls = 0, stat_3d_calls = 0;
    int      stat_tris = 0, stat_verts = 0;
    uint64_t stat_vram_bytes = 0;
    uint64_t idle_render_hash = 0;
    uint32_t idle_render_frames = 0;
    uint64_t scene_visual_hash_value = 0;
    bool     scene_visual_unchanged = false;
    bool     stat_window_sized = false;
    bool     imgui_backend = false;
    bool     direct_present = false;
    bool     direct_requested = false;
    void*    direct_window_handle = nullptr;
    std::chrono::steady_clock::time_point stat_t0{};

    /* ---- 文本渲染与字形图集缓存 ---- */
    mq_font*    font = nullptr;
    std::string font_path;
    std::vector<FontEntry>                    fonts;
    std::vector<FontAtlas>                    font_atlases;
    std::unordered_map<uint64_t, TextCacheEntry> text_layout_cache;
    std::vector<PendingQuad>                  pending_quads;
    std::vector<mq_renderer_mask>             ui_masks;
    std::vector<int>                          retired_textures;

    /* ---- 场景树与嵌套场景实例表（docs/32）---- */
    const mq_type_desc*    scene_type = nullptr;
    bool                   has_ui_components = false;
    bool                   has_anim_components = false;
    bool                   has_audio_components = false;
    Scene                  scene_store;
    std::unique_ptr<Scene> scene_owned;
    Scene*                 scene = &scene_store;
    std::map<int, std::unique_ptr<SceneInstanceRuntime>> instances;
    int                             next_instance_id = 1;
    std::unordered_map<int, int>    entity_instance;
    std::vector<std::string>        scene_chain;
    SceneInstanceRuntime*           active_instance = nullptr;
    bool                            in_overlay = false;
    bool                            in_global = false;
    int                             building_instance = 0;
    std::string                     building_base;
    std::vector<InstanceOp>         instance_ops;
    std::string                     scene_last_error;
    std::unordered_set<std::string> instance_warned;
    int                             instance_limit = 256;

    /* ---- 纹理、材质、环境图与音频缓存 ---- */
    std::unordered_map<std::string, int>                          tex_cache;
    std::unordered_map<std::string, std::pair<int32_t, int32_t>>  tex_size_cache;
    std::unordered_map<std::string, std::pair<int32_t, int32_t>>  env_tex_cache;
    std::unordered_map<std::string, std::pair<int32_t, int32_t>>  env_cube_cache;
    std::unordered_map<std::string, scn::SpriteMaterial>          material_cache;
    mq_audio*                                                     audio = nullptr;
    std::unordered_map<std::string, mq_audio_clip*>               audio_clips;
    float                                                         last_listener_master = 1.0F;
    std::unordered_map<int, AudioPrevPos>                         audio_prev_pos;
    float                                                         audio_prev_dt = 0.0F;
    std::FILE*                                                    audio_cap = nullptr;
    std::string                                                   audio_cap_path;
    uint64_t                                                      audio_cap_frames = 0;
    uint32_t                                                      audio_cap_rate = 48000;
    uint32_t                                                      audio_cap_channels = 2;
    double                                                        audio_cap_frac = 0.0;
    std::vector<float>                                            audio_cap_buf;

    /* ---- RenderTexture、3D 网格/图元、glTF 与 Shader 图 ---- */
    std::vector<RenderTextureState>               render_textures;
    std::vector<CameraCaptureRequest>             camera_captures;
    bool                                          has_3d = false;
    int32_t                                       cube_mesh = -1;
    std::map<PrimitiveKey, int32_t>               primitive_meshes;
    bool                                          primitive_cap_warned = false;
    /* 运行时程序化网格（host.mesh_upload）：句柄 → GPU 网格/AABB/统计；随场景资源一起清空。 */
    std::unordered_map<int32_t, UploadedMesh>     uploaded_meshes;
    int32_t                                       next_uploaded_mesh = 1;   /* 单调递增，场景重载不回退 */
    /* 批量上传网格的实体级 morph 权重覆盖（entity → 1..8 权重）；mesh_morph_set 写入，切场景清空。 */
    std::unordered_map<int32_t, std::vector<float>> uploaded_morph_weights;
    std::unordered_map<int, ParticleField>        particle_fields;
    std::unordered_map<std::string, int32_t>      mesh_cache;
    std::unordered_map<int32_t, MeshStats>        mesh_stats;
    std::unordered_map<std::string, MeshBounds>   mesh_bounds;
    /* MQM v1 运行时模型（model.* 脚本 API）：句柄表、实例表与节点归属；切场景一起清空。
     * 模型不序列化；句柄单调不回退（旧句柄切场景后失效且不会别名到新模型）。 */
    std::unordered_map<int32_t, ModelRuntime>         model_registry;
    int32_t                                           next_model_handle = 1;
    std::unordered_map<int32_t, ModelInstanceRuntime> model_instances;      /* 根实体 id → 实例 */
    std::unordered_map<int32_t, int32_t>              model_entity_root;     /* 模型任意节点 id → 根实体 id */
    std::string                                       model_last_error;
    std::unordered_map<std::string, GltfGpuModel> gltf_models;
    std::unordered_map<int, GltfEntityState>      gltf_states;
    bool                                          gltf_dynamic = false;
    std::unordered_map<std::string, GClip>        gclips;
    std::unordered_map<std::string, Skeleton>     skeletons;
    std::unordered_map<std::string, MorphMesh>    morph_meshes;
    std::unordered_map<std::string, int32_t>      mesh_layout;
    std::unordered_map<int, AnimPose>             anim_pose;
    std::unordered_map<int, std::vector<float>>   morph_weight_override;
    std::unordered_map<int, std::string>          entity_morph_mesh;
    std::unordered_map<std::string, int>          entity_by_name;
    std::vector<std::vector<float>>               skin_palettes;
    std::unordered_set<std::string>               gltf_warned;
    bool    anim_enabled = true;
    bool    skin_enabled = true;
    bool    morph_enabled = true;
    bool    morph_gpu = false;
    int32_t caps_morph_max_targets = 0;
    bool    render3d_info = false;
    bool    gltf_env_read = false;
    bool    gltf_frame_info = false;
    bool    gltf_anim_info = false;
    bool                                          has_shader_pass = false;
    std::vector<LoadedShaderPass>                 loaded_shader_passes;
    bool                                          has_shader_graph = false;
    std::vector<LoadedShaderGraph>                loaded_shader_graphs;
    std::vector<mq_renderer_shader_graph_pass>    graph_sprite_stage_scratch;
    uint64_t                                      shader_graph_swap_frame = ~0ull;
    bool                                          shift_down = false;

    /* ---- OrbitControls、F4 引擎选项与 3D 拾取 ---- */
    bool       orbit_enabled = false;
    bool       orbit_dragging = false;
    bool       orbit_panning = false;
    bool       orbit_inited = false;
    bool       orbit_controls = true;
    float      orbit_yaw = 0.0F, orbit_pitch = 0.3F, orbit_dist = 1.0F;
    float      orbit_target[3] = { 0.0F, 0.0F, 0.0F };
    float      orbit_fov_y = 45.0F;
    float      orbit_last_x = 0.0F, orbit_last_y = 0.0F;
    float      orbit_pan_last_x = 0.0F, orbit_pan_last_y = 0.0F;
    OrbitTouch orbit_touches[10];
    int        orbit_touch_count = 0;
    float      orbit_touch_dist = 0.0F;
    float      orbit_touch_mid_x = 0.0F, orbit_touch_mid_y = 0.0F;

    bool  opt_panel = false;
    bool  opt_f4_held = false;
    bool  opt_opened_imgui = false;
    float opt_render_factor = 1.0F;
    float opt_imgui_factor = 1.0F;
    bool  render_factor_apply_pending = false;
    bool  imgui_rescale_pending = false;
    int   scene3d_tex = -1;
    int   scene3d_w = 0, scene3d_h = 0;
    bool  scene3d_low_active = false;
    int   opt_msaa = 0;
    int   opt_rt_msaa = 0;
    bool  msaa_env_loaded = false;
    bool  msaa_env_set = false;
    int   msaa_env_value = 0;
    int   opt_render_mode = 0;
    bool  opt_3d_enabled = true;
    bool  opt_csm_debug = false;
    /* ---- plans/39：动态天气 / GPU 3D 草地交互 / LOD 历史 / 3D 剔除统计 ---- */
    WeatherState                                   weather_rt{};
    std::array<mq_renderer_grass_interactor, 8>    grass_interactors{};
    std::unordered_map<int, int>                   lod_prev_level;
    mq_renderer_cull_stats                         last_3d_stats{};
    bool                                           has_grass_fields = false;
    bool  opt_2d_enabled = true;
    bool  opt_sun_enabled = true;
    float opt_sun_intensity = 1.1F;
    float opt_sun_dir[3] = { 0.35F, -0.85F, -0.4F };
    bool  opt_cam_override = false;
    float opt_cam_near = 0.1F, opt_cam_far = 100.0F;
    bool  opt_post_enabled = false;
    int   opt_post_tonemap = 0;
    float opt_post_exposure = 1.0F;
    bool  opt_post_bloom = false;
    float opt_post_bloom_intensity = 0.85F;
    float opt_post_bloom_threshold = 0.62F;
    float opt_post_bloom_radius = 0.018F;
    bool  opt_post_vignette = false;
    float opt_post_vignette_intensity = 0.55F;
    bool  opt_post_chromatic = false;
    float opt_post_chromatic_strength = 0.0022F;
    bool  opt_post_grade = false;
    float opt_post_saturation = 1.0F;
    float opt_post_contrast = 1.0F;
    float opt_post_grayscale = 0.0F;
    bool  opt_post_include_2d = false;
    int   opt_last_msaa = 0;
    int   opt_last_rt_total = 0;
    int   opt_last_rt_msaa4 = 0;
    bool  opt_last_sun = false;
    float opt_last_near = 0.1F, opt_last_far = 100.0F;
    bool  opt_env_parsed = false;

    PickHit          cast_last;
    bool             pick_cam_valid = false;
    float            pick_view[16] = {};
    float            pick_proj[16] = {};
    float            pick_viewport[4] = {};
    int              pick_tw = 0, pick_th = 0;
    std::vector<int> pick_scratch;

    /* ==================== 成员方法声明 ==================== */
    uint32_t next_rng() { rng = rng * 1664525u + 1013904223u; return rng; }

    /* 生命周期、主循环与帧步进 */
    bool setup(const std::string& scn_path, const char* renderer_override);
    void teardown();
    void main_loop(const std::string& frames_dir, const std::string& name);
    void step_frame(bool render_frame = true);
    bool run_frames(uint64_t n);
    bool load_scene_into(const std::string& scn_path);
    void note_component(const mq_type_desc* d);
    void write_seq_shot(const std::vector<uint8_t>& px, int tw, int th);
    uint64_t compute_scene_visual_hash() const;

    /* 画布、窗口、存储、输入模拟 */
    void canvas_setup();
    void canvas_resolve();
    void storage_setup();
    void resolve_render_scale();
    void rebuild_render_target();
    void update_main_views();
    void sync_window_size(int32_t log_w, int32_t log_h);
    void window_event_hooks();
    void sim_setup();
    void sim_feed(uint64_t frame);

    /* 性能剖析 */
    void tracy_tick();
    void tracy_start(const char* why);
    void tracy_launch_gui();
    void memory_sample();
    void profile_tick();
    bool profile_start(const maque::profile::Options& opts, std::string* error);
    bool profile_stop(bool report, std::string* error, int timeout_ms = 5000);
    void profile_shutdown();
    void profile_toggle();
    std::string profile_context_json() const;

    /* 脚本、事件总线、场景实例与热重载 */
    int  script_slot_for_handler(const char* handler) const;
    void purge_node_handlers(int instance, int slot, mq_script_vm* fresh, mq_script_bus* bus, bool single_vm);
    int  install_message_shim(mq_script_vm* vm, const char* lang);
    void bind_components(mq_script_vm* vm);
    void clear_msg_listeners(int instance);
    void clear_msg_listeners_slot(int instance, int slot);
    int  msg_publish_internal(const std::string& bus, const std::string& subject,
                              const std::string& event, double a, double b, double c);
    SceneInstanceRuntime* instance_at(int id);
    SceneInstanceRuntime* instance_of_entity(int entity);
    SceneInstanceRuntime* instance_by_attach(int entity);
    int   create_instance(int parent, int attach, const std::string& vfs_source, int forced_id = -1);
    bool  entity_in_instance_subtree(int instance, int entity) const;
    void  reset_instances();
    bool  build_instance(SceneInstanceRuntime& inst, int depth);
    bool  load_instance_scripts(SceneInstanceRuntime& inst, std::vector<std::string> rels, bool is_root);
    mq_script_vm* make_script_vm(const char* lang, const std::string& source_path);
    int   native_resolve(const std::string& source_path, char* out, int cap);
    bool  detect_package();
    bool  ensure_module_vm();
    bool  load_module_scripts(SceneInstanceRuntime& inst, const std::vector<std::string>& rels, bool is_root);
    int   call_module_event(mq_script_instance* instance, const char* name,
                            double a, double b, double c, const char* text);
    void  destroy_module_instances(SceneInstanceRuntime& inst);
    void  shutdown_module_vm();
    void  collect_instance_preorder(int id, std::vector<int>& out, bool skip_paused = false) const;
    void  collect_instance_postorder(int id, std::vector<int>& out) const;
    int   call_instance_event(SceneInstanceRuntime& inst, const char* name, double a, double b, double c, const char* text);
    int   call_overlay_event(const char* name, double a, double b, double c, const char* text);
    int   call_global_event(const char* name, double a, double b, double c, const char* text);
    int   dispatch_instance_on_start(int id);
    int   dispatch_instance_on_destroy(int id);
    void  gc_all_instance_scripts();
    uint32_t instance_script_errors() const;
    void  apply_instance_ops();
    void  destroy_instance_content(SceneInstanceRuntime& inst, bool fire_destroy);
    void  prune_destroyed_instances(int keep_id = -1);
    bool  resolve_instance_path(const std::string& rel, const std::string& base, std::string& out_vfs) const;
    bool  reload_instance_script(int instance_id, const std::string& rel);
    void  rebase_instance_assets(int instance_id);
    void  ensure_instance_component(int shell, int instance_id);
    std::string serialized_instance_source(const SceneInstanceRuntime& inst);
    void  encode_instances(SnapshotWriter& w) const;
    int   restore_instances(const uint8_t* data, size_t n, size_t& off);
    uint64_t instance_checksum() const;
    bool  reload_script(std::string* err = nullptr, const std::string* only = nullptr);
    bool  ensure_overlay_script(const std::string& rel);
    void  unload_overlay();
    bool  reload_overlay_script();
    bool  ensure_global_script(const std::string& rel);
    void  unload_global();
    bool  reload_global_script();
    bool  reload_scene();
    uint32_t poll_watcher();

    /* 物理（2D / 3D）与玩法子系统 */
    bool physics_add_entity_body(int id);
    void physics_components_sync();
    void physics_components_sync_joints();
    void physics_area_step();
    void physics_character_step();
    void physics_sync_kinematic();
    void physics_apply_component_effects();
    void physics_apply_velocity_limits();
    void physics_components_setup();
    void physics_components_step(float dt);
    void refresh_contacts();
    bool physics3d_add_entity_body(int id);
    bool physics3d_create_world();
    void physics3d_components_setup();
    void physics3d_components_sync();
    void physics3d_sync_kinematic();
    void physics3d_components_step(float dt);
    void physics3d_refresh_contacts();
    int  physics3d_body_of_entity(int id, mq_physics3d_body* out) const;
    bool load_clip(const std::string& ref);
    void nav_step();
    void ui_step();
    void step_tweens(float dt);
    void step_schedules(float dt);
    void flush_pending_destroy();
    void anim_step(float dt);
    void audio_setup();
    void audio_teardown();
    void audio_step(float dt);
    mq_audio_clip* audio_clip(const std::string& path);
    void audio_capture_start(const char* path);
    void audio_capture_step(float dt);
    void audio_capture_finish();
    void particles_step(float dt);
    void particles3d_step(float dt);
    void weather_reset();
    void weather_sync_from_scene(bool first_init);
    void weather_set_preset(int32_t preset, float transition_sec);
    void weather_step(float dt);
    void fill_weather(mq_renderer_frame3d& fr);
    void weather_emit_precipitation(const float eye[3],
                                    std::vector<mq_renderer_particle>& out_particles,
                                    std::vector<mq_renderer_particle_system>& out_systems);
    int32_t resolve_lod_level_mesh(const render::LodLevel& lv);
    bool resolve_entity_lod(int entity_id, render::LodGroup* lg, const float wm[16],
                            const float cam_eye[3], float fov_y_deg,
                            int32_t* out_primary_mesh, float* out_primary_fade,
                            int32_t* out_secondary_mesh, float* out_secondary_fade,
                            int32_t* out_shadow_mesh);

    /* Spine / DragonBones / ImGui / 文本 */
    void spine_setup();
    void spine_release();
    void spine_step(float dt);
    void spine_extract(std::vector<mq_renderer_mesh>& out);
    SpineRuntime::Instance* spine_of(int entity);
    void spine_clear_events();
    void dragonbones_setup();
    void dragonbones_release();
    void dragonbones_step(float dt);
    void dragonbones_extract(std::vector<mq_renderer_mesh>& out);
    DragonBonesRuntime::Instance* dragonbones_of(int entity);
    void imgui_setup();
    void imgui_enable(bool on, bool show_stats = true);
    void imgui_toggle() { imgui_enable(!imgui_on); }
    void imgui_input_feed(const mq_platform_pointer_event* ptrs, uint32_t np,
                          const mq_platform_key_event* keys, uint32_t nk);
    void imgui_frame_begin(float dt);
    void imgui_extract(std::vector<mq_renderer_mesh>& out);
    void imgui_show_size(float* w, float* h) const;
    float imgui_show_scale() const;
    float imgui_safe_top() const;
    void imgui_resolve_metrics();
    void imgui_fake_input(mq_platform_pointer_event* ptrs, uint32_t& count, uint32_t cap);
    void set_pointer_lock(bool on);
    void sync_pointer_lock();
    void text_setup();
    void text_flush(std::vector<mq_renderer_item>& out);
    mq_font* text_font_for(const std::string& path);
    int  glyph_texture(const mq_font* f, float size);
    void extract_text(Engine& eng, int idx, SceneNode& e, const mq_type_desc* d,
                      std::vector<mq_renderer_item>& out, float inherit_alpha,
                      const ClipSet& clip, int mask);

    /* 渲染目标、资产、glTF、Shader 图、引擎选项与拾取 */
    RenderTextureState*       render_texture_for(int entity);
    const RenderTextureState* render_texture_for(int entity) const;
    void setup_render_textures();
    void sync_render_textures();
    void destroy_render_textures();
    void render_camera_textures(const std::vector<mq_renderer_item>& draws,
                                const std::vector<mq_renderer_mesh>& meshes);
    bool read_camera_texture(RenderTextureState& rt, bool refresh);
    bool save_camera_texture(int entity, const std::string& path);
    bool make_camera_view2d(int entity, int width, int height, mq_renderer_view& view,
                            uint32_t* layer_mask = nullptr);
    void fill_frame_environment(mq_renderer_frame3d& fr);
    void fill_atmosphere(mq_renderer_frame3d& fr);
    int  load_texture(const std::string& path, int* out_w = nullptr, int* out_h = nullptr);
    int  load_texture_impl(const std::string& path, bool atlas_ok, int* out_w, int* out_h);
    int  load_texture_raw(const std::string& path, int* out_w = nullptr, int* out_h = nullptr);
    int  load_ui_texture(const std::string& path, int* out_w = nullptr, int* out_h = nullptr);
    int  load_texture_ref(const std::string& ref);
    std::string scoped_texture_ref(int entity, const std::string& ref) const;
    void load_env_textures(const std::string& path, int32_t& spec_id, int32_t& irr_id);
    void load_env_cubemap(const std::string& prefix, int32_t& spec_id, int32_t& irr_id);
    bool load_env_image_linear(const std::string& path, int& w, int& h, std::vector<float>& base);
    int32_t load_mesh(const std::string& path);
    int32_t load_primitive(const render::MeshRenderer& mesh);
    /* 运行时程序化网格：校验 + gfx create_mesh + 记录 AABB/统计，返回 JS 句柄（-1=失败）。 */
    int32_t upload_runtime_mesh(const uint8_t* vertices, size_t vertex_bytes,
                                const uint8_t* indices, size_t index_bytes);
    /* 批量上传（host.mesh_upload_batch，docs/41）：解析/校验 spec（含 vertex_layout / morph）→
     * 预检能力/句柄/字节预算 → 逐个 create_mesh（中途失败回收本批已建）→ 预构建本地材质
     * （纹理经 load_texture_srgb/mips 缓存，缺图只告警）→ 提交句柄/统计/morph_meshes。成功填
     * out_handles（与 spec.meshes 同序）并返回 true；失败清空 out_handles 并返回 false
     * （不留下 GPU 网格/句柄/预算/morph 条目，不推进 next_uploaded_mesh）。 */
    bool upload_runtime_mesh_batch(const uint8_t* vertices, size_t vertex_bytes,
                                   const uint8_t* indices, size_t index_bytes,
                                   const uint8_t* spec, size_t spec_bytes,
                                   const uint8_t* morphs, size_t morphs_bytes,
                                   std::vector<int32_t>& out_handles);
    /* mesh_morph_set：设置/清除实体上批量上传网格的 morph 权重覆盖（entity → 1..8，另有 uploaded_morph_weights）。
     * count==0 清除覆盖（实体存在且可达上传 morph 才返回 true）；否则要求实体存在、weights 有限、
     * count 1..8，且 MeshRenderer.mesh_path 或 LodGroup.levels[].mesh_path 指向的上传网格带 morph。 */
    bool set_uploaded_morph_weights(int32_t entity, const float* weights, uint32_t count);
    /* "runtime://<handle>" → gfx 网格句柄（句柄不存在/非法返回 -1）。 */
    int32_t resolve_runtime_mesh(const std::string& path) const;
    /* MQM v1 运行时模型（docs/40）：加载/内联编译注册、事务式实例化、无存活实例时释放。
     * 成功清空 model_last_error/error；失败写入两者并 stderr 打一行。 */
    int32_t model_load_from_file(const std::string& path, const std::string& params, std::string& error);
    int32_t model_compile_source(const std::string& source, const std::string& name,
                                 const std::string& base_dir_arg, const std::string& params,
                                 std::string& error);
    int32_t model_instantiate(int32_t handle, int32_t parent, float x, float y, float z,
                              std::string& error);
    bool model_release(int32_t handle, std::string& error);
    int  load_texture_srgb(const std::string& path);
    int  load_texture_mips(const std::string& path);
    bool load_material(const std::string& ref, scn::SpriteMaterial& out);
    void preload_scene_assets();
    void preload_texture_refs(std::vector<std::pair<std::string, bool>> refs, const char* label);
    void preload_mesh_refs(std::vector<std::string> paths);
    void clear_asset_caches();
    GltfGpuModel* load_gltf_model(const std::string& path);
    bool read_vfs_file(const std::string& path, std::vector<uint8_t>& out);
    int32_t upload_texture_rgba(const uint8_t* rgba, int w, int h, bool srgb,
                                int filter, int wrap_u, int wrap_v);
    void gltf_state_ensure(int entity, const std::string& path, const GltfGpuModel& gm);
    void gltf_anim_step(float dt);
    bool apply_gltf_morph(int entity, GltfGpuModel& gm, size_t prim_idx,
                          const std::vector<float>& weights);
    void read_gltf_env();
    void setup_gltf_assets();
    bool load_skeleton(const std::string& path);
    bool load_gclip(const std::string& path);
    void anim_step_gclip(int entity, const mq_type_desc* d, std::vector<uint8_t>& blob, float dt);
    bool apply_morph(const std::string& path, const std::vector<float>& weights);
    void setup_3d();
    void setup_shader_passes();
    void destroy_shader_passes();
    void shader_pass_step(float dt);
    void extract_shader_passes(std::vector<mq_renderer_shader_pass>& out);
    void extract_shader_sprites(std::vector<mq_renderer_shader_sprite>& out);
    void setup_shader_graphs();
    void destroy_shader_graphs();
    void shader_graph_step(float dt);
    void build_shader_graph_stages(const LoadedShaderGraph& g, float time, float frame_value,
                                   float mx, float my, bool pressed, const float keys[4],
                                   float screen_w, float screen_h,
                                   std::vector<mq_renderer_shader_graph_pass>& out);
    void extract_shader_graphs(std::vector<mq_renderer_shader_graph_pass>& out);
    void extract_shader_graph_sprites(std::vector<mq_renderer_shader_graph_sprite>& out);
    void shader_graph_swap_targets();
    void extract_3d(int32_t tw, int32_t th,
                    std::vector<mq_renderer_view3d>& out_views,
                    std::vector<mq_renderer_light>& out_lights,
                    std::vector<mq_renderer_pbr_material>& out_mats,
                    std::vector<mq_renderer_draw3d>& out_draws,
                    std::vector<mq_renderer_draw3d_ext>& out_draw_exts,
                    std::vector<mq_renderer_skin>& out_skins,
                    std::vector<float>& out_morph_weights,
                    std::vector<mq_renderer_particle>& out_particles,
                    std::vector<mq_renderer_particle_system>& out_systems,
                    std::vector<mq_renderer_grass_field>& out_grass,
                    mq_renderer_csm& out_csm,
                    float* out_small_cull_px,
                    int32_t* out_occ_cull,
                    int camera_entity = -1, bool allow_orbit = true);
    void orbit_pan_by(float dx, float dy);
    void orbit_zoom_by(float factor);
    void orbit_touch_event(const mq_platform_pointer_event& pe);
    int  resolve_msaa(int target_override, bool is_render_texture);
    void engine_options_parse_env();
    void engine_options_panel(float show_w, float show_h);
    void engine_options_save_file();
    void engine_options_load_file();
    void apply_render_factor();
    void invalidate_text_fonts();
    void rebuild_imgui_for_scale();
    void destroy_scene3d_target();
    int  ensure_scene3d_target(int w, int h);
    void engine_options_fill_post(mq_renderer_post& out) const;
    void engine_options_log_post();
    PickHit pick_ray(const float origin[3], const float dir[3], float max_distance = 0.0F);
    PickHit pick_screen(float x, float y);
    PickHit pick_sphere_overlap(const float center[3], float radius);
    PickHit pick_sphere_cast(const float origin[3], const float dir[3], float radius, float max_distance);
    PickHit pick_obb_overlap(const float center[3], const float half[3], float yaw);

    /* 回放、快照、崩溃与校验和 */
    bool prepare_replay();
    void checkpoint_push();
    void write_crash_context(const char* why);
    void refresh_crash_buffer();
    void export_final_snapshot();
    void finalize_run();
    bool world_snapshot(mq_snapshot* snap);
    void world_restore(const mq_snapshot* snap);
    void checksum_init();
    uint64_t world_checksum();
    uint64_t global_checksum();
    void encode_globals(SnapshotWriter& w) const;
    int  restore_globals(const uint8_t* data, size_t n, size_t& off);
    uint64_t world_trail() const;
};

}  // namespace maque::rt
