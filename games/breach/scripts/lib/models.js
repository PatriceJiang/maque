/* NEON BREACH — Sculta GLB enemy & first-person weapon models (scripts/lib/models.js).
 *
 * Every visual mesh is a watertight CAD-grade multi-material .glb authored via Sculta
 * under assets/models/*.glb (exported directly to glTF Y-up, -Z forward, y=0 ground).
 *
 * Contract:
 *   buildEnemy(kind)  -> { root, parts, hitSpheres, height, radius, handles }
 *   animateEnemy(model, kind, t, s)   s = { moving, attack, hit, charge, dead }
 *   buildWeapon(kind) -> { root, parts, muzzle, handles }
 *   animateWeapon(model, kind, t, s)  s = { recoil, reload, switching, moving, aimed, sprint, firing }
 *                                     -> live camera-local muzzle { x, y, z }
 */

const PI = Math.PI;
const clamp01 = (v) => (v > 0 ? (v > 1 ? 1 : v) : 0);
const clamp = (v, lo, hi) => (v < lo ? lo : v > hi ? hi : v);

function spawnEmpty(parent, x, y, z) {
  const id = entity_spawn();
  node_add_component(id, 'scene.Transform3D');
  if (parent >= 0) node_set_parent(id, parent);
  if (x || y || z) node_set_local_position(id, x || 0, y || 0, z || 0);
  return id;
}

function spawnGlb(parent, path, x, y, z, rx, ry, rz, sx, sy, sz, castShadow) {
  const id = spawnEmpty(parent, x, y, z);
  if (rx || ry || rz) node_set_local_rotation(id, rx || 0, ry || 0, rz || 0);
  if (sx !== undefined && (sx !== 1 || sy !== 1 || sz !== 1)) node_set_local_scale(id, sx, sy, sz);
  node_add_component(id, 'render.MeshRenderer');
  node_set_string(id, 'render.MeshRenderer', 'mesh_path', path);
  node_set_number(id, 'render.MeshRenderer', 'cast_shadow', castShadow ? 1 : 0);
  node_set_bool(id, 'render.MeshRenderer', 'receive_shadow', true);
  return id;
}

/* =====================================================================
 * ENEMIES (root at ground y=0, facing -Z)
 * ===================================================================== */

