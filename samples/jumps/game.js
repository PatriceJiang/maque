/* 跳一跳（3D 等距）· 游戏主页面脚本（game.scn）—— 微信小游戏《跳一跳》复刻。
 *
 * 页面拆分：
 *   · home.scn + home.js —— 首页：3D 预览、标题、玩法说明、最高分；点击/空格/回车 → game.scn
 *   · game.scn + game.js —— 游戏主页面（本文件）：纯 3D 玩法世界 + HUD 分数 + 结算面板；
 *     结算后点击/空格重开，任意时刻 Esc → 回首页（director_load_scene）
 *
 * 分工（"引擎即浏览器、游戏即资源"）：
 *   · 引擎负责：窗口/输入（指针/空格/回车）、3D 渲染（PBR 网格/灯光/阴影/正交相机）+
 *     2D/UI 叠加、音频（WAV）、本地存档（storage）、固定步长与确定性。
 *   · 本脚本负责：3D 世界的路径生成、蓄力 → 起跳 → 抛物线前空翻 → 落点判定 →
 *     计分/连击 → 相机平滑跟随 → 特殊盒子（井盖/便利店/音乐盒）→ HUD/特效/状态机。
 *
 * 视觉与 3D 坐标约定（与 tools/make_jumps_scene.py 的构图常量一致）：
 *   · 正交（等距）相机：yaw 45° / pitch atan(1/√2)=35.264°（经典 isometric），
 *     相机位于"当前块↔下一块"中点沿 (1,1,1) 方向的远处，只平移不旋转（orbit_controls=false）。
 *   · 方块顶面在 y=0；方块沿 XZ 网格逐块前进：-Z 在画面里是右上、-X 是左上，
 *     每一跳只选其中一个方向（±），距离 D 在 2.35..3.9 间随机；顶面 1.5×1.5 正方形，高 1.0。
 *   · 角色是圆柱/圆锥/圆环/球拼出的深蓝小棋子（根节点 pivot 在 y=0.70），
 *     面向本地 -Z（下一块方向），起跳时绕本地 X 轴前空翻 360°；落地按落点位置站定。
 *   · 落地判定在顶面正方形上（半边长 0.75×0.92 宽容），距中心 ≤0.14 判"完美"；
 *     角色停在真实落点，下一跳从真实站位起跳。
 *   · 背景 = Camera3D clear_color 的柔和纯色（按进度在浅青/浅黄/浅绿/浅紫间平滑过渡）。
 *   · HUD：左上角块状灰色数字分数、飘字 "+N"，以及游戏结束后的结算面板（2D 叠在 3D 之上）。
 *
 * 确定性：固定 dt、只用引擎 rng()（且只在生成路径时调用）、不读墙钟/异步。
 *   同样的输入序列必然得到同样的分数、落点与 world_trail（tests/jumps_e2e.sh 断言）。
 *
 * 测试/调试环境变量（只改布场/驱动，不跳过任何判定）：
 *   MAQUE_JUMPS_AUTOPLAY=1   自动蓄力到"刚好能落到下一个盒子中心"后松开（照常走落点判定/计分）
 *   MAQUE_JUMPS_MUTE=1       首帧静音（M 键也可切换）
 *   MAQUE_SIM / MAQUE_SIM_CLICK ... 引擎输入模拟器（真实指针/键盘事件路径）
 */

'use strict';

const W = 480.0, H = 800.0;

/* ---- 3D 构图常量（必须与 tools/make_jumps_scene.py 一致） ---- */
const BOX_SIZE = 1.5, BOX_HALF = 0.75, BOX_HEIGHT = 1.0;
const CHAR_PIVOT_Y = 0.70;
const CAM_PITCH = Math.atan(1.0 / Math.sqrt(2.0));   // 35.264°：等距
const CAM_YAW = Math.PI / 4.0;                       // 45°
const CAM_DIST = 22.0;
const ORTHO_H = 9.6;                                 // 正交相机纵向可见高度
const CAM_TARGET_Y = 0.45;                           // 注视点比对中点高 0.45（对中点略偏下）
const CAM_ASPECT = W / H;
const CAM_CP = Math.cos(CAM_PITCH), CAM_SP = Math.sin(CAM_PITCH);
const CAM_CY = Math.cos(CAM_YAW), CAM_SY = Math.sin(CAM_YAW);
const CAM_OFF_X = CAM_CP * CAM_SY * CAM_DIST;
const CAM_OFF_Y = CAM_SP * CAM_DIST;
const CAM_OFF_Z = CAM_CP * CAM_CY * CAM_DIST;
const ORTHO_HH = ORTHO_H * 0.5, ORTHO_HW = ORTHO_H * 0.5 * CAM_ASPECT;

/* ---- 规则与手感（改这里即可整局改手感；单位 = 3D 世界单位） ---- */
const HOLD_MAX = 1.15;                          // 蓄满所需时间（秒）
const DIST_MIN = 0.80;                          // 轻点一下的最小跳距
const DIST_MAX = 4.60;                          // 蓄满的最大跳距
const PERFECT_R = 0.14;                         // 落点距盒子中心 ≤0.14 判"完美"
const LAND_MARGIN = 0.92;                       // 顶面正方形判定宽容系数
const LAND_SETTLE = 0.14;                       // 落地缓冲/相机开始跟随的时间
const RESTART_DELAY = 0.55;                     // 失败后多久允许重开
const FALL_TIME = 0.62;                         // 坠落动画时长

