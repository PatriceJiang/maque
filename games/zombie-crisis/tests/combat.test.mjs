/* 纯战斗规则与几何单测（scripts/lib/combat.js + mathx.js）。 */
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  collectRayHits, shotDirections, shotgunDamage, comboMultiplier, pickDropKind,
  nextUsableWeapon, initialWeapons, startingAmmoFor, enemyCountForWave,
} from '../scripts/lib/combat.js';
import {
  rayRectT, segmentBlocked, resolveCircleRects, resolveBounds, circleRectOverlap,
  mulberry32, hashValues, clamp,
} from '../scripts/lib/mathx.js';
import { WEAPON_BY_ID, ENEMY_BY_ID, GAME, DIFFICULTIES, waveCount } from '../scripts/data.js';

const walker = ENEMY_BY_ID.walker;
const mkEnemy = (x, y, uid, extra = {}) => ({ x, y, radius: 14, uid, dead: false, hp: 100, ...extra });
const origin = { x: 0, y: 0 };

test('collectRayHits: single shot hits exactly one enemy in a line', () => {
  const enemies = [mkEnemy(100, 0, 1), mkEnemy(200, 0, 2), mkEnemy(300, 0, 3)];
  const r = collectRayHits(0, 0, 1, 0, 900, 1, enemies, [], []);
  assert.equal(r.hits.length, 1, 'pistol pierce=1 hits only the first enemy');
  assert.equal(r.hits[0].enemy.uid, 1);
  assert.equal(r.hits[0].t, 100);
  assert.equal(r.endT, 100);
});

test('collectRayHits: heavy MG hits 2 enemies and never the 3rd', () => {
  const mg = WEAPON_BY_ID.mg;
  assert.equal(mg.pierce, 2);
  // 故意乱序传入，验证按距离排序 + 穿透上限
  const enemies = [mkEnemy(300, 0, 3), mkEnemy(100, 0, 1), mkEnemy(200, 0, 2)];
  const r = collectRayHits(0, 0, 1, 0, mg.range, mg.pierce, enemies, [], []);
  assert.equal(r.hits.length, 2, 'MG hit exactly two enemies');
  assert.deepEqual(r.hits.map((h) => h.enemy.uid), [1, 2], 'hits sorted near -> far');
  assert.deepEqual(r.hits.map((h) => h.t), [100, 200]);
  assert.equal(r.endT, 200, 'tracer ends at the second enemy');
  // 第 3 人不在命中列表里
  assert.ok(!r.hits.some((h) => h.enemy.uid === 3), 'third enemy is not hit');

  // 只有两人时两人都中；只有一人时只中一人
  const two = collectRayHits(0, 0, 1, 0, mg.range, mg.pierce, enemies.slice(0, 2), [], []);
  assert.equal(two.hits.length, 2);
  const one = collectRayHits(0, 0, 1, 0, mg.range, mg.pierce, [mkEnemy(150, 0, 9)], [], []);
  assert.equal(one.hits.length, 1);
  // 超出射程不命中
  const far = collectRayHits(0, 0, 1, 0, mg.range, mg.pierce, [mkEnemy(mg.range + 200, 0, 5)], [], []);
  assert.equal(far.hits.length, 0);
});

