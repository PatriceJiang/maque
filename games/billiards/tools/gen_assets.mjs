#!/usr/bin/env node
/* MAQUE 8-BALL 资源生成器（确定性、无第三方依赖）
 *
 *   node tools/gen_assets.mjs
 *
 * 输入：config/table.json（唯一真相）
 * 输出：
 *   assets/mesh/*.mesh.json
 *   assets/tex/*.png、assets/tex/ui/*.png
 *   menu.scn、game.scn
 *   scripts/gen/config.js
 *
 * 约束：同一输入重跑逐字节一致；生成物不手改。
 */
import fs from 'node:fs';
import path from 'node:path';
import url from 'node:url';
import * as T from './gen_tex.mjs';

const ROOT = path.resolve(path.dirname(url.fileURLToPath(import.meta.url)), '..');
const CFG = JSON.parse(fs.readFileSync(path.join(ROOT, 'config', 'table.json'), 'utf8'));
const tb = CFG.table, ph = CFG.physics, shot = CFG.shot, ai = CFG.ai, col = CFG.colors;

const r4 = (v) => Math.round(v * 10000) / 10000;
const r5 = (v) => Math.round(v * 100000) / 100000;
const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
const s2l = (c) => (c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4));
const lin = (rgb) => rgb.map(s2l);
const linHex = (hex) => lin(T.hexRGB(hex));
const linColor = (hex, a = 1) => { const c = linHex(hex); return { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a }; };
const rawColor = (hex, a = 1) => { const c = T.hexRGB(hex); return { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a }; };

const R = tb.ball_radius, L = tb.length, W = tb.width, HALF_L = L / 2, HALF_W = W / 2;
const BED_Y = tb.bed_top, REST_Y = BED_Y + R;
const CUSHION_T = tb.cushion_thickness, WOOD_W = tb.wood_rail_width, CUSHION_H = tb.cushion_height, RAIL_H = tb.wood_rail_height;
const CORNER = tb.corner_gap, SIDE = tb.side_gap;
const APRON_X = HALF_L + CUSHION_T + WOOD_W + tb.apron_outer_margin;
const APRON_Z = HALF_W + CUSHION_T + WOOD_W + tb.apron_outer_margin;
const APRON_TOP = -tb.apron_top_drop, APRON_BOTTOM = APRON_TOP - tb.apron_height;

/* ---------------- 袋口与球位（与 scripts/gen/config.js 同源） ---------------- */
function derivePockets() {
  const out = [];
  out.push({ id: 'corner_far_left', kind: 'corner', sx: -1, sz: -1, x: -HALF_L, z: -HALF_W });
  out.push({ id: 'corner_near_left', kind: 'corner', sx: -1, sz: 1, x: -HALF_L, z: HALF_W });
  out.push({ id: 'corner_far_right', kind: 'corner', sx: 1, sz: -1, x: HALF_L, z: -HALF_W });
  out.push({ id: 'corner_near_right', kind: 'corner', sx: 1, sz: 1, x: HALF_L, z: HALF_W });
  out.push({ id: 'side_far', kind: 'side', sx: 0, sz: -1, x: 0, z: -HALF_W });
  out.push({ id: 'side_near', kind: 'side', sx: 0, sz: 1, x: 0, z: HALF_W });
  return out;
}
const POCKETS = derivePockets();
const DERIVED = {
  rest_y: REST_Y,
  corner_near: CORNER - R + tb.capture_margin,
  capture_depth: R + tb.capture_margin,
  side_half: SIDE - R + tb.capture_margin,
  max_ball_x: HALF_L - R,
  max_ball_z: HALF_W - R,
  row_dx: tb.rack_spacing * Math.sqrt(3) / 2,
  outer_x: APRON_X,
  outer_z: APRON_Z,
};

function rackPositions() {
  const pos = {};
  const dx = DERIVED.row_dx, sp = tb.rack_spacing;
  CFG.rack.forEach((row, r) => row.forEach((n, c) => {
    pos[n] = { x: tb.rack_apex_x + r * dx, z: (c - r / 2) * sp };
  }));
  pos[0] = { x: tb.head_spot_x, z: 0 };
  return pos;
}
const BALL_POS = rackPositions();

