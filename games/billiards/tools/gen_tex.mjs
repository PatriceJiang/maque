#!/usr/bin/env node
/* 程序化贴图生成（无第三方依赖，确定性）。
 * 所有颜色按 sRGB 0..1 计算，PNG 为 RGBA8；同一输入逐字节一致。 */
import zlib from 'node:zlib';
import fs from 'node:fs';
import path from 'node:path';

/* ---------------- PNG ---------------- */
const CRC_TABLE = (() => {
  const t = new Int32Array(256);
  for (let n = 0; n < 256; ++n) {
    let c = n;
    for (let k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c;
  }
  return t;
})();
function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; ++i) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}
function chunk(type, data) {
  const len = Buffer.alloc(4); len.writeUInt32BE(data.length, 0);
  const t = Buffer.from(type, 'ascii');
  const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(Buffer.concat([t, data])), 0);
  return Buffer.concat([len, t, data, crc]);
}
export function writePNG(file, w, h, rgba) {
  const stride = w * 4;
  const raw = Buffer.alloc((stride + 1) * h);
  for (let y = 0; y < h; ++y) {
    raw[y * (stride + 1)] = 0;
    if (rgba.copy) rgba.copy(raw, y * (stride + 1) + 1, y * stride, y * stride + stride);
    else Buffer.from(rgba.buffer, y * stride, stride).copy(raw, y * (stride + 1) + 1);
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4);
  ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
  const png = Buffer.concat([
    Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]),
    chunk('IHDR', ihdr),
    chunk('IDAT', zlib.deflateSync(raw, { level: 9 })),
    chunk('IEND', Buffer.alloc(0)),
  ]);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, png);
  return png.length;
}

/* ---------------- 基础工具 ---------------- */
const clamp01 = (v) => (v < 0 ? 0 : v > 1 ? 1 : v);
const lerp = (a, b, t) => a + (b - a) * t;
const smooth = (t) => { t = clamp01(t); return t * t * (3 - 2 * t); };
const r3 = (v) => Math.round(v * 1000) / 1000;

export function hexRGB(hex) {
  const v = parseInt(hex.replace('#', ''), 16);
  return [((v >> 16) & 255) / 255, ((v >> 8) & 255) / 255, (v & 255) / 255];
}
export function hexA(hex, a = 1) { return [...hexRGB(hex), a]; }
function setPx(buf, w, x, y, rgb, a = 1) {
  const o = (y * w + x) * 4;
  buf[o] = Math.round(clamp01(rgb[0]) * 255);
  buf[o + 1] = Math.round(clamp01(rgb[1]) * 255);
  buf[o + 2] = Math.round(clamp01(rgb[2]) * 255);
  buf[o + 3] = Math.round(clamp01(a) * 255);
}
function blendPx(buf, w, x, y, rgb, a) {
  const o = (y * w + x) * 4;
  const sa = clamp01(a);
  const da = buf[o + 3] / 255;
  const oa = sa + da * (1 - sa);
  if (oa <= 1e-6) return;
  for (let k = 0; k < 3; ++k) {
    const src = rgb[k], dst = buf[o + k] / 255;
    buf[o + k] = Math.round(clamp01((src * sa + dst * da * (1 - sa)) / oa) * 255);
  }
  buf[o + 3] = Math.round(clamp01(oa) * 255);
}

function hash2(x, y, seed) {
  let h = Math.imul(x | 0, 374761393) ^ Math.imul(y | 0, 668265263) ^ Math.imul(seed | 0, 1442695041);
  h = Math.imul(h ^ (h >>> 13), 1274126177);
  return ((h ^ (h >>> 16)) >>> 0) / 4294967296;
}
function vnoiseP(x, y, px, py, seed) {
  const xi = Math.floor(x), yi = Math.floor(y);
  const xf = x - xi, yf = y - yi;
  const u = xf * xf * (3 - 2 * xf), v = yf * yf * (3 - 2 * yf);
  const w = (a, b) => hash2(((a % px) + px) % px, ((b % py) + py) % py, seed);
  const a = w(xi, yi), b = w(xi + 1, yi), c = w(xi, yi + 1), d = w(xi + 1, yi + 1);
  return lerp(lerp(a, b, u), lerp(c, d, u), v);
}
function fbmP(u, v, fx, fy, seed, oct = 4) {
  let s = 0, amp = 0.5, f = 1, norm = 0;
  for (let i = 0; i < oct; ++i) {
    s += amp * vnoiseP(u * fx * f, v * fy * f, fx * f, fy * f, seed + i * 31);
    norm += amp; f *= 2; amp *= 0.5;
  }
  return s / norm;
}

