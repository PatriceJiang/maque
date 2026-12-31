/* J-20 showcase probe: load the MQM model, instantiate it, and frame a studio view.
 * View selection: env J20_VIEW = hero (default) | rear | top | side | front | detail.
 * The scene is deterministic; the model itself has no runtime animation. */
const VIEW = env("J20_VIEW") || "hero";

let handle = -1;
let root = -1;

function set_camera(pos, target, ortho, fov, ortho_h) {
  const cam = entity_find("camera");
  if (cam < 0) return;
  node_set_local_position(cam, pos[0], pos[1], pos[2]);
  node_set_number(cam, "render.Camera3D", "projection", ortho ? 1 : 0);
  node_set_number(cam, "render.Camera3D", "fov_y", fov);
  node_set_number(cam, "render.Camera3D", "ortho_height", ortho_h);
  node_set_number(cam, "render.Camera3D", "near", 0.1);
  node_set_number(cam, "render.Camera3D", "far", 400.0);
  node_look_at(cam, target[0], target[1], target[2]);
}

function on_start() {
  handle = model.load("models/j20.mqm", "");
  if (handle < 1) {
    log("[j20] FAIL load err=" + model.last_error());
    return;
  }
  let parts = [];
  for (let i = 0; i < model.part_count(handle); i++) {
    parts.push(model.part_name(handle, i));
  }
  log("[j20] loaded h=" + handle + " parts=" + model.part_count(handle) +
      " mats=" + model.material_count(handle) + " groups=see-tree");
  log("[j20] parts=" + parts.join(","));

  root = model.instantiate(handle, -1, 0.0, 0.0, 0.0);
  if (root < 0) {
    log("[j20] FAIL instantiate err=" + model.last_error());
    return;
  }
  let groups = ["airframe", "cockpit", "intakes", "wings", "canards", "stabilators",
                "fins", "engines", "gear", "sensors", "markings", "lights"];
  let found = [];
  for (const g of groups) {
    const n = model.instance_group(root, g);
    if (n >= 0) found.push(g + "=" + n);
  }
  log("[j20] root=" + root + " leaves=" + model.instance_part_count(root) +
      " groups=" + found.join(","));

  // Technical views (and explicit J20_CLEAN=1) drop the display floor so that
  // orthographic silhouettes and wireframes read cleanly against the dark sky.
  const clean = (VIEW === "top" || VIEW === "side" || VIEW === "front") || env("J20_CLEAN") === "1";
  if (clean) {
    for (const name of ["ground", "pad", "pad_ring"]) {
      const e = entity_find(name);
      if (e >= 0) node_set_active(e, 0);
    }
    // Balance the shadow side for technical / wireframe views.
    const pf = entity_find("port_fill");
    if (pf >= 0) node_set_number(pf, "render.Light", "intensity", 2.6);
    const cam = entity_find("camera");
    if (cam >= 0) node_set_number(cam, "render.Camera3D", "exposure", 1.55);
  }

  if (VIEW === "top") {
    // top-down orthographic: short side of the aircraft sits across the frame
    set_camera([0.0, 40.0, -0.03], [0.0, 1.9, 0.0], true, 33.0, 22.0);
  } else if (VIEW === "side") {
    set_camera([-45.0, 2.15, 0.0], [0.0, 2.15, 0.0], true, 33.0, 14.0);
  } else if (VIEW === "front") {
    set_camera([0.0, 2.15, 42.0], [0.0, 2.15, 0.0], true, 33.0, 8.8);
  } else if (VIEW === "rear") {
    set_camera([12.0, 7.1, -21.2], [0.0, 2.2, 0.2], false, 33.0, 8.6);
  } else if (VIEW === "detail") {
    set_camera([6.8, 4.1, 12.8], [0.15, 2.25, 4.7], false, 34.0, 8.6);
  } else if (VIEW === "hero") {
    set_camera([10.8, 5.9, 18.5], [0.0, 2.25, -0.15], false, 33.0, 8.6);
  } else if (VIEW === "high") {
    set_camera([10.5, 12.0, 15.0], [0.0, 2.0, 0.0], false, 35.0, 8.6);
  } else {
    log("[j20] unknown J20_VIEW=" + VIEW + ", using hero");
    set_camera([10.8, 5.9, 18.5], [0.0, 2.25, -0.15], false, 33.0, 8.6);
  }
  log("[j20] view=" + VIEW);
}

function update(dt) {
  // static display model
}
