#!/usr/bin/env node
/* 回声盲道 · 纯逻辑与合成单测（Node，无引擎依赖）。
 *   node games/echo-maze/tests/echo_model.test.mjs
 * 覆盖：配置/迷宫不变量、寻路、移动碰撞、DDA 射线、回声求解（强度/材质/地标/二阶）、
 * 评价函数、全部运行时合成器（确定性/非静音/循环接缝）。 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import url from 'node:url';
import {
  LEVELS, CANE, MATERIALS, PLAYER, WORLD, GRADE, AUDIO, AMBIENCE, ASSETS, FLOOR_TONES,
} from '../scripts/gen/config.js';
import {
  TAU, DIR_ORDER, yawForDir, forwardFromYaw, wrapAngle, isWall, isFloor, openNeighbors, findPath,
  collides, moveStep, raycastGrid, computeEchoes, zoneOfPower, rangeForPower, gradeFor, formatTime,
  cellCenterWorld, gridToWorld, worldToGrid, cellKey, taskTitle,
} from '../scripts/lib/maze-model.js';
import {
  synthTap, synthEchoKernel, synthLoop, synthEvent, pcmBytes, ECHO_KINDS, LOOP_CLIPS, EVENT_CLIPS,
  EVENT_RATE, LOOP_RATE, eventRate, eventDuration,
} from '../scripts/lib/audio-synth.js';

const ROOT = path.resolve(path.dirname(url.fileURLToPath(import.meta.url)), '..');
const CFG = { cane: CANE, materials: MATERIALS };
let checks = 0;
function ok(cond, msg) { assert.ok(cond, msg); checks++; }
function eq(a, b, msg) { assert.deepEqual(a, b, msg); checks++; }
function near(a, b, eps, msg) { assert.ok(Math.abs(a - b) <= eps, `${msg || 'near'}: ${a} vs ${b}`); checks++; }
function section(name, fn) { fn(); console.log('  ok  ' + name); }

/* ---------------- 配置 / 迷宫不变量 ---------------- */
section('config & maze invariants', () => {
  eq(LEVELS.length, 3, 'three levels');
  eq(LEVELS.map((l) => l.task), ['exit', 'key_exit', 'exit']);
  eq(LEVELS.map((l) => l.id), ['storage', 'old_store', 'garage']);
  const specById = { storage: { cols: 4, rows: 4 }, old_store: { cols: 5, rows: 4 }, garage: { cols: 6, rows: 5 } };
  const unionMats = new Set();
  for (const lv of LEVELS) {
    const spec = specById[lv.id];
    ok(lv.cols === 2 * spec.cols + 1 && lv.rows === 2 * spec.rows + 1, lv.id + ' grid size');
    eq(lv.grid.length, lv.rows);
    for (const row of lv.grid) { eq(row.length, lv.cols); ok(/^[#.]+$/.test(row)); }
    for (let x = 0; x < lv.cols; ++x) ok(isWall(lv, x, 0) && isWall(lv, x, lv.rows - 1), 'border wall');
    for (let y = 0; y < lv.rows; ++y) ok(isWall(lv, 0, y) && isWall(lv, lv.cols - 1, y), 'border wall');
    ok(isFloor(lv, lv.start[0], lv.start[1]), 'start floor');
    ok(isFloor(lv, lv.exit[0], lv.exit[1]), 'exit floor');
    ok(isWall(lv, lv.door[0], lv.door[1]), 'door is wall');
    ok(Math.abs(lv.door[0] - lv.exit[0]) + Math.abs(lv.door[1] - lv.exit[1]) === 1, 'door adjacent to exit');
    const dir = { N: [0, -1], E: [1, 0], S: [0, 1], W: [-1, 0] }[lv.exitDir];
    eq([lv.exit[0] + dir[0], lv.exit[1] + dir[1]], lv.door, 'exitDir points to door');
    ok(lv.overview.pos.every(Number.isFinite) && lv.overview.target.every(Number.isFinite), 'overview finite');
    ok(lv.overview.pos[1] > lv.overview.target[1] + 10, 'overview camera above scene');
    const toExit = findPath(lv, lv.start, lv.exit);
    ok(toExit && toExit.cells.length > 0, lv.id + ' exit reachable');
    ok(lv.taskTitle === taskTitle(lv.task), 'task title');
    if (lv.task === 'key_exit') {
      ok(Array.isArray(lv.key), 'key exists');
      ok(isFloor(lv, lv.key[0], lv.key[1]), 'key on floor');
      ok(!(lv.key[0] === lv.exit[0] && lv.key[1] === lv.exit[1]), 'key != exit');
      const toKey = findPath(lv, lv.start, lv.key);
      ok(toKey && toKey.cells.length >= 3, 'key reachable and not adjacent');
      const first = toKey.cells[0];
      const yawStep = DIR_ORDER.find((n) => {
        const d = { N: [0, -1], E: [1, 0], S: [0, 1], W: [-1, 0] }[n];
        return lv.start[0] + d[0] === first[0] && lv.start[1] + d[1] === first[1];
      });
      eq(lv.startDir, yawStep, 'startDir faces first path step to key');
    } else {
      eq(lv.startDir, DIR_ORDER.find((n) => {
        const d = { N: [0, -1], E: [1, 0], S: [0, 1], W: [-1, 0] }[n];
        return lv.start[0] + d[0] === toExit.cells[0][0] && lv.start[1] + d[1] === toExit.cells[0][1];
      }), 'startDir faces first path step to exit');
    }
    let floors = 0;
    const present = new Set();
    for (let y = 0; y < lv.rows; ++y) {
      for (let x = 0; x < lv.cols; ++x) {
        if (isFloor(lv, x, y)) { floors++; eq(lv.mats[y][x], '', 'floor has no wall mat'); continue; }
        const m = lv.mats[y][x];
        ok(Object.prototype.hasOwnProperty.call(MATERIALS, m), 'wall material known: ' + m);
        present.add(m);
        ok(lv.floorTones[y][x] === 0 || Number.isInteger(lv.floorTones[y][x]));
      }
    }
    ok(floors >= 20, 'enough floor cells');
    ok(present.has('concrete') && present.size >= 3, 'material variety in ' + lv.id);
    for (const m of present) unionMats.add(m);
  }
  for (const m of ['concrete', 'wood', 'metal', 'glass', 'fabric']) ok(unionMats.has(m), 'some level uses ' + m);
  /* 环境声预设只引用已实现的合成 clip */
  for (const [name, preset] of Object.entries(AMBIENCE)) {
    ok(preset.interval[0] < preset.interval[1], 'ambient interval ' + name);
    ok(preset.loops.length > 0 && preset.events.length > 0, 'ambient content ' + name);
    for (const lp of preset.loops) ok(LOOP_CLIPS.includes(lp.clip), 'loop clip ' + lp.clip);
    for (const ev of preset.events) { ok(EVENT_CLIPS.includes(ev.clip), 'event clip ' + ev.clip); ok(ev.weight > 0, 'weight'); }
  }
  for (const lv of LEVELS) ok(Object.prototype.hasOwnProperty.call(AMBIENCE, lv.ambient), 'level ambient preset');
  ok(AUDIO.master > 0.5 && AUDIO.master <= 1.0, 'master volume');
  /* 资源引用存在 */
  for (const [key, rel] of Object.entries(ASSETS)) ok(fs.existsSync(path.join(ROOT, rel)), 'asset exists ' + key);
  for (const lv of LEVELS) {
    ok(fs.existsSync(path.join(ROOT, 'prefabs', `level_${lv.id}.prefab.json`)), 'prefab exists ' + lv.id);
    for (const m of Object.keys(MATERIALS)) {
      if (MATERIALS[m].texture) ok(fs.existsSync(path.join(ROOT, MATERIALS[m].texture)), 'material texture ' + MATERIALS[m].texture);
    }
  }
});

/* ---------------- 坐标 / 寻路 / 移动 ---------------- */
section('coordinates, pathfinding & movement', () => {
  const lv = LEVELS[0];
  const cw = cellCenterWorld(lv, 2, 3);
  const g = worldToGrid(lv, cw.x, cw.z);
  near(g.x, 2.5, 1e-9); near(g.y, 3.5, 1e-9);
  const w2 = gridToWorld(lv, 0, 0);
  near(w2.x, -lv.cols * lv.cell / 2, 1e-9); near(w2.z, -lv.rows * lv.cell / 2, 1e-9);
  eq(yawForDir('N'), 0); near(yawForDir('E'), -Math.PI / 2, 1e-12); near(yawForDir('S'), Math.PI, 1e-12); near(yawForDir('W'), Math.PI / 2, 1e-12);
  const fN = forwardFromYaw(0), fE = forwardFromYaw(-Math.PI / 2);
  near(fN.x, 0, 1e-9); near(fN.y, -1, 1e-9);
  near(fE.x, 1, 1e-9); near(fE.y, 0, 1e-9);
  near(wrapAngle(Math.PI * 2 + 0.2), 0.2, 1e-9);
  ok(findPath(lv, lv.start, lv.exit).cells.length > 0);
  eq(findPath(lv, lv.exit, lv.exit).cells.length, 0);
  eq(findPath(lv, lv.start, [0, 0]), null);  // wall target

  /* 直线前进不穿墙：合成单格走廊，面向北墙走到贴墙停下 */
  const corridor = {
    cols: 3, rows: 5, cell: 2.2,
    grid: ['###', '#.#', '#.#', '#.#', '###'],
    mats: Array.from({ length: 5 }, () => Array(3).fill('concrete')), floorTones: Array.from({ length: 5 }, () => Array(3).fill(0)),
    door: [0, 0], key: null, task: 'exit',
  };
  let p = { x: 1.5, y: 2.5 }, yaw = 0;
  const rCells = PLAYER.radius / corridor.cell;
  for (let i = 0; i < 300; ++i) {
    const mv = moveStep(corridor, p, yaw, { forward: 1, strafe: 0, turn: 0 }, 1 / 60, { player: PLAYER });
    p = { x: mv.x, y: mv.y }; yaw = mv.yaw;
    ok(!collides(corridor, p.x, p.y, rCells), 'never inside wall');
  }
  near(p.y, 1 + rCells, 2e-3, 'stops at north wall face + radius');
  near(p.x, 1.5, 1e-9);
  /* 转身 180° 后可以往南走 */
  const mvTurn = moveStep(corridor, p, yaw, { forward: 1, strafe: 0, turn: 1 }, 1 / 60, { player: PLAYER });
  ok(mvTurn.yaw > yaw, 'turn left increases yaw');
  const mv2 = moveStep(corridor, { x: 1.5, y: 2.5 }, Math.PI, { forward: 1, strafe: 0, turn: 0 }, 0.1, { player: PLAYER });
  ok(mv2.y > 2.5, 'facing south moves +y');
  const mvR = moveStep(corridor, { x: 1.5, y: 2.5 }, 0, { forward: 0, strafe: 1, turn: 0 }, 0.02, { player: PLAYER });
  ok(mvR.x > 1.5, 'strafe right when facing north moves +x');
  const mvL = moveStep(corridor, { x: 1.5, y: 2.5 }, 0, { forward: 0, strafe: -1, turn: 0 }, 0.02, { player: PLAYER });
  ok(mvL.x < 1.5, 'strafe left when facing north moves -x');
  /* 斜向撞墙时贴墙滑动 */
  const mvSlide = moveStep(corridor, { x: 1.3, y: 2.0 }, 0, { forward: 1, strafe: 1, turn: 0 }, 0.05, { player: PLAYER });
  ok(mvSlide.x > 1.3 && mvSlide.y < 2.0, 'slides along wall when blocked diagonally');
});

/* ---------------- DDA 射线 ---------------- */
section('grid DDA raycast', () => {
  const row = '#' + '.'.repeat(19) + '#';
  const lv = {
    cols: 21, rows: 5, cell: 2.2,
    grid: ['#'.repeat(21), '#'.repeat(21), row, '#'.repeat(21), '#'.repeat(21)],
    mats: Array.from({ length: 5 }, () => Array(21).fill('concrete')), task: 'exit', door: [0, 0], key: null,
  };
  const east = raycastGrid(lv, 10.5, 2.5, 1, 0);
  eq([east.cx, east.cy], [20, 2]); near(east.t, 9.5, 1e-9); eq([east.nx, east.ny], [-1, 0]);
  const west = raycastGrid(lv, 10.5, 2.5, -1, 0);
  eq([west.cx, west.cy], [0, 2]); near(west.t, 9.5, 1e-9); eq([west.nx, west.ny], [1, 0]);
  const north = raycastGrid(lv, 10.5, 2.5, 0, -1);
  eq([north.cx, north.cy], [10, 1]); near(north.t, 0.5, 1e-9); eq([north.nx, north.ny], [0, 1]);
  const south = raycastGrid(lv, 10.5, 2.5, 0, 1);
  eq([south.cx, south.cy], [10, 3]); near(south.t, 0.5, 1e-9); eq([south.nx, south.ny], [0, -1]);
  const diag = raycastGrid(lv, 10.5, 2.5, 1, 1);
  ok(diag && (diag.cy === 1 || diag.cy === 3), 'diagonal hits corridor wall');
  near(diag.t, 0.5 * Math.SQRT2, 1e-9);
  eq(raycastGrid(lv, 10.5, 2.5, 0, 0), null);
});

/* ---------------- 回声求解 ---------------- */
section('environment echoes: strength, material, landmarks, 2nd order', () => {
  const row = '#' + '.'.repeat(19) + '#';
  const corridor = {
    cols: 21, rows: 5, cell: 2.2,
    grid: ['#'.repeat(21), '#'.repeat(21), row, '#'.repeat(21), '#'.repeat(21)],
    mats: Array.from({ length: 5 }, () => Array(21).fill('concrete')),
    floorTones: Array.from({ length: 5 }, () => Array(21).fill(0)),
    task: 'exit', door: [0, 2], key: null, id: 'test', seed: 1,
  };
  const soft = computeEchoes(corridor, 10.5, 2.5, CANE.min_power, CFG, { hasKey: true });
  const mid = computeEchoes(corridor, 10.5, 2.5, 0.5, CFG, { hasKey: true });
  const hard = computeEchoes(corridor, 10.5, 2.5, 1.0, CFG, { hasKey: true });
  ok(soft.range < mid.range && mid.range < hard.range, 'range grows with power');
  near(soft.range, rangeForPower(CANE.min_power, CFG), 1e-9);
  near(hard.range, rangeForPower(1.0, CFG), 1e-9);
  ok(hard.count > soft.count, 'hard tap hears more echoes in a long corridor');
  ok(soft.events.some((e) => e.material === 'concrete' && e.order === 1));
  ok(hard.events.some((e) => e.order === 2), 'second-order echoes present');
  ok(hard.events.every((e) => Number.isFinite(e.delay) && e.delay > 0));
  for (const e of hard.events) {
    near(e.delay, e.path / CANE.speed_of_sound, 1e-12, 'delay = path / c');
    ok(e.hx >= 0 && e.hx <= corridor.cols && e.hy >= 0 && e.hy <= corridor.rows, 'echo point inside grid');
    ok(e.voiceGain > 0 && e.voiceGain <= 4);
    if (e.order === 1) near(e.path, 2 * e.dist, 1e-9, 'first-order path = 2*distance');
    if (e.order === 2) ok(e.path >= e.dist - 1e-9, 'second-order path >= user distance');
  }
  ok(hard.events[0].delay <= hard.events[hard.events.length - 1].delay + 1e-12, 'events sorted by arrival');
  ok(hard.count <= CANE.rays + CANE.second_rays + 2, 'voice budget below 64');

  /* 同一位置同一面墙：声强随力度上升 */
  const gSoft = soft.events.find((e) => e.order === 1 && e.material === 'concrete');
  const gHard = hard.events.find((e) => e.order === 1 && e.material === 'concrete');
  ok(gHard.voiceGain > gSoft.voiceGain, 'harder tap = louder echoes');

  /* 材质：织物比混凝土轻、二阶贡献相同但更弱 */
  const fabric = { ...corridor, mats: Array.from({ length: 5 }, () => Array(21).fill('fabric')) };
  const eConc = computeEchoes(corridor, 10.5, 2.5, 1.0, CFG, { hasKey: true });
  const eFab = computeEchoes(fabric, 10.5, 2.5, 1.0, CFG, { hasKey: true });
  near(eFab.count, eConc.count, 0.1, 'same geometry = same echo count');
  const cFirst = eConc.events.filter((e) => e.order === 1).reduce((s, e) => s + e.voiceGain, 0);
  const fFirst = eFab.events.filter((e) => e.order === 1).reduce((s, e) => s + e.voiceGain, 0);
  ok(fFirst < cFirst * 0.75, 'fabric absorbs more than concrete');
  const eMetal = { ...corridor, mats: Array.from({ length: 5 }, () => Array(21).fill('metal')) };
  const eM = computeEchoes(eMetal, 10.5, 2.5, 1.0, CFG, { hasKey: true });
  const mFirst = eM.events.filter((e) => e.order === 1).reduce((s, e) => s + e.voiceGain, 0);
  ok(mFirst > cFirst, 'metal reflects stronger than concrete');

  /* 区间/评价 */
  eq(zoneOfPower(CANE.zones.light_max, CFG).key, 'light');
  eq(zoneOfPower(CANE.zones.light_max + 1e-4, CFG).key, 'mid');
  eq(zoneOfPower(CANE.zones.mid_max, CFG).key, 'mid');
  eq(zoneOfPower(CANE.zones.mid_max + 1e-4, CFG).key, 'heavy');
  eq(zoneOfPower(1.0, CFG).key, 'heavy');
  const lv0 = LEVELS[0];
  eq(gradeFor({ time: lv0.par_time, noise: lv0.par_noise }, lv0, { grade: GRADE }), 'S');
  eq(gradeFor({ time: lv0.par_time * 1.4, noise: lv0.par_noise * 1.4 }, lv0, { grade: GRADE }), 'A');
  eq(gradeFor({ time: lv0.par_time * 2.0, noise: lv0.par_noise * 1.2 }, lv0, { grade: GRADE }), 'B');
  eq(gradeFor({ time: 5, noise: lv0.par_noise * 2.0 }, lv0, { grade: GRADE }), 'B');
  eq(formatTime(0), '00:00'); eq(formatTime(65.4), '01:05'); eq(formatTime(3599), '59:59');

  /* 真实关卡的出口/钥匙地标 */
  for (const lv of LEVELS) {
    const ex = lv.exit[0] + 0.5, ey = lv.exit[1] + 0.5;
    const rDoor = computeEchoes(lv, ex, ey, 0.5, CFG, { hasKey: true });
    ok(rDoor.specials.includes('door'), lv.id + ': door echo inside exit cell');
    ok(rDoor.events.some((e) => e.kind === 'door' && e.material === 'door'));
    ok(rDoor.count <= CANE.rays + CANE.second_rays + 2);
  }
  const l0 = LEVELS[0];
  const rStart0 = computeEchoes(l0, l0.start[0] + 0.5, l0.start[1] + 0.5, 0.2, CFG, { hasKey: true });
  ok(!rStart0.specials.includes('door'), 'door not audible from far start (light tap)');
  const l1 = LEVELS[1];
  const kx = l1.key[0] + 0.5, ky = l1.key[1] + 0.5;
  const kn = openNeighbors(l1, l1.key[0], l1.key[1]);
  ok(kn.length >= 1);
  const fromNb = computeEchoes(l1, kn[0].x + 0.5, kn[0].y + 0.5, 1.0, CFG, { hasKey: false });
  ok(fromNb.specials.includes('key'), 'key jingle heard down the dead-end corridor');
  ok(fromNb.events.some((e) => e.kind === 'key' && e.material === 'key'));
  const picked = computeEchoes(l1, kn[0].x + 0.5, kn[0].y + 0.5, 1.0, CFG, { hasKey: true });
  ok(!picked.specials.includes('key'), 'no key echo after pickup');
  ok(picked.count < fromNb.count, 'pickup removes key echo');
  /* 光有地标音还不够：soft 距离不够时听不到远处钥匙 */
  const l1Far = computeEchoes(l1, l1.start[0] + 0.5, l1.start[1] + 0.5, CANE.min_power, CFG, { hasKey: false });
  near(l1Far.specials.length, 0, 1e-9, 'no landmarks from start with minimum tap');
  ok(TAU > 6.28);
});

/* ---------------- 音频合成器 ---------------- */
function stats(data) {
  let peak = 0, sum = 0, bad = 0;
  for (let i = 0; i < data.length; ++i) {
    const v = data[i];
    if (!Number.isFinite(v)) bad++;
    const a = Math.abs(v); if (a > peak) peak = a; sum += v * v;
  }
  return { peak, rms: Math.sqrt(sum / Math.max(1, data.length)), bad };
}
function same(a, b) { return a.length === b.length && a.every((v, i) => v === b[i]); }
section('runtime audio synthesis (pure JS, deterministic)', () => {
  for (const kind of ECHO_KINDS) {
    const a = synthEchoKernel(kind), b = synthEchoKernel(kind);
    eq(a.rate, 48000, 'kernel rate'); ok(a.data.length > 1000 && a.data.length < 20000, 'kernel length');
    const st = stats(a.data); ok(st.bad === 0 && st.rms > 0.01 && st.peak <= 1.001, 'kernel finite & non-silent');
    ok(same(a.data, b.data), 'kernel deterministic: ' + kind);
    ok(a.data.length > 0 && a.data[0] === 0 || Math.abs(a.data[0]) < 0.2, 'kernel fade-in');
  }
  ok(!same(synthEchoKernel('concrete').data, synthEchoKernel('metal').data), 'kernels differ by material');
  ok(!same(synthEchoKernel('door').data, synthEchoKernel('key').data), 'door vs key timbre differ');
  const tapA = synthTap(0.25), tapB = synthTap(0.25), tapC = synthTap(0.9);
  near(tapA.rate, 48000, 0.1); ok(tapA.data.length > 3000 && tapA.data.length < 8000);
  const stA = stats(tapA.data), stC = stats(tapC.data);
  ok(stA.bad === 0 && stA.rms > 0.03 && stA.peak <= 1.001, 'tap A valid');
  ok(stC.bad === 0 && stC.rms > 0.03 && stC.peak <= 1.001, 'tap C valid');
  ok(same(tapA.data, tapB.data), 'tap deterministic');
  ok(!same(tapA.data, tapC.data), 'tap changes with power');
  ok(stC.rms > stA.rms, 'harder tap is louder');
  const bytes = pcmBytes(tapA.data);
  ok(bytes instanceof Uint8Array && bytes.byteLength === tapA.data.length * 4, 'pcmBytes view');

  for (const name of LOOP_CLIPS) {
    const a = synthLoop(name), b = synthLoop(name);
    eq(a.rate, LOOP_RATE);
    ok(a.data.length >= LOOP_RATE * 2, 'loop length ' + name);
    const st = stats(a.data); ok(st.bad === 0 && st.rms > 0.02 && st.peak <= 1.001, 'loop valid ' + name);
    ok(same(a.data, b.data), 'loop deterministic ' + name);
    /* 循环接缝：首尾样本应近似连续（交叉淡化保证） */
    const n = a.data.length;
    ok(Math.abs(a.data[0] - a.data[n - 1]) < 0.2, 'loop seam continuous ' + name);
  }
  for (const name of EVENT_CLIPS) {
    const a = synthEvent(name), b = synthEvent(name);
    eq(a.rate, eventRate(name), 'event rate ' + name);
    const expectLen = Math.round(eventDuration(name) * a.rate);
    ok(Math.abs(a.data.length - expectLen) <= 3, 'event duration ' + name);
    const st = stats(a.data); ok(st.bad === 0 && st.rms > 0.008 && st.peak <= 1.001, 'event valid ' + name);
    ok(same(a.data, b.data), 'event deterministic ' + name);
    ok(Math.abs(a.data[0]) < 0.08 && Math.abs(a.data[a.data.length - 1]) < 0.08, 'event fades ' + name);
  }
  ok(!same(synthEvent('car').data, synthEvent('dog').data));
  ok(LOOP_RATE === 16000 && EVENT_RATE === 24000);
  const loops = LOOP_CLIPS.map((n) => synthLoop(n).data.length);
  ok(loops.every((n) => n > 20000), 'loops generated at 16 kHz');
});

console.log(`echo_model.test: PASS (${checks} checks)`);
