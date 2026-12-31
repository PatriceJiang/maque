/* 世界配置一致性 / 坐标合法性单测。
 *
 * 世界可以扩展为多货场平铺（config/world.json）：
 *   width/height          单块尺寸（美术生成器使用，也是 gen/world.js 中几何的本地坐标系）
 *   tileWidth/tileHeight  平铺单元（默认 width/height）
 *   repeatX/repeatY       平铺数量（默认 1）
 *   worldWidth/worldHeight 有效世界尺寸（默认 width/height）
 *   startTile             { tx, ty } 起始货场（0-based）
 * 本测试不写死 2400x1600 或 9600x6400：所有尺寸/坐标断言均由配置推导。
 */
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { WORLD } from '../scripts/gen/world.js';

const cfgUrl = new URL('../config/world.json', import.meta.url);
const cfg = JSON.parse(fs.readFileSync(cfgUrl, 'utf8'));

const tileW = cfg.tileWidth || cfg.width;
const tileH = cfg.tileHeight || cfg.height;
const repeatX = cfg.repeatX || 1;
const repeatY = cfg.repeatY || 1;
// 有效世界尺寸：优先 worldWidth/worldHeight（config 与 world.js 必须一致）
const worldW = cfg.worldWidth || cfg.width;
const worldH = cfg.worldHeight || cfg.height;
const startTile = cfg.startTile || { tx: 0, ty: 0, x: 0, y: 0 };
const startTx = Number.isFinite(startTile.tx) ? startTile.tx : Number.isFinite(startTile.x) ? startTile.x : 0;
const startTy = Number.isFinite(startTile.ty) ? startTile.ty : Number.isFinite(startTile.y) ? startTile.y : 0;

const inRect = (x, y, r) => x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
const rectsOverlap = (a, b) => a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;

test('config/world.json and scripts/gen/world.js are in sync', () => {
  assert.deepEqual(WORLD, cfg, 'scripts/gen/world.js must match config/world.json (run tools/gen_map.py)');
});

test('effective world size and startTile are derived from config (not hard-coded)', () => {
  // 单块尺寸（美术生成器/本地几何使用）
  assert.ok(WORLD.width > 0 && WORLD.height > 0);
  assert.equal(WORLD.width, cfg.width, 'WORLD.width mirrors the single-tile width');
  assert.equal(WORLD.height, cfg.height, 'WORLD.height mirrors the single-tile height');
  assert.equal(cfg.width, tileW, 'single tile width == tileWidth');
  assert.equal(cfg.height, tileH, 'single tile height == tileHeight');
  assert.ok(cfg.worldWidth === undefined || cfg.worldWidth === tileW * repeatX, 'worldWidth == tileWidth * repeatX');
  assert.ok(cfg.worldHeight === undefined || cfg.worldHeight === tileH * repeatY, 'worldHeight == tileHeight * repeatY');
  // 有效世界尺寸 = worldWidth || width
  assert.equal(worldW, WORLD.worldWidth || WORLD.width, 'effective width = worldWidth || width');
  assert.equal(worldH, WORLD.worldHeight || WORLD.height, 'effective height = worldHeight || height');
  assert.equal(worldW, tileW * repeatX, 'effective width is tile x repeat');
  assert.equal(worldH, tileH * repeatY, 'effective height is tile x repeat');
  assert.ok(Number.isInteger(repeatX) && repeatX >= 1 && Number.isInteger(repeatY) && repeatY >= 1);
  // 布局至少覆盖单块 2400x1600 的 1x1 起步规模（允许扩展到更多块）
  assert.ok(worldW >= 2400 && worldH >= 1600, 'world at least one full park tile');
  // startTile 必须是合法货场索引
  assert.ok(Number.isInteger(startTx) && startTx >= 0 && startTx < repeatX, `startTile.tx=${startTx} in [0,${repeatX})`);
  assert.ok(Number.isInteger(startTy) && startTy >= 0 && startTy < repeatY, `startTile.ty=${startTy} in [0,${repeatY})`);
  if (cfg.startTile) {
    assert.deepEqual(WORLD.startTile, cfg.startTile, 'WORLD.startTile mirrors config');
  }
  // 起始货场映射到世界坐标后仍在世界范围内
  const p = WORLD.playerSpawn;
  const wx = startTx * tileW + p.x, wy = startTy * tileH + p.y;
  assert.ok(wx >= 0 && wx <= worldW && wy >= 0 && wy <= worldH, `player world position (${wx},${wy}) inside ${worldW}x${worldH}`);
  // 多块时，起始货场应是 4x4 网格的内部块或合法块（不能越界；扩展后保留可玩区域）
  if (repeatX > 1 || repeatY > 1) {
    assert.ok(startTx * tileW + p.x >= 0 && startTx * tileW + p.x <= worldW);
    assert.ok(startTy * tileH + p.y >= 0 && startTy * tileH + p.y <= worldH);
  }
});

