/* Sweet Hollow Ct — scene assembly from code + parameters.
 *
 * All 3D assets in this scene are generated at runtime: terrain ribbons, houses,
 * vegetation, rubble, haul truck, kiosk, cars and the first-person launcher are
 * emitted into per-material mesh builders and uploaded with host.mesh_upload.
 */
import {
  TAU, lerp, clamp, makeRng, vadd, vsub, vmul, vdot, vcross, vlen, vnorm, vlerp, rotVec, xf, fbm2, smoothstep,
} from './mathx.js';
import {
  MB, Kit, addBox, addBevelBox, addCylinder, addTorus, addSphere, addRock, addGridSurface,
  addPoly, addQuadSmooth, addFoliage, addBush, addLeafCard,
} from './mesh.js';
import {
  addChimney, buildTree, buildBush, buildStreetLamp, buildHydrant, buildStreetSigns,
  addWindow, addDoor, addGableRoof, buildHouse,
} from './builders.js';
import {
  buildCar, buildKiosk, addRubble, addHaul, buildRocketLauncher,
} from './props.js';

/* Signed road bend: the street sweeps gently to the right after z = -26. */
export function roadCenter(z) {
  const t = Math.max(0, -26 - z);
  return 3.0 + 0.0012 * t * t;
}
export function roadYaw(z) {
  const t = Math.max(0, -26 - z);
  return -Math.atan(0.0024 * t);
}

function bank(x0, x1, z0, z1, y0, y1, mat, kit, opts = {}) {
  /* concrete strip following the curved street; x0/x1 relative to centerline */
  const mb = kit.part(mat);
  const n = opts.segments || 56;
  addGridSurface(mb, (u, v) => {
    const z = lerp(z0, z1, v);
    const c = roadCenter(z);
    return [c + lerp(x0, x1, u), y0, z];
  }, opts.nu || 1, n, {
    hintNormal: [opts.nx || 0, opts.ny === undefined ? 1 : opts.ny, opts.nz || 0],
    uvFn: opts.uvFn || ((p) => [p[0] / (opts.tile || 2.0), p[2] / (opts.tile || 2.0)]),
  });
  if (y1 !== undefined && y1 !== y0) {
    /* vertical lip along the inner edge */
  }
}

function quadStrip(mb, pts, tile, normalHint) {
  /* pts: list of [x,y,z] quads across segments (4 per strip); used for road stripes */
  for (let i = 0; i + 3 < pts.length; i += 4) {
    const P = [pts[i], pts[i + 1], pts[i + 2], pts[i + 3]];
    let n = vnorm(vcross(vsub(P[1], P[0]), vsub(P[3], P[0])));
    if (normalHint && vdot(n, normalHint) < 0) n = [-n[0], -n[1], -n[2]];
    addPoly(mb, P, n, P.map((p) => [p[0] / tile, p[2] / tile]));
  }
}

