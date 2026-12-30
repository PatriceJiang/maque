/* Parameterised round-the-street props: trees, lamps, hydrants, signs, houses, cars.
 * Each builder returns a multi-material Kit in local coordinates; the world builder
 * merges kits into per-material runtime meshes.
 */
import {
  TAU, lerp, clamp, makeRng, vadd, vsub, vmul, vdot, vcross, vlen, vnorm, vlerp, rotVec, xf, fbm2, smoothstep,
} from './mathx.js';
import {
  MB, Kit, addBox, addBevelBox, addCylinder, addTorus, addSphere, addRock, addGridSurface,
  addPoly, addQuadSmooth, addFoliage, addBush, addLeafCard,
} from './mesh.js';

/* ---------------------------------------------------------------- chimney */
export function addChimney(kit, x, z, height, opts = {}) {
  const brick = kit.part(opts.brick || 'brick_chimney');
  const trim = kit.part(opts.trim || 'trim_cream');
  const w = opts.width || 1.45;
  const y0 = opts.baseY || 0;
  const shoulder = y0 + height * 0.58;
  const topY = y0 + height;
  addBox(brick, x, y0 + (shoulder - y0) * 0.5, z, w, shoulder - y0, w * 0.95, { uvTile: 1.15 });
  /* corbelled shoulder */
  addBox(brick, x, shoulder + 0.15, z, w + 0.14, 0.30, w * 0.95 + 0.14, { uvTile: 1.15 });
  addBox(brick, x, shoulder + 0.42, z, w * 0.88, 0.26, w * 0.84, { uvTile: 1.15 });
  const upperW = w * 0.76;
  const upperH = topY - (shoulder + 0.55);
  addBox(brick, x, shoulder + 0.55 + upperH * 0.5, z, upperW, upperH, upperW * 0.92, { uvTile: 1.15 });
  /* crown */
  addBox(trim, x, topY + 0.10, z, upperW + 0.34, 0.20, upperW + 0.28, { uvTile: 0.8 });
  addBox(brick, x, topY + 0.29, z, upperW + 0.14, 0.18, upperW + 0.12, { uvTile: 1.1 });
  addBox(trim, x, topY + 0.42, z, upperW + 0.30, 0.08, upperW + 0.24, { uvTile: 0.8 });
  /* two terracotta pots */
  const potMat = kit.part('roof_orange');
  for (const dx of [-0.28, 0.28]) {
    addCylinder(potMat, [x + dx, topY + 0.46, z], [x + dx, topY + 0.78, z], 0.14, 0.115, 10, { uvTile: 0.7 });
    addCylinder(trim, [x + dx, topY + 0.78, z], [x + dx, topY + 0.84, z], 0.16, 0.16, 10, { uvTile: 0.6 });
  }
  /* little masonry bands */
  for (let i = 0; i < 3; i++) {
    addBox(brick, x, y0 + 0.5 + i * 1.4, z, w + 0.03, 0.07, w * 0.95 + 0.03, { uvTile: 1.1 });
  }
}

/* ---------------------------------------------------------------- trees */
export function buildTree(cfg) {
  const kit = new Kit();
  const rng = makeRng(cfg.seed || 101);
  const h = cfg.height || 7.5;
  const tr = cfg.trunkR || 0.28;
  const canR = cfg.radius || 2.9;
  const lean = cfg.lean || [0, 0];
  const bark = kit.part(cfg.bark || 'bark');
  const p0 = [0, 0, 0];
  const p1 = [lean[0] * 0.25, h * 0.34, lean[1] * 0.25];
  const p2 = [lean[0] * 0.55, h * 0.56, lean[1] * 0.55];
  /* root flare */
  addCylinder(bark, [0, 0, 0], [0, 0.45, 0], tr * 1.65, tr * 1.15, 10, { uvTile: 1.0, caps: false });
  addCylinder(bark, [0, 0.40, 0], p1, tr * 1.12, tr * 0.82, 10, { uvTile: 1.0 });
  addCylinder(bark, p1, p2, tr * 0.82, tr * 0.52, 9, { uvTile: 1.0 });
  addSphere(bark, p1, tr * 0.9, tr * 0.75, tr * 0.9, 8, 5);

  /* main limbs into the canopy */
  const limbs = cfg.limbs || 6;
  const canopyC = [lean[0] * 0.62, h * 0.72, lean[1] * 0.62];
  const blobs = [];
  for (let i = 0; i < limbs; i++) {
    const a = (i / limbs) * TAU + rng() * 0.7;
    const rr = canR * (0.42 + rng() * 0.42);
    const base = vlerp(p1, p2, 0.35 + rng() * 0.75);
    const end = [canopyC[0] + Math.cos(a) * rr, canopyC[1] - h * 0.06 + (rng() - 0.5) * h * 0.16,
                 canopyC[2] + Math.sin(a) * rr];
    addCylinder(bark, base, end, tr * 0.36, tr * 0.12, 7, { uvTile: 1.0, caps: false });
    addSphere(bark, end, tr * 0.17, tr * 0.17, tr * 0.17, 6, 4);
    blobs.push({ c: end, rx: canR * (0.48 + rng() * 0.16), ry: h * (0.15 + rng() * 0.05), rz: canR * (0.44 + rng() * 0.16), n: 34 });
  }
  /* crown core + top + skirt blobs */
  blobs.push({ c: [canopyC[0], canopyC[1] + h * 0.11, canopyC[2]], rx: canR * 0.82, ry: h * 0.17, rz: canR * 0.8, n: 64 });
  blobs.push({ c: [canopyC[0] + canR * 0.12, canopyC[1] + h * 0.2, canopyC[2] - canR * 0.1], rx: canR * 0.46, ry: h * 0.12, rz: canR * 0.44, n: 34 });
  blobs.push({ c: [canopyC[0] - canR * 0.42, canopyC[1] - h * 0.05, canopyC[2] + canR * 0.25], rx: canR * 0.42, ry: h * 0.11, rz: canR * 0.42, n: 28 });
  const mats = cfg.leafMats || ['leaves', 'leaves_sun', 'leaves_deep'];
  const sizeMin = cfg.leafMin || 0.62, sizeMax = cfg.leafMax || 1.18;
  for (let bi = 0; bi < blobs.length; bi++) {
    const b = blobs[bi];
    const mat = mats[bi % mats.length];
    addFoliage(kit.part(mat), b.c, b.rx, b.ry, b.rz, b.n, rng, {
      sizeMin, sizeMax, tiles: 4, shell: 0.34 + rng() * 0.18,
    });
  }
  return kit;
}

