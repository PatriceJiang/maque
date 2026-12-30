/* NEON BREACH — main menu (live 3D hero backdrop + 2D UI).
 *
 * Layout is authored for 1280x720. Labels use the shared font (Latin-first) and are
 * placed with screen-style top-left coordinates (helper converts to the engine's y-up).
 * All 2D nodes are created here; menu.scn only carries the 3D arena, camera and lights.
 *
 * Keys: Up/Down or W/S select · Enter/Space confirm · Esc quit (or close the manual).
 * Hooks (env): BREACH_PHOTO=1 + BREACH_CAM=<view> = clean art capture (no UI);
 *              BREACH_MANUAL=1 opens FIELD MANUAL on start; BREACH_MENU_SEL=0..2 preselects.
 */
import { initAudio, play } from './lib/audio.js';

const W = 1280, H = 720;
const KEY = { ESC: 1, SPACE: 2, ENTER: 3, UP: 8, DOWN: 9, W: 87, S: 83, V: 86, T: 84, L: 76 };
const WEATHER_NAMES = ['晴朗', '多云', '阴天', '降雨', '雷暴', '降雪', '大雾'];
const TIME_STOPS = [9.0, 13.0, 15.2, 16.8, 7.2];

/* sRGB UI palette (2D layer is not linearised by the engine). */
const CYAN = [0.30, 0.88, 1.0];
const CYAN_SOFT = [0.58, 0.88, 0.98];
const CYAN_DIM = [0.38, 0.62, 0.74];
const WHITE = [0.95, 0.97, 1.0];
const WARM = [1.0, 0.91, 0.79];
const DIM = [0.58, 0.66, 0.78];
const DIM2 = [0.40, 0.47, 0.58];
const AMBER = [1.0, 0.73, 0.36];
const MAGENTA = [1.0, 0.38, 0.52];
const VIOLET = [0.70, 0.58, 1.0];
const ORANGE = [1.0, 0.52, 0.28];
const GOLD = [1.0, 0.82, 0.42];

const ITEMS = [
  { name: '开始突入', desc: '空降中庭  //  守住五波攻势' },
  { name: '作战手册', desc: '操作员简报  //  操作、敌情与生存须知' },
  { name: '退出游戏', desc: '断开链路  //  返回桌面' },
];

const MENU_BAR_X = 76, MENU_BAR_W = 470, MENU_BAR_H = 54;
const MENU_ITEM_Y0 = 340, MENU_ITEM_STEP = 58;