/* ---------------- 网格构建 ---------------- */
function newMesh() { return { pos: [], nrm: [], uv: [], idx: [] }; }
function addVert(m, p, n, u, v) {
  m.pos.push(p[0], p[1], p[2]);
  m.nrm.push(n[0], n[1], n[2]);
  m.uv.push(u, v);
  return m.pos.length / 3 - 1;
}
function addQuad(m, a, b, c, d, uvs) {
  const ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
  const vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
  let nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
  const l = Math.hypot(nx, ny, nz) || 1; nx /= l; ny /= l; nz /= l;
  const n = [nx, ny, nz];
  const uv = uvs || [[0, 0], [1, 0], [1, 1], [0, 1]];
  const ia = addVert(m, a, n, uv[0][0], uv[0][1]);
  const ib = addVert(m, b, n, uv[1][0], uv[1][1]);
  const ic = addVert(m, c, n, uv[2][0], uv[2][1]);
  const id = addVert(m, d, n, uv[3][0], uv[3][1]);
  m.idx.push(ia, ib, ic, ia, ic, id);
}
function addBox(m, cx, cy, cz, hx, hy, hz, uvScale = 1.0) {
  const x0 = cx - hx, x1 = cx + hx, y0 = cy - hy, y1 = cy + hy, z0 = cz - hz, z1 = cz + hz;
  const uv = (a, b) => [[a * uvScale, b * uvScale], [(a + 2 * hx) * uvScale, b * uvScale],
    [(a + 2 * hx) * uvScale, (b + 2 * hy) * uvScale], [a * uvScale, (b + 2 * hy) * uvScale]];
  // +X
  addQuad(m, [x1, y0, z1], [x1, y0, z0], [x1, y1, z0], [x1, y1, z1],
    [[z1 * uvScale, y0 * uvScale], [z0 * uvScale, y0 * uvScale], [z0 * uvScale, y1 * uvScale], [z1 * uvScale, y1 * uvScale]]);
  // -X
  addQuad(m, [x0, y0, z0], [x0, y0, z1], [x0, y1, z1], [x0, y1, z0],
    [[z0 * uvScale, y0 * uvScale], [z1 * uvScale, y0 * uvScale], [z1 * uvScale, y1 * uvScale], [z0 * uvScale, y1 * uvScale]]);
  // +Y
  addQuad(m, [x0, y1, z1], [x1, y1, z1], [x1, y1, z0], [x0, y1, z0],
    [[x0 * uvScale, z1 * uvScale], [x1 * uvScale, z1 * uvScale], [x1 * uvScale, z0 * uvScale], [x0 * uvScale, z0 * uvScale]]);
  // -Y
  addQuad(m, [x0, y0, z0], [x1, y0, z0], [x1, y0, z1], [x0, y0, z1],
    [[x0 * uvScale, z0 * uvScale], [x1 * uvScale, z0 * uvScale], [x1 * uvScale, z1 * uvScale], [x0 * uvScale, z1 * uvScale]]);
  // +Z
  addQuad(m, [x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1],
    [[x0 * uvScale, y0 * uvScale], [x1 * uvScale, y0 * uvScale], [x1 * uvScale, y1 * uvScale], [x0 * uvScale, y1 * uvScale]]);
  // -Z
  addQuad(m, [x1, y0, z0], [x0, y0, z0], [x0, y1, z0], [x1, y1, z0],
    [[x1 * uvScale, y0 * uvScale], [x0 * uvScale, y0 * uvScale], [x0 * uvScale, y1 * uvScale], [x1 * uvScale, y1 * uvScale]]);
}
function addFlatQuadY(m, x0, x1, z0, z1, y, uvScale) {
  addQuad(m, [x0, y, z1], [x1, y, z1], [x1, y, z0], [x0, y, z0],
    [[x0 * uvScale, z1 * uvScale], [x1 * uvScale, z1 * uvScale], [x1 * uvScale, z0 * uvScale], [x0 * uvScale, z0 * uvScale]]);
}
function addQuadFacingZ(m, x0, x1, y0, y1, z, u0 = 0, u1 = 1, v0 = 0, v1 = 1) {
  // 面向 +Z；PNG 顶部 (v=0) 对应 y1
  addQuad(m, [x0, y0, z], [x1, y0, z], [x1, y1, z], [x0, y1, z],
    [[u0, v1], [u1, v1], [u1, v0], [u0, v0]]);
}
function addQuadFacingX(m, x, z0, z1, y0, y1, normalSign, uScale, vScale) {
  // normalSign=-1: 面向 -X（右端墙）；normalSign=+1: 面向 +X（左端墙）。
  // 观察者面向 +X 时屏幕右 = +Z；面向 -X 时屏幕右 = -Z。
  const u0 = 0, u1 = Math.abs(z1 - z0) * uScale, v0 = 0, v1 = (y1 - y0) * vScale;
  if (normalSign < 0) {
    addQuad(m, [x, y0, z0], [x, y0, z1], [x, y1, z1], [x, y1, z0],
      [[u0, v1], [u1, v1], [u1, v0], [u0, v0]]);
  } else {
    addQuad(m, [x, y0, z1], [x, y0, z0], [x, y1, z0], [x, y1, z1],
      [[u0, v1], [u1, v1], [u1, v0], [u0, v0]]);
  }
}
function addSphere(m, cx, cy, cz, rad, segU = 48, segV = 24) {
  const rows = [];
  for (let j = 0; j <= segV; ++j) {
    const phi = (j / segV) * Math.PI;
    const row = [];
    for (let i = 0; i <= segU; ++i) {
      const theta = (i / segU) * Math.PI * 2;
      const nx = Math.sin(phi) * Math.cos(theta), ny = Math.cos(phi), nz = Math.sin(phi) * Math.sin(theta);
      // U 反向：从 +Z 看过去 u 向右增大（否则号码/条纹贴图会左右镜像）
      row.push(addVert(m, [cx + nx * rad, cy + ny * rad, cz + nz * rad], [nx, ny, nz], 1 - i / segU, j / segV));
    }
    rows.push(row);
  }
  for (let j = 0; j < segV; ++j) for (let i = 0; i < segU; ++i) {
    const a = rows[j][i], b = rows[j][i + 1], c = rows[j + 1][i], d = rows[j + 1][i + 1];
    // 极点三角形退化为零面积：跳过退化边
    if (j !== 0) m.idx.push(a, b, c);
    if (j !== segV - 1) m.idx.push(b, d, c);
  }
}
function addTaperedCylinderZ(m, z0, z1, rad0, rad1, segs = 24, cap0 = true, cap1 = true) {
  const ring = (z, rad) => {
    const out = [];
    for (let i = 0; i <= segs; ++i) {
      const a = (i / segs) * Math.PI * 2;
      const nx = Math.cos(a), ny = Math.sin(a);
      out.push(addVert(m, [nx * rad, ny * rad, z], [nx, ny, 0], i / segs, (z - z0) / (z1 - z0 || 1)));
    }
    return out;
  };
  const r0 = ring(z0, rad0), r1 = ring(z1, rad1);
  for (let i = 0; i < segs; ++i) {
    const a = r0[i], b = r0[i + 1], c = r1[i + 1], d = r1[i];
    m.idx.push(a, b, c, a, c, d);
  }
  if (cap1) {
    const c = addVert(m, [0, 0, z1], [0, 0, 1], 0.5, 0.5);
    const rr = ring(z1, rad1);
    for (let i = 0; i < segs; ++i) m.idx.push(c, rr[i + 1], rr[i]);
  }
  if (cap0) {
    const c = addVert(m, [0, 0, z0], [0, 0, -1], 0.5, 0.5);
    const rr = ring(z0, rad0);
    for (let i = 0; i < segs; ++i) m.idx.push(c, rr[i], rr[i + 1]);
  }
}
function addConeShellY(m, cx, cyTop, cyBot, radTop, radBot, segs = 28) {
  // 开口灯罩：外侧 + 内侧面（双面材质，内外法线各一份）
  for (let i = 0; i < segs; ++i) {
    const a0 = (i / segs) * Math.PI * 2, a1 = ((i + 1) / segs) * Math.PI * 2;
    const c0 = Math.cos(a0), s0 = Math.sin(a0), c1 = Math.cos(a1), s1 = Math.sin(a1);
    const slope = (radBot - radTop) / (cyTop - cyBot); // dr/dy (向下变大)
    const nl0 = [c0, slope, s0];
    const nl1 = [c1, slope, s1];
    const l0 = Math.hypot(nl0[0], nl0[1], nl0[2]), l1 = Math.hypot(nl1[0], nl1[1], nl1[2]);
    const n0 = [nl0[0] / l0, nl0[1] / l0, nl0[2] / l0], n1 = [nl1[0] / l1, nl1[1] / l1, nl1[2] / l1];
    const p00 = [cx + c0 * radTop, cyTop, s0 * radTop], p01 = [cx + c0 * radBot, cyBot, s0 * radBot];
    const p10 = [cx + c1 * radTop, cyTop, s1 * radTop], p11 = [cx + c1 * radBot, cyBot, s1 * radBot];
    // 外侧：法线朝外（+Y 向上时顶部朝内）；用几何求交验证
    let nx = (p10[1] - p00[1]) * (p01[2] - p00[2]) - (p10[2] - p00[2]) * (p01[1] - p00[1]);
    let ny = (p10[2] - p00[2]) * (p01[0] - p00[0]) - (p10[0] - p00[0]) * (p01[2] - p00[2]);
    let nz = (p10[0] - p00[0]) * (p01[1] - p00[1]) - (p10[1] - p00[1]) * (p01[0] - p00[0]);
    const nl = Math.hypot(nx, ny, nz) || 1; nx /= nl; ny /= nl; nz /= nl;
    // 外侧：从 +角度 到 -y（底面）确保外法线
    const verts = [p00, p10, p01, p11];
    const a = addVert(m, p00, [nx, ny, nz], 0, 0), b = addVert(m, p10, [nx, ny, nz], 1, 0);
    const c = addVert(m, p01, [nx, ny, nz], 0, 1), d = addVert(m, p11, [nx, ny, nz], 1, 1);
    m.idx.push(a, b, c, b, d, c);
    // 内侧（翻转绕序与法线）
    const ia = addVert(m, p00, [-nx, -ny, -nz], 0, 0), ib = addVert(m, p10, [-nx, -ny, -nz], 1, 0);
    const ic = addVert(m, p01, [-nx, -ny, -nz], 0, 1), id = addVert(m, p11, [-nx, -ny, -nz], 1, 1);
    m.idx.push(ia, ic, ib, ib, ic, id);
  }
}
function addCylinderY(m, cx, cy0, cy1, rad, segs = 12) {
  // 沿 Y 的细杆（吊灯杆）
  for (let i = 0; i < segs; ++i) {
    const a0 = (i / segs) * Math.PI * 2, a1 = ((i + 1) / segs) * Math.PI * 2;
    const c0 = Math.cos(a0), s0 = Math.sin(a0), c1 = Math.cos(a1), s1 = Math.sin(a1);
    const p0 = [cx + c0 * rad, cy0, s0 * rad], p1 = [cx + c1 * rad, cy0, s1 * rad];
    const p2 = [cx + c1 * rad, cy1, s1 * rad], p3 = [cx + c0 * rad, cy1, s0 * rad];
    addQuad(m, p0, p1, p2, p3, [[0, 0], [1, 0], [1, 1], [0, 1]]);
  }
}
function addTorusY(m, cx, cy, cz, major, tube, segA = 48, segB = 10) {
  const row = [];
  for (let i = 0; i <= segA; ++i) {
    const A = (i / segA) * Math.PI * 2;
    const ca = Math.cos(A), sa = Math.sin(A);
    const r = [];
    for (let j = 0; j <= segB; ++j) {
      const B = (j / segB) * Math.PI * 2;
      const cb = Math.cos(B), sb = Math.sin(B);
      const rr = major + tube * cb;
      const p = [cx + rr * ca, cy + tube * sb, cz + rr * sa];
      const n = [cb * ca, sb, cb * sa];
      r.push(addVert(m, p, n, i / segA * 4, j / segB));
    }
    row.push(r);
  }
  for (let i = 0; i < segA; ++i) for (let j = 0; j < segB; ++j) {
    // 已推导：d(B) × d(A) 朝外 → a(i,j), b(i,j+1), c(i+1,j+1), d(i+1,j)
    const a = row[i][j], b = row[i][j + 1], c = row[i + 1][j + 1], d = row[i + 1][j];
    m.idx.push(a, b, c, a, c, d);
  }
}
function addFlatDiscY(m, cx, cy, cz, rad, segs = 40, uvScale = 1) {
  const c = addVert(m, [cx, cy, cz], [0, 1, 0], 0.5, 0.5);
  const ring = [];
  for (let i = 0; i <= segs; ++i) {
    const a = (i / segs) * Math.PI * 2;
    ring.push(addVert(m, [cx + Math.cos(a) * rad, cy, cz + Math.sin(a) * rad], [0, 1, 0],
      0.5 + Math.cos(a) * 0.5, 0.5 + Math.sin(a) * 0.5));
  }
  for (let i = 0; i < segs; ++i) m.idx.push(c, ring[i + 1], ring[i]);
}

