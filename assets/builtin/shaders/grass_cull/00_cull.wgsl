// GPU 草地 Compute Culling + LOD0/1/2 分桶 + Temporal Hi-Z 遮挡剔除（plans/39）。
// 独立 Compute Shader 模块，避免与 grass 渲染模块的 group0 发生任何绑定冲突。

struct GrassBlade {
  pos_h: vec4f,    // xyz = 根部世界坐标, w = 叶片高度 (m)
  extra: vec4f,    // x = yaw 朝向角(rad), y = 自然弯曲度, z = 叶片底宽(m), w = 颜色/风相随机种子 [0,1]
};

struct GrassChunk {
  origin_x: f32,
  origin_z: f32,
  chunk_size: f32,
  grid_n: u32,
};

struct DrawIndexedIndirectArgs {
  index_count: u32,
  instance_count: atomic<u32>,
  first_index: u32,
  base_vertex: i32,
  first_instance: u32,
};

struct GrassParams {
  planes: array<vec4f, 6>,
  prev_vp: mat4x4f,
  eye_time: vec4f,
  field_center: vec4f,
  blade_dim: vec4f,
  lod_dist: vec4f,
  terrain_seed: vec4f,
  hiz_info: vec4f,
  cull_flags: vec4f,
  base_color: vec4f,
  tip_color: vec4f,
  dry_color: vec4f,
  sss_color: vec4f,
  wind_info: vec4f,
  wind_extra: vec4f,
  interactors: array<vec4f, 8>,
};

@group(0) @binding(0) var<uniform> gp: GrassParams;
@group(0) @binding(1) var<storage, read> chunks: array<GrassChunk>;
@group(0) @binding(2) var hiz_tex: texture_2d<f32>;
@group(0) @binding(3) var<storage, read_write> lod0_out: array<GrassBlade>;
@group(0) @binding(4) var<storage, read_write> lod1_out: array<GrassBlade>;
@group(0) @binding(5) var<storage, read_write> lod2_out: array<GrassBlade>;
@group(0) @binding(6) var<storage, read_write> indirect_args: array<DrawIndexedIndirectArgs, 3>;

