#!/usr/bin/env node
/* 回声盲道 · 世界生成器（确定性；无第三方依赖）
 *
 *   node tools/gen_world.mjs
 *
 * 输入：config/game.json（唯一真相）
 * 输出：
 *   assets/tex/*.png（细节贴图、出口牌、UI 贴图）
 *   prefabs/level_<id>.prefab.json（每关一座完整 3D 迷宫：墙/地/门/道具/灯/化身/轨迹点）
 *   menu.scn、game.scn
 *   scripts/gen/config.js（运行期常量：关卡网格/材质/环境声/相机/配色）
 *
 * 约束：同一输入重跑逐字节一致；生成物不手改。
 */
import fs from 'node:fs';
import path from 'node:path';
import url from 'node:url';
import * as T from './gen_tex.mjs';
import {
  DIRS, DIR_ORDER, openNeighbors, findPath, yawForDir, taskTitle,
} from '../scripts/lib/maze-model.js';

const ROOT = path.resolve(path.dirname(url.fileURLToPath(import.meta.url)), '..');
const CFG = JSON.parse(fs.readFileSync(path.join(ROOT, 'config', 'game.json'), 'utf8'));
const W = CFG.world, C = CFG.cane, META = CFG.meta;

const r3 = (v) => Math.round(v * 1000) / 1000;
const r4 = (v) => Math.round(v * 10000) / 10000;
const r5 = (v) => Math.round(v * 100000) / 100000;
const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
const s2l = (c) => (c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4));
const hex = (h) => T.hexRGB(h);
const lin = (h) => hex(h).map(s2l);
const linColor = (h, a = 1) => { const c = lin(h); return { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a }; };
const srgbArr = (h) => hex(h).map(r4);

