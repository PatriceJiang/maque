/* 运行时入口与嵌入宿主（docs/05、docs/20）：mq_run_scene / mq_host_*
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段，纯搬运）：实现与顺序不变。 */
#include "runtime_engine.h"
#include <atomic>

using namespace maque::rt;

static std::atomic<int> g_host_instances{ 0 };

extern "C" int mq_run_scene_ex(const char* scn_path, const char* frames_dir) {
    if (!scn_path) return 1;
    auto* eng = new Engine();
    if (!eng->setup(scn_path, nullptr)) { eng->teardown(); delete eng; return 2; }

    /* 控制端点：inspector 用（MAQUE_INSPECT=7777 / tcp:7777 / uds:/tmp/x.sock） */
    if (!eng->cfg.inspect.empty() && eng->cfg.inspect != "off") {
        const bool rw = eng->cfg.inspect_rw;
        eng->inspect_read_only = !rw;
        eng->ctl_server = mq_control_server_create(eng->control, eng->cfg.inspect.c_str(), eng->inspect_read_only ? 1 : 0);
        if (eng->ctl_server) {
            std::print("runtime: control endpoint {} ({})\n", mq_control_server_url(eng->ctl_server),
                       eng->inspect_read_only ? "read-only" : "read-write");
            std::fflush(stdout);
        } else
            std::print(stderr, "runtime: control endpoint 创建失败: {}\n", eng->cfg.inspect);
    }

    if (eng->cfg.control_set) {
        const char* req = eng->cfg.control.c_str();
        const bool replayed = eng->prepare_replay();
        if (!replayed && eng->cfg.record_set) mq_input_record_begin(eng->input);
        /* stdout 接管道时是块缓冲：逐行控制（inspector/e2e 的"写一条读一条"）必须每次响应后
         * flush，否则对端读不到 → 交互式驱动永久阻塞。 */
        auto serve = [&](const char* r) {
            std::print("{}\n", mq_control_dispatch(eng->control, r));
            std::fflush(stdout);
        };
        if (std::strcmp(req, "-") == 0) {
            std::string line;
            char chunk[4096];
            while (std::fgets(chunk, sizeof chunk, stdin)) {
                line += chunk;
                if (!line.empty() && line.back() == '\n') {
                    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
                    if (!line.empty()) serve(line.c_str());
                    line.clear();
                } else if (line.size() > (1u << 20)) {
                    line.clear();   // 防御：超过 1MiB 异常无换行输入丢弃
                }
            }
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
            if (!line.empty()) serve(line.c_str());
        } else serve(req);
        eng->finalize_run();
        if (replayed) {
            const char* rt = mq_input_log_get_meta(eng->input, "trail");
            if (rt) {
                char tb[32]; std::snprintf(tb, sizeof tb, "%llu", (unsigned long long)eng->world_trail());
                if (rt == std::string(tb)) std::print("runtime: replay matches recorded trail ({})\n", tb);
                else std::print("runtime: DESYNC — replay trail {} != recorded {}\n", tb, rt);
            }
        }
        eng->teardown(); delete eng;
        maque::tracy::shutdown();        // Tracy：冲刷数据（若本次运行启动过；普通运行是 no-op）
        return 0;
    }

    eng->main_loop(frames_dir ? frames_dir : "", std::filesystem::path(scn_path).filename().string());
    const bool quit = eng->quit || eng->frames_capped;
    std::fflush(stdout);
    std::fflush(stderr);
    eng->teardown();
    delete eng;
    maque::tracy::shutdown();            // Tracy：冲刷数据（未启动时 no-op）
    std::fflush(stdout);
    std::fflush(stderr);
    return quit ? 0 : 1;
}

/* ---------------- 嵌入宿主接口（P3，docs/05）：主循环归宿主 ---------------- */

struct mq_host_scene {
    Engine* eng = nullptr;
    std::string response;
};

