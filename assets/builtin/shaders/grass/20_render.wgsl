// GPU-Driven 3D 草地渲染（plans/39）：
//   · @group(0)：与 PBR 共享 Camera uniform + 4 级 CSM shadow_map(2DArray) + env IBL
//   · @group(1)：GrassParams uniform + 当前 LOD 的存活草叶 Storage Buffer
// 特性：贝塞尔弯叶、行进风浪 + 阵风 + 单叶微颤、8 球体交互压弯、逆光次表面散射、
//       4 级 CSM 阴影接收与近景 LOD0 阴影投射、雨天湿润反光、雪天草尖覆霜、高度散射雾。

@group(0) @binding(0) var<uniform> cam: Camera;
@group(0) @binding(1) var shadow_map: texture_depth_2d_array;
@group(0) @binding(2) var shadow_smp: sampler_comparison;
@group(0) @binding(3) var env_tex: texture_2d<f32>;
@group(0) @binding(4) var env_smp: sampler;
@group(0) @binding(5) var env_irr_tex: texture_2d<f32>;
@group(0) @binding(6) var scene_color: texture_2d<f32>;
@group(0) @binding(7) var env_cube: texture_cube<f32>;
@group(0) @binding(8) var env_irr_cube: texture_cube<f32>;

@group(1) @binding(0) var<uniform> gp: GrassParams;
@group(1) @binding(1) var<storage, read> blades: array<GrassBlade>;

struct GrassVOut {
  @builtin(position) p: vec4f,
  @location(0) world: vec3f,
  @location(1) normal: vec3f,
  @location(2) t_side: vec2f,     // x = t_height [0..1], y = side [-1..1]
  @location(3) seed: f32,
};

struct GrassShadowVOut {
  @builtin(position) p: vec4f,
};

struct GrassDisplaced {
  world: vec3f,
  normal: vec3f,
};

fn grass_eval_blade(blade: GrassBlade, side: f32, t: f32, taper: f32) -> GrassDisplaced {
  let root = blade.pos_h.xyz;
  let h = blade.pos_h.w;
  let yaw = blade.extra.x;
  let bend = blade.extra.y;
  let w = blade.extra.z;
  let seed = blade.extra.w;

  let cy = cos(yaw);
  let sy = sin(yaw);
  let right = vec3f(cy, 0.0, sy);
  let forward = vec3f(-sy, 0.0, cy);
  let terr_n = grass_terrain_normal(root.x, root.z, gp.terrain_seed.x, gp.terrain_seed.y);

  // ---- 统一风场：大尺度行进草浪 + 垂直向阵风起伏 + 单叶高频微颤 ----
  let time = gp.eye_time.w;
  var wdir = gp.wind_info.xy;
  let wlen = length(wdir);
  if (wlen > 1e-4) { wdir = wdir / wlen; } else { wdir = vec2f(1.0, 0.0); }
  let wperp = vec2f(-wdir.y, wdir.x);
  let wspd = gp.wind_info.z * gp.lod_dist.w;
  let wgust = gp.wind_info.w;
  let gfreq = max(gp.wind_extra.x, 0.1);
  let turb = gp.wind_extra.y;

  let proj_along = dot(root.xz, wdir);
  let proj_across = dot(root.xz, wperp);
  let scroll = time * (1.2 + wspd * 0.48);
  let wave1 = sin(proj_along * 0.34 - scroll + sin(proj_across * 0.18) * 1.4);
  let wave2 = sin(proj_along * 0.72 - scroll * 1.45 + proj_across * 0.31) * 0.45;
  let gust_env = 0.65 + 0.35 * sin(proj_along * 0.11 - time * gfreq * 2.2 + proj_across * 0.07);
  let flutter = sin(time * (4.5 + seed * 3.0) + seed * 41.0 + proj_along * 1.8) * (0.14 * turb);

  let wind_push = wspd * (0.12 + 0.09 * (wave1 + wave2) * (1.0 + wgust * gust_env) + flutter);
  let wind_vec = vec3f(wdir.x, 0.0, wdir.y) * clamp(wind_push, -0.55, 1.35)
               + vec3f(wperp.x, 0.0, wperp.y) * (flutter * wspd * 0.18);

  // ---- 交互压弯（角色 / 滚球 / 车辆经过时把周围草叶压向两侧） ----
  var trample_xz = vec2f(0.0);
  var trample_down = 0.0;
  let icnt = min(u32(gp.wind_extra.z + 0.5), 8u);
  for (var ii = 0u; ii < icnt; ii += 1u) {
    let it = gp.interactors[ii];
    if (it.w <= 0.01) { continue; }
    let d3 = root - it.xyz;
    let d = length(d3);
    if (d < it.w) {
      let falloff = 1.0 - d / it.w;
      let s = falloff * falloff;
      var push_dir = d3.xz;
      let pl = length(push_dir);
      if (pl > 1e-4) { push_dir = push_dir / pl; } else { push_dir = vec2f(cy, sy); }
      trample_xz += push_dir * (s * h * 0.95);
      trample_down = max(trample_down, s * 0.78);
    }
  }

  // ---- 二次贝塞尔弯叶（保持叶长近似防过度拉伸） ----
  let t2 = t * t;
  let lean = forward * (bend * h * t2) + wind_vec * (h * t2) + vec3f(trample_xz.x, 0.0, trample_xz.y) * t2;
  let horiz_len = length(lean.xz);
  let y_drop = min(horiz_len * 0.34, h * 0.58) + trample_down * h * 0.55 * t2;
  let spine = root + vec3f(lean.x, max(h * t - y_drop, 0.01 * t), lean.z);

  // 叶片横截面宽（顶部渐尖，并微曲法线增强高光立体感）
  let world = spine + right * (side * w * 0.5 * taper);
  let blade_n = normalize(mix(terr_n, normalize(forward * 0.55 + vec3f(0.0, 0.85, 0.0) + right * (side * 0.38)), 0.72));

  var o: GrassDisplaced;
  o.world = world;
  o.normal = blade_n;
  return o;
}

