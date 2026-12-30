/* Runtime procedural mesh toolkit.
 *
 * Models are built from code + parameters while the scene starts. The only
 * bridge to the GPU is the engine's `mesh_upload` host call; nothing here reads
 * a prebuilt mesh/model asset. Vertex format = 12 floats (pos3 normal3 tangent4 uv2).
 */
import {
  TAU, clamp, lerp, makeRng, rotVec, vadd, vsub, vmul, vdot, vcross, vlen, vnorm, vlerp, xf, IDENTITY,
  fbm2,
} from './mathx.js';

export class MB {
  constructor() {
    this.v = [];   /* 12 floats / vertex */
    this.i = [];   /* uint32 indices */
  }
  get count() { return this.v.length / 12; }
  get triangles() { return this.i.length / 3; }
  get empty() { return this.i.length === 0; }

  vert(p, n, uv) {
    const i = this.v.length / 12;
    this.v.push(p[0], p[1], p[2], n[0], n[1], n[2], 1, 0, 0, 1, uv[0], uv[1]);
    return i;
  }
  tri(a, b, c) {
    if (a !== b && b !== c && a !== c) this.i.push(a, b, c);
  }
  quad(a, b, c, d) { this.tri(a, b, c); this.tri(a, c, d); }

  /* Merge another builder through pos/rot/scale. */
  append(other, t = IDENTITY) {
    if (!other || other.empty) return this;
    const base = this.count;
    const p0 = t.pos || [0, 0, 0];
    const r0 = t.rot || [0, 0, 0];
    const sc = t.scale === undefined ? [1, 1, 1]
      : (typeof t.scale === 'number' ? [t.scale, t.scale, t.scale] : t.scale);
    const det = sc[0] * sc[1] * sc[2];
    const flip = det < 0;
    const inv = [1 / (Math.abs(sc[0]) > 1e-9 ? sc[0] : 1e-9),
                 1 / (Math.abs(sc[1]) > 1e-9 ? sc[1] : 1e-9),
                 1 / (Math.abs(sc[2]) > 1e-9 ? sc[2] : 1e-9)];
    const tv = other.v;
    for (let k = 0; k < other.count; k++) {
      const o = k * 12;
      let px = tv[o] * sc[0], py = tv[o + 1] * sc[1], pz = tv[o + 2] * sc[2];
      let nx = tv[o + 3] * inv[0], ny = tv[o + 4] * inv[1], nz = tv[o + 5] * inv[2];
      let p = rotVec(px, py, pz, r0[0], r0[1], r0[2]);
      let n = rotVec(nx, ny, nz, r0[0], r0[1], r0[2]);
      const nl = vlen(n);
      if (nl > 1e-9) n = [n[0] / nl, n[1] / nl, n[2] / nl]; else n = [0, 1, 0];
      if (flip) n = [-n[0], -n[1], -n[2]];
      this.v.push(p[0] + p0[0], p[1] + p0[1], p[2] + p0[2],
        n[0], n[1], n[2], 1, 0, 0, 1, tv[o + 10], tv[o + 11]);
    }
    const oi = other.i;
    for (let k = 0; k < oi.length; k += 3) {
      const a = oi[k] + base, b = oi[k + 1] + base, c = oi[k + 2] + base;
      if (flip) this.i.push(a, c, b); else this.i.push(a, b, c);
    }
    return this;
  }

  bounds() {
    const mn = [1e30, 1e30, 1e30], mx = [-1e30, -1e30, -1e30];
    for (let k = 0; k < this.v.length; k += 12) {
      for (let a = 0; a < 3; a++) {
        if (this.v[k + a] < mn[a]) mn[a] = this.v[k + a];
        if (this.v[k + a] > mx[a]) mx[a] = this.v[k + a];
      }
    }
    return { min: mn, max: mx };
  }
}

/* A multi-material object kit: local-space builders keyed by material name. */
export class Kit {
  constructor() { this.parts = new Map(); }
  part(mat) {
    let b = this.parts.get(mat);
    if (!b) { b = new MB(); this.parts.set(mat, b); }
    return b;
  }
  merge(kit, t = IDENTITY) {
    for (const [mat, b] of kit.parts) this.part(mat).append(b, t);
    return this;
  }
}

