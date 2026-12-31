/* 流场寻路单测（scripts/lib/flow.js）：直行、绕墙、完全阻断、破墙后重算更短。
 * 约定：起点/终点取网格格心（cell=40 时格心 = (cx*40+20, cy*40+20)），避免格内偏移干扰方向断言。
 */
import test from 'node:test';
import assert from 'node:assert/strict';
import { FlowField } from '../scripts/lib/flow.js';
import { WORLD } from '../scripts/gen/world.js';

const W = 1280, H = 720, CELL = 40;

/** 沿流场梯度从 (x,y) 走到 target；返回 {reached, steps, trace}。 */
function walk(flow, x, y, tx, ty, step = 8, maxSteps = 600) {
  const trace = [{ x, y }];
  let reached = Math.hypot(x - tx, y - ty) < 20;
  for (let i = 0; i < maxSteps && !reached; i++) {
    const d = flow.directionAt(x, y);
    if (!d) break;
    const l = Math.hypot(d.x, d.y);
    if (l < 1e-6) break;
    x += (d.x / l) * step;
    y += (d.y / l) * step;
    trace.push({ x, y });
    if (Math.hypot(x - tx, y - ty) < 20) reached = true;
  }
  return { reached, steps: trace.length - 1, trace };
}

const inRect = (x, y, r) => x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;

test('open field: flow points straight at the target and reaches it', () => {
  const f = new FlowField(W, H, CELL, 8);
  f.setObstacles([]);
  f.compute(1020, 380);
  assert.equal(f.ready, true);
  // 起点格心 (100,380)，目标格心 (1020,380)：同一行，方向应正好 +x
  const d = f.directionAt(100, 380);
  assert.ok(d, 'direction exists');
  assert.ok(Math.abs(Math.hypot(d.x, d.y) - 1) < 1e-9, 'unit vector');
  assert.ok(d.x > 0.999, `points +x toward target (got ${d.x.toFixed(3)})`);
  assert.ok(Math.abs(d.y) < 1e-6, 'no vertical drift in open field');
  // 目标当前格内：直接指向目标点
  const near = f.directionAt(1030, 380);
  assert.ok(near && near.x < -0.9 && Math.abs(near.y) < 1e-6, 'within target cell points at exact target');
  // 已经站在目标点上：返回 null（无需移动），不崩溃
  assert.equal(f.directionAt(1020, 380), null);
  // 从 (100,380) 走到 (1020,380)
  const w = walk(f, 100, 380, 1020, 380);
  assert.equal(w.reached, true, 'walker reaches target in open field');
  assert.ok(w.steps < 140, `open-field path is short (steps=${w.steps})`);
  // 距离场：起点格 23 格，目标前一格 1 格
  assert.equal(f.dist[f.index(2, 9)], 23);
  assert.equal(f.dist[f.index(24, 9)], 1);
  assert.equal(f.dist[f.index(25, 9)], 0);
  // 未 compute 之前 directionAt 返回 null，不崩溃
  const fresh = new FlowField(W, H, CELL, 8);
  assert.equal(fresh.directionAt(100, 100), null);
});

