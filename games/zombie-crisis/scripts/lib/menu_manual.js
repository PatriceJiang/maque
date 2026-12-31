/* 《僵尸危机》操作手册覆盖层（全屏压暗 + 居中大面板 + 三栏）。
 *
 * 由 menu.js 在 on_start 中调用一次 createManual()：所有节点一次性创建、初始 active=0；
 * 打开/关闭只切换 active 与透明度，不在每帧 spawn/destroy。
 * 手册内容全部从 data.js 派生（WEAPONS / ENEMIES / BUFFS / SUPPLIES / GAME / TIPS），不手抄数值。
 * 坐标统一屏幕左上原点、y 向下（设计分辨率 1280×720）。
 */
import {
  WEAPONS, WEAPON_BY_ID, ENEMIES, BUFFS, SUPPLIES, GAME, TIPS, COLORS,
} from '../data.js';
import {
  label, image, setImageRect, setImageColor, setImageTexture, setLabel, setLabelAlpha,
  setLabelPos, setLabelColor, setActive, pointInRect,
} from './ui.js';

export const MANUAL_PANEL = Object.freeze({ x: 60, y: 24, w: 1160, h: 672 });
const CLOSE_RECT = Object.freeze({ x: 1116, y: 48, w: 68, h: 36 });

const Z = {
  dim: 20000,
  panel: 20100,
  rule: 20200,
  card: 20300,
  deco: 20400,
  icon: 20500,
  keycap: 20600,
  text: 22000,
};

const C = {
  cream: COLORS.cream,
  white: COLORS.white,
  dim: COLORS.dim,
  faint: COLORS.faint,
  amber: COLORS.amber,
  amberHot: COLORS.amberHot,
};
const COL1 = { x: 96, r: 484 };
const COL2 = { x: 512, r: 872 };
const COL3 = { x: 896, r: 1184 };

/* 估算文本宽度（中文按 1em，ASCII/数字按 0.6em，空格 0.34em）。只用于排布与对齐。 */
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

/* 长句排版：优先在“；/：”后断成两行（每行不超过 maxChars 个字符宽），否则退到“，/、”。
 * 手动插 '\n' 只为排版（中文无空格折行容易把“补给间”这类词拆开），文案本身仍原样来自 data.js。 */
function breakLong(text, maxChars) {
  const s = String(text);
  if (s.length <= maxChars) return s;
  const marks = ['；', '：', '，', '、'];
  for (let m = 0; m < marks.length; m++) {
    const mark = marks[m];
    for (let i = 0; i < s.length; i++) {
      if (s.charAt(i) !== mark) continue;
      const left = s.slice(0, i + 1);
      const right = s.slice(i + 1);
      if (left.length <= maxChars && right.length <= maxChars) return left + '\n' + right;
    }
  }
  return s;
}

function easeOutCubic(t) {
  const u = 1 - t;
  return 1 - u * u * u;
}

function pad2(n) {
  return (n < 10 ? '0' : '') + n;
}

