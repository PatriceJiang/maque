// GPU-Driven 3D 草地模块（plans/39）：共享类型、确定性地形高度函数与 PBR/CSM Camera 布局。

const GRASS_PI: f32 = 3.14159265;

struct GpuLight {
  pos: vec4f,
  dir: vec4f,
  color: vec4f,
  params: vec4f,
};

// 与 pbr/00_types.wgsl 的 Camera 逐字节一致（332 floats = 1328B），直接复用 p3dCamBgl (@group(0))。
struct Camera {
  vp: mat4x4f,
  eye: vec4f,
  light_dir: vec4f,
  light_color: vec4f,
  ambient: vec4f,
  lights: array<GpuLight, 8>,
  light_vp: mat4x4f,
  shadow_params: vec4f,
  view: mat4x4f,
  env2: vec4f,
  env3: vec4f,
  env_info: vec4f,
  inv_vp: mat4x4f,
  env4: vec4f,
  atmos0: vec4f,
  atmos1: vec4f,
  csm_vp1: mat4x4f,
  csm_vp2: mat4x4f,
  csm_vp3: mat4x4f,
  csm_splits: vec4f,
  csm_bias: vec4f,
  csm_texel: vec4f,
  csm_params: vec4f,
  csm_fade: vec4f,
  weather0: vec4f,
  weather1: vec4f,
  weather2: vec4f,
  weather3: vec4f,
  weather4: vec4f,
  weather5: vec4f,
  weather6: vec4f,
};

// 单个存活草叶 GPU 实例（32B）
struct GrassBlade {
  pos_h: vec4f,    // xyz = 根部世界坐标, w = 叶片高度 (m)
  extra: vec4f,    // x = yaw 朝向角(rad), y = 自然弯曲度, z = 叶片底宽(m), w = 颜色/风相随机种子 [0,1]
};

// 可见草地分块描述（16B）：由 CPU 粗视锥+距离剔除后上传
struct GrassChunk {
  origin_x: f32,
  origin_z: f32,
  chunk_size: f32,
  grid_n: u32,     // 本块内每边候选草叶格点数（共 grid_n * grid_n 株）
};

// 草地场与剔除参数（512B = 128 floats，16B 严格对齐）
struct GrassParams {
  planes: array<vec4f, 6>,         // 主相机视锥 6 平面（xyz=normal, w=d）
  prev_vp: mat4x4f,                // 上一帧 VP（Temporal Hi-Z 遮挡查询用）
  eye_time: vec4f,                 // xyz=相机世界坐标, w=模拟时间(s)
  field_center: vec4f,             // xyz=草场中心, w=chunk_count
  blade_dim: vec4f,                // x=width, y=height, z=height_var, w=curvature
  lod_dist: vec4f,                 // x=lod0_dist, y=lod1_dist, z=max_dist, w=wind_strength
  terrain_seed: vec4f,             // x=terrain_amp, y=terrain_freq, z=seed(f32), w=max_blades_per_lod
  hiz_info: vec4f,                 // x=hiz_enabled(0/1), y=hiz_w, z=hiz_h, w=hiz_mip_count
  cull_flags: vec4f,               // x=frustum_on, y=distance_on, z=density_fade_on, w=receive_shadow
  base_color: vec4f,               // 线性 RGBA
  tip_color: vec4f,
  dry_color: vec4f,
  sss_color: vec4f,                // rgb=次表面色, w=subsurface_strength
  wind_info: vec4f,                // xy=wind_dir, z=wind_speed, w=wind_gust
  wind_extra: vec4f,               // x=gust_freq, y=turbulence, z=interactor_count, w=lod_index_hint
  interactors: array<vec4f, 8>,    // xyz=交互球世界坐标, w=压弯半径
};

// 与 C++ modules/runtime/src/render/terrain_math.h 逐式一致的确定性地形高度函数
fn grass_terrain_height(x: f32, z: f32, amp: f32, freq: f32) -> f32 {
  if (abs(amp) < 1e-6) { return 0.0; }
  let px = x * freq;
  let pz = z * freq;
  let h = sin(px) * cos(pz) * 0.55
        + sin(px * 1.9 + 1.3) * sin(pz * 1.7 + 0.7) * 0.28
        + cos((px - pz) * 2.6 + 2.1) * 0.17;
  return h * amp;
}

fn grass_terrain_normal(x: f32, z: f32, amp: f32, freq: f32) -> vec3f {
  if (abs(amp) < 1e-6) { return vec3f(0.0, 1.0, 0.0); }
  let eps = 0.15;
  let hx = grass_terrain_height(x + eps, z, amp, freq) - grass_terrain_height(x - eps, z, amp, freq);
  let hz = grass_terrain_height(x, z + eps, amp, freq) - grass_terrain_height(x, z - eps, amp, freq);
  return normalize(vec3f(-hx, 2.0 * eps, -hz));
}

fn grass_hash_u32(x0: u32) -> u32 {
  var x = x0;
  x = x ^ (x >> 16u);
  x = x * 0x7feb352du;
  x = x ^ (x >> 15u);
  x = x * 0x846ca68bu;
  x = x ^ (x >> 16u);
  return x;
}

fn grass_hash01(s: u32) -> f32 {
  return f32(grass_hash_u32(s) & 0x00ffffffu) / 16777216.0;
}
