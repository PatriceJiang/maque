/* 回声盲道 · 程序化贴图生成（确定性、无第三方依赖）。
 * 目录 3D 贴图（灰度细节，由材质 base_color 着色）、出口指示牌与 2D UI 贴图。 */
import zlib from 'node:zlib';
import fs from 'node:fs';
import path from 'node:path';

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
  const src = Buffer.isBuffer(rgba) ? rgba : Buffer.from(rgba.buffer, rgba.byteOffset, rgba.byteLength);
  for (let y = 0; y < h; ++y) {
    raw[y * (stride + 1)] = 0;
    src.copy(raw, y * (stride + 1) + 1, y * stride, y * stride + stride);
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

const clamp01 = (v) => (v < 0 ? 0 : v > 1 ? 1 : v);
const lerp = (a, b, t) => a + (b - a) * t;
const smooth = (t) => { t = clamp01(t); return t * t * (3 - 2 * t); };
export function hexRGB(hex) {
  const v = parseInt(hex.replace('#', ''), 16);
  return [((v >> 16) & 255) / 255, ((v >> 8) & 255) / 255, (v & 255) / 255];
}
function hash2(x, y, seed) {
  let h = Math.imul(x | 0, 374761393) ^ Math.imul(y | 0, 668265263) ^ Math.imul(seed | 0, 1442695041);
  h = Math.imul(h ^ (h >>> 13), 1274126177);
  return ((h ^ (h >>> 16)) >>> 0) / 4294967296;
}
function vnoise(x, y, px, py, seed) {
  const xi = Math.floor(x), yi = Math.floor(y);
  const xf = x - xi, yf = y - yi;
  const u = xf * xf * (3 - 2 * xf), v = yf * yf * (3 - 2 * yf);
  const w = (a, b) => hash2(((a % px) + px) % px, ((b % py) + py) % py, seed);
  const a = w(xi, yi), b = w(xi + 1, yi), c = w(xi, yi + 1), d = w(xi + 1, yi + 1);
  return lerp(lerp(a, b, u), lerp(c, d, u), v);
}
function fbm(u, v, fx, fy, seed, oct = 4) {
  let s = 0, amp = 0.5, f = 1, norm = 0;
  for (let i = 0; i < oct; ++i) {
    s += amp * vnoise(u * fx * f, v * fy * f, fx * f, fy * f, seed + i * 31);
    norm += amp; f *= 2; amp *= 0.5;
  }
  return s / norm;
}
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
  if (sa <= 0) return;
  buf[o] = Math.round(clamp01(lerp(buf[o] / 255, rgb[0], sa)) * 255);
  buf[o + 1] = Math.round(clamp01(lerp(buf[o + 1] / 255, rgb[1], sa)) * 255);
  buf[o + 2] = Math.round(clamp01(lerp(buf[o + 2] / 255, rgb[2], sa)) * 255);
  buf[o + 3] = Math.round(clamp01(Math.max(buf[o + 3] / 255, sa)) * 255);
}