function writeMesh(fileRel, name, mesh, material) {
  const n = mesh.pos.length / 3;
  const verts = [];
  let mn = [1e9, 1e9, 1e9], mx = [-1e9, -1e9, -1e9];
  for (let i = 0; i < n; ++i) {
    const p = [r5(mesh.pos[i * 3]), r5(mesh.pos[i * 3 + 1]), r5(mesh.pos[i * 3 + 2])];
    const nr = [r4(mesh.nrm[i * 3]), r4(mesh.nrm[i * 3 + 1]), r4(mesh.nrm[i * 3 + 2])];
    verts.push([p[0], p[1], p[2], nr[0], nr[1], nr[2], 1, 0, 0, 1, r4(mesh.uv[i * 2] || 0), r4(mesh.uv[i * 2 + 1] || 0)]);
    for (let k = 0; k < 3; ++k) { if (p[k] < mn[k]) mn[k] = p[k]; if (p[k] > mx[k]) mx[k] = p[k]; }
  }
  const c = linHex(material.color);
  const em = material.emissive ? linHex(material.emissive) : [0, 0, 0];
  const doc = {
    bounds_max: mx.map(r4),
    bounds_min: mn.map(r4),
    indices: mesh.idx,
    materials: [{
      alpha_cutoff: 0.5, alpha_mode: material.alpha_mode || 0,
      base_color: { a: material.alpha ?? 1.0, b: r4(c[2]), g: r4(c[1]), r: r4(c[0]) },
      double_sided: (material.side ?? 0) === 2,
      emissive: { x: r4(em[0]), y: r4(em[1]), z: r4(em[2]) },
      metallic: material.metallic ?? 0, name: material.name || name, roughness: material.roughness ?? 0.6,
      side: material.side ?? 0, type: 'asset.PbrMaterial',
    }],
    name,
    vertex_layout: 0,
    vertex_stride: 48,
    vertices: verts,
  };
  const dir = path.join(ROOT, 'assets', 'mesh');
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(ROOT, fileRel), JSON.stringify(doc) + '\n');
  return { verts: n, tris: mesh.idx.length / 3 };
}