function planarUV(p, n, k, off) {
  const ax = Math.abs(n[0]), ay = Math.abs(n[1]), az = Math.abs(n[2]);
  let u, v;
  if (ay >= ax && ay >= az) { u = p[0]; v = p[2]; }
  else if (ax >= az) { u = p[2]; v = p[1]; }
  else { u = p[0]; v = p[1]; }
  return [u * k + (off ? off[0] : 0), v * k + (off ? off[1] : 0)];
}

/* Convex planar polygon with a known outward normal/hint. Winding is fixed automatically. */
export function addPoly(mb, pts, n, uvs) {
  const m = pts.length;
  if (m < 3) return;
  let gn = [0, 0, 0];
  for (let i = 0; i < m; i++) {
    const a = pts[i], b = pts[(i + 1) % m];
    gn[0] += (a[1] - b[1]) * (a[2] + b[2]);
    gn[1] += (a[2] - b[2]) * (a[0] + b[0]);
    gn[2] += (a[0] - b[0]) * (a[1] + b[1]);
  }
  if (gn[0] * n[0] + gn[1] * n[1] + gn[2] * n[2] < 0) {
    pts = pts.slice().reverse();
    if (uvs) uvs = uvs.slice().reverse();
  }
  const base = mb.count;
  for (let i = 0; i < m; i++) {
    const uv = uvs ? uvs[i] : [0, 0];
    mb.vert(pts[i], n, uv);
  }
  for (let i = 1; i < m - 1; i++) mb.tri(base, base + i, base + i + 1);
}

/* Quad with per-vertex normals (smooth surfaces). Winding auto-matched to normals. */
export function addQuadSmooth(mb, p, n, uv) {
  const av = [0, 0, 0];
  for (let k = 0; k < 4; k++) { av[0] += n[k][0]; av[1] += n[k][1]; av[2] += n[k][2]; }
  const g = vcross(vsub(p[1], p[0]), vsub(p[3], p[0]));
  let P = p, N = n, U = uv;
  if (vdot(g, av) < 0) { P = [p[0], p[3], p[2], p[1]]; N = [n[0], n[3], n[2], n[1]]; U = [uv[0], uv[3], uv[2], uv[1]]; }
  const a = mb.vert(P[0], N[0], U[0]);
  const b = mb.vert(P[1], N[1], U[1]);
  const c = mb.vert(P[2], N[2], U[2]);
  const d = mb.vert(P[3], N[3], U[3]);
  mb.quad(a, b, c, d);
}

function mapUV(uv, rect) {
  if (!rect) return uv;
  return [lerp(rect[0], rect[2], uv[0]), lerp(rect[1], rect[3], uv[1])];
}
function localUVRect(i, rect) {
  const u = [0, 1, 1, 0][i], v = [0, 0, 1, 1][i];
  return mapUV([u, v], rect);
}

