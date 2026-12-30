/* 渲染、文本、离屏目标、Shader 图、相机交互与拾取状态结构。 */
#pragma once

#include "../runtime_scene.h"
#include "../render/weather_math.h"
#include <array>

namespace maque::rt {

struct ImguiFakePointer { int frame; float x, y; int type; };

/* 文本字体与两阶段字形管线（docs/13 §字形管线） */
struct FontEntry { std::string path; mq_font* font; };
struct FontAtlas {
    const mq_font* font;
    float size;
    int texture;
    uint32_t w, h, generation;
    /* R1 shared font page: this entry is inspector metadata for a size whose glyphs
     * live in the runtime page (texture/w/h describe the page, not a per-size texture).
     * glyph_texture() must ignore these; overflow fallback demotes the entry to a real
     * per-size texture entry. */
    bool page_shared = false;
};

/* 文本排版缓存：静态文本跳过每帧重复 HarfBuzz shaping（消除 2~19 次/帧/标签开销）。 */
struct TextCacheKey {
    const mq_font* font = nullptr;
    std::string text;
    float req_size = 0.0F, max_w = 0.0F, max_h = 0.0F, line_spacing = 0.0F, device_scale = 1.0F;
    float r = 1.0F, g = 1.0F, b = 1.0F, a = 1.0F;
    uint32_t wrap = 0, align = 0;
    int overflow = 0, bold = 0, italic = 0;
    bool operator==(const TextCacheKey& o) const = default;
};

struct TextCacheEntry {
    TextCacheKey key;
    float final_size = 0.0F;
    mq_text_metrics metrics{};
    std::vector<mq_text_glyph> glyphs;
    uint64_t last_used = 0;
};

struct PendingQuad {
    const mq_font* font; float size;            // 图集键
    int ax, ay, tw, th;                         // 图集内像素原点 + 字形位图尺寸（纹素）
    uint32_t cp;                                // 码点（跟踪用）
    float x, y, half_w, half_h;                 // 设计空间位置与半尺寸
    float r, g, b, a; int z;
    float rotation; int snap;                   // 节点旋转（屏幕空间弧度）与像素吸附
    float clip_x, clip_y, clip_w, clip_h;       // 裁剪矩形（设计坐标，屏幕 y 向下；w/h<=0=无）
    int mask = 0;                               // 程序化 alpha mask 链头（0=无）
};

/* plans/36：Doppler 音频上一帧世界位置 */
struct AudioPrevPos { float x = 0.0F, y = 0.0F, z = 0.0F; bool valid = false; };

/* 相机节点 RenderTexture 运行态（派生资源，不进快照/校验和）。 */
struct RenderTextureState {
    int entity = -1;
    int32_t handle = -1;
    int32_t width = 0, height = 0;
    int32_t filter = 1;
    int32_t update_mode = 0;
    int32_t msaa_samples = 0;   // 组件 render.RenderTexture.msaa_samples（0=跟随场景）
    std::string name;
    std::string uri;
    bool is_3d = false;
    bool include_ui = false;
    bool enabled = true;
    bool dirty = true;
    bool ready = false;
    uint64_t last_frame = 0;
    std::vector<uint8_t> capture_pixels;   /* Capture.camera 分块期间复用，避免每块重复 GPU readback */
    uint64_t capture_frame = UINT64_MAX;
};

struct CameraCaptureRequest { int entity = -1; std::string path; };

/* 场景资源全屏/精灵 Shader（docs/13） */
struct LoadedShaderPass { int entity = -1; int32_t handle = -1; bool sprite = false; };

struct ShaderGraphBuffer {
    std::string name;
    int32_t tex[2] = { -1, -1 };
    int32_t write = 0;                 /* 本帧写 tex[write]、读 tex[1-write] */
    int32_t w = 0, h = 0;
};

struct ShaderGraphPass {
    std::string name;
    std::string path;
    int32_t shader = -1;
    int32_t target_buffer = -1;        /* -1 = 主目标（背景层） */
    int32_t channels[4] = { -1, -1, -1, -1 };   /* 通道 → buffer 下标；-1 = 未绑定 */
};

struct LoadedShaderGraph {
    int entity = -1;
    std::string program_path;
    std::vector<ShaderGraphBuffer> buffers;
    std::vector<ShaderGraphPass> passes;
    bool sprite = false;               /* true = render.ShaderSprite 引用 program JSON */
    uint64_t start_frame = 0;
};

/* OrbitControls 触摸点状态 */
struct OrbitTouch { uint32_t id = 0; float x = 0.0F, y = 0.0F; bool active = false; };

/* 3D 拾取 / 碰撞查询命中结果（docs/19 §4、plans/36） */
struct PickHit {
    int entity = -1;
    float distance = 0.0F;
    float point[3] = { 0.0F, 0.0F, 0.0F };
};

/* 动态天气运行态（plans/39）：按固定步长推进，驱动天空/太阳光/风场/雨雪/闪电/湿润与积雪。 */
struct WeatherState {
    bool active = false;
    bool initialized = false;
    bool script_override = false;
    int source_entity = -1;
    int32_t preset = 0;
    float sim_time = 0.0F;
    float time_of_day = 10.5F;
    float time_speed = 0.0F;
    float sun_azimuth = 35.0F;
    bool auto_sun_light = true;
    bool procedural_sky = true;
    float sun_dir[3] = { 0.45F, 0.72F, 0.52F };
    float light_dir[3] = { -0.45F, -0.72F, -0.52F };
    float sun_color[3] = { 1.0F, 0.96F, 0.90F };
    float sun_intensity = 2.6F;
    float sun_elevation = 0.72F;
    float sky_env[3] = { 0.34F, 0.50F, 0.78F };
    float ground_env[3] = { 0.16F, 0.18F, 0.12F };
    float cloud_coverage = 0.30F;
    float cloud_density = 0.95F;
    float cloud_speed = 0.80F;
    float cloud_altitude = 120.0F;
    float wind_dir[2] = { 0.94F, 0.34F };
    float wind_speed = 2.8F;
    float wind_gust = 0.65F;
    float wind_gust_freq = 0.45F;
    float wind_turbulence = 0.50F;
    int32_t precip_type = 0;
    float precip_intensity = 0.0F;
    float precip_area = 24.0F;
    float precip_height = 16.0F;
    bool lightning_enabled = false;
    float lightning_freq = 0.22F;
    float lightning_flash = 0.0F;
    float lightning_cooldown = 1.5F;
    float wetness = 0.0F;
    float snow_coverage = 0.0F;
    float fog_density = 0.0F;
    float fog_height = 0.0F;
    float fog_height_falloff = 0.0F;
    float fog_inscatter = 0.45F;
    float fog_color[3] = { 0.56F, 0.69F, 0.86F };
    bool has_target = false;
    float transition_total = 0.0F;
    float transition_rem = 0.0F;
    WeatherTarget target{};
};

}  // namespace maque::rt