/* ================================================================ ground / street */
export function addGround(kit) {
  const rng = makeRng(1207);
  /* broad lawn */
  addGridSurface(kit.part('grass'), (u, v) => {
    const x = lerp(-85, 90, u), z = lerp(-155, 22, v);
    const y = -0.045 + 0.012 * Math.sin(x * 0.37) * Math.sin(z * 0.29);
    return [x, y, z];
  }, 28, 56, { hintNormal: [0, 1, 0], uvFn: (p) => [p[0] / 4.2, p[2] / 4.2] });

  const z0 = 16, z1 = -112;
  /* asphalt carriageway */
  addGridSurface(kit.part('asphalt'), (u, v) => {
    const z = lerp(z0, z1, v);
    const c = roadCenter(z);
    return [c + lerp(-3.50, 3.50, u), 0.0, z];
  }, 2, 72, { hintNormal: [0, 1, 0], uvFn: (p) => [p[0] / 5.0, p[2] / 5.0] });

  /* left/right sidewalk ribbons */
  bank(-5.30, -3.74, z0, z1, 0.135, 0.135, 'sidewalk', kit, { tile: 1.8, segments: 72, nu: 1 });
  bank(3.74, 5.30, z0, z1, 0.135, 0.135, 'sidewalk', kit, { tile: 1.8, segments: 72, nu: 1 });
  /* curb top caps */
  bank(-3.78, -3.50, z0, z1, 0.148, 0.148, 'curb', kit, { tile: 1.3, segments: 72, nu: 1 });
  bank(3.50, 3.78, z0, z1, 0.148, 0.148, 'curb', kit, { tile: 1.3, segments: 72, nu: 1 });
  /* curb faces */
  addGridSurface(kit.part('curb'), (u, v) => {
    const z = lerp(z0, z1, v); const c = roadCenter(z);
    return [c - 3.50, lerp(0.0, 0.148, u), z];
  }, 1, 72, { hintNormal: [1, 0, 0], uvFn: (p) => [p[2] / 1.2, p[1] / 1.2] });
  addGridSurface(kit.part('curb'), (u, v) => {
    const z = lerp(z0, z1, v); const c = roadCenter(z);
    return [c + 3.50, lerp(0.0, 0.148, u), z];
  }, 1, 72, { hintNormal: [-1, 0, 0], uvFn: (p) => [p[2] / 1.2, p[1] / 1.2] });
  /* outer sidewalk edges (tiny vertical faces into the grass) */
  addGridSurface(kit.part('curb'), (u, v) => {
    const z = lerp(z0, z1, v); const c = roadCenter(z);
    return [c - 5.30, lerp(-0.02, 0.135, u), z];
  }, 1, 56, { hintNormal: [-1, 0, 0], uvFn: (p) => [p[2] / 1.2, p[1] / 1.2] });
  addGridSurface(kit.part('curb'), (u, v) => {
    const z = lerp(z0, z1, v); const c = roadCenter(z);
    return [c + 5.30, lerp(-0.02, 0.135, u), z];
  }, 1, 56, { hintNormal: [1, 0, 0], uvFn: (p) => [p[2] / 1.2, p[1] / 1.2] });

  /* double yellow dashed centreline */
  const ym = kit.part('road_yellow');
  for (let zi = 7.0; zi > -92.0; zi -= 6.4) {
    for (const off of [-0.13, 0.13]) {
      const pts = [];
      const n = 3;
      for (let j = 0; j < n; j++) {
        const za = zi - j * (2.3 / n), zb = zi - (j + 1) * (2.3 / n);
        const ca = roadCenter(za) + off, cb = roadCenter(zb) + off;
        const w = 0.055;
        pts.push([ca - w, 0.014, za], [ca + w, 0.014, za], [cb + w, 0.014, zb], [cb - w, 0.014, zb]);
      }
      quadStrip(ym, pts, 2.0, [0, 1, 0]);
    }
  }
  /* asphalt repair patches + manhole cover */
  const patch = kit.part('asphalt_patch');
  addPoly(patch, [[1.2, 0.008, -2.4], [4.6, 0.008, -2.4], [4.8, 0.008, -6.4], [1.0, 0.008, -6.2]], [0, 1, 0],
    [[0, 0], [1, 0], [1, 1], [0, 1]]);
  addPoly(patch, [[-1.1, 0.008, -9.0], [1.0, 0.008, -9.3], [1.3, 0.008, -12.0], [-0.8, 0.008, -11.7]], [0, 1, 0],
    [[0, 0], [1, 0], [1, 1], [0, 1]]);
  addCylinder(kit.part('metal_bar'), [1.4, 0.006, -5.2], [1.4, 0.017, -5.2], 0.38, 0.38, 22, { rows: 1 });
  addCylinder(kit.part('asphalt_patch'), [1.4, 0.018, -5.2], [1.4, 0.019, -5.2], 0.29, 0.29, 22);
  /* road cracks: a few dark narrow strips */
  for (let i = 0; i < 7; i++) {
    const zz = -3 - i * 4.6 - rng() * 1.5;
    const c = roadCenter(zz);
    addBevelBox(patch, c + rng.range(-2.6, 2.6), 0.012, zz, rng.range(0.05, 0.1), 0.008, rng.range(0.7, 1.8),
      { bevel: 0.004, rot: [0, rng.range(-0.7, 0.7), 0] });
  }

  /* left concrete driveway (blue SUV) */
  addBevelBox(kit.part('concrete'), -4.25, 0.10, -14.15, 5.9, 0.10, 3.15, { bevel: 0.025, rot: [0, -0.04, 0], uvTile: 1.6 });
  addBevelBox(kit.part('concrete'), -1.35, 0.065, -14.15, 2.6, 0.11, 3.15, { bevel: 0.02, rot: [0.0, -0.04, 0.0], uvTile: 1.6 });
  /* front walk to house 1 and house 2 */
  const walk = (p0, p1, width, mat = 'sidewalk') => {
    const dx = p1[0] - p0[0], dz = p1[1] - p0[1];
    const len = Math.sqrt(dx * dx + dz * dz);
    const ang = Math.atan2(-dz, dx);
    addBevelBox(kit.part(mat), (p0[0] + p1[0]) * 0.5, 0.102, (p0[1] + p1[1]) * 0.5, len, 0.075, width, { bevel: 0.025, rot: [0, ang, 0], uvTile: 1.5 });
  };
  walk([-2.15, -7.8], [-7.6, -11.3], 1.25);
  walk([-2.15, -10.0], [-5.2, -14.2], 1.1);
  walk([-2.15, -14.5], [-3.3, -15.0], 1.1);
  /* a few stepping stones/paver borders in the lawns */
  for (let i = 0; i < 9; i++) {
    addBevelBox(kit.part('concrete_pale'), -6.2 - i * 0.35 + rng.range(-0.1, 0.1), 0.055, -9.2 - i * 0.45,
      0.62, 0.07, 0.42, { bevel: 0.025, rot: [0, rng.range(-0.25, 0.25), 0], uvTile: 1.1 });
  }
}

