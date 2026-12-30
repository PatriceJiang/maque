/* 鼠标锁定 / 相对鼠标位移端到端自检（docs/19）：
 *   ① on_start（建窗前）调用 input_set_pointer_lock(1) → 帧 1 生效；
 *   ② 锁定时同帧多次相对移动：on_pointer_move 逐事件读 input_dx/dy，update 读本帧累计；
 *   ③ 锁定期间点击不命中 2D UI 按钮（ui_hit == -1，无误触）；
 *   ④ 空闲帧 delta 自动归零；
 *   ⑤ F4 引擎选项面板打开时暂停锁定、关闭后自动恢复；
 *   ⑥ input_set_pointer_lock(0) 解锁后，按钮恢复正常点击命中。
 * 另有控制面模式（MAQUE_GAME_CTL_MODE=1）：打印每帧锁定态与累计 dx/dy 供控制面断言。 */
let btnId = -1;
let ctlMode = false;
let moveEvents = [];
let lockedClicks = 0;
let unlockedClicks = 0;
let ok = true;
let reported = false;

function near(a, b, eps) {
    if (eps === undefined) eps = 1e-3;
    return Math.abs(a - b) <= eps;
}

function check(cond, msg) {
    if (!cond) {
        log("pointer_lock: FAIL " + msg);
        ok = false;
    }
    return cond;
}

function on_start() {
    btnId = entity_find("FullBtn");
    ctlMode = env("MAQUE_GAME_CTL_MODE") === "1";
    const rc = input_set_pointer_lock(1);
    check(near(rc, 1.0), "on_start set_pointer_lock(1) returned " + rc);
    check(near(input_pointer_locked(), 1.0), "on_start pointer_locked");
}

function on_pointer_move(target, x, y) {
    moveEvents.push({
        frame: director_frame(),
        target: target,
        dx: input_dx(),
        dy: input_dy()
    });
}

function on_click(target, x, y) {
    if (input_pointer_locked() > 0.5) {
        if (target === btnId) lockedClicks += 1;
    } else {
        if (target === btnId) unlockedClicks += 1;
    }
}

function update() {
    const f = director_frame();
    if (ctlMode) {
        log("ctl_state f=" + f + " locked=" + input_pointer_locked() +
            " dx=" + input_dx().toFixed(2) + " dy=" + input_dy().toFixed(2));
        return;
    }
    if (f === 1) {
        check(near(input_pointer_locked(), 1.0), "f1 locked after platform create");
    } else if (f === 2) {
        // MAQUE_SIM_POINTER_AT="2:rel:10:-4;2:rel:15:-6;2:down:160:120:0;2:up:160:120:0"
        check(near(input_pointer_locked(), 1.0), "f2 still locked");
        check(near(input_dx(), 25.0), "f2 accumulated dx=" + input_dx());
        check(near(input_dy(), 10.0), "f2 accumulated dy=" + input_dy());
        check(moveEvents.length === 2, "f2 moveEvents count=" + moveEvents.length);
        if (moveEvents.length === 2) {
            check(moveEvents[0].target === -1 && near(moveEvents[0].dx, 10.0) && near(moveEvents[0].dy, 4.0),
                  "f2 ev0=(" + moveEvents[0].target + "," + moveEvents[0].dx + "," + moveEvents[0].dy + ")");
            check(moveEvents[1].target === -1 && near(moveEvents[1].dx, 15.0) && near(moveEvents[1].dy, 6.0),
                  "f2 ev1=(" + moveEvents[1].target + "," + moveEvents[1].dx + "," + moveEvents[1].dy + ")");
        }
        check(lockedClicks === 0, "f2 button not clicked while locked");
    } else if (f === 3) {
        check(near(input_dx(), 0.0) && near(input_dy(), 0.0),
              "f3 idle delta reset (" + input_dx() + "," + input_dy() + ")");
    } else if (f === 4) {
        // MAQUE_SIM_KEY_AT="4:1004,6:1004" → F4 打开引擎选项面板，暂停锁定
        check(near(input_pointer_locked(), 0.0), "f4 F4 options panel pauses lock");
    } else if (f === 6) {
        // 再次按 F4 关闭选项面板 → 自动恢复锁定
        check(near(input_pointer_locked(), 1.0), "f6 closing F4 restores lock");
        const rc = input_set_pointer_lock(0);
        check(near(rc, 0.0) && near(input_pointer_locked(), 0.0), "f6 explicit unlock");
    } else if (f === 8 && !reported) {
        // MAQUE_SIM_POINTER_AT 8:down/up 在解锁后点击 FullBtn
        reported = true;
        check(unlockedClicks === 1, "f8 button clicked after unlock, got=" + unlockedClicks);
        log(ok ? "pointer_lock: PASS" : "pointer_lock: FAIL");
    }
}