test('bounds keep the single-tile play area inside the tile; tiling metadata is consistent', () => {
  assert.ok(Array.isArray(WORLD.solids) && WORLD.solids.length > 0, 'solids exist');
  assert.ok(Array.isArray(WORLD.breakables) && WORLD.breakables.length > 0, 'breakables exist');
  assert.ok(Array.isArray(WORLD.spawnPoints) && WORLD.spawnPoints.length > 0, 'spawnPoints exist');
  // world.js 的几何使用单块本地坐标：bounds 必须落在单块内并留出玩家半径余量
  const b = WORLD.bounds;
  assert.ok(b.x0 >= 0 && b.y0 >= 0, 'bounds min inside the tile');
  assert.ok(b.x1 <= tileW && b.y1 <= tileH, `bounds max (${b.x1},${b.y1}) inside ${tileW}x${tileH} tile`);
  assert.ok(b.x1 - b.x0 >= tileW * 0.8 && b.y1 - b.y0 >= tileH * 0.8, 'playable bounds cover most of the tile');
  assert.ok(b.x0 >= 24 && b.y0 >= 24, 'bounds leave margin for radius / HUD');
  // 平铺接缝参数（若提供）必须落在单块内部
  if (cfg.gates) {
    if (cfg.gates.road) {
      assert.ok(cfg.gates.road.y0 > 0 && cfg.gates.road.y1 < tileH && cfg.gates.road.y0 < cfg.gates.road.y1, 'road gate inside tile');
    }
    if (cfg.gates.alley) {
      assert.ok(cfg.gates.alley.x0 > 0 && cfg.gates.alley.x1 < tileW && cfg.gates.alley.x0 < cfg.gates.alley.x1, 'alley gate inside tile');
    }
  }
  if (cfg.fence) {
    for (const k of ['leftX', 'rightX', 'topY', 'bottomY']) {
      assert.ok(Number.isFinite(cfg.fence[k]), `fence.${k} finite`);
    }
    assert.ok(cfg.fence.leftX < cfg.fence.rightX && cfg.fence.topY < cfg.fence.bottomY, 'fence box ordered');
    assert.ok(cfg.fence.leftX >= b.x0 - 1 && cfg.fence.rightX <= b.x1 + 1, 'fence x within bounds');
    assert.ok(cfg.fence.topY >= b.y0 - 1 && cfg.fence.bottomY <= b.y1 + 1, 'fence y within bounds');
    assert.ok(cfg.fence.thick > 0, 'fence thickness positive');
  }
  if (cfg.seams) {
    for (const k of ['hW', 'hH', 'vW', 'vH']) {
      if (cfg.seams[k] !== undefined) assert.ok(cfg.seams[k] > 0 && cfg.seams[k] < Math.max(tileW, tileH), `seams.${k} sane`);
    }
  }
  // 玩家出生点必须合法（本地坐标）
  const p = WORLD.playerSpawn;
  assert.ok(p && Number.isFinite(p.x) && Number.isFinite(p.y), 'playerSpawn present');
  assert.ok(p.x >= b.x0 && p.x <= b.x1 && p.y >= b.y0 && p.y <= b.y1, 'playerSpawn inside bounds');
});