/* ================================================================ houses & town */
export function addHouses(kit) {
  /* hero house (white clapboard, orange roof, brick chimney added separately) */
  const h1 = buildHouse({
    w: 13.6, d: 6.8, wallH: 4.86, roofH: 2.46,
    wall: 'wall_white', roof: 'roof_orange', trim: 'trim_white', shutter: null,
    door: 'trim_green', ridge: 'x', overhang: 0.58, floors: 2,
    front: [
      { x: -5.05, level: 'hi', w: 1.02, h: 1.55 },
      { x: -2.05, level: 'hi', w: 1.10, h: 1.55 },
      { x: 1.10, level: 'hi', w: 1.02, h: 1.55 },
      { x: 3.95, level: 'hi', w: 1.12, h: 1.55, shutter: false },
      { x: -5.15, level: 'lo', w: 1.08, h: 1.62, shutter: false },
      { x: -2.15, level: 'lo', w: 1.05, h: 1.62, shutter: false },
      { x: 3.75, level: 'lo', w: 1.30, h: 1.70, shutter: false },
      { x: 1.05, level: 'lo', door: true, w: 1.0, sidelights: true },
    ],
    sides: [
      { side: -1, z: -1.15, y: 3.55, w: 1.02, h: 1.55 },
      { side: -1, z: -1.15, y: 1.55, w: 1.02, h: 1.62 },
      { side: 1, z: -1.0, y: 3.55, w: 1.0, h: 1.5 },
      { side: 1, z: 1.2, y: 3.55, w: 1.0, h: 1.5 },
    ],
    porch: {
      x0: -0.1, x1: 6.55, depth: 1.95, postH: 2.42,
      columns: [0.18, 1.7, 4.65, 6.38], stepsX: 2.75, stepW: 1.75, gap: [[1.8, 3.75]],
    },
    downspouts: true,
    dormer: { x: -1.8, w: 1.5, d: 1.25, h: 0.95 },
  });
  kit.merge(h1, xf([-14.35, 0, -17.4], [0, 0.14, 0]));
  addChimney(kit, -16.35, -13.05, 8.75, { width: 1.82, baseY: 0 });

  /* ridge ornament on the hero house */
  const brass = kit.part('brass');
  addCylinder(brass, [-10.7, 7.88, -17.1], [-10.7, 8.74, -17.1], 0.028, 0.016, 6);
  addSphere(brass, [-10.7, 8.81, -17.1], 0.095, 0.11, 0.095, 8, 5);
  addBevelBox(brass, -10.7, 8.93, -17.1, 0.34, 0.035, 0.035, { bevel: 0.012, rot: [0, 0.5, 0.3] });

  /* second white house with green shutters + gable porch */
  const h2 = buildHouse({
    w: 7.4, d: 5.6, wallH: 3.55, roofH: 1.32,
    wall: 'wall_white', roof: 'roof_brown', trim: 'trim_white', shutter: 'shutter_green',
    door: 'trim_green', ridge: 'z', overhang: 0.46, floors: 2,
    front: [
      { x: -2.5, level: 'hi', w: 0.82, h: 1.02 },
      { x: 2.45, level: 'hi', w: 0.82, h: 1.02 },
      { x: -2.5, level: 'lo', w: 0.92, h: 1.22 },
      { x: 2.35, level: 'lo', door: true, w: 0.92, sidelights: false },
    ],
    sides: [
      { side: -1, z: -0.7, y: 2.95, w: 0.8, h: 1.0 },
      { side: -1, z: -0.7, y: 1.22, w: 0.85, h: 1.15 },
    ],
    porch: {
      x0: -3.35, x1: 3.35, depth: 1.55, postH: 2.05,
      columns: [-3.1, -0.95, 0.95, 3.1], stepsX: 2.3, stepW: 1.35, gap: [[1.55, 3.0]],
    },
    downspouts: true,
  });
  kit.merge(h2, xf([-8.15, 0, -18.7], [0, 0.06, 0]));

  /* third left-side house (cream, later Victorian) */
  const h3 = buildHouse({
    w: 9.2, d: 6.4, wallH: 4.8, roofH: 2.4, wall: 'wall_cream', roof: 'roof_dark', trim: 'trim_cream',
    door: 'wood_brown', ridge: 'z', shutter: 'shutter_blue', floors: 2, overhang: 0.5,
    front: [
      { x: -2.9, level: 'hi', w: 0.95, h: 1.35 }, { x: 2.9, level: 'hi', w: 0.95, h: 1.35 },
      { x: -2.9, level: 'lo', w: 1.05, h: 1.55 }, { x: 2.55, level: 'lo', door: true, w: 0.95 },
      { x: 0.3, level: 'lo', w: 1.0, h: 1.55, shutter: false },
    ],
    porch: { x0: -3.9, x1: 3.9, depth: 1.7, postH: 2.35, columns: [-3.65, -0.8, 1.1, 3.65], stepsX: 2.55, stepW: 1.4, gap: [[1.85, 3.25]] },
  });
  kit.merge(h3, xf([-16.2, 0, -31.2], [0, 0.05, 0]));

  /* orange/terracotta houses receding along the bend */
  const h4 = buildHouse({
    w: 8.6, d: 6.4, wallH: 4.6, roofH: 2.4, wall: 'wall_orange', roof: 'roof_dark', trim: 'trim_cream',
    door: 'trim_dark', ridge: 'x', shutter: 'shutter_green', floors: 2, overhang: 0.5,
    front: [
      { x: -2.6, level: 'hi', w: 0.92, h: 1.3 }, { x: 0.2, level: 'hi', w: 0.92, h: 1.3 }, { x: 2.8, level: 'hi', w: 0.92, h: 1.3 },
      { x: -2.6, level: 'lo', w: 1.05, h: 1.5 }, { x: 2.4, level: 'lo', door: true, w: 0.95 }, { x: 0.3, level: 'lo', w: 1.05, h: 1.5 },
    ],
    porch: { x0: 0.9, x1: 3.9, depth: 1.5, postH: 2.3, columns: [1.1, 3.7], stepsX: 2.4, stepW: 1.2, gap: [[1.8, 3.0]] },
  });
  kit.merge(h4, xf([-10.0, 0, -45.0], [0, 0.08, 0]));

  const h5 = buildHouse({
    w: 9.6, d: 6.8, wallH: 5.2, roofH: 2.5, wall: 'wall_yellow', roof: 'roof_dark', trim: 'trim_white',
    door: 'trim_green', ridge: 'z', shutter: 'shutter_green', floors: 2, overhang: 0.48,
    front: [
      { x: -3.0, level: 'hi', w: 0.95, h: 1.35 }, { x: 3.0, level: 'hi', w: 0.95, h: 1.35 },
      { x: -3.0, level: 'lo', w: 1.05, h: 1.55 }, { x: 2.6, level: 'lo', door: true, w: 0.95 },
      { x: 0.1, level: 'lo', w: 1.05, h: 1.55 },
    ],
    porch: { x0: -4.0, x1: 4.0, depth: 1.7, postH: 2.4, columns: [-3.75, -0.9, 1.2, 3.75], stepsX: 2.6, stepW: 1.4, gap: [[1.9, 3.3]] },
  });
  kit.merge(h5, xf([-20.5, 0, -45.5], [0, 0.10, 0]));

  const h6 = buildHouse({
    w: 8.2, d: 6.0, wallH: 4.4, roofH: 2.2, wall: 'wall_blue', roof: 'roof_orange', trim: 'trim_white',
    door: 'trim_dark', ridge: 'x', shutter: 'shutter_white', floors: 2, overhang: 0.46,
    front: [
      { x: -2.2, level: 'hi', w: 0.9, h: 1.25 }, { x: 2.2, level: 'hi', w: 0.9, h: 1.25 },
      { x: -2.2, level: 'lo', w: 1.0, h: 1.45 }, { x: 2.0, level: 'lo', door: true, w: 0.92 }, { x: 0.1, level: 'lo', w: 1.0, h: 1.45 },
    ],
    porch: { x0: 0.5, x1: 3.2, depth: 1.4, postH: 2.15, columns: [0.7, 3.0], stepsX: 1.8, stepW: 1.2, gap: [[1.2, 2.4]] },
  });
  kit.merge(h6, xf([-11.5, 0, -57.0], [0, 0.06, 0]));

  /* right-side houses across the street (mostly seen beyond the white sheet) */
  const r1 = buildHouse({
    w: 8.4, d: 6.2, wallH: 4.7, roofH: 2.2, wall: 'wall_sage', roof: 'roof_dark', trim: 'trim_white',
    door: 'trim_dark', ridge: 'x', shutter: 'shutter_white', floors: 2, overhang: 0.45,
    front: [
      { x: -2.4, level: 'hi', w: 0.9, h: 1.25 }, { x: 2.4, level: 'hi', w: 0.9, h: 1.25 },
      { x: -2.4, level: 'lo', w: 1.05, h: 1.45 }, { x: 2.2, level: 'lo', door: true, w: 0.92 }, { x: 0.0, level: 'lo', w: 1.0, h: 1.45 },
    ],
  });
  kit.merge(r1, xf([14.5, 0, -19.5], [0, -0.05, 0]));

  const r2 = buildHouse({
    w: 10.0, d: 7.0, wallH: 5.4, roofH: 2.6, wall: 'wall_cream', roof: 'roof_orange', trim: 'trim_white',
    door: 'trim_green', ridge: 'z', shutter: 'shutter_green', floors: 2, overhang: 0.5,
    front: [
      { x: -3.1, level: 'hi', w: 0.95, h: 1.35 }, { x: 3.1, level: 'hi', w: 0.95, h: 1.35 },
      { x: -3.1, level: 'lo', w: 1.1, h: 1.55 }, { x: 2.5, level: 'lo', door: true, w: 0.95 }, { x: 0.0, level: 'lo', w: 1.1, h: 1.55 },
    ],
    porch: { x0: -4.1, x1: 4.1, depth: 1.7, postH: 2.45, columns: [-3.8, -1.2, 1.0, 3.8], stepsX: 2.5, stepW: 1.4, gap: [[1.8, 3.2]] },
  });
  kit.merge(r2, xf([16.3, 0, -31.5], [0, -0.08, 0]));

  /* red-brick civic landmark with a white cornice and small clock tower */
  const civic = buildHouse({
    w: 10.2, d: 7.6, wallH: 7.0, roofH: 1.4, wall: 'wall_red', roof: 'roof_dark', trim: 'trim_white',
    door: 'trim_green', ridge: 'x', overhang: 0.35, floors: 3,
    front: [
      { x: -3.5, y: 1.35, w: 1.0, h: 1.65, shutter: false }, { x: -1.2, y: 1.35, w: 1.0, h: 1.65, shutter: false },
      { x: 1.2, y: 1.35, w: 1.0, h: 1.65, shutter: false }, { x: 3.5, y: 1.35, w: 1.0, h: 1.65, shutter: false },
      { x: -3.5, y: 3.75, w: 1.0, h: 1.65, shutter: false }, { x: -1.2, y: 3.75, w: 1.0, h: 1.65, shutter: false },
      { x: 1.2, y: 3.75, w: 1.0, h: 1.65, shutter: false }, { x: 3.5, y: 3.75, w: 1.0, h: 1.65, shutter: false },
      { x: -3.5, y: 5.95, w: 0.92, h: 1.25, shutter: false }, { x: 3.5, y: 5.95, w: 0.92, h: 1.25, shutter: false },
      { x: 0.0, y: 1.15, door: true, w: 1.4, h: 2.5, sidelights: true, hood: false },
      { x: 0.0, y: 5.95, w: 1.0, h: 1.15, shutter: false },
    ],
    downspouts: false,
  });
  /* white pilasters and cornice bands on the landmark */
  {
    const ck = new Kit();
    const trim = ck.part('trim_white');
    for (const xx of [-4.9, -2.35, 2.35, 4.9]) addBevelBox(trim, xx, 3.8, 3.82, 0.26, 6.7, 0.16, { bevel: 0.03 });
    addBevelBox(trim, 0, 7.62, 3.8, 10.6, 0.34, 0.28, { bevel: 0.04 });
    addBevelBox(trim, 0, 2.85, 3.8, 10.4, 0.22, 0.22, { bevel: 0.035 });
    addBevelBox(trim, 0, 5.25, 3.8, 10.4, 0.20, 0.20, { bevel: 0.035 });
    /* clock tower over the entrance */
    addBox(ck.part('wall_red'), 0, 8.35, 2.4, 2.0, 2.0, 2.0, { uvTile: 1.2 });
    addBox(trim, 0, 9.42, 2.4, 2.25, 0.20, 2.25, { uvTile: 0.8 });
    addCylinder(ck.part('roof_dark'), [0, 9.52, 2.4], [0, 10.7, 2.4], 1.4, 0.04, 4);
    addCylinder(trim, [0, 10.65, 2.4], [0, 11.35, 2.4], 0.04, 0.012, 6);
    addCylinder(ck.part('trim_white'), [0, 8.5, 3.42], [0, 8.5, 3.46], 0.46, 0.46, 20);
    addCylinder(ck.part('trim_dark'), [0, 8.5, 3.455], [0, 8.5, 3.48], 0.39, 0.39, 20);
    addCylinder(ck.part('trim_white'), [0, 8.5, 3.475], [0, 8.5, 3.49], 0.31, 0.31, 20);
    kit.merge(ck, xf([5.7, 0, -71.5], [0, 0.0, 0]));
  }
  kit.merge(civic, xf([5.7, 0, -71.5], [0, 0.0, 0]));

  /* further distant roofs to fill the horizon */
  const farDefs = [
    [-8.0, -69.0, 8.0, 6.0, 'wall_cream', 'roof_dark', 0.0],
    [5.5, -72.0, 9.0, 6.8, 'wall_white', 'roof_orange', -0.05],
    [16.0, -63.0, 8.5, 6.3, 'wall_yellow', 'roof_dark', -0.1],
    [-22.0, -62.0, 9.0, 6.6, 'wall_sage', 'roof_dark', 0.08],
  ];
  for (let i = 0; i < farDefs.length; i++) {
    const [x, z, w, d, wall, roof, rot] = farDefs[i];
    const fh = buildHouse({
      w, d, wallH: 4.3, roofH: 2.1, wall, roof, trim: 'trim_cream', ridge: i % 2 ? 'x' : 'z',
      floors: 2, overhang: 0.42, shutter: i % 2 ? 'shutter_green' : 'shutter_blue',
      front: [
        { x: -w * 0.28, level: 'hi', w: 0.85, h: 1.15 }, { x: w * 0.28, level: 'hi', w: 0.85, h: 1.15 },
        { x: -w * 0.28, level: 'lo', w: 1.0, h: 1.4 }, { x: w * 0.22, level: 'lo', door: true, w: 0.9 },
      ],
    });
    kit.merge(fh, xf([x, 0, z], [0, rot, 0]));
  }
}