@vertex fn vs_grass(@builtin(instance_index) inst: u32,
                    @location(0) vdata: vec4f) -> GrassVOut {
  let blade = blades[min(inst, arrayLength(&blades) - 1u)];
  let disp = grass_eval_blade(blade, vdata.x, vdata.y, vdata.z);
  var o: GrassVOut;
  o.p = cam.vp * vec4f(disp.world, 1.0);
  o.world = disp.world;
  o.normal = disp.normal;
  o.t_side = vec2f(vdata.y, vdata.x);
  o.seed = blade.extra.w;
  return o;
}

@vertex fn vs_grass_shadow(@builtin(instance_index) inst: u32,
                           @location(0) vdata: vec4f) -> GrassShadowVOut {
  let blade = blades[min(inst, arrayLength(&blades) - 1u)];
  let disp = grass_eval_blade(blade, vdata.x, vdata.y, vdata.z);
  var o: GrassShadowVOut;
  o.p = cam.light_vp * vec4f(disp.world, 1.0);
  return o;
}

// ---- CSM 阴影采样（与 pbr/10_utils.wgsl 同口径） ----
fn g_csm_vp(ci: i32) -> mat4x4f {
  if (ci == 0) { return cam.light_vp; }
  if (ci == 1) { return cam.csm_vp1; }
  if (ci == 2) { return cam.csm_vp2; }
  return cam.csm_vp3;
}
fn g_csm_split(ci: i32) -> f32 {
  if (ci == 0) { return cam.csm_splits.x; }
  if (ci == 1) { return cam.csm_splits.y; }
  if (ci == 2) { return cam.csm_splits.z; }
  return cam.csm_splits.w;
}
fn g_csm_bias(ci: i32) -> f32 {
  if (ci == 0) { return cam.csm_bias.x; }
  if (ci == 1) { return cam.csm_bias.y; }
  if (ci == 2) { return cam.csm_bias.z; }
  return cam.csm_bias.w;
}
fn g_csm_texel(ci: i32) -> f32 {
  if (ci == 0) { return cam.csm_texel.x; }
  if (ci == 1) { return cam.csm_texel.y; }
  if (ci == 2) { return cam.csm_texel.z; }
  return cam.csm_texel.w;
}

fn grass_sample_shadow_layer(layer: i32, world: vec3f, n: vec3f, ndl: f32,
                             base_bias: f32, inv_res: f32, nrm_off: f32) -> f32 {
  let lc = g_csm_vp(layer) * vec4f(world + n * nrm_off, 1.0);
  if (lc.w <= 0.0) { return 1.0; }
  let ndc = lc.xyz / lc.w;
  let uv = vec2f(ndc.x, -ndc.y) * 0.5 + vec2f(0.5);
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) {
    return 1.0;
  }
  let bias = base_bias + inv_res * (1.0 - ndl) * 2.0;
  var sum = 0.0;
  for (var y = -1; y <= 1; y += 1) {
    for (var x = -1; x <= 1; x += 1) {
      sum += textureSampleCompareLevel(shadow_map, shadow_smp, uv + vec2f(f32(x), f32(y)) * inv_res, layer, ndc.z - bias);
    }
  }
  return sum / 9.0;
}