/* ---------------- 5×7 像素字体（只用于贴图里的招牌/数字） ---------------- */
const FONT = {
  A: ['01110', '10001', '10001', '11111', '10001', '10001', '10001'],
  B: ['11110', '10001', '10001', '11110', '10001', '10001', '11110'],
  C: ['01111', '10000', '10000', '10000', '10000', '10000', '01111'],
  D: ['11110', '10001', '10001', '10001', '10001', '10001', '11110'],
  E: ['11111', '10000', '10000', '11110', '10000', '10000', '11111'],
  F: ['11111', '10000', '10000', '11110', '10000', '10000', '10000'],
  G: ['01111', '10000', '10000', '10000', '10011', '10001', '01111'],
  H: ['10001', '10001', '10001', '11111', '10001', '10001', '10001'],
  I: ['11111', '00100', '00100', '00100', '00100', '00100', '11111'],
  J: ['00111', '00010', '00010', '00010', '00010', '10010', '01100'],
  K: ['10001', '10010', '10100', '11000', '10100', '10010', '10001'],
  L: ['10000', '10000', '10000', '10000', '10000', '10000', '11111'],
  M: ['10001', '11011', '10101', '10101', '10001', '10001', '10001'],
  N: ['10001', '11001', '10101', '10011', '10001', '10001', '10001'],
  O: ['01110', '10001', '10001', '10001', '10001', '10001', '01110'],
  P: ['11110', '10001', '10001', '11110', '10000', '10000', '10000'],
  Q: ['01110', '10001', '10001', '10001', '10101', '10010', '01101'],
  R: ['11110', '10001', '10001', '11110', '10100', '10010', '10001'],
  S: ['01111', '10000', '10000', '01110', '00001', '00001', '11110'],
  T: ['11111', '00100', '00100', '00100', '00100', '00100', '00100'],
  U: ['10001', '10001', '10001', '10001', '10001', '10001', '01110'],
  V: ['10001', '10001', '10001', '10001', '10001', '01010', '00100'],
  W: ['10001', '10001', '10001', '10101', '10101', '10101', '01010'],
  X: ['10001', '10001', '01010', '00100', '01010', '10001', '10001'],
  Y: ['10001', '10001', '01010', '00100', '00100', '00100', '00100'],
  Z: ['11111', '00001', '00010', '00100', '01000', '10000', '11111'],
  0: ['01110', '10001', '10011', '10101', '11001', '10001', '01110'],
  1: ['00100', '01100', '00100', '00100', '00100', '00100', '01110'],
  2: ['01110', '10001', '00001', '00010', '00100', '01000', '11111'],
  3: ['11110', '00001', '00001', '01110', '00001', '00001', '11110'],
  4: ['00010', '00110', '01010', '10010', '11111', '00010', '00010'],
  5: ['11111', '10000', '11110', '00001', '00001', '10001', '01110'],
  6: ['00110', '01000', '10000', '11110', '10001', '10001', '01110'],
  7: ['11111', '00001', '00010', '00100', '01000', '01000', '01000'],
  8: ['01110', '10001', '10001', '01110', '10001', '10001', '01110'],
  9: ['01110', '10001', '10001', '01111', '00001', '00010', '01100'],
  '-': ['00000', '00000', '00000', '11111', '00000', '00000', '00000'],
  ' ': ['00000', '00000', '00000', '00000', '00000', '00000', '00000'],
  '.': ['00000', '00000', '00000', '00000', '00000', '00110', '00110'],
  ':': ['00000', '00110', '00110', '00000', '00110', '00110', '00000'],
  '!': ['00100', '00100', '00100', '00100', '00100', '00000', '00100'],
  '&': ['01100', '10010', '10100', '01000', '10101', '10010', '01101'],
};
function glyph(ch) { return FONT[ch] || FONT[' ']; }
function textMask(text, scale, cx, cy, W, H) {
  const w = text.length * 6 * scale - scale;
  const h = 7 * scale;
  const x0 = Math.round(cx - w / 2), y0 = Math.round(cy - h / 2);
  const mask = new Float32Array(W * H);
  for (let i = 0; i < text.length; ++i) {
    const g = glyph(text[i]);
    for (let gy = 0; gy < 7; ++gy) for (let gx = 0; gx < 5; ++gx) {
      if (g[gy][gx] !== '1') continue;
      const bx = x0 + i * 6 * scale + gx * scale, by = y0 + gy * scale;
      for (let yy = 0; yy < scale; ++yy) for (let xx = 0; xx < scale; ++xx) {
        const X = bx + xx, Y = by + yy;
        if (X >= 0 && X < W && Y >= 0 && Y < H) mask[Y * W + X] = 1;
      }
    }
  }
  return mask;
}
function boxBlur(src, W, H, radius, passes = 2) {
  let a = Float32Array.from(src), b = new Float32Array(src.length);
  const div = radius * 2 + 1;
  for (let p = 0; p < passes; ++p) {
    for (let y = 0; y < H; ++y) {
      let acc = 0;
      for (let x = -radius; x <= radius; ++x) acc += a[y * W + Math.min(W - 1, Math.max(0, x))];
      for (let x = 0; x < W; ++x) {
        b[y * W + x] = acc / div;
        const add = Math.min(W - 1, x + radius + 1), sub = Math.max(0, x - radius);
        acc += a[y * W + add] - a[y * W + sub];
      }
    }
    for (let x = 0; x < W; ++x) {
      let acc = 0;
      for (let y = -radius; y <= radius; ++y) acc += b[Math.min(H - 1, Math.max(0, y)) * W + x];
      for (let y = 0; y < H; ++y) {
        a[y * W + x] = acc / div;
        const add = Math.min(H - 1, y + radius + 1), sub = Math.max(0, y - radius);
        acc += b[add * W + x] - b[sub * W + x];
      }
    }
  }
  return a;
}