/* ================================================================ hardware store + deck + fence */
export function addStoreAndFence(kit) {
  const store = buildHouse({
    w: 15.0, d: 7.0, wallH: 3.8, roofH: 1.25, wall: 'wall_store', roof: 'roof_dark', trim: 'trim_cream',
    door: 'trim_dark', ridge: 'x', overhang: 0.28, floors: 1, foundation: 'foundation',
    front: [
      { x: -5.0, y: 1.35, w: 1.15, h: 1.9, shutter: false },
      { x: -2.8, y: 1.35, w: 1.15, h: 1.9, shutter: false },
      { x: 2.6, y: 1.35, w: 1.15, h: 1.9, shutter: false },
      { x: 4.8, y: 1.35, w: 1.15, h: 1.9, shutter: false },
      { x: 0.0, y: 1.1, door: true, w: 1.3, h: 2.05, hood: false },
    ],
    downspouts: false,
  });
  /* sign band + awning + sign plane (texture text: HOW HARDWARE) */
  const trim = store.part('trim_cream');
  addBevelBox(trim, -4.2, 3.42, 3.58, 7.4, 0.80, 0.14, { bevel: 0.035 });
  addBevelBox(store.part('trim_dark'), -4.2, 2.96, 3.72, 7.8, 0.12, 0.42, { bevel: 0.025 });
  const sb = store.part('sign_hardware');
  addPoly(sb, [[-7.2, 3.10, 3.66], [-1.0, 3.10, 3.66], [-1.0, 3.73, 3.66], [-7.2, 3.73, 3.66]], [0, 0, 1],
    [[0, 1], [1, 1], [1, 0], [0, 0]]);
  kit.merge(store, xf([-33.5, 0, -27.8], [0, 0.10, 0]));

  /* orange wooden deck + stairs in front-left of the store */
  const dk = new Kit();
  const wood = dk.part('wood_orange');
  const dark = dk.part('wood_dark');
  addBevelBox(wood, -2.0, 1.28, 3.2, 6.6, 0.18, 2.8, { bevel: 0.035, uvTile: 1.3 });
  for (let i = 0; i < 5; i++) addBevelBox(wood, -5.1 + i * 1.55, 1.15, 3.2, 0.17, 0.3, 2.9, { bevel: 0.025 });
  for (let i = 0; i < 7; i++) addBevelBox(wood, -4.8 + i * 0.95, 0.94, 4.72, 0.92, 0.14, 0.36, { bevel: 0.025, uvTile: 1.1 });
  /* stairs descending to the right */
  for (let i = 0; i < 7; i++) {
    addBevelBox(wood, 2.0 + i * 0.30, 1.16 - i * 0.16, 2.8, 0.36, 0.14, 2.3, { bevel: 0.025, uvTile: 1.1 });
  }
  for (const zz of [1.7, 3.9]) {
    addBevelBox(wood, 2.95, 1.42, zz, 3.0, 0.13, 0.14, { bevel: 0.025, rot: [0, 0, -0.49] });
    for (let i = 0; i < 5; i++) addBevelBox(wood, 1.8 + i * 0.58, 0.66 - i * 0.16, zz, 0.12, 0.95, 0.12, { bevel: 0.025 });
  }
  /* railing along the deck front (except the stair opening) */
  addBevelBox(wood, -3.1, 2.08, 4.48, 4.5, 0.11, 0.13, { bevel: 0.025 });
  addBevelBox(wood, -3.1, 1.52, 4.48, 4.5, 0.09, 0.10, { bevel: 0.02 });
  for (let i = 0; i < 9; i++) addBevelBox(wood, -5.1 + i * 0.5, 1.8, 4.48, 0.085, 0.62, 0.085, { bevel: 0.02 });
  for (const xx of [-5.25, -3.1, -0.95]) addBevelBox(wood, xx, 1.86, 4.48, 0.16, 1.05, 0.16, { bevel: 0.03 });
  kit.merge(dk, xf([-33.5, 0, -27.8], [0, 0.10, 0]));

  /* low orange rail fence at the left edge of the lawn */
  const fk = new Kit();
  const fw = fk.part('wood_orange');
  for (let i = 0; i < 4; i++) {
    addBevelBox(fw, -17.4 + i * 1.55, 0.62, -3.1 - i * 0.07, 0.17, 1.15, 0.17, { bevel: 0.035 });
    addBevelBox(fw, -17.4 + i * 1.55, 1.22, -3.1 - i * 0.07, 0.24, 0.10, 0.24, { bevel: 0.03 });
  }
  for (const yy of [0.48, 0.88]) {
    addBevelBox(fw, -15.1, yy, -3.2, 5.2, 0.16, 0.08, { bevel: 0.03, rot: [0, 0.045, 0] });
  }
  kit.merge(fk, xf([0, 0, 0], [0, 0, 0]));

  /* a few crates/sawhorses under the deck for busy silhouette */
  addBevelBox(kit.part('wood_dark'), -31.6, 0.42, -24.6, 0.9, 0.8, 0.8, { bevel: 0.04, rot: [0, 0.2, 0] });
  addBevelBox(kit.part('wood_brown'), -30.2, 0.35, -24.1, 0.7, 0.65, 0.7, { bevel: 0.04, rot: [0, -0.1, 0] });

  /* bold orange wooden staircase descending from the store deck toward the
     street corner (the reference has a prominent timber stair at far left) */
  {
    const sk = new Kit();
    const wood = sk.part('wood_orange');
    const dark = sk.part('wood_dark');
    for (let i = 0; i < 7; i++) {
      addBevelBox(wood, -36.0 - i * 0.47, 0.29 + i * 0.155, -21.8, 0.52, 0.14, 1.95, { bevel: 0.03, uvTile: 1.0 });
      addBevelBox(dark, -36.0 - i * 0.47, 0.21 + i * 0.155, -21.8, 0.42, 0.12, 1.8, { bevel: 0.02 });
    }
    addBevelBox(wood, -40.25, 1.31, -21.8, 1.15, 0.16, 2.05, { bevel: 0.035, uvTile: 1.2 });
    for (const zz of [-22.82, -20.78]) {
      addBevelBox(wood, -38.0, 1.72, zz, 4.0, 0.11, 0.12, { bevel: 0.025, rot: [0, 0, 0.56] });
      addBevelBox(wood, -38.0, 1.25, zz, 4.0, 0.08, 0.10, { bevel: 0.02, rot: [0, 0, 0.56] });
      for (let i = 0; i < 4; i++) {
        const xx = -39.8 + i * 1.15;
        const yy = 0.47 + (xx + 36.0) * 0.32;
        addBevelBox(wood, xx, yy + 0.42, zz, 0.13, 1.05, 0.13, { bevel: 0.025 });
        addBevelBox(wood, xx, yy + 0.92, zz, 0.19, 0.09, 0.19, { bevel: 0.025 });
      }
    }
    kit.merge(sk, xf([0, 0, 0], [0, 0, 0]));
  }
}