fn grass_shadow_factor(world: vec3f, n: vec3f, ndl: f32) -> f32 {
  if (gp.cull_flags.w < 0.5 || cam.shadow_params.z < 0.5) { return 1.0; }
  let count = i32(cam.csm_params.x + 0.5);
  if (count <= 1) {
    return grass_sample_shadow_layer(0, world, n, ndl, cam.shadow_params.x, cam.shadow_params.y, 0.0);
  }
  let vd = -(cam.view * vec4f(world, 1.0)).z;
  let max_d = cam.csm_fade.x;
  if (vd <= 0.0 || vd >= max_d) { return 1.0; }
  var ci = count - 1;
  for (var i = 0; i < 4; i += 1) {
    if (i < count && vd <= g_csm_split(i)) { ci = i; break; }
  }
  let inv_res = cam.csm_fade.z;
  let nb0 = cam.csm_params.z * g_csm_texel(ci) * 0.7;
  var sh = grass_sample_shadow_layer(ci, world, n, ndl, g_csm_bias(ci), inv_res, nb0);
  let blend_r = cam.csm_params.y;
  if (blend_r > 1e-3 && ci + 1 < count) {
    let sf = g_csm_split(ci);
    let sp = select(0.0, g_csm_split(ci - 1), ci > 0);
    let band = max((sf - sp) * blend_r, 0.25);
    let t = clamp((vd - (sf - band)) / band, 0.0, 1.0);
    if (t > 0.0) {
      let nb1 = cam.csm_params.z * g_csm_texel(ci + 1) * 0.7;
      let sh1 = grass_sample_shadow_layer(ci + 1, world, n, ndl, g_csm_bias(ci + 1), inv_res, nb1);
      sh = mix(sh, sh1, t);
    }
  }
  let fade_r = cam.csm_fade.y;
  if (fade_r > 1e-3 && max_d > 1e-3) {
    let fs = max_d * (1.0 - fade_r);
    sh = mix(sh, 1.0, clamp((vd - fs) / max(max_d - fs, 1e-3), 0.0, 1.0));
  }
  return sh;
}

fn grass_apply_fog(color: vec3f, world: vec3f) -> vec3f {
  let mode = i32(cam.atmos0.x + 0.5);
  if (mode == 0) { return color; }
  let diff = world - cam.eye.xyz;
  let d = length(diff);
  var f = 0.0;
  if (mode == 1) {
    f = smoothstep(cam.atmos0.y, max(cam.atmos0.z, cam.atmos0.y + 1e-4), d);
  } else {
    var dens = max(cam.atmos0.w, 0.0);
    if (cam.weather0.x > 0.5 && cam.weather5.y > 1e-4) {
      let avg_h = 0.5 * (max(cam.eye.y - cam.weather5.x, 0.0) + max(world.y - cam.weather5.x, 0.0));
      dens = dens * (0.28 + 0.72 * exp(-avg_h * cam.weather5.y));
    }
    let t = dens * d;
    f = 1.0 - exp(-t * t);
  }
  var fog_col = cam.atmos1.xyz;
  if (cam.weather0.x > 0.5 && cam.weather4.w > 1e-4 && d > 1e-3) {
    let vdir = diff / d;
    let sun = normalize(cam.weather1.xyz);
    let mie = pow(max(dot(vdir, sun), 0.0), 8.0) * cam.weather4.w * smoothstep(-0.08, 0.25, sun.y);
    let warm = mix(vec3f(1.0, 0.55, 0.24), vec3f(1.0, 0.94, 0.82), smoothstep(0.02, 0.42, sun.y));
    fog_col = fog_col + warm * mie * 0.65;
  }
  return mix(color, fog_col, clamp(f, 0.0, 1.0));
}

fn grass_tonemap(x: vec3f) -> vec3f {
  let mode = i32(cam.atmos1.w + 0.5);
  if (mode == 0 || mode == 1) { return clamp(x, vec3f(0.0), vec3f(1.0)); }
  if (mode == 2) { return clamp(x / (vec3f(1.0) + x), vec3f(0.0), vec3f(1.0)); }
  if (mode == 3) {
    let c = max(x - vec3f(0.004), vec3f(0.0));
    return pow((c * (6.2 * c + 0.5)) / (c * (6.2 * c + 1.7) + 0.06), vec3f(2.2));
  }
  let a = 2.51; let b = 0.03; let c = 2.43; let d = 0.59; let e = 0.14;
  return clamp((x * (a * x + b)) / (x * (c * x + d) + e), vec3f(0.0), vec3f(1.0));
}

fn grass_srgb(c: vec3f) -> vec3f {
  let x = clamp(c, vec3f(0.0), vec3f(1.0));
  return select(1.055 * pow(x, vec3f(1.0 / 2.4)) - 0.055, x * 12.92, x <= vec3f(0.0031308));
}