test('collectRayHits: solid walls block bullets; breakables block until destroyed', () => {
  const enemies = [mkEnemy(100, 0, 1), mkEnemy(200, 0, 2), mkEnemy(300, 0, 3)];
  const wall = [{ x: 50, y: -30, w: 10, h: 60 }];
  const blocked = collectRayHits(0, 0, 1, 0, 900, 2, enemies, wall, []);
  assert.equal(blocked.hits.length, 0, 'wall in front blocks every bullet');
  assert.equal(blocked.wallT, 50);
  assert.equal(blocked.endT, 50);

  // 墙在敌人身后：不阻挡前面的命中，但挡住更远的第 3 人
  const behind = [{ x: 250, y: -30, w: 10, h: 60 }];
  const r2 = collectRayHits(0, 0, 1, 0, 900, 2, enemies, behind, []);
  assert.deepEqual(r2.hits.map((h) => h.enemy.uid), [1, 2]);
  assert.equal(r2.wallT, 250);

  // 可破坏墙与实体墙一样阻挡子弹（未破坏时）
  const brk = [{ rect: { x: 50, y: -30, w: 10, h: 60 } }];
  const r3 = collectRayHits(0, 0, 1, 0, 900, 2, enemies, [], brk);
  assert.equal(r3.hits.length, 0, 'intact breakable wall blocks bullets');
  assert.equal(r3.wallT, 50);
  // 破墙后（breakables 为空 / dead 的墙不再传入）子弹恢复命中
  const r4 = collectRayHits(0, 0, 1, 0, 900, 2, enemies, [], []);
  assert.deepEqual(r4.hits.map((h) => h.enemy.uid), [1, 2]);

  // 垂直偏移超过半径 + 2 的敌人不命中
  const off = collectRayHits(0, 0, 1, 0, 900, 2, [mkEnemy(100, 17, 1), mkEnemy(100, 16, 2)], [], []);
  assert.deepEqual(off.hits.map((h) => h.enemy.uid), [2], 'perpendicular tolerance = radius + 2');

  // dead 敌人被忽略；反向（背后）敌人不命中
  const dead = collectRayHits(0, 0, 1, 0, 900, 2, [mkEnemy(100, 0, 1, { dead: true }), mkEnemy(200, 0, 2)], [], []);
  assert.deepEqual(dead.hits.map((h) => h.enemy.uid), [2]);
  const back = collectRayHits(0, 0, 1, 0, 900, 2, [mkEnemy(-100, 0, 1)], [], []);
  assert.equal(back.hits.length, 0);

  // 斜向射线：垂直方向选敌正确
  const diag = Math.SQRT1_2;
  const rDiag = collectRayHits(0, 0, diag, diag, 900, 2, [mkEnemy(100, 100, 1), mkEnemy(-100, -100, 2), mkEnemy(100, 0, 3)], [], []);
  assert.deepEqual(rDiag.hits.map((h) => h.enemy.uid), [1], 'diagonal ray hits only the enemy on the line');
});

test('shotDirections: single pellet stays in spread; shotgun fans 9 pellets across the cone', () => {
  // 单发：落在 aim ± spread 内，单位向量
  const rng = mulberry32(12345);
  for (let i = 0; i < 50; i++) {
    const aim = -1.2 + i * 0.05;
    const dirs = shotDirections(aim, 1, 0.034, rng);
    assert.equal(dirs.length, 1);
    const d = dirs[0];
    assert.ok(Math.abs(Math.hypot(d.x, d.y) - 1) < 1e-9);
    const a = Math.atan2(d.y, d.x);
    assert.ok(Math.abs(a - aim) <= 0.034 + 1e-9, 'single pellet inside ±spread');
  }
  // 无抖动时精确命中 aim
  const exact = shotDirections(0.5, 1, 0, mulberry32(1));
  assert.ok(Math.abs(exact[0].x - Math.cos(0.5)) < 1e-9);
  assert.ok(Math.abs(exact[0].y - Math.sin(0.5)) < 1e-9);

  // 霰弹：9 枚弹丸、锥形展开、左右基本对称
  const sg = WEAPON_BY_ID.shotgun;
  assert.equal(sg.pellets, 9);
  assert.equal(sg.spread, 0.34);
  const aim = 0.3;
  const zeroJitter = () => 0.5; // 抖动项 = 0
  const dirs = shotDirections(aim, sg.pellets, sg.spread, zeroJitter);
  assert.equal(dirs.length, 9);
  const angles = dirs.map((d) => Math.atan2(d.y, d.x));
  assert.ok(Math.abs(angles[0] - (aim - sg.spread)) < 1e-9, 'first pellet at cone edge');
  assert.ok(Math.abs(angles[8] - (aim + sg.spread)) < 1e-9, 'last pellet at cone edge');
  assert.ok(Math.abs(angles[4] - aim) < 1e-9, 'center pellet on aim');
  // 严格递增、无重复、单位长度
  for (let i = 0; i < dirs.length; i++) {
    assert.ok(Math.abs(Math.hypot(dirs[i].x, dirs[i].y) - 1) < 1e-9);
    if (i > 0) assert.ok(angles[i] > angles[i - 1], 'cone fan is strictly ordered');
  }
  // 带抖动：仍在扩展锥内（spread 外最多 spread*0.12），且随机种子决定一切
  const dirsA = shotDirections(aim, sg.pellets, sg.spread, mulberry32(77));
  const dirsB = shotDirections(aim, sg.pellets, sg.spread, mulberry32(77));
  assert.deepEqual(dirsA, dirsB, 'same rng -> identical pellet fan');
  const jitterMax = sg.spread * 0.12;
  for (const d of dirsA) {
    const a = Math.atan2(d.y, d.x);
    assert.ok(a >= aim - sg.spread - jitterMax - 1e-9, 'pellet within lower cone bound');
    assert.ok(a <= aim + sg.spread + jitterMax + 1e-9, 'pellet within upper cone bound');
  }
  const jAngles = dirsA.map((d) => Math.atan2(d.y, d.x));
  assert.ok(Math.min(...jAngles) < aim - sg.spread + jitterMax + 1e-9);
  assert.ok(Math.max(...jAngles) > aim + sg.spread - jitterMax - 1e-9);
  const span = Math.max(...jAngles) - Math.min(...jAngles);
  assert.ok(span > sg.spread * 1.6, 'shotgun fan covers most of the 0.8 rad cone');

  // 单发随机散布保持在 ±spread 内（多次抽样）
  const rng2 = mulberry32(999);
  for (let i = 0; i < 100; i++) {
    const d = shotDirections(1.0, 1, 0.105, rng2)[0];
    const a = Math.atan2(d.y, d.x);
    assert.ok(Math.abs(a - 1.0) <= 0.105 + 1e-9);
  }
});