/* ================================================================ vegetation */
function addUrnPlant(kit, x, z, s = 1.0, seed = 1) {
  const rng = makeRng(seed);
  const white = kit.part('urn_white');
  addCylinder(white, [x, 0, z], [x, 0.12 * s, z], 0.25 * s, 0.22 * s, 14, { uvTile: 0.8 });
  addCylinder(white, [x, 0.12 * s, z], [x, 0.26 * s, z], 0.12 * s, 0.17 * s, 14, { uvTile: 0.8 });
  addSphere(white, [x, 0.62 * s, z], 0.34 * s, 0.30 * s, 0.34 * s, 16, 9, { uvTile: 0.8 });
  addCylinder(white, [x, 0.78 * s, z], [x, 0.90 * s, z], 0.30 * s, 0.37 * s, 16, { uvTile: 0.8, caps: false });
  addTorus(white, [x, 0.90 * s, z], [0, 1, 0], 0.36 * s, 0.04 * s, 20, 7);
  addCylinder(white, [x, 0.30 * s, z], [x, 0.44 * s, z], 0.20 * s, 0.26 * s, 14, { uvTile: 0.8 });
  addFoliage(kit.part('leaves_sun'), [x, 1.22 * s, z], 0.48 * s, 0.40 * s, 0.48 * s, 34, rng, { sizeMin: 0.30, sizeMax: 0.58, tiles: 4, shell: 0.45 });
  addFoliage(kit.part('leaves'), [x + 0.1 * s, 1.18 * s, z - 0.05 * s], 0.38 * s, 0.34 * s, 0.38 * s, 18, rng, { sizeMin: 0.28, sizeMax: 0.52, tiles: 4, shell: 0.5 });
  const fm = ['flower_red', 'flower_pink', 'flower_white', 'flower_yellow'];
  for (let i = 0; i < 12; i++) {
    const a = rng() * TAU, rr = rng.range(0.15, 0.48) * s;
    addSphere(kit.part(fm[i % fm.length]), [x + Math.cos(a) * rr, (1.28 + rng() * 0.22) * s, z + Math.sin(a) * rr],
      0.06 * s, 0.05 * s, 0.06 * s, 7, 4);
  }
}

