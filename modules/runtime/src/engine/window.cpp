/* 窗口与渲染目标（docs/05/17）：render_scale 解析、目标重建、主视图映射、resize 钩子
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段，纯搬运）：实现与顺序不变。 */
#include "../runtime_engine.h"

namespace maque::rt {

/* ---- 窗口 resize / 最大化：屏幕、渲染目标与设计坐标分层 --------------------
 *   · Scene.width/height：世界与 UI 的参考坐标，不分配颜色附件；
 *   · drawable：屏幕设备像素，默认就是主颜色附件尺寸；
 *   · render_scale：相对 drawable 的独立输出倍率，只有 !=1 时主目标才与屏幕不同；
 *   · Canvas：把设计坐标映射到目标内的 viewport/scissor，不参与目标分辨率选择。
 * 无窗口的截图/嵌入宿主没有 drawable，以设计尺寸（多视图横向并排）作为虚拟屏幕。 */
void Engine::resolve_render_scale() {
    render_scale_req = scene && scene->desc.render_scale > 0.0F ? scene->desc.render_scale : 1.0F;
    /* 旧场景兼容：Canvas.render_scale 曾是唯一入口；显式 >0 时继续生效。 */
    if (scene && canvas_entity >= 0) {
        if (SceneNode* ce = scene->at(canvas_entity)) {
            for (auto& [tid, blob] : ce->comps) {
                const mq_type_desc* d = blob.desc;
                if (!d || !(d->role & MQ_ROLE_UI_CANVAS)) continue;
                float legacy = 0.0F;
                read_f32(d, blob.data(), "render_scale", &legacy);
                if (legacy > 0.0F) render_scale_req = legacy;
                break;
            }
        }
    }
    if (cfg.render_scale > 0.0F) render_scale_req = cfg.render_scale;
#ifdef MQ_RENDERER_STATIC_NULL
    window_intent = false;
#else
    window_intent = !cfg.headless && !cfg.shot_set &&
                    !(cfg.present == "off" || cfg.present == "0");
#endif
}

void Engine::rebuild_render_target() {
    if (!scene) return;
    int32_t screen_w = std::max(1, W * std::max(1, nviews));
    int32_t screen_h = std::max(1, H);
    if (window_intent) {
        int32_t dw = 0, dh = 0;
        if (platform && window) mq_platform_drawable_size(platform, &dw, &dh);
        else if (direct_present && drawable_last_w > 0 && drawable_last_h > 0) {
            dw = drawable_last_w;
            dh = drawable_last_h;
        }
        if (dw > 0 && dh > 0) {
            screen_w = dw;
            screen_h = dh;
        } else if (win_w > 0 && win_h > 0) {
            /* 建窗前只有逻辑尺寸可用；平台创建后会用真实 drawable 再重建一次。 */
            screen_w = win_w;
            screen_h = win_h;
        }
    }
    TW = std::max(1, (int)std::lround((float)screen_w * render_scale_req));
    TH = std::max(1, (int)std::lround((float)screen_h * render_scale_req));
    /* Canvas 尚未解析时给文本/装配期一个保守倍率；帧首 canvas_resolve 会写入精确值。 */
    const float per_view_w = (float)TW / (float)std::max(1, nviews);
    ss = std::min(per_view_w / (float)std::max(1, W), (float)TH / (float)std::max(1, H));
    if (!(ss > 0.0F)) ss = 1.0F;
    views.assign((size_t)std::max(1, nviews), mq_renderer_view{});
}

void Engine::update_main_views() {
    if (!scene || TW <= 0 || TH <= 0) return;
    const int count = std::max(1, nviews);
    if ((int)views.size() != count) views.assign((size_t)count, mq_renderer_view{});
    const float ww = canvas.window_w > 0.0F ? canvas.window_w : (float)TW / render_scale_req;
    const float wh = canvas.window_h > 0.0F ? canvas.window_h : (float)TH / render_scale_req;
    const float rx = (float)TW / std::max(ww, 1.0F);
    const float ry = (float)TH / std::max(wh, 1.0F);
    const float whole_x = canvas.offset_x * rx;
    const float whole_y = canvas.offset_y * ry;
    const float whole_w = (canvas.viewport_w > 0.0F ? canvas.viewport_w : ww) * rx;
    const float whole_h = (canvas.viewport_h > 0.0F ? canvas.viewport_h : wh) * ry;
    const float view_w = whole_w / (float)count;
    const float design_zoom_x = view_w / (float)std::max(1, W);
    const float design_zoom_y = whole_h / (float)std::max(1, H);
    ss = std::min(design_zoom_x, design_zoom_y);
    if (!(ss > 0.0F)) ss = 1.0F;

    for (int i = 0; i < count; ++i) {
        mq_renderer_view& v = views[(size_t)i];
        v = mq_renderer_view{};
        v.vx = whole_x + view_w * (float)i;
        v.vy = whole_y;
        v.vw = view_w;
        v.vh = whole_h;
        v.pan = 0.0F;
        v.eye = (i - (count - 1) * 0.5F) * scene->desc.eye_sep;
        v.cx = W * 0.5F;
        v.cy = H * 0.5F;
        v.zoom = design_zoom_x;
        v.zoom_y = design_zoom_y;
    }
    std::vector<int> cam_ids;
    for (auto& [idx, e] : scene->nodes) {
        if (!component<render::RenderTexture>(e) && component<scn::Camera>(e)) cam_ids.push_back(idx);
    }
    std::sort(cam_ids.begin(), cam_ids.end());
    for (int idx : cam_ids) {
        SceneNode& e = scene->nodes[idx];
        if (component<render::RenderTexture>(e)) continue;
        const auto* cam = component<scn::Camera>(e);
        if (!cam || !cam->active) continue;
        const float cx = cam->x;
        const float cy = cam->y;
        const float zoom = cam->zoom;
        const float rot = cam->rotation;
        for (auto& v : views) {
            v.cx = cx;
            v.cy = cy;
            const float camera_zoom = std::max(zoom, 1.0e-5F);
            v.zoom *= camera_zoom;
            v.zoom_y = (v.zoom_y > 0.0F ? v.zoom_y : v.zoom) * camera_zoom;
            v.rot = rot;
        }
    }
}

/* F4 RenderFactor 只影响 3D PBR 的离屏合成目标；主 target/2D/UI/ImGui 保持全分辨率。
 * 帧首释放旧 3D 目标，下一帧按新尺寸创建；不重建主 target/不重载 UI 字体。 */
void Engine::apply_render_factor() {
    render_factor_apply_pending = false;
    destroy_scene3d_target();
    idle_render_hash = 0;
    idle_render_frames = 0;
    std::print("runtime: 3D render factor {:.0f}% (main target {}x{} unchanged)\n",
               (double)(std::clamp(opt_render_factor, 0.25F, 1.0F) * 100.0F), TW, TH);
}

/* 窗口事件给逻辑尺寸；实际目标始终从 drawable 设备像素重算。 */
void Engine::sync_window_size(int32_t log_w, int32_t log_h) {
    if (!platform || !window) return;
    if (log_w <= 0 || log_h <= 0) return;
    int32_t surface_w = 0, surface_h = 0;
    mq_platform_drawable_size(platform, &surface_w, &surface_h);
    if (surface_w <= 0 || surface_h <= 0) return;
    if (win_last_w <= 0) {
        win_last_w = log_w; win_last_h = log_h;
        drawable_last_w = surface_w; drawable_last_h = surface_h;
        /* 首帧平台可能还没建好 SurfaceView：初始 target 用了逻辑尺寸；
         * drawable 一可用就按设备像素重建一次，避免 889x722 → 2670x1200 拉伸。 */
        if (TW != surface_w || TH != surface_h) {
            rebuild_render_target();
            if (direct_present && rapi && rself && rapi->resize_surface)
                (void)rapi->resize_surface(rself, surface_w, surface_h);
        }
        return;
    }
    const bool logical_changed = log_w != win_last_w || log_h != win_last_h;
    const bool drawable_changed = surface_w != drawable_last_w || surface_h != drawable_last_h;
    if (!logical_changed && !drawable_changed) return;
    const int32_t old_w = win_last_w, old_h = win_last_h;
    const int old_tw = TW, old_th = TH;
    win_last_w = log_w;
    win_last_h = log_h;
    drawable_last_w = surface_w;
    drawable_last_h = surface_h;
    win_w = log_w;
    win_h = log_h;
    rebuild_render_target();

    /* Android 切场景/退出时 activity 会先换/销毁 ANativeWindow，随后才轮到
     * sync_window_size。此时若直接对新尺寸调 resize_surface，会把**旧** surface
     * 重新 configure（wgpu-native 在 Adreno 上直接 abort，tombstone:
     * wgpuSurfaceConfigure）。句柄变化/原生窗口消失时先 detach，等下一段
     * direct attach 用新窗口重新 attach。 */
    if (window && direct_present && rapi && rself && rapi->attach_window) {
        mq_platform_native_window nw{};
        const bool have_native = mq_platform_get_native_window(platform, &nw) != 0 && nw.handle;
        if (!have_native || nw.handle != direct_window_handle) {
            mq_renderer_window none{};
            (void)rapi->attach_window(rself, &none);
            direct_present = false;
            direct_window_handle = nullptr;
        }
    }
    if (direct_present && rapi && rself && rapi->resize_surface) {
        const int32_t rc = rapi->resize_surface(rself, surface_w, surface_h);
        if (rc != 0) std::print(stderr, "runtime: resize_surface({}x{}) 失败 rc={}\n",
                                surface_w, surface_h, rc);
    }
    if (TW != old_tw || TH != old_th) {
        frame_pixels.clear();
        frame_w = frame_h = 0;
    }
    std::print("runtime: window resized {}x{} → {}x{}: render target {}x{} → {}x{} "
               "(render_scale {:.3f}, views={})\n",
               old_w, old_h, log_w, log_h, old_tw, old_th, TW, TH, render_scale_req, nviews);
}

/* CI/演示钩子：MAQUE_WINDOW_EVENT_AT="<frame>:<op>[;...]" —— 在指定模拟帧对**真实窗口**
 * 下发操作（op = WxH 设尺寸 / max 最大化 / restore 还原），走真实 SDL 窗口事件路径
 * （SDL_SetWindowSize / SDL_MaximizeWindow → SIZE_CHANGED → 平台队列 → sync_window_size），
 * 与用户拖拽标题栏/点最大化按钮**同一条链路**。 */
void Engine::window_event_hooks() {
    if (!platform || !window) return;
    if (cfg.window_event_at.empty()) return;
    const std::string& s = cfg.window_event_at;
    std::string item;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i < s.size() && s[i] != ';') { item.push_back(s[i]); continue; }
        const size_t colon = item.find(':');
        if (colon != std::string::npos) {
            const int at = std::atoi(item.substr(0, colon).c_str());
            const std::string op = item.substr(colon + 1);
            if ((int)frame == at) {
                if (op == "max") {
                    const int rc = mq_platform_set_window_maximized(platform, 1);
                    std::print("runtime: window event frame={} maximize (rc={})\n", (long long)frame, rc);
                } else if (op == "restore") {
                    const int rc = mq_platform_set_window_maximized(platform, 0);
                    std::print("runtime: window event frame={} restore (rc={})\n", (long long)frame, rc);
                } else {
                    int w = 0, h = 0;
                    if (std::sscanf(op.c_str(), "%dx%d", &w, &h) == 2) {
                        const int rc = mq_platform_set_window_size(platform, w, h);
                        std::print("runtime: window event frame={} resize {}x{} (rc={})\n", (long long)frame, w, h, rc);
                    } else {
                        std::print(stderr, "runtime: MAQUE_WINDOW_EVENT_AT 帧 {} 操作 '{}' 无法识别\n", at, op);
                    }
                }
            }
        }
        item.clear();
    }
}