test('shotgun: each pellet hits at most one enemy; aggregate damage and knockback vector', () => {
  const sg = WEAPON_BY_ID.shotgun;
  const wres = ENEMY_BY_ID.walker.knockResist;
  const bres = ENEMY_BY_ID.brute.knockResist;
  // 正前方 200px 放一个敌人，9 枚弹丸按无抖动锥形展开
  const dirs = shotDirections(0, sg.pellets, sg.spread, () => 0.5);
  let hitPellets = 0, totalDmg = 0, kx = 0, ky = 0, bruteKx = 0;
  for (const d of dirs) {
    // 每枚弹丸 pierce=1：即使有两个敌人也最多命中最近的一个
    const res = collectRayHits(0, 0, d.x, d.y, sg.range, sg.pierce, [mkEnemy(200, 0, 1), mkEnemy(260, 0, 2)], [], []);
    assert.ok(res.hits.length <= 1, 'a shotgun pellet never hits more than one enemy');
    if (!res.hits.length) continue;
    hitPellets++;
    assert.equal(res.hits[0].enemy.uid, 1, 'pellets hit the nearer enemy');
    totalDmg += Math.round(shotgunDamage(sg.damage, res.hits[0].entry, sg.range, 0.45));
    // 击退向量：pellet 方向 × knockback × (1 - knockResist)（与 game.js fireHitscan 的聚合公式一致）
    kx += d.x * sg.knockback * (1 - wres);
    ky += d.y * sg.knockback * (1 - wres);
    bruteKx += d.x * sg.knockback * (1 - bres);
  }
  // 角度 -0.1/0/0.1 三枚弹丸的垂直偏移 <= 20.1 < 14+2？不 —— 14+2=16，故只有 |a|<=0.08 命中
  assert.ok(hitPellets >= 1, 'at least the center pellet hits at 200px');
  assert.ok(totalDmg > 0 && totalDmg <= sg.damage * hitPellets, 'aggregate damage bounded by pellets x base');
  assert.ok(kx > 0, 'net knockback points along aim (+x)');
  assert.ok(Math.abs(ky) < 1e-6, 'symmetric fan cancels lateral knockback');
  assert.ok(Math.abs(kx) <= sg.knockback * (1 - wres) * sg.pellets, 'net push bounded by all pellets');
  // 重甲搬运工击退抗性更高 -> 同弹丸下击退更小
  assert.ok(bruteKx > 0 && bruteKx < kx, 'brute resists more knockback than walker');
  // 单枚弹丸击退量：walker 103.7 / brute 42.7
  assert.ok(Math.abs(sg.knockback * (1 - wres) - 103.7) < 1e-6);
  assert.ok(Math.abs(sg.knockback * (1 - bres) - 42.7) < 1e-6);
  // 距离衰减：近距 > 远距；超出射程按满衰减
  assert.ok(shotgunDamage(sg.damage, 0, sg.range) > shotgunDamage(sg.damage, 200, sg.range));
  assert.ok(shotgunDamage(sg.damage, 200, sg.range) > shotgunDamage(sg.damage, 460, sg.range));
  assert.equal(shotgunDamage(sg.damage, 0, 0), sg.damage);
  assert.ok(Math.abs(shotgunDamage(100, 470, 470, 0.45) - 55) < 1e-9);
  assert.ok(shotgunDamage(100, 9999, 470, 0.45) >= 55 - 1e-9, 'clamped at max distance');
});

