/* 动态天气预设与太阳昼夜光学模型（plans/39）：纯数学头，可独立单元测试。 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace maque::rt {

struct WeatherTarget {
    float cloud_coverage = 0.30F;
    float cloud_density = 0.95F;
    float cloud_speed = 0.75F;
    float wind_speed = 2.6F;
    float wind_gust = 0.55F;
    float wind_turbulence = 0.45F;
    int32_t precip_type = 0;          /* 0=None 1=Rain 2=Snow */
    float precip_intensity = 0.0F;
    bool lightning_enabled = false;
    float lightning_freq = 0.20F;
    float target_wetness = 0.0F;
    float target_snow = 0.0F;
    float fog_density = 0.0045F;
    float fog_height = 0.0F;
    float fog_height_falloff = 0.08F;
    float fog_inscatter = 0.50F;
    float fog_color[3] = { 0.58F, 0.70F, 0.84F };
    float light_attenuation = 1.0F;   /* 阴云/暴雨对太阳直射的削弱 */
};

struct SunState {
    float dir[3];          /* 指向太阳的单位向量（+Y 向上） */
    float light_dir[3];    /* 光传播方向（= -dir，夜晚退回月光俯射） */
    float color[3];        /* 线性太阳/月光色 */
    float intensity;       /* 方向光强度 */
    float elevation;       /* sin(高度角) ∈ [-1, 1] */
    float sky_env[3];      /* 半球天空环境色 */
    float ground_env[3];   /* 半球地面环境色 */
};

inline WeatherTarget weather_preset_target(int32_t preset) {
    WeatherTarget t{};
    switch (preset) {
        case 0: /* Clear 晴朗 */
            t.cloud_coverage = 0.26F; t.cloud_density = 0.85F; t.cloud_speed = 0.7F;
            t.wind_speed = 2.4F; t.wind_gust = 0.50F; t.wind_turbulence = 0.40F;
            t.precip_type = 0; t.precip_intensity = 0.0F;
            t.target_wetness = 0.0F; t.target_snow = 0.0F;
            t.fog_density = 0.0038F; t.fog_height_falloff = 0.10F; t.fog_inscatter = 0.55F;
            t.fog_color[0] = 0.56F; t.fog_color[1] = 0.69F; t.fog_color[2] = 0.86F;
            t.light_attenuation = 1.0F;
            break;
        case 1: /* Cloudy 多云 */
            t.cloud_coverage = 0.58F; t.cloud_density = 1.15F; t.cloud_speed = 1.1F;
            t.wind_speed = 3.8F; t.wind_gust = 0.85F; t.wind_turbulence = 0.65F;
            t.precip_type = 0; t.precip_intensity = 0.0F;
            t.fog_density = 0.0055F; t.fog_height_falloff = 0.06F; t.fog_inscatter = 0.35F;
            t.fog_color[0] = 0.52F; t.fog_color[1] = 0.59F; t.fog_color[2] = 0.68F;
            t.light_attenuation = 0.76F;
            break;
        case 2: /* Overcast 阴天 */
            t.cloud_coverage = 0.86F; t.cloud_density = 1.45F; t.cloud_speed = 1.2F;
            t.wind_speed = 4.2F; t.wind_gust = 0.90F; t.wind_turbulence = 0.70F;
            t.fog_density = 0.0090F; t.fog_height_falloff = 0.04F; t.fog_inscatter = 0.12F;
            t.fog_color[0] = 0.38F; t.fog_color[1] = 0.42F; t.fog_color[2] = 0.48F;
            t.light_attenuation = 0.42F;
            break;
        case 3: /* Rain 小~中雨 */
            t.cloud_coverage = 0.88F; t.cloud_density = 1.55F; t.cloud_speed = 1.8F;
            t.wind_speed = 5.6F; t.wind_gust = 1.25F; t.wind_turbulence = 0.95F;
            t.precip_type = 1; t.precip_intensity = 0.72F;
            t.target_wetness = 0.85F; t.target_snow = 0.0F;
            t.fog_density = 0.0145F; t.fog_height_falloff = 0.03F; t.fog_inscatter = 0.08F;
            t.fog_color[0] = 0.28F; t.fog_color[1] = 0.33F; t.fog_color[2] = 0.40F;
            t.light_attenuation = 0.36F;
            break;
        case 4: /* Storm 雷暴雨 */
            t.cloud_coverage = 0.96F; t.cloud_density = 1.85F; t.cloud_speed = 2.6F;
            t.wind_speed = 9.2F; t.wind_gust = 2.00F; t.wind_turbulence = 1.45F;
            t.precip_type = 1; t.precip_intensity = 1.0F;
            t.lightning_enabled = true; t.lightning_freq = 0.42F;
            t.target_wetness = 1.0F; t.target_snow = 0.0F;
            t.fog_density = 0.0185F; t.fog_height_falloff = 0.025F; t.fog_inscatter = 0.05F;
            t.fog_color[0] = 0.16F; t.fog_color[1] = 0.20F; t.fog_color[2] = 0.27F;
            t.light_attenuation = 0.24F;
            break;
        case 5: /* Snow 降雪 */
            t.cloud_coverage = 0.78F; t.cloud_density = 1.35F; t.cloud_speed = 0.9F;
            t.wind_speed = 3.2F; t.wind_gust = 0.75F; t.wind_turbulence = 0.80F;
            t.precip_type = 2; t.precip_intensity = 0.85F;
            t.target_wetness = 0.10F; t.target_snow = 0.92F;
            t.fog_density = 0.0135F; t.fog_height_falloff = 0.03F; t.fog_inscatter = 0.20F;
            t.fog_color[0] = 0.62F; t.fog_color[1] = 0.69F; t.fog_color[2] = 0.78F;
            t.light_attenuation = 0.60F;
            break;
        case 6: /* Foggy 清晨浓雾 */
            t.cloud_coverage = 0.48F; t.cloud_density = 1.05F; t.cloud_speed = 0.5F;
            t.wind_speed = 1.4F; t.wind_gust = 0.30F; t.wind_turbulence = 0.25F;
            t.target_wetness = 0.28F; t.target_snow = 0.0F;
            t.fog_density = 0.0320F; t.fog_height = 0.5F; t.fog_height_falloff = 0.18F; t.fog_inscatter = 0.75F;
            t.fog_color[0] = 0.64F; t.fog_color[1] = 0.70F; t.fog_color[2] = 0.76F;
            t.light_attenuation = 0.62F;
            break;
        default:
            break;
    }
    return t;
}

