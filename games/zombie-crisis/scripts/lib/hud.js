/* 《僵尸危机》HUD / 暂停 / 结算 覆盖层。
 * 全部节点在 build() 一次创建；update() 只改文本/颜色/位置/显隐。
 * 层级：世界标签 z=10..90（layer1 底 100+）< HUD 面板 ui.Image z=8800..9500 <
 *       HUD 标签 z=10000+（引擎 10100+）< 覆盖层 ui.Image z=20000+ < 覆盖层标签 z=21000+。
 */
import {
  label, setLabel, setLabelColor, setLabelAlpha, setActive, setNodesActive,
  image, setImageRect, setImageColor, setImageTexture, setImageZ,
  hudRect, setHudRect, hudBar, updateHudBar,
  pointInRect, clamp, formatInt, formatClock,
} from './ui.js';
import {
  WEAPONS, WEAPON_BY_ID, BUFFS, BUFF_BY_ID, COLORS as C, VIEW,
} from '../data.js';
import { dirIndex } from './mathx.js';

const W = VIEW.w, H = VIEW.h;

function setTextIf(cache, key, id, text) {
  if (cache[key] === text) return;
  cache[key] = text;
  setLabel(id, text);
}

function setAlphaIf(cache, key, id, a) {
  const q = Math.round(a * 100) / 100;
  if (cache[key] === q) return;
  cache[key] = q;
  setActive(id, q > 0.01 ? 1 : 0);
  setLabelAlpha(id, q);
}

function setImgAlphaIf(cache, key, id, a) {
  const q = Math.round(a * 100) / 100;
  if (cache[key] === q) return;
  cache[key] = q;
  setActive(id, q > 0.01 ? 1 : 0);
  setImageColor(id, null, q);
}

const MINIMAP = { x: 1102, y: 590, w: 152, h: 101.33 };

