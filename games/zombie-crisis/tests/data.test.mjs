/* 数据不变量单测（scripts/data.js 是数值单一真相）。
 * 运行：node --test games/zombie-crisis/tests/*.test.mjs
 */
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  VIEW, GAME, PLAYER, DIFFICULTIES, WEAPONS, WEAPON_BY_ID, ENEMIES, ENEMY_BY_ID,
  BUFFS, BUFF_BY_ID, SUPPLIES, DROP_WEIGHTS, TIPS,
  waveCount, waveSpawnSeconds, spawnGapForWave, intermissionForWave, waveHasBoss,
  waveComposition, buildWaveQueue, enemyStats, waveClearBonus, difficultyBlurbLine,
  fmtInt, fmtTime,
} from '../scripts/data.js';
import { mulberry32 } from '../scripts/lib/mathx.js';

const byId = (list) => Object.fromEntries(list.map((x) => [x.id, x]));

test('four difficulty tiers: first-wave counts 18/32/48/82, nightmare first spawn 26s', () => {
  assert.equal(DIFFICULTIES.length, 4);
  assert.deepEqual(DIFFICULTIES.map((d) => d.id), ['easy', 'normal', 'expert', 'nightmare']);
  assert.deepEqual(DIFFICULTIES.map((d) => d.name), ['入门', '进阶', '专家', '噩梦']);
  assert.deepEqual(DIFFICULTIES.map((d) => waveCount(1, d)), [18, 32, 48, 82]);

  const nm = DIFFICULTIES.find((d) => d.id === 'nightmare');
  assert.equal(waveCount(1, nm), 82, 'nightmare first wave has 82 enemies');
  assert.equal(waveSpawnSeconds(1, nm), 26, 'nightmare first spawn round lasts ~26s');

  for (const d of DIFFICULTIES) {
    // 首轮秒数 = round(数量 * 出怪间隔)
    assert.equal(waveSpawnSeconds(1, d), Math.round(waveCount(1, d) * spawnGapForWave(1, d)), d.id);
    // 首波数量与间隔来自同一份数据
    assert.equal(waveCount(1, d), d.baseCount, d.id);
    assert.equal(spawnGapForWave(1, d), d.spawnGap, d.id);
    assert.equal(intermissionForWave(1, d), d.intermission, d.id);
  }
  // 难度越高：首波越多、出怪越快、波间越短、敌人越硬
  for (let i = 1; i < DIFFICULTIES.length; i++) {
    const a = DIFFICULTIES[i - 1], b = DIFFICULTIES[i];
    assert.ok(waveCount(1, b) > waveCount(1, a), `${b.id} has more first-wave enemies than ${a.id}`);
    assert.ok(b.spawnGap < a.spawnGap, `${b.id} spawns faster than ${a.id}`);
    assert.ok(b.intermission < a.intermission, `${b.id} intermission shorter than ${a.id}`);
    assert.ok(b.hpMul >= a.hpMul && b.dmgMul >= a.dmgMul, `${b.id} is at least as hard as ${a.id}`);
  }
});