test('solids are well-formed, unique, inside the tile, and never overlap breakables', () => {
  const b = WORLD.bounds;
  const ids = new Set();
  for (const s of WORLD.solids) {
    assert.ok(s.id && typeof s.id === 'string', 'solid has id');
    assert.equal(ids.has(s.id), false, `duplicate solid id ${s.id}`);
    ids.add(s.id);
    assert.ok(s.kind, `solid ${s.id} has kind`);
    for (const k of ['x', 'y', 'w', 'h']) assert.ok(Number.isFinite(s[k]), `solid ${s.id}.${k} finite`);
    assert.ok(s.w > 0 && s.h > 0, `solid ${s.id} positive size`);
    assert.ok(s.x >= b.x0 && s.y >= b.y0, `solid ${s.id} starts inside bounds`);
    assert.ok(s.x + s.w <= b.x1 + 1e-6 && s.y + s.h <= b.y1 + 1e-6, `solid ${s.id} ends inside bounds (${s.x + s.w},${s.y + s.h})`);
  }
  // 可破坏墙：合法矩形、唯一 id、在边界/单块内、不与实体墙重叠
  const bIds = new Set();
  for (const br of WORLD.breakables) {
    assert.ok(br.id && typeof br.id === 'string', 'breakable has id');
    assert.equal(bIds.has(br.id), false, `duplicate breakable id ${br.id}`);
    bIds.add(br.id);
    for (const k of ['x', 'y', 'w', 'h']) assert.ok(Number.isFinite(br[k]), `breakable ${br.id}.${k} finite`);
    assert.ok(br.w > 0 && br.h > 0, `breakable ${br.id} positive size`);
    assert.ok(br.orient === 'h' || br.orient === 'v', `breakable ${br.id} orient`);
    assert.ok(br.x >= b.x0 && br.y >= b.y0 && br.x + br.w <= b.x1 + 1e-6 && br.y + br.h <= b.y1 + 1e-6, `breakable ${br.id} inside bounds`);
    for (const s of WORLD.solids) {
      assert.equal(rectsOverlap(br, s), false, `breakable ${br.id} overlaps solid ${s.id}`);
    }
  }
  // 至少三处可破坏薄墙（验收单：三处仓库薄墙）
  assert.ok(WORLD.breakables.length >= 3, `expected at least 3 breakable walls, got ${WORLD.breakables.length}`);
  // 可破坏墙之间也不应重叠（否则一次爆炸会同时炸两片）
  for (let i = 0; i < WORLD.breakables.length; i++) {
    for (let j = i + 1; j < WORLD.breakables.length; j++) {
      assert.equal(rectsOverlap(WORLD.breakables[i], WORLD.breakables[j]), false, `breakables ${WORLD.breakables[i].id} / ${WORLD.breakables[j].id} overlap`);
    }
  }
});

test('player spawn and all enemy spawn points are inside bounds and not inside solids or breakables', () => {
  const b = WORLD.bounds;
  const blockers = [...WORLD.solids, ...WORLD.breakables];
  const p = WORLD.playerSpawn;
  assert.equal(blockers.some((r) => inRect(p.x, p.y, r)), false, 'playerSpawn must not be inside a solid/breakable');
  // 玩家初始站位还需要离实体足够远（半径 16），避免开局被挤出
  for (const r of WORLD.solids) {
    const nx = Math.max(r.x, Math.min(p.x, r.x + r.w));
    const ny = Math.max(r.y, Math.min(p.y, r.y + r.h));
    const d = Math.hypot(p.x - nx, p.y - ny);
    assert.ok(d >= 16, `playerSpawn needs >=16px clearance from ${r.id} (got ${d.toFixed(1)})`);
  }
  assert.ok(WORLD.spawnPoints.length >= 9, `expected >= 9 spawn points (got ${WORLD.spawnPoints.length})`);
  const ids = new Set();
  for (const sp of WORLD.spawnPoints) {
    assert.ok(sp.id && typeof sp.id === 'string', 'spawn point has id');
    assert.equal(ids.has(sp.id), false, `duplicate spawn point id ${sp.id}`);
    ids.add(sp.id);
    for (const k of ['x', 'y']) assert.ok(Number.isFinite(sp[k]), `spawn ${sp.id}.${k} finite`);
    assert.ok(sp.x >= b.x0 && sp.x <= b.x1 && sp.y >= b.y0 && sp.y <= b.y1, `spawn ${sp.id} (${sp.x},${sp.y}) inside bounds`);
    assert.equal(blockers.some((r) => inRect(sp.x, sp.y, r)), false, `spawn ${sp.id} must not be inside a solid/breakable`);
    // 出生点不能贴边到直接落在单块界外
    assert.ok(sp.x >= 24 && sp.x <= tileW - 24 && sp.y >= 24 && sp.y <= tileH - 24, `spawn ${sp.id} has tile margin`);
  }
});