/* ---------------- 台球贴图（等距柱状展开：u=0.25 朝 +Z 镜头） ---------------- */
export function makeBallTexture(ball, W = 512, H = 256) {
  const buf = Buffer.alloc(W * H * 4);
  const base = hexRGB(ball.color);
  const ivory = [0.95, 0.94, 0.89];
  const dark = [0.055, 0.06, 0.075];
  // 号码圈放在北半球约 29°（v=0.34）：u=0.25/0.75 朝 ±Z，转播镜头从 +Z 上方看过去正好能读到号码。
  const discs = [[0.25 * W, 0.34 * H], [0.75 * W, 0.34 * H]];
  const isStripe = ball.kind === 'stripe';
  const isCue = ball.kind === 'cue';
  const isEight = ball.kind === 'eight';
  for (let y = 0; y < H; ++y) {
    const v = (y + 0.5) / H;
    for (let x = 0; x < W; ++x) {
      const u = (x + 0.5) / W;
      let c;
      if (isCue) {
        const n = fbmP(u, v, 8, 4, 71, 3);
        const k = 0.93 + n * 0.07;
        c = [base[0] * k, base[1] * k, base[2] * k];
        for (const [dx, dy] of discs) {
          let ddx = Math.abs(u - dx / W); if (ddx > 0.5) ddx = 1 - ddx;
          const du = ddx * W;
          const dd = Math.hypot(du, (y - dy));
          const cov = clamp01(9.5 - dd);
          if (cov > 0) c = [lerp(c[0], 0.74, cov), lerp(c[1], 0.14, cov), lerp(c[2], 0.12, cov)];
        }
      } else if (isStripe) {
        // 上下白色，中间一条彩色带（边缘 2px 过渡）
        const edge = 0.5 - Math.abs(v - 0.5);
        const band = smooth((edge - 0.215) / 0.02);
        const n = fbmP(u, v, 12, 6, 83, 3);
        const white = [ivory[0] * (0.95 + 0.05 * n), ivory[1] * (0.95 + 0.05 * n), ivory[2] * (0.95 + 0.05 * n)];
        const color = [base[0] * (0.93 + 0.1 * n), base[1] * (0.93 + 0.1 * n), base[2] * (0.93 + 0.1 * n)];
        c = [lerp(white[0], color[0], band), lerp(white[1], color[1], band), lerp(white[2], color[2], band)];
      } else if (isEight) {
        const n = fbmP(u, v, 10, 5, 29, 3);
        c = [base[0] * (0.9 + 0.2 * n), base[1] * (0.9 + 0.2 * n), base[2] * (0.9 + 0.2 * n)];
      } else {
        const n = fbmP(u, v, 10, 5, 17 + ball.number * 7, 3);
        c = [base[0] * (0.92 + 0.11 * n), base[1] * (0.92 + 0.11 * n), base[2] * (0.92 + 0.11 * n)];
      }
      // 号码白圈（两个，分别朝 ±Z）
      if (!isCue) {
        for (const [dx, dy] of discs) {
          let ddx = Math.abs(u - dx / W); if (ddx > 0.5) ddx = 1 - ddx;
          const du = ddx * W;
          const dist = Math.hypot(du, y - dy);
          const outer = 38;
          if (dist < outer + 1.5) {
            const ringCov = clamp01(outer + 1.5 - dist);
            c = [lerp(c[0], dark[0], ringCov), lerp(c[1], dark[1], ringCov), lerp(c[2], dark[2], ringCov)];
          }
          const inner = 33.5;
          if (dist < inner + 1.5) {
            const discCov = clamp01(inner + 1.5 - dist);
            c = [lerp(c[0], ivory[0], discCov), lerp(c[1], ivory[1], discCov), lerp(c[2], ivory[2], discCov)];
          }
        }
      }
      setPx(buf, W, x, y, c, 1);
    }
  }
  // 号码：5×7 位图字体，块大小 4px（两位数宽 44px 高 28px），在两个白圈内居中
  if (!isCue) {
    const text = String(ball.number);
    const cell = text.length > 1 ? 4 : 5;
    const tw = text.length * 6 * cell - cell, th = 7 * cell;
    for (const [cx, cy] of discs) {
      const x0 = Math.round(cx - tw / 2), y0 = Math.round(cy - th / 2);
      for (let i = 0; i < text.length; ++i) {
        const g = glyph(text[i]);
        for (let gy = 0; gy < 7; ++gy) for (let gx = 0; gx < 5; ++gx) {
          if (g[gy][gx] !== '1') continue;
          for (let yy = 0; yy < cell; ++yy) for (let xx = 0; xx < cell; ++xx) {
            const X = x0 + i * 6 * cell + gx * cell + xx, Y = y0 + gy * cell + yy;
            if (X >= 0 && X < W && Y >= 0 && Y < H) setPx(buf, W, X, Y, [0.055, 0.06, 0.07], 1);
          }
        }
      }
    }
  }
  return buf;
}

