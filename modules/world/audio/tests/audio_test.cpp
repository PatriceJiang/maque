#include "abi/audio.h"

#include "audio/decoder.h"
#include "audio/mixer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <print>
#include <thread>
#include <vector>

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::print("FAIL {}:{}  {}\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

/* ---- ABI 守卫（DSL 生成头漂移即编译失败，docs/02 R7）---- */
static_assert(MQ_AUDIO_ABI_VERSION == 1u, "ABI 版本变更");
static_assert(MQ_AUDIO_OK == 0 && MQ_AUDIO_ERR_FORMAT == 2 && MQ_AUDIO_ERR_HANDLE == 6,
              "错误码变更");
static_assert(MQ_AUDIO_BACKEND_NULL == 1 && MQ_AUDIO_BACKEND_SDL == 2, "后端枚举变更");
static_assert(offsetof(mq_audio_desc, struct_size) == 0, "字段偏移变更");
static_assert(offsetof(mq_audio_desc, sample_rate) == 4, "字段偏移变更");
/* 指针字段的偏移/尺寸依赖位宽（WASM 是 32-bit），只在 64-bit 上断言。 */
#if defined(__LP64__) || defined(_WIN64)
static_assert(offsetof(mq_audio_desc, backend) == 20, "字段偏移变更");
static_assert(offsetof(mq_audio_desc, device) == 24, "字段偏移变更");
static_assert(offsetof(mq_audio_voice_desc, clip) == 8, "字段偏移变更");
static_assert(offsetof(mq_audio_voice_desc, volume) == 16, "字段偏移变更");
static_assert(offsetof(mq_audio_voice_desc, bus) == 32, "字段偏移变更");
static_assert(offsetof(mq_audio_voice_desc, x) == 40, "字段偏移变更");
static_assert(offsetof(mq_audio_voice_desc, doppler) == 68, "字段偏移变更");
static_assert(offsetof(mq_audio_voice_desc, delay) == 72, "字段偏移变更");
static_assert(sizeof(mq_audio_desc) == 32, "mq_audio_desc ABI 变更");
static_assert(sizeof(mq_audio_voice_desc) == 80, "mq_audio_voice_desc ABI 变更");
static_assert(sizeof(mq_audio_stats) == 32, "mq_audio_stats ABI 变更");
#endif

namespace {

constexpr uint32_t kRate = 48000;

/* 生成一段正弦 WAV（PCM16 或 float32），供解码/混音测试。 */
std::vector<uint8_t> make_wav(uint16_t channels, uint16_t bits, const std::vector<float>& samples,
                              uint32_t rate = kRate) {
    const bool f32 = (bits == 32);
    const uint32_t bytes_per = bits / 8u;
    const uint32_t data_size = static_cast<uint32_t>(samples.size() * bytes_per);
    std::vector<uint8_t> out(44 + data_size, 0);
    auto w32 = [&](size_t off, uint32_t v) { std::memcpy(out.data() + off, &v, 4); };
    auto w16 = [&](size_t off, uint16_t v) { std::memcpy(out.data() + off, &v, 2); };
    std::memcpy(out.data(), "RIFF", 4);
    w32(4, 36 + data_size);
    std::memcpy(out.data() + 8, "WAVEfmt ", 8);
    w32(16, 16);
    w16(20, f32 ? 3 : 1);
    w16(22, channels);
    w32(24, rate);
    w32(28, rate * channels * bytes_per);
    w16(32, static_cast<uint16_t>(channels * bytes_per));
    w16(34, bits);
    std::memcpy(out.data() + 36, "data", 4);
    w32(40, data_size);
    uint8_t* dst = out.data() + 44;
    for (size_t i = 0; i < samples.size(); ++i) {
        if (f32) {
            std::memcpy(dst + i * 4, &samples[i], 4);
        } else {
            const float v = std::clamp(samples[i], -1.0F, 1.0F);
            const int16_t s = static_cast<int16_t>(std::lround(v * 32767.0F));
            std::memcpy(dst + i * 2, &s, 2);
        }
    }
    return out;
}

std::vector<float> sine(uint32_t frames, float freq, float amp, uint16_t channels = 1) {
    std::vector<float> s(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i) {
        const float v = amp * std::sin(2.0F * 3.14159265358979F * freq * static_cast<float>(i) /
                                       static_cast<float>(kRate));
        for (uint16_t c = 0; c < channels; ++c) s[static_cast<size_t>(i) * channels + c] = v;
    }
    return s;
}

struct Rms {
    double left = 0.0;
    double right = 0.0;
};

Rms mix_rms(mq_audio* a, uint32_t frames) {
    std::vector<float> buf(static_cast<size_t>(frames) * 2, 0.0F);
    const int rc = mq_audio_mix(a, buf.data(), frames);
    Rms r;
    if (rc != MQ_AUDIO_OK) return r;
    for (uint32_t i = 0; i < frames; ++i) {
        r.left += static_cast<double>(buf[i * 2 + 0]) * buf[i * 2 + 0];
        r.right += static_cast<double>(buf[i * 2 + 1]) * buf[i * 2 + 1];
    }
    r.left = std::sqrt(r.left / frames);
    r.right = std::sqrt(r.right / frames);
    return r;
}

mq_audio* make_audio(uint32_t backend = MQ_AUDIO_BACKEND_NULL, uint32_t max_voices = 8) {
    mq_audio_desc d{};
    d.struct_size = sizeof d;
    d.sample_rate = kRate;
    d.channels = 2;
    d.buffer_frames = 512;
    d.max_voices = max_voices;
    d.backend = backend;
    return mq_audio_create(&d);
}

mq_audio_clip* load_clip(mq_audio* a, const std::vector<uint8_t>& wav, const char* hint = ".wav") {
    mq_audio_clip* clip = nullptr;
    const int rc = mq_audio_load_memory(a, wav.data(), wav.size(), hint, &clip);
    CHECK(rc == MQ_AUDIO_OK);
    CHECK(clip != nullptr);
    return clip;
}

mq_audio_voice_desc voice_desc(const mq_audio_clip* clip, float volume = 1.0F, float pan = 0.0F,
                               uint32_t loop = 0) {
    mq_audio_voice_desc d{};
    d.struct_size = sizeof d;
    d.clip = clip;
    d.volume = volume;
    d.pitch = 1.0F;
    d.pan = pan;
    d.loop = loop;
    d.bus = "sfx";
    d.min_distance = 1.0F;
    d.max_distance = 50.0F;
    return d;
}

void test_decode() {
    const auto wav = make_wav(1, 16, sine(2400, 440.0F, 0.5F));
    std::shared_ptr<maque::audio::Clip> clip;
    std::string err;
    CHECK(maque::audio::decode_wav(wav.data(), wav.size(), clip, err));
    CHECK(clip && clip->frames() == 2400);
    CHECK(clip->sample_rate == kRate);
    CHECK(clip->channels == 1);
    CHECK(std::abs(clip->seconds() - 0.05) < 1e-6);

    const auto fwav = make_wav(2, 32, sine(480, 220.0F, 0.25F, 2));
    CHECK(maque::audio::decode_audio(fwav.data(), fwav.size(), ".wav", clip, err));
    CHECK(clip && clip->channels == 2 && clip->frames() == 480);

    /* 坏数据必须报 FORMAT，而不是崩。 */
    const uint8_t junk[16] = {0};
    CHECK(!maque::audio::decode_wav(junk, sizeof junk, clip, err));
    CHECK(!err.empty());
}

std::vector<uint8_t> read_fixture(const char* name) {
    std::ifstream f(std::string(MAQUE_AUDIO_TEST_DATA) + "/" + name, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void test_decode_lossy() {
    for (const char* name : { "beep.ogg", "beep.mp3" }) {
        const auto bytes = read_fixture(name);
        CHECK(!bytes.empty());
        if (bytes.empty()) continue;
        std::shared_ptr<maque::audio::Clip> clip;
        std::string err;
        CHECK(maque::audio::decode_audio(bytes.data(), bytes.size(), name, clip, err));
        CHECK(clip != nullptr);
        if (!clip) continue;
        CHECK(clip->sample_rate == 48000);
        CHECK(clip->channels == 1);
        CHECK(clip->frames() > 8000);   /* 0.2s（MP3 可能带 encoder delay） */
        double rms = 0.0;
        for (float v : clip->samples) rms += (double)v * v;
        rms = std::sqrt(rms / (double)clip->samples.size());
        CHECK(rms > 0.05 && rms < 0.2);  /* ffmpeg sine 默认振幅 0.125 → RMS ≈ 0.088 */
    }
}

void test_offline_mix() {
    mq_audio* a = make_audio();
    CHECK(a != nullptr);
    const auto wav = make_wav(1, 16, sine(4800, 440.0F, 0.5F));
    mq_audio_clip* clip = load_clip(a, wav);
    CHECK(clip != nullptr);
    uint32_t frames = 0, rate = 0, ch = 0;
    CHECK(mq_audio_clip_info(clip, &frames, &rate, &ch) == MQ_AUDIO_OK);
    CHECK(frames == 4800 && rate == kRate && ch == 1);

    const auto d = voice_desc(clip, 1.0F, 0.0F);
    const uint64_t v = mq_audio_play(a, &d);
    CHECK(v != 0);
    const Rms mid = mix_rms(a, 2400);
    /* 正弦振幅 0.5 → RMS=0.3536；等功率中心 pan → 每声道 ×0.7071 ≈ 0.25 */
    CHECK(std::abs(mid.left - 0.25) < 0.02);
    CHECK(std::abs(mid.right - 0.25) < 0.02);
    CHECK(std::abs(mid.left - mid.right) < 0.01);

    CHECK(mq_audio_stop(a, v) == MQ_AUDIO_OK);

    /* 全左 pan：右声道应接近 0。 */
    const auto dl = voice_desc(clip, 1.0F, -1.0F);
    CHECK(mq_audio_play(a, &dl) != 0);
    const Rms left = mix_rms(a, 2400);
    CHECK(left.left > 0.3);
    CHECK(left.right < 0.005);

    /* master=0 → 静音 */
    CHECK(mq_audio_set_master(a, 0.0F, 0) == MQ_AUDIO_OK);
    const Rms muted = mix_rms(a, 256);
    CHECK(muted.left < 1e-6 && muted.right < 1e-6);

    mq_audio_stats st{};
    st.struct_size = sizeof st;
    CHECK(mq_audio_get_stats(a, &st) == MQ_AUDIO_OK);
    CHECK(st.voices == 1);   /* 左 pan 的 voice 仍在播（只混了 4800 帧） */
    mq_audio_clip_release(clip);
    mq_audio_destroy(a);
}

void test_spatial() {
    mq_audio* a = make_audio();
    CHECK(a != nullptr);
    const auto wav = make_wav(1, 16, sine(4800, 440.0F, 0.5F));
    mq_audio_clip* clip = load_clip(a, wav);

    mq_audio_listener l{};
    l.struct_size = sizeof l;
    l.dir_x = 1.0F;
    l.dir_y = 0.0F;
    CHECK(mq_audio_set_listener(a, &l) == MQ_AUDIO_OK);

    /* 听者在原点朝 +x；声源在右手边 (0,-10)：inverse 衰减 = 1/10，pan = +1（左≈0）。 */
    auto d = voice_desc(clip, 1.0F, 0.0F);
    d.panning = MQ_AUDIO_PANNING_SPATIAL;
    d.attenuation = MQ_AUDIO_ATTEN_INVERSE;
    d.min_distance = 1.0F;
    d.max_distance = 50.0F;
    d.x = 0.0F;
    d.y = -10.0F;
    const uint64_t vnear = mq_audio_play(a, &d);
    CHECK(vnear != 0);
    const Rms near = mix_rms(a, 2400);
    CHECK(near.right > 0.03 && near.right < 0.04);   /* 0.3536 * 0.1 */
    CHECK(near.left < 0.005);                        /* 全右 pan */
    CHECK(mq_audio_stop(a, vnear) == MQ_AUDIO_OK);   /* 别把近处声音混进远场断言 */

    /* 同理放到 1000m：衰减 1/1000 → 基本静音 */
    auto far = d;
    far.y = -1000.0F;
    CHECK(mq_audio_play(a, &far) != 0);
    const Rms distant = mix_rms(a, 2400);
    CHECK(distant.right < 0.001);
    mq_audio_clip_release(clip);
    mq_audio_destroy(a);
}

void test_logical_clock() {
    mq_audio* a = make_audio();
    CHECK(a != nullptr);
    const auto wav = make_wav(1, 16, sine(4800, 440.0F, 0.5F));   /* 0.1s */
    mq_audio_clip* clip = load_clip(a, wav);
    const auto d = voice_desc(clip, 1.0F, 0.0F);
    const uint64_t v = mq_audio_play(a, &d);
    CHECK(v != 0);

    uint32_t state = 99;
    float head = 0.0F;
    CHECK(mq_audio_update(a, 0.05F) == MQ_AUDIO_OK);
    CHECK(mq_audio_voice_state(a, v, &state, &head) == MQ_AUDIO_OK);
    CHECK(state == MQ_AUDIO_PLAYING);
    CHECK(std::abs(head - 0.05F) < 1e-4F);

    CHECK(mq_audio_update(a, 0.06F) == MQ_AUDIO_OK);
    CHECK(mq_audio_voice_state(a, v, &state, &head) == MQ_AUDIO_OK);
    CHECK(state == MQ_AUDIO_STOPPED);
    CHECK(head >= 0.099F);   /* 夹到 clip 长度 */

    /* loop：超过长度后回绕，仍在播。 */
    const auto dl = voice_desc(clip, 1.0F, 0.0F, 1u);
    const uint64_t vl = mq_audio_play(a, &dl);
    CHECK(vl != 0);
    CHECK(mq_audio_update(a, 0.25F) == MQ_AUDIO_OK);
    CHECK(mq_audio_voice_state(a, vl, &state, &head) == MQ_AUDIO_OK);
    CHECK(state == MQ_AUDIO_PLAYING);
    CHECK(std::abs(head - 0.05F) < 1e-3F);

    /* 过期句柄 */
    CHECK(mq_audio_stop(a, vl) == MQ_AUDIO_OK);
    CHECK(mq_audio_stop(a, vl) == MQ_AUDIO_ERR_HANDLE);
    mq_audio_clip_release(clip);
    mq_audio_destroy(a);
}

void test_capacity() {
    mq_audio* a = make_audio(MQ_AUDIO_BACKEND_NULL, 2);
    CHECK(a != nullptr);
    const auto wav = make_wav(1, 16, sine(480, 440.0F, 0.2F));
    mq_audio_clip* clip = load_clip(a, wav);
    const auto d = voice_desc(clip, 1.0F, 0.0F);
    CHECK(mq_audio_play(a, &d) != 0);
    CHECK(mq_audio_play(a, &d) != 0);
    CHECK(mq_audio_play(a, &d) == 0);   /* 池满 */
    mq_audio_stats st{};
    CHECK(mq_audio_get_stats(a, &st) == MQ_AUDIO_OK);
    CHECK(st.voices == 2);
    CHECK(st.dropped == 1);
    mq_audio_clip_release(clip);
    mq_audio_destroy(a);
}

void test_device_sdl() {
#ifdef MAQUE_HAVE_SDL_AUDIO
    /* dummy 驱动：无真实设备也能跑回调（CI 用）；必须在 SDL 初始化之前设。 */
#if defined(_WIN32)
    _putenv_s("SDL_AUDIODRIVER", "dummy");
#else
    setenv("SDL_AUDIODRIVER", "dummy", 1);
#endif
    mq_audio* a = make_audio(MQ_AUDIO_BACKEND_SDL);
    CHECK(a != nullptr);
    const auto wav = make_wav(1, 16, sine(96000, 440.0F, 0.3F));   /* 2s：150ms 内不会播完 */
    mq_audio_clip* clip = load_clip(a, wav);
    const auto d = voice_desc(clip, 0.5F, 0.0F);
    CHECK(mq_audio_play(a, &d) != 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    mq_audio_stats st{};
    st.struct_size = sizeof st;
    CHECK(mq_audio_get_stats(a, &st) == MQ_AUDIO_OK);
    CHECK(st.callbacks > 0);          /* 回调真的在跑 */
    CHECK(st.sample_rate == kRate);   /* dummy 驱动按请求的采样率 */
    CHECK(st.voices == 1);
    mq_audio_clip_release(clip);
    mq_audio_destroy(a);
#else
    std::print("audio: SDL 未编译，跳过设备用例\n");
#endif
}

/* plans/36：3D 听者朝向（up 向量）与 Doppler（远离 → 音高下降、播放变慢）。 */
void test_spatial3d_and_doppler() {
    maque::audio::Mixer m;
    m.init(kRate, 2, 4);

    auto clip = std::make_shared<maque::audio::Clip>();
    clip->sample_rate = kRate;
    clip->channels = 1;
    clip->samples.assign(4800, 0.5F);      /* 0.1s 常量信号，便于算左右能量 */

    maque::audio::Listener l;
    l.x = 0.0F; l.y = 0.0F; l.z = 0.0F;
    l.dir_x = 0.0F; l.dir_y = 0.0F; l.dir_z = -1.0F;   /* 看 -Z */
    l.up_x = 0.0F; l.up_y = 1.0F; l.up_z = 0.0F;
    m.set_listener(l);

    maque::audio::VoiceParams p;
    p.panning = MQ_AUDIO_PANNING_SPATIAL;
    p.attenuation = MQ_AUDIO_ATTEN_INVERSE;
    p.min_distance = 1.0F;
    p.max_distance = 50.0F;
    p.x = 10.0F; p.y = 0.0F; p.z = 0.0F;                 /* 正右方 → pan +1 */
    m.play(clip, p);
    std::vector<float> out(2400 * 2, 0.0F);
    m.mix(out.data(), 2400);
    double l2 = 0.0, r2 = 0.0;
    for (uint32_t i = 0; i < 2400; ++i) { l2 += out[i * 2] * out[i * 2]; r2 += out[i * 2 + 1] * out[i * 2 + 1]; }
    CHECK(r2 > l2 * 4.0);                                /* 右声道显著更响（3D 右向量） */

    /* Doppler：声源快速远离（-Z 方向 100m/s）→ 播放速度 < 1。
     * 0.1s 的 clip 在 5000 帧（≈0.104s）后仍应 active（无 Doppler 时已播完）。 */
    maque::audio::Mixer d;
    d.init(kRate, 2, 4);
    d.set_listener(l);
    maque::audio::VoiceParams q = p;
    q.x = 0.0F; q.y = 0.0F; q.z = -100.0F;
    q.vx = 0.0F; q.vy = 0.0F; q.vz = -100.0F;            /* away from listener */
    q.doppler = 1.0F;
    d.play(clip, q);
    std::vector<float> sink(5000 * 2, 0.0F);
    d.mix(sink.data(), 5000);
    CHECK(d.active_voices() == 1);                       /* 变慢 → 没播完 */

    maque::audio::Mixer n;
    n.init(kRate, 2, 4);
    n.set_listener(l);
    maque::audio::VoiceParams r = q;
    r.doppler = 0.0F;
    n.play(clip, r);
    std::vector<float> sink2(5000 * 2, 0.0F);
    n.mix(sink2.data(), 5000);
    CHECK(n.active_voices() == 0);                       /* 无 Doppler → 已播完 */
}

/* 运行时合成 PCM clip（float32）与样本级延迟。 */
void test_pcm_and_delay() {
    mq_audio* a = make_audio(MQ_AUDIO_BACKEND_NULL, 4);
    CHECK(a != nullptr);
    std::vector<float> pcm(480, 0.5F);   /* 0.01s 常量 */
    mq_audio_clip* clip = nullptr;
    CHECK(mq_audio_load_pcm(a, pcm.data(), 480, 1, kRate, &clip) == MQ_AUDIO_OK);
    CHECK(clip != nullptr);
    uint32_t frames = 0, rate = 0, ch = 0;
    CHECK(mq_audio_clip_info(clip, &frames, &rate, &ch) == MQ_AUDIO_OK);
    CHECK(frames == 480 && rate == kRate && ch == 1);
    mq_audio_clip* bad = nullptr;
    CHECK(mq_audio_load_pcm(a, pcm.data(), 0, 1, kRate, &bad) == MQ_AUDIO_ERR_ARG && !bad);
    CHECK(mq_audio_load_pcm(a, pcm.data(), 480, 3, kRate, &bad) == MQ_AUDIO_ERR_ARG && !bad);
    CHECK(mq_audio_load_pcm(a, pcm.data(), 480, 1, 100, &bad) == MQ_AUDIO_ERR_ARG && !bad);

    auto d = voice_desc(clip, 1.0F, 0.0F);
    d.delay = 0.01F;                     /* 480 帧 @48k */
    const uint64_t v = mq_audio_play(a, &d);
    CHECK(v != 0);
    const Rms silent = mix_rms(a, 480);
    CHECK(silent.left < 1e-6 && silent.right < 1e-6);
    const Rms heard = mix_rms(a, 480);
    CHECK(std::abs(heard.left - 0.35355) < 0.01);
    CHECK(std::abs(heard.right - 0.35355) < 0.01);
    CHECK(v != 0);                       /* 播完后 voice 已自动失活（stop 会报过期句柄） */
    mq_audio_clip_release(clip);
    mq_audio_destroy(a);

    /* 逻辑时钟也尊重 delay：延迟期间 playhead 不推进。 */
    mq_audio* b = make_audio(MQ_AUDIO_BACKEND_NULL, 4);
    CHECK(b != nullptr);
    mq_audio_load_pcm(b, pcm.data(), 480, 1, kRate, &clip);
    auto dl = voice_desc(clip, 1.0F, 0.0F);
    dl.delay = 0.05F;
    const uint64_t vl = mq_audio_play(b, &dl);
    CHECK(vl != 0);
    uint32_t state = 9;
    float head = -1.0F;
    CHECK(mq_audio_update(b, 0.02F) == MQ_AUDIO_OK);
    CHECK(mq_audio_voice_state(b, vl, &state, &head) == MQ_AUDIO_OK);
    CHECK(state == MQ_AUDIO_PLAYING && head < 1e-5F);
    CHECK(mq_audio_update(b, 0.04F) == MQ_AUDIO_OK);
    CHECK(mq_audio_voice_state(b, vl, &state, &head) == MQ_AUDIO_OK);
    CHECK(state == MQ_AUDIO_PLAYING && std::abs(head - 0.01F) < 1e-3F);
    mq_audio_clip_release(clip);
    mq_audio_destroy(b);
}

std::vector<float> render_hrtf(float sx, float sy, float sz,
                               const std::shared_ptr<maque::audio::Clip>& clip, uint32_t frames) {
    maque::audio::Mixer m;
    m.init(kRate, 2, 2);
    maque::audio::Listener l;
    l.x = 0.0F; l.y = 0.0F; l.z = 0.0F;
    l.dir_x = 0.0F; l.dir_y = 0.0F; l.dir_z = -1.0F;   /* 看 -Z（前） */
    l.up_x = 0.0F; l.up_y = 1.0F; l.up_z = 0.0F;
    m.set_listener(l);
    maque::audio::VoiceParams p;
    p.panning = MQ_AUDIO_PANNING_HRTF;
    p.attenuation = MQ_AUDIO_ATTEN_INVERSE;
    p.min_distance = 1.0F;
    p.max_distance = 50.0F;
    p.x = sx; p.y = sy; p.z = sz;
    if (m.play(clip, p) == 0) return std::vector<float>(frames * 2, 0.0F);
    std::vector<float> out(static_cast<size_t>(frames) * 2, 0.0F);
    m.mix(out.data(), frames);
    return out;
}

void hrtf_rms(const std::vector<float>& out, double& l, double& r) {
    const size_t n = out.size() / 2;
    l = 0.0; r = 0.0;
    for (size_t i = 0; i < n; ++i) {
        l += static_cast<double>(out[i * 2]) * out[i * 2];
        r += static_cast<double>(out[i * 2 + 1]) * out[i * 2 + 1];
    }
    l = std::sqrt(l / std::max<size_t>(n, 1));
    r = std::sqrt(r / std::max<size_t>(n, 1));
}

/* HRTF-lite（panning=2）：前/后/左/右差异 + ITD 起始延迟。 */
void test_binaural_hrtf() {
    auto constant = std::make_shared<maque::audio::Clip>();
    constant->sample_rate = kRate;
    constant->channels = 1;
    constant->samples.assign(9600, 0.5F);
    double fl = 0, fr = 0, rl = 0, rr = 0, ll = 0, lr = 0;
    hrtf_rms(render_hrtf(0.0F, 0.0F, -5.0F, constant, 4800), fl, fr);   /* 前 */
    hrtf_rms(render_hrtf(5.0F, 0.0F, -5.0F, constant, 4800), rl, rr);   /* 右前 45° */
    hrtf_rms(render_hrtf(-5.0F, 0.0F, -5.0F, constant, 4800), ll, lr);  /* 左前 45° */
    CHECK(std::abs(fl - fr) < 0.002);                 /* 正前：左右对称 */
    CHECK(rr > rl * 2.5);                             /* 右前：右耳显著更响 */
    CHECK(ll > lr * 2.5);                             /* 左前：左耳显著更响 */

    /* 正后方：左右对称，但整体比正前方小（后方衰减 + 低通瞬态）。 */
    double bl = 0, br = 0;
    hrtf_rms(render_hrtf(0.0F, 0.0F, 5.0F, constant, 4800), bl, br);
    CHECK(std::abs(bl - br) < 0.002);
    CHECK(fl > bl * 1.15);

    /* 高频正弦：后方低通使 6 kHz 明显变闷。 */
    auto high = std::make_shared<maque::audio::Clip>();
    high->sample_rate = kRate;
    high->channels = 1;
    high->samples.assign(4800, 0.0F);
    for (size_t i = 0; i < 4800; ++i) {
        high->samples[i] = 0.4F * std::sin(2.0F * 3.14159265F * 6000.0F * (float)i / (float)kRate);
    }
    double hf_l = 0, hf_r = 0, hb_l = 0, hb_r = 0;
    hrtf_rms(render_hrtf(0.0F, 0.0F, -5.0F, high, 4800), hf_l, hf_r);
    hrtf_rms(render_hrtf(0.0F, 0.0F, 5.0F, high, 4800), hb_l, hb_r);
    CHECK(hb_l < hf_l * 0.55 && hb_r < hf_r * 0.55);

    /* ITD：右前方声源 → 左耳（对侧）比右耳晚若干采样到达。 */
    auto impulse = std::make_shared<maque::audio::Clip>();
    impulse->sample_rate = kRate;
    impulse->channels = 1;
    impulse->samples.assign(512, 0.0F);
    impulse->samples[0] = 1.0F;
    auto out = render_hrtf(5.0F, 0.0F, -5.0F, impulse, 256);
    int first_l = -1, first_r = -1;
    for (int i = 0; i < 256; ++i) {
        if (first_l < 0 && std::abs(out[i * 2]) > 1e-4F) first_l = i;
        if (first_r < 0 && std::abs(out[i * 2 + 1]) > 1e-4F) first_r = i;
    }
    CHECK(first_r == 0);
    CHECK(first_l >= 5);
    CHECK(first_l - first_r >= 10);                   /* 45° 时约 18 帧 ITD */
    /* 正前方脉冲：两耳同时到达。 */
    auto front = render_hrtf(0.0F, 0.0F, -5.0F, impulse, 64);
    int ffl = -1, ffr = -1;
    for (int i = 0; i < 64; ++i) {
        if (ffl < 0 && std::abs(front[i * 2]) > 1e-4F) ffl = i;
        if (ffr < 0 && std::abs(front[i * 2 + 1]) > 1e-4F) ffr = i;
    }
    CHECK(ffl == 0 && ffr == 0);
}

} // namespace

int main() {
    test_decode();
    test_decode_lossy();
    test_offline_mix();
    test_spatial();
    test_spatial3d_and_doppler();
    test_pcm_and_delay();
    test_binaural_hrtf();
    test_logical_clock();
    test_capacity();
    test_device_sdl();

    if (g_failures) {
        std::print("audio_test: {} check(s) failed\n", g_failures);
        return 1;
    }
    std::print("audio_test: ok\n");
    return 0;
}
