/* shapes.js — 3D physics demo + headless self-check (docs/15 §3.4, maque.physics3d).
 *
 * 场景：四种 Rapier3D 形状（Sphere / Cuboid / Capsule / Cylinder）从空中落到静态地面，
 * 旁边一个 3 层方块塔；单位是米/秒/千克，y 向上。
 *
 * 自检（第 300 帧）：
 *   ① body_count = 8（地面 + 4 形状 + 3 方块）
 *   ② 各形状静止高度：球/盒 y≈0.5、胶囊 y≈1.0（half_height 0.6 + radius 0.4）、
 *      圆柱 y≈0.5；方块塔 y≈0.5/1.5/2.5；地面静态体不动
 *   ③ 第 280 → 300 帧位移 < 0.05m（已静止），线速度 < 0.3 m/s
 *   ④ 射线：从 (0,5,0) 向下命中 sphere0（命中点 y≈1.0，单位法线）；向上 5m 未命中
 *   ⑤ 接触对：>0，法线单位长
 * 失败打印 "physics3d_shapes: FAIL <原因>"；通过打印 "physics3d_shapes: PASS ..."。
 * stub 构建（MAQUE_PHYSICS3D_BACKEND=none）打开本场景会打印 SKIP，不做断言。
 * tests/physics3d_shapes_e2e.sh 只在 Rapier3D 构建注册。
 *
 * 交互：点击任意网格 → 对该实体施加向上的冲量（physic3d_apply_impulse）。
 */
'use strict';

const CHECK_FRAME = 300;
const SAMPLE_FRAME = 280;
const GROUND = -0.5;

const SHAPES = [
    { name: 'sphere0', y: 0.5 },
    { name: 'box0', y: 0.5 },
    { name: 'capsule0', y: 1.0 },
    { name: 'cylinder0', y: 0.5 },
];
const STACK = [
    { name: 'stack0', y: 0.5 },
    { name: 'stack1', y: 1.5 },
    { name: 'stack2', y: 2.5 },
];

let frame = 0;
let supported = false;
let checked = false;
let samplePos = {};
let statusId = -1;

function check(ok, msg) {
    if (!ok) log('physics3d_shapes: FAIL ' + msg);
    return ok;
}

function len3(v) {
    return Math.sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

function update(dt) {
    frame++;
    if (frame === 1) {
        statusId = entity_find('hud_status');
        const n = physics3d_body_count();
        if (n < 0) {
            log('physics3d_shapes: SKIP (build with -DMAQUE_PHYSICS3D_BACKEND=rapier)');
            return;
        }
        supported = true;
        log('physics3d_shapes: demo start bodies=' + n);
    }
    if (!supported) return;

    if (statusId >= 0 && frame % 30 === 0) {
        set_label(statusId, 'bodies=' + physics3d_body_count()
            + '  contacts=' + physics3d_contact_count() + '  f=' + frame);
    }
    if (frame === SAMPLE_FRAME) {
        for (const item of SHAPES.concat(STACK)) {
            const id = entity_find(item.name);
            samplePos[item.name] = node_world_position(id);
        }
    }
    if (frame === CHECK_FRAME && !checked) {
        checked = true;
        run_checks();
    }
}

function on_pointer_down(target, x, y) {
    if (!supported) return;
    const id = scene_pick(x, y);
    if (id < 0) return;
    if (physics3d_apply_impulse(id, { x: 0.0, y: 4.0, z: 0.0 }) === 1) {
        log('physics3d_shapes: impulse ' + entity_name(id) + ' (+4 N·s up)');
    }
}

function run_checks() {
    let ok = true;
    const n = physics3d_body_count();
    ok = check(n === 8, 'body_count=' + n + ' (want 8)') && ok;

    // ②③ 形状落定 + 静止
    for (const item of SHAPES.concat(STACK)) {
        const id = entity_find(item.name);
        if (!ok) break;
        ok = check(id >= 0, 'entity_find ' + item.name) && ok;
        const p = node_world_position(id);
        ok = check(Math.abs(p.y - item.y) <= 0.08,
                   item.name + ' y=' + p.y.toFixed(3) + ' want=' + item.y.toFixed(2)) && ok;
        const v = physics3d_get_velocity(id);
        ok = check(len3(v) < 0.3, item.name + ' speed=' + len3(v).toFixed(3)) && ok;
        const p0 = samplePos[item.name];
        const moved = Math.sqrt((p.x - p0.x) * (p.x - p0.x) + (p.y - p0.y) * (p.y - p0.y)
            + (p.z - p0.z) * (p.z - p0.z));
        ok = check(moved < 0.05, item.name + ' moved ' + moved.toFixed(3) + 'm since frame '
                   + SAMPLE_FRAME) && ok;
    }
    // 塔不散：x/z 保持在 -3.6 / 0 附近
    for (const item of STACK) {
        const p = node_world_position(entity_find(item.name));
        ok = check(Math.abs(p.x + 3.6) <= 0.25 && Math.abs(p.z) <= 0.25,
                   item.name + ' drifted to (' + p.x.toFixed(2) + ',' + p.z.toFixed(2) + ')') && ok;
    }
    // 静态地面不动
    const gp = node_world_position(entity_find('ground'));
    ok = check(Math.abs(gp.y - GROUND) <= 0.001, 'static ground moved y=' + gp.y.toFixed(3)) && ok;

    // ④ 射线：向下命中球，向上未命中
    const hit = physics3d_raycast(0.0, 5.0, 0.0, 0.0, -1.0, 0.0, 20.0);
    ok = check(hit === entity_find('sphere0'), 'raycast hit=' + hit + ' want='
               + entity_find('sphere0')) && ok;
    const hp = physics3d_hit_point();
    ok = check(Math.abs(hp.y - 1.0) <= 0.05, 'hit point y=' + hp.y.toFixed(3)) && ok;
    const hn = physics3d_hit_normal();
    ok = check(Math.abs(len3(hn) - 1.0) <= 0.02, 'hit normal len=' + len3(hn).toFixed(3)) && ok;
    const miss = physics3d_raycast(0.0, 5.0, 0.0, 0.0, 1.0, 0.0, 5.0);
    ok = check(miss === -1, 'raycast up should miss, got ' + miss) && ok;

    // ⑤ 接触
    const nc = physics3d_contact_count();
    ok = check(nc > 0, 'contact count=' + nc) && ok;
    let paired = 0;
    for (let i = 0; i < nc; ++i) {
        if (!physics3d_contact_pair(i)) continue;
        ++paired;
        const nn = physics3d_contact_normal(i);
        ok = check(Math.abs(len3(nn) - 1.0) <= 0.05,
                   'contact #' + i + ' normal len=' + len3(nn).toFixed(3)) && ok;
    }
    ok = check(paired > 0, 'no paired contact') && ok;

    if (ok) {
        log('physics3d_shapes: PASS bodies=' + n + ' contacts=' + nc
            + ' paired=' + paired + ' hit=' + hit);
    }
}
