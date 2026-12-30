/* 宿主脚本 API：天气控制 / 3D 草地交互 / 程序化地形高度 / 3D 剔除统计 / LOD 控制（plans/39）。 */
#include "../runtime_engine.h"
#include "../render/terrain_math.h"

namespace host {

using maque::rt::Engine;

float weather_set_preset(void* ctx, float preset, float transition) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    e->weather_set_preset((int32_t)std::lround(preset), std::max(transition, 0.0F));
    return 1.0F;
}

float weather_set_time(void* ctx, float hour) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    float h = std::fmod(hour, 24.0F);
    if (h < 0.0F) h += 24.0F;
    e->weather_rt.active = true;
    e->weather_rt.initialized = true;
    e->weather_rt.script_override = true;
    e->weather_rt.time_of_day = h;
    return h;
}

float weather_get_time(void* ctx) {
    auto* e = static_cast<Engine*>(ctx);
    return e ? e->weather_rt.time_of_day : 0.0F;
}

float weather_set_wind(void* ctx, float dir_x, float dir_z, float speed, float gust) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    const float len = std::sqrt(dir_x * dir_x + dir_z * dir_z);
    e->weather_rt.active = true;
    e->weather_rt.initialized = true;
    e->weather_rt.script_override = true;
    if (len > 1e-4F) {
        e->weather_rt.wind_dir[0] = dir_x / len;
        e->weather_rt.wind_dir[1] = dir_z / len;
    }
    e->weather_rt.wind_speed = std::max(speed, 0.0F);
    e->weather_rt.wind_gust = std::max(gust, 0.0F);
    return 1.0F;
}

float weather_set_rain(void* ctx, float intensity) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    const float v = std::clamp(intensity, 0.0F, 1.0F);
    e->weather_rt.active = true;
    e->weather_rt.initialized = true;
    e->weather_rt.script_override = true;
    e->weather_rt.precip_type = (v > 0.001F) ? 1 : 0;
    e->weather_rt.precip_intensity = v;
    return v;
}

float weather_set_snow(void* ctx, float intensity) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    const float v = std::clamp(intensity, 0.0F, 1.0F);
    e->weather_rt.active = true;
    e->weather_rt.initialized = true;
    e->weather_rt.script_override = true;
    e->weather_rt.precip_type = (v > 0.001F) ? 2 : 0;
    e->weather_rt.precip_intensity = v;
    return v;
}

float weather_trigger_lightning(void* ctx) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    e->weather_rt.active = true;
    e->weather_rt.initialized = true;
    e->weather_rt.lightning_flash = 1.0F;
    return 1.0F;
}

float weather_get_wetness(void* ctx) {
    auto* e = static_cast<Engine*>(ctx);
    return e ? e->weather_rt.wetness : 0.0F;
}

float weather_get_snow(void* ctx) {
    auto* e = static_cast<Engine*>(ctx);
    return e ? e->weather_rt.snow_coverage : 0.0F;
}

float grass_set_interactor(void* ctx, float slot_f, float x, float y, float z, float radius) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return 0.0F;
    const int slot = (int)std::lround(slot_f);
    if (slot < 0 || slot >= 8) return 0.0F;
    e->grass_interactors[(size_t)slot].pos_radius[0] = x;
    e->grass_interactors[(size_t)slot].pos_radius[1] = y;
    e->grass_interactors[(size_t)slot].pos_radius[2] = z;
    e->grass_interactors[(size_t)slot].pos_radius[3] = std::max(radius, 0.0F);
    return 1.0F;
}

void grass_clear_interactors(void* ctx) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e) return;
    for (auto& g : e->grass_interactors)
        g.pos_radius[0] = g.pos_radius[1] = g.pos_radius[2] = g.pos_radius[3] = 0.0F;
}

float terrain_height_at(void* ctx, float x, float z, float amplitude, float frequency) {
    (void)ctx;
    return maque::rt::terrain_height_at_xz(x, z, amplitude, frequency);
}

float render3d_stat(void* ctx, const char* kind) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e || !kind) return 0.0F;
    const mq_renderer_cull_stats& s = e->last_3d_stats;
    const std::string k(kind);
    if (k == "total") return (float)s.total_draws;
    if (k == "rendered") return (float)s.rendered_draws;
    if (k == "layer") return (float)s.layer_culled;
    if (k == "distance") return (float)s.distance_culled;
    if (k == "frustum") return (float)s.frustum_culled;
    if (k == "small") return (float)s.small_culled;
    if (k == "occlusion") return (float)s.occlusion_culled;
    if (k == "shadow_draws") return (float)s.shadow_draws;
    if (k == "shadow_culled") return (float)s.shadow_culled;
    if (k == "csm_cascades") return (float)s.csm_cascades;
    if (k == "hiz") return (float)s.hiz_active;
    if (k == "grass_chunks_total") return (float)s.grass_chunks_total;
    if (k == "grass_chunks_vis") return (float)s.grass_chunks_visible;
    if (k == "grass_blades") return (float)s.grass_blades_total;
    if (k == "occluders") return (float)s.occluder_count;
    return 0.0F;
}

float lod_get_active(void* ctx, float id_f) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e || !e->scene) return -1.0F;
    const int id = (int)std::lround(id_f);
    const mq_type_desc* dl = nullptr;
    auto* lb = maque::rt::comp_by_name(*e, id, "render.LodGroup", &dl);
    const auto* lg = (lb && dl) ? maque::rt::as_component<render::LodGroup>(dl, lb->data()) : nullptr;
    return lg ? (float)lg->active_lod : -1.0F;
}

float lod_set_force(void* ctx, float id_f, float level_f) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e || !e->scene) return 0.0F;
    const int id = (int)std::lround(id_f);
    maque::rt::SceneNode* n = e->scene->at(id);
    auto* lg = n ? maque::rt::component<render::LodGroup>(*n) : nullptr;
    if (!lg) return 0.0F;
    lg->forced_lod = (int32_t)std::lround(level_f);
    return 1.0F;
}

/* 动态设置 LodGroup 某级的 mesh_path：脚本拿到 mesh_upload_batch 句柄后可直接绑定
 * "runtime://<handle>"（重载/多次上传导致句柄递增时不必在 .scn 里写死句柄）。 */
float lod_set_mesh_path(void* ctx, float id_f, float level_f, const char* mesh_path) {
    auto* e = static_cast<Engine*>(ctx);
    if (!e || !e->scene) return 0.0F;
    const int id = (int)std::lround(id_f);
    const int level = (int)std::lround(level_f);
    maque::rt::SceneNode* n = e->scene->at(id);
    auto* lg = n ? maque::rt::component<render::LodGroup>(*n) : nullptr;
    if (!lg || level < 0 || (size_t)level >= lg->levels.size()) return 0.0F;
    lg->levels[(size_t)level].mesh_path = mesh_path ? mesh_path : "";
    e->lod_prev_level.erase(id);          /* 下一帧重新评估（避免旧迟滞状态） */
    return 1.0F;
}

}  // namespace host
