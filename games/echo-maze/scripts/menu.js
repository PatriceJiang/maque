/* 回声盲道 · 首页（menu.scn）。
 * 暗色标题 + 三个关卡条目 + 操作说明/退出；键盘、鼠标与触屏（MAQUE_TOUCH_UI=1）均可。
 * 选择关卡后写 global 'echo.level' 并用 director_load_scene 进入 game.scn。 */
import { META, LEVELS, AUDIO, COLORS, ASSETS } from './gen/config.js';
import {
  label, labelCentered, labelRight, setLabelText, setLabelColorAlpha, setNodeActive, setNodesActive,
  sprite, setSpriteRect, setSpriteOpacity, setSpriteTexture, pointInRect,
} from './lib/ui.js';
import { createHelpOverlay } from './lib/help.js';

const KEY = { ESC: 1, SPACE: 2, ENTER: 3, UP: 8, DOWN: 9, W: 87, S: 83, H: 72, M: 77 };
const COL = COLORS;
const WHITE = [1, 1, 1];
const ITEM_X = 332, ITEM_W = 560;

function layoutFor(touch) {
  if (touch) {
    return {
      touch: true,
      itemY: [480, 426, 372, 318, 264], itemH: 48,
      tagY: 686, tagSize: 13,
      titleY: 654, titleSize: 64,
      enY: 564, enSize: 19,
      taglineY: 534, taglineSize: 12,
      dividerY: 512,
      itemMainSize: 20, itemNumSize: 12, itemSubSize: 12, mainDy: 8, numDy: 14, subDy: 12,
      ringCx: 960, ringCy: 372, ringSizes: [380, 280, 176],
      rightTopY: 686, rightTopSize: 14, rightSubY: 660, rightSubSize: 11,
      pillX: 960, pillY: 624, pillW: 330, pillH: 38, pillLabelY: 631, pillLabelSize: 13,
      hintY: -1, hintSize: 13, footerY: -1, footerSize: 13,
    };
  }
  return {
    touch: false,
    itemY: [374, 310, 246, 182, 118], itemH: 54,
    tagY: 684, tagSize: 15,
    titleY: 612, titleSize: 96,
    enY: 484, enSize: 26,
    taglineY: 442, taglineSize: 15,
    dividerY: 414,
    itemMainSize: 23, itemNumSize: 14, itemSubSize: 13, mainDy: 10, numDy: 17, subDy: 14,
    ringCx: 940, ringCy: 356, ringSizes: [430, 312, 196],
    rightTopY: 588, rightTopSize: 15, rightSubY: 554, rightSubSize: 12,
    pillX: 1030, pillY: 64, pillW: 310, pillH: 42, pillLabelY: 76, pillLabelSize: 14,
    hintY: 76, hintSize: 13, footerY: 52, footerSize: 13,
  };
}