/* ---------------- 生成贴图 ---------------- */
function genTextures() {
  const texDir = path.join(ROOT, 'assets', 'tex');
  const uiDir = path.join(texDir, 'ui');
  const stats = [];
  for (const b of CFG.balls) {
    const buf = T.makeBallTexture(b, 512, 256);
    stats.push(['ball_' + b.number + '.png', T.writePNG(path.join(texDir, `ball_${b.number}.png`), 512, 256, buf)]);
  }
  stats.push(['cloth.png', T.writePNG(path.join(texDir, 'cloth.png'), 256, 256, T.makeClothTexture(col.cloth, col.cloth_light, 256))]);
  stats.push(['wood.png', T.writePNG(path.join(texDir, 'wood.png'), 256, 256, T.makeWoodTexture(col.wood, col.wood_dark, 256, 7))]);
  stats.push(['floor.png', T.writePNG(path.join(texDir, 'floor.png'), 512, 512, T.makeFloorTexture(col.floor, col.wood, col.wood_dark, 512))]);
  stats.push(['wall.png', T.writePNG(path.join(texDir, 'wall.png'), 256, 256, T.makeWallTexture(col.wall, 256))]);
  const sign = T.makeSignTexture(col);
  stats.push(['sign.png', T.writePNG(path.join(texDir, 'sign.png'), sign.w, sign.h, sign.buf)]);
  const ui = (name, buf, w, h) => stats.push(['ui/' + name, T.writePNG(path.join(uiDir, name), w, h, buf)]);
  ui('menu_gradient.png', T.makeMenuGradient(620, 720), 620, 720);
  ui('vignette.png', T.makeVignette(640, 360), 640, 360);
  ui('hud_bar.png', T.makeHudBar(1216, 72, col), 1216, 72);
  ui('card_off.png', T.makeRoundedPanel(328, 54, {
    fill: '#0E1C26', top: '#142A35', border: col.ui_dim, radius: 14, border_width: 1, fill_alpha: 0.72, border_alpha: 0.25,
  }), 328, 54);
  ui('card_on.png', T.makeRoundedPanel(328, 54, {
    fill: '#1B2A2F', top: '#2B3A36', border: col.ui_gold, radius: 14, border_width: 1.8,
    fill_alpha: 0.92, border_alpha: 0.9, glow: col.ui_gold, glow_alpha: 0.32,
  }), 328, 54);
  ui('pill_off.png', T.makeRoundedPanel(460, 58, {
    fill: '#0B1820', top: '#11242D', border: col.ui_dim, radius: 16, border_width: 1, fill_alpha: 0.62, border_alpha: 0.22,
  }), 460, 58);
  ui('pill_on.png', T.makeRoundedPanel(460, 58, {
    fill: '#262A27', top: '#3D3A2E', border: col.ui_gold, radius: 16, border_width: 1.8,
    fill_alpha: 0.94, border_alpha: 0.95, glow: col.ui_gold, glow_alpha: 0.34,
  }), 460, 58);
  ui('panel.png', T.makeRoundedPanel(580, 360, {
    fill: '#0A141C', top: '#12232D', border: col.ui_gold, radius: 22, border_width: 1.6,
    fill_alpha: 0.975, border_alpha: 0.55, glow: col.ui_gold, glow_alpha: 0.035, sheen: 0.5,
  }), 580, 360);
  ui('help_panel.png', T.makeRoundedPanel(900, 596, {
    fill: '#09131B', top: '#10222B', border: col.ui_teal, radius: 22, border_width: 1.5,
    fill_alpha: 0.975, border_alpha: 0.45, glow: col.ui_teal, glow_alpha: 0.025, sheen: 0.5,
  }), 900, 596);
  ui('power_frame.png', T.makePowerFrame(280, 20), 280, 20);
  ui('power_panel.png', T.makeRoundedPanel(340, 68, {
    fill: '#0A141B', top: '#12242C', border: col.ui_teal, radius: 16, border_width: 1.2,
    fill_alpha: 0.78, border_alpha: 0.28, glow: col.ui_teal, glow_alpha: 0.06,
  }), 340, 68);
  ui('btn.png', T.makeRoundedPanel(320, 48, {
    fill: '#10232C', top: '#1A323C', border: col.ui_teal, radius: 14, border_width: 1.4,
    fill_alpha: 0.9, border_alpha: 0.45,
  }), 320, 48);
  ui('btn_hover.png', T.makeRoundedPanel(320, 48, {
    fill: '#2B2B24', top: '#433B2A', border: col.ui_gold, radius: 14, border_width: 1.8,
    fill_alpha: 0.95, border_alpha: 0.95, glow: col.ui_gold, glow_alpha: 0.3,
  }), 320, 48);
  ui('toast.png', T.makeRoundedPanel(520, 50, {
    fill: '#0A141B', top: '#12242C', border: col.ui_gold, radius: 14, border_width: 1.2,
    fill_alpha: 0.86, border_alpha: 0.35, glow: col.ui_gold, glow_alpha: 0.1,
  }), 520, 50);
  console.log(`textures: ${stats.length} files (${Math.round(stats.reduce((s, x) => s + x[1], 0) / 1024)} KB)`);
}