test('every wave has more enemies; spawnGap and intermission shrink wave over wave', () => {
  for (const d of DIFFICULTIES) {
    for (let w = 1; w <= 12; w++) {
      assert.equal(waveCount(w + 1, d) - waveCount(w, d), d.countStep, `${d.id} wave step`);
      assert.ok(waveCount(w + 1, d) > waveCount(w, d), `${d.id} wave ${w + 1} > wave ${w}`);
    }
    // 出怪间隔逐波缩短：未触底（0.12s 下限）前严格递减，触底后不再变化
    assert.ok(spawnGapForWave(2, d) < spawnGapForWave(1, d), `${d.id} gap w2 < w1`);
    for (let w = 1; w <= 12; w++) {
      const a = spawnGapForWave(w, d), b = spawnGapForWave(w + 1, d);
      assert.ok(b <= a + 1e-9, `${d.id} gap non-increasing at w${w}`);
      if (a > 0.12 + 1e-9) assert.ok(b < a, `${d.id} gap strictly shrinks at w${w} (${a} -> ${b})`);
      else assert.ok(b >= 0.12 - 1e-9, `${d.id} gap respects 0.12s floor`);
    }
    // 波间倒计时逐波缩短：未触底（2.2s 下限）前严格递减
    assert.ok(intermissionForWave(2, d) < intermissionForWave(1, d), `${d.id} inter w2 < w1`);
    for (let w = 1; w <= 12; w++) {
      const a = intermissionForWave(w, d), b = intermissionForWave(w + 1, d);
      assert.ok(b <= a + 1e-9, `${d.id} inter non-increasing at w${w}`);
      if (a > 2.2 + 1e-9) assert.ok(b < a, `${d.id} inter strictly shrinks at w${w} (${a} -> ${b})`);
      else assert.ok(b >= 2.2 - 1e-9, `${d.id} inter respects 2.2s floor`);
    }
    // 下限不会塌成 0/负数
    for (let w = 1; w <= 40; w++) {
      assert.ok(spawnGapForWave(w, d) >= 0.12, `${d.id} gap floor at w${w}`);
      assert.ok(intermissionForWave(w, d) >= 2.2, `${d.id} inter floor at w${w}`);
    }
  }
  // 噩梦首波 82 个、出怪 0.32s、波间 4.0s；入门 18 / 0.80s / 7.0s
  const nm = byId(DIFFICULTIES).nightmare, ez = byId(DIFFICULTIES).easy;
  assert.equal(waveCount(1, nm), 82);
  assert.equal(spawnGapForWave(1, nm), 0.32);
  assert.equal(intermissionForWave(1, nm), 4.0);
  assert.equal(waveCount(1, ez), 18);
  assert.equal(spawnGapForWave(1, ez), 0.80);
  assert.equal(intermissionForWave(1, ez), 7.0);
  // 菜单公示信息与数据一致：噩梦“首波 82 个敌人 · 首轮 26 秒”
  const blurb = difficultyBlurbLine(nm, 0);
  assert.match(blurb, /首波 82 个敌人/);
  assert.match(blurb, /首轮 26 秒/);
  assert.match(blurb, /逐波缩短/);
  assert.match(difficultyBlurbLine(nm, 12345), /最高 12,345 分/);
});

test('wave composition: wave 1/2/3 introduce hunter, priest, brute in order and sums are exact', () => {
  for (const d of DIFFICULTIES) {
    const c1 = waveComposition(1, d);
    assert.equal(c1.total, waveCount(1, d), d.id);
    assert.equal(c1.boss, 0, `${d.id} wave 1 has no boss`);
    assert.equal(c1.normals, c1.total, `${d.id} w1 normals == total`);
    assert.equal(c1.hunters, Math.round(c1.total * 0.12), `${d.id} w1 hunter share`);
    assert.ok(c1.hunters > 0, `${d.id} w1 has hunters`);
    assert.equal(c1.priests, 0, `${d.id} w1 has no priests`);
    assert.equal(c1.brutes, 0, `${d.id} w1 has no brutes`);

    const c2 = waveComposition(2, d);
    assert.equal(c2.total, waveCount(2, d), d.id);
    assert.equal(c2.hunters, Math.round(c2.normals * 0.20), `${d.id} w2 hunter share`);
    assert.ok(c2.priests > 0, `${d.id} w2 introduces priests`);
    assert.equal(c2.brutes, 0, `${d.id} w2 has no brutes`);

    const c3 = waveComposition(3, d);
    assert.equal(c3.total, waveCount(3, d), d.id);
    assert.ok(c3.brutes > 0, `${d.id} w3 introduces brutes`);
    assert.ok(c3.priests > 0, `${d.id} w3 keeps priests`);
    assert.ok(c3.hunters > 0, `${d.id} w3 keeps hunters`);

    for (let w = 1; w <= 12; w++) {
      const c = waveComposition(w, d);
      assert.equal(c.walkers + c.hunters + c.priests + c.brutes, c.normals, `${d.id} w${w} normal split`);
      assert.equal(c.normals + c.boss, c.total, `${d.id} w${w} total split`);
      assert.equal(c.total, waveCount(w, d), `${d.id} w${w} total`);
      assert.ok(c.walkers >= 0 && c.hunters >= 0 && c.priests >= 0 && c.brutes >= 0, `${d.id} w${w} non-negative`);
      assert.equal(c.boss, waveHasBoss(w) ? 1 : 0, `${d.id} w${w} boss flag`);
    }
    // 第 1 波只有基础+猎手
    assert.equal(c1.walkers + c1.hunters, c1.total);
  }
  // 固定样例：噩梦第 3 波总数 114，boss 在第 5/10 波出现
  const nm = byId(DIFFICULTIES).nightmare;
  const c3 = waveComposition(3, nm);
  assert.equal(c3.total, 114);
  assert.equal(c3.hunters, 23);
  assert.equal(c3.priests, 11);
  assert.equal(c3.brutes, 11);
  assert.equal(c3.walkers, 69);
  assert.equal(waveComposition(5, nm).boss, 1);
  assert.equal(waveComposition(10, nm).boss, 1);
  assert.equal(waveHasBoss(5), true);
  assert.equal(waveHasBoss(10), true);
  assert.equal(waveHasBoss(4), false);
  assert.equal(waveHasBoss(6), false);
  assert.equal(GAME.bossEvery, 5);
});