/* ------------------------------------------------------------------ boxes */
export function addBox(mb, cx, cy, cz, sx, sy, sz, opts = {}) {
  const hx = sx * 0.5, hy = sy * 0.5, hz = sz * 0.5;
  const rot = opts.rot || [0, 0, 0];
  const tile = opts.uvTile || 1;
  const k = 1 / tile;
  const rect = opts.uvRect || null;
  const mask = opts.faces === undefined ? 63 : opts.faces;
  const off = opts.uvOff || [0, 0];
  /* local corners + faces: [4 points, normal, 4 planar uv coords] */
  const faces = [
    { n: [0, 0, 1], p: [[-hx, -hy, hz], [hx, -hy, hz], [hx, hy, hz], [-hx, hy, hz]], uv: [[-hx, -hy], [hx, -hy], [hx, hy], [-hx, hy]] },
    { n: [0, 0, -1], p: [[hx, -hy, -hz], [-hx, -hy, -hz], [-hx, hy, -hz], [hx, hy, -hz]], uv: [[hx, -hy], [-hx, -hy], [-hx, hy], [hx, hy]] },
    { n: [1, 0, 0], p: [[hx, -hy, hz], [hx, -hy, -hz], [hx, hy, -hz], [hx, hy, hz]], uv: [[hz, -hy], [-hz, -hy], [-hz, hy], [hz, hy]] },
    { n: [-1, 0, 0], p: [[-hx, -hy, -hz], [-hx, -hy, hz], [-hx, hy, hz], [-hx, hy, -hz]], uv: [[-hz, -hy], [hz, -hy], [hz, hy], [-hz, hy]] },
    { n: [0, 1, 0], p: [[-hx, hy, hz], [hx, hy, hz], [hx, hy, -hz], [-hx, hy, -hz]], uv: [[-hx, -hz], [hx, -hz], [hx, hz], [-hx, hz]] },
    { n: [0, -1, 0], p: [[-hx, -hy, -hz], [hx, -hy, -hz], [hx, -hy, hz], [-hx, -hy, hz]], uv: [[-hx, hz], [hx, hz], [hx, -hz], [-hx, -hz]] },
  ];
  for (let f = 0; f < 6; f++) {
    if (!(mask & (1 << f))) continue;
    const F = faces[f];
    const n = rotVec(F.n[0], F.n[1], F.n[2], rot[0], rot[1], rot[2]);
    const pts = F.p.map((q) => {
      const r = rotVec(q[0], q[1], q[2], rot[0], rot[1], rot[2]);
      return [r[0] + cx, r[1] + cy, r[2] + cz];
    });
    const uvs = rect ? F.uv.map((_, i) => localUVRect(i, rect))
      : F.uv.map((q) => [q[0] * k + off[0], q[1] * k + off[1]]);
    addPoly(mb, pts, n, uvs);
  }
}

/* Flat beveled block: chamfered edges / corners; ideal for bricks, packs, crates. */
export function addBevelBox(mb, cx, cy, cz, sx, sy, sz, opts = {}) {
  const h = [sx * 0.5, sy * 0.5, sz * 0.5];
  const r = Math.min(opts.bevel === undefined ? 0.06 : opts.bevel, h[0] * 0.45, h[1] * 0.45, h[2] * 0.45);
  const rot = opts.rot || [0, 0, 0];
  const tile = opts.uvTile || 1;
  const k = 1 / tile;
  const rect = opts.uvRect || null;
  const off = opts.uvOff || [0, 0];
  const V = (x, y, z) => {
    const p = rotVec(x, y, z, rot[0], rot[1], rot[2]);
    return [p[0] + cx, p[1] + cy, p[2] + cz];
  };
  const uv = (p, n) => rect ? mapUV([(p[0] + h[0]) / (2 * h[0]), (p[1] + h[1]) / (2 * h[1])], rect)
    : planarUV(p, n, k, off);

  /* six inset faces */
  for (let a = 0; a < 3; a++) {
    for (let s = -1; s <= 1; s += 2) {
      const n = [0, 0, 0]; n[a] = s;
      const b = (a + 1) % 3, c = (a + 2) % 3;
      const q = (sb, sc) => {
        const p = [0, 0, 0];
        p[a] = s * h[a]; p[b] = sb * (h[b] - r); p[c] = sc * (h[c] - r);
        return p;
      };
      const loc = [q(-1, -1), q(1, -1), q(1, 1), q(-1, 1)];
      const pts = loc.map((p) => V(p[0], p[1], p[2]));
      const nw = rotVec(n[0], n[1], n[2], rot[0], rot[1], rot[2]);
      const uvs = rect ? loc.map((_, i) => localUVRect(i, rect)) : loc.map((p) => uv(p, n));
      addPoly(mb, pts, nw, uvs);
    }
  }
  /* 12 edge chamfers */
  for (let a = 0; a < 3; a++) {
    for (let b = a + 1; b < 3; b++) {
      const c = 3 - a - b;
      for (let sa = -1; sa <= 1; sa += 2) {
        for (let sb = -1; sb <= 1; sb += 2) {
          const n = [0, 0, 0]; n[a] = sa; n[b] = sb;
          const mk = (da, db, sc) => {
            const p = [0, 0, 0];
            p[a] = sa * (h[a] - da); p[b] = sb * (h[b] - db); p[c] = sc * (h[c] - r);
            return p;
          };
          const loc = [mk(0, r, -1), mk(0, r, 1), mk(r, 0, 1), mk(r, 0, -1)];
          const pts = loc.map((p) => V(p[0], p[1], p[2]));
          const nw = vnorm(rotVec(n[0], n[1], n[2], rot[0], rot[1], rot[2]));
          const uvs = loc.map((p) => uv(p, n));
          addPoly(mb, pts, nw, uvs);
        }
      }
    }
  }
  /* 8 corner triangles */
  for (let sx = -1; sx <= 1; sx += 2) for (let sy = -1; sy <= 1; sy += 2) for (let sz = -1; sz <= 1; sz += 2) {
    const loc = [
      [sx * h[0], sy * (h[1] - r), sz * (h[2] - r)],
      [sx * (h[0] - r), sy * h[1], sz * (h[2] - r)],
      [sx * (h[0] - r), sy * (h[1] - r), sz * h[2]],
    ];
    const pts = loc.map((p) => V(p[0], p[1], p[2]));
    const nw = vnorm(rotVec(sx, sy, sz, rot[0], rot[1], rot[2]));
    const uvs = loc.map((p) => uv(p, [sx, sy, sz]));
    addPoly(mb, pts, nw, uvs);
  }
}