/* ---- 鼠标锁定（相对鼠标模式，docs/19）------------------------------------
 *   · pointer_lock_requested = 脚本/控制面意图；
 *   · pointer_locked         = 当前实际生效态（F4 引擎选项面板打开时临时暂停，关掉后自动恢复）；
 *   · 真实窗口失焦/驱动拒绝时清掉请求并同步输入模块，避免与 OS 争夺光标。 */
void Engine::sync_pointer_lock() {
    const bool want = pointer_lock_requested && !opt_panel;
    if (platform) {
        const bool cur = mq_platform_pointer_locked(platform) != 0;
        if (want != cur) {
            const int32_t rc = mq_platform_set_pointer_lock(platform, want ? 1 : 0);
            pointer_locked = mq_platform_pointer_locked(platform) != 0;
            if (want && rc != 0 && !pointer_locked) {
                pointer_lock_requested = false;
            }
        } else {
            pointer_locked = cur;
        }
    } else {
        pointer_locked = want;
    }
    if (pointer_locked) {
        hover = -1;
        orbit_dragging = false;
        orbit_panning = false;
    }
    if (input) mq_input_set_pointer_lock(input, pointer_locked ? 1 : 0);
}

void Engine::set_pointer_lock(bool on) {
    pointer_lock_requested = on;
    sync_pointer_lock();
}

}  // namespace maque::rt