test('comboMultiplier grows with chain and caps at comboMax', () => {
  assert.equal(comboMultiplier(0), 1);
  assert.ok(Math.abs(comboMultiplier(1) - 1.12) < 1e-9);
  assert.ok(Math.abs(comboMultiplier(10) - 2.2) < 1e-9);
  assert.ok(Math.abs(comboMultiplier(24) - 3.88) < 1e-9);
  assert.equal(comboMultiplier(25), GAME.comboMax);
  assert.equal(comboMultiplier(26), GAME.comboMax);
  assert.equal(comboMultiplier(999), GAME.comboMax, 'multiplier is capped');
  assert.equal(GAME.comboMax, 4.0);
  // 负数/非法连杀不降低倍率
  assert.equal(comboMultiplier(-5), 1);
  // 单调不减
  let prev = 0;
  for (let c = 0; c < 100; c++) {
    const m = comboMultiplier(c);
    assert.ok(m >= prev && m <= GAME.comboMax);
    prev = m;
  }
});

test('nextUsableWeapon skips empty / unowned weapons and stops at pistol', () => {
  assert.deepEqual(initialWeapons().map((w) => w.id), ['pistol', 'uzi', 'shotgun', 'mg', 'rocket', 'grenade', 'mine']);
  const ws = initialWeapons();
  assert.equal(ws[0].unlimited, true);
  assert.equal(ws[0].owned, true);
  ws[1].owned = true; ws[1].ammo = 0;            // uzi 空
  ws[2].owned = true; ws[2].ammo = 5;            // shotgun 有弹
  ws[3].owned = true; ws[3].ammo = 0;            // mg 空
  ws[4].owned = true; ws[4].ammo = 0;            // rocket 空
  // 从手枪正向：跳过空的 uzi -> shotgun
  assert.equal(nextUsableWeapon(ws, 0, 1), 2);
  // 从 shotgun 正向：跳过 mg/rocket（空）与 uzi（空）-> 回绕到 pistol
  assert.equal(nextUsableWeapon(ws, 2, 1), 0);
  // 从手枪反向：rocket 空、mg 空 -> shotgun
  assert.equal(nextUsableWeapon(ws, 0, -1), 2);
  // 从 shotgun 反向：uzi 空 -> pistol
  assert.equal(nextUsableWeapon(ws, 2, -1), 0);
  // 全部未拥有时留在当前
  const empty = initialWeapons();
  assert.equal(nextUsableWeapon(empty, 0, 1), 0);
  assert.equal(nextUsableWeapon(empty, 0, -1), 0);
  // 空数组不崩溃
  assert.equal(nextUsableWeapon([], 3, 1), 3);
  // 仅有手枪 + 满弹 shotgun 之间互跳
  const ws2 = initialWeapons();
  ws2[2].owned = true; ws2[2].ammo = 1;
  assert.equal(nextUsableWeapon(ws2, 0, 1), 2);
  assert.equal(nextUsableWeapon(ws2, 2, 1), 0);
  assert.equal(nextUsableWeapon(ws2, 2, -1), 0);
});

test('startingAmmoFor gives the documented first-pickup ammo', () => {
  assert.equal(startingAmmoFor(WEAPON_BY_ID.uzi), 120);    // min(210, 60*2)
  assert.equal(startingAmmoFor(WEAPON_BY_ID.shotgun), 24); // min(36, 12*2)
  assert.equal(startingAmmoFor(WEAPON_BY_ID.mg), 160);     // min(260, 80*2)
  assert.equal(startingAmmoFor(WEAPON_BY_ID.rocket), 6);   // min(10, 3*2)
  // 不超过上限
  for (const id of ['uzi', 'shotgun', 'mg', 'rocket']) {
    const def = WEAPON_BY_ID[id];
    assert.ok(startingAmmoFor(def) <= def.maxAmmo);
    assert.ok(startingAmmoFor(def) > 0);
  }
});

