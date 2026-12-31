/* 《僵尸危机》主菜单（menu.scn）。
 *
 * 布局（1280×720 设计分辨率，屏幕坐标左上原点、y 向下）：
 *   左侧  x=64..534 主操作栏：kicker / 字标 title_logo / 卖点 / 琥珀 CTA /
 *                       四档难度 + 动态首波信息 / 音乐音量 + 静音 / 操作手册入口 / 轮换提示 / 键位提示
 *   右侧  x≈930..1250 场景舞台：park_bg 取景（03 号仓 + 夜路）、幸存者与感染者、灯光/信标/夜雾
 *   右上  「守夜档案」小卡片：当前难度 / 最高分 / 最高波次（storage: zc.bestScore / zc.bestWave）
 *
 * 交互：鼠标点击 & 拖动音量条；Enter/Space 开始；←/→/A/D 或 1–4 切难度；H 手册；M 静音；↑/↓ 音量；Esc 退出。
 * 手册：H 或点击入口打开；Esc/H/Enter/Space/关闭按钮/点击面板外空白关闭；打开时暂停背景与菜单交互。
 * 日志：[zc-menu] ready / difficulty=N / manual open / manual close / start difficulty=N / quit / volume=N / mute=N
 *
 * env 测试钩子：MAQUE_ZC_DIFFICULTY=0..3、MAQUE_ZC_MANUAL=1、MAQUE_ZC_VOLUME=0..100、MAQUE_ZC_MUTE=1。
 * 所有节点只在 on_start 创建一次；update 只改文本、位置与透明度。
 */
import { DIFFICULTIES, TIPS, COLORS, difficultyBlurbLine, fmtInt } from './data.js';
import {
  label, setLabel, setLabelColor, setLabelAlpha, setLabelPos,
  image, setImageRect, setImageColor, setImageTexture,
  sprite, setSpritePos, setSpriteOpacity,
  screenPointer, clamp, setActive,
} from './lib/ui.js';
import {
  initAudio, play, setMuted, setVolume, isMuted, getVolume,
} from './lib/audio.js';
import { createManual } from './lib/menu_manual.js';

const W = 1280;
const H = 720;
const KEY = { ESC: 1, SPACE: 2, ENTER: 3, LEFT: 6, RIGHT: 7, UP: 8, DOWN: 9, A: 65, D: 68, H: 72, M: 77 };
const DIGIT_1 = 49;
const DIGIT_4 = 52;

const COL = {
  cream: COLORS.cream,
  white: COLORS.white,
  dim: COLORS.dim,
  faint: COLORS.faint,
  amber: COLORS.amber,
  amberHot: COLORS.amberHot,
  teal: COLORS.teal,
  darkText: COLORS.darkText,
  red: COLORS.red,
};

/* 主布局（与 menu_manual.js 的三栏面板无重叠：手册 dim 在 z=20000 之上）。 */
const L = {
  x: 64,
  cta: { x: 64, y: 318, w: 470, h: 64 },
  pill: { y: 398, w: 110, h: 40, gap: 10 },
  track: { x: 144, y: 514, w: 226, h: 10 },
  mute: { x: 446, y: 502, w: 88, h: 34 },
  manual: { x: 64, y: 548, w: 470, h: 44 },
  card: { x: 1012, y: 34, w: 204, h: 106 },
  footerKeyY: 661,
};

/* 背景取景：park_bg 2400×1600 缩至 0.8（1920×1280），视口覆盖世界 (700..2300, 350..1250)。 */
const BG = {
  scale: 0.8,
  viewX: 700,
  viewY: 350,
  centerX: 400,
  centerY: 360,
  w: 1920,
  h: 1280,
  lamps: [
    { wx: 1420, wy: 660, size: 300, base: 0.20, phase: 0.4, speed: 0.6 },
    { wx: 1740, wy: 360, size: 280, base: 0.32, phase: 1.2, speed: 0.8 },
    { wx: 2140, wy: 345, size: 250, base: 0.34, phase: 2.1, speed: 0.9 },
    { wx: 2120, wy: 545, size: 230, base: 0.26, phase: 0.7, speed: 0.5, flick: 0.05, flickRate: 4.2 },
    { wx: 2270, wy: 660, size: 300, base: 0.32, phase: 2.8, speed: 0.65 },
    { wx: 2080, wy: 1170, size: 340, base: 0.38, phase: 1.7, speed: 0.55 },
    { wx: 1500, wy: 1160, size: 320, base: 0.22, phase: 3.2, speed: 0.45 },
  ],
  beacons: [
    { wx: 1720, wy: 648, tex: 'assets/fx/glow_cyan.png', rgb: [0.48, 0.94, 1.0], size: 130, base: 0.42, phase: 0.0, speed: 1.9 },
    { wx: 1966, wy: 648, tex: 'assets/fx/glow_amber.png', rgb: [1.0, 0.8, 0.46], size: 120, base: 0.36, phase: 1.6, speed: 1.5 },
    { wx: 2240, wy: 700, tex: 'assets/fx/glow_red.png', rgb: [1.0, 0.42, 0.32], size: 130, base: 0.26, phase: 3.0, speed: 2.3 },
  ],
  chars: [
    /* 体素角色（200×240，脚底锚点 100,222）：幸存者压左、猎手在右上、两只感染者错位包抄。 */
    { tex: 'assets/characters/hunter_3.png', footX: 1210, footY: 438, h: 148, alpha: 0.97, z: 8110, bob: 1.5, speed: 1.05, phase: 2.4, sway: 0.9 },
    { tex: 'assets/characters/walker_5.png', footX: 1086, footY: 474, h: 162, alpha: 0.96, z: 8102, bob: 1.0, speed: 0.8, phase: 1.5, sway: 1.0 },
    { tex: 'assets/characters/walker_4.png', footX: 1168, footY: 532, h: 172, alpha: 1.0, z: 8126, bob: 1.2, speed: 0.72, phase: 0.8, sway: 1.2 },
    { tex: 'assets/characters/survivor_1.png', footX: 936, footY: 508, h: 182, alpha: 1.0, z: 8120, bob: 1.2, speed: 1.25, phase: 0.0, sway: 0.6 },
  ],
  fog: [
    { x: 520, y: 300, w: 900, h: 430, base: 0.72, amp: 70, ampY: 14, speed: 0.045, phase: 0.3, rgb: [0.62, 0.78, 0.78] },
    { x: 80, y: 450, w: 1060, h: 450, base: 0.5, amp: 55, ampY: 12, speed: 0.033, phase: 2.0, rgb: [0.58, 0.72, 0.74] },
  ],
};