test('buildWaveQueue is deterministic, matches composition, excludes boss', () => {
  const nm = byId(DIFFICULTIES).nightmare;
  const q1 = buildWaveQueue(3, nm, mulberry32(20261231));
  const q2 = buildWaveQueue(3, nm, mulberry32(20261231));
  assert.deepEqual(q1, q2, 'same seed -> same spawn queue');
  const c = waveComposition(3, nm);
  assert.equal(q1.length, c.normals, 'boss is spawned separately, not in queue');
  const counts = {};
  for (const t of q1) counts[t] = (counts[t] || 0) + 1;
  assert.equal(counts.walker || 0, c.walkers);
  assert.equal(counts.hunter || 0, c.hunters);
  assert.equal(counts.priest || 0, c.priests);
  assert.equal(counts.brute || 0, c.brutes);
  // 洗牌确实发生（固定种子下队列不应等于按类型分组的原始顺序）
  const grouped = [
    ...Array(c.walkers).fill('walker'), ...Array(c.hunters).fill('hunter'),
    ...Array(c.priests).fill('priest'), ...Array(c.brutes).fill('brute'),
  ];
  assert.notDeepEqual(q1, grouped, 'queue should be shuffled');
  // 另一颗种子给出不同顺序
  const q3 = buildWaveQueue(3, nm, mulberry32(7));
  assert.notDeepEqual(q1, q3);
  // 首领波：队列仍然只有普通敌人
  const q5 = buildWaveQueue(5, nm, mulberry32(20261231));
  assert.equal(q5.length, waveComposition(5, nm).normals);
  assert.ok(!q5.includes('king'));
});