export function buildBush(cfg) {
  const kit = new Kit();
  const rng = makeRng(cfg.seed || 7);
  const r = cfg.radius || 0.8;
  const mats = cfg.leafMats || ['leaves', 'leaves_sun'];
  for (let i = 0; i < (cfg.blobs || 3); i++) {
    const a = i / (cfg.blobs || 3) * TAU + 0.4;
    const c = [Math.cos(a) * r * 0.35, r * (cfg.height || 0.45) * (0.3 + rng() * 0.4), Math.sin(a) * r * 0.35];
    addBush(kit.part(mats[i % mats.length]), c, r * 0.62, r * (cfg.height || 0.45), r * 0.62,
      cfg.count || 16, rng, { sizeMin: 0.28, sizeMax: 0.62, tiles: 4 });
  }
  if (cfg.flowers) {
    const fl = cfg.flowers;
    const fm = kit.part(fl.mat || 'flower_pink');
    const c = kit.part('leaves');
    for (let i = 0; i < (fl.count || 8); i++) {
      const a = rng() * TAU, rr = r * (0.2 + rng() * 0.55);
      const y = r * 0.35 + rng() * r * 0.55;
      addSphere(fm, [Math.cos(a) * rr, y, Math.sin(a) * rr], 0.055 + rng() * 0.035, 0.05 + rng() * 0.03, 0.055, 6, 4);
    }
  }
  return kit;
}

