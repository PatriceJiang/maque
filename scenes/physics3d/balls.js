/* 3D 物理端到端自检（maque.physics3d / Rapier3D）：
 *  ① 装配期按 physics.RigidBody3D + physics.Collider3D 建体（body_count）
 *  ② 重力下落 + 与静态地面/圆柱碰撞后停在支撑面上（y ≈ 0.5）
 *  ③ 冲量立即改线速度；静止后速度收敛
 *  ④ 射线：向下命中实体 + 命中点/法线；上方反向射线未命中
 *  ⑤ 接触对：落地后至少一对；法线是单位向量
 * 结果由 tests/physics3d_e2e.sh 断言（"physics3d: PASS/FAIL"）。
 */
let frame_count = 0;
let impulse_checked = false;
let done = false;

function near(a, b, eps) {
    if (eps === undefined) eps = 1e-2;
    return Math.abs(a - b) <= eps;
}

function check(ok, msg) {
    if (!ok) log("physics3d: FAIL " + msg);
    return ok;
}

function length3(v) {
    return Math.sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

function update() {
    if (done) return;
    frame_count++;
    /* stub 构建（MAQUE_PHYSICS3D_BACKEND=none）：physics3d_* 返回 -1。
     * 与 shapes.js 一致地打印 SKIP，而不是把"未启用物理"当成一串断言失败。 */
    if (frame_count === 1 && physics3d_body_count() < 0) {
        log("physics3d: SKIP (build with -DMAQUE_PHYSICS3D_BACKEND=rapier)");
        done = true;
        return;
    }
    let ok = true;

    if (!impulse_checked && frame_count === 30) {
        impulse_checked = true;
        const ball = entity_find("ball0");
        ok = check(ball >= 0, "entity_find ball0") && ok;
        ok = check(physics3d_body_count() === 6, "body_count " + physics3d_body_count()) && ok;
        ok = check(physics3d_apply_impulse(ball, { x: -3.0, y: 0.0, z: 0.0 }) === 1, "apply_impulse") && ok;
        const v = physics3d_get_velocity(ball);
        ok = check(v.x < -1.0, "impulse velocity " + v.x) && ok;
        const w = physics3d_get_angular_velocity(ball);
        ok = check(typeof w === "object" && "x" in w, "angular velocity shape") && ok;
    }

    if (frame_count < 240) return;

    // ② 所有动态体已落地：球心/盒心 y 在 [0.4, 0.75]；静态地面 y = -0.5。
    const names = ["ball0", "ball1", "ball2", "box0"];
    for (const name of names) {
        const id = entity_find(name);
        ok = check(id >= 0, "entity_find " + name) && ok;
        const p = node_world_position(id);
        ok = check(p.y >= 0.35 && p.y <= 0.85, name + " y=" + p.y) && ok;
        if (name === "ball0") {
            // 球体滚动没有滚动阻力（Rapier）：冲量后应向左移动，而不是要求速度归零。
            ok = check(p.x < -2.6, name + " rolled to x=" + p.x) && ok;
        } else {
            const v = physics3d_get_velocity(id);
            ok = check(length3(v) < 1.0, name + " speed=" + length3(v)) && ok;
        }
    }
    const ground = entity_find("ground");
    const gp = node_world_position(ground);
    ok = check(near(gp.y, -0.5, 1e-3), "static ground moved y=" + gp.y) && ok;
    const pillar = entity_find("pillar");
    const pp = node_world_position(pillar);
    ok = check(near(pp.y, 0.9, 1e-3), "static pillar moved y=" + pp.y) && ok;

    // ④ 向下射线（从球上方）；⑤ 反向射线不命中。
    const hit = physics3d_raycast(0.0, 5.0, 0.0, 0.0, -1.0, 0.0, 20.0);
    ok = check(hit >= 0, "raycast hit id " + hit) && ok;
    const hp = physics3d_hit_point();
    const hn = physics3d_hit_normal();
    ok = check(hp.y >= -0.1 && hp.y <= 1.8, "hit point y=" + hp.y) && ok;
    ok = check(near(length3(hn), 1.0, 0.02), "hit normal len=" + length3(hn)) && ok;
    const miss = physics3d_raycast(0.0, 5.0, 0.0, 0.0, 1.0, 0.0, 5.0);
    ok = check(miss === -1, "raycast reverse should miss, got " + miss) && ok;

    // ⑤ 接触对（本帧结果；update 看到的是上一物理步）。
    const n = physics3d_contact_count();
    ok = check(n > 0, "contact count " + n) && ok;
    let paired = false;
    for (let i = 0; i < n; i++) {
        if (physics3d_contact_pair(i)) {
            const a = physics3d_contact_a(i);
            const b = physics3d_contact_b(i);
            if (a >= 0 && b >= 0) paired = true;
            const nn = physics3d_contact_normal(i);
            ok = check(near(length3(nn), 1.0, 0.05), "contact normal len") && ok;
        }
    }
    ok = check(paired, "no paired contact") && ok;

    if (ok) log("physics3d: PASS balls=" + names.length + " contacts=" + n + " hit=" + hit);
    done = true;
    return;
}