/* geometry_showcase probe: loads the operator showcase model, verifies the
 * compile-product buckets/groups and instantiates it for rendering. */
let handle = -1;
let root = -1;

function on_start() {
  handle = model.load("models/geometry_showcase.mqm", "");
  if (handle < 1) {
    log("[geometry_probe] FAIL load err=" + model.last_error());
    return;
  }
  let parts = [];
  for (let i = 0; i < model.part_count(handle); i++) {
    parts.push(model.part_name(handle, i) + ":" + model.part_material(handle, i) + ":" + model.part_index(handle, model.part_name(handle, i)));
  }
  log("[geometry_probe] loaded h=" + handle + " parts=" + model.part_count(handle) +
      " mats=" + model.material_count(handle) + " list=" + parts.join(","));
  root = model.instantiate(handle, -1, 0.0, 0.0, 0.0);
  if (root < 0) {
    log("[geometry_probe] FAIL instantiate err=" + model.last_error());
    return;
  }
  const group = model.instance_group(root, "showcase");
  log("[geometry_probe] instance h=" + handle + " root=" + root +
      " leaves=" + model.instance_part_count(root) + " group=" + group +
      " root_of_group=" + (group >= 0 ? model.instance_root(group) : -1));
}
