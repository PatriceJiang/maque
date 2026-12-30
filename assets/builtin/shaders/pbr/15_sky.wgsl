// 天空背景：支持 envmap（equirect/cubemap）与动态天气程序化大气天空（Rayleigh/Mie + FBM 云 + 星空 + 闪电）。
struct SkyVOut {
  @builtin(position) p: vec4f,
  @location(0) ndc: vec2f,
};

@vertex fn vs_sky(@builtin(vertex_index) i: u32) -> SkyVOut {
  var pos = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
  var o: SkyVOut;
  /* Far depth so the sky can be drawn after opaque geometry with early-Z:
   * only pixels not covered by opaque/grass pay the procedural-cloud cost. */
  o.p = vec4f(pos[i], 1.0, 1.0);
  o.ndc = pos[i];
  return o;
}

fn sky_hash2(p: vec2f) -> f32 {
  var p3 = fract(vec3f(p.x, p.y, p.x) * 0.1031);
  p3 = p3 + vec3f(dot(p3, p3.yzx + vec3f(33.33)));
  return fract((p3.x + p3.y) * p3.z);
}

fn sky_noise2(p: vec2f) -> f32 {
  let i = floor(p);
  let f = fract(p);
  /* Quintic C2 插值：彻底消除二阶导数不连续造成的方格网格感 */
  let u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  let a = sky_hash2(i);
  let b = sky_hash2(i + vec2f(1.0, 0.0));
  let c = sky_hash2(i + vec2f(0.0, 1.0));
  let d = sky_hash2(i + vec2f(1.0, 1.0));
  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

fn sky_fbm(p0: vec2f) -> f32 {
  var p = p0;
  var sum = 0.0;
  var amp = 0.5;
  /* 每级 octave 旋转 37°（0.8,-0.6 / 0.6,0.8）彻底打破轴对齐方格纹 */
  let rot = mat2x2f(0.80, -0.60, 0.60, 0.80);
  for (var i = 0; i < 5; i += 1) {
    sum += sky_noise2(p) * amp;
    p = (rot * p) * 2.04 + vec2f(17.3, 9.2);
    amp *= 0.5;
  }
  return sum;
}

fn weather_procedural_sky(dir: vec3f) -> vec3f {
  let sun = normalize(cam.weather1.xyz);
  let sun_h = sun.y;
  let day = smoothstep(-0.12, 0.22, sun_h);
  let sunset = exp(-pow((sun_h - 0.06) * 5.2, 2.0));
  let overcast = clamp(cam.weather2.x, 0.0, 1.0);

  /* 天顶色 / 地平线色：随太阳高度角连续变化（白昼晴蓝 / 日落金橙 / 夜晚深蓝） */
  let zenith_day = vec3f(0.06, 0.24, 0.68);
  let zenith_night = vec3f(0.012, 0.020, 0.055);
  let horiz_day = vec3f(0.42, 0.66, 0.92);
  let horiz_sunset = vec3f(1.05, 0.38, 0.12);
  let horiz_night = vec3f(0.028, 0.042, 0.082);

  var zenith = mix(zenith_night, zenith_day, day);
  var horiz = mix(horiz_night, horiz_day, day);
  horiz = mix(horiz, horiz_sunset, sunset * (1.0 - 0.55 * overcast));
  zenith = mix(zenith, vec3f(0.16, 0.20, 0.30) * (0.25 + 0.75 * day), overcast * 0.78);
  horiz = mix(horiz, vec3f(0.32, 0.36, 0.42) * (0.22 + 0.78 * day), overcast * 0.72);

  let up_t = pow(clamp(dir.y * 2.2, 0.0, 1.0), 0.58);
  var col = mix(horiz, zenith, up_t);
  /* 地面下半球渐变 */
  if (dir.y < 0.0) {
    let ground = mix(vec3f(0.02, 0.025, 0.03), vec3f(0.14, 0.16, 0.13), day);
    col = mix(horiz, ground, clamp(-dir.y * 3.5, 0.0, 1.0));
  }

  /* Mie 太阳光晕 + 太阳圆盘 */
  let cos_sun = max(dot(dir, sun), 0.0);
  let sun_vis = smoothstep(-0.06, 0.06, sun_h) * (1.0 - overcast * 0.85);
  let sun_col = mix(vec3f(1.0, 0.45, 0.15), vec3f(1.0, 0.96, 0.88), smoothstep(0.0, 0.35, sun_h));
  col += sun_col * (pow(cos_sun, 16.0) * 0.42 + pow(cos_sun, 240.0) * 1.4) * sun_vis;
  col += sun_col * smoothstep(0.9992, 0.9997, cos_sun) * 5.5 * sun_vis;

  /* 夜间星空 */
  let night = smoothstep(0.08, -0.14, sun_h) * (1.0 - overcast * 0.9);
  if (night > 0.01 && dir.y > 0.02) {
    let sp = (dir.xz / max(dir.y + 0.22, 0.22)) * 95.0;
    let cell = floor(sp);
    let f = fract(sp);
    let r_pres = sky_hash2(cell);
    if (r_pres > 0.968) {
      let off = vec2f(sky_hash2(cell + vec2f(13.1, 7.7)), sky_hash2(cell + vec2f(4.3, 29.5))) * 0.6 + 0.2;
      let d_star = length(f - off);
      let star = smoothstep(0.16, 0.02, d_star) * smoothstep(0.968, 0.998, r_pres);
      let twinkle = 0.72 + 0.28 * sin(cam.weather0.y * 2.8 + r_pres * 90.0);
      let s_tint = mix(vec3f(0.82, 0.90, 1.0), vec3f(1.0, 0.94, 0.80), sky_hash2(cell + vec2f(2.1, 5.9)));
      col += s_tint * star * twinkle * night * smoothstep(0.02, 0.24, dir.y) * 1.75;
    }
  }

  /* 动态 FBM 云层（平面投影，随全局风场漂移） */
  if (dir.y > 0.015 && cam.weather2.x > 0.02) {
    let alt = max(cam.weather2.w, 40.0);
    let uv0 = dir.xz * (alt / (dir.y * 210.0 + 28.0));
    let drift = cam.weather3.xy * (cam.weather0.y * cam.weather2.z * 0.085);
    let warp = vec2f(sky_fbm(uv0 * 0.45 - drift * 0.6), sky_fbm(uv0 * 0.45 + vec2f(5.2, 1.3) - drift * 0.6));
    let n1 = sky_fbm(uv0 * 0.55 + warp * 0.55 - drift);
    let n2 = sky_fbm(uv0 * 1.25 - drift * 1.45 + vec2f(4.2, -2.8));
    let shape = n1 * 0.72 + n2 * 0.28;
    let thr = mix(0.66, 0.24, overcast);
    let alpha = smoothstep(thr, thr + 0.25, shape) * clamp(cam.weather2.y, 0.0, 2.0) * 0.92;
    let horiz_fade = smoothstep(0.015, 0.14, dir.y);
    let c_alpha = clamp(alpha * horiz_fade, 0.0, 0.96);

    /* 云顶亮面 + 云底暗面 + 逆光银边散射 */
    let n_sun = sky_fbm((uv0 + sun.xz * 0.18) * 0.55 + warp * 0.55 - drift);
    let self_shade = clamp(0.50 + (shape - n_sun) * 2.8, 0.18, 1.0);
    let c_lit = mix(vec3f(0.07, 0.09, 0.14), mix(vec3f(1.05, 1.06, 1.08), vec3f(1.15, 0.58, 0.30), sunset), day);
    let c_dark = mix(vec3f(0.02, 0.03, 0.05), vec3f(0.22, 0.27, 0.36), day) * (1.0 - 0.40 * overcast);
    var cloud_col = mix(c_dark, c_lit, self_shade);
    cloud_col += sun_col * pow(cos_sun, 10.0) * 0.55 * day * (1.0 - 0.4 * overcast);
    /* 雷暴闪电从云层内部照亮 */
    cloud_col += vec3f(0.85, 0.92, 1.0) * cam.weather4.z * (0.65 + 0.9 * shape);
    col = mix(col, cloud_col, c_alpha);
  }

  /* 全局闪电环境泛光 + 地平线雾气自然过渡 */
  col += vec3f(0.42, 0.48, 0.62) * cam.weather4.z * 0.6;
  let tint = cam.weather6.xyz;
  if (dot(tint, tint) > 1e-4) { col = col * tint; }
  if (i32(cam.atmos0.x + 0.5) != 0) {
    let hf = smoothstep(0.09, -0.02, dir.y);
    col = mix(col, cam.atmos1.xyz, hf * 0.62);
  }
  return col;
}

@fragment fn fs_sky(in: SkyVOut) -> @location(0) vec4f {
  /* inv_vp 反推世界坐标：clip = inv_vp * (ndc, 1, 1)；方向 = world - eye。 */
  let clip = vec4f(in.ndc.x, in.ndc.y, 1.0, 1.0);
  let wpos = cam.inv_vp * clip;
  let dir = normalize(wpos.xyz / max(wpos.w, 1e-6) - cam.eye.xyz);
  if (cam.weather0.x > 0.5 && cam.weather1.w > 0.5) {
    return tone_output(weather_procedural_sky(dir), 1.0);
  }
  let env = env_sample(dir, 0.0) * cam.env_info.x;
  return tone_output(env, 1.0);
}