test('around a wall: flow finds a detour route around a long wall with a gap', () => {
  const f = new FlowField(W, H, CELL, 8);
  // 竖墙从顶部一直挡到 y=500，只在底部留出通道（row 13+ 可通行）
  const wall = { x: 560, y: 0, w: 40, h: 500 };
  f.setObstacles([wall]);
  f.compute(1020, 380);
  const startIdx = f.index(2, 9);
  assert.ok(isFinite(f.dist[startIdx]), 'start cell is reachable via detour');
  // 绕路距离明显长于直线（直线 23 格）
  assert.ok(f.dist[startIdx] > 26, `detour distance (${f.dist[startIdx].toFixed(2)}) longer than direct 23`);
  // 起点在墙左侧、目标在右侧：初始方向应向右下，绕向 y=500 的墙脚
  const d0 = f.directionAt(100, 380);
  assert.ok(d0, 'direction exists');
  assert.ok(d0.x > 0 && d0.y > 0, `initial direction heads down-right around the wall (got ${d0.x.toFixed(2)},${d0.y.toFixed(2)})`);
  // 贴着墙的格子（当前格被挡）也能给出方向（!isFinite 回退分支）
  const dWall = f.directionAt(580, 360);
  assert.ok(dWall, 'blocked/adjacent cell still yields a direction');
  assert.ok(Math.abs(Math.hypot(dWall.x, dWall.y) - 1) < 1e-9);
  // 沿流场行走：到达目标，且不穿过墙体本身
  const w = walk(f, 100, 380, 1020, 380);
  assert.equal(w.reached, true, `walker reaches target around the wall (steps=${w.steps})`);
  for (const p of w.trace) {
    assert.equal(inRect(p.x, p.y, wall), false, `path must not pass through the wall (at ${p.x.toFixed(1)},${p.y.toFixed(1)})`);
  }
  assert.ok(w.steps > 100, `detour is visibly longer than a straight path (steps=${w.steps})`);
  assert.ok(Math.max(...w.trace.map((p) => p.y)) > 500, 'detour actually goes below the wall bottom (y>500 region)');
  // 目标在墙左侧时走直线
  const f2 = new FlowField(W, H, CELL, 8);
  f2.setObstacles([wall]);
  f2.compute(220, 380);
  const dl = f2.directionAt(100, 380);
  assert.ok(dl && dl.x > 0.999 && Math.abs(dl.y) < 1e-6, 'target on the same side -> straight +x');
});

test('fully blocked wall: directionAt returns a fallback direction and never throws', () => {
  const f = new FlowField(W, H, CELL, 8);
  // 横墙横贯整张图：目标在上方、起点在下方，没有任何通路
  const wall = { x: 0, y: 300, w: W, h: 40 };
  f.setObstacles([wall]);
  f.compute(1020, 100);
  assert.equal(f.dist[f.index(2, 15)], Infinity, 'start region is disconnected from target');
  let dir;
  assert.doesNotThrow(() => { dir = f.directionAt(100, 620); });
  assert.ok(dir, 'fully blocked flow must still return a fallback direction toward the target');
  assert.ok(Math.abs(Math.hypot(dir.x, dir.y) - 1) < 1e-9, 'fallback direction is a unit vector');
  assert.ok(dir.x > 0 && dir.y < 0, 'fallback points toward the target (right/up)');
  // 起点贴着墙下沿也不崩溃
  let near;
  assert.doesNotThrow(() => { near = f.directionAt(100, 345); });
  assert.ok(near, 'cell adjacent to the blocking wall still returns a direction');
  assert.ok(near.x > 0 && near.y < 0);
  // 目标被四面墙完全围死（封闭房间）时也返回朝向目标的方向、不崩溃
  const g = new FlowField(W, H, CELL, 8);
  g.setObstacles([
    { x: 400, y: 200, w: 500, h: 40 }, { x: 400, y: 480, w: 500, h: 40 },
    { x: 400, y: 240, w: 40, h: 240 }, { x: 860, y: 240, w: 40, h: 240 },
  ]);
  g.compute(650, 380);
  let enclosed;
  assert.doesNotThrow(() => { enclosed = g.directionAt(100, 620); });
  assert.ok(enclosed, 'enclosed target still returns a fallback direction');
  assert.ok(enclosed.x > 0 && enclosed.y < 0, 'fallback points toward the enclosed target');
});