test('loot room and entry cache pickups are valid coordinates with no solid overlap', () => {
  const b = WORLD.bounds;
  const blockers = [...WORLD.solids, ...WORLD.breakables];
  const wh = WORLD.warehouse || {};
  const roomRect = wh.lootRoom ? { x: wh.lootRoom.x0, y: wh.lootRoom.y0, w: wh.lootRoom.x1 - wh.lootRoom.x0, h: wh.lootRoom.y1 - wh.lootRoom.y0 } : null;
  const room = WORLD.lootRoom;
  assert.ok(room && Array.isArray(room.pickups) && room.pickups.length > 0, 'lootRoom pickups exist');
  const kinds = new Set(['ammo', 'medkit', 'damage', 'rapid', 'speed', 'lifesteal', 'shield']);
  for (const pk of room.pickups) {
    assert.ok(kinds.has(pk.kind), `loot pickup kind ${pk.kind} recognised`);
    assert.ok(Number.isFinite(pk.x) && Number.isFinite(pk.y), 'loot pickup coordinates finite');
    assert.ok(pk.x >= b.x0 && pk.x <= b.x1 && pk.y >= b.y0 && pk.y <= b.y1, `loot pickup ${pk.kind}@${pk.x},${pk.y} inside bounds`);
    assert.equal(blockers.some((r) => inRect(pk.x, pk.y, r)), false, `loot pickup ${pk.kind}@${pk.x},${pk.y} must not be inside a solid/breakable`);
    if (roomRect) {
      assert.ok(inRect(pk.x, pk.y, roomRect), `loot pickup ${pk.kind}@${pk.x},${pk.y} inside loot room ${roomRect.x},${roomRect.y},${roomRect.w},${roomRect.h}`);
    } else if (Number.isFinite(room.x) && Number.isFinite(room.y)) {
      assert.ok(Math.hypot(pk.x - room.x, pk.y - room.y) < 260, `loot pickup ${pk.kind} near lootRoom anchor`);
    }
    // 补给间在仓库内部
    if (wh.interior) {
      const inside = pk.x >= wh.interior.x0 && pk.x <= wh.interior.x1 && pk.y >= wh.interior.y0 && pk.y <= wh.interior.y1;
      assert.ok(inside, `loot pickup ${pk.kind} inside warehouse interior`);
    }
  }
  // 入口缓存：合法且在入口附近
  const cache = WORLD.entryCache;
  assert.ok(cache && Array.isArray(cache.pickups) && cache.pickups.length > 0, 'entryCache pickups exist');
  for (const pk of cache.pickups) {
    assert.ok(kinds.has(pk.kind), `entry pickup kind ${pk.kind} recognised`);
    assert.ok(pk.x >= b.x0 && pk.x <= b.x1 && pk.y >= b.y0 && pk.y <= b.y1, `entry pickup ${pk.kind} inside bounds`);
    assert.equal(blockers.some((r) => inRect(pk.x, pk.y, r)), false, `entry pickup ${pk.kind}@${pk.x},${pk.y} must not be inside a solid/breakable`);
    assert.ok(Math.hypot(pk.x - cache.x, pk.y - cache.y) < 140, `entry pickup ${pk.kind} near entryCache anchor`);
  }
  // 仓库薄墙必须位于仓库底边，且至少有一堵横墙守住补给间
  const front = WORLD.breakables.find((br) => br.orient === 'h');
  assert.ok(front, 'there is at least one horizontal thin wall guarding the loot room');
  if (wh.x0 !== undefined) {
    assert.ok(front.x >= wh.x0 && front.x + front.w <= wh.x1, 'front thin wall lies along the warehouse footprint');
    assert.ok(Math.abs(front.y + front.h - wh.y1) <= 2, 'front thin wall sits on the warehouse bottom edge');
  }
});

test('tiling metadata: expanded world is covered by repeatX x repeatY tiles; multi-tile fields are coherent', () => {
  // 单块：无需进一步检查
  if (repeatX * repeatY === 1) {
    assert.equal(worldW, tileW);
    assert.equal(worldH, tileH);
    return;
  }
  // 多块：有效世界尺寸必须大于单块，且与平铺数一致
  assert.ok(repeatX > 1 || repeatY > 1);
  assert.ok(worldW > tileW || repeatX === 1, 'expanded world wider than a single tile');
  assert.ok(worldH > tileH || repeatY === 1, 'expanded world taller than a single tile');
  assert.equal(worldW, tileW * repeatX);
  assert.equal(worldH, tileH * repeatY);
  // 4x4 货场（如果 repeat 是 4x4）：总规模 = 单块 x4（不是 4 倍面积）
  if (repeatX === 4 && repeatY === 4) {
    assert.equal(worldW, tileW * 4);
    assert.equal(worldH, tileH * 4);
  }
  // 起始货场必须给在网格内部（多块时中心块更合理，但不强制）
  assert.ok(startTx >= 0 && startTx < repeatX);
  assert.ok(startTy >= 0 && startTy < repeatY);
  // 起始块的中心应在世界内部，保证出生点与仓库不贴世界边缘
  const centerX = startTx * tileW + tileW / 2;
  const centerY = startTy * tileH + tileH / 2;
  assert.ok(centerX > 0 && centerX < worldW && centerY > 0 && centerY < worldH);
  // 扩展后的世界必须仍能用单块几何平铺：接缝尺寸小于单块
  if (cfg.seams) {
    assert.ok(cfg.seams.hH < tileH && cfg.seams.vW < tileW, 'seam bands smaller than a tile');
  }
});
