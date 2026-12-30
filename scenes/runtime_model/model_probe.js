/* Runtime model probe: loads .mqm DSL files, instantiates multi-material models,
 * animates group pivots, validates materials/picking/lifetime and supports a reload run.
 * Shell assertions live in tests/runtime_model_e2e.sh. */
const TURRET_PATH = "models/turret.mqm";
const CRATE_PATH = "models/crate.mqm";
const reload_enabled = env("PROBE_RELOAD") === "1";

let turret = -1, crate = -1;
let turret_root = -1, crate_root = -1;
let yaw = -1, barrel = -1, lid = -1;
let mini = -1, mini_root = -1;
let loaded = false;
let updates = 0;
let pick_done = false;
let release_done = false;
let reload_fired = false;

function r2(v) { return Math.round(v * 100.0) / 100.0; }

function vecStr(v) { return r2(v.x) + "," + r2(v.y) + "," + r2(v.z); }

function on_start() {
  const old_h = global_get("probe_old_model");
  const is_reload = old_h > 0;

  // ---- error paths: missing file + malformed DSL must fail with a diagnostic ----
  const missing = model.load("models/does_not_exist.mqm", "");
  log("[model_probe] missing=" + missing + " err=" + (model.last_error().length > 0 ? 1 : 0));
  const bad_compile = model.compile("version 1\npart = box(1, 1,\n", "", "");
  const bad_msg = model.last_error();
  log("[model_probe] bad_compile=" + bad_compile + " err=" + (bad_msg.length > 0 ? 1 : 0) +
      " formatted=" + (bad_msg.indexOf(":") > 0 ? 1 : 0));

  // Different parameters on reload prove params/compiled geometry are rebuilt, not cached.
  const turret_params = is_reload ? '{"accent":"#22ccff","segments":16}' : '{"accent":"#ff7a1a"}';

  turret = model.load(TURRET_PATH, turret_params);
  if (turret < 1) {
    log("[model_probe] FAIL turret load err=" + model.last_error());
    return;
  }
  crate = model.load(CRATE_PATH, is_reload ? '{"paint":"#3f5e58","body_w":1.3}' : "");
  if (crate < 1) {
    log("[model_probe] FAIL crate load err=" + model.last_error());
    return;
  }

  let names = [];
  for (let i = 0; i < model.part_count(turret); i++) {
    names.push(model.part_name(turret, i) + ":" + model.part_material(turret, i));
  }
  let mats = [];
  for (let i = 0; i < model.material_count(turret); i++) mats.push(model.material_name(turret, i));
  log("[model_probe] turret h=" + turret + " parts=" + model.part_count(turret) +
      " mats=" + model.material_count(turret) + " parts=" + names.join(","));
  log("[model_probe] palette " + mats.join(",") + " yaw_armor_idx=" + model.part_index(turret, "yaw/armor") +
      " missing_idx=" + model.part_index(turret, "nope"));
  log("[model_probe] crate h=" + crate + " parts=" + model.part_count(crate) +
      " mats=" + model.material_count(crate) + " lid_paint_idx=" + model.part_index(crate, "lid/paint"));

  turret_root = model.instantiate(turret, -1, -1.55, 0.0, 0.0);
  crate_root = model.instantiate(crate, -1, 1.50, 0.0, 0.0);
  if (turret_root < 0 || crate_root < 0) {
    log("[model_probe] FAIL instantiate err=" + model.last_error());
    return;
  }

  yaw = model.instance_group(turret_root, "yaw");
  barrel = model.instance_group(turret_root, "yaw/barrel");
  lid = model.instance_group(crate_root, "lid");
  const yaw_by_path = node_find_path(turret_root, "yaw");
  const barrel_by_path = node_find_path(turret_root, "yaw/barrel");
  const lid_by_path = node_find_path(crate_root, "lid");
  const path_ok = (yaw === yaw_by_path && barrel === barrel_by_path && lid === lid_by_path) ? 1 : 0;
  const yp = node_local_position(yaw);
  const bp = node_local_position(barrel);
  const lp = node_local_position(lid);
  log("[model_probe] nodes yaw=" + yaw + " barrel=" + barrel + " lid=" + lid +
      " path_ok=" + path_ok + " root=" + turret_root + "," + crate_root);
  log("[model_probe] local yaw=" + vecStr(yp) + " barrel=" + vecStr(bp) + " lid=" + vecStr(lp));

  // ---- materials are ordinary asset.PbrMaterial components on leaf nodes ----
  const armor_idx = model.part_index(turret, "yaw/armor");
  const accent_idx = model.part_index(turret, "yaw/barrel/accent");
  const part = model.instance_part(turret_root, armor_idx);
  const part_name = model.instance_part(turret_root, accent_idx);
  log("[model_probe] material part=" + part + " armor rough=" +
      r2(node_get_number(part, "asset.PbrMaterial", "roughness")) +
      " metallic=" + r2(node_get_number(part, "asset.PbrMaterial", "metallic")) +
      " base_r=" + r2(node_get_number(part, "asset.PbrMaterial", "base_color.r")));
  log("[model_probe] accent base_r=" + r2(node_get_number(part_name, "asset.PbrMaterial", "base_color.r")) +
      " base_g=" + r2(node_get_number(part_name, "asset.PbrMaterial", "base_color.g")) +
      " metallic=" + r2(node_get_number(part_name, "asset.PbrMaterial", "metallic")));
  log("[model_probe] accent name=" + node_get_string(part_name, "asset.PbrMaterial", "name"));
  node_set_number(part, "asset.PbrMaterial", "roughness", 0.22);
  log("[model_probe] tweak roughness=" + r2(node_get_number(part, "asset.PbrMaterial", "roughness")));

  log("[model_probe] instance_count part=" + model.instance_part_count(turret_root) +
      " crate=" + model.instance_part_count(crate_root) +
      " root_of_part=" + model.instance_root(part) +
      " model_of_root=" + model.instance_model(turret_root) +
      " accent_leaf=" + model.instance_part(turret_root, accent_idx) + " accent_idx=" + accent_idx +
      " bad_leaf=" + model.instance_part(turret_root, 99));

  // ---- inline compile (runtime construction without a file) ----
  const src = 'version 1\nmat("m", color="#00ff00", metallic=0.2)\nbit = box(0.24, 0.24, 0.24) | mat("m")\n';
  mini = model.compile(src, "", "");
  if (mini < 1) {
    log("[model_probe] FAIL compile err=" + model.last_error());
  } else {
    mini_root = model.instantiate(mini, -1, 0.0, -4.0, 0.0);
    log("[model_probe] compile h=" + mini + " parts=" + model.part_count(mini) +
        " root=" + mini_root + " valid=" + model.valid(mini));
    const live_release = model.release(mini);
    log("[model_probe] release_live=" + live_release + " err=" + (model.last_error().length > 0 ? 1 : 0));
    entity_destroy(mini_root);
  }

  // ---- invalid handles are rejected with a diagnostic ----
  const bad_root = model.instantiate(-1, -1, 0, 0, 0);
  const bad_parts = model.part_count(-1);
  log("[model_probe] invalid root=" + bad_root + " parts=" + bad_parts +
      " err=" + (model.last_error().length > 0 ? 1 : 0));

  // 同一句柄的第二个实例复用已上传网格（不再出现 mesh_upload），并验证多实例归属/释放规则。
  const second_root = model.instantiate(turret, -1, 0.0, -6.0, 0.0);
  const second_ok = (second_root >= 0 && model.instance_part_count(second_root) === 9 &&
                     model.instance_model(second_root) === turret) ? 1 : 0;
  log("[model_probe] second root=" + second_root + " parts=" + model.instance_part_count(second_root) +
      " model=" + model.instance_model(second_root) +
      " leaf=" + model.instance_part(second_root, 0) + " ok=" + second_ok);
  log("[model_probe] release_turret_live=" + model.release(turret));
  entity_destroy(second_root);

  const camera = entity_find("camera");
  if (camera >= 0) {
    node_set_local_position(camera, 0.0, 1.05, 5.9);
    node_look_at(camera, 0.0, 0.56, 0.0);
  }

  if (reload_enabled && !is_reload) {
    global_set("probe_old_model", turret);
  } else if (is_reload) {
    log("[model_probe] reload old_valid=" + model.valid(old_h) + " old=" + old_h + " new=" + turret +
        " crate_new=" + crate);
    global_set("probe_old_model", 0);
  }
  loaded = true;
}

