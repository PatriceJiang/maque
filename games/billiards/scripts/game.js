/* MAQUE 8-BALL · 对局场景（game.scn）唯一脚本。
 *
 * 流程：开球 → 瞄准/蓄力/出杆 → Rapier3D 物理滚动 → 落袋/犯规/换人 → 清组打 8 号 → 胜负结算。
 * 模式：VS CPU（玩家 0 vs 电脑 1）或双人对战（玩家 0 / 玩家 1），由 global 'billiards.mode' 选择。
 * 确定性：只读 update(dt)/physics_process(dt) 的固定步长；AI 为纯几何规划；不用墙钟/Math.random。
 *
 * 测试钩子（只驱动 AI/静音，不跳过规则）：
 *   MAQUE_BILLIARDS_DEMO=1     双方都由 AI 托管并缩短思考时间（整局回归/确定性）
 *   MAQUE_BILLIARDS_AUTOPLAY=1 只让玩家 0 由 AI 托管（截图/人机演示）
 *   MAQUE_BILLIARDS_MUTE=1     首帧静音（M 键也可切换）
 */
import {
  META, TABLE, PHYSICS, SHOT, AI, RULES, RACK_POS, BALLS, COLORS, POCKETS, DERIVED, ASSETS,
} from './gen/config.js';
import { planShot } from './ai.js';
import { resolveShotRules } from './lib/rules.js';
import {
  L, W, HALF_L, HALF_W, R, REST_Y, MAX_BALL_X, MAX_BALL_Z, clamp, len2, dist2,
  pocketAt, nearestPocket, groupOf, otherGroup, groupNums, groupNameCn, findFreeSpot, predictAim,
} from './lib/geom.js';
import {
  label, labelCentered, labelRight, setLabelText, setLabelColorAlpha, setLabelAlpha, setNodeActive,
  sprite, setSpriteRect, setSpriteColor, setSpriteTexture, setSpriteOpacity, dot, setDot, pointInRect,
} from './lib/ui.js';
import { createHelpOverlay } from './lib/help.js';

const VIEW_W = META.width, VIEW_H = META.height;
const FOV = 39.0;
const CAM_BROADCAST = { pos: [0.0, 2.30, 2.30], target: [0.0, 0.02, 0.02] };
const KEY = { ESC: 1, SPACE: 2, ENTER: 3, LEFT: 6, RIGHT: 7, UP: 8, DOWN: 9, A: 65, D: 68, H: 72, M: 77, R: 82, V: 86 };
const C = {
  text: COLORS.ui_text.srgb, dim: COLORS.ui_dim.srgb, gold: COLORS.ui_gold.srgb, teal: COLORS.ui_teal.srgb,
  red: COLORS.ui_red.srgb, green: COLORS.ui_green.srgb, bg: COLORS.ui_bg.srgb, white: [1, 1, 1],
};

function lerp(a, b, t) { return a + (b - a) * t; }
function lerpColor(a, b, t) { return [lerp(a[0], b[0], t), lerp(a[1], b[1], t), lerp(a[2], b[2], t)]; }
function fmtTime(sec) {
  if (!(sec > 0)) return '00:00';
  const m = Math.floor(sec / 60), s = Math.floor(sec % 60);
  return (m < 10 ? '0' : '') + m + ':' + (s < 10 ? '0' : '') + s;
}