/* 昼夜太阳位置、物理色温、光照强度与半球环境色计算 */
inline SunState compute_sun_state(float time_of_day, float azimuth_deg, float cloud_coverage,
                                  float lightning_flash) {
    constexpr float kPi = 3.14159265358979323846F;
    float hr = std::fmod(time_of_day, 24.0F);
    if (hr < 0.0F) hr += 24.0F;

    /* 6:00 日出(0°), 12:00 正午(最高 ~68°), 18:00 日落(0°), 0:00 午夜(-68°) */
    const float day_angle = (hr - 6.0F) / 24.0F * (2.0F * kPi);
    const float elev_rad = std::sin(day_angle) * (68.0F * kPi / 180.0F);
    const float az_rad = azimuth_deg * (kPi / 180.0F) + std::cos(day_angle) * 0.45F;
    const float ce = std::cos(elev_rad);
    const float se = std::sin(elev_rad);

    SunState s{};
    s.dir[0] = ce * std::sin(az_rad);
    s.dir[1] = se;
    s.dir[2] = ce * std::cos(az_rad);
    const float dl = std::sqrt(s.dir[0] * s.dir[0] + s.dir[1] * s.dir[1] + s.dir[2] * s.dir[2]);
    if (dl > 1e-6F) { s.dir[0] /= dl; s.dir[1] /= dl; s.dir[2] /= dl; }
    s.elevation = s.dir[1];

    const float ov = std::clamp(cloud_coverage, 0.0F, 1.0F);
    const float day_t = std::clamp((se + 0.08F) / 0.30F, 0.0F, 1.0F);
    const float noon_t = std::clamp(se / 0.55F, 0.0F, 1.0F);
    const float sunset_t = std::exp(-std::pow((se - 0.08F) * 5.0F, 2.0F));

    if (se > -0.05F) {
        /* 白天/日出/黄昏：方向光指向地面 */
        s.light_dir[0] = -s.dir[0];
        s.light_dir[1] = -std::max(s.dir[1], 0.14F); /* 防极低掠射导致阴影无限拉长 */
        s.light_dir[2] = -s.dir[2];
        const float ll = std::sqrt(s.light_dir[0] * s.light_dir[0] +
                                   s.light_dir[1] * s.light_dir[1] +
                                   s.light_dir[2] * s.light_dir[2]);
        if (ll > 1e-6F) { s.light_dir[0] /= ll; s.light_dir[1] /= ll; s.light_dir[2] /= ll; }

        const float warm_r = 1.00F, warm_g = 0.46F, warm_b = 0.18F;
        const float noon_r = 1.00F, noon_g = 0.96F, noon_b = 0.90F;
        s.color[0] = warm_r + (noon_r - warm_r) * noon_t;
        s.color[1] = warm_g + (noon_g - warm_g) * noon_t;
        s.color[2] = warm_b + (noon_b - warm_b) * noon_t;
        s.intensity = (0.75F + 2.45F * std::sqrt(std::max(se, 0.0F))) * (1.0F - ov * 0.68F);
    } else {
        /* 夜晚：冷蓝月光高角俯射 */
        s.light_dir[0] = -0.35F;
        s.light_dir[1] = -0.86F;
        s.light_dir[2] = -0.37F;
        s.color[0] = 0.42F; s.color[1] = 0.56F; s.color[2] = 0.88F;
        s.intensity = 0.36F * (1.0F - ov * 0.55F);
    }

    /* 闪电瞬时强冷白光脉冲 */
    if (lightning_flash > 0.01F) {
        s.intensity += lightning_flash * 2.8F;
        s.color[0] = std::min(1.0F, s.color[0] + lightning_flash * 0.35F);
        s.color[1] = std::min(1.0F, s.color[1] + lightning_flash * 0.45F);
        s.color[2] = std::min(1.0F, s.color[2] + lightning_flash * 0.65F);
    }

    /* 半球环境色（供 PBR 与草地共享） */
    const float sky_day[3] = { 0.34F, 0.50F, 0.78F };
    const float sky_sunset[3] = { 0.62F, 0.34F, 0.24F };
    const float sky_night[3] = { 0.04F, 0.06F, 0.13F };
    const float grd_day[3] = { 0.16F, 0.18F, 0.12F };
    const float grd_night[3] = { 0.02F, 0.025F, 0.035F };
    for (int i = 0; i < 3; ++i) {
        float sk = sky_night[i] + (sky_day[i] - sky_night[i]) * day_t;
        sk = sk + (sky_sunset[i] - sk) * (sunset_t * 0.65F * (1.0F - ov * 0.6F));
        sk = sk * (1.0F - ov * 0.32F) + lightning_flash * 0.55F;
        s.sky_env[i] = sk;
        s.ground_env[i] = (grd_night[i] + (grd_day[i] - grd_night[i]) * day_t) * (1.0F - ov * 0.28F)
                          + lightning_flash * 0.20F;
    }
    return s;
}

}  // namespace maque::rt