/* 打开手册时按 0.24s 淡入上浮；关闭立即隐藏。 */
export function createManual() {
  const M = {
    open: false,
    anim: 0,
    closeHover: false,
    tipIdx: 0,
    tipTimer: 0,
    recs: [],
    refs: {},
  };

  function addLabel(x, y, size, text, rgb, opts = {}) {
    const align = opts.align || 'left';
    const width = opts.width || 360;
    const alpha = opts.alpha === undefined ? 1 : opts.alpha;
    const id = label(x, y, size, text, rgb, {
      z: Z.text,
      align,
      width: opts.width,
      alpha,
      wrap: !!opts.wrap,
      lineSpacing: opts.lineSpacing || 0,
      bold: !!opts.bold,
      outline: opts.outline,
      shadow: opts.shadow,
    });
    let tx = x;
    if (align === 'center') tx = x - width * 0.5;
    else if (align === 'right') tx = x - width;
    const r = { kind: 'label', id, x: tx, y, w: 0, h: 0, alpha, rgb };
    M.recs.push(r);
    return r;
  }

  function addImage(x, y, w, h, tex, opts = {}) {
    const rgb = opts.rgb || [1, 1, 1];
    const alpha = opts.alpha === undefined ? 1 : opts.alpha;
    const id = image(x, y, w, h, tex, {
      z: opts.z === undefined ? Z.icon : opts.z,
      margin: opts.margin,
      rgb,
      alpha,
    });
    const r = { kind: 'image', id, x, y, w, h, alpha, rgb };
    M.recs.push(r);
    return r;
  }

  function addRule(x, y, w, h, rgb, alpha, z) {
    return addImage(x, y, w, h, 'assets/ui/white.png', { z: z === undefined ? Z.rule : z, rgb, alpha });
  }

  function applyRec(r, k, dy) {
    if (r.kind === 'label') {
      setLabelPos(r.id, r.x, r.y + dy);
      setLabelAlpha(r.id, r.alpha * k);
    } else {
      setImageRect(r.id, r.x, r.y + dy, r.w, r.h);
      setImageColor(r.id, r.rgb, r.alpha * k);
    }
  }

  function applyAll(k, dy) {
    for (let i = 0; i < M.recs.length; i++) {
      const r = M.recs[i];
      if (r.kind === 'label') {
        setLabelPos(r.id, r.x, r.y + dy);
        setLabelAlpha(r.id, r.alpha * k);
      } else {
        setImageRect(r.id, r.x, r.y + dy, r.w, r.h);
        setImageColor(r.id, r.rgb, r.alpha * k);
      }
    }
  }

  /* 小节标题：琥珀竖条 + 中文标题 + 英文小字 + 延伸到栏右的细线。 */
  function section(x, right, y, zh, en) {
    addImage(x, y + 5, 3, 13, 'assets/ui/white.png', { z: Z.deco, rgb: C.amber, alpha: 0.95 });
    addLabel(x + 12, y, 16.5, zh, C.cream, { bold: true });
    const tx = x + 12 + textW(zh, 16.5) + 9;
    addLabel(tx, y + 5, 9.5, en, [0.56, 0.7, 0.68], { alpha: 0.82 });
    const lx = tx + textW(en, 9.5) + 10;
    if (lx < right - 16) addRule(lx, y + 10, right - lx, 1, C.teal, 0.15);
  }

  /* 键帽：20px 高，九宫格 keycap.png；12px 亮字 + 加宽内边距，保证 1280×720 下清晰可读。 */
  function keycap(x, y, text, h) {
    const size = 12;
    const w = Math.max(22, Math.round(textW(text, size) + 15));
    addImage(x, y, w, h, 'assets/ui/keycap.png', { z: Z.keycap, margin: 7, alpha: 1 });
    addLabel(x + w * 0.5, y + h * 0.5 - 0.72 * size, size, text, [0.98, 0.94, 0.84], { align: 'center', width: w + 10 });
    return w;
  }

  function drawKeys(x, y, items) {
    let cx = x;
    for (let i = 0; i < items.length; i++) {
      const it = items[i];
      if (it.gap) cx += it.gap;
      if (it.plain) {
        addLabel(cx, y + 10 - 0.72 * 11.5, 11.5, it.plain, [0.6, 0.7, 0.68], { alpha: 0.95 });
        cx += textW(it.plain, 11.5);
      } else {
        cx += keycap(cx, y, it.k, 20) + 0;
      }
    }
    return cx;
  }

  function build() {
    const P = MANUAL_PANEL;

    /* 压暗 + 面板阴影 + 面板 */
    addImage(0, 0, 1280, 720, 'assets/ui/white.png', { z: Z.dim, rgb: [0.012, 0.02, 0.024], alpha: 0.82 });
    addImage(P.x - 4, P.y - 2, P.w + 8, P.h + 4, 'assets/ui/panel.png', { margin: 14, z: Z.panel - 1, rgb: [0, 0, 0], alpha: 0.55 });
    addImage(P.x, P.y, P.w, P.h, 'assets/ui/panel.png', { margin: 14, z: Z.panel, alpha: 1 });

    /* ---------------- 标题栏 ---------------- */
    addImage(96, 51, 4, 28, 'assets/ui/white.png', { z: Z.deco, rgb: C.amber, alpha: 1 });
    addLabel(112, 43, 30, '操作手册', C.cream, { bold: true, shadow: { dx: 2, dy: 2, color: [0, 0, 0], alpha: 0.55 } });
    const enX = 112 + textW('操作手册', 30) + 14;
    addLabel(enX, 57, 11.5, 'FIELD MANUAL', C.amber, { bold: true, alpha: 0.95 });
    /* 合成加粗的大写英文比常规估算宽约 18%，这里按实测留白，避免 “/” 与 M 相碰。 */
    let hx = enX + textW('FIELD MANUAL', 11.5) * 1.18 + 9;
    addLabel(hx, 57, 11.5, '//', [0.5, 0.62, 0.6], { alpha: 0.8 });
    hx += textW('//', 11.5) + 10;
    addLabel(hx, 57, 11.5, '菜单 1–4 直选难度 · ↑↓ 调节音量', [0.62, 0.7, 0.68], { alpha: 0.9 });

    addLabel(1100, 57, 11.5, 'H / Esc 关闭', C.dim, { align: 'right', width: 130, alpha: 0.85 });
    M.refs.closeBtn = addImage(CLOSE_RECT.x, CLOSE_RECT.y, CLOSE_RECT.w, CLOSE_RECT.h, 'assets/ui/button_ghost.png', { margin: 12, z: Z.deco + 10 });
    M.refs.closeLbl = addLabel(CLOSE_RECT.x + CLOSE_RECT.w * 0.5, 65 - 0.72 * 13, 13, '关闭', C.cream, { align: 'center', width: CLOSE_RECT.w });

    addRule(96, 100, 1088, 1, C.teal, 0.22);
    addImage(96, 99, 56, 2, 'assets/ui/white.png', { z: Z.rule + 1, rgb: C.amber, alpha: 0.9 });

    /* ---------------- 左栏：操作 ---------------- */
    section(COL1.x, COL1.r, 112, '操作', 'CONTROLS');
    const ops = [
      { keys: [{ k: 'W' }, { k: 'A', gap: 3 }, { k: 'S', gap: 3 }, { k: 'D', gap: 3 }, { k: '方向键', gap: 6 }], text: '移动' },
      { keys: [{ k: '鼠标' }], text: '瞄准' },
      { keys: [{ k: '左键' }], text: '射击' },
      { keys: [{ k: '空格' }], text: '闪避 · 短暂无敌' },
      { keys: [{ k: '1' }, { plain: '–', gap: 4 }, { k: '7', gap: 4 }, { plain: '/', gap: 5 }, { k: '滚轮', gap: 5 }], text: '切换武器' },
      { keys: [{ k: 'P' }, { plain: '/', gap: 5 }, { k: 'Esc', gap: 5 }], text: '暂停 / 继续' },
      { keys: [{ k: 'H' }], text: '战斗帮助' },
      { keys: [{ k: 'M' }], text: '静音 / 恢复' },
      { keys: [{ k: 'R' }], text: '重新开始' },
      { keys: [{ k: 'Enter' }], text: '开始生存' },
    ];
    for (let i = 0; i < ops.length; i++) {
      const rowY = 142 + i * 22;
      drawKeys(COL1.x, rowY + 1, ops[i].keys);
      addLabel(258, rowY + 2, 12.5, ops[i].text, [0.92, 0.9, 0.83], { alpha: 0.97 });
    }

    /* ---------------- 左栏：掉落与增益 ---------------- */
    section(COL1.x, COL1.r, 376, '掉落与增益', 'DROPS & BUFFS');
    const dropNameX = 126;
    const dropDescX = 190;
    for (let i = 0; i < BUFFS.length; i++) {
      const b = BUFFS[i];
      const rowY = 398 + i * 21;
      addImage(98, rowY + 2, 20, 20, b.icon, { z: Z.icon, alpha: 1 });
      addLabel(dropNameX, rowY + 3, 13, b.name, C.cream, { alpha: 0.96 });
      const durText = String(b.duration) + ' 秒';
      const suffix = b.desc.indexOf(durText) >= 0 ? '' : ' · ' + durText;
      addLabel(dropDescX, rowY + 4, 11.5, b.desc + suffix, [0.67, 0.75, 0.72], { alpha: 0.95 });
    }
    const supplies = [SUPPLIES.ammo, SUPPLIES.medkit];
    for (let i = 0; i < supplies.length; i++) {
      const s = supplies[i];
      const rowY = 525 + i * 21;
      addImage(98, rowY + 2, 20, 20, s.icon, { z: Z.icon, alpha: 1 });
      addLabel(dropNameX, rowY + 3, 13, s.name, C.cream, { alpha: 0.96 });
      addLabel(dropDescX, rowY + 4, 11.5, s.desc, [0.67, 0.75, 0.72], { alpha: 0.95 });
    }
    /* 武器里程碑（击杀数 / 武器名全部来自 data.js） */
    const kills = GAME.killMilestones.map((m) => m.kills).join(' / ');
    const wNames = GAME.killMilestones.map((m) => {
      const w = WEAPON_BY_ID[m.weapon];
      return w ? w.short : m.weapon;
    }).join(' / ');
    addLabel(98, 572, 11.5, '武器里程碑', C.amber, { bold: true, alpha: 0.95 });
    addLabel(184, 571, 11.0, '击杀 ' + kills + ' 依次必掉\n' + wNames, [0.72, 0.79, 0.76], { lineSpacing: 3.5, alpha: 0.96 });
    /* 保底口径与 game.js / combat.js 一致：连续 ammoPityKills 杀未出弹药 → 下次掉落必为弹药；
     * 生命低于 medkitBelowHp 时医疗包权重 +0.24（更易掉落，而非必掉）。 */
    addLabel(98, 613, 11, GAME.ammoPityKills + ' 杀未掉弹药后，下次掉落必为弹药 · 生命低于 ' + GAME.medkitBelowHp + ' 更易掉医疗包', [0.64, 0.72, 0.7], { alpha: 0.96 });

    /* ---------------- 中栏：武器 ---------------- */
    section(COL2.x, COL2.r, 112, '武器', 'WEAPONS');
    for (let i = 0; i < WEAPONS.length; i++) {
      const w = WEAPONS[i];
      const rowY = 140 + i * 67;
      addImage(COL2.x, rowY + 11, 78, 34, w.icon, { z: Z.icon, alpha: 1 });
      addLabel(600, rowY + 2, 13.5, w.name, C.cream, { bold: true });
      addLabel(600 + textW(w.name, 13.5) + 7, rowY + 6, 8.5, w.en, [0.52, 0.65, 0.63], { alpha: 0.85 });
      addLabel(600, rowY + 21, 10.5, w.desc, [0.98, 0.8, 0.52], { alpha: 0.96 });
      addLabel(600, rowY + 36, 10.2, breakLong(w.manual, 24), [0.7, 0.77, 0.74], { wrap: true, width: 272, lineSpacing: 2.5, alpha: 0.95 });
      if (i < WEAPONS.length - 1) addRule(COL2.x, rowY + 63, COL2.r - COL2.x, 1, C.teal, 0.1);
    }
    addLabel(COL2.x, 613, 11, '按 1–7 或滚轮切换 · 首次拾取立即装备 · 靠近自动吸附', [0.62, 0.7, 0.68], { alpha: 0.95 });

    /* ---------------- 右栏：怪物图鉴 ---------------- */
    section(COL3.x, COL3.r, 112, '怪物图鉴', 'BESTIARY');
    let king = null;
    for (let i = 0; i < ENEMIES.length; i++) if (ENEMIES[i].boss) king = ENEMIES[i];
    for (let i = 0; i < ENEMIES.length; i++) {
      const e = ENEMIES[i];
      const rowY = 142 + i * 86;
      addImage(COL3.x, rowY + 7, 10, 10, 'assets/ui/white.png', { z: Z.deco, rgb: e.color, alpha: 0.95 });
      addLabel(912, rowY + 4, 10.5, pad2(i + 1), [0.86, 0.68, 0.4], { alpha: 0.85 });
      addLabel(932, rowY + 1, 15, e.name, C.cream, { bold: true });
      addLabel(932 + textW(e.name, 15) + 8, rowY + 6, 9, e.en, [0.52, 0.65, 0.63], { alpha: 0.85 });
      addLabel(COL3.r, rowY + 4, 10, e.short, e.color, { align: 'right', width: 70, alpha: 0.95 });
      addLabel(932, rowY + 24, 11.5, breakLong(e.desc, 21), [0.68, 0.75, 0.72], { wrap: true, width: 252, lineSpacing: 4, alpha: 0.95 });
    }
    /* 首领波提示卡 */
    addImage(COL3.x, 560, COL3.r - COL3.x, 46, 'assets/ui/panel_light.png', { margin: 14, z: Z.card, alpha: 0.9 });
    const b = GAME.bossEvery;
    addLabel(COL3.x + 14, 566, 11.5, '首领波 · 每 ' + b + ' 波现身一次', C.amber, { bold: true, alpha: 0.96 });
    addLabel(COL3.x + 14, 583, 10.5, '第 ' + b + ' / ' + (b * 2) + ' / ' + (b * 3) + '… 波将出现' + (king ? king.name : '首领'), [0.68, 0.75, 0.72], { alpha: 0.95 });

    /* ---------------- 页脚：夜班提示（轮换 TIPS） ---------------- */
    addRule(96, 636, 1088, 1, C.teal, 0.2);
    addImage(96, 635, 40, 2, 'assets/ui/white.png', { z: Z.rule + 1, rgb: C.amber, alpha: 0.85 });
    addImage(96, 650, 6, 6, 'assets/ui/white.png', { z: Z.deco, rgb: C.amber, alpha: 0.95 });
    addLabel(110, 647, 12, '夜班提示', C.amber, { bold: true, alpha: 0.96 });
    M.refs.tipLabel = addLabel(190, 647, 12, TIPS.length ? TIPS[0] : '', [0.8, 0.84, 0.78], { alpha: 1 });
    M.refs.tipCount = addLabel(1184, 649, 10.5, '', C.faint, { align: 'right', width: 80, alpha: 0.9 });

    /* 初始全部隐藏；open() 时再统一激活。 */
    refreshTip();
    for (let i = 0; i < M.recs.length; i++) setActive(M.recs[i].id, 0);
  }

  function refreshTip() {
    const n = TIPS.length;
    if (!n) return;
    M.tipIdx = ((M.tipIdx % n) + n) % n;
    setLabel(M.refs.tipLabel.id, TIPS[M.tipIdx]);
    setLabel(M.refs.tipCount.id, pad2(M.tipIdx + 1) + ' / ' + pad2(n));
  }

  function setCloseHover(hov) {
    M.closeHover = hov;
    const b = M.refs.closeBtn;
    const l = M.refs.closeLbl;
    setImageTexture(b.id, hov ? 'assets/ui/button_ghost_hover.png' : 'assets/ui/button_ghost.png');
    b.rgb = hov ? [1.16, 1.09, 0.92] : [1, 1, 1];
    b.alpha = 1;
    setLabelColor(l.id, hov ? C.amberHot : C.cream);
    l.rgb = hov ? C.amberHot : C.cream;
    l.alpha = 1;
    if (M.anim >= 1) {
      applyRec(b, 1, 0);
      applyRec(l, 1, 0);
    }
  }

  function show() {
    if (M.open) return;
    M.open = true;
    M.anim = 0;
    M.tipTimer = 0.32;
    M.closeHover = false;
    setCloseHover(false);
    refreshTip();
    for (let i = 0; i < M.recs.length; i++) setActive(M.recs[i].id, 1);
    applyAll(0, 10);
  }

  function hide() {
    if (!M.open) return;
    M.open = false;
    for (let i = 0; i < M.recs.length; i++) setActive(M.recs[i].id, 0);
  }

  function update(dt) {
    if (!M.open) return;
    /* 页脚提示轮换 + 淡入淡出 */
    M.tipTimer += dt;
    const period = 6.0;
    if (M.tipTimer >= period) {
      M.tipTimer -= period;
      M.tipIdx = (M.tipIdx + 1) % Math.max(1, TIPS.length);
      refreshTip();
    }
    let fade = 1;
    if (M.tipTimer < 0.3) fade = M.tipTimer / 0.3;
    else if (M.tipTimer > period - 0.45) fade = Math.max(0, (period - M.tipTimer) / 0.45);
    M.refs.tipLabel.alpha = fade;
    if (M.anim < 1) {
      M.anim = Math.min(1, M.anim + dt / 0.24);
      const e = easeOutCubic(M.anim);
      applyAll(e, 10 * (1 - e));
      if (M.anim >= 1) applyAll(1, 0);
    } else {
      setLabelAlpha(M.refs.tipLabel.id, fade);
    }
  }

  function pointerMove(x, y) {
    if (!M.open) return '';
    const hov = pointInRect(x, y, CLOSE_RECT.x, CLOSE_RECT.y, CLOSE_RECT.w, CLOSE_RECT.h);
    if (hov !== M.closeHover) {
      setCloseHover(hov);
      return hov ? 'enter' : 'leave';
    }
    return '';
  }

  /** 返回 'close'（关闭按钮 / 面板外空白）或 'inside'。 */
  function pointerDown(x, y) {
    if (!M.open) return 'none';
    if (pointInRect(x, y, CLOSE_RECT.x, CLOSE_RECT.y, CLOSE_RECT.w, CLOSE_RECT.h)) return 'close';
    if (!pointInRect(x, y, MANUAL_PANEL.x, MANUAL_PANEL.y, MANUAL_PANEL.w, MANUAL_PANEL.h)) return 'close';
    return 'inside';
  }

  build();

  return {
    show,
    hide,
    update,
    pointerMove,
    pointerDown,
    isOpen() { return M.open; },
  };
}
