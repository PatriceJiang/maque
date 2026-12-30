/* Small deterministic math toolbox for the runtime-built Sweet Hollow Ct set.
 * Everything is generated from code + parameters: no mesh/model files are read.
 */

export const TAU = Math.PI * 2;
export const DEG = Math.PI / 180;

export function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
export function lerp(a, b, t) { return a + (b - a) * t; }
export function smoothstep(a, b, v) {
  const t = clamp((v - a) / (b - a), 0, 1);
  return t * t * (3 - 2 * t);
}
export function fract(v) { return v - Math.floor(v); }

/* Deterministic 32-bit RNG (mulberry32). */
export function makeRng(seed) {
  let a = (seed >>> 0) || 1;
  const rng = function () {
    a = (a + 0x6D2B79F5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  rng.range = (lo, hi) => lo + (hi - lo) * rng();
  rng.int = (lo, hi) => Math.floor(lo + (hi - lo + 1) * rng());
  rng.pick = (arr) => arr[Math.floor(rng() * arr.length)];
  rng.sign = () => (rng() < 0.5 ? -1 : 1);
  return rng;
}

export function hash2(x, y) {
  const s = Math.sin(x * 127.1 + y * 311.7) * 43758.5453123;
  return fract(s);
}

export function vadd(a, b) { return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]; }
export function vsub(a, b) { return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]; }
export function vmul(a, s) { return [a[0] * s, a[1] * s, a[2] * s]; }
export function vdot(a, b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
export function vcross(a, b) {
  return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
}
export function vlen(a) { return Math.sqrt(vdot(a, a)); }
export function vnorm(a) {
  const l = vlen(a);
  return l > 1e-9 ? [a[0] / l, a[1] / l, a[2] / l] : [0, 1, 0];
}
export function vlerp(a, b, t) {
  return [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t];
}

/* Rz * Ry * Rx (matches the engine's Euler convention). */
export function rotVec(x, y, z, rx, ry, rz) {
  const cx = Math.cos(rx), sx = Math.sin(rx);
  const cy = Math.cos(ry), sy = Math.sin(ry);
  const cz = Math.cos(rz), sz = Math.sin(rz);
  const y1 = y * cx - z * sx;
  const z1 = y * sx + z * cx;
  const x2 = x * cy + z1 * sy;
  const z2 = -x * sy + z1 * cy;
  return [x2 * cz - y1 * sz, x2 * sz + y1 * cz, z2];
}

/* Transform descriptor: { pos:[x,y,z], rot:[x,y,z], scale:[x,y,z] | number }. */
export function xf(pos, rot, scale) {
  return {
    pos: pos || [0, 0, 0],
    rot: rot || [0, 0, 0],
    scale: scale === undefined ? [1, 1, 1] : (typeof scale === 'number' ? [scale, scale, scale] : scale),
  };
}

export const IDENTITY = xf();

/* cheap smooth 2D value noise used by set-dressing helpers (deterministic). */
export function noise2(x, y) {
  const ix = Math.floor(x), iy = Math.floor(y);
  const fx = x - ix, fy = y - iy;
  const u = fx * fx * (3 - 2 * fx), v = fy * fy * (3 - 2 * fy);
  const a = hash2(ix, iy), b = hash2(ix + 1, iy);
  const c = hash2(ix, iy + 1), d = hash2(ix + 1, iy + 1);
  return lerp(lerp(a, b, u), lerp(c, d, u), v) * 2 - 1;
}
export function fbm2(x, y, oct = 4) {
  let sum = 0, amp = 0.5, fx = x, fy = y;
  for (let i = 0; i < oct; i++) {
    sum += noise2(fx, fy) * amp;
    fx = fx * 2.03 + 13.1; fy = fy * 2.03 - 7.7;
    amp *= 0.5;
  }
  return sum;
}
