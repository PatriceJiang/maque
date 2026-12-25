/* 桌面几何与纯规则辅助（不依赖引擎状态，供 game.js / ai.js 共用）。 */
import { TABLE, DERIVED, POCKETS, RULES } from '../gen/config.js';

export const L = TABLE.length;
export const W = TABLE.width;
export const HALF_L = L * 0.5;
export const HALF_W = W * 0.5;
export const R = TABLE.ball_radius;
export const REST_Y = DERIVED.rest_y;
export const MAX_BALL_X = DERIVED.max_ball_x;
export const MAX_BALL_Z = DERIVED.max_ball_z;

export function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
export function len2(x, z) { return Math.sqrt(x * x + z * z); }
export function dist2(ax, az, bx, bz) { return Math.sqrt((ax - bx) * (ax - bx) + (az - bz) * (az - bz)); }

/** 点是否在某个袋口捕获区；返回袋口对象或 null。
 * 捕获区与库边缺口匹配：球心进入缺口（并越过库线内侧 margin）即落袋。 */
export function pocketAt(x, z) {
  for (let i = 0; i < POCKETS.length; ++i) {
    const p = POCKETS[i];
    const dz = HALF_W - p.sz * z;
    if (p.kind === 'corner') {
      const dx = HALF_L - p.sx * x;
      if (dx < DERIVED.corner_near && dz < DERIVED.capture_depth) return p;
    } else if (Math.abs(x) < DERIVED.side_half && dz < DERIVED.capture_depth) {
      return p;
    }
  }
  return null;
}

export function nearestPocket(x, z) {
  let best = POCKETS[0], bd = 1e9;
  for (let i = 0; i < POCKETS.length; ++i) {
    const p = POCKETS[i];
    const dx = x - p.x, dz = z - p.z;
    const d = dx * dx + dz * dz;
    if (d < bd) { bd = d; best = p; }
  }
  return best;
}

export function pocketAimPoint(p) {
  // 瞄准袋口中心略偏内侧一点，让球心路径穿过捕获区；corner 直接用角点，side 用中点。
  return { x: p.x, z: p.z };
}

export function groupOf(n) {
  if (RULES.solids.indexOf(n) >= 0) return 'solid';
  if (RULES.stripes.indexOf(n) >= 0) return 'stripe';
  return null;
}
export function otherGroup(g) { return g === 'solid' ? 'stripe' : (g === 'stripe' ? 'solid' : null); }
export function groupNums(g) { return g === 'solid' ? RULES.solids : (g === 'stripe' ? RULES.stripes : []); }
export function groupNameCn(g) { return g === 'solid' ? '实心球' : (g === 'stripe' ? '条纹球' : '待定'); }

/** 点到线段距离的平方（用于线路遮挡检测）。 */
export function pointSegDist2(px, pz, ax, az, bx, bz) {
  const abx = bx - ax, abz = bz - az;
  const l2 = abx * abx + abz * abz;
  if (l2 <= 1e-12) return (px - ax) * (px - ax) + (pz - az) * (pz - az);
  let t = ((px - ax) * abx + (pz - az) * abz) / l2;
  t = clamp(t, 0, 1);
  const qx = ax + abx * t, qz = az + abz * t;
  return (px - qx) * (px - qx) + (pz - qz) * (pz - qz);
}

/** 找出可能挡住 target 的球。返回详情供日志/调试；无遮挡返回 null。
 * 遮挡体是除 targetNum 以外的所有活动球（含白球：判断目标球→袋口线路时要考虑）。 */
export function firstBlockerOnSegment(ax, az, bx, bz, balls, ignoreSet, minDist) {
  let best = null, bestT = 1e9;
  const abx = bx - ax, abz = bz - az;
  const l2 = abx * abx + abz * abz;
  if (l2 <= 1e-12) return null;
  for (let i = 0; i < balls.length; ++i) {
    const b = balls[i];
    if (!b.active || ignoreSet.indexOf(b.num) >= 0) continue;
    const t = clamp(((b.x - ax) * abx + (b.z - az) * abz) / l2, 0, 1);
    const qx = ax + abx * t, qz = az + abz * t;
    const d = dist2(b.x, b.z, qx, qz);
    if (d < minDist && t < bestT) { bestT = t; best = b; }
  }
  return best;
}