export function addVegetation(kit) {
  const rng = makeRng(4117);
  const trees = [
    { p: [-24.2, 0, -10.2], h: 8.8, r: 2.75, tr: 0.34, seed: 11, limbs: 7 },
    { p: [-27.5, 0, -20.0], h: 7.8, r: 2.6, tr: 0.30, seed: 12, leafMats: ['leaves_red', 'leaves', 'leaves_deep'] },
    { p: [-11.7, 0, -11.3], h: 6.2, r: 2.45, tr: 0.26, seed: 13, limbs: 6 },
    { p: [-6.4, 0, -15.2], h: 5.8, r: 1.9, tr: 0.24, seed: 14, limbs: 5 },
    { p: [-0.6, 0, -21.6], h: 7.2, r: 2.55, tr: 0.28, seed: 15, limbs: 7 },
    { p: [10.8, 0, -13.5], h: 7.6, r: 2.8, tr: 0.27, seed: 16 },
    { p: [13.5, 0, -27.0], h: 8.4, r: 3.0, tr: 0.28, seed: 17 },
    { p: [-17.5, 0, -34.0], h: 8.2, r: 3.0, tr: 0.28, seed: 18 },
    { p: [-27.8, 0, -36.0], h: 8.6, r: 3.2, tr: 0.30, seed: 19 },
    { p: [-10.0, 0, -39.0], h: 7.2, r: 2.7, tr: 0.25, seed: 20 },
    { p: [-3.2, 0, -40.5], h: 7.0, r: 2.6, tr: 0.25, seed: 21 },
    { p: [8.5, 0, -36.0], h: 7.4, r: 2.6, tr: 0.25, seed: 22 },
    { p: [17.5, 0, -42.0], h: 8.0, r: 2.8, tr: 0.28, seed: 23 },
    { p: [-22.0, 0, -52.0], h: 8.4, r: 3.0, tr: 0.29, seed: 24 },
    { p: [-10.5, 0, -65.0], h: 8.0, r: 2.9, tr: 0.27, seed: 25 },
    { p: [17.0, 0, -58.0], h: 8.5, r: 3.0, tr: 0.28, seed: 26 },
    { p: [15.5, 0, -68.0], h: 7.2, r: 2.8, tr: 0.26, seed: 27 },
    { p: [-19.0, 0, -66.0], h: 8.8, r: 3.2, tr: 0.31, seed: 28 },
    { p: [23.0, 0, -75.0], h: 9.0, r: 3.2, tr: 0.30, seed: 29 },
    { p: [-33.0, 0, -46.0], h: 9.0, r: 3.2, tr: 0.31, seed: 30 },
  ];
  for (const t of trees) {
    const cfg = {
      height: t.h, radius: t.r, trunkR: t.tr, seed: t.seed, limbs: t.limbs || 6,
      leafMats: t.leafMats || ['leaves', 'leaves_sun', 'leaves_deep'],
      lean: [rng.range(-0.35, 0.35), rng.range(-0.3, 0.3)],
    };
    kit.merge(buildTree(cfg), xf(t.p));
  }

  /* foundation shrubs, border bushes and flower accents */
  const bushes = [
    [-21.4, -12.1, 0.9, 'flower_red'], [-19.4, -12.4, 1.0, 'flower_white'], [-16.8, -12.6, 0.86, 'flower_pink'],
    [-14.3, -12.9, 0.82, 'flower_red'], [-12.2, -12.8, 0.8, 'flower_yellow'], [-11.4, -15.5, 0.8, 'flower_pink'],
    [-5.1, -15.7, 0.78, 'flower_white'], [-4.6, -13.2, 0.6, 'flower_red'],
    [-13.0, -7.6, 0.72, null], [-10.9, -8.7, 0.6, null], [-6.7, -2.2, 0.72, 'flower_yellow'],
    [-2.9, -9.4, 0.78, 'flower_red'], [-1.4, -10.1, 0.62, 'flower_pink'], [-3.1, -5.8, 0.56, null],
    [-26.3, -21.8, 1.15, null], [-24.1, -20.8, 0.8, null], [-5.6, -16.4, 0.7, null],
    [10.8, -9.5, 1.05, null], [12.0, -16.6, 0.92, 'flower_white'], [10.2, -21.0, 0.9, null],
    [-2.3, -15.5, 0.55, 'flower_yellow'], [-6.8, -12.0, 0.62, null], [-1.0, -5.2, 0.48, null],
  ];
  for (let i = 0; i < bushes.length; i++) {
    const [x, z, r, flower] = bushes[i];
    const b = buildBush({
      radius: r, height: r * 0.68, blobs: 4, count: 18, seed: 700 + i,
      leafMats: i % 3 === 0 ? ['leaves_deep', 'leaves'] : ['leaves', 'leaves_sun', 'leaves_deep'],
      flowers: flower ? { mat: flower, count: 7 } : null,
    });
    kit.merge(b, xf([x, 0.08, z], [0, rng.range(0, TAU), 0]));
  }
  /* small flower clusters & fallen leaves on the lawn */
  for (let i = 0; i < 90; i++) {
    const x = rng.range(-22, 8), z = rng.range(-22, 0);
    if (x > -1.9 && x < 7.0) continue;
    if (rng() < 0.62) {
      const fm = rng.pick(['flower_red', 'flower_white', 'flower_pink', 'flower_yellow']);
      addSphere(kit.part(fm), [x, 0.10, z], rng.range(0.04, 0.075), 0.04, rng.range(0.04, 0.075), 6, 4);
      addCylinder(kit.part('leaves_deep'), [x, 0.04, z], [x, 0.12, z], 0.012, 0.012, 5);
    } else {
      addBevelBox(kit.part(rng() < 0.5 ? 'leaves_deep' : 'leaves_sun'), x, 0.035, z, rng.range(0.08, 0.17), 0.012, rng.range(0.06, 0.13),
        { bevel: 0.008, rot: [0, rng.range(0, TAU), 0], uvRect: [0.05, 0.05, 0.2, 0.2] });
    }
  }
  /* white urn planters */
  addUrnPlant(kit, -5.0, -8.8, 1.0, 71);
  addUrnPlant(kit, -2.75, -12.2, 0.86, 72);
  addUrnPlant(kit, -12.9, -7.1, 0.9, 73);
}