export function createHud() {
  const h = {
    built: false, n: {}, caches: {}, buttons: [], overButtons: [], miniDots: [], miniPickupDots: [],
    lastMiniFrame: -99,
  };
  const n = h.n;
  const cache = {};

  h.build = function build(S) {
    if (h.built) return;
    h.built = true;

    /* ---------- 屏幕边缘暗角 / 受击红晕 ---------- */
    n.vignette = image(0, 0, W, H, 'assets/ui/vignette.png', { z: 8800, alpha: 0.42 });
    n.damageVignette = image(0, 0, W, H, 'assets/ui/vignette_red.png', { z: 8810, alpha: 0 });
    setActive(n.damageVignette, 0);

    /* ---------- 左上：波次（缩小为约 1/2 面积，更紧凑） ---------- */
    n.tlPanel = image(12, 10, 186, 64, 'assets/ui/panel.png', { margin: 10, z: 9000 });
    n.kicker = label(22, 15, 8.5, '夜间物流园 · 03号仓', C.tealDim, { z: 10000 });
    n.wave = label(22, 25, 16, '第 01 波', C.cream, { bold: true, shadow: 1, z: 10001 });
    n.diffBg = image(144, 25, 44, 17, 'assets/ui/pill_on.png', { margin: 8, z: 9005 });
    n.diff = label(166, 27, 9, '进阶', C.amberHot, { align: 'center', width: 46, z: 10002 });
    n.remain = label(22, 45, 9, '剩余 000/000', C.cream, { z: 10001, alpha: 0.92 });
    n.kills = label(190, 45, 8.5, '击杀 0', C.dim, { align: 'right', width: 76, z: 10001 });
    n.waveBar = hudBar(22, 60, 132, 4.5, C.amber, { z: 9010 });
    n.wavePct = label(190, 57, 8, '0%', C.amber, { align: 'right', width: 38, z: 10001 });

    /* ---------- 中上：倒计时 / 首领 ---------- */
    n.topPill = image(556, 14, 168, 30, 'assets/ui/panel.png', { margin: 14, z: 9000 });
    n.phaseText = label(640, 20, 12.5, '准备迎击 00:02.0', C.amberHot, { align: 'center', width: 160, z: 10005 });
    n.bossName = label(640, 48, 12, '', C.red, { align: 'center', width: 360, outline: 1, z: 10005 });
    n.bossBar = hudBar(460, 66, 360, 10, C.red, { z: 9010 });
    setNodesActive([n.bossName, n.bossBar.bg, n.bossBar.fill], false);

    /* ---------- 右上：积分（缩小为约 1/2 面积） ---------- */
    n.trPanel = image(1082, 10, 186, 62, 'assets/ui/panel.png', { margin: 10, z: 9000 });
    n.scoreCap = label(1258, 15, 8.5, '生存积分', C.tealDim, { align: 'right', width: 168, z: 10000 });
    n.score = label(1258, 24, 19, '0', C.amberHot, { align: 'right', width: 168, bold: true, shadow: 1, z: 10001 });
    n.combo = label(1258, 46, 9, '连杀 0 · x1.0', C.amber, { align: 'right', width: 168, z: 10001 });
    n.bestRow = label(1258, 58, 8.5, '最高 0', C.dim, { align: 'right', width: 168, z: 10001 });

    /* ---------- 左下：生命 / 闪避（缩小为约 1/2 面积） ---------- */
    n.vitalsPanel = image(12, 604, 294, 38, 'assets/ui/panel.png', { margin: 10, z: 9000 });
    n.portraitBg = image(17, 609, 28, 28, 'assets/ui/panel_light.png', { margin: 6, z: 9008 });
    n.portrait = image(18, 610, 26, 26, 'assets/characters/portrait_survivor.png', { z: 9020 });
    n.hpCap = label(50, 608, 8, '生命', C.tealDim, { z: 10000 });
    n.hpNum = label(50, 618, 15, '100', C.cream, { bold: true, shadow: 1, z: 10001 });
    n.hpMax = label(82, 623, 8, '/100', C.dim, { z: 10001 });
    n.hpBar = hudBar(110, 618, 74, 5.5, C.green, { z: 9012 });
    n.hpState = label(110, 627, 8, '', C.teal, { z: 10001 });
    n.dashCap = label(194, 608, 8, '闪避', C.tealDim, { z: 10000 });
    n.dashBar = hudBar(194, 621, 100, 4.5, C.teal, { z: 9012 });
    n.dashState = label(298, 608, 8, '就绪', C.teal, { align: 'right', width: 42, z: 10001 });

    /* ---------- 左下：武器卡（7 槽位紧凑排版） ---------- */
    n.weaponPanel = image(12, 646, 294, 62, 'assets/ui/panel.png', { margin: 10, z: 9000 });
    n.weaponIcon = image(20, 653, 52, 23, 'assets/items/icon_pistol.png', { z: 9020 });
    n.weaponName = label(78, 650, 12.5, '守夜手枪', C.cream, { bold: true, z: 10001 });
    n.weaponEn = label(78, 664, 7.5, 'NIGHT WATCH', C.tealDim, { z: 10001 });
    n.weaponDesc = label(78, 674, 7.8, '无限弹药 · 稳定单发', C.dim, { z: 10001 });
    n.ammoNum = label(298, 650, 18, '∞', C.amberHot, { align: 'right', width: 88, bold: true, shadow: 1, z: 10002 });
    n.ammoCap = label(298, 672, 8, '无限弹药', C.dim, { align: 'right', width: 88, z: 10001 });
    n.slotBgs = [];
    n.slotLabels = [];
    for (let i = 0; i < WEAPONS.length; i++) {
      const x = 18 + i * 40.5;
      n.slotBgs.push(image(x, 689, 38.5, 15, 'assets/ui/slot.png', { margin: 4, z: 9012 }));
      n.slotLabels.push(label(x + 19.25, 691.5, 7.6, '', C.dim, { align: 'center', width: 37, z: 10003 }));
    }

    /* ---------- 底部中：增益 chips ---------- */
    n.buffChips = [];
    for (let i = 0; i < BUFFS.length; i++) {
      const x = 316 + i * 76;
      const bg = image(x, 682, 72, 24, 'assets/ui/panel_light.png', { margin: 8, z: 9005, alpha: 0.94 });
      const ic = image(x + 5, 686, 16, 16, BUFFS[i].icon, { z: 9020 });
      const lb = label(x + 24, 688, 10, '', BUFFS[i].color, { z: 10003, width: 44 });
      setNodesActive([bg, ic, lb], false);
      n.buffChips.push({ id: BUFFS[i].id, bg, ic, lb });
    }

    /* ---------- 右下：小地图 ---------- */
    n.miniPanel = image(1092, 580, 172, 124, 'assets/ui/panel.png', { margin: 14, z: 9000 });
    n.miniMap = image(MINIMAP.x, MINIMAP.y, MINIMAP.w, MINIMAP.h, 'assets/map/minimap_world.png', { z: 9010 });
    n.miniHint = label(1264, 562, 10, 'WASD 移动 · 左键射击 · 空格闪避 · 1–7 切枪', C.dim, { align: 'right', width: 300, z: 10000 });
    // 小地图点位（ui.Image 白点 + modulate，层 layer1）
    n.miniWalls = [];
    n.miniPlayer = image(MINIMAP.x, MINIMAP.y, 6, 6, 'assets/ui/white.png', { z: 9023, rgb: [0.42, 1.0, 0.76], alpha: 1 });
    n.miniPickupDots = [];
    for (let i = 0; i < 28; i++) {
      n.miniPickupDots.push(image(MINIMAP.x, MINIMAP.y, 3, 3, 'assets/ui/white.png', { z: 9021, rgb: [1.0, 0.8, 0.36], alpha: 0.95, active: false }));
    }
    n.miniDots = [];
    for (let i = 0; i < 96; i++) {
      n.miniDots.push(image(MINIMAP.x, MINIMAP.y, 3, 3, 'assets/ui/white.png', { z: 9022, rgb: [1.0, 0.4, 0.3], alpha: 0.95, active: false }));
    }

    /* ---------- 准星 ---------- */
    n.crosshair = image(620, 340, 34, 34, 'assets/ui/crosshair.png', { z: 9500, active: false });

    /* ---------- 波次横幅 ---------- */
    n.bannerStrips = [
      image(470, 120, 340, 7, 'assets/ui/hazard_strip.png', { z: 9040, alpha: 0, active: false }),
      image(470, 194, 340, 7, 'assets/ui/hazard_strip.png', { z: 9040, alpha: 0, active: false }),
    ];
    n.bannerTitle = label(640, 134, 38, '', C.cream, { align: 'center', width: 900, bold: true, outline: 3, shadow: { dx: 0, dy: 3, color: [0, 0, 0], alpha: 0.75 }, z: 10060, active: false });
    n.bannerSub = label(640, 178, 13.5, '', C.amberHot, { align: 'center', width: 900, outline: 1, z: 10060, active: false });
    setNodesActive([n.bannerTitle, n.bannerSub], false);

    /* ---------- Toast ---------- */
    n.toastBg = image(430, 228, 420, 34, 'assets/ui/panel.png', { margin: 14, z: 9030, active: false });
    n.toast = label(640, 236, 12.5, '', C.cream, { align: 'center', width: 400, z: 10040, active: false });

    /* ---------- 暂停覆盖层 ---------- */
    n.pauseDim = image(0, 0, W, H, 'assets/ui/white.png', { z: 20000, rgb: [0.012, 0.02, 0.022], alpha: 0.74, active: false });
    n.pausePanel = image(350, 78, 580, 564, 'assets/ui/panel.png', { margin: 14, z: 20010, active: false });
    n.pauseKicker = label(640, 104, 12, 'PAUSED // 战斗帮助', C.tealDim, { align: 'center', width: 500, z: 21000, active: false });
    n.pauseTitle = label(640, 124, 36, '战斗暂停', C.cream, { align: 'center', width: 500, bold: true, shadow: 2, z: 21001, active: false });
    n.pauseStrip = image(510, 176, 260, 8, 'assets/ui/hazard_strip.png', { z: 20015, alpha: 0.8, active: false });
    n.pauseSub = label(640, 192, 13, '尸潮暂时停步。整理弹药，再撑一波。', C.dim, { align: 'center', width: 500, z: 21001, active: false });
    n.pauseLabels = [];
    const pauseRows = [
      ['WASD / 方向键', '移动'],
      ['鼠标', '瞄准 · 左键射击'],
      ['空格', '闪避（短暂无敌）'],
      ['1 – 5 / 滚轮', '切换武器'],
      ['P / Esc / Enter', '暂停 / 继续'],
      ['R', '重新开始'],
      ['B', '返回主页'],
    ];
    for (let i = 0; i < pauseRows.length; i++) {
      const y = 228 + i * 26;
      n.pauseLabels.push(label(396, y, 13, pauseRows[i][0], C.amber, { z: 21001, active: false }));
      n.pauseLabels.push(label(510, y, 13, pauseRows[i][1], C.cream, { z: 21001, active: false }));
    }
    n.pauseTipsTitle = label(680, 228, 12, '生存要点', C.teal, { z: 21001, active: false });
    const tips = [
      '霰弹枪：9 弹丸，强力击退怪群',
      '重机枪：每发贯穿至多 2 名敌人',
      '火箭筒：炸穿带警示条的仓库薄墙',
      '靠近掉落物会自动吸附拾取',
      '击杀 4 / 9 / 15 / 22 解锁武器',
      '第 5 / 10 / 15 波首领「猩红狂王」',
      '被围住就闪避，别硬吃伤害',
    ];
    for (let i = 0; i < tips.length; i++) {
      n.pauseLabels.push(label(680, 252 + i * 24, 12, '· ' + tips[i], C.dim, { z: 21001, active: false }));
    }

    /* ---------- 结算覆盖层 ---------- */
    n.overDim = image(0, 0, W, H, 'assets/ui/white.png', { z: 20000, rgb: [0.02, 0.025, 0.025], alpha: 0.78, active: false });
    n.overRed = image(0, 0, W, H, 'assets/ui/vignette_red.png', { z: 20001, alpha: 0.42, active: false });
    n.overPanel = image(310, 76, 660, 568, 'assets/ui/panel.png', { margin: 14, z: 20010, active: false });
    n.overKicker = label(640, 102, 12, 'SIGNAL LOST // 生存终止', C.red, { align: 'center', width: 520, z: 21000, active: false });
    n.overTitle = label(640, 122, 42, '你被尸潮吞没了', C.cream, { align: 'center', width: 600, bold: true, outline: 2, shadow: 2, z: 21002, active: false });
    n.overSub = label(640, 178, 13, '下一夜，把灯再点亮。', C.dim, { align: 'center', width: 500, z: 21001, active: false });
    n.overStrip = image(510, 204, 260, 8, 'assets/ui/hazard_strip.png', { z: 20015, alpha: 0.8, active: false });
    n.overLabels = [];
    const overStatic = [
      [370, 238, '生存波次', C.tealDim, 12],
      [690, 238, '生存时间', C.tealDim, 12],
      [370, 320, '击杀感染体', C.tealDim, 12],
      [690, 320, '最终积分', C.tealDim, 12],
    ];
    for (const [x, y, text, col, size] of overStatic) {
      n.overLabels.push(label(x, y, size, text, col, { z: 21001, active: false }));
    }
    n.overWave = label(370, 256, 32, '第 1 波', C.amberHot, { bold: true, shadow: 2, z: 21002, active: false });
    n.overTime = label(690, 256, 32, '00:00', C.cream, { bold: true, shadow: 2, z: 21002, active: false });
    n.overKills = label(370, 338, 32, '0', C.cream, { bold: true, shadow: 2, z: 21002, active: false });
    n.overScore = label(690, 338, 32, '0', C.amberHot, { bold: true, shadow: 2, z: 21002, active: false });
    n.overBest = label(640, 404, 13, '', C.dim, { align: 'center', width: 560, z: 21001, active: false });
    n.overRecord = label(640, 432, 14, '', C.amber, { align: 'center', width: 520, z: 21002, active: false });
    for (const id of [n.overWave, n.overTime, n.overKills, n.overScore, n.overBest, n.overRecord]) n.overLabels.push(id);

    /* ---------- 按钮（暂停 + 结算） ---------- */
    h.buttons = [
      { id: 'resume', x: 410, y: 440, w: 460, h: 48, label: '继续战斗  [P / Esc]', kind: 'amber' },
      { id: 'restart_pause', x: 410, y: 496, w: 460, h: 44, label: '重新开始  [R]', kind: 'ghost' },
      { id: 'home_pause', x: 410, y: 548, w: 460, h: 44, label: '返回主页  [B]', kind: 'ghost' },
    ];
    h.overButtons = [
      { id: 'again', x: 420, y: 470, w: 440, h: 48, label: '再来一次  [R / Enter]', kind: 'amber' },
      { id: 'home_over', x: 420, y: 526, w: 440, h: 44, label: '返回主页  [Esc]', kind: 'ghost' },
    ];
    for (const b of h.buttons) {
      b.bg = image(b.x, b.y, b.w, b.h, `assets/ui/button_${b.kind}.png`, { margin: 12, z: 20030, active: false });
      b.lb = label(b.x + b.w * 0.5, b.y + (b.h - 18) * 0.5, 16, b.label, b.kind === 'amber' ? C.darkText : C.cream, { align: 'center', width: b.w - 40, bold: b.kind === 'amber', z: 21010, active: false });
      b.hover = false;
    }
    for (const b of h.overButtons) {
      b.bg = image(b.x, b.y, b.w, b.h, `assets/ui/button_${b.kind}.png`, { margin: 12, z: 20030, active: false });
      b.lb = label(b.x + b.w * 0.5, b.y + (b.h - 18) * 0.5, 16, b.label, b.kind === 'amber' ? C.darkText : C.cream, { align: 'center', width: b.w - 40, bold: b.kind === 'amber', z: 21010, active: false });
      b.hover = false;
    }
    h.pauseNodes = [
      n.pauseDim, n.pausePanel, n.pauseKicker, n.pauseTitle, n.pauseStrip, n.pauseSub,
      ...n.pauseLabels, n.pauseTipsTitle,
    ];
    h.overNodes = [
      n.overDim, n.overRed, n.overPanel, n.overKicker, n.overTitle, n.overSub, n.overStrip,
      ...n.overLabels,
    ];
    for (const b of [...h.buttons, ...h.overButtons]) h.pauseNodes.push(b.bg, b.lb);
    for (const b of h.overButtons) h.overNodes.push(b.bg, b.lb);
    // overButtons 也在 pauseNodes 中统一隐藏；打开结算时单独显示。
    h.pauseOnly = [n.pauseDim, n.pausePanel, n.pauseKicker, n.pauseTitle, n.pauseStrip, n.pauseSub, ...n.pauseLabels, n.pauseTipsTitle];
    h.pauseBtns = h.buttons;
    for (const b of h.buttons) h.pauseOnly.push(b.bg, b.lb);
    h.overOnly = [n.overDim, n.overRed, n.overPanel, n.overKicker, n.overTitle, n.overSub, n.overStrip, ...n.overLabels];
    for (const b of h.overButtons) h.overOnly.push(b.bg, b.lb);
    setNodesActive(h.pauseOnly, false);
    setNodesActive(h.overOnly, false);
    h.built = true;
  };

  h.buttonAt = function buttonAt(sx, sy, overlay) {
    const list = overlay === 'pause' ? h.buttons : overlay === 'over' ? h.overButtons : [];
    for (const b of list) {
      if (pointInRect(sx, sy, b.x, b.y, b.w, b.h)) return b.id;
    }
    return null;
  };

  h.update = function update(S, dt) {
    if (!h.built) return;
    const P = S.player;
    const diff = S.diff;
    const now = performanceLikeNow(S);

    /* ---- 受击红晕 / 低血警示 ---- */
    const lowHp = P.hp / P.maxHp < 0.3 && S.overlay === 'play';
    const pulse = lowHp ? 0.16 + 0.12 * Math.sin(S.time * 5.5) : 0;
    const redA = clamp(Math.max(P.hurtFlash * 0.85, pulse), 0, 0.9);
    setImgAlphaIf(cache, 'redA', n.damageVignette, redA);

    /* ---- 左上 ---- */
    setTextIf(cache, 'wave', n.wave, '第 ' + String(S.wave).padStart(2, '0') + ' 波');
    setTextIf(cache, 'diff', n.diff, diff.name);
    const info = S.waveInfo;
    setTextIf(cache, 'remain', n.remain, '剩余 ' + String(info.remaining).padStart(3, '0') + '/' + String(info.total).padStart(3, '0'));
    setTextIf(cache, 'kills', n.kills, '击杀 ' + S.stats.kills);
    const progress = info.total > 0 ? clamp(1 - info.remaining / info.total, 0, 1) : 0;
    const progQ = Math.round(progress * 100);
    if (cache.progress !== progQ) {
      cache.progress = progQ;
      updateHudBar(n.waveBar, progress, C.amber);
      setLabel(n.wavePct, progQ + '%', C.amber);
    }

    /* ---- 中上倒计时 / 首领 ---- */
    let phaseLine = '';
    let phaseCol = C.amberHot;
    if (S.phase === 'prep') {
      phaseLine = '准备迎击  ' + Math.max(0, S.prepT).toFixed(1) + 's';
    } else if (S.phase === 'intermission') {
      phaseLine = '下一波  ' + Math.max(0, S.interT).toFixed(1) + 's';
      phaseCol = C.amber;
    } else if (S.phase === 'wave') {
      phaseLine = S.boss ? '首领战 · 第 ' + String(S.wave).padStart(2, '0') + ' 波' : '第 ' + String(S.wave).padStart(2, '0') + ' 波 · 尸潮中';
      phaseCol = S.boss ? C.red : C.cream;
    } else {
      phaseLine = '生存终止';
      phaseCol = C.red;
    }
    if (cache.phaseLine !== phaseLine) { cache.phaseLine = phaseLine; setLabel(n.phaseText, phaseLine, phaseCol); }
    if (cache.phaseCol !== phaseCol) { cache.phaseCol = phaseCol; setLabelColor(n.phaseText, phaseCol); }

    if (S.boss) {
      setNodesActive([n.bossName, n.bossBar.bg, n.bossBar.fill], true);
      const b = S.boss;
      setTextIf(cache, 'bossName', n.bossName, b.name + '  ' + b.level + '级  ·  猩红狂王');
      const bf = clamp(b.hp / b.maxHp, 0, 1);
      const bq = Math.round(bf * 200);
      if (cache.bossQ !== bq) { cache.bossQ = bq; updateHudBar(n.bossBar, bf, b.enraged ? [1.0, 0.26, 0.2] : C.red); }
    } else if (cache.bossShown) {
      cache.bossShown = false;
      setNodesActive([n.bossName, n.bossBar.bg, n.bossBar.fill], false);
    }
    if (S.boss) cache.bossShown = true;

    /* ---- 右上积分 ---- */
    setTextIf(cache, 'score', n.score, formatInt(S.stats.score));
    setTextIf(cache, 'combo', n.combo, '连杀 ' + S.combo.chain + ' · x' + S.combo.mult.toFixed(1));
    if (cache.comboHot !== (S.combo.chain > 0)) {
      cache.comboHot = S.combo.chain > 0;
      setLabelColor(n.combo, cache.comboHot ? C.amber : C.dim);
    }
    setTextIf(cache, 'bestRow', n.bestRow, '最高 ' + formatInt(Math.max(S.stats.best, S.stats.score)) + ' · ' + Math.max(S.stats.bestWave, S.wave) + '波');

    /* ---- 生命 / 闪避 ---- */
    const hp = Math.max(0, Math.ceil(P.hp));
    setTextIf(cache, 'hpNum', n.hpNum, String(hp));
    setTextIf(cache, 'hpMax', n.hpMax, '/' + P.maxHp);
    const hf = clamp(P.hp / P.maxHp, 0, 1);
    const hpCol = hf > 0.55 ? C.green : hf > 0.3 ? C.amber : C.red;
    const hq = Math.round(hf * 120);
    if (cache.hpQ !== hq || cache.hpColKey !== hpCol[0]) {
      cache.hpQ = hq; cache.hpColKey = hpCol[0];
      updateHudBar(n.hpBar, hf, hpCol);
      setLabelColor(n.hpNum, hpCol === C.green ? C.cream : hpCol);
    }
    let hpState = '';
    if (P.buffs.shield > 0) hpState = '应急护盾 ' + P.buffs.shield.toFixed(1) + 's';
    else if (hf < 0.3) hpState = '生命告急 · 寻找医疗包';
    setTextIf(cache, 'hpState', n.hpState, hpState);
    if (cache.hpStateCol !== (P.buffs.shield > 0 ? 's' : 'l')) {
      cache.hpStateCol = P.buffs.shield > 0 ? 's' : 'l';
      setLabelColor(n.hpState, P.buffs.shield > 0 ? C.teal : C.red);
    }
    const dashFrac = 1 - clamp(P.dashCd / P.dashCooldown, 0, 1);
    const dq = Math.round(dashFrac * 80);
    if (cache.dashQ !== dq) {
      cache.dashQ = dq;
      updateHudBar(n.dashBar, dashFrac, dashFrac >= 1 ? C.teal : C.tealDim);
    }
    const dashTxt = dashFrac >= 1 ? '就绪' : P.dashCd.toFixed(1) + 's';
    setTextIf(cache, 'dashTxt', n.dashState, dashTxt);
    if (cache.dashReady !== (dashFrac >= 1)) {
      cache.dashReady = dashFrac >= 1;
      setLabelColor(n.dashState, cache.dashReady ? C.teal : C.dim);
    }

    /* ---- 武器卡 ---- */
    const def = WEAPON_BY_ID[S.weapons[S.weaponIndex].id];
    const slot = S.weapons[S.weaponIndex];
    const sig = slot.id + ':' + slot.ammo + ':' + slot.owned;
    if (cache.weaponSig !== sig) {
      cache.weaponSig = sig;
      setImageTexture(n.weaponIcon, def.icon);
      setTextIf(cache, 'wname', n.weaponName, def.name);
      setTextIf(cache, 'wen', n.weaponEn, def.en);
      setTextIf(cache, 'wdesc', n.weaponDesc, def.desc);
      if (def.unlimited) {
        setTextIf(cache, 'ammoNum', n.ammoNum, '∞');
        setLabelColor(n.ammoNum, C.amberHot);
        setTextIf(cache, 'ammoCap', n.ammoCap, '无限弹药');
      } else {
        setTextIf(cache, 'ammoNum', n.ammoNum, String(slot.ammo));
        setLabelColor(n.ammoNum, slot.ammo <= 0 ? C.red : slot.ammo / def.maxAmmo < 0.2 ? C.amber : C.amberHot);
        setTextIf(cache, 'ammoCap', n.ammoCap, '/ ' + def.maxAmmo);
      }
    }
    const slotSig = S.weapons.map((w, i) => (w.owned ? '1' : '0') + (w.ammo > 0 || w.unlimited ? 'a' : 'e')).join('') + ':' + S.weaponIndex;
    if (cache.slotSig !== slotSig) {
      cache.slotSig = slotSig;
      for (let i = 0; i < WEAPONS.length; i++) {
        const wd = WEAPONS[i];
        const w = S.weapons[i];
        const active = i === S.weaponIndex;
        setImageTexture(n.slotBgs[i], active ? 'assets/ui/pill_on.png' : 'assets/ui/slot.png');
        setImageColor(n.slotBgs[i], null, w.owned ? 1 : 0.45);
        setLabel(n.slotLabels[i], (i + 1) + ' ' + wd.short, active ? C.amberHot : w.owned ? (w.unlimited || w.ammo > 0 ? C.cream : C.red) : C.faint);
      }
    }
    if (cache.slotSig !== slotSig) cache.slotSig = slotSig;
    // 弹药耗尽时槽位文字需随 ammo 更新：并入 sig
    const ammoSig = S.weapons.map((w) => w.ammo).join(',') + ':' + S.weaponIndex;
    if (cache.ammoSig !== ammoSig) {
      cache.ammoSig = ammoSig;
      for (let i = 0; i < WEAPONS.length; i++) {
        const wd = WEAPONS[i];
        const w = S.weapons[i];
        const active = i === S.weaponIndex;
        setLabel(n.slotLabels[i], (i + 1) + ' ' + wd.short, active ? C.amberHot : w.owned ? (w.unlimited || w.ammo > 0 ? C.cream : C.red) : C.faint);
      }
    }

    /* ---- 增益 chips ---- */
    for (let i = 0; i < BUFFS.length; i++) {
      const b = BUFFS[i];
      const chip = n.buffChips[i];
      const rem = P.buffs[b.id] || 0;
      const show = rem > 0;
      const key = 'buff' + i;
      if (cache[key + 'on'] !== show) {
        cache[key + 'on'] = show;
        setNodesActive([chip.bg, chip.ic, chip.lb], show);
      }
      if (show) {
        const txt = b.short + ' ' + Math.ceil(rem) + 's';
        setTextIf(cache, key + 't', chip.lb, txt);
        const blink = rem < 1.5 && Math.floor(S.time * 8) % 2 === 0;
        setLabelAlpha(chip.lb, blink ? 0.55 : 1);
      }
    }

    /* ---- 小地图（15Hz） ---- */
    if (S.frame - h.lastMiniFrame >= 4 || cache.miniForce) {
      cache.miniForce = false;
      h.lastMiniFrame = S.frame;
      h.updateMinimap(S);
    }

    /* ---- 准星 ---- */
    const showCross = S.overlay === 'play' && S.mouse.visible;
    if (cache.crossOn !== showCross) {
      cache.crossOn = showCross;
      setActive(n.crosshair, showCross);
    }
    if (showCross) {
      const cx = clamp(S.mouse.sx, 6, W - 6), cy = clamp(S.mouse.sy, 6, H - 6);
      const cq = Math.round(cx) + ',' + Math.round(cy);
      if (cache.crossPos !== cq) { cache.crossPos = cq; setImageRect(n.crosshair, cx - 17, cy - 17, 34, 34); }
      const crossTex = S.mouse.overEnemy ? 'assets/ui/crosshair_red.png' : 'assets/ui/crosshair.png';
      if (cache.crossTex !== crossTex) { cache.crossTex = crossTex; setImageTexture(n.crosshair, crossTex); }
    }

    /* ---- 横幅 ---- */
    const bn = S.banner;
    if (bn && bn.t > 0) {
      const k = bn.t / bn.dur;
      const a = k > 0.82 ? (1 - k) / 0.18 : k < 0.16 ? k / 0.16 : 1;
      setActive(n.bannerTitle, true); setActive(n.bannerSub, true);
      setLabel(n.bannerTitle, bn.title, bn.color || C.cream);
      setLabelAlpha(n.bannerTitle, clamp(a, 0, 1));
      setLabel(n.bannerSub, bn.sub || '', bn.subColor || C.amberHot);
      setLabelAlpha(n.bannerSub, clamp(a, 0, 1) * 0.95);
      for (const s of n.bannerStrips) { setActive(s, true); setImageColor(s, null, clamp(a * 0.8, 0, 1)); }
    } else if (cache.bannerOn) {
      cache.bannerOn = false;
      setNodesActive([n.bannerTitle, n.bannerSub, ...n.bannerStrips], false);
    }
    if (bn && bn.t > 0) cache.bannerOn = true;

    /* ---- Toast ---- */
    const ts = S.toast;
    if (ts && ts.t > 0) {
      const a = clamp(ts.t / 0.35, 0, 1);
      setActive(n.toastBg, true); setActive(n.toast, true);
      setImageColor(n.toastBg, null, clamp(0.95 * a, 0, 1));
      setLabel(n.toast, ts.text, ts.color || C.cream);
      setLabelAlpha(n.toast, clamp(a, 0, 1));
      setTextIf(cache, 'toastText', n.toast, ts.text);
    } else if (cache.toastOn) {
      cache.toastOn = false;
      setNodesActive([n.toastBg, n.toast], false);
    }
    if (ts && ts.t > 0) cache.toastOn = true;

    /* ---- 暂停 / 结算覆盖层 ---- */
    const overlay = S.overlay;
    if (cache.overlay !== overlay) {
      cache.overlay = overlay;
      setNodesActive(h.pauseOnly, overlay === 'pause');
      setNodesActive(h.overOnly, overlay === 'over');
    }
    if (overlay === 'pause') {
      h.updateButtons(h.buttons, S.mouse, true);
    } else if (overlay === 'over') {
      h.updateButtons(h.overButtons, S.mouse, false);
      const o = S.overStats;
      setTextIf(cache, 'overWave', n.overWave, '第 ' + o.wave + ' 波');
      setTextIf(cache, 'overTime', n.overTime, formatClock(o.time));
      setTextIf(cache, 'overKills', n.overKills, String(o.kills));
      setTextIf(cache, 'overScore', n.overScore, formatInt(o.score));
      setTextIf(cache, 'overBest', n.overBest, '最高积分  ' + formatInt(o.best) + '    ·    最高波次  第 ' + o.bestWave + ' 波');
      let rec = '';
      if (o.newBest && o.newBestWave) rec = '★ 新纪录：最高积分 + 最高波次';
      else if (o.newBest) rec = '★ 新纪录：最高积分';
      else if (o.newBestWave) rec = '★ 新纪录：最高波次';
      setTextIf(cache, 'overRecord', n.overRecord, rec);
    }
    h.updateHover(S.mouse, overlay);
  };

  h.updateButtons = function updateButtons(list, mouse, isPause) {
    for (const b of list) {
      const hov = pointInRect(mouse.sx, mouse.sy, b.x, b.y, b.w, b.h);
      if (b.hover !== hov) {
        b.hover = hov;
        const hoverTex = b.kind === 'amber' ? 'assets/ui/button_amber_hover.png' : 'assets/ui/button_ghost_hover.png';
        const normalTex = b.kind === 'amber' ? 'assets/ui/button_amber.png' : 'assets/ui/button_ghost.png';
        setImageTexture(b.bg, hov ? hoverTex : normalTex);
      }
    }
  };

  h.updateHover = function updateHover(mouse, overlay) {
    const list = overlay === 'pause' ? h.buttons : overlay === 'over' ? h.overButtons : [];
    for (const b of list) {
      const hov = pointInRect(mouse.sx, mouse.sy, b.x, b.y, b.w, b.h);
      if (b.hover !== hov) {
        b.hover = hov;
        const hoverTex = b.kind === 'amber' ? 'assets/ui/button_amber_hover.png' : 'assets/ui/button_ghost_hover.png';
        const normalTex = b.kind === 'amber' ? 'assets/ui/button_amber.png' : 'assets/ui/button_ghost.png';
        setImageTexture(b.bg, hov ? hoverTex : normalTex);
      }
    }
  };

  h.updateMinimap = function updateMinimap(S) {
    const { x, y, w, h: mh } = MINIMAP;
    const worldW = S.worldW || 9600, worldH = S.worldH || 6400;
    const mapX = (wx) => x + clamp(wx / worldW, 0, 1) * w;
    const mapY = (wy) => y + clamp(wy / worldH, 0, 1) * mh;
    // 玩家
    setImageRect(n.miniPlayer, mapX(S.player.x) - 3, mapY(S.player.y) - 3, 6, 6);
    // 掉落
    for (let i = 0; i < n.miniPickupDots.length; i++) {
      const p = S.pickups[i];
      if (!p) { setActive(n.miniPickupDots[i], 0); continue; }
      setActive(n.miniPickupDots[i], 1);
      setImageRect(n.miniPickupDots[i], mapX(p.x) - 1.5, mapY(p.y) - 1.5, 3, 3);
    }
    // 敌人
    for (let i = 0; i < n.miniDots.length; i++) {
      const e = S.enemies[i];
      if (!e) { setActive(n.miniDots[i], 0); continue; }
      const isBoss = e.def.boss;
      const sz = isBoss ? 6 : e.def.id === 'brute' ? 4.5 : 3;
      setActive(n.miniDots[i], 1);
      setImageRect(n.miniDots[i], mapX(e.x) - sz * 0.5, mapY(e.y) - sz * 0.5, sz, sz);
      if (cache['dotCol' + i] !== e.def.id) {
        cache['dotCol' + i] = e.def.id;
        setImageColor(n.miniDots[i], e.def.boss ? [1.0, 0.15, 0.12] : e.def.color, 0.95);
      }
    }
  };

  return h;
}

function performanceLikeNow(S) {
  return S.time || 0;
}