extern "C" mq_host_scene* mq_host_scene_create(const char* scn_path, const mq_host_desc* desc) {
    if (!scn_path) return nullptr;
    auto* hs = new mq_host_scene();
    hs->eng = new Engine();
    const char* renderer = desc ? desc->renderer : nullptr;
    if (!hs->eng->setup(scn_path, renderer)) {
        hs->eng->teardown();
        delete hs->eng;
        delete hs;
        return nullptr;
    }
    g_host_instances.fetch_add(1, std::memory_order_relaxed);
    return hs;
}

extern "C" void mq_host_scene_destroy(mq_host_scene* s) {
    if (!s) return;
    if (s->eng) { s->eng->teardown(); delete s->eng; }
    delete s;
    /* 仅当最后一个存活宿主实例销毁时才 shutdown Tracy，避免多实例过早关闭剖析客户端。 */
    if (g_host_instances.fetch_sub(1, std::memory_order_acq_rel) <= 1) {
        maque::tracy::shutdown();
    }
}

extern "C" int mq_host_step(mq_host_scene* s) {
    if (!s || !s->eng) return 1;
    s->eng->step_frame(false);
    return 0;
}

extern "C" int mq_host_tick(mq_host_scene* s, uint8_t* out, size_t out_size) {
    if (!s || !s->eng) return 1;
    Engine& e = *s->eng;
    /* 只推进模拟一次，随后单次完整渲染到宿主缓冲（消除双倍渲染，补齐 text_flush 与 3D 支持）。 */
    e.step_frame(false);
    const int SHpx = e.TH;
    if (!out || out_size < (size_t)e.TW * (size_t)SHpx * 4) return 2;
    std::vector<mq_renderer_item> draws;
    std::vector<mq_renderer_mesh> meshes;
    e.ui_masks.clear();
    e.ui_masks.push_back(mq_renderer_mask{ 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0 });
    if (e.scene) {
        e.scene->extract(e, draws);
        e.text_flush(draws);
        e.spine_extract(meshes);
        e.dragonbones_extract(meshes);
    }
    if (e.imgui_on) e.imgui_extract(meshes);
    e.render_camera_textures(draws, meshes);
    MQ_TRACY_ZONE_N(render, "frame");
    float bg[4] = { e.bg[0], e.bg[1], e.bg[2], e.bg[3] };
    if ((e.has_3d || e.has_shader_pass || e.has_shader_graph) && e.rapi && e.rapi->render_frame3d) {
        std::vector<mq_renderer_view3d> views3d;
        std::vector<mq_renderer_light> lights3d;
        std::vector<mq_renderer_pbr_material> mats3d;
        std::vector<mq_renderer_draw3d> draws3d;
        std::vector<mq_renderer_draw3d_ext> draw_exts3d;
        std::vector<mq_renderer_skin> skins3d;
        std::vector<float> morph_weights3d;
        std::vector<mq_renderer_particle> particles3d;
        std::vector<mq_renderer_particle_system> particle_sys3d;
        std::vector<mq_renderer_grass_field> grass_fields3d;
        mq_renderer_csm csm3d{};
        float small_cull_px3d = 0.0F;
        int32_t occ_cull3d = 0;
        std::vector<mq_renderer_shader_pass> spasses;
        std::vector<mq_renderer_shader_sprite> ssprites;
        std::vector<mq_renderer_shader_graph_pass> sgpasses;
        std::vector<mq_renderer_shader_graph_sprite> sgsprites;
        if (e.has_3d) {
            e.extract_3d(e.TW, SHpx, views3d, lights3d, mats3d, draws3d, draw_exts3d, skins3d,
                         morph_weights3d, particles3d, particle_sys3d, grass_fields3d, csm3d,
                         &small_cull_px3d, &occ_cull3d);
        }
        if (e.has_shader_pass) {
            e.extract_shader_passes(spasses);
            e.extract_shader_sprites(ssprites);
        }
        if (e.has_shader_graph) {
            e.extract_shader_graphs(sgpasses);
            e.extract_shader_graph_sprites(sgsprites);
        }
        mq_renderer_frame3d fr{};
        fr.width = e.TW; fr.height = SHpx;
        for (int i = 0; i < 4; ++i) fr.bg[i] = bg[i];
        fr.views = views3d.data(); fr.view_count = (uint32_t)views3d.size();
        fr.lights = lights3d.data(); fr.light_count = (uint32_t)lights3d.size();
        fr.materials = mats3d.data(); fr.material_count = (uint32_t)mats3d.size();
        fr.draws = draws3d.data(); fr.draw_count = (uint32_t)draws3d.size();
        fr.draw_exts = draw_exts3d.empty() ? nullptr : draw_exts3d.data();
        fr.draw_ext_count = (uint32_t)draw_exts3d.size();
        fr.csm = csm3d;
        fr.small_feature_cull_px = small_cull_px3d;
        fr.occlusion_culling = occ_cull3d;
        fr.grass_fields = grass_fields3d.empty() ? nullptr : grass_fields3d.data();
        fr.grass_field_count = (uint32_t)grass_fields3d.size();
        fr.skins = skins3d.data(); fr.skin_count = (uint32_t)skins3d.size();
        fr.morph_weights = morph_weights3d.empty() ? nullptr : morph_weights3d.data();
        fr.morph_weight_count = (uint32_t)(morph_weights3d.size() / 8u);
        fr.particles = particles3d.empty() ? nullptr : particles3d.data();
        fr.particle_count = (uint32_t)particles3d.size();
        fr.particle_systems = particle_sys3d.empty() ? nullptr : particle_sys3d.data();
        fr.particle_system_count = (uint32_t)particle_sys3d.size();
        fr.views2d = e.views.data(); fr.view2d_count = (uint32_t)e.views.size();
        fr.items = draws.data(); fr.item_count = (uint32_t)draws.size();
        fr.meshes = meshes.data(); fr.mesh_count = (uint32_t)meshes.size();
        fr.masks = e.ui_masks.data(); fr.mask_count = (uint32_t)e.ui_masks.size();
        fr.passes = spasses.data(); fr.pass_count = (uint32_t)spasses.size();
        fr.shader_sprites = ssprites.data(); fr.shader_sprite_count = (uint32_t)ssprites.size();
        fr.graph_passes = sgpasses.data(); fr.graph_pass_count = (uint32_t)sgpasses.size();
        fr.graph_sprites = sgsprites.data(); fr.graph_sprite_count = (uint32_t)sgsprites.size();
        fr.msaa_samples = e.resolve_msaa(0, false);
        e.fill_frame_environment(fr);
        e.fill_atmosphere(fr);
        e.fill_weather(fr);
        e.engine_options_fill_post(fr.post);
        fr.out = out;
        fr.out_size = (uint32_t)out_size;
        const int rc = e.rapi->render_frame3d(e.rself, &fr);
        if (e.has_shader_graph) e.shader_graph_swap_targets();
        return rc == 0 ? 0 : 3;
    }
    const int rc = e.rapi->render_ui_views
        ? e.rapi->render_ui_views(e.rself, e.TW, SHpx, e.views.data(), (uint32_t)e.views.size(),
                                  draws.data(), (uint32_t)draws.size(),
                                  meshes.data(), (uint32_t)meshes.size(),
                                  e.ui_masks.data(), (uint32_t)e.ui_masks.size(),
                                  bg, out, (uint32_t)out_size)
        : ((!meshes.empty() && e.rapi->render_mesh_views)
            ? e.rapi->render_mesh_views(e.rself, e.TW, SHpx, e.views.data(), (uint32_t)e.views.size(),
                                        draws.data(), (uint32_t)draws.size(),
                                        meshes.data(), (uint32_t)meshes.size(), bg, out, (uint32_t)out_size)
            : e.rapi->render_views(e.rself, e.TW, SHpx, e.views.data(), (uint32_t)e.views.size(),
                                   draws.data(), (uint32_t)draws.size(), bg, out, (uint32_t)out_size));
    return rc == 0 ? 0 : 3;
}