/* ================================================================ street furniture / vehicles */
function addLampAt(kit, x, z, h, rotY = 0) {
  kit.merge(buildStreetLamp({ height: h }), xf([x, 0, z], [0, rotY, 0]));
}

function addMailbox(kit, x, z, brick = true) {
  if (brick) {
    const b = kit.part('brick_red');
    const cap = kit.part('concrete_pale');
    addBevelBox(b, x, 0.56, z, 0.44, 1.12, 0.44, { bevel: 0.035, uvTile: 0.9 });
    addBevelBox(cap, x, 1.16, z, 0.56, 0.09, 0.56, { bevel: 0.03, uvTile: 0.8 });
    addBevelBox(kit.part('black_paint'), x, 1.36, z + 0.02, 0.27, 0.25, 0.44, { bevel: 0.06, rot: [0, 0.06, 0] });
    addBevelBox(kit.part('black_paint'), x, 1.44, z + 0.2, 0.22, 0.09, 0.10, { bevel: 0.03, rot: [0.4, 0, 0] });
    addBevelBox(kit.part('light_red'), x + 0.12, 1.52, z - 0.02, 0.035, 0.18, 0.025, { bevel: 0.01, rot: [0, 0, 0.25] });
  } else {
    addCylinder(kit.part('wood_pale'), [x, 0, z], [x, 1.12, z], 0.06, 0.055, 8, { uvTile: 0.8 });
    addBevelBox(kit.part('car_blue'), x, 1.28, z, 0.36, 0.28, 0.48, { bevel: 0.07, rot: [0, 0.05, 0] });
    addBevelBox(kit.part('black_paint'), x, 1.30, z + 0.22, 0.27, 0.045, 0.06, { bevel: 0.015 });
  }
}

export function addStreetLife(kit) {
  /* lamps */
  addLampAt(kit, -4.95, -0.9, 4.55, 0.0);
  addLampAt(kit, roadCenter(-19) - 4.9, -19.0, 4.5, 0.15);
  addLampAt(kit, roadCenter(-36) - 4.9, -36.0, 4.5, 0.1);
  addLampAt(kit, roadCenter(-55) - 4.9, -55.0, 4.4, 0.05);
  addLampAt(kit, roadCenter(-74) - 4.9, -74.0, 4.4, 0.0);
  addLampAt(kit, roadCenter(-26) + 4.9, -26.0, 4.5, -0.15);
  addLampAt(kit, roadCenter(-44) + 4.9, -44.0, 4.5, -0.1);
  addLampAt(kit, roadCenter(-63) + 4.9, -63.0, 4.4, -0.05);

  /* stop + street-name signs */
  kit.merge(buildStreetSigns({ height: 3.18, stopY: 1.84, stopR: 0.35, nameY: 2.95, nameW: 1.34, nameH: 0.255 }),
    xf([-3.35, 0, -7.1], [0, 0.10, 0]));
  kit.merge(buildStreetSigns({ height: 3.0, stopY: 1.92, stopR: 0.31, nameY: 2.82, nameW: 1.0, nameH: 0.19 }),
    xf([roadCenter(-32) - 4.35, 0, -32.0], [0, 0.18, 0]));

  /* hydrants: the iconic red one by the stop sign, plus two far ones */
  kit.merge(buildHydrant({ scale: 1.02 }), xf([-2.42, 0, -8.9], [0, 0.35, 0]));
  kit.merge(buildHydrant({ scale: 0.8 }), xf([roadCenter(-30) - 4.1, 0, -30.5], [0, 0.5, 0]));
  kit.merge(buildHydrant({ scale: 0.85 }), xf([roadCenter(-51) - 4.2, 0, -51.0], [0, 0.2, 0]));
  kit.merge(buildHydrant({ scale: 0.8 }), xf([roadCenter(-14) + 4.0, 0, -14.0], [0, 2.5, 0]));

  /* mailboxes on the curb strips */
  addMailbox(kit, -1.65, -10.9, true);
  addMailbox(kit, -1.55, -5.2, false);
  addMailbox(kit, -1.75, -17.2, true);
  addMailbox(kit, 8.2, -15.0, false);

  /* cars: blue SUV on the left driveway, silver car further down, white van & school bus far away */
  kit.merge(buildCar({ kind: 'suv', paint: 'car_blue', width: 1.92, length: 4.55 }), xf([-1.9, 0.12, -14.2], [0, 0.10, 0]));
  kit.merge(buildCar({ kind: 'suv', paint: 'car_silver', width: 1.86, length: 4.4 }), xf([1.15, 0, -29.2], [0, 0.12, 0]));
  kit.merge(buildCar({ kind: 'suv', paint: 'car_white', width: 1.9, length: 4.5 }), xf([roadCenter(-39) - 2.2, 0, -39.0], [0, 0.08, 0]));
  kit.merge(buildCar({ kind: 'van', paint: 'car_white', width: 2.08, length: 5.2 }), xf([roadCenter(-47) + 0.9, 0, -47.0], [0, 0.02, 0]));
  kit.merge(buildCar({ kind: 'bus', paint: 'car_yellow' }), xf([roadCenter(-57) - 0.2, 0, -57.0], [0, 0.04, 0]));
  kit.merge(buildCar({ kind: 'suv', paint: 'car_red', width: 1.85, length: 4.3 }), xf([roadCenter(-34) - 2.0, 0, -34.0], [0, 0.14, 0]));

  /* a rolling green garden hose / edging accents near the blue car */
  const hose = kit.part('kiosk_green_light');
  for (let i = 0; i < 12; i++) {
    const a = i / 12 * Math.PI * 1.45;
    addCylinder(hose, [-11.6 + Math.cos(a) * 0.55, 0.16, -14.6 + Math.sin(a) * 0.4],
      [-11.6 + Math.cos(a + 0.14) * 0.55, 0.16, -14.6 + Math.sin(a + 0.14) * 0.4], 0.028, 0.028, 6);
  }
  /* a little teal wheelbarrow/toy left by the bushes */
  addBevelBox(kit.part('green_panel'), -6.9, 0.37, -11.7, 0.62, 0.34, 0.95, { bevel: 0.06, rot: [0.05, 0.45, 0.08] });
  addTorus(kit.part('rubber'), [-7.2, 0.26, -11.1], [0.35, 0, 1], 0.2, 0.04, 14, 6);
  addCylinder(kit.part('metal_bar'), [-6.75, 0.48, -12.0], [-6.4, 0.52, -12.6], 0.025, 0.025, 6);
}

