/* NEON BREACH HUD / menu overlay.
 *
 * 全部 2D 元素在 build() 里一次创建，update() 里只改文本/透明度/位置/宽度，
 * 避免战斗热路径频繁产生新节点。游戏状态 S 由 game.js 维护（只读）。
 *
 * 引擎层级要点（实测）：
 *   - scn.Label 走 layer 1，永远画在 scn.Sprite(layer 0) 之上 → 模态遮罩盖不住 HUD 文字，
 *     所以打开模态时显式隐藏 HUD 文字，模态文字用极高的 label.z。
 *   - scn.Sprite 的 (x,y) 是中心；alpha 用 node_set_opacity（不是 Sprite.a 字段）。
 */
import {
  label, rect, image, makeBar, updateBar, setText, setLabelColor, setLabelAlpha,
  setVisible, setRect, setRectColor, setOpacity, VIEW_W, VIEW_H,
} from './ui.js';
import { clamp, sat, projectToScreen } from './mathx.js';

const W = VIEW_W;
const H = VIEW_H;

export const C = {
  white: [0.94, 0.97, 1.0],
  dim: [0.52, 0.65, 0.76],
  faint: [0.34, 0.44, 0.54],
  cyan: [0.28, 0.9, 1.0],
  cyanDim: [0.46, 0.74, 0.84],
  amber: [1.0, 0.72, 0.3],
  red: [1.0, 0.26, 0.31],
  green: [0.36, 1.0, 0.62],
  magenta: [1.0, 0.25, 0.52],
  ink: [0.016, 0.025, 0.045],
};

const Z_MODAL_LABEL = 2100000;
const Z_CROSS = 1;
const WEATHER_ZH = { CLEAR: '晴', CLOUDY: '多云', OVERCAST: '阴', RAIN: '降雨', STORM: '雷暴', SNOW: '降雪', FOGGY: '雾' };

