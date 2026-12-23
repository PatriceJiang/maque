// Maque Nature Showcase（plans/39）：
//   · GPU-Driven 3D 草地 + 滚球实时压草交互 + 地形精确贴合
//   · 动态天气系统（1-7 切换 Clear/Cloudy/Overcast/Rain/Storm/Snow/Foggy，T 切昼夜，L 闪电）
//   · 4 级 CSM 阴影 + 多级 LOD（近/中/远树冠实时切面数）
//   · 6 层 Culling（视锥外物体 + 超距物体 + 远距微小物体 + 遮挡墙后隐藏箱体 + 阴影级联剔除 + Hi-Z 草地遮挡）

const TERRAIN_AMP = 1.6;
const TERRAIN_FREQ = 0.075;
const PRESET_NAMES = ["Clear", "Cloudy", "Overcast", "Rain", "Storm", "Snow", "Foggy"];
const TIME_STOPS = [10.2, 17.55, 22.8, 6.4, 13.0];

let t_sim = 0.0;
let cur_preset = 0;
let time_idx = 0;
let auto_time = false;
let wind_speed_ui = 3.2;
let rain_ui = 0.0;
let snow_ui = 0.0;
let forced_lod_ui = -1;
let ui_inited = false;
let ball_id = -1;
let hud_info = -1;
let hud_stats = -1;
let lod_near = -1;
let lod_mid = -1;
let lod_far = -1;
let spawned = false;

function spawn_box(name, x, y, z, sx, sy, sz, r, g, b, max_dist, occ_culled) {
  const id = entity_spawn();
  node_set_name(id, name);
  node_set_local_position(id, x, y, z);
  node_add_component(id, "render.MeshRenderer");
  node_set_number(id, "render.MeshRenderer", "geometry", 0);
  node_set_number(id, "render.MeshRenderer", "geometry_size.x", sx);
  node_set_number(id, "render.MeshRenderer", "geometry_size.y", sy);
  node_set_number(id, "render.MeshRenderer", "geometry_size.z", sz);
  node_set_number(id, "render.MeshRenderer", "max_draw_distance", max_dist);
  node_set_bool(id, "render.MeshRenderer", "occlusion_culled", occ_culled ? 1 : 0);
  node_add_component(id, "asset.PbrMaterial");
  node_set_number(id, "asset.PbrMaterial", "base_color.r", r);
  node_set_number(id, "asset.PbrMaterial", "base_color.g", g);
  node_set_number(id, "asset.PbrMaterial", "base_color.b", b);
  node_set_number(id, "asset.PbrMaterial", "roughness", 0.68);
  return id;
}

function snap_to_terrain(name, y_offset) {
  const id = entity_find(name);
  if (id < 0) return -1;
  const p = node_local_position(id);
  const gy = terrain_height_at(p.x, p.z, TERRAIN_AMP, TERRAIN_FREQ);
  node_set_local_position(id, p.x, gy + y_offset, p.z);
  return id;
}

