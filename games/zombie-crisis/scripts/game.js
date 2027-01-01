/* 《僵尸危机》战斗主循环（game.scn 唯一脚本）。
 *
 * 夜班物流园 · 俯视角方块人生存射击。
 * 玩法：WASD 移动、鼠标瞄准、左键射击、空格闪避、1–5/滚轮切枪、P/Esc 暂停。
 * 波次全在脚本层（固定步长、自有 PRNG、无墙钟/无 Math.random）。
 *
 * 测试钩子（env，详见 README）：
 *   MAQUE_ZC_BOT=1 / MAQUE_ZC_GOD=1 / MAQUE_ZC_START_WAVE=n / MAQUE_ZC_SKIP_INTRO=1
 *   MAQUE_ZC_DIFFICULTY=0..3 / MAQUE_ZC_SEED=n / MAQUE_ZC_DEBUG=1 / MAQUE_ZC_HASH_AT=n
 *   MAQUE_ZC_LOADOUT=all|shotgun,mg,... / MAQUE_ZC_WEAPON=id / MAQUE_ZC_PREFER=id / MAQUE_ZC_BUFFS=...
 *   MAQUE_ZC_TEST=weapons（同步机制自检：重机枪贯穿 2 人、霰弹击退、火箭炸墙、伤害增益）
 *   MAQUE_ZC_BOT_WALL=1（自动演示火箭破墙）
 */
import { WORLD } from './gen/world.js';
import { ZONES, getZone } from './gen/zones.js';
import {
  VIEW, GAME, PLAYER, DIFFICULTIES, WEAPONS, WEAPON_BY_ID, ENEMY_BY_ID, BUFFS, BUFF_BY_ID,
  SUPPLIES, COLORS as C, waveCount, waveComposition, buildWaveQueue, enemyStats,
  waveClearBonus, spawnGapForWave, intermissionForWave, fmtInt,
} from './data.js';
import {
  sprite, label, setLabel, setLabelPos, setLabelAlpha, setLabelColor,
  setSpriteRect, setSpritePos, setSpriteColor, setSpriteTexture, setSpriteOpacity,
  setSpriteAngle, setSpriteZ, setActive, setNodesActive, setImageRect, setImageColor,
  setImageTexture, formatClock,
} from './lib/ui.js';
import {
  mulberry32, dirIndex, screenAngleDeg, resolveCircleRects, resolveBounds, distPointRect,
  circleRectOverlap, segmentBlocked, rayRectT, hashValues, approach, clamp,
} from './lib/mathx.js';
import {
  collectRayHits, shotDirections, shotgunDamage, comboMultiplier, pickDropKind,
  nextUsableWeapon, initialWeapons, startingAmmoFor,
} from './lib/combat.js';
import { FlowField } from './lib/flow.js';
import { createFx } from './lib/fx.js';
import { createHud } from './lib/hud.js';
import {
  THETA, SIN, COS, PX_PER_M, CAM_DIST, ZOOM, VIEW_HALF_W, VIEW_HALF_H,
  project as project3d, unproject as unproject3d, cameraPose,
  createMeshEntity, setMaterial, setPose, hide as hideEnt, show as showEnt,
  createCharRig, setCharRigActive, setCharRigMaterial, setCharRigTint, setCharRigLimbs, destroyCharRig,
} from './lib/render3d.js';
import * as AU from './lib/audio.js';

const W = VIEW.w, H = VIEW.h;
const KEY = {
  ESC: 1, SPACE: 2, ENTER: 3, LEFT: 6, RIGHT: 7, UP: 8, DOWN: 9,
  A: 65, B: 66, D: 68, H: 72, M: 77, P: 80, R: 82, S: 83, W: 87,
  ONE: 49, TWO: 50, THREE: 51, FOUR: 52, FIVE: 53, SIX: 54, SEVEN: 55,
};
const PK = { max: 28 };
const CELL = 256;
const FLOW_W = 2688, FLOW_H = 2400; // 局部流场窗口（56×50 格 @48px；覆盖全部刷怪半径；门洞至少 2 个自由格）

/* 世界扩展：4×4 个 2400×1600 货场平铺（9600×6400）；玩法坐标沿用旧 2D 像素（1m = 100px）。 */
const TW = WORLD.tileWidth || WORLD.width;
const TH = WORLD.tileHeight || WORLD.height;
const RX = WORLD.repeatX || 1;
const RY = WORLD.repeatY || 1;
const WW = WORLD.worldWidth || TW * RX;
const WH = WORLD.worldHeight || TH * RY;
const START_TX = (WORLD.startTile && WORLD.startTile.tx !== undefined) ? WORLD.startTile.tx : Math.floor((RX - 1) / 2);
const START_TY = (WORLD.startTile && WORLD.startTile.ty !== undefined) ? WORLD.startTile.ty : Math.floor((RY - 1) / 2);
const START_OX = START_TX * TW;
const START_OY = START_TY * TH;
const WB = { x0: 72, y0: 72, x1: WW - 72, y1: WH - 72 };
const GATE_ROAD = (WORLD.gates && WORLD.gates.road) || { y0: 710, y1: 1120 };
const GATE_ALLEY = (WORLD.gates && WORLD.gates.alley) || { x0: 1048, x1: 1184 };
const FENCE = WORLD.fence || { leftX: 80, rightX: 2316, topY: 80, bottomY: 1514, thick: 26, edgeX0: 72, edgeX1: 2328, edgeY0: 72, edgeY1: 1528 };

function envStr(name, def = '') {
  const v = env(name);
  return v === undefined || v === null || v === '' ? def : String(v);
}
function envNum(name, def) {
  const v = envStr(name, '');
  if (v === '') return def;
  const n = parseFloat(v);
  return isFinite(n) ? n : def;
}
function scenePath(name) {
  try {
    const d = scene_dir();
    if (!d) return name;
    return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
  } catch (e) { return name; }
}
function hasGlobal(k) {
  try { return typeof global_has === 'function' && global_has(k); } catch (e) { return false; }
}
function globalNum(k, def) {
  try { return hasGlobal(k) ? Number(global_get(k)) : def; } catch (e) { return def; }
}
function readInt(key, def) {
  try {
    if (typeof storage === 'undefined' || !storage || !storage.get) return def;
    const raw = storage.get(key);
    if (raw === undefined || raw === null || raw === '') return def;
    const n = parseInt(raw, 10);
    return isFinite(n) ? n : def;
  } catch (e) { return def; }
}
function saveInt(key, val) {
  try { if (typeof storage !== 'undefined' && storage && storage.set) storage.set(key, String(val)); } catch (e) { /* ignore */ }
}
function lightColor(c) {
  return [Math.min(1, 0.62 + c[0] * 0.5), Math.min(1, 0.62 + c[1] * 0.5), Math.min(1, 0.6 + c[2] * 0.5)];
}