/* ---- 场景/池 ---- */
const PAST_KEEP = 1;
const LOOKAHEAD = 1;                          // 当前块之后只提前显示 1 个桩（贴近原版的干净画面）
const BOX_POOL = PAST_KEEP + 1 + LOOKAHEAD + 1; // 3 个可见槽 + 1 个过渡槽（旧桩缩小与新桩长出可以重叠）
const BOX_APPEAR_TIME = 0.28;                 // 新桩从地面长出的过渡时长（秒）
const BOX_LEAVE_TIME = 0.20;                  // 旧桩缩回地面的过渡时长（秒）
const BOX_MIN_SY = 0.02;                      // 过渡两端的最小高度/占地（贴地薄片，随后长出/缩回地面）
const BOX_MIN_SXZ = 0.55;
const POPUP_COUNT = 4;
const RING_COUNT = 3;
const SPARK_COUNT = 8;
const COLOR_KEYS = ['green', 'orange', 'yellow', 'pink', 'sky', 'cream'];
const COLOR_RGB = {
    green: [0.10, 0.45, 0.22],
    orange: [0.86, 0.32, 0.04],
    yellow: [0.84, 0.68, 0.06],
    pink: [0.80, 0.34, 0.38],
    sky: [0.14, 0.42, 0.82],
    cream: [0.66, 0.66, 0.62],
};
const SPECIAL_RGB = {
    manhole: [0.25, 0.29, 0.35],
    store: [0.03, 0.36, 0.28],
    music: [0.16, 0.09, 0.34],
};
const SPECIAL_BONUS = { manhole: 10, store: 15, music: 30 };
const BG_PALETTES = [
    [0.878, 0.949, 0.953],   // 浅青
    [0.984, 0.949, 0.659],   // 浅黄
    [0.847, 0.937, 0.871],   // 浅绿
    [0.925, 0.902, 0.965],   // 浅紫
];
const SPARK_PALETTE = [
    [1.0, 0.84, 0.38], [0.98, 0.96, 0.88], [1.0, 0.70, 0.30], [0.86, 0.94, 0.76],
];

/* ---- 运行时状态 ---- */
let phase = 'ready';              // ready | charge | jump | landing | falling | over
let time = 0.0;
let score = 0, best = 0, combo = 0, maxCombo = 0, perfects = 0;
let newBest = false;
let currentIdx = 0;
let boxes = [];
let genX = 0.0, genZ = 0.0, genLastSign = 0, lastColor = 0;
let stand = { x: 0.0, z: 0.0 };
let focus = { x: 0.0, z: 0.0 };
let camPos = { x: CAM_OFF_X, y: CAM_TARGET_Y + CAM_OFF_Y, z: CAM_OFF_Z };
let bgColor = [BG_PALETTES[0][0], BG_PALETTES[0][1], BG_PALETTES[0][2]];
let shake = 0.0, shakeX = 0.0, shakeY = 0.0;

let chargeTime = 0.0;
let jump = null;
let landingTimer = 0.0;
let fall = null;
let overTimer = 0.0;
let chargeVoice = 0;

let ptrHeld = false, keyHeld = false, consumeHold = false, muteKeyHeld = false;
let soundOn = true, audio_on = false;
let autoplay = false, leaving = false;

/* 实体 id 与池 */
const E = {};
let boxSlots = [];
let popups = [];
let rings = [];
let sparks = [];

/* ========================================================================== */
/* 启动初始化                                                                   */
/* ========================================================================== */
function findId(name) {
    const id = entity_find(name);
    if (id < 0) log('jumps: missing entity ' + name);
    return id;
}

function requireId(name) {
    const id = findId(name);
    if (id < 0) quit();
    return id;
}

function requireChild(root, name, owner) {
    const id = node_find_child(root, name);
    if (id < 0) {
        log('jumps: missing child ' + name + ' in ' + owner);
        quit();
    }
    return id;
}

function setMaterialColor(id, rgb) {
    node_set_number(id, 'asset.PbrMaterial', 'base_color.r', rgb[0]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.g', rgb[1]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.b', rgb[2]);
}

function on_start() {
    E.camera = requireId('camera');

    /* 3D 方块槽：4 个实例都来自 prefabs/box.prefab.json（name_prefix = box_k_）；
     * 只有 prefab 根名被加重前缀（box_k_root），子节点名保持模板里的名字 → 用 node_find_child 找。 */
    boxSlots = [];
    for (let k = 0; k < BOX_POOL; ++k) {
        const rootName = 'box_' + k + '_root';
        const root = requireId(rootName);
        const child = function (name) { return requireChild(root, name, rootName); };
        const cube = child('cube');
        const bands = [child('band_0'), child('band_1')];
        const dots = [];
        for (let i = 0; i < 8; ++i) dots.push(child('dot_' + i));
        const manhole = [child('manhole_ring'), child('manhole_cap')];
        const store = [];
        for (let i = 0; i < 5; ++i) store.push(child('store_strip_' + i));
        store.push(child('store_sign'));
        const music = [child('music_disc'), child('music_ring'), child('music_label')];
        const decor = bands.concat(dots, manhole, store, music);
        for (let i = 0; i < decor.length; ++i) node_set_active(decor[i], 0);
        node_set_active(root, 0);
        boxSlots.push({ root: root, cube: cube, bands: bands, dots: dots,
                        manhole: manhole, store: store, music: music,
                        kind: '', colorKey: '', style: '', boxIndex: -1,
                        mode: 0, transT: 0.0 });   // mode: 0 空闲 / 1 出现中 / 2 稳定 / 3 消失中
    }

    E.charRoot = requireId('char_root');

    /* 3D 特效池 */
    rings = [];
    for (let i = 0; i < RING_COUNT; ++i) {
        const id = requireId('fx_ring_' + i);
        node_set_active(id, 0);
        rings.push({ id: id, active: false, t: 0.0, delay: 0.0, dur: 0.5,
                     x: 0.0, z: 0.0, s0: 0.6, s1: 1.5, a0: 0.8 });
    }
    sparks = [];
    for (let i = 0; i < SPARK_COUNT; ++i) {
        const id = requireId('fx_spark_' + i);
        node_set_active(id, 0);
        sparks.push({ id: id, active: false, x: 0.0, y: 0.0, z: 0.0, vx: 0.0, vy: 0.0, vz: 0.0,
                      t: 0.0, dur: 0.5, gravity: 3.6, s0: 1.0 });
    }
    popups = [];
    for (let i = 0; i < POPUP_COUNT; ++i) {
        const id = requireId('popup_' + i);
        node_set_active(id, 0);
        popups.push({ id: id, active: false, t: 0.0, dur: 0.86, x: 0.0, z: 0.0, baseY: 2.05, rise: 0.55 });
    }

    /* 2D 结算面板 + HUD 分数/飘字（2D 层绘制在 3D 之后；zIndex 只在 2D 层内排序） */
    E.overOverlay = requireId('over_overlay');
    E.overPanel = requireId('over_panel');
    E.overTitle = requireId('over_title');
    E.overScoreCap = requireId('over_score_cap');
    E.overScore = requireId('over_score');
    E.overStats = requireId('over_stats');
    E.overBest = requireId('over_best');
    E.overNew = requireId('over_new');
    E.overPrompt = requireId('over_prompt');
    E.overHomeHint = requireId('over_home_hint');
    E.scoreDigits = [];
    for (let i = 0; i < 6; ++i) {
        const id = requireId('score_d' + i);
        node_set_active(id, 0);
        node_set_position(id, 45.0 + i * 40.0, 748.0);
        E.scoreDigits.push({ id: id, tex: '', shown: false });
    }

    node_set_z_index(E.overOverlay, 300);
    node_set_z_index(E.overPanel, 310);

    /* 环境与存档 */
    audio_on = audio_enabled() !== 0 &&
        env('MAQUE_AUDIO') !== '' && env('MAQUE_AUDIO') !== 'off' && env('MAQUE_AUDIO') !== 'null';
    autoplay = env('MAQUE_JUMPS_AUTOPLAY') === '1';
    leaving = false;
    soundOn = env('MAQUE_JUMPS_MUTE') !== '1';

    let storedBest = 0;
    const raw = storage.get('jump_best');
    if (raw !== '') {
        const v = parseInt(raw, 10);
        if (isFinite(v) && v > 0) storedBest = v;
    }
    best = storedBest;

    log('jumps: ready 480x800 best=' + best + ' autoplay=' + (autoplay ? 1 : 0) +
        ' audio=' + (audio_on ? 1 : 0));
    if (!audio_on) log('jumps: audio off (use MAQUE_AUDIO=sdl/auto, or samples/jumps/run.sh)');
    startGame();
}