fn grass_terrain_height(x: f32, z: f32, amp: f32, freq: f32) -> f32 {
  if (abs(amp) < 1e-6) { return 0.0; }
  let px = x * freq;
  let pz = z * freq;
  let h = sin(px) * cos(pz) * 0.55
        + sin(px * 1.9 + 1.3) * sin(pz * 1.7 + 0.7) * 0.28
        + cos((px - pz) * 2.6 + 2.1) * 0.17;
  return h * amp;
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

fn grass_sphere_outside_frustum(c: vec3f, r: f32) -> bool {
  for (var i = 0; i < 6; i += 1) {
    let pl = gp.planes[i];
    if (dot(pl.xyz, c) + pl.w < -r) {
      return true;
    }
  }
  return false;
}

fn grass_hiz_occluded(bmin: vec3f, bmax: vec3f) -> bool {
  if (gp.hiz_info.x < 0.5) { return false; }
  var min_nx = 1e9;
  var max_nx = -1e9;
  var min_ny = 1e9;
  var max_ny = -1e9;
  var min_z = 1e9;
  for (var ci = 0; ci < 8; ci += 1) {
    let p = vec3f(
      select(bmin.x, bmax.x, (ci & 1) != 0),
      select(bmin.y, bmax.y, (ci & 2) != 0),
      select(bmin.z, bmax.z, (ci & 4) != 0),
    );
    let cl = gp.prev_vp * vec4f(p, 1.0);
    if (cl.w <= 0.05) { return false; }
    let ndc = cl.xyz / cl.w;
    min_nx = min(min_nx, ndc.x); max_nx = max(max_nx, ndc.x);
    min_ny = min(min_ny, ndc.y); max_ny = max(max_ny, ndc.y);
    min_z = min(min_z, ndc.z);
  }
  if (min_z <= 0.0 || min_z >= 1.0) { return false; }
  if (max_nx < -1.0 || min_nx > 1.0 || max_ny < -1.0 || min_ny > 1.0) { return false; }

  let u0 = clamp(min_nx * 0.5 + 0.5, 0.0, 1.0);
  let u1 = clamp(max_nx * 0.5 + 0.5, 0.0, 1.0);
  let v0 = clamp(0.5 - max_ny * 0.5, 0.0, 1.0);
  let v1 = clamp(0.5 - min_ny * 0.5, 0.0, 1.0);

  let hw = gp.hiz_info.y;
  let hh = gp.hiz_info.z;
  let max_mip = max(i32(gp.hiz_info.w) - 1, 0);
  let px_span = max((u1 - u0) * hw, (v1 - v0) * hh);
  let mip = clamp(i32(ceil(log2(max(px_span, 1.0)))), 0, max_mip);
  let mw = max(i32(hw) >> u32(mip), 1);
  let mh = max(i32(hh) >> u32(mip), 1);
  let x0 = clamp(i32(floor(u0 * f32(mw))), 0, mw - 1);
  let x1 = clamp(i32(floor(u1 * f32(mw))), 0, mw - 1);
  let y0 = clamp(i32(floor(v0 * f32(mh))), 0, mh - 1);
  let y1 = clamp(i32(floor(v1 * f32(mh))), 0, mh - 1);

  var max_occ = textureLoad(hiz_tex, vec2i(x0, y0), mip).r;
  max_occ = max(max_occ, textureLoad(hiz_tex, vec2i(x1, y0), mip).r);
  max_occ = max(max_occ, textureLoad(hiz_tex, vec2i(x0, y1), mip).r);
  max_occ = max(max_occ, textureLoad(hiz_tex, vec2i(x1, y1), mip).r);
  return min_z > max_occ + 0.0025;
}

@compute @workgroup_size(64, 1, 1)
fn cs_grass_cull(@builtin(global_invocation_id) gid: vec3u) {
  let chunk_count = u32(gp.field_center.w + 0.5);
  if (chunk_count == 0u) { return; }
  let grid_n = chunks[0].grid_n;
  let per_chunk = grid_n * grid_n;
  if (per_chunk == 0u) { return; }
  let total = chunk_count * per_chunk;
  let idx = gid.x;
  if (idx >= total) { return; }

  let ci = idx / per_chunk;
  let local = idx - ci * per_chunk;
  let gx = local % grid_n;
  let gz = local / grid_n;
  let ch = chunks[ci];

  let step = ch.chunk_size / f32(grid_n);
  let cell_ix = i32(round((ch.origin_x + (f32(gx) + 0.5) * step) * 20.0));
  let cell_iz = i32(round((ch.origin_z + (f32(gz) + 0.5) * step) * 20.0));
  let seed_base = bitcast<u32>(cell_ix * 73856093 ^ cell_iz * 19349663) ^ u32(gp.terrain_seed.z);

  let jx = grass_hash01(seed_base + 11u);
  let jz = grass_hash01(seed_base + 23u);
  let h_rnd = grass_hash01(seed_base + 37u);
  let yaw_rnd = grass_hash01(seed_base + 53u);
  let bend_rnd = grass_hash01(seed_base + 71u);
  let col_rnd = grass_hash01(seed_base + 89u);
  let keep_rnd = grass_hash01(seed_base + 107u);

  let wx = ch.origin_x + (f32(gx) + 0.1 + 0.8 * jx) * step;
  let wz = ch.origin_z + (f32(gz) + 0.1 + 0.8 * jz) * step;
  let wy = gp.field_center.y + grass_terrain_height(wx, wz, gp.terrain_seed.x, gp.terrain_seed.y);

  let h_var = gp.blade_dim.z;
  var height = gp.blade_dim.y * (1.0 - h_var * 0.5 + h_rnd * h_var);
  var width = gp.blade_dim.x * (0.85 + 0.35 * bend_rnd);

  // ① 距离剔除
  let dist = length(vec3f(wx, wy + height * 0.5, wz) - gp.eye_time.xyz);
  let max_d = gp.lod_dist.z;
  if (gp.cull_flags.y > 0.5 && dist > max_d) { return; }

  // ② 远距确定性密度衰减 + 尾部高度渐隐
  let lod0_d = gp.lod_dist.x;
  let lod1_d = gp.lod_dist.y;
  if (gp.cull_flags.z > 0.5 && dist > lod0_d) {
    let dt = clamp((dist - lod0_d) / max(max_d - lod0_d, 1.0), 0.0, 1.0);
    let keep_prob = mix(1.0, 0.24, dt * dt);
    if (keep_rnd > keep_prob) { return; }
    width = width * (1.0 + dt * 0.55);
  }
  let fade_t = smoothstep(max_d * 0.82, max_d, dist);
  height = height * (1.0 - fade_t * 0.85);
  if (height < 0.03) { return; }

  // ③ 视锥 6 平面剔除
  let center = vec3f(wx, wy + height * 0.5, wz);
  let radius = max(height * 0.65, width * 2.0) + 0.15;
  if (gp.cull_flags.x > 0.5 && grass_sphere_outside_frustum(center, radius)) {
    return;
  }

  // ④ Temporal Hi-Z 遮挡剔除
  let bmin = vec3f(wx - width * 1.5, wy, wz - width * 1.5);
  let bmax = vec3f(wx + width * 1.5, wy + height * 1.15, wz + width * 1.5);
  if (grass_hiz_occluded(bmin, bmax)) {
    return;
  }

  var b: GrassBlade;
  b.pos_h = vec4f(wx, wy, wz, height);
  b.extra = vec4f(yaw_rnd * 6.2831853, gp.blade_dim.w * (0.65 + 0.7 * bend_rnd), width, col_rnd);

  let cap = u32(gp.terrain_seed.w + 0.5);
  // ⑤ LOD0 / LOD1 / LOD2 分桶 + Indirect Draw 计数（越界 clamp 防溢出）
  if (dist < lod0_d) {
    let slot = atomicAdd(&indirect_args[0].instance_count, 1u);
    if (slot < cap) { lod0_out[slot] = b; }
    else { atomicMin(&indirect_args[0].instance_count, cap); }
  } else if (dist < lod1_d) {
    let slot = atomicAdd(&indirect_args[1].instance_count, 1u);
    if (slot < cap) { lod1_out[slot] = b; }
    else { atomicMin(&indirect_args[1].instance_count, cap); }
  } else {
    let slot = atomicAdd(&indirect_args[2].instance_count, 1u);
    if (slot < cap) { lod2_out[slot] = b; }
    else { atomicMin(&indirect_args[2].instance_count, cap); }
  }
}