export default function boot() {
  /* ------------------------------------------------------------------ */
  /* 启动配置 & 状态                                                      */
  /* ------------------------------------------------------------------ */
  const seed = (envNum('MAQUE_ZC_SEED', 20261231) >>> 0) || 1;
  let diffIdx = hasGlobal('zc.difficulty') ? Math.round(globalNum('zc.difficulty', 1)) : 1;
  const envDiff = envNum('MAQUE_ZC_DIFFICULTY', NaN);
  if (isFinite(envDiff)) diffIdx = Math.round(envDiff);
  diffIdx = clamp(diffIdx, 0, DIFFICULTIES.length - 1);
  const diff = DIFFICULTIES[diffIdx];
  const initialWave = Math.max(1, Math.floor(envNum('MAQUE_ZC_START_WAVE', 1)));
  const skipIntro = envStr('MAQUE_ZC_SKIP_INTRO') === '1';
  const bot = envStr('MAQUE_ZC_BOT') === '1';
  const god = envStr('MAQUE_ZC_GOD') === '1';
  const debug = envStr('MAQUE_ZC_DEBUG') === '1' || envStr('MAQUE_ZC_TRACE') === '1';
  const testKind = envStr('MAQUE_ZC_TEST');
  const botPref = envStr('MAQUE_ZC_PREFER');
  const botWall = envStr('MAQUE_ZC_BOT_WALL') === '1';
  const hashAt = Math.floor(envNum('MAQUE_ZC_HASH_AT', 0));
  const profile = envStr('MAQUE_ZC_PROFILE') === '1';
  // 调试/截图用：直接指定玩家初始世界坐标（世界 px，"x,y"）；默认从 START_TILE 出生点开始。
  let debugStartAt = null;
  {
    const raw = envStr('MAQUE_ZC_START_AT');
    if (raw) {
      const parts = raw.split(',');
      const sx = parseFloat(parts[0]), sy = parseFloat(parts[1]);
      if (parts.length === 2 && isFinite(sx) && isFinite(sy)) debugStartAt = [sx, sy];
    }
  }

  const S = {
    frame: 0, time: 0, seed, rng: mulberry32(seed), uidSeq: 0,
    difficultyIdx: diffIdx, diff, startWave: initialWave,
    wave: initialWave, phase: 'prep', prepT: skipIntro ? GAME.prepTimeSkip : GAME.prepTime,
    interT: 0, nextWave: 0, waveTotal: waveCount(initialWave, diff), waveComp: waveComposition(initialWave, diff),
    queue: [], spawnGap: spawnGapForWave(initialWave, diff), spawnTimer: 0.25,
    bossPending: false, bossSpawnT: 0, boss: null, bossDefeated: false, lastSpawnId: '',
    waveInfo: { total: waveCount(initialWave, diff), remaining: waveCount(initialWave, diff), killed: 0 },
    stats: { score: 0, kills: 0, time: 0, best: Math.max(0, readInt('zc.bestScore', 0)), bestWave: Math.max(0, readInt('zc.bestWave', 0)) },
    combo: { chain: 0, mult: 1, timer: 0 },
    overlay: 'play', overlayT: 0, overStats: null,
    banner: null, toast: null,
    player: {
      x: debugStartAt ? clamp(debugStartAt[0], 100, WW - 100) : START_OX + WORLD.playerSpawn.x,
      y: debugStartAt ? clamp(debugStartAt[1], 100, WH - 100) : START_OY + WORLD.playerSpawn.y,
      vx: 0, vy: 0,
      hp: PLAYER.hp, maxHp: PLAYER.hp, radius: PLAYER.radius,
      aimAngle: 0, dir: 2, fireCd: 0, autoSwitchT: 0, fireGuard: 0.25,
      dashT: 0, dashCd: 0, dashCooldown: PLAYER.dashCooldown, dashMax: PLAYER.dashCooldown,
      dashDirX: 1, dashDirY: 0, dashTrail: 0,
      invulnT: 0, hurtFlash: 0, leechAccum: 0,
      walkT: 0, recoil: 0,
      buffs: { damage: 0, rapid: 0, speed: 0, boost: 0, lifesteal: 0, shield: 0 },
    },
    weapons: initialWeapons(), weaponIndex: 0,
    enemies: [], bullets: [], pickups: [], rockets: [], grenades: [], mines: [], fireballs: [],
    shotSeq: 0, bulletAgg: new Map(),
    breakables: [], solids: [], solidRects: [], breakRects: [], blockRects: [],
    flow: null, flowTimer: 0, flowDirty: true, flowPx: 0, flowPy: 0, flowOX: 0, flowOY: 0,
    flowSeen: null, flowStamp: 0,
    losSeen: null, losStamp: 0,
    cam: { x: 0, y: 0, shake: 0 }, view: { x: 0, y: 0 },
    mouse: { sx: 810, sy: 290, wx: 0, wy: 0, hasPointer: false, visible: true, overEnemy: false },
    camId: -1, tiles: [], tileEnts: [], spawnPoints: [], lootTiles: {}, spatial: {}, animT: 0,
    playerRig: null, weaponEnts: {}, activeWeaponId: '', playerRing: -1, shieldRing: -1,
    worldW: WW, worldH: WH, startTx: START_TX, startTy: START_TY,
    fx: null, hud: null,
    bot, botPref, botWall, botState: { target: null, aimX: 0, aimY: 0, moveX: 0, moveY: 0, fire: false }, botSwitchCd: 0,
    god, debug, testMode: testKind !== '', testKind, testDone: 0, testPass: 0, testFail: 0,
    hashAt, skipIntro, leaving: false,
    ammoPity: 0, rocketHintShown: false, envLoadout: envStr('MAQUE_ZC_LOADOUT'), envWeapon: envStr('MAQUE_ZC_WEAPON'), envBuffs: envStr('MAQUE_ZC_BUFFS'),
  };
  const P = S.player;

  // 世界碰撞体：9600×6400 整图 16 个互不重复的功能区 + 仅最外圈边界围栏（内部彻底打通、大空地低遮挡）
  S.solids = [];
  S.spawnPoints = [];
  S.breakables = [];
  for (const z of ZONES) {
    const ox = z.tx * TW, oy = z.ty * TH;
    for (const s of z.solids) {
      S.solids.push({ x: s.x + ox, y: s.y + oy, w: s.w, h: s.h, id: z.tx + ',' + z.ty + ':' + s.id, kind: s.kind, baseId: s.id, tx: z.tx, ty: z.ty });
    }
    for (const pt of z.spawns) {
      S.spawnPoints.push({ x: pt.x + ox, y: pt.y + oy, id: z.tx + ',' + z.ty + ':' + pt.id, baseId: pt.id, tx: z.tx, ty: z.ty });
    }
    for (let i = 0; i < z.breakables.length; i++) {
      const b = z.breakables[i];
      S.breakables.push({
        id: z.tx + ',' + z.ty + ':' + b.id, baseId: b.id, idx: i, tx: z.tx, ty: z.ty,
        x: b.x + ox, y: b.y + oy, w: b.w, h: b.h, orient: b.orient, label: b.label,
        rect: { x: b.x + ox, y: b.y + oy, w: b.w, h: b.h },
        dead: false, wallEnt: -1, rubbleEnt: -1,
      });
    }
    // 只在 9600×6400 最外边界加围栏碰撞
    if (z.tx === 0) S.solids.push({ x: ox + 50, y: oy + 50, w: 26, h: TH - 100, id: 'outer_l_' + z.ty, kind: 'fence', tx: z.tx, ty: z.ty });
    if (z.tx === RX - 1) S.solids.push({ x: ox + TW - 76, y: oy + 50, w: 26, h: TH - 100, id: 'outer_r_' + z.ty, kind: 'fence', tx: z.tx, ty: z.ty });
    if (z.ty === 0) S.solids.push({ x: ox + 50, y: oy + 50, w: TW - 100, h: 26, id: 'outer_t_' + z.tx, kind: 'fence', tx: z.tx, ty: z.ty });
    if (z.ty === RY - 1) S.solids.push({ x: ox + 50, y: oy + TH - 76, w: TW - 100, h: 26, id: 'outer_b_' + z.tx, kind: 'fence', tx: z.tx, ty: z.ty });
  }
  S.solidRects = S.solids.map((s) => ({ x: s.x, y: s.y, w: s.w, h: s.h }));
  // margin 8：保证门洞与通道通畅，同时避免贴墙小体型敌人（radius=13）落入扩张区。
  S.flow = new FlowField(FLOW_W, FLOW_H, 48, 8);

  /* ------------------------------------------------------------------ */
  /* 小工具                                                              */
  /* ------------------------------------------------------------------ */
  function projectScreen(wx, wy, hM) { return project3d(S.view, wx, wy, hM || 0); }
  function logZ(msg) { log('[zc] ' + msg); }
  function setBanner(title, sub, color, subColor, dur) {
    S.banner = { title, sub: sub || '', color: color || C.cream, subColor: subColor || C.amberHot, t: dur, dur };
  }
  function toast(text, color, dur) {
    S.toast = { text, color: color || C.cream, t: dur || 2.4, dur: dur || 2.4 };
  }
  function pruneDeadEnemies() {
    if (S.enemies.some((e) => e.dead)) S.enemies = S.enemies.filter((e) => !e.dead);
  }
  function rebuildSpatial() {
    const grid = {};
    const all = S.blockRects;
    for (let i = 0; i < all.length; i++) {
      const rc = all[i];
      rc._sid = i;
      const cx0 = Math.floor(rc.x / CELL), cx1 = Math.floor((rc.x + rc.w) / CELL);
      const cy0 = Math.floor(rc.y / CELL), cy1 = Math.floor((rc.y + rc.h) / CELL);
      for (let cy = cy0; cy <= cy1; cy++) {
        for (let cx = cx0; cx <= cx1; cx++) {
          const k = cy * 1000 + cx;
          let arr = grid[k];
          if (!arr) { arr = []; grid[k] = arr; }
          arr.push(rc);
        }
      }
    }
    S.spatial = grid;
    S.losSeen = new Int32Array(all.length);
    S.losStamp = 0;
    S.flowSeen = new Int32Array(all.length);
    S.flowStamp = 0;
  }
  function rebuildBlockRects() {
    S.breakRects = S.breakables.filter((b) => !b.dead).map((b) => b.rect);
    S.blockRects = S.solidRects.concat(S.breakRects);
    rebuildSpatial();
    S.flowDirty = true;
    S.flowTimer = 0;
  }
  /** 圆 vs 空间哈希内矩形（玩家/敌人碰撞；等价 resolveCircleRects 但只查邻近格子）。 */
  function resolveWorld(x, y, r) {
    let px = x, py = y;
    for (let pass = 0; pass < 2; pass++) {
      const cx0 = Math.floor((px - r) / CELL), cx1 = Math.floor((px + r) / CELL);
      const cy0 = Math.floor((py - r) / CELL), cy1 = Math.floor((py + r) / CELL);
      for (let cy = cy0; cy <= cy1; cy++) {
        for (let cx = cx0; cx <= cx1; cx++) {
          const arr = S.spatial[cy * 1000 + cx];
          if (!arr) continue;
          for (let i = 0; i < arr.length; i++) {
            const rc = arr[i];
            const nx = clamp(px, rc.x, rc.x + rc.w), ny = clamp(py, rc.y, rc.y + rc.h);
            let dx = px - nx, dy = py - ny;
            const d2 = dx * dx + dy * dy;
            if (d2 >= r * r) continue;
            if (d2 > 1e-8) {
              const d = Math.sqrt(d2), push = r - d;
              px += (dx / d) * push; py += (dy / d) * push;
            } else {
              const left = px - rc.x, right = rc.x + rc.w - px;
              const top = py - rc.y, bottom = rc.y + rc.h - py;
              const m = Math.min(left, right, top, bottom);
              if (m === left) px = rc.x - r;
              else if (m === right) px = rc.x + rc.w + r;
              else if (m === top) py = rc.y - r;
              else py = rc.y + rc.h + r;
            }
          }
        }
      }
    }
    return { x: px, y: py };
  }
  function circleHitsWorld(px, py, r) {
    const cx0 = Math.floor((px - r) / CELL), cx1 = Math.floor((px + r) / CELL);
    const cy0 = Math.floor((py - r) / CELL), cy1 = Math.floor((py + r) / CELL);
    for (let cy = cy0; cy <= cy1; cy++) {
      for (let cx = cx0; cx <= cx1; cx++) {
        const arr = S.spatial[cy * 1000 + cx];
        if (!arr) continue;
        for (let i = 0; i < arr.length; i++) {
          if (circleRectOverlap(px, py, r, arr[i])) return true;
        }
      }
    }
    return false;
  }
  function hasLOS(x0, y0, x1, y1) {
    const dx = x1 - x0, dy = y1 - y0;
    const len = Math.hypot(dx, dy);
    if (len < 1) return true;
    const ux = dx / len, uy = dy / len;
    const steps = Math.max(1, Math.ceil(len / 48));
    const stamp = ++S.losStamp;
    const seen = S.losSeen;
    let lastKey = -1;
    for (let s = 0; s <= steps; s++) {
      const px = x0 + dx * s / steps, py = y0 + dy * s / steps;
      const key = Math.floor(py / CELL) * 1000 + Math.floor(px / CELL);
      if (key === lastKey) continue;
      lastKey = key;
      const arr = S.spatial[key];
      if (!arr) continue;
      for (let i = 0; i < arr.length; i++) {
        const rc = arr[i];
        const id = rc._sid;
        if (id === undefined || seen[id] === stamp) continue;
        seen[id] = stamp;
        if (rayRectT(x0, y0, ux, uy, rc) < len) return false;
      }
    }
    return true;
  }
  /** 局部流场：以玩家为中心 3456×3072 窗口；窗口外返回 null（调用方回退直追）。 */
  function recomputeFlow() {
    const ox = clamp(Math.round(P.x - FLOW_W / 2), 0, Math.max(0, WW - FLOW_W));
    const oy = clamp(Math.round(P.y - FLOW_H / 2), 0, Math.max(0, WH - FLOW_H));
    const stamp = ++S.flowStamp;
    const seen = S.flowSeen;
    const local = [];
    const c0x = Math.floor(ox / CELL), c1x = Math.floor((ox + FLOW_W) / CELL);
    const c0y = Math.floor(oy / CELL), c1y = Math.floor((oy + FLOW_H) / CELL);
    for (let cy = c0y; cy <= c1y; cy++) {
      for (let cx = c0x; cx <= c1x; cx++) {
        const arr = S.spatial[cy * 1000 + cx];
        if (!arr) continue;
        for (let i = 0; i < arr.length; i++) {
          const rc = arr[i];
          const id = rc._sid;
          if (id === undefined || seen[id] === stamp) continue;
          seen[id] = stamp;
          local.push({ x: rc.x - ox, y: rc.y - oy, w: rc.w, h: rc.h });
        }
      }
    }
    S.flowOX = ox; S.flowOY = oy;
    S.flowPx = P.x; S.flowPy = P.y;
    S.flow.setObstacles(local);
    S.flow.compute(P.x - ox, P.y - oy);
  }
  function flowDir(x, y) {
    const lx = x - S.flowOX, ly = y - S.flowOY;
    if (lx < 0 || ly < 0 || lx >= FLOW_W || ly >= FLOW_H) return null;
    return S.flow.directionAt(lx, ly);
  }
  function clampKnock(e) {
    const m = Math.hypot(e.kx, e.ky);
    if (m > 980) { const k = 980 / m; e.kx *= k; e.ky *= k; }
  }
  function computeWaveInfo() {
    let remaining;
    if (S.phase === 'prep') remaining = S.waveTotal;
    else if (S.phase === 'intermission') remaining = 0;
    else if (S.phase === 'wave') remaining = S.queue.length + S.enemies.length + (S.bossPending ? 1 : 0);
    else remaining = 0;
    S.waveInfo = { total: S.waveTotal, remaining, killed: Math.max(0, S.waveTotal - remaining) };
  }

  /* ------------------------------------------------------------------ */
  /* 3D 场景 / 玩家 / 特效 / HUD 构建                                    */
  /* ------------------------------------------------------------------ */
  function buildTiles() {
    S.tiles = [];
    S.tileEnts = [];
    for (const z of ZONES) {
      const tx = z.tx, ty = z.ty;
      const ents = [];
      const ground = createMeshEntity('assets/models/ground.mesh.json', {
        cast: 0, receive: true, texture: z.groundTex || 'assets/map/ground_open.png',
        base: [0.84, 0.88, 0.90], roughness: 0.93, metallic: 0,
      });
      setPose(ground, (tx * TW) / 100, 0, (ty * TH) / 100);
      ents.push(ground);
      const props = createMeshEntity(z.mesh, {
        cast: 1, receive: true, base: [1, 1, 1], roughness: 0.78, metallic: 0.08,
      });
      setPose(props, (tx * TW) / 100, 0, (ty * TH) / 100);
      ents.push(props);
      const blist = [];
      for (const b of S.breakables) {
        if (b.tx !== tx || b.ty !== ty) continue;
        const wall = createMeshEntity('assets/models/wall_break_' + b.orient + '.mesh.json', {
          cast: 1, receive: true, base: [1, 1, 1], roughness: 0.86, metallic: 0.04,
        });
        setPose(wall, (b.x + b.w / 2) / 100, 0, (b.y + b.h / 2) / 100, 0);
        const rub = createMeshEntity('assets/models/wall_rubble_' + b.orient + '.mesh.json', {
          cast: 0, receive: true, base: [1, 1, 1], roughness: 0.92, metallic: 0,
        });
        setPose(rub, (b.x + b.w / 2) / 100, 0, (b.y + b.h / 2) / 100, 0);
        node_set_active(rub, 0);
        b.wallEnt = wall; b.rubbleEnt = rub;
        ents.push(wall, rub);
        blist.push(b);
      }
      for (const id of ents) node_set_active(id, 0);
      const tile = { tx, ty, ents, blist, active: null };
      S.tiles.push(tile);
      for (const id of ents) S.tileEnts.push(id);
    }
  }

  function updateTileVisibility(force) {
    const vx0 = S.view.x - (VIEW_HALF_W + 180), vx1 = S.view.x + (VIEW_HALF_W + 180);
    const vy0 = S.view.y - (VIEW_HALF_H + 300), vy1 = S.view.y + (VIEW_HALF_H + 320);
    for (let i = 0; i < S.tiles.length; i++) {
      const tile = S.tiles[i];
      const x0 = tile.tx * TW, x1 = x0 + TW, y0 = tile.ty * TH, y1 = y0 + TH;
      const vis = x1 > vx0 && x0 < vx1 && y1 > vy0 && y0 < vy1;
      if (!force && vis === tile.active) continue;
      tile.active = vis;
      for (let k = 0; k < tile.ents.length; k++) {
        const id = tile.ents[k];
        if (id >= 0) node_set_active(id, vis ? 1 : 0);
      }
      for (let k = 0; k < tile.blist.length; k++) {
        const b = tile.blist[k];
        if (b.wallEnt >= 0) node_set_active(b.wallEnt, (vis && !b.dead) ? 1 : 0);
        if (b.rubbleEnt >= 0) node_set_active(b.rubbleEnt, (vis && b.dead) ? 1 : 0);
      }
    }
  }

  function buildWorld() {
    S.camId = entity_find('cam');
    S.playerRing = sprite(0, 0, 74, 46, 'assets/fx/player_ring.png', [0.6, 1.0, 0.86], 0.5, { z: 40 });
    S.shieldRing = sprite(0, 0, 92, 92, 'assets/fx/shield_ring.png', [0.52, 0.86, 1.0], 0.9, { z: 7100, active: false });
    buildTiles();
    S.playerRig = createCharRig('survivor', {
      cast: 1, receive: true, base: [1, 1, 1], roughness: 0.70, metallic: 0.05,
    });
    setPose(S.playerRig.root, P.x / 100, 0, P.y / 100, 0);
    // 5 把可切换 3D 手持武器：挂载在玩家根下（与前伸右手对齐），切枪时切换显隐。
    S.weaponEnts = {};
    for (let i = 0; i < WEAPONS.length; i++) {
      const wid = WEAPONS[i].id;
      const we = createMeshEntity('assets/models/weapon_' + wid + '.mesh.json', {
        cast: 1, receive: true, base: [1, 1, 1], roughness: 0.56, metallic: 0.25,
      });
      node_set_parent(we, S.playerRig.root);
      node_set_local_position(we, 0.40, 1.06, 0.24);
      node_set_active(we, i === S.weaponIndex ? 1 : 0);
      S.weaponEnts[wid] = we;
    }
    S.activeWeaponId = WEAPONS[S.weaponIndex].id;

    S.mouse.sx = 640 + 170;
    S.mouse.sy = 360 - 70;
    S.cam.x = clamp(P.x + 60, VIEW_HALF_W, WW - VIEW_HALF_W);
    S.cam.y = clamp(P.y - 24, VIEW_HALF_H, WH - VIEW_HALF_H);
    S.view.x = S.cam.x; S.view.y = S.cam.y;
    const mw = unproject3d(S.view, S.mouse.sx, S.mouse.sy);
    P.aimAngle = Math.atan2(mw.y - P.y, mw.x - P.x);
    P.dir = dirIndex(Math.cos(P.aimAngle), Math.sin(P.aimAngle));

    rebuildBlockRects();
    recomputeFlow();
    S.flowDirty = false;
    S.flowTimer = 0.7;
    S.fx = createFx();
    S.fx.setProjector(projectScreen);
    S.fx.build();
    S.hud = createHud();
    S.hud.build(S);
    updateCamera(0, true);
    drawPlayer();
  }

  function ensureTileLoot(tx, ty) {
    const key = tx + ',' + ty;
    if (S.lootTiles[key]) return;
    S.lootTiles[key] = 1;
    const ox = tx * TW, oy = ty * TH;
    const z = getZone(tx, ty);
    if (!z || !z.pickups) return;
    for (const p of z.pickups) spawnPickup(p.kind, p.x + ox, p.y + oy, { weaponId: p.weaponId });
  }

  function spawnInitialPickups() {
    ensureTileLoot(START_TX, START_TY);
  }

  function setupEnv() {
    if (S.envLoadout) {
      const ids = S.envLoadout === 'all' ? WEAPONS.map((w) => w.id) : S.envLoadout.split(',').map((s) => s.trim()).filter(Boolean);
      for (const id of ids) {
        const idx = WEAPONS.findIndex((w) => w.id === id);
        if (idx < 0) continue;
        const w = S.weapons[idx];
        w.owned = true;
        w.ammo = WEAPON_BY_ID[id].unlimited ? 0 : WEAPON_BY_ID[id].maxAmmo;
      }
      const wanted = S.envWeapon || S.botPref || (ids.includes('shotgun') ? 'shotgun' : ids[0]);
      const wi = WEAPONS.findIndex((w) => w.id === wanted);
      if (wi >= 0 && S.weapons[wi].owned) S.weaponIndex = wi;
    } else if (S.envWeapon || S.botPref) {
      const wanted = S.envWeapon || S.botPref;
      const wi = WEAPONS.findIndex((w) => w.id === wanted);
      if (wi >= 0 && wi !== 0) {
        const w = S.weapons[wi];
        w.owned = true;
        w.ammo = WEAPON_BY_ID[wanted].maxAmmo;
        S.weaponIndex = wi;
      }
    }
    if (S.envBuffs) {
      for (const id of S.envBuffs.split(',').map((s) => s.trim())) {
        if (BUFF_BY_ID[id]) P.buffs[id] = BUFF_BY_ID[id].duration;
      }
    }
  }

  /* ------------------------------------------------------------------ */
  /* 掉落物                                                              */
  /* ------------------------------------------------------------------ */
  function pickupMeta(kind, weaponId) {
    if (kind === 'weapon') {
      const def = WEAPON_BY_ID[weaponId];
      if (def) return { kind: 'weapon', weaponId, icon: def.pickupIcon, meshKey: weaponId, name: def.name, color: def.color, life: 55 };
      kind = 'ammo';
    }
    if (BUFF_BY_ID[kind]) {
      const b = BUFF_BY_ID[kind];
      return { kind, icon: b.icon, meshKey: kind, name: b.name, color: b.color, life: GAME.dropLifetime };
    }
    const s = SUPPLIES[kind] || SUPPLIES.ammo;
    const kk = SUPPLIES[kind] ? kind : 'ammo';
    return { kind: kk, icon: s.icon, meshKey: kk, name: s.name, color: s.color, life: GAME.dropLifetime };
  }

  function canBenefitPickup(p) {
    if (p.kind === 'weapon') return true;
    if (p.kind === 'ammo') {
      for (let i = 0; i < S.weapons.length; i++) {
        const w = S.weapons[i];
        if (w.owned && !w.unlimited && w.ammo < WEAPON_BY_ID[w.id].maxAmmo) return true;
      }
      return false;
    }
    if (p.kind === 'medkit') return P.hp < P.maxHp - 0.5;
    return true;
  }

  function removePickupAt(i) {
    const p = S.pickups[i];
    if (!p) return;
    if (p.ent >= 0) entity_destroy(p.ent);
    entity_destroy(p.glow);
    entity_destroy(p.labelId);
    S.pickups.splice(i, 1);
  }

  function spawnPickup(kind, x, y, opts = {}) {
    const meta = pickupMeta(kind, opts.weaponId);
    if (S.pickups.length >= PK.max) {
      let old = -1;
      for (let i = 0; i < S.pickups.length; i++) {
        if (!S.pickups[i].isWeapon) { old = i; break; }
      }
      if (old < 0) old = 0;
      removePickupAt(old);
    }
    const wx = clamp(x, 88, WW - 88), wy = clamp(y, 88, WH - 88);
    const ent = createMeshEntity('assets/models/pickup_' + meta.meshKey + '.mesh.json', {
      cast: 1, receive: true, base: [1, 1, 1], roughness: 0.55, metallic: 0.12,
    });
    setPose(ent, wx / 100, 0.1, wy / 100, 0);
    const glow = sprite(0, 0, 72, 72, 'assets/fx/glow_white.png', meta.color, 0.32, { z: 8 });
    const lb = label(0, 0, 13, meta.name, lightColor(meta.color), { align: 'center', width: 180, shadow: 1, z: 70 });
    setActive(lb, 0);
    const p = {
      kind: meta.kind, weaponId: meta.weaponId || '', isWeapon: meta.kind === 'weapon',
      x: wx, y: wy, baseX: wx, baseY: wy, age: 0, life: meta.life, phase: S.pickups.length * 1.37,
      ent, glow, labelId: lb, name: meta.name, color: meta.color,
      magnetized: false, magnetSpeed: 0, visible: false, bob: 0, labelStagger: (S.pickups.length % 3) * 15,
    };
    S.pickups.push(p);
    return p;
  }

  function applyPickup(p) {
    if (p.kind === 'weapon') {
      const def = WEAPON_BY_ID[p.weaponId];
      const idx = WEAPONS.findIndex((w) => w.id === p.weaponId);
      if (!def || idx < 0) return;
      const w = S.weapons[idx];
      if (!w.owned) {
        w.owned = true;
        w.ammo = startingAmmoFor(def);
        switchWeapon(idx, true);
        AU.play('pickup_weapon', 0.9);
        toast(def.id === 'rocket' ? '获得 火箭筒 · 可炸穿带警示条的仓库薄墙' : '获得 ' + def.name + ' · ' + def.desc, C.amberHot, 2.8);
        S.fx.floater(P.x, P.y, '获得 ' + def.name, C.amberHot, { size: 18, life: 1.0, rise: 44, h: 2.15 });
        logZ('pickup weapon=' + def.id + ' ammo=' + w.ammo);
      } else {
        const add = Math.min(def.maxAmmo - w.ammo, def.pickupAmmo * 2);
        w.ammo += Math.max(0, add);
        AU.play('pickup', 0.8);
        S.fx.floater(P.x, P.y, def.name + ' 弹药 +' + Math.max(0, add), C.amberHot, { size: 15, life: 0.9, rise: 38, h: 2.1 });
      }
      return;
    }
    if (p.kind === 'ammo') {
      let gained = 0;
      for (let i = 0; i < S.weapons.length; i++) {
        const w = S.weapons[i];
        if (!w.owned || w.unlimited) continue;
        const def = WEAPON_BY_ID[w.id];
        const add = Math.max(1, Math.round(def.pickupAmmo * S.diff.ammoMul));
        const real = Math.min(def.maxAmmo - w.ammo, add);
        if (real > 0) { w.ammo += real; gained += real; }
      }
      if (gained <= 0) return;
      AU.play('pickup', 0.72);
      S.fx.floater(P.x, P.y, '弹药补给', C.amber, { size: 15, life: 0.85, rise: 36, h: 2.05 });
      return;
    }
    if (p.kind === 'medkit') {
      const heal = Math.min(SUPPLIES.medkit.heal, P.maxHp - P.hp);
      if (heal <= 0.5) return;
      P.hp += heal;
      AU.play('heal', 0.82);
      S.fx.floater(P.x, P.y, '+' + Math.round(heal) + ' 生命', C.green, { size: 17, life: 0.95, rise: 40, h: 2.05 });
      S.fx.glow(P.x, P.y, 46, 112, 'assets/fx/glow_green.png', [0.5, 1.0, 0.66], 0.62, 0.4, 7100, 0.95);
      return;
    }
    const b = BUFF_BY_ID[p.kind];
    if (!b) return;
    P.buffs[b.id] = Math.max(P.buffs[b.id] || 0, b.duration);
    AU.play('buff', 0.85);
    S.fx.floater(P.x, P.y, b.name + ' ' + b.duration + 's', b.color, { size: 15, life: 0.98, rise: 40, h: 2.1 });
    S.fx.glow(P.x, P.y, 44, 118, 'assets/fx/glow_white.png', b.color, 0.72, 0.45, 7100, 0.95);
    if (b.id === 'shield') S.cam.shake = Math.max(S.cam.shake, 2.5);
  }

  function updatePickups(dt) {
    for (let i = S.pickups.length - 1; i >= 0; i--) {
      const p = S.pickups[i];
      p.age += dt;
      if (p.age >= p.life) { removePickupAt(i); continue; }
      const dx = P.x - p.x, dy = P.y - p.y;
      const d = Math.hypot(dx, dy) || 0.0001;
      if (!p.magnetized && d < GAME.pickupMagnet && canBenefitPickup(p)) { p.magnetized = true; p.magnetSpeed = 200; }
      if (p.magnetized) {
        p.magnetSpeed = Math.min(920, p.magnetSpeed + 1550 * dt);
        const step = Math.min(d, p.magnetSpeed * dt);
        p.x += (dx / d) * step;
        p.y += (dy / d) * step;
        if (d <= GAME.pickupRadius + 3) {
          applyPickup(p);
          removePickupAt(i);
          continue;
        }
      }
      const sp = projectScreen(p.x, p.y, 0.20);
      const lp = projectScreen(p.x, p.y, 0.62);
      const vis = sp.x > 30 && sp.x < W - 30 && sp.y > 40 && sp.y < H - 10;
      if (vis !== p.visible) {
        p.visible = vis;
        setNodesActive([p.glow, p.labelId], vis);
      }
      const bob = p.magnetized ? 0 : Math.sin(S.time * 3.2 + p.phase) * 0.04;
      p.bob = bob;
      if (p.ent >= 0) {
        // 道具 3D 尺寸缩小为原来的 1/2
        setPose(p.ent, p.x / 100, 0.10 + bob + (p.magnetized ? 0.14 : 0), p.y / 100, S.time * 1.8 + p.phase, 0.5);
      }
      if (!vis) continue;
      const blink = p.age > p.life - 4 ? 0.42 + 0.58 * (0.5 + 0.5 * Math.sin(p.age * 13)) : 1;
      setSpritePos(p.glow, sp.x, sp.y);
      setSpriteRect(p.glow, sp.x, sp.y, 44, 44);
      setSpriteColor(p.glow, p.color, (0.26 + 0.1 * Math.sin(S.time * 4.2 + p.phase)) * blink);
      setLabelPos(p.labelId, Math.min(W - 188, Math.max(8, lp.x - 90)), Math.max(24, lp.y - 14 - p.labelStagger));
      setLabelAlpha(p.labelId, blink * (p.magnetized ? 0.9 : 1));
    }
  }

  /* ------------------------------------------------------------------ */
  /* 武器 / 伤害 / 击杀                                                   */
  /* ------------------------------------------------------------------ */
  function switchWeapon(idx, silent) {
    if (idx < 0 || idx >= S.weapons.length) return false;
    if (idx === S.weaponIndex) return false;
    const w = S.weapons[idx];
    if (!w || !w.owned) return false;
    const def = WEAPON_BY_ID[w.id];
    if (!w.unlimited && w.ammo <= 0) {
      if (!silent) { toast('弹药耗尽 · 按 1 切回手枪', C.amber, 1.8); AU.play('empty', 0.4); }
      return false;
    }
    S.weaponIndex = idx;
    P.fireCd = Math.max(P.fireCd, 0.08);
    syncHeldWeapon();
    if (!silent) AU.play('menu_move', 0.35);
    return true;
  }

  function syncHeldWeapon() {
    if (!S.weaponEnts) return;
    const curId = WEAPONS[S.weaponIndex] ? WEAPONS[S.weaponIndex].id : 'pistol';
    if (S.activeWeaponId === curId) return;
    S.activeWeaponId = curId;
    for (const k in S.weaponEnts) {
      node_set_active(S.weaponEnts[k], k === curId ? 1 : 0);
    }
  }

  /* 各把武器 3D 枪口在角色局部系中的偏移（m：右偏移 x=0.40，前伸 z=0.24+枪口长，高度 h）。 */
  const WEAPON_MUZZLE = {
    pistol:  { right: 40, fwd: 64, h: 1.12 },
    uzi:     { right: 40, fwd: 78, h: 1.10 },
    shotgun: { right: 40, fwd: 102, h: 1.15 },
    mg:      { right: 40, fwd: 112, h: 1.12 },
    rocket:  { right: 40, fwd: 114, h: 1.14 },
    grenade: { right: 40, fwd: 54, h: 1.20 },
    mine:    { right: 0,  fwd: 36, h: 0.25 },
  };

  /** 计算当前武器真实 3D 枪口在玩法坐标中的位置 (x, y) 与高度 h（米）。 */
  function getMuzzleWorld(def) {
    const mz = WEAPON_MUZZLE[def.id] || WEAPON_MUZZLE.pistol;
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    // 角色 +Z 沿 (ca, sa)，角色 +X 沿 (sa, -ca)（右手侧）
    return {
      x: P.x + ca * mz.fwd + sa * mz.right,
      y: P.y + sa * mz.fwd - ca * mz.right,
      h: mz.h,
    };
  }

  /** 从枪口位置向准星落点收敛瞄准方向，避免右手偏置导致近中距离偏靶。 */
  function getMuzzleAimAngle(def, muzzle) {
    let tx = S.mouse.wx, ty = S.mouse.wy;
    if (S.testMode || !isFinite(tx) || !isFinite(ty) || Math.hypot(tx - P.x, ty - P.y) < 160) {
      const conv = Math.min(def.range || 600, 320);
      tx = P.x + Math.cos(P.aimAngle) * conv;
      ty = P.y + Math.sin(P.aimAngle) * conv;
    }
    const dx = tx - muzzle.x, dy = ty - muzzle.y;
    if (Math.hypot(dx, dy) < 24) return P.aimAngle;
    return Math.atan2(dy, dx);
  }

  function flushLeech() {
    if (P.leechAccum >= 1) {
      const n = Math.round(P.leechAccum);
      if (n > 0) S.fx.floater(P.x, P.y - 80, '+' + n, C.green, { size: 14, life: 0.72, rise: 32 });
      P.leechAccum = 0;
    }
  }

  function applyDamage(e, dmg, opts = {}) {
    if (!e || e.dead) return 0;
    const actual = Math.min(e.hp, Math.max(0, Math.round(dmg)));
    if (actual <= 0) return 0;
    e.hp -= actual;
    e.hitFlash = 0.13;
    if (opts.stun) e.stunT = Math.max(e.stunT, opts.stun);
    if (P.buffs.lifesteal > 0 && P.hp < P.maxHp) {
      const heal = Math.min(P.maxHp - P.hp, actual * 0.15);
      if (heal > 0) { P.hp += heal; P.leechAccum += heal; }
    }
    if (e.hp <= 0) killEnemy(e, opts);
    return actual;
  }

  function destroyEnemyNodes(e) {
    if (e.rig) { destroyCharRig(e.rig); e.rig = null; e.ent = -1; }
    else if (e.ent >= 0) { entity_destroy(e.ent); e.ent = -1; }
    if (e.hpBg >= 0) { entity_destroy(e.hpBg); e.hpBg = -1; }
    if (e.hpFill >= 0) { entity_destroy(e.hpFill); e.hpFill = -1; }
    if (e.labelId >= 0) { entity_destroy(e.labelId); e.labelId = -1; }
  }

  function handleDrops(e) {
    const kills = S.stats.kills;
    for (const m of GAME.killMilestones) {
      if (m.kills === kills) {
        const idx = WEAPONS.findIndex((w) => w.id === m.weapon);
        if (idx >= 0 && !S.weapons[idx].owned) {
          spawnPickup('weapon', e.x, e.y, { weaponId: m.weapon });
          logZ('weapon_drop id=' + m.weapon + ' kills=' + kills);
          S.ammoPity = 0;
          return;
        }
      }
    }
    const ownedLimited = S.weapons.some((w) => w.owned && !w.unlimited);
    S.ammoPity++;
    if (e.def.boss) {
      spawnPickup('ammo', e.x - 36, e.y + 12, {});
      spawnPickup('medkit', e.x + 36, e.y + 12, {});
      spawnPickup('damage', e.x - 14, e.y - 36, {});
      spawnPickup('shield', e.x + 26, e.y - 34, {});
      const ui = WEAPONS.findIndex((w, i) => !S.weapons[i].owned);
      if (ui >= 0) { spawnPickup('weapon', e.x, e.y + 44, { weaponId: WEAPONS[ui].id }); logZ('boss_weapon id=' + WEAPONS[ui].id); }
      return;
    }
    const chance = e.def.id === 'brute' ? 0.72 : 0.36;
    if (S.rng() > chance) return;
    let kind = pickDropKind(S.rng, { needAmmo: ownedLimited && S.ammoPity >= GAME.ammoPityKills, lowHp: P.hp < GAME.medkitBelowHp });
    if (kind === 'ammo' && !ownedLimited) kind = 'medkit';
    if (kind === 'ammo') S.ammoPity = 0;
    const jx = (S.rng() * 2 - 1) * 18, jy = (S.rng() * 2 - 1) * 18;
    spawnPickup(kind, e.x + jx, e.y + jy, {});
  }

  function killEnemy(e, opts = {}) {
    if (e.dead) return;
    e.dead = true;
    S.stats.kills++;
    S.combo.chain++;
    S.combo.mult = comboMultiplier(S.combo.chain);
    S.combo.timer = GAME.comboWindow;
    const gain = Math.round(e.score * S.combo.mult);
    S.stats.score += gain;
    if (e.def.boss) {
      S.boss = null;
      S.bossDefeated = true;
      logZ('boss_down wave=' + S.wave + ' score=' + S.stats.score);
      setBanner('猩红狂王 已击倒', '尸潮仍在涌来 · 清理剩余感染者', C.amberHot, C.cream, 2.4);
      S.fx.explosion(e.x, e.y, 150);
      S.fx.decal('assets/fx/scorch.png', e.x, e.y, 220, 200, 0, { opacity: 0.6, life: 8 });
      S.cam.shake = Math.max(S.cam.shake, 16);
      AU.play('rocket_boom', 0.75);
      AU.play('wave_clear', 0.6);
    }
    handleDrops(e);
    const blood = e.def.blood || 'blood_1';
    S.fx.decal('assets/fx/' + blood + '.png', e.x + (S.fx.rng() * 2 - 1) * 10, e.y + 4,
      e.def.boss ? 190 : e.def.id === 'brute' ? 104 : 72,
      e.def.boss ? 156 : e.def.id === 'brute' ? 78 : 54,
      S.fx.rng() * 360, { opacity: 0.6, life: 15 });
    S.fx.burst(e.x, e.y, {
      count: e.def.boss ? 34 : e.def.id === 'brute' ? 12 : 7,
      rgb: [0.86, 0.21, 0.18], speed: e.def.boss ? 300 : 170, life: 0.58,
      size: e.def.boss ? 11 : 6, drag: 2.6, z: 6620, h: Math.min(1.5, (e.def.height || 1.9) * 0.62),
    });
    AU.play('kill', e.def.boss ? 0.85 : 0.42);
    if (e.def.boss) S.fx.floater(e.x, e.y, '+' + fmtInt(gain), C.amberHot, { size: 26, life: 1.25, rise: 54, h: 3.6 });
    destroyEnemyNodes(e);
  }

  function spawnMuzzleFlash(def) {
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    const m = getMuzzleWorld(def);
    const col = def.id === 'shotgun' ? [1, 0.82, 0.5] : def.id === 'uzi' ? [0.7, 0.9, 1.0] : [1, 0.86, 0.58];
    const sc = def.id === 'shotgun' ? 1.35 : def.id === 'rocket' ? 1.55 : def.id === 'mg' ? 0.98 : def.id === 'uzi' ? 0.58 : 0.8;
    S.fx.flash(m.x + ca * 10, m.y + sa * 10, screenAngleDeg(ca, sa), sc, col, 0.075, m.h);
    S.fx.glow(m.x, m.y, 26 * sc + 18, 56 * sc + 22, 'assets/fx/glow_amber.png', col, 0.65, 0.09, 6680, m.h);
  }

  function clampPlayerPos() {
    const pos = resolveWorld(P.x, P.y, P.radius);
    const b = resolveBounds(pos.x, pos.y, P.radius, WB);
    P.x = b.x; P.y = b.y;
  }

  function doFire() {
    const w = S.weapons[S.weaponIndex];
    const def = WEAPON_BY_ID[w.id];
    if (!def) return;
    if (!w.unlimited) {
      if (w.ammo <= 0) return;
      w.ammo--;
      if (w.ammo === 0) P.autoSwitchT = 0.24;
    }
    const dmgMul = P.buffs.damage > 0 ? 1.5 : 1;
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    P.recoil = Math.min(1, P.recoil + (def.id === 'shotgun' || def.id === 'rocket' ? 0.9 : 0.45));
    if (!def.throwable && !def.deployable) spawnMuzzleFlash(def);
    AU.play(def.sfx, def.projectile ? 0.9 : def.id === 'shotgun' ? 0.85 : 0.58);
    if (def.throwable) {
      spawnGrenade(def, dmgMul);
      S.cam.shake = Math.max(S.cam.shake, 2.5);
    } else if (def.deployable) {
      placeMine(def, dmgMul);
    } else if (def.projectile) {
      spawnRocket(def, dmgMul);
      S.cam.shake = Math.max(S.cam.shake, 5);
    } else {
      fireHitscan(def, dmgMul);
    }
  }

  function fireHitscan(def, dmgMul) {
    const pellets = def.pellets || 1;
    const m = getMuzzleWorld(def);
    const dirs = shotDirections(P.aimAngle, pellets, def.spread, S.rng);
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    for (let i = 0; i < dirs.length; i++) {
      spawnBullet(def, dirs[i].x, dirs[i].y, dmgMul, m);
    }
    // 枪口硝烟 / 抛壳
    if (pellets > 1) {
      S.fx.burst(m.x, m.y, {
        count: 5, rgb: [0.66, 0.62, 0.54], speed: 64, life: 0.46, size: 18, texture: 'assets/fx/smoke.png',
        alpha: 0.32, spread: 0.9, angle: Math.atan2(sa, ca), drag: 2.4, z: 6560, h: m.h,
      });
    }
    const ex = P.x + ca * 38 + sa * 44, ey = P.y + sa * 38 - ca * 44;
    S.fx.glow(ex, ey, 5, 13, 'assets/fx/glow_amber.png', [1, 0.8, 0.4], 0.7, 0.15, 6470, 1.08);
    S.fx.burst(ex, ey, {
      count: pellets > 1 ? 2 : 1, rgb: [1, 0.82, 0.42], speed: 170, life: 0.36, size: 4.0,
      texture: 'assets/fx/particle.png', spread: 0.9, angle: Math.atan2(-ca, sa),
      gravity: 250, drag: 1.2, z: 6670, h: 1.08,
    });
    const sh = def.id === 'shotgun' ? 5.4 : def.id === 'mg' ? 1.5 : def.id === 'uzi' ? 0.8 : 1.8;
    S.cam.shake = Math.max(S.cam.shake, sh);
  }

  /* ---------------- 飞行子弹（真实路径 + 碰撞） ---------------- */
  /** 沿线段扫描空间哈希，返回最近的墙/可破坏墙命中；包含静态墙与可破坏薄墙。 */
  function raycastWallsT(x, y, dx, dy, maxT) {
    let bestT = maxT + 0.001, bestRect = null;
    const ex = x + dx * maxT, ey = y + dy * maxT;
    const c0x = Math.floor(Math.min(x, ex) / CELL), c1x = Math.floor(Math.max(x, ex) / CELL);
    const c0y = Math.floor(Math.min(y, ey) / CELL), c1y = Math.floor(Math.max(y, ey) / CELL);
    const stamp = ++S.losStamp;
    const seen = S.losSeen;
    for (let cy = c0y; cy <= c1y; cy++) {
      for (let cx = c0x; cx <= c1x; cx++) {
        const arr = S.spatial[cy * 1000 + cx];
        if (!arr) continue;
        for (let i = 0; i < arr.length; i++) {
          const rc = arr[i];
          const id = rc._sid;
          if (id === undefined || seen[id] === stamp) continue;
          seen[id] = stamp;
          const t = rayRectT(x, y, dx, dy, rc);
          if (t < bestT) { bestT = t; bestRect = rc; }
        }
      }
    }
    return bestRect ? { t: bestT, rect: bestRect } : null;
  }

  /** 仅静态碰撞体的视线检查（用于判断爆炸是否能波及薄墙；薄墙自身不算遮挡）。 */
  function hasLOSStatic(x0, y0, x1, y1) {
    const dx = x1 - x0, dy = y1 - y0;
    const len = Math.hypot(dx, dy);
    if (len < 1) return true;
    const ux = dx / len, uy = dy / len;
    const steps = Math.max(1, Math.ceil(len / 48));
    const stamp = ++S.losStamp;
    const seen = S.losSeen;
    const nSolid = S.solidRects.length;
    let lastKey = -1;
    for (let s = 0; s <= steps; s++) {
      const px = x0 + dx * s / steps, py = y0 + dy * s / steps;
      const key = Math.floor(py / CELL) * 1000 + Math.floor(px / CELL);
      if (key === lastKey) continue;
      lastKey = key;
      const arr = S.spatial[key];
      if (!arr) continue;
      for (let i = 0; i < arr.length; i++) {
        const rc = arr[i];
        const id = rc._sid;
        if (id === undefined || id >= nSolid || seen[id] === stamp) continue;
        seen[id] = stamp;
        if (rayRectT(x0, y0, ux, uy, rc) < len) return false;
      }
    }
    return true;
  }

  function spawnBullet(def, dirX, dirY, dmgMul, muzzle) {
    // 真实枪口位置：先检查玩家中心到枪口之间是否有墙阻挡（避免贴墙穿模）
    const m = muzzle || getMuzzleWorld(def);
    const mdx = m.x - P.x, mdy = m.y - P.y;
    const mLen = Math.hypot(mdx, mdy) || 1;
    const wall0 = raycastWallsT(P.x, P.y, mdx / mLen, mdy / mLen, mLen);
    if (wall0) {
      bulletWallImpact(P.x + (mdx / mLen) * Math.max(8, wall0.t), P.y + (mdy / mLen) * Math.max(8, wall0.t), dirX, dirY, def);
      return;
    }
    S.bullets.push({
      def, id: def.id,
      // 碰撞起点从贴近枪身的 42px 起步（防止贴脸敌人被枪口跳过），视觉拖尾仍从真实枪口 (m.x,m.y) 连出。
      x: P.x + dirX * 42, y: P.y + dirY * 42,
      muzzleX: m.x, muzzleY: m.y, h: m.h,
      dirX, dirY, speed: def.bulletSpeed || 3000, range: def.range, traveled: 0, distSpawn: 0,
      pierceLeft: Math.max(1, def.pierce | 0), dmgMul, shotId: ++S.shotSeq, hitUids: [], dead: false,
    });
  }

  function bulletWallImpact(x, y, dirX, dirY, def) {
    const heavy = def.id === 'mg' || def.id === 'shotgun';
    S.fx.burst(x, y, {
      count: heavy ? 8 : 4, rgb: [1, 0.84, 0.54], speed: heavy ? 235 : 175, life: 0.28,
      size: heavy ? 5.4 : 4.4, texture: 'assets/fx/spark.png', spread: 1.9,
      angle: Math.atan2(-dirY, -dirX), drag: 3.1, z: 6660, h: 0.95,
    });
    S.fx.glow(x, y, 14, heavy ? 62 : 46, 'assets/fx/glow_white.png', [1, 0.82, 0.5], 0.62, 0.12, 6480, 0.95);
    if (heavy) {
      S.fx.burst(x, y, {
        count: 2, rgb: [0.56, 0.53, 0.46], speed: 46, life: 0.52, size: 16,
        texture: 'assets/fx/smoke.png', alpha: 0.36, spread: 1.2,
        angle: Math.atan2(-dirY, -dirX), drag: 2.2, z: 6560, h: 0.95,
      });
    }
    if (heavy || S.fx.rng() < 0.45) {
      S.fx.decal('assets/fx/scorch.png', x + dirX * 4, y + dirY * 4, heavy ? 24 : 16, heavy ? 20 : 13, S.fx.rng() * 360, { opacity: 0.44, life: 3 });
    }
  }

  function hitEnemyWithBullet(b, e, hx, hy) {
    const def = b.def;
    const pellets = def.pellets || 1;
    if (e.dead) {
      b.hitUids.push(e.uid);
      b.pierceLeft--;
      if (b.pierceLeft <= 0) b.dead = true;
      return;
    }
    let base = def.damage;
    if (pellets > 1) base = shotgunDamage(def.damage, b.traveled, def.range, 0.45);
    const dmg = Math.max(1, Math.round(base * b.dmgMul));
    const stun = pellets > 1 ? 0.22 : 0.04;
    // 击退：单发武器每个 shot 对同一敌人只推一次；霰弹按弹丸数递增但封顶，避免一枪把敌人推飞。
    const kbBase = def.knockback * (1 - e.knockResist);
    let kb = 0;
    if (pellets > 1) {
      if (e.lastKbShot !== b.shotId) { e.lastKbShot = b.shotId; e.lastKbTotal = 0; }
      const remainK = Math.max(0, kbBase * 3.0 - e.lastKbTotal);
      kb = Math.min(kbBase * 0.32, remainK);
      e.lastKbTotal += kb;
    } else if (e.lastKbShot !== b.shotId) {
      e.lastKbShot = b.shotId;
      kb = kbBase;
    }
    if (kb > 0) {
      e.kx += b.dirX * kb; e.ky += b.dirY * kb;
      clampKnock(e);
      // 轻微瞬间后退（受击顿挫感），保证单发命中即可清晰看到后仰退步
      const nudge = Math.min(11, Math.max(3, kb * 0.14));
      e.x += b.dirX * nudge; e.y += b.dirY * nudge;
      const pos = resolveWorld(e.x, e.y, e.radius);
      const bnd = resolveBounds(pos.x, pos.y, e.radius, WB);
      e.x = bnd.x; e.y = bnd.y;
    }
    e.stunT = Math.max(e.stunT, stun);
    const actual = applyDamage(e, dmg, { stun, source: 'bullet' });
    let a = S.bulletAgg.get(e);
    if (!a) {
      a = { dmg: 0, count: 0, x: hx, y: hy, dirX: b.dirX, dirY: b.dirY, heavy: def.id === 'mg' || pellets > 1, def };
      S.bulletAgg.set(e, a);
    }
    if (actual > 0) {
      a.dmg += actual; a.count++;
      a.x = hx; a.y = hy;
    }
    b.hitUids.push(e.uid);
    b.pierceLeft--;
    if (b.pierceLeft <= 0) b.dead = true;
  }

  function updateBullets(dt) {
    const agg = S.bulletAgg;
    agg.clear();
    for (let bi = S.bullets.length - 1; bi >= 0; bi--) {
      const b = S.bullets[bi];
      let remain = b.speed * dt;
      let guard = 0;
      while (remain > 1e-4 && !b.dead && guard++ < 24) {
        const step = Math.min(remain, 18, b.range - b.traveled);
        if (step <= 1e-3) { b.dead = true; break; }
        const wall = raycastWallsT(b.x, b.y, b.dirX, b.dirY, step);
        const wallT = wall ? wall.t : Infinity;
        let hitE = null, hitT = Infinity;
        for (let ei = 0; ei < S.enemies.length; ei++) {
          const e = S.enemies[ei];
          if (!e || e.dead) continue;
          if (b.hitUids.indexOf(e.uid) >= 0) continue;
          const R = (e.hitRadius || e.radius + 12) + 2;
          const ox = e.x - b.x, oy = e.y - b.y;
          const proj = ox * b.dirX + oy * b.dirY;
          if (proj < -R || proj > step + R) continue;
          const perp2 = ox * ox + oy * oy - proj * proj;
          if (perp2 > R * R) continue;
          const entry = Math.max(0, proj - Math.sqrt(Math.max(0, R * R - perp2)));
          if (entry > step + 0.001) continue;
          if (entry < hitT) { hitT = entry; hitE = e; }
        }
        if (hitE && hitT <= wallT + 0.001) {
          const t = Math.max(0, Math.min(step, hitT));
          b.x += b.dirX * t; b.y += b.dirY * t;
          b.traveled += t; b.distSpawn += t; remain -= t;
          hitEnemyWithBullet(b, hitE, b.x, b.y);
          continue;
        }
        if (wall) {
          const t = Math.max(0, Math.min(step, wall.t));
          b.x += b.dirX * t; b.y += b.dirY * t;
          b.traveled += t; b.distSpawn += t;
          bulletWallImpact(b.x, b.y, b.dirX, b.dirY, b.def);
          b.dead = true;
          break;
        }
        b.x += b.dirX * step; b.y += b.dirY * step;
        b.traveled += step; b.distSpawn += step; remain -= step;
        if (b.traveled >= b.range - 0.001) { b.dead = true; break; }
      }
      if (b.dead) S.bullets.splice(bi, 1);
    }
    // 同一帧内对同一敌人的多次命中（霰弹多弹丸/连射）合并为一个伤害数字与血花
    let hitSound = 0;
    for (const [e, a] of agg) {
      if (!e) continue;
      const hitH = Math.min(1.45, (e.def.height || 1.9) * 0.62);
      const col = a.count > 1 ? [1, 0.78, 0.46] : [1, 0.95, 0.82];
      S.fx.burst(a.x, a.y, {
        count: Math.min(14, 3 + a.count * 2), rgb: [0.98, 0.36, 0.28], speed: a.heavy ? 200 : 165,
        life: 0.34, size: 5.2, spread: 1.8, angle: Math.atan2(-a.dirY, -a.dirX), drag: 2.8, z: 6630, h: hitH,
      });
      if (a.heavy) S.fx.glow(a.x, a.y, 22, 56, 'assets/fx/glow_white.png', [1, 0.9, 0.72], 0.45, 0.1, 6475, hitH);
      const fox = ((e.uid % 5) - 2) * 14 + (S.fx.rng() * 2 - 1) * 5;
      const foy = ((e.uid % 3) - 1) * 7 + (S.fx.rng() * 2 - 1) * 4;
      S.fx.floater(e.x + fox, e.y + foy, String(a.dmg), col, {
        size: a.count > 1 ? 21 : a.def.id === 'uzi' ? 14 : 18, life: 0.64, rise: 34,
        h: (e.def.height || 1.9) + 0.3,
      });
      hitSound = Math.max(hitSound, a.count > 1 ? 0.58 : (a.def.id === 'mg' ? 0.48 : a.def.id === 'uzi' ? 0.34 : 0.46));
    }
    if (hitSound > 0) AU.play('hit', hitSound);
    if (agg.size) flushLeech();
    pruneDeadEnemies();
  }

  /** 每帧绘制飞行中的子弹拖尾、火箭/火球尾焰（最短 1 帧尾迹以保证逐帧可见）。 */
  function renderBulletFX(dt) {
    if (!S.fx || !S.fx.beginStreaks) return;
    S.fx.beginStreaks();
    const refDt = Math.max(dt, 1 / 60);
    for (let i = 0; i < S.bullets.length; i++) {
      const b = S.bullets[i];
      if (b.dead) continue;
      const def = b.def;
      const tailLen = Math.max(def.bulletLen || 90, b.speed * refDt * 1.12);
      const dist = Math.min(tailLen, b.distSpawn + 10);
      if (dist < 1) continue;
      // 出膛首段直接锚到真实 3D 枪口，确保视觉上子弹严格从枪口飞出
      const fromMuzzle = b.traveled < tailLen && b.muzzleX !== undefined;
      const tx = fromMuzzle ? b.muzzleX : (b.x - b.dirX * dist);
      const ty = fromMuzzle ? b.muzzleY : (b.y - b.dirY * dist);
      const col = def.bulletColor || [1, 0.86, 0.56];
      const w = def.bulletW || 6;
      const bh = b.h || 1.12;
      S.fx.head(b.x, b.y, col, w * 5.4, 0.42, 'assets/fx/glow_amber.png', { h: bh, z: 6538 });
      S.fx.head(b.x, b.y, [1, 0.97, 0.86], w * 2.3, 0.95, 'assets/fx/glow_white.png', { h: bh, z: 6542 });
      S.fx.streak(tx, ty, b.x, b.y, col, w * 2.1, 0.26, { h: bh, z: 6528 });
      S.fx.streak(tx, ty, b.x, b.y, col, w, 0.98, { h: bh, z: 6530 });
      const coreLen = Math.min(dist, 46);
      S.fx.streak(b.x - b.dirX * coreLen, b.y - b.dirY * coreLen, b.x, b.y, [1, 0.97, 0.86], Math.max(2.2, w * 0.42), 1, { h: bh, z: 6534 });
    }
    for (let i = 0; i < S.rockets.length; i++) {
      const r = S.rockets[i];
      const ux = r.dirX, uy = r.dirY;
      S.fx.head(r.x, r.y, [1, 0.62, 0.28], 96, 0.5, 'assets/fx/glow_amber.png', { h: 0.95, z: 6538 });
      S.fx.head(r.x, r.y, [1, 0.95, 0.78], 42, 0.95, 'assets/fx/glow_white.png', { h: 0.95, z: 6542 });
      S.fx.streak(r.x - ux * 92, r.y - uy * 92, r.x, r.y, [1, 0.62, 0.28], 14, 0.36, { h: 0.95, z: 6532 });
      S.fx.streak(r.x - ux * 56, r.y - uy * 56, r.x, r.y, [1, 0.82, 0.48], 7.0, 0.92, { h: 0.95, z: 6534 });
      S.fx.streak(r.x - ux * 26, r.y - uy * 26, r.x, r.y, [1, 0.97, 0.86], 3.4, 1, { h: 0.95, z: 6536 });
    }
    for (let i = 0; i < S.fireballs.length; i++) {
      const f = S.fireballs[i];
      const sp = Math.hypot(f.vx, f.vy) || 1;
      const ux = f.vx / sp, uy = f.vy / sp;
      S.fx.head(f.x, f.y, [1, 0.42, 0.2], 86, 0.5, 'assets/fx/glow_red.png', { h: 1.02, z: 6538 });
      S.fx.head(f.x, f.y, [1, 0.84, 0.56], 36, 0.95, 'assets/fx/glow_white.png', { h: 1.02, z: 6542 });
      S.fx.streak(f.x - ux * 60, f.y - uy * 60, f.x, f.y, [1, 0.4, 0.2], 12, 0.42, { h: 1.02, z: 6532 });
      S.fx.streak(f.x - ux * 32, f.y - uy * 32, f.x, f.y, [1, 0.78, 0.42], 6.0, 0.95, { h: 1.02, z: 6534 });
      S.fx.streak(f.x - ux * 14, f.y - uy * 14, f.x, f.y, [1, 0.97, 0.86], 3.0, 1, { h: 1.02, z: 6536 });
    }
    S.fx.endStreaks();
  }

  function spawnRocket(def, dmgMul) {
    const m = getMuzzleWorld(def);
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    // 先检查玩家中心到枪口之间是否有墙阻挡（例如贴墙发射）
    const mdx = m.x - P.x, mdy = m.y - P.y;
    const mLen = Math.hypot(mdx, mdy) || 1;
    const wall0 = raycastWallsT(P.x, P.y, mdx / mLen, mdy / mLen, mLen);
    const sx = wall0 ? (P.x + (mdx / mLen) * Math.max(12, wall0.t - 4)) : m.x;
    const sy = wall0 ? (P.y + (mdy / mLen) * Math.max(12, wall0.t - 4)) : m.y;
    const ent = createMeshEntity('assets/models/rocket_projectile.mesh.json', {
      cast: 1, receive: false, base: [1, 1, 1], roughness: 0.5, metallic: 0.2,
    });
    setPose(ent, sx / 100, m.h, sy / 100, Math.atan2(ca, sa), 1.5);
    S.fx.glow(sx, sy, 46, 96, 'assets/fx/glow_amber.png', [1, 0.72, 0.36], 0.85, 0.18, 6420, m.h);
    S.fx.burst(sx, sy, {
      count: 4, rgb: [0.7, 0.66, 0.58], speed: 60, life: 0.5, size: 18, texture: 'assets/fx/smoke.png',
      alpha: 0.38, spread: 1.0, angle: Math.atan2(-sa, -ca), drag: 2.2, z: 6560, h: m.h,
    });
    S.rockets.push({
      x: sx, y: sy, vx: ca * def.projectileSpeed, vy: sa * def.projectileSpeed,
      dirX: ca, dirY: sa, t: 0, traveled: 0, range: def.range,
      ent, trailT: 0, def, dmgMul, dead: false,
    });
  }

  function spawnGrenade(def, dmgMul) {
    const m = getMuzzleWorld(def);
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    const ent = createMeshEntity('assets/models/grenade_projectile.mesh.json', {
      cast: 1, receive: false, base: [1, 1, 1], roughness: 0.62, metallic: 0.15,
    });
    setPose(ent, m.x / 100, m.h, m.y / 100, 0, 1.15);
    S.grenades.push({
      x: m.x, y: m.y, z: m.h, vz: 3.4,
      vx: ca * (def.projectileSpeed || 680), vy: sa * (def.projectileSpeed || 680),
      t: 0, fuse: def.fuse || 0.95, ent, def, dmgMul, dead: false,
    });
  }

  function placeMine(def, dmgMul) {
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    const rawX = P.x + ca * 34, rawY = P.y + sa * 34;
    const pos = resolveWorld(rawX, rawY, 16);
    const bnd = resolveBounds(pos.x, pos.y, 16, WB);
    const ent = createMeshEntity('assets/models/mine_placed.mesh.json', {
      cast: 1, receive: true, base: [1, 1, 1], roughness: 0.65, metallic: 0.2,
    });
    setPose(ent, bnd.x / 100, 0.0, bnd.y / 100, 0, 1.0);
    S.fx.glow(bnd.x, bnd.y, 18, 52, 'assets/fx/glow_red.png', [1, 0.36, 0.28], 0.65, 0.28, 6420, 0.2);
    S.mines.push({
      x: bnd.x, y: bnd.y, t: 0, armTime: def.armTime || 0.45,
      triggerRadius: def.triggerRadius || 68, ent, def, dmgMul, dead: false, blinkOn: false,
    });
    // 最多同时保留 18 枚地雷，避免长时间堆积
    if (S.mines.length > 18) {
      const old = S.mines.shift();
      if (old && old.ent >= 0) entity_destroy(old.ent);
    }
  }

  function destroyWall(b, ex, ey) {
    if (b.dead) return;
    b.dead = true;
    if (b.wallEnt >= 0) hideEnt(b.wallEnt);
    if (b.rubbleEnt >= 0) showEnt(b.rubbleEnt);
    const cx = b.x + b.w / 2, cy = b.y + b.h / 2;
    S.fx.burst(cx, cy, { count: 20, rgb: [0.72, 0.68, 0.56], speed: 240, life: 0.7, size: 9, drag: 2.2, z: 6640, h: 1.2 });
    S.fx.burst(cx, cy, { count: 8, rgb: [0.42, 0.42, 0.38], speed: 100, life: 1.0, size: 34, texture: 'assets/fx/smoke.png', alpha: 0.5, drag: 2, z: 6550, h: 1.0 });
    S.fx.glow(cx, cy, 50, 210, 'assets/fx/glow_white.png', [1, 0.82, 0.54], 0.65, 0.32, 6450, 1.1);
    S.cam.shake = Math.max(S.cam.shake, 9);
    AU.play('wall_break', 0.9);
    rebuildBlockRects();
    const remain = S.breakables.filter((x) => !x.dead).length;
    logZ('wall_destroyed id=' + b.id + ' at=' + Math.round(ex) + ',' + Math.round(ey) + ' remaining=' + remain);
    if (b.baseId === 'wall_wh_front') toast('薄墙已炸穿 · 补给间开启', C.amberHot, 2.8);
  }

  function explodeRocket(r, kind, directUid) {
    if (r.dead) return;
    r.dead = true;
    if (r.ent >= 0) { entity_destroy(r.ent); r.ent = -1; }
    const def = r.def;
    const x = clamp(r.x, 70, WW - 70), y = clamp(r.y, 70, WH - 70);
    const radius = def.explosionRadius;
    S.fx.explosion(x, y, radius * 1.08);
    S.fx.decal('assets/fx/scorch.png', x, y, radius * 1.45, radius * 1.45, 0, { opacity: 0.72, life: 7 });
    S.fx.decal('assets/fx/scorch.png', x + (S.fx.rng() * 2 - 1) * 26, y + (S.fx.rng() * 2 - 1) * 20, radius * 0.8, radius * 0.7, S.fx.rng() * 360, { opacity: 0.4, life: 7 });
    S.cam.shake = Math.max(S.cam.shake, 15);
    AU.play('rocket_boom', 0.95);
    // 1) 爆破范围内的薄墙：被静态掩体（集装箱/厚墙）挡住则不破；薄墙彼此可连锁炸穿。
    const toBreak = [];
    for (const b of S.breakables) {
      if (b.dead) continue;
      if (distPointRect(x, y, b.rect) > 96) continue;
      const nx = clamp(x, b.x, b.x + b.w), ny = clamp(y, b.y, b.y + b.h);
      if (!hasLOSStatic(x, y, nx, ny)) continue;
      toBreak.push(b);
    }
    for (const b of toBreak) destroyWall(b, x, y);
    // 2) 爆炸伤害按静态掩体 / 未破坏薄墙做遮挡：隔墙后的敌人不会凭空被溅射。
    const list = S.enemies.slice();
    let hitCount = 0;
    for (const e of list) {
      if (e.dead) continue;
      const dx = e.x - x, dy = e.y - y;
      const dist = Math.hypot(dx, dy);
      if (dist > radius + (e.hitRadius || e.radius) * 0.35) continue;
      const direct = directUid !== undefined && e.uid === directUid;
      if (!direct && !hasLOS(x, y, e.x, e.y)) continue;
      const k = clamp(dist / radius, 0, 1);
      const base = def.splashDamage + 40 - 50 * k;
      const dmg = Math.max(1, Math.round(base * r.dmgMul));
      const ux = dx / (dist || 1), uy = dy / (dist || 1);
      const kb = def.knockback * (1 - 0.55 * k) * (1 - e.knockResist);
      e.kx += ux * kb; e.ky += uy * kb; clampKnock(e);
      if (direct) {
        e.kx += r.dirX * def.knockback * 0.75 * (1 - e.knockResist);
        e.ky += r.dirY * def.knockback * 0.75 * (1 - e.knockResist);
        clampKnock(e);
      }
      e.stunT = Math.max(e.stunT, 0.25);
      const actual = applyDamage(e, dmg, { stun: 0.25, source: 'rocket' });
      if (actual > 0) {
        hitCount++;
        S.fx.burst(e.x, e.y, { count: 8, rgb: [0.98, 0.44, 0.26], speed: 220, life: 0.44, size: 7, drag: 2.6, z: 6630, h: Math.min(1.4, (e.def.height || 1.9) * 0.62) });
        S.fx.floater(e.x, e.y, String(actual), [1, 0.74, 0.42], { size: 21, life: 0.72, rise: 38, h: (e.def.height || 1.9) + 0.3 });
      }
    }
    flushLeech();
    pruneDeadEnemies();
    if (DEBUG_ROCKET) logZ('rocket_boom x=' + Math.round(x) + ' y=' + Math.round(y) + ' kind=' + (kind || 'hit') + ' hits=' + hitCount + ' wallsDead=' + S.breakables.filter((b) => b.dead).length);
  }
  const DEBUG_ROCKET = debug;

  function spawnFireball(e, angle) {
    const def = e.def;
    const ca = Math.cos(angle), sa = Math.sin(angle);
    const sx = e.x + ca * 20, sy = e.y + sa * 12;
    const ent = createMeshEntity('assets/models/fireball_projectile.mesh.json', {
      cast: 0, receive: false, base: [1, 1, 1], roughness: 0.4, metallic: 0,
    });
    setPose(ent, sx / 100, 1.02, sy / 100, 0, 1.15);
    S.fireballs.push({
      x: sx, y: sy, vx: ca * def.fireballSpeed, vy: sa * def.fireballSpeed, t: 0, life: 5.5,
      ent, trailT: 0, damage: e.fireballDamage || 12,
    });
  }

  function hurtPlayer(amount, source) {
    if (S.overlay !== 'play' || S.testMode || S.god) return;
    if (P.invulnT > 0) return;
    if (P.buffs.shield > 0) {
      P.invulnT = Math.max(P.invulnT, 0.28);
      S.fx.glow(P.x, P.y, 80, 152, 'assets/fx/glow_cyan.png', [0.5, 0.86, 1.0], 0.85, 0.3, 7150, 0.95);
      S.cam.shake = Math.max(S.cam.shake, 4);
      AU.play('hit', 0.4);
      return;
    }
    const dmg = Math.max(1, Math.round(amount));
    P.hp -= dmg;
    P.hurtFlash = 1;
    P.invulnT = PLAYER.hurtInvuln;
    P.leechAccum = 0;
    S.cam.shake = Math.max(S.cam.shake, 7 + Math.min(10, dmg * 0.45));
    AU.play('hurt', 0.82);
    S.fx.floater(P.x, P.y, '-' + dmg, C.red, { size: 20, life: 0.86, rise: 40, h: 2.05 });
    S.fx.burst(P.x, P.y, { count: 7, rgb: [1, 0.32, 0.25], speed: 170, life: 0.36, size: 5.5, drag: 2.6, z: 6630, h: 1.1 });
    if (P.hp <= 0) {
      P.hp = 0;
      endRun();
    }
  }

  function endRun() {
    if (S.overlay === 'over') return;
    S.overlay = 'over';
    S.overlayT = 0;
    S.phase = 'over';
    const score = S.stats.score;
    const newBest = score > S.stats.best;
    const newBestWave = S.wave > S.stats.bestWave;
    if (newBest) S.stats.best = score;
    if (newBestWave) S.stats.bestWave = S.wave;
    saveInt('zc.bestScore', S.stats.best);
    saveInt('zc.bestWave', S.stats.bestWave);
    S.overStats = {
      wave: S.wave, time: S.stats.time, kills: S.stats.kills, score,
      best: S.stats.best, bestWave: S.stats.bestWave, newBest, newBestWave,
    };
    S.banner = null;
    S.toast = null;
    S.mouse.overEnemy = false;
    S.botState.fire = false;
    logZ('gameover wave=' + S.wave + ' score=' + score + ' kills=' + S.stats.kills + ' time=' + S.stats.time.toFixed(1) + ' best=' + S.stats.best + ' bestWave=' + S.stats.bestWave + ' newBest=' + (newBest ? 1 : 0));
    AU.play('gameover', 0.9);
  }

  /* ------------------------------------------------------------------ */
  /* 敌人                                                                */
  /* ------------------------------------------------------------------ */
  function spawnEnemy(type, x, y, opts = {}) {
    const def = ENEMY_BY_ID[type];
    if (!def) return null;
    const st = enemyStats(type, S.wave, S.diff);
    const uid = ++S.uidSeq;
    const dir = dirIndex(P.x - x, P.y - y);
    const rpos = resolveWorld(x, y, def.radius);
    const pos = resolveBounds(rpos.x, rpos.y, def.radius, WB);
    const sx = pos.x, sy = pos.y;
    const boss = !!def.boss;
    // 主角/重装(brute)/首领(king) 使用 5 件分体骨架；大批量普通小怪使用单 Mesh 整体模型（配合奔跑起伏与摇摆），
    // 把 68 只同屏僵尸的 3D 实体/抽取数从 ~340 降到 ~70，同时配合 3D GPU Instancing 合批至极少 drawcall。
    const useRig = boss || def.id === 'brute';
    const rig = useRig ? createCharRig(def.sprite, {
      cast: 1, limbCast: boss ? 1 : 0, receive: true, base: [1, 1, 1], roughness: boss ? 0.68 : 0.72, metallic: boss ? 0.1 : 0.05,
    }) : null;
    const ent = rig ? rig.root : createMeshEntity('assets/models/char_' + def.sprite + '.mesh.json', {
      cast: 1, receive: true, base: [1, 1, 1], roughness: 0.72, metallic: 0.05,
    });
    const yaw0 = Math.atan2(P.x - sx, P.y - sy);
    setPose(ent, sx / 100, 0, sy / 100, yaw0, 1);
    let hpBg = -1, hpFill = -1, labelId = -1, barW = 42;
    if (!boss) {
      barW = def.id === 'brute' ? 58 : def.id === 'hunter' ? 34 : def.id === 'priest' ? 44 : 42;
      hpBg = sprite(0, 0, barW, 5, null, [0.03, 0.05, 0.05], 0.88, { z: 7000, active: false });
      hpFill = sprite(0, 0, barW - 2, 3, null, def.color, 1, { z: 7001, active: false });
      labelId = label(0, 0, def.id === 'brute' ? 13 : 12, def.name + ' ' + st.level + '级', lightColor(def.color), {
        align: 'center', width: 200, shadow: 1, z: 20 + (uid % 40),
      });
      setActive(hpBg, 0); setActive(hpFill, 0); setActive(labelId, 0);
    }
    const e = {
      uid, def, type, name: def.name, level: st.level,
      x: sx, y: sy, vx: 0, vy: 0, kx: 0, ky: 0,
      hp: st.hp, maxHp: st.hp, radius: def.radius, hitRadius: def.hitRadius || def.radius + 12,
      speed: st.speed, damage: st.damage, score: st.score,
      knockResist: def.knockResist, dir, ent, rig, yaw: yaw0, lastYaw: yaw0, height: def.height || 1.9,
      hpBg, hpFill, labelId, barW,
      spawnT: boss ? 1.0 : 0.42, spawnDur: boss ? 1.0 : 0.42,
      hitFlash: 0, stunT: 0, attackCd: 0.5, attackAnim: 0,
      fireCd: def.ranged ? 0.9 + (uid % 5) * 0.16 : 0, fireRate: def.fireRate ? def.fireRate * (0.86 + (uid % 7) * 0.035) : 0,
      fireballDamage: def.fireballDamage ? Math.round(def.fireballDamage * (1 + 0.05 * (S.wave - 1)) * S.diff.dmgMul) : 0,
      lungeCd: 1.1 + (uid % 4) * 0.4, lungeT: 0, lungeDirX: 0, lungeDirY: 0,
      slamCd: boss ? 3.8 : 0, slamT: 0, slamDamage: def.slamDamage ? Math.round(def.slamDamage * (1 + 0.05 * (S.wave - 1)) * S.diff.dmgMul) : 0,
      enraged: false, summonsDone: 0, animT: uid * 0.37,
      sepX: 0, sepY: 0, lastScale: 1, lastAlpha: -1, walkFrame: -1, labelVis: false, visible: false, dead: false, lastKbShot: -1,
    };
    if (boss) {
      S.boss = { name: def.name, level: st.level, hp: e.hp, maxHp: e.maxHp, enraged: false };
      S.fx.glow(e.x, e.y, 90, 280, 'assets/fx/glow_red.png', [1, 0.25, 0.2], 0.85, 0.8, 6420, 0.9);
    }
    S.enemies.push(e);
    return e;
  }

  function summonAdds(boss) {
    let alive = S.enemies.length;
    const spots = [[-72, -46, 'walker'], [72, -46, 'walker'], [-96, 28, 'walker'], [96, 28, 'walker'], [-34, 78, 'hunter'], [38, 78, 'hunter']];
    let n = 0;
    for (const [ox, oy, type] of spots) {
      if (alive >= GAME.maxAlive - 2) break;
      let nx = clamp(boss.x + ox, 90, WW - 90), ny = clamp(boss.y + oy, 90, WH - 90);
      const pos = resolveWorld(nx, ny, ENEMY_BY_ID[type].radius);
      const bnd = resolveBounds(pos.x, pos.y, ENEMY_BY_ID[type].radius, WB);
      const e = spawnEnemy(type, bnd.x, bnd.y);
      if (e) { e.spawnT = 0.5; e.spawnDur = 0.5; n++; alive++; }
    }
    S.fx.glow(boss.x, boss.y, 90, 300, 'assets/fx/glow_red.png', [1, 0.28, 0.2], 0.8, 0.6, 6420, 0.8);
    S.fx.burst(boss.x, boss.y, { count: 20, rgb: [0.95, 0.3, 0.22], speed: 250, life: 0.58, size: 8, drag: 2.4, z: 6630, h: 0.8 });
    AU.play('boss_roar', 0.55);
    toast('猩红狂王 召唤增援', C.red, 1.8);
    logZ('boss_summon wave=' + S.wave + ' count=' + n + ' alive=' + S.enemies.length);
  }

  function doSlam(e) {
    const radius = e.def.slamRadius;
    S.fx.glow(e.x, e.y, 80, radius * 2.6, 'assets/fx/ring.png', [1, 0.36, 0.24], 0.8, 0.34, 6410, 0.08);
    S.fx.glow(e.x, e.y, 80, radius * 2.2, 'assets/fx/glow_red.png', [1, 0.26, 0.18], 0.55, 0.36, 6400, 0.25);
    S.fx.burst(e.x, e.y, { count: 24, rgb: [0.76, 0.7, 0.56], speed: 330, life: 0.58, size: 9, drag: 2.4, z: 6630, h: 0.3 });
    S.cam.shake = Math.max(S.cam.shake, 13);
    AU.play('slam', 0.9);
    const dx = P.x - e.x, dy = P.y - e.y;
    if (Math.hypot(dx, dy) <= radius + P.radius * 0.5) hurtPlayer(e.slamDamage, e);
    logZ('boss_slam wave=' + S.wave + ' damage=' + e.slamDamage);
  }

  function drawEnemy(e) {
    const def = e.def;
    const foot = projectScreen(e.x, e.y, 0);
    const head = projectScreen(e.x, e.y, e.height);
    const sx = foot.x, sy = foot.y;
    const visible = sx > 34 && sx < W - 34 && sy > 10 && head.y < H - 4;
    if (visible !== e.visible) {
      e.visible = visible;
      if (e.rig) setCharRigActive(e.rig, visible);
      else if (e.ent >= 0) setActive(e.ent, visible);
      if (e.hpBg >= 0) { setActive(e.hpBg, visible); setActive(e.hpFill, visible); }
      if (e.labelId >= 0) {
        const showLbl = visible && (e.hp < e.maxHp || S.enemies.length <= 28);
        e.labelVis = showLbl;
        setActive(e.labelId, showLbl);
      }
    }
    if (!visible) return;
    const moving = Math.abs(e.vx) + Math.abs(e.vy) > 18;
    const bob = moving && e.spawnT <= 0 ? Math.abs(Math.sin(e.animT * 9 + e.uid * 0.7)) * 0.045 : 0;
    let scl = 1, alpha = 1, rise = 0;
    if (e.spawnT > 0) {
      const k = clamp(1 - e.spawnT / e.spawnDur, 0, 1);
      scl = 0.68 + 0.32 * k;
      alpha = clamp(k * 1.15, 0, 1);
      rise = (1 - k) * 0.5;
    }
    let yaw = Math.atan2(P.x - e.x, P.y - e.y);
    if (e.lungeT > 0) yaw = Math.atan2(e.lungeDirX, e.lungeDirY);
    const atk = e.attackAnim > 0 ? Math.sin((e.attackAnim / 0.22) * Math.PI) : 0;
    const lungeF = e.lungeT > 0 ? 0.32 : 0;
    const fwdX = Math.sin(yaw), fwdZ = Math.cos(yaw);
    node_set_local_position(e.ent, (e.x + fwdX * (lungeF + atk * 0.16)) / 100, bob + rise, (e.y + fwdZ * (lungeF + atk * 0.16)) / 100);
    if (e.rig) {
      if (Math.abs(yaw - e.lastYaw) > 0.03) {
        e.lastYaw = yaw;
        node_set_local_rotation(e.ent, 0, yaw, 0);
      }
    } else {
      // 单 Mesh 小怪：切换预烘焙 6 帧真实迈腿/摆臂 Mesh（单实体 + GPU Instancing 零额外实体开销）+ 攻击前倾
      const pitch = atk * 0.24 + (e.lungeT > 0 ? 0.22 : 0);
      if (Math.abs(yaw - e.lastYaw) > 0.03 || pitch > 0.005) {
        e.lastYaw = yaw;
        node_set_local_rotation(e.ent, pitch, yaw, 0);
      }
      const freq = def.id === 'hunter' ? 12.5 : 8.8;
      const wf = (moving && e.spawnT <= 0)
        ? (Math.floor(((e.animT * freq + e.uid * 0.7) / (Math.PI * 2)) * 6) % 6 + 6) % 6
        : -2;
      if (wf !== e.walkFrame) {
        e.walkFrame = wf;
        node_set_string(
          e.ent, 'render.MeshRenderer', 'mesh_path',
          wf >= 0 ? ('assets/models/char_' + def.sprite + '_walk' + wf + '.mesh.json')
                  : ('assets/models/char_' + def.sprite + '.mesh.json'),
        );
      }
    }
    const curScale = scl * (1 + atk * 0.04);
    if (Math.abs(curScale - e.lastScale) > 0.005) {
      e.lastScale = curScale;
      node_set_local_scale(e.ent, curScale, curScale, curScale);
    }
    // 高尸潮时非 Boss 敌人四肢摆动 30Hz 错峰更新，减少一半 JS->C++ 跨边界调用
    if (e.rig && (def.boss || S.enemies.length <= 20 || ((S.frame + e.uid) & 1) === 0)) {
      const spd = Math.hypot(e.vx, e.vy);
      const walkAmt = e.spawnT <= 0 ? clamp(spd / 70, 0, 1) : 0;
      const freq = def.id === 'hunter' ? 12.5 : def.boss ? 6.5 : 8.8;
      const ph = e.animT * freq + e.uid * 0.7;
      const legSw = Math.sin(ph) * 0.65 * walkAmt;
      const armBase = (def.id === 'walker' || def.id === 'hunter') ? 0.22 : (def.id === 'priest' ? 0.16 : 0);
      const armSw = Math.sin(ph) * (def.boss ? 0.32 : 0.48) * walkAmt;
      const atkSw = atk * (def.boss ? 0.85 : 0.65);
      const slamSw = e.slamT > 0 ? -0.95 * Math.sin(clamp(1 - e.slamT / 0.95, 0, 1) * Math.PI) : 0;
      setCharRigLimbs(e.rig, legSw, -armSw - armBase - atkSw * 0.4 + slamSw, armSw - armBase - atkSw + slamSw);
    }
    if (e.lastFlash !== (e.hitFlash > 0)) {
      e.lastFlash = e.hitFlash > 0;
      // 受击瞬间全身变红（压低 G/B 通道 + 红色自发光），狂暴保持偏红基调
      const bc = e.lastFlash ? [2.8, 0.16, 0.14] : (e.enraged ? [1.35, 0.78, 0.74] : [1, 1, 1]);
      const em = e.lastFlash ? [0.92, 0.05, 0.04] : (e.enraged ? [0.16, 0.02, 0.01] : [0, 0, 0]);
      if (e.rig) {
        setCharRigTint(e.rig, bc, em);
      } else if (e.ent >= 0) {
        node_set_number(e.ent, 'asset.PbrMaterial', 'base_color.r', bc[0]);
        node_set_number(e.ent, 'asset.PbrMaterial', 'base_color.g', bc[1]);
        node_set_number(e.ent, 'asset.PbrMaterial', 'base_color.b', bc[2]);
        node_set_number(e.ent, 'asset.PbrMaterial', 'emissive.x', em[0]);
        node_set_number(e.ent, 'asset.PbrMaterial', 'emissive.y', em[1]);
        node_set_number(e.ent, 'asset.PbrMaterial', 'emissive.z', em[2]);
      }
    }
    if (def.boss) {
      if (S.boss) { S.boss.hp = e.hp; S.boss.maxHp = e.maxHp; S.boss.enraged = e.enraged; }
      return;
    }
    const barY = head.y - 12;
    setSpriteRect(e.hpBg, sx, barY, e.barW, 5);
    const frac = clamp(e.hp / e.maxHp, 0, 1);
    const fillW = Math.max(0.5, (e.barW - 2) * frac);
    setSpriteRect(e.hpFill, sx - e.barW * 0.5 + 1 + fillW * 0.5, barY, fillW, 3);
    const alphaChanged = Math.abs(alpha - e.lastAlpha) > 0.01;
    if (alphaChanged) {
      e.lastAlpha = alpha;
      setSpriteOpacity(e.hpBg, 0.86 * alpha);
      setSpriteOpacity(e.hpFill, alpha);
    }
    const wantLbl = e.hp < e.maxHp || S.enemies.length <= 28 || Math.hypot(P.x - e.x, P.y - e.y) < 420;
    if (wantLbl !== e.labelVis) {
      e.labelVis = wantLbl;
      setActive(e.labelId, wantLbl);
      if (wantLbl) setLabelAlpha(e.labelId, alpha);
    }
    if (wantLbl) {
      setLabelPos(e.labelId, Math.min(W - 208, Math.max(8, sx - 100)), Math.max(24, barY - 21));
      if (alphaChanged) setLabelAlpha(e.labelId, alpha);
    }
  }

  function updateEnemies(dt) {
    if (!S.enemies.length) return;
    const list = S.enemies;
    const n = list.length;
    for (let i = 0; i < n; i++) { list[i].sepX = 0; list[i].sepY = 0; }
    // 空间网格哈希替代 O(N^2) 群体分离（单元格 96px >= 最大两怪碰撞半径和）
    const SEP_CELL = 96;
    const sepGrid = new Map();
    for (let i = 0; i < n; i++) {
      const a = list[i];
      if (a.dead) continue;
      const cx = Math.floor(a.x / SEP_CELL);
      const cy = Math.floor(a.y / SEP_CELL);
      const key = cy * 256 + cx;
      let cell = sepGrid.get(key);
      if (!cell) { cell = []; sepGrid.set(key, cell); }
      cell.push(i);
    }
    for (let i = 0; i < n; i++) {
      const a = list[i];
      if (a.dead) continue;
      const cx = Math.floor(a.x / SEP_CELL);
      const cy = Math.floor(a.y / SEP_CELL);
      for (let oy = -1; oy <= 1; oy++) {
        for (let ox = -1; ox <= 1; ox++) {
          const cell = sepGrid.get((cy + oy) * 256 + (cx + ox));
          if (!cell) continue;
          for (let ci = 0; ci < cell.length; ci++) {
            const j = cell[ci];
            if (j <= i) continue;
            const b = list[j];
            const dx = b.x - a.x, dy = b.y - a.y;
            const rr = a.radius + b.radius + 9;
            const d2 = dx * dx + dy * dy;
            if (d2 < rr * rr && d2 > 1e-5) {
              const d = Math.sqrt(d2);
              const k = ((rr - d) / rr) * 135;
              a.sepX -= (dx / d) * k; a.sepY -= (dy / d) * k;
              b.sepX += (dx / d) * k; b.sepY += (dy / d) * k;
            }
          }
        }
      }
      const pdx = a.x - P.x, pdy = a.y - P.y;
      const pd = Math.hypot(pdx, pdy);
      const pr = a.radius + P.radius + 3;
      if (pd < pr && pd > 0.001) {
        const k = ((pr - pd) / pr) * 150;
        a.sepX += (pdx / pd) * k; a.sepY += (pdy / pd) * k;
      }
    }
    for (let i = 0; i < n; i++) {
      const e = list[i];
      if (e.dead) continue;
      const def = e.def;
      e.animT += dt;
      e.hitFlash = Math.max(0, e.hitFlash - dt);
      e.attackCd = Math.max(0, e.attackCd - dt);
      e.attackAnim = Math.max(0, e.attackAnim - dt);
      e.stunT = Math.max(0, e.stunT - dt);
      e.fireCd = Math.max(0, e.fireCd - dt);
      e.lungeCd = Math.max(0, e.lungeCd - dt);
      // 击退位移（独立于 AI）
      if (e.kx !== 0 || e.ky !== 0) {
        e.x += e.kx * dt; e.y += e.ky * dt;
        const damp = Math.exp(-7.2 * dt);
        e.kx *= damp; e.ky *= damp;
        if (Math.abs(e.kx) < 2) e.kx = 0;
        if (Math.abs(e.ky) < 2) e.ky = 0;
      }
      const dx = P.x - e.x, dy = P.y - e.y;
      const dist = Math.hypot(dx, dy) || 0.0001;
      const ux = dx / dist, uy = dy / dist;
      if (e.spawnT > 0) {
        e.spawnT = Math.max(0, e.spawnT - dt);
        e.vx = approach(e.vx, 0, 12, dt);
        e.vy = approach(e.vy, 0, 12, dt);
        if (e.spawnT > 0) { drawEnemy(e); continue; }
      }
      if (e.stunT > 0) {
        e.vx = approach(e.vx, 0, 14, dt);
        e.vy = approach(e.vy, 0, 14, dt);
        e.x += e.vx * dt; e.y += e.vy * dt;
        const pos = resolveWorld(e.x, e.y, e.radius);
        const bnd = resolveBounds(pos.x, pos.y, e.radius, WB);
        e.x = bnd.x; e.y = bnd.y;
        drawEnemy(e);
        continue;
      }
      let moveX = 0, moveY = 0, speed = e.speed, lunge = false;
      if (def.boss) {
        const frac = e.hp / e.maxHp;
        const thresholds = [0.75, 0.5, 0.25];
        while (e.summonsDone < thresholds.length && frac <= thresholds[e.summonsDone]) {
          e.summonsDone++;
          summonAdds(e);
        }
        if (frac <= 0.5 && !e.enraged) {
          e.enraged = true;
          logZ('boss_enrage wave=' + S.wave);
          setBanner('猩红狂王 · 狂怒', '动作更快 · 震地更频繁', C.red, C.amberHot, 1.7);
          AU.play('boss_roar', 0.6);
        }
        if (e.slamT > 0) {
          e.slamT -= dt;
          if (e.slamT <= 0) doSlam(e);
        } else if (e.slamCd <= 0 && dist < 250) {
          e.slamT = 0.95;
          e.slamCd = e.enraged ? 4.8 : 6.2;
          S.fx.glow(e.x, e.y, 60, def.slamRadius * 2.25, 'assets/fx/ring.png', [1, 0.28, 0.2], 0.65, 0.95, 300, 0.07);
          S.fx.glow(e.x, e.y, 40, def.slamRadius * 2.0, 'assets/fx/glow_red.png', [1, 0.24, 0.18], 0.48, 0.95, 280, 0.2);
        }
        e.slamCd = Math.max(0, e.slamCd - dt);
        if (e.slamT <= 0) {
          speed *= e.enraged ? 1.24 : 1.0;
          if (dist < 360 && hasLOS(e.x, e.y, P.x, P.y)) { moveX = ux; moveY = uy; }
          else {
            const fd = flowDir(e.x, e.y);
            if (fd) { moveX = fd.x; moveY = fd.y; } else { moveX = ux; moveY = uy; }
          }
        }
      } else if (def.ranged) {
        const los = hasLOS(e.x, e.y, P.x, P.y);
        if (dist < 170) {
          moveX = -ux; moveY = -uy; speed *= 0.9;
        } else if (dist > def.attackRange || !los) {
          if (los && dist < 400) { moveX = ux; moveY = uy; }
          else {
            const fd = flowDir(e.x, e.y);
            if (fd) { moveX = fd.x; moveY = fd.y; } else { moveX = ux; moveY = uy; }
          }
          speed *= 0.86;
        } else {
          const sgn = (e.uid % 2 === 0) ? 1 : -1;
          moveX = -uy * sgn * 0.55; moveY = ux * sgn * 0.55; speed *= 0.6;
        }
        if (e.fireCd <= 0 && los && dist < def.attackRange + 70) {
          e.fireCd = e.fireRate;
          spawnFireball(e, Math.atan2(dy, dx));
          AU.play('fireball', 0.35);
        }
      } else if (def.lunge) {
        if (e.lungeT > 0) {
          e.lungeT -= dt;
          moveX = e.lungeDirX; moveY = e.lungeDirY; speed = 372; lunge = true;
        } else {
          if (e.lungeCd <= 0 && dist < 300 && dist > 90 && hasLOS(e.x, e.y, P.x, P.y)) {
            e.lungeT = 0.3; e.lungeCd = 2.6; e.lungeDirX = ux; e.lungeDirY = uy;
          }
          const los = hasLOS(e.x, e.y, P.x, P.y);
          if (dist < 280 && los) { moveX = ux; moveY = uy; }
          else {
            const fd = flowDir(e.x, e.y);
            if (fd) { moveX = fd.x; moveY = fd.y; } else { moveX = ux; moveY = uy; }
          }
        }
      } else {
        const los = hasLOS(e.x, e.y, P.x, P.y);
        if (dist < 260 && los) { moveX = ux; moveY = uy; }
        else {
          const fd = flowDir(e.x, e.y);
          if (fd) { moveX = fd.x; moveY = fd.y; } else { moveX = ux; moveY = uy; }
        }
        if (def.id === 'walker') {
          const wv = Math.sin(e.animT * 2.6 + e.uid * 1.7) * 0.16;
          const tx = -moveY, ty = moveX;
          moveX += tx * wv; moveY += ty * wv;
        }
      }
      let dvx = moveX * speed + e.sepX;
      let dvy = moveY * speed + e.sepY;
      if (dist < e.radius + P.radius + 10 && !def.ranged && e.slamT <= 0) { dvx *= 0.25; dvy *= 0.25; }
      e.vx = approach(e.vx, dvx, lunge ? 20 : 8, dt);
      e.vy = approach(e.vy, dvy, lunge ? 20 : 8, dt);
      e.x += e.vx * dt; e.y += e.vy * dt;
      const pos = resolveWorld(e.x, e.y, e.radius);
      const bnd = resolveBounds(pos.x, pos.y, e.radius, WB);
      e.x = bnd.x; e.y = bnd.y;
      if (!def.ranged && e.slamT <= 0 && e.attackCd <= 0 && dist < e.radius + P.radius + 10) {
        e.attackCd = def.boss ? 1.05 : def.id === 'brute' ? 1.15 : def.id === 'hunter' ? 0.8 : 0.95;
        e.attackAnim = 0.22;
        hurtPlayer(e.damage, e);
        if (S.overlay !== 'play') break;
      }
      let fdx = P.x - e.x, fdy = P.y - e.y;
      if (e.lungeT > 0) { fdx = e.lungeDirX; fdy = e.lungeDirY; }
      else if (Math.hypot(fdx, fdy) < 12) { fdx = e.vx; fdy = e.vy; }
      const nd = dirIndex(fdx, fdy);
      if (nd !== e.dir) e.dir = nd;
      drawEnemy(e);
      if (S.overlay !== 'play') break;
    }
  }

  /* ------------------------------------------------------------------ */
  /* 投射物                                                              */
  /* ------------------------------------------------------------------ */
  function updateProjectiles(dt) {
    // 火箭：子步进 + 精确墙/敌人碰撞（按可见体型命中），在命中点爆炸
    for (let i = S.rockets.length - 1; i >= 0; i--) {
      const r = S.rockets[i];
      r.t += dt;
      const sp = Math.hypot(r.vx, r.vy);
      let remain = sp * dt;
      let boom = null;
      let directUid = -1;
      let guard = 0;
      while (remain > 1e-4 && guard++ < 20) {
        const step = Math.min(remain, 14, r.range - r.traveled);
        if (step <= 1e-3) { boom = { x: r.x, y: r.y, kind: 'range' }; break; }
        const wall = raycastWallsT(r.x, r.y, r.dirX, r.dirY, step);
        const wallT = wall ? wall.t : Infinity;
        let hitE = null, hitT = Infinity;
        for (let k = 0; k < S.enemies.length; k++) {
          const e = S.enemies[k];
          if (!e || e.dead) continue;
          const R = (e.hitRadius || e.radius + 12) + 4;
          const ox = e.x - r.x, oy = e.y - r.y;
          const proj = ox * r.dirX + oy * r.dirY;
          if (proj < -R || proj > step + R) continue;
          const perp2 = ox * ox + oy * oy - proj * proj;
          if (perp2 > R * R) continue;
          const entry = Math.max(0, proj - Math.sqrt(Math.max(0, R * R - perp2)));
          if (entry > step + 0.001) continue;
          if (entry < hitT) { hitT = entry; hitE = e; }
        }
        if (hitE && hitT <= wallT + 0.001) {
          const t = Math.max(0, Math.min(step, hitT));
          r.x += r.dirX * t; r.y += r.dirY * t; r.traveled += t;
          directUid = hitE.uid;
          boom = { x: hitE.x, y: hitE.y, kind: 'enemy' };
        } else if (wall) {
          const t = Math.max(0, Math.min(step, wall.t));
          r.x += r.dirX * t; r.y += r.dirY * t; r.traveled += t;
          let bx = r.x - r.dirX * 6, by = r.y - r.dirY * 6;
          if (circleHitsWorld(bx, by, 3)) { bx = r.x; by = r.y; }
          boom = { x: bx, y: by, kind: 'wall' };
        } else {
          r.x += r.dirX * step; r.y += r.dirY * step; r.traveled += step; remain -= step;
          if (r.x < 70 || r.x > WW - 70 || r.y < 70 || r.y > WH - 70) {
            boom = { x: clamp(r.x, 70, WW - 70), y: clamp(r.y, 70, WH - 70), kind: 'bounds' };
            break;
          }
          if (r.traveled >= r.range - 0.001) { boom = { x: r.x, y: r.y, kind: 'range' }; break; }
        }
      }
      if (boom) {
        r.x = boom.x; r.y = boom.y;
        explodeRocket(r, boom.kind, directUid);
        S.rockets.splice(i, 1);
        continue;
      }
      if (r.ent >= 0) {
        setPose(r.ent, r.x / 100, 0.95 + Math.sin(r.t * 30) * 0.03, r.y / 100, Math.atan2(r.dirX, r.dirY), 1.5);
      }
      r.trailT -= dt;
      if (r.trailT <= 0) {
        r.trailT = 0.02;
        S.fx.glow(r.x - r.dirX * 14, r.y - r.dirY * 14, 44, 78, 'assets/fx/glow_amber.png', [1, 0.68, 0.32], 0.82, 0.16, 6430, 0.9);
        S.fx.glow(r.x, r.y, 32, 68, 'assets/fx/glow_white.png', [1, 0.88, 0.6], 0.6, 0.11, 6435, 0.95);
        S.fx.burst(r.x - r.dirX * 18, r.y - r.dirY * 14, {
          count: 1, rgb: [1, 0.66, 0.32], speed: 38, life: 0.52, size: 22, texture: 'assets/fx/smoke.png',
          alpha: 0.5, spread: 1.3, angle: Math.atan2(-r.dirY, -r.dirX), drag: 2.2, jitter: 2, z: 6430, h: 0.9,
        });
        S.fx.burst(r.x - r.dirX * 14, r.y - r.dirY * 12, {
          count: 3, rgb: [1, 0.82, 0.5], speed: 82, life: 0.26, size: 7.0, texture: 'assets/fx/spark.png',
          spread: 1.5, angle: Math.atan2(-r.dirY, -r.dirX), drag: 2, jitter: 2, z: 6660, h: 0.9,
        });
      }
    }
    // 火球
    for (let i = S.fireballs.length - 1; i >= 0; i--) {
      const f = S.fireballs[i];
      f.t += dt;
      f.x += f.vx * dt; f.y += f.vy * dt;
      if (f.ent >= 0) {
        setPose(f.ent, f.x / 100, 1.02 + Math.sin(f.t * 12) * 0.05, f.y / 100, f.t * 6, 1.36 + 0.1 * Math.sin(f.t * 20));
      }
      f.trailT -= dt;
      if (f.trailT <= 0) {
        f.trailT = 0.03;
        S.fx.glow(f.x, f.y, 48, 88, 'assets/fx/glow_red.png', [1, 0.52, 0.24], 0.8, 0.16, 6430, 1.0);
        S.fx.burst(f.x, f.y, {
          count: 2, rgb: [1, 0.55, 0.24], speed: 32, life: 0.4, size: 17, texture: 'assets/fx/glow_white.png',
          alpha: 0.6, spread: 1.5, drag: 2, jitter: 4, z: 6430, h: 1.0,
        });
      }
      let hit = false;
      let impact = false;
      if (f.x < 60 || f.x > WW - 60 || f.y < 60 || f.y > WH - 60 || f.t > f.life) { hit = true; }
      if (!hit) {
        for (let k = 0; k < S.blockRects.length; k++) {
          if (circleRectOverlap(f.x, f.y, 6, S.blockRects[k])) { hit = true; impact = true; break; }
        }
      }
      if (!hit && S.overlay === 'play') {
        if (Math.hypot(P.x - f.x, P.y - f.y) < (PLAYER.hitRadius || P.radius) + 10) {
          hurtPlayer(f.damage, null);
          hit = true; impact = true;
        }
      }
      if (hit) {
        if (impact) {
          S.fx.glow(f.x, f.y, 40, 138, 'assets/fx/glow_red.png', [1, 0.45, 0.22], 0.85, 0.34, 6440, 0.9);
          S.fx.glow(f.x, f.y, 24, 86, 'assets/fx/glow_amber.png', [1, 0.76, 0.4], 0.7, 0.22, 6445, 0.9);
          S.fx.glow(f.x, f.y, 20, 92, 'assets/fx/ring.png', [1, 0.6, 0.32], 0.65, 0.32, 6460, 0.12);
          S.fx.burst(f.x, f.y, { count: 12, rgb: [1, 0.58, 0.25], speed: 175, life: 0.42, size: 6.5, drag: 2.6, z: 6640, h: 0.95 });
          S.fx.burst(f.x, f.y, { count: 4, rgb: [0.38, 0.32, 0.28], speed: 60, life: 0.6, size: 18, texture: 'assets/fx/smoke.png', alpha: 0.42, spread: 1.5, drag: 2.2, z: 6560, h: 0.9 });
          S.fx.decal('assets/fx/scorch.png', f.x, f.y, 52, 44, S.fx.rng() * 360, { opacity: 0.42, life: 4 });
        }
        if (f.ent >= 0) entity_destroy(f.ent);
        S.fireballs.splice(i, 1);
      }
    }
    // 手雷：抛物线飞行 + 弹跳衰减 + 引信到期爆炸（共用 explodeRocket 范围伤害与破墙）
    for (let i = S.grenades.length - 1; i >= 0; i--) {
      const g = S.grenades[i];
      g.t += dt;
      g.vz -= 12.0 * dt;
      g.z += g.vz * dt;
      if (g.z < 0.14) {
        g.z = 0.14;
        if (g.vz < -0.6) g.vz = -g.vz * 0.42;
        else g.vz = 0;
        g.vx *= Math.exp(-5.0 * dt);
        g.vy *= Math.exp(-5.0 * dt);
      }
      const nx = clamp(g.x + g.vx * dt, 70, WW - 70);
      const ny = clamp(g.y + g.vy * dt, 70, WH - 70);
      // 低空碰到实体墙时反弹并减速
      if (g.z < 1.35 && circleHitsWorld(nx, ny, 8)) {
        g.vx *= -0.35; g.vy *= -0.35;
      } else {
        g.x = nx; g.y = ny;
      }
      if (g.ent >= 0) {
        setPose(g.ent, g.x / 100, g.z, g.y / 100, g.t * 9, 1.15);
        if (g.t > g.fuse * 0.65) {
          const blink = Math.floor(g.t * 16) % 2 === 0;
          setMaterial(g.ent, { base: blink ? [2.2, 0.35, 0.25] : [1, 1, 1], emissive: blink ? [0.7, 0.08, 0.04] : [0, 0, 0], roughness: 0.62, metallic: 0.15 });
        }
      }
      if (g.t >= g.fuse) {
        explodeRocket(g, 'grenade');
        S.grenades.splice(i, 1);
      }
    }
    // 地雷：武装就绪后闪烁红光，敌人进入感应半径立即触发巨爆
    for (let i = S.mines.length - 1; i >= 0; i--) {
      const m = S.mines[i];
      m.t += dt;
      const armed = m.t >= m.armTime;
      if (armed && m.ent >= 0) {
        const blink = Math.floor(m.t * 4) % 2 === 0;
        if (blink !== m.blinkOn) {
          m.blinkOn = blink;
          setMaterial(m.ent, { base: [1, 1, 1], emissive: blink ? [0.45, 0.04, 0.03] : [0, 0, 0], roughness: 0.65, metallic: 0.2 });
        }
      }
      if (!armed) continue;
      let triggered = false;
      for (let k = 0; k < S.enemies.length; k++) {
        const e = S.enemies[k];
        if (!e || e.dead) continue;
        if (Math.hypot(e.x - m.x, e.y - m.y) <= m.triggerRadius + e.radius) { triggered = true; break; }
      }
      if (triggered) {
        explodeRocket(m, 'mine');
        S.mines.splice(i, 1);
      }
    }
  }

  /* ------------------------------------------------------------------ */
  /* 波次                                                                */
  /* ------------------------------------------------------------------ */
  function pickSpawnPoint() {
    const ptx = Math.floor(P.x / TW), pty = Math.floor(P.y / TH);
    const same = S.spawnPoints.filter((p) => p.tx === ptx && p.ty === pty);
    const pts = same.length ? same : S.spawnPoints;
    let cands = [];
    for (const pt of pts) {
      if (pt.id === S.lastSpawnId) continue;
      const d = Math.hypot(pt.x - P.x, pt.y - P.y);
      if (d >= 400 && d <= 960) cands.push(pt);
    }
    if (!cands.length) {
      for (const pt of pts) {
        if (pt.id === S.lastSpawnId) continue;
        const d = Math.hypot(pt.x - P.x, pt.y - P.y);
        if (d >= 360 && d <= 1900) cands.push(pt);
      }
    }
    if (!cands.length) {
      let best = pts[0], bd = 1e9;
      for (const pt of pts) {
        const d = Math.hypot(pt.x - P.x, pt.y - P.y);
        if (d > 300 && d < bd) { bd = d; best = pt; }
      }
      cands = [best];
    }
    const pt = cands[Math.floor(S.rng() * cands.length)];
    S.lastSpawnId = pt.id;
    const jx = (S.rng() * 2 - 1) * 20, jy = (S.rng() * 2 - 1) * 20;
    return { x: clamp(pt.x + jx, 84, WW - 84), y: clamp(pt.y + jy, 84, WH - 84) };
  }

  function startWave(wave) {
    S.phase = 'wave';
    S.wave = wave;
    const comp = waveComposition(wave, S.diff);
    S.waveComp = comp;
    S.waveTotal = comp.total;
    S.queue = buildWaveQueue(wave, S.diff, S.rng);
    S.spawnGap = spawnGapForWave(wave, S.diff);
    S.spawnTimer = 0.25;
    S.bossPending = comp.boss > 0;
    S.bossSpawnT = 1.1;
    S.boss = null;
    S.bossDefeated = false;
    setBanner('第 ' + String(wave).padStart(2, '0') + ' 波',
      comp.boss ? '猩红狂王即将现身 · 共 ' + comp.total + ' 个敌人' : '尸潮来袭 · 共 ' + comp.total + ' 个敌人',
      C.cream, C.amberHot, 2.4);
    logZ('wave_start wave=' + wave + ' total=' + comp.total + ' boss=' + comp.boss + ' gap=' + S.spawnGap.toFixed(3) + ' inter=' + intermissionForWave(wave, S.diff).toFixed(2));
    AU.play('wave_start', 0.8);
    computeWaveInfo();
  }

  function dropClearSupplies() {
    const ownedLimited = S.weapons.some((w) => w.owned && !w.unlimited);
    const buffs = ['boost', 'damage', 'rapid', 'speed', 'lifesteal', 'shield'];
    const kinds = [ownedLimited ? 'ammo' : 'rapid', 'medkit', buffs[Math.floor(S.rng() * buffs.length)]];
    const angs = [-0.7, 0.3, 1.5];
    for (let i = 0; i < kinds.length; i++) {
      const a = angs[i] + (S.rng() - 0.5) * 0.35;
      const r = 68 + S.rng() * 18;
      let x = P.x + Math.cos(a) * r, y = P.y + Math.sin(a) * r;
      const pos = resolveWorld(x, y, 22);
      const bnd = resolveBounds(pos.x, pos.y, 22, WB);
      spawnPickup(kinds[i], bnd.x, bnd.y, {});
    }
  }

  function clearWave() {
    const wave = S.wave;
    const bonus = waveClearBonus(wave, S.diff);
    S.stats.score += bonus;
    S.combo.chain = 0; S.combo.mult = 1; S.combo.timer = 0;
    S.phase = 'intermission';
    S.nextWave = wave + 1;
    S.interT = intermissionForWave(wave, S.diff);
    S.waveTotal = waveCount(wave, S.diff);
    computeWaveInfo();
    setBanner('第 ' + String(wave).padStart(2, '0') + ' 波 清空',
      '补给已投放 · 下一波 ' + Math.ceil(S.interT) + ' 秒后抵达', C.teal, C.amber, 1.8);
    logZ('wave_clear wave=' + wave + ' bonus=' + bonus + ' score=' + S.stats.score + ' next_in=' + S.interT.toFixed(2));
    AU.play('wave_clear', 0.78);
    dropClearSupplies();
  }

  function spawnBoss(wave) {
    const ptx = Math.floor(P.x / TW), pty = Math.floor(P.y / TH);
    let pt = S.spawnPoints[0], bd = -1;
    let cands = [];
    for (const p of S.spawnPoints) {
      if (p.tx !== ptx || p.ty !== pty) continue;
      const d = Math.hypot(p.x - P.x, p.y - P.y);
      if (d < 450) continue;
      cands.push(p);
    }
    if (!cands.length) {
      for (const p of S.spawnPoints) {
        const d = Math.hypot(p.x - P.x, p.y - P.y);
        if (d >= 500 && d <= 1700) cands.push(p);
      }
    }
    for (const p of cands) {
      const d = Math.hypot(p.x - P.x, p.y - P.y);
      if (d > bd) { bd = d; pt = p; }
    }
    const e = spawnEnemy('king', pt.x, pt.y);
    S.bossPending = false;
    if (e) {
      S.boss = { name: e.name, level: e.level, hp: e.hp, maxHp: e.maxHp, enraged: false };
      setBanner('猩红狂王 现身', '首领战 · 第 ' + wave + ' 波', C.red, C.amberHot, 2.3);
      logZ('boss_spawn wave=' + wave + ' hp=' + e.maxHp + ' level=' + e.level + ' at=' + Math.round(pt.x) + ',' + Math.round(pt.y));
    }
    AU.play('boss_roar', 0.9);
    S.cam.shake = Math.max(S.cam.shake, 12);
  }

  function updateWave(dt) {
    if (S.phase === 'prep') {
      S.prepT -= dt;
      if (S.prepT <= 0) startWave(S.wave);
      return;
    }
    if (S.phase === 'intermission') {
      S.interT -= dt;
      if (S.interT <= 0) { S.wave = S.nextWave; startWave(S.wave); }
      return;
    }
    if (S.phase !== 'wave') return;
    if (S.bossPending) {
      S.bossSpawnT -= dt;
      if (S.bossSpawnT <= 0) spawnBoss(S.wave);
    }
    if (S.queue.length > 0) {
      S.spawnTimer -= dt;
      let guard = 0;
      while (S.queue.length > 0 && S.spawnTimer <= 0 && S.enemies.length < GAME.maxAlive && guard++ < 8) {
        const type = S.queue.pop();
        const pt = pickSpawnPoint();
        spawnEnemy(type, pt.x, pt.y);
        S.spawnTimer += S.spawnGap;
      }
      if (S.enemies.length >= GAME.maxAlive && S.spawnTimer < 0) S.spawnTimer = 0;
    }
    if (S.queue.length === 0 && !S.bossPending && S.enemies.length === 0) clearWave();
  }

  /* ------------------------------------------------------------------ */
  /* 玩家移动 / 镜头 / 输入                                               */
  /* ------------------------------------------------------------------ */
  function startDash(dx, dy) {
    if (S.overlay !== 'play' || P.dashCd > 0 || P.dashT > 0) return;
    let ux = 0, uy = 0;
    if (dx !== undefined && dy !== undefined) { ux = dx; uy = dy; }
    else if (S.bot) { ux = S.botState.moveX; uy = S.botState.moveY; }
    else {
      const L = input_key(KEY.A) > 0.5 || input_key(KEY.LEFT) > 0.5;
      const R = input_key(KEY.D) > 0.5 || input_key(KEY.RIGHT) > 0.5;
      const U = input_key(KEY.W) > 0.5 || input_key(KEY.UP) > 0.5;
      const D = input_key(KEY.S) > 0.5 || input_key(KEY.DOWN) > 0.5;
      ux = (R ? 1 : 0) - (L ? 1 : 0); uy = (D ? 1 : 0) - (U ? 1 : 0);
    }
    let l = Math.hypot(ux, uy);
    if (l < 0.1) { ux = Math.cos(P.aimAngle); uy = Math.sin(P.aimAngle); l = 1; }
    ux /= l; uy /= l;
    P.dashDirX = ux; P.dashDirY = uy;
    P.dashT = PLAYER.dashTime;
    P.dashCd = PLAYER.dashCooldown;
    P.invulnT = Math.max(P.invulnT, PLAYER.dashInvuln);
    P.dashTrail = 0;
    S.fx.glow(P.x, P.y, 44, 126, 'assets/fx/glow_white.png', [0.6, 1.0, 0.88], 0.7, 0.3, 6460, 0.55);
    S.fx.burst(P.x, P.y, { count: 8, rgb: [0.62, 1.0, 0.88], speed: 140, life: 0.34, size: 7, spread: 2.4, angle: Math.atan2(-uy, -ux), drag: 2.6, z: 6630, h: 0.6 });
    AU.play('dash', 0.72);
    S.cam.shake = Math.max(S.cam.shake, 2.2);
  }

  function updatePlayerMove(dt) {
    let mx = 0, my = 0;
    if (S.bot) {
      mx = S.botState.moveX || 0; my = S.botState.moveY || 0;
    } else {
      const L = input_key(KEY.A) > 0.5 || input_key(KEY.LEFT) > 0.5;
      const R = input_key(KEY.D) > 0.5 || input_key(KEY.RIGHT) > 0.5;
      const U = input_key(KEY.W) > 0.5 || input_key(KEY.UP) > 0.5;
      const D = input_key(KEY.S) > 0.5 || input_key(KEY.DOWN) > 0.5;
      mx = (R ? 1 : 0) - (L ? 1 : 0); my = (D ? 1 : 0) - (U ? 1 : 0);
      const l = Math.hypot(mx, my);
      if (l > 0.001) { mx /= l; my /= l; }
    }
    if (P.dashT > 0) {
      P.dashT = Math.max(0, P.dashT - dt);
      P.x += P.dashDirX * PLAYER.dashSpeed * dt;
      P.y += P.dashDirY * PLAYER.dashSpeed * dt;
      P.dashTrail -= dt;
      if (P.dashTrail <= 0) {
        P.dashTrail = 0.035;
        S.fx.burst(P.x - P.dashDirX * 10, P.y - P.dashDirY * 10, {
          count: 2, rgb: [0.56, 1.0, 0.86], speed: 40, life: 0.34, size: 15, texture: 'assets/fx/glow_white.png',
          alpha: 0.55, spread: 1.3, angle: Math.atan2(-P.dashDirY, -P.dashDirX), drag: 2.5, jitter: 6, z: 6450, h: 0.6,
        });
      }
      P.vx = 0; P.vy = 0;
    } else {
      let spMul = 1;
      if (P.buffs.speed > 0) spMul *= 1.35;
      if (P.buffs.boost > 0) spMul *= 1.45;
      const sp = PLAYER.speed * spMul;
      P.vx = mx * sp; P.vy = my * sp;
      P.x += P.vx * dt; P.y += P.vy * dt;
    }
    clampPlayerPos();
  }

  function updateCamera(dt, snap) {
    const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
    const tx = clamp(P.x + ca * 72, VIEW_HALF_W, WW - VIEW_HALF_W);
    const ty = clamp(P.y + sa * 46, VIEW_HALF_H, WH - VIEW_HALF_H);
    if (snap) { S.cam.x = tx; S.cam.y = ty; }
    else {
      S.cam.x = approach(S.cam.x, tx, 6.5, dt);
      S.cam.y = approach(S.cam.y, ty, 6.5, dt);
    }
    S.cam.shake = Math.max(0, S.cam.shake - dt * 24);
    const shx = Math.sin(S.time * 93.0) * S.cam.shake;
    const shy = Math.cos(S.time * 71.0) * S.cam.shake * 0.8;
    S.view.x = S.cam.x + shx;
    S.view.y = S.cam.y + shy;
    if (S.camId >= 0) {
      const pose = cameraPose(S.view);
      node_set_local_position(S.camId, pose.x, pose.y, pose.z);
      node_set_local_rotation(S.camId, -THETA, 0, 0);
    }
    updateTileVisibility(snap === true);
  }

  function refreshMouse() {
    if (S.bot) return;
    if (S.mouse.hasPointer) {
      const ix = input_x(), iy = input_y();
      S.mouse.sx = clamp(ix, 0, W);
      S.mouse.sy = clamp(H - iy, 0, H);
    } else {
      S.mouse.sx = 640 + 170;
      S.mouse.sy = 360 - 70;
    }
    const w = unproject3d(S.view, S.mouse.sx, S.mouse.sy);
    S.mouse.wx = w.x; S.mouse.wy = w.y;
    P.aimAngle = Math.atan2(w.y - P.y, w.x - P.x);
  }

  function refreshAimAfterCamera() {
    if (S.bot) {
      const B = S.botState;
      S.mouse.wx = B.aimX; S.mouse.wy = B.aimY;
      const cp = projectScreen(B.aimX, B.aimY, 1.05);
      S.mouse.sx = clamp(cp.x, 0, W);
      S.mouse.sy = clamp(cp.y, 0, H);
      S.mouse.overEnemy = !!(B.target && !B.target.dead);
      return;
    }
    const w = unproject3d(S.view, S.mouse.sx, S.mouse.sy);
    S.mouse.wx = w.x; S.mouse.wy = w.y;
    P.aimAngle = Math.atan2(w.y - P.y, w.x - P.x);
    let over = false;
    for (let i = 0; i < S.enemies.length; i++) {
      const e = S.enemies[i];
      if (e.dead) continue;
      if (Math.hypot(e.x - S.mouse.wx, e.y - S.mouse.wy) <= (e.hitRadius || e.radius + 12) + 4) { over = true; break; }
    }
    S.mouse.overEnemy = over;
  }

  function updateFlow(dt) {
    S.flowTimer -= dt;
    const moved = Math.abs(P.x - S.flowPx) + Math.abs(P.y - S.flowPy) > 132;
    if (S.flowDirty || S.flowTimer <= 0 || moved) {
      S.flowDirty = false;
      recomputeFlow();
      S.flowTimer = 0.9;
    }
  }

  function drawPlayer() {
    const yaw = Math.atan2(Math.cos(P.aimAngle), Math.sin(P.aimAngle));
    const spd = Math.hypot(P.vx, P.vy);
    const walkAmt = P.dashT > 0 ? 0.45 : clamp(spd / 160, 0, 1);
    const bob = walkAmt > 0.05 && P.dashT <= 0 ? Math.abs(Math.sin(P.walkT * 11.5)) * 0.05 : 0;
    if (S.playerRig) {
      const lean = P.dashT > 0 ? 0.1 : 0;
      setPose(S.playerRig.root, (P.x + Math.cos(P.aimAngle) * lean * 100) / 100, bob, (P.y + Math.sin(P.aimAngle) * lean * 100) / 100, yaw, P.buffs.shield > 0 ? 1.04 : 1);
      // 迈腿 + 左臂摆臂 + 右臂前伸持枪并带开火后坐力上扬
      const legSw = Math.sin(P.walkT * 11.5) * 0.72 * walkAmt;
      const armLSw = -Math.sin(P.walkT * 11.5) * 0.62 * walkAmt;
      const armRSw = -1.25 - P.recoil * 0.28 + Math.sin(P.walkT * 11.5) * 0.08 * walkAmt;
      setCharRigLimbs(S.playerRig, legSw, armLSw, armRSw);
      syncHeldWeapon();
      const curW = S.weaponEnts && S.weaponEnts[S.activeWeaponId];
      if (curW >= 0) {
        node_set_local_position(curW, 0.40, 1.06 + P.recoil * 0.03, 0.24 - P.recoil * 0.09);
        node_set_local_rotation(curW, -P.recoil * 0.22, 0, 0);
      }
    }
    const f = projectScreen(P.x, P.y, 0.03);
    setSpriteRect(S.playerRing, f.x, f.y, 72, 44);
    setSpriteColor(S.playerRing, P.hurtFlash > 0.4 ? [1.0, 0.45, 0.38] : [0.6, 1.0, 0.86], 0.34 + 0.14 * Math.sin(S.time * 3.2));
    if (P.buffs.shield > 0) {
      const s = projectScreen(P.x, P.y, 0.95);
      setActive(S.shieldRing, 1);
      setSpriteRect(S.shieldRing, s.x, s.y, 96, 96);
      setSpriteOpacity(S.shieldRing, 0.58 + 0.32 * Math.sin(S.time * 8.5));
    } else {
      setActive(S.shieldRing, 0);
    }
  }

  /* ------------------------------------------------------------------ */
  /* 自动玩家（回归/截图）                                                */
  /* ------------------------------------------------------------------ */
  function chooseMoveDir(wantX, wantY) {
    let wl = Math.hypot(wantX, wantY);
    if (wl < 0.05) return { x: 0, y: 0 };
    wantX /= wl; wantY /= wl;
    const base = Math.atan2(wantY, wantX);
    const offs = [0, 0.45, -0.45, 0.9, -0.9, 1.45, -1.45, 2.2, -2.2, Math.PI];
    let best = { x: 0, y: 0, score: -1e9 };
    for (let oi = 0; oi < offs.length; oi++) {
      const a = base + offs[oi];
      const cx = Math.cos(a), cy = Math.sin(a);
      let bad = 0;
      for (const step of [42, 82]) {
        const px = P.x + cx * step, py = P.y + cy * step;
        if (px < WB.x0 + 20 || px > WB.x1 - 20 || py < WB.y0 + 20 || py > WB.y1 - 20) { bad += 2; continue; }
        if (circleHitsWorld(px, py, P.radius + 3)) bad += 1;
      }
      const dot = cx * wantX + cy * wantY;
      const score = dot * 2.0 - bad * 1.6 - Math.abs(offs[oi]) * 0.12;
      if (score > best.score) best = { x: cx, y: cy, score };
    }
    return best.score > -5 ? { x: best.x, y: best.y } : { x: 0, y: 0 };
  }

  function botThink(dt) {
    const B = S.botState;
    B.dashWanted = false;
    // 火箭破墙演示
    if (S.botWall && S.weapons[4] && S.weapons[4].owned && S.weapons[4].ammo > 0) {
      const wl = S.breakables.find((b) => b.baseId === 'wall_wh_front' && b.tx === START_TX && b.ty === START_TY && !b.dead);
      if (wl) {
        if (S.weaponIndex !== 4) switchWeapon(4, true);
        const standX = wl.x + wl.w * 0.64, standY = wl.y + wl.h + 94;
        const dx = standX - P.x, dy = standY - P.y;
        const d = Math.hypot(dx, dy);
        if (d > 16) B.moveDir = chooseMoveDir(dx, dy);
        else B.moveDir = { x: 0, y: 0 };
        B.moveX = B.moveDir.x; B.moveY = B.moveDir.y;
        B.target = null;
        B.aimX = standX; B.aimY = wl.y + wl.h * 0.5;
        P.aimAngle = Math.atan2(B.aimY - P.y, B.aimX - P.x);
        B.fire = d < 38;
        return;
      }
    }
    let target = null, best = 1e9;
    for (const e of S.enemies) {
      if (e.dead) continue;
      const d = Math.hypot(e.x - P.x, e.y - P.y);
      let w = d;
      if (e.def.id === 'priest') w -= 130;
      if (e.def.id === 'hunter' && d < 220) w -= 80;
      if (e.def.boss) w -= 50;
      if (w < best) { best = w; target = e; }
    }
    B.target = target;
    const usable = (id) => {
      const idx = WEAPONS.findIndex((w) => w.id === id);
      if (idx < 0) return -1;
      const w = S.weapons[idx];
      return w && w.owned && (w.unlimited || w.ammo > 0) ? idx : -1;
    };
    let desired = S.weaponIndex;
    if (S.botPref) {
      const pi = usable(S.botPref);
      if (pi >= 0) desired = pi;
    } else if (target) {
      const d = Math.hypot(target.x - P.x, target.y - P.y);
      const ri = usable('rocket');
      const mi = usable('mg');
      const si = usable('shotgun');
      const ui = usable('uzi');
      let near = 0;
      for (const e of S.enemies) { if (!e.dead && Math.hypot(e.x - target.x, e.y - target.y) < 150) near++; }
      if (ri >= 0 && (target.def.boss || near >= 3) && d > 180 && d < 780) desired = ri;
      else if (mi >= 0 && d > 110) desired = mi;
      else if (si >= 0 && d < 240) desired = si;
      else if (ui >= 0 && d < 520) desired = ui;
      else desired = 0;
    } else {
      const pi = S.botPref ? usable(S.botPref) : -1;
      if (pi >= 0) desired = pi;
    }
    if (S.botSwitchCd <= 0 && desired !== S.weaponIndex) {
      if (switchWeapon(desired, true)) S.botSwitchCd = 0.5;
    }
    if (target) {
      const def = WEAPON_BY_ID[S.weapons[S.weaponIndex].id];
      const dx = target.x - P.x, dy = target.y - P.y;
      const d = Math.hypot(dx, dy) || 0.0001;
      let aimX = target.x, aimY = target.y;
      const leadSpeed = def.projectile ? Math.max(200, def.projectileSpeed) : (def.bulletSpeed || 3000);
      const tLead = d / leadSpeed;
      aimX = target.x + (target.vx || 0) * 0.62 * tLead;
      aimY = target.y + (target.vy || 0) * 0.62 * tLead;
      B.aimX = aimX; B.aimY = aimY;
      P.aimAngle = Math.atan2(aimY - P.y, aimX - P.x);
      const los = hasLOS(P.x, P.y, target.x, target.y);
      let inRange = d < (def.range || 900) * 0.9;
      if (def.id === 'shotgun') inRange = d < 275;
      else if (def.id === 'uzi') inRange = d < 560;
      else if (def.id === 'pistol') inRange = d < 780;
      else if (def.id === 'rocket') inRange = d > 150 && d < 800;
      B.fire = inRange && los && P.fireGuard <= 0;
      const ux = dx / d, uy = dy / d;
      let mvx = 0, mvy = 0;
      const desiredDist = def.id === 'shotgun' ? 175 : def.id === 'rocket' ? 390 : 310;
      if (d < desiredDist - 45) { mvx += -ux; mvy += -uy; }
      else if (d > desiredDist + 80) { mvx += ux * 0.9; mvy += uy * 0.9; }
      else { const sgn = Math.floor(S.time / 2.4) % 2 === 0 ? 1 : -1; mvx += -uy * sgn; mvy += ux * sgn; }
      for (const e of S.enemies) {
        if (e === target || e.dead) continue;
        const ex = P.x - e.x, ey = P.y - e.y;
        const dd = Math.hypot(ex, ey);
        if (dd > 0.1 && dd < 86) { const k = ((86 - dd) / 86) * 1.5; mvx += (ex / dd) * k; mvy += (ey / dd) * k; }
      }
      // 顺路捡武器（未拥有的新武器优先大范围拾取，避免遗漏里程碑掉落）
      let wpick = null, wpd = 900;
      for (const p of S.pickups) {
        if (!p.isWeapon || !canBenefitPickup(p)) continue;
        const pd = Math.hypot(p.x - P.x, p.y - P.y);
        const wi = WEAPONS.findIndex((w) => w.id === p.weaponId);
        const unowned = wi >= 0 && !S.weapons[wi].owned;
        const limit = unowned ? 900 : 420;
        if (pd < limit && pd < wpd) { wpd = pd; wpick = p; }
      }
      if (wpick) {
        mvx += ((wpick.x - P.x) / (wpd || 1)) * 2.2;
        mvy += ((wpick.y - P.y) / (wpd || 1)) * 2.2;
      }
      if (d > 480 && !los) { mvx *= 0.25; mvy *= 0.25; }
      const tcx = Math.floor(P.x / TW) * TW + TW * 0.5;
      const tcy = Math.floor(P.y / TH) * TH + TH * 0.5;
      if (Math.abs(P.x - tcx) > TW * 0.38) mvx += (tcx - P.x) * 0.006;
      if (Math.abs(P.y - tcy) > TH * 0.36) mvy += (tcy - P.y) * 0.006;
      if (d < target.radius + 58 && P.dashCd <= 0 && P.dashT <= 0 && target.def.id !== 'priest') {
        startDash(-ux, -uy);
        B.fire = false;
      }
      const dir = chooseMoveDir(mvx, mvy);
      B.moveX = dir.x; B.moveY = dir.y;
    } else {
      B.fire = false;
      let pick = null, pd = 360;
      for (const p of S.pickups) {
        if (!canBenefitPickup(p)) continue;
        const d = Math.hypot(p.x - P.x, p.y - P.y);
        if (d < pd) { pd = d; pick = p; }
      }
      if (pick) {
        const dir = chooseMoveDir(pick.x - P.x, pick.y - P.y);
        B.moveX = dir.x; B.moveY = dir.y;
      } else {
        const tcx = Math.floor(P.x / TW) * TW + 1400;
        const tcy = Math.floor(P.y / TH) * TH + 930;
        const dir = chooseMoveDir(tcx - P.x, tcy - P.y);
        B.moveX = dir.x; B.moveY = dir.y;
      }
      const kept = S.botPref ? usable(S.botPref) : -1;
      if (kept >= 0) {
        const ca = Math.cos(P.aimAngle), sa = Math.sin(P.aimAngle);
        B.aimX = P.x + ca * 200; B.aimY = P.y + sa * 200;
      } else {
        B.aimX = P.x + 170; B.aimY = P.y - 60;
        P.aimAngle = Math.atan2(B.aimY - P.y, B.aimX - P.x);
      }
    }
  }

  /* ------------------------------------------------------------------ */
  /* 输入事件                                                            */
  /* ------------------------------------------------------------------ */
  function toggleMute() {
    const m = !AU.isMuted();
    AU.setMuted(m);
    try { global_set('zc.mute', m ? 1 : 0); } catch (e) { /* ignore */ }
    toast(m ? '已静音 · 按 M 恢复' : '声音已开启', C.teal, 1.7);
    logZ('mute=' + (m ? 1 : 0));
  }

  function pauseGame() {
    if (S.overlay !== 'play' || S.testMode) return;
    S.overlay = 'pause';
    S.botState.fire = false;
    S.mouse.overEnemy = false;
    AU.play('menu_manual', 0.5);
    logZ('pause wave=' + S.wave + ' hp=' + Math.round(P.hp));
  }

  function resumeGame() {
    if (S.overlay !== 'pause') return;
    S.overlay = 'play';
    P.fireGuard = 0.22;
    S.mouse.hasPointer = false;
    AU.play('menu_move', 0.4);
    logZ('resume wave=' + S.wave);
  }

  function restartRun() {
    if (S.leaving) return;
    S.leaving = true;
    try { global_set('zc.difficulty', S.difficultyIdx); } catch (e) { /* ignore */ }
    logZ('restart difficulty=' + S.diff.id);
    director_load_scene(scenePath('game.scn'));
  }

  function goMenu() {
    if (S.leaving) return;
    S.leaving = true;
    try { global_set('zc.difficulty', S.difficultyIdx); } catch (e) { /* ignore */ }
    logZ('menu');
    director_load_scene(scenePath('menu.scn'));
  }

  function onOverlayButton(id) {
    if (id === 'resume') resumeGame();
    else if (id === 'restart_pause' || id === 'again') restartRun();
    else if (id === 'home_pause' || id === 'home_over') goMenu();
  }

  function on_key_down(target, key) {
    if (S.leaving || S.testMode) return;
    if (S.overlay === 'pause') {
      if (key === KEY.P || key === KEY.ESC || key === KEY.ENTER) resumeGame();
      else if (key === KEY.R) restartRun();
      else if (key === KEY.B) goMenu();
      else if (key === KEY.M) toggleMute();
      return;
    }
    if (S.overlay === 'over') {
      if (key === KEY.R || key === KEY.ENTER) restartRun();
      else if (key === KEY.ESC || key === KEY.B) goMenu();
      else if (key === KEY.M) toggleMute();
      return;
    }
    if (key === KEY.P || key === KEY.ESC || key === KEY.H) { pauseGame(); return; }
    if (key === KEY.SPACE) { startDash(); return; }
    if (key >= KEY.ONE && key <= KEY.SEVEN) { switchWeapon(key - KEY.ONE, false); return; }
    if (key === KEY.M) { toggleMute(); return; }
  }

  function on_key_up(target, key) { /* input_key polls state; nothing to do */ }

  function on_pointer_move(target, x, y) {
    if (S.leaving) return;
    S.mouse.hasPointer = true;
    S.mouse.sx = clamp(x, 0, W);
    S.mouse.sy = clamp(H - y, 0, H);
    S.mouse.visible = true;
  }

  function on_wheel(target, x, y) {
    if (S.leaving || S.testMode || S.overlay !== 'play') return;
    const ni = nextUsableWeapon(S.weapons, S.weaponIndex, 1);
    if (ni !== S.weaponIndex) switchWeapon(ni, false);
  }

  function on_pointer_down(target, x, y) {
    if (S.leaving) return;
    S.mouse.hasPointer = true;
    S.mouse.sx = clamp(x, 0, W);
    S.mouse.sy = clamp(H - y, 0, H);
    S.mouse.visible = true;
    if (S.testMode) return;
    if (S.overlay === 'pause' || S.overlay === 'over') {
      const btn = S.hud.buttonAt(S.mouse.sx, S.mouse.sy, S.overlay);
      if (btn) onOverlayButton(btn);
    }
  }

  function on_pointer_up(target, x, y) {
    if (S.mouse) { /* no persistent press state needed */ }
  }

  /* ------------------------------------------------------------------ */
  /* 机制自检（MAQUE_ZC_TEST=weapons）                                     */
  /* ------------------------------------------------------------------ */
  function clearTestEnemies() {
    for (const e of S.enemies) {
      if (!e.dead) { e.dead = true; destroyEnemyNodes(e); }
    }
    S.enemies = [];
    S.boss = null;
  }
  function stepKnockback(frames) {
    const dt = 1 / 60;
    for (let f = 0; f < frames; f++) {
      for (const e of S.enemies) {
        if (e.dead) continue;
        e.x += e.kx * dt; e.y += e.ky * dt;
        const damp = Math.exp(-7.2 * dt);
        e.kx *= damp; e.ky *= damp;
        if (Math.abs(e.kx) < 2) e.kx = 0;
        if (Math.abs(e.ky) < 2) e.ky = 0;
        const pos = resolveWorld(e.x, e.y, e.radius);
        const bnd = resolveBounds(pos.x, pos.y, e.radius, WB);
        e.x = bnd.x; e.y = bnd.y;
      }
    }
  }
  function stepBullets(frames) {
    const dt = 1 / 60;
    for (let f = 0; f < frames; f++) {
      updateBullets(dt);
      S.fx.update(dt);
    }
  }
  function equipForTest(id) {
    for (let i = 0; i < S.weapons.length; i++) { S.weapons[i].owned = true; S.weapons[i].ammo = WEAPON_BY_ID[S.weapons[i].id].unlimited ? 0 : WEAPON_BY_ID[S.weapons[i].id].maxAmmo; }
    const idx = WEAPONS.findIndex((w) => w.id === id);
    S.weaponIndex = idx;
    P.fireCd = 0; P.autoSwitchT = 0; P.buffs.damage = 0; P.buffs.lifesteal = 0;
  }
  function testLog(pass, name, detail) {
    if (pass) S.testPass++; else S.testFail++;
    log('[zc-test] ' + (pass ? 'PASS' : 'FAIL') + ' ' + name + ' ' + detail);
  }
  function runWeaponTests() {
    logZ('test start kind=' + S.testKind + ' seed=' + S.seed);
    const OX = START_OX, OY = START_OY;
    // 清理初始掉落，避免干扰
    while (S.pickups.length) removePickupAt(S.pickups.length - 1);
    P.x = 1120 + OX; P.y = 960 + OY; P.aimAngle = 0; P.invulnT = 99; P.hp = P.maxHp;
    S.cam.x = clamp(P.x, VIEW_HALF_W, WW - VIEW_HALF_W); S.cam.y = clamp(P.y, VIEW_HALF_H, WH - VIEW_HALF_H);
    S.view.x = S.cam.x; S.view.y = S.cam.y;
    // 1) 重机枪：单发命中两名、第三名不受伤
    clearTestEnemies();
    equipForTest('mg');
    const m1 = spawnEnemy('walker', P.x + 150, P.y); const m2 = spawnEnemy('walker', P.x + 260, P.y); const m3 = spawnEnemy('walker', P.x + 470, P.y);
    for (const e of [m1, m2, m3]) { e.hp = 500; e.maxHp = 500; e.spawnT = 0; }
    P.aimAngle = 0; P.fireCd = 0; doFire();
    stepBullets(16);
    const d1 = 500 - m1.hp, d2 = 500 - m2.hp, d3 = 500 - m3.hp;
    testLog(d1 > 0 && d2 > 0 && d3 === 0, 'mg_pierce_two', 'dmg1=' + d1 + ' dmg2=' + d2 + ' dmg3=' + d3);
    // 2) 霰弹：9 颗独立弹丸全部飞出
    clearTestEnemies();
    S.bullets.length = 0;
    equipForTest('shotgun');
    P.x = 1120 + OX; P.y = 960 + OY; P.aimAngle = 0;
    const w = spawnEnemy('walker', P.x + 100, P.y); w.hp = 800; w.maxHp = 800; w.spawnT = 0;
    const wx0 = w.x;
    P.fireCd = 0; doFire();
    testLog(S.bullets.length === 9, 'shotgun_pellets', 'pellets=' + S.bullets.length);
    stepBullets(10);
    stepKnockback(45);
    const knock = w.x - wx0;
    testLog(knock >= 25, 'shotgun_knockback', 'dx=' + knock.toFixed(1) + ' hp=' + Math.round(w.hp));
    // 3) 子弹碰撞：普通子弹不破墙、被墙挡住；贴墙敌人按可见体型判定命中
    clearTestEnemies();
    S.bullets.length = 0;
    P.x = 2110 + OX; P.y = 740 + OY; P.aimAngle = -Math.PI / 2;
    const wall = S.breakables.find((b) => b.baseId === 'wall_wh_front' && b.tx === START_TX && b.ty === START_TY);
    const mid2 = S.breakables.find((b) => b.baseId === 'wall_wh_mid2' && b.tx === START_TX && b.ty === START_TY);
    const behind = spawnEnemy('walker', 2110 + OX, 585 + OY); behind.hp = 500; behind.maxHp = 500; behind.spawnT = 0;
    equipForTest('mg'); P.fireCd = 0; doFire();
    testLog(!wall.dead, 'bullet_cannot_break_wall', 'wall_dead=' + (wall.dead ? 1 : 0));
    stepBullets(14);
    testLog(behind.hp === 500, 'bullet_blocked_by_wall', 'behind_hp=' + Math.round(behind.hp));
    clearTestEnemies();
    S.bullets.length = 0;
    const re = spawnEnemy('walker', 2110 + OX, 672 + OY); re.hp = 42; re.maxHp = 42; re.spawnT = 0;
    equipForTest('rocket'); P.fireCd = 0; P.aimAngle = -Math.PI / 2; doFire();
    for (let f = 0; f < 90; f++) updateProjectiles(1 / 60);
    // 处理击杀后的状态（同步测试不跑主 update）
    S.fx.update(1 / 60);
    testLog(wall.dead === true, 'rocket_breaks_wall', 'front_dead=' + (wall.dead ? 1 : 0) + ' mid2_dead=' + (mid2.dead ? 1 : 0));
    testLog(re.dead === true, 'rocket_splash_kill', 'enemy_dead=' + (re.dead ? 1 : 0));
    testLog(!mid2.dead, 'rocket_wall_precision', 'mid2_dead=' + (mid2.dead ? 1 : 0));
    // 4) 真实弹道：开火当帧不结算伤害，子弹飞行后命中；手枪按可见体型半径命中（偏离中心 30px）
    clearTestEnemies();
    S.bullets.length = 0;
    P.x = 1120 + OX; P.y = 960 + OY; P.aimAngle = 0;
    const b = spawnEnemy('walker', P.x + 180, P.y); b.hp = 500; b.maxHp = 500; b.spawnT = 0;
    equipForTest('pistol'); P.fireCd = 0; doFire();
    const immediate = 500 - b.hp;
    stepBullets(8);
    const baseDmg = 500 - b.hp;
    testLog(immediate === 0 && baseDmg === 26, 'bullet_travels_before_hit', 'immediate=' + immediate + ' after_flight=' + baseDmg);
    // 5) 伤害强化 +50%
    b.hp = 500; b.hitFlash = 0; P.buffs.damage = 12; P.fireCd = 0; S.bullets.length = 0; doFire();
    stepBullets(8);
    const buffDmg = 500 - b.hp;
    testLog(baseDmg === 26 && buffDmg === 39, 'damage_buff', 'base=' + baseDmg + ' buff=' + buffDmg);
    // 6) 手枪按模型体型判定：瞄准敌人中心上方 30px 仍命中（旧 16px 半径会穿过身体）
    clearTestEnemies();
    S.bullets.length = 0;
    P.x = 1120 + OX; P.y = 960 + OY;
    const body = spawnEnemy('walker', P.x + 220, P.y); body.hp = 500; body.maxHp = 500; body.spawnT = 0;
    equipForTest('pistol');
    P.aimAngle = Math.atan2(-30, 220); P.fireCd = 0; doFire();
    stepBullets(10);
    testLog(500 - body.hp === 26, 'pistol_body_hit', 'offset=30 dmg=' + (500 - Math.round(body.hp)));
    // 7) 乌兹：高速飞行子弹真实命中并造成 13 伤害
    clearTestEnemies();
    S.bullets.length = 0;
    P.x = 1120 + OX; P.y = 960 + OY; P.aimAngle = 0;
    const uz = spawnEnemy('walker', P.x + 220, P.y); uz.hp = 500; uz.maxHp = 500; uz.spawnT = 0;
    equipForTest('pistol');
    equipForTest('uzi'); P.fireCd = 0; doFire();
    stepBullets(10);
    testLog(500 - uz.hp === 13, 'uzi_hit', 'dmg=' + (500 - Math.round(uz.hp)));
    // 8) 手雷：抛物线投掷并在引信到期后爆炸击杀范围内敌人
    clearTestEnemies();
    S.bullets.length = 0;
    P.x = 1120 + OX; P.y = 960 + OY; P.aimAngle = 0;
    const gr = spawnEnemy('walker', P.x + 560, P.y); gr.hp = 60; gr.maxHp = 60; gr.spawnT = 0;
    equipForTest('grenade'); P.fireCd = 0; doFire();
    for (let f = 0; f < 75; f++) updateProjectiles(1 / 60);
    testLog(gr.dead === true, 'grenade_explode_kill', 'enemy_dead=' + (gr.dead ? 1 : 0));
    // 9) 地雷：脚下布设，武装后敌人踩踏触发爆炸击杀
    clearTestEnemies();
    P.x = 1120 + OX; P.y = 960 + OY; P.aimAngle = 0;
    equipForTest('mine'); P.fireCd = 0; doFire();
    const mn = spawnEnemy('walker', P.x + 40, P.y); mn.hp = 80; mn.maxHp = 80; mn.spawnT = 0;
    for (let f = 0; f < 40; f++) updateProjectiles(1 / 60);
    testLog(mn.dead === true, 'mine_trigger_kill', 'enemy_dead=' + (mn.dead ? 1 : 0));
    // 清理
    clearTestEnemies();
    S.bullets.length = 0;
    P.buffs.damage = 0;
    logZ('test summary pass=' + S.testPass + ' fail=' + S.testFail);
    S.testDone = 0;
  }

  /* ------------------------------------------------------------------ */
  /* 状态 / 日志                                                         */
  /* ------------------------------------------------------------------ */
  function logStatus() {
    const parts = [P.x, P.y, P.hp, S.wave, S.phase === 'wave' ? 1 : S.phase === 'prep' ? 2 : S.phase === 'intermission' ? 3 : 4,
      S.stats.score, S.stats.kills, S.combo.chain];
    for (const w of S.weapons) parts.push(w.owned ? 1 : 0, w.ammo);
    for (const e of S.enemies) parts.push(e.x, e.y, e.hp);
    for (const b of S.breakables) parts.push(b.dead ? 0 : 1);
    const hash = hashValues(parts);
    logZ('status frame=' + S.frame + ' wave=' + S.wave + ' phase=' + S.phase + ' hp=' + Math.max(0, Math.round(P.hp)) +
      ' enemies=' + S.enemies.length + ' queue=' + S.queue.length + ' score=' + S.stats.score + ' kills=' + S.stats.kills +
      ' weapon=' + S.weapons[S.weaponIndex].id +
      ' x=' + P.x.toFixed(1) + ' y=' + P.y.toFixed(1) +
      ' ammo=' + (S.weapons[S.weaponIndex].unlimited ? 0 : S.weapons[S.weaponIndex].ammo) +
      ' dash=' + P.dashCd.toFixed(2) + ' hash=' + hash +
      (debug && S.enemies.length ? ' e=' + S.enemies.slice(0, 6).map((e) => e.type + '@' + Math.round(e.x) + ',' + Math.round(e.y) + 'd' + Math.round(Math.hypot(e.x - P.x, e.y - P.y)) + (e.def.boss ? 'B' : '')).join('|') : ''));
  }

  /* ------------------------------------------------------------------ */
  /* 主更新                                                              */
  /* ------------------------------------------------------------------ */
  function update(dt) {
    if (!S || S.leaving) return;
    const step = Math.min(Math.max(dt, 0.001), 0.05);
    if (S.testMode) {
      S.frame++; S.time += step;
      S.fx.update(step);
      drawPlayer();
      S.hud.update(S, step);
      if (S.testDone >= 0) {
        S.testDone++;
        if (S.testDone >= 2) { logZ('test done'); quit(); }
      }
      return;
    }
    S.frame++; S.time += step;
    if (S.overlay === 'pause') {
      renderBulletFX(0);
      S.hud.update(S, step);
      return;
    }
    if (S.overlay === 'over') {
      S.overlayT += step;
      if (S.fx && S.fx.clearStreaks) S.fx.clearStreaks();
      S.fx.update(step);
      drawPlayer();
      S.hud.update(S, step);
      return;
    }
    // 计时器
    P.hurtFlash = Math.max(0, P.hurtFlash - step * 3.4);
    P.invulnT = Math.max(0, P.invulnT - step);
    P.dashCd = Math.max(0, P.dashCd - step);
    P.fireCd = Math.max(0, P.fireCd - step);
    P.fireGuard = Math.max(0, P.fireGuard - step);
    P.recoil = Math.max(0, P.recoil - step * 6.5);
    if (Math.hypot(P.vx, P.vy) > 16) P.walkT += step;
    S.botSwitchCd = Math.max(0, S.botSwitchCd - step);
    for (let i = 0; i < BUFFS.length; i++) {
      const id = BUFFS[i].id;
      if (P.buffs[id] > 0) P.buffs[id] = Math.max(0, P.buffs[id] - step);
    }
    S.stats.time += step;
    if (S.combo.timer > 0) {
      S.combo.timer -= step;
      if (S.combo.timer <= 0) { S.combo.chain = 0; S.combo.mult = 1; }
    }
    if (S.banner) { S.banner.t -= step; if (S.banner.t <= 0) S.banner = null; }
    if (S.toast) { S.toast.t -= step; if (S.toast.t <= 0) S.toast = null; }
    if (P.autoSwitchT > 0) {
      P.autoSwitchT -= step;
      if (P.autoSwitchT <= 0) {
        const w = S.weapons[S.weaponIndex];
        if (!w.unlimited && w.ammo <= 0) { switchWeapon(0, true); toast('弹药耗尽 · 已切换手枪', C.amber, 2.0); }
      }
    }
    // 瞄准 / Bot
    const pf0 = profile ? Date.now() : 0;
    let pfA = pf0;
    if (S.bot) botThink(step);
    else refreshMouse();
    if (profile) { const n = Date.now(); S.pfBot = n - pfA; pfA = n; }
    // 移动、镜头、再校准瞄准
    updatePlayerMove(step);
    updateCamera(step);
    refreshAimAfterCamera();
    if (profile) { const n = Date.now(); S.pfMove = n - pfA; pfA = n; }
    updateFlow(step);
    if (profile) { const n = Date.now(); S.pfFlow = n - pfA; pfA = n; }
    // 波次、敌人
    updateWave(step);
    updateEnemies(step);
    if (profile) { const n = Date.now(); S.pfEnemy = n - pfA; pfA = n; }
    if (S.overlay !== 'play') {
      if (S.fx && S.fx.clearStreaks) S.fx.clearStreaks();
      S.fx.update(step);
      drawPlayer();
      S.hud.update(S, step);
      return;
    }
    updateProjectiles(step);
    if (profile) { const n = Date.now(); S.pfProj = n - pfA; pfA = n; }
    // 开火
    const wantFire = S.bot ? S.botState.fire : (input_down() > 0.5);
    if (wantFire && P.fireGuard <= 0) {
      const w = S.weapons[S.weaponIndex];
      const def = WEAPON_BY_ID[w.id];
      if (!w.unlimited && w.ammo <= 0) {
        if (P.autoSwitchT <= 0) {
          P.autoSwitchT = 0;
          switchWeapon(0, true);
          toast('弹药耗尽 · 已切换手枪', C.amber, 2.0);
          AU.play('empty', 0.45);
        }
      } else if (P.fireCd <= 0) {
        const rateMul = P.buffs.rapid > 0 ? 1.6 : 1;
        P.fireCd = 1 / (def.fireRate * rateMul);
        doFire();
      }
    }
    // 飞行子弹（真实路径/碰撞/命中反馈）——开火后立即推进并绘制，保证同帧可见
    updateBullets(step);
    renderBulletFX(step);
    updatePickups(step);
    if (profile) { const n = Date.now(); S.pfPick = n - pfA; pfA = n; }
    {
      const txNow = clamp(Math.floor(P.x / TW), 0, RX - 1);
      const tyNow = clamp(Math.floor(P.y / TH), 0, RY - 1);
      ensureTileLoot(txNow, tyNow);
    }
    pruneDeadEnemies();
    computeWaveInfo();
    S.fx.update(step);
    updateCamera(step);
    refreshAimAfterCamera();
    drawPlayer();
    S.hud.update(S, step);
    if (profile && S.frame % 30 === 0) {
      const n = Date.now();
      logZ('profile frame=' + S.frame + ' bot=' + (S.pfBot || 0) + ' move=' + (S.pfMove || 0) + ' flow=' + (S.pfFlow || 0) + ' enemy=' + (S.pfEnemy || 0) + ' proj=' + (S.pfProj || 0) + ' pick=' + (S.pfPick || 0) + ' hud+rest=' + (n - pfA) + ' total=' + (n - pf0) + ' enemies=' + S.enemies.length);
    }
    if (S.debug && S.frame % 120 === 0) logStatus();
    if (S.hashAt > 0 && S.frame === S.hashAt) logStatus();
  }

  /* ------------------------------------------------------------------ */
  /* 启动                                                                */
  /* ------------------------------------------------------------------ */
  function on_start() {
    AU.initAudio();
    if (envStr('MAQUE_ZC_MUTE') === '1') AU.setMuted(true);
    const envVol = envNum('MAQUE_ZC_VOLUME', NaN);
    if (isFinite(envVol)) AU.setVolume(clamp(envVol / 100, 0, 1));
    buildWorld();
    setupEnv();
    spawnInitialPickups();
    computeWaveInfo();
    const comp0 = waveComposition(initialWave, diff);
    logZ('ready difficulty=' + diff.id + ' wave=' + initialWave + ' total=' + comp0.total + ' seed=' + seed +
      ' bot=' + (bot ? 1 : 0) + ' god=' + (god ? 1 : 0) + ' test=' + (testKind || '-') +
      ' gap=' + spawnGapForWave(initialWave, diff).toFixed(3) + ' inter=' + intermissionForWave(initialWave, diff).toFixed(2));
    logZ('map ' + RX + 'x' + RY + ' tiles world=' + WW + 'x' + WH + ' solids=' + S.solids.length + ' breakables=' + S.breakables.length + ' spawns=' + S.spawnPoints.length + ' pickups=' + S.pickups.length);
    if (S.testMode) {
      S.phase = 'test';
      S.overlay = 'play';
      runWeaponTests();
    }
  }

  return {
    on_start, update, on_key_down, on_key_up, on_wheel,
    on_pointer_down, on_pointer_up, on_pointer_move,
  };
}
