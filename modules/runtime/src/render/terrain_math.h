/* 确定性程序化地形高度函数（plans/39）：
 * 与 assets/builtin/shaders/grass/00_types.wgsl 及 grass_cull/00_cull.wgsl 逐式一致，
 * 确保 MeshGeometry::HeightField、render.GrassField 与脚本 terrain_height_at 严丝合缝。 */
#pragma once

#include <cmath>

namespace maque::rt {

inline float terrain_height_at_xz(float x, float z, float amplitude, float frequency) {
    if (std::fabs(amplitude) < 1e-6F) return 0.0F;
    const float px = x * frequency;
    const float pz = z * frequency;
    const float h = std::sin(px) * std::cos(pz) * 0.55F +
                    std::sin(px * 1.9F + 1.3F) * std::sin(pz * 1.7F + 0.7F) * 0.28F +
                    std::cos((px - pz) * 2.6F + 2.1F) * 0.17F;
    return h * amplitude;
}

inline void terrain_normal_at_xz(float x, float z, float amplitude, float frequency, float out_n[3]) {
    if (std::fabs(amplitude) < 1e-6F) {
        out_n[0] = 0.0F; out_n[1] = 1.0F; out_n[2] = 0.0F;
        return;
    }
    constexpr float eps = 0.15F;
    const float hx = terrain_height_at_xz(x + eps, z, amplitude, frequency) -
                     terrain_height_at_xz(x - eps, z, amplitude, frequency);
    const float hz = terrain_height_at_xz(x, z + eps, amplitude, frequency) -
                     terrain_height_at_xz(x, z - eps, amplitude, frequency);
    const float nx = -hx;
    const float ny = 2.0F * eps;
    const float nz = -hz;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    const float inv = len > 1e-8F ? 1.0F / len : 1.0F;
    out_n[0] = nx * inv;
    out_n[1] = ny * inv;
    out_n[2] = nz * inv;
}

}  // namespace maque::rt
