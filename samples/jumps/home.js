/* 跳一跳（3D 等距）· 首页脚本（home.scn）—— 微信小游戏《跳一跳》复刻。
 *
 * 页面拆分：
 *   · home.scn + home.js（本文件）—— 首页：3D 预览（两个盒子 + 小棋子）、标题、玩法说明、最高分。
 *     点击 / 空格 / 回车 → director_load_scene(game.scn)，进入游戏主页面。
 *   · game.scn + game.js —— 游戏主页面（3D 玩法 + 分数 HUD + 结算）；结算后可重开，Esc 返回本页。
 *
 * 本页不跑玩法逻辑、不消耗 rng：只用 prefabs/box.prefab.json 的两个实例做静态 3D 预览，
 * 用 storage 的 jump_best 展示最高分；背景是 Camera3D clear_color 的浅青纯色。
 * 像素级布局/相机参数与 game.js、tools/make_jumps_scene.py 保持一致。
 */

'use strict';

const W = 480.0, H = 800.0;
const BOX_PIVOT_Y = 0.70;
const HOME_BOX_DIST = 2.6;

const COLOR_RGB = {
    sky: [0.14, 0.42, 0.82],
    pink: [0.80, 0.34, 0.38],
};

let time = 0.0;
let leaving = false;
let pointerPress = false;
let keyPress = 0;

const E = {};

function requireId(name) {
    const id = entity_find(name);
    if (id < 0) {
        log('jumps_home: missing entity ' + name);
        quit();
    }
    return id;
}

function requireChild(root, name, owner) {
    const id = node_find_child(root, name);
    if (id < 0) {
        log('jumps_home: missing child ' + name + ' in ' + owner);
        quit();
    }
    return id;
}

function setMaterialColor(id, rgb) {
    node_set_number(id, 'asset.PbrMaterial', 'base_color.r', rgb[0]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.g', rgb[1]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.b', rgb[2]);
}

/* 配置一个 prefab 方块实例：根（box_k_root）+ 子节点（cube / band_* / dot_* / 特殊装饰） */
function prepareHomeBox(k, colorKey, style, x, z) {
    const rootName = 'box_' + k + '_root';
    const root = requireId(rootName);
    const child = function (name) { return requireChild(root, name, rootName); };
    const cube = child('cube');
    setMaterialColor(cube, COLOR_RGB[colorKey]);
    node_set_number(cube, 'asset.PbrMaterial', 'metallic', 0.0);
    node_set_number(cube, 'asset.PbrMaterial', 'roughness', 0.42);

    const bands = [child('band_0'), child('band_1')];
    const dots = [];
    for (let i = 0; i < 8; ++i) dots.push(child('dot_' + i));
    const manhole = [child('manhole_ring'), child('manhole_cap')];
    const store = [];
    for (let i = 0; i < 5; ++i) store.push(child('store_strip_' + i));
    store.push(child('store_sign'));
    const music = [child('music_disc'), child('music_ring'), child('music_label')];
    const decors = bands.concat(dots, manhole, store, music);
    for (let i = 0; i < decors.length; ++i) node_set_active(decors[i], 0);
    if (style === 'band') {
        for (let i = 0; i < bands.length; ++i) node_set_active(bands[i], 1);
    } else if (style === 'dots') {
        for (let i = 0; i < dots.length; ++i) node_set_active(dots[i], 1);
    }
    node_set_local_position(root, x, 0.0, z);
    node_set_local_scale(root, 1.0, 1.0, 1.0);
    node_set_active(root, 1);
}

function on_start() {
    E.charRoot = requireId('char_root');

    /* 首页的 3D 预览：box_0 普通蓝块、box_1 粉色夹层块；棋子站在 box_0 上 */
    prepareHomeBox(0, 'sky', 'plain', 0.0, 0.0);
    prepareHomeBox(1, 'pink', 'band', 0.0, -HOME_BOX_DIST);

    /* 2D 首页界面 */
    E.menuOverlay = requireId('menu_overlay');
    E.titleLogo = requireId('title_logo');
    E.menuSub = requireId('menu_sub');
    E.menuBest = requireId('menu_best');
    E.menuRule1 = requireId('menu_rule1');
    E.menuRule2 = requireId('menu_rule2');
    E.menuPrompt = requireId('menu_prompt');
    E.menuMute = requireId('menu_mute');
    node_set_z_index(E.menuOverlay, 200);
    node_set_z_index(E.titleLogo, 210);

    let best = 0;
    const raw = storage.get('jump_best');
    if (raw !== '') {
        const v = parseInt(raw, 10);
        if (isFinite(v) && v > 0) best = v;
    }
    ui_set_text(E.menuBest, '最高分 ' + best);

    leaving = false;
    pointerPress = false;
    keyPress = 0;
    time = 0.0;
    updateVisuals(0.0);
    updateHud(0.0);
    log('jumps_home: ready 480x800 best=' + best);
}

function on_destroy() {
    leaving = true;
}

/* 相对当前场景目录拼出同目录资源（game.scn）的路径；director_load_scene 帧边界切换 */
function joinSceneDir(name) {
    let base = String(scene_dir() || '.').replace(/\\/g, '/');
    while (base.length > 1 && base.charAt(base.length - 1) === '/') base = base.substring(0, base.length - 1);
    if (base === '' || base === '.') return name;
    if (base === '/') return '/' + name;
    return base + '/' + name;
}

function startGame() {
    if (leaving) return;
    leaving = true;
    log('jumps_home: start -> game.scn frame=' + director_frame());
    director_load_scene(joinSceneDir('game.scn'));
}

function on_pointer_down(target, x, y) {
    if (leaving) return;
    pointerPress = true;
}

function on_pointer_up(target, x, y) {
    if (leaving || !pointerPress) return;
    pointerPress = false;
    startGame();
}

function on_key_down(target, key) {
    if (leaving) return;
    if (key === 2 || key === 3) keyPress = key;               // 空格 / 回车
}

function on_key_up(target, key) {
    if (leaving || keyPress === 0 || key !== keyPress) return;
    keyPress = 0;
    startGame();
}

function updateVisuals(dt) {
    /* 小棋子轻微呼吸；站在 box_0 顶面 */
    const sy = 1.0 + 0.012 * Math.sin(time * 2.4);
    node_set_local_position(E.charRoot, 0.0, BOX_PIVOT_Y * sy, 0.0);
    node_set_local_rotation(E.charRoot, 0.0, 0.0, 0.0);
    node_set_local_scale(E.charRoot, 1.0, sy, 1.0);
}

function updateHud(dt) {
    const blink = 0.42 + 0.58 * (0.5 + 0.5 * Math.sin(time * 4.2));
    node_set_opacity(E.menuPrompt, blink);
    node_set_position(E.titleLogo, 240.0, 563.0 + Math.sin(time * 1.6) * 5.0);
}

function update(dt) {
    if (leaving) return;
    time += dt;
    updateVisuals(dt);
    updateHud(dt);
}
