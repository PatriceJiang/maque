/* 宿主 API · 音频（docs/30；一次性的音效/总线控制）
 *
 * 从 runtime.cpp 的 `namespace host` 按前缀拆出（plans/25 第 1 阶段 S2，纯搬运）：
 * 实现与顺序不变；声明仍由 schema 的 api_list 生成（maque_api.h）。 */
#include "../runtime_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

using namespace maque::rt;

namespace host {

namespace {

const char* pcm_bus_name(float bus) {
    switch ((int)std::lround(bus)) {
        case 1: return "music";
        case 2: return "ambience";
        case 3: return "ui";
        default: return "sfx";
    }
}

mq_script_bytes_result pcm_handle_result(uint64_t voice) {
    mq_script_bytes_result out{ nullptr, 0, nullptr, nullptr };
    if (!voice) return out;
    static thread_local std::array<uint8_t, 8> bytes{};
    for (int i = 0; i < 8; ++i) bytes[(size_t)i] = (uint8_t)((voice >> (i * 8)) & 0xFFu);
    out.data = bytes.data();
    out.size = bytes.size();
    return out;
}

} // namespace

/* ---- 音频（docs/30）：一次性音效；场景常驻声源用 audio.AudioSource 组件 ---- */
double audio_play(void* ctx, const char* path, float volume, float loop, const char* bus) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio || !path || !*path) return 0.0;
    mq_audio_clip* clip = eng->audio_clip(path);
    if (!clip) return 0.0;
    mq_audio_voice_desc d{};
    d.struct_size = sizeof d;
    d.clip = clip;
    d.volume = volume;
    d.pitch = 1.0F;
    d.loop = (loop != 0.0F) ? 1u : 0u;
    d.bus = (bus && *bus) ? bus : "sfx";
    d.min_distance = 1.0F;
    d.max_distance = 50.0F;
    return (double)mq_audio_play(eng->audio, &d);
}

void audio_stop(void* ctx, double voice) {
    auto* eng = (Engine*)ctx;
    if (eng && eng->audio && voice > 0.0) mq_audio_stop(eng->audio, (uint64_t)voice);
}

void audio_pause(void* ctx, double voice, float paused) {
    auto* eng = (Engine*)ctx;
    if (eng && eng->audio && voice > 0.0) mq_audio_pause(eng->audio, (uint64_t)voice, paused != 0.0F);
}

void audio_set_volume(void* ctx, double voice, float volume) {
    auto* eng = (Engine*)ctx;
    if (eng && eng->audio && voice > 0.0) mq_audio_set_volume(eng->audio, (uint64_t)voice, volume);
}

void audio_set_pitch(void* ctx, double voice, float pitch) {
    auto* eng = (Engine*)ctx;
    if (eng && eng->audio && voice > 0.0) mq_audio_set_pitch(eng->audio, (uint64_t)voice, pitch);
}

float audio_state(void* ctx, double voice) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio || voice <= 0.0) return -1.0F;
    uint32_t state = 0;
    if (mq_audio_voice_state(eng->audio, (uint64_t)voice, &state, nullptr) != MQ_AUDIO_OK)
        return -1.0F;
    return (float)state;
}

float audio_playhead(void* ctx, double voice) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio || voice <= 0.0) return -1.0F;
    float head = 0.0F;
    if (mq_audio_voice_state(eng->audio, (uint64_t)voice, nullptr, &head) != MQ_AUDIO_OK)
        return -1.0F;
    return head;
}

float audio_enabled(void* ctx) {
    auto* eng = (Engine*)ctx;
    return (eng && eng->audio) ? 1.0F : 0.0F;
}

void audio_set_listener(void* ctx, float x, float y, float dir_x, float dir_y) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio) return;
    mq_audio_listener l{};
    l.struct_size = sizeof l;
    l.x = x; l.y = y; l.z = 0.0F;
    l.dir_x = dir_x; l.dir_y = dir_y; l.dir_z = 0.0F;
    mq_audio_set_listener(eng->audio, &l);
}

void audio_set_listener_3d(void* ctx, float x, float y, float z, float dir_x, float dir_y,
                           float dir_z, float up_x, float up_y, float up_z) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio) return;
    mq_audio_listener l{};
    l.struct_size = sizeof l;
    l.x = x; l.y = y; l.z = z;
    l.dir_x = dir_x; l.dir_y = dir_y; l.dir_z = dir_z;
    l.up_x = up_x; l.up_y = up_y; l.up_z = up_z;
    mq_audio_set_listener(eng->audio, &l);
}

/* 实时合成 PCM：float32 交错样本；创建临时 clip → 播放 → 立即 release（voice 持 shared_ptr）。
 * 返回 8B 小端 voice 句柄（0 字节 = 失败）。 */
mq_script_bytes_result audio_play_pcm(void* ctx, mq_script_bytes_view data, float sample_rate,
                                      float channels_f, float volume, float loop, float delay,
                                      float bus) {
    mq_script_bytes_result out{ nullptr, 0, nullptr, nullptr };
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio || !data.data || data.size == 0) return out;
    const int channels = (int)std::lround(channels_f);
    if (channels != 1 && channels != 2) return out;
    if (!std::isfinite(sample_rate) || sample_rate < 4000.0F || sample_rate > 192000.0F) return out;
    const size_t stride = (size_t)channels * sizeof(float);
    if ((data.size % stride) != 0) return out;
    const size_t frames = data.size / stride;
    if (frames == 0 || frames > 4000000u) return out;
    std::vector<float> pcm(frames * (size_t)channels);
    /* bytes 视图不保证 4 字节对齐：拷贝而不是强转。 */
    std::memcpy(pcm.data(), data.data, data.size);
    mq_audio_clip* clip = nullptr;
    if (mq_audio_load_pcm(eng->audio, pcm.data(), (uint32_t)frames, (uint32_t)channels,
                          (uint32_t)std::lround(sample_rate), &clip) != MQ_AUDIO_OK ||
        !clip) {
        return out;
    }
    mq_audio_voice_desc d{};
    d.struct_size = sizeof d;
    d.clip = clip;
    d.volume = std::clamp(volume, 0.0F, 4.0F);
    d.loop = loop != 0.0F ? 1u : 0u;
    d.bus = pcm_bus_name(bus);
    d.min_distance = 1.0F;
    d.max_distance = 50.0F;
    d.delay = std::isfinite(delay) ? std::clamp(delay, 0.0F, 10.0F) : 0.0F;
    const uint64_t voice = mq_audio_play(eng->audio, &d);
    mq_audio_clip_release(clip);
    return pcm_handle_result(voice);
}

void audio_set_spatial(void* ctx, double voice, float x, float y, float z, float panning,
                       float attenuation, float min_distance, float max_distance) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->audio || voice <= 0.0) return;
    const uint32_t pm = (uint32_t)std::clamp((int)std::lround(panning), 0, 2);
    const uint32_t at = (uint32_t)std::clamp((int)std::lround(attenuation), 0, 3);
    mq_audio_set_spatial(eng->audio, (uint64_t)voice, x, y, z, pm, at, min_distance, max_distance);
}

void audio_master_volume(void* ctx, float volume) {
    auto* eng = (Engine*)ctx;
    if (eng && eng->audio) mq_audio_set_master(eng->audio, volume, 0);
}

void audio_bus_volume(void* ctx, const char* bus, float volume) {
    auto* eng = (Engine*)ctx;
    if (eng && eng->audio && bus && *bus) mq_audio_set_bus(eng->audio, bus, volume, 0);
}

}  // namespace host