extern "C" void mq_host_size(mq_host_scene* s, int* w, int* h) {
    if (!s || !s->eng) return;
    if (w) *w = s->eng->TW;
    if (h) *h = s->eng->TH;
}

extern "C" void mq_host_push_pointer(mq_host_scene* s, int type, int button, float x, float y) {
    if (!s || !s->eng || !s->eng->input) return;
    Engine& e = *s->eng;
    float wx = x, wy = y;
    /* HTML Canvas 直呈模式：宿主传入 canvas 设备像素坐标（左上原点、y 向下），
     * 复用引擎的 window_to_world 与 Canvas 策略换算到世界坐标（左下原点、y 向上），
     * 保证与桌面 SDL、场景切换（director.loadScene）、任意 fit_mode / DPR 完全一致。 */
    if (e.direct_present && !e.window) {
        window_to_world(e, &wx, &wy);
    }
    mq_input_event ev{};
    ev.type = (uint32_t)type;
    ev.button = (uint32_t)button;
    ev.x = wx; ev.y = wy;
    if (type == MQ_INPUT_POINTER_WHEEL) {
        ev.scroll_y = (float)button;
        ev.button = 0;
    }
    ev.pointer_type = MQ_PLATFORM_POINTER_MOUSE;
    ev.pressure = type == MQ_INPUT_POINTER_DOWN ? 1.0F : 0.0F;
    mq_input_inject(e.input, &ev);
}