export default function boot() {
  /* ---------------- 运行时状态 ---------------- */
  let S = null;
  let E = null;
  const UI = { hud: [], trayOuter: [], trayInner: [] };
  let cam = { pos: CAM_BROADCAST.pos.slice(), target: CAM_BROADCAST.target.slice() };

  /* ---------------- 小工具 ---------------- */
  function scenePath(name) {
    const d = scene_dir();
    if (!d) return name;
    return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
  }
  function playerName(i) {
    if (S.mode === '2p') return i === 0 ? '玩家 1' : '玩家 2';
    return i === 0 ? '玩家' : '电脑';
  }
  function isAutoSide(side) {
    if (S.demo) return true;
    if (S.mode === 'cpu' && side === 1) return true;
    return S.autoplay && side === 0;
  }
  function groupIndex(arr, v) { return arr.indexOf(v); }
  function readPos(n) {
    const b = S.balls[n];
    if (!b.active || b.id < 0) return null;
    if (b.freshPos) return { x: b.freshPos.x, z: b.freshPos.z };
    const p = node_world_position(b.id);
    return { x: p.x, z: p.z };
  }
  function ballList() {
    const out = [];
    for (let n = 0; n < 16; ++n) {
      const p = readPos(n);
      out.push({ num: n, active: S.balls[n].active, x: p ? p.x : 0, z: p ? p.z : 0 });
    }
    return out;
  }
  function remainingOf(group) {
    let c = 0;
    for (const n of groupNums(group)) if (S.balls[n] && S.balls[n].active) ++c;
    return c;
  }
  function isOnEight(side) {
    const g = S.groups[side];
    return !!g && remainingOf(g) === 0;
  }
  function activeNonEightCount() {
    let c = 0;
    for (let n = 1; n <= 15; ++n) if (n !== RULES.eight && S.balls[n] && S.balls[n].active) ++c;
    return c;
  }

  /* ---------------- 音频 ---------------- */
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
  function playSfx(name, vol, pitch) {
    if (!S.soundOn || !S.audioOn) return;
    const v = audio_play(audioUrl(name), vol === undefined ? 0.7 : vol, 0, 'sfx');
    if (v > 0 && pitch) audio_set_pitch(v, pitch);
    return v;
  }
  function toggleMute() {
    S.soundOn = !S.soundOn;
    global_set('billiards.mute', S.soundOn ? 0 : 1);
    if (S.soundOn) bgmStart(); else bgmStop();
    log('billiards: mute ' + (S.soundOn ? 'off' : 'on'));
  }

  /* ---------------- 2D UI 构建 ---------------- */
  function buildHud() {
    const bar = sprite(640, 676, 1216, 72, ASSETS.hudBar, C.white, 1.0);
    UI.hud.push(bar);
    UI.cardBg = [];
    UI.cardName = [];
    UI.cardInfo = [];
    const xs = [208, 1072];
    for (let i = 0; i < 2; ++i) {
      UI.cardBg.push(sprite(xs[i], 676, 328, 54, ASSETS.cardOff, C.white, 1.0));
      UI.cardName.push(label(xs[i] - 146, 690, 19, playerName(i), C.text, {}));
      UI.cardInfo.push(label(xs[i] - 146, 664, 13, '', C.dim, {}));
      UI.hud.push(UI.cardBg[i], UI.cardName[i], UI.cardInfo[i]);
    }
    UI.status = labelCentered(640, 701, 22, '', C.gold, 520, { shadow: 2 });
    UI.hud.push(UI.status);

    // 底部：控制提示
    UI.hint1 = label(30, 54, 16, '鼠标瞄准 · 按住左键 / 空格蓄力 · 松开击球', C.dim, {});
    UI.hint2 = label(30, 30, 14, 'V 视角   M 静音   H 帮助   R 重开   Esc 菜单', C.dim, {});
    UI.hud.push(UI.hint1, UI.hint2);

    // 底部右侧：力度面板
    UI.powerPanel = sprite(1100, 52, 340, 68, ASSETS.powerPanel, C.white, 1.0);
    UI.powerCaption = label(956, 60, 16, '力度', C.dim, {});
    UI.powerValue = labelRight(1250, 60, 17, '0%', C.gold, 80, {});
    UI.powerBg = sprite(1108, 34, 274, 14, null, [0.02, 0.04, 0.05], 0.65);
    UI.powerFill = sprite(975, 34, 4, 12, null, C.teal, 0.95);
    UI.powerFrame = sprite(1108, 34, 280, 20, ASSETS.powerFrame, C.white, 0.9);
    UI.hud.push(UI.powerPanel, UI.powerCaption, UI.powerValue, UI.powerBg, UI.powerFill, UI.powerFrame);
    setNodeActive(UI.powerFill, 0);

    // 顶部中央：已进球托盘（外圈 + 白色内芯；不在 UI.hud 列表里，单独按显示状态切换）
    for (let i = 0; i < 15; ++i) {
      const o = dot(640, 660, 7.5, C.white, 1.0);
      const inn = dot(640, 660, 3.0, C.white, 1.0);
      setNodeActive(o, 0); setNodeActive(inn, 0);
      UI.trayOuter.push(o); UI.trayInner.push(inn);
    }

    // 中央提示条
    UI.toastPanel = sprite(640, 128, 520, 50, ASSETS.toast, C.white, 1.0);
    UI.toastLabel = labelCentered(640, 141, 21, '', C.gold, 500, {});
    setNodeActive(UI.toastPanel, 0); setNodeActive(UI.toastLabel, 0);
  }

  function buildResult() {
    const ids = [];
    ids.push(sprite(640, 360, 1280, 720, null, [0.006, 0.012, 0.018], 0.72));
    ids.push(sprite(640, 360, 580, 360, ASSETS.panel, C.white, 1.0));
    ids.push(labelCentered(640, 488, 46, '', C.gold, 540, { shadow: 3 }));
    ids.push(labelCentered(640, 422, 21, '', C.text, 540, {}));
    ids.push(labelCentered(640, 374, 19, '', C.text, 540, {}));
    ids.push(labelCentered(640, 338, 14, '', C.dim, 540, {}));
    ids.push(sprite(640, 288, 320, 48, ASSETS.btnHover, C.white, 1.0));
    ids.push(labelCentered(640, 299, 19, '再来一局  (R / Enter)', C.gold, 320, {}));
    ids.push(sprite(640, 230, 320, 48, ASSETS.btn, C.white, 1.0));
    ids.push(labelCentered(640, 241, 18, '返回菜单  (Esc)', C.text, 320, {}));
    for (const id of ids) setNodeActive(id, 0);
    UI.result = {
      ids,
      title: ids[2], reason: ids[3], stats: ids[4], sub: ids[5],
      btn0: ids[6], btn0Label: ids[7], btn1: ids[8], btn1Label: ids[9],
    };
    UI.resultBtn = [{ x: 640, y: 288, w: 320, h: 48 }, { x: 640, y: 230, w: 320, h: 48 }];
  }

  function showHud(on) {
    S.hudVisible = on;
    for (const id of UI.hud) setNodeActive(id, on);
    if (!on) hideToast();
    refreshTray();
    updatePowerUi();
  }
  function refreshTray() {
    const show = S.hudVisible && !S.helpOpen && !S.resultShown;
    const list = show ? S.pottedOrder : [];
    for (let i = 0; i < 15; ++i) {
      const o = UI.trayOuter[i], inn = UI.trayInner[i];
      if (i >= list.length) { setNodeActive(o, 0); setNodeActive(inn, 0); continue; }
      const n = list[i];
      const info = BALLS[n];
      const x = 640 + (i - (list.length - 1) * 0.5) * 20.5;
      setDot(o, x, 660, 7.5, info.srgb, 1.0);
      setNodeActive(o, 1);
      const needCore = info.kind !== 'solid';
      if (needCore) {
        setDot(inn, x, 660, 3.0, info.kind === 'stripe' ? C.white : [0.93, 0.91, 0.86], 1.0);
        setNodeActive(inn, 1);
      } else {
        setNodeActive(inn, 0);
      }
    }
  }

  function toast(text, kind) {
    const col = kind === 'red' ? C.red : (kind === 'green' ? C.green : (kind === 'teal' ? C.teal : C.gold));
    setLabelText(UI.toastLabel, text);
    setLabelColorAlpha(UI.toastLabel, col, 1.0);
    S.toastTimer = 1.9;
    if (!S.resultShown && !S.helpOpen) {
      setNodeActive(UI.toastPanel, 1); setNodeActive(UI.toastLabel, 1);
    }
  }
  function hideToast() {
    S.toastTimer = 0;
    if (UI.toastPanel !== undefined) { setNodeActive(UI.toastPanel, 0); setNodeActive(UI.toastLabel, 0); }
  }

  function updatePowerUi() {
    if (UI.powerFill === undefined) return;
    const p = clamp(S.power, 0, 1);
    const w = 272 * p;
    if (p <= 0.001) {
      setNodeActive(UI.powerFill, 0);
    } else {
      setNodeActive(UI.powerFill, 1);
      setSpriteRect(UI.powerFill, 972 + w * 0.5, 34, Math.max(2, w), 12);
      let col;
      if (p < 0.5) col = lerpColor(C.teal, C.gold, p / 0.5);
      else col = lerpColor(C.gold, C.red, (p - 0.5) / 0.5);
      setSpriteColor(UI.powerFill, col, 0.95);
    }
    setLabelText(UI.powerValue, Math.round(p * 100) + '%');
  }

  function cardInfoText(side) {
    const g = S.groups[side];
    if (!g) return S.openTable ? '花色待定' : '—';
    const rem = remainingOf(g);
    if (rem === 0) return groupNameCn(g) + ' · 目标 8 号球';
    return groupNameCn(g) + ' · 剩 ' + rem;
  }
  function turnLabel() {
    if (S.mode === 'cpu') return S.turn === 0 ? '你的回合' : '电脑回合';
    return playerName(S.turn) + ' 回合';
  }
  function statusTitle() {
    if (S.phase === 'rolling') return '击球中…';
    if (S.phase === 'auto') {
      const think = S.auto && S.auto.stage === 'think';
      return turnLabel() + ' · ' + (think ? '思考中…' : '瞄准中…');
    }
    if (S.phase === 'aim') {
      let t = turnLabel();
      if (S.isBreak) t += ' · 开球';
      else if (S.charging) t += ' · 蓄力中';
      else {
        const g = S.groups[S.turn];
        if (g) t += ' · ' + (remainingOf(g) === 0 ? '打 8 号球' : groupNameCn(g));
        else if (S.openTable) t += ' · 花色待定';
      }
      return t;
    }
    return '';
  }
  function refreshHud() {
    if (!UI.cardBg) return;
    const active = (S.phase === 'aim' || S.phase === 'auto') ? S.turn : -1;
    for (let i = 0; i < 2; ++i) {
      setSpriteTexture(UI.cardBg[i], i === active ? ASSETS.cardOn : ASSETS.cardOff);
      const activeCol = i === active ? (i === 0 ? C.gold : C.teal) : C.dim;
      setLabelText(UI.cardName[i], playerName(i));
      setLabelColorAlpha(UI.cardName[i], i === active ? C.text : C.dim, 1.0);
      setLabelText(UI.cardInfo[i], cardInfoText(i));
      setLabelColorAlpha(UI.cardInfo[i], i === active ? activeCol : C.dim, 1.0);
    }
    const col = (S.phase === 'rolling') ? C.text : (S.turn === 0 ? C.gold : C.teal);
    setLabelText(UI.status, statusTitle());
    setLabelColorAlpha(UI.status, col, 1.0);
    refreshTray();
    updatePowerUi();
  }

  function updateToast(dt) {
    if (S.toastTimer > 0) {
      S.toastTimer -= dt;
      if (S.toastTimer <= 0) {
        if (UI.toastPanel !== undefined) { setNodeActive(UI.toastPanel, 0); setNodeActive(UI.toastLabel, 0); }
      }
    }
  }

  /* ---------------- 帮助 / 结算覆盖层 ---------------- */
  function openHelp() {
    if (S.helpOpen || S.resultShown) return;
    S.helpOpen = true;
    S.charging = false; S.chargeKind = ''; S.power = 0;
    showHud(false);
    UI.help.setActive(true);
  }
  function closeHelp() {
    if (!S.helpOpen) return;
    S.helpOpen = false;
    UI.help.setActive(false);
    showHud(true);
    refreshHud();
  }
  function canOpenHelp() {
    return S.phase === 'aim' && !isAutoSide(S.turn) && !S.charging && !S.resultShown;
  }

  function showResult() {
    S.resultShown = true;
    showHud(false);
    UI.help.setActive(false);
    const g = S.gameover;
    const won = (S.mode === 'cpu') ? (g.winner === 0) : true;
    for (const id of UI.result.ids) setNodeActive(id, 1);
    let title;
    if (S.mode === 'cpu') title = g.winner === 0 ? '胜 利' : '惜 败';
    else title = g.winner === 0 ? '玩家 1 获胜' : '玩家 2 获胜';
    setLabelText(UI.result.title, title);
    setLabelColorAlpha(UI.result.title, won ? C.gold : C.red, 1.0);
    setLabelText(UI.result.reason, g.reasonText);
    const totalPots = S.pots[0] + S.pots[1] + (g.winner !== undefined && g.eightPotted ? 1 : 0);
    setLabelText(UI.result.stats,
      '击球 ' + (S.shots[0] + S.shots[1]) + ' 次   ·   进球 ' + totalPots + ' 颗   ·   用时 ' + fmtTime(S.elapsed));
    let sub;
    if (S.mode === 'cpu') {
      sub = '本次战绩   胜 ' + global_get('billiards.wins') + '  ·  负 ' + global_get('billiards.losses');
    } else {
      sub = '双人对战 · 玩家 1 击球 ' + S.shots[0] + ' 次 · 玩家 2 击球 ' + S.shots[1] + ' 次';
    }
    setLabelText(UI.result.sub, sub);
    S.resultHover = -1;
  }

  /* ---------------- 相机 ---------------- */
  function desiredCamera() {
    const humanAim = S.mode !== 'cpu' || S.turn === 0;
    if (S.camMode === 1 && S.phase === 'aim' && humanAim && S.balls[0].active && !S.helpOpen) {
      const p = readPos(0);
      if (p) {
        const d = S.dir;
        const dd = TABLE.aim_view_distance, hh = TABLE.aim_view_height;
        return {
          pos: [p.x - d.x * dd, hh, p.z - d.z * dd],
          target: [p.x + d.x * 0.95, REST_Y, p.z + d.z * 0.95],
        };
      }
    }
    return { pos: CAM_BROADCAST.pos, target: CAM_BROADCAST.target };
  }
  function updateCamera(dt, snap) {
    const des = desiredCamera();
    const k = snap ? 1.0 : 1.0 - Math.exp(-7.0 * Math.min(dt, 0.05));
    cam.pos[0] = lerp(cam.pos[0], des.pos[0], k);
    cam.pos[1] = lerp(cam.pos[1], des.pos[1], k);
    cam.pos[2] = lerp(cam.pos[2], des.pos[2], k);
    cam.target[0] = lerp(cam.target[0], des.target[0], k);
    cam.target[1] = lerp(cam.target[1], des.target[1], k);
    cam.target[2] = lerp(cam.target[2], des.target[2], k);
    node_set_local_position(E.camera, cam.pos[0], cam.pos[1], cam.pos[2]);
    node_look_at(E.camera, cam.target[0], cam.target[1], cam.target[2]);
  }
  function screenToTable(sx, sy, planeY) {
    // 相机基：forward = normalize(target-pos)，right = normalize(cross(f, up))，up' = cross(right, f)
    let fx = cam.target[0] - cam.pos[0], fy = cam.target[1] - cam.pos[1], fz = cam.target[2] - cam.pos[2];
    let fl = Math.sqrt(fx * fx + fy * fy + fz * fz) || 1; fx /= fl; fy /= fl; fz /= fl;
    // right = f × up(0,1,0) = (fz*1 - fy*0? ) 直接算：cross(f, up) = (f.y*0 - f.z*1, f.z*0 - f.x*0, f.x*1 - f.y*0) = (-fz, 0, fx)
    let rx = -fz, ry = 0, rz = fx;
    let rl = Math.sqrt(rx * rx + rz * rz) || 1; rx /= rl; rz /= rl;
    // up' = right × forward
    const ux = ry * fz - rz * fy, uy = rz * fx - rx * fz, uz = rx * fy - ry * fx;
    const tanHalf = Math.tan(FOV * 0.5 * Math.PI / 180.0);
    const aspect = VIEW_W / VIEW_H;
    const nx = (sx / VIEW_W) * 2.0 - 1.0, ny = (sy / VIEW_H) * 2.0 - 1.0;
    let dx = fx + rx * nx * tanHalf * aspect + ux * ny * tanHalf;
    let dy = fy + ry * nx * tanHalf * aspect + uy * ny * tanHalf;
    let dz = fz + rz * nx * tanHalf * aspect + uz * ny * tanHalf;
    const dl = Math.sqrt(dx * dx + dy * dy + dz * dz) || 1; dx /= dl; dy /= dl; dz /= dl;
    if (Math.abs(dy) < 1e-5) return null;
    const t = (planeY - cam.pos[1]) / dy;
    if (t <= 0.05 || t > 30) return null;
    return { x: cam.pos[0] + dx * t, z: cam.pos[2] + dz * t };
  }

  /* ---------------- 球 / 物理 ---------------- */
  function zeroAllVelocities() {
    for (let n = 0; n < 16; ++n) {
      const b = S.balls[n];
      if (b && b.active && b.id >= 0) physics3d_set_velocity(b.id, { x: 0, y: 0, z: 0 });
    }
  }

  function spawnBallEntity(num, x, z) {
    const id = entity_spawn();
    S.spawnSeq += 1;
    node_set_name(id, 'ball_' + num + '_r' + S.spawnSeq);
    node_add_component(id, 'scene.Transform3D');
    node_set_number(id, 'scene.Transform3D', 'local.position.x', x);
    node_set_number(id, 'scene.Transform3D', 'local.position.y', REST_Y);
    node_set_number(id, 'scene.Transform3D', 'local.position.z', z);
    node_add_component(id, 'render.MeshRenderer');
    node_set_string(id, 'render.MeshRenderer', 'mesh_path', ASSETS.ballMesh);
    node_set_number(id, 'render.MeshRenderer', 'cast_shadow', 1);
    node_add_component(id, 'asset.PbrMaterial');
    node_set_number(id, 'asset.PbrMaterial', 'base_color.r', 1.0);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.g', 1.0);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.b', 1.0);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.a', 1.0);
    node_set_number(id, 'asset.PbrMaterial', 'metallic', 0.0);
    node_set_number(id, 'asset.PbrMaterial', 'roughness', 0.16);
    node_set_number(id, 'asset.PbrMaterial', 'side', 0);
    node_set_number(id, 'asset.PbrMaterial', 'alpha_mode', 0);
    node_set_number(id, 'asset.PbrMaterial', 'shading_model', 1);
    node_set_number(id, 'asset.PbrMaterial', 'clearcoat', 0.72);
    node_set_number(id, 'asset.PbrMaterial', 'clearcoat_roughness', 0.055);
    node_set_number(id, 'asset.PbrMaterial', 'env_intensity', 1.25);
    node_set_string(id, 'asset.PbrMaterial', 'base_color_texture', ASSETS.ballTex(num));
    node_add_component(id, 'physics.RigidBody3D');
    node_set_number(id, 'physics.RigidBody3D', 'body_type', 2);
    node_set_number(id, 'physics.RigidBody3D', 'mass', PHYSICS.ball_mass);
    node_set_number(id, 'physics.RigidBody3D', 'linear_damping', PHYSICS.ball_linear_damping);
    node_set_number(id, 'physics.RigidBody3D', 'angular_damping', PHYSICS.ball_angular_damping);
    node_set_number(id, 'physics.RigidBody3D', 'gravity_scale', 1.0);
    node_set_bool(id, 'physics.RigidBody3D', 'ccd_enabled', 1);
    node_set_bool(id, 'physics.RigidBody3D', 'can_sleep', 1);
    node_add_component(id, 'physics.Collider3D');
    node_set_number(id, 'physics.Collider3D', 'shape_type', 0);
    node_set_number(id, 'physics.Collider3D', 'radius', R);
    node_set_number(id, 'physics.Collider3D', 'density', 1.0);
    node_set_number(id, 'physics.Collider3D', 'friction', PHYSICS.ball_friction);
    node_set_number(id, 'physics.Collider3D', 'restitution', PHYSICS.ball_restitution);
    // 注意：collision_mask 默认即全 1；不要从 JS 写 4294967295（float 精度会溢出成 0 → 不与任何东西碰撞）
    const b = S.balls[num];
    b.id = id;
    b.active = true;
    b.freshPos = { x: x, z: z };
    S.ballByEntity[id] = num;
    return id;
  }

  function respawnCue() {
    const list = ballList();
    const spot = findFreeSpot(TABLE.head_spot_x, 0, list, 0, R);
    spawnBallEntity(0, spot.x, spot.z);
    log('billiards: respawn cue x=' + spot.x.toFixed(3) + ' z=' + spot.z.toFixed(3));
  }
  function respotEight() {
    const list = ballList();
    const spot = findFreeSpot(TABLE.rack_apex_x, 0, list, 8, R);
    spawnBallEntity(8, spot.x, spot.z);
    log('billiards: respot eight x=' + spot.x.toFixed(3) + ' z=' + spot.z.toFixed(3));
  }

  function potBall(n) {
    const b = S.balls[n];
    if (!b.active) return;
    b.active = false;
    const id = b.id;
    b.id = -1; b.freshPos = null;
    if (id >= 0) {
      entity_destroy(id);
      delete S.ballByEntity[id];
    }
    if (S.phase === 'rolling' && S.shot) {
      if (n === 0) {
        S.shot.scratch = true;
        log('billiards: pot ball=0 scratch=1');
        playSfx('pocket', 0.75, 0.85);
      } else {
        S.shot.potted.push(n);
        log('billiards: pot ball=' + n + ' side=' + S.shot.shooter);
        playSfx('pocket', 0.75, 1.0 + (n % 4) * 0.03);
      }
    }
  }

  /* ---------------- 瞄准 / 出杆 ---------------- */
  function setDirFromAngle(a) {
    S.aimAngle = a;
    S.dir = { x: Math.cos(a), z: Math.sin(a) };
  }
  function currentDir() {
    return { x: Math.cos(S.aimAngle), z: Math.sin(S.aimAngle) };
  }
  function aimAtRack() {
    const cue = readPos(0);
    if (!cue) return;
    let target = null;
    for (let n = 1; n <= 15; ++n) {
      const b = S.balls[n];
      if (!b.active) continue;
      const p = readPos(n);
      if (!target || p.x < target.x) target = { x: p.x, z: p.z, num: n };
    }
    if (target) setDirFromAngle(Math.atan2(target.z - cue.z, target.x - cue.x));
  }
  function aimAtPoint(x, y) {
    const cue = readPos(0);
    if (!cue) return false;
    const tp = screenToTable(x, y, REST_Y);
    if (!tp) return false;
    if (tp.x < -HALF_L - 0.22 || tp.x > HALF_L + 0.22 || tp.z < -HALF_W - 0.22 || tp.z > HALF_W + 0.22) return false;
    const dx = tp.x - cue.x, dz = tp.z - cue.z;
    if (dx * dx + dz * dz < 0.02 * 0.02) return false;
    setDirFromAngle(Math.atan2(dz, dx));
    return true;
  }

  function startCharge(kind) {
    if (S.phase !== 'aim' || isAutoSide(S.turn) || S.aimLock > 0 || S.charging || S.helpOpen || S.resultShown) return;
    S.charging = true;
    S.chargeKind = kind;
    S.power = 0;
  }

  function shootCue(dir, power, shooter, source) {
    if (!S.physicsOk) {
      log('billiards: physics3d unavailable (build with -DMAQUE_PHYSICS3D_BACKEND=rapier)');
      toast('当前构建未启用 3D 物理（需要 Rapier3D 构建）', 'red');
      return false;
    }
    if (!S.balls[0].active || S.balls[0].id < 0) return false;
    let dx = dir.x, dz = dir.z;
    const l = len2(dx, dz) || 1; dx /= l; dz /= l;
    const p = clamp(power, SHOT.min_power, 1.0);
    const speed = SHOT.min_speed + p * (SHOT.max_speed - SHOT.min_speed);
    const rc = physics3d_set_velocity(S.balls[0].id, { x: dx * speed, y: 0, z: dz * speed });
    if (rc <= 0) {
      log('billiards: shot rejected rc=' + rc);
      return false;
    }
    if (S.tracePhys) {
      const v0 = physics3d_get_velocity(S.balls[0].id);
      const p0 = node_world_position(S.balls[0].id);
      log('billiards: dbg shot cue p=(' + p0.x.toFixed(3) + ',' + p0.y.toFixed(3) + ',' + p0.z.toFixed(3)
        + ') v=(' + v0.x.toFixed(2) + ',' + v0.y.toFixed(2) + ',' + v0.z.toFixed(2) + ') id=' + S.balls[0].id);
    }
    S.lastShotDir = { x: dx, z: dz };
    S.lastCuePull = SHOT.cue_pull_min + p * (SHOT.cue_pull_max - SHOT.cue_pull_min);
    S.strikeT = 0.0;
    const groupsBefore = [S.groups[0], S.groups[1]];
    const rem0 = groupsBefore[0] ? remainingOf(groupsBefore[0]) : -1;
    const rem1 = groupsBefore[1] ? remainingOf(groupsBefore[1]) : -1;
    S.shot = {
      shooter: shooter, wasBreak: S.isBreak, potted: [], firstContact: -1, railAfter: false,
      scratch: false, timer: 0.0, settleTimer: 0.0, openBefore: S.openTable,
      groupsBefore: groupsBefore, onEightBefore: isOnEight(shooter),
      remainingBefore: [rem0, rem1], power: p, speed: speed, source: source,
      onlyEightBefore: S.openTable && activeNonEightCount() === 0, eightOnBreak: false,
    };
    S.shots[shooter] += 1;
    S.phase = 'rolling';
    S.charging = false; S.chargeKind = ''; S.power = 0;
    S.auto = null;
    S.aimLock = 0;
    hideGuides();
    log('billiards: shot side=' + shooter + ' n=' + S.shots[shooter] + ' power=' + p.toFixed(3)
      + ' speed=' + speed.toFixed(2) + ' dir=' + dx.toFixed(3) + ',' + dz.toFixed(3) + ' src=' + source + ' f=' + S.frame);
    playSfx('cue', 0.85, 0.95 + p * 0.12);
    return true;
  }

  function fireHumanShot() {
    if (S.phase !== 'aim' || !S.charging) return;
    const p = clamp(S.power, SHOT.min_power, 1.0);
    if (!S.soundOn) { /* 静音时不出声 */ }
    S.charging = false; S.chargeKind = '';
    shootCue(S.dir, p, S.turn, 'human');
  }

  /* ---------------- 引导线 / 球杆 ---------------- */
  function hideGuides() {
    if (!E) return;
    for (const id of E.dots) setNodeActive(id, 0);
    for (const id of [E.cueRing, E.ghostRing, E.targetRing]) setNodeActive(id, 0);
  }
  function placeCue(cue, dir, pull, y, tilt) {
    const dist = R + SHOT.cue_rest_gap + pull;
    node_set_local_position(E.cue, cue.x - dir.x * dist, y, cue.z - dir.z * dist);
    node_set_local_rotation(E.cue, tilt, Math.atan2(dir.x, dir.z), 0);
    setNodeActive(E.cue, 1);
  }
  function hideCue() { setNodeActive(E.cue, 0); }

  function updateAimGuide(dt) {
    const aiming = (S.phase === 'aim' || S.phase === 'auto') && !S.helpOpen && !S.resultShown && S.balls[0].active;
    const cue = readPos(0);
    if (!cue) { hideGuides(); hideCue(); return; }
    const dir = S.dir;
    if (aiming) {
      const pull = SHOT.cue_pull_min + clamp(S.power, 0, 1) * (SHOT.cue_pull_max - SHOT.cue_pull_min);
      placeCue(cue, dir, pull, REST_Y, SHOT.cue_tilt);
    } else if (S.phase === 'rolling' && S.strikeT < SHOT.strike_time && S.lastShotDir && S.lastCuePos) {
      const t = clamp(S.strikeT / SHOT.strike_time, 0, 1);
      const q = clamp(t / 0.45, 0, 1);
      const pull = lerp(S.lastCuePull, -0.018, q);
      placeCue(S.lastCuePos, S.lastShotDir, pull, REST_Y, SHOT.cue_tilt);
    } else {
      hideCue();
    }
    if (!aiming) { hideGuides(); return; }

    const balls = ballList();
    const pred = predictAim(cue.x, cue.z, dir, balls, 4.0);
    const N1 = TABLE.guide_dots, N2 = TABLE.guide_bounce_dots;
    let used = 0;
    const putDot = (x, z) => {
      if (used >= E.dots.length) return;
      const id = E.dots[used++];
      node_set_local_position(id, x, 0.010, z);
      node_set_local_scale(id, 0.2, 0.2, 0.2);
      setNodeActive(id, 1);
    };
    const target = pred.kind === 'ball' ? E.balls[pred.target] : null;
    let mainEnd;
    if (pred.kind === 'ball') mainEnd = pred.t - R * 1.1;
    else mainEnd = pred.t;
    const start = R + 0.035;
    const mainLen = Math.max(0, mainEnd - start);
    if (mainLen > 0.02) {
      const spacing = Math.max(0.075, mainLen / N1);
      const count = Math.min(N1, Math.max(1, Math.floor(mainLen / spacing) + 1));
      for (let i = 0; i < count; ++i) {
        const d = start + i * spacing;
        if (d > mainEnd) break;
        putDot(cue.x + dir.x * d, cue.z + dir.z * d);
      }
    }
    // 幽灵球 / 目标球 / 白球环
    const ringY = 0.009;
    node_set_local_position(E.cueRing, cue.x, ringY, cue.z);
    const pulse = 1.0 + 0.05 * Math.sin(S.time * 5.0);
    node_set_local_scale(E.cueRing, R * 1.32 * pulse, 0.14, R * 1.32 * pulse);
    setNodeActive(E.cueRing, 1);
    if (pred.kind === 'ball' && target) {
      node_set_local_position(E.ghostRing, pred.ghost.x, ringY, pred.ghost.z);
      node_set_local_scale(E.ghostRing, R * 1.16, 0.14, R * 1.16);
      setNodeActive(E.ghostRing, 1);
      node_set_local_position(E.targetRing, target.x, ringY, target.z);
      node_set_local_scale(E.targetRing, R * 1.4, 0.14, R * 1.4);
      setNodeActive(E.targetRing, 1);
      // 目标球预测方向（最多 N2 个点，碰到库边/越界就停）
      const od = pred.objDir;
      let free = N2;
      for (let i = 0; i < N2 && used < E.dots.length; ++i) {
        const d = R + 0.05 + i * 0.082;
        const x = target.x + od.x * d, z = target.z + od.z * d;
        if (Math.abs(x) > MAX_BALL_X - R * 0.4 || Math.abs(z) > MAX_BALL_Z - R * 0.4) break;
        // 简单避开其他球（预测线穿过球堆就停）
        let blocked = false;
        for (let k = 1; k < 16; ++k) {
          if (k === pred.target) continue;
          const b = balls[k];
          if (!b.active) continue;
          if (dist2(x, z, b.x, b.z) < R * 0.9) { blocked = true; break; }
        }
        if (blocked) break;
        putDot(x, z);
        free -= 1;
        if (free <= 0) break;
      }
    } else {
      setNodeActive(E.ghostRing, 0);
      setNodeActive(E.targetRing, 0);
      if (pred.kind === 'rail' && pred.railNormal) {
        const n = pred.railNormal;
        const dotDir = dir.x * n.x + dir.z * n.z;
        const rx = dir.x - 2 * dotDir * n.x, rz = dir.z - 2 * dotDir * n.z;
        for (let i = 0; i < N2 && used < E.dots.length; ++i) {
          const d = 0.045 + i * 0.082;
          const x = pred.end.x + rx * d, z = pred.end.z + rz * d;
          if (Math.abs(x) > MAX_BALL_X + 0.06 || Math.abs(z) > MAX_BALL_Z + 0.06) break;
          putDot(x, z);
        }
      }
    }
    for (let i = used; i < E.dots.length; ++i) setNodeActive(E.dots[i], 0);
  }

  /* ---------------- 回合流程 ---------------- */
  function computePlan(side) {
    const cue = readPos(0);
    if (!cue) return null;
    return planShot({
      cue: cue, balls: ballList(), isBreak: S.isBreak, open: S.openTable,
      group: S.groups[side], onEight: isOnEight(side) || (S.openTable && activeNonEightCount() === 0), pockets: POCKETS,
    });
  }

  function beginTurn(side, initial) {
    S.turn = side;
    S.charging = false; S.chargeKind = ''; S.power = 0;
    S.aimLock = SHOT.turn_lock;
    S.auto = null;
    if (initial) {
      if (S.mode === 'cpu') setDirFromAngle(0);
      aimAtRack();
    } else {
      setDirFromAngle(Math.atan2(S.dir.z, S.dir.x));
    }
    if (isAutoSide(side)) {
      if (!S.physicsOk) {
        S.phase = 'aim'; S.aimLock = 999; S.auto = null;
        toast('当前构建未启用 3D 物理（需要 Rapier3D 构建）', 'red');
        refreshHud();
        return;
      }
      let plan = computePlan(side);
      if (!plan) plan = { kind: 'safety', dir: { x: 1, z: 0 }, power: AI.safety_power, target: -1, pocket: null, cut: 1 };
      setDirFromAngle(Math.atan2(plan.dir.z, plan.dir.x));
      const scale = S.fastAuto ? 0.22 : 1.0;
      const think = (initial ? 0.45 : AI.think_time) * scale;
      S.auto = { side: side, stage: 'think', timer: think, total: think, plan: plan, chargeTotal: Math.max(0.05, AI.aim_time * scale) };
      S.phase = 'auto';
      log('billiards: auto side=' + side + ' plan=' + plan.kind + ' target=' + plan.target
        + ' pocket=' + (plan.pocket || '-') + ' cut=' + (plan.cut !== undefined ? plan.cut.toFixed(2) : '-')
        + ' power=' + plan.power.toFixed(2) + (plan.kind === 'break' ? ' break=1' : ''));
    } else {
      S.phase = 'aim';
      log('billiards: turn side=' + side + ' break=' + (S.isBreak ? 1 : 0) + ' lock=' + SHOT.turn_lock);
    }
    refreshHud();
  }

  function endGame(winner, reasonText, extra) {
    S.phase = 'gameover';
    S.gameover = { winner: winner, reasonText: reasonText, eightPotted: !!(extra && extra.eightPotted) };
    S.charging = false; S.auto = null; S.power = 0;
    zeroAllVelocities();
    hideGuides(); hideCue();
    const s = S.shots[0] + ',' + S.shots[1];
    const p = S.pots[0] + ',' + S.pots[1];
    if (S.mode === 'cpu' && !S.demo) {
      if (winner === 0) global_set('billiards.wins', global_get('billiards.wins') + 1);
      else global_set('billiards.losses', global_get('billiards.losses') + 1);
    }
    log('billiards: gameover winner=' + winner + ' reason=' + (extra && extra.key ? extra.key : 'win')
      + ' shots=' + s + ' pots=' + p + ' frames=' + S.frame + ' time=' + S.elapsed.toFixed(2));
    playSfx(winner === 0 || S.mode === '2p' ? 'win' : 'lose', 0.8, 1.0);
    showResult();
    refreshHud();
  }

  function resolveShot() {
    const sh = S.shot;
    if (!sh) return;
    S.shot = null;
    zeroAllVelocities();
    const shooter = sh.shooter;
    const res = resolveShotRules({
      shooter: shooter, groupsBefore: sh.groupsBefore, openBefore: sh.openBefore,
      onEightBefore: sh.onEightBefore, remainingBefore: sh.remainingBefore, wasBreak: sh.wasBreak,
      firstContact: sh.firstContact, railAfter: sh.railAfter, scratch: sh.scratch, potted: sh.potted,
      onlyEightBefore: sh.onlyEightBefore,
    });

    S.pots[shooter] += res.pottedNon8.length;
    for (const n of res.pottedNon8) if (S.pottedOrder.indexOf(n) < 0) S.pottedOrder.push(n);
    S.isBreak = false;

    const head = 'billiards: resolve shooter=' + shooter + ' potted=' + res.pottedAll.join(',')
      + ' first=' + sh.firstContact + ' rail=' + (sh.railAfter ? 1 : 0) + ' scratch=' + (sh.scratch ? 1 : 0)
      + ' foul=' + (res.foul ? 1 : 0) + ' reason=' + res.reasonKey;

    if (res.gameover) {
      log(head + ' keep=0 next=-1 open=' + (S.openTable ? 1 : 0) + ' f=' + S.frame);
      endGame(res.gameover.winner, res.gameover.reasonText, { key: res.gameover.reasonKey, eightPotted: true });
      return;
    }

    if (res.respotEight) respotEight();
    if (res.assignedGroup) {
      S.groups = res.groupsAfter.slice();
      S.openTable = res.openAfter;
      log('billiards: groups p0=' + S.groups[0] + ' p1=' + S.groups[1] + ' open=' + (S.openTable ? 1 : 0));
    }
    if (res.respawnCue) respawnCue();

    let toastText, toastKind;
    const assignedKey = res.assignedGroup ? 'groups' : (res.respotEight ? 'eight_break' : '');
    if (res.foul) {
      toastText = '犯规：' + res.reasonText; toastKind = 'red';
    } else if (res.respotEight) {
      toastText = '开球打进 8 号 · 重摆 8 号球'; toastKind = 'gold';
    } else if (res.assignedGroup) {
      toastText = '花色确定：' + playerName(shooter) + ' → ' + groupNameCn(res.assignedGroup); toastKind = 'gold';
    } else if (res.keep) {
      toastText = res.pottedNon8.length > 0 ? '进球！继续击球' : '开球成功 · 继续击球'; toastKind = 'green';
    } else {
      toastText = res.pottedNon8.length > 0 ? '进球了 · 但换对手' : '换人'; toastKind = 'dim';
    }
    log(head + (assignedKey ? ' assigned=' + assignedKey : '') + ' keep=' + (res.keep ? 1 : 0)
      + ' next=' + res.nextTurn + ' open=' + (S.openTable ? 1 : 0) + ' f=' + S.frame);
    toast(toastText, toastKind);
    beginTurn(res.nextTurn, false);
    playSfx(res.foul ? 'foul' : 'turn', res.foul ? 0.7 : 0.45, 1.0);
  }

  function onShotSettled() {
    resolveShot();
  }

  function checkPots() {
    for (let n = 0; n < 16; ++n) {
      const b = S.balls[n];
      if (!b.active || b.id < 0) continue;
      const p = node_world_position(b.id);
      if (p.y < -0.25 || Math.abs(p.x) > APRON_SAFE_X || Math.abs(p.z) > APRON_SAFE_Z) {
        // 逃出桌面（理论上不会发生）：按最近袋口落袋
        log('billiards: escape ball=' + n + ' x=' + p.x.toFixed(2) + ' y=' + p.y.toFixed(3) + ' z=' + p.z.toFixed(2));
        potBall(n);
        continue;
      }
      const pocket = pocketAt(p.x, p.z);
      if (pocket) potBall(n);
    }
  }
  const APRON_SAFE_X = DERIVED.outer_x + 0.15;
  const APRON_SAFE_Z = DERIVED.outer_z + 0.15;

  function applyRollingFriction() {
    // 台呢滚动阻力：恒定减速 + 与速度成比例的阻尼（仅水平方向；每帧物理步进前施加）
    const decel = PHYSICS.rolling_decel, drag = PHYSICS.rolling_drag, mass = PHYSICS.ball_mass;
    for (let n = 0; n < 16; ++n) {
      const b = S.balls[n];
      if (!b.active || b.id < 0) continue;
      const v = physics3d_get_velocity(b.id);
      const sp = Math.sqrt(v.x * v.x + v.z * v.z);
      if (sp < 1e-4) continue;
      const f = decel * clamp(sp / 0.08, 0.0, 1.0) + drag * sp;
      physics3d_apply_force(b.id, { x: -f * (v.x / sp) * mass, y: 0, z: -f * (v.z / sp) * mass });
    }
  }

  function allSettled(dt) {
    let moving = false;
    for (let n = 0; n < 16; ++n) {
      const b = S.balls[n];
      if (!b.active || b.id < 0) continue;
      const v = physics3d_get_velocity(b.id);
      const w = physics3d_get_angular_velocity(b.id);
      const sp = Math.sqrt(v.x * v.x + v.z * v.z);
      const asp = Math.sqrt(w.x * w.x + w.z * w.z);
      if (sp > PHYSICS.settle_lin || asp > PHYSICS.settle_ang) { moving = true; break; }
    }
    if (moving) { S.shot.settleTimer = 0; return false; }
    S.shot.settleTimer += dt;
    return S.shot.settleTimer >= PHYSICS.settle_hold;
  }

  /* ---------------- 输入 ---------------- */
  function toggleCamera() {
    S.camMode = S.camMode === 0 ? 1 : 0;
    log('billiards: camera mode=' + S.camMode);
  }
  function restart() {
    if (S.leaving) return;
    S.leaving = true;
    director_load_scene(scenePath('game.scn'));
  }
  function goMenu() {
    if (S.leaving) return;
    S.leaving = true;
    log('billiards: exit to menu');
    director_load_scene(scenePath('menu.scn'));
  }
  function onResultClick(x, y) {
    for (let i = 0; i < UI.resultBtn.length; ++i) {
      const b = UI.resultBtn[i];
      if (pointInRect(x, y, b.x, b.y, b.w, b.h)) {
        if (i === 0) restart(); else goMenu();
        return;
      }
    }
  }
  function updateResultHover(x, y) {
    let hit = -1;
    for (let i = 0; i < UI.resultBtn.length; ++i) {
      const b = UI.resultBtn[i];
      if (pointInRect(x, y, b.x, b.y, b.w, b.h)) { hit = i; break; }
    }
    if (hit === S.resultHover) return;
    S.resultHover = hit;
    setSpriteTexture(UI.result.btn0, hit === 0 ? ASSETS.btnHover : ASSETS.btn);
    setSpriteTexture(UI.result.btn1, hit === 1 ? ASSETS.btnHover : ASSETS.btn);
    setLabelColorAlpha(UI.result.btn0Label, hit === 0 ? C.gold : C.text, 1.0);
    setLabelColorAlpha(UI.result.btn1Label, hit === 1 ? C.gold : C.text, 1.0);
  }

  function on_pointer_move(target, x, y) {
    if (!S) return;
    if (S.phase === 'gameover') { updateResultHover(x, y); return; }
    if (S.helpOpen || S.resultShown) return;
    if (S.phase === 'aim' && !isAutoSide(S.turn) && S.aimLock <= 0) {
      aimAtPoint(x, y);
    }
  }
  function on_pointer_down(target, x, y) {
    if (!S || S.leaving) return;
    if (S.helpOpen) { closeHelp(); return; }
    if (S.phase === 'gameover') { onResultClick(x, y); return; }
    if (S.phase !== 'aim' || isAutoSide(S.turn) || S.aimLock > 0) return;
    aimAtPoint(x, y);
    startCharge('mouse');
  }
  function on_pointer_up(target, x, y) {
    if (!S || S.leaving) return;
    if (S.helpOpen || S.phase !== 'aim') return;
    if (S.charging && S.chargeKind === 'mouse') fireHumanShot();
  }
  function on_key_down(target, k) {
    if (!S || S.leaving) return;
    if (k === KEY.M) { toggleMute(); return; }
    if (k === KEY.H) {
      if (S.helpOpen) closeHelp();
      else if (canOpenHelp()) openHelp();
      return;
    }
    if (S.helpOpen) {
      if (k === KEY.ESC) closeHelp();
      return;
    }
    if (S.phase === 'gameover') {
      if (k === KEY.R || k === KEY.ENTER || k === KEY.SPACE) restart();
      else if (k === KEY.ESC) goMenu();
      return;
    }
    if (k === KEY.R) { restart(); return; }
    if (k === KEY.ESC) { goMenu(); return; }
    if (k === KEY.V) { toggleCamera(); return; }
    if (S.phase === 'aim' && !isAutoSide(S.turn)) {
      if (k === KEY.SPACE) startCharge('key');
    }
  }
  function on_key_up(target, k) {
    if (!S || S.leaving) return;
    if (k === KEY.SPACE && S.charging && S.chargeKind === 'key') fireHumanShot();
  }
  function on_destroy() {
    // 背景音乐跨场景保留（global 记录 voice）；这里不需要停。
  }

  /* ---------------- 生命周期 ---------------- */
  function on_start() {
    E = {
      camera: entity_find('camera'), cue: entity_find('cue'),
      dots: [], cueRing: entity_find('cue_ring'), ghostRing: entity_find('ghost_ring'),
      targetRing: entity_find('target_ring'), balls: [], railIds: {},
    };
    const totalDots = TABLE.guide_dots + TABLE.guide_bounce_dots;
    for (let i = 0; i < totalDots; ++i) {
      const id = entity_find('guide_dot_' + i);
      if (id >= 0) { E.dots.push(id); setNodeActive(id, 0); }
    }
    for (const rid of [E.cueRing, E.ghostRing, E.targetRing]) if (rid >= 0) setNodeActive(rid, 0);
    for (let i = 0; i < 64; ++i) {
      const id = entity_find('rail_' + i);
      if (id < 0) break;
      E.railIds[id] = true;
    }
    const soundEnv = env('MAQUE_AUDIO');
    const audioOn = !(soundEnv === 'off' || soundEnv === 'null' || soundEnv === '0');
    const modeGlobal = global_get_text('billiards.mode');
    const mode = modeGlobal === '2p' ? '2p' : 'cpu';
    const demo = env('MAQUE_BILLIARDS_DEMO') === '1';
    const autoplay = demo || env('MAQUE_BILLIARDS_AUTOPLAY') === '1';
    const muteEnv = env('MAQUE_BILLIARDS_MUTE') === '1';
    const muteGlobal = global_has('billiards.mute') && global_get('billiards.mute') !== 0;
    const soundOn = !(muteEnv || muteGlobal);

    const physicsOk = physics3d_body_count() >= 0;
    S = {
      mode: mode, demo: demo, autoplay: autoplay, fastAuto: demo, soundOn: soundOn, audioOn: audioOn, physicsOk: physicsOk,
      tracePhys: env('MAQUE_BILLIARDS_TRACE_PHYS') === '1',
      bgmVoice: 0, phase: 'aim', time: 0.0, frame: 0, elapsed: 0.0, leaving: false,
      turn: 0, groups: [null, null], openTable: true, isBreak: true,
      shots: [0, 0], pots: [0, 0], pottedOrder: [], spawnSeq: 0,
      balls: [], ballByEntity: {},
      aimAngle: 0.0, dir: { x: 1, z: 0 }, power: 0.0, charging: false, chargeKind: '', aimLock: 0.0,
      camMode: 0, shot: null, auto: null, strikeT: 0.0, lastShotDir: null, lastCuePull: 0.0, lastCuePos: null,
      toastTimer: 0.0, helpOpen: false, hudVisible: true, resultShown: false, gameover: null, resultHover: -1,
    };

    for (const info of BALLS) {
      const id = entity_find('ball_' + info.number);
      S.balls.push({ num: info.number, kind: info.kind, active: id >= 0, id: id, freshPos: null });
      if (id >= 0) S.ballByEntity[id] = info.number;
    }
    E.balls = S.balls;

    // UI
    UI.hud.length = 0; UI.trayOuter.length = 0; UI.trayInner.length = 0;
    buildHud();
    buildResult();
    UI.help = createHelpOverlay();

    // 初始朝向：朝三角架顶点
    setDirFromAngle(0);
    aimAtRack();
    cam.pos = CAM_BROADCAST.pos.slice();
    cam.target = CAM_BROADCAST.target.slice();
    updateCamera(0, true);
    bgmStart();

    log('billiards: ready mode=' + S.mode + ' demo=' + (demo ? 1 : 0) + ' autoplay=' + (autoplay ? 1 : 0)
      + ' balls=' + S.balls.length + ' bodies=' + physics3d_body_count() + ' rails=' + Object.keys(E.railIds).length
      + ' physics=' + (physicsOk ? 1 : 0));
    if (!physicsOk) log('billiards: ERROR 当前构建未启用 Rapier3D 物理；请用 -DMAQUE_PHYSICS3D_BACKEND=rapier 构建');

    showHud(true);
    beginTurn(0, true);
  }

  function update(dt) {
    if (!S || S.leaving) return;
    S.time += dt;
    S.frame += 1;
    if (S.phase !== 'gameover') S.elapsed += dt;

    // 新生成实体在下一帧开始前不再需要用 freshPos（此时物理步已写回世界矩阵）
    for (let n = 0; n < 16; ++n) {
      const b = S.balls[n];
      if (b && b.active && b.id >= 0) b.freshPos = null;
    }

    updateToast(dt);

    if (S.helpOpen) {
      updateAimGuide(dt);
      // 帮助打开时相机保持当前状态（只做冷却更新，不推进玩法）
      updateCamera(dt, false);
      return;
    }

    // 相机
    updateCamera(dt, false);

    if (S.phase === 'aim') {
      if (!isAutoSide(S.turn) && !S.resultShown) {
        if (S.aimLock > 0) S.aimLock = Math.max(0, S.aimLock - dt);
        if (S.aimLock <= 0 && !S.charging) {
          let turn = 0;
          if (input_key(KEY.A) > 0 || input_key(KEY.LEFT) > 0) turn -= 1;
          if (input_key(KEY.D) > 0 || input_key(KEY.RIGHT) > 0) turn += 1;
          if (turn !== 0) setDirFromAngle(S.aimAngle + turn * SHOT.aim_rate * dt);
        }
        if (!S.charging && S.aimLock <= 0 && input_key(KEY.SPACE) > 0) startCharge('key');
        if (S.charging) {
          S.power = Math.min(1.0, S.power + dt / SHOT.charge_time);
          if (S.chargeKind === 'key' && input_key(KEY.SPACE) === 0) fireHumanShot();
        }
        S.lastCuePos = readPos(0);
      }
      if (S.phase === 'aim' || S.phase === 'auto') updateAimGuide(dt);
      if (S.phase === 'aim') refreshHudLight();
    } else if (S.phase === 'auto') {
      const a = S.auto;
      if (a && a.plan) {
        setDirFromAngle(Math.atan2(a.plan.dir.z, a.plan.dir.x));
        S.aimLock = 0;
        a.timer -= dt;
        if (a.stage === 'think') {
          S.power = 0;
          if (a.timer <= 0) { a.stage = 'charge'; a.timer = a.chargeTotal; }
        } else {
          const t = clamp(1.0 - a.timer / Math.max(0.001, a.chargeTotal), 0, 1);
          S.power = a.plan.power * t;
          if (a.timer <= 0) {
            S.power = a.plan.power;
            S.lastCuePos = readPos(0);
            if (!shootCue(a.plan.dir, a.plan.power, a.side, 'auto')) {
              a.timer = 0.06; // 刚重摆的球体在下一物理步建体；稍后重试
            }
          }
        }
      }
      if (S.phase === 'auto') {
        updateAimGuide(dt);
        refreshHudLight();
      }
    } else if (S.phase === 'rolling') {
      if (S.shot) {
        S.strikeT += dt;
        S.shot.timer += dt;
        if (S.strikeT < SHOT.strike_time && S.lastShotDir && S.lastCuePos) {
          // 出杆动画：球杆向前送杆
        } else {
          hideCue();
        }
        applyRollingFriction();
        checkPots();
        if (S.tracePhys && (S.frame % 30 === 0 || (S.shot && S.shot.timer < 0.42)) && S.shot) {
          let mx = 0, mw = 0, mvN = 0, mxN = -1, mwN = -1;
          for (let n = 0; n < 16; ++n) {
            const b = S.balls[n];
            if (!b.active || b.id < 0) continue;
            const v = physics3d_get_velocity(b.id), w = physics3d_get_angular_velocity(b.id);
            const sp = Math.sqrt(v.x * v.x + v.z * v.z), asp = Math.sqrt(w.x * w.x + w.z * w.z);
            if (sp > PHYSICS.settle_lin || asp > PHYSICS.settle_ang) mvN += 1;
            if (sp > mx) { mx = sp; mxN = n; }
            if (asp > mw) { mw = asp; mwN = n; }
          }
          log('billiards: phys t=' + S.shot.timer.toFixed(2) + ' maxv=' + mx.toFixed(3) + '#' + mxN
            + ' maxw=' + mw.toFixed(2) + '#' + mwN + ' moving=' + mvN + ' settle=' + S.shot.settleTimer.toFixed(2));
        }
        if (S.shot) {
          if (S.shot.timer >= PHYSICS.max_shot_time) {
            log('billiards: shot timeout t=' + S.shot.timer.toFixed(2));
            zeroAllVelocities();
            onShotSettled();
          } else if (allSettled(dt)) {
            onShotSettled();
          }
        }
      } else {
        hideCue();
      }
      if (S.phase !== 'gameover' && S.phase !== 'aim' && S.phase !== 'auto') updateAimGuide(dt);
      else if (S.phase === 'aim' || S.phase === 'auto') updateAimGuide(dt);
      refreshHudLight();
    } else if (S.phase === 'gameover') {
      hideCue(); hideGuides();
    }

    // 出杆动画：用上一帧的球位摆放前送球杆（放在 updateAimGuide 之外，rolling 分支里）
    if (S.phase === 'rolling' && S.shot && S.strikeT < SHOT.strike_time && S.lastShotDir && S.lastCuePos) {
      const t = clamp(S.strikeT / SHOT.strike_time, 0, 1);
      const q = clamp(t / 0.45, 0, 1);
      const pull = lerp(S.lastCuePull, -0.018, q);
      placeCue(S.lastCuePos, S.lastShotDir, pull, REST_Y, SHOT.cue_tilt);
    }
  }

  function refreshHudLight() {
    if (!S.hudVisible) return;
    updatePowerUi();
    // 状态文字只在阶段/回合/蓄力切换时可能改变：轻量每帧刷新（文本缓存命中时开销很小）
    setLabelText(UI.status, statusTitle());
    const col = (S.phase === 'rolling') ? C.text : (S.turn === 0 ? C.gold : C.teal);
    setLabelColorAlpha(UI.status, col, 1.0);
  }

  function physics_process(dt) {
    if (!S || S.phase !== 'rolling' || !S.shot) return;
    const n = physics3d_contact_count();
    if (n <= 0) return;
    let cueBallHit = -1, rail = false;
    for (let i = 0; i < n; ++i) {
      if (!physics3d_contact_pair(i)) continue;
      const a = physics3d_contact_a(i), b = physics3d_contact_b(i);
      const na = Object.prototype.hasOwnProperty.call(S.ballByEntity, a) ? S.ballByEntity[a] : -1;
      const nb = Object.prototype.hasOwnProperty.call(S.ballByEntity, b) ? S.ballByEntity[b] : -1;
      if (S.shot.firstContact < 0) {
        if (na === 0 && nb > 0) cueBallHit = nb;
        else if (nb === 0 && na > 0) cueBallHit = na;
      }
      if (S.shot.firstContact >= 0 || cueBallHit >= 0) {
        const ra = !!E.railIds[a], rb = !!E.railIds[b];
        if ((ra || rb) && (na >= 0 || nb >= 0)) rail = true;
        if ((ra || rb) && (na > 0 || nb > 0)) {
          // 球碰库音效（限制频率，确定性只依赖帧计时）
          if (!S.railSfxLock || S.time - S.railSfxLock > 0.07) {
            S.railSfxLock = S.time;
            playSfx('rail', 0.32, 0.9 + 0.15 * ((i % 5) / 4));
          }
        }
      }
    }
    if (S.shot.firstContact < 0 && cueBallHit >= 0) {
      S.shot.firstContact = cueBallHit;
      log('billiards: first_contact ball=' + cueBallHit + ' side=' + S.shot.shooter + ' f=' + S.frame);
      playSfx('clack', 0.55, 1.0);
    }
    if (rail) S.shot.railAfter = true;
  }

  return {
    on_start, update, physics_process, on_pointer_move, on_pointer_down, on_pointer_up,
    on_key_down, on_key_up, on_destroy,
  };
}