@fragment fn fs_grass(in: GrassVOut, @builtin(front_facing) ff: bool) -> @location(0) vec4f {
  let t = clamp(in.t_side.x, 0.0, 1.0);
  var n = normalize(in.normal);
  if (!ff) { n = normalize(vec3f(-n.x, abs(n.y) * 0.75 + 0.25, -n.z)); }

  // 大尺度世界空间色斑变化（避免整片草地死板单色）
  let patch_n = 0.5 + 0.5 * sin(in.world.x * 0.16 + sin(in.world.z * 0.13) * 1.6) * cos(in.world.z * 0.19);
  var albedo = mix(gp.base_color.rgb, gp.tip_color.rgb, pow(t, 0.78));
  albedo = mix(albedo, gp.dry_color.rgb, clamp((patch_n * 0.55 + in.seed * 0.35 - 0.32) * 0.75, 0.0, 0.55) * (0.35 + 0.65 * t));

  // 天气联动：湿润变深反光 + 雪天草尖覆霜
  var wet = 0.0;
  var snow = 0.0;
  if (cam.weather0.x > 0.5) {
    wet = clamp(cam.weather4.x, 0.0, 1.0);
    snow = clamp(cam.weather4.y, 0.0, 1.0);
    albedo = albedo * mix(1.0, 0.62, wet);
    let frost = smoothstep(0.25, 0.85, t + in.seed * 0.25) * snow;
    albedo = mix(albedo, vec3f(0.84, 0.89, 0.96), frost * 0.88);
  }

  let ao = mix(0.26, 1.0, smoothstep(0.0, 0.68, t));
  let v = normalize(cam.eye.xyz - in.world);

  // 主方向光 + CSM 阴影 + 次表面逆光透射 + 湿润镜面高光
  var color = vec3f(0.0);
  let L0 = cam.lights[0];
  if (L0.pos.w > 0.5) {
    let ldir = normalize(-L0.dir.xyz);
    // 草叶半包裹漫反射（双面薄叶受光柔和）
    let raw_ndl = dot(n, ldir);
    let wrap_ndl = clamp((raw_ndl + 0.35) / 1.35, 0.0, 1.0);
    let shade = grass_shadow_factor(in.world, n, max(raw_ndl, 0.0));
    let diff = (albedo / GRASS_PI) * wrap_ndl;

    // 逆光次表面透射（夕阳/逆光下草尖透亮泛金绿！）
    let back_dot = pow(clamp(dot(v, -ldir), 0.0, 1.0), 3.0);
    let sss = gp.sss_color.rgb * (gp.sss_color.w * back_dot * (0.25 + 0.75 * t) * (1.0 - snow * 0.75)) / GRASS_PI;

    // 叶片微高光（雨天湿润时明显增强）
    let hv = normalize(v + ldir);
    let shininess = mix(24.0, 96.0, wet);
    let spec_amp = mix(0.04, 0.26, wet) * (0.3 + 0.7 * t);
    let spec = vec3f(pow(max(dot(n, hv), 0.0), shininess) * spec_amp);

    color += (diff + sss + spec) * L0.color.rgb * shade;
  }

  // 半球环境漫反射（天空/地面色随昼夜和天气变化）
  let hemi_t = clamp(n.y * 0.5 + 0.5, 0.0, 1.0);
  let env_diff = mix(cam.env3.rgb, cam.env2.rgb, hemi_t);
  color += env_diff * albedo * ao * (0.95 + 0.45 * cam.weather4.z);

  // CSM 级联调试染色（MAQUE_CSM_DEBUG=1）
  if (cam.csm_params.w > 0.5 && cam.shadow_params.z > 0.5) {
    let count = i32(cam.csm_params.x + 0.5);
    let vd = -(cam.view * vec4f(in.world, 1.0)).z;
    if (vd > 0.0 && vd < cam.csm_fade.x) {
      var ci = count - 1;
      for (var i = 0; i < 4; i += 1) {
        if (i < count && vd <= g_csm_split(i)) { ci = i; break; }
      }
      var tint = vec3f(0.95, 0.22, 0.22);
      if (ci == 1) { tint = vec3f(0.22, 0.90, 0.30); }
      else if (ci == 2) { tint = vec3f(0.24, 0.45, 0.98); }
      else if (ci == 3) { tint = vec3f(0.96, 0.86, 0.20); }
      color = mix(color, tint, 0.35);
    }
  }

  let fogged = grass_apply_fog(color, in.world);
  let mapped = grass_tonemap(fogged * cam.eye.w);
  return vec4f(grass_srgb(mapped), 1.0);
}