test('pickDropKind: ammo pity, low-HP medkit boost, weighted fallback', () => {
  assert.equal(pickDropKind(() => 0.99, { needAmmo: true }), 'ammo');
  assert.equal(pickDropKind(() => 0.0, { needAmmo: true }), 'ammo');
  assert.equal(pickDropKind(() => 0.0, { lowHp: true }), 'medkit');
  // 低血加成占 0.24/1.24 ≈ 0.1935 的抽样区间
  assert.equal(pickDropKind(() => 0.19, { lowHp: true }), 'medkit');
  assert.equal(pickDropKind(() => 0.20, { lowHp: true }), 'ammo');
  const rng = mulberry32(4242);
  const counts = {};
  const lows = {};
  for (let i = 0; i < 4000; i++) {
    const k = pickDropKind(rng, {});
    counts[k] = (counts[k] || 0) + 1;
    const kl = pickDropKind(rng, { lowHp: true });
    lows[kl] = (lows[kl] || 0) + 1;
  }
  for (const kind of ['ammo', 'medkit', 'damage', 'rapid', 'speed', 'lifesteal', 'shield']) {
    assert.ok(counts[kind] > 0, `drop kind ${kind} appears`);
    assert.ok(lows[kind] > 0, `low-HP drop kind ${kind} appears`);
  }
  assert.equal(Object.values(counts).reduce((a, b) => a + b, 0), 4000);
  // ammo 权重最高
  assert.ok(counts.ammo > counts.medkit && counts.medkit > counts.shield);
  // 低血时医疗包概率提升（约 0.18 -> 0.34）
  assert.ok(lows.medkit > counts.medkit * 1.4, 'low HP increases medkit drops');
});

test('enemyCountForWave mirrors data.waveCount', () => {
  for (const d of DIFFICULTIES) {
    for (let w = 1; w <= 6; w++) assert.equal(enemyCountForWave(w, d), waveCount(w, d));
  }
});

/* ---------------------------- mathx ---------------------------- */

test('rayRectT: entry parameter, misses and origin-inside', () => {
  const rect = { x: 10, y: -1, w: 5, h: 2 };
  assert.equal(rayRectT(0, 0, 1, 0, rect), 10);
  assert.equal(rayRectT(0, 0, 1, 0, { x: 10, y: 2, w: 5, h: 2 }), Infinity, 'parallel miss');
  assert.equal(rayRectT(0, 100, 1, 0, rect), Infinity);
  assert.equal(rayRectT(12, 0, 1, 0, rect), 0, 'origin inside -> t=0');
  assert.equal(rayRectT(0, 0, -1, 0, rect), Infinity, 'pointing away');
  assert.equal(rayRectT(100, 0, 1, 0, rect), Infinity, 'box behind the ray');
  assert.equal(rayRectT(100, 0, -1, 0, rect), 85, 'ray from the right heading left hits the box at t=85');
  // 对角射线：45° 进入 x=5 的矩形（t = 5*sqrt(2)）
  const diag = Math.SQRT1_2;
  const rdiag = rayRectT(0, 0, diag, diag, { x: 5, y: 0, w: 5, h: 10 });
  assert.ok(Math.abs(rdiag - 5 * Math.SQRT2) < 1e-9);
  // 垂直方向射线
  assert.equal(rayRectT(0, 0, 0, 1, { x: -2, y: 20, w: 4, h: 4 }), 20);
  assert.equal(rayRectT(5, 0, 0, 1, { x: -2, y: 20, w: 4, h: 4 }), Infinity);
  // 从矩形内部沿轴出发
  assert.equal(rayRectT(12, 0, 0, 1, rect), 0);
});

test('segmentBlocked: walls between endpoints block, walls past the end do not', () => {
  const wall = { x: 10, y: -5, w: 2, h: 10 };
  assert.equal(segmentBlocked(0, 0, 20, 0, [wall]), true);
  assert.equal(segmentBlocked(0, 0, 10, 0, [wall]), false, 'endpoint just touching wall start is not blocked');
  assert.equal(segmentBlocked(0, 0, 5, 0, [wall]), false, 'wall beyond segment end');
  assert.equal(segmentBlocked(0, 0, 20, 0, []), false);
  assert.equal(segmentBlocked(20, 0, 0, 0, [wall]), true, 'reversed direction also blocked');
  assert.equal(segmentBlocked(0, 6, 20, 6, [wall]), false, 'segment passes above wall');
  assert.equal(segmentBlocked(0, 0, 0, 0, [wall]), false, 'zero-length segment');
  const wall2 = { x: 10, y: 8, w: 2, h: 10 };
  assert.equal(segmentBlocked(0, 0, 20, 20, [wall2]), true, 'diagonal across wall');
  assert.equal(segmentBlocked(0, 0, 20, 20, [wall]), false, 'diagonal misses wall above');
  const wall3 = { x: 100, y: 100, w: 50, h: 50 };
  assert.equal(segmentBlocked(0, 0, 80, 80, [wall3]), false);
  assert.equal(segmentBlocked(0, 0, 130, 130, [wall3]), true);
});

