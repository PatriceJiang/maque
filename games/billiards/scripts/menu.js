/* MAQUE 8-BALL · 首页（menu.scn）。
 * 左侧 UI（ESM 动态创建） + 右侧 3D 球桌展示；选择模式后 director_load_scene 进入 game.scn。
 * 键鼠均可：↑↓/WS 选择，Enter/Space/点击确认；H 或菜单第 3 项打开说明；M 静音；Esc 退出。
 */
import { META, COLORS, ASSETS } from './gen/config.js';
import {
  label, labelCentered, labelRight, setLabelText, setLabelColorAlpha, setNodeActive,
  sprite, setSpriteTexture, pointInRect,
} from './lib/ui.js';
import { createHelpOverlay } from './lib/help.js';

const KEY = { ESC: 1, SPACE: 2, ENTER: 3, UP: 8, DOWN: 9, W: 87, S: 83, H: 72, M: 77 };
const C = {
  text: COLORS.ui_text.srgb, dim: COLORS.ui_dim.srgb, gold: COLORS.ui_gold.srgb, teal: COLORS.ui_teal.srgb,
  white: [1, 1, 1],
};
const ITEMS = [
  { id: 'cpu', main: '人机对战', sub: 'VS CPU' },
  { id: '2p', main: '双人对战', sub: '2 PLAYERS' },
  { id: 'help', main: '操作说明', sub: 'HOW TO PLAY' },
  { id: 'quit', main: '退出游戏', sub: 'QUIT' },
];
const ITEM_X = 310, ITEM_W = 460, ITEM_H = 58;
const ITEM_Y = [283, 222, 161, 100];
const CAM0 = { pos: [1.5, 2.0, 4.8], target: [-1.2, 0.2, 0.1] };