extern "C" void mq_host_push_key(mq_host_scene* s, int key, int down, const char* text) {
    if (!s || !s->eng || !s->eng->input) return;
    mq_input_event ev{};
    ev.type = text ? MQ_INPUT_TEXT : (down ? MQ_INPUT_KEY_DOWN : MQ_INPUT_KEY_UP);
    ev.key = (uint32_t)key;
    if (text) { std::strncpy(ev.text, text, sizeof(ev.text) - 1); }
    mq_input_inject(s->eng->input, &ev);
}

extern "C" uint64_t mq_host_frame(mq_host_scene* s) { return s && s->eng ? s->eng->frame : 0; }
extern "C" uint64_t mq_host_checksum(mq_host_scene* s) { return s && s->eng ? s->eng->world_checksum() : 0; }
extern "C" int mq_host_should_quit(mq_host_scene* s) { return s && s->eng && s->eng->quit ? 1 : 0; }

extern "C" const char* mq_host_control(mq_host_scene* s, const char* request) {
    if (!s || !s->eng || !s->eng->control) return nullptr;
    s->response = mq_control_dispatch(s->eng->control, request ? request : "{}");
    return s->response.c_str();
}

extern "C" void mq_host_push_pointer_delta(mq_host_scene* s, float dx, float dy) {
    if (!s || !s->eng || !s->eng->input) return;
    mq_input_event ev{};
    ev.type = MQ_INPUT_POINTER_MOVE;
    ev.pointer_type = MQ_PLATFORM_POINTER_MOUSE;
    ev.x = s->eng->mouse_x;
    ev.y = s->eng->mouse_y;
    ev.dx = dx;
    ev.dy = dy;
    mq_input_inject(s->eng->input, &ev);
}

extern "C" int mq_host_pointer_locked(mq_host_scene* s) {
    return (s && s->eng && s->eng->pointer_locked) ? 1 : 0;
}

extern "C" void mq_host_set_pointer_lock(mq_host_scene* s, int locked) {
    if (!s || !s->eng) return;
    s->eng->set_pointer_lock(locked != 0);
}

