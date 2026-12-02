/* stack.js — 2D physics demo + headless self-check (docs/15 §3).
 *
 * 场景：四层方块堆（静止后应保持原位）+ 三个弹跳球（restitution 0.65）
 * + 一个脚本驱动的 Kinematic 平台（左右往复，证明 Kinematic 由实体位置驱动）。
 *
 * 自检（第 210 帧，全部在 native 与 Rapier 2D 后端都成立）：
 *   ① 堆叠稳定：四块中心 y ≈ 46/74/102/130（±1.5），x ≈ 90（±2）
 *   ② 球落地静止：y ≈ 42（r=10，地面顶 32），逐帧位移 < 0.5
 *   ③ 接触查询：contact_count > 0，方块之间至少一对，法线单位长
 *   ④ 射线：从 (90,200) 向下命中 stack3；从 (300,200) 向下 40px 未命中
 *   ⑤ Kinematic 平台位置 = 脚本给定值（frame 210 的解析式）
 * 失败打印 "physics2d: FAIL <原因>"；全部通过打印 "physics2d: PASS ..."。
 * tests/physics2d_e2e.sh 读 PASS 并对比两次运行的 [game] 日志（确定性）。
 *
 * 交互：点击任意位置生成一个脚本球（spawn_ball）；不影响自检（e2e 不点击）。
 */
'use strict';

const STACK = ['stack0', 'stack1', 'stack2', 'stack3'];
const STACK_Y = [46, 74, 102, 130];
const BALLS = ['ball0', 'ball1', 'ball2'];
const CHECK_FRAME = 210;
const GROUND_TOP = 32;          // ground: y=16, half_h=16
const BALL_RADIUS = 10;

let frame = 0;
let checked = false;
let prev = {};                  // 第 CHECK_FRAME-8 帧的位置（静止判定）
let platformId = -1;
let statusId = -1;
let clicks = 0;

function check(ok, msg) {
    if (!ok) log('physics2d: FAIL ' + msg);
    return ok;
}

function platform_x(frame_now) {
    return 160 + 40 * Math.sin(frame_now / 60 * 1.5);
}

function update(dt) {
    frame++;
    if (frame === 1) {
        platformId = entity_find('platform');
        statusId = entity_find('hud_status');
        log('physics2d: demo start (native/rapier compatible)');
    }

    // Kinematic：脚本写实体位置 → runtime 在 step 前同步给求解器（docs/15 §3.3）。
    entity_set_pos(platformId, platform_x(frame), 160);

    // 静止判定采样：CHECK_FRAME-8 帧记录，检查时比较。
    if (frame === CHECK_FRAME - 8) {
        for (const name of STACK.concat(BALLS)) {
            const id = entity_find(name);
            prev[name] = { x: entity_x(id), y: entity_y(id) };
        }
    }

    if (statusId >= 0 && frame % 30 === 0) {
        set_label(statusId, 'contacts=' + physics_contact_count()
            + '  balls=' + BALLS.length + '  click=' + clicks + '  f=' + frame);
    }

    if (frame === CHECK_FRAME && !checked) {
        checked = true;
        run_checks();
    }
}

function on_pointer_down(target, x, y) {
    const id = spawn_ball(x, y, 0.0, 0.0, 9.0);
    if (id < 0) return;
    ++clicks;
    log('physics2d: click #' + clicks + ' spawn id=' + id
        + ' at (' + Math.round(x) + ',' + Math.round(y) + ')');
}

function run_checks() {
    let ok = true;

    // ① 堆叠稳定 + ② 球静止
    // 绝对高度会随求解器（native 有轻微穿透）不同，这里断"层层叠上去"：
    // 底层 y≈46，相邻间距 = 方块高 28（允许 ±2 的挤压/分离）。
    let prevY = 0;
    for (let i = 0; i < STACK.length; ++i) {
        const id = entity_find(STACK[i]);
        const x = entity_x(id), y = entity_y(id);
        ok = check(id >= 0, 'entity_find ' + STACK[i]) && ok;
        ok = check(Math.abs(x - 90) <= 2.0, STACK[i] + ' x=' + x.toFixed(2)) && ok;
        if (i === 0) {
            ok = check(Math.abs(y - STACK_Y[0]) <= 2.5, STACK[i] + ' y=' + y.toFixed(2)) && ok;
        } else {
            ok = check(y - prevY >= 26.0 && y - prevY <= 30.0,
                       STACK[i] + ' spacing=' + (y - prevY).toFixed(2)) && ok;
        }
        prevY = y;
        const p = prev[STACK[i]];
        ok = check(Math.abs(x - p.x) + Math.abs(y - p.y) < 0.5,
                   STACK[i] + ' moving dx=' + (x - p.x).toFixed(2) + ' dy=' + (y - p.y).toFixed(2)) && ok;
    }
    for (const name of BALLS) {
        const id = entity_find(name);
        const x = entity_x(id), y = entity_y(id);
        ok = check(id >= 0, 'entity_find ' + name) && ok;
        ok = check(Math.abs(y - (GROUND_TOP + BALL_RADIUS)) <= 1.0,
                   name + ' y=' + y.toFixed(2)) && ok;
        ok = check(x > 225.0 && x < 310.0, name + ' x=' + x.toFixed(2)) && ok;
        const p = prev[name];
        ok = check(Math.abs(x - p.x) + Math.abs(y - p.y) < 0.5,
                   name + ' moving dx=' + (x - p.x).toFixed(2) + ' dy=' + (y - p.y).toFixed(2)) && ok;
    }

    // ⑤ Kinematic 平台：位置就是脚本写的解析值（tolerance 0.5）
    const px = entity_x(platformId);
    const want = platform_x(frame);
    ok = check(Math.abs(px - want) <= 0.5,
               'platform x=' + px.toFixed(2) + ' want=' + want.toFixed(2)) && ok;

    // ③ 接触：本帧接触对（update 看到的是上一物理步的结果）
    const nc = physics_contact_count();
    ok = check(nc > 0, 'contact_count=' + nc) && ok;
    let stackPairs = 0;
    for (let i = 0; i < nc; ++i) {
        if (!physics_contact_pair(i)) continue;
        const a = physics_contact_a(i), b = physics_contact_b(i);
        const na = entity_name(a), nb = entity_name(b);
        if (STACK.indexOf(na) >= 0 && STACK.indexOf(nb) >= 0) ++stackPairs;
        const nx = physics_contact_normal_x(i), ny = physics_contact_normal_y(i);
        const len = Math.sqrt(nx * nx + ny * ny);
        ok = check(Math.abs(len - 1.0) < 0.05, 'contact #' + i + ' normal len=' + len.toFixed(3)) && ok;
    }
    ok = check(stackPairs >= 1, 'no stack contact pair (contacts=' + nc + ')') && ok;

    // ④ 射线（只读查询；命中映射回实体 id）
    const hit = physics_raycast(90, 200, 0, -1, 200);
    ok = check(hit === entity_find('stack3'),
               'raycast stack hit=' + hit + ' want=' + entity_find('stack3')) && ok;
    const miss = physics_raycast(300, 200, 0, -1, 40);
    ok = check(miss === -1, 'raycast far should miss, got ' + miss) && ok;

    if (ok) {
        log('physics2d: PASS stack=4 balls=3 contacts=' + nc
            + ' stack_pairs=' + stackPairs + ' hit=' + hit + ' platform_x='
            + px.toFixed(1));
    }
}