export function createHud() {
  const h = {
    hudLabels: [],
    modalLabels: [],
    floaters: [],
    feed: [],
    hitT: 0,
    hitDur: 0.16,
    hitColor: C.white,
    toastT: 0,
    toastDur: 1.6,
    bannerT: 0,
    bannerDur: 0,
    bannerColor: C.cyan,
    dmgSeq: 0,
    modalShown: false,
    modalKind: '',
    built: false,
  };

  /* 便捷创建：HUD 标签自动加入名单，模态时统一隐藏。 */
  function hl(x, y, size, text, rgb, opts = {}) {
    const id = label(x, y, size, text, rgb, opts);
    h.hudLabels.push(id);
    return id;
  }
  function ml(x, y, size, text, rgb, opts = {}) {
    const id = label(x, y, size, text, rgb, Object.assign({ align: 'center', width: 1200, z: Z_MODAL_LABEL }, opts));
    h.modalLabels.push(id);
    return id;
  }
  function xs(cx, cy, w, hh, rgb, opts = {}) {
    return rect(cx, cy, w, hh, rgb, opts);
  }

  h.build = function build(S) {
    h.built = true;

    /* ---- full-screen post overlay (仅受击时出现红色警示边缘；默认不压暗角/不加扫描线) ---- */
    h.damageOverlay = image(W / 2, H / 2, W, H, 'assets/ui/hud_vignette.png', [1.0, 0.08, 0.12], { alpha: 0.0 });

    /* 四角半透明战术底板：保证明亮白天场景下中文 HUD 始终清晰可读（不是全屏暗角） */
    h.panels = [
      xs(206, 96, 332, 148, [0.010, 0.018, 0.034], { alpha: 0.34 }),
      xs(1074, 124, 356, 208, [0.010, 0.018, 0.034], { alpha: 0.34 }),
      xs(200, 636, 344, 140, [0.010, 0.018, 0.034], { alpha: 0.40 }),
      xs(1090, 634, 340, 156, [0.010, 0.018, 0.034], { alpha: 0.40 }),
    ];

    /* ---- HUD chrome ---- */
    xs(46, 62, 3, 54, C.cyan, { alpha: 0.95 });           // left signal bar
    xs(124, 84, 160, 1, C.cyan, { alpha: 0.5 });
    xs(1236, 66, 140, 1, C.cyan, { alpha: 0.35 });
    xs(58, 686, 300, 1, C.cyan, { alpha: 0.32 });
    xs(1236 - 140, 686, 140, 1, C.cyan, { alpha: 0.32 });

    /* top-left wave block */
    h.kicker = hl(58, 32, 13, '苍穹尖塔 // 09 区', C.cyanDim, { outline: 1 });
    h.wave = hl(58, 50, 32, '第 01 / 05 波', C.white, { bold: true, outline: 2, shadow: 2 });
    h.objective = hl(58, 92, 14, '清除全部敌人', C.amber, { outline: 1 });
    h.hostiles = hl(58, 114, 13, '敌人 08', C.white, { outline: 1 });
    h.weather = hl(58, 136, 12, '09:00  ·  晴朗', C.cyan, { outline: 1 });

    /* top-right score block */
    h.scoreCap = hl(1236, 27, 12, '得分', C.cyanDim, { align: 'right', width: 300, outline: 1 });
    h.score = hl(1236, 46, 36, '000000', C.white, { align: 'right', width: 300, outline: 2, shadow: 2 });
    h.combo = hl(1236, 92, 19, 'x1.0', C.amber, { align: 'right', width: 300, outline: 1 });
    h.best = hl(1236, 122, 12, '最高分 000000', C.white, { align: 'right', width: 300, outline: 1 });

    /* kill feed (fades right -> top under best) */
    h.feedLabels = [];
    for (let i = 0; i < 4; ++i) {
      h.feedLabels.push(hl(1236, 146 + i * 22, 14, '', C.white, { align: 'right', width: 380, alpha: 0 }));
    }

    /* bottom-left vitals */
    h.vitalsCap = hl(44, 590, 12, '生命 // 破阵-7', C.cyanDim, { outline: 1 });
    h.hpNum = hl(44, 606, 42, '100', C.white, { bold: true, outline: 1, shadow: 2 });
    h.hpMax = hl(126, 626, 16, '/ 100', C.dim);
    h.shieldText = hl(354, 590, 12, '护盾 060', C.cyan, { align: 'right', width: 180, alpha: 0.85, outline: 1 });
    h.hpBar = makeBar(44, 660, 310, 10, C.green, { bg: [0.1, 0.16, 0.22], bgAlpha: 0.88 });
    h.shieldBar = makeBar(44, 676, 310, 6, C.cyan, { bg: [0.08, 0.13, 0.19], bgAlpha: 0.8, pad: 2 });
    h.dash = hl(44, 690, 12, '冲刺就绪  [空格]', C.cyanDim, { outline: 1 });

    /* bottom-right weapon block */
    h.weaponCap = hl(1236, 576, 12, '当前武器 // 01', C.cyanDim, { align: 'right', width: 320, outline: 1 });
    h.weaponName = hl(1236, 592, 23, 'VX-9 脉冲', C.white, { align: 'right', width: 320, outline: 1 });
    h.mag = hl(1206, 620, 50, '36', C.white, { align: 'right', width: 300, outline: 1, shadow: 2 });
    h.reserve = hl(1216, 652, 17, '/ 180', C.dim);
    h.slots = hl(1236, 686, 12, '1 脉冲  ·  2 散射', C.dim, { align: 'right', width: 320, outline: 1 });
    h.ammoWarn = hl(1236, 704, 11, '', C.amber, { align: 'right', width: 320, outline: 1 });

    /* center prompts around the reticle */
    h.reloadLabel = hl(640, 402, 13, '', C.amber, { align: 'center', width: 300, outline: 1 });
    h.reloadBar = makeBar(W / 2 - 50, 422, 100, 4, C.amber, { bg: [0.1, 0.16, 0.22], bgAlpha: 0.85, pad: 2 });
    setVisible(h.reloadBar.bg, false);
    setVisible(h.reloadBar.fill, false);

    /* low-vitals warning */
    h.lowHp = hl(640, 158, 17, '生命告急', C.red, { align: 'center', width: 500, outline: 1, alpha: 0 });

    /* boss bar */
    h.bossPanel = xs(640, 52, 520, 70, [0.010, 0.016, 0.028], { alpha: 0.48, visible: false });
    h.bossTitle = hl(640, 24, 17, '', C.red, { align: 'center', width: 600, outline: 2, alpha: 0 });
    h.bossPhase = hl(640, 72, 12, '', C.amber, { align: 'center', width: 600, outline: 1, alpha: 0 });
    h.bossBar = makeBar(400, 58, 480, 9, C.red, { bg: [0.12, 0.08, 0.1], bgAlpha: 0.9, pad: 2 });
    h.bossBar2 = makeBar(400, 58, 480, 9, C.amber, { bg: [0.12, 0.08, 0.1], bgAlpha: 0.0, pad: 2, alpha: 0.0 });
    setVisible(h.bossBar.bg, false); setVisible(h.bossBar.fill, false);
    setVisible(h.bossBar2.bg, false); setVisible(h.bossBar2.fill, false);

    /* wave banner (center upper third) */
    h.bannerKick = hl(640, 186, 17, '', C.cyan, { align: 'center', width: 1000, alpha: 0 });
    h.bannerTitle = hl(640, 208, 74, '', C.white, { align: 'center', width: 1100, outline: 2, shadow: 3, alpha: 0 });
    h.bannerSub = hl(640, 300, 16, '', C.dim, { align: 'center', width: 1000, outline: 1, alpha: 0 });

    /* small center-bottom notifications */
    h.toastLabel = hl(640, 548, 16, '', C.green, { align: 'center', width: 700, outline: 1, alpha: 0 });
    h.unlockHint = hl(640, 444, 15, '点击画面锁定鼠标  ·  ESC 暂停', C.amber, { align: 'center', width: 700, outline: 1, alpha: 0 });
    h.controlsHint = hl(640, 696, 12, 'WASD 移动  ·  鼠标瞄准  ·  左键开火  ·  F 聚焦  ·  空格 冲刺  ·  R 换弹  ·  1/2 切枪  ·  V 天气  ·  T 时刻  ·  ESC 暂停', C.white, { align: 'center', width: 1240, outline: 1, alpha: 0 });

    /* ---- world-space enemy health bars (2 sprites each, pooled) ---- */
    h.hpBars = [];
    for (let i = 0; i < 12; ++i) {
      const bg = xs(0, 0, 48, 5, [0.02, 0.03, 0.05], { alpha: 0.82, visible: false });
      const fill = xs(0, 0, 44, 3, C.amber, { alpha: 1.0, visible: false });
      h.hpBars.push({ bg, fill });
    }

    /* ---- crosshair + hit marker + floating damage numbers ---- */
    h.crosshair = image(640, 360, 64, 64, 'assets/ui/hud_crosshair.png', [0.92, 0.98, 1.0], { z: Z_CROSS, alpha: 0.95 });
    h.hitmarker = image(640, 360, 64, 64, 'assets/ui/hud_hitmarker.png', [1, 1, 1], { z: Z_CROSS, alpha: 0 });
    for (let i = 0; i < 16; ++i) {
      const id = label(0, 0, 16, '', C.white, { align: 'center', width: 180, z: -10, alpha: 0, outline: 1 });
      h.floaters.push({ id, life: 0, dur: 0.7, wx: 0, wy: 0, wz: 0, vy: 0, active: false });
    }

    /* ---- modal overlay (high sprite z covers everything except labels) ---- */
    h.modalBg = xs(W / 2, H / 2, W, H, C.ink, { alpha: 0.86, z: 20, visible: false });
    h.modalTop = xs(W / 2, 118, W, 2, C.cyan, { alpha: 0.9, z: 21, visible: false });
    h.modalBottom = xs(W / 2, 630, W, 2, C.cyan, { alpha: 0.9, z: 21, visible: false });
    h.modalTag = xs(46, 92, 4, 40, C.cyan, { alpha: 0.9, z: 21, visible: false });

    /* modal texts (created empty; hidden by empty text + alpha 0) */
    h.mTag = ml(640, 142, 14, '', C.cyanDim, { alpha: 0 });
    h.mTitle = ml(640, 168, 84, '', C.white, { outline: 2, shadow: 4, alpha: 0 });
    h.mSub = ml(640, 282, 18, '', C.cyan, { alpha: 0 });
    h.mRule = ml(640, 330, 14, '', C.dim, { alpha: 0 });
    h.mStatsA = ml(640, 368, 22, '', C.white, { alpha: 0 });
    h.mStatsB = ml(640, 404, 18, '', C.amber, { alpha: 0 });
    h.mStatsC = ml(640, 438, 16, '', C.dim, { alpha: 0 });
    h.mManualA = ml(640, 404, 18, '', C.white, { alpha: 0 });
    h.mManualB = ml(640, 436, 18, '', C.white, { alpha: 0 });
    h.mManualC = ml(640, 470, 16, '', C.amber, { alpha: 0 });
    h.mManualD = ml(640, 498, 14, '', C.dim, { alpha: 0 });
    h.mHint = ml(640, 548, 18, '', C.white, { alpha: 0 });
    h.mHint2 = ml(640, 584, 15, '', C.dim, { alpha: 0 });
    h.mFooter = ml(640, 668, 12, '苍穹尖塔 // 09 区  —  收容协议', C.faint, { alpha: 0 });
  };

  /* ---------------- public event hooks (game calls these) ---------------- */

  h.banner = function (kicker, title, sub, color, duration) {
    h.bannerT = duration || 2.2;
    h.bannerDur = h.bannerT;
    h.bannerColor = color || C.cyan;
    setText(h.bannerKick, kicker || '');
    setText(h.bannerTitle, title || '');
    setText(h.bannerSub, sub || '');
  };

  h.hitmark = function (kind) {
    h.hitT = kind === 'kill' ? 0.32 : kind === 'head' ? 0.22 : 0.15;
    h.hitDur = h.hitT;
    h.hitColor = kind === 'kill' ? C.red : kind === 'head' ? C.amber : [1.0, 0.98, 0.92];
  };

  h.addDamage = function (wx, wy, wz, amount, kind) {
    let f = null;
    for (let i = 0; i < h.floaters.length; ++i) {
      if (!h.floaters[i].active) { f = h.floaters[i]; break; }
    }
    if (!f) { f = h.floaters[0]; }
    f.active = true;
    f.life = 0.72;
    f.dur = 0.72;
    f.wx = wx; f.wy = wy; f.wz = wz;
    f.vy = 1.25;
    f.kind = kind || 'body';
    f.size = kind === 'head' ? 21 : kind === 'kill' ? 20 : 17;
    f.offX = 40 + (h.dmgSeq % 3) * 26;
    f.offY = 14 + (h.dmgSeq % 2) * 16;
    h.dmgSeq += 1;
    const txt = kind === 'head' ? ('爆头 ' + Math.round(amount)) : String(Math.round(amount));
    setText(f.id, txt);
    setLabelColor(f.id, kind === 'head' ? C.amber : kind === 'core' ? C.amber : C.white);
    node_set_number(f.id, 'scn.Label', 'font_size', f.size);
  };

  h.killFeed = function (text, color) {
    h.feed.unshift({ text, color: color || C.white, life: 3.2, dur: 3.2 });
    if (h.feed.length > 4) h.feed.length = 4;
  };

  h.toast = function (text, color, dur) {
    setText(h.toastLabel, text || '');
    setLabelColor(h.toastLabel, color || C.green);
    h.toastT = dur || 1.6;
    h.toastDur = h.toastT;
  };

  /* ---------------- modal visibility ---------------- */

  function setModalSprites(on) {
    const sp = [h.modalBg, h.modalTop, h.modalBottom, h.modalTag];
    for (let i = 0; i < sp.length; ++i) setVisible(sp[i], on);
  }
  function setModalLabels(on) {
    for (let i = 0; i < h.modalLabels.length; ++i) setVisible(h.modalLabels[i], on);
  }
  function showHudLabels(on) {
    for (let i = 0; i < h.hudLabels.length; ++i) setVisible(h.hudLabels[i], on);
  }
  function showHudSprites(on) {
    const sp = [
      h.damageOverlay,
      h.panels[0], h.panels[1], h.panels[2], h.panels[3],
      h.hpBar.bg, h.hpBar.fill, h.shieldBar.bg, h.shieldBar.fill,
      h.crosshair, h.hitmarker, h.reloadBar.bg, h.reloadBar.fill,
      h.bossPanel, h.bossBar.bg, h.bossBar.fill, h.bossBar2.bg, h.bossBar2.fill,
    ];
    for (let i = 0; i < sp.length; ++i) setVisible(sp[i], on);
    for (let i = 0; i < h.hpBars.length; ++i) { setVisible(h.hpBars[i].bg, on); setVisible(h.hpBars[i].fill, on); }
  }

  function closeModal() {
    h.modalShown = false;
    h.modalKind = '';
    setModalSprites(false);
    setModalLabels(false);
    showHudLabels(true);
    showHudSprites(true);
    for (let i = 0; i < h.modalLabels.length; ++i) setLabelAlpha(h.modalLabels[i], 0);
  }

  h.isModal = function () { return h.modalShown; };

  function fillModal(kind, S) {
    const accent = kind === 'gameover' ? C.red : kind === 'victory' ? C.green : C.cyan;
    setRectColor(h.modalTop, accent);
    setRectColor(h.modalBottom, accent);
    setLabelColor(h.mTag, accent);
    setLabelColor(h.mSub, accent);
    const show = (id, on) => setLabelAlpha(id, on ? 1 : 0);
    const set = (id, text) => setText(id, text);

    set(h.mTag, '苍穹尖塔 // 09 区');
    set(h.mFooter, '苍穹尖塔 // 09 区  —  收容协议');
    set(h.mRule, '');
    if (!h.modalShown) {
      h.modalShown = true;
      h.modalKind = kind;
      setModalSprites(true);
      setModalLabels(true);
      showHudLabels(false);
      showHudSprites(false);
    }
    if (h.modalKind !== kind) {
      h.modalKind = kind;
      setRectColor(h.modalTop, accent);
      setRectColor(h.modalBottom, accent);
      setLabelColor(h.mTag, accent);
      setLabelColor(h.mSub, accent);
    }

    if (kind === 'pause') {
      set(h.mTitle, '已暂停');
      setLabelColor(h.mTitle, C.white);
      set(h.mSub, '收容维持中 // 系统正常');
      set(h.mStatsA, '第 ' + String(S.wave).padStart(2, '0') + ' / 05 波     得分 ' + String(Math.round(S.score)).padStart(6, '0'));
      set(h.mStatsB, ''); set(h.mStatsC, '');
      set(h.mManualA, 'WASD 移动     鼠标 瞄准     左键 开火     F 聚焦');
      set(h.mManualB, '空格 冲刺     R 换弹     1 / 2 切枪     V 天气     T 时刻     L 闪电');
      set(h.mManualC, '进入战斗自动锁定鼠标  ·  ESC 暂停并释放光标  ·  按住 W 自动冲刺');
      set(h.mManualD, '绿色补给恢复生命，琥珀色补给补充弹药；爆头与核心弱点伤害更高。');
      set(h.mHint, 'ESC / 回车 继续      R 重新开始       M 返回主菜单');
      set(h.mHint2, '爆头造成 2 倍伤害  ·  F4 引擎面板会临时释放鼠标');
      show(h.mStatsA, 1); show(h.mManualA, 1); show(h.mManualB, 1); show(h.mManualC, 1); show(h.mManualD, 1);
      show(h.mHint, 1); show(h.mHint2, 1);
      set(h.mStatsA, '第 ' + String(S.wave).padStart(2, '0') + ' / 05 波     得分 ' + String(Math.round(S.score)).padStart(6, '0'));
      show(h.mStatsB, 0); show(h.mStatsC, 0);
    } else {
      const win = kind === 'victory';
      set(h.mTitle, win ? '区域肃清' : '信号中断');
      setLabelColor(h.mTitle, win ? C.white : [1.0, 0.9, 0.88]);
      set(h.mSub, win ? '监管者已摧毁 // 中庭封锁完成' : '破阵-7 已倒下 // 09 区沦陷');
      const acc = S.shots > 0 ? Math.round(100 * S.hits / S.shots) : 0;
      set(h.mStatsA, '得分  ' + String(Math.round(S.score)).padStart(6, '0') + '     最高分  ' + String(Math.round(S.best)).padStart(6, '0'));
      set(h.mStatsB, (win ? '完成波次' : '到达波次') + '  ' + String(win ? S.waveCount : S.wave).padStart(2, '0') + ' / 05     击杀  ' + String(S.kills).padStart(2, '0') + '     爆头  ' + String(S.headshots).padStart(2, '0'));
      set(h.mStatsC, '命中率  ' + acc + '%     用时  ' + S.timeText + (S.newBest ? '     ★ 新纪录' : ''));
      show(h.mManualA, 0); show(h.mManualB, 0); show(h.mManualC, 0); show(h.mManualD, 0);
      set(h.mHint, '回车 / R 重新部署      M 返回主菜单');
      set(h.mHint2, win ? '中庭暂时安全，保持警戒。' : '重启序列已就绪，准备再次突入。');
      show(h.mStatsA, 1); show(h.mStatsB, 1); show(h.mStatsC, 1); show(h.mHint, 1); show(h.mHint2, 1);
      if (S.newBest) setLabelColor(h.mStatsC, C.amber); else setLabelColor(h.mStatsC, C.dim);
    }
    show(h.mTag, 1); show(h.mTitle, 1); show(h.mSub, 1); show(h.mRule, 1); show(h.mFooter, 1);
  }

  /* ---------------- per-frame update ---------------- */

  h.update = function update(S, dt) {
    if (!h.built) return;

    /* modal takes over */
    if (S.paused || S.phase === 'gameover' || S.phase === 'victory') {
      const kind = S.paused ? 'pause' : S.phase;
      fillModal(kind, S);
      return;
    }
    if (h.modalShown) closeModal();

    /* banner fade */
    if (h.bannerT > 0) {
      h.bannerT = Math.max(0, h.bannerT - dt);
      const age = h.bannerDur - h.bannerT;
      const a = clamp(Math.min(age / 0.28, h.bannerT / 0.45), 0, 1);
      setLabelAlpha(h.bannerKick, a * 0.95);
      setLabelAlpha(h.bannerTitle, a);
      setLabelAlpha(h.bannerSub, a * 0.9);
      setLabelColor(h.bannerTitle, h.bannerColor);
    } else {
      setLabelAlpha(h.bannerKick, 0);
      setLabelAlpha(h.bannerTitle, 0);
      setLabelAlpha(h.bannerSub, 0);
    }

    /* top-left */
    setText(h.wave, '第 ' + String(S.wave).padStart(2, '0') + ' / ' + String(S.waveCount).padStart(2, '0') + ' 波');
    let obj = '清除全部敌人';
    if (S.phase === 'intro') obj = '收容协议启动';
    else if (S.phase === 'intermission') obj = '区域肃清 // 重新装填';
    else if (S.boss) obj = '摧毁监管者';
    setText(h.objective, obj);
    setLabelColor(h.objective, S.phase === 'intermission' ? C.green : S.boss ? C.red : C.amber);
    if (S.phase === 'intro') setText(h.hostiles, '待命 // 破阵-7 已部署');
    else if (S.phase === 'intermission') setText(h.hostiles, '重新武装 · 下一波 ' + Math.max(0, S.interT).toFixed(1) + ' 秒');
    else setText(h.hostiles, '敌人 ' + String(Math.max(0, S.enemiesLeft)).padStart(2, '0') + (S.boss ? '   //   监管者活跃' : ''));
    const wh = (((S.weatherTime || 10.4) % 24) + 24) % 24;
    const hh = Math.floor(wh), mm = Math.floor((wh - hh) * 60);
    const clk = (hh < 10 ? '0' : '') + hh + ':' + (mm < 10 ? '0' : '') + mm;
    const wet = Math.round((S.wetness || 0) * 100);
    const snw = Math.round((S.snow || 0) * 100);
    const envTag = snw > 5 ? ('  ·  积雪 ' + snw + '%') : wet > 5 ? ('  ·  潮湿 ' + wet + '%') : '';
    setText(h.weather, clk + '  ·  ' + (WEATHER_ZH[S.weatherName] || '晴') + envTag + '   [V/T/L]');

    /* score / combo */
    setText(h.score, String(Math.round(S.score)).padStart(6, '0'));
    setText(h.combo, 'x' + S.combo.toFixed(1));
    const hot = S.combo > 1.05;
    setLabelColor(h.combo, hot ? C.amber : C.dim);
    setText(h.best, '最高分 ' + String(Math.max(S.best, Math.round(S.score))).padStart(6, '0'));

    /* kill feed */
    for (let i = 0; i < h.feed.length; ++i) {
      const e = h.feed[i];
      e.life -= dt;
      const a = clamp(e.life / 0.45, 0, 1);
      setText(h.feedLabels[i], e.text);
      setLabelColor(h.feedLabels[i], e.color);
      setLabelAlpha(h.feedLabels[i], a);
    }
    for (let i = h.feed.length; i < h.feedLabels.length; ++i) {
      setText(h.feedLabels[i], '');
      setLabelAlpha(h.feedLabels[i], 0);
    }
    for (let i = h.feed.length - 1; i >= 0; --i) if (h.feed[i].life <= 0) h.feed.splice(i, 1);

    /* vitals */
    const hpFrac = clamp(S.hp / S.maxHp, 0, 1);
    const hpCol = S.hp <= 30 ? C.red : S.hp <= 55 ? C.amber : C.green;
    setText(h.hpNum, String(Math.ceil(Math.max(0, S.hp))));
    setLabelColor(h.hpNum, S.hp <= 30 ? C.red : C.white);
    setText(h.hpMax, '/ ' + S.maxHp);
    updateBar(h.hpBar, hpFrac, hpCol);
    updateBar(h.shieldBar, clamp(S.shield / S.maxShield, 0, 1), S.shieldDelay > 0 ? [0.24, 0.5, 0.62] : C.cyan);
    setText(h.shieldText, '护盾 ' + String(Math.ceil(Math.max(0, S.shield))).padStart(3, '0'));
    setLabelColor(h.shieldText, S.shieldDelay > 0 ? [0.26, 0.48, 0.58] : C.cyan);
    if (S.dashCd <= 0.001) {
      setText(h.dash, '冲刺就绪  [空格]');
      setLabelColor(h.dash, C.cyanDim);
    } else {
      setText(h.dash, '冲刺冷却  ' + S.dashCd.toFixed(1) + ' 秒');
      setLabelColor(h.dash, C.faint);
    }

    /* weapon */
    const w = S.weapons[S.cur];
    setText(h.weaponCap, '当前武器 // 0' + (S.cur + 1) + '   ' + w.tag);
    setText(h.weaponName, w.name);
    setLabelColor(h.weaponName, w.accent);
    const magPct = w.mag / w.magMax;
    setText(h.mag, String(w.mag));
    setLabelColor(h.mag, w.mag === 0 ? C.red : magPct <= 0.25 ? C.amber : C.white);
    setText(h.reserve, '/ ' + w.reserve);
    setLabelColor(h.reserve, w.reserve === 0 ? C.red : C.dim);
    setText(h.slots, '1 脉冲  ·  2 散射');
    if (w.mag === 0 && w.reserve === 0) {
      setText(h.ammoWarn, '弹药耗尽 — 切换武器');
      setLabelColor(h.ammoWarn, C.red);
    } else if (w.mag === 0 && !S.reloading) {
      setText(h.ammoWarn, '换弹中…');
      setLabelColor(h.ammoWarn, C.amber);
    } else {
      setText(h.ammoWarn, '');
    }

    /* reload prompt + bar */
    if (S.reloading) {
      setText(h.reloadLabel, '换弹中');
      setLabelColor(h.reloadLabel, C.amber);
      setLabelAlpha(h.reloadLabel, 1);
      const f = clamp(1 - S.reloadT / S.reloadDur, 0, 1);
      setVisible(h.reloadBar.bg, true);
      setVisible(h.reloadBar.fill, true);
      updateBar(h.reloadBar, f, C.amber);
    } else {
      setLabelAlpha(h.reloadLabel, 0);
      setVisible(h.reloadBar.bg, false);
      setVisible(h.reloadBar.fill, false);
    }

    /* low hp pulse */
    if (S.hp > 0 && S.hp <= 30) {
      const pulse = 0.55 + 0.45 * Math.sin(S.t * 7.0);
      setLabelAlpha(h.lowHp, 0.45 + 0.5 * pulse);
    } else {
      setLabelAlpha(h.lowHp, 0);
    }

    /* damage overlay */
    let dmgA = clamp(S.hurtFlash * 0.9, 0, 0.9);
    if (S.hp > 0 && S.hp <= 30) dmgA = Math.max(dmgA, 0.16 + 0.12 * Math.sin(S.t * 6.0));
    setOpacity(h.damageOverlay, clamp(dmgA, 0, 0.95));

    /* boss bar */
    const boss = S.boss;
    if (boss && boss.hp > 0) {
      const frac = clamp(boss.hp / boss.maxHp, 0, 1);
      setText(h.bossTitle, '监管者 // 督战核心');
      setLabelAlpha(h.bossTitle, 1);
      const ph = S.bossPhase || 1;
      setText(h.bossPhase, ph >= 3 ? '阶段 III  //  核心过载' : ph === 2 ? '阶段 II  //  武器解锁' : '阶段 I  //  收容失效');
      setLabelAlpha(h.bossPhase, 1);
      setVisible(h.bossPanel, true);
      setVisible(h.bossBar.bg, true);
      setVisible(h.bossBar.fill, true);
      setVisible(h.bossBar2.bg, false);
      setVisible(h.bossBar2.fill, false);
      updateBar(h.bossBar, frac, ph >= 3 ? C.red : ph === 2 ? [1.0, 0.52, 0.25] : [1.0, 0.34, 0.24]);
      setText(h.bossPhase, (ph >= 3 ? '阶段 III  //  核心过载' : ph === 2 ? '阶段 II  //  武器解锁' : '阶段 I  //  收容失效') + '     ' + Math.ceil(boss.hp) + ' / ' + boss.maxHp);
    } else {
      setLabelAlpha(h.bossTitle, 0);
      setLabelAlpha(h.bossPhase, 0);
      setVisible(h.bossPanel, false);
      setVisible(h.bossBar.bg, false);
      setVisible(h.bossBar.fill, false);
      setVisible(h.bossBar2.bg, false);
      setVisible(h.bossBar2.fill, false);
    }

    /* enemy health bars */
    let barI = 0;
    const enemies = S.enemies;
    for (let i = 0; i < enemies.length && barI < h.hpBars.length; ++i) {
      const e = enemies[i];
      if (!e || e.isBoss || e.hp <= 0 || e.hp >= e.maxHp) continue;
      const p = projectToScreen(e.x, e.y + e.height + 0.34, e.z, S);
      if (!p.visible || p.x < 80 || p.x > W - 80 || p.y < 92 || p.y > 610 || p.depth > 46) continue;
      const frac = clamp(e.hp / e.maxHp, 0, 1);
      const bw = 46, bh = 5;
      const bar = h.hpBars[barI++];
      setRect(bar.bg, p.x, p.y, bw, bh, 0.86);
      setRect(bar.fill, p.x - bw * 0.5 + 2 + (bw - 4) * frac * 0.5, p.y, (bw - 4) * frac, 2.6, 1.0);
      setRectColor(bar.fill, e.kind === 'brute' ? [1.0, 0.48, 0.24] : e.kind === 'sentinel' ? [0.45, 0.86, 1.0] : [1.0, 0.32, 0.52]);
      setVisible(bar.bg, true);
      setVisible(bar.fill, true);
    }
    for (let i = barI; i < h.hpBars.length; ++i) {
      setVisible(h.hpBars[i].bg, false);
      setVisible(h.hpBars[i].fill, false);
    }

    /* crosshair + hitmarker */
    const aimK = S.aim || 0;
    const moving = S.moveAmt || 0;
    setOpacity(h.crosshair, 0.94 - 0.22 * aimK + (S.reloading ? -0.45 : 0));
    node_set_scale(h.crosshair, 1.0 - 0.16 * aimK + 0.12 * moving + (S.recoil || 0) * 0.25);
    if (h.hitT > 0) {
      h.hitT = Math.max(0, h.hitT - dt);
      const a = clamp(h.hitT / 0.08, 0, 1);
      setOpacity(h.hitmarker, a);
      setRectColor(h.hitmarker, h.hitColor);
      node_set_scale(h.hitmarker, 1.0 + 0.3 * (h.hitT / h.hitDur));
    } else {
      setOpacity(h.hitmarker, 0);
    }

    /* floating damage numbers */
    for (let i = 0; i < h.floaters.length; ++i) {
      const f = h.floaters[i];
      if (!f.active) continue;
      f.life -= dt;
      if (f.life <= 0) {
        f.active = false;
        setLabelAlpha(f.id, 0);
        continue;
      }
      f.wy += f.vy * dt;
      f.vy *= Math.exp(-2.0 * dt);
      const p = projectToScreen(f.wx, f.wy, f.wz, S);
      const a = clamp(f.life / 0.35, 0, 1);
      if (!p.visible || p.x < 30 || p.x > W - 30 || p.y < 100 || p.y > 620) {
        setLabelAlpha(f.id, 0);
        continue;
      }
      setLabelAlpha(f.id, a);
      node_set_number(f.id, 'scn.Transform2D', 'x', p.x + f.offX - 90);
      node_set_number(f.id, 'scn.Transform2D', 'y', H - (p.y - f.offY) + 0.31 * f.size);
    }

    /* toast */
    if (h.toastT > 0) {
      h.toastT = Math.max(0, h.toastT - dt);
      const a = clamp(Math.min((h.toastDur - h.toastT) / 0.12, h.toastT / 0.4), 0, 1);
      setLabelAlpha(h.toastLabel, a);
    } else setLabelAlpha(h.toastLabel, 0);

    /* controls hint fades after 18s */
    const hintA = clamp((18 - S.t) / 2.5, 0, 1) * 0.92;
    setLabelAlpha(h.controlsHint, hintA);
    setLabelAlpha(h.unlockHint, S.unlockedPrompt ? (0.65 + 0.35 * Math.sin(S.t * 5.0)) : 0);
  };

  return h;
}