/* ------------------------------------------------------------------ tori / tubes */
function basisFromAxis(a) {
  const up = Math.abs(a[1]) < 0.9 ? [0, 1, 0] : [1, 0, 0];
  const u = vnorm(vcross(up, a));
  const v = vnorm(vcross(a, u));
  return [u, v];
}

export function addCylinder(mb, p0, p1, r0, r1, seg = 12, opts = {}) {
  const a = vnorm(vsub(p1, p0));
  const [u, v] = basisFromAxis(a);
  const tile = opts.uvTile || 1;
  const k = 1 / tile;
  const rows = opts.rows || 1;
  const rect = opts.uvRect || null;
  const len = vlen(vsub(p1, p0));
  const ring = (t, r) => {
    const p = vlerp(p0, p1, t);
    const out = [];
    for (let j = 0; j <= seg; j++) {
      const th = (j / seg) * TAU;
      const dir = [u[0] * Math.cos(th) + v[0] * Math.sin(th),
                   u[1] * Math.cos(th) + v[1] * Math.sin(th),
                   u[2] * Math.cos(th) + v[2] * Math.sin(th)];
      out.push({ p: [p[0] + dir[0] * r, p[1] + dir[1] * r, p[2] + dir[2] * r], n: dir, o: [p[0], p[1], p[2]] });
    }
    return out;
  };
  let prev = null;
  for (let i = 0; i <= rows; i++) {
    const t = i / rows;
    const cur = ring(t, lerp(r0, r1, t));
    if (prev) {
      for (let j = 0; j < seg; j++) {
        const P = [prev[j].p, cur[j].p, cur[j + 1].p, prev[j + 1].p];
        const N = [prev[j].n, cur[j].n, cur[j + 1].n, prev[j + 1].n];
        let U;
        if (rect) {
          U = [
            mapUV([j / seg, (i - 1) / rows], rect), mapUV([j / seg, i / rows], rect),
            mapUV([(j + 1) / seg, i / rows], rect), mapUV([(j + 1) / seg, (i - 1) / rows], rect),
          ];
        } else {
          U = [
            [j / seg * TAU * Math.max(r0, r1) * k, (i - 1) / rows * len * k],
            [j / seg * TAU * Math.max(r0, r1) * k, i / rows * len * k],
            [(j + 1) / seg * TAU * Math.max(r0, r1) * k, i / rows * len * k],
            [(j + 1) / seg * TAU * Math.max(r0, r1) * k, (i - 1) / rows * len * k],
          ];
        }
        addQuadSmooth(mb, P, N, U);
      }
    }
    prev = cur;
  }
  if (opts.caps !== false) {
    const n0 = [-a[0], -a[1], -a[2]];
    const c0 = [p0[0] - a[0] * (opts.capInset || 0), p0[1] - a[1] * (opts.capInset || 0), p0[2] - a[2] * (opts.capInset || 0)];
    const rp = [u, v];
    const ring0 = [];
    for (let j = 0; j < seg; j++) {
      const th = j / seg * TAU;
      ring0.push([c0[0] + (u[0] * Math.cos(th) + v[0] * Math.sin(th)) * r0,
                  c0[1] + (u[1] * Math.cos(th) + v[1] * Math.sin(th)) * r0,
                  c0[2] + (u[2] * Math.cos(th) + v[2] * Math.sin(th)) * r0]);
    }
    for (let j = 0; j < seg; j++) {
      const j2 = (j + 1) % seg;
      const uvc = rect ? [0.5, 0.5] : [0, 0];
      const u0 = rect ? mapUV([0.5 + 0.5 * Math.cos(j / seg * TAU), 0.5 + 0.5 * Math.sin(j / seg * TAU)], rect) : [0, 0];
      const u1 = rect ? mapUV([0.5 + 0.5 * Math.cos(j2 / seg * TAU), 0.5 + 0.5 * Math.sin(j2 / seg * TAU)], rect) : [0, 0];
      addPoly(mb, [c0, ring0[j], ring0[j2]], n0, [uvc, u0, u1]);
    }
    const c1 = p1;
    const ring1 = [];
    for (let j = 0; j < seg; j++) {
      const th = j / seg * TAU;
      ring1.push([c1[0] + (u[0] * Math.cos(th) + v[0] * Math.sin(th)) * r1,
                  c1[1] + (u[1] * Math.cos(th) + v[1] * Math.sin(th)) * r1,
                  c1[2] + (u[2] * Math.cos(th) + v[2] * Math.sin(th)) * r1]);
    }
    for (let j = 0; j < seg; j++) {
      const j2 = (j + 1) % seg;
      addPoly(mb, [c1, ring1[j], ring1[j2]], a, [rect ? [0.5, 0.5] : [0, 0], rect ? [0, 0] : [0, 0], rect ? [0, 0] : [0, 0]]);
    }
  }
}