/* ---------------------------------------------------------------- street lamp */
export function buildStreetLamp(cfg = {}) {
  const kit = new Kit();
  const black = kit.part('black_paint');
  const glass = kit.part('lamp_glass');
  const brass = cfg.brass ? kit.part('brass') : null;
  const H = cfg.height || 5.3;
  const lanternY = H - 0.86;
  /* plinth */
  addBevelBox(black, 0, 0.09, 0, 0.46, 0.18, 0.46, { bevel: 0.03 });
  addBevelBox(black, 0, 0.28, 0, 0.34, 0.22, 0.34, { bevel: 0.025 });
  addCylinder(black, [0, 0.36, 0], [0, 0.72, 0], 0.17, 0.13, 12);
  addTorus(black, [0, 0.72, 0], [0, 1, 0], 0.125, 0.028, 16, 7);
  addCylinder(black, [0, 0.70, 0], [0, 0.92, 0], 0.105, 0.085, 12);
  addCylinder(black, [0, 0.92, 0], [0, lanternY - 0.32, 0], 0.078, 0.062, 10, { rows: 4 });
  /* decorative collars on shaft */
  for (const yy of [1.35, lanternY - 0.6]) {
    addTorus(black, [0, yy, 0], [0, 1, 0], 0.082, 0.024, 14, 6);
  }
  /* lantern lower tray */
  addBevelBox(black, 0, lanternY - 0.20, 0, 0.30, 0.08, 0.30, { bevel: 0.018 });
  addCylinder(black, [0, lanternY - 0.265, 0], [0, lanternY - 0.16, 0], 0.09, 0.16, 10);
  addBevelBox(black, 0, lanternY - 0.10, 0, 0.44, 0.055, 0.44, { bevel: 0.02 });
  /* four tapered glass panes */
  const hwB = 0.155, hwT = 0.205, yB = lanternY - 0.07, yT = lanternY + 0.52;
  const cornersB = [[-hwB, -hwB], [hwB, -hwB], [hwB, hwB], [-hwB, hwB]];
  const cornersT = [[-hwT, -hwT], [hwT, -hwT], [hwT, hwT], [-hwT, hwT]];
  for (let i = 0; i < 4; i++) {
    const j = (i + 1) % 4;
    const P = [
      [cornersB[i][0], yB, cornersB[i][1]], [cornersB[j][0], yB, cornersB[j][1]],
      [cornersT[j][0], yT, cornersT[j][1]], [cornersT[i][0], yT, cornersT[i][1]],
    ];
    const n = vnorm([cornersB[i][0] + cornersB[j][0], 0, cornersB[i][1] + cornersB[j][1]]);
    addPoly(glass, P, n, [[0, 0], [1, 0], [1, 1], [0, 1]]);
    /* corner ribs */
    const a = [cornersB[i][0], yB, cornersB[i][1]], b = [cornersT[i][0], yT, cornersT[i][1]];
    addCylinder(black, a, b, 0.018, 0.016, 5, { caps: true });
    /* mid crossbars */
    addCylinder(black, [lerp(a[0], b[0], 0.52), lerp(a[1], b[1], 0.52), lerp(a[2], b[2], 0.52)],
      [lerp(cornersB[j][0], cornersT[j][0], 0.52), lerp(yB, yT, 0.52), lerp(cornersB[j][1], cornersT[j][1], 0.52)],
      0.012, 0.012, 5, { caps: false });
  }
  /* little warm filament core */
  addSphere(glass, [0, lanternY + 0.18, 0], 0.055, 0.085, 0.055, 8, 5);
  /* roof cap + finial */
  addBevelBox(black, 0, yT + 0.035, 0, 0.49, 0.07, 0.49, { bevel: 0.02 });
  addCylinder(black, [0, yT + 0.06, 0], [0, yT + 0.32, 0], 0.275, 0.035, 4, { caps: true });
  addTorus(black, [0, yT + 0.33, 0], [0, 1, 0], 0.045, 0.018, 10, 5);
  addSphere(black, [0, yT + 0.39, 0], 0.055, 0.06, 0.055, 8, 5);
  addCylinder(black, [0, yT + 0.42, 0], [0, yT + 0.56, 0], 0.022, 0.006, 6);
  if (brass) addTorus(brass, [0, 1.01, 0], [0, 1, 0], 0.09, 0.018, 14, 6);
  return kit;
}

/* ---------------------------------------------------------------- hydrant */
export function buildHydrant(cfg = {}) {
  const kit = new Kit();
  const red = kit.part('hydrant_red');
  const silver = kit.part('hydrant_silver');
  const s = cfg.scale || 1.0;
  const H = 0.82 * s;
  addCylinder(red, [0, 0, 0], [0, 0.10 * s, 0], 0.17 * s, 0.14 * s, 12);
  addCylinder(red, [0, 0.08 * s, 0], [0, 0.14 * s, 0], 0.19 * s, 0.19 * s, 12);
  addCylinder(red, [0, 0.14 * s, 0], [0, 0.54 * s, 0], 0.115 * s, 0.105 * s, 12);
  addSphere(red, [0, 0.55 * s, 0], 0.135 * s, 0.15 * s, 0.135 * s, 12, 7);
  addCylinder(silver, [0, 0.66 * s, 0], [0, 0.74 * s, 0], 0.055 * s, 0.065 * s, 8);
  addBevelBox(silver, 0, 0.76 * s, 0, 0.11 * s, 0.06 * s, 0.11 * s, { bevel: 0.015 * s });
  /* two side outlets + front pumper outlet */
  for (const dir of [-1, 1]) {
    addCylinder(red, [dir * 0.08 * s, 0.38 * s, 0], [dir * 0.25 * s, 0.38 * s, 0], 0.075 * s, 0.065 * s, 10);
    addCylinder(silver, [dir * 0.245 * s, 0.38 * s, 0], [dir * 0.285 * s, 0.38 * s, 0], 0.082 * s, 0.075 * s, 10);
    addCylinder(silver, [dir * 0.285 * s, 0.38 * s, 0], [dir * 0.305 * s, 0.38 * s, 0], 0.032 * s, 0.032 * s, 6);
  }
  addCylinder(red, [0, 0.34 * s, 0.08 * s], [0, 0.31 * s, 0.27 * s], 0.085 * s, 0.075 * s, 10);
  addCylinder(silver, [0, 0.31 * s, 0.25 * s], [0, 0.305 * s, 0.305 * s], 0.087 * s, 0.082 * s, 10);
  /* collar bands */
  addCylinder(silver, [0, 0.145 * s, 0], [0, 0.175 * s, 0], 0.15 * s, 0.15 * s, 12);
  addCylinder(silver, [0, 0.505 * s, 0], [0, 0.53 * s, 0], 0.12 * s, 0.12 * s, 12);
  return kit;
}