test('weapon table: MG pierces 2, shotgun 9 pellets, rocket/grenade/mine explosives; 7 ordered slots', () => {
  const w = byId(WEAPONS);
  assert.equal(WEAPONS.length, 7);
  assert.deepEqual(WEAPONS.map((x) => x.slot), [1, 2, 3, 4, 5, 6, 7]);
  assert.deepEqual(WEAPONS.map((x) => x.id), ['pistol', 'uzi', 'shotgun', 'mg', 'rocket', 'grenade', 'mine']);
  assert.equal(new Set(WEAPONS.map((x) => x.id)).size, 7);
  for (const x of WEAPONS) {
    assert.equal(x.slot, WEAPONS.indexOf(x) + 1);
    assert.ok(x.name && x.short && x.desc, `${x.id} has display text`);
    assert.ok(x.damage > 0 && x.fireRate > 0 && x.range > 0, `${x.id} positive stats`);
    assert.ok(x.pierce >= 1 && x.pellets >= 1, `${x.id} pierce/pellets`);
  }
  const { pistol, uzi, shotgun, mg, rocket, grenade, mine } = w;
  assert.equal(pistol.unlimited, true, 'pistol has infinite ammo');
  assert.equal(pistol.pierce, 1);
  assert.equal(pistol.maxAmmo, 0);
  for (const lim of [uzi, shotgun, mg, rocket, grenade, mine]) {
    assert.equal(lim.unlimited, false, `${lim.id} is limited`);
    assert.ok(lim.maxAmmo > 0 && lim.pickupAmmo > 0 && lim.pickupAmmo <= lim.maxAmmo, `${lim.id} ammo`);
  }
  assert.equal(mg.pierce, 2, 'heavy MG pierces two enemies per shot');
  assert.equal(mg.pellets, 1);
  assert.ok(mg.fireRate > pistol.fireRate, 'MG fires faster than pistol');
  assert.equal(shotgun.pellets, 9, 'shotgun fires 9 pellets');
  assert.equal(shotgun.pierce, 1, 'each shotgun pellet hits at most one enemy');
  assert.ok(shotgun.knockback >= 100, 'shotgun has strong knockback');
  assert.ok(shotgun.knockback > pistol.knockback && shotgun.knockback > mg.knockback && shotgun.knockback > uzi.knockback,
    'shotgun has the strongest knockback of the hitscan weapons');
  assert.ok(rocket.knockback > shotgun.knockback, 'rocket has the largest knockback');
  assert.equal(rocket.breaksWalls, true, 'rocket can break thin walls');
  assert.equal(rocket.projectile, true);
  assert.ok(rocket.explosionRadius > 0 && rocket.splashDamage > 0);
  assert.equal(rocket.splashDamage, 110);
  assert.equal(rocket.explosionRadius, 272);
  assert.equal(grenade.explosionRadius, 304);
  assert.equal(grenade.throwable, true, 'grenade is throwable');
  assert.equal(mine.deployable, true, 'mine is deployable');
  assert.ok(pistol.range >= 1800 && mg.range >= 2000 && shotgun.range >= 1000, 'bullet ranges doubled');
  // 子弹碰撞使用与 3D 模型可见宽度匹配的体型半径（大于移动碰撞半径）
  for (const x of [pistol, uzi, shotgun, mg]) {
    assert.ok(x.bulletSpeed > 1500, `${x.id} has fast travelling bullets`);
    assert.ok(x.bulletLen > 0 && x.bulletW > 0, `${x.id} has visible bullet streak`);
  }
  for (const id of ['walker', 'hunter', 'priest', 'brute', 'king']) {
    const e = ENEMY_BY_ID[id];
    assert.ok(e.hitRadius > e.radius, `${id} bullet hit radius exceeds movement radius`);
  }
  assert.equal(uzi.pierce, 1);
  // 只有火箭能破墙
  for (const x of [pistol, uzi, shotgun, mg]) assert.ok(!x.breaksWalls, `${x.id} cannot break walls`);
  // 图标资源路径
  for (const x of WEAPONS) {
    assert.match(x.icon, /^assets\/items\/icon_[a-z]+\.png$/);
    assert.match(x.pickupIcon, /^assets\/items\/pickup_[a-z]+\.png$/);
  }
});

test('kill milestone drops: 4/9/15/22/30/38 -> shotgun/uzi/mg/rocket/grenade/mine', () => {
  assert.deepEqual(
    GAME.killMilestones.map((m) => ({ kills: m.kills, weapon: m.weapon })),
    [
      { kills: 4, weapon: 'shotgun' },
      { kills: 9, weapon: 'uzi' },
      { kills: 15, weapon: 'mg' },
      { kills: 22, weapon: 'rocket' },
      { kills: 30, weapon: 'grenade' },
      { kills: 38, weapon: 'mine' },
    ],
  );
  for (const m of GAME.killMilestones) {
    assert.ok(WEAPON_BY_ID[m.weapon], `milestone weapon ${m.weapon} exists`);
    assert.equal(WEAPON_BY_ID[m.weapon].unlimited, false, `milestone weapon ${m.weapon} is a pickup weapon`);
  }
  // 严格递增的击杀门槛
  for (let i = 1; i < GAME.killMilestones.length; i++) {
    assert.ok(GAME.killMilestones[i].kills > GAME.killMilestones[i - 1].kills);
  }
});

