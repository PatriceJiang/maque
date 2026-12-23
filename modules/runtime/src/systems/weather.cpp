/* 动态天气系统（plans/39）：昼夜太阳、预设平滑过渡、统一风场、雷暴闪电、表面湿润/积雪与环绕相机降水粒子。 */
#include "../runtime_engine.h"
#include "../render/weather_math.h"

namespace maque::rt {

namespace {

float lerp_f(float a, float b, float t) { return a + (b - a) * t; }

void apply_target_immediate(WeatherState& w, const WeatherTarget& t) {
    w.cloud_coverage = t.cloud_coverage;
    w.cloud_density = t.cloud_density;
    w.cloud_speed = t.cloud_speed;
    w.wind_speed = t.wind_speed;
    w.wind_gust = t.wind_gust;
    w.wind_turbulence = t.wind_turbulence;
    w.precip_type = t.precip_type;
    w.precip_intensity = t.precip_intensity;
    w.lightning_enabled = t.lightning_enabled;
    w.lightning_freq = t.lightning_freq;
    w.wetness = t.target_wetness;
    w.snow_coverage = t.target_snow;
    w.fog_density = t.fog_density;
    w.fog_height = t.fog_height;
    w.fog_height_falloff = t.fog_height_falloff;
    w.fog_inscatter = t.fog_inscatter;
    for (int i = 0; i < 3; ++i) w.fog_color[i] = t.fog_color[i];
}

uint32_t weather_hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float weather_h01(uint32_t x) {
    return (float)(weather_hash(x) & 0x00FFFFFFu) / 16777216.0F;
}

}  // namespace

void Engine::weather_reset() {
    weather_rt = WeatherState{};
    for (auto& gi : grass_interactors) {
        gi.pos_radius[0] = gi.pos_radius[1] = gi.pos_radius[2] = gi.pos_radius[3] = 0.0F;
    }
    lod_prev_level.clear();
}

/* 查找场景中优先级最高的启用 render.Weather 组件 */
static const render::Weather* find_active_weather(Engine& eng, int* out_entity) {
    if (!eng.scene) return nullptr;
    std::vector<int> ids;
    eng.scene->collect_preorder(ids);
    const render::Weather* best = nullptr;
    int best_ent = -1;
    int32_t best_prio = INT32_MIN;
    for (int id : ids) {
        if (!node_active_effective(eng, id)) continue;
        const mq_type_desc* dw = nullptr;
        auto* wb = comp_by_name(eng, id, "render.Weather", &dw);
        const auto* wc = (wb && dw) ? as_component<render::Weather>(dw, wb->data()) : nullptr;
        if (!wc || !wc->enabled) continue;
        if (!best || wc->priority > best_prio) {
            best = wc;
            best_ent = id;
            best_prio = wc->priority;
        }
    }
    if (out_entity) *out_entity = best_ent;
    return best;
}

void Engine::weather_sync_from_scene(bool first_init) {
    if (!cfg.weather_enabled) {
        weather_rt.active = false;
        return;
    }
    int ent = -1;
    const render::Weather* wc = find_active_weather(*this, &ent);
    if (!wc) {
        if (!weather_rt.script_override) weather_rt.active = false;
        return;
    }
    weather_rt.active = true;
    weather_rt.source_entity = ent;
    if (first_init || !weather_rt.initialized) {
        weather_rt.initialized = true;
        weather_rt.time_of_day = wc->time_of_day;
        weather_rt.time_speed = wc->time_speed;
        weather_rt.sun_azimuth = wc->sun_azimuth;
        weather_rt.auto_sun_light = wc->auto_sun_light;
        weather_rt.procedural_sky = wc->procedural_sky;
        weather_rt.cloud_altitude = wc->cloud_altitude;
        float wx = wc->wind_direction.x, wz = wc->wind_direction.y;
        const float wl = std::sqrt(wx * wx + wz * wz);
        if (wl > 1e-4F) { wx /= wl; wz /= wl; } else { wx = 1.0F; wz = 0.0F; }
        weather_rt.wind_dir[0] = wx;
        weather_rt.wind_dir[1] = wz;
        weather_rt.wind_gust_freq = wc->wind_gust_frequency;
        weather_rt.precip_area = std::max(wc->precipitation_area, 6.0F);
        weather_rt.precip_height = std::max(wc->precipitation_height, 4.0F);
        weather_rt.preset = (int32_t)wc->preset;

        if (wc->preset != render::WeatherPreset::Custom) {
            WeatherTarget t = weather_preset_target((int32_t)wc->preset);
            apply_target_immediate(weather_rt, t);
            /* 若场景组件显式指定了非零湿度/积雪/降水/高度雾，保留显式值 */
            if (wc->wetness > 0.0F) weather_rt.wetness = wc->wetness;
            if (wc->snow_coverage > 0.0F) weather_rt.snow_coverage = wc->snow_coverage;
            if (wc->precipitation_intensity > 0.0F) {
                weather_rt.precip_type = (int32_t)wc->precipitation_type;
                weather_rt.precip_intensity = wc->precipitation_intensity;
            }
            if (wc->fog_height_falloff > 0.0F) {
                weather_rt.fog_height = wc->fog_height;
                weather_rt.fog_height_falloff = wc->fog_height_falloff;
            }
            weather_rt.target = t;
            weather_rt.has_target = false;
        } else {
            weather_rt.cloud_coverage = wc->cloud_coverage;
            weather_rt.cloud_density = wc->cloud_density;
            weather_rt.cloud_speed = wc->cloud_speed;
            weather_rt.wind_speed = wc->wind_speed;
            weather_rt.wind_gust = wc->wind_gust_strength;
            weather_rt.wind_turbulence = wc->wind_turbulence;
            weather_rt.precip_type = (int32_t)wc->precipitation_type;
            weather_rt.precip_intensity = wc->precipitation_intensity;
            weather_rt.lightning_enabled = wc->lightning_enabled;
            weather_rt.lightning_freq = wc->lightning_frequency;
            weather_rt.wetness = wc->wetness;
            weather_rt.snow_coverage = wc->snow_coverage;
            weather_rt.fog_height = wc->fog_height;
            weather_rt.fog_height_falloff = wc->fog_height_falloff;
            weather_rt.fog_inscatter = wc->fog_inscatter;
        }
    }
}

void Engine::weather_set_preset(int32_t preset, float transition_sec) {
    weather_rt.active = true;
    weather_rt.initialized = true;
    weather_rt.script_override = true;
    weather_rt.preset = std::clamp(preset, 0, 7);
    const WeatherTarget tgt = weather_preset_target(weather_rt.preset);
    if (transition_sec <= 1e-3F) {
        apply_target_immediate(weather_rt, tgt);
        weather_rt.has_target = false;
        weather_rt.transition_rem = 0.0F;
    } else {
        weather_rt.target = tgt;
        weather_rt.has_target = true;
        weather_rt.transition_total = transition_sec;
        weather_rt.transition_rem = transition_sec;
        /* 降水类型立刻切换到目标（强度平滑插值） */
        if (tgt.precip_type != 0) weather_rt.precip_type = tgt.precip_type;
        weather_rt.lightning_enabled = tgt.lightning_enabled;
        weather_rt.lightning_freq = tgt.lightning_freq;
    }
}

void Engine::weather_step(float dt) {
    if (!cfg.weather_enabled) return;
    if (!weather_rt.initialized) weather_sync_from_scene(true);
    if (!weather_rt.active) return;

    weather_rt.sim_time += dt;
    if (std::fabs(weather_rt.time_speed) > 1e-6F) {
        weather_rt.time_of_day = std::fmod(weather_rt.time_of_day + weather_rt.time_speed * dt, 24.0F);
        if (weather_rt.time_of_day < 0.0F) weather_rt.time_of_day += 24.0F;
    }

    /* 平滑天气预设插值 */
    if (weather_rt.has_target && weather_rt.transition_rem > 0.0F) {
        const float alpha = std::clamp(dt / std::max(weather_rt.transition_rem, 1e-4F), 0.0F, 1.0F);
        const WeatherTarget& t = weather_rt.target;
        weather_rt.cloud_coverage = lerp_f(weather_rt.cloud_coverage, t.cloud_coverage, alpha);
        weather_rt.cloud_density = lerp_f(weather_rt.cloud_density, t.cloud_density, alpha);
        weather_rt.cloud_speed = lerp_f(weather_rt.cloud_speed, t.cloud_speed, alpha);
        weather_rt.wind_speed = lerp_f(weather_rt.wind_speed, t.wind_speed, alpha);
        weather_rt.wind_gust = lerp_f(weather_rt.wind_gust, t.wind_gust, alpha);
        weather_rt.wind_turbulence = lerp_f(weather_rt.wind_turbulence, t.wind_turbulence, alpha);
        weather_rt.precip_intensity = lerp_f(weather_rt.precip_intensity, t.precip_intensity, alpha);
        weather_rt.wetness = lerp_f(weather_rt.wetness, t.target_wetness, alpha);
        weather_rt.snow_coverage = lerp_f(weather_rt.snow_coverage, t.target_snow, alpha);
        weather_rt.fog_density = lerp_f(weather_rt.fog_density, t.fog_density, alpha);
        weather_rt.fog_height = lerp_f(weather_rt.fog_height, t.fog_height, alpha);
        weather_rt.fog_height_falloff = lerp_f(weather_rt.fog_height_falloff, t.fog_height_falloff, alpha);
        weather_rt.fog_inscatter = lerp_f(weather_rt.fog_inscatter, t.fog_inscatter, alpha);
        for (int i = 0; i < 3; ++i)
            weather_rt.fog_color[i] = lerp_f(weather_rt.fog_color[i], t.fog_color[i], alpha);
        weather_rt.transition_rem -= dt;
        if (weather_rt.transition_rem <= 0.0F) {
            weather_rt.has_target = false;
            weather_rt.precip_type = t.precip_type;
        }
    } else {
        /* 表面湿润与积雪自然缓慢响应当前降水 */
        if (weather_rt.precip_type == 1 && weather_rt.precip_intensity > 0.05F) {
            weather_rt.wetness = std::min(1.0F, weather_rt.wetness + dt * 0.14F * weather_rt.precip_intensity);
            weather_rt.snow_coverage = std::max(0.0F, weather_rt.snow_coverage - dt * 0.12F);
        } else if (weather_rt.precip_type == 2 && weather_rt.precip_intensity > 0.05F) {
            weather_rt.snow_coverage = std::min(1.0F, weather_rt.snow_coverage + dt * 0.10F * weather_rt.precip_intensity);
        } else {
            weather_rt.wetness = std::max(0.0F, weather_rt.wetness - dt * 0.035F);
        }
    }

    /* 雷暴闪电：确定性 RNG 触发短脉冲，然后指数衰减 */
    if (weather_rt.lightning_flash > 0.0F) {
        weather_rt.lightning_flash = std::max(0.0F, weather_rt.lightning_flash - dt * 4.2F);
    }
    if (weather_rt.lightning_enabled && weather_rt.lightning_freq > 1e-3F) {
        weather_rt.lightning_cooldown -= dt;
        if (weather_rt.lightning_cooldown <= 0.0F) {
            const float u = (float)next_rng() / 4294967296.0F;
            if (u < weather_rt.lightning_freq * dt * 2.5F) {
                weather_rt.lightning_flash = 0.85F + 0.15F * ((float)next_rng() / 4294967296.0F);
                weather_rt.lightning_cooldown = 1.8F + 3.2F * ((float)next_rng() / 4294967296.0F);
            }
        }
    }

    /* 太阳高度、方向、物理色温、光照强度与半球环境色 */
    const SunState sun = compute_sun_state(weather_rt.time_of_day, weather_rt.sun_azimuth,
                                           weather_rt.cloud_coverage, weather_rt.lightning_flash);
    std::memcpy(weather_rt.sun_dir, sun.dir, sizeof(float) * 3);
    std::memcpy(weather_rt.light_dir, sun.light_dir, sizeof(float) * 3);
    std::memcpy(weather_rt.sun_color, sun.color, sizeof(float) * 3);
    weather_rt.sun_intensity = sun.intensity;
    weather_rt.sun_elevation = sun.elevation;
    std::memcpy(weather_rt.sky_env, sun.sky_env, sizeof(float) * 3);
    std::memcpy(weather_rt.ground_env, sun.ground_env, sizeof(float) * 3);
}

void Engine::fill_weather(mq_renderer_frame3d& fr) {
    fr.weather = mq_renderer_weather{};
    if (!cfg.weather_enabled) return;
    if (!weather_rt.initialized) weather_sync_from_scene(true);
    if (!weather_rt.active) return;

    /* 仅首帧前确保太阳态已算好（如 --shot-frame 0） */
    const SunState sun = compute_sun_state(weather_rt.time_of_day, weather_rt.sun_azimuth,
                                           weather_rt.cloud_coverage, weather_rt.lightning_flash);
    std::memcpy(weather_rt.sun_dir, sun.dir, sizeof(float) * 3);
    std::memcpy(weather_rt.light_dir, sun.light_dir, sizeof(float) * 3);
    std::memcpy(weather_rt.sun_color, sun.color, sizeof(float) * 3);
    weather_rt.sun_intensity = sun.intensity;
    weather_rt.sun_elevation = sun.elevation;
    std::memcpy(weather_rt.sky_env, sun.sky_env, sizeof(float) * 3);
    std::memcpy(weather_rt.ground_env, sun.ground_env, sizeof(float) * 3);

    mq_renderer_weather& w = fr.weather;
    w.enabled = 1;
    w.procedural_sky = weather_rt.procedural_sky ? 1 : 0;
    w.time = weather_rt.sim_time;
    w.time_of_day = weather_rt.time_of_day;
    w.sun_dir[0] = weather_rt.sun_dir[0];
    w.sun_dir[1] = weather_rt.sun_dir[1];
    w.sun_dir[2] = weather_rt.sun_dir[2];
    w.sun_elevation = weather_rt.sun_elevation;
    w.cloud_coverage = weather_rt.cloud_coverage;
    w.cloud_density = weather_rt.cloud_density;
    w.cloud_speed = weather_rt.cloud_speed;
    w.cloud_altitude = weather_rt.cloud_altitude;
    w.wind_dir[0] = weather_rt.wind_dir[0];
    w.wind_dir[1] = weather_rt.wind_dir[1];
    w.wind_speed = weather_rt.wind_speed;
    w.wind_gust = weather_rt.wind_gust;
    w.wind_gust_freq = weather_rt.wind_gust_freq;
    w.wind_turbulence = weather_rt.wind_turbulence;
    w.wetness = weather_rt.wetness;
    w.snow_coverage = weather_rt.snow_coverage;
    w.lightning_flash = weather_rt.lightning_flash;
    w.fog_height = weather_rt.fog_height;
    w.fog_height_falloff = weather_rt.fog_height_falloff;
    w.fog_inscatter = weather_rt.fog_inscatter;

    /* 同步半球环境光：让草地/建筑/地面自然匹配当前昼夜与阴晴 */
    for (int i = 0; i < 3; ++i) {
        fr.env.env_sky_color[i] = weather_rt.sky_env[i];
        fr.env.env_ground_color[i] = weather_rt.ground_env[i];
        fr.env.env_color[i] = 0.5F * (weather_rt.sky_env[i] + weather_rt.ground_env[i]);
    }
    fr.env.intensity = 1.0F;

    /* 当场景未显式关掉或使用天气自带雾参数时，把天气雾写入 atmosphere */
    if (weather_rt.fog_density > 1e-5F) {
        const float day_scale = std::clamp((weather_rt.sun_elevation + 0.14F) / 0.34F, 0.14F, 1.0F);
        fr.atmosphere.fog_mode = 2;    /* Exp2 + height falloff */
        fr.atmosphere.fog_density = weather_rt.fog_density;
        for (int i = 0; i < 3; ++i)
            fr.atmosphere.fog_color[i] = weather_rt.fog_color[i] * day_scale + weather_rt.lightning_flash * 0.25F;
        fr.atmosphere.fog_color[3] = 1.0F;
    }
}

/* GPU 环绕相机无限空间降水粒子（雨丝拉伸 / 飘落雪花）：
 * 零逐滴 CPU 状态存储，采用确定性世界坐标模运算，相机移到任意位置雨雪永远平滑环绕。 */
void Engine::weather_emit_precipitation(const float eye[3],
                                        std::vector<mq_renderer_particle>& out_particles,
                                        std::vector<mq_renderer_particle_system>& out_systems) {
    if (!cfg.weather_enabled || !cfg.particles_enabled || !weather_rt.active) return;
    if (weather_rt.precip_type == 0 || weather_rt.precip_intensity <= 0.01F) return;

    const bool is_rain = (weather_rt.precip_type == 1);
    const float inten = std::clamp(weather_rt.precip_intensity, 0.0F, 1.0F);
    const uint32_t count = is_rain
        ? (uint32_t)std::clamp((int)std::lround(1400.0F * inten + 250.0F), 120, 2400)
        : (uint32_t)std::clamp((int)std::lround(900.0F * inten + 180.0F), 100, 1600);

    const float span_xz = std::max(weather_rt.precip_area, 8.0F);
    const float span_y = std::max(weather_rt.precip_height, 6.0F);
    const float half_xz = span_xz * 0.5F;
    const float half_y = span_y * 0.5F;
    const float t = weather_rt.sim_time;
    const float wx = weather_rt.wind_dir[0] * weather_rt.wind_speed;
    const float wz = weather_rt.wind_dir[1] * weather_rt.wind_speed;
    const float fall_v = is_rain ? (16.5F + 4.5F * inten) : (1.85F + 0.65F * inten);
    const float slant_rot = is_rain ? std::atan2(wx * 0.35F, fall_v) : 0.0F;
    const float day_bright = std::clamp((weather_rt.sun_elevation + 0.18F) / 0.40F, 0.25F, 1.0F)
                             + weather_rt.lightning_flash * 0.65F;

    mq_renderer_particle_system sys{};
    sys.texture = load_texture_srgb("builtin:/textures/particle_soft");
    sys.blend = 0;                /* Alpha blend */
    sys.facing = is_rain ? 1 : 0; /* 雨丝 Y 轴锁定垂直拉伸，雪花面向视平面 */
    sys.flags = 0;
    sys.first = (uint32_t)out_particles.size();
    sys.count = count;
    sys.layer = -1;

    auto wrap_around = [](float val, float center, float span) {
        const float rel = std::fmod(val - center + span * 0.5F, span);
        return center - span * 0.5F + (rel < 0.0F ? rel + span : rel);
    };

    out_particles.reserve(out_particles.size() + count);
    for (uint32_t i = 0; i < count; ++i) {
        const float rx = weather_h01(i * 1973u + 17u);
        const float ry = weather_h01(i * 9277u + 53u);
        const float rz = weather_h01(i * 26699u + 97u);
        const float rs = weather_h01(i * 3571u + 131u);

        float vx = wx * (is_rain ? 0.35F : 0.45F);
        float vz = wz * (is_rain ? 0.35F : 0.45F);
        float sway_x = 0.0F, sway_z = 0.0F;
        if (!is_rain) {
            sway_x = std::sin(t * (1.4F + rs * 1.1F) + rx * 25.0F) * 0.65F;
            sway_z = std::cos(t * (1.1F + rs * 0.9F) + rz * 25.0F) * 0.65F;
        }
        const float px = wrap_around(rx * span_xz + vx * t + sway_x, eye[0], span_xz);
        const float py = wrap_around(ry * span_y - fall_v * (0.85F + 0.30F * rs) * t, eye[1] + 2.0F, span_y);
        const float pz = wrap_around(rz * span_xz + vz * t + sway_z, eye[2], span_xz);

        mq_renderer_particle p{};
        p.pos_size[0] = px;
        p.pos_size[1] = py;
        p.pos_size[2] = pz;
        if (is_rain) {
            p.pos_size[3] = 0.032F + 0.016F * rs;     /* 柔边细雨丝宽度 */
            p.color[0] = 0.76F * day_bright;
            p.color[1] = 0.84F * day_bright;
            p.color[2] = 0.96F * day_bright;
            p.color[3] = (0.42F + 0.35F * rs) * (0.45F + 0.55F * inten);
            p.misc[0] = slant_rot;
            p.misc[2] = 18.0F + 8.0F * rs;            /* 纵向拉伸成自然柔边雨线！ */
        } else {
            p.pos_size[3] = 0.085F + 0.075F * rs;     /* 雪花直径 */
            p.color[0] = 0.92F * day_bright;
            p.color[1] = 0.95F * day_bright;
            p.color[2] = 1.00F * day_bright;
            p.color[3] = (0.55F + 0.38F * rs) * (0.40F + 0.60F * inten);
            p.misc[0] = t * (0.8F + rs) + rx * 6.28F;
            p.misc[2] = 1.0F;
        }
        out_particles.push_back(p);
    }
    (void)half_xz; (void)half_y;
    out_systems.push_back(sys);
}

}  // namespace maque::rt
