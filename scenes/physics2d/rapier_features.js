/* rapier_features.js — Rapier 2D 扩展能力 demo + 自检（docs/15 §3.3）。
 *
 * 需要 -DMAQUE_PHYSICS_BACKEND=rapier 的构建；native 后端打开本场景时打印
 * "physics2d_rapier: SKIP ..." 并继续跑（不报 FAIL）。
 *
 * 场景元素（覆盖 runtime 对 Rapier 扩展接口的映射）：
 *   ① Revolute 关节摆：anchor(Static) ←Joint← bob(Dynamic)，bob 绕 60px 摆臂摆动
 *   ② Revolute 电机：axle(Static) ↔Joint(motor)→ wheel(Dynamic)，轮子原地转
 *   ③ Kinematic 角色控制器：walker + CharacterBody 在平台上来回走（重力/落地）
 *   ④ Area + sensor：落球穿过圆形触发区，physics_area_overlap_* 能报出它
 *   ⑤ 旋转：Rapier 的 body angle 写回实体（物理旋转可视）
 *
 * 自检（第 240 帧）：
 *   · 摆的 x 行程 > 60px；轮子被关节钉住（|Δx|,|Δy| <= 1）
 *   · 轮子累计转角 > 5 rad（电机在转；不依赖具体相位，避免 π 回绕）
 *   · walker 落地帧 > 60，x 前进 > 80px，y ≈ 96（平台顶 80 + 胶囊半高 16）
 *   · 触发区至少一帧报出 faller（按实体 id）
 * 全部通过打印 "physics2d_rapier: PASS ..."；失败打印 FAIL 明细。
 * tests/physics2d_rapier_e2e.sh 只在 MAQUE_PHYSICS_BACKEND=rapier 构建注册。
 *
 * ⚠ physics.Joint 的 body_b 用**实体 id**（本文件固定：bob=1 / wheel=5，见下方 on_start
 *   的自检）。若在它们之前插入实体，id 会平移 —— on_start 会打印明确 FAIL。
 */
'use strict';

const CHECK_FRAME = 240;

let frame = 0;
let supported = false;
let checked = false;
let bobId = -1, wheelId = -1, walkerId = -1, sensorId = -1, fallerId = -1;
let bobMinX = 1e9, bobMaxX = -1e9;
let spinSum = 0.0;
let lastWheelRot = 0.0;
let areaMax = 0;
let fallerSeen = false;
let floorFrames = 0;
let statusId = -1;

function check(ok, msg) {
    if (!ok) log('physics2d_rapier: FAIL ' + msg);
    return ok;
}

function update(dt) {
    frame++;
    if (frame === 1) setup();
    if (!supported) return;

    const wr = physics_get_rotation(wheelId);
    let d = Math.abs(wr - lastWheelRot);
    if (d > Math.PI) d = Math.abs(d - Math.PI * 2.0);      // π 回绕不算真实转动
    spinSum += d;
    lastWheelRot = wr;

    const bx = entity_x(bobId);
    if (bx < bobMinX) bobMinX = bx;
    if (bx > bobMaxX) bobMaxX = bx;

    const n = physics_area_overlap_count(sensorId);
    if (n > areaMax) areaMax = n;
    for (let i = 0; i < n; ++i) {
        if (physics_area_overlap_body(sensorId, i) === fallerId) fallerSeen = true;
    }
    if (physics_character_on_floor(walkerId) === 1) ++floorFrames;

    // 角色控制器每帧给 +x 速度（desired_velocity；y=0 → 自动重力）
    physics_set_character_velocity(walkerId, 40.0, 0.0);

    if (statusId >= 0 && frame % 30 === 0) {
        set_label(statusId, 'spin=' + spinSum.toFixed(1) + ' rad  area=' + areaMax
            + '  floor=' + floorFrames + '  f=' + frame);
    }

    if (frame === CHECK_FRAME && !checked) {
        checked = true;
        run_checks();
    }
}

function setup() {
    bobId = entity_find('bob');
    wheelId = entity_find('wheel');
    walkerId = entity_find('walker');
    sensorId = entity_find('sensor');
    fallerId = entity_find('faller');
    statusId = entity_find('hud_status');

    // 关节 body_b 是场景里的实体 id（顺序固定）；被改动时尽早报错，而不是静默不建关节。
    const ids_ok = bobId === 1 && wheelId === 5;
    if (!ids_ok) {
        log('physics2d_rapier: FAIL entity ids anchor/bob/.../wheel changed (bob=' + bobId
            + ' wheel=' + wheelId + '); update "body_b" in the .scn');
        return;
    }
    // 能力探测：native 后端没有 SENSOR 扩展，physics_set_sensor 返回 -1。
    const probe = physics_set_sensor(sensorId, 1);
    if (probe !== 1) {
        log('physics2d_rapier: SKIP (build with -DMAQUE_PHYSICS_BACKEND=rapier; '
            + 'physics_set_sensor=' + probe + ')');
        return;
    }
    supported = true;
    lastWheelRot = physics_get_rotation(wheelId);
    log('physics2d_rapier: demo start (features available)');
}

function run_checks() {
    let ok = true;

    // ① 摆：绕 (64,200) 摆 60px；x 行程应远超 60px（半个周期从 124 到 12 附近）
    const swing = bobMaxX - bobMinX;
    ok = check(swing > 60.0, 'pendulum x swing=' + swing.toFixed(1)) && ok;

    // ② 电机轮：被关节钉在轴上（位移 <= 1px），累计转角 > 5 rad
    const wx = entity_x(wheelId), wy = entity_y(wheelId);
    ok = check(Math.abs(wx - 236.0) <= 1.0, 'wheel x=' + wx.toFixed(2)) && ok;
    ok = check(Math.abs(wy - 180.0) <= 1.0, 'wheel y=' + wy.toFixed(2)) && ok;
    ok = check(spinSum > 5.0, 'wheel spin=' + spinSum.toFixed(2) + ' rad') && ok;

    // ③ 角色控制器：落地、向前走
    const walkerX = entity_x(walkerId), walkerY = entity_y(walkerId);
    ok = check(floorFrames > 60, 'walker on_floor frames=' + floorFrames) && ok;
    ok = check(walkerX > 120.0, 'walker advanced to x=' + walkerX.toFixed(1)) && ok;
    ok = check(Math.abs(walkerY - 96.0) <= 2.0, 'walker y=' + walkerY.toFixed(2)) && ok;

    // ④ Area：落球穿过触发区
    ok = check(areaMax > 0, 'area overlap max=' + areaMax) && ok;
    ok = check(fallerSeen, 'faller never reported by area overlap') && ok;

    if (ok) {
        log('physics2d_rapier: PASS swing=' + swing.toFixed(1) + 'px spin='
            + spinSum.toFixed(1) + 'rad walker_x=' + walkerX.toFixed(1)
            + ' floor_frames=' + floorFrames + ' area_max=' + areaMax);
    }
}

function on_pointer_down(target, x, y) {
    if (!supported) return;
    // 冲量方向 = 从点击点指向摆锤（演示 physics_apply_impulse）。
    const ix = (entity_x(bobId) - x) * 2.0;
    const iy = (entity_y(bobId) - y) * 2.0;
    if (physics_apply_impulse(bobId, ix, iy) === 1) {
        log('physics2d_rapier: impulse bob (' + ix.toFixed(1) + ',' + iy.toFixed(1) + ')');
    }
}