export default function boot() {
  let S = null;
  const ids = [];
  const itemUi = [];

  function audioUrl(name) {
    // VFS 根 = 场景目录：audio_play 的路径按场景目录相对解析（不是 cwd）
    return 'assets/audio/' + name + '.wav';
  }
  // 背景音乐 voice 存在 global 里：跨场景（director_load_scene）继续播同一路，避免重叠/重启。
  function bgmStart() {
    if (!S.soundOn || !S.audioOn) return;
    if (global_get('billiards.bgmVoice') > 0) return;
    const v = audio_play(audioUrl('ambience'), 0.26, 1, 'music');
    if (v > 0) global_set('billiards.bgmVoice', v);
  }
  function bgmStop() {
    const v = global_get('billiards.bgmVoice');
    if (v > 0) { audio_stop(v); global_set('billiards.bgmVoice', 0); }
  }
  function toggleMute() {
    S.soundOn = !S.soundOn;
    global_set('billiards.mute', S.soundOn ? 0 : 1);
    if (S.soundOn) bgmStart(); else bgmStop();
    refreshHint();
    log('billiards_menu: mute ' + (S.soundOn ? 'off' : 'on'));
  }

  function refreshHint() {
    setLabelText(S.hints, '↑ ↓ 选择    ENTER 确认    M 声音' + (S.soundOn ? '开' : '关') + '    ESC 退出');
  }
  function refreshSelection() {
    for (let i = 0; i < ITEMS.length; ++i) {
      const u = itemUi[i];
      const on = i === S.sel;
      setSpriteTexture(u.bg, on ? ASSETS.pillOn : ASSETS.pillOff);
      setLabelColorAlpha(u.num, on ? C.gold : C.dim, on ? 0.95 : 0.55);
      setLabelColorAlpha(u.main, on ? C.gold : C.text, on ? 1.0 : 0.72);
      setLabelColorAlpha(u.sub, on ? C.teal : C.dim, on ? 1.0 : 0.65);
    }
  }
  function refreshRecord() {
    const w = global_get('billiards.wins'), l = global_get('billiards.losses');
    if (w + l === 0) setLabelText(S.record, '本次战绩  ·  还没开球，来一局吧');
    else setLabelText(S.record, '本次战绩    胜 ' + w + '  ·  负 ' + l);
  }

  function scenePath(name) {
    const d = scene_dir();
    if (!d) return name;
    return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
  }
  function openHelp() {
    S.helpOpen = true;
    for (const id of ids) setNodeActive(id, 0);
    UIHELP.setActive(true);
    log('billiards_menu: help open');
  }
  function closeHelp() {
    if (!S.helpOpen) return;
    S.helpOpen = false;
    UIHELP.setActive(false);
    for (const id of ids) setNodeActive(id, 1);
    refreshSelection();
    refreshRecord();
    refreshHint();
  }
  let UIHELP = null;

  function activate(idx) {
    if (S.leaving) return;
    if (idx === 2) { openHelp(); return; }
    if (idx === 3) { quit(); return; }
    S.leaving = true;
    global_set_text('billiards.mode', ITEMS[idx].id === '2p' ? '2p' : 'cpu');
    log('billiards_menu: start mode=' + (ITEMS[idx].id === '2p' ? '2p' : 'cpu') + ' dir=' + scene_dir());
    director_load_scene(scenePath('game.scn'));
  }
  function select(idx) {
    const n = ITEMS.length;
    S.sel = ((idx % n) + n) % n;
    refreshSelection();
  }
  function itemAt(x, y) {
    for (let i = 0; i < ITEMS.length; ++i) {
      if (pointInRect(x, y, ITEM_X, ITEM_Y[i], ITEM_W, ITEM_H)) return i;
    }
    return -1;
  }

  function on_start() {
    const soundEnv = env('MAQUE_AUDIO');
    const audioOn = !(soundEnv === 'off' || soundEnv === 'null' || soundEnv === '0');
    const muteEnv = env('MAQUE_BILLIARDS_MUTE') === '1' || env('MAQUE_MUTE') === '1';
    const muteGlobal = global_has('billiards.mute') && global_get('billiards.mute') !== 0;
    S = {
      t: 0.0, sel: 0, helpOpen: false, leaving: false, bgmVoice: 0,
      audioOn: audioOn, soundOn: !(muteEnv || muteGlobal),
    };
    S.camera = entity_find('camera');

    // 背景层：全屏暗角 + 左侧渐变面板（3D 在底层）
    ids.push(sprite(640, 360, 1280, 720, ASSETS.vignette, C.white, 0.85));
    ids.push(sprite(310, 360, 620, 720, ASSETS.menuGradient, C.white, 1.0));

    // 标题
    ids.push(label(76, 668, 18, 'M A Q U E   P R E S E N T S', C.gold, { alpha: 0.9 }));
    ids.push(label(62, 552, 116, '8-BALL', C.white, { shadow: 3, outline: 2, outlineColor: [0.02, 0.035, 0.05] }));
    ids.push(label(78, 392, 28, '3D 台球  ·  八球俱乐部', C.gold, { shadow: 2 }));
    ids.push(label(80, 350, 16, '夜场 · 一盏灯 · 一张球桌 · 一局定胜负', C.dim, {}));
    ids.push(sprite(310, 322, 440, 1.5, null, C.gold, 0.38));

    // 菜单项
    itemUi.length = 0;
    for (let i = 0; i < ITEMS.length; ++i) {
      const y = ITEM_Y[i];
      const bg = sprite(ITEM_X, y, ITEM_W, ITEM_H, ASSETS.pillOff, C.white, 1.0);
      const num = label(104, y + 11, 15, '0' + (i + 1), C.dim, {});
      const main = label(142, y + 14, 27, ITEMS[i].main, C.text, {});
      const sub = labelRight(532, y + 11, 14, ITEMS[i].sub, C.dim, 160, {});
      ids.push(bg, num, main, sub);
      itemUi.push({ bg: bg, num: num, main: main, sub: sub });
    }

    // 页脚：战绩与键位提示
    S.record = label(80, 48, 17, '', C.teal, {});
    S.hints = label(80, 22, 14, '', C.dim, {});
    ids.push(S.record, S.hints);

    UIHELP = createHelpOverlay();
    refreshSelection();
    refreshRecord();
    refreshHint();
    bgmStart();
    updateCamera(0, true);
    log('billiards_menu: ready items=' + ITEMS.length + ' audio=' + (S.audioOn ? 1 : 0));
  }

  function updateCamera(dt, snap) {
    S.t += dt;
    const t = S.t;
    const sway = Math.sin(t * 0.14);
    const px = CAM0.pos[0] + sway * 0.20;
    const py = CAM0.pos[1] + Math.sin(t * 0.19 + 0.7) * 0.04;
    const pz = CAM0.pos[2] + Math.cos(t * 0.11) * 0.10;
    const tx = CAM0.target[0] + sway * 0.05;
    const ty = CAM0.target[1];
    const tz = CAM0.target[2];
    if (snap) {
      S.t = 0.0;
      node_set_local_position(S.camera, CAM0.pos[0], CAM0.pos[1], CAM0.pos[2]);
      node_look_at(S.camera, CAM0.target[0], CAM0.target[1], CAM0.target[2]);
    } else {
      node_set_local_position(S.camera, px, py, pz);
      node_look_at(S.camera, tx, ty, tz);
    }
  }

  function update(dt) {
    if (!S) return;
    updateCamera(dt, false);
  }

  function on_pointer_move(target, x, y) {
    if (!S || S.helpOpen) return;
    const i = itemAt(x, y);
    if (i >= 0 && i !== S.sel) select(i);
  }
  function on_pointer_down(target, x, y) {
    if (!S || S.leaving) return;
    if (S.helpOpen) { closeHelp(); return; }
    const i = itemAt(x, y);
    if (i >= 0) { select(i); activate(i); }
  }
  function on_key_down(target, k) {
    if (!S || S.leaving) return;
    if (S.helpOpen) {
      if (k === KEY.ESC || k === KEY.H || k === KEY.ENTER || k === KEY.SPACE) closeHelp();
      return;
    }
    if (k === KEY.M) { toggleMute(); return; }
    if (k === KEY.UP || k === KEY.W) { select(S.sel - 1); return; }
    if (k === KEY.DOWN || k === KEY.S) { select(S.sel + 1); return; }
    if (k === KEY.ENTER || k === KEY.SPACE) { activate(S.sel); return; }
    if (k === KEY.H) { openHelp(); return; }
    if (k === KEY.ESC) { quit(); return; }
  }
  function on_destroy() {}

  return { on_start, update, on_pointer_move, on_pointer_down, on_key_down, on_destroy };
}