/* ---------------- 网格生成 ---------------- */
const MESH_FILES = {};
function reg(key, file, name, mesh, material) {
  writeMesh(file, name, mesh, material);
  MESH_FILES[key] = file;
  return file;
}
function genMeshes() {
  // 球：UV 球，u 沿经度，v 从北极到南极
  {
    const m = newMesh();
    addSphere(m, 0, 0, 0, R, 48, 24);
    reg('ball', 'assets/mesh/ball.mesh.json', 'ball', m, { name: 'ball', color: '#FFFFFF', roughness: 0.18, metallic: 0.0 });
  }
  // 台呢顶面
  {
    const m = newMesh();
    addFlatQuadY(m, -(HALF_L + CUSHION_T), HALF_L + CUSHION_T, -(HALF_W + CUSHION_T), HALF_W + CUSHION_T, BED_Y, 1.0);
    reg('table_cloth', 'assets/mesh/table_cloth.mesh.json', 'table_cloth', m, { name: 'cloth', color: '#FFFFFF', roughness: 0.9, metallic: 0 });
  }
  // 库边（台呢包覆的缓冲块）
  {
    const m = newMesh();
    const y0 = BED_Y, y1 = BED_Y + CUSHION_H;
    for (const sz of [-1, 1]) {
      const zc = sz * (HALF_W + CUSHION_T / 2);
      for (const [xa, xb] of [[-(HALF_L - CORNER), -SIDE], [SIDE, HALF_L - CORNER]]) {
        addBox(m, (xa + xb) / 2, (y0 + y1) / 2, zc, (xb - xa) / 2, CUSHION_H / 2, CUSHION_T / 2, 1.1);
      }
    }
    for (const sx of [-1, 1]) {
      const xc = sx * (HALF_L + CUSHION_T / 2);
      addBox(m, xc, (y0 + y1) / 2, 0, CUSHION_T / 2, CUSHION_H / 2, HALF_W - CORNER, 1.1);
    }
    reg('table_cushions', 'assets/mesh/table_cushions.mesh.json', 'table_cushions', m, { name: 'cushion', color: '#FFFFFF', roughness: 0.92, metallic: 0 });
  }
  // 木质桌体：外沿 + 围裙 + 桌腿
  {
    const m = newMesh();
    const yb = -0.02, yt = RAIL_H;
    const railDepth = WOOD_W;
    for (const sz of [-1, 1]) {
      const zc = sz * (HALF_W + CUSHION_T + railDepth / 2);
      for (const [xa, xb] of [[-(HALF_L - CORNER), -SIDE], [SIDE, HALF_L - CORNER]]) {
        addBox(m, (xa + xb) / 2, (yb + yt) / 2, zc, (xb - xa) / 2, (yt - yb) / 2, railDepth / 2, 0.85);
      }
    }
    for (const sx of [-1, 1]) {
      const xc = sx * (HALF_L + CUSHION_T + railDepth / 2);
      addBox(m, xc, (yb + yt) / 2, 0, railDepth / 2, (yt - yb) / 2, HALF_W - CORNER, 0.85);
    }
    // 围裙（桌面下柜体）
    addBox(m, 0, (APRON_TOP + APRON_BOTTOM) / 2, 0, APRON_X, (APRON_TOP - APRON_BOTTOM) / 2, APRON_Z, 0.8);
    // 四腿
    const legInset = 0.075;
    const lx = APRON_X - legInset - tb.leg_size / 2, lz = APRON_Z - legInset - tb.leg_size / 2;
    const legTop = APRON_TOP + 0.02, legBottom = tb.floor_y;
    for (const sx of [-1, 1]) for (const sz of [-1, 1]) {
      addBox(m, sx * lx, (legTop + legBottom) / 2, sz * lz, tb.leg_size / 2, (legTop - legBottom) / 2, tb.leg_size / 2, 0.9);
    }
    reg('table_wood', 'assets/mesh/table_wood.mesh.json', 'table_wood', m, { name: 'wood', color: '#FFFFFF', roughness: 0.42, metallic: 0.0 });
  }
  // 袋口黑盘 + 金属袋圈
  {
    const mp = newMesh(), mr = newMesh();
    for (const p of POCKETS) {
      addFlatDiscY(mp, p.x, BED_Y + 0.0015, p.z, tb.pocket_visual_radius, 44, 1);
      addTorusY(mr, p.x, BED_Y + 0.006, p.z, tb.pocket_ring_major, tb.pocket_ring_tube, 48, 10);
    }
    reg('table_pockets', 'assets/mesh/table_pockets.mesh.json', 'table_pockets', mp, { name: 'pocket', color: col.pocket, roughness: 0.95, metallic: 0 });
    reg('table_rings', 'assets/mesh/table_rings.mesh.json', 'table_rings', mr, { name: 'brass', color: col.brass, roughness: 0.32, metallic: 0.9 });
  }
  // 房间地面 / 墙面 / 招牌板
  {
    const m = newMesh();
    addFlatQuadY(m, -12, 12, -2.65, 9.0, tb.floor_y, 1 / 1.25);
    reg('room_floor', 'assets/mesh/room_floor.mesh.json', 'room_floor', m, { name: 'floor', color: '#FFFFFF', roughness: 0.55, metallic: 0 });
    const mw = newMesh();
    addQuadFacingZ(mw, -12, 12, tb.floor_y, 2.9, -2.6, 0, 24, 0, 3.68 / 1.4);
    reg('room_wall', 'assets/mesh/room_wall.mesh.json', 'room_wall', mw, { name: 'wall', color: '#FFFFFF', roughness: 0.85, metallic: 0 });
    const ms = newMesh();
    addQuadFacingZ(ms, -1.55, 1.55, 1.36, 2.10, -2.585, 0, 1, 0, 1);
    reg('room_sign', 'assets/mesh/room_sign.mesh.json', 'room_sign', ms, { name: 'sign', color: '#FFFFFF', roughness: 0.6, metallic: 0 });
    // 左右端墙（杆后视角的远景围合）+ 端墙霓虹招牌
    const mwx = newMesh();
    const wallX = 4.8;
    addQuadFacingX(mwx, wallX, -2.6, 5.5, tb.floor_y, 2.9, -1, 1 / 1.4, 1 / 1.4);
    addQuadFacingX(mwx, -wallX, -2.6, 5.5, tb.floor_y, 2.9, 1, 1 / 1.4, 1 / 1.4);
    reg('room_wall_x', 'assets/mesh/room_wall_x.mesh.json', 'room_wall_x', mwx, { name: 'wall', color: '#FFFFFF', roughness: 0.85, metallic: 0 });
    const msx = newMesh();
    addQuadFacingX(msx, wallX - 0.012, -1.25, 1.25, 0.30, 0.92, -1, 1 / 2.5, 1 / 0.62);
    addQuadFacingX(msx, -wallX + 0.012, -1.25, 1.25, 0.30, 0.92, 1, 1 / 2.5, 1 / 0.62);
    reg('room_sign_x', 'assets/mesh/room_sign_x.mesh.json', 'room_sign_x', msx, { name: 'sign', color: '#FFFFFF', roughness: 0.6, metallic: 0 });
  }
  // 吊灯：灯罩 + 吊杆 + 灯泡球
  {
    const m = newMesh();
    const xs = [-0.8, 0, 0.8];
    for (const x of xs) {
      addConeShellY(m, x, 1.48, 1.31, 0.045, 0.15, 30);
      addCylinderY(m, x, 1.31, 1.47, 0.055, 24);  // 灯罩顶部封口
      addCylinderY(m, x, 1.48, 2.75, 0.006, 8);   // 吊杆
      addCylinderY(m, x, 1.46, 1.50, 0.05, 20);   // 顶部金属座
    }
    reg('lamp_shades', 'assets/mesh/lamp_shades.mesh.json', 'lamp_shades', m, { name: 'lamp_metal', color: '#1B2428', roughness: 0.3, metallic: 0.85, side: 2 });
    const mb = newMesh();
    for (const x of xs) addSphere(mb, x, 1.30, 0, 0.036, 16, 10);
    reg('lamp_bulbs', 'assets/mesh/lamp_bulbs.mesh.json', 'lamp_bulbs', mb, { name: 'bulb', color: '#FFD08A', roughness: 0.4, metallic: 0 });
  }
  // 球杆：4 段（皮头 / 先角 / 枫木杆身 / 握把），局部 +Z 朝杆头，杆头在 z=0
  {
    const parts = [
      ['cue_tip', -0.026, 0.0, 0.0062, 0.0070, '#2F5FA8', 0.5, 0],
      ['cue_ferrule', -0.075, -0.026, 0.0070, 0.0073, '#EDE6D2', 0.35, 0],
      ['cue_shaft', -1.25, -0.075, 0.0073, 0.0130, '#D8B27C', 0.32, 0],
      ['cue_grip', -1.5, -1.25, 0.0132, 0.0152, '#241A16', 0.45, 0],
    ];
    for (const [name, z0, z1, r0, r1, color, rough, metal] of parts) {
      const m = newMesh();
      addTaperedCylinderZ(m, z0, z1, r0, r1, 24, true, true);
      reg(name, `assets/mesh/${name}.mesh.json`, name, m, { name, color, roughness: rough, metallic: metal });
    }
  }
  // 瞄准环：单位主半径的扁平圆环（节点按目标半径缩放）
  {
    const m = newMesh();
    addTorusY(m, 0, 0, 0, 1.0, 0.045, 48, 8);
    reg('ring', 'assets/mesh/ring.mesh.json', 'ring', m, { name: 'ring', color: '#FFE2A6', roughness: 0.7, metallic: 0 });
  }
  // 目标球预测方向的小方块/小球复用 ball.mesh.json（脚本缩放）
  console.log(`meshes: ${Object.keys(MESH_FILES).length} files`);
}