/* ---------------------------------------------------------------- street signs */
export function buildStreetSigns(cfg = {}) {
  const kit = new Kit();
  const pole = kit.part(cfg.poleMat || 'sign_back');
  const H = cfg.height || 3.2;
  addCylinder(pole, [0, 0, 0], [0, H, 0], 0.040, 0.032, 8);
  addCylinder(pole, [0, 0, 0], [0, 0.22, 0], 0.07, 0.05, 8);
  /* octagonal stop sign */
  const sy = cfg.stopY || 2.28, sr = cfg.stopR || 0.36;
  const s = kit.part('sign_stop');
  const back = kit.part('sign_back');
  const oct = [];
  for (let i = 0; i < 8; i++) {
    const a = (i / 8) * TAU + Math.PI / 8;
    oct.push([Math.cos(a) * sr, sy + Math.sin(a) * sr]);
  }
  const P = oct.map((p) => [p[0], p[1], 0.055]);
  /* PBR textures in this engine sample images with both axes inverted relative
     to our +Y-up UVs, so signs flip U and V to stay upright & unmirrored. */
  const UV = oct.map((p) => [0.5 + p[0] / (sr * 2.17), 0.5 - (p[1] - sy) / (sr * 2.17)]);
  addPoly(s, P, [0, 0, 1], UV);
  addPoly(back, oct.map((p) => [p[0], p[1], 0.035]).reverse(), [0, 0, -1], UV.slice().reverse());
  addCylinder(pole, [0, sy, 0.015], [0, sy, 0.07], 0.055, 0.055, 8);
  /* street-name plate above */
  const ny = cfg.nameY || 2.93, nw = cfg.nameW || 1.12, nh = cfg.nameH || 0.21;
  const ns = kit.part('sign_street');
  addPoly(ns, [[-nw * 0.5, ny - nh * 0.5, 0.085], [nw * 0.5, ny - nh * 0.5, 0.085],
               [nw * 0.5, ny + nh * 0.5, 0.085], [-nw * 0.5, ny + nh * 0.5, 0.085]], [0, 0, 1],
    [[0, 1], [1, 1], [1, 0], [0, 0]]);
  addBox(back, 0, ny, 0.062, nw + 0.035, nh + 0.035, 0.035, { uvTile: 0.5 });
  /* little bolts */
  const bolt = kit.part('metal_rivet');
  for (const bx of [-nw * 0.44, nw * 0.44]) addSphere(bolt, [bx, ny, 0.09], 0.017, 0.017, 0.012, 6, 4);
  return kit;
}

/* ---------------------------------------------------------------- windows / doors / roof */
export function addWindow(kit, x, y, z, w, h, opts = {}) {
  const local = new Kit();
  const trim = local.part(opts.trim || 'trim_white');
  const glass = local.part(opts.glass || 'glass');
  const shut = opts.shutter ? local.part(opts.shutter) : null;
  const t = opts.thick || 0.075;
  /* frame */
  addBox(trim, -w * 0.5 - t * 0.5, 0, 0, t, h + t * 2, 0.11, { uvTile: 1 });
  addBox(trim, w * 0.5 + t * 0.5, 0, 0, t, h + t * 2, 0.11, { uvTile: 1 });
  addBox(trim, 0, h * 0.5 + t * 0.5, 0, w + t * 2, t, 0.11, { uvTile: 1 });
  addBox(trim, 0, -h * 0.5 - t * 0.5, 0, w + t * 2, t, 0.11, { uvTile: 1 });
  /* glass */
  addBox(glass, 0, 0, 0.02, w, h, 0.035, { uvTile: 1 });
  /* muntins */
  const munt = opts.muntins === undefined ? 2 : opts.muntins;
  if (munt >= 1) addBox(trim, 0, 0, 0.055, 0.038, h, 0.035, { uvTile: 1 });
  if (munt >= 2) addBox(trim, 0, 0, 0.055, w, 0.038, 0.035, { uvTile: 1 });
  if (opts.cross && munt >= 1) {
    addBox(trim, -w * 0.25, 0, 0.055, 0.03, h, 0.035, { uvTile: 1 });
    addBox(trim, w * 0.25, 0, 0.055, 0.03, h, 0.035, { uvTile: 1 });
  }
  /* sill */
  if (opts.sill !== false) {
    addBevelBox(trim, 0, -h * 0.5 - t - 0.035, 0.08, w + t * 2 + 0.18, 0.075, 0.22, { bevel: 0.018 });
  }
  if (shut) {
    const sw = opts.shutterW || Math.min(0.38, w * 0.38);
    for (const s of [-1, 1]) {
      const sx = s * (w * 0.5 + t + sw * 0.5 + 0.02);
      addBox(shut, sx, 0, 0.045, sw, h + 0.08, 0.055, { uvTile: 1 });
      /* louvered slats */
      const n = Math.max(3, Math.round(h / 0.20));
      for (let i = 0; i < n; i++) {
        const yy = -h * 0.5 + 0.12 + i * (h - 0.24) / Math.max(1, n - 1);
        addBevelBox(trim, sx, yy, 0.085, sw * 0.84, 0.045, 0.022, { bevel: 0.008 });
      }
    }
  }
  /* small header trim */
  if (opts.header) {
    addBevelBox(trim, 0, h * 0.5 + t + 0.09, 0.07, w + t * 2 + 0.24, 0.10, 0.16, { bevel: 0.02 });
  }
  kit.merge(local, xf([x, y, z], [0, opts.rotY || 0, 0]));
}

