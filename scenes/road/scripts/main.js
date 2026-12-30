/* Sweet Hollow Ct / Free Time — scene entry.
 *
 * The whole 3D world is generated when the scene starts by scripts/lib/world.js:
 * procedural meshes are built in JS and uploaded through mesh_upload, then drawn
 * with PBR materials. No offline models are used.
 */
import { MATERIALS, applyMaterial } from './lib/materials.js';
import { MB, Kit, uploadMesh } from './lib/mesh.js';
import { assembleWorld, assembleViewmodel } from './lib/world.js';

const W = 1898, H = 908;
const HUD_FILES = ['', 'ui/hud_1.png', 'ui/hud_2.png', 'ui/hud_3.png', 'ui/hud_4.png'];

const S = {
  hud: -1,
  m7: -1,
  selected: 1,
  photo: false,
  cam: -1,
  stats: { parts: 0, verts: 0, tris: 0 },
};

function spawnBatchNode(name, meshHandle, matKey, parent, opts) {
  const cfg = MATERIALS[matKey];
  if (!cfg) {
    log('road: missing material ' + matKey);
    return -1;
  }
  const id = entity_spawn();
  node_set_name(id, name);
  if (parent >= 0) node_set_parent(id, parent);
  const mr = node_add_component(id, 'render.MeshRenderer');
  mr.mesh_path = 'runtime://' + meshHandle;
  const cast = cfg.castShadow === undefined ? 1 : cfg.castShadow;
  mr.cast_shadow = (opts && opts.noShadow) ? 0 : cast;
  mr.receive_shadow = (opts && opts.noShadow) ? false : true;
  mr.frustum_culled = false;
  mr.occlusion_culled = false;
  const pm = node_add_component(id, 'asset.PbrMaterial');
  applyMaterial(pm, cfg);
  return id;
}

function spawnKit(kit, prefix, parent, opts) {
  let parts = 0, verts = 0, tris = 0;
  /* deterministic order */
  const keys = Array.from(kit.parts.keys()).sort();
  for (const matKey of keys) {
    const mb = kit.parts.get(matKey);
    if (!mb || mb.empty) continue;
    const handle = uploadMesh(mb, prefix + ':' + matKey);
    if (handle < 0) continue;
    spawnBatchNode(prefix + '_' + matKey, handle, matKey, parent, opts);
    parts++;
    verts += mb.count;
    tris += mb.i.length / 3;
  }
  S.stats.parts += parts;
  S.stats.verts += verts;
  S.stats.tris += tris;
  return parts;
}

function createHud() {
  const id = entity_spawn();
  node_set_name(id, 'hud_overlay');
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', W * 0.5);
  node_set_number(id, 'scn.Transform2D', 'y', H * 0.5);
  node_add_component(id, 'scn.Sprite');
  node_set_number(id, 'scn.Sprite', 'width', W);
  node_set_number(id, 'scn.Sprite', 'height', H);
  node_set_number(id, 'scn.Sprite', 'r', 1.0);
  node_set_number(id, 'scn.Sprite', 'g', 1.0);
  node_set_number(id, 'scn.Sprite', 'b', 1.0);
  node_set_string(id, 'scn.Sprite', 'texture', HUD_FILES[S.selected]);
  node_set_opacity(id, 1.0);
  node_set_z_index(id, 5000);
  return id;
}

function createM7Decal() {
  /* Small viewmodel stencil. It sits just right of the "All weapons" card and
     is hidden together with the HUD for clean photo captures. */
  const id = entity_spawn();
  node_set_name(id, 'm7_decal');
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', 1327.0);
  node_set_number(id, 'scn.Transform2D', 'y', H - 860.0);
  node_add_component(id, 'scn.Sprite');
  node_set_number(id, 'scn.Sprite', 'width', 108.0);
  node_set_number(id, 'scn.Sprite', 'height', 54.0);
  node_set_number(id, 'scn.Sprite', 'r', 1.0);
  node_set_number(id, 'scn.Sprite', 'g', 1.0);
  node_set_number(id, 'scn.Sprite', 'b', 1.0);
  node_set_string(id, 'scn.Sprite', 'texture', 'ui/m7.png');
  node_set_opacity(id, 1.0);
  node_set_z_index(id, 5001);
  return id;
}

function setHudState(n) {
  n = Math.max(1, Math.min(4, n | 0));
  if (n === S.selected && S.hud >= 0) return;
  S.selected = n;
  if (S.hud >= 0) node_set_string(S.hud, 'scn.Sprite', 'texture', HUD_FILES[S.selected]);
  log('road: tool -> ' + ['', 'Rocket', 'Cutter', 'Torch', 'All weapons'][S.selected]);
}

function resetCamera() {
  if (S.cam < 0) return;
  node_set_local_position(S.cam, 3.5, 1.75, 8.5);
  node_set_local_rotation(S.cam, -0.08, 0.27, 0.0);
}

function onStart() {
  S.cam = entity_find('camera');
  S.stats = { parts: 0, verts: 0, tris: 0 };
  S.photo = env('ROAD_PHOTO') === '1' || env('ROAD_HUD') === '0';
  const sel = parseInt(env('ROAD_SELECT') || '1', 10);
  S.selected = (sel >= 1 && sel <= 4) ? sel : 1;

  const worldKit = new Kit();
  assembleWorld(worldKit);
  spawnKit(worldKit, 'set', -1, {});

  /* First-person launcher: geometry is authored in camera space and parented to
     the camera, so it follows orbit / look-around while keeping PBR lighting. */
  if (S.cam >= 0) {
    const vm = new Kit();
    assembleViewmodel(vm);
    spawnKit(vm, 'launcher', S.cam, { noShadow: true });
  } else {
    log('road: camera entity not found; skipping viewmodel');
  }

  if (!S.photo) {
    S.hud = createHud();
    S.m7 = createM7Decal();
  }
  log('road: procedural set built — ' + S.stats.parts + ' material batches, ' +
      S.stats.verts + ' verts, ' + S.stats.tris + ' tris');
}

function update(dt) {
  /* Intentionally still: the composition is matched to the reference frame.
     The camera can still be orbited with the mouse (right-drag / wheel). */
}

function onKeyDown(target, key) {
  if (key === 49) setHudState(1);          /* 1 */
  else if (key === 50) setHudState(2);     /* 2 */
  else if (key === 51) setHudState(3);     /* 3 */
  else if (key === 81 || key === 52) setHudState(4);  /* Q / 4 */
  else if (key === 72) {                   /* H: toggle HUD for clean screenshots */
    if (S.hud >= 0) node_set_active(S.hud, 0);
    if (S.m7 >= 0) node_set_active(S.m7, 0);
    S.hud = -1;
    S.m7 = -1;
  } else if (key === 82) {                 /* R: reset the camera */
    resetCamera();
  }
}

export default function () {
  function safeStart() {
    try {
      onStart();
    } catch (e) {
      log('road: on_start failed: ' + (e && e.message ? e.message : e) + ' | ' + (e && e.stack ? e.stack : ''));
      throw e;
    }
  }
  return { on_start: safeStart, update: update, on_key_down: onKeyDown };
}