extern "C" int mq_host_attach_canvas(mq_host_scene* s, const char* selector, int width, int height) {
    if (!s || !s->eng) return -1;
    Engine& e = *s->eng;
    if (!e.rapi || !e.rself || !e.rapi->attach_window) return -2;
    if (width <= 0 || height <= 0) return -3;
    mq_renderer_window rw{};
    rw.kind = 5;  /* Emscripten HTML Canvas selector */
    rw.handle = (void*)(selector && *selector ? selector : "#canvas");
    rw.width = width;
    rw.height = height;
    const int rc = e.rapi->attach_window(e.rself, &rw);
    if (rc != 0) return rc;
    e.direct_present = true;
    e.direct_requested = false; /* surface owned by external host (HTML canvas), not SDL platform */
    e.window_intent = true;
    e.win_w = width;
    e.win_h = height;
    e.drawable_last_w = width;
    e.drawable_last_h = height;
    e.rebuild_render_target();
    e.canvas_resolve();
    return 0;
}

extern "C" int mq_host_resize(mq_host_scene* s, int width, int height) {
    if (!s || !s->eng) return -1;
    if (width <= 0 || height <= 0) return -2;
    Engine& e = *s->eng;
    if (e.direct_present && e.rapi && e.rself && e.rapi->resize_surface) {
        const int rc = e.rapi->resize_surface(e.rself, width, height);
        if (rc != 0) return rc;
    }
    e.win_w = width;
    e.win_h = height;
    e.drawable_last_w = width;
    e.drawable_last_h = height;
    e.rebuild_render_target();
    e.canvas_resolve();
    return 0;
}

