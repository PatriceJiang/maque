/* NEON BREACH 纯数学/碰撞/投影工具（无引擎依赖，可在 node 下单测）。
 *
 * 世界坐标：y 向上，地面 y=0；镜头 yaw=0 看向 -Z，yaw 增大向右转。
 * 镜头基：forward = (sin(yaw)cos(pitch), sin(pitch), -cos(yaw)cos(pitch))，
 *         right   = (cos(yaw), 0, sin(yaw))，up = right × forward。
 */
export const VIEW_W = 1280;
export const VIEW_H = 720;
export const TAU = Math.PI * 2;

export const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
export const sat = (v) => (v < 0 ? 0 : v > 1 ? 1 : v);
export const lerp = (a, b, t) => a + (b - a) * t;
export const smoothstep = (a, b, x) => {
  const t = sat((x - a) / (b - a));
  return t * t * (3 - 2 * t);
};
export function wrapPi(a) {
  while (a > Math.PI) a -= TAU;
  while (a < -Math.PI) a += TAU;
  return a;
}
export function approach(cur, target, maxDelta) {
  const d = target - cur;
  return Math.abs(d) <= maxDelta ? target : cur + Math.sign(d) * maxDelta;
}
export function damp(cur, target, rate, dt) {
  return cur + (target - cur) * (1 - Math.exp(-rate * dt));
}