export function addTorus(mb, center, axis, R, r, segR = 24, segr = 9, opts = {}) {
  const a = vnorm(axis);
  const [u, v] = basisFromAxis(a);
  const tile = opts.uvTile || 1;
  const k = 1 / tile;
  const rect = opts.uvRect || null;
  const grid = [];
  for (let i = 0; i <= segR; i++) {
    const th = (i / segR) * TAU;
    const dir = [u[0] * Math.cos(th) + v[0] * Math.sin(th),
                 u[1] * Math.cos(th) + v[1] * Math.sin(th),
                 u[2] * Math.cos(th) + v[2] * Math.sin(th)];
    const row = [];
    for (let j = 0; j <= segr; j++) {
      const ph = (j / segr) * TAU;
      const n = [dir[0] * Math.cos(ph) + a[0] * Math.sin(ph),
                 dir[1] * Math.cos(ph) + a[1] * Math.sin(ph),
                 dir[2] * Math.cos(ph) + a[2] * Math.sin(ph)];
      const p = [center[0] + dir[0] * (R + r * Math.cos(ph)) + a[0] * r * Math.sin(ph),
                 center[1] + dir[1] * (R + r * Math.cos(ph)) + a[1] * r * Math.sin(ph),
                 center[2] + dir[2] * (R + r * Math.cos(ph)) + a[2] * r * Math.sin(ph)];
      row.push({ p, n });
    }
    grid.push(row);
  }
  for (let i = 0; i < segR; i++) {
    for (let j = 0; j < segr; j++) {
      const A = grid[i][j], B = grid[i + 1][j], C = grid[i + 1][j + 1], D = grid[i][j + 1];
      let uvA = [i / segR, j / segr], uvB = [(i + 1) / segR, j / segr],
          uvC = [(i + 1) / segR, (j + 1) / segr], uvD = [i / segR, (j + 1) / segr];
      if (rect) { uvA = mapUV(uvA, rect); uvB = mapUV(uvB, rect); uvC = mapUV(uvC, rect); uvD = mapUV(uvD, rect); }
      else {
        uvA = [uvA[0] * TAU * R * k, uvA[1] * TAU * r * k];
        uvB = [uvB[0] * TAU * R * k, uvB[1] * TAU * r * k];
        uvC = [uvC[0] * TAU * R * k, uvC[1] * TAU * r * k];
        uvD = [uvD[0] * TAU * R * k, uvD[1] * TAU * r * k];
      }
      addQuadSmooth(mb, [A.p, B.p, C.p, D.p], [A.n, B.n, C.n, D.n], [uvA, uvB, uvC, uvD]);
    }
  }
}