/* ---------------- 台呢 / 木纹 / 地板 / 墙面 ---------------- */
export function makeClothTexture(clothHex, lightHex, size = 256) {
  const buf = Buffer.alloc(size * size * 4);
  const a = hexRGB(clothHex), b = hexRGB(lightHex);
  const seed = 101;
  for (let y = 0; y < size; ++y) for (let x = 0; x < size; ++x) {
    const u = x / size, v = y / size;
    const n1 = fbmP(u, v, 8, 8, seed, 4);         // 大块色差
    const n2 = fbmP(u, v, 48, 48, seed + 3, 2);   // 绒毛
    const weave = 0.5 + 0.5 * Math.sin(u * Math.PI * 2 * 96) * Math.sin(v * Math.PI * 2 * 96);
    const t = clamp01(n1 * 0.55 + n2 * 0.25 + (weave - 0.5) * 0.06);
    const c = [lerp(a[0], b[0], t), lerp(a[1], b[1], t), lerp(a[2], b[2], t)];
    setPx(buf, size, x, y, c, 1);
  }
  return buf;
}

export function makeWoodTexture(woodHex, darkHex, size = 256, seed = 7) {
  const buf = Buffer.alloc(size * size * 4);
  const a = hexRGB(woodHex), b = hexRGB(darkHex);
  for (let y = 0; y < size; ++y) for (let x = 0; x < size; ++x) {
    const u = x / size, v = y / size;
    // 年轮沿 v 方向延伸（u 周期），叠加拉长的噪声
    const rings = 0.5 + 0.5 * Math.sin((u * 5.0 + fbmP(u, v, 4, 8, seed, 4) * 1.7 + v * 0.6) * Math.PI * 2);
    const fine = fbmP(u, v, 64, 8, seed + 5, 3);
    const pore = hash2(x * 3, y, seed + 11) > 0.965 ? 0.86 : 1.0;
    const t = clamp01(rings * 0.62 + fine * 0.34);
    const c = [lerp(b[0], a[0], t) * pore, lerp(b[1], a[1], t) * pore, lerp(b[2], a[2], t) * pore];
    setPx(buf, size, x, y, c, 1);
  }
  return buf;
}

