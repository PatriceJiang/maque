/* 纯战斗规则函数（可在 Node 单测）：射线选敌/贯穿、射击散布、掉落选择。 */
import { DROP_WEIGHTS, GAME } from '../data.js';
import { rayRectT, clamp } from './mathx.js';

/**
 * 沿射线选出最多 pierce 个敌人（按距离升序）；墙体/可破坏墙会挡住子弹。
 * @returns {{hits: Array<{enemy:object,t:number}>, endT:number, wallT:number}}
 */
export function collectRayHits(ox, oy, dx, dy, range, pierce, enemies, solids, breakables) {
  let wallT = range;
  const walls = solids || [];
  for (let i = 0; i < walls.length; i++) {
    const t = rayRectT(ox, oy, dx, dy, walls[i]);
    if (t < wallT) wallT = t;
  }
  if (breakables) {
    for (let i = 0; i < breakables.length; i++) {
      const t = rayRectT(ox, oy, dx, dy, breakables[i].rect || breakables[i]);
      if (t < wallT) wallT = t;
    }
  }
  const cand = [];
  for (let i = 0; i < enemies.length; i++) {
    const e = enemies[i];
    if (!e || e.dead) continue;
    const ex = e.x - ox, ey = e.y - oy;
    const t = ex * dx + ey * dy;
    const r = e.radius || 14;
    if (t < -r || t > range + r) continue;
    const perp = Math.abs(ex * dy - ey * dx);
    if (perp > r + 2) continue;
    const entry = Math.max(0, t - Math.sqrt(Math.max(0, r * r - perp * perp)));
    if (entry > wallT + 0.5) continue;
    cand.push({ enemy: e, t: Math.max(0, t), entry });
  }
  cand.sort((a, b) => (a.t - b.t) || ((a.enemy.uid || 0) - (b.enemy.uid || 0)));
  const maxHits = Math.max(1, pierce | 0);
  const hits = cand.slice(0, maxHits);
  let endT = wallT;
  if (hits.length) endT = Math.max(0, Math.min(wallT, hits[hits.length - 1].t));
  return { hits, endT, wallT };
}

/** 单发/霰弹方向：单弹丸随机散布；多弹丸在锥形内分层均匀展开并带轻微抖动。 */
export function shotDirections(aimAngle, pellets, spread, rng) {
  const out = [];
  if (pellets <= 1) {
    const a = aimAngle + (rng() * 2 - 1) * spread;
    out.push({ x: Math.cos(a), y: Math.sin(a) });
    return out;
  }
  for (let i = 0; i < pellets; i++) {
    const base = (i / (pellets - 1) - 0.5) * 2 * spread;
    const jitter = (rng() * 2 - 1) * spread * 0.12;
    const a = aimAngle + base + jitter;
    out.push({ x: Math.cos(a), y: Math.sin(a) });
  }
  return out;
}

export function shotgunDamage(base, dist, range, falloff) {
  const f = falloff === undefined ? 0.45 : falloff;
  if (range <= 0) return base;
  return base * (1 - f * clamp(dist / range, 0, 1));
}

export function comboMultiplier(chain) {
  return Math.min(GAME.comboMax, 1 + Math.max(0, chain) * GAME.comboStep);
}

/** 掉落类型选择：ammo 保底/低血优先医疗包，其余按权重。 */
export function pickDropKind(rng, opts) {
  const needAmmo = !!opts.needAmmo;
  const lowHp = !!opts.lowHp;
  if (needAmmo) return 'ammo';
  let medBoost = lowHp ? 0.24 : 0;
  let total = medBoost;
  for (let i = 0; i < DROP_WEIGHTS.length; i++) total += DROP_WEIGHTS[i].weight;
  let r = rng() * total;
  if (medBoost > 0) {
    if (r < medBoost) return 'medkit';
    r -= medBoost;
  }
  for (let i = 0; i < DROP_WEIGHTS.length; i++) {
    r -= DROP_WEIGHTS[i].weight;
    if (r <= 0) return DROP_WEIGHTS[i].kind;
  }
  return 'ammo';
}

/** 下一把可用的已拥有武器（有弹药或无限）；dir=+1/-1。 */
export function nextUsableWeapon(weapons, current, dir) {
  const n = weapons.length;
  if (n <= 0) return current;
  for (let step = 1; step <= n; step++) {
    const i = ((current + dir * step) % n + n) % n;
    const w = weapons[i];
    if (w.owned && (w.unlimited || w.ammo > 0)) return i;
  }
  return current;
}

/** 一把武器槽的运行时记录。 */
export function initialWeapons() {
  return [
    { id: 'pistol', owned: true, ammo: 0, unlimited: true },
    { id: 'uzi', owned: false, ammo: 0, unlimited: false },
    { id: 'shotgun', owned: false, ammo: 0, unlimited: false },
    { id: 'mg', owned: false, ammo: 0, unlimited: false },
    { id: 'rocket', owned: false, ammo: 0, unlimited: false },
    { id: 'grenade', owned: false, ammo: 0, unlimited: false },
    { id: 'mine', owned: false, ammo: 0, unlimited: false },
  ];
}

/** 初始获得的武器弹药量（第一次拾取）。 */
export function startingAmmoFor(def) {
  return Math.min(def.maxAmmo, def.pickupAmmo * 2);
}

/** 简单确定性波次出怪队列（与 data.js 重复导出以便单测使用）。 */
export function enemyCountForWave(wave, diff) {
  return diff.baseCount + (wave - 1) * diff.countStep;
}