export function addSphere(mb, center, rx, ry, rz, slices = 16, stacks = 10, opts = {}) {
  const rect = opts.uvRect || null;
  const tile = opts.uvTile || 1;
  const k = 1 / tile;
  const grid = [];
  for (let i = 0; i <= stacks; i++) {
    const v = i / stacks;
    const phi = v * Math.PI;
    const y = Math.cos(phi), rr = Math.sin(phi);
    const row = [];
    for (let j = 0; j <= slices; j++) {
      const u = j / slices;
      const th = u * TAU;
      const x = rr * Math.cos(th), z = rr * Math.sin(th);
      const p = [center[0] + x * rx, center[1] + y * ry, center[2] + z * rz];
      const n = vnorm([x / (rx || 1), y / (ry || 1), z / (rz || 1)]);
      row.push({ p, n, uv: rect ? mapUV([u, 1 - v], rect) : [u * TAU * Math.max(rx, rz) * k, v * Math.PI * ry * k] });
    }
    grid.push(row);
  }
  for (let i = 0; i < stacks; i++) {
    for (let j = 0; j < slices; j++) {
      const A = grid[i][j], B = grid[i][j + 1], C = grid[i + 1][j + 1], D = grid[i + 1][j];
      addQuadSmooth(mb, [A.p, B.p, C.p, D.p], [A.n, B.n, C.n, D.n], [A.uv, B.uv, C.uv, D.uv]);
    }
  }
}

/* Irregular faceted boulder / rubble chunk. */
export function addRock(mb, cx, cy, cz, rx, ry, rz, opts = {}) {
  const rng = opts.rng || makeRng(opts.seed || 7);
  const detail = opts.detail || 0;
  const rot = opts.rot || [0, 0, 0];
  const tile = opts.uvTile || 1;
  const jitter = opts.jitter === undefined ? 0.28 : opts.jitter;
  const flat = opts.flat !== false;
  const t = (1 + Math.sqrt(5)) / 2;
  let verts = [
    [-1, t, 0], [1, t, 0], [-1, -t, 0], [1, -t, 0],
    [0, -1, t], [0, 1, t], [0, -1, -t], [0, 1, -t],
    [t, 0, -1], [t, 0, 1], [-t, 0, -1], [-t, 0, 1],
  ];
  let faces = [
    [0, 11, 5], [0, 5, 1], [0, 1, 7], [0, 7, 10], [0, 10, 11],
    [1, 5, 9], [5, 11, 4], [11, 10, 2], [10, 7, 6], [7, 1, 8],
    [3, 9, 4], [3, 4, 2], [3, 2, 6], [3, 6, 8], [3, 8, 9],
    [4, 9, 5], [2, 4, 11], [6, 2, 10], [8, 6, 7], [9, 8, 1],
  ];
  const jit = verts.map(() => 1 + (rng() * 2 - 1) * jitter);
  verts = verts.map((p, i) => {
    const l = Math.sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    return [p[0] / l * jit[i], p[1] / l * jit[i], p[2] / l * jit[i]];
  });
  if (detail > 0) {
    const cache = new Map();
    const mid = (a, b) => {
      const key = a < b ? a + '_' + b : b + '_' + a;
      if (cache.has(key)) return cache.get(key);
      const p = vnorm([verts[a][0] + verts[b][0], verts[a][1] + verts[b][1], verts[a][2] + verts[b][2]]);
      const j = 1 + (rng() * 2 - 1) * jitter * 0.55;
      verts.push([p[0] * j, p[1] * j, p[2] * j]);
      cache.set(key, verts.length - 1);
      return verts.length - 1;
    };
    const nf = [];
    for (const [a, b, c] of faces) {
      const ab = mid(a, b), bc = mid(b, c), ca = mid(c, a);
      nf.push([a, ab, ca], [b, bc, ab], [c, ca, bc], [ab, bc, ca]);
    }
    faces = nf;
  }
  const k = 1 / tile;
  for (const [a, b, c] of faces) {
    let P = [a, b, c].map((i) => {
      const p = [verts[i][0] * rx, verts[i][1] * ry, verts[i][2] * rz];
      const r = rotVec(p[0], p[1], p[2], rot[0], rot[1], rot[2]);
      return [r[0] + cx, r[1] + cy, r[2] + cz];
    });
    let n = vnorm(vcross(vsub(P[1], P[0]), vsub(P[2], P[0])));
    const fc = [(P[0][0] + P[1][0] + P[2][0]) / 3 - cx, (P[0][1] + P[1][1] + P[2][1]) / 3 - cy, (P[0][2] + P[1][2] + P[2][2]) / 3 - cz];
    if (vdot(n, fc) < 0) { P = [P[0], P[2], P[1]]; n = [-n[0], -n[1], -n[2]]; }
    const uvs = P.map((p) => [p[0] * k + p[2] * k * 0.23, p[1] * k + p[2] * k * 0.11]);
    addPoly(mb, P, n, uvs);
  }
}

