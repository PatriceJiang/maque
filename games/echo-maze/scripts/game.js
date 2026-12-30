/* 回声盲道 · 对局（game.scn 唯一脚本）。
 *
 * 玩法：全黑画面 + 极简状态；WASD 移动、Q/E 转向；按住空格/鼠标左键蓄力，松开敲击。
 * 每次敲击调用 computeEchoes() 按迷宫几何与墙面材质求解回声，再用 audio_play_pcm 的样本级延迟 +
 * audio_set_spatial(panning=2 HRTF-lite) 实时排程。找到出口（或先找钥匙再找出口）后，
 * 黑幕淡出、镜头升起，完整渲染 3D 迷宫、轨迹与玩家化身。
 *
 * 测试钩子（不跳过规则）：
 *   MAQUE_ECHO_BOT=1    自动用 BFS 寻路 + 轻/中/重敲击循环走完本关
 *   MAQUE_ECHO_MUTE=1   首帧静音（M 可切换）
 *   MAQUE_ECHO_LEVEL=n  直接指定关卡（覆盖 global 'echo.level'）
 */
import {
  META, WORLD, PLAYER, CANE, GRADE, AUDIO, MATERIALS, LEVELS, COLORS, ASSETS,
} from './gen/config.js';
import {
  TAU, clamp, lerp, smoothstep, wrapAngle, yawForDir, forwardFromYaw, cellOf, cellKey,
  gridToWorld, findPath, moveStep, zoneOfPower, gradeFor, formatTime,
} from './lib/maze-model.js';
import { createEchoAudio } from './lib/echo-audio.js';
import { createHelpOverlay } from './lib/help.js';
import {
  label, labelCentered, labelRight, setLabelText, setLabelColorAlpha, setNodeActive, setNodesActive,
  sprite, setSpriteRect, setSpriteColor, setSpriteOpacity, setSpriteTexture, pointInRect,
  setLabelPos, dot, setDot,
} from './lib/ui.js';

const KEY = {
  ESC: 1, SPACE: 2, ENTER: 3, LEFT: 6, RIGHT: 7, UP: 8, DOWN: 9,
  A: 65, D: 68, E: 69, H: 72, M: 77, N: 78, Q: 81, R: 82, S: 83, V: 86, W: 87,
};
const COL = COLORS;
const WHITE = [1, 1, 1];
const EYE = WORLD.eye_height;
const PWR = { left: 410, width: 460, y: 96 };
const ZONE_COLORS = { light: COL.powerLight, mid: COL.powerMid, heavy: COL.powerHeavy };
const R_CX = 220, R_BTN_W = 310, R_BTN_H = 42;
const R_BTN_Y = [176, 122, 68];
const R_ROW_Y = [520, 476, 432, 388, 344];
const R_ROW_LABELS = ['用时', '步数', '敲击', '响度', '走过格子'];
const GRADE_TEXT = { S: '轻敲细听，几乎没惊动谁。', A: '稳当的一夜，回声带你出去。', B: '磕磕绊绊，但门还是开了。' };
const MODEL_CFG = { cane: CANE, materials: MATERIALS };
/* 触屏（Android / MAQUE_TOUCH_UI=1）操控：全部放在世界 y>240，避开 1280×720 画面下方
 * Android 场景导航栏（Home/Prev/Next）可能覆盖的区域。 */
const TOUCH = {
  moveR: 34,
  moves: [
    { id: 'Q', label: '左转', x: 104, y: 370 },
    { id: 'W', label: '前进', x: 180, y: 370 },
    { id: 'E', label: '右转', x: 256, y: 370 },
    { id: 'A', label: '左移', x: 104, y: 294 },
    { id: 'S', label: '后退', x: 180, y: 294 },
    { id: 'D', label: '右移', x: 256, y: 294 },
  ],
  charge: { x: 1110, y: 325, r: 70, ringR: 80 },
  utils: [
    { id: 'help', label: '帮助', x: 342, y: 670, w: 100, h: 40 },
    { id: 'mute', label: '声音 开', x: 448, y: 670, w: 100, h: 40 },
    { id: 'debug', label: '调试', x: 554, y: 670, w: 100, h: 40 },
    { id: 'restart', label: '重开', x: 660, y: 670, w: 100, h: 40 },
  ],
};

function resultLayout(touch) {
  if (touch) {
    return {
      touch: true, panelY: 478, panelH: 482,
      levelY: 696, levelSize: 11,
      titleY: 668, titleSize: 28, gradeY: 668, gradeSize: 34,
      div1Y: 616, rowY: [586, 558, 530, 502, 474], capSize: 11, valSize: 16, valDy: 2,
      div2Y: 448, gradeCapY: -1, gradeCapSize: 11, descY: 418, descSize: 12,
      btnW: 310, btnH: 38, btnYs: [358, 309, 260], btnLabelDy: 7, btnLabelSize: 14,
    };
  }
  return {
    touch: false, panelY: 360, panelH: 660,
    levelY: 650, levelSize: 14,
    titleY: 608, titleSize: 38, gradeY: 266, gradeSize: 48,
    div1Y: 556, rowY: R_ROW_Y, capSize: 14, valSize: 22, valDy: 2,
    div2Y: 318, gradeCapY: 292, gradeCapSize: 14, descY: 258, descSize: 13,
    btnW: R_BTN_W, btnH: R_BTN_H, btnYs: R_BTN_Y, btnLabelDy: 8, btnLabelSize: 15,
  };
}

function touchMoveAt(x, y) {
  for (const b of TOUCH.moves) if (Math.hypot(x - b.x, y - b.y) <= TOUCH.moveR + 8) return b.id;
  return '';
}
function touchChargeAt(x, y) {
  return Math.hypot(x - TOUCH.charge.x, y - TOUCH.charge.y) <= TOUCH.charge.r + 14;
}
function touchUtilAt(x, y) {
  for (const b of TOUCH.utils) if (pointInRect(x, y, b.x, b.y, b.w, b.h)) return b.id;
  return '';
}

function powerFromCharge(charge) { return CANE.min_power + (1 - CANE.min_power) * clamp(charge, 0, 1); }