export function addDoor(kit, x, y, z, w, h, opts = {}) {
  const local = new Kit();
  const trim = local.part(opts.trim || 'trim_white');
  const doorMat = local.part(opts.door || 'trim_green');
  const t = 0.09;
  addBox(trim, -w * 0.5 - t * 0.5, 0, 0, t, h + t, 0.14, { uvTile: 1 });
  addBox(trim, w * 0.5 + t * 0.5, 0, 0, t, h + t, 0.14, { uvTile: 1 });
  addBox(trim, 0, h * 0.5 + t * 0.5, 0, w + t * 2, t, 0.14, { uvTile: 1 });
  addBox(doorMat, 0, 0, 0.02, w, h, 0.06, { uvTile: 1 });
  /* raised panels */
  addBevelBox(doorMat, 0, h * 0.23, 0.06, w * 0.68, h * 0.38, 0.035, { bevel: 0.015 });
  addBevelBox(doorMat, 0, -h * 0.25, 0.06, w * 0.68, h * 0.34, 0.035, { bevel: 0.015 });
  /* glass lite upper */
  if (opts.lite !== false) addBox(local.part('glass'), 0, h * 0.25, 0.095, w * 0.46, h * 0.34, 0.025, { uvTile: 1 });
  addSphere(local.part('brass'), [w * 0.32, -0.02, 0.11], 0.04, 0.04, 0.04, 8, 5);
  /* sidelights + transom */
  if (opts.sidelights) {
    for (const s of [-1, 1]) {
      addBox(trim, s * (w * 0.5 + 0.26), 0, 0.01, 0.26, h * 0.9, 0.06, { uvTile: 1 });
      addBox(local.part('glass'), s * (w * 0.5 + 0.26), 0, 0.05, 0.14, h * 0.78, 0.02, { uvTile: 1 });
    }
    addBox(trim, 0, h * 0.5 + 0.17, 0.01, w + 0.9, 0.24, 0.08, { uvTile: 1 });
    addBox(local.part('glass'), 0, h * 0.5 + 0.17, 0.06, w + 0.5, 0.13, 0.02, { uvTile: 1 });
  }
  kit.merge(local, xf([x, y, z], [0, opts.rotY || 0, 0]));
}