function on_destroy() {
    stopChargeVoice();
}

/* 相对当前场景目录拼出同目录资源（home.scn）的路径；由 director_load_scene 帧边界切换 */
function joinSceneDir(name) {
    let base = String(scene_dir() || '.').replace(/\\/g, '/');
    while (base.length > 1 && base.charAt(base.length - 1) === '/') base = base.substring(0, base.length - 1);
    if (base === '' || base === '.') return name;
    if (base === '/') return '/' + name;
    return base + '/' + name;
}

function goHome() {
    if (leaving) return;
    leaving = true;
    stopChargeVoice();
    log('jumps: home frame=' + director_frame());
    director_load_scene(joinSceneDir('home.scn'));
}

/* ========================================================================== */
/* 输入                                                                         */
/* ========================================================================== */
function on_pointer_down(target, x, y) {
    if (leaving) return;
    ptrHeld = true;
    if (phase === 'over') {
        if (overTimer >= RESTART_DELAY) startGame();
        return;
    }
    if (phase === 'ready') beginCharge();
}

function on_pointer_up(target, x, y) {
    if (leaving) return;
    ptrHeld = false;
    if (!keyHeld) consumeHold = false;
    if (phase === 'charge' && !keyHeld) releaseCharge();
}

function isActionKey(key) { return key === 2 || key === 3; }   // 空格 / 回车（引擎规范键码）

function on_key_down(target, key) {
    if (leaving) return;
    if (key === 1) { goHome(); return; }                      // Esc：返回首页
    if (key === 77) {                                         // M：静音开关（大写 ASCII）
        if (muteKeyHeld) return;
        muteKeyHeld = true;
        toggleSound();
        return;
    }
    if (!isActionKey(key) || keyHeld) return;
    keyHeld = true;
    if (phase === 'over') {
        if (overTimer >= RESTART_DELAY) startGame();
        return;
    }
    if (phase === 'ready') beginCharge();
}

function on_key_up(target, key) {
    if (key === 77) { muteKeyHeld = false; return; }
    if (!isActionKey(key)) return;
    keyHeld = false;
    if (!ptrHeld) consumeHold = false;
    if (phase === 'charge' && !ptrHeld) releaseCharge();
}

/* ========================================================================== */
/* 路径生成（只用引擎 rng，保证确定性）                                          */
/* ========================================================================== */
function specialForIndex(idx) {
    if (idx <= 0) return 'normal';
    const m = idx % 12;
    if (m === 4) return 'manhole';
    if (m === 8) return 'store';
    if (m === 0) return 'music';
    return 'normal';
}

function normalStyleForIndex(idx) {
    const m = idx % 4;
    if (m === 1) return 'band';
    if (m === 2) return 'dots';
    return 'plain';
}

function generateNext() {
    const idx = boxes.length;
    let sign;
    if (genLastSign === 0) sign = 1;
    else sign = (rng() < 0.68) ? -genLastSign : genLastSign;

    const diff = Math.min(score, 20.0) / 20.0;
    const dmin = 2.35 + 0.25 * diff;
    const dmax = 3.25 + 0.65 * diff;
    const D = Math.round((dmin + (dmax - dmin) * rng()) * 100.0) / 100.0;

    /* 等距网格路径：相机在 +X/+Z 角俯视，-Z = 画面右上，-X = 画面左上 */
    if (sign > 0) genZ -= D; else genX -= D;

    const sp = specialForIndex(idx);
    let colorKey = '';
    let bonus = 0;
    let style = 'special';
    if (sp !== 'normal') {
        bonus = SPECIAL_BONUS[sp];
        colorKey = sp;
        lastColor = -1;
    } else {
        let c = 0;
        let guard = 0;
        do {
            c = Math.floor(rng() * COLOR_KEYS.length);
            guard += 1;
        } while (c === lastColor && guard < 8);
        colorKey = COLOR_KEYS[c];
        lastColor = c;
        style = normalStyleForIndex(idx);
    }
    boxes.push({
        x: genX, z: genZ, index: idx, kind: sp, special: sp, bonus: bonus,
        colorKey: colorKey, style: style, genDist: D, dirSign: sign,
    });
    genLastSign = sign;
    return boxes[boxes.length - 1];
}

function ensureBoxes() {
    while (boxes.length <= currentIdx + LOOKAHEAD + 1) generateNext();
}

function resetPath() {
    boxes = [];
    genX = 0.0; genZ = 0.0; genLastSign = 0; lastColor = 0;
    boxes.push({ x: 0.0, z: 0.0, index: 0, kind: 'normal', special: 'normal',
                 bonus: 0, colorKey: 'sky', style: 'plain', genDist: 0.0, dirSign: 0 });
    ensureBoxes();
}