function update(dt) {
  if (!loaded) return;
  const f = director_frame();
  ++updates;

  // Group pivots: yaw around Y, barrel pitch around X, lid hinge around X.
  const yaw_ang = 0.30 + Math.sin(f * 0.12) * 0.42;
  node_set_local_rotation(yaw, 0.0, yaw_ang, 0.0);
  node_set_local_rotation(barrel, -0.10 + Math.sin(f * 0.09) * 0.12, 0.0, 0.0);
  const lid_ang = -0.75 * (0.5 + 0.5 * Math.sin(f * 0.11 - 0.6));
  node_set_local_rotation(lid, lid_ang, 0.0, 0.0);

  if (updates >= 3 && !pick_done) {
    pick_done = true;
    const hit = scene_raycast(-1.55, 3.0, 0.0, 0.0, -1.0, 0.0, 0.0);
    const owner = hit >= 0 ? model.instance_root(hit) : -1;
    const ok = (hit >= 0 && owner === turret_root) ? 1 : 0;
    log("[model_probe] pick hit=" + hit + " owner=" + owner + " root=" + turret_root + " ok=" + ok);
  }

  if (updates >= 2 && !release_done) {
    release_done = true;
    if (mini >= 1) {
      const rel = model.release(mini);
      log("[model_probe] release_after_destroy=" + rel + " valid=" + model.valid(mini));
      mini = -1;
    }
  }

  if (reload_enabled && !reload_fired && global_get("probe_old_model") > 0 && f >= 4) {
    reload_fired = true;
    log("[model_probe] reload_trigger old=" + turret + " frame=" + f);
    director_load_scene(scene_path());
  }
}