export default function boot() {
  let S = null;
  let E = null;
  const UI = { hud: [], resultAll: [], resultBtns: [], help: null };
  let help = null;
  let resultButtons = [];

  function scenePath(name) {
    const d = scene_dir();
    if (!d) return name;
    return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
  }
  function addHud(id) { UI.hud.push(id); return id; }

  /* ---------------- 声音开关 ---------------- */
  function applyMaster() {
    if (S.audioOn) audio_master_volume(S.soundOn ? AUDIO.master : 0.0);
  }
  function refreshSoundHint() {
    if (S.touchMode) {
      if (UI.touchMuteLabel) setLabelText(UI.touchMuteLabel, '声音 ' + (S.soundOn ? '开' : '关'));
      return;
    }
    setLabelText(UI.hints2, 'M 声音（当前' + (S.soundOn ? '开' : '关') + '） · H 帮助 · R 重开 · Esc 返回菜单');
  }
  function toggleMute() {
    S.soundOn = !S.soundOn;
    applyMaster();
    global_set('echo.mute', S.soundOn ? 0 : 1);
    refreshSoundHint();
    log('echo: mute ' + (S.soundOn ? 'off' : 'on'));
  }
  function showToast(text, dur) {
    setLabelText(UI.toast, text);
    S.toastTimer = dur;
    setNodeActive(UI.toast, 1);
  }

  /* ---------------- 音频/听者 ---------------- */
  function updateListener() {
    if (!E.audio) return;
    const wp = gridToWorld(S.level, S.player.x, S.player.y);
    const f = forwardFromYaw(S.yaw);
    S.pose = { x: wp.x, y: EYE, z: wp.z, fx: f.x, fz: f.y };
    E.audio.setListener(wp.x, EYE, wp.z, f.x, f.y);
  }

  /* ---------------- 镜头 ---------------- */
  function applyCamera(pos, target) {
    /* 不调用 node_look_at：它读的是上一帧缓存的世界矩阵；本函数同帧改位置+朝向，
     * 直接按相机约定（-Z 朝目标、+Y 向上）算 Euler（yaw 绕 Y 与 pitch 绕 X）。 */
    const dx = target[0] - pos[0], dy = target[1] - pos[1], dz = target[2] - pos[2];
    const l = Math.hypot(dx, dy, dz);
    if (!(l > 1e-6)) return;
    const rx = Math.asin(clamp(dy / l, -1, 1));
    const ry = Math.atan2(-dx / l, -dz / l);
    node_set_local_position(E.cam, pos[0], pos[1], pos[2]);
    node_set_local_rotation(E.cam, rx, ry, 0);
  }
  function updateFirstPersonCamera() {
    const wp = gridToWorld(S.level, S.player.x, S.player.y);
    const f = forwardFromYaw(S.yaw);
    applyCamera([wp.x, EYE, wp.z], [wp.x + f.x, EYE, wp.z + f.y]);
  }
  /* 游戏中调试视角：0=正常黑幕；1=第一人称场景；2=俯瞰全景。不改变玩法与计时。 */
  function updatePlayCamera() {
    if (!S) return;
    if (S.debugView === 2) {
      const o = overviewPose(S.time);
      applyCamera(o.pos, o.target);
    } else {
      updateFirstPersonCamera();
    }
  }
  function cycleDebugView() {
    if (!S || S.phase !== 'play') return;
    S.debugView = (S.debugView + 1) % 3;
    if (S.debugView === 0) {
      setNodeActive(UI.backdrop, 1);
      setSpriteOpacity(UI.backdrop, 1.0);
    } else {
      setNodeActive(UI.backdrop, 0);
    }
    if (UI.debugLabel) {
      setNodeActive(UI.debugLabel, S.debugView > 0 ? 1 : 0);
      setLabelText(UI.debugLabel, S.debugView === 1 ? '调试视图 1/2 · 第一人称场景' : '调试视图 2/2 · 俯瞰全景');
    }
    updatePlayCamera();
    log('echo: debug view=' + S.debugView);
  }
  function overviewPose(t) {
    const o = S.level.overview;
    const relX = o.pos[0] - o.target[0], relY = o.pos[1] - o.target[1], relZ = o.pos[2] - o.target[2];
    const a = o.orbitAmp * Math.sin(t * o.orbitSpeed);
    const ca = Math.cos(a), sa = Math.sin(a);
    const rx = relX * ca + relZ * sa;
    const rz = -relX * sa + relZ * ca;
    return { pos: [o.target[0] + rx, o.target[1] + relY, o.target[2] + rz], target: o.target };
  }
  function updateRevealCamera(t) {
    const o = overviewPose(t);
    const e = smoothstep(clamp(t / 1.8, 0, 1));
    const p0 = S.revealFrom.pos, t0 = S.revealFrom.target;
    applyCamera(
      [lerp(p0[0], o.pos[0], e), lerp(p0[1], o.pos[1], e), lerp(p0[2], o.pos[2], e)],
      [lerp(t0[0], o.target[0], e), lerp(t0[1], o.target[1], e), lerp(t0[2], o.target[2], e)],
    );
  }

  /* ---------------- 界面构建 ---------------- */
  function buildPlayUi() {
    UI.hud.length = 0;
    UI.backdrop = sprite(640, 360, 1280, 720, null, COL.bg, 1.0);
    const rightX = S.touchMode ? 1040 : 1226;

    /* 顶部（触屏模式右上让开 Android 的 F2/F4 调试按钮） */
    addHud(label(54, 684, 14, S.level.name, COL.gold, { shadow: 1 }));
    addHud(label(52, 646, 30, S.level.taskTitle, COL.text, { shadow: 2 }));
    UI.keyLabel = addHud(label(54, 614, 14, '', COL.dim, {}));
    UI.time = addHud(labelRight(rightX, 680, 26, '00:00', COL.text, 260, { shadow: 1 }));
    UI.stats = addHud(labelRight(rightX, 652, 13, '步数 0  ·  敲击 0', COL.dim, 320, {}));

    /* 中央回声环 + 状态 */
    UI.ringA = addHud(sprite(640, 360, 200, 200, ASSETS.ring, COL.teal, 0.0));
    UI.ringB = addHud(sprite(640, 360, 130, 130, ASSETS.ring, COL.teal, 0.0));
    UI.status = addHud(labelCentered(640, S.touchMode ? 268 : 168, 15,
      S.touchMode ? '安静聆听  ·  左下移动，右下按住蓄力' : '安静聆听  ·  按住 空格 / 鼠标左键 蓄力', COL.dim, 760, {}));
    UI.toast = addHud(labelCentered(640, 590, 18, '', COL.gold, 860, { shadow: 2 }));
    UI.debugLabel = addHud(labelCentered(640, 556, 14, '', COL.teal, 760, { shadow: 2 }));

    if (S.touchMode) {
      /* 顶部功能按钮：帮助 / 声音 / 重开 */
      for (const u of TOUCH.utils) {
        addHud(sprite(u.x, u.y, u.w, u.h, ASSETS.pill, WHITE, 0.86));
      }
      for (const u of TOUCH.utils) {
        const lb = addHud(labelCentered(u.x, u.y + 7, 13, u.label, COL.text, u.w, {}));
        if (u.id === 'mute') UI.touchMuteLabel = lb;
      }

      /* 左下方向按钮（圆点 + 文字） */
      UI.touchDirDots = {};
      for (const b of TOUCH.moves) {
        UI.touchDirDots[b.id] = addHud(dot(b.x, b.y, TOUCH.moveR, [0.055, 0.08, 0.105], 0.84));
      }
      for (const b of TOUCH.moves) {
        addHud(labelCentered(b.x, b.y + 7, 15, b.label, COL.text, 80, {}));
      }

      /* 右下蓄力按钮 */
      const c = TOUCH.charge;
      UI.touchChargeRing = addHud(dot(c.x, c.y, c.ringR, COL.teal, 0.22));
      UI.touchChargeDot = addHud(dot(c.x, c.y, c.r, [0.09, 0.12, 0.16], 0.9));
      UI.touchChargeLabel = addHud(labelCentered(c.x, c.y + 18, 16, '按住蓄力\n松开敲击', COL.text, 156, { lineSpacing: 4 }));
    } else {
      /* 底部力度条 */
      const zL = CANE.zones.light_max, zM = CANE.zones.mid_max;
      addHud(label(PWR.left, 132, 14, '拐杖力度', COL.dim, {}));
      UI.powerValue = addHud(labelRight(PWR.left + PWR.width, 130, 16, '', COL.dim, 220, {}));
      addHud(sprite(PWR.left + PWR.width / 2, PWR.y, PWR.width + 6, 18, null, [0.035, 0.05, 0.07], 0.85));
      addHud(sprite(PWR.left + PWR.width / 2, PWR.y, PWR.width, 10, null, [0.12, 0.16, 0.2], 0.9));
      UI.barFill = addHud(sprite(PWR.left + 1, PWR.y, 2, 10, null, COL.panelEdge, 0.0));
      addHud(sprite(PWR.left + PWR.width * zL, PWR.y, 2, 20, null, COL.dim, 0.65));
      addHud(sprite(PWR.left + PWR.width * zM, PWR.y, 2, 20, null, COL.dim, 0.65));
      addHud(labelCentered(PWR.left + PWR.width * zL * 0.5, 74, 12, '轻 · 近墙', COL.dimmer, 140, {}));
      addHud(labelCentered(PWR.left + PWR.width * (zL + zM) * 0.5, 74, 12, '中 · 走廊', COL.dimmer, 140, {}));
      addHud(labelCentered(PWR.left + PWR.width * (zM + 1) * 0.5, 74, 12, '重 · 远处', COL.dimmer, 140, {}));

      /* 底部提示 */
      addHud(label(54, 42, 13, 'W/S 前进后退 · A/D 平移 · Q/E 或 ←/→ 转向 · 空格/左键 敲击', COL.dim, {}));
      UI.hints2 = addHud(label(54, 20, 13, '', COL.dimmer, {}));
      addHud(labelRight(1226, 20, 13, '建议佩戴耳机 · 画面不提供地图', COL.dimmer, 360, {}));
    }

    if (S.level.task === 'key_exit') {
      setLabelText(UI.keyLabel, '钥匙 未找到  ·  死路尽头会有清脆的「叮」声');
      setLabelColorAlpha(UI.keyLabel, COL.dim, 0.95);
    } else {
      setNodeActive(UI.keyLabel, 0);
    }
    refreshSoundHint();
    refreshTouchButtons();
    refreshTouchCharge();
    setNodeActive(UI.ringA, 0); setNodeActive(UI.ringB, 0); setNodeActive(UI.toast, 0);
    setNodeActive(UI.debugLabel, 0);
  }

  /* 触屏按钮视觉：移动键按下高亮；蓄力键随力度变色并显示百分比。 */
  function refreshTouchButtons() {
    if (!S || !S.touchMode || !UI.touchDirDots) return;
    for (const b of TOUCH.moves) {
      const on = S.touchDirs.has(b.id);
      setDot(UI.touchDirDots[b.id], b.x, b.y, on ? TOUCH.moveR + 2 : TOUCH.moveR,
        on ? [0.1, 0.33, 0.34] : [0.055, 0.08, 0.105], on ? 0.96 : 0.84);
    }
  }
  function refreshTouchCharge() {
    if (!S || !S.touchMode || !UI.touchChargeDot) return;
    const c = TOUCH.charge;
    let col = [0.09, 0.12, 0.16], op = 0.9, txt = '按住蓄力\n松开敲击', tcol = COL.text;
    let ringCol = COL.teal, ringOp = 0.22;
    if (S.charging) {
      const power = powerFromCharge(S.charge);
      const zone = zoneOfPower(power, MODEL_CFG);
      col = ZONE_COLORS[zone.key]; op = 0.92;
      txt = '松开敲击\n' + Math.round(power * 100) + '%';
      tcol = [0.05, 0.06, 0.07];
      ringCol = col; ringOp = 0.55;
    } else if (S.cooldown > 0.01) {
      txt = '回气…\n稍候'; tcol = COL.dim; ringOp = 0.12;
    } else if (S.lastPower > 0) {
      ringCol = ZONE_COLORS[S.lastZone.key] || COL.teal; ringOp = 0.28;
    }
    setDot(UI.touchChargeDot, c.x, c.y, c.r, col, op);
    setDot(UI.touchChargeRing, c.x, c.y, c.ringR, ringCol, ringOp);
    setLabelText(UI.touchChargeLabel, txt);
    setLabelColorAlpha(UI.touchChargeLabel, tcol, 1.0);
  }

  function buildResultUi() {
    UI.resultAll.length = 0;
    UI.resultBtns.length = 0;
    UI.resultVals = [];
    const RL = S.RL;
    const addR = (id) => { UI.resultAll.push(id); return id; };
    addR(sprite(R_CX, RL.panelY, 380, RL.panelH, ASSETS.resultPanel, WHITE, 1.0));
    UI.resultLevel = addR(label(64, RL.levelY, RL.levelSize, '', COL.gold, { alpha: 0.95 }));
    UI.resultTitle = addR(label(60, RL.titleY, RL.titleSize, '逃出成功', COL.text, { shadow: 2 }));
    addR(sprite(R_CX, RL.div1Y, 316, 1.5, null, COL.gold, 0.32));
    for (let i = 0; i < RL.rowY.length; ++i) {
      const y = RL.rowY[i];
      addR(label(64, y, RL.capSize, R_ROW_LABELS[i], COL.dim, {}));
      UI.resultVals.push(addR(labelRight(376, y + RL.valDy, RL.valSize, '', COL.text, 190, {})));
    }
    addR(sprite(R_CX, RL.div2Y, 316, 1.5, null, COL.panelEdge, 0.75));
    if (RL.gradeCapY >= 0) addR(label(64, RL.gradeCapY, RL.gradeCapSize, '评价', COL.dim, {}));
    UI.resultDesc = addR(label(64, RL.descY, RL.descSize, '', COL.text, { alpha: 0.88 }));
    UI.resultGrade = addR(labelRight(376, RL.gradeY, RL.gradeSize, 'S', COL.gold, 150, { shadow: 2 }));
    for (let i = 0; i < 3; ++i) {
      const bg = addR(sprite(R_CX, RL.btnYs[i], RL.btnW, RL.btnH, ASSETS.resultBtn, WHITE, 1.0));
      const lb = addR(labelCentered(R_CX, RL.btnYs[i] + RL.btnLabelDy, RL.btnLabelSize, '', COL.text, RL.btnW, {}));
      UI.resultBtns.push({ bg, label: lb });
    }
    setNodesActive(UI.resultAll, false);
  }

  function setResultHover(hit) {
    if (S.resultHover === hit) return;
    S.resultHover = hit;
    for (let i = 0; i < resultButtons.length; ++i) {
      const u = UI.resultBtns[i], on = i === hit;
      setSpriteTexture(u.bg, on ? ASSETS.resultBtnOn : ASSETS.resultBtn);
      setLabelColorAlpha(u.label, on ? [0.06, 0.045, 0.02] : COL.text, 1.0);
    }
  }
  function resultButtonAt(x, y) {
    for (let i = 0; i < resultButtons.length; ++i) {
      const b = resultButtons[i];
      if (pointInRect(x, y, b.x, b.y, b.w, b.h)) return i;
    }
    return -1;
  }
  function updateResultHover(x, y) {
    if (!S || S.phase !== 'reveal' || !S.resultShown) return;
    setResultHover(resultButtonAt(x, y));
  }
  function pressResultAction(action) {
    if (action === 'restart') restart();
    else if (action === 'next') nextLevel();
    else goMenu();
  }
  function updateResultUi() {
    const hasNext = S.levelIdx + 1 < LEVELS.length;
    setLabelText(UI.resultLevel, S.level.name);
    setLabelText(UI.resultTitle, '逃出成功');
    const vals = [formatTime(S.elapsed), String(S.steps), String(S.taps), S.noise.toFixed(1), String(S.visited.size)];
    for (let i = 0; i < UI.resultVals.length; ++i) setLabelText(UI.resultVals[i], vals[i]);
    setLabelText(UI.resultGrade, S.grade);
    setLabelText(UI.resultDesc, GRADE_TEXT[S.grade] || GRADE_TEXT.B);
    setLabelColorAlpha(UI.resultGrade, S.grade === 'S' ? COL.gold : S.grade === 'A' ? COL.teal : COL.powerMid, 1.0);
    const RL = S.RL;
    resultButtons = [
      { action: 'restart', label: RL.touch ? '再来一次' : '再来一次  (R)' },
      hasNext
        ? { action: 'next', label: RL.touch ? '下一关' : '下一关  (Enter)' }
        : { action: 'menu', label: RL.touch ? '返回菜单' : '返回菜单  (Enter)' },
      { action: 'menu', label: RL.touch ? '返回主菜单' : '返回菜单  (Esc)' },
    ];
    if (!hasNext) resultButtons = [resultButtons[0], resultButtons[1]];
    for (let i = 0; i < 3; ++i) {
      const u = UI.resultBtns[i];
      if (i < resultButtons.length) {
        const y = RL.btnYs[i];
        resultButtons[i].x = R_CX; resultButtons[i].y = y; resultButtons[i].w = RL.btnW; resultButtons[i].h = RL.btnH;
        setSpriteRect(u.bg, R_CX, y, RL.btnW, RL.btnH);
        setSpriteTexture(u.bg, ASSETS.resultBtn);
        setLabelPos(u.label, R_CX - RL.btnW * 0.5, y + RL.btnLabelDy);
        setLabelText(u.label, resultButtons[i].label);
        setLabelColorAlpha(u.label, COL.text, 1.0);
        setNodeActive(u.bg, 1); setNodeActive(u.label, 1);
      } else {
        setNodeActive(u.bg, 0); setNodeActive(u.label, 0);
      }
    }
    S.resultHover = -1;
  }

  function showPlayHud(on) {
    setNodesActive(UI.hud, on);
    if (on) {
      setNodeActive(UI.keyLabel, S.level.task === 'key_exit' ? 1 : 0);
      if (S.toastTimer <= 0) setNodeActive(UI.toast, 0);
      refreshTouchButtons();
      updateHud(0);
    }
  }

  /* ---------------- HUD 刷新 ---------------- */
  function updateHud(dt) {
    if (!S || !UI.time) return;
    setLabelText(UI.time, formatTime(S.elapsed));
    setLabelText(UI.stats, '步数 ' + S.steps + '  ·  敲击 ' + S.taps);

    let power, zone;
    if (S.charging) {
      power = powerFromCharge(S.charge);
      zone = zoneOfPower(power, MODEL_CFG);
    } else if (S.lastPower > 0) {
      power = S.lastPower; zone = S.lastZone;
    } else {
      power = 0; zone = null;
    }
    const zcol = zone ? ZONE_COLORS[zone.key] : COL.panelEdge;
    if (!S.touchMode) {
      const active = S.charging || S.lastPower > 0;
      const frac = clamp(power, 0, 1);
      const w = Math.max(2, PWR.width * frac);
      setSpriteRect(UI.barFill, PWR.left + w * 0.5, PWR.y, w, 10);
      setSpriteColor(UI.barFill, zcol, active ? (S.charging ? 1.0 : 0.68) : 0.0);

      let vtext, vcol;
      if (S.charging) { vtext = zone.label + ' · ' + Math.round(power * 100) + '%'; vcol = zcol; }
      else if (S.cooldown > 0.01) { vtext = '回气…'; vcol = COL.dim; }
      else if (S.lastPower > 0) { vtext = '上次 · ' + S.lastZone.label + ' ' + Math.round(S.lastPower * 100) + '%'; vcol = COL.dim; }
      else { vtext = '按住蓄力'; vcol = COL.dim; }
      setLabelText(UI.powerValue, vtext);
      setLabelColorAlpha(UI.powerValue, vcol, 1.0);
    }

    let stext, scol = COL.dim;
    if (S.charging) {
      stext = S.touchMode ? '蓄力中  ·  松开右下按钮敲击' : '蓄力中  ·  松开 ' + (S.chargeKind === 'mouse' ? '鼠标左键' : '空格') + ' 敲击';
      scol = zcol;
    } else if (S.pulse > 0.35) { stext = '回声扩散中  ·  聆听两侧'; }
    else if (S.cooldown > 0) { stext = '拐杖回气…'; }
    else { stext = S.touchMode ? '安静聆听  ·  左下移动，右下按住蓄力' : '安静聆听  ·  按住 空格 / 鼠标左键 蓄力'; }
    setLabelText(UI.status, stext);
    setLabelColorAlpha(UI.status, scol, 1.0);

    /* 回声环（纯状态，不含任何场景信息） */
    const t = clamp(S.pulse, 0, 1);
    if (t > 0.005) {
      const ease = 1 - t;
      const col = ZONE_COLORS[S.pulseZone] || COL.teal;
      const sc = S.pulseScale || 1.0;
      const szA = (150 + 460 * ease) * sc;
      const szB = (90 + 310 * ease) * sc;
      setNodeActive(UI.ringA, 1);
      setSpriteRect(UI.ringA, 640, 360, szA, szA);
      setSpriteColor(UI.ringA, col, t * t * 0.5 + t * 0.08);
      setNodeActive(UI.ringB, 1);
      setSpriteRect(UI.ringB, 640, 360, szB, szB);
      setSpriteColor(UI.ringB, col, t * 0.3);
    } else {
      setNodeActive(UI.ringA, 0); setNodeActive(UI.ringB, 0);
    }

    if (S.toastTimer > 0) {
      S.toastTimer = Math.max(0, S.toastTimer - dt);
      if (S.toastTimer <= 0) setNodeActive(UI.toast, 0);
    }
    if (UI.debugLabel) {
      if (S.debugView > 0) {
        setNodeActive(UI.debugLabel, 1);
        setLabelText(UI.debugLabel, S.debugView === 1 ? '调试视图 1/2 · 第一人称场景' : '调试视图 2/2 · 俯瞰全景');
      } else {
        setNodeActive(UI.debugLabel, 0);
      }
    }
    if (S.touchMode) refreshTouchCharge();
  }

  /* ---------------- 拐杖敲击 ---------------- */
  function startCharge(kind) {
    if (!S || S.leaving || S.helpOpen || S.phase !== 'play') return false;
    if (S.charging || S.cooldown > 0) return false;
    S.charging = true; S.chargeKind = kind; S.charge = 0.0;
    return true;
  }
  function releaseTap() {
    if (!S || S.phase !== 'play' || !S.charging || S.leaving) return;
    const power = clamp(powerFromCharge(S.charge), CANE.min_power, 1.0);
    const zone = zoneOfPower(power, MODEL_CFG);
    const zap = Math.round((power - CANE.min_power) / (1 - CANE.min_power) * 1000) / 1000;
    S.charging = false; S.chargeKind = '';
    S.cooldown = CANE.cooldown;
    S.taps += 1;
    S.noise += power * power;
    S.lastPower = power; S.lastZone = zone;
    S.pulse = 1.0; S.pulseZone = zone.key;
    S.pulseScale = zone.key === 'heavy' ? 1.18 : zone.key === 'mid' ? 1.0 : 0.8;
    updateListener();
    const res = E.audio.playTap(S.player.x, S.player.y, power, { hasKey: S.hasKey });
    const specials = res.specials.length ? res.specials.join('+') : 'none';
    const near = res.nearest === null ? '-' : res.nearest.toFixed(2);
    log('echo: tap n=' + S.taps + ' at=' + S.player.x.toFixed(2) + ',' + S.player.y.toFixed(2)
      + ' power=' + power.toFixed(3) + ' zone=' + zone.key
      + ' range=' + res.range.toFixed(2) + ' rays=' + res.count + ' special=' + specials + ' nearest=' + near);
    void zap;
  }

  /* ---------------- 任务逻辑 ---------------- */
  function addVisitedCell() {
    const cell = cellOf(S.player.x, S.player.y);
    const k = cellKey(cell[0], cell[1]);
    if (!S.visited.has(k)) S.visited.add(k);
    return cell;
  }
  function checkKeyPickup() {
    if (S.level.task !== 'key_exit' || S.hasKey || !S.level.key) return;
    const kx = S.level.key[0] + 0.5, ky = S.level.key[1] + 0.5;
    const d = Math.hypot(S.player.x - kx, S.player.y - ky) * S.level.cell;
    if (d > PLAYER.key_pickup) return;
    S.hasKey = true;
    S.visited.add(cellKey(S.level.key[0], S.level.key[1]));
    setLabelText(UI.keyLabel, '钥匙 已找到  ·  去听出口的门铃声');
    setLabelColorAlpha(UI.keyLabel, COL.teal, 1.0);
    showToast('钥匙到手  ·  现在听出口门的方向', 2.2);
    E.audio.playPickup();
    log('echo: pick key cell=' + S.level.key[0] + ',' + S.level.key[1] + ' t=' + S.elapsed.toFixed(2));
    if (S.bot) recalcBotPath();
  }
  function checkExit() {
    if (S.phase !== 'play') return;
    const cell = cellOf(S.player.x, S.player.y);
    const inExit = cell[0] === S.level.exit[0] && cell[1] === S.level.exit[1];
    if (!inExit) { S.exitInside = false; return; }
    if (S.exitInside) return;
    S.exitInside = true;
    if (S.level.task === 'key_exit' && !S.hasKey) {
      E.audio.playLocked();
      showToast('门锁着  ·  还需要先找到钥匙', 1.8);
      log('echo: exit locked f=' + S.frame);
      return;
    }
    completeLevel();
  }
  function completeLevel() {
    if (S.phase !== 'play') return;
    S.phase = 'reveal';
    S.revealT = 0;
    S.resultShown = false;
    S.resultHover = -1;
    S.charging = false; S.chargeKind = '';
    S.touchDirs.clear(); S.touchChargeHeld = false;
    S.debugView = 0;
    if (UI.debugLabel) setNodeActive(UI.debugLabel, 0);
    S.visited.add(cellKey(S.level.exit[0], S.level.exit[1]));
    S.grade = gradeFor({ time: S.elapsed, noise: S.noise }, S.level, { grade: GRADE });
    log('echo: complete level=' + S.levelIdx + ' id=' + S.level.id + ' task=' + S.level.task
      + ' time=' + S.elapsed.toFixed(2) + ' steps=' + S.steps + ' taps=' + S.taps
      + ' noise=' + S.noise.toFixed(2) + ' grade=' + S.grade + ' visited=' + S.visited.size);
    E.audio.playFinish();
    setNodesActive(UI.hud, false);
    if (help) help.setActive(false);

    for (const k of S.visited) {
      const id = S.trailIds.get(k);
      if (id !== undefined) setNodeActive(id, 1);
    }
    const wp = gridToWorld(S.level, S.player.x, S.player.y);
    const av = E.avatar;
    if (av >= 0) {
      node_set_active(av, 1);
      node_set_local_position(av, wp.x, 0, wp.z);
      node_set_local_rotation(av, 0, S.yaw, 0);
    }
    const f = forwardFromYaw(S.yaw);
    S.revealFrom = { pos: [wp.x, EYE, wp.z], target: [wp.x + f.x, EYE, wp.z + f.y] };
    updateResultUi();
    updateRevealCamera(0);
    setNodeActive(UI.backdrop, 1);
    setSpriteOpacity(UI.backdrop, 1.0);
    setNodesActive(UI.resultAll, false);
  }
  function updateReveal(dt) {
    S.revealT += dt;
    updateRevealCamera(S.revealT);
    const fade = clamp(S.revealT / 0.8, 0, 1);
    setSpriteOpacity(UI.backdrop, 1.0 - smoothstep(fade));
    if (!S.resultShown && S.revealT >= 0.85) {
      S.resultShown = true;
      setNodeActive(UI.backdrop, 0);
      setNodesActive(UI.resultAll, true);
      for (let i = 0; i < 3; ++i) {
        const u = UI.resultBtns[i], on = i < resultButtons.length;
        setNodeActive(u.bg, on ? 1 : 0); setNodeActive(u.label, on ? 1 : 0);
      }
      log('echo: reveal level=' + S.levelIdx + ' result=1');
    }
  }

  /* ---------------- 测试用自动机（真实输入/移动/蓄力规则） ---------------- */
  function botGoal() {
    return (S.level.task === 'key_exit' && !S.hasKey) ? S.level.key : S.level.exit;
  }
  function recalcBotPath() {
    const b = S.bot; if (!b) return;
    const cell = cellOf(S.player.x, S.player.y);
    const goal = botGoal();
    const res = findPath(S.level, cell, goal);
    b.path = res ? res.cells : [];
    b.lastCell = cellKey(cell[0], cell[1]);
  }
  function initBot() {
    S.bot = { holdTarget: 0, holdTime: 0, wait: 0.35, path: [], lastCell: '' };
    recalcBotPath();
    log('echo: bot enabled');
  }
  function botSteer(dt) {
    const b = S.bot;
    const cell = cellOf(S.player.x, S.player.y);
    const ck = cellKey(cell[0], cell[1]);
    if (ck !== b.lastCell) recalcBotPath();
    const goal = botGoal();
    const inGoal = cell[0] === goal[0] && cell[1] === goal[1];
    let tx = null, ty = null;
    if (inGoal) {
      if (S.level.task === 'key_exit' && !S.hasKey) { tx = goal[0] + 0.5; ty = goal[1] + 0.5; }
    } else if (b.path.length) {
      const wp = b.path[0];
      tx = wp[0] + 0.5; ty = wp[1] + 0.5;
    } else {
      recalcBotPath();
    }
    /* 拐杖节奏：轻 / 中 / 重 轮换（与玩家长按同一套蓄力规则）。 */
    if (S.charging) {
      if (b.holdTarget > 0) {
        b.holdTime += dt;
        if (b.holdTime >= b.holdTarget) {
          b.holdTarget = 0; b.holdTime = 0;
          b.wait = CANE.cooldown + 0.62;
          releaseTap();
        }
      }
    } else {
      if (b.wait > 0) b.wait -= dt;
      if (b.wait <= 0 && S.cooldown <= 0 && !S.helpOpen && S.phase === 'play') {
        const pattern = [0.17, 0.52, 0.88];
        b.holdTarget = pattern[S.taps % pattern.length];
        b.holdTime = 0;
        if (!startCharge('key')) b.holdTarget = 0;
      }
    }
    if (tx === null) return { forward: 0, strafe: 0, turn: 0 };
    const dx = tx - S.player.x, dy = ty - S.player.y;
    const wantYaw = Math.atan2(-dx, -dy);
    const diff = wrapAngle(wantYaw - S.yaw);
    const turn = clamp(diff / (PLAYER.turn_speed * Math.max(dt, 1e-3)), -1, 1);
    const forward = Math.abs(diff) < 0.42 ? 1 : 0;
    return { forward, strafe: 0, turn };
  }

  /* ---------------- 流程切换 ---------------- */
  function leaveScene(path) {
    if (!S || S.leaving) return;
    S.leaving = true;
    if (E && E.audio) E.audio.shutdown();
    director_load_scene(scenePath(path));
  }
  function restart() {
    if (!S || S.leaving) return;
    log('echo: restart level=' + S.levelIdx);
    leaveScene('game.scn');
  }
  function goMenu() {
    if (!S || S.leaving) return;
    log('echo: exit to menu');
    leaveScene('menu.scn');
  }
  function nextLevel() {
    if (!S || S.leaving) return;
    const next = S.levelIdx + 1;
    if (next < LEVELS.length) {
      global_set('echo.level', next);
      global_set('echo.lastLevel', next);
      log('echo: next level=' + next);
      leaveScene('game.scn');
    } else {
      leaveScene('menu.scn');
    }
  }

  /* ---------------- 帮助 ---------------- */
  function openHelp() {
    if (!S || S.helpOpen || S.phase !== 'play') return;
    S.helpOpen = true;
    S.charging = false; S.chargeKind = '';
    S.touchDirs.clear(); S.touchChargeHeld = false;
    setNodesActive(UI.hud, false);
    help.setActive(true);
    log('echo: help open');
  }
  function closeHelp() {
    if (!S || !S.helpOpen) return;
    S.helpOpen = false;
    help.setActive(false);
    showPlayHud(true);
    log('echo: help close');
  }

  /* ---------------- 输入 ---------------- */
  function on_key_down(target, k) {
    if (!S || S.leaving) return;
    if (S.helpOpen) {
      if (k === KEY.H || k === KEY.ESC || k === KEY.ENTER || k === KEY.SPACE) closeHelp();
      return;
    }
    if (k === KEY.M) { toggleMute(); return; }
    if (k === KEY.H) { if (S.phase === 'play') openHelp(); return; }
    if (k === KEY.V) { if (S.phase === 'play') cycleDebugView(); return; }
    if (S.phase === 'reveal') {
      if (k === KEY.R) { restart(); return; }
      if (k === KEY.ESC) { goMenu(); return; }
      if (k === KEY.ENTER || k === KEY.N) {
        if (S.resultShown) nextLevel();
        return;
      }
      return;
    }
    if (k === KEY.R) { restart(); return; }
    if (k === KEY.ESC) { goMenu(); return; }
    if (k === KEY.SPACE && !S.bot) startCharge('key');
  }
  function on_key_up(target, k) {
    if (!S || S.leaving) return;
    if (k === KEY.SPACE && S.charging && S.chargeKind === 'key') releaseTap();
  }
  function on_pointer_down(target, x, y) {
    if (!S || S.leaving) return;
    if (S.helpOpen) { closeHelp(); return; }
    if (S.phase === 'reveal') {
      if (S.resultShown) {
        const hit = resultButtonAt(x, y);
        if (hit >= 0) pressResultAction(resultButtons[hit].action);
      }
      return;
    }
    if (S.touchMode) {
      const util = touchUtilAt(x, y);
      if (util) {
        if (util === 'help') openHelp();
        else if (util === 'mute') toggleMute();
        else if (util === 'debug') cycleDebugView();
        else if (util === 'restart') restart();
        return;
      }
      const dir = touchMoveAt(x, y);
      if (dir) { S.touchDirs.add(dir); refreshTouchButtons(); return; }
      if (touchChargeAt(x, y)) {
        if (startCharge('touch')) S.touchChargeHeld = true;
        refreshTouchCharge();
      }
      return;
    }
    startCharge('mouse');
  }
  function on_pointer_up(target, x, y) {
    if (!S || S.leaving) return;
    if (S.phase !== 'play') return;
    if (S.touchMode) {
      const dir = touchMoveAt(x, y);
      if (dir) {
        S.touchDirs.delete(dir);
        refreshTouchButtons();
        return;
      }
      if (S.charging && S.chargeKind === 'touch') {
        S.touchChargeHeld = false;
        releaseTap();
        refreshTouchButtons();
        return;
      }
      /* 手指滑出按钮后在别处抬起：清掉方向，避免“粘键”。 */
      if (S.touchDirs.size > 0) { S.touchDirs.clear(); refreshTouchButtons(); }
      return;
    }
    if (S.charging && S.chargeKind === 'mouse') releaseTap();
  }
  function on_pointer_move(target, x, y) {
    if (!S || S.leaving) return;
    if (S.phase === 'reveal') updateResultHover(x, y);
  }
  function on_destroy() {
    if (E && E.audio) E.audio.shutdown();
  }

  /* ---------------- 启动 ---------------- */
  function resolveLevelIndex() {
    let idx = 0;
    /* global 优先：菜单选关 / 结算「下一关」写入的进度跨场景生效；
     * MAQUE_ECHO_LEVEL 只在 global 尚无值时作为初始关卡覆盖（直接开 game.scn 的测试/截图）。 */
    if (global_has('echo.level')) {
      const n = global_get('echo.level');
      if (Number.isFinite(n)) idx = Math.round(n);
    } else {
      const envLevel = env('MAQUE_ECHO_LEVEL');
      if (envLevel !== '') {
        const n = Number(envLevel);
        if (Number.isFinite(n)) idx = Math.round(n);
      }
    }
    return clamp(idx, 0, LEVELS.length - 1) | 0;
  }
  function on_start() {
    const levelIdx = resolveLevelIndex();
    const level = LEVELS[levelIdx];
    const bot = env('MAQUE_ECHO_BOT') === '1';
    const muteEnv = env('MAQUE_ECHO_MUTE') === '1';
    const muteGlobal = global_has('echo.mute') && global_get('echo.mute') !== 0;
    const audioOn = audio_enabled() > 0;
    const touchMode = env('MAQUE_TOUCH_UI') === '1';
    S = {
      levelIdx, level, phase: 'play', time: 0, frame: 0, elapsed: 0,
      player: { x: level.start[0] + 0.5, y: level.start[1] + 0.5 },
      yaw: yawForDir(level.startDir),
      walked: 0, steps: 0, taps: 0, noise: 0,
      charging: false, charge: 0, chargeKind: '', cooldown: 0, exitInside: false,
      lastPower: 0, lastZone: null, pulse: 0, pulseZone: 'light', pulseScale: 1,
      hasKey: false, visited: new Set(), trailIds: new Map(),
      toastTimer: 0, helpOpen: false, leaving: false,
      revealT: 0, revealLogged: false, resultShown: false, resultHover: -1, grade: 'B',
      revealFrom: null, pose: null,
      debugView: 0,
      touchMode, touchDirs: new Set(), touchChargeHeld: false, RL: null,
      bot, audioOn, soundOn: !(muteEnv || muteGlobal),
    };
    S.RL = resultLayout(touchMode);

    E = { cam: entity_find('camera'), avatar: entity_find('l' + levelIdx + '_avatar'), audio: null };
    for (let i = 0; i < LEVELS.length; ++i) {
      const shell = entity_find('level_' + i);
      if (shell >= 0) setNodeActive(shell, i === levelIdx ? 1 : 0);
    }
    /* 隐藏本关化身与所有轨迹点（通关后按已访问格点亮） */
    if (E.avatar >= 0) setNodeActive(E.avatar, 0);
    for (let y = 0; y < level.rows; ++y) {
      for (let x = 0; x < level.cols; ++x) {
        if (level.grid[y][x] === '#') continue;
        const id = entity_find('l' + levelIdx + '_trail_' + x + '_' + y);
        if (id >= 0) {
          S.trailIds.set(cellKey(x, y), id);
          setNodeActive(id, 0);
        }
      }
    }

    buildPlayUi();
    buildResultUi();
    help = createHelpOverlay({ COLORS: COLORS, ASSETS: ASSETS });
    UI.help = help;

    S.visited.add(cellKey(level.start[0], level.start[1]));
    S.pose = { x: 0, y: EYE, z: 0, fx: 0, fz: -1 };
    updateListener();
    updateFirstPersonCamera();
    E.audio = createEchoAudio(level);
    applyMaster();
    if (bot) initBot();

    showPlayHud(true);
    showToast(level.subtitle, 3.2);
    updateHud(0);
    log('echo: ready level=' + levelIdx + ' id=' + level.id + ' task=' + level.task
      + ' grid=' + level.cols + 'x' + level.rows + ' bot=' + (bot ? 1 : 0)
      + ' sound=' + (S.soundOn ? 1 : 0) + ' audio=' + (audioOn ? 1 : 0)
      + (touchMode ? ' touch=1' : ''));
  }

  /* ---------------- 每帧 ---------------- */
  function update(dt) {
    if (!S || S.leaving) return;
    S.time += dt; S.frame += 1;
    if (S.helpOpen) return;
    if (S.phase === 'reveal') { updateReveal(dt); return; }

    S.elapsed += dt;
    S.cooldown = Math.max(0, S.cooldown - dt);
    S.pulse = Math.max(0, S.pulse - dt / 0.85);
    if (S.charging) S.charge = Math.min(1.0, S.charge + dt / CANE.charge_time);

    let inp;
    if (S.bot) {
      inp = botSteer(dt);
    } else {
      inp = { forward: 0, strafe: 0, turn: 0 };
      if (input_key(KEY.W) > 0 || input_key(KEY.UP) > 0) inp.forward += 1;
      if (input_key(KEY.S) > 0 || input_key(KEY.DOWN) > 0) inp.forward -= 1;
      if (input_key(KEY.A) > 0) inp.strafe -= 1;
      if (input_key(KEY.D) > 0) inp.strafe += 1;
      if (input_key(KEY.Q) > 0 || input_key(KEY.LEFT) > 0) inp.turn += 1;
      if (input_key(KEY.E) > 0 || input_key(KEY.RIGHT) > 0) inp.turn -= 1;
      if (S.touchMode) {
        if (S.touchDirs.has('W')) inp.forward += 1;
        if (S.touchDirs.has('S')) inp.forward -= 1;
        if (S.touchDirs.has('A')) inp.strafe -= 1;
        if (S.touchDirs.has('D')) inp.strafe += 1;
        if (S.touchDirs.has('Q')) inp.turn += 1;
        if (S.touchDirs.has('E')) inp.turn -= 1;
      }
      if (S.charging) {
        if (S.chargeKind === 'key' && input_key(KEY.SPACE) <= 0) releaseTap();
        else if (S.chargeKind === 'mouse' && input_down() <= 0) releaseTap();
      }
    }
    if (S.phase !== 'play') return;

    const mv = moveStep(S.level, S.player, S.yaw, inp, dt, { player: PLAYER, world: WORLD });
    S.player.x = mv.x; S.player.y = mv.y; S.yaw = mv.yaw;
    if (mv.moved > 0) {
      S.walked += mv.moved;
      S.steps = Math.floor(S.walked / PLAYER.step_length);
    }
    addVisitedCell();
    updateListener();
    updatePlayCamera();

    checkKeyPickup();
    checkExit();
    if (S.phase !== 'play') return;

    if (E.audio) E.audio.update(dt, S.pose);
    updateHud(dt);
  }

  return {
    on_start, update, on_key_down, on_key_up, on_pointer_down, on_pointer_up, on_pointer_move,
    on_destroy,
  };
}