function distXZ(ax, az, bx, bz) {
    const dx = ax - bx, dz = az - bz;
    return Math.sqrt(dx * dx + dz * dz);
}
function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
function smooth01(t) { const c = clamp(t, 0.0, 1.0); return c * c * (3.0 - 2.0 * c); }

/* ========================================================================== */
/* 音频                                                                         */
/* ========================================================================== */
function playSfx(name, vol, pitch) {
    if (!soundOn || !audio_on) return 0;
    const v = audio_play('audio/' + name + '.wav', vol === undefined ? 0.7 : vol, 0, 'sfx');
    if (v > 0 && pitch > 0) audio_set_pitch(v, pitch);
    return v;
}

function startChargeVoice() {
    stopChargeVoice();
    if (!soundOn || !audio_on) return;
    chargeVoice = audio_play('audio/charge_loop.wav', 0.26, 1, 'sfx');
    if (chargeVoice > 0) audio_set_pitch(chargeVoice, 0.85);
}

function stopChargeVoice() {
    if (chargeVoice > 0) {
        audio_stop(chargeVoice);
        chargeVoice = 0;
    }
}

function toggleSound() {
    soundOn = !soundOn;
    if (!soundOn) stopChargeVoice();
    log('jumps: sound ' + (soundOn ? 'on' : 'off'));
}

/* ========================================================================== */
/* 正交相机与 3D→2D 投影                                                         */
/* ========================================================================== */
function pairTarget(idx) {
    const a = boxes[idx], b = boxes[idx + 1];
    if (!a || !b) return { x: focus.x, z: focus.z };
    return { x: (a.x + b.x) * 0.5, z: (a.z + b.z) * 0.5 };
}

function updateCamera(dt, instant) {
    const t = pairTarget(currentIdx);
    if (instant) {
        focus.x = t.x; focus.z = t.z;
        shake = 0.0; shakeX = 0.0; shakeY = 0.0;
    } else {
        const k = 1.0 - Math.exp(-9.0 * dt);
        focus.x += (t.x - focus.x) * k;
        focus.z += (t.z - focus.z) * k;
        shake = Math.max(0.0, shake - dt * 24.0);
        shakeX = Math.sin(time * 96.0) * shake * 0.020;
        shakeY = Math.sin(time * 123.0 + 0.6) * shake * 0.016;
    }
    /* 相机沿画面右/上轴轻晃（正交；不改变朝向） */
    camPos.x = focus.x + CAM_OFF_X + CAM_CY * shakeX - CAM_SY * CAM_SP * shakeY;
    camPos.y = CAM_TARGET_Y + CAM_OFF_Y + CAM_CP * shakeY;
    camPos.z = focus.z + CAM_OFF_Z - CAM_SY * shakeX - CAM_CY * CAM_SP * shakeY;
    node_set_local_position(E.camera, camPos.x, camPos.y, camPos.z);
    node_set_local_rotation(E.camera, -CAM_PITCH, CAM_YAW, 0.0);
}

/* 世界坐标 → 屏幕设计像素（与引擎 Camera3D 正交投影同公式；用于 2D 飘字定位） */
function projectPoint(x, y, z) {
    const dx = x - camPos.x, dy = y - camPos.y, dz = z - camPos.z;
    const xc = dx * CAM_CY - dz * CAM_SY;
    const yc = -dx * CAM_SY * CAM_SP + dy * CAM_CP - dz * CAM_CY * CAM_SP;
    return {
        x: (xc / ORTHO_HW * 0.5 + 0.5) * W,
        y: (0.5 - yc / ORTHO_HH * 0.5) * H,
        ok: true,
    };
}

/* ========================================================================== */
/* 局面与流程                                                                   */
/* ========================================================================== */
function applyBackgroundNow() {
    node_set_number(E.camera, 'render.Camera3D', 'clear_color.r', bgColor[0]);
    node_set_number(E.camera, 'render.Camera3D', 'clear_color.g', bgColor[1]);
    node_set_number(E.camera, 'render.Camera3D', 'clear_color.b', bgColor[2]);
}

function resetEffects() {
    for (let i = 0; i < popups.length; ++i) {
        popups[i].active = false;
        node_set_active(popups[i].id, 0);
    }
    for (let i = 0; i < rings.length; ++i) {
        rings[i].active = false;
        node_set_active(rings[i].id, 0);
    }
    for (let i = 0; i < sparks.length; ++i) {
        sparks[i].active = false;
        node_set_active(sparks[i].id, 0);
    }
}

function setScoreDisplay(n) {
    const s = String(Math.max(0, Math.floor(n)));
    for (let i = 0; i < E.scoreDigits.length; ++i) {
        const d = E.scoreDigits[i];
        if (i >= s.length) {
            if (d.shown) {
                node_set_active(d.id, 0);
                d.shown = false;
            }
            continue;
        }
        const tex = '/art/digit_' + s.charAt(i) + '.png';
        if (!d.shown) {
            node_set_active(d.id, 1);
            d.shown = true;
        }
        if (d.tex !== tex) {
            node_set_string(d.id, 'scn.Sprite', 'texture', tex);
            d.tex = tex;
        }
    }
}

function hideScoreDisplay() {
    for (let i = 0; i < E.scoreDigits.length; ++i) {
        E.scoreDigits[i].shown = false;
        node_set_active(E.scoreDigits[i].id, 0);
    }
}

function resetRun() {
    stopChargeVoice();
    score = 0; combo = 0; maxCombo = 0; perfects = 0; newBest = false;
    chargeTime = 0.0; landingTimer = 0.0;
    jump = null; fall = null; overTimer = 0.0;
    currentIdx = 0;
    resetPath();
    stand.x = boxes[0].x; stand.z = boxes[0].z;
    updateCamera(0.0, true);
    resetEffects();
    syncBoxSlots(0.0, true);
    bgColor[0] = BG_PALETTES[0][0];
    bgColor[1] = BG_PALETTES[0][1];
    bgColor[2] = BG_PALETTES[0][2];
    applyBackgroundNow();

    setScoreDisplay(0);
}

function setActive(ids, on) {
    for (let i = 0; i < ids.length; ++i) node_set_active(ids[i], on ? 1 : 0);
}

const OVER_IDS = () => [E.overOverlay, E.overPanel, E.overTitle, E.overScoreCap,
                        E.overScore, E.overStats, E.overBest, E.overNew, E.overPrompt,
                        E.overHomeHint];

