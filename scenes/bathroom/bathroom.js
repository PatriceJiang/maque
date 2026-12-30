/* bathroom.js — loads the single MQM model that builds the whole bathroom
 * (room, fixtures, decor and the mirrored virtual room behind the mirror)
 * and drives a small interior camera controller:
 *
 *   drag (left or right mouse / touch) = look around in place
 *   W / A / S / D or arrow keys         = walk / strafe (inside the room)
 *   Q / E                               = lower / raise the eye height
 *   R                                   = reset to the curated camera pose
 *
 * The built-in OrbitControls is disabled in bathroom.scn on purpose: it orbits
 * around the world origin (the floor), which immediately snaps the view down and
 * lets the camera leave this small room.  Camera state lives in this script and
 * writes scene.Transform3D through node_set_local_position/rotation.
 */
let modelHandle = -1;
let modelRoot = -1;
let cam = -1;

const HOME = { px: 0.28, py: 1.47, pz: 2.86, yaw: 0.08, pitch: -0.105 };
let px = HOME.px;
let py = HOME.py;
let pz = HOME.pz;
let yaw = HOME.yaw;
let pitch = HOME.pitch;
let dragging = false;

const LOOK_SENS = 0.0035;      // radians per pixel of drag
const MOVE_SPEED = 1.6;        // m/s (horizontal)
const LIFT_SPEED = 1.0;        // m/s (Q/E)
const EYE_MIN = 0.8;
const EYE_MAX = 2.35;
const BOUND_X = 1.92;
const BOUND_Z0 = -1.92;
const BOUND_Z1 = 3.02;
const RADIUS = 0.18;           // camera collision radius against furniture

/* 2D footprints (x0, x1, z0, z1) of the large fixtures; the camera cannot walk
 * through them.  The empty walkway stays free. */
const COLLIDERS = [
    { name: "vanity", x0: -0.86, x1: 0.60, z0: -2.20, z1: -1.58 },
    { name: "toilet", x0: 1.05, x1: 1.86, z0: -2.20, z1: -1.28 },
    { name: "shower", x0: -2.20, x1: -0.72, z0: -2.20, z1: -1.04 },
    { name: "stool", x0: 1.24, x1: 1.88, z0: -0.30, z1: 0.44 }
];

function clamp(v, lo, hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

function blocked(x, z) {
    for (let i = 0; i < COLLIDERS.length; ++i) {
        const c = COLLIDERS[i];
        if (x > c.x0 - RADIUS && x < c.x1 + RADIUS &&
            z > c.z0 - RADIUS && z < c.z1 + RADIUS) {
            return true;
        }
    }
    return false;
}

function applyPose() {
    if (cam < 0) return;
    node_set_local_position(cam, px, py, pz);
    node_set_local_rotation(cam, pitch, yaw, 0.0);
}

function resetCamera() {
    px = HOME.px;
    py = HOME.py;
    pz = HOME.pz;
    yaw = HOME.yaw;
    pitch = HOME.pitch;
    dragging = false;
    applyPose();
}

function on_start() {
    modelHandle = model.load("models/bathroom.mqm", "");
    if (modelHandle < 1) {
        log("[bathroom] FAIL model.load: " + model.last_error());
        return;
    }
    modelRoot = model.instantiate(modelHandle, -1, 0.0, 0.0, 0.0);
    if (modelRoot < 0) {
        log("[bathroom] FAIL model.instantiate: " + model.last_error());
        return;
    }
    cam = entity_find("camera");
    if (cam < 0) {
        log("[bathroom] FAIL camera entity not found");
        return;
    }
    resetCamera();
    log("[bathroom] loaded model=" + modelHandle +
        " materials=" + model.material_count(modelHandle) +
        " buckets=" + model.part_count(modelHandle) +
        " root=" + modelRoot +
        " leaves=" + model.instance_part_count(modelRoot) +
        " | camera: drag to look, WASD/arrows walk, Q/E height, R reset");
}

function on_pointer_down(target, x, y) {
    if (target < 0) dragging = true;
}

function on_pointer_move(target, x, y) {
    if (!dragging) return;
    const dx = input_dx();
    const dy = input_dy();
    if (dx === 0 && dy === 0) return;
    yaw -= dx * LOOK_SENS;
    pitch = clamp(pitch + dy * LOOK_SENS, -1.25, 1.25);
    if (yaw > Math.PI) yaw -= Math.PI * 2.0;
    if (yaw < -Math.PI) yaw += Math.PI * 2.0;
    applyPose();
}

function on_pointer_up(target, x, y) {
    dragging = false;
}

function on_key_down(target, key) {
    if (key === 82) resetCamera();     // R
}

function update(dt) {
    if (cam < 0) return;
    let fwd = 0;
    let strafe = 0;
    let lift = 0;
    if (input_key(87) > 0 || input_key(8) > 0) fwd += 1;     // W / Up
    if (input_key(83) > 0 || input_key(9) > 0) fwd -= 1;     // S / Down
    if (input_key(68) > 0 || input_key(7) > 0) strafe += 1;  // D / Right
    if (input_key(65) > 0 || input_key(6) > 0) strafe -= 1;  // A / Left
    if (input_key(69) > 0) lift += 1;                         // E
    if (input_key(81) > 0) lift -= 1;                         // Q

    let moved = false;
    if (fwd !== 0 || strafe !== 0) {
        const len = Math.sqrt(fwd * fwd + strafe * strafe) || 1;
        fwd /= len;
        strafe /= len;
        const sy = Math.sin(yaw);
        const cy = Math.cos(yaw);
        const dx = (-sy * fwd + cy * strafe) * MOVE_SPEED * dt;
        const dz = (-cy * fwd - sy * strafe) * MOVE_SPEED * dt;
        const nx = clamp(px + dx, -BOUND_X, BOUND_X);
        if (!blocked(nx, pz)) { px = nx; moved = true; }
        const nz = clamp(pz + dz, BOUND_Z0, BOUND_Z1);
        if (!blocked(px, nz)) { pz = nz; moved = true; }
    }
    if (lift !== 0) {
        py = clamp(py + lift * LIFT_SPEED * dt, EYE_MIN, EYE_MAX);
        moved = true;
    }
    if (moved) applyPose();
}
