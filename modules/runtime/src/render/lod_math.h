/* 通用 3D LOD 选择数学（plans/39）：Distance / ScreenSize + 迟滞防抖 + Bayer Dither 过渡。
 * 纯函数头，可独立单元测试，无引擎/GPU 依赖。 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace maque::rt {

struct LodEvalInput {
    int32_t mode = 0;               /* 0=Distance, 1=ScreenSize */
    float distance = 0.0F;          /* 相机到物体包围球中心距离（m） */
    float screen_height = 1.0F;     /* 包围球投影屏幕高度占比（0..1） */
    float cull_distance = 0.0F;     /* >0 时超出直接剔除 */
    float cull_screen_height = 0.0F;/* >0 时小于直接剔除 */
    float hysteresis = 0.05F;       /* 切换迟滞带（0..0.5） */
    float bias = 0.0F;              /* LOD 偏移（正=更精细，负=更早降级） */
    int32_t forced_lod = -1;        /* >=0 强制锁定级别 */
    float crossfade_width = 0.0F;   /* 过渡带宽度（Distance 为米，ScreenSize 为比例） */
    int32_t prev_lod = -1;          /* 上一帧级别（用于迟滞，-1=无历史） */
    std::vector<float> thresholds;  /* Distance: 各级 max_distance；ScreenSize: 各级 min_screen_height */
};

struct LodEvalResult {
    int32_t primary_lod = 0;        /* -1 = 已剔除 */
    int32_t secondary_lod = -1;     /* >=0 时表示正处于 Dither Crossfade 过渡，需要画第二级 */
    float primary_fade = 0.0F;      /* 0 = 不透明；<0 = 渐出（-1..0） */
    float secondary_fade = 0.0F;    /* >0 = 渐入（0..1） */
};

inline LodEvalResult evaluate_lod_levels(const LodEvalInput& in) {
    LodEvalResult r{};
    const int32_t n = (int32_t)in.thresholds.size();
    if (n <= 0) { r.primary_lod = 0; return r; }
    if (in.forced_lod >= 0) {
        r.primary_lod = std::clamp(in.forced_lod, 0, n - 1);
        return r;
    }

    const float hyst = std::clamp(in.hysteresis, 0.0F, 0.45F);
    /* bias 缩放：正 bias 让距离看起来更近（保持高模）、屏幕占比看起来更大 */
    const float scale = std::pow(2.0F, -in.bias);

    if (in.mode == 0) {
        /* Distance 模式：thresholds[i] = max_distance（升序） */
        const float d = std::max(0.0F, in.distance * scale);
        if (in.cull_distance > 0.0F) {
            const float cd = (in.prev_lod < 0) ? in.cull_distance * (1.0F - hyst)
                                               : in.cull_distance * (1.0F + hyst);
            if (d > cd) { r.primary_lod = -1; return r; }
        }
        int32_t chosen = n - 1;
        for (int32_t i = 0; i < n; ++i) {
            float thr = in.thresholds[(size_t)i];
            if (in.prev_lod >= 0) {
                /* 迟滞：从更精细切到更粗糙需要多走 +hyst，反之需要走近 -hyst */
                if (in.prev_lod <= i) thr *= (1.0F + hyst);
                else thr *= (1.0F - hyst);
            }
            if (d <= thr) { chosen = i; break; }
        }
        r.primary_lod = chosen;
        /* Crossfade：在 [thr - cw, thr] 区间平滑过渡到 chosen + 1 */
        if (in.crossfade_width > 1e-4F && chosen + 1 < n) {
            const float thr = in.thresholds[(size_t)chosen];
            const float cw = in.crossfade_width;
            if (d > thr - cw && d <= thr) {
                const float t = std::clamp((d - (thr - cw)) / cw, 0.01F, 0.99F);
                r.secondary_lod = chosen + 1;
                r.primary_fade = -t;       /* 渐出：保留 1-t */
                r.secondary_fade = t;      /* 渐入：保留 t */
            }
        }
        return r;
    }

    /* ScreenSize 模式：thresholds[i] = min_screen_height（降序） */
    const float sh = std::max(0.0F, in.screen_height / std::max(scale, 1e-4F));
    if (in.cull_screen_height > 0.0F) {
        const float csh = (in.prev_lod < 0) ? in.cull_screen_height * (1.0F + hyst)
                                            : in.cull_screen_height * (1.0F - hyst);
        if (sh < csh) { r.primary_lod = -1; return r; }
    }
    int32_t chosen = n - 1;
    for (int32_t i = 0; i < n; ++i) {
        float thr = in.thresholds[(size_t)i];
        if (in.prev_lod >= 0) {
            if (in.prev_lod <= i) thr *= (1.0F - hyst);
            else thr *= (1.0F + hyst);
        }
        if (sh >= thr) { chosen = i; break; }
    }
    r.primary_lod = chosen;
    if (in.crossfade_width > 1e-4F && chosen + 1 < n) {
        const float thr = in.thresholds[(size_t)chosen];
        const float cw = in.crossfade_width;
        if (sh >= thr && sh < thr + cw) {
            const float t = std::clamp(1.0F - (sh - thr) / cw, 0.01F, 0.99F);
            r.secondary_lod = chosen + 1;
            r.primary_fade = -t;
            r.secondary_fade = t;
        }
    }
    return r;
}

}  // namespace maque::rt