/* Grid / parametric sheet. fn(u,v)->[x,y,z]. */
export function addGridSurface(mb, fn, nu, nv, opts = {}) {
  const P = [], N = [], U = [];
  const eps = 1e-3;
  for (let i = 0; i <= nu; i++) {
    for (let j = 0; j <= nv; j++) {
      const u = i / nu, v = j / nv;
      P.push(fn(u, v));
    }
  }
  const at = (i, j) => P[clamp(i, 0, nu) * (nv + 1) + clamp(j, 0, nv)];
  for (let i = 0; i <= nu; i++) {
    for (let j = 0; j <= nv; j++) {
      const du = vsub(at(i + 1, j), at(i - 1, j));
      const dv = vsub(at(i, j + 1), at(i, j - 1));
      let n = vnorm(vcross(du, dv));
      N.push(n);
    }
  }
  if (opts.hintNormal) {
    let d = 0;
    for (const n of N) d += vdot(n, opts.hintNormal);
    if (d < 0) for (let i = 0; i < N.length; i++) N[i] = [-N[i][0], -N[i][1], -N[i][2]];
  }
  const rect = opts.uvRect || null;
  const uvScale = opts.uvScale || [1, 1];
  const uvOff = opts.uvOff || [0, 0];
  for (let i = 0; i <= nu; i++) {
    for (let j = 0; j <= nv; j++) {
      const u = i / nu, v = j / nv;
      U.push(rect ? mapUV([u, 1 - v], rect) : [u * uvScale[0] + uvOff[0], v * uvScale[1] + uvOff[1]]);
    }
  }
  if (opts.uvFn) {
    let k = 0;
    for (let i = 0; i <= nu; i++) {
      for (let j = 0; j <= nv; j++) U[k++] = opts.uvFn(P[i * (nv + 1) + j], i / nu, j / nv);
    }
  }
  const idx = (i, j) => i * (nv + 1) + j;
  for (let i = 0; i < nu; i++) {
    for (let j = 0; j < nv; j++) {
      const a = idx(i, j), b = idx(i + 1, j), c = idx(i + 1, j + 1), d = idx(i, j + 1);
      addQuadSmooth(mb, [P[a], P[b], P[c], P[d]], [N[a], N[b], N[c], N[d]], [U[a], U[b], U[c], U[d]]);
    }
  }
}