export default function boot() {
  let S = null;
  const itemUi = [];
  let help = null;

  function scenePath(name) {
    const d = scene_dir();
    if (!d) return name;
    return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
  }
  function items() {
    const out = LEVELS.map((lv, i) => ({
      kind: 'level', level: i,
      num: '0' + (i + 1), main: lv.name, sub: lv.taskTitle,
    }));
    out.push({ kind: 'help', num: '0' + (out.length + 1), main: '操作说明', sub: 'HOW TO LISTEN' });
    out.push({ kind: 'quit', num: '0' + (out.length + 1), main: '退出游戏', sub: 'QUIT' });
    return out;
  }
  function refreshHint() {
    if (!S) return;
    setLabelText(S.hints, S.L.touch ? '' : '↑ ↓ 选择    ENTER 确认    M 声音' + (S.soundOn ? '开' : '关') + '    ESC 退出');
  }
  function refreshSelection() {
    for (let i = 0; i < S.items.length; ++i) {
      const u = itemUi[i], on = i === S.sel;
      if (!u) continue;
      setSpriteTexture(u.bg, on ? ASSETS.pillOn : ASSETS.pill);
      setLabelColorAlpha(u.num, on ? COL.gold : COL.dim, on ? 0.95 : 0.6);
      setLabelColorAlpha(u.main, on ? COL.gold : COL.text, on ? 1.0 : 0.74);
      setLabelColorAlpha(u.sub, on ? COL.teal : COL.dim, on ? 1.0 : 0.62);
    }
  }
  function refreshSound() {
    audio_master_volume(S.soundOn ? AUDIO.master : 0.0);
    global_set('echo.mute', S.soundOn ? 0 : 1);
  }
  function toggleMute() {
    S.soundOn = !S.soundOn;
    refreshSound();
    refreshHint();
    log('echo_menu: mute ' + (S.soundOn ? 'off' : 'on'));
  }
  function openHelp() {
    if (S.helpOpen) return;
    S.helpOpen = true;
    setNodesActive(S.menuIds, false);
    help.setActive(true);
    log('echo_menu: help open');
  }
  function closeHelp() {
    if (!S.helpOpen) return;
    S.helpOpen = false;
    help.setActive(false);
    setNodesActive(S.menuIds, true);
    refreshSelection();
    refreshHint();
    log('echo_menu: help close');
  }
  function select(idx) {
    const n = S.items.length;
    S.sel = ((idx % n) + n) % n;
    refreshSelection();
  }
  function itemAt(x, y) {
    for (let i = 0; i < S.items.length; ++i) {
      if (pointInRect(x, y, ITEM_X, S.L.itemY[i], ITEM_W, S.L.itemH)) return i;
    }
    return -1;
  }
  function activate(idx) {
    if (!S || S.leaving) return;
    const it = S.items[idx];
    if (!it) return;
    if (it.kind === 'help') { openHelp(); return; }
    if (it.kind === 'quit') { S.leaving = true; log('echo_menu: quit'); quit(); return; }
    S.leaving = true;
    global_set('echo.level', it.level);
    global_set('echo.lastLevel', it.level);
    log('echo_menu: start level=' + it.level + ' id=' + LEVELS[it.level].id);
    director_load_scene(scenePath('game.scn'));
  }

  function on_key_down(target, k) {
    if (!S || S.leaving) return;
    if (S.helpOpen) {
      if (k === KEY.H || k === KEY.ESC || k === KEY.ENTER || k === KEY.SPACE) closeHelp();
      return;
    }
    if (k === KEY.M) { toggleMute(); return; }
    if (k === KEY.H) { openHelp(); return; }
    if (k === KEY.UP || k === KEY.W) { select(S.sel - 1); return; }
    if (k === KEY.DOWN || k === KEY.S) { select(S.sel + 1); return; }
    if (k === KEY.ENTER || k === KEY.SPACE) { activate(S.sel); return; }
    if (k === KEY.ESC) { S.leaving = true; log('echo_menu: quit'); quit(); }
  }
  function on_pointer_move(target, x, y) {
    if (!S || S.leaving || S.helpOpen) return;
    const hit = itemAt(x, y);
    if (hit >= 0 && hit !== S.sel) select(hit);
  }
  function on_pointer_down(target, x, y) {
    if (!S || S.leaving) return;
    if (S.helpOpen) { closeHelp(); return; }
    const hit = itemAt(x, y);
    if (hit >= 0) { select(hit); activate(hit); }
  }
  function on_start() {
    const muteGlobal = global_has('echo.mute') && global_get('echo.mute') !== 0;
    const touch = env('MAQUE_TOUCH_UI') === '1';
    const L = layoutFor(touch);
    S = {
      time: 0, sel: 0, helpOpen: false, leaving: false, touch, L,
      soundOn: !muteGlobal,
      items: items(), rings: [],
    };
    if (global_has('echo.lastLevel')) {
      const lv = Math.round(global_get('echo.lastLevel'));
      S.sel = Math.max(0, Math.min(LEVELS.length - 1, lv));
    }
    S.menuIds = [];
    const add = (id) => { S.menuIds.push(id); return id; };

    /* 背景 */
    add(sprite(640, 360, 1280, 720, null, COL.bg, 1.0));
    /* 右侧回声环（缓慢呼吸） */
    const ringSpecs = [
      { w: L.ringSizes[0], h: L.ringSizes[0], rgb: COL.teal, op: 0.16, ph: 0.0 },
      { w: L.ringSizes[1], h: L.ringSizes[1], rgb: COL.gold, op: 0.2, ph: 1.5 },
      { w: L.ringSizes[2], h: L.ringSizes[2], rgb: COL.teal, op: 0.24, ph: 3.0 },
    ];
    S.rings = [];
    for (const r of ringSpecs) {
      const id = add(sprite(L.ringCx, L.ringCy, r.w, r.h, ASSETS.ring, r.rgb, r.op));
      S.rings.push({ id, baseW: r.w, baseH: r.h, rgb: r.rgb, op: r.op, ph: r.ph });
    }
    add(sprite(L.ringCx, L.ringCy, 18, 18, ASSETS.ring, COL.gold, 0.75));
    add(sprite(640, 360, 1280, 720, ASSETS.vignette, [0, 0, 0], 0.72));

    /* 分隔线与耳机提示底板 */
    add(sprite(322, L.dividerY, 500, 1.5, null, COL.gold, 0.35));
    add(sprite(L.pillX, L.pillY, L.pillW, L.pillH, ASSETS.pill, WHITE, 0.78));

    /* 条目底图 */
    for (let i = 0; i < S.items.length; ++i) {
      const bg = add(sprite(ITEM_X, L.itemY[i], ITEM_W, L.itemH, ASSETS.pill, WHITE, 1.0));
      itemUi[i] = { bg: bg };
    }

    /* 标题与说明文字 */
    add(label(80, L.tagY, L.tagSize, 'MAQUE  ·  实时音频迷宫', COL.gold, { alpha: 0.95 }));
    add(label(64, L.titleY, L.titleSize, '回声盲道', COL.text, { shadow: 3 }));
    add(label(82, L.enY, L.enSize, 'E C H O   C A N E', COL.gold, { shadow: 2 }));
    add(label(82, L.taglineY, L.taglineSize, '闭眼。敲击。聆听。在彻底的黑暗里，用回声走完迷宫。', COL.dim, {}));

    /* 条目标签（所有文字在精灵之后创建，天然位于其上） */
    for (let i = 0; i < S.items.length; ++i) {
      const it = S.items[i], y = L.itemY[i];
      const num = add(label(84, y + L.numDy, L.itemNumSize, it.num, COL.dim, {}));
      const main = add(label(128, y + L.mainDy, L.itemMainSize, it.main, COL.text, {}));
      const sub = add(labelRight(592, y + L.subDy, L.itemSubSize, it.sub, COL.dim, 190, {}));
      itemUi[i].num = num;
      itemUi[i].main = main;
      itemUi[i].sub = sub;
    }

    /* 右侧小字 */
    add(labelCentered(L.ringCx, L.rightTopY, L.rightTopSize, '没有画面提示 · 只有声音', COL.dim, 420, {}));
    add(labelCentered(L.ringCx, L.rightSubY, L.rightSubSize, '3D AUDIO  ·  REAL-TIME SYNTHESIS  ·  ENVIRONMENT ECHOES', COL.dimmer, 560, {}));
    add(labelCentered(L.pillX, L.pillLabelY, L.pillLabelSize, '建议佩戴耳机 · 声音全部实时合成', COL.text, 300, { alpha: 0.85 }));

    /* 页脚（触屏模式隐藏键盘提示，避免被 Android 底部场景栏挡住） */
    S.hints = add(label(80, 76, 13, '', COL.dim, {}));
    if (!L.touch) add(label(80, L.footerY, L.footerSize, '所有声音由引擎在运行时合成，没有预录音频文件', COL.dimmer, {}));
    if (L.touch) setNodeActive(S.hints, 0);

    help = createHelpOverlay({ COLORS: COLORS, ASSETS: ASSETS });
    refreshSelection();
    refreshHint();
    refreshSound();
    log('echo_menu: ready levels=' + LEVELS.length + (touch ? ' touch=1' : ''));
  }
  function update(dt) {
    if (!S) return;
    S.time += dt;
    const L = S.L;
    for (const r of S.rings) {
      const s = Math.sin(S.time * 0.55 + r.ph);
      const k = 1 + 0.045 * s;
      setSpriteRect(r.id, L.ringCx, L.ringCy, r.baseW * k, r.baseH * k);
      setSpriteOpacity(r.id, Math.max(0.04, r.op * (0.78 + 0.28 * Math.sin(S.time * 0.55 + r.ph + 0.9))));
    }
  }
  function on_destroy() {}
  function on_pointer_up() {}
  return { on_start, update, on_pointer_move, on_pointer_down, on_pointer_up, on_key_down, on_destroy };
}