function showOverUI(on) {
    setActive(OVER_IDS(), on);
    if (on) hideScoreDisplay();
}

function startGame() {
    stopChargeVoice();
    resetRun();
    phase = 'ready';
    showOverUI(false);
    /* 触发开始/重开的那次按下或按键不进入蓄力（避免一松手就变成一次极短的失败跳） */
    consumeHold = ptrHeld || keyHeld;
    node_set_active(E.overNew, 0);
    updateCamera(0.0, true);
    updateVisuals();
    updateHud(0.0);
    log('jumps: start frame=' + director_frame() + ' best=' + best);
    playSfx('start', 0.55);
}

function enterGameOver() {
    stopChargeVoice();
    phase = 'over';
    overTimer = 0.0;
    jump = null;
    showOverUI(true);
    ui_set_text(E.overScore, String(score));
    ui_set_text(E.overStats, '完美 ' + perfects + ' 次 · 最高连击 ×' + maxCombo);
    ui_set_text(E.overBest, '最高分 ' + best);
    node_set_active(E.overNew, (newBest && score > 0) ? 1 : 0);
    updateVisuals();
    log('jumps: over score=' + score + ' best=' + best + ' new_best=' + (newBest ? 1 : 0) +
        ' perfects=' + perfects + ' max_combo=' + maxCombo + ' frame=' + director_frame());
}

/* ========================================================================== */
/* 蓄力 / 起跳 / 落地                                                            */
/* ========================================================================== */
function chargeProgress() { return clamp(chargeTime / HOLD_MAX, 0.0, 1.0); }
function jumpDistForTime(t) {
    return DIST_MIN + (DIST_MAX - DIST_MIN) * clamp(t / HOLD_MAX, 0.0, 1.0);
}
function timeForDist(d) {
    return clamp((d - DIST_MIN) / (DIST_MAX - DIST_MIN), 0.0, 1.0) * HOLD_MAX;
}
function jumpArc(dist) { return 0.95 + dist * 0.18; }

function beginCharge() {
    if (phase !== 'ready') return;
    phase = 'charge';
    chargeTime = 0.0;
    consumeHold = false;
    startChargeVoice();
}

function releaseCharge() {
    if (phase !== 'charge') return;
    stopChargeVoice();
    const target = boxes[currentIdx + 1];
    const need = Math.max(0.001, distXZ(stand.x, stand.z, target.x, target.z));
    const dirX = (target.x - stand.x) / need;
    const dirZ = (target.z - stand.z) / need;
    const dist = jumpDistForTime(chargeTime);
    const dur = clamp(0.38 + dist * 0.05, 0.42, 0.58);
    jump = {
        fromX: stand.x, fromZ: stand.z, dirX: dirX, dirZ: dirZ,
        dist: dist, need: need, duration: dur, time: 0.0,
        yaw: Math.atan2(-dirX, -dirZ),
        targetIndex: currentIdx + 1,
    };
    phase = 'jump';
    log('jumps: jump target=' + (currentIdx + 1) + ' charge_ms=' + Math.floor(chargeTime * 1000.0) +
        ' dist=' + dist.toFixed(2) + ' need=' + need.toFixed(2) + ' frame=' + director_frame());
    playSfx('jump', 0.5, 1.0);
}

function finishJump() {
    const j = jump;
    if (!j) return;
    const target = boxes[j.targetIndex];
    const landX = j.fromX + j.dirX * j.dist;
    const landZ = j.fromZ + j.dirZ * j.dist;
    const lx = landX - target.x, lz = landZ - target.z;
    const offset = j.dist - j.need;                 // >0 = 跳过头，<0 = 没跳到
    const limit = BOX_HALF * LAND_MARGIN;
    const onNext = Math.abs(lx) <= limit && Math.abs(lz) <= limit;
    const centerDist = Math.sqrt(lx * lx + lz * lz);
    const perfect = onNext && centerDist <= PERFECT_R;
    jump = null;

    if (onNext) {
        let gain = 1;
        let result = 'land';
        if (perfect) {
            combo += 1;
            perfects += 1;
            if (combo > maxCombo) maxCombo = combo;
            result = 'perfect';
            if (target.special !== 'normal') gain = target.bonus;
            else gain = 2 * combo;
        } else {
            combo = 0;
        }
        score += gain;
        if (score > best) {
            best = score;
            newBest = true;
            storage.set('jump_best', String(best));
        }
        setScoreDisplay(score);

        stand.x = landX; stand.z = landZ;
        currentIdx = target.index;
        ensureBoxes();
        landingTimer = LAND_SETTLE;
        phase = 'landing';
        updateCamera(0.0, false);

        spawnPopup(landX, landZ, '+' + gain, 0.86);

        /* 落点反馈：原版风格只保留克制的浅色光环/少量星火（普通落点不弹特效） */
        shake = perfect ? (target.special !== 'normal' ? 3.4 : 2.0) : 0.8;
        if (target.special !== 'normal') {
            spawnRing(landX, landZ, [1.0, 0.80, 0.42], 0.62, 1.62, 0.58, 0.0, 0.82);
            spawnRing(landX, landZ, [1.0, 0.95, 0.86], 0.42, 1.25, 0.48, 0.08, 0.55);
            spawnSparks(landX, landZ, 7, true);
            playSfx('bonus', 0.65, 1.0);
            if (target.special === 'music') playSfx('music', 0.62, 1.0);
        } else if (perfect) {
            spawnRing(landX, landZ, [1.0, 0.94, 0.82], 0.56, 1.38, 0.46, 0.0, 0.55);
            spawnSparks(landX, landZ, 4, false);
            playSfx('perfect', 0.6, 1.0);
        }
        if (!(perfect && target.special !== 'normal')) playSfx('land', 0.5, 0.95);

        log('jumps: land idx=' + target.index + ' result=' + result +
            ' offset=' + offset.toFixed(2) + ' gain=' + gain + ' score=' + score +
            ' combo=' + combo + ' special=' + target.special + ' best=' + best +
            ' frame=' + director_frame());
    } else {
        combo = 0;
        phase = 'falling';
        fall = {
            x: landX, z: landZ, y: 0.0, vy: 0.35, rot: 0.0, t: 0.0,
            yaw: j.yaw, rotSign: (j.dirX >= 0.0 ? -1.0 : 1.0),
        };
        shake = 1.8;
        playSfx('fail', 0.65, 1.0);
        log('jumps: miss idx=' + target.index + ' offset=' + offset.toFixed(2) +
            ' dist=' + j.dist.toFixed(2) + ' need=' + j.need.toFixed(2) +
            ' frame=' + director_frame());
    }
}