test('blocked-cell fallback keeps an enemy on its own side of a thin wall (fence/wall hug regression)', () => {
  // 回归：敌人贴着 26px 薄墙（栅栏/仓库薄墙），所在格因保守阻挡 + margin 被标为 blocked。
  // 墙对侧邻居的流场距离更小，旧 fallback 会把敌人往墙里带（实测 wave2 在 seam 擦墙卡住）。
  // 修复后 fallback 需要跳过会被遮挡的出口，返回同侧（远离墙）的方向。
  for (const cell of [48, 64]) {
    const f = new FlowField(1280, 720, cell, 8);
    const wall = { x: 600, y: 0, w: 26, h: 520 }; // 竖墙，目标在右侧、墙脚下方可绕行
    f.setObstacles([wall]);
    f.compute(1000, 300);
    // 敌人半径 16，贴着墙左面（x=583），y=300 处于墙的纵向范围内
    const ex = 600 - 16 - 1, ey = 300;
    const c = f.cellOf(ex, ey);
    const idx = f.index(c.cx, c.cy);
    assert.equal(f.blocked[idx], 1, `cell=${cell}: enemy cell must be marked blocked by the conservative raster`);
    assert.equal(f.dist[idx], Infinity, `cell=${cell}: enemy cell is unreachable in the flow field`);
    const d = f.directionAt(ex, ey);
    assert.ok(d, `cell=${cell}: blocked-cell fallback returns a direction`);
    assert.ok(Math.abs(Math.hypot(d.x, d.y) - 1) < 1e-6, `cell=${cell}: unit vector`);
    assert.ok(d.x < 0, `cell=${cell}: fallback must point away from the wall (same side), got (${d.x.toFixed(3)}, ${d.y.toFixed(3)})`);
    // 镜像场景（目标在左侧）：把墙平移到让“贴墙右面的敌人”所在格被 margin 覆盖的位置。
    // cell=64 时格心 608、cell=48 时取墙 x=574（margin 566..608、格心 600）均可覆盖。
    const wallX = cell === 64 ? 578 : 566;
    const g = new FlowField(1280, 720, cell, 8);
    g.setObstacles([{ x: wallX, y: 0, w: 26, h: 520 }]);
    g.compute(100, 300);
    const gx = wallX + 26 + 16 + 1;
    const gc = g.cellOf(gx, 300);
    assert.equal(g.blocked[g.index(gc.cx, gc.cy)], 1, `cell=${cell}: right-side enemy cell is blocked`);
    const gd = g.directionAt(gx, 300);
    assert.ok(gd, `cell=${cell}: right-side fallback returns a direction`);
    assert.ok(gd.x > 0, `cell=${cell}: right-side enemy must move away from the wall (+x), got (${gd.x.toFixed(3)}, ${gd.y.toFixed(3)})`);
  }
});