export default function () {
  const S = {
    t: 0, sel: 0, barY: MENU_ITEM_Y0, overlay: false, started: false, best: 0,
    nodes: {}, baseLabels: [], overlayLabels: [], overlaySprites: [], core: {}, cam: -1,
    photo: false, weatherPreset: 0, timeIdx: 0,
  };
  const ID = S.nodes;

  /* ------------------------------------------------------------- helpers --- */
  function noteColor(id, rgb, a) {
    node_set_number(id, 'scn.Label', 'r', rgb[0]);
    node_set_number(id, 'scn.Label', 'g', rgb[1]);
    node_set_number(id, 'scn.Label', 'b', rgb[2]);
    if (a !== undefined) node_set_number(id, 'scn.Label', 'a', a);
  }
  /* label placed by screen top-left (sx, sy). */
  function label(sx, sy, size, text, rgb, o = {}) {
    const id = entity_spawn();
    node_add_component(id, 'scn.Transform2D');
    node_set_number(id, 'scn.Transform2D', 'x', sx);
    node_set_number(id, 'scn.Transform2D', 'y', H - sy);
    node_add_component(id, 'scn.Label');
    node_set_number(id, 'scn.Label', 'font_size', size);
    node_set_string(id, 'scn.Label', 'text', text);
    noteColor(id, rgb, o.a === undefined ? 1.0 : o.a);
    if (o.bold) node_set_number(id, 'scn.Label', 'bold', 1);
    if (o.w) {
      node_set_number(id, 'scn.Label', 'max_width', o.w);
      node_set_number(id, 'scn.Label', 'align', o.align || 0);
    }
    if (o.outline !== undefined) {
      node_set_number(id, 'scn.Label', 'outline_size', o.outline);
      node_set_number(id, 'scn.Label', 'outline_r', 0.006);
      node_set_number(id, 'scn.Label', 'outline_g', 0.012);
      node_set_number(id, 'scn.Label', 'outline_b', 0.03);
      node_set_number(id, 'scn.Label', 'outline_a', 0.92);
    }
    if (o.shadow) {
      node_set_number(id, 'scn.Label', 'shadow_x', o.shadow[0]);
      node_set_number(id, 'scn.Label', 'shadow_y', o.shadow[1]);
      node_set_number(id, 'scn.Label', 'shadow_r', o.shadow[2][0]);
      node_set_number(id, 'scn.Label', 'shadow_g', o.shadow[2][1]);
      node_set_number(id, 'scn.Label', 'shadow_b', o.shadow[2][2]);
      node_set_number(id, 'scn.Label', 'shadow_a', o.shadow[3]);
    }
    if (o.z !== undefined) node_set_number(id, 'scn.Label', 'z', o.z);
    if (o.overlay) S.overlayLabels.push(id); else S.baseLabels.push(id);
    return id;
  }
  /* sprite placed by screen top-left of its rect. */
  function sprite(sx, sy, w, h, rgb, o = {}) {
    const id = entity_spawn();
    node_add_component(id, 'scn.Transform2D');
    node_set_number(id, 'scn.Transform2D', 'x', sx + w / 2);
    node_set_number(id, 'scn.Transform2D', 'y', H - (sy + h / 2));
    node_add_component(id, 'scn.Sprite');
    node_set_number(id, 'scn.Sprite', 'width', w);
    node_set_number(id, 'scn.Sprite', 'height', h);
    node_set_number(id, 'scn.Sprite', 'r', rgb[0]);
    node_set_number(id, 'scn.Sprite', 'g', rgb[1]);
    node_set_number(id, 'scn.Sprite', 'b', rgb[2]);
    if (o.tex) node_set_string(id, 'scn.Sprite', 'texture', o.tex);
    if (o.a !== undefined) node_set_opacity(id, o.a);
    if (o.z !== undefined) node_set_z_index(id, o.z);
    if (o.overlay) S.overlaySprites.push(id);
    return id;
  }
  function placeSprite(id, sx, sy, w, h) {
    // used to slide the selection bar (rect may be moved by re-centering)
    node_set_number(id, 'scn.Transform2D', 'x', sx + w / 2);
    node_set_number(id, 'scn.Transform2D', 'y', H - (sy + h / 2));
  }
  function scenePath(name) {
    const d = scene_dir();
    if (!d) return name;
    return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
  }
  function fmtBest(n) {
    const v = Math.max(0, Math.floor(n || 0));
    let s = String(v);
    while (s.length < 6) s = '0' + s;
    return s;
  }

  /* ---------------------------------------------------- 3D backdrop rig --- */
  function cacheCore() {
    S.cam = entity_find('cam');
    S.core.heart = entity_find('core_heart');
    S.core.ringA = entity_find('core_ring_a');
    S.core.ringB = entity_find('core_ring_b');
    S.core.light = entity_find('core_light');
  }
  function animateCore(t) {
    const C = S.core;
    if (C.heart >= 0) {
      node_set_local_position(C.heart, 0, 4.55 + Math.sin(t * 0.9) * 0.07, 0);
      node_set_local_rotation(C.heart, 0, 0.35 + t * 0.35, 0);
    }
    if (C.ringA >= 0) node_set_local_rotation(C.ringA, 0.52, 0.35 + t * 0.42, 0.30);
    if (C.ringB >= 0) node_set_local_rotation(C.ringB, -0.38, -0.55 - t * 0.30, -0.42);
    if (C.light >= 0) node_set_number(C.light, 'render.Light', 'intensity', 5.2 + Math.sin(t * 1.9) * 0.55 + Math.sin(t * 3.7) * 0.2);
  }
  const HERO = { pos: [-3.0, 4.35, 16.65], look: [-6.6, 2.70, -2.6], fov: 58.0, exposure: 1.30 };
  function orbitCamera(t) {
    if (S.cam < 0) return;
    const bx = HERO.pos[0], bz = HERO.pos[2];
    const r0 = Math.hypot(bx, bz), az0 = Math.atan2(bz, bx);
    const az = az0 + Math.sin(t * 0.075) * 0.055;
    const r = r0 + Math.sin(t * 0.05 + 0.65) * 0.26;
    const y = HERO.pos[1] + Math.sin(t * 0.11 + 0.3) * 0.18;
    node_set_local_position(S.cam, Math.cos(az) * r, y, Math.sin(az) * r);
    node_look_at(S.cam, HERO.look[0] + Math.sin(t * 0.06 + 0.4) * 0.35, HERO.look[1], HERO.look[2]);
  }

  /* ------------------------------------------------------- base UI build --- */
  function buildBase() {
    const t = S.t;
    /* full-screen art stack (sprites; labels render above all of them) */
    sprite(0, 0, W, H, [1, 1, 1], { tex: 'assets/tex/menu_scrim.png' });
    sprite(0, 70, 1160, 580, [1, 1, 1], { tex: 'assets/tex/menu_aura.png', a: 0.95 });
    sprite(1160, 34, 86, 86, [1, 1, 1], { tex: 'assets/tex/menu_emblem.png', a: 0.95, z: 2 });

    /* decorative rules (sprites above vignette) */
    sprite(90, 272, 470, 1, CYAN, { a: 0.32, z: 2 });
    sprite(90, 270, 58, 3, AMBER, { a: 0.95, z: 2 });
    sprite(78, 97, 3, 15, CYAN, { a: 0.9, z: 2 });
    sprite(1130, 132, 96, 1, CYAN, { a: 0.3, z: 2 });
    sprite(1146, 132, 3, 3, AMBER, { a: 0.95, z: 2 });

    /* kicker + title + subtitle */
    label(92, 96, 15, '苍 穹 尖 塔   / /   0 9  区', CYAN_SOFT, { a: 0.96, outline: 1 });
    // chromatic fringe copies behind the main title
    label(88 - 3, 130 + 3, 86, '霓虹破阵', MAGENTA, { bold: true, a: 0.42, z: 0 });
    label(88 + 2, 130 - 1, 86, '霓虹破阵', CYAN, { bold: true, a: 0.40, z: 0 });
    label(88, 130, 86, '霓虹破阵', WHITE, {
      bold: true, z: 3, outline: 2, shadow: [4, 5, [0.02, 0.50, 0.78], 0.62],
    });
    label(92, 236, 20, '收 容 协 议   //   N E O N   B R E A C H', WARM, { a: 0.96, z: 2, outline: 1 });
    label(92, 310, 13, '//  选择作战协议', CYAN_DIM, { a: 0.95, outline: 1 });

    /* selection bar (slides between rows) */
    ID.bar = sprite(MENU_BAR_X, S.barY, MENU_BAR_W, MENU_BAR_H, [1, 1, 1], { tex: 'assets/tex/menu_select.png', z: 3 });

    /* menu rows */
    ID.items = []; ID.index = [];
    for (let i = 0; i < ITEMS.length; ++i) {
      const sy = MENU_ITEM_Y0 + i * MENU_ITEM_STEP;
      ID.index.push(label(94, sy + 16, 13, '0' + (i + 1), AMBER, { a: 0.85 }));
      ID.items.push(label(130, sy + 8, 31, ITEMS[i].name, DIM, { z: 2, outline: 1 }));
    }
    ID.desc = label(130, 524, 18, ITEMS[0].desc, CYAN_SOFT, { a: 0.95 });

    /* best score + operator block */
    label(92, 574, 13, '最  高  得  分', DIM2, { a: 0.95 });
    ID.best = label(90, 590, 34, fmtBest(S.best), AMBER, { bold: true, z: 2, shadow: [2, 3, [0.35, 0.16, 0.02], 0.6] });
    label(232, 606, 14, '分', DIM2, { a: 0.9 });
    label(330, 576, 15, '操作员 // 破阵-7', WARM, { a: 0.95, outline: 1 });
    label(330, 598, 13, '苍穹尖塔  ·  09 区  ·  2089', DIM2, { a: 0.95, outline: 1 });
    sprite(90, 634, 470, 1, CYAN, { a: 0.18, z: 2 });

    /* right-side live-feed tag under the emblem */
    label(1146, 148, 12, '实  时  画  面', CYAN_SOFT, { a: 0.95, outline: 1 });
    ID.weatherTag = label(1010, 166, 12, '09:00 // 晴朗 [V]', WARM, { w: 236, align: 2, a: 0.98, outline: 1 });

    /* nav + controls hints */
    label(92, 650, 14, '↑/↓ 或 W/S 选择  ·  回车 确认  ·  V 天气  ·  T 时刻  ·  ESC 退出', CYAN_SOFT, { a: 0.98, outline: 1 });
    label(92, 680, 16, 'WASD 移动 · 鼠标瞄准 · 左键开火 · F 聚焦 · 空格 冲刺 · R 换弹 · 1/2 切枪 · V/T/L 天气 · ESC 暂停', [0.94, 0.97, 1.0], { a: 0.98, outline: 1 });

    applySelection(false);
  }

  function applySelection(sound) {
    for (let i = 0; i < ITEMS.length; ++i) {
      const on = i === S.sel;
      noteColor(ID.items[i], on ? WARM : DIM);
      node_set_number(ID.items[i], 'scn.Label', 'bold', on ? 1 : 0);
      noteColor(ID.index[i], on ? AMBER : DIM2, on ? 1.0 : 0.8);
    }
    node_set_string(ID.desc, 'scn.Label', 'text', ITEMS[S.sel].desc);
    S.barTarget = MENU_ITEM_Y0 + S.sel * MENU_ITEM_STEP;
    if (sound) play('menu_move');
  }

  /* ----------------------------------------------------- FIELD MANUAL UI --- */
  function buildOverlay() {
    const O = { overlay: true };
    /* full-screen dim + glass panel */
    ID.ovScrim = sprite(0, 0, W, H, [0.004, 0.008, 0.018], { a: 0.82, z: 5, overlay: true });
    ID.ovPanel = sprite(140, 48, 1000, 600, [1, 1, 1], { tex: 'assets/tex/menu_panel.png', z: 6, overlay: true });
    /* decorative accents above the panel (sprites) */
    sprite(190, 84, 4, 44, CYAN, { a: 0.95, z: 7, overlay: true });
    sprite(190, 170, 900, 1, CYAN, { a: 0.28, z: 7, overlay: true });
    sprite(190, 168, 72, 3, AMBER, { a: 0.95, z: 7, overlay: true });
    sprite(190, 574, 900, 1, CYAN, { a: 0.22, z: 7, overlay: true });
    sprite(190, 572, 44, 2, AMBER, { a: 0.85, z: 7, overlay: true });

    /* header */
    label(208, 78, 44, '作战手册', WHITE, { bold: true, overlay: true, z: 4, outline: 2, shadow: [3, 4, [0.02, 0.5, 0.78], 0.55] });
    label(760, 92, 15, '操作员简报 // 破阵-7', CYAN, { w: 300, align: 2, overlay: true, a: 0.95 });
    label(208, 140, 14, '苍穹尖塔  //  09 区  //  收容协议  //  FM-09', DIM, { overlay: true, a: 0.95 });
    label(760, 140, 13, '权限：破阵-7  //  封锁生效', AMBER, { w: 300, align: 2, overlay: true, a: 0.92 });

    /* left: controls */
    label(190, 196, 19, '操作', CYAN, { bold: true, overlay: true, a: 0.98 });
    label(330, 200, 12, '//  按键方案', CYAN_DIM, { overlay: true, a: 0.92 });
    const rows = [
      ['WASD', '移动  ·  按住 W 自动冲刺'],
      ['鼠标', '自由视角  ·  战斗中锁定指针'],
      ['左键', '开火'],
      ['F', '按住聚焦瞄准'],
      ['空格', '战术冲刺'],
      ['R', '换弹'],
      ['1 / 2', '切换武器  ·  VX-9 脉冲 / BR-12 散射'],
      ['V / T / L', '切换天气 · 时刻 · 触发闪电（F2 面板）'],
      ['ESC', '暂停  ·  释放鼠标'],
    ];
    for (let i = 0; i < rows.length; ++i) {
      const sy = 232 + i * 26;
      label(190, sy, 16, rows[i][0], WARM, { bold: true, overlay: true });
      label(330, sy, 16, rows[i][1], [0.86, 0.90, 0.96], { overlay: true, a: 0.96 });
    }
    label(190, 482, 13, '战斗中自动锁定鼠标 · 切出窗口后点击画面重新锁定。', DIM, { overlay: true, a: 0.94 });
    label(190, 502, 13, '天气随波次推进自动恶化 · 随时按 V/T/L 或 F2 实时调整。', DIM, { overlay: true, a: 0.94 });

    /* right: threat classes */
    label(770, 196, 19, '敌情档案', MAGENTA, { bold: true, overlay: true, a: 0.98 });
    const threats = [
      ['掠袭者', MAGENTA, '蜂群无人机  ·  低矮迅捷  ·  品红核心'],
      ['哨兵', [0.64, 0.88, 1.0], '安保仿生人  ·  橙色目镜  ·  步枪右臂'],
      ['重装巨兽', ORANGE, '重型机甲  ·  胸口反应炉  ·  震荡重锤'],
      ['监管者', GOLD, '监工首领  ·  旋转陀螺环  ·  第 5 波首领'],
    ];
    for (let i = 0; i < threats.length; ++i) {
      const sy = 232 + i * 44;
      label(770, sy, 16, threats[i][0], threats[i][1], { bold: true, overlay: true });
      label(770, sy + 19, 13, threats[i][2], [0.66, 0.72, 0.82], { overlay: true, a: 0.94 });
    }

    /* right: objectives */
    label(770, 420, 19, '作战目标', AMBER, { bold: true, overlay: true, a: 0.98 });
    const obj = [
      '守住中庭，撑过五波入侵。',
      '在金库沦陷前摧毁监管者。',
      '拾取绿色医疗罐与琥珀色弹药箱。',
      '爆头与连击倍率可大幅提高得分。',
      '最高分将自动保存在本地。',
    ];
    for (let i = 0; i < obj.length; ++i) {
      label(770, 452 + i * 22, 14, obj[i], [0.82, 0.87, 0.94], { overlay: true, a: 0.95 });
    }

    /* footer */
    label(190, 588, 14, '回车 / 空格 / ESC   关闭简报', WARM, { bold: true, overlay: true, a: 0.96 });
    label(760, 589, 13, '苍穹尖塔 // 中庭 // 机密', DIM, { w: 330, align: 2, overlay: true, a: 0.9 });
    /* start hidden */
    for (const id of S.overlayLabels) node_set_active(id, 0);
    for (const id of S.overlaySprites) node_set_active(id, 0);
  }

  function openManual() {
    if (S.overlay) return;
    S.overlay = true;
    for (const id of S.baseLabels) node_set_active(id, 0);
    for (const id of S.overlayLabels) node_set_active(id, 1);
    for (const id of S.overlaySprites) node_set_active(id, 1);
    play('menu_confirm');
    log('breach manual open');
  }
  function closeManual() {
    if (!S.overlay) return;
    S.overlay = false;
    for (const id of S.baseLabels) node_set_active(id, 1);
    for (const id of S.overlayLabels) node_set_active(id, 0);
    for (const id of S.overlaySprites) node_set_active(id, 0);
    play('menu_move');
    log('breach manual close');
  }

  /* --------------------------------------------------------------- logic --- */
  function moveSel(dir) {
    S.sel = (S.sel + dir + ITEMS.length) % ITEMS.length;
    applySelection(true);
  }
  function startArena() {
    if (S.started) return;
    S.started = true;
    play('menu_confirm');
    log('breach menu start -> arena.scn');
    director_load_scene(scenePath('arena.scn'));
  }
  function confirm() {
    if (S.started) return;
    if (S.sel === 0) startArena();
    else if (S.sel === 1) openManual();
    else { play('menu_confirm'); log('breach menu quit'); quit(); }
  }

  function on_key_down(target, k) {
    if (S.photo) { if (k === KEY.ESC) quit(); return; }
    if (S.overlay) {
      if (k === KEY.ENTER || k === KEY.SPACE || k === KEY.ESC) closeManual();
      return;
    }
    if (k === KEY.UP || k === KEY.W) moveSel(-1);
    else if (k === KEY.DOWN || k === KEY.S) moveSel(1);
    else if (k === KEY.ENTER || k === KEY.SPACE) confirm();
    else if (k === KEY.V && typeof weather_set_preset === 'function') {
      S.weatherPreset = (S.weatherPreset + 1) % WEATHER_NAMES.length;
      weather_set_preset(S.weatherPreset, 1.5);
      play('menu_move');
      updateWeatherTag();
    } else if (k === KEY.T && typeof weather_set_time === 'function') {
      S.timeIdx = (S.timeIdx + 1) % TIME_STOPS.length;
      weather_set_time(TIME_STOPS[S.timeIdx]);
      play('menu_move');
      updateWeatherTag();
    } else if (k === KEY.L && typeof weather_trigger_lightning === 'function') {
      weather_trigger_lightning();
    }
    else if (k === KEY.ESC) { play('menu_move'); log('breach menu quit'); quit(); }
  }
  function updateWeatherTag() {
    if (!ID.weatherTag || typeof weather_get_time !== 'function') return;
    const h = ((weather_get_time() % 24) + 24) % 24;
    const hh = Math.floor(h), mm = Math.floor((h - hh) * 60);
    const clk = (hh < 10 ? '0' : '') + hh + ':' + (mm < 10 ? '0' : '') + mm;
    node_set_string(ID.weatherTag, 'scn.Label', 'text', clk + ' // ' + WEATHER_NAMES[S.weatherPreset] + ' [V]');
  }

  /* ------------------------------------------------------------ photo mode --- */
  const PHOTO_VIEWS = {
    play: { pos: [0, 1.62, 11.2], look: [0, 1.62, 0], fov: 78.0, exposure: 1.26 },
    hero: HERO,
    core: { pos: [2.6, 2.0, 6.8], look: [0, 3.75, 0], fov: 60.0, exposure: 1.26 },
    sign: { pos: [0, 1.8, 4.2], look: [-0.2, 5.6, -18.5], fov: 62.0, exposure: 1.26 },
    sky: { pos: [0, 2.0, 12.0], look: [4.0, 10.0, -12.0], fov: 76.0, exposure: 1.30 },
    overview: { pos: [0, 9.4, 17.2], look: [0, 2.2, -3.0], fov: 70.0, exposure: 1.26 },
    cover: { pos: [-4.2, 1.55, 9.6], look: [1.8, 1.1, 4.5], fov: 74.0, exposure: 1.26 },
    wall: { pos: [0, 2.2, 7.5], look: [12.0, 3.6, -8.0], fov: 70.0, exposure: 1.26 },
    side: { pos: [9.0, 1.7, 8.6], look: [-3.0, 2.6, -4.0], fov: 74.0, exposure: 1.26 },
  };
  function setupPhoto() {
    S.photo = true;
    const name = env('BREACH_CAM') || 'hero';
    const v = PHOTO_VIEWS[name] || HERO;
    if (S.cam >= 0) {
      node_set_local_position(S.cam, v.pos[0], v.pos[1], v.pos[2]);
      node_look_at(S.cam, v.look[0], v.look[1], v.look[2]);
      node_set_number(S.cam, 'render.Camera3D', 'fov_y', v.fov);
      node_set_number(S.cam, 'render.Camera3D', 'exposure', v.exposure);
    }
    log('breach photo cam=' + name);
    return { on_start, update, on_key_down };
  }

  /* ------------------------------------------------------------- lifecycle --- */
  function on_start() {
    if (typeof input_set_pointer_lock === 'function') input_set_pointer_lock(0);
    cacheCore();
    if (env('BREACH_PHOTO') === '1') return setupPhoto();

    try { initAudio(); } catch (e) { /* audio is optional */ }
    let best = 0;
    try {
      const raw = storage.get('breach.best');
      best = parseInt(raw, 10);
      if (!isFinite(best) || best < 0) best = 0;
    } catch (e) { best = 0; }
    S.best = best;

    buildBase();
    buildOverlay();
    const selEnv = parseInt(env('BREACH_MENU_SEL') || '0', 10);
    if (isFinite(selEnv) && selEnv >= 0 && selEnv < ITEMS.length) S.sel = selEnv;
    applySelection(false);
    S.barY = S.barTarget;
    placeSprite(ID.bar, MENU_BAR_X, S.barY, MENU_BAR_W, MENU_BAR_H);
    if (env('BREACH_MANUAL') === '1') openManual();
    if (typeof weather_set_preset === 'function') {
      const ew = env('BREACH_WEATHER');
      const et = env('BREACH_TIME');
      if (ew !== '') { S.weatherPreset = parseInt(ew, 10) || 0; weather_set_preset(S.weatherPreset, 0.0); }
      if (et !== '') weather_set_time(parseFloat(et));
      updateWeatherTag();
    }
    orbitCamera(0);
    animateCore(0);
    log('breach menu ready best=' + S.best);
  }

  function update(dt) {
    S.t += dt;
    const t = S.t;
    if (S.photo) { animateCore(t); return; }
    animateCore(t);
    if (S.overlay) return;
    orbitCamera(t);
    // selection bar slide
    if (S.barY !== S.barTarget) {
      S.barY += (S.barTarget - S.barY) * Math.min(1, dt * 16);
      if (Math.abs(S.barTarget - S.barY) < 0.15) S.barY = S.barTarget;
      placeSprite(ID.bar, MENU_BAR_X, S.barY, MENU_BAR_W, MENU_BAR_H);
    }
  }

  return { on_start, update, on_key_down };
}