/* ---------------- 场景构建 ---------------- */
const FONT = '../../scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf';

function vec3(x, y, z) { return { x: r5(x), y: r5(y), z: r5(z) }; }
function col3(arr) { return { r: r4(arr[0]), g: r4(arr[1]), b: r4(arr[2]), a: 1 }; }
function compTransform(pos = [0, 0, 0], rot = [0, 0, 0], scale = [1, 1, 1]) {
  return { type: 'scene.Transform3D', local: { position: vec3(...pos), rotation: vec3(...rot), scale: vec3(...scale) } };
}
function compPbr(o) {
  const c = o.color ? linHex(o.color) : [1, 1, 1];
  const e = o.emissive ? linHex(o.emissive) : [0, 0, 0];
  const out = {
    type: 'asset.PbrMaterial',
    base_color: { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a: 1.0 },
    metallic: o.metallic ?? 0.0,
    roughness: o.roughness ?? 0.6,
    side: o.side ?? 0,
    alpha_mode: o.alpha_mode ?? 0,
    opacity: o.opacity ?? 1.0,
    emissive: { x: r4(e[0]), y: r4(e[1]), z: r4(e[2]) },
    emissive_intensity: o.emissive_intensity ?? 1.0,
    env_intensity: o.env_intensity ?? 1.0,
  };
  if (o.texture) out.base_color_texture = o.texture;
  if (o.shading_model !== undefined) out.shading_model = o.shading_model;
  if (o.clearcoat) { out.clearcoat = o.clearcoat; out.clearcoat_roughness = o.clearcoat_roughness ?? 0.06; }
  if (o.uv_scale) out.uv_scale = { x: o.uv_scale[0], y: o.uv_scale[1] };
  return out;
}
function compMesh(meshPath, cast = true, receive = true) {
  return { type: 'render.MeshRenderer', mesh_path: meshPath, cast_shadow: cast ? 1 : 0, receive_shadow: receive };
}
function node(name, components, children) {
  const n = { name, components };
  if (children && children.length) n.children = children;
  return n;
}
function meshNode(name, meshPath, pbr, opts = {}) {
  return node(name, [
    compTransform(opts.pos || [0, 0, 0], opts.rot || [0, 0, 0], opts.scale || [1, 1, 1]),
    compMesh(meshPath, opts.cast ?? true, opts.receive ?? true),
    compPbr(pbr),
  ]);
}

function lightComponents(type, o) {
  const c = linHex(o.color);
  // 用占位键生成重复的 "type" 键（render.Light 的组件 type 与 LightType 数值 type）
  return [
    { type: 'render.Light', __light_type__: type, intensity: o.intensity, color: { r: r4(c[0]), g: r4(c[1]), b: r4(c[2]), a: 1 }, range: o.range ?? 10.0,
      inner_angle: o.inner_angle ?? 20.0, outer_angle: o.outer_angle ?? 30.0, shadow_mode: o.shadow_mode ?? 0,
      shadow_bias: o.shadow_bias ?? 0.001, shadow_distance: o.shadow_distance ?? 50.0, shadow_cascades: o.shadow_cascades ?? 1,
      shadow_resolution: o.shadow_resolution ?? 1024, shadow_normal_bias: o.shadow_normal_bias ?? 0.02, shadow_fade_distance: o.shadow_fade_distance ?? 0.15 },
  ];
}

function buildLighting() {
  const out = [];
  out.push(node('key_light', [
    compTransform([0, 0, 0], [-0.9, 1.3, 0]),
    ...lightComponents(0, { color: '#FFD9A8', intensity: 2.3, shadow_mode: 2, shadow_distance: 9.0, shadow_bias: 0.0007,
      shadow_resolution: 2048, shadow_normal_bias: 0.02, shadow_cascades: 1 }),
  ]));
  out.push(node('fill_light', [
    compTransform([0, 0, 0], [0.55, 2.35, 0]),
    ...lightComponents(0, { color: '#8FC7DF', intensity: 0.22, shadow_mode: 0 }),
  ]));
  for (let i = 0; i < 3; ++i) {
    const x = [-0.8, 0, 0.8][i];
    out.push(node('lamp_light_' + i, [
      compTransform([x, 1.24, 0]),
      ...lightComponents(1, { color: '#FFC783', intensity: 0.85, range: 3.2, shadow_mode: 0 }),
    ]));
  }
  return out;
}

function buildRoom() {
  return [
    meshNode('room_floor', MESH_FILES.room_floor, { texture: 'assets/tex/floor.png', roughness: 0.52, env_intensity: 0.65, side: 0 }, { cast: false, receive: true }),
    meshNode('room_wall', MESH_FILES.room_wall, { texture: 'assets/tex/wall.png', roughness: 0.88, env_intensity: 0.55, side: 0 }, { cast: false, receive: true }),
    meshNode('room_wall_x', MESH_FILES.room_wall_x, { texture: 'assets/tex/wall.png', roughness: 0.88, env_intensity: 0.55, side: 0 }, { cast: false, receive: true }),
    meshNode('room_sign', MESH_FILES.room_sign, { texture: 'assets/tex/sign.png', roughness: 0.55, side: 0, shading_model: 2, env_intensity: 0.0 }, { cast: false, receive: false }),
    meshNode('room_sign_x', MESH_FILES.room_sign_x, { texture: 'assets/tex/sign.png', roughness: 0.55, side: 0, shading_model: 2, env_intensity: 0.0 }, { cast: false, receive: false }),
  ];
}

function buildTable() {
  return [
    meshNode('table_cloth', MESH_FILES.table_cloth, { texture: 'assets/tex/cloth.png', roughness: 0.94, env_intensity: 0.55, side: 0 }, { cast: false, receive: true }),
    meshNode('table_cushions', MESH_FILES.table_cushions, { texture: 'assets/tex/cloth.png', roughness: 0.92, env_intensity: 0.55, side: 0 }, { cast: false, receive: true }),
    meshNode('table_wood', MESH_FILES.table_wood, { texture: 'assets/tex/wood.png', roughness: 0.4, env_intensity: 0.8, side: 0 }, { cast: true, receive: true }),
    meshNode('table_pockets', MESH_FILES.table_pockets, { color: col.pocket, roughness: 0.96, env_intensity: 0.2, side: 0 }, { cast: false, receive: false }),
    meshNode('table_rings', MESH_FILES.table_rings, { color: col.brass, metallic: 0.9, roughness: 0.32, env_intensity: 1.1, side: 0 }, { cast: false, receive: true }),
  ];
}