let S = null;
const R = Object.create(null); /* name -> { kind,id,x,y,w,h,alpha,rgb,visible } */
const E = []; /* 入场动画组：{ names, delay, dur, rise } */
let introDone = false;

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

function textW(s, size) {
  let w = 0;
  const str = String(s);
  for (let i = 0; i < str.length; i++) {
    const c = str.charCodeAt(i);
    if (c > 0x2e7f) w += size;
    else if (c === 32) w += size * 0.34;
    else if (c === 0x00b7 || c === 0x2013 || c === 0x2026) w += size * 0.55;
    else w += size * 0.6;
  }
  return w;
}

function easeOutCubic(t) {
  const u = 1 - t;
  return 1 - u * u * u;
}

function inRect(x, y, r) {
  return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

function pillRect(i) {
  return { x: L.x + i * (L.pill.w + L.pill.gap), y: L.pill.y, w: L.pill.w, h: L.pill.h };
}

const SLIDER_HIT = { x: L.track.x - 12, y: L.track.y - 18, w: L.track.w + 24, h: 46 };

function entry(names, delay, dur, rise) {
  E.push({ names: Array.isArray(names) ? names : [names], delay, dur, rise: rise === undefined ? 10 : rise });
}

function regLabel(name, x, y, size, text, rgb, opts = {}) {
  const align = opts.align || 'left';
  const width = opts.width || 360;
  const alpha = opts.alpha === undefined ? 1 : opts.alpha;
  const id = label(x, y, size, text, rgb, {
    z: 10200,
    align,
    width: opts.width,
    alpha,
    wrap: !!opts.wrap,
    lineSpacing: opts.lineSpacing || 0,
    bold: !!opts.bold,
    shadow: opts.shadow,
    outline: opts.outline,
  });
  let tx = x;
  if (align === 'center') tx = x - width * 0.5;
  else if (align === 'right') tx = x - width;
  R[name] = { kind: 'label', id, x: tx, y, w: 0, h: 0, alpha, rgb, visible: true };
  return name;
}

function regImage(name, x, y, w, h, tex, opts = {}) {
  const rgb = opts.rgb || [1, 1, 1];
  const alpha = opts.alpha === undefined ? 1 : opts.alpha;
  const visible = opts.visible === undefined ? true : opts.visible;
  const id = image(x, y, w, h, tex, {
    z: opts.z === undefined ? 9000 : opts.z,
    margin: opts.margin,
    rgb,
    alpha,
    active: visible ? undefined : false,
  });
  R[name] = { kind: 'image', id, x, y, w, h, alpha, rgb, visible };
  return name;
}

function applyNode(name) {
  if (!introDone) return;
  const r = R[name];
  if (!r) return;
  if (!r.visible) {
    setActive(r.id, 0);
    return;
  }
  setActive(r.id, 1);
  if (r.kind === 'label') {
    setLabelPos(r.id, r.x, r.y);
    setLabelAlpha(r.id, r.alpha);
  } else {
    setImageRect(r.id, r.x, r.y, r.w, r.h);
    setImageColor(r.id, r.rgb, r.alpha);
  }
}

function applyEntryNode(name, e, rise) {
  const r = R[name];
  if (!r) return;
  const a = r.alpha * e;
  const y = r.y + (1 - e) * rise;
  if (!r.visible) {
    setActive(r.id, 0);
    return;
  }
  setActive(r.id, 1);
  if (r.kind === 'label') {
    setLabelPos(r.id, r.x, y);
    setLabelAlpha(r.id, a);
  } else {
    setImageRect(r.id, r.x, y, r.w, r.h);
    setImageColor(r.id, r.rgb, a);
  }
}

function updateIntro() {
  if (introDone) return;
  let all = true;
  for (let i = 0; i < E.length; i++) {
    const it = E[i];
    const raw = (S.t - it.delay) / it.dur;
    const e = raw <= 0 ? 0 : raw >= 1 ? 1 : easeOutCubic(raw);
    if (e < 1) all = false;
    for (let j = 0; j < it.names.length; j++) applyEntryNode(it.names[j], e, it.rise);
  }
  if (all) {
    introDone = true;
    for (const k in R) applyNode(k);
  }
}

/* 主菜单底部键帽：九宫格 keycap.png，返回宽度并把两个节点登记进 R。 */
function addFooterKey(prefix, x, text, size) {
  const w = Math.max(22, Math.round(textW(text, size) + 15));
  regImage(prefix + '_bg', x, L.footerKeyY, w, 22, 'assets/ui/keycap.png', { z: 9350, margin: 8, alpha: 1 });
  regLabel(prefix + '_tx', x + w * 0.5, L.footerKeyY + 11 - 0.72 * size, size, text, [0.98, 0.94, 0.84], { align: 'center', width: w + 10 });
  return w;
}

/* ------------------------------------------------------------------ */
/* 背景：可平移大图 + 灯光呼吸 + 信标 + 角色 + 夜雾 + 压暗/暗角           */
/* ------------------------------------------------------------------ */

function w2s(wx, wy, panX, panY, k) {
  return [(wx - BG.viewX) * BG.scale + panX * k, (wy - BG.viewY) * BG.scale + panY * k];
}

function buildBackground() {
  const B = S.bg;
  B.bgId = sprite(BG.centerX, BG.centerY, BG.w, BG.h, 'assets/map/park_bg.png', [1, 1, 1], 0, { z: -100 });
  B.gradeId = image(0, 0, W, H, 'assets/ui/menu_grade.png', { z: 8000, alpha: 0 });
  B.vignetteId = image(0, 0, W, H, 'assets/ui/vignette.png', { z: 8450, alpha: 0 });

  for (let i = 0; i < BG.lamps.length; i++) {
    const g = BG.lamps[i];
    const id = image(0, 0, g.size, g.size, 'assets/map/lamp_glow.png', { z: 8040 + i, rgb: [1.0, 0.82, 0.58], alpha: 0 });
    B.glows.push({ id, wx: g.wx, wy: g.wy, size: g.size, base: g.base, phase: g.phase, speed: g.speed, flick: g.flick || 0, flickRate: g.flickRate || 0 });
  }
  for (let i = 0; i < BG.beacons.length; i++) {
    const b = BG.beacons[i];
    const glowId = image(0, 0, b.size, b.size, b.tex, { z: 8190 + i, rgb: b.rgb, alpha: 0 });
    const coreId = image(0, 0, 26, 26, 'assets/fx/glow_white.png', { z: 8212 + i, rgb: b.rgb, alpha: 0 });
    B.beacons.push({ glowId, coreId, wx: b.wx, wy: b.wy, size: b.size, base: b.base, phase: b.phase, speed: b.speed });
  }
  for (let i = 0; i < BG.chars.length; i++) {
    const c = BG.chars[i];
    const w = Math.round(c.h * 200 / 240 * 10) / 10;
    const id = image(0, 0, w, c.h, c.tex, { z: c.z, alpha: 0 });
    B.chars.push({ id, w, footX: c.footX, footY: c.footY, h: c.h, alpha: c.alpha, bob: c.bob, speed: c.speed, phase: c.phase, sway: c.sway });
  }
  for (let i = 0; i < BG.fog.length; i++) {
    const f = BG.fog[i];
    const id = image(f.x, f.y, f.w, f.h, 'assets/map/fog.png', { z: 8255 + i, rgb: f.rgb, alpha: 0 });
    B.fog.push({ id, x: f.x, y: f.y, w: f.w, h: f.h, base: f.base, amp: f.amp, ampY: f.ampY, speed: f.speed, phase: f.phase, rgb: f.rgb });
  }
}

function updateBg() {
  const B = S.bg;
  const bgIn = easeOutCubic(clamp((S.t - 0.02) / 0.55, 0, 1));
  const t = S.bgTime;
  const panX = 15 * Math.sin(t * 0.05) + 4.5 * Math.sin(t * 0.083 + 1.3);
  const panY = 4.5 * Math.sin(t * 0.065 + 0.6);

  setSpritePos(B.bgId, BG.centerX + panX, BG.centerY + panY);
  setSpriteOpacity(B.bgId, bgIn);
  setImageColor(B.gradeId, null, bgIn);
  setImageColor(B.vignetteId, null, bgIn);

  /* 路灯光池：缓慢呼吸；其中一盏带轻微闪烁 */
  for (let i = 0; i < B.glows.length; i++) {
    const g = B.glows[i];
    const p = w2s(g.wx, g.wy, panX, panY, 0.85);
    let a = g.base * (0.8 + 0.2 * Math.sin(t * g.speed + g.phase));
    if (g.flick) a += g.flick * Math.sin(t * g.flickRate + g.phase * 2.0);
    a = Math.max(0, a) * bgIn;
    setImageRect(g.id, p[0] - g.size * 0.5, p[1] - g.size * 0.5, g.size, g.size);
    setImageColor(g.id, null, a);
  }

  /* 信标：青（仓门左）/ 琥珀（仓门右）/ 红（路边警示） */
  for (let i = 0; i < B.beacons.length; i++) {
    const b = B.beacons[i];
    const p = w2s(b.wx, b.wy, panX, panY, 0.95);
    const pulse = 0.5 + 0.5 * Math.sin(t * b.speed + b.phase);
    const a = b.base * (0.45 + 0.55 * pulse) * bgIn;
    setImageRect(b.glowId, p[0] - b.size * 0.5, p[1] - b.size * 0.5, b.size, b.size);
    setImageColor(b.glowId, null, a);
    setImageRect(b.coreId, p[0] - 13, p[1] - 13, 26, 26);
    setImageColor(b.coreId, null, (0.35 + 0.65 * pulse) * 0.85 * bgIn);
  }

  /* 角色：轻呼吸/待机摆动；与背景视差（前景位移稍大） */
  for (let i = 0; i < B.chars.length; i++) {
    const c = B.chars[i];
    const sx = c.footX + panX * 1.15 + Math.sin(t * 0.6 + c.phase) * c.sway;
    const bob = Math.sin(t * c.speed + c.phase) * c.bob;
    const top = c.footY - 0.925 * c.h + panY * 1.1 + bob;
    setImageRect(c.id, sx - c.w * 0.5, top, c.w, c.h);
    setImageColor(c.id, null, c.alpha * bgIn);
  }

  /* 夜雾：缓慢漂移，叠在角色之上、暗角之下 */
  for (let i = 0; i < B.fog.length; i++) {
    const f = B.fog[i];
    const fx = f.x + Math.sin(t * f.speed + f.phase) * f.amp;
    const fy = f.y + Math.sin(t * f.speed * 0.7 + f.phase + 1.1) * f.ampY;
    setImageRect(f.id, fx, fy, f.w, f.h);
    const a = f.base * (0.78 + 0.22 * Math.sin(t * f.speed * 0.9 + f.phase)) * bgIn;
    setImageColor(f.id, null, a);
  }

  /* 右下 REC 红点：1.2s 呼吸 */
  if (R.statusDot) {
    R.statusDot.alpha = 0.28 + 0.72 * (0.5 + 0.5 * Math.sin(t * 2.6));
    applyNode('statusDot');
  }
}

/* ------------------------------------------------------------------ */
/* 主菜单 UI（一次性创建）                                              */
/* ------------------------------------------------------------------ */

function buildUi() {
  /* ---------- 顶部 kicker ---------- */
  regImage('kickerDot', 64, 32, 6, 6, 'assets/ui/white.png', { z: 9100, rgb: COL.amber, alpha: 0.95 });
  regLabel('kickerText', 80, 27, 12.5, '夜间物流园  //  03号仓 · 生存协议', [0.8, 0.87, 0.83], { alpha: 0.95 });
  entry(['kickerDot', 'kickerText'], 0.0, 0.36, 8);

  /* ---------- 标题字标 ---------- */
  regImage('logo', 48, 44, 760, 200, 'assets/ui/title_logo.png', { z: 9500, alpha: 1 });
  entry(['logo'], 0.04, 0.5, 16);

  /* ---------- 卖点 ---------- */
  regImage('leadBar', 64, 253, 4, 26, 'assets/ui/white.png', { z: 9100, rgb: COL.amber, alpha: 0.95 });
  regLabel('leadText', 80, 247, 25, '今晚，轮到你守夜。', COL.cream, { bold: true, shadow: { dx: 2, dy: 2, color: [0, 0, 0], alpha: 0.6 } });
  regLabel('featText', 80, 285, 13, '一把手枪  ·  掉落武器与增益  ·  撑过更快的尸潮', [0.72, 0.8, 0.77], { alpha: 0.95 });
  entry(['leadBar', 'leadText'], 0.1, 0.4, 12);
  entry(['featText'], 0.14, 0.4, 10);

  /* ---------- 主 CTA ---------- */
  regImage('ctaBtn', L.cta.x, L.cta.y, L.cta.w, L.cta.h, 'assets/ui/button_amber.png', { z: 9400, margin: 12, alpha: 1 });
  regLabel('ctaMain', L.cta.x + 36, L.cta.y + 13, 26, '开始生存', COL.darkText, { bold: true });
  regLabel('ctaArrow', L.cta.x + L.cta.w - 32, L.cta.y + 13, 26, '→', COL.darkText, { align: 'right', width: 60, bold: true });
  entry(['ctaBtn', 'ctaMain', 'ctaArrow'], 0.18, 0.42, 14);

  /* ---------- 四档难度 ---------- */
  const pillNames = [];
  for (let i = 0; i < DIFFICULTIES.length; i++) {
    const pr = pillRect(i);
    regImage('pill' + i, pr.x, pr.y, pr.w, pr.h, 'assets/ui/pill.png', { z: 9350, margin: 10, alpha: 1 });
    regLabel('pillLbl' + i, pr.x + pr.w * 0.5, pr.y + pr.h * 0.5 - 0.72 * 17, 17, DIFFICULTIES[i].name, [0.76, 0.82, 0.78], { align: 'center', width: pr.w });
    pillNames.push('pill' + i, 'pillLbl' + i);
  }
  entry(pillNames, 0.24, 0.4, 12);

  /* 动态首波信息 + 难度备注 + 英文难度名 */
  regLabel('blurb', 64, 445, 13.5, '', [0.8, 0.86, 0.82], { alpha: 0.97 });
  regLabel('flavorPrefix', 64, 468, 11.5, '夜班备注', [0.52, 0.68, 0.65], { alpha: 0.95 });
  const slashX = 64 + textW('夜班备注', 11.5) + 7;
  regLabel('flavorSlash', slashX, 468, 11.5, '//', [0.45, 0.58, 0.56], { alpha: 0.8 });
  const flavorX = slashX + textW('//', 11.5) + 8;
  regLabel('flavor', flavorX, 468, 12.5, '', [0.88, 0.75, 0.52], { alpha: 0.95 });
  regLabel('diffEn', 534, 470, 9.5, '', [0.6, 0.78, 0.74], { align: 'right', width: 110, alpha: 0.9 });
  entry(['blurb', 'flavorPrefix', 'flavorSlash', 'flavor', 'diffEn'], 0.26, 0.4, 10);

  /* ---------- 音乐音量 + 静音 ---------- */
  regLabel('volLabel', 64, 509, 14.5, '音乐音量', [0.88, 0.87, 0.8], { alpha: 0.96 });
  /* 音量滑条：纯色 white.png 拼成的硬边实心条（深槽 + 琥珀填充 + 硬边方形滑块 + 径向辉光），
   * 不拉伸任何 bar_* 贴图，边缘保持像素级清晰（与游戏内硬边 HUD 进度条一致）。 */
  regImage('volTrack', L.track.x, L.track.y + 1, L.track.w, 8, 'assets/ui/white.png', { z: 9300, rgb: [0.16, 0.25, 0.25], alpha: 0.95 });
  regImage('volTrackIn', L.track.x + 1, L.track.y + 2, L.track.w - 2, 6, 'assets/ui/white.png', { z: 9301, rgb: [0.035, 0.06, 0.065], alpha: 1 });
  regImage('volFill', L.track.x + 1, L.track.y + 2, 1, 6, 'assets/ui/white.png', { z: 9302, rgb: COL.amber, alpha: 1, visible: false });
  regImage('volFillHi', L.track.x + 1, L.track.y + 2, 1, 1, 'assets/ui/white.png', { z: 9303, rgb: [1.0, 0.92, 0.66], alpha: 0.6, visible: false });
  regImage('volGlow', 0, 0, 44, 44, 'assets/fx/glow_amber.png', { z: 9304, rgb: [1, 0.8, 0.45], alpha: 0 });
  regImage('volKnobFrame', 0, 0, 18, 18, 'assets/ui/white.png', { z: 9306, rgb: [0.022, 0.04, 0.045], alpha: 1 });
  regImage('volKnob', 0, 0, 14, 14, 'assets/ui/white.png', { z: 9307, rgb: [1, 0.95, 0.84], alpha: 1 });
  regLabel('volPct', 390, 509, 14, '70%', [0.96, 0.9, 0.78], { alpha: 0.97 });
  regImage('muteBtn', L.mute.x, L.mute.y, L.mute.w, L.mute.h, 'assets/ui/button_ghost.png', { z: 9400, margin: 12, alpha: 1 });
  regLabel('muteLbl', L.mute.x + L.mute.w * 0.5, L.mute.y + 17 - 0.72 * 13, 13, '静音', COL.cream, { align: 'center', width: L.mute.w });
  entry(['volLabel', 'volTrack', 'volTrackIn', 'volFill', 'volFillHi', 'volGlow', 'volKnobFrame', 'volKnob', 'volPct', 'muteBtn', 'muteLbl'], 0.3, 0.4, 12);

  /* ---------- 操作手册入口 ---------- */
  regImage('manualBtn', L.manual.x, L.manual.y, L.manual.w, L.manual.h, 'assets/ui/button_ghost.png', { z: 9400, margin: 12, alpha: 1 });
  regLabel('manualMain', 86, 559, 16, '操作手册', COL.cream, { bold: true });
  const mSlashX = 86 + textW('操作手册', 16) + 8;
  regLabel('manualSlash', mSlashX, 561, 13, '/', [0.46, 0.58, 0.56], { alpha: 0.85 });
  regLabel('manualSub', mSlashX + textW('/', 13) + 10, 561, 12, '武器 · 怪物 · 掉落', [0.62, 0.72, 0.7], { alpha: 0.92 });
  regImage('manualKeyBg', 492, 559, 26, 22, 'assets/ui/keycap.png', { z: 9420, margin: 8, alpha: 1 });
  regLabel('manualKeyTx', 505, 570 - 0.72 * 11.5, 11.5, 'H', [0.94, 0.89, 0.77], { align: 'center', width: 34 });
  entry(['manualBtn', 'manualMain', 'manualSlash', 'manualSub', 'manualKeyBg', 'manualKeyTx'], 0.36, 0.4, 12);

  /* ---------- 左下轮换夜班提示 ---------- */
  regLabel('tipPrefix', 64, 605, 11.5, '夜班提示', [0.92, 0.72, 0.42], { alpha: 0.95 });
  regLabel('tipText', 136, 604, 12, TIPS.length ? TIPS[0] : '', [0.66, 0.74, 0.72], { alpha: 1 });
  entry(['tipPrefix', 'tipText'], 0.42, 0.4, 10);

  /* ---------- 底部键位提示 ---------- */
  const fk = [];
  const groups = [
    { keys: ['Enter'], label: '开始' },
    { keys: ['←', '→'], label: '难度' },
    { keys: ['H'], label: '手册' },
    { keys: ['M'], label: '静音' },
    { keys: ['Esc'], label: '退出' },
  ];
  let fx = 64;
  for (let gi = 0; gi < groups.length; gi++) {
    const g = groups[gi];
    for (let ki = 0; ki < g.keys.length; ki++) {
      const prefix = 'fk' + gi + '_' + ki;
      const kw = addFooterKey(prefix, fx, g.keys[ki], 12);
      fk.push(prefix + '_bg', prefix + '_tx');
      fx += kw + (ki < g.keys.length - 1 ? 3 : 0);
    }
    regLabel('flabel' + gi, fx + 8, 663.4, 12, g.label, [0.82, 0.86, 0.8], { alpha: 0.96 });
    fk.push('flabel' + gi);
    fx += 8 + textW(g.label, 12) + 20;
  }
  entry(fk, 0.46, 0.4, 8);

  /* ---------- 右上「守夜档案」卡片 ---------- */
  regImage('cardBg', L.card.x, L.card.y, L.card.w, L.card.h, 'assets/ui/panel.png', { z: 9000, margin: 14, alpha: 0.9, rgb: [0.97, 1, 1] });
  regLabel('cardTitle', 1030, 43, 11.5, '守夜档案', [0.56, 0.78, 0.74], { alpha: 0.95, bold: true });
  regLabel('cardSub', 1198, 44, 9.5, '03号仓', [0.5, 0.62, 0.6], { align: 'right', width: 80, alpha: 0.82 });
  regImage('cardRule', 1030, 62, 168, 1, 'assets/ui/white.png', { z: 9001, rgb: [0.42, 0.58, 0.56], alpha: 0.28 });
  regLabel('statLbl0', 1030, 72, 11.5, '当前难度', [0.62, 0.7, 0.68], { alpha: 0.95 });
  regLabel('statVal0', 1198, 69, 15, DIFFICULTIES[S.diff].name, COL.amberHot, { align: 'right', width: 100, bold: true });
  regLabel('statLbl1', 1030, 93, 11.5, '最高分', [0.62, 0.7, 0.68], { alpha: 0.95 });
  regLabel('statVal1', 1198, 90, 15, fmtInt(S.bestScore), COL.cream, { align: 'right', width: 120 });
  regLabel('statLbl2', 1030, 114, 11.5, '最高波次', [0.62, 0.7, 0.68], { alpha: 0.95 });
  regLabel('statVal2', 1198, 111, 15, fmtInt(S.bestWave), COL.cream, { align: 'right', width: 100 });
  entry(['cardBg', 'cardTitle', 'cardSub', 'cardRule', 'statLbl0', 'statVal0', 'statLbl1', 'statVal1', 'statLbl2', 'statVal2'], 0.22, 0.45, 12);

  /* ---------- 右下氛围信息 ---------- */
  const clockText = 'REC · 23:40';
  const clockW = textW(clockText, 11.5);
  const halo = { size: 2, color: [0.015, 0.025, 0.028], alpha: 0.8 };
  regImage('statusDot', 1216 - clockW - 16, 669, 7, 7, 'assets/ui/white.png', { z: 9300, rgb: COL.red, alpha: 0.9 });
  regLabel('statusClock', 1216, 664, 11.5, clockText, [0.9, 0.82, 0.66], { align: 'right', width: 140, alpha: 0.92, outline: halo });
  regLabel('statusBrand', 1216, 683, 9.5, 'NIGHT SHIFT  //  夜间物流园 · 03号仓', [0.6, 0.68, 0.66], { align: 'right', width: 280, alpha: 0.84, outline: halo });
  entry(['statusDot', 'statusClock', 'statusBrand'], 0.34, 0.42, 8);
}

/* ------------------------------------------------------------------ */
/* 状态刷新（只改文本 / 颜色 / 几何 / alpha）                            */
/* ------------------------------------------------------------------ */

function refreshDiff() {
  const d = DIFFICULTIES[S.diff];
  setLabel(R.blurb.id, difficultyBlurbLine(d, S.bestScore));
  setLabel(R.flavor.id, d.blurb);
  setLabel(R.diffEn.id, d.en);
  setLabel(R.statVal0.id, d.name);
}

function refreshPills() {
  for (let i = 0; i < DIFFICULTIES.length; i++) {
    const sel = i === S.diff;
    const hov = i === S.diffHover;
    const imgName = 'pill' + i;
    const img = R[imgName];
    setImageTexture(img.id, sel ? 'assets/ui/pill_on.png' : 'assets/ui/pill.png');
    img.rgb = sel ? (hov ? [1.14, 1.1, 1.02] : [1, 1, 1]) : (hov ? [1.5, 1.36, 1.1] : [1, 1, 1]);
    img.alpha = sel || hov ? 1 : 0.94;
    applyNode(imgName);

    const lblName = 'pillLbl' + i;
    const lbl = R[lblName];
    lbl.rgb = sel ? COL.amberHot : (hov ? COL.amber : [0.76, 0.82, 0.78]);
    lbl.alpha = sel ? 1 : (hov ? 0.98 : 0.82);
    setLabelColor(lbl.id, lbl.rgb);
    applyNode(lblName);
  }
}

function refreshCta() {
  const hov = S.hoverKey === 'cta';
  setImageTexture(R.ctaBtn.id, hov ? 'assets/ui/button_amber_hover.png' : 'assets/ui/button_amber.png');
  R.ctaBtn.rgb = [1, 1, 1];
  R.ctaBtn.alpha = 1;
  applyNode('ctaBtn');
  R.ctaMain.rgb = hov ? [0.075, 0.05, 0.02] : COL.darkText;
  setLabelColor(R.ctaMain.id, R.ctaMain.rgb);
  setLabelColor(R.ctaArrow.id, R.ctaMain.rgb);
}

function refreshMute() {
  const hov = S.hoverKey === 'mute';
  setImageTexture(R.muteBtn.id, hov ? 'assets/ui/button_ghost_hover.png' : 'assets/ui/button_ghost.png');
  R.muteBtn.rgb = S.muted ? (hov ? [1.28, 1.02, 0.74] : [1.16, 0.94, 0.68]) : (hov ? [1.14, 1.08, 0.95] : [1, 1, 1]);
  R.muteBtn.alpha = 1;
  applyNode('muteBtn');
  setLabel(R.muteLbl.id, S.muted ? '已静音' : '静音');
  R.muteLbl.rgb = S.muted ? COL.amberHot : (hov ? COL.cream : [0.85, 0.87, 0.8]);
  setLabelColor(R.muteLbl.id, R.muteLbl.rgb);
  R.muteLbl.alpha = 1;
  applyNode('muteLbl');
}

function refreshVolume() {
  const frac = clamp(S.volume, 0, 1);
  const pct = Math.round(frac * 100);
  const hov = S.hoverKey === 'slider';
  const hot = !S.muted && (hov || S.dragging);
  const innerX = L.track.x + 1;
  const innerY = L.track.y + 2;
  const innerW = L.track.w - 2;
  const fillW = Math.max(1, innerW * frac);
  const fillOn = frac > 0.004;

  const fill = R.volFill;
  fill.visible = fillOn;
  fill.x = innerX;
  fill.y = innerY;
  fill.w = fillW;
  fill.h = 6;
  fill.rgb = S.muted ? [0.38, 0.44, 0.42] : (hot ? [1.0, 0.84, 0.48] : [1.0, 0.76, 0.35]);
  fill.alpha = S.muted ? 0.95 : 1;
  applyNode('volFill');

  const hi = R.volFillHi;
  hi.visible = fillOn;
  hi.x = innerX;
  hi.y = innerY;
  hi.w = fillW;
  hi.h = 1;
  hi.rgb = S.muted ? [0.55, 0.62, 0.6] : [1.0, 0.92, 0.66];
  hi.alpha = S.muted ? 0.35 : 0.62;
  applyNode('volFillHi');

  const kx = L.track.x + L.track.w * frac;
  const frame = R.volKnobFrame;
  frame.x = kx - 9;
  frame.y = L.track.y - 4;
  frame.w = 18;
  frame.h = 18;
  frame.rgb = [0.022, 0.04, 0.045];
  frame.alpha = 1;
  applyNode('volKnobFrame');

  const knob = R.volKnob;
  knob.x = kx - 7;
  knob.y = L.track.y - 2;
  knob.w = 14;
  knob.h = 14;
  knob.rgb = S.muted ? [0.62, 0.66, 0.62] : (hot ? [1.0, 0.98, 0.9] : [0.97, 0.94, 0.84]);
  knob.alpha = 1;
  applyNode('volKnob');

  const glow = R.volGlow;
  glow.x = kx - 22;
  glow.y = L.track.y - 17;
  glow.w = 44;
  glow.h = 44;
  glow.rgb = [1.0, 0.8, 0.45];
  glow.alpha = S.muted ? 0 : (hot ? 0.5 : 0.26);
  applyNode('volGlow');

  setLabel(R.volPct.id, pct + '%');
  R.volPct.rgb = S.muted ? [0.56, 0.62, 0.6] : [0.96, 0.9, 0.78];
  setLabelColor(R.volPct.id, R.volPct.rgb);
  applyNode('volPct');

  refreshMute();
}

function refreshManualBtn() {
  const hov = S.hoverKey === 'manual';
  setImageTexture(R.manualBtn.id, hov ? 'assets/ui/button_ghost_hover.png' : 'assets/ui/button_ghost.png');
  R.manualBtn.rgb = hov ? [1.14, 1.08, 0.94] : [1, 1, 1];
  R.manualBtn.alpha = 1;
  applyNode('manualBtn');
  R.manualMain.rgb = hov ? COL.amberHot : COL.cream;
  setLabelColor(R.manualMain.id, R.manualMain.rgb);
  R.manualSub.rgb = hov ? [0.82, 0.8, 0.68] : [0.62, 0.72, 0.7];
  setLabelColor(R.manualSub.id, R.manualSub.rgb);
  applyNode('manualMain');
  applyNode('manualSub');
}

/* ------------------------------------------------------------------ */
/* 音频 / 音量 / 静音 / 难度                                            */
/* ------------------------------------------------------------------ */

function playMove() {
  if (!S) return;
  if (S.t - S.lastMoveSfx < 0.055) return;
  S.lastMoveSfx = S.t;
  play('menu_move', 0.55);
}

function selectDifficulty(idx, source) {
  const n = DIFFICULTIES.length;
  const i = Math.max(0, Math.min(n - 1, Math.round(idx)));
  if (i === S.diff) return;
  S.diff = i;
  try { global_set('zc.difficulty', i); } catch (e) { /* ignore */ }
  log('[zc-menu] difficulty=' + i);
  refreshDiff();
  refreshPills();
  if (source !== 'init') playMove();
}

function applyVolumePct(pct, logNow) {
  const p = Math.max(0, Math.min(100, Math.round(pct)));
  if (p === S.volumePct) return false;
  S.volumePct = p;
  S.volume = p / 100;
  setVolume(S.volume);
  try { global_set('zc.volume', p); } catch (e) { /* ignore */ }
  refreshVolume();
  if (logNow) {
    S.volLogged = p;
    log('[zc-menu] volume=' + p);
  }
  return true;
}

function volumeFromX(x) {
  const frac = clamp((x - L.track.x) / L.track.w, 0, 1);
  return Math.round(frac * 100);
}

function stepVolume(delta) {
  const before = S.volumePct;
  applyVolumePct(before + delta, true);
}

function toggleMute() {
  if (!S) return;
  S.muted = setMuted(!S.muted);
  try { global_set('zc.mute', S.muted ? 1 : 0); } catch (e) { /* ignore */ }
  log('[zc-menu] mute=' + (S.muted ? 1 : 0));
  refreshVolume();
  play('menu_move', 0.5);
}

/* ------------------------------------------------------------------ */
/* 手册 / 开始 / 退出                                                   */
/* ------------------------------------------------------------------ */

function openManual() {
  if (!S || S.manualOpen || S.leaving) return;
  S.manualOpen = true;
  S.dragging = false;
  S.hoverKey = '';
  S.diffHover = -1;
  refreshCta();
  refreshPills();
  refreshVolume();
  refreshManualBtn();
  S.manual.show();
  play('menu_manual', 0.9);
  log('[zc-menu] manual open');
}

function closeManual() {
  if (!S || !S.manualOpen) return;
  S.manualOpen = false;
  S.manual.hide();
  play('menu_manual', 0.9);
  log('[zc-menu] manual close');
  if (S.pointerX !== undefined && S.pointerY !== undefined) updateHover(S.pointerX, S.pointerY);
}

function startGame() {
  if (!S || S.leaving || S.manualOpen) return;
  S.leaving = true;
  S.dragging = false;
  play('menu_start', 1.0);
  try { global_set('zc.difficulty', S.diff); } catch (e) { /* ignore */ }
  log('[zc-menu] start difficulty=' + S.diff);
  let path = 'game.scn';
  try {
    const d = scene_dir();
    if (d) path = (d.charAt(d.length - 1) === '/' ? d : d + '/') + 'game.scn';
  } catch (e) { path = 'game.scn'; }
  director_load_scene(path);
}

function quitMenu() {
  if (!S || S.leaving) return;
  S.leaving = true;
  log('[zc-menu] quit');
  quit();
}

/* ------------------------------------------------------------------ */
/* 悬停与指针                                                           */
/* ------------------------------------------------------------------ */

function hitKeyAt(x, y) {
  if (inRect(x, y, L.cta)) return 'cta';
  for (let i = 0; i < DIFFICULTIES.length; i++) {
    if (inRect(x, y, pillRect(i))) return 'pill' + i;
  }
  if (inRect(x, y, SLIDER_HIT)) return 'slider';
  if (inRect(x, y, L.mute)) return 'mute';
  if (inRect(x, y, L.manual)) return 'manual';
  return '';
}

function updateHover(x, y) {
  if (!S) return;
  const key = hitKeyAt(x, y);
  if (key === S.hoverKey) return;
  S.hoverKey = key;
  S.diffHover = key.indexOf('pill') === 0 ? parseInt(key.slice(4), 10) : -1;
  refreshCta();
  refreshPills();
  refreshVolume();
  refreshManualBtn();
  if (key && key !== 'slider') playMove();
}

function updateHoverAnim(dt) {
  if (!introDone) return;
  const ctaHov = S.hoverKey === 'cta';
  const targetOff = ctaHov ? 3 : 0;
  const targetArrow = ctaHov ? 7 : 0;
  let changed = false;
  if (Math.abs(S.ctaOff - targetOff) > 0.02) {
    S.ctaOff += (targetOff - S.ctaOff) * Math.min(1, dt * 16);
    changed = true;
  } else if (S.ctaOff !== targetOff) {
    S.ctaOff = targetOff;
    changed = true;
  }
  if (Math.abs(S.ctaArrow - targetArrow) > 0.02) {
    S.ctaArrow += (targetArrow - S.ctaArrow) * Math.min(1, dt * 16);
    changed = true;
  } else if (S.ctaArrow !== targetArrow) {
    S.ctaArrow = targetArrow;
    changed = true;
  }
  if (!changed) return;
  R.ctaBtn.x = L.cta.x + S.ctaOff;
  R.ctaMain.x = L.cta.x + 36 + S.ctaOff;
  R.ctaArrow.x = L.cta.x + L.cta.w - 32 - 60 + S.ctaOff + S.ctaArrow;
  applyNode('ctaBtn');
  applyNode('ctaMain');
  applyNode('ctaArrow');
}

/* ------------------------------------------------------------------ */
/* 主菜单提示轮换                                                       */
/* ------------------------------------------------------------------ */

function updateTip(dt) {
  if (!TIPS.length) return;
  S.tipTimer += dt;
  const period = 7.0;
  if (S.tipTimer >= period) {
    S.tipTimer -= period;
    S.tipIdx = (S.tipIdx + 1) % TIPS.length;
    setLabel(R.tipText.id, TIPS[S.tipIdx]);
  }
  let fade = 1;
  if (S.tipTimer < 0.3) fade = S.tipTimer / 0.3;
  else if (S.tipTimer > period - 0.45) fade = Math.max(0, (period - S.tipTimer) / 0.45);
  R.tipText.alpha = fade;
  applyNode('tipText');
}

/* ------------------------------------------------------------------ */
/* 存储读取                                                             */
/* ------------------------------------------------------------------ */

function readBest(key) {
  try {
    if (typeof storage === 'undefined' || !storage || typeof storage.get !== 'function') return 0;
    const raw = storage.get(key);
    const n = parseFloat(raw);
    return isFinite(n) && n > 0 ? Math.round(n) : 0;
  } catch (e) {
    return 0;
  }
}

function envText(name) {
  try {
    const v = env(name);
    if (v === undefined || v === null) return '';
    return String(v);
  } catch (e) {
    return '';
  }
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                             */
/* ------------------------------------------------------------------ */

export default function boot() {
  function on_start() {
    for (const k in R) delete R[k];
    E.length = 0;
    introDone = false;

    /* ---- 音频：先读已保存状态，再应用 env 覆盖 ---- */
    initAudio();
    let volume = getVolume();
    let muted = isMuted();
    const envVol = envText('MAQUE_ZC_VOLUME');
    if (envVol.length > 0) {
      const v = parseFloat(envVol);
      if (isFinite(v)) {
        setVolume(Math.max(0, Math.min(100, Math.round(v))) / 100);
      }
    }
    if (envText('MAQUE_ZC_MUTE') === '1') setMuted(true);
    volume = getVolume();
    muted = isMuted();
    const volumePct = Math.round(volume * 100);

    /* ---- 难度：global（上次选择）→ env 覆盖 → 默认进阶 ---- */
    let diff = 1;
    try {
      if (global_has('zc.difficulty')) {
        const gd = Math.round(global_get('zc.difficulty'));
        if (gd >= 0 && gd < DIFFICULTIES.length) diff = gd;
      }
    } catch (e) { /* ignore */ }
    const envDiff = envText('MAQUE_ZC_DIFFICULTY');
    if (envDiff.length > 0) {
      const dv = parseFloat(envDiff);
      if (isFinite(dv)) diff = Math.max(0, Math.min(DIFFICULTIES.length - 1, Math.round(dv)));
    }
    try { global_set('zc.difficulty', diff); } catch (e) { /* ignore */ }

    const bestScore = readBest('zc.bestScore');
    const bestWave = readBest('zc.bestWave');

    S = {
      t: 0,
      bgTime: 0,
      diff,
      volume,
      volumePct,
      muted,
      bestScore,
      bestWave,
      hoverKey: '',
      diffHover: -1,
      dragging: false,
      manualOpen: false,
      leaving: false,
      ctaOff: 0,
      ctaArrow: 0,
      lastMoveSfx: -1,
      volLogged: volumePct,
      tipIdx: 0,
      tipTimer: 0,
      pointerX: undefined,
      pointerY: undefined,
      manual: null,
      bg: { bgId: -1, gradeId: -1, vignetteId: -1, glows: [], beacons: [], chars: [], fog: [] },
    };

    buildBackground();
    buildUi();
    S.manual = createManual();
    refreshDiff();
    refreshPills();
    refreshCta();
    refreshVolume();
    refreshManualBtn();
    updateBg();

    log('[zc-menu] ready difficulty=' + S.diff + ' best=' + S.bestScore + ' wave=' + S.bestWave + ' volume=' + S.volumePct + ' muted=' + (S.muted ? 1 : 0));
    if (envText('MAQUE_ZC_MANUAL') === '1') openManual();
  }

  function update(dt) {
    if (!S) return;
    S.t += dt;
    if (!S.manualOpen) S.bgTime += dt;
    updateBg();
    updateIntro();
    updateHoverAnim(dt);
    if (!S.manualOpen) updateTip(dt);
    if (S.manual) S.manual.update(dt);
  }

  function on_pointer_move(target, x, y) {
    if (!S || S.leaving) return;
    const p = screenPointer(x, y);
    S.pointerX = p.x;
    S.pointerY = p.y;
    if (S.manualOpen) {
      const r = S.manual.pointerMove(p.x, p.y);
      if (r === 'enter') playMove();
      return;
    }
    if (S.dragging) {
      applyVolumePct(volumeFromX(p.x), false);
      return;
    }
    updateHover(p.x, p.y);
  }

  function on_pointer_down(target, x, y) {
    if (!S || S.leaving) return;
    const p = screenPointer(x, y);
    S.pointerX = p.x;
    S.pointerY = p.y;
    if (S.manualOpen) {
      const r = S.manual.pointerDown(p.x, p.y);
      if (r === 'close') closeManual();
      return;
    }
    updateHover(p.x, p.y);
    if (inRect(p.x, p.y, L.cta)) {
      startGame();
      return;
    }
    for (let i = 0; i < DIFFICULTIES.length; i++) {
      if (inRect(p.x, p.y, pillRect(i))) {
        selectDifficulty(i, 'click');
        return;
      }
    }
    if (inRect(p.x, p.y, SLIDER_HIT)) {
      S.dragging = true;
      S.volLogged = S.volumePct;
      applyVolumePct(volumeFromX(p.x), true);
      return;
    }
    if (inRect(p.x, p.y, L.mute)) {
      toggleMute();
      return;
    }
    if (inRect(p.x, p.y, L.manual)) {
      openManual();
      return;
    }
    S.dragging = false;
  }

  function on_pointer_up(target, x, y) {
    if (!S || S.leaving) return;
    if (S.dragging) {
      S.dragging = false;
      refreshVolume();
      if (S.volumePct !== S.volLogged) {
        S.volLogged = S.volumePct;
        log('[zc-menu] volume=' + S.volumePct);
      }
    }
  }

  function on_key_down(target, k) {
    if (!S || S.leaving) return;
    if (S.manualOpen) {
      if (k === KEY.H || k === KEY.ESC || k === KEY.ENTER || k === KEY.SPACE) closeManual();
      return;
    }
    if (k === KEY.ENTER || k === KEY.SPACE) {
      startGame();
      return;
    }
    if (k === KEY.LEFT || k === KEY.A) {
      selectDifficulty((S.diff + DIFFICULTIES.length - 1) % DIFFICULTIES.length, 'key');
      return;
    }
    if (k === KEY.RIGHT || k === KEY.D) {
      selectDifficulty((S.diff + 1) % DIFFICULTIES.length, 'key');
      return;
    }
    if (k >= DIGIT_1 && k <= DIGIT_4) {
      selectDifficulty(k - DIGIT_1, 'key');
      return;
    }
    if (k === KEY.H) {
      openManual();
      return;
    }
    if (k === KEY.M) {
      toggleMute();
      return;
    }
    if (k === KEY.UP) {
      stepVolume(5);
      return;
    }
    if (k === KEY.DOWN) {
      stepVolume(-5);
      return;
    }
    if (k === KEY.ESC) {
      quitMenu();
      return;
    }
  }

  function on_destroy() {
    S = null;
    for (const k in R) delete R[k];
    E.length = 0;
    introDone = false;
  }

  return { on_start, update, on_pointer_move, on_pointer_down, on_pointer_up, on_key_down, on_destroy };
}