function updateCharge(dt) {
    chargeTime = Math.min(HOLD_MAX, chargeTime + dt);
    const p = chargeProgress();
    if (chargeVoice > 0) audio_set_pitch(chargeVoice, 0.85 + 1.05 * p);
    if (autoplay) {
        const target = boxes[currentIdx + 1];
        const need = distXZ(stand.x, stand.z, target.x, target.z);
        if (chargeTime >= timeForDist(need)) releaseCharge();
    }
}

function updateJump(dt) {
    if (!jump) return;
    jump.time += dt;
    if (jump.time >= jump.duration) {
        jump.time = jump.duration;
        finishJump();
    }
}

function updateLanding(dt) {
    landingTimer -= dt;
    if (landingTimer <= 0.0) {
        landingTimer = 0.0;
        phase = 'ready';
    }
}

function updateFalling(dt) {
    if (!fall) return;
    fall.t += dt;
    fall.vy -= 7.0 * dt;
    fall.y += fall.vy * dt;
    fall.rot += 5.2 * dt;
    if (fall.t >= FALL_TIME) {
        fall = null;
        enterGameOver();
    }
}

/* ========================================================================== */
/* 3D 特效池 + 2D 飘字                                                           */
/* ========================================================================== */
function updatePopupPosition(p, k) {
    const rise = p.rise * (1.0 - (1.0 - k) * (1.0 - k));
    const pr = projectPoint(p.x, p.baseY + rise, p.z);
    node_set_position(p.id, pr.x, H - pr.y);
}

function spawnPopup(x, z, text, dur) {
    let slot = null;
    for (let i = 0; i < popups.length; ++i) {
        if (!popups[i].active) { slot = popups[i]; break; }
    }
    if (!slot) {
        slot = popups[0];
        for (let i = 1; i < popups.length; ++i) {
            if (popups[i].t / popups[i].dur > slot.t / slot.dur) slot = popups[i];
        }
    }
    slot.active = true;
    slot.t = 0.0;
    slot.dur = dur || 0.86;
    slot.x = x; slot.z = z;
    node_set_number(slot.id, 'scn.Label', 'r', 0.33);
    node_set_number(slot.id, 'scn.Label', 'g', 0.38);
    node_set_number(slot.id, 'scn.Label', 'b', 0.40);
    node_set_number(slot.id, 'scn.Label', 'a', 1.0);
    ui_set_text(slot.id, text);
    node_set_opacity(slot.id, 1.0);
    node_set_active(slot.id, 1);
    updatePopupPosition(slot, 0.0);
}

function spawnRing(x, z, rgb, s0, s1, dur, delay, a0) {
    let slot = null;
    for (let i = 0; i < rings.length; ++i) {
        if (!rings[i].active) { slot = rings[i]; break; }
    }
    if (!slot) {
        slot = rings[0];
        for (let i = 1; i < rings.length; ++i) {
            if (rings[i].t / rings[i].dur > slot.t / slot.dur) slot = rings[i];
        }
    }
    slot.active = true;
    slot.t = 0.0;
    slot.delay = delay || 0.0;
    slot.dur = dur;
    slot.x = x; slot.z = z;
    slot.s0 = s0; slot.s1 = s1; slot.a0 = a0;
    setMaterialColor(slot.id, rgb);
    node_set_number(slot.id, 'asset.PbrMaterial', 'opacity', a0);
    node_set_local_position(slot.id, x, 0.035, z);
    node_set_local_scale(slot.id, s0, s0, s0);
    node_set_active(slot.id, slot.delay > 0.0 ? 0 : 1);
}

function spawnSparks(x, z, count, colorful) {
    let made = 0;
    for (let i = 0; i < sparks.length && made < count; ++i) {
        const s = sparks[i];
        if (s.active) continue;
        const n = count;
        const ang = (made / Math.max(1, n)) * Math.PI * 2.0 + 0.35;
        const hspeed = (colorful ? 0.95 : 0.55) + (made % 3) * (colorful ? 0.20 : 0.10);
        const vy = (colorful ? 1.45 : 1.05) + (made % 2) * (colorful ? 0.45 : 0.25);
        s.active = true;
        s.x = x + Math.cos(ang) * 0.10;
        s.z = z + Math.sin(ang) * 0.10;
        s.y = 0.14;
        s.vx = Math.cos(ang) * hspeed;
        s.vz = Math.sin(ang) * hspeed;
        s.vy = vy;
        s.t = 0.0;
        s.dur = colorful ? 0.50 + (made % 2) * 0.08 : 0.42;
        s.gravity = colorful ? 3.6 : 3.0;
        s.s0 = colorful ? ((made % 3 === 0) ? 0.95 : 0.66) : 0.55;
        const col = colorful ? SPARK_PALETTE[made % SPARK_PALETTE.length] : [0.96, 0.94, 0.88];
        setMaterialColor(s.id, col);
        node_set_number(s.id, 'asset.PbrMaterial', 'opacity', 1.0);
        node_set_local_position(s.id, s.x, s.y, s.z);
        node_set_local_scale(s.id, s.s0, s.s0, s.s0);
        node_set_active(s.id, 1);
        made += 1;
    }
}