extern "C" int mq_host_render(mq_host_scene* s) {
    if (!s || !s->eng) return 1;
    Engine& e = *s->eng;
    if (!e.direct_present || !e.rapi || !e.rself || !e.rapi->render_frame3d) return 0;
    const int SHpx = e.TH;
    std::vector<mq_renderer_item> draws;
    std::vector<mq_renderer_mesh> meshes;
    e.ui_masks.clear();
    e.ui_masks.push_back(mq_renderer_mask{ 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0 });
    if (e.scene) {
        e.scene->extract(e, draws);
        e.text_flush(draws);
        e.spine_extract(meshes);
        e.dragonbones_extract(meshes);
    }
    if (e.imgui_on) e.imgui_extract(meshes);
    e.render_camera_textures(draws, meshes);
    MQ_TRACY_ZONE_N(render, "frame.host_direct");
    float bg[4] = { e.bg[0], e.bg[1], e.bg[2], e.bg[3] };
    std::vector<mq_renderer_view3d> views3d;
    std::vector<mq_renderer_light> lights3d;
    std::vector<mq_renderer_pbr_material> mats3d;
    std::vector<mq_renderer_draw3d> draws3d;
    std::vector<mq_renderer_draw3d_ext> draw_exts3d;
    std::vector<mq_renderer_skin> skins3d;
    std::vector<float> morph_weights3d;
    std::vector<mq_renderer_particle> particles3d;
    std::vector<mq_renderer_particle_system> particle_sys3d;
    std::vector<mq_renderer_grass_field> grass_fields3d;
    mq_renderer_csm csm3d{};
    float small_cull_px3d = 0.0F;
    int32_t occ_cull3d = 0;
    std::vector<mq_renderer_shader_pass> spasses;
    std::vector<mq_renderer_shader_sprite> ssprites;
    std::vector<mq_renderer_shader_graph_pass> sgpasses;
    std::vector<mq_renderer_shader_graph_sprite> sgsprites;
    const bool use_3d = e.has_3d || e.has_shader_pass || e.has_shader_graph;
    if (e.has_3d) {
        e.extract_3d(e.TW, SHpx, views3d, lights3d, mats3d, draws3d, draw_exts3d, skins3d,
                     morph_weights3d, particles3d, particle_sys3d, grass_fields3d, csm3d,
                     &small_cull_px3d, &occ_cull3d);
    }
    if (e.has_shader_pass) {
        e.extract_shader_passes(spasses);
        e.extract_shader_sprites(ssprites);
    }
    if (e.has_shader_graph) {
        e.extract_shader_graphs(sgpasses);
        e.extract_shader_graph_sprites(sgsprites);
    }
    mq_renderer_frame3d fr{};
    fr.width = e.TW;
    fr.height = SHpx;
    for (int i = 0; i < 4; ++i) fr.bg[i] = bg[i];
    fr.views = views3d.data(); fr.view_count = (uint32_t)views3d.size();
    fr.lights = lights3d.data(); fr.light_count = (uint32_t)lights3d.size();
    fr.materials = mats3d.data(); fr.material_count = (uint32_t)mats3d.size();
    fr.draws = draws3d.data(); fr.draw_count = (uint32_t)draws3d.size();
    fr.draw_exts = draw_exts3d.empty() ? nullptr : draw_exts3d.data();
    fr.draw_ext_count = (uint32_t)draw_exts3d.size();
    fr.csm = csm3d;
    fr.small_feature_cull_px = small_cull_px3d;
    fr.occlusion_culling = occ_cull3d;
    fr.grass_fields = grass_fields3d.empty() ? nullptr : grass_fields3d.data();
    fr.grass_field_count = (uint32_t)grass_fields3d.size();
    fr.skins = skins3d.data(); fr.skin_count = (uint32_t)skins3d.size();
    fr.morph_weights = morph_weights3d.empty() ? nullptr : morph_weights3d.data();
    fr.morph_weight_count = (uint32_t)(morph_weights3d.size() / 8u);
    fr.particles = particles3d.empty() ? nullptr : particles3d.data();
    fr.particle_count = (uint32_t)particles3d.size();
    fr.particle_systems = particle_sys3d.empty() ? nullptr : particle_sys3d.data();
    fr.particle_system_count = (uint32_t)particle_sys3d.size();
    fr.views2d = e.views.data(); fr.view2d_count = (uint32_t)e.views.size();
    fr.items = draws.data(); fr.item_count = (uint32_t)draws.size();
    fr.meshes = meshes.data(); fr.mesh_count = (uint32_t)meshes.size();
    fr.masks = e.ui_masks.data(); fr.mask_count = (uint32_t)e.ui_masks.size();
    fr.passes = spasses.data(); fr.pass_count = (uint32_t)spasses.size();
    fr.shader_sprites = ssprites.data(); fr.shader_sprite_count = (uint32_t)ssprites.size();
    fr.graph_passes = sgpasses.data(); fr.graph_pass_count = (uint32_t)sgpasses.size();
    fr.graph_sprites = sgsprites.data(); fr.graph_sprite_count = (uint32_t)sgsprites.size();
    if (use_3d) {
        fr.msaa_samples = e.resolve_msaa(0, false);
        e.fill_frame_environment(fr);
        e.fill_atmosphere(fr);
        e.fill_weather(fr);
        e.engine_options_fill_post(fr.post);
    } else {
        fr.env.sky_mode = 1;
        fr.env.env_texture = -1;
        fr.env.env_irradiance_texture = -1;
        fr.env.env_cubemap = -1;
        fr.env.env_cubemap_irradiance = -1;
        for (int i = 0; i < 4; ++i) fr.env.sky_color[i] = bg[i];
    }
    fr.out = nullptr;
    fr.out_size = 0;
    const int rc = e.rapi->render_frame3d(e.rself, &fr);
    if (rc == 0 && e.rapi->present) e.rapi->present(e.rself);
    if (e.has_shader_graph) e.shader_graph_swap_targets();
    return rc == 0 ? 0 : 3;
}

extern "C" int mq_run_scene(const char* scn_path) { return mq_run_scene_ex(scn_path, nullptr); }