test('resolveCircleRects pushes circles out of solids and handles center-inside', () => {
  const rect = { x: 0, y: 0, w: 100, h: 100 };
  // 圆心在矩形内：沿最小穿透方向（左侧）推出
  assert.deepEqual(resolveCircleRects(5, 50, 10, [rect]), { x: -10, y: 50 });
  // 圆心靠近上方：向上推出
  assert.deepEqual(resolveCircleRects(50, 4, 10, [rect]), { x: 50, y: -10 });
  // 圆心在矩形外但重叠：沿法线推出
  const p1 = resolveCircleRects(-5, 50, 10, [rect]);
  assert.ok(Math.abs(p1.x - -10) < 1e-9 && Math.abs(p1.y - 50) < 1e-9);
  assert.equal(circleRectOverlap(p1.x, p1.y, 9.99, rect), false);
  // 角点推出后恰好相切
  const p2 = resolveCircleRects(-6, -6, 10, [rect]);
  assert.ok(Math.abs(Math.hypot(p2.x, p2.y) - 10) < 1e-6, 'pushed to exact corner distance');
  assert.equal(circleRectOverlap(p2.x, p2.y, 9.99, rect), false);
  // 不重叠时原样返回
  assert.deepEqual(resolveCircleRects(-30, 50, 10, [rect]), { x: -30, y: 50 });
  assert.deepEqual(resolveCircleRects(500, 500, 10, [rect]), { x: 500, y: 500 });
  // 多个矩形（墙+地板）：最终不与任何一个重叠
  const rects = [{ x: 0, y: 100, w: 200, h: 20 }, { x: 100, y: 0, w: 20, h: 100 }];
  const p3 = resolveCircleRects(112, 109, 8, rects);
  assert.equal(circleRectOverlap(p3.x, p3.y, 7.99, rects[0]), false);
  assert.equal(circleRectOverlap(p3.x, p3.y, 7.99, rects[1]), false);
  // 不修改输入 rect
  assert.deepEqual(rect, { x: 0, y: 0, w: 100, h: 100 });
  // 空列表原样返回
  assert.deepEqual(resolveCircleRects(1, 2, 3, []), { x: 1, y: 2 });
});

test('resolveBounds clamps to player-safe bounds; clamp helper', () => {
  const b = { x0: 64, y0: 64, x1: 2336, y1: 1536 };
  assert.deepEqual(resolveBounds(10, 10, 16, b), { x: 80, y: 80 });
  assert.deepEqual(resolveBounds(5000, 5000, 16, b), { x: 2320, y: 1520 });
  assert.deepEqual(resolveBounds(500, 600, 16, b), { x: 500, y: 600 });
  assert.equal(clamp(5, 0, 3), 3);
  assert.equal(clamp(-5, 0, 3), 0);
  assert.equal(clamp(2, 0, 3), 2);
});

test('hashValues is deterministic and sensitive to state changes', () => {
  const a = [1, 2.5, -3, 100, 0];
  const h1 = hashValues(a);
  const h2 = hashValues(a.slice());
  assert.match(h1, /^[0-9a-f]{8}$/);
  assert.equal(h1, h2, 'same state -> same hash');
  assert.notEqual(h1, hashValues([1, 2.5, -3, 100, 1]), 'state change -> different hash');
  assert.notEqual(h1, hashValues([1, 2.5, -3, 101, 0]));
  // NaN / Infinity 被当作 0，不产生 NaN 哈希
  const h3 = hashValues([NaN, Infinity, 1]);
  assert.match(h3, /^[0-9a-f]{8}$/);
  assert.equal(h3, hashValues([0, 0, 1]));
  // mulberry32 稳定序列
  const r1 = mulberry32(20261231), r2 = mulberry32(20261231);
  const s1 = [r1(), r1(), r1(), r1()], s2 = [r2(), r2(), r2(), r2()];
  assert.deepEqual(s1, s2);
  assert.ok(s1.every((v) => v >= 0 && v < 1));
  assert.notDeepEqual(s1, (() => { const r = mulberry32(7); return [r(), r(), r(), r()]; })());
});