function buildSkitter() {
  const root = spawnEmpty(-1, 0, 0, 0);
  const bodyPivot = spawnEmpty(root, 0, 0.49, 0);
  const body = spawnGlb(bodyPivot, 'assets/models/enemy_skitter_body.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);

  // 4 articulated spider legs mounted around the lower chassis sockets
  // Leg GLB extends along +X and down -Y from (0,0,0); rotate around Y so they splay out
  const legDefs = [
    { x:  0.30, y: 0.47, z: -0.21, yaw:  0.62, side:  1, phase: 0.0 },
    { x: -0.30, y: 0.47, z: -0.21, yaw:  PI - 0.62, side: -1, phase: PI },
    { x:  0.30, y: 0.47, z:  0.21, yaw: -0.62, side:  1, phase: PI },
    { x: -0.30, y: 0.47, z:  0.21, yaw: -PI + 0.62, side: -1, phase: 0.0 },
  ];
  const legs = [];
  const parts = [body];
  for (let i = 0; i < legDefs.length; ++i) {
    const ld = legDefs[i];
    const piv = spawnEmpty(root, ld.x, ld.y, ld.z);
    node_set_local_rotation(piv, 0, ld.yaw, 0);
    const mesh = spawnGlb(piv, 'assets/models/enemy_skitter_leg.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);
    legs.push({ piv, baseYaw: ld.yaw, side: ld.side, phase: ld.phase });
    parts.push(mesh);
  }

  return {
    root,
    parts,
    height: 0.96,
    radius: 0.72,
    hitSpheres: [
      { x: 0, y: 0.49, z: 0.02, r: 0.46, zone: 'body' },
      { x: 0, y: 0.48, z: -0.46, r: 0.21, zone: 'head' },
      { x:  0.48, y: 0.30, z: -0.34, r: 0.16, zone: 'body' },
      { x: -0.48, y: 0.30, z: -0.34, r: 0.16, zone: 'body' },
      { x:  0.48, y: 0.30, z:  0.34, r: 0.16, zone: 'body' },
      { x: -0.48, y: 0.30, z:  0.34, r: 0.16, zone: 'body' },
    ],
    handles: { bodyPivot, legs },
  };
}

function buildSentinel() {
  const root = spawnEmpty(-1, 0, 0, 0);
  const bodyPivot = spawnEmpty(root, 0, 0, 0);
  const body = spawnGlb(bodyPivot, 'assets/models/enemy_sentinel_body.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);
  const armPivot = spawnEmpty(bodyPivot, 0.36, 1.50, 0.0);
  const rifle = spawnGlb(armPivot, 'assets/models/enemy_sentinel_rifle.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);

  return {
    root,
    parts: [body, rifle],
    height: 1.96,
    radius: 0.52,
    hitSpheres: [
      { x: 0, y: 1.81, z: -0.02, r: 0.21, zone: 'head' },
      { x: 0, y: 1.42, z: 0.0, r: 0.38, zone: 'body' },
      { x: 0, y: 1.02, z: 0.0, r: 0.28, zone: 'body' },
      { x: -0.17, y: 0.48, z: 0.0, r: 0.26, zone: 'body' },
      { x:  0.17, y: 0.48, z: 0.0, r: 0.26, zone: 'body' },
      { x:  0.38, y: 1.32, z: -0.28, r: 0.28, zone: 'body' },
    ],
    handles: { bodyPivot, armPivot },
  };
}

function buildBrute() {
  const root = spawnEmpty(-1, 0, 0, 0);
  const bodyPivot = spawnEmpty(root, 0, 0, 0);
  const body = spawnGlb(bodyPivot, 'assets/models/enemy_brute.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);

  return {
    root,
    parts: [body],
    height: 2.74,
    radius: 1.22,
    hitSpheres: [
      { x: 0, y: 1.94, z: -0.52, r: 0.38, zone: 'head' },
      { x: 0, y: 2.55, z: -0.16, r: 0.25, zone: 'head' },
      { x: 0, y: 1.86, z: 0.02, r: 0.68, zone: 'body' },
      { x: -0.94, y: 2.08, z: 0.0, r: 0.54, zone: 'body' },
      { x:  0.94, y: 2.08, z: 0.0, r: 0.54, zone: 'body' },
      { x: -0.98, y: 1.38, z: 0.02, r: 0.44, zone: 'body' },
      { x:  0.98, y: 1.38, z: 0.02, r: 0.44, zone: 'body' },
      { x: -0.42, y: 0.60, z: 0.02, r: 0.42, zone: 'body' },
      { x:  0.42, y: 0.60, z: 0.02, r: 0.42, zone: 'body' },
    ],
    handles: { bodyPivot },
  };
}

function buildWarden() {
  const root = spawnEmpty(-1, 0, 0, 0);
  const bodyPivot = spawnEmpty(root, 0, 0, 0);
  const body = spawnGlb(bodyPivot, 'assets/models/enemy_warden_body.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);

  const ringA = spawnEmpty(bodyPivot, 0, 2.42, 0);
  const ringAMesh = spawnGlb(ringA, 'assets/models/enemy_warden_ring.glb', 0, 0, 0, 0, 0, 0, 1.0, 1.0, 1.0, true);
  const ringB = spawnEmpty(bodyPivot, 0, 2.42, 0);
  const ringBMesh = spawnGlb(ringB, 'assets/models/enemy_warden_ring.glb', 0, 0, 0, 0, 0, 0, 0.84, 0.84, 0.84, false);

  const cannonL = spawnEmpty(bodyPivot, -1.66, 1.98, -0.12);
  const cannonLMesh = spawnGlb(cannonL, 'assets/models/enemy_warden_cannon.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);
  const cannonR = spawnEmpty(bodyPivot,  1.66, 1.98, -0.12);
  const cannonRMesh = spawnGlb(cannonR, 'assets/models/enemy_warden_cannon.glb', 0, 0, 0, 0, 0, 0, 1, 1, 1, true);

  return {
    root,
    parts: [body, ringAMesh, ringBMesh, cannonLMesh, cannonRMesh],
    height: 4.24,
    radius: 1.85,
    hitSpheres: [
      { x: 0, y: 2.42, z: -0.58, r: 0.66, zone: 'core' },
      { x: 0, y: 2.42, z:  0.10, r: 0.96, zone: 'body' },
      { x: -1.66, y: 1.98, z: -0.20, r: 0.48, zone: 'body' },
      { x:  1.66, y: 1.98, z: -0.20, r: 0.48, zone: 'body' },
    ],
    handles: { bodyPivot, ringA, ringB, cannonL, cannonR },
  };
}

export function buildEnemy(kind) {
  if (kind === 'skitter') return buildSkitter();
  if (kind === 'sentinel') return buildSentinel();
  if (kind === 'brute') return buildBrute();
  if (kind === 'warden') return buildWarden();
  return buildSkitter();
}

export function animateEnemy(model, kind, t, s) {
  if (!model || !model.handles) return;
  const h = model.handles;
  const moving = !!(s && s.moving);
  const atk = clamp01(s && s.attack);
  const hit = clamp01(s && s.hit);
  const charge = clamp01(s && s.charge);
  const dead = clamp01(s && s.dead);

  if (kind === 'skitter') {
    const stride = moving ? 1.0 : 0.15;
    const bob = Math.sin(t * 13.0) * 0.04 * stride;
    const lunge = Math.sin(atk * PI) * 0.28;
    const pitch = -0.18 * atk + hit * 0.28 + dead * 0.65;
    const roll = Math.sin(t * 6.5) * 0.07 * stride + hit * 0.18;
    node_set_local_position(h.bodyPivot, 0, 0.49 + bob - dead * 0.26, -lunge + hit * 0.10);
    node_set_local_rotation(h.bodyPivot, pitch, 0, roll);
    for (let i = 0; i < h.legs.length; ++i) {
      const L = h.legs[i];
      const swing = Math.sin(t * 13.0 + L.phase) * 0.26 * stride;
      const lift = Math.max(0, Math.cos(t * 13.0 + L.phase)) * 0.22 * stride;
      node_set_local_rotation(L.piv, 0, L.baseYaw + swing, lift - dead * 0.55);
    }
  } else if (kind === 'sentinel') {
    const stride = moving ? 1.0 : 0.0;
    const bob = Math.abs(Math.sin(t * 7.2)) * 0.05 * stride;
    const sway = Math.sin(t * 7.2) * 0.045 * stride;
    node_set_local_position(h.bodyPivot, 0, bob - dead * 0.35, hit * 0.08);
    node_set_local_rotation(h.bodyPivot, -dead * 1.1 + hit * 0.16, sway * 0.6, sway);
    const aimPitch = 0.06 + atk * 0.14 - hit * 0.22;
    const recoilZ = Math.sin(atk * PI) * 0.10;
    node_set_local_position(h.armPivot, 0.36, 1.50, recoilZ);
    node_set_local_rotation(h.armPivot, aimPitch, 0, 0);
  } else if (kind === 'brute') {
    const stride = moving ? 1.0 : 0.0;
    const stomp = Math.abs(Math.sin(t * 4.6)) * 0.075 * stride;
    const roll = Math.sin(t * 4.6) * 0.065 * stride;
    const slamRear = atk < 0.75 ? (atk / 0.75) * 0.32 : (1.0 - (atk - 0.75) / 0.25) * -0.35;
    node_set_local_position(h.bodyPivot, 0, stomp + (atk < 0.75 ? atk * 0.12 : 0) - dead * 0.45, hit * 0.06);
    node_set_local_rotation(h.bodyPivot, slamRear + hit * 0.10 - dead * 1.25, 0, roll);
  } else if (kind === 'warden') {
    const speed = 1.0 + charge * 1.35;
    const hover = Math.sin(t * 2.1) * 0.18;
    const tilt = Math.sin(t * 1.3) * 0.07 + hit * 0.12;
    node_set_local_position(h.bodyPivot, 0, hover - dead * 0.85, hit * 0.10);
    node_set_local_rotation(h.bodyPivot, tilt + dead * 0.45, 0, Math.cos(t * 1.1) * 0.06);
    node_set_local_rotation(h.ringA, 0.42, t * 1.2 * speed, 0.28 + Math.sin(t * 0.7) * 0.18);
    node_set_local_rotation(h.ringB, -0.58, -t * 1.65 * speed, -0.36);
    const kick = Math.sin(atk * PI) * 0.32;
    const cBob = Math.sin(t * 3.0) * 0.08;
    node_set_local_position(h.cannonL, -1.66, 1.98 + cBob, -0.12 + kick);
    node_set_local_position(h.cannonR,  1.66, 1.98 - cBob, -0.12 + kick);
    node_set_local_rotation(h.cannonL, -atk * 0.12, 0.04, 0);
    node_set_local_rotation(h.cannonR, -atk * 0.12, -0.04, 0);
  }
}

/* =====================================================================
 * FIRST-PERSON WEAPONS (camera-local: -Z forward, +X right, +Y up)
 * ===================================================================== */

const WEAPON_BASE = {
  pulse: {
    glb: 'assets/models/weapon_pulse.glb',
    x: 0.255, y: -0.205, z: -0.50,
    aimX: 0.065, aimY: -0.125, aimZ: -0.44,
    rotY: 0.075, rotX: 0.015, scale: 0.84,
    muzzleOffset: { x: 0.0, y: 0.022, z: -0.525 },
  },
  scatter: {
    glb: 'assets/models/weapon_scatter.glb',
    x: 0.265, y: -0.215, z: -0.50,
    aimX: 0.075, aimY: -0.135, aimZ: -0.44,
    rotY: 0.078, rotX: 0.018, scale: 0.84,
    muzzleOffset: { x: 0.0, y: 0.032, z: -0.525 },
  },
};

function computeMuzzle(cfg, px, py, pz, rx, ry, rz) {
  const s = cfg.scale;
  const mx = cfg.muzzleOffset.x * s;
  const my = cfg.muzzleOffset.y * s;
  const mz = cfg.muzzleOffset.z * s;
  // Approximate Rz * Ry * Rx applied to local muzzle point
  const cx = Math.cos(rx), sx = Math.sin(rx);
  const cy = Math.cos(ry), sy = Math.sin(ry);
  const y1 = my * cx - mz * sx;
  const z1 = my * sx + mz * cx;
  const x2 = mx * cy + z1 * sy;
  const z2 = -mx * sy + z1 * cy;
  return { x: px + x2, y: py + y1, z: pz + z2 };
}

export function buildWeapon(kind) {
  const cfg = WEAPON_BASE[kind] || WEAPON_BASE.pulse;
  const root = spawnEmpty(-1, 0, 0, 0);
  const rig = spawnEmpty(root, cfg.x, cfg.y, cfg.z);
  node_set_local_rotation(rig, cfg.rotX, cfg.rotY, 0);
  node_set_local_scale(rig, cfg.scale, cfg.scale, cfg.scale);
  const gun = spawnGlb(rig, cfg.glb, 0, 0, 0, 0, 0, 0, 1, 1, 1, false);
  const muzzle = computeMuzzle(cfg, cfg.x, cfg.y, cfg.z, cfg.rotX, cfg.rotY, 0);
  return {
    root,
    parts: [gun],
    muzzle,
    handles: { rig, gun, cfg },
  };
}

export function animateWeapon(model, kind, t, s) {
  if (!model || !model.handles) return { x: 0.24, y: -0.18, z: -0.95 };
  const h = model.handles;
  const cfg = h.cfg || WEAPON_BASE[kind] || WEAPON_BASE.pulse;

  const recoil = clamp(s && s.recoil ? s.recoil : 0, 0, 1.8);
  const reload = clamp01(s && s.reload);
  const holster = clamp01(s && s.switching);
  const moving = clamp(s && s.moving ? s.moving : 0, 0, 1.5);
  const aimed = clamp01(s && s.aimed);
  const sprint = clamp01(s && s.sprint) * (1.0 - aimed);
  const firing = !!(s && s.firing);

  // Base hip -> ADS interpolation
  let px = cfg.x + (cfg.aimX - cfg.x) * aimed;
  let py = cfg.y + (cfg.aimY - cfg.y) * aimed;
  let pz = cfg.z + (cfg.aimZ - cfg.z) * aimed;
  let rx = cfg.rotX * (1.0 - aimed * 0.8);
  let ry = cfg.rotY * (1.0 - aimed * 0.85);
  let rz = 0.0;

  // Idle breath + walk bob
  const damp = 1.0 - aimed * 0.65;
  px += Math.cos(t * 7.2) * 0.011 * moving * damp + Math.sin(t * 1.9) * 0.0025 * damp;
  py += Math.abs(Math.sin(t * 7.2)) * -0.012 * moving * damp + Math.cos(t * 2.3) * 0.0025 * damp;

  // Sprint tactical cant
  px -= sprint * 0.035;
  py -= sprint * 0.040;
  ry += sprint * 0.34;
  rx -= sprint * 0.14;
  rz -= sprint * 0.16;

  // Recoil kickback + muzzle climb + slight rattle
  const kickBack = (kind === 'scatter' ? 0.095 : 0.052) * recoil;
  const kickUp = (kind === 'scatter' ? 0.16 : 0.075) * recoil;
  pz += kickBack;
  py += kickUp * 0.08;
  rx += kickUp;
  if (firing) rz += Math.sin(t * 68.0) * 0.025;

  // Reload dip & tactical roll
  const relArc = Math.sin(reload * PI);
  py -= relArc * 0.13;
  px -= relArc * 0.03;
  rx -= relArc * 0.36;
  rz += relArc * 0.42;

  // Weapon switch holster drop
  py -= holster * 0.38;
  rx -= holster * 0.55;
  rz -= holster * 0.28;

  node_set_local_position(h.rig, px, py, pz);
  node_set_local_rotation(h.rig, rx, ry, rz);
  return computeMuzzle(cfg, px, py, pz, rx, ry, rz);
}