function on_start() {
  ball_id = entity_find("roller_ball");
  hud_info = entity_find("hud_info");
  hud_stats = entity_find("hud_stats");
  lod_near = entity_find("lod_tree_near");
  lod_mid = entity_find("lod_tree_mid");
  lod_far = entity_find("lod_tree_far");

  // 把静态石碑/石拱/遮挡墙/LOD 树木精准贴合到起伏地形表面
  snap_to_terrain("monolith_center", 2.4);
  snap_to_terrain("arch_left", 2.2);
  snap_to_terrain("arch_right", 2.2);
  const al = entity_find("arch_left");
  if (al >= 0) {
    const p = node_local_position(al);
    const lintel = entity_find("arch_lintel");
    if (lintel >= 0) node_set_local_position(lintel, 5.7, p.y + 2.55, -1.5);
  }
  snap_to_terrain("occluder_wall", 2.4);
  snap_to_terrain("lod_tree_near_trunk", 1.0);
  snap_to_terrain("lod_tree_near", 2.75);
  snap_to_terrain("lod_tree_mid_trunk", 1.3);
  snap_to_terrain("lod_tree_mid", 3.55);
  snap_to_terrain("lod_tree_far_trunk", 1.5);
  snap_to_terrain("lod_tree_far", 4.15);

  if (!spawned) {
    spawned = true;
    // ① 遮挡墙正后方隐藏的 10 个箱体（验证 CPU CoarseOccluderZBuffer 遮挡剔除）
    for (let i = 0; i < 10; i++) {
      const bx = -11.4 + (i % 5) * 0.85;
      const bz = 1.6 - Math.floor(i / 5) * 1.4;
      const gy = terrain_height_at(bx, bz, TERRAIN_AMP, TERRAIN_FREQ);
      spawn_box("occ_hidden_" + i, bx, gy + 0.7, bz, 0.7, 0.7, 0.7, 0.85, 0.35, 0.25, 0.0, true);
    }
    // ② 视锥外两侧各 8 个远景石柱（验证 Frustum Culling）
    for (let i = 0; i < 16; i++) {
      const side = (i % 2 === 0) ? -1 : 1;
      const px = side * (36.0 + Math.floor(i / 2) * 3.5);
      const pz = 12.0 - Math.floor(i / 2) * 4.0;
      spawn_box("frustum_out_" + i, px, 1.5, pz, 1.5, 3.0, 1.5, 0.55, 0.55, 0.58, 0.0, true);
    }
    // ③ 超出 max_draw_distance 的 6 个远景塔（验证 Distance Culling）
    for (let i = 0; i < 6; i++) {
      const px = -12.0 + i * 5.0;
      spawn_box("dist_far_" + i, px, 2.0, -42.0, 1.8, 3.5, 1.8, 0.60, 0.56, 0.52, 32.0, true);
    }
    // ④ 远距微小物 6 枚（验证 Small Feature Screen-Size Culling，阈值 2.5px）
    for (let i = 0; i < 6; i++) {
      const px = -6.0 + i * 2.4;
      spawn_box("tiny_pebble_" + i, px, 1.2, -38.0, 0.06, 0.06, 0.06, 0.7, 0.7, 0.65, 0.0, true);
    }
  }

  // 支持通过配置/环境变量预设天气与昼夜时刻（便于自动化多天气截图验证）
  const env_preset = env("MEADOW_PRESET");
  if (env_preset !== "") {
    cur_preset = parseInt(env_preset, 10) || 0;
    weather_set_preset(cur_preset, 0.0);
  }
  const env_time = env("MEADOW_TIME");
  if (env_time !== "") {
    weather_set_time(parseFloat(env_time));
  }
  const env_flash = env("MEADOW_LIGHTNING");
  if (env_flash === "1") {
    weather_trigger_lightning();
  }
}

function on_key_down(target, key) {
  // 1..7 切换天气预设（ASCII '1'=49 .. '7'=55）
  if (key >= 49 && key <= 55) {
    cur_preset = key - 49;
    weather_set_preset(cur_preset, 1.5);
    log("meadow: weather preset -> " + PRESET_NAMES[cur_preset]);
  } else if (key === 84) { // 'T' 切换昼夜时刻
    time_idx = (time_idx + 1) % TIME_STOPS.length;
    weather_set_time(TIME_STOPS[time_idx]);
    log("meadow: time -> " + TIME_STOPS[time_idx] + "h");
  } else if (key === 91 || key === 45) { // '[' 或 '-' 时间减 0.5 小时
    weather_set_time(weather_get_time() - 0.5);
  } else if (key === 93 || key === 61) { // ']' 或 '=' 时间加 0.5 小时
    weather_set_time(weather_get_time() + 0.5);
  } else if (key === 80) { // 'P' 开关自动昼夜流逝
    auto_time = !auto_time;
    log("meadow: auto_time=" + (auto_time ? "ON" : "OFF"));
  } else if (key === 76) { // 'L' 触发雷暴闪电
    weather_trigger_lightning();
  }
}