export function makeFloorTexture(floorHex, woodHex, darkHex, size = 512) {
  const buf = Buffer.alloc(size * size * 4);
  const base = hexRGB(floorHex), light = hexRGB(woodHex), dark = hexRGB(darkHex);
  const plankW = size / 4;        // 4 列木板
  const plankL = size / 2;        // 2 段
  for (let y = 0; y < size; ++y) for (let x = 0; x < size; ++x) {
    const col = Math.floor(x / plankW);
    const rowOffset = (col % 2) * plankL * 0.5;
    const row = Math.floor((y + rowOffset) / plankL);
    const lx = (x % plankW) / plankW, ly = ((y + rowOffset) % plankL) / plankL;
    const id = hash2(col, row, 211);
    const tone = 0.72 + id * 0.34;
    const grain = fbmP((x / size) * 1.0, (y / size) * 1.0, 4, 32, 223 + col * 7 + row * 3, 4);
    const fine = fbmP(x / size, y / size, 64, 64, 229, 2);
    const c0 = [lerp(base[0], light[0], 0.38 * tone), lerp(base[1], light[1], 0.38 * tone), lerp(base[2], light[2], 0.38 * tone)];
    let c = [c0[0] * (0.72 + grain * 0.5) + fine * 0.015, c0[1] * (0.72 + grain * 0.5) + fine * 0.012, c0[2] * (0.72 + grain * 0.5) + fine * 0.01];
    // 拼缝
    const gx = Math.min(lx, 1 - lx) * plankW, gy = Math.min(ly, 1 - ly) * plankL;
    const seam = clamp01(1 - Math.min(gx, gy) / 1.6);
    c = [lerp(c[0], dark[0] * 0.4, seam), lerp(c[1], dark[1] * 0.4, seam), lerp(c[2], dark[2] * 0.4, seam)];
    setPx(buf, size, x, y, c, 1);
  }
  return buf;
}

export function makeWallTexture(wallHex, size = 256) {
  const buf = Buffer.alloc(size * size * 4);
  const a = hexRGB(wallHex);
  const hi = [Math.min(1, a[0] * 2.1 + 0.02), Math.min(1, a[1] * 1.75 + 0.03), Math.min(1, a[2] * 1.55 + 0.03)];
  const lo = [a[0] * 0.48, a[1] * 0.5, a[2] * 0.52];
  for (let y = 0; y < size; ++y) for (let x = 0; x < size; ++x) {
    const u = x / size, v = y / size;
    // 竖向墙板：16 条，每条有轻微高光槽
    const flute = 0.5 + 0.5 * Math.cos(u * Math.PI * 2 * 16);
    const edge = clamp01(1 - Math.min((u * 16) % 1, 1 - ((u * 16) % 1)) * 14);
    const n = fbmP(u, v, 16, 8, 331, 3);
    const t = clamp01(flute * 0.55 + n * 0.28);
    let c = [lerp(lo[0], hi[0], t), lerp(lo[1], hi[1], t), lerp(lo[2], hi[2], t)];
    c = [lerp(c[0], lo[0] * 0.5, edge * 0.75), lerp(c[1], lo[1] * 0.5, edge * 0.75), lerp(c[2], lo[2] * 0.5, edge * 0.75)];
    setPx(buf, size, x, y, c, 1);
  }
  return buf;
}

