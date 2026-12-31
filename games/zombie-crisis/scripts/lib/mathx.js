/* 纯数学/几何/确定性随机（不访问引擎全局，可在 Node 中单测）。 */

export const TAU = Math.PI * 2;
export const HALF_PI = Math.PI * 0.5;

export function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

export function lerp(a, b, t) {
  return a + (b - a) * t;
}

export function len(x, y) {
  return Math.sqrt(x * x + y * y);
}

export function norm(x, y) {
  const l = Math.sqrt(x * x + y * y);
  if (l < 1e-9) return { x: 0, y: 0, l: 0 };
  return { x: x / l, y: y / l, l };
}

export function mulberry32(seed) {
  let a = seed >>> 0;
  return function rng() {
    a = (a + 0x6D2B79F5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

/** 屏幕坐标 y 向下：0=E, 1=SE, 2=S, 3=SW, 4=W, 5=NW, 6=N, 7=NE。 */
export function dirIndex(dx, dy) {
  if (Math.abs(dx) + Math.abs(dy) < 1e-6) return 2;
  const a = Math.atan2(dy, dx);
  let i = Math.round(a / (Math.PI / 4));
  i = ((i % 8) + 8) % 8;
  return i;
}

/** 屏幕方向角（弧度，y 向下）→ 引擎 node_set_angle 角度（度）。实测引擎正角度为屏幕逆时针。 */
export function screenAngleDeg(dx, dy) {
  return -Math.atan2(dy, dx) * 180 / Math.PI;
}

export function pointInRect(px, py, x, y, w, h) {
  return px >= x && px <= x + w && py >= y && py <= y + h;
}

/** 圆与轴对齐矩形是否相交。 */
export function circleRectOverlap(cx, cy, r, rect) {
  const nx = clamp(cx, rect.x, rect.x + rect.w);
  const ny = clamp(cy, rect.y, rect.y + rect.h);
  const dx = cx - nx, dy = cy - ny;
  return dx * dx + dy * dy <= r * r;
}

/** 点到矩形的最近距离。 */
export function distPointRect(px, py, rect) {
  const nx = clamp(px, rect.x, rect.x + rect.w);
  const ny = clamp(py, rect.y, rect.y + rect.h);
  return Math.hypot(px - nx, py - ny);
}

/** 把圆从一组矩形中推出（迭代 2 次）。返回新坐标；不修改 rect。 */
export function resolveCircleRects(x, y, r, rects) {
  let px = x, py = y;
  for (let pass = 0; pass < 2; pass++) {
    for (let i = 0; i < rects.length; i++) {
      const rc = rects[i];
      const nx = clamp(px, rc.x, rc.x + rc.w);
      const ny = clamp(py, rc.y, rc.y + rc.h);
      let dx = px - nx, dy = py - ny;
      const d2 = dx * dx + dy * dy;
      if (d2 >= r * r) continue;
      if (d2 > 1e-8) {
        const d = Math.sqrt(d2);
        const push = r - d;
        px += (dx / d) * push;
        py += (dy / d) * push;
      } else {
        // 圆心在矩形内：沿最小穿透方向推出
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
  return { x: px, y: py };
}

export function resolveBounds(x, y, r, bounds) {
  return {
    x: clamp(x, bounds.x0 + r, bounds.x1 - r),
    y: clamp(y, bounds.y0 + r, bounds.y1 - r),
  };
}

/** 射线 vs 轴对齐矩形：返回进入参数 t（>=0）；不相交返回 Infinity。方向须为单位向量。 */
export function rayRectT(ox, oy, dx, dy, rect) {
  let tmin = -Infinity, tmax = Infinity;
  const x0 = rect.x, x1 = rect.x + rect.w, y0 = rect.y, y1 = rect.y + rect.h;
  if (Math.abs(dx) < 1e-9) {
    if (ox < x0 || ox > x1) return Infinity;
  } else {
    let t1 = (x0 - ox) / dx, t2 = (x1 - ox) / dx;
    if (t1 > t2) { const t = t1; t1 = t2; t2 = t; }
    if (t1 > tmin) tmin = t1;
    if (t2 < tmax) tmax = t2;
    if (tmin > tmax) return Infinity;
  }
  if (Math.abs(dy) < 1e-9) {
    if (oy < y0 || oy > y1) return Infinity;
  } else {
    let t1 = (y0 - oy) / dy, t2 = (y1 - oy) / dy;
    if (t1 > t2) { const t = t1; t1 = t2; t2 = t; }
    if (t1 > tmin) tmin = t1;
    if (t2 < tmax) tmax = t2;
    if (tmin > tmax) return Infinity;
  }
  if (tmax < 0) return Infinity;
  return tmin >= 0 ? tmin : 0;
}

export function segmentBlocked(x0, y0, x1, y1, rects) {
  const dx = x1 - x0, dy = y1 - y0;
  const l = Math.hypot(dx, dy);
  if (l < 1e-6) return false;
  const ux = dx / l, uy = dy / l;
  for (let i = 0; i < rects.length; i++) {
    const t = rayRectT(x0, y0, ux, uy, rects[i]);
    if (t < l) return true;
  }
  return false;
}

/** 对数组按给定步长做确定性 FNV-1a 哈希（状态/回放用）。 */
export function hashValues(values) {
  let h = 0x811c9dc5;
  for (let i = 0; i < values.length; i++) {
    let v = values[i];
    if (typeof v !== 'number') v = 0;
    if (!isFinite(v)) v = 0;
    const q = Math.round(v * 16) | 0;
    h ^= q & 0xffff;
    h = Math.imul(h, 0x01000193) >>> 0;
    h ^= (q >>> 16) & 0xffff;
    h = Math.imul(h, 0x01000193) >>> 0;
  }
  return ('00000000' + h.toString(16)).slice(-8);
}

export function approach(cur, target, rate, dt) {
  return cur + (target - cur) * (1 - Math.exp(-rate * dt));
}

/** 确定性洗牌（原地）。 */
export function shuffle(arr, rng) {
  for (let i = arr.length - 1; i > 0; i--) {
    const j = Math.floor(rng() * (i + 1));
    const t = arr[i]; arr[i] = arr[j]; arr[j] = t;
  }
  return arr;
}