/* One alpha-tested foliage card; normal points roughly out of the canopy. */
export function addLeafCard(mb, center, size, normal, u, v, tileIndex = 0, uvInset = 0.012) {
  let n = vnorm(normal);
  const up = Math.abs(n[1]) < 0.92 ? [0, 1, 0] : [1, 0, 0];
  let ax = vnorm(vcross(up, n));
  let ay = vnorm(vcross(n, ax));
  const hw = size * 0.5, hh = size * 0.5;
  const pts = [
    [center[0] - ax[0] * hw - ay[0] * hh, center[1] - ax[1] * hw - ay[1] * hh, center[2] - ax[2] * hw - ay[2] * hh],
    [center[0] + ax[0] * hw - ay[0] * hh, center[1] + ax[1] * hw - ay[1] * hh, center[2] + ax[2] * hw - ay[2] * hh],
    [center[0] + ax[0] * hw + ay[0] * hh, center[1] + ax[1] * hw + ay[1] * hh, center[2] + ax[2] * hw + ay[2] * hh],
    [center[0] - ax[0] * hw + ay[0] * hh, center[1] - ax[1] * hw + ay[1] * hh, center[2] - ax[2] * hw + ay[2] * hh],
  ];
  const col = tileIndex % 2, row = Math.floor(tileIndex / 2) % 2;
  const u0 = col * 0.5 + uvInset, u1 = col * 0.5 + 0.5 - uvInset;
  /* v=1 is top of the texture in the engine's PBR sampler; row 0 is the top tile. */
  const v1 = 1 - row * 0.5 - uvInset, v0 = 1 - row * 0.5 - 0.5 + uvInset;
  const uvs = [[u0, v0], [u1, v0], [u1, v1], [u0, v1]];
  /* all four corners share a softly outward/up normal for volume-like foliage shading */
  const nn = vnorm([n[0] * 0.72 + ax[0] * (u - 0.5) * 0.35 + 0, n[1] * 0.72 + 0.22, n[2] * 0.72]);
  const N = [nn, nn, nn, nn];
  addQuadSmooth(mb, pts, N, uvs);
}

/* Foliage volume: many alpha-cutout sprig cards in an ellipsoid. */
export function addFoliage(mb, center, rx, ry, rz, count, rng, opts = {}) {
  const sizeMin = opts.sizeMin || 0.55, sizeMax = opts.sizeMax || 1.05;
  const tiles = opts.tiles || 4;
  for (let i = 0; i < count; i++) {
    /* sample a point biased toward the outer shell */
    const th = rng() * TAU;
    const ph = Math.acos(1 - 2 * rng());
    const rr = Math.pow(rng(), opts.shell === undefined ? 0.42 : opts.shell);
    const dx = Math.sin(ph) * Math.cos(th), dy = Math.cos(ph), dz = Math.sin(ph) * Math.sin(th);
    const p = [center[0] + dx * rx * rr, center[1] + dy * ry * rr, center[2] + dz * rz * rr];
    const outward = vnorm([dx / (rx || 1), dy / (ry || 1), dz / (rz || 1)]);
    const n = vnorm([outward[0] + (rng() - 0.5) * 0.7, outward[1] + (rng() - 0.5) * 0.7 + 0.28, outward[2] + (rng() - 0.5) * 0.7]);
    const size = lerp(sizeMin, sizeMax, rng()) * (opts.scale || 1);
    addLeafCard(mb, p, size, n, rng(), rng(), Math.floor(rng() * tiles));
  }
}

/* Simple foliage bough card used for low bushes and tree silhouettes. */
export function addBush(mb, center, rx, ry, rz, count, rng, opts = {}) {
  addFoliage(mb, center, rx, ry, rz, count, rng, Object.assign({ sizeMin: 0.35, sizeMax: 0.75, shell: 0.5 }, opts));
}

/* ------------------------------------------------------------------ bake/upload */
export function appendKit(batches, kit, t = IDENTITY) {
  for (const [mat, b] of kit.parts) {
    if (!batches.has(mat)) batches.set(mat, new MB());
    batches.get(mat).append(b, t);
  }
}

export function appendMB(batches, mat, mb, t = IDENTITY) {
  if (!batches.has(mat)) batches.set(mat, new MB());
  batches.get(mat).append(mb, t);
}

let uploadCount = 0;
export function uploadMesh(mb, label = '') {
  if (mb.empty) return -1;
  const v = new Float32Array(mb.v);
  const idx = new Uint32Array(mb.i);
  let res;
  try {
    res = mesh_upload(new Uint8Array(v.buffer), new Uint8Array(idx.buffer));
  } catch (e) {
    log('mesh_upload failed for ' + label + ': ' + (e && e.message ? e.message : e));
    return -1;
  }
  if (!res || res.length < 4) {
    log('mesh_upload returned short buffer for ' + label);
    return -1;
  }
  const dv = new DataView(res.buffer, res.byteOffset, res.byteLength);
  const handle = dv.getInt32(0, true);
  if (handle >= 0) uploadCount++;
  log('mesh ' + (label || ('#' + uploadCount)) + ': ' + mb.count + ' verts, ' +
      (mb.i.length / 3) + ' tris -> handle ' + handle);
  return handle;
}