/* 灰度细节贴图：RGB 同时输出亮度（后续由 base_color 着色），alpha=255。 */
function makeDetail(name, seed) {
  const S = 256;
  const buf = Buffer.alloc(S * S * 4);
  for (let y = 0; y < S; ++y) {
    for (let x = 0; x < S; ++x) {
      const u = x / S, v = y / S;
      const n = fbm(u, v, 5, 5, seed, 4);
      const fine = hash2(x, y, seed + 7);
      let lum = 0.88;
      let r = 1, g = 1, b = 1;
      if (name === 'concrete') {
        lum = 0.78 + 0.24 * n + 0.08 * (fine - 0.5);
        const st = fbm(u, v, 9, 2, seed + 13, 3);
        if (st > 0.62) lum -= 0.12 * (st - 0.62) / 0.38;
        const edge = Math.min(x, S - 1 - x, y, S - 1 - y);
        if (edge < 3) lum *= 0.72 + 0.28 * (edge / 3);
      } else if (name === 'wood') {
        const plank = (y / (S / 4)) % 1;
        const grain = 0.5 + 0.5 * Math.sin((v * 34 + 2.6 * fbm(u, v, 4, 3, seed, 3)) * Math.PI * 2);
        lum = 0.72 + 0.22 * grain + 0.12 * n;
        if (plank < 0.045 || plank > 0.955) lum *= 0.55;
        const px = (x + (Math.floor(y / (S / 4)) % 2) * 64) % S;
        if (px < 2) lum *= 0.66;
        r = 1; g = 0.95; b = 0.88;
      } else if (name === 'metal') {
        const brush = hash2(x, Math.floor(y / 3), seed + 3) * 0.14 + 0.1 * Math.sin(y * 0.9 + n * 5);
        lum = 0.8 + brush + 0.1 * (fine - 0.5);
        const riv = Math.hypot((x % 64) - 12, (y % 64) - 12);
        if (riv < 4.2) lum *= riv < 2.2 ? 1.28 : 0.72;
        const edge = Math.min(x, S - 1 - x, y, S - 1 - y);
        if (edge < 2) lum *= 0.7;
        r = 1; g = 1; b = 1;
      } else if (name === 'fabric') {
        const wv = 0.5 + 0.25 * Math.sin(x * 0.9) + 0.25 * Math.sin(y * 0.9);
        lum = 0.72 + 0.2 * wv + 0.12 * n;
        r = 1; g = 0.95; b = 0.95;
      } else if (name === 'floor') {
        const tile = 2;
        const fx = (u * tile) % 1, fy = (v * tile) % 1;
        const grout = Math.min(fx, 1 - fx, fy, 1 - fy);
        lum = 0.82 + 0.2 * n + 0.06 * (fine - 0.5);
        if (grout < 0.022) lum *= 0.5 + grout * 18;
        const tx = Math.floor(u * tile), ty = Math.floor(v * tile);
        lum *= 0.93 + 0.14 * hash2(tx, ty, seed + 5);
      }
      const c = clamp01(lum);
      setPx(buf, S, x, y, [c * r, c * g, c * b], 1);
    }
  }
  return { name, w: S, h: S, buf };
}

export function makeDetailTextures(dir) {
  const out = [];
  for (const [name, seed] of [['concrete', 11], ['wood', 23], ['metal', 37], ['fabric', 41], ['floor', 53]]) {
    const tex = makeDetail(name, seed);
    out.push({ name: name + '.png', w: tex.w, h: tex.h, bytes: writePNG(path.join(dir, name + '.png'), tex.w, tex.h, tex.buf) });
  }
  return out;
}

/* 回声环：白色 + alpha，Sprite 用颜色叠加。 */
export function makeRingTexture(size = 256) {
  const buf = Buffer.alloc(size * size * 4);
  const c = size / 2;
  for (let y = 0; y < size; ++y) {
    for (let x = 0; x < size; ++x) {
      const r = Math.hypot(x + 0.5 - c, y + 0.5 - c) / c;
      const d = r - 0.8;
      const core = Math.exp(-(d * d) / (2 * 0.028 * 0.028));
      const glow = Math.exp(-(d * d) / (2 * 0.11 * 0.11)) * 0.28;
      const inner = r < 0.78 ? Math.pow(r / 0.78, 3) * 0.045 : 0;
      const a = clamp01(core * 0.95 + glow + inner) * (r < 0.99 ? 1 : 0);
      setPx(buf, size, x, y, [1, 1, 1], a);
    }
  }
  return buf;
}

/* 暗角：白色 + alpha（Sprite 着色为黑）。 */
export function makeVignette(w = 512, h = 288) {
  const buf = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; ++y) {
    for (let x = 0; x < w; ++x) {
      const u = (x + 0.5) / w * 2 - 1, v = (y + 0.5) / h * 2 - 1;
      const r = Math.sqrt(u * u * 0.85 + v * v);
      const a = smooth(clamp01((r - 0.45) / 0.75)) * 0.85;
      setPx(buf, w, x, y, [1, 1, 1], a);
    }
  }
  return buf;
}

function sdRoundBox(px, py, bx, by, r) {
  const qx = Math.abs(px) - bx + r, qy = Math.abs(py) - by + r;
  return Math.hypot(Math.max(qx, 0), Math.max(qy, 0)) + Math.min(Math.max(qx, qy), 0) - r;
}