export function addGableRoof(kit, o) {
  const w = o.w, d = o.d, eaveY = o.eaveY, roofH = o.roofH, ov = o.ov === undefined ? 0.45 : o.ov;
  const roof = kit.part(o.mat || 'roof_orange');
  const trim = kit.part(o.trim || 'trim_white');
  const wall = kit.part(o.wall || 'wall_white');
  const tile = o.tile || 1.5;
  const axis = o.ridge || 'x';
  if (axis === 'x') {
    const hw = w * 0.5 + ov, hd = d * 0.5 + ov;
    const slopeLen = Math.sqrt(hd * hd + roofH * roofH);
    /* front slope */
    addPoly(roof, [[-hw, eaveY, hd], [hw, eaveY, hd], [hw, eaveY + roofH, 0], [-hw, eaveY + roofH, 0]],
      vnorm([0, hd, roofH]), [[-hw / tile, 0], [hw / tile, 0], [hw / tile, slopeLen / tile], [-hw / tile, slopeLen / tile]]);
    /* back slope */
    addPoly(roof, [[hw, eaveY, -hd], [-hw, eaveY, -hd], [-hw, eaveY + roofH, 0], [hw, eaveY + roofH, 0]],
      vnorm([0, hd, -roofH]), [[-hw / tile, 0], [hw / tile, 0], [hw / tile, slopeLen / tile], [-hw / tile, slopeLen / tile]]);
    /* gable-end triangles */
    for (const s of [-1, 1]) {
      addPoly(wall, [[s * w * 0.5, eaveY, d * 0.5], [s * w * 0.5, eaveY, -d * 0.5], [s * w * 0.5, eaveY + roofH, 0]],
        [s, 0, 0], [[0, 0], [d / 2.0, 0], [d / 4.0, roofH / 2.0]]);
    }
    /* fascia + ridge cap */
    addBevelBox(trim, 0, eaveY - 0.035, hd, w + 0.16, 0.13, 0.12, { bevel: 0.02 });
    addBevelBox(trim, 0, eaveY - 0.035, -hd, w + 0.16, 0.13, 0.12, { bevel: 0.02 });
    addBevelBox(roof, 0, eaveY + roofH + 0.035, 0, w + 2 * ov + 0.12, 0.10, 0.28, { bevel: 0.025, uvTile: tile });
    /* gable bargeboards */
    for (const s of [-1, 1]) {
      for (const side of [-1, 1]) {
        const a = [s * (hw - 0.02), eaveY - 0.01, side * hd];
        const b = [s * (hw - 0.02), eaveY + roofH, 0];
        const mid = vlerp(a, b, 0.5);
        const len = vlen(vsub(b, a));
        const ang = Math.atan2(b[1] - a[1], b[2] - a[2]);
        /* thin diagonal trim along the rake */
        const mb = trim;
        const nx = mid[0] + s * 0.01;
        addCylinder(mb, [nx, a[1] + 0.02, a[2] - side * 0.03], [nx, b[1] + 0.02, b[2] + side * 0.03], 0.055, 0.055, 6);
      }
    }
  } else {
    const hw = w * 0.5 + ov, hd = d * 0.5 + ov;
    const slopeLen = Math.sqrt(hw * hw + roofH * roofH);
    /* +X slope */
    addPoly(roof, [[hw, eaveY, hd], [hw, eaveY, -hd], [0, eaveY + roofH, -hd], [0, eaveY + roofH, hd]],
      vnorm([roofH, hw, 0]), [[-hd / tile, 0], [hd / tile, 0], [hd / tile, slopeLen / tile], [-hd / tile, slopeLen / tile]]);
    /* -X slope */
    addPoly(roof, [[-hw, eaveY, -hd], [-hw, eaveY, hd], [0, eaveY + roofH, hd], [0, eaveY + roofH, -hd]],
      vnorm([-roofH, hw, 0]), [[-hd / tile, 0], [hd / tile, 0], [hd / tile, slopeLen / tile], [-hd / tile, slopeLen / tile]]);
    for (const s of [-1, 1]) {
      addPoly(wall, [[-w * 0.5, eaveY, s * d * 0.5], [w * 0.5, eaveY, s * d * 0.5], [0, eaveY + roofH, s * d * 0.5]],
        [0, 0, s], [[0, 0], [w / 2.0, 0], [w / 4.0, roofH / 2.0]]);
    }
    addBevelBox(trim, hw, eaveY - 0.035, 0, 0.12, 0.13, d + 0.16, { bevel: 0.02 });
    addBevelBox(trim, -hw, eaveY - 0.035, 0, 0.12, 0.13, d + 0.16, { bevel: 0.02 });
    addBevelBox(roof, 0, eaveY + roofH + 0.035, 0, 0.28, 0.10, d + 2 * ov + 0.12, { bevel: 0.025, uvTile: tile });
    for (const s of [-1, 1]) {
      for (const side of [-1, 1]) {
        const a = [side * hw, eaveY + 0.02, s * (hd - 0.02)];
        const b = [0, eaveY + roofH + 0.02, s * (hd - 0.02)];
        addCylinder(trim, a, b, 0.055, 0.055, 6);
      }
    }
  }
}

/* porch roof: lean-to shed roof attached at facade */
export function addPorchRoof(kit, x0, x1, zBack, zFront, yBack, yFront, mat, trim, tile = 1.4) {
  const roof = kit.part(mat), tr = kit.part(trim);
  addPoly(roof, [[x0, yFront, zFront], [x1, yFront, zFront], [x1, yBack, zBack], [x0, yBack, zBack]],
    vnorm([0, zFront - zBack, yBack - yFront]), [[x0 / tile, 0], [x1 / tile, 0], [x1 / tile, (zFront - zBack) / tile], [x0 / tile, (zFront - zBack) / tile]]);
  addBevelBox(tr, (x0 + x1) * 0.5, yFront - 0.06, zFront, x1 - x0 + 0.12, 0.13, 0.12, { bevel: 0.02 });
  addBevelBox(tr, x0, yFront * 0.5 + yBack * 0.5 - 0.03, (zFront + zBack) * 0.5, 0.12, 0.14, zFront - zBack, { bevel: 0.02 });
  addBevelBox(tr, x1, yFront * 0.5 + yBack * 0.5 - 0.03, (zFront + zBack) * 0.5, 0.12, 0.14, zFront - zBack, { bevel: 0.02 });
  /* underside ceiling boards */
  addBox(kit.part('wood_pale'), (x0 + x1) * 0.5, (yFront + yBack) * 0.5 - 0.11, (zFront + zBack) * 0.5,
    x1 - x0, 0.06, zFront - zBack, { uvTile: 1.2 });
}