/* ---------------- 霓虹招牌（不透明灯箱板） ---------------- */
export function makeSignTexture(colors) {
  const W = 1024, H = 256;
  const buf = Buffer.alloc(W * H * 4);
  const gold = hexRGB(colors.neon_gold), teal = hexRGB(colors.neon_teal);
  const bg0 = [0.028, 0.055, 0.072], bg1 = [0.012, 0.028, 0.038];
  for (let y = 0; y < H; ++y) for (let x = 0; x < W; ++x) {
    const u = x / W, v = y / H;
    const glow = Math.max(0, 1 - Math.hypot((u - 0.5) * 1.2, (v - 0.5) * 1.6) * 1.25);
    const c = [lerp(bg1[0], bg0[0], glow), lerp(bg1[1], bg0[1], glow), lerp(bg1[2], bg0[2], glow)];
    setPx(buf, W, x, y, c, 1);
  }
  // 双层细边框
  const drawBorder = (inset, w, rgb, alpha) => {
    for (let y = inset; y < H - inset; ++y) for (let x = inset; x < W - inset; ++x) {
      const d = Math.min(x - inset, y - inset, W - 1 - inset - x, H - 1 - inset - y);
      if (d < w) blendPx(buf, W, x, y, rgb, alpha);
    }
  };
  drawBorder(12, 2, gold, 0.5);
  drawBorder(19, 1, teal, 0.28);
  // 第一行：MAQUE 8-BALL（金色）；第二行：BILLIARDS CLUB（青绿）
  const lines = [
    { text: 'MAQUE 8-BALL', scale: 14, cy: 92, rgb: gold, glowR: 12 },
    { text: 'BILLIARDS CLUB', scale: 6, cy: 184, rgb: teal, glowR: 7 },
  ];
  for (const ln of lines) {
    const mask = textMask(ln.text, ln.scale, W / 2, ln.cy, W, H);
    const glow = boxBlur(mask, W, H, ln.glowR, 2);
    const glow2 = boxBlur(mask, W, H, Math.max(2, ln.glowR * 2), 1);
    const core = [lerp(ln.rgb[0], 1, 0.62), lerp(ln.rgb[1], 1, 0.62), lerp(ln.rgb[2], 1, 0.62)];
    for (let y = 0; y < H; ++y) for (let x = 0; x < W; ++x) {
      const i = y * W + x;
      const g = clamp01(glow[i] * 1.9 + glow2[i] * 1.3);
      const m = mask[i];
      if (g > 0.004) blendPx(buf, W, x, y, ln.rgb, Math.min(1, g * 0.95));
      if (m > 0) blendPx(buf, W, x, y, core, 1);
    }
  }
  return { w: W, h: H, buf };
}