/** 圆角面板/胶囊/按钮：像素中心坐标 (0..w, 0..h)。 */
function makeRounded(w, h, o) {
  const buf = Buffer.alloc(w * h * 4);
  const rad = o.radius ?? 12;
  const fill = o.fill, fill2 = o.fill2 || o.fill;
  const edge = o.edge || fill, edgeA = o.edgeA ?? 0.9, edgeW = o.edgeW ?? 1.6;
  for (let y = 0; y < h; ++y) {
    for (let x = 0; x < w; ++x) {
      const px = x + 0.5 - w / 2, py = y + 0.5 - h / 2;
      const d = sdRoundBox(px, py, w / 2 - 0.5, h / 2 - 0.5, rad);
      const inside = clamp01(-d + 0.5);
      if (inside <= 0) continue;
      const ty = (y + 0.5) / h;
      const base = [lerp(fill[0], fill2[0], ty), lerp(fill[1], fill2[1], ty), lerp(fill[2], fill2[2], ty)];
      const edgeBand = clamp01(1 - (-d) / edgeW) * edgeA;
      const c = [lerp(base[0], edge[0], edgeBand), lerp(base[1], edge[1], edgeBand), lerp(base[2], edge[2], edgeBand)];
      let a = (o.alpha ?? 0.94) * inside;
      if (o.glow) {
        const g = Math.exp(-(d * d) / (2 * 10 * 10)) * (1 - inside) * o.glow;
        blendPx(buf, w, x, y, edge, clamp01(g));
      }
      // 顶部一道细高光
      if (inside > 0.5 && y < h * 0.42 && o.highlight) {
        const hl = Math.pow(1 - y / (h * 0.42), 3) * o.highlight;
        const col = [clamp01(c[0] + hl), clamp01(c[1] + hl), clamp01(c[2] + hl)];
        setPx(buf, w, x, y, col, a);
      } else if (inside > 0) {
        setPx(buf, w, x, y, c, a);
      }
    }
  }
  return buf;
}

export function makeUiTextures(dir, colors, visual) {
  const out = [];
  const hex = (h) => hexRGB(h);
  const reg = (name, w, h, buf) => {
    out.push({ name, w, h, bytes: writePNG(path.join(dir, name), w, h, buf) });
  };
  reg('ring.png', 256, 256, makeRingTexture(256));
  reg('vignette.png', 512, 288, makeVignette(512, 288));

  // 帮助面板 760×540：深蓝黑半透明 + 细描边
  {
    const w = 760, h = 540, buf = Buffer.alloc(w * h * 4);
    const tmp = makeRounded(w, h, {
      radius: 22, fill: hex(colors.panel), fill2: hex(colors.bgSoft), alpha: 0.97,
      edge: hex(colors.panelEdge), edgeA: 0.95, edgeW: 2.2, highlight: 0.035,
    });
    tmp.copy(buf);
    // 顶部细金线
    for (let x = 54; x < w - 54; ++x) {
      for (let y = 44; y < 47; ++y) blendPx(buf, w, x, y, hex(colors.gold), 0.55 * (1 - Math.abs(y - 45.5) / 1.5));
    }
    reg('help_panel.png', w, h, buf);
  }

  // 通关结果卡 380×660（左侧竖排；3D 场景在右侧完整展示）
  {
    const w = 380, h = 660, buf = Buffer.alloc(w * h * 4);
    const tmp = makeRounded(w, h, {
      radius: 22, fill: hex(colors.panel), fill2: hex(colors.bgSoft), alpha: 0.94,
      edge: hex(colors.panelEdge), edgeA: 0.92, edgeW: 2.0, highlight: 0.035, glow: 0.16,
    });
    tmp.copy(buf);
    reg('result_panel.png', w, h, buf);
  }

  // 菜单条目胶囊 560×54（普通与选中）
  const pillW = 560, pillH = 54;
  {
    const off = makeRounded(pillW, pillH, {
      radius: 13, fill: hex(colors.panel), fill2: hex(colors.bgSoft), alpha: 0.86,
      edge: hex(colors.panelEdge), edgeA: 0.85, edgeW: 1.4,
    });
    reg('pill.png', pillW, pillH, off);
    const on = makeRounded(pillW, pillH, {
      radius: 13, fill: [0.22, 0.17, 0.075], fill2: [0.11, 0.085, 0.035], alpha: 0.94,
      edge: hex(colors.gold), edgeA: 0.95, edgeW: 2.2, highlight: 0.05, glow: 0.25,
    });
    reg('pill_on.png', pillW, pillH, on);
  }

  // 结果按钮 310×42
  const btnW = 310, btnH = 42;
  {
    const off = makeRounded(btnW, btnH, {
      radius: 11, fill: hex(colors.panelEdge), fill2: hex(colors.panel), alpha: 0.9,
      edge: hex(colors.panelEdge), edgeA: 0.6, edgeW: 1.2,
    });
    const on = makeRounded(btnW, btnH, {
      radius: 11, fill: hex(colors.gold), fill2: hex(colors.powerMid), alpha: 0.95,
      edge: hex(colors.gold), edgeA: 0.95, edgeW: 1.8, highlight: 0.12, glow: 0.3,
    });
    reg('result_btn.png', btnW, btnH, off);
    reg('result_btn_on.png', btnW, btnH, on);
  }

  reg('exit_sign.png', 256, 128, makeExitSign(visual.doorSign || '#4df0b2'));
  return out;
}