function mulberry32(a) {
  return function () {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
function shuffle(arr, rnd) {
  for (let i = arr.length - 1; i > 0; --i) {
    const j = Math.floor(rnd() * (i + 1));
    [arr[i], arr[j]] = [arr[j], arr[i]];
  }
  return arr;
}
const pick = (arr, rnd) => arr[Math.floor(rnd() * arr.length) % arr.length];
const keyOf = (x, y) => x + ',' + y;

/* ---------------- 迷宫生成（运行时 + 声学/视觉共用） ---------------- */
function floorDistances(level, start) {
  const dist = new Map();
  dist.set(keyOf(start[0], start[1]), 0);
  const q = [start];
  for (let head = 0; head < q.length; ++head) {
    const [x, y] = q[head];
    const d = dist.get(keyOf(x, y));
    for (const nb of openNeighbors(level, x, y)) {
      const k = keyOf(nb.x, nb.y);
      if (!dist.has(k)) { dist.set(k, d + 1); q.push([nb.x, nb.y]); }
    }
  }
  return dist;
}

function generateLevel(spec, index) {
  const rng = mulberry32(spec.seed);
  const cols = 2 * spec.cols + 1, rows = 2 * spec.rows + 1;
  const cell = W.cell;
  const g = Array.from({ length: rows }, () => Array(cols).fill('#'));
  const seen = new Set();
  const stack = [[0, 0]];
  seen.add('0,0');
  g[1][1] = '.';
  while (stack.length) {
    const [cx, cy] = stack[stack.length - 1];
    const cand = [];
    for (const name of DIR_ORDER) {
      const d = DIRS[name];
      const nx = cx + d.dx, ny = cy + d.dy;
      if (nx < 0 || ny < 0 || nx >= spec.cols || ny >= spec.rows) continue;
      if (seen.has(keyOf(nx, ny))) continue;
      cand.push({ nx, ny, dx: d.dx, dy: d.dy });
    }
    shuffle(cand, rng);
    if (!cand.length) { stack.pop(); continue; }
    const c = cand[0];
    seen.add(keyOf(c.nx, c.ny));
    g[1 + 2 * cy + c.dy][1 + 2 * cx + c.dx] = '.';
    g[1 + 2 * c.ny][1 + 2 * c.nx] = '.';
    stack.push([c.nx, c.ny]);
  }
  /* 少量环路：从剩余墙格中打通若干处（不破边界）。 */
  const cand = [];
  for (let ry = 0; ry < spec.rows; ++ry) {
    for (let rx = 0; rx < spec.cols; ++rx) {
      if (rx + 1 < spec.cols) {
        const wx = 2 * rx + 2, wy = 2 * ry + 1;
        if (g[wy][wx] === '#') cand.push([wx, wy]);
      }
      if (ry + 1 < spec.rows) {
        const wx = 2 * rx + 1, wy = 2 * ry + 2;
        if (g[wy][wx] === '#') cand.push([wx, wy]);
      }
    }
  }
  shuffle(cand, rng);
  const nloops = Math.round(cand.length * spec.loops);
  for (let i = 0; i < nloops; ++i) { const [x, y] = cand[i]; g[y][x] = '.'; }
  const grid = g.map((row) => row.join(''));
  const temp = { cols, rows, cell, grid, mats: null };

  const distMap = floorDistances(temp, [1, 1]);
  const floor = [];
  for (let y = 0; y < rows; ++y) for (let x = 0; x < cols; ++x) if (g[y][x] === '.') floor.push([x, y]);
  const degOf = (x, y) => openNeighbors(temp, x, y).length;
  const distOf = (x, y) => distMap.get(keyOf(x, y)) ?? -1;
  const specialStart = (x, y) => x === 1 && y === 1;
  const dead = floor.filter(([x, y]) => degOf(x, y) === 1 && !specialStart(x, y));
  dead.sort((a, b) => distOf(b[0], b[1]) - distOf(a[0], a[1]) || a[1] - b[1] || a[0] - b[0]);
  let exitCell = dead[0];
  if (!exitCell) {
    const c2 = floor.filter(([x, y]) => !specialStart(x, y) && DIR_ORDER.some((n) => {
      const d = DIRS[n]; return g[y + d.dy] && g[y + d.dy][x + d.dx] === '#';
    }));
    c2.sort((a, b) => distOf(b[0], b[1]) - distOf(a[0], a[1]) || a[1] - b[1] || a[0] - b[0]);
    exitCell = c2[0];
  }
  if (!exitCell) throw new Error('maze has no exit candidate: ' + spec.id);
  let exitDir = null, doorCell = null;
  for (const name of DIR_ORDER) {
    const d = DIRS[name];
    const nx = exitCell[0] + d.dx, ny = exitCell[1] + d.dy;
    if (g[ny] && g[ny][nx] === '#') { exitDir = name; doorCell = [nx, ny]; break; }
  }
  if (!doorCell) throw new Error('exit cell has no wall neighbor: ' + spec.id);

  let keyCell = null;
  if (spec.task === 'key_exit') {
    const kd = dead.filter(([x, y]) => !specialStart(x, y) && !(x === exitCell[0] && y === exitCell[1]) && distOf(x, y) >= 3);
    if (kd.length) keyCell = kd[0];
    else {
      const k2 = floor.filter(([x, y]) => !specialStart(x, y) && !(x === exitCell[0] && y === exitCell[1]) && distOf(x, y) >= 3);
      k2.sort((a, b) => distOf(b[0], b[1]) - distOf(a[0], a[1]) || a[1] - b[1] || a[0] - b[0]);
      keyCell = k2[0] || null;
    }
    if (!keyCell) throw new Error('maze has no key candidate: ' + spec.id);
  }

  /* 墙面声学/视觉材质：边界混凝土；内部按 3×3 格分区轮换；补齐未出现的材质。 */
  const palette = [];
  for (const m of spec.walls) if (!palette.includes(m)) palette.push(m);
  const mats = Array.from({ length: rows }, () => Array(cols).fill(''));
  const off = spec.seed % 97;
  for (let y = 0; y < rows; ++y) {
    for (let x = 0; x < cols; ++x) {
      if (g[y][x] !== '#') continue;
      const boundary = x === 0 || y === 0 || x === cols - 1 || y === rows - 1;
      mats[y][x] = boundary ? 'concrete'
        : palette[(Math.floor(x / 3) + 2 * Math.floor(y / 3) + off) % palette.length];
    }
  }
  const present = new Set();
  for (let y = 0; y < rows; ++y) for (let x = 0; x < cols; ++x) if (g[y][x] === '#') present.add(mats[y][x]);
  const interiorWalls = [];
  for (let y = 0; y < rows; ++y) for (let x = 0; x < cols; ++x) {
    if (g[y][x] === '#' && x > 0 && y > 0 && x < cols - 1 && y < rows - 1) interiorWalls.push([x, y]);
  }
  for (const m of palette) {
    if (present.has(m)) continue;
    const spot = interiorWalls.find(([x, y]) => {
      if (mats[y][x] === m) return false;
      return DIR_ORDER.some((n) => {
        const d = DIRS[n]; const nx = x + d.dx, ny = y + d.dy;
        return g[ny] && g[ny][nx] === '.';
      });
    });
    if (spot) { mats[spot[1]][spot[0]] = m; present.add(m); }
  }

  /* 地面色调：同样按 2×2 格分区（视觉） */
  const tones = [];
  for (const t of spec.floors) if (!tones.includes(t)) tones.push(t);
  const floorTones = Array.from({ length: rows }, () => Array(cols).fill(0));
  for (const [x, y] of floor) {
    floorTones[y][x] = (Math.floor(x / 2) + 2 * Math.floor(y / 2) + Math.floor(spec.seed / 7)) % tones.length;
  }

  const target = keyCell || exitCell;
  const path = findPath(temp, [1, 1], target);
  if (!path) throw new Error('target not reachable: ' + spec.id);
  const first = path.cells[0] || [1, 1];
  let startDir = 'N';
  for (const name of DIR_ORDER) {
    const d = DIRS[name];
    if (1 + d.dx === first[0] && 1 + d.dy === first[1]) { startDir = name; break; }
  }

  const level = {
    id: spec.id,
    name: spec.name,
    short: spec.short,
    subtitle: spec.subtitle,
    task: spec.task,
    taskTitle: taskTitle(spec.task),
    seed: spec.seed,
    cols, rows, cell,
    grid,
    mats,
    floorTones,
    start: [1, 1],
    startDir,
    exit: exitCell,
    door: doorCell,
    exitDir,
    key: keyCell,
    par_time: spec.par_time,
    par_noise: spec.par_noise,
    ambient: spec.ambient,
    palette: spec.palette,
  };

  const bounds = {
    w: cols * cell, d: rows * cell,
    minX: -cols * cell / 2 - W.base_margin,
    maxX: cols * cell / 2 + W.base_margin + (spec.extra_right || 0),
    minZ: -rows * cell / 2 - W.base_margin,
    maxZ: rows * cell / 2 + W.base_margin,
  };
  level.overview = fitOverview(bounds, W);

  const diagnostics = {
    id: spec.id, cols, rows, seed: spec.seed, task: spec.task,
    exit: exitCell, exitDir, key: keyCell, startDir,
    pathToTarget: path.dist,
    deadEnds: dead.length,
    floorCells: floor.length,
    wallMats: countMats(mats, grid),
    floorTones: tones.length,
    bounds: { minX: r3(bounds.minX), maxX: r3(bounds.maxX), minZ: r3(bounds.minZ), maxZ: r3(bounds.maxZ) },
    overview: level.overview,
  };
  return { level, bounds, diagnostics, distMap };
}

function countMats(mats, grid) {
  const out = {};
  for (let y = 0; y < grid.length; ++y) for (let x = 0; x < grid[y].length; ++x) {
    if (grid[y][x] !== '#') continue;
    const m = mats[y][x];
    out[m] = (out[m] || 0) + 1;
  }
  return out;
}

/* ---------------- 俯瞰相机自动取景（确定） ---------------- */
function fitOverview(bounds, world) {
  const cam = world.camera;
  const aspect = META.width / META.height;
  const tanV = Math.tan(cam.fov_y * Math.PI / 360);
  const tanH = tanV * aspect;
  const el = cam.overview_elevation_deg * Math.PI / 180;
  const pad = cam.overview_pad;
  const pts = [];
  const y0 = -world.floor_thickness - world.base_height, y1 = world.wall_height + 0.35;
  for (const x of [bounds.minX - pad, bounds.maxX + pad]) {
    for (const z of [bounds.minZ - pad, bounds.maxZ + pad]) {
      for (const y of [y0, y1]) pts.push([x, y, z]);
    }
  }
  const norm = (v) => { const l = Math.hypot(v[0], v[1], v[2]) || 1; return [v[0] / l, v[1] / l, v[2] / l]; };
  const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
  let lo = 6, hi = 180, best = hi;
  let bestTx = 0;
  const boxCx = (bounds.minX + bounds.maxX) * 0.5;
  const boxCz = (bounds.minZ + bounds.maxZ) * 0.5;
  const boxCy = (y0 + y1) * 0.5;
  const wantCx = cam.overview_center_x;
  for (let it = 0; it < 60; ++it) {
    const mid = (lo + hi) * 0.5;
    /* 目标点向 -X 偏移 → 迷宫整体出现在画面偏右（给左侧结果卡留位）。
     * 迭代求 tx，使 8 个包围角点投影区间的中心落在 overview_center_x。 */
    let tx = -wantCx * mid * tanH;
    let ext = null;
    for (let k = 0; k < 6; ++k) {
      const target = [tx, cam.overview_target[1], cam.overview_target[2]];
      const pos = [target[0], target[1] + mid * Math.sin(el), target[2] + mid * Math.cos(el)];
      const f = norm(sub(target, pos));
      const r = norm(cross(f, [0, 1, 0]));
      const u = cross(r, f);
      let mnx = 1e9, mxx = -1e9, mny = 1e9, mxy = -1e9;
      let behind = false;
      for (const p of pts) {
        const d = sub(p, pos);
        const zc = dot(d, f);
        if (zc <= 0.05) { behind = true; break; }
        const nx = dot(d, r) / (zc * tanV * aspect);
        const ny = dot(d, u) / (zc * tanV);
        if (nx < mnx) mnx = nx;
        if (nx > mxx) mxx = nx;
        if (ny < mny) mny = ny;
        if (ny > mxy) mxy = ny;
      }
      ext = { behind, mnx, mxx, mny, mxy };
      if (behind) break;
      const shift = (mnx + mxx) * 0.5 - wantCx;
      if (Math.abs(shift) < 1e-5) break;
      tx += shift * mid * tanH;
    }
    const ok = ext && !ext.behind && ext.mnx >= wantCx - cam.overview_ndc_half_x - 1e-6 &&
      ext.mxx <= wantCx + cam.overview_ndc_half_x + 1e-6 &&
      Math.max(Math.abs(ext.mny), Math.abs(ext.mxy)) <= cam.overview_ndc_y + 1e-6;
    if (ok) { best = mid; bestTx = tx; hi = mid; } else lo = mid;
  }
  const target = [bestTx, cam.overview_target[1], cam.overview_target[2]];
  return {
    target: target.map(r3),
    pos: [r3(target[0]), r3(target[1] + best * Math.sin(el)), r3(target[2] + best * Math.cos(el))],
    fovY: cam.fov_y,
    orbitAmp: cam.orbit_amp_rad,
    orbitSpeed: cam.orbit_speed,
  };
}

/* ---------------- 场景/节点构建工具 ---------------- */
function node(name, components, children) {
  const n = { name, components };
  if (children && children.length) n.children = children;
  return n;
}
function vec3(x, y, z) { return { x: r5(x), y: r5(y), z: r5(z) }; }
function compTransform(pos = [0, 0, 0], rot = [0, 0, 0], scale = [1, 1, 1]) {
  return {
    type: 'scene.Transform3D',
    local: { position: vec3(...pos), rotation: vec3(...rot), scale: vec3(...scale) },
  };
}
function pbr(o) {
  o = o || {};
  const c = lin(o.color || '#ffffff');
  const e = lin(o.emissive || '#000000');
  const out = {
    type: 'asset.PbrMaterial',
    name: o.name || '',
    base_color: { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a: o.alpha ?? 1.0 },
    metallic: r4(o.metallic ?? 0.0),
    roughness: r4(o.roughness ?? 0.65),
    side: o.side ?? 0,
    alpha_mode: o.alpha_mode ?? 0,
    opacity: 1.0,
    emissive: { x: r4(e[0]), y: r4(e[1]), z: r4(e[2]) },
    emissive_intensity: r4(o.emissive_intensity ?? 1.0),
    env_intensity: r4(o.env_intensity ?? 1.0),
  };
  if (o.texture) out.base_color_texture = o.texture;
  if (o.shading_model !== undefined) out.shading_model = o.shading_model;
  if (o.uv) out.uv_scale = { x: r4(o.uv[0]), y: r4(o.uv[1]) };
  if (o.clearcoat !== undefined) { out.clearcoat = r4(o.clearcoat); out.clearcoat_roughness = r4(o.clearcoat_roughness ?? 0.08); }
  return out;
}
const GEO = { cube: 0, sphere: 1, plane: 2, cylinder: 3, cone: 4, torus: 5, capsule: 6 };

function geomNode(name, geom, size, pos, mat, opts = {}) {
  const m = {
    type: 'render.MeshRenderer',
    geometry: geom,
    geometry_size: vec3(...size),
    cast_shadow: opts.cast === false ? 0 : 1,
    receive_shadow: opts.receive === false ? false : true,
  };
  if (opts.meshPath) m.mesh_path = opts.meshPath;
  if (opts.cull === false) m.frustum_culled = false;
  return node(name, [compTransform(pos, opts.rot || [0, 0, 0], opts.scale || [1, 1, 1]), m, pbr(mat)]);
}

function lightNode(name, type, pos, rot, o) {
  const c = lin(o.color);
  return node(name, [
    compTransform(pos, rot || [0, 0, 0]),
    {
      type: 'render.Light',
      __light_type__: type,
      intensity: r4(o.intensity),
      color: { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a: 1.0 },
      range: r4(o.range ?? 10.0),
      inner_angle: r4(o.inner_angle ?? 20.0),
      outer_angle: r4(o.outer_angle ?? 30.0),
      shadow_mode: o.shadow_mode ?? 0,
      shadow_bias: o.shadow_bias ?? 0.001,
      shadow_distance: r4(o.shadow_distance ?? 50.0),
      shadow_cascades: o.shadow_cascades ?? 1,
      shadow_resolution: o.shadow_resolution ?? 1024,
      shadow_normal_bias: o.shadow_normal_bias ?? 0.02,
      shadow_fade_distance: o.shadow_fade_distance ?? 0.15,
    },
  ]);
}

function serializeDoc(doc) {
  return JSON.stringify(doc, null, 1).replace(/"__light_type__":/g, '"type":') + '\n';
}

/* ---------------- 写出生成物 ---------------- */
function writeConfigJs(levels) {
  const colors = {};
  for (const [k, v] of Object.entries(CFG.colors)) colors[k] = srgbArr(v);
  const materials = {};
  for (const [k, v] of Object.entries(CFG.materials)) materials[k] = v;
  const runtimeLevels = levels.map((l) => {
    const out = { ...l };
    delete out.overviewTmp;
    return out;
  });
  const text = `// 由 tools/gen_world.mjs 从 config/game.json 生成 —— 不要手改。
/* eslint-disable */
export const META = ${JSON.stringify(CFG.meta, null, 2)};
export const WORLD = ${JSON.stringify(CFG.world, null, 2)};
export const PLAYER = ${JSON.stringify(CFG.player, null, 2)};
export const CANE = ${JSON.stringify(CFG.cane, null, 2)};
export const GRADE = ${JSON.stringify(CFG.grade, null, 2)};
export const AUDIO = ${JSON.stringify(CFG.audio, null, 2)};
export const MATERIALS = ${JSON.stringify(materials, null, 2)};
export const FLOOR_TONES = ${JSON.stringify(CFG.floor_tones, null, 2)};
export const AMBIENCE = ${JSON.stringify(CFG.ambience, null, 2)};
export const COLORS = ${JSON.stringify(colors, null, 2)};
export const ASSETS = ${JSON.stringify(CFG.assets, null, 2)};
export const LEVELS = ${JSON.stringify(runtimeLevels, null, 2)};
export const CFG = { META, WORLD, PLAYER, CANE, GRADE, AUDIO, MATERIALS, FLOOR_TONES, AMBIENCE, COLORS, ASSETS, LEVELS };
`;
  fs.mkdirSync(path.join(ROOT, 'scripts', 'gen'), { recursive: true });
  fs.writeFileSync(path.join(ROOT, 'scripts', 'gen', 'config.js'), text);
}

function writePrefab(name, entities) {
  const doc = { name, entities };
  const file = path.join(ROOT, 'prefabs', name + '.prefab.json');
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, serializeDoc(doc));
  return file;
}

function cameraNode(overview) {
  const linBg = linColor('#05080c');
  return node('camera', [
    compTransform(overview.pos, [0, 0, 0]),
    {
      type: 'render.Camera3D',
      fov_y: W.camera.fov_y, near: W.camera.near, far: W.camera.far,
      orbit_controls: false, clear_mode: 1, clear_color: linBg,
      exposure: 1.0, active: true, priority: 0,
      small_feature_cull_px: 0, occlusion_culling: false,
    },
  ]);
}

function writeGameScene(levels) {
  const first = levels[0].overview;
  const linSky = linColor('#b8c6df');
  const linGround = linColor('#22252b');
  const doc = {
    title: 'echo_game',
    script: 'scripts/game.js',
    width: META.width, height: META.height, views: 1, seed: META.seed,
    env_color: linColor('#3c4658'),
    env_intensity: 0.9,
    env_sky_color: linSky,
    env_ground_color: linGround,
    env_highlight: 1.0,
    msaa_samples: 4,
    entities: [
      cameraNode(first),
      ...levels.map((l, i) => node('level_' + i, [
        compTransform([0, 0, 0]),
        { type: 'scn.PrefabInstance', source: `prefabs/level_${l.id}.prefab.json` },
      ])),
    ],
  };
  fs.writeFileSync(path.join(ROOT, 'game.scn'), serializeDoc(doc));
}

function writeMenuScene() {
  const doc = {
    title: 'echo_menu',
    script: 'scripts/menu.js',
    width: META.width, height: META.height, views: 1, seed: META.seed,
    env_color: linColor('#0b1018'),
    env_intensity: 0.35,
    env_sky_color: linColor('#31435d'),
    env_ground_color: linColor('#080a0d'),
    env_highlight: 0.8,
    entities: [],
  };
  fs.writeFileSync(path.join(ROOT, 'menu.scn'), serializeDoc(doc));
}

function main() {
  const levels = [];
  const diagnostics = [];
  for (let i = 0; i < CFG.levels.length; ++i) {
    const built = generateLevel(CFG.levels[i], i);
    levels.push(built.level);
    diagnostics.push(built.diagnostics);
  }
  const texDir = path.join(ROOT, 'assets', 'tex');
  fs.mkdirSync(texDir, { recursive: true });
  const detail = T.makeDetailTextures(texDir);
  const ui = T.makeUiTextures(texDir, CFG.colors, CFG.visual);

  const prefabStats = [];
  for (let i = 0; i < levels.length; ++i) {
    const spec = CFG.levels[i];
    const level = levels[i];
    const bounds = {
      minX: -level.cols * level.cell / 2 - W.base_margin,
      maxX: level.cols * level.cell / 2 + W.base_margin + (spec.extra_right || 0),
      minZ: -level.rows * level.cell / 2 - W.base_margin,
      maxZ: level.rows * level.cell / 2 + W.base_margin,
    };
    const ents = buildLevelEntities(spec, level, bounds, i);
    writePrefab('level_' + level.id, ents);
    prefabStats.push({ id: level.id, entities: ents.length, bounds });
  }
  writeConfigJs(levels);
  writeGameScene(levels);
  writeMenuScene();
  console.log('echo-maze gen: textures=' + (detail.length + ui.length) + ' (detail ' + detail.length + ', ui ' + ui.length + ')');
  for (const d of diagnostics) {
    console.log(`  level ${d.id}: ${d.cols}x${d.rows} floor=${d.floorCells} deadEnds=${d.deadEnds} path=${d.pathToTarget} exit=${d.exit}/${d.exitDir} key=${d.key} startDir=${d.startDir} mats=${JSON.stringify(d.wallMats)} camDist=${Math.hypot(d.overview.pos[0] - d.overview.target[0], d.overview.pos[1] - d.overview.target[1], d.overview.pos[2] - d.overview.target[2]).toFixed(1)}`);
  }
  for (const p of prefabStats) console.log(`  prefab level_${p.id}: entities=${p.entities}`);
}

/* ---------------- 实体构建（真实实现） ---------------- */
function buildLevelEntities(spec, level, bounds, idx) {
  const cell = level.cell, cols = level.cols, rows = level.rows;
  const V = CFG.visual;
  const P = `l${idx}_`;
  const wgx = (g) => (g - cols / 2) * cell;
  const wgy = (g) => (g - rows / 2) * cell;
  const cwx = (cx) => wgx(cx + 0.5);
  const cwz = (cy) => wgy(cy + 0.5);
  const ents = [];
  const size = { wallH: W.wall_height, capH: W.cap_height, floorT: W.floor_thickness };

  const wallMat = (name) => {
    const m = CFG.materials[name] || CFG.materials.concrete;
    return {
      name, color: m.color, texture: m.texture || '', roughness: m.roughness, metallic: m.metallic,
      env_intensity: m.env, uv: m.uv || [1, 1], side: 0,
    };
  };
  const floorToneHex = (tone) => CFG.floor_tones[tone] || '#4a5561';
  const trimMat = { color: V.trim, texture: 'assets/tex/concrete.png', roughness: 0.82, metallic: 0.08, env_intensity: 0.35, uv: [1.2, 1.2], side: 0 };
  const plinthMat = { color: V.plinth, texture: 'assets/tex/concrete.png', roughness: 0.86, metallic: 0.0, env_intensity: 0.3, uv: [6, 6], side: 0 };
  const pipeMat = { color: V.pipe, roughness: 0.34, metallic: 0.82, env_intensity: 0.9, side: 0 };
  const darkMetalMat = { color: V.lampMetal, roughness: 0.42, metallic: 0.65, env_intensity: 0.8, side: 0 };

  /* 底座平台 */
  const baseW = bounds.maxX - bounds.minX, baseD = bounds.maxZ - bounds.minZ;
  const baseCx = (bounds.minX + bounds.maxX) / 2, baseCz = (bounds.minZ + bounds.maxZ) / 2;
  ents.push(geomNode(P + 'plinth', GEO.cube, [baseW, W.base_height, baseD],
    [baseCx, -size.floorT - W.base_height / 2, baseCz], plinthMat, { cast: false, receive: true }));

  const floorInfo = [];
  for (let y = 0; y < rows; ++y) {
    for (let x = 0; x < cols; ++x) {
      if (level.grid[y][x] === '#') continue;
      const toneName = CFG.levels[idx].floors[level.floorTones[y][x]] || CFG.levels[idx].floors[0];
      const mat = { color: floorToneHex(toneName), texture: 'assets/tex/floor.png', roughness: 0.7, metallic: 0.02, env_intensity: 0.5, uv: [1, 1], side: 0 };
      ents.push(geomNode(P + `floor_${x}_${y}`, GEO.cube, [cell - 0.025, size.floorT, cell - 0.025],
        [cwx(x), -size.floorT / 2, cwz(y)], mat, { cast: false, receive: true }));
      floorInfo.push({ x, y, wx: cwx(x), wz: cwz(y), deg: openNeighbors(level, x, y).length });
    }
  }

  /* 墙体 + 墙帽 */
  for (let y = 0; y < rows; ++y) {
    for (let x = 0; x < cols; ++x) {
      if (level.grid[y][x] !== '#') continue;
      const matName = level.mats[y][x] || 'concrete';
      ents.push(geomNode(P + `wall_${x}_${y}`, GEO.cube, [cell, size.wallH, cell],
        [cwx(x), size.wallH / 2, cwz(y)], wallMat(matName), { cast: true, receive: true }));
      ents.push(geomNode(P + `cap_${x}_${y}`, GEO.cube, [cell + 0.035, size.capH, cell + 0.035],
        [cwx(x), size.wallH + size.capH / 2, cwz(y)], trimMat, { cast: true, receive: true }));
    }
  }

  /* 出口门 */
  const ex = level.exit[0], ey = level.exit[1];
  const dirVec = DIRS[level.exitDir];
  const nx = -dirVec.dx, ny = -dirVec.dy; // 从门墙指向出口格（网格方向）
  const faceWx = cwx(ex) + (dirVec.dx !== 0 ? dirVec.dx * cell * 0.5 : 0);
  const faceWz = cwz(ey) + (dirVec.dy !== 0 ? dirVec.dy * cell * 0.5 : 0);
  const rotY = level.exitDir === 'N' ? 0 : level.exitDir === 'E' ? -Math.PI / 2 : level.exitDir === 'S' ? Math.PI : Math.PI / 2;
  const nWx = nx, nWz = ny;
  ents.push(geomNode(P + 'door_frame', GEO.cube, [1.56, 2.38, 0.15], [faceWx + nWx * 0.075, 1.19, faceWz + nWz * 0.075],
    { color: V.doorFrame, roughness: 0.5, metallic: 0.55, env_intensity: 0.7, side: 0 }, { rot: [0, rotY, 0] }));
  ents.push(geomNode(P + 'door_panel', GEO.cube, [1.24, 2.08, 0.17], [faceWx + nWx * 0.15, 1.06, faceWz + nWz * 0.15],
    { color: V.doorPanel, texture: 'assets/tex/wood.png', roughness: 0.66, metallic: 0.05, env_intensity: 0.4, uv: [1.1, 1.3], side: 0 }, { rot: [0, rotY, 0] }));
  const localRight = [Math.cos(rotY), 0, -Math.sin(rotY)];
  ents.push(geomNode(P + 'door_handle', GEO.sphere, [0.085, 0.085, 0.085],
    [faceWx + nWx * 0.255 + localRight[0] * 0.4, 1.02, faceWz + nWz * 0.255 + localRight[2] * 0.4],
    { color: '#e8c15a', roughness: 0.24, metallic: 0.95, env_intensity: 1.2, side: 0 }, { cast: false }));
  ents.push(geomNode(P + 'exit_sign', GEO.plane, [1.12, 0.56, 0], [faceWx + nWx * 0.24, 2.52, faceWz + nWz * 0.24],
    { color: '#ffffff', texture: 'assets/tex/exit_sign.png', roughness: 0.5, metallic: 0.0, env_intensity: 0.0, shading_model: 2, side: 2 },
    { rot: [0, rotY, 0], cast: false, receive: false }));
  ents.push(lightNode(P + 'exit_light', 1, [faceWx + nWx * 0.95, 2.35, faceWz + nWz * 0.95], [0, 0, 0],
    { color: V.exitLight, intensity: 3.2, range: 5.8, shadow_mode: 0 }));

  /* 起点标记 */
  ents.push(geomNode(P + 'start_mark', GEO.cylinder, [0.42, 0.02, 0], [cwx(level.start[0]), 0.016, cwz(level.start[1])],
    { color: V.startMark, roughness: 0.4, metallic: 0.1, emissive: V.startMark, emissive_intensity: 1.25, env_intensity: 0.2, side: 0 }, { cast: false }));

  /* 钥匙基座 */
  if (level.key) {
    const kx = cwx(level.key[0]), kz = cwz(level.key[1]);
    ents.push(geomNode(P + 'key_pedestal', GEO.cylinder, [0.32, 0.84, 0], [kx, 0.42, kz],
      { color: V.pedestal, roughness: 0.58, metallic: 0.25, env_intensity: 0.5, side: 0 }));
    ents.push(geomNode(P + 'key_pedestal_top', GEO.cylinder, [0.36, 0.05, 0], [kx, 0.865, kz],
      { color: V.pedestal, roughness: 0.45, metallic: 0.4, env_intensity: 0.6, side: 0 }));
    const gold = { color: V.keyMetal, roughness: 0.22, metallic: 0.95, emissive: '#8a5a10', emissive_intensity: 0.45, env_intensity: 1.2, side: 0 };
    ents.push(geomNode(P + 'key_ring', GEO.torus, [0.12, 0.032, 0], [kx - 0.1, 1.02, kz], gold, { rot: [1.1, 0.2, 0.4], cast: false }));
    ents.push(geomNode(P + 'key_stem', GEO.cube, [0.038, 0.34, 0.038], [kx + 0.045, 0.99, kz + 0.01], gold, { rot: [0, 0, 1.05], cast: false }));
    ents.push(geomNode(P + 'key_tooth_a', GEO.cube, [0.12, 0.045, 0.04], [kx + 0.14, 0.9, kz + 0.01], gold, { rot: [0, 0, 1.05], cast: false }));
    ents.push(geomNode(P + 'key_tooth_b', GEO.cube, [0.085, 0.04, 0.04], [kx + 0.19, 0.985, kz + 0.01], gold, { rot: [0, 0, 1.05], cast: false }));
    ents.push(lightNode(P + 'key_light', 1, [kx, 1.72, kz], [0, 0, 0], { color: V.keyLight, intensity: 2.7, range: 5.2, shadow_mode: 0 }));
  }

  /* 轨迹点 */
  const trailMat = { color: V.trailBase, roughness: 0.45, metallic: 0.1, emissive: V.trailMark, emissive_intensity: 2.1, env_intensity: 0.15, side: 0 };
  for (const f of floorInfo) {
    ents.push(geomNode(P + `trail_${f.x}_${f.y}`, GEO.cylinder, [0.135, 0.022, 0], [f.wx, 0.018, f.wz], trailMat, { cast: false, receive: false }));
  }

  /* 玩家化身 */
  const avatarYaw = yawForDir(level.startDir);
  const matCoat = { color: V.avatarCoat, roughness: 0.82, metallic: 0.0, env_intensity: 0.35, side: 0 };
  const matSkin = { color: V.avatarSkin, roughness: 0.7, metallic: 0.0, env_intensity: 0.35, side: 0 };
  const matScarf = { color: V.avatarScarf, roughness: 0.85, metallic: 0.0, env_intensity: 0.3, side: 0 };
  const matPants = { color: V.avatarPants, roughness: 0.85, metallic: 0.0, env_intensity: 0.3, side: 0 };
  const matCane = { color: V.avatarCane, roughness: 0.38, metallic: 0.1, env_intensity: 0.7, side: 0 };
  ents.push(node(P + 'avatar', [compTransform([cwx(level.start[0]), 0, cwz(level.start[1])], [0, avatarYaw, 0])], [
    geomNode(P + 'avatar_leg_l', GEO.capsule, [0.13, 0.52, 0], [-0.13, 0.4, 0.02], matPants),
    geomNode(P + 'avatar_leg_r', GEO.capsule, [0.13, 0.52, 0], [0.13, 0.4, 0.02], matPants),
    geomNode(P + 'avatar_coat', GEO.capsule, [0.27, 0.78, 0], [0, 0.95, 0], matCoat),
    geomNode(P + 'avatar_scarf', GEO.cylinder, [0.185, 0.09, 0], [0, 1.45, 0], matScarf),
    geomNode(P + 'avatar_head', GEO.sphere, [0.205, 0.205, 0.205], [0, 1.67, -0.015], matSkin),
    geomNode(P + 'avatar_hair', GEO.sphere, [0.21, 0.16, 0.205], [0, 1.74, 0.035], { color: '#1c1a19', roughness: 0.9, env_intensity: 0.25, side: 0 }),
    geomNode(P + 'avatar_cane', GEO.cylinder, [0.024, 1.22, 0], [0.34, 0.6, -0.38], matCane, { rot: [0.63, 0, -0.06] }),
    geomNode(P + 'avatar_cane_tip', GEO.sphere, [0.05, 0.05, 0.05], [0.365, 0.065, -0.735], { color: '#d94c3f', roughness: 0.5, env_intensity: 0.3, side: 0 }),
  ]));

  /* 灯与道具 */
  const startKey = keyOf(level.start[0], level.start[1]);
  const exitKey = keyOf(level.exit[0], level.exit[1]);
  const keyKey = level.key ? keyOf(level.key[0], level.key[1]) : '';
  const distMap = floorDistances(level, level.start);
  for (const f of floorInfo) f.dist = distMap.get(keyOf(f.x, f.y)) ?? 0;
  const maxDist = Math.max(1, ...floorInfo.map((f) => f.dist));
  const isSpecial = (f) => keyOf(f.x, f.y) === startKey || keyOf(f.x, f.y) === exitKey || keyOf(f.x, f.y) === keyKey;

  const lampCells = [];
  const lampCand = floorInfo.filter((f) => !isSpecial(f) && f.deg <= 2).sort((a, b) => a.dist - b.dist || a.y - b.y || a.x - b.x);
  for (const frac of [0.34, 0.72]) {
    const want = maxDist * frac;
    let best = null, bestD = 1e9;
    for (const f of lampCand) {
      if (lampCells.includes(f)) continue;
      const dd = Math.abs(f.dist - want);
      if (dd < bestD) { best = f; bestD = dd; }
    }
    if (best) lampCells.push(best);
  }
  const lampMatBulb = { color: '#fff1d0', roughness: 0.4, metallic: 0.0, emissive: V.lampBulb, emissive_intensity: 2.4, env_intensity: 0.0, side: 0 };
  for (let i = 0; i < lampCells.length; ++i) {
    const f = lampCells[i];
    const ox = f.wx + cell * 0.22, oz = f.wz + cell * 0.2;
    ents.push(geomNode(P + `lamp_${i}_base`, GEO.cylinder, [0.2, 0.06, 0], [ox, 0.03, oz], darkMetalMat, { cast: false }));
    ents.push(geomNode(P + `lamp_${i}_pole`, GEO.cylinder, [0.028, 1.92, 0], [ox, 0.98, oz], darkMetalMat));
    ents.push(geomNode(P + `lamp_${i}_cap`, GEO.cylinder, [0.17, 0.055, 0], [ox, 2.09, oz], darkMetalMat, { cast: false }));
    ents.push(geomNode(P + `lamp_${i}_bulb`, GEO.sphere, [0.118, 0.118, 0.118], [ox, 2.0, oz], lampMatBulb, { cast: false, receive: false }));
    ents.push(lightNode(P + `lamp_${i}_light`, 1, [ox, 2.02, oz], [0, 0, 0], { color: V.lampLight, intensity: 3.3, range: 7.8, shadow_mode: 0 }));
  }

  const rng = mulberry32(spec.seed + 991);
  const lampSet = new Set(lampCells.map((f) => keyOf(f.x, f.y)));
  const deadAll = floorInfo.filter((f) => f.deg === 1 && !isSpecial(f) && !lampSet.has(keyOf(f.x, f.y)))
    .sort((a, b) => b.dist - a.dist || a.y - b.y || a.x - b.x);
  const loose = floorInfo.filter((f) => f.deg <= 2 && !isSpecial(f) && !lampSet.has(keyOf(f.x, f.y)) && !deadAll.includes(f))
    .sort((a, b) => b.dist - a.dist || a.y - b.y || a.x - b.x);
  const propPool = [...deadAll, ...loose];
  const usedProp = new Set();
  const takeProp = () => {
    for (const f of propPool) {
      const k = keyOf(f.x, f.y);
      if (!usedProp.has(k)) { usedProp.add(k); return f; }
    }
    return null;
  };
  let propSeq = 0;
  const crateMatA = { color: V.crateWood, texture: 'assets/tex/wood.png', roughness: 0.78, metallic: 0.0, env_intensity: 0.3, uv: [1, 1], side: 0 };
  const crateMatB = { color: V.crateDark, texture: 'assets/tex/wood.png', roughness: 0.82, metallic: 0.0, env_intensity: 0.28, uv: [1, 1], side: 0 };
  const addCrate = (f, offX, offZ, s, rot, matKey, yy) => {
    ents.push(geomNode(P + `prop_${propSeq++}`, GEO.cube, [s, s, s],
      [f.wx + offX, yy, f.wz + offZ], matKey === 'b' ? crateMatB : crateMatA, { rot: [0, rot, 0] }));
  };
  const addCrateStack = (f) => {
    const s = 0.62 + rng() * 0.1;
    const ox = (rng() * 0.4 + 0.2) * cell * 0.5 * (rng() < 0.5 ? -1 : 1);
    const oz = (rng() * 0.4 + 0.2) * cell * 0.5 * (rng() < 0.5 ? -1 : 1);
    addCrate(f, ox, oz, s, rng() * 1.2, 'a', s / 2);
    if (rng() < 0.75) {
      const s2 = 0.48 + rng() * 0.08;
      addCrate(f, ox + (rng() - 0.5) * 0.12, oz + (rng() - 0.5) * 0.12, s2, rng() * 1.4, rng() < 0.5 ? 'b' : 'a', s + s2 / 2);
    }
    if (rng() < 0.5) {
      const s3 = 0.42 + rng() * 0.06;
      addCrate(f, ox - 0.55, oz + 0.2, s3, rng() * 1.5, 'b', s3 / 2);
    }
  };
  const addBarrel = (f) => {
    const ox = (rng() - 0.5) * cell * 0.5, oz = (rng() - 0.5) * cell * 0.45;
    ents.push(geomNode(P + `prop_${propSeq++}`, GEO.cylinder, [0.27, 0.78, 0], [f.wx + ox, 0.39, f.wz + oz],
      { color: V.barrel, roughness: 0.42, metallic: 0.72, env_intensity: 0.8, side: 0 }));
    ents.push(geomNode(P + `prop_${propSeq++}`, GEO.cylinder, [0.282, 0.05, 0], [f.wx + ox, 0.66, f.wz + oz],
      { color: '#2a333c', roughness: 0.4, metallic: 0.7, env_intensity: 0.8, side: 0 }, { cast: false }));
  };
  const wallFacing = (f) => {
    for (const name of DIR_ORDER) {
      const d = DIRS[name];
      const wx2 = f.x + d.dx, wy2 = f.y + d.dy;
      if (wx2 < 0 || wy2 < 0 || wx2 >= cols || wy2 >= rows) continue;
      if (level.grid[wy2][wx2] === '#') return name;
    }
    return 'N';
  };
  const addShelf = (f) => {
    const side = wallFacing(f);
    const sd = DIRS[side];
    const px = f.wx + sd.dx * (cell * 0.5 - 0.2);
    const pz = f.wz + sd.dy * (cell * 0.5 - 0.2);
    const ry = side === 'N' ? 0 : side === 'E' ? -Math.PI / 2 : side === 'S' ? Math.PI : Math.PI / 2;
    const wood = { color: V.crateDark, texture: 'assets/tex/wood.png', roughness: 0.78, metallic: 0.0, env_intensity: 0.3, uv: [1, 1], side: 0 };
    const sq = propSeq++;
    const sn = (suf) => P + 'shelf_' + sq + '_' + suf;
    ents.push(node(P + `shelf_${sq}`, [compTransform([px, 0, pz], [0, ry, 0])], [
      geomNode(sn('back'), GEO.cube, [1.0, 1.82, 0.05], [0, 0.95, -0.12], wood),
      geomNode(sn('board_0'), GEO.cube, [1.02, 0.055, 0.34], [0, 0.12, 0.04], wood),
      geomNode(sn('board_1'), GEO.cube, [1.0, 0.045, 0.32], [0, 0.68, 0.04], wood),
      geomNode(sn('board_2'), GEO.cube, [1.0, 0.045, 0.32], [0, 1.2, 0.04], wood),
      geomNode(sn('board_3'), GEO.cube, [1.0, 0.05, 0.32], [0, 1.72, 0.04], wood),
      geomNode(sn('post_l'), GEO.cube, [0.055, 1.82, 0.3], [-0.49, 0.95, 0.02], wood),
      geomNode(sn('post_r'), GEO.cube, [0.055, 1.82, 0.3], [0.49, 0.95, 0.02], wood),
      geomNode(sn('box_a'), GEO.cube, [0.34, 0.3, 0.25], [-0.22, 0.31, 0.07], crateMatA, { rot: [0, 0.12, 0] }),
      geomNode(sn('box_b'), GEO.cube, [0.28, 0.24, 0.22], [0.24, 0.28, 0.06], crateMatB, { rot: [0, -0.1, 0] }),
      geomNode(sn('box_c'), GEO.cube, [0.3, 0.26, 0.22], [0.14, 0.82, 0.06], crateMatA, { rot: [0, 0.18, 0] }),
    ]));
  };
  const addArmchair = (f) => {
    const mat = { color: '#6d3a3f', texture: 'assets/tex/fabric.png', roughness: 0.95, metallic: 0.0, env_intensity: 0.25, uv: [1, 1], side: 0 };
    const wood = { color: V.crateDark, roughness: 0.78, metallic: 0.0, env_intensity: 0.3, side: 0 };
    const ry = rng() * 1.4 - 0.7;
    const offX = (rng() - 0.5) * cell * 0.35, offZ = (rng() - 0.5) * cell * 0.35;
    const armSeq = propSeq++;
    ents.push(node(P + `armchair_${armSeq}`, [compTransform([f.wx + offX, 0, f.wz + offZ], [0, ry, 0])], [
      geomNode(P + 'armchair_' + armSeq + '_seat', GEO.cube, [0.72, 0.34, 0.72], [0, 0.34, 0], mat),
      geomNode(P + 'armchair_' + armSeq + '_base', GEO.cube, [0.78, 0.14, 0.78], [0, 0.1, 0], wood),
      geomNode(P + 'armchair_' + armSeq + '_back', GEO.cube, [0.74, 0.82, 0.18], [0, 0.72, -0.31], mat, { rot: [-0.12, 0, 0] }),
      geomNode(P + 'armchair_' + armSeq + '_arm_l', GEO.cube, [0.16, 0.42, 0.74], [-0.45, 0.52, 0], mat),
      geomNode(P + 'armchair_' + armSeq + '_arm_r', GEO.cube, [0.16, 0.42, 0.74], [0.45, 0.52, 0], mat),
    ]));
  };
  const addCone = (f) => {
    const ox = (0.35 + rng() * 0.2) * cell * 0.5 * (rng() < 0.5 ? -1 : 1);
    const oz = (0.32 + rng() * 0.2) * cell * 0.5 * (rng() < 0.5 ? -1 : 1);
    const mat = { color: V.coneOrange, roughness: 0.62, metallic: 0.0, env_intensity: 0.35, side: 0 };
    const white = { color: V.coneWhite, roughness: 0.55, metallic: 0.0, env_intensity: 0.35, side: 0 };
    const cq = propSeq++;
    const cn = (suf) => P + 'cone_' + cq + '_' + suf;
    ents.push(node(P + `cone_${cq}`, [compTransform([f.wx + ox, 0, f.wz + oz], [0, rng() * 3, 0])], [
      geomNode(cn('base'), GEO.cube, [0.52, 0.055, 0.52], [0, 0.0275, 0], { color: '#2a2c2f', roughness: 0.8, env_intensity: 0.3, side: 0 }),
      geomNode(cn('body'), GEO.cone, [0.24, 0.66, 0], [0, 0.385, 0], mat),
      geomNode(cn('band'), GEO.cylinder, [0.155, 0.11, 0], [0, 0.36, 0], white, { cast: false }),
    ]));
  };
  const addParkingLine = (f) => {
    const mat = { color: '#c9c3a6', roughness: 0.8, metallic: 0.0, env_intensity: 0.3, side: 0 };
    ents.push(geomNode(P + `parkline_${propSeq++}`, GEO.cube, [0.1, 0.012, cell * 0.72], [f.wx - cell * 0.3, 0.012, f.wz], mat, { cast: false }));
    ents.push(geomNode(P + `parkline_${propSeq++}`, GEO.cube, [0.1, 0.012, cell * 0.72], [f.wx + cell * 0.3, 0.012, f.wz], mat, { cast: false }));
  };
  const addPuddle = (f) => {
    const mat = { color: V.puddle, roughness: 0.06, metallic: 0.3, env_intensity: 1.55, side: 0 };
    const ox = (rng() - 0.5) * cell * 0.3, oz = (rng() - 0.5) * cell * 0.3;
    ents.push(geomNode(P + `puddle_${propSeq++}`, GEO.cylinder, [1.0, 0.014, 0], [f.wx + ox, 0.012, f.wz + oz], mat,
      { scale: [0.36 + rng() * 0.2, 1, 0.26 + rng() * 0.14], rot: [0, rng() * 3, 0], cast: false, receive: true }));
  };

  if (spec.palette === 'storage') {
    for (let i = 0; i < 3; ++i) { const f = takeProp(); if (f) addCrateStack(f); }
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addBarrel(f); }
    { const f = takeProp(); if (f) addShelf(f); }
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addPuddle(f); }
  } else if (spec.palette === 'old_store') {
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addCrateStack(f); }
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addShelf(f); }
    { const f = takeProp(); if (f) addArmchair(f); }
    { const f = takeProp(); if (f) addBarrel(f); }
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addPuddle(f); }
  } else {
    for (let i = 0; i < 3; ++i) { const f = takeProp(); if (f) addCone(f); }
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addParkingLine(f); }
    { const f = takeProp(); if (f) addCrateStack(f); }
    for (let i = 0; i < 2; ++i) { const f = takeProp(); if (f) addPuddle(f); }
  }

  /* 北侧/东侧外墙管道 */
  const pipeZ = -rows * cell / 2 - 0.12;
  ents.push(geomNode(P + 'pipe_a', GEO.cylinder, [0.075, cols * cell + 1.4, 0], [0, 0.62, pipeZ], pipeMat, { rot: [0, 0, Math.PI / 2] }));
  ents.push(geomNode(P + 'pipe_b', GEO.cylinder, [0.05, cols * cell + 1.4, 0], [0, 0.36, pipeZ - 0.18], pipeMat, { rot: [0, 0, Math.PI / 2] }));
  ents.push(geomNode(P + 'pipe_c', GEO.cylinder, [0.06, rows * cell * 0.62, 0], [cols * cell / 2 + 0.12, 0.5, rows * cell * 0.1], pipeMat, { rot: [Math.PI / 2, 0, 0] }));

  /* 车库右侧延伸平台上的停放车辆 */
  if (spec.palette === 'garage') {
    const carX = bounds.maxX - 2.55, carZ = 0.2;
    const y0 = -size.floorT;
    const body = { color: V.carBody, roughness: 0.28, metallic: 0.72, env_intensity: 1.1, side: 0, clearcoat: 0.6, clearcoat_roughness: 0.08 };
    const cabin = { color: V.carCabin, roughness: 0.16, metallic: 0.35, env_intensity: 1.2, side: 0 };
    const tire = { color: '#141619', roughness: 0.88, metallic: 0.0, env_intensity: 0.2, side: 0 };
    const rim = { color: '#9aa3ac', roughness: 0.32, metallic: 0.9, env_intensity: 0.9, side: 0 };
    ents.push(node(P + 'car', [compTransform([carX, 0, carZ], [0, 0, 0])], [
      geomNode(P + 'car_body', GEO.cube, [1.66, 0.5, 3.85], [0, y0 + 0.58, 0], body),
      geomNode(P + 'car_cabin', GEO.cube, [1.42, 0.46, 1.72], [0, y0 + 1.06, 0.1], cabin),
      geomNode(P + 'car_roof', GEO.cube, [1.36, 0.07, 1.64], [0, y0 + 1.33, 0.1], body),
      geomNode(P + 'car_bumper_f', GEO.cube, [1.7, 0.16, 0.16], [0, y0 + 0.34, -1.95], { color: '#22272d', roughness: 0.5, metallic: 0.6, env_intensity: 0.6, side: 0 }),
      geomNode(P + 'car_bumper_r', GEO.cube, [1.7, 0.16, 0.16], [0, y0 + 0.34, 1.95], { color: '#22272d', roughness: 0.5, metallic: 0.6, env_intensity: 0.6, side: 0 }),
      geomNode(P + 'car_head_l', GEO.cube, [0.28, 0.1, 0.04], [-0.52, y0 + 0.66, -1.935], { color: V.carLight, roughness: 0.3, metallic: 0.2, emissive: V.carLight, emissive_intensity: 2.6, env_intensity: 0.2, side: 0 }, { cast: false }),
      geomNode(P + 'car_head_r', GEO.cube, [0.28, 0.1, 0.04], [0.52, y0 + 0.66, -1.935], { color: V.carLight, roughness: 0.3, metallic: 0.2, emissive: V.carLight, emissive_intensity: 2.6, env_intensity: 0.2, side: 0 }, { cast: false }),
      geomNode(P + 'car_tail_l', GEO.cube, [0.26, 0.09, 0.04], [-0.55, y0 + 0.66, 1.935], { color: '#ff5f4a', roughness: 0.4, metallic: 0.1, emissive: '#ff4a36', emissive_intensity: 1.5, env_intensity: 0.2, side: 0 }, { cast: false }),
      geomNode(P + 'car_tail_r', GEO.cube, [0.26, 0.09, 0.04], [0.55, y0 + 0.66, 1.935], { color: '#ff5f4a', roughness: 0.4, metallic: 0.1, emissive: '#ff4a36', emissive_intensity: 1.5, env_intensity: 0.2, side: 0 }, { cast: false }),
      geomNode(P + 'car_wheel_fl', GEO.cylinder, [0.3, 0.2, 0], [-0.82, y0 + 0.3, -1.22], tire, { rot: [0, 0, Math.PI / 2] }),
      geomNode(P + 'car_wheel_fr', GEO.cylinder, [0.3, 0.2, 0], [0.82, y0 + 0.3, -1.22], tire, { rot: [0, 0, Math.PI / 2] }),
      geomNode(P + 'car_wheel_rl', GEO.cylinder, [0.3, 0.2, 0], [-0.82, y0 + 0.3, 1.26], tire, { rot: [0, 0, Math.PI / 2] }),
      geomNode(P + 'car_wheel_rr', GEO.cylinder, [0.3, 0.2, 0], [0.82, y0 + 0.3, 1.26], tire, { rot: [0, 0, Math.PI / 2] }),
      geomNode(P + 'car_hub_fl', GEO.cylinder, [0.15, 0.21, 0], [-0.82, y0 + 0.3, -1.22], rim, { rot: [0, 0, Math.PI / 2], cast: false }),
      geomNode(P + 'car_hub_fr', GEO.cylinder, [0.15, 0.21, 0], [0.82, y0 + 0.3, -1.22], rim, { rot: [0, 0, Math.PI / 2], cast: false }),
      geomNode(P + 'car_hub_rl', GEO.cylinder, [0.15, 0.21, 0], [-0.82, y0 + 0.3, 1.26], rim, { rot: [0, 0, Math.PI / 2], cast: false }),
      geomNode(P + 'car_hub_rr', GEO.cylinder, [0.15, 0.21, 0], [0.82, y0 + 0.3, 1.26], rim, { rot: [0, 0, Math.PI / 2], cast: false }),
      geomNode(P + 'car_stripe_l', GEO.cube, [0.03, 0.12, 2.6], [-0.835, y0 + 0.62, 0.0], { color: '#d7d9dc', roughness: 0.45, metallic: 0.4, env_intensity: 0.7, side: 0 }, { cast: false }),
      geomNode(P + 'car_stripe_r', GEO.cube, [0.03, 0.12, 2.6], [0.835, y0 + 0.62, 0.0], { color: '#d7d9dc', roughness: 0.45, metallic: 0.4, env_intensity: 0.7, side: 0 }, { cast: false }),
    ]));
  }

  /* 全局光照 */
  const span = Math.max(bounds.maxX - bounds.minX, bounds.maxZ - bounds.minZ);
  ents.push(lightNode(P + 'sun_key', 0, [0, 0, 0], [-1.12, 0.95, 0], {
    color: '#fff0dc', intensity: 3.5, shadow_mode: 2, shadow_distance: span * 1.35,
    shadow_bias: 0.0005, shadow_resolution: 2048, shadow_cascades: 1, shadow_normal_bias: 0.02,
  }));
  ents.push(lightNode(P + 'sun_fill', 0, [0, 0, 0], [0.62, 2.1, 0], {
    color: '#9dbfe2', intensity: 0.9, shadow_mode: 0,
  }));

  return ents;
}

main();