/** 瞄准线预测：从白球中心沿 dir 发射，找最近的碰撞（目标球 or 库边）。
 * balls: [{num,x,z,active}]；返回 {kind, t, target, ghost, objDir, railNormal, end}。 */
export function predictAim(cueX, cueZ, dir, balls, maxLen) {
  const dx = dir.x, dz = dir.z;
  let hitT = 1e9, hitBall = null;
  const twoR = R * 2;
  for (let i = 0; i < balls.length; ++i) {
    const b = balls[i];
    if (!b.active || b.num === 0) continue;
    const rx = b.x - cueX, rz = b.z - cueZ;
    const t = rx * dx + rz * dz;
    if (t <= 0) continue;
    const d2 = rx * rx + rz * rz - t * t;
    const r2 = twoR * twoR;
    if (d2 >= r2) continue;
    const tHit = t - Math.sqrt(r2 - d2);
    if (tHit < 0.001) continue;  // 已经接触/重叠：忽略，避免幽灵球卡在球内
    if (tHit < hitT) { hitT = tHit; hitBall = b; }
  }
  // 库边：白球球心可达边界
  let railT = 1e9, nx = 0, nz = 0;
  if (dx > 1e-9) { const t = (MAX_BALL_X - cueX) / dx; if (t < railT) { railT = t; nx = -1; nz = 0; } }
  else if (dx < -1e-9) { const t = (-MAX_BALL_X - cueX) / dx; if (t < railT) { railT = t; nx = 1; nz = 0; } }
  if (dz > 1e-9) { const t = (MAX_BALL_Z - cueZ) / dz; if (t < railT) { railT = t; nx = 0; nz = -1; } }
  else if (dz < -1e-9) { const t = (-MAX_BALL_Z - cueZ) / dz; if (t < railT) { railT = t; nx = 0; nz = 1; } }
  const lim = maxLen || 3.6;
  if (hitBall && hitT <= railT && hitT <= lim) {
    const gx = cueX + dx * hitT, gz = cueZ + dz * hitT;
    const ox = hitBall.x - gx, oz = hitBall.z - gz;
    const ol = len2(ox, oz) || 1;
    return {
      kind: 'ball', t: hitT, target: hitBall.num,
      ghost: { x: gx, z: gz },
      objDir: { x: ox / ol, z: oz / ol },
      end: { x: gx, z: gz },
      railNormal: null,
    };
  }
  const tRail = clamp(Math.min(railT, lim), 0, lim);
  return {
    kind: railT <= lim ? 'rail' : 'none', t: tRail, target: -1,
    ghost: null, objDir: null,
    end: { x: cueX + dx * tRail, z: cueZ + dz * tRail },
    railNormal: railT <= lim ? { x: nx, z: nz } : null,
  };
}

/** 台面空位搜索：在 (px,pz) 周围按同心环找不与现有活动球重叠、不在袋口区的点。 */
export function findFreeSpot(px, pz, balls, ignoreNum, randR) {
  const rr = randR || R;
  const clear = (x, z) => {
    if (Math.abs(x) > MAX_BALL_X - 0.002 || Math.abs(z) > MAX_BALL_Z - 0.002) return false;
    if (pocketAt(x, z)) return false;
    for (let i = 0; i < balls.length; ++i) {
      const b = balls[i];
      if (!b.active || b.num === ignoreNum) continue;
      if (dist2(x, z, b.x, b.z) < rr * 2 + 0.004) return false;
    }
    return true;
  };
  if (clear(px, pz)) return { x: px, z: pz };
  for (let ring = 1; ring <= 40; ++ring) {
    const rad = ring * (rr * 2 + 0.012);
    const steps = 8 + ring * 4;
    for (let k = 0; k < steps; ++k) {
      const a = (k / steps) * Math.PI * 2;
      const x = px + Math.cos(a) * rad, z = pz + Math.sin(a) * rad;
      if (clear(x, z)) return { x, z };
    }
  }
  return { x: clamp(px, -MAX_BALL_X, MAX_BALL_X), z: clamp(pz, -MAX_BALL_Z, MAX_BALL_Z) };
}