function buildLamps() {
  return [
    meshNode('lamp_shades', MESH_FILES.lamp_shades, { color: '#1B2428', metallic: 0.85, roughness: 0.3, env_intensity: 0.9, side: 2 }, { cast: false, receive: false }),
    meshNode('lamp_bulbs', MESH_FILES.lamp_bulbs, { shading_model: 2, color: '#FFD08A', roughness: 0.4, side: 0, env_intensity: 0.0 }, { cast: false, receive: false }),
  ];
}

function ballNode(num, physics) {
  const info = CFG.balls.find((b) => b.number === num);
  const pos = BALL_POS[num];
  const comps = [
    compTransform([pos.x, REST_Y, pos.z]),
    compMesh(MESH_FILES.ball, true, true),
    compPbr({
      texture: `assets/tex/ball_${num}.png`, roughness: 0.16, metallic: 0.0, env_intensity: 1.25, side: 0,
      clearcoat: 0.72, clearcoat_roughness: 0.055, shading_model: 1,
    }),
  ];
  if (physics) {
    comps.push({
      type: 'physics.RigidBody3D', body_type: 2, mass: ph.ball_mass, linear_damping: ph.ball_linear_damping,
      angular_damping: ph.ball_angular_damping, gravity_scale: 1.0, ccd_enabled: true, can_sleep: true,
    });
    comps.push({
      type: 'physics.Collider3D', shape_type: 0, radius: R, density: 1.0, friction: ph.ball_friction,
      restitution: ph.ball_restitution, is_sensor: false, collision_layer: 1, collision_mask: 4294967295,
    });
  }
  return node(`ball_${num}`, comps);
}

function cueNode(initialDir = [1, 0]) {
  const pos = BALL_POS[0];
  const dirLen = Math.hypot(initialDir[0], initialDir[1]);
  const dx = initialDir[0] / dirLen, dz = initialDir[1] / dirLen;
  const dist = R + shot.cue_rest_gap + shot.cue_pull_min;
  const rootPos = [pos.x - dx * dist, REST_Y, pos.z - dz * dist];
  const yaw = Math.atan2(dx, dz);
  const child = (name, meshPath, color, rough, metal) => meshNode(name, meshPath, { color, roughness: rough, metallic: metal, env_intensity: 0.9, side: 0 }, { cast: true, receive: false });
  return node('cue', [
    compTransform(rootPos, [shot.cue_tilt, yaw, 0]),
  ], [
    child('cue_grip', MESH_FILES.cue_grip, '#241A16', 0.45, 0.0),
    child('cue_shaft', MESH_FILES.cue_shaft, '#D8B27C', 0.32, 0.0),
    child('cue_ferrule', MESH_FILES.cue_ferrule, '#EDE6D2', 0.35, 0.0),
    child('cue_tip', MESH_FILES.cue_tip, '#2F5FA8', 0.5, 0.0),
  ]);
}

function railColliders() {
  const out = [];
  let idx = 0;
  const yc = BED_Y + tb.rail_collider_height / 2;
  for (const sz of [-1, 1]) {
    for (const [xa, xb] of [[-(HALF_L - CORNER), -SIDE], [SIDE, HALF_L - CORNER]]) {
      out.push(node('rail_' + idx++, [
        compTransform([(xa + xb) / 2, yc, sz * (HALF_W + tb.rail_collider_thickness / 2)]),
        { type: 'physics.RigidBody3D', body_type: 0 },
        { type: 'physics.Collider3D', shape_type: 1, friction: ph.rail_friction, restitution: ph.rail_restitution,
          half_extents: vec3((xb - xa) / 2, tb.rail_collider_height / 2, tb.rail_collider_thickness / 2) },
      ]));
    }
  }
  for (const sx of [-1, 1]) {
    out.push(node('rail_' + idx++, [
      compTransform([sx * (HALF_L + tb.rail_collider_thickness / 2), yc, 0]),
      { type: 'physics.RigidBody3D', body_type: 0 },
      { type: 'physics.Collider3D', shape_type: 1, friction: ph.rail_friction, restitution: ph.rail_restitution,
        half_extents: vec3(tb.rail_collider_thickness / 2, tb.rail_collider_height / 2, HALF_W - CORNER) },
    ]));
  }
  // 球床（顶面 y=BED_Y）
  out.push(node('bed', [
    compTransform([0, BED_Y - 0.05, 0]),
    { type: 'physics.RigidBody3D', body_type: 0 },
    { type: 'physics.Collider3D', shape_type: 1, friction: ph.bed_friction, restitution: ph.bed_restitution,
      half_extents: vec3(APRON_X + 0.4, 0.05, APRON_Z + 0.4) },
  ]));
  // 外围安全墙（袋口弹回，不参与规则）
  const outT = ph.outer_wall_size;
  for (const [nx, nz, hx, hz] of [[1, 0, outT / 2, APRON_Z + outT], [-1, 0, outT / 2, APRON_Z + outT], [0, 1, APRON_X + outT, outT / 2], [0, -1, APRON_X + outT, outT / 2]]) {
    out.push(node('outer_wall_' + out.length, [
      compTransform([nx * (APRON_X + outT / 2), 0.12, nz * (APRON_Z + outT / 2)]),
      { type: 'physics.RigidBody3D', body_type: 0 },
      { type: 'physics.Collider3D', shape_type: 1, friction: 0.1, restitution: 0.2, half_extents: vec3(hx, 0.3, hz) },
    ]));
  }
  return out;
}

function guideNodes() {
  const out = [];
  const total = tb.guide_dots + tb.guide_bounce_dots;
  for (let i = 0; i < total; ++i) {
    out.push(node('guide_dot_' + i, [
      compTransform([0, -5, 0], [0, 0, 0], [0.2, 0.2, 0.2]),
      compMesh(MESH_FILES.ball, false, false),
      compPbr({ shading_model: 2, color: i < tb.guide_dots ? '#FFE3A8' : '#8FE8DD', roughness: 0.8, side: 0, env_intensity: 0 }),
    ]));
  }
  for (const [name, color] of [['ghost_ring', '#FFE3A8'], ['cue_ring', '#7DE0D1'], ['target_ring', '#FFB86B']]) {
    out.push(node(name, [
      compTransform([0, -5, 0], [0, 0, 0], [R, 0.5, R]),
      compMesh(MESH_FILES.ring, false, false),
      compPbr({ shading_model: 2, color, roughness: 0.8, side: 0, env_intensity: 0, alpha_mode: 2, opacity: 0.82 }),
    ]));
  }
  return out;
}

function cameraNode(pos, fov, near, far) {
  return node('camera', [
    compTransform(pos, [0, 0, 0]),
    { type: 'render.Camera3D', fov_y: fov, near, far, orbit_controls: false, clear_mode: 1, clear_color: linColor(col.clear),
      exposure: 1.0, active: true, priority: 0, small_feature_cull_px: 0.0, occlusion_culling: false },
  ]);
}