/* ---------------------------------------------------------------- houses */
export function buildHouse(cfg) {
  const kit = new Kit();
  const w = cfg.w || 10, d = cfg.d || 6.5, wallH = cfg.wallH || 5.2;
  const wallMat = cfg.wall || 'wall_white';
  const roofMat = cfg.roof || 'roof_orange';
  const trimMat = cfg.trim || 'trim_white';
  const foundationH = 0.5;
  const eaveY = foundationH + wallH;
  /* foundation */
  addBevelBox(kit.part(cfg.foundation || 'foundation'), 0, foundationH * 0.5, 0, w + 0.22, foundationH, d + 0.22, { bevel: 0.04 });
  /* body */
  addBox(kit.part(wallMat), 0, foundationH + wallH * 0.5, 0, w, wallH, d, { uvTile: cfg.wallTile || 2.1 });
  /* corner boards */
  const trim = kit.part(trimMat);
  for (const sx of [-1, 1]) for (const sz of [-1, 1]) {
    addBevelBox(trim, sx * (w * 0.5 - 0.02), foundationH + wallH * 0.5, sz * (d * 0.5 - 0.02), 0.16, wallH, 0.16, { bevel: 0.025, uvTile: 0.8 });
  }
  /* belt course between floors */
  addBevelBox(trim, 0, foundationH + wallH * 0.5, d * 0.5 + 0.025, w + 0.02, 0.10, 0.10, { bevel: 0.02 });
  /* roof */
  addGableRoof(kit, {
    w, d, eaveY, roofH: cfg.roofH || 2.4, ov: cfg.overhang === undefined ? 0.5 : cfg.overhang,
    mat: roofMat, trim: trimMat, wall: wallMat, ridge: cfg.ridge || 'x', tile: 1.6,
  });
  /* front windows & door */
  const fz = d * 0.5 + 0.035;
  const winOpts = {
    trim: trimMat, glass: cfg.glass || 'glass', shutter: cfg.shutter || null,
    header: cfg.headers !== false, shutterW: 0.34,
  };
  const floors = cfg.floors || 2;
  const yLo = foundationH + wallH * (floors >= 2 ? 0.28 : 0.5);
  const yHi = foundationH + wallH * 0.73;
  for (const bay of (cfg.front || [])) {
    const bayY = bay.y !== undefined ? foundationH + bay.y : (bay.level === 'hi' ? yHi : yLo);
    if (bay.door) {
      addDoor(kit, bay.x, foundationH + 1.05, fz, bay.w || 1.02, 2.08, {
        trim: trimMat, door: cfg.door || 'trim_green', sidelights: bay.sidelights, lite: true,
      });
      /* small door hood */
      if (bay.hood !== false) {
        addBevelBox(trim, bay.x, foundationH + 2.26, fz + 0.18, 1.65, 0.10, 0.55, { bevel: 0.025 });
        addBevelBox(kit.part(roofMat), bay.x, foundationH + 2.34, fz + 0.18, 1.78, 0.07, 0.64, { bevel: 0.02 });
      }
    } else {
      addWindow(kit, bay.x, bayY, fz, bay.w || 1.05, bay.h || 1.55, Object.assign({}, winOpts, bay.opts || {}, bay.shutter === false ? { shutter: null } : {}));
    }
  }
  /* side windows */
  for (const side of (cfg.sides || [])) {
    const sx = side.side * (w * 0.5 + 0.035);
    addWindow(kit, sx, side.y !== undefined ? foundationH + side.y : yLo, side.z || 0, side.w || 1.0, side.h || 1.45,
      Object.assign({}, winOpts, { rotY: side.side * Math.PI * 0.5 }, side.shutter === false ? { shutter: null } : {}));
  }
  /* gable-end windows for ridge-z houses */
  if ((cfg.ridge || 'x') === 'z' && cfg.gableWindow !== false) {
    addWindow(kit, 0, eaveY + (cfg.roofH || 2.4) * 0.36, d * 0.5 + 0.035, 0.68, 0.68, { trim: trimMat, glass: cfg.glass || 'glass', muntins: 2, cross: true, header: false });
  }
  /* porch */
  if (cfg.porch) {
    const p = cfg.porch;
    const px0 = p.x0, px1 = p.x1, pd = p.depth || 1.8;
    const deckY = foundationH + 0.02;
    const zb = d * 0.5, zf = zb + pd;
    addBevelBox(kit.part('wood_pale'), (px0 + px1) * 0.5, deckY - 0.06, zb + pd * 0.5, px1 - px0, 0.14, pd, { bevel: 0.03, uvTile: 1.4 });
    addBox(kit.part('foundation'), (px0 + px1) * 0.5, (deckY - 0.12) * 0.5, zb + pd * 0.5, px1 - px0 - 0.2, deckY - 0.12, pd - 0.15, { uvTile: 1.5 });
    const postH = p.postH || 2.62;
    const postY0 = deckY, postY1 = deckY + postH;
    const zPost = zf - 0.14;
    const cols = p.columns || [px0 + 0.16, px1 - 0.16];
    const porchRoofY1 = postY1 + 0.18;
    const roofMatP = p.roof || roofMat;
    addPorchRoof(kit, px0 - 0.18, px1 + 0.18, zb - 0.08, zf + 0.24, porchRoofY1 + 0.32, porchRoofY1 - 0.06, roofMatP, trimMat, 1.4);
    for (const cx of cols) {
      addBevelBox(trim, cx, postY0 + 0.12, zPost, 0.26, 0.24, 0.26, { bevel: 0.025 });
      addCylinder(trim, [cx, postY0 + 0.22, zPost], [cx, postY1 - 0.15, zPost], 0.095, 0.082, 12, { rows: 2 });
      addBevelBox(trim, cx, postY1 - 0.08, zPost, 0.27, 0.16, 0.27, { bevel: 0.025 });
    }
    /* railing */
    if (p.rail !== false) {
      const gaps = p.gap ? p.gap : [];
      const rails = [];
      for (let i = 0; i < cols.length - 1; i++) rails.push([cols[i], cols[i + 1]]);
      for (const [a, b] of rails) {
        const segs = [];
        let start = a + 0.22, end = b - 0.22;
        for (const g of gaps) {
          const g0 = g[0] - 0.55, g1 = g[1] + 0.55;
          if (g1 <= start || g0 >= end) continue;
          if (g0 > start) segs.push([start, g0]);
          start = Math.max(start, g1);
        }
        if (start < end) segs.push([start, end]);
        for (const [s0, s1] of segs) {
          if (s1 - s0 < 0.35) continue;
          addBevelBox(trim, (s0 + s1) * 0.5, deckY + 0.88, zPost, s1 - s0, 0.085, 0.10, { bevel: 0.02 });
          addBevelBox(trim, (s0 + s1) * 0.5, deckY + 0.16, zPost, s1 - s0, 0.07, 0.08, { bevel: 0.015 });
          const nb = Math.max(2, Math.floor((s1 - s0) / 0.22));
          for (let k = 1; k < nb; k++) {
            const xx = s0 + (s1 - s0) * k / nb;
            addBox(trim, xx, deckY + 0.52, zPost, 0.045, 0.62, 0.045, { uvTile: 1 });
          }
        }
      }
      /* side rails */
      for (const s of [0, 1]) {
        const xx = s === 0 ? px0 + 0.16 : px1 - 0.16;
        addBevelBox(trim, xx, deckY + 0.88, zb + pd * 0.5 + 0.1, 0.09, 0.085, pd - 0.55, { bevel: 0.02 });
        addBevelBox(trim, xx, deckY + 0.16, zb + pd * 0.5 + 0.1, 0.08, 0.07, pd - 0.55, { bevel: 0.015 });
        for (let k = 0; k < 4; k++) addBox(trim, xx, deckY + 0.52, zb + 0.55 + k * (pd - 0.9) / 3.2, 0.04, 0.62, 0.04, { uvTile: 1 });
      }
    }
    /* steps (front) */
    const stepX = p.stepsX === undefined ? (px0 + px1) * 0.5 : p.stepsX;
    const stepW = p.stepW || 1.5;
    for (let i = 0; i < 3; i++) {
      const yy = deckY - 0.09 - i * 0.155;
      const zz = zf + 0.18 + i * 0.29;
      addBevelBox(kit.part('foundation'), stepX, yy - 0.22, zz, stepW + i * 0.06, 0.44, 0.33, { bevel: 0.025 });
      addBevelBox(kit.part('wood_pale'), stepX, yy + 0.02, zz, stepW + i * 0.06, 0.06, 0.35, { bevel: 0.02 });
    }
  }
  /* gutters / downspouts */
  if (cfg.downspouts !== false) {
    const ds = kit.part(trimMat);
    for (const sx of [-1, 1]) {
      const x = sx * (w * 0.5 + 0.06), z = d * 0.5 + 0.07;
      addCylinder(ds, [x, 0.25, z], [x, eaveY - 0.05, z], 0.045, 0.045, 7);
      addCylinder(ds, [x, eaveY - 0.12, z], [x, eaveY - 0.12, d * 0.5 - 0.2], 0.05, 0.05, 7);
    }
  }
  /* dormer */
  if (cfg.dormer) {
    const dm = cfg.dormer;
    const dx = dm.x || 0, dw = dm.w || 1.7, dd = dm.d || 1.5, dh = dm.h || 1.15;
    const baseY = eaveY + (cfg.roofH || 2.4) * 0.30;
    const z = d * 0.5 - (dd * 0.5 + 0.3);
    addBox(kit.part(wallMat), dx, baseY + dh * 0.5, z, dw, dh, dd, { uvTile: 2.0 });
    addGableRoof(kit, { w: dw + 0.15, d: dd + 0.1, eaveY: baseY + dh, roofH: 0.65, ov: 0.18, mat: roofMat, trim: trimMat, wall: wallMat, ridge: 'z', tile: 1.4 });
    addWindow(kit, dx, baseY + dh * 0.55, z + dd * 0.5 + 0.035, 0.72, 0.72, { trim: trimMat, glass: cfg.glass || 'glass', muntins: 2, cross: true, header: false });
  }
  return kit;
}