/* ---------------- UI 面板 / 渐变 / 暗角 ---------------- */
function sdRoundedRect(x, y, w, h, r, px, py) {
  const cx = Math.max(r, Math.min(w - r, px));
  const cy = Math.max(r, Math.min(h - r, py));
  return Math.hypot(px - cx, py - cy) - r;
}
export function makeRoundedPanel(w, h, o) {
  const buf = Buffer.alloc(w * h * 4);
  const fill = hexRGB(o.fill), border = hexRGB(o.border || '#FFFFFF');
  const top = hexRGB(o.top || o.fill);
  const radius = o.radius ?? 14, bw = o.border_width ?? 1.5;
  const fillA = o.fill_alpha ?? 0.86, borderA = o.border_alpha ?? 0.6;
  const glow = hexRGB(o.glow || o.border || '#FFFFFF'), glowA = o.glow_alpha ?? 0;
  for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
    const px = x + 0.5, py = y + 0.5;
    const d = sdRoundedRect(0, 0, w, h, radius, px, py);
    const cov = clamp01(0.5 - d);
    if (cov <= 0) continue;
    const ty = clamp01(y / h);
    let c = [lerp(top[0], fill[0], ty), lerp(top[1], fill[1], ty), lerp(top[2], fill[2], ty)];
    let a = fillA * cov;
    // 顶部高光
    const sheen = clamp01(1 - y / Math.max(1, h * 0.35)) * 0.06 * (o.sheen ?? 1);
    c = [c[0] + sheen, c[1] + sheen, c[2] + sheen];
    if (d > -bw) {
      const bc = clamp01(1 - (d + bw) / Math.max(0.5, 0.8));
      c = [lerp(c[0], border[0], 0.85), lerp(c[1], border[1], 0.85), lerp(c[2], border[2], 0.85)];
      a = Math.max(a, borderA * cov);
    }
    setPx(buf, w, x, y, c, a);
  }
  if (glowA > 0) {
    // 外发光：向外扩 10px 柔和阴影
    const src = Buffer.alloc(w * h * 4);
    src.set(buf);
    const out = Buffer.alloc(w * h * 4);
    out.set(buf);
    const mask = new Float32Array(w * h);
    for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) mask[y * w + x] = out[(y * w + x) * 4 + 3] / 255;
    const bl = boxBlur(mask, w, h, 5, 2);
    for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
      const b = bl[y * w + x] * glowA * 1.4;
      if (b > 0.002) blendPx(out, w, x, y, glow, Math.min(1, b));
    }
    return out;
  }
  return buf;
}

export function makeHudBar(w, h, colors) {
  return makeRoundedPanel(w, h, {
    fill: '#0A151D', top: '#10232D', border: colors.ui_teal, radius: 16,
    border_width: 1.2, fill_alpha: 0.80, border_alpha: 0.25, glow: colors.ui_teal, glow_alpha: 0, sheen: 0.8,
  });
}
export function makeMenuGradient(w, h) {
  const buf = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
    const u = x / w, v = y / h;
    const edge = smooth(1 - u);
    const a = clamp01(0.95 * Math.pow(edge, 1.35) + 0.03);
    const glow = Math.max(0, 1 - Math.hypot((u - 0.25) * 1.3, (v - 0.22) * 1.3) * 1.7);
    const c = [0.018 + glow * 0.02, 0.045 + glow * 0.035, 0.062 + glow * 0.035];
    setPx(buf, w, x, y, c, a * (1 - smooth((v - 0.88) / 0.12) * 0.15));
  }
  return buf;
}
export function makeVignette(w, h) {
  const buf = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
    const nx = (x + 0.5) / w * 2 - 1, ny = (y + 0.5) / h * 2 - 1;
    const r = Math.hypot(nx * 0.92, ny * 1.08);
    const a = clamp01((r - 0.72) * 1.15) * 0.62;
    setPx(buf, w, x, y, [0.01, 0.02, 0.03], a);
  }
  return buf;
}
export function makePowerFrame(w, h) {
  const buf = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
    const px = x + 0.5, py = y + 0.5;
    const outer = clamp01(0.5 - sdRoundedRect(0, 0, w, h, 9, px, py));
    const inner = clamp01(0.5 - sdRoundedRect(0, 0, w - 4.8, h - 4.8, 6.6, px - 2.4, py - 2.4));
    const cov = clamp01(outer - inner);
    if (cov > 0.002) setPx(buf, w, x, y, [0.95, 0.92, 0.84], 0.82 * cov);
  }
  return buf;
}
export function makeDashedLine(w, h) {
  const buf = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
    if (x % 18 < 11) setPx(buf, w, x, y, [1, 0.86, 0.55], 0.85);
  }
  return buf;
}

export const _internal = { glyph, textMask };