/* 确定性 PRNG（mulberry32）—— 不读墙钟、不碰 Math.random。 */
export function mulberry32(seed) {
  let a = (seed >>> 0) || 1;
  return function () {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

export function cameraBasis(yaw, pitch) {
  const sy = Math.sin(yaw), cy = Math.cos(yaw);
  const sp = Math.sin(pitch), cp = Math.cos(pitch);
  return {
    fx: sy * cp, fy: sp, fz: -cy * cp,
    rx: cy, ry: 0, rz: sy,
    ux: -sy * sp, uy: cp, uz: cy * sp,
  };
}

export function raySphere(ox, oy, oz, dx, dy, dz, cx, cy, cz, r, maxT) {
  const mx = ox - cx, my = oy - cy, mz = oz - cz;
  const b = mx * dx + my * dy + mz * dz;
  const c = mx * mx + my * my + mz * mz - r * r;
  if (c > 0 && b > 0) return null;              // 起点在外且背向球
  const disc = b * b - c;
  if (disc < 0) return null;
  const sq = Math.sqrt(disc);
  let t = -b - sq;
  if (t < 0) t = -b + sq;
  if (t < 0 || t > maxT) return null;
  return t;
}

/* 射线 vs 轴对齐盒（b.x,z 中心；hx/hz 半宽；y0/y1 高度范围）。返回 {t,nx,ny,nz,kind} */
export function rayBox(ox, oy, oz, dx, dy, dz, b, maxT) {
  const mins = [b.x - b.hx, b.y0, b.z - b.hz];
  const maxs = [b.x + b.hx, b.y1, b.z + b.hz];
  const o = [ox, oy, oz], d = [dx, dy, dz];
  let tmin = 0, tmax = maxT, axis = -1, sign = 0;
  for (let i = 0; i < 3; ++i) {
    if (Math.abs(d[i]) < 1e-9) {
      if (o[i] < mins[i] || o[i] > maxs[i]) return null;
      continue;
    }
    let t1 = (mins[i] - o[i]) / d[i];
    let t2 = (maxs[i] - o[i]) / d[i];
    let s = -1;
    if (t1 > t2) { const tmp = t1; t1 = t2; t2 = tmp; s = 1; }
    if (t1 > tmin) { tmin = t1; axis = i; sign = s; }
    if (t2 < tmax) tmax = t2;
    if (tmin > tmax) return null;
  }
  if (axis < 0 || tmin < 0 || tmin > maxT) return null;
  const n = [0, 0, 0]; n[axis] = sign;
  return { t: tmin, nx: n[0], ny: n[1], nz: n[2], kind: 'box' };
}

/* 射线 vs 竖直圆柱（c.x,z,r,y0,y1）。返回 {t,nx,ny,nz,kind} */
export function rayCylinder(ox, oy, oz, dx, dy, dz, c, maxT) {
  const cx = c.x || 0, cz = c.z || 0, r = c.r;
  const mx = ox - cx, mz = oz - cz;
  const a = dx * dx + dz * dz;
  let best = null;
  if (a > 1e-10) {
    const b = 2 * (mx * dx + mz * dz);
    const cc = mx * mx + mz * mz - r * r;
    let disc = b * b - 4 * a * cc;
    if (disc >= 0) {
      disc = Math.sqrt(disc);
      const roots = [(-b - disc) / (2 * a), (-b + disc) / (2 * a)];
      for (const t of roots) {
        if (t <= 0 || t > maxT) continue;
        const y = oy + t * dy;
        if (y < c.y0 || y > c.y1) continue;
        const hx = ox + t * dx, hz = oz + t * dz;
        const inv = 1 / r;
        const cand = { t, nx: (hx - cx) * inv, ny: 0, nz: (hz - cz) * inv, kind: 'cylinder' };
        if (!best || cand.t < best.t) best = cand;
        break;                                   // 先近后远：近根有效就够了
      }
    }
  }
  // 顶/底盖（竖直射线/从上方打下来时）
  if (Math.abs(dy) > 1e-9) {
    for (const yy of [c.y0, c.y1]) {
      const t = (yy - oy) / dy;
      if (t <= 0 || t > maxT) continue;
      if (best && t >= best.t) continue;
      const hx = ox + t * dx, hz = oz + t * dz;
      const ddx = hx - cx, ddz = hz - cz;
      if (ddx * ddx + ddz * ddz > r * r) continue;
      best = { t, nx: 0, ny: yy === c.y0 ? -1 : 1, nz: 0, kind: 'cylinderCap' };
    }
  }
  return best;
}

/* 射线 vs 场景（地面 + 外墙圆柱 + ARENA.colliders）。方向需已归一化。 */
export function rayWorld(arena, ox, oy, oz, dx, dy, dz, maxDist) {
  let best = null;
  const wallR = arena.shotRadius || 18;
  const wallH = arena.wallHeight || 9;
  const maxT = maxDist > 0 ? maxDist : 200;
  // 地面
  if (dy < -1e-7) {
    const t = -oy / dy;
    if (t > 0 && t <= maxT) {
      const hx = ox + t * dx, hz = oz + t * dz;
      if (hx * hx + hz * hz <= wallR * wallR) {
        best = { t, nx: 0, ny: 1, nz: 0, kind: 'floor' };
      }
    }
  }
  // 外墙（从内部射向出口）：解圆柱外壳正根
  const a = dx * dx + dz * dz;
  if (a > 1e-10) {
    const b = 2 * (ox * dx + oz * dz);
    const cc = ox * ox + oz * oz - wallR * wallR;
    const disc = b * b - 4 * a * cc;
    if (disc >= 0) {
      const sq = Math.sqrt(disc);
      for (const t of [(-b - sq) / (2 * a), (-b + sq) / (2 * a)]) {
        if (t <= 0 || t > maxT) continue;
        if (best && t >= best.t) continue;
        const y = oy + t * dy;
        if (y < 0 || y > wallH) continue;
        const hx = ox + t * dx, hz = oz + t * dz;
        best = { t, nx: -hx / wallR, ny: 0, nz: -hz / wallR, kind: 'wall' };
        break;
      }
    }
  }
  const cols = arena.colliders || [];
  for (let i = 0; i < cols.length; ++i) {
    const c = cols[i];
    const lim = best ? best.t : maxT;
    const h = c.kind === 'cylinder' ? rayCylinder(ox, oy, oz, dx, dy, dz, c, lim) : rayBox(ox, oy, oz, dx, dy, dz, c, lim);
    if (h && (!best || h.t < best.t)) best = h;
  }
  return best;
}

function collideCircleBox(x, z, r, b) {
  const nx = clamp(x, b.x - b.hx, b.x + b.hx);
  const nz = clamp(z, b.z - b.hz, b.z + b.hz);
  const dx = x - nx, dz = z - nz;
  const d2 = dx * dx + dz * dz;
  if (d2 >= r * r) return null;
  if (d2 > 1e-9) {
    const d = Math.sqrt(d2);
    const push = r - d;
    return [dx / d * push, dz / d * push];
  }
  // 圆心落在盒内：沿最小穿透轴推出
  const l = x - (b.x - b.hx), rr = (b.x + b.hx) - x;
  const bb = z - (b.z - b.hz), ff = (b.z + b.hz) - z;
  const m = Math.min(l, rr, bb, ff);
  if (m === l) return [-(l + r), 0];
  if (m === rr) return [rr + r, 0];
  if (m === bb) return [0, -(bb + r)];
  return [0, ff + r];
}

function collideCircleCyl(x, z, r, c) {
  const dx = x - c.x, dz = z - c.z;
  const d2 = dx * dx + dz * dz;
  const R = r + c.r;
  if (d2 >= R * R) return null;
  const d = Math.sqrt(d2);
  if (d < 1e-6) return [R, 0];
  const push = R - d;
  return [dx / d * push, dz / d * push];
}

/* 圆形角色与场景碰撞：推出障碍并按 actorRadius 夹回圆周内。 */
export function resolveActor(arena, x, z, radius) {
  const arenaR = (arena.actorRadius || 16.5) - radius;
  const cols = arena.colliders || [];
  for (let pass = 0; pass < 3; ++pass) {
    for (let i = 0; i < cols.length; ++i) {
      const c = cols[i];
      if ((c.y0 || 0) > 1.7) continue;            // 悬空装饰不挡人
      const p = c.kind === 'cylinder' ? collideCircleCyl(x, z, radius, c) : collideCircleBox(x, z, radius, c);
      if (p) { x += p[0]; z += p[1]; }
    }
    const d = Math.hypot(x, z);
    if (d > arenaR && d > 1e-6) { x = x / d * arenaR; z = z / d * arenaR; }
  }
  return { x, z };
}

export function inCollider(arena, x, z, pad = 0) {
  const cols = arena.colliders || [];
  for (let i = 0; i < cols.length; ++i) {
    const c = cols[i];
    if (c.kind === 'cylinder') {
      if (Math.hypot(x - c.x, z - c.z) < c.r + pad) return true;
    } else if (Math.abs(x - c.x) < c.hx + pad && Math.abs(z - c.z) < c.hz + pad) return true;
  }
  return false;
}

/* 点到线段最近距离（用于弹丸扫掠命中玩家）。 */
export function pointSegmentDist2(px, py, pz, ax, ay, az, bx, by, bz) {
  const abx = bx - ax, aby = by - ay, abz = bz - az;
  const apx = px - ax, apy = py - ay, apz = pz - az;
  const denom = abx * abx + aby * aby + abz * abz;
  let t = denom > 1e-9 ? (apx * abx + apy * aby + apz * abz) / denom : 0;
  t = clamp(t, 0, 1);
  const cx = ax + abx * t - px, cy = ay + aby * t - py, cz = az + abz * t - pz;
  return { d2: cx * cx + cy * cy + cz * cz, t };
}

/* 世界点 → 设计屏幕坐标（左上原点，y 向下）。cam.fov 为垂直 FOV（度）。 */
export function projectToScreen(wx, wy, wz, cam, outW = VIEW_W, outH = VIEW_H) {
  const b = cameraBasis(cam.yaw, cam.pitch);
  const dx = wx - cam.x, dy = wy - cam.y, dz = wz - cam.z;
  const depth = dx * b.fx + dy * b.fy + dz * b.fz;
  if (depth <= 0.08) return { x: 0, y: 0, depth, visible: false };
  const xc = dx * b.rx + dy * b.ry + dz * b.rz;
  const yc = dx * b.ux + dy * b.uy + dz * b.uz;
  const tanV = Math.tan((cam.fov || 78) * Math.PI / 360);
  const aspect = outW / outH;
  const sx = outW * 0.5 + (xc / (depth * tanV * aspect)) * outW * 0.5;
  const sy = outH * 0.5 - (yc / (depth * tanV)) * outH * 0.5;
  return { x: sx, y: sy, depth, visible: depth > 0.08 };
}

export function fmtTime(t) {
  if (!(t > 0)) return '00:00.0';
  const m = Math.floor(t / 60);
  const s = t - m * 60;
  return (m < 10 ? '0' : '') + m + ':' + (s < 10 ? '0' : '') + s.toFixed(1);
}
export function padInt(n, width) {
  let s = String(Math.max(0, Math.round(n)));
  while (s.length < width) s = '0' + s;
  return s;
}

/* FNV-1a 32-bit string hash（确定性状态指纹，用于回放/自检）。 */
export function fnv1a(str) {
  let h = 0x811c9dc5;
  for (let i = 0; i < str.length; ++i) {
    h ^= str.charCodeAt(i);
    h = Math.imul(h, 0x01000193);
  }
  return ('00000000' + (h >>> 0).toString(16)).slice(-8);
}