test('breaking a wall + setObstacles + recompute gives a shorter path', () => {
  const f = new FlowField(W, H, CELL, 8);
  // 竖墙从顶部挡到 y=500：必须绕到底部；炸掉后可以直穿（等价于打破仓库薄墙形成新通路）
  const wall = { x: 560, y: 0, w: 40, h: 500 };
  f.setObstacles([wall]);
  const v1 = f.version;
  f.compute(1020, 380);
  const dBefore = f.dist[f.index(2, 9)];
  const dirBefore = f.directionAt(100, 380);
  assert.ok(isFinite(dBefore) && dBefore > 26, `before: detour (${dBefore.toFixed(2)})`);
  assert.ok(dirBefore.x > 0 && dirBefore.y > 0, 'before breaking, path detours downward');

  // 墙被炸开 -> 重新设置障碍并重算
  const v2 = f.setObstacles([]);
  assert.equal(v2, v1 + 1, 'setObstacles bumps version');
  assert.equal(f.ready, false, 'setObstacles invalidates the previous field');
  f.compute(1020, 380);
  assert.equal(f.ready, true);
  const dAfter = f.dist[f.index(2, 9)];
  assert.ok(dAfter < dBefore, `path after breaking wall is shorter (${dAfter} < ${dBefore.toFixed(2)})`);
  assert.equal(dAfter, 23, 'after breaking, distance equals the straight line');
  const dirAfter = f.directionAt(100, 380);
  assert.ok(dirAfter && dirAfter.x > 0.999 && Math.abs(dirAfter.y) < 1e-6, 'after breaking, flow goes straight through the gap');
  // 破墙后的寻路确实到了目标
  const w = walk(f, 100, 380, 1020, 380);
  assert.equal(w.reached, true);

  // 与从头无障碍的流场比较：破墙后与开放场地同距
  const open = new FlowField(W, H, CELL, 8);
  open.setObstacles([]);
  open.compute(1020, 380);
  assert.equal(open.dist[open.index(2, 9)], dAfter, 'broken-wall field equals open field');

  // 真实仓库布局：补给间在薄墙完好时完全封死；炸穿一堵后可达；全部炸穿后更短
  const g = new FlowField(2400, 1600, 40, 8);
  const solids = WORLD.solids.map((s) => ({ x: s.x, y: s.y, w: s.w, h: s.h }));
  const brk = WORLD.breakables.map((b) => ({ id: b.id, orient: b.orient, x: b.x, y: b.y, w: b.w, h: b.h }));
  const front = brk.find((b) => b.orient === 'h');
  const verts = brk.filter((b) => b.orient === 'v');
  assert.ok(front && verts.length >= 2, 'warehouse layout has front + partition thin walls');
  const lr = WORLD.warehouse.lootRoom;
  const tx = (lr.x0 + lr.x1) / 2, ty = (lr.y0 + lr.y1) / 2; // 补给间中心
  const start = WORLD.playerSpawn;
  const sx = Math.floor(start.x / 40), sy = Math.floor(start.y / 40);
  // 完好：补给间不可达（只能靠火箭破墙进入）
  g.setObstacles([...solids, ...brk]);
  g.compute(tx, ty);
  assert.equal(g.dist[g.index(sx, sy)], Infinity, 'loot room is sealed while all thin walls stand');
  // 炸穿正面薄墙：可达
  g.setObstacles([...solids, ...brk.filter((b) => b !== front)]);
  g.compute(tx, ty);
  const dFront = g.dist[g.index(sx, sy)];
  assert.ok(isFinite(dFront), 'breaking the front thin wall opens the loot room');
  // 再炸穿内部隔墙：通路更短
  g.setObstacles(solids);
  g.compute(tx, ty);
  const dAll = g.dist[g.index(sx, sy)];
  assert.ok(dAll < dFront, `breaking partition walls shortens the route (${dAll.toFixed(2)} < ${dFront.toFixed(2)})`);
});

test('obstacle rasterization is conservative: any cell touching the expanded obstacle is blocked', () => {
  const f = new FlowField(W, H, CELL, 8);
  // 墙 x 560..600（40 宽）+ margin 8 -> 552..608；cell=40（列 13=520..560, 14=560..600, 15=600..640）
  // 保守标记：与扩展矩形相交的列 13/14/15 全部阻挡（薄墙不会被整段漏掉，避免流场引导穿墙）
  f.setObstacles([{ x: 560, y: 0, w: 40, h: 500 }]);
  assert.equal(f.blocked[f.index(13, 5)], 1, 'cell touching the expanded wall from the left is blocked');
  assert.equal(f.blocked[f.index(14, 5)], 1, 'cell at wall column is blocked');
  assert.equal(f.blocked[f.index(15, 5)], 1, 'cell touching the expanded wall from the right is blocked');
  // 再外侧的列不受影响（列 12 中心 500 的格子 480..520 与 552..608 不相交；列 16=640..680 同样）
  assert.equal(f.blocked[f.index(12, 5)], 0);
  assert.equal(f.blocked[f.index(16, 5)], 0);
  // y=500 以下通道未被挡（行 13=520..560 与扩展矩形 y<=508 不相交）
  assert.equal(f.blocked[f.index(14, 13)], 0, 'gap below the wall stays open');
  // 越界矩形不会让 setObstacles 崩溃
  assert.doesNotThrow(() => f.setObstacles([{ x: -500, y: -500, w: 2000, h: 2000 }]));
  assert.equal(f.blocked[f.index(0, 0)], 1);
  // 空障碍全清
  f.setObstacles([]);
  assert.equal(f.blocked.reduce((a, b) => a + b, 0), 0);
});