function sceneHeader(title, script, extra) {
  const env = linHex(col.env);
  return {
    title, script, width: CFG.meta.width, height: CFG.meta.height, views: 1, seed: CFG.meta.seed,
    env_color: { r: 0.16, g: 0.20, b: 0.26, a: 1.0 },
    env_intensity: 0.38,
    env_sky_color: { r: 0.36, g: 0.33, b: 0.28, a: 1.0 },
    env_ground_color: { r: 0.06, g: 0.045, b: 0.035, a: 1.0 },
    env_highlight: 0.9,
    msaa_samples: 4,
    gravity_3d: { x: 0.0, y: ph.gravity_y, z: 0.0 },
    ...extra,
  };
}

function stringifyScene(doc) {
  // 占位键 __light_type__ 还原为重复的 "type" 键（场景与 prefab 共用，render.Light 需要）
  return JSON.stringify(doc, null, 1).replace(/"__light_type__":/g, '"type":') + '\n';
}

function prefabNode(name, source) {
  // prefab 壳：带 identity Transform3D，便于整体摆放/显隐，同时让子节点 3D 世界矩阵有统一父节点。
  return node(name, [
    compTransform([0, 0, 0], [0, 0, 0], [1, 1, 1]),
    { type: 'scn.PrefabInstance', source },
  ]);
}

function writePrefab(rel, name, entities) {
  // prefab 是纯数据子树（无脚本/无独立 VM）：与 .scn 共用同一套节点/组件 JSON 与重复键处理。
  const file = path.join(ROOT, rel);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, stringifyScene({ name, entities }));
  return entities.length;
}

function genPrefabs() {
  const roomCount = writePrefab('prefabs/club_room.prefab.json', 'club_room', [
    ...buildLighting(),
    ...buildRoom(),
    ...buildLamps(),
  ]);
  const tableCount = writePrefab('prefabs/pool_table_visual.prefab.json', 'pool_table_visual', [
    ...buildTable(),
  ]);
  console.log(`prefabs: club_room(${roomCount} roots), pool_table_visual(${tableCount} roots)`);
}

function genScenes() {
  // 共享静态环境只在这里引用一次；脚本按名查找的 camera/cue/ball_*/guide_*/环、
  // 以及玩法专属的 bed/rail_* 碰撞体与物理球继续留在对应根场景中（不需要 prefab 覆盖/变体）。
  const game = sceneHeader('billiards_game', 'scripts/game.js', {});
  game.entities = [
    cameraNode([0, 2.30, 2.30], 39.0, 0.05, 60.0),
    prefabNode('club_room', 'prefabs/club_room.prefab.json'),
    prefabNode('pool_table_visual', 'prefabs/pool_table_visual.prefab.json'),
    ...railColliders(),
    ...CFG.balls.map((b) => ballNode(b.number, true)),
    cueNode([1, 0]),
    ...guideNodes(),
  ];
  fs.writeFileSync(path.join(ROOT, 'game.scn'), stringifyScene(game));

  const menu = sceneHeader('billiards_menu', 'scripts/menu.js', {});
  menu.entities = [
    cameraNode([1.5, 2.0, 4.8], 41.0, 0.05, 60.0),
    prefabNode('club_room', 'prefabs/club_room.prefab.json'),
    prefabNode('pool_table_visual', 'prefabs/pool_table_visual.prefab.json'),
    ...CFG.balls.map((b) => ballNode(b.number, false)),
    cueNode([1, 0]),
  ];
  fs.writeFileSync(path.join(ROOT, 'menu.scn'), stringifyScene(menu));
  console.log('scenes: game.scn, menu.scn');
}

/* ---------------- 运行时配置（scripts/gen/config.js） ---------------- */
function genRuntimeConfig() {
  const balls = CFG.balls.map((b) => ({
    number: b.number, kind: b.kind, hex: b.color,
    srgb: T.hexRGB(b.color).map(r4),
    linear: linHex(b.color).map(r4),
  }));
  const colors = {};
  for (const [k, v] of Object.entries(col)) colors[k] = { hex: v, srgb: T.hexRGB(v).map(r4), linear: linHex(v).map(r4) };
  const doc = {
    META: CFG.meta, TABLE: tb, PHYSICS: ph, SHOT: shot, AI: ai, RULES: CFG.rules,
    RACK: CFG.rack, BALLS: balls, COLORS: colors, POCKETS, DERIVED, RACK_POS: BALL_POS,
    ASSETS: {
      ballTex: (n) => `assets/tex/ball_${n}.png`,
      panel: 'assets/tex/ui/panel.png', helpPanel: 'assets/tex/ui/help_panel.png',
      hudBar: 'assets/tex/ui/hud_bar.png', cardOff: 'assets/tex/ui/card_off.png', cardOn: 'assets/tex/ui/card_on.png',
      pillOff: 'assets/tex/ui/pill_off.png', pillOn: 'assets/tex/ui/pill_on.png',
      menuGradient: 'assets/tex/ui/menu_gradient.png', vignette: 'assets/tex/ui/vignette.png',
      powerFrame: 'assets/tex/ui/power_frame.png', powerPanel: 'assets/tex/ui/power_panel.png',
      btn: 'assets/tex/ui/btn.png', btnHover: 'assets/tex/ui/btn_hover.png',
      toast: 'assets/tex/ui/toast.png',
      font: FONT, ringMesh: MESH_FILES.ring, ballMesh: MESH_FILES.ball,
    },
  };
  let s = '/* 自动生成：node tools/gen_assets.mjs（源：config/table.json）—— 不要手改。 */\n';
  for (const [k, v] of Object.entries(doc)) {
    if (k === 'ASSETS') {
      s += `export const ASSETS = {\n`;
      for (const [ak, av] of Object.entries(v)) {
        s += typeof av === 'function' ? `  ${ak}: ${av.toString()},\n` : `  ${ak}: ${JSON.stringify(av)},\n`;
      }
      s += '};\n';
    } else {
      s += `export const ${k} = ${JSON.stringify(v, null, 2)};\n`;
    }
  }
  fs.mkdirSync(path.join(ROOT, 'scripts', 'gen'), { recursive: true });
  fs.writeFileSync(path.join(ROOT, 'scripts', 'gen', 'config.js'), s);
  console.log('config: scripts/gen/config.js');
}

/* ---------------- 入口 ---------------- */
if (process.argv[1] === url.fileURLToPath(import.meta.url)) {
  fs.mkdirSync(path.join(ROOT, 'assets'), { recursive: true });
  genTextures();
  genMeshes();
  genPrefabs();
  genScenes();
  genRuntimeConfig();
  console.log(`billiards assets generated: table=${L}x${W} R=${R} pockets=${POCKETS.length} balls=${CFG.balls.length}`);
}