function updateEffects(dt) {
    for (let i = 0; i < popups.length; ++i) {
        const p = popups[i];
        if (!p.active) continue;
        p.t += dt;
        if (p.t >= p.dur) {
            p.active = false;
            node_set_active(p.id, 0);
            continue;
        }
        const k = p.t / p.dur;
        updatePopupPosition(p, k);
        node_set_opacity(p.id, clamp(1.0 - Math.pow(k, 2.4), 0.0, 1.0));
    }
    for (let i = 0; i < rings.length; ++i) {
        const r = rings[i];
        if (!r.active) continue;
        if (r.delay > 0.0) {
            r.delay -= dt;
            if (r.delay > 0.0) continue;
            r.delay = 0.0;
            node_set_active(r.id, 1);
        }
        r.t += dt;
        const k = r.t / r.dur;
        if (k >= 1.0) {
            r.active = false;
            node_set_active(r.id, 0);
            continue;
        }
        const e = 1.0 - Math.pow(1.0 - k, 3.0);
        const sc = r.s0 + (r.s1 - r.s0) * e;
        node_set_local_scale(r.id, sc, sc, sc);
        node_set_number(r.id, 'asset.PbrMaterial', 'opacity',
                        clamp(r.a0 * Math.pow(1.0 - k, 1.35), 0.0, 1.0));
    }
    for (let i = 0; i < sparks.length; ++i) {
        const s = sparks[i];
        if (!s.active) continue;
        s.t += dt;
        if (s.t >= s.dur) {
            s.active = false;
            node_set_active(s.id, 0);
            continue;
        }
        s.x += s.vx * dt;
        s.y += s.vy * dt;
        s.z += s.vz * dt;
        s.vy -= s.gravity * dt;
        const k = s.t / s.dur;
        const sc = s.s0 * (1.0 - 0.45 * k);
        node_set_local_position(s.id, s.x, s.y, s.z);
        node_set_local_scale(s.id, sc, sc, sc);
        node_set_number(s.id, 'asset.PbrMaterial', 'opacity',
                        clamp(Math.pow(1.0 - k, 1.2), 0.0, 1.0));
    }
}

/* ========================================================================== */
/* 每帧视觉同步（方块槽 + 角色）                                                 */
/* ========================================================================== */
function setBoxLook(slot, box) {
    if (slot.kind === box.kind && slot.colorKey === box.colorKey && slot.style === box.style) return;
    const isSpecial = box.kind !== 'normal';
    const rgb = isSpecial ? SPECIAL_RGB[box.kind] : COLOR_RGB[box.colorKey];
    let metallic = 0.0, roughness = 0.42;
    if (box.kind === 'manhole') { metallic = 0.55; roughness = 0.36; }
    else if (box.kind === 'store') { metallic = 0.0; roughness = 0.46; }
    else if (box.kind === 'music') { metallic = 0.15; roughness = 0.32; }
    setMaterialColor(slot.cube, rgb);
    node_set_number(slot.cube, 'asset.PbrMaterial', 'metallic', metallic);
    node_set_number(slot.cube, 'asset.PbrMaterial', 'roughness', roughness);
    const showBand = box.style === 'band' ? 1 : 0;
    const showDots = box.style === 'dots' ? 1 : 0;
    const showManhole = box.kind === 'manhole' ? 1 : 0;
    const showStore = box.kind === 'store' ? 1 : 0;
    const showMusic = box.kind === 'music' ? 1 : 0;
    for (let i = 0; i < slot.bands.length; ++i) node_set_active(slot.bands[i], showBand);
    for (let i = 0; i < slot.dots.length; ++i) node_set_active(slot.dots[i], showDots);
    for (let i = 0; i < slot.manhole.length; ++i) node_set_active(slot.manhole[i], showManhole);
    for (let i = 0; i < slot.store.length; ++i) node_set_active(slot.store[i], showStore);
    for (let i = 0; i < slot.music.length; ++i) node_set_active(slot.music[i], showMusic);
    slot.kind = box.kind;
    slot.colorKey = box.colorKey;
    slot.style = box.style;
}

function assignBoxSlot(slot, idx, instant) {
    slot.boxIndex = idx;
    slot.mode = instant ? 2 : 1;
    slot.transT = 0.0;
    const b = boxes[idx];
    setBoxLook(slot, b);
    node_set_active(slot.root, 1);
    node_set_local_position(slot.root, b.x, instant ? 0.0 : -1.0 + BOX_MIN_SY, b.z);
    node_set_local_scale(slot.root, instant ? 1.0 : BOX_MIN_SXZ, instant ? 1.0 : BOX_MIN_SY,
                         instant ? 1.0 : BOX_MIN_SXZ);
}

/* 方块槽用**粘性归属**：一个槽一直代表同一个 boxIndex，直到它离开可见范围并完成退场；
 * 这样"新桩长出 / 旧桩缩回地面"可以同时发生在不同槽上，不会把正在看的方块换槽或瞬移。 */
function syncBoxSlots(dt, instant) {
    dt = dt || 0.0;
    const startIdx = Math.max(0, currentIdx - PAST_KEEP);
    const endIdx = Math.min(boxes.length - 1,
        (phase === 'over' && !instant) ? currentIdx + 1 : currentIdx + LOOKAHEAD);

    /* 重置（开局/重开）立即清空；正常推进时，离开可见范围的槽进入退场过渡 */
    for (let k = 0; k < boxSlots.length; ++k) {
        const slot = boxSlots[k];
        if (slot.mode === 0) continue;
        const keep = slot.boxIndex >= startIdx && slot.boxIndex <= endIdx;
        if (!keep) {
            if (instant) {
                slot.mode = 0;
                slot.boxIndex = -1;
                slot.transT = 0.0;
                node_set_active(slot.root, 0);
            } else if (slot.mode !== 3) {
                slot.mode = 3;
                slot.transT = 0.0;
            }
        }
    }

    /* 给新进入可见范围的桩分配空闲槽（过渡重叠时使用额外的第 4 个槽） */
    for (let idx = startIdx; idx <= endIdx; ++idx) {
        let found = false;
        for (let k = 0; k < boxSlots.length; ++k) {
            const s = boxSlots[k];
            if (s.mode !== 0 && s.boxIndex === idx) { found = true; break; }
        }
        if (found) continue;
        let free = null;
        for (let k = 0; k < boxSlots.length; ++k) {
            if (boxSlots[k].mode === 0) { free = boxSlots[k]; break; }
        }
        if (!free) {
            /* 极端情况兜底：复用已完成度最高的退场槽（正常节奏下不会走到这里） */
            for (let k = 0; k < boxSlots.length; ++k) {
                const s = boxSlots[k];
                if (s.mode === 3 && (!free || s.transT > free.transT)) free = s;
            }
            if (free) {
                node_set_active(free.root, 0);
                free.mode = 0;
                free.boxIndex = -1;
            }
        }
        if (free) assignBoxSlot(free, idx, instant);
    }

    for (let k = 0; k < boxSlots.length; ++k) {
        const slot = boxSlots[k];
        if (slot.mode === 0) continue;
        if (slot.mode === 1) {
            slot.transT += dt;
            if (slot.transT >= BOX_APPEAR_TIME) {
                slot.mode = 2;
                slot.transT = 0.0;
            }
        } else if (slot.mode === 3) {
            slot.transT += dt;
            if (slot.transT >= BOX_LEAVE_TIME) {
                slot.mode = 0;
                slot.boxIndex = -1;
                slot.transT = 0.0;
                node_set_active(slot.root, 0);
                continue;
            }
        }

        /* 底部始终贴着地面 y=-1，缩放时长高/长胖；两端都做缓入缓出，避免突然弹出/消失 */
        let e = 1.0;
        if (slot.mode === 1) e = smooth01(slot.transT / BOX_APPEAR_TIME);
        else if (slot.mode === 3) e = 1.0 - smooth01(slot.transT / BOX_LEAVE_TIME);
        const syBase = BOX_MIN_SY + (1.0 - BOX_MIN_SY) * e;
        const sxzBase = BOX_MIN_SXZ + (1.0 - BOX_MIN_SXZ) * e;
        const b = boxes[slot.boxIndex];
        setBoxLook(slot, b);

        let sy = syBase, sxz = sxzBase;
        if (slot.boxIndex === currentIdx && landingTimer > 0.0) {
            const kk = clamp(landingTimer / LAND_SETTLE, 0.0, 1.0);
            sy *= 1.0 + 0.06 * kk * Math.cos(kk * Math.PI * 2.0);
            sxz *= 1.0 - 0.03 * kk * Math.cos(kk * Math.PI * 2.0);
        }
        node_set_local_position(slot.root, b.x, -1.0 + syBase, b.z);
        node_set_local_scale(slot.root, sxz, sy, sxz);
    }
}