function update(dt) {
  t_sim += dt;
  if (auto_time) {
    weather_set_time(weather_get_time() + dt * 1.2);
  }

  // 亮铜滚球在草坡上沿椭圆路径滚动，实时压弯经过处的 3D 草叶！
  if (ball_id >= 0) {
    const ang = t_sim * 0.75 + 0.6;
    const bx = Math.cos(ang) * 5.2;
    const bz = 7.6 + Math.sin(ang) * 3.4;
    const gy = terrain_height_at(bx, bz, TERRAIN_AMP, TERRAIN_FREQ);
    node_set_local_position(ball_id, bx, gy + 0.72, bz);
    node_set_local_rotation(ball_id, t_sim * 1.4, -ang, 0.0);
    grass_set_interactor(0, bx, gy + 0.35, bz, 2.3);
  }

  // 刷新 2D HUD（展示天气、CSM、LOD 与各层 Culling 真实数据）
  if (hud_info >= 0) {
    const hr = weather_get_time();
    const wet = Math.round(weather_get_wetness() * 100);
    const snw = Math.round(weather_get_snow() * 100);
    const pname = PRESET_NAMES[cur_preset] || "Custom";
    ui_set_text(
      hud_info,
      "Weather: " + pname + " | Time: " + hr.toFixed(1) + "h" + (auto_time ? " [AUTO]" : "") +
      " | Wet: " + wet + "% | Snow: " + snw + "%  [1-7 Weather, T/[-/+] Time, P Cycle, L Lightning, F2 UI, F4 CSM]"
    );
  }
  if (hud_stats >= 0) {
    const tot = render3d_stat("total");
    const ren = render3d_stat("rendered");
    const fru = render3d_stat("frustum");
    const dst = render3d_stat("distance");
    const sml = render3d_stat("small");
    const occ = render3d_stat("occlusion");
    const shc = render3d_stat("shadow_culled");
    const csm = render3d_stat("csm_cascades");
    const hiz = render3d_stat("hiz") > 0 ? "ON" : "WARM";
    const gcv = render3d_stat("grass_chunks_vis");
    const gct = render3d_stat("grass_chunks_total");
    const gbl = render3d_stat("grass_blades");
    const l0 = lod_get_active(lod_near);
    const l1 = lod_get_active(lod_mid);
    const l2 = lod_get_active(lod_far);
    ui_set_text(
      hud_stats,
      "Draws " + ren + "/" + tot +
      " | Cull(F:" + fru + " D:" + dst + " S:" + sml + " O:" + occ + " Sh:" + shc + ")" +
      " | CSM:" + csm + " HiZ:" + hiz +
      " | Grass:" + gcv + "/" + gct + " chunks (" + gbl + " blades)" +
      " | LOD(" + l0 + "," + l1 + "," + l2 + ")"
    );
  }

  // F2 打开实时调参面板（鼠标滑条/下拉框直接控制天气、昼夜时间、风速与 LOD）
  if (imgui_enabled()) {
    if (!ui_inited) {
      imgui_set_pos(920.0, 64.0);
      imgui_set_size(340.0, 285.0);
      ui_inited = true;
    }
    if (imgui_begin("Nature Weather & Time")) {
      const np = Math.round(imgui_combo("Weather", cur_preset, "Clear,Cloudy,Overcast,Rain,Storm,Snow,Foggy"));
      if (np !== cur_preset) {
        cur_preset = np;
        weather_set_preset(cur_preset, 1.2);
      }
      const cur_h = weather_get_time();
      const new_h = imgui_slider_float("Time (0-24h)", cur_h, 0.0, 24.0);
      if (Math.abs(new_h - cur_h) > 0.005) {
        weather_set_time(new_h);
      }
      auto_time = imgui_checkbox("Auto Day/Night Cycle (P)", auto_time ? 1.0 : 0.0) !== 0.0;
      if (imgui_button("Trigger Lightning (L)")) {
        weather_trigger_lightning();
      }
      imgui_separator();
      const nw = imgui_slider_float("Wind Speed", wind_speed_ui, 0.0, 14.0);
      if (Math.abs(nw - wind_speed_ui) > 0.01) {
        wind_speed_ui = nw;
        weather_set_wind(0.92, 0.38, wind_speed_ui, wind_speed_ui * 0.22);
      }
      const nr = imgui_slider_float("Rain Override", rain_ui, 0.0, 1.0);
      if (Math.abs(nr - rain_ui) > 0.005) {
        rain_ui = nr;
        weather_set_rain(rain_ui);
      }
      const ns = imgui_slider_float("Snow Override", snow_ui, 0.0, 1.0);
      if (Math.abs(ns - snow_ui) > 0.005) {
        snow_ui = ns;
        weather_set_snow(snow_ui);
      }
      imgui_separator();
      const fl = Math.round(imgui_combo("Force Tree LOD", forced_lod_ui + 1, "Auto,LOD0,LOD1,LOD2")) - 1;
      if (fl !== forced_lod_ui) {
        forced_lod_ui = fl;
        if (lod_near >= 0) lod_set_force(lod_near, fl);
        if (lod_mid >= 0) lod_set_force(lod_mid, fl);
        if (lod_far >= 0) lod_set_force(lod_far, fl);
      }
    }
    imgui_end();
  }
}
