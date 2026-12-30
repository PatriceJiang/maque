/* Lightweight opt-in CPU phase timing for the gfx render path.
 * MAQUE_GFX_TRACE=1 prints the average CPU time of each phase every 60 frames.
 * Disabled by default; only two clock reads per scope when enabled. */
#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <print>

namespace maque::gfx {

enum ProfSlot : int {
    PROF_FRAME3D = 0,
    PROF_LAYER_3D,
    PROF_LAYER_2D,
    PROF_3D_SHADOW,
    PROF_3D_MAIN,
    PROF_3D_SUBMIT,
    PROF_UI_PREP,
    PROF_UI_BUFFER,
    PROF_UI_ENCODE,
    PROF_UI_SUBMIT,
    PROF_UI_RELEASE,
    PROF_UI_SORT,
    PROF_UI_ITEMS,
    PROF_UI_BATCH,
    PROF_3D_CLEAR,
    PROF_COUNT
};

inline const char* prof_name(int slot) {
    static const char* const names[PROF_COUNT] = {
        "frame3d", "layer3d", "layer2d", "3d.shadow", "3d.main", "3d.submit",
        "ui.prep", "ui.buffers", "ui.encode", "ui.submit", "ui.release",
        "ui.sort", "ui.items", "ui.batch", "3d.clear"
    };
    return (slot >= 0 && slot < PROF_COUNT) ? names[slot] : "?";
}

struct GfxProf {
    bool on = false;
    int frames = 0;
    double acc[PROF_COUNT] = {};
    uint64_t shadow_draws = 0, shadow_culled = 0, main_draws = 0;

    GfxProf() {
        const char* v = std::getenv("MAQUE_GFX_TRACE");
        on = v && *v && std::strcmp(v, "0") != 0;
    }

    void add(int slot, double ms) {
        if (slot >= 0 && slot < PROF_COUNT) acc[slot] += ms;
    }

    void frame_done() {
        if (!on) return;
        ++frames;
        if (frames % 60 != 0) return;
        std::print("[gfx_trace] frames={} (avg ms/frame)", frames);
        for (int i = 0; i < PROF_COUNT; ++i) {
            if (acc[i] <= 0.0) continue;
            std::print(" {}={:.2f}", prof_name(i), acc[i] / 60.0);
            acc[i] = 0.0;
        }
        std::print(" shadow_draws={:.0} shadow_culled={:.0} main_draws={:.0}",
                   (double)shadow_draws / 60.0, (double)shadow_culled / 60.0,
                   (double)main_draws / 60.0);
        shadow_draws = shadow_culled = main_draws = 0;
        std::print("\n");
    }
};

inline GfxProf& prof() {
    static GfxProf p;
    return p;
}

struct GfxProfScope {
    int slot = -1;
    bool on = false;
    std::chrono::steady_clock::time_point t0;
    explicit GfxProfScope(int s) : slot(s), on(prof().on) {
        if (on) t0 = std::chrono::steady_clock::now();
    }
    ~GfxProfScope() {
        if (!on) return;
        const auto t1 = std::chrono::steady_clock::now();
        prof().add(slot, std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
};

struct GfxProfFrame {
    ~GfxProfFrame() { prof().frame_done(); }
};

}  // namespace maque::gfx