/* ================================================================ sky dressing
 * A handful of large unlit alpha-blended cumulus cards, placed far beyond the
 * houses along the reference camera rays. This gives the bright storybook sky
 * of the screenshot while the engine's procedural weather sky supplies the
 * blue gradient; cloud sprites come from tools/gen_clouds.py.
 */
export function addSkyClouds(kit) {
  const yaw = 0.27;
  const right = [Math.cos(yaw), 0, -Math.sin(yaw)];
  const normal = [Math.sin(yaw), 0, Math.cos(yaw)];
  const cards = [
    [-94.8, 27.4, -80.9, 25.7, 12.9, 0],
    [-81.2, 32.4, -100.7, 18.7, 8.4, 2],
    [-46.4, 29.3, -104.9, 24.7, 11.2, 3],
    [-21.3, 33.0, -122.6, 36.5, 16.4, 1],
    [16.6, 44.6, -154.8, 50.5, 21.7, 1],
    [-138.2, 42.2, -101.4, 27.5, 12.4, 2],
  ];
  const cloud = kit.part('cloud');
  for (const [x, y, z, w, h, tile] of cards) {
    const col = tile % 2, row = Math.floor(tile / 2);
    const u0 = col * 0.5 + 0.01, u1 = col * 0.5 + 0.49;
    const v1 = 1 - row * 0.5 - 0.01, v0 = 1 - row * 0.5 - 0.49;
    const hw = w * 0.5, hh = h * 0.5;
    const P = [
      [x - right[0] * hw, y - hh, z - right[2] * hw],
      [x + right[0] * hw, y - hh, z + right[2] * hw],
      [x + right[0] * hw, y + hh, z + right[2] * hw],
      [x - right[0] * hw, y + hh, z - right[2] * hw],
    ];
    addPoly(cloud, P, normal, [[u0, v1], [u1, v1], [u1, v0], [u0, v0]]);
  }
}

/* ================================================================ full static set */
export function assembleWorld(kit) {
  addGround(kit);
  addHouses(kit);
  addStoreAndFence(kit);
  addVegetation(kit);
  addStreetLife(kit);
  /* green KEEP BACK kiosk on the lawn beside the sidewalk */
  kit.merge(buildKiosk(), xf([-3.02, 0.10, -1.2], [0, -0.04, 0]));
  /* rubble pile in the foreground and the haul truck/sheet/bales on the right */
  addRubble(kit);
  addHaul(kit);
  addSkyClouds(kit);
  /* loose cables across the sky, high above the street */
  const wire = kit.part('metal_black');
  for (let i = 0; i < 3; i++) {
    addCylinder(wire, [-12 + i * 9.0, 13.5 + i * 0.6, -42 - i * 3], [10 + i * 8.0, 12.0 + i * 0.4, -42 - i * 3], 0.025, 0.025, 5, { caps: false });
  }
}

/* ================================================================ first-person launcher kit */
export function assembleViewmodel(kit) {
  /* Build in canonical camera space, then squeeze it slightly and nudge it down
     so the sight ring lands on the reference's (1230, 610) and the bales / bed
     remain readable above the barrel. */
  const raw = new Kit();
  buildRocketLauncher(raw);
  kit.merge(raw, xf([0.06, -0.115, 0.0], [0, 0, 0], [0.78, 0.78, 1.0]));
  /* The M7 stencil sits on the camera-facing flank of the barrel. It is placed
     separately in camera space so it hugs the silhouette cleanly. */
  {
    const c = [0.290, -0.365, -0.990];
    const rx = -0.55;
    const hw = 0.040, hh = 0.020;
    const pts = [[-hw, -hh], [hw, -hh], [hw, hh], [-hw, hh]].map((p) => {
      const rr = rotVec(p[0], p[1], 0, 0, 0, rx);
      return [c[0] + rr[0], c[1] + rr[1], c[2] + rr[2]];
    });
    addPoly(kit.part('sign_label'), pts, [0, 0, 1], [[0, 1], [1, 1], [1, 0], [0, 0]]);
  }
}