const FONT = {
  E: ['11111', '10000', '10000', '11110', '10000', '10000', '11111'],
  X: ['10001', '10001', '01010', '00100', '01010', '10001', '10001'],
  I: ['11111', '00100', '00100', '00100', '00100', '00100', '11111'],
  T: ['11111', '00100', '00100', '00100', '00100', '00100', '00100'],
  S: ['01111', '10000', '10000', '01110', '00001', '00001', '11110'],
  A: ['01110', '10001', '10001', '11111', '10001', '10001', '10001'],
  F: ['11111', '10000', '10000', '11110', '10000', '10000', '10000'],
};
function glyph(ch) { return FONT[ch] || FONT[' ']; }

function makeExitSign(accentHex) {
  const W = 256, H = 128;
  const buf = Buffer.alloc(W * H * 4);
  const accent = hexRGB(accentHex);
  const bg = [0.025, 0.075, 0.055];
  const r = 16;
  // 底板
  for (let y = 0; y < H; ++y) {
    for (let x = 0; x < W; ++x) {
      const px = x + 0.5 - W / 2, py = y + 0.5 - H / 2;
      const d = sdRoundBox(px, py, W / 2 - 4, H / 2 - 4, r);
      const inside = clamp01(-d + 0.5);
      if (inside <= 0) continue;
      const edgeBand = clamp01(1 - (-d) / 4.5);
      const c = [lerp(bg[0], accent[0] * 0.55, edgeBand), lerp(bg[1], accent[1] * 0.55, edgeBand), lerp(bg[2], accent[2] * 0.55, edgeBand)];
      const glow = Math.exp(-((-d) * (-d)) / 40) * 0.25;
      setPx(buf, W, x, y, [c[0] + accent[0] * glow, c[1] + accent[1] * glow, c[2] + accent[2] * glow], inside);
    }
  }
  // EXIT 文本（5×7 字模，缩放 9）
  const text = 'EXIT';
  const scale = 9, gap = 8;
  const totalW = text.length * 5 * scale + (text.length - 1) * gap;
  let ox = Math.round((W - totalW) / 2) - 18;
  const oy = Math.round((H - 7 * scale) / 2) - 2;
  for (let ci = 0; ci < text.length; ++ci) {
    const gph = glyph(text[ci]);
    for (let gy = 0; gy < 7; ++gy) {
      for (let gx = 0; gx < 5; ++gx) {
        if (gph[gy][gx] !== '1') continue;
        for (let sy = 0; sy < scale; ++sy) {
          for (let sx = 0; sx < scale; ++sx) {
            const px = ox + gx * scale + sx, py = oy + gy * scale + sy;
            // 辉光
            for (let dy = -2; dy <= 2; ++dy) for (let dx = -2; dx <= 2; ++dx) {
              const gx2 = px + dx, gy2 = py + dy;
              if (gx2 < 0 || gy2 < 0 || gx2 >= W || gy2 >= H) continue;
              const a = 0.1 * (1 - Math.hypot(dx, dy) / 3);
              if (a > 0) blendPx(buf, W, gx2, gy2, accent, a);
            }
            if (px >= 0 && py >= 0 && px < W && py < H) {
              const core = [clamp01(accent[0] * 1.05 + 0.25), clamp01(accent[1] * 1.05 + 0.32), clamp01(accent[2] * 1.05 + 0.22)];
              setPx(buf, W, px, py, core, 1);
            }
          }
        }
      }
    }
    ox += 5 * scale + gap;
  }
  // 右侧箭头
  const ax = W - 48, ay = H / 2 - 2;
  for (let y = 0; y < H; ++y) {
    for (let x = 0; x < W; ++x) {
      const dx = x - ax, dy = y - ay;
      const inShaft = dx >= -2 && dx <= 16 && Math.abs(dy) <= 5;
      const inHead = dx >= 10 && dx <= 30 && Math.abs(dy) <= (30 - dx) * 0.78;
      if (inShaft || inHead) {
        const c = [clamp01(accent[0] + 0.3), clamp01(accent[1] + 0.35), clamp01(accent[2] + 0.28)];
        setPx(buf, W, x, y, c, 1);
      }
    }
  }
  return buf;
}