function facingYawToTarget() {
    const target = boxes[currentIdx + 1];
    if (!target) return 0.0;
    const dx = target.x - stand.x, dz = target.z - stand.z;
    const d = Math.sqrt(dx * dx + dz * dz);
    if (d < 1e-5) return 0.0;
    return Math.atan2(-dx / d, -dz / d);
}

function updateVisuals() {
    let charVisible = 0;
    let footX = stand.x, footY = 0.0, footZ = stand.z;
    let sx = 1.0, sy = 1.0, sz = 1.0;
    let rx = 0.0, ry = facingYawToTarget(), rz = 0.0;

    if (phase === 'ready' || phase === 'charge' || phase === 'landing') {
        charVisible = 1;
        if (phase === 'charge') {
            const p = chargeProgress();
            sy = 1.0 - 0.26 * p + 0.012 * p * Math.sin(time * 34.0);
            sx = sz = 1.0 + 0.11 * p;
            footX += Math.sin(time * 44.0) * 0.016 * p;
        } else if (phase === 'landing') {
            const k = clamp(landingTimer / LAND_SETTLE, 0.0, 1.0);
            sy = 1.0 + 0.12 * k * Math.cos(k * Math.PI * 2.0);
            sx = sz = 1.0 - 0.05 * k * Math.cos(k * Math.PI * 2.0);
        } else {
            sy = 1.0 + 0.008 * Math.sin(time * 2.1);
        }
    } else if (phase === 'jump' && jump) {
        charVisible = 1;
        const t = clamp(jump.time / jump.duration, 0.0, 1.0);
        footX = jump.fromX + jump.dirX * jump.dist * t;
        footZ = jump.fromZ + jump.dirZ * jump.dist * t;
        footY = jumpArc(jump.dist) * 4.0 * t * (1.0 - t);
        rx = -Math.PI * 2.0 * t;
        ry = jump.yaw;
    } else if (phase === 'falling' && fall) {
        charVisible = 1;
        footX = fall.x; footY = fall.y; footZ = fall.z;
        rx = fall.rot * fall.rotSign;
        ry = fall.yaw;
    }

    if (charVisible) {
        node_set_local_position(E.charRoot, footX, footY + CHAR_PIVOT_Y * sy, footZ);
        node_set_local_rotation(E.charRoot, rx, ry, rz);
        node_set_local_scale(E.charRoot, sx, sy, sz);
    }
    node_set_active(E.charRoot, charVisible);
}

/* ========================================================================== */
/* HUD 与背景过渡                                                               */
/* ========================================================================== */
function updateHud(dt) {
    /* 背景随进度在柔和纯色之间平滑过渡（每 8 块换一档，循环） */
    const ti = Math.floor(currentIdx / 8) % BG_PALETTES.length;
    const tp = BG_PALETTES[ti];
    const kb = dt > 0.0 ? (1.0 - Math.exp(-2.6 * dt)) : 1.0;
    bgColor[0] += (tp[0] - bgColor[0]) * kb;
    bgColor[1] += (tp[1] - bgColor[1]) * kb;
    bgColor[2] += (tp[2] - bgColor[2]) * kb;
    applyBackgroundNow();

    if (phase === 'over') {
        const blink = 0.42 + 0.58 * (0.5 + 0.5 * Math.sin(time * 4.2));
        node_set_opacity(E.overPrompt, blink);
    }
}

/* ========================================================================== */
/* 主循环                                                                       */
/* ========================================================================== */
function update(dt) {
    if (leaving) return;
    time += dt;

    if (phase === 'over') {
        overTimer += dt;
        updateCamera(dt, false);
        updateEffects(dt);
        updateVisuals();
        syncBoxSlots(dt);
        updateHud(dt);
        return;
    }

    /* 落地缓冲结束/自动测试：若按住则自动进入蓄力 */
    if (phase === 'ready') {
        if (autoplay) {
            beginCharge();
        } else if ((ptrHeld || keyHeld) && !consumeHold) {
            beginCharge();
        }
    }

    if (phase === 'charge') updateCharge(dt);
    else if (phase === 'jump') updateJump(dt);
    else if (phase === 'landing') {
        updateLanding(dt);
        if (phase === 'ready') {
            if (autoplay) beginCharge();
            else if ((ptrHeld || keyHeld) && !consumeHold) beginCharge();
        }
    } else if (phase === 'falling') updateFalling(dt);

    updateCamera(dt, false);
    updateEffects(dt);
    updateVisuals();
    syncBoxSlots(dt);
    updateHud(dt);
}