test('enemies, buffs, supplies and player constants are coherent', () => {
  assert.equal(ENEMIES.length, 5);
  assert.deepEqual(ENEMIES.map((e) => e.id), ['walker', 'hunter', 'priest', 'brute', 'king']);
  const king = ENEMY_BY_ID.king;
  assert.equal(king.boss, true);
  assert.equal(king.hp, 1400);
  assert.ok(king.hp > ENEMY_BY_ID.brute.hp * 5, 'boss is far tankier than normal enemies');
  assert.equal(ENEMY_BY_ID.priest.ranged, true);
  assert.ok(ENEMY_BY_ID.priest.fireballSpeed > 0 && ENEMY_BY_ID.priest.attackRange > 0);
  assert.equal(ENEMY_BY_ID.hunter.lunge, true);
  assert.ok(ENEMY_BY_ID.brute.knockResist > ENEMY_BY_ID.walker.knockResist, 'brute resists knockback');
  for (const e of ENEMIES) {
    assert.ok(e.hp > 0 && e.speed > 0 && e.radius > 0 && e.damage > 0 && e.score > 0, `${e.id} stats`);
    assert.ok(e.desc && e.name && e.short);
    if (e.sprite) assert.match(e.sprite, /^[a-z]+$/);
  }
  // 敌人随波次成长
  const d = byId(DIFFICULTIES).normal;
  const w1 = enemyStats('walker', 1, d), w5 = enemyStats('walker', 5, d);
  assert.ok(w5.hp > w1.hp && w5.damage > w1.damage && w5.score > w1.score, 'enemy stats grow per wave');
  assert.equal(w1.level, Math.max(1, 1 * 2 - 1));
  assert.equal(enemyStats('king', 5, d).level, 20);
  // 首领波首领血量显著高于基础值
  assert.ok(enemyStats('king', 5, byId(DIFFICULTIES).nightmare).hp > 1400);
  // 增益 / 补给
  assert.equal(BUFFS.length, 6);
  assert.deepEqual(BUFFS.map((b) => b.id), ['damage', 'rapid', 'speed', 'boost', 'lifesteal', 'shield']);
  assert.equal(BUFF_BY_ID.damage.desc.includes('+50%'), true);
  assert.equal(BUFF_BY_ID.rapid.desc.includes('+60%'), true);
  assert.equal(BUFF_BY_ID.shield.duration, 6);
  assert.equal(SUPPLIES.medkit.heal, 35);
  assert.ok(SUPPLIES.ammo && SUPPLIES.medkit);
  // 掉落权重表覆盖全部增益 + 弹药 + 医疗包，且概率和为 1
  assert.equal(DROP_WEIGHTS.length, 8);
  const dropSum = DROP_WEIGHTS.reduce((s, x) => s + x.weight, 0);
  assert.ok(Math.abs(dropSum - 1) < 1e-9, 'drop weights sum to 1');
  for (const id of ['damage', 'rapid', 'speed', 'boost', 'lifesteal', 'shield']) {
    assert.ok(DROP_WEIGHTS.some((x) => x.kind === id), `drop table includes ${id}`);
  }
  assert.ok(DROP_WEIGHTS.find((x) => x.kind === 'boost').weight >= 0.2, 'boost pack is high-frequency drop');
  assert.ok(DROP_WEIGHTS.some((x) => x.kind === 'ammo') && DROP_WEIGHTS.some((x) => x.kind === 'medkit'));

  // 玩家基础值（验收单：100 血 / 232 移速 / 空格闪避带冷却与无敌）
  assert.equal(PLAYER.hp, 100);
  assert.equal(PLAYER.speed, 345);
  assert.equal(PLAYER.radius, 16);
  assert.ok(PLAYER.dashTime > 0 && PLAYER.dashCooldown > PLAYER.dashTime, 'dash has cooldown > dash duration');
  assert.ok(PLAYER.dashInvuln >= PLAYER.dashTime, 'dash invulnerability covers dash');
  assert.ok(PLAYER.hurtInvuln > 0);
  assert.equal(VIEW.w, 1280);
  assert.equal(VIEW.h, 720);
  // 清波奖励随波次递增
  assert.ok(waveClearBonus(3, d) > waveClearBonus(2, d));
  assert.equal(waveClearBonus(1, d), 280 + 120);
  assert.ok(waveClearBonus(1, byId(DIFFICULTIES).nightmare) > waveClearBonus(1, byId(DIFFICULTIES).easy));
  // 格式化
  assert.equal(fmtInt(1234567), '1,234,567');
  assert.equal(fmtTime(65), '01:05');
  assert.equal(TIPS.length, 6);
  assert.ok(TIPS[0].includes('4 / 9 / 15 / 22'));
});
