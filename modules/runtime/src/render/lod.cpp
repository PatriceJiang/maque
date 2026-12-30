/* 通用 3D LOD 解析与缓存（plans/39）：将 render.LodGroup 映射为具体的网格句柄 + Dither Crossfade 权重。 */
#include "../runtime_engine.h"
#include "mesh_upload.h"
#include "lod_math.h"

namespace maque::rt {

int32_t Engine::resolve_lod_level_mesh(const render::LodLevel& lv) {
    if (!lv.mesh_path.empty()) {
        const int32_t id = load_mesh(lv.mesh_path);
        if (id >= 0) return id;
        /* runtime:// 句柄未上传/已失效（例如脚本 on_start 尚未上传、或重载后旧句柄）：
         * 该 LOD level 直接不可用，不回退内建 cube（否则会凭空出现一个错误立方体，甚至顶替主网格）。
         * 文件资产缺失仍保留旧的图元/cube 回退行为。 */
        if (is_runtime_mesh_path(lv.mesh_path)) {
            if (gltf_warned.insert("lod-mesh:" + lv.mesh_path).second)
                std::print(stderr,
                           "runtime: LOD level runtime mesh '{}' missing（未上传/句柄已失效），该级跳过\n",
                           lv.mesh_path);
            return -1;
        }
    }
    render::MeshRenderer tmp{};
    tmp.geometry = lv.geometry;
    tmp.geometry_size = lv.geometry_size;
    tmp.geometry_segments = lv.geometry_segments;
    const bool default_cube = tmp.geometry == render::MeshGeometry::Cube &&
                              tmp.geometry_size.x == 1.2F &&
                              tmp.geometry_size.y == 1.2F &&
                              tmp.geometry_size.z == 1.2F;
    if (default_cube) return cube_mesh;
    const int32_t prim = load_primitive(tmp);
    return prim >= 0 ? prim : cube_mesh;
}

bool Engine::resolve_entity_lod(int entity_id, render::LodGroup* lg, const float wm[16],
                                const float cam_eye[3], float fov_y_deg,
                                int32_t* out_primary_mesh, float* out_primary_fade,
                                int32_t* out_secondary_mesh, float* out_secondary_fade,
                                int32_t* out_shadow_mesh) {
    *out_primary_mesh = -1;
    *out_primary_fade = 0.0F;
    *out_secondary_mesh = -1;
    *out_secondary_fade = 0.0F;
    *out_shadow_mesh = -1;
    if (!lg || !lg->enabled || lg->levels.empty()) return false;

    const float dx = wm[12] - cam_eye[0];
    const float dy = wm[13] - cam_eye[1];
    const float dz = wm[14] - cam_eye[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

    /* 估算世界包围球半径（以 LOD0 尺寸与节点缩放估算屏幕高度占比） */
    const render::LodLevel& l0 = lg->levels[0];
    const float sx = std::sqrt(wm[0] * wm[0] + wm[1] * wm[1] + wm[2] * wm[2]);
    const float sy = std::sqrt(wm[4] * wm[4] + wm[5] * wm[5] + wm[6] * wm[6]);
    const float sz = std::sqrt(wm[8] * wm[8] + wm[9] * wm[9] + wm[10] * wm[10]);
    const float base_r = std::max({ std::fabs(l0.geometry_size.x),
                                    std::fabs(l0.geometry_size.y),
                                    std::fabs(l0.geometry_size.z), 0.5F }) * 0.5F;
    const float world_r = base_r * std::max({ sx, sy, sz, 1e-3F });
    const float half_fov = std::clamp(fov_y_deg, 5.0F, 170.0F) * (3.14159265F / 360.0F);
    const float screen_h = (dist > world_r + 1e-3F)
        ? std::clamp(world_r / (dist * std::tan(half_fov)), 0.0F, 2.0F)
        : 1.0F;

    LodEvalInput in{};
    in.mode = (int32_t)lg->mode;
    in.distance = dist;
    in.screen_height = screen_h;
    in.cull_distance = lg->cull_distance;
    in.cull_screen_height = lg->cull_screen_height;
    in.hysteresis = lg->hysteresis;
    in.bias = lg->bias + cfg.lod_bias;
    in.forced_lod = (cfg.lod_force >= 0) ? cfg.lod_force : lg->forced_lod;
    in.crossfade_width = lg->crossfade_width;
    auto pit = lod_prev_level.find(entity_id);
    in.prev_lod = (pit != lod_prev_level.end()) ? pit->second : -1;
    in.thresholds.reserve(lg->levels.size());
    for (const auto& lv : lg->levels) {
        in.thresholds.push_back(in.mode == 0 ? lv.max_distance : lv.min_screen_height);
    }

    const LodEvalResult res = evaluate_lod_levels(in);
    lod_prev_level[entity_id] = res.primary_lod;
    lg->active_lod = res.primary_lod;

    if (cfg.lod_info && (frame % 60 == 0)) {
        std::print("runtime: lod entity={} dist={:.1f}m screen={:.3f} -> LOD{} (sec={})\n",
                   entity_id, (double)dist, (double)screen_h, res.primary_lod, res.secondary_lod);
    }
    if (res.primary_lod < 0) return true;  /* true = 由 LodGroup 接管且已剔除（mesh=-1） */

    *out_primary_mesh = resolve_lod_level_mesh(lg->levels[(size_t)res.primary_lod]);
    *out_primary_fade = res.primary_fade;
    if (res.secondary_lod >= 0 && (size_t)res.secondary_lod < lg->levels.size()) {
        *out_secondary_mesh = resolve_lod_level_mesh(lg->levels[(size_t)res.secondary_lod]);
        *out_secondary_fade = res.secondary_fade;
    }
    /* 阴影降级 LOD */
    const int32_t s_lod = std::clamp(res.primary_lod + std::max(lg->shadow_lod_bias, 0),
                                     0, (int32_t)lg->levels.size() - 1);
    if (s_lod != res.primary_lod) {
        *out_shadow_mesh = resolve_lod_level_mesh(lg->levels[(size_t)s_lod]);
    }
    return true;
}

}  // namespace maque::rt
