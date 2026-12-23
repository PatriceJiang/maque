/* LOD / 动态天气 / 确定性程序化地形单元测试（plans/39；零窗口/GPU 依赖）。 */
#include "../src/render/lod_math.h"
#include "../src/render/terrain_math.h"
#include "../src/render/weather_math.h"

#include <cmath>
#include <print>

namespace {

int g_fail = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::print(stderr, "FAIL {}:{} ({})\n", __FILE__, __LINE__, #cond); \
        ++g_fail; \
    } \
} while (0)

void test_terrain_math() {
    using namespace maque::rt;
    /* 振幅 0 = 严格平地 */
    CHECK(terrain_height_at_xz(12.3F, -7.8F, 0.0F, 0.08F) == 0.0F);
    float n0[3];
    terrain_normal_at_xz(12.3F, -7.8F, 0.0F, 0.08F, n0);
    CHECK(n0[0] == 0.0F && n0[1] == 1.0F && n0[2] == 0.0F);

    /* 非零振幅：确定性、有界、法线归一化且朝上 */
    const float h1 = terrain_height_at_xz(5.5F, -3.2F, 2.0F, 0.08F);
    const float h2 = terrain_height_at_xz(5.5F, -3.2F, 2.0F, 0.08F);
    CHECK(h1 == h2);
    CHECK(std::fabs(h1) <= 2.05F);
    float n1[3];
    terrain_normal_at_xz(5.5F, -3.2F, 2.0F, 0.08F, n1);
    const float len = std::sqrt(n1[0] * n1[0] + n1[1] * n1[1] + n1[2] * n1[2]);
    CHECK(std::fabs(len - 1.0F) < 1e-4F);
    CHECK(n1[1] > 0.5F);
}

void test_lod_distance_hysteresis_crossfade() {
    using namespace maque::rt;
    LodEvalInput in{};
    in.mode = 0;
    in.thresholds = { 15.0F, 35.0F, 70.0F };
    in.cull_distance = 85.0F;
    in.hysteresis = 0.08F;

    in.distance = 8.0F;
    CHECK(evaluate_lod_levels(in).primary_lod == 0);
    in.distance = 22.0F;
    CHECK(evaluate_lod_levels(in).primary_lod == 1);
    in.distance = 50.0F;
    CHECK(evaluate_lod_levels(in).primary_lod == 2);
    in.distance = 95.0F;
    CHECK(evaluate_lod_levels(in).primary_lod == -1);

    /* 迟滞防抖：prev_lod=0 时走过阈值 15.0 一点点（15.6 < 15*1.08=16.2）仍维持 LOD0 */
    in.prev_lod = 0;
    in.distance = 15.6F;
    CHECK(evaluate_lod_levels(in).primary_lod == 0);
    in.distance = 16.5F;
    CHECK(evaluate_lod_levels(in).primary_lod == 1);

    /* 强制锁定 LOD */
    in.forced_lod = 2;
    in.distance = 3.0F;
    CHECK(evaluate_lod_levels(in).primary_lod == 2);

    /* Dither Crossfade：过渡区间 [12..15] 内发出主级渐出 + 次级渐入且权重互补 */
    in.forced_lod = -1;
    in.prev_lod = -1;
    in.crossfade_width = 3.0F;
    in.distance = 13.5F;
    const LodEvalResult cf = evaluate_lod_levels(in);
    CHECK(cf.primary_lod == 0);
    CHECK(cf.secondary_lod == 1);
    CHECK(cf.primary_fade < 0.0F);
    CHECK(cf.secondary_fade > 0.0F);
    CHECK(std::fabs(cf.secondary_fade + cf.primary_fade) < 1e-4F);
}

void test_lod_screen_size() {
    using namespace maque::rt;
    LodEvalInput in{};
    in.mode = 1;
    in.thresholds = { 0.30F, 0.12F, 0.04F };
    in.cull_screen_height = 0.015F;
    in.hysteresis = 0.05F;

    in.screen_height = 0.45F;
    CHECK(evaluate_lod_levels(in).primary_lod == 0);
    in.screen_height = 0.20F;
    CHECK(evaluate_lod_levels(in).primary_lod == 1);
    in.screen_height = 0.06F;
    CHECK(evaluate_lod_levels(in).primary_lod == 2);
    in.screen_height = 0.008F;
    CHECK(evaluate_lod_levels(in).primary_lod == -1);
}

void test_weather_presets_and_sun() {
    using namespace maque::rt;
    const WeatherTarget clear = weather_preset_target(0);
    const WeatherTarget rain = weather_preset_target(3);
    const WeatherTarget storm = weather_preset_target(4);
    const WeatherTarget snow = weather_preset_target(5);

    CHECK(clear.precip_type == 0 && clear.target_wetness == 0.0F);
    CHECK(rain.precip_type == 1 && rain.precip_intensity > 0.5F && rain.target_wetness > 0.5F);
    CHECK(storm.lightning_enabled && storm.wind_speed > rain.wind_speed);
    CHECK(snow.precip_type == 2 && snow.target_snow > 0.7F);

    const SunState noon = compute_sun_state(12.0F, 35.0F, 0.2F, 0.0F);
    const SunState dusk = compute_sun_state(17.75F, 35.0F, 0.2F, 0.0F);
    const SunState night = compute_sun_state(23.5F, 35.0F, 0.2F, 0.0F);
    const SunState flash = compute_sun_state(23.5F, 35.0F, 0.9F, 1.0F);

    CHECK(noon.elevation > 0.80F && noon.intensity > 1.8F);
    CHECK(dusk.elevation > 0.0F && dusk.elevation < 0.25F);
    CHECK(dusk.color[0] > dusk.color[2] + 0.3F);       /* 黄昏暖橙色温 */
    CHECK(night.elevation < -0.5F);
    CHECK(night.color[2] > night.color[0] + 0.2F);     /* 夜晚冷蓝月光 */
    CHECK(flash.intensity > night.intensity + 2.0F);   /* 闪电瞬时增亮 */
}

}  // namespace

int main() {
    test_terrain_math();
    test_lod_distance_hysteresis_crossfade();
    test_lod_screen_size();
    test_weather_presets_and_sun();
    if (g_fail) {
        std::print(stderr, "lod_weather_test: {} FAILED\n", g_fail);
        return 1;
    }
    std::print("lod_weather_test: PASS\n");
    return 0;
}
