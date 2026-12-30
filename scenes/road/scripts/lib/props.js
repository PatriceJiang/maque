/* Larger hand-authored procedural set pieces: vehicles, the green KEEP BACK kiosk,
 * the haul truck / white curved sheet / strapped bales, rubble field and the
 * first-person rocket launcher. All geometry is emitted at runtime.
 */
import {
  TAU, lerp, clamp, makeRng, vadd, vsub, vmul, vdot, vcross, vlen, vnorm, vlerp, rotVec, xf, fbm2, smoothstep,
} from './mathx.js';
import {
  MB, Kit, addBox, addBevelBox, addCylinder, addTorus, addSphere, addRock, addGridSurface,
  addPoly, addQuadSmooth, addFoliage, addLeafCard,
} from './mesh.js';

/* ================================================================ vehicles */
function addWheel(kit, x, y, z, r, width, side = 1) {
  const tire = kit.part('rubber');
  const hub = kit.part('chrome');
  const dark = kit.part('black_paint');
  addCylinder(tire, [x - width * 0.5, y, z], [x + width * 0.5, y, z], r, r, 18, { uvTile: 0.6 });
  addCylinder(hub, [x + side * (width * 0.5 - 0.01), y, z], [x + side * (width * 0.5 + 0.025), y, z], r * 0.62, r * 0.56, 14);
  addCylinder(dark, [x + side * (width * 0.5 + 0.02), y, z], [x + side * (width * 0.5 + 0.045), y, z], r * 0.34, r * 0.3, 12);
  for (let i = 0; i < 5; i++) {
    const a = i / 5 * TAU + 0.3;
    addSphere(hub, [x + side * (width * 0.5 + 0.035), y + Math.cos(a) * r * 0.42, z + Math.sin(a) * r * 0.42], 0.03, 0.03, 0.03, 6, 4);
  }
  /* tread ring */
  addTorus(tire, [x, y, z], [x > 0 ? 1 : -1, 0, 0], r * 0.93, r * 0.10, 20, 6);
}

export function buildCar(cfg = {}) {
  const kit = new Kit();
  const kind = cfg.kind || 'suv';
  const paint = kit.part(cfg.paint || 'car_blue');
  const glass = kit.part('car_glass');
  const dark = kit.part('black_paint');
  const chrome = kit.part('chrome');
  const lw = kit.part('light_white');
  const lr = kit.part('light_red');

  if (kind === 'bus') {
    const W = 2.45, L = 8.6, H = 2.55;
    addBevelBox(paint, 0, 1.35, -0.2, W, H, L, { bevel: 0.14 });
    addBevelBox(paint, 0, 1.15, L * 0.5 + 0.65, W * 0.88, 1.05, 1.4, { bevel: 0.16 });
    addBevelBox(dark, 0, 1.95, L * 0.5 - 0.02, W * 0.92, 0.95, 0.08, { bevel: 0.03 });
    for (let i = 0; i < 6; i++) {
      const z = L * 0.36 - i * 1.15;
      for (const s of [-1, 1]) addBox(glass, s * (W * 0.5 + 0.01), 1.92, z, 0.03, 0.72, 0.86, { uvTile: 1 });
      addBox(glass, 0, 2.05, L * 0.5 + 0.35, W * 0.78, 0.68, 0.04, { uvTile: 1 });
    }
    /* black hood stripes + bumper */
    addBox(dark, 0, 1.02, L * 0.5 + 1.24, W * 0.72, 0.28, 0.14, { uvTile: 1 });
    addBox(dark, 0, 0.62, L * 0.5 + 1.3, W * 0.92, 0.22, 0.22, { uvTile: 1 });
    for (const s of [-1, 1]) {
      addCylinder(lw, [s * W * 0.33, 1.22, L * 0.5 + 1.34], [s * W * 0.33, 1.22, L * 0.5 + 1.39], 0.17, 0.17, 12);
      addCylinder(lr, [s * W * 0.38, 1.35, -L * 0.5 - 0.2], [s * W * 0.38, 1.35, -L * 0.5 - 0.25], 0.13, 0.13, 10);
    }
    addWheel(kit, -W * 0.5 + 0.06, 0.52, L * 0.29, 0.52, 0.32, -1);
    addWheel(kit, W * 0.5 - 0.06, 0.52, L * 0.29, 0.52, 0.32, 1);
    addWheel(kit, -W * 0.5 + 0.06, 0.52, -L * 0.27, 0.52, 0.32, -1);
    addWheel(kit, W * 0.5 - 0.06, 0.52, -L * 0.27, 0.52, 0.32, 1);
    return kit;
  }

  const van = kind === 'van';
  const W = cfg.width || (van ? 2.08 : 1.88);
  const L = cfg.length || (van ? 5.2 : 4.45);
  const bodyY = van ? 0.92 : 0.78;
  const bodyH = van ? 0.78 : 0.62;
  const cabH = van ? 1.14 : 0.78;
  const cabW = W * (van ? 0.94 : 0.86);
  const cabL = cfg.cabLen || (van ? 3.7 : 2.55);
  const cabZ = van ? -0.40 : -0.34;
  /* lower body */
  addBevelBox(paint, 0, bodyY, 0, W, bodyH, L, { bevel: 0.13 });
  /* hood */
  addBevelBox(paint, 0, bodyY + bodyH * 0.42, L * 0.34, W * 0.88, 0.26, L * 0.30, { bevel: 0.10 });
  /* cabin */
  addBevelBox(paint, 0, bodyY + bodyH * 0.5 + cabH * 0.5, cabZ, cabW, cabH, cabL, { bevel: 0.13 });
  /* roof */
  addBevelBox(paint, 0, bodyY + bodyH * 0.5 + cabH + 0.02, cabZ, cabW * 0.9, 0.10, cabL * 0.86, { bevel: 0.06 });
  /* glass: windshield, rear, sides */
  const gy = bodyY + bodyH * 0.5 + cabH * 0.56;
  const wsZ = cabZ + cabL * 0.5;
  addBevelBox(glass, 0, gy, wsZ + 0.015, cabW * 0.82, cabH * 0.62, 0.06, { bevel: 0.04 });
  addBevelBox(glass, 0, gy, cabZ - cabL * 0.5 - 0.015, cabW * 0.78, cabH * 0.58, 0.06, { bevel: 0.04 });
  const sideWins = van ? 3 : 2;
  for (const s of [-1, 1]) {
    for (let i = 0; i < sideWins; i++) {
      const z = cabZ + cabL * (0.32 - i * (0.64 / Math.max(1, sideWins - 1)));
      addBevelBox(glass, s * (cabW * 0.5 + 0.005), gy, z, 0.05, cabH * 0.56, cabL * (van ? 0.24 : 0.32), { bevel: 0.035 });
      /* pillars */
      if (i < sideWins - 1) addBox(paint, s * (cabW * 0.5 + 0.01), gy, z - cabL * (0.32 / Math.max(1, sideWins - 1)), 0.055, cabH * 0.66, 0.08, { uvTile: 1 });
    }
    /* mirrors */
    addBevelBox(dark, s * (W * 0.5 + 0.13), gy - 0.05, wsZ - 0.15, 0.20, 0.14, 0.11, { bevel: 0.03 });
    addBox(paint, s * (W * 0.5 + 0.05), gy - 0.05, wsZ - 0.2, 0.14, 0.05, 0.06, { uvTile: 1 });
  }
  /* grille + front fascia */
  addBevelBox(dark, 0, bodyY + 0.04, L * 0.5 + 0.025, W * 0.56, bodyH * 0.44, 0.11, { bevel: 0.04 });
  for (let i = 0; i < 4; i++) addBox(chrome, 0, bodyY - 0.07 + i * 0.085, L * 0.5 + 0.085, W * 0.49, 0.028, 0.03, { uvTile: 1 });
  addBevelBox(chrome, 0, bodyY - 0.02, L * 0.5 + 0.1, 0.18, 0.12, 0.05, { bevel: 0.02 });
  /* bumper */
  addBevelBox(dark, 0, bodyY - bodyH * 0.5 - 0.08, L * 0.5 - 0.02, W * 0.97, 0.22, 0.22, { bevel: 0.07 });
  addBevelBox(dark, 0, bodyY - bodyH * 0.5 - 0.06, -L * 0.5 + 0.02, W * 0.97, 0.2, 0.18, { bevel: 0.06 });
  addBevelBox(chrome, 0, bodyY - bodyH * 0.5 - 0.2, L * 0.5 + 0.04, W * 0.6, 0.09, 0.14, { bevel: 0.03 });
  /* headlights and driving lights */
  for (const s of [-1, 1]) {
    addBevelBox(lw, s * W * 0.36, bodyY + 0.11, L * 0.5 + 0.035, 0.34, 0.19, 0.08, { bevel: 0.045 });
    addBevelBox(dark, s * W * 0.36, bodyY + 0.11, L * 0.5 + 0.01, 0.39, 0.23, 0.06, { bevel: 0.04 });
    addBevelBox(lw, s * W * 0.32, bodyY - 0.24, L * 0.5 + 0.05, 0.13, 0.09, 0.05, { bevel: 0.025 });
    /* tail lights */
    addBevelBox(lr, s * W * 0.38, bodyY + 0.14, -L * 0.5 - 0.025, 0.17, 0.32, 0.08, { bevel: 0.03 });
    addBevelBox(lw, s * W * 0.38, bodyY - 0.01, -L * 0.5 - 0.03, 0.17, 0.09, 0.07, { bevel: 0.025 });
  }
  /* license plate */
  addBevelBox(kit.part('car_white'), 0, bodyY - 0.08, L * 0.5 + 0.08, 0.34, 0.13, 0.035, { bevel: 0.015 });
  /* roof rails for SUV */
  if (!van) {
    for (const s of [-1, 1]) {
      addBevelBox(dark, s * cabW * 0.34, bodyY + bodyH * 0.5 + cabH + 0.095, cabZ, 0.06, 0.06, cabL * 0.74, { bevel: 0.02 });
      for (const zz of [cabZ - cabL * 0.28, cabZ + cabL * 0.28]) addBox(dark, s * cabW * 0.34, bodyY + bodyH * 0.5 + cabH + 0.06, zz, 0.09, 0.08, 0.14, { uvTile: 1 });
    }
  }
  /* wheel arches + wheels */
  const wr = van ? 0.39 : 0.37;
  const wz = [L * 0.30, -L * 0.29];
  for (const z of wz) {
    for (const s of [-1, 1]) {
      addWheel(kit, s * (W * 0.5 - 0.05), wr, z, wr, 0.26, s);
      addBevelBox(dark, s * (W * 0.5 - 0.01), wr + 0.03, z, 0.08, wr * 1.42, wr * 2.15, { bevel: 0.07 });
    }
  }
  /* door handles */
  for (const s of [-1, 1]) for (const zz of [cabZ + cabL * 0.18, cabZ - cabL * 0.04]) {
    addBevelBox(chrome, s * (W * 0.5 + 0.02), bodyY + bodyH * 0.28, zz, 0.045, 0.045, 0.17, { bevel: 0.015 });
  }
  return kit;
}

/* ================================================================ KEEP BACK kiosk */
export function buildKiosk() {
  const kit = new Kit();
  const green = kit.part('kiosk_green');
  const green2 = kit.part('kiosk_green_light');
  const teal = kit.part('kiosk_teal');
  const yellow = kit.part('kiosk_yellow');
  const dark = kit.part('kiosk_interior');
  const red = kit.part('kiosk_red');
  const silver = kit.part('kiosk_silver');
  const glassD = kit.part('glass_dark');
  const black = kit.part('kiosk_hazard_dark');
  const W = 2.34, D = 1.16, H = 2.22;

  /* base rail / step */
  addBevelBox(dark, 0, 0.12, 0, W * 0.98, 0.24, D, { bevel: 0.05 });
  addBevelBox(green, 0, 0.25, 0, W, 0.10, D * 0.98, { bevel: 0.03 });
  /* lower rear body panel */
  addBevelBox(green, 0, 0.63, 0.52, 2.14, 0.72, 0.14, { bevel: 0.04 });
  /* belt trim */
  addBevelBox(green2, 0, 1.01, 0.545, 2.22, 0.10, 0.12, { bevel: 0.025 });
  /* flared side frames */
  for (const s of [-1, 1]) {
    addBevelBox(green, s * 1.10, 0.68, 0.38, 0.12, 0.86, 0.62, { bevel: 0.035, rot: [0, s * 0.10, 0] });
    addBevelBox(green, s * 1.10, 1.56, 0.26, 0.12, 0.98, 0.55, { bevel: 0.035, rot: [0, s * 0.10, 0] });
    /* bright yellow outer trim strips */
    addBevelBox(yellow, s * 1.225, 1.23, 0.57, 0.085, 2.03, 0.11, { bevel: 0.025, rot: [0, s * 0.06, 0] });
    addBevelBox(yellow, s * 1.205, 0.30, 0.61, 0.085, 0.16, 0.12, { bevel: 0.02 });
    /* black frame posts at opening */
    addBevelBox(green2, s * 0.98, 1.52, 0.545, 0.09, 1.0, 0.10, { bevel: 0.02 });
    addBevelBox(dark, s * 1.0, 0.66, 0.63, 0.07, 0.24, 0.12, { bevel: 0.02 });
  }
  /* interior: dark rear wall with seats and window mullions */
  addBox(dark, 0, 1.52, -0.36, 2.02, 1.0, 0.10, { uvTile: 1 });
  addBox(dark, 0, 2.10, 0.02, 2.08, 0.08, 0.95, { uvTile: 1 });
  addBox(dark, -0.98, 1.52, 0.05, 0.07, 0.98, 0.9, { uvTile: 1 });
  addBox(dark, 0.98, 1.52, 0.05, 0.07, 0.98, 0.9, { uvTile: 1 });
  /* seat backs / benches in two rows */
  for (const zz of [-0.16, 0.10]) {
    for (const s of [-1, 1]) {
      addBevelBox(kit.part('kiosk_seat'), s * 0.48, 1.12 + (zz > 0 ? 0.15 : 0), zz, 0.82, 0.44 + (zz > 0 ? 0.15 : 0), 0.14, { bevel: 0.06 });
      addBevelBox(kit.part('kiosk_seat'), s * 0.48, 1.04 + (zz > 0 ? 0.15 : 0), zz + 0.12, 0.82, 0.12, 0.34, { bevel: 0.05 });
      addBevelBox(kit.part('kiosk_silver'), s * 0.48, 1.20 + (zz > 0 ? 0.15 : 0), zz + 0.17, 0.86, 0.03, 0.03, { bevel: 0.012 });
    }
  }
  addBox(kit.part('kiosk_seat'), 0, 1.04, 0.0, 0.15, 0.34, 0.8, { uvTile: 1 });
  /* rear window panes + mullions */
  for (let i = 0; i < 4; i++) {
    addBox(glassD, -0.72 + i * 0.48, 1.64, -0.30, 0.40, 0.48, 0.02, { uvTile: 1 });
    addBox(dark, -0.96 + i * 0.48, 1.64, -0.285, 0.065, 0.60, 0.05, { uvTile: 1 });
  }
  addBox(dark, 0, 1.98, -0.29, 1.98, 0.08, 0.06, { uvTile: 1 });
  addBox(dark, 0, 1.37, -0.29, 1.98, 0.07, 0.06, { uvTile: 1 });
  /* inside handrail */
  addCylinder(silver, [-0.9, 1.86, 0.35], [-0.9, 1.86, -0.22], 0.022, 0.022, 8);
  addCylinder(silver, [0.9, 1.86, 0.35], [0.9, 1.86, -0.22], 0.022, 0.022, 8);

  /* roof */
  addBevelBox(green, 0, H - 0.10, 0.02, W + 0.12, 0.18, D + 0.34, { bevel: 0.06 });
  addBevelBox(green2, 0, H - 0.02, 0.02, W * 0.93, 0.08, D + 0.2, { bevel: 0.04 });
  addBevelBox(yellow, 0, H - 0.11, 0.70, W + 0.14, 0.095, 0.08, { bevel: 0.025 });
  /* hazard awning band across the top opening */
  addBevelBox(black, 0, H - 0.30, 0.63, 2.16, 0.235, 0.09, { bevel: 0.025 });
  for (let i = 0; i < 13; i++) {
    const xx = -0.98 + i * 0.165;
    addBevelBox(yellow, xx, H - 0.30, 0.685, 0.102, 0.205, 0.018, { bevel: 0.012, rot: [0, 0, -0.62] });
  }
  /* little roof clearance lamps */
  for (let i = 0; i < 5; i++) addSphere(silver, [-0.78 + i * 0.39, H - 0.005, 0.56], 0.035, 0.022, 0.025, 8, 4);

  /* KEEP BACK plaque: mirrored lettering on a yellow enamel sign */
  addBevelBox(silver, 0, 0.78, 0.585, 1.28, 0.335, 0.035, { bevel: 0.02 });
  const s = kit.part('sign_keep');
  addPoly(s, [[-0.61, 0.64, 0.61], [0.61, 0.64, 0.61], [0.61, 0.92, 0.61], [-0.61, 0.92, 0.61]], [0, 0, 1],
    [[0, 1], [1, 1], [1, 0], [0, 0]]);
  /* tail lights (red-orange round lamps with chrome bezels) */
  for (const sx of [-0.83, 0.83]) {
    addCylinder(silver, [sx, 0.51, 0.575], [sx, 0.51, 0.625], 0.108, 0.108, 14);
    addCylinder(silver, [sx, 0.51, 0.62], [sx, 0.51, 0.638], 0.09, 0.085, 14);
    addCylinder(red, [sx, 0.51, 0.63], [sx, 0.51, 0.66], 0.078, 0.07, 14);
    addSphere(red, [sx, 0.51, 0.663], 0.06, 0.06, 0.024, 10, 5);
  }
  /* angled fleet-number wing on the rear-left corner: teal panel, bold white
     block "5" and a small leaf crest, echoing the reference kiosk */
  {
    const fk = new Kit();
    const fteal = fk.part('kiosk_teal');
    addBevelBox(fteal, 0, 0, 0, 0.60, 0.86, 0.075, { bevel: 0.025 });
    addBevelBox(fk.part('kiosk_yellow'), 0, 0.44, 0.012, 0.64, 0.06, 0.095, { bevel: 0.018 });
    addBevelBox(fk.part('kiosk_yellow'), 0, -0.44, 0.012, 0.64, 0.06, 0.095, { bevel: 0.018 });
    const wte = fk.part('trim_white');
    const bar = (x, y, w, h) => addBox(wte, x, y, 0.052, w, h, 0.028, { uvTile: 1 });
    bar(0.045, 0.155, 0.255, 0.055);
    bar(-0.065, 0.085, 0.055, 0.20);
    bar(0.035, 0.005, 0.245, 0.055);
    bar(0.135, -0.075, 0.055, 0.20);
    bar(0.03, -0.16, 0.265, 0.055);
    /* leaf stamp above the numeral */
    const lf = fk.part('mint');
    addBevelBox(lf, 0.045, 0.315, 0.052, 0.065, 0.10, 0.03, { bevel: 0.015, rot: [0, 0, 0.65] });
    addBevelBox(lf, 0.045, 0.315, 0.052, 0.065, 0.10, 0.03, { bevel: 0.015, rot: [0, 0, -0.65] });
    addBevelBox(fk.part('trim_white'), 0.045, 0.255, 0.052, 0.018, 0.09, 0.028, { bevel: 0.008 });
    kit.merge(fk, xf([-1.06, 1.16, 0.78], [0, 0.38, 0.04]));
  }
  /* chassis steps / underbody */
  addBevelBox(dark, 0, 0.075, 0.1, 2.2, 0.13, 1.0, { bevel: 0.03 });
  for (const sx of [-0.9, 0.9]) addBevelBox(silver, sx, 0.16, 0.54, 0.22, 0.05, 0.18, { bevel: 0.02 });
  return kit;
}

/* ================================================================ rubble field */
export function moundHeight(x, z) {
  const g = (cx, cz, sx, sz, h) => h * Math.exp(-(((x - cx) / sx) ** 2 + ((z - cz) / sz) ** 2));
  let h = 0;
  /* the crest sits right of the kiosk, under the reticle, as in the reference */
  h += g(1.7, 4.35, 3.0, 1.62, 1.08);
  h += g(-0.3, 3.9, 2.1, 1.25, 0.40);
  h += g(-5.8, 5.7, 2.4, 1.5, 0.42);
  h += g(3.4, 5.1, 2.0, 1.5, 0.28);
  h += g(-8.6, 6.15, 2.2, 1.5, 0.34);
  h += g(-3.4, 3.2, 1.6, 1.0, 0.15);
  h += g(-6.6, 6.15, 2.0, 1.2, 0.62);
  h += g(-4.6, 5.3, 1.8, 1.2, 0.38);
  /* irregular crest, no visible symmetry */
  h *= 0.86 + 0.24 * clamp(fbm2(x * 0.9 + 3.1, z * 0.9 - 1.7, 3) * 0.5 + 0.5, 0, 1);
  const zFade = 1 - smoothstep(6.7, 7.45, z);
  const xFadeL = 1 - smoothstep(9.6, 11.2, -x);
  const xFadeR = 1 - smoothstep(5.1, 6.3, x);
  /* keep a clear apron around the kiosk so its KEEP BACK plaque stays visible */
  const zStart = smoothstep(1.55, 2.75, z + 0.22 * Math.sin(x * 0.9));
  const kioskDip = 1 - 0.92 * Math.exp(-(((x + 2.0) / 3.4) ** 2 + ((z - 2.8) / 0.95) ** 2));
  return Math.max(0, h * zFade * xFadeL * xFadeR * zStart * kioskDip);
}

export function addRubble(kit) {
  const rng = makeRng(20261124);
  const brickMats = ['rubble_brick', 'rubble_brick', 'rubble_brick_light', 'rubble_brick_dark'];
  const concMats = ['rubble_concrete', 'rubble_concrete', 'rubble_concrete_white', 'concrete_dark'];
  const darkMats = ['rubble_dark', 'rubble_dark', 'rubble_dark_brown'];
  const rockMats = ['rock', 'rock_warm', 'rock_pale', 'rock'];

  /* dark disturbed earth / rubble bed to hide the lawn under the pile */
  const bed = kit.part('soil');
  addGridSurface(bed, (u, v) => {
    const x = lerp(-11.4, 5.0, u), z = lerp(1.0, 7.9, v);
    const y = moundHeight(x, z) * 0.84 - 0.05;
    return [x, y, z];
  }, 34, 26, { hintNormal: [0, 1, 0], uvScale: [5, 4] });

  /* helper to place a chunk sitting on the mound */
  const place = (px, pz, h, sink = 0.15) => h + moundHeight(px, pz) - sink;
  const kioskApron = (x, z) => x > -6.4 && x < 2.6 && z < 4.2;
  /* a small clearing on the forward-left shoulder for the red sheet */
  const redClear = (x, z) => x > -0.2 && x < 1.1 && z > 4.0 && z < 4.8;

  /* large broken masonry (bricks, slabs, pavers) — warm terracotta mix */
  for (let i = 0; i < 470; i++) {
    const x = -8.2 + rng() * 11.8;
    const z = 2.25 + rng() * 4.9;
    if (redClear(x, z)) continue;
    const mh = moundHeight(x, z);
    if (mh < 0.12 && rng() > 0.22) continue;
    if (kioskApron(x, z) && rng() < 0.97) continue;
    if (x > 2.2 && rng() < 0.55) continue;
    const big = rng() < 0.1;
    const sx = big ? rng.range(0.36, 0.64) : rng.range(0.14, 0.34);
    const sy = big ? rng.range(0.075, 0.12) : rng.range(0.07, 0.15);
    const sz = big ? rng.range(0.24, 0.42) : rng.range(0.12, 0.27);
    const y = place(x, z, sy * 0.5, big ? 0.02 : 0.06) + (mh < 0.2 ? -0.045 : 0);
    const mat = rng.pick(brickMats);
    addBevelBox(kit.part(mat), x, y, z, sx, sy, sz, {
      bevel: rng.range(0.012, 0.028),
      rot: [rng.range(-0.8, 0.8), rng.range(0, TAU), rng.range(-0.8, 0.8)],
      uvTile: rng.range(0.55, 0.95), uvOff: [rng(), rng()],
    });
  }
  /* pale concrete chunks & slabs — right/centre of the mound */
  /* a few broad terracotta slabs near the left/front of the heap */
  for (let i = 0; i < 18; i++) {
    const x = -7.4 + rng() * 5.0;
    const z = 4.7 + rng() * 2.1;
    const sx = rng.range(0.5, 1.0), sy = rng.range(0.10, 0.17), sz = rng.range(0.34, 0.62);
    addBevelBox(kit.part(rng() < 0.4 ? 'rubble_brick_light' : 'rubble_brick'), x, place(x, z, sy * 0.5, 0.03), z, sx, sy, sz, {
      bevel: rng.range(0.02, 0.035), rot: [rng.range(-0.45, 0.45), rng.range(0, TAU), rng.range(-0.45, 0.45)],
      uvTile: rng.range(0.75, 1.15), uvOff: [rng(), rng()],
    });
  }
  for (let i = 0; i < 150; i++) {
    const x = -3.4 + rng() * 9.0;
    const z = 2.45 + rng() * 4.05;
    if (redClear(x, z)) continue;
    const mh = moundHeight(x, z);
    if (mh < 0.10) continue;
    if (kioskApron(x, z)) continue;
    if (x < -1.8 && rng() < 0.66) continue;
    const rockChunk = rng() < 0.45;
    const mat = rng.pick(concMats);
    if (rockChunk) {
      const r = rng.range(0.10, 0.26) * (rng() < 0.12 ? 1.55 : 1);
      addRock(kit.part(mat === 'concrete_dark' ? 'rubble_concrete' : mat), x, place(x, z, r * 0.55, 0.12), z,
        r, r * rng.range(0.55, 0.9), r * rng.range(0.72, 1.18), {
          rng, rot: [rng.range(-0.7, 0.7), rng.range(0, TAU), rng.range(-0.7, 0.7)], detail: 0,
          uvTile: rng.range(0.5, 0.9), jitter: 0.32,
        });
    } else {
      const sx = rng.range(0.18, 0.48), sy = rng.range(0.07, 0.17), sz = rng.range(0.14, 0.36);
      addBevelBox(kit.part(mat), x, place(x, z, sy * 0.5, 0.10), z, sx, sy, sz, {
        bevel: rng.range(0.02, 0.05),
        rot: [rng.range(-0.75, 0.75), rng.range(0, TAU), rng.range(-0.75, 0.75)],
        uvTile: rng.range(0.55, 1.0), uvOff: [rng(), rng()],
      });
    }
  }
  /* black charred chunks near the centre */
  for (let i = 0; i < 235; i++) {
    const x = -3.1 + rng() * 7.5;
    const z = 2.2 + rng() * 4.3;
    if (redClear(x, z)) continue;
    const mh = moundHeight(x, z);
    if (mh < 0.20) continue;
    if (kioskApron(x, z)) continue;
    const mat = rng.pick(darkMats);
    if (rng() < 0.45) {
      const r = rng.range(0.10, 0.28);
      addRock(kit.part(mat), x, place(x, z, r * 0.55, 0.12), z, r, r * rng.range(0.42, 0.78), r * rng.range(0.7, 1.2), {
        rng, rot: [rng.range(-0.7, 0.7), rng.range(0, TAU), rng.range(-0.7, 0.7)],
        uvTile: rng.range(0.45, 0.9), jitter: 0.32,
      });
    } else {
      const sx = rng.range(0.18, 0.48), sy = rng.range(0.08, 0.18), sz = rng.range(0.16, 0.44);
      addBevelBox(kit.part(mat), x, place(x, z, sy * 0.5, 0.10), z, sx, sy, sz, {
        bevel: rng.range(0.018, 0.04),
        rot: [rng.range(-0.8, 0.8), rng.range(0, TAU), rng.range(-0.8, 0.8)],
        uvTile: rng.range(0.5, 0.95), uvOff: [rng(), rng()],
      });
    }
  }
  /* big tan granite boulders in the near-left corner */
  for (let i = 0; i < 14; i++) {
    const x = -9.2 + rng() * 5.8;
    const z = 5.35 + rng() * 1.95;
    const mh = moundHeight(x, z);
    if (mh < 0.12) continue;
    if (x > -3.2) continue;
    const mat = rng.pick(rockMats);
    const r = rng.range(0.22, 0.56) * (x < -5.0 ? 1.16 : 0.86);
    addRock(kit.part(mat), x, place(x, z, r * 0.55, 0.08), z, r * rng.range(0.85, 1.28), r * rng.range(0.66, 0.98), r * rng.range(0.8, 1.22), {
      rng, rot: [rng.range(-0.5, 0.5), rng.range(0, TAU), rng.range(-0.5, 0.5)],
      detail: 1, uvTile: rng.range(0.85, 1.6), jitter: 0.26,
    });
  }
  /* weathered wooden boards / planks at the left and front */
  for (let i = 0; i < 20; i++) {
    const x = -8.8 + rng() * 4.8;
    const z = 4.2 + rng() * 2.7;
    const mh = moundHeight(x, z);
    if (mh < 0.1) continue;
    const len = rng.range(0.7, 1.7);
    addBevelBox(kit.part(rng() < 0.5 ? 'wood_brown' : 'wood_dark'), x, place(x, z, 0.11, 0.08), z,
      rng.range(0.16, 0.28), rng.range(0.05, 0.09), len, {
        bevel: 0.015, rot: [rng.range(-0.5, 0.5), rng.range(-0.8, 0.8), rng.range(-0.22, 0.22)],
        uvTile: 1.1, uvOff: [rng(), rng()],
      });
  }
  /* dense near-left rubble: extra bricks, pale chunks and dark stones so the
     foreground stays full without burying the kiosk plaque */
  for (let i = 0; i < 130; i++) {
    const x = -9.0 + rng() * 7.6;
    const z = 4.35 + rng() * 2.95;
    if (redClear(x, z)) continue;
    if (kioskApron(x, z)) continue;
    const mh = moundHeight(x, z);
    if (mh < 0.10) continue;
    const kind = i % 3;
    if (kind === 1) {
      const sx = rng.range(0.24, 0.62), sy = rng.range(0.09, 0.16), sz = rng.range(0.22, 0.5);
      addBevelBox(kit.part(rng.pick(brickMats)), x, place(x, z, sy * 0.5, 0.03), z, sx, sy, sz, {
        bevel: rng.range(0.018, 0.032), rot: [rng.range(-0.6, 0.6), rng.range(0, TAU), rng.range(-0.6, 0.6)],
        uvTile: rng.range(0.7, 1.05), uvOff: [rng(), rng()],
      });
    } else if (kind === 2) {
      const rr = rng.range(0.20, 0.42);
      addRock(kit.part(rng.pick(rockMats)), x, place(x, z, rr * 0.5, 0.06), z, rr, rr * 0.62, rr * rng.range(0.75, 1.1), {
        rng, rot: [rng.range(-0.5, 0.5), rng.range(0, TAU), rng.range(-0.5, 0.5)], detail: 0,
        uvTile: rng.range(0.8, 1.4), jitter: 0.28,
      });
    } else {
      const sx = rng.range(0.24, 0.56), sy = rng.range(0.10, 0.20), sz = rng.range(0.22, 0.52);
      addBevelBox(kit.part(rng.pick(concMats)), x, place(x, z, sy * 0.5, 0.06), z, sx, sy, sz, {
        bevel: rng.range(0.025, 0.05), rot: [rng.range(-0.7, 0.7), rng.range(0, TAU), rng.range(-0.7, 0.7)],
        uvTile: rng.range(0.6, 1.0), uvOff: [rng(), rng()],
      });
    }
  }
  /* a big fallen I-beam / steel plate crossing the lower left */
  const steel = kit.part('metal_beam');
  addBevelBox(steel, -5.8, 0.78, 5.95, 0.52, 0.14, 3.9, { bevel: 0.04, rot: [0.12, 0.42, -0.20], uvTile: 1.6 });
  addBevelBox(kit.part('rubble_concrete_white'), -4.3, 0.57, 6.15, 1.35, 0.17, 1.0, { bevel: 0.05, rot: [0.05, 0.6, 0.16], uvTile: 1.2 });
  addBevelBox(kit.part('metal_bar'), -8.6, 0.55, 4.4, 0.18, 0.18, 2.7, { bevel: 0.035, rot: [0.06, -0.5, 0.1] });

  /* the bright red sheet sitting on the forward-left shoulder of the crest */
  addBevelBox(kit.part('red_panel'), 0.35, 0.99, 4.36, 0.86, 0.065, 0.38, { bevel: 0.025, rot: [0.2, 0.5, 0.26] });
  addBevelBox(kit.part('red_panel'), 0.72, 1.05, 4.18, 0.48, 0.055, 0.28, { bevel: 0.02, rot: [-0.1, 0.2, -0.35] });

  /* low rubble apron rising in front of the kiosk but kept below the plaque:
     a mix of brick and pale chunks that slope up toward the central crest */
  for (let i = 0; i < 86; i++) {
    const x = -5.5 + rng() * 4.45;
    const z = 2.82 + rng() * 1.34;
    if (x > -1.05) continue;
    const base = 0.16 + (z - 2.8) * 0.46;
    if (i % 3 === 0) {
      const sx = rng.range(0.22, 0.48), sy = rng.range(0.09, 0.16), sz = rng.range(0.18, 0.38);
      addBevelBox(kit.part(rng.pick(brickMats)), x, base + sy * 0.5 + rng() * 0.05, z, sx, sy, sz, {
        bevel: rng.range(0.018, 0.03), rot: [rng.range(-0.55, 0.55), rng.range(0, TAU), rng.range(-0.55, 0.55)],
        uvTile: rng.range(0.65, 0.95), uvOff: [rng(), rng()],
      });
    } else if (i % 3 === 1) {
      const rr = rng.range(0.16, 0.30);
      addRock(kit.part(rng.pick(concMats)), x, base + rr * 0.48, z, rr, rr * 0.66, rr * rng.range(0.8, 1.15), {
        rng, rot: [rng.range(-0.5, 0.5), rng.range(0, TAU), rng.range(-0.5, 0.5)], uvTile: rng.range(0.6, 0.95), jitter: 0.3,
      });
    } else {
      const sx = rng.range(0.20, 0.42), sy = rng.range(0.08, 0.15), sz = rng.range(0.16, 0.34);
      addBevelBox(kit.part(rng.pick(concMats)), x, base + sy * 0.5 + rng() * 0.05, z, sx, sy, sz, {
        bevel: rng.range(0.025, 0.045), rot: [rng.range(-0.6, 0.6), rng.range(0, TAU), rng.range(-0.6, 0.6)],
        uvTile: rng.range(0.6, 0.95), uvOff: [rng(), rng()],
      });
    }
  }

  /* small debris scattered on the road, sidewalk and lawn */
  for (let i = 0; i < 420; i++) {
    const x = -8.0 + rng() * 16.2;
    const z = -16.0 + rng() * 22.5;
    if (z > 1.0 && moundHeight(x, z) > 0.25) continue;
    const onRoad = x > 0.0 && x < 6.6;
    if (!onRoad && rng() < 0.38) continue;
    const mat = rng() < 0.45 ? rng.pick(brickMats) : (rng() < 0.6 ? rng.pick(concMats) : rng.pick(darkMats));
    const s = rng.range(0.045, 0.16) * (onRoad ? 1.0 : 1.25);
    const y = (x > 0.0 && x < 6.6 ? 0.035 : 0.17) + s * 0.4;
    if (rng() < 0.62) {
      addBevelBox(kit.part(mat), x, y, z, s * rng.range(1.0, 2.2), s * rng.range(0.5, 1.0), s * rng.range(0.8, 1.7), {
        bevel: 0.018, rot: [rng.range(-0.8, 0.8), rng.range(0, TAU), rng.range(-0.8, 0.8)],
        uvTile: rng.range(0.45, 0.8),
      });
    } else {
      addRock(kit.part(mat), x, y, z, s, s * 0.7, s * 0.9, {
        rng, rot: [rng.range(-0.6, 0.6), rng.range(0, TAU), rng.range(-0.6, 0.6)], uvTile: rng.range(0.4, 0.8), jitter: 0.35,
      });
    }
  }
  /* green sheet metal panel + a few bright bits on the road */
  addBevelBox(kit.part('green_panel'), 0.9, 0.055, -3.1, 0.58, 0.035, 0.36, { bevel: 0.02, rot: [0.02, 0.35, 0.02] });
  addBevelBox(kit.part('road_yellow'), -0.35, 0.045, -1.8, 0.42, 0.025, 0.12, { bevel: 0.012, rot: [0, 0.8, 0.02] });
  addBevelBox(kit.part('rubble_concrete_white'), -1.2, 0.14, 0.5, 0.75, 0.12, 0.52, { bevel: 0.035, rot: [0.05, 0.4, 0.1] });
}

/* ================================================================ haul truck:
 * big torn white sheet + dark ribbed bed + strapped golden bales.
 * The sheet is a parametric curved surface; the bales are beveled, ribbed
 * blocks with procedural straps. All positions are in world space.
 */
export function addHaul(kit) {
  const SX = 3.02, SZ = -1.25;
  /* ---- curved white sheet ---- */
  const sheet = kit.part('metal_white');
  const edgeX = (v) => 1.25 * (1 - v) * (1 - v);
  const edgeZ = (v) => -0.18 - 0.58 * v;
  const topY = (u) => 4.25 + 2.95 * Math.pow(u, 0.88);
  const sheetPt = (u, v) => {
    const ex = edgeX(v), ez = edgeZ(v);
    const jag = (1 - u) ** 8 * (0.075 * Math.sin(v * 58 + 1.2) + 0.040 * Math.sin(v * 131 + 0.4));
    const x = ex * (1 - u) + u * 14.2 + 0.10 * Math.sin(u * 9.0 + v * 1.4);
    const z = ez * (1 - u) - u * 8.8 - 0.38 * Math.sin(u * Math.PI) * Math.sin(v * Math.PI) - 0.22 * Math.sin(u * 4.7);
    const y = lerp(0.10 + 0.12 * u, topY(u), v) + 0.07 * Math.sin(u * Math.PI) * Math.sin(v * Math.PI)
      + 0.018 * Math.sin(u * 25.0 + v * 17.0) * Math.sin(v * Math.PI);
    return [SX + x + jag, y, SZ + z];
  };
  addGridSurface(sheet, sheetPt, 42, 26, { hintNormal: [0.05, 0.05, 1.0], uvScale: [5.8, 3.8] });

  /* jagged multi-layer torn edge rim */
  const rimA = kit.part('metal_white_edge');
  const rimB = kit.part('metal_trim');
  for (let i = 0; i < 24; i++) {
    const v = 0.015 + (i / 23) * 0.97;
    const p = sheetPt(0.0, v);
    const step = (i % 3 === 0) ? 0.055 : (i % 3 === 1 ? -0.015 : 0.025);
    addBevelBox(i % 2 ? rimA : rimB, p[0] + 0.035 + step, p[1] + 0.01, p[2] + 0.03,
      0.095 + 0.035 * Math.sin(i * 2.3), 0.16 + 0.025 * Math.sin(i * 1.7), 0.12, {
        bevel: 0.028, rot: [0.02, 0.12 * Math.sin(i * 1.8), 0.06 * Math.sin(i * 2.1)],
      });
  }
  /* dark slotted shadow row just inside the edge */
  const slot = kit.part('metal_dark');
  for (let i = 0; i < 10; i++) {
    const v = 0.06 + (i / 9) * 0.88;
    const p = sheetPt(0.018, v);
    addBevelBox(slot, p[0] + 0.075, p[1], p[2] + 0.02, 0.035, 0.055, 0.03, { bevel: 0.008 });
  }
  /* top rail following the sweep */
  const rail = kit.part('metal_white_edge');
  const railDark = kit.part('metal_trim');
  const NU = 22;
  for (let i = 0; i < NU; i++) {
    const u0 = i / NU, u1 = (i + 1) / NU;
    const a = sheetPt(u0, 1.0), b = sheetPt(u1, 1.0);
    const dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    const horiz = Math.sqrt(dx * dx + dz * dz);
    const yaw = Math.atan2(-dz, dx), tilt = Math.atan2(dy, horiz);
    const len = Math.sqrt(dx * dx + dz * dz + dy * dy);
    addBevelBox(rail, (a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5 + 0.055, (a[2] + b[2]) * 0.5 + 0.06,
      len + 0.035, 0.12, 0.24, { bevel: 0.03, rot: [0, yaw, tilt], uvTile: 1.2 });
    addBevelBox(railDark, (a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5 - 0.035, (a[2] + b[2]) * 0.5 + 0.15,
      len + 0.02, 0.055, 0.11, { bevel: 0.018, rot: [0, yaw, tilt] });
  }
  /* bolt / hole details along rail */
  const bolt = kit.part('metal_rivet');
  for (let i = 0; i < 26; i++) {
    const u = 0.03 + i * 0.036;
    const p = sheetPt(u, 1.0);
    addBevelBox(railDark, p[0], p[1] + 0.07, p[2] + 0.16, 0.11, 0.045, 0.03, { bevel: 0.01 });
    addSphere(bolt, [p[0] - 0.09, p[1] + 0.07, p[2] + 0.175], 0.022, 0.022, 0.018, 6, 4);
  }
  /* a few thin black antennas / cables crossing the sky above the sheet */
  const wire = kit.part('metal_black');
  const wireStart = [[0.30, 1.0], [0.52, 1.0], [0.74, 1.0]];
  for (let i = 0; i < wireStart.length; i++) {
    const p = sheetPt(wireStart[i][0], wireStart[i][1]);
    const end = [p[0] + 2.2 + i * 1.6, p[1] + 7.2 + i * 0.5, p[2] - 2.8 - i * 0.9];
    addCylinder(wire, [p[0], p[1] + 0.12, p[2] + 0.14], end, 0.016, 0.012, 5, { caps: false });
  }

  /* ---- dark ribbed truck bed ---- */
  const bed = kit.part('truck_bed');
  const tread = kit.part('truck_tread');
  addBevelBox(bed, 7.30, -0.095, 1.48, 7.6, 0.24, 6.2, { bevel: 0.09, rot: [0.025, 0.05, 0.028], uvTile: 2.2 });
  for (let i = 0; i < 20; i++) {
    const zz = -1.55 + i * 0.315;
    const yy = 0.040 - (zz - 1.48) * 0.032;
    addBevelBox(tread, 7.32, yy, zz, 6.7, 0.055, 0.115, { bevel: 0.022, rot: [0, 0.05, 0.028], uvTile: 1.6 });
  }
  /* knobby anti-slip mat on the exposed front-left corner of the bed */
  for (let zi = 0; zi < 13; zi++) {
    for (let xi = 0; xi < 5; xi++) {
      addBevelBox(tread, 3.98 + xi * 0.27, 0.092, 0.15 + zi * 0.34, 0.17, 0.055, 0.17,
        { bevel: 0.03, rot: [0, 0.05, 0.028], uvTile: 0.7 });
    }
  }
  /* side rail + hydraulic tube under the bed */
  addBevelBox(kit.part('metal_dark'), 10.95, 0.10, 0.9, 0.16, 0.32, 5.4, { bevel: 0.05, rot: [0, 0.06, 0.03] });
  addBevelBox(kit.part('metal_dark'), 4.35, 0.07, 3.9, 5.6, 0.22, 0.18, { bevel: 0.05, rot: [0, 0.16, 0.02] });
  addCylinder(kit.part('metal_beam'), [4.6, 0.20, -1.2], [8.8, 0.20, -1.2], 0.11, 0.11, 14, { uvTile: 0.8 });
  /* black/yellow hazard block at the front of the bed */
  const hz = kit.part('kiosk_hazard_dark');
  const hy = kit.part('kiosk_yellow');
  addBevelBox(hz, 4.25, 0.23, 0.9, 0.42, 0.28, 0.62, { bevel: 0.04, rot: [0, 0.22, 0.02] });
  for (let i = 0; i < 3; i++) addBevelBox(hy, 4.23, 0.23, 0.66 + i * 0.24, 0.44, 0.24, 0.09, { bevel: 0.02, rot: [0.55, 0.22, 0.02] });

  /* ---- golden strapped bales ---- */
  const baleDefs = [
    { c: [4.78, 0.37, 2.72], s: [1.52, 0.66, 1.22], r: [0.02, 0.29, 0.02], m: 'hay' },
    { c: [5.48, 0.37, 2.03], s: [1.66, 0.68, 1.28], r: [0.04, 0.05, -0.02], m: 'hay' },
    { c: [5.33, 0.37, 4.33], s: [1.60, 0.64, 1.40], r: [0.02, 0.42, 0.05], m: 'hay_shade' },
    { c: [6.03, 0.37, 4.63], s: [1.66, 0.66, 1.34], r: [0.0, 0.18, -0.02], m: 'hay' },
  ];
  for (let bi = 0; bi < baleDefs.length; bi++) {
    const b = baleDefs[bi];
    const [sx, sy, sz] = b.s;
    const local = new Kit();
    const hay = local.part(b.m);
    const hay2 = local.part('hay_shade');
    addBevelBox(hay, 0, 0, 0, sx, sy, sz, { bevel: 0.075, uvTile: 0.86, uvOff: [bi * 0.31, bi * 0.23] });
    /* a few compressed-strand ridges around the corners; the woven look comes from hay.png */
    for (const yy of [-sy * 0.32, 0, sy * 0.32]) {
      addBevelBox(hay2, 0, yy, sz * 0.5 + 0.008, sx * 0.9, 0.018, 0.018, { bevel: 0.006, uvTile: 0.52 });
    }
    /* rough fiber tufts at the seams */
    const rng = makeRng(410 + bi * 17);
    for (let k = 0; k < 16; k++) {
      const side = rng() < 0.5 ? -1 : 1;
      addBevelBox(hay2, side * (sx * 0.5 + 0.004), rng.range(-sy * 0.38, sy * 0.38), rng.range(-sz * 0.42, sz * 0.42),
        0.028, rng.range(0.04, 0.11), rng.range(0.025, 0.07), { bevel: 0.01, rot: [rng.range(-0.2, 0.2), 0, rng.range(-0.2, 0.2)], uvTile: 0.7 });
    }
    /* pale straps: two bands wrapping over the bale */
    const strap = local.part('strap_white');
    for (const sxOff of [-0.28, 0.27]) {
      addBevelBox(strap, sxOff, sy * 0.5 + 0.012, 0, 0.09, 0.026, sz + 0.085, { bevel: 0.012 });
      addBevelBox(strap, sxOff, 0, sz * 0.5 + 0.022, 0.09, sy + 0.06, 0.026, { bevel: 0.012 });
      addBevelBox(strap, sxOff, 0, -sz * 0.5 - 0.012, 0.09, sy + 0.04, 0.026, { bevel: 0.012 });
      /* buckle */
      addBevelBox(local.part('metal_rivet'), sxOff + 0.02, sy * 0.5 + 0.035, sz * 0.22, 0.13, 0.035, 0.08, { bevel: 0.014 });
    }
    kit.merge(local, xf(b.c, b.r));
  }
  /* spilled loose hay wisps on the bed and road edge */
  const rngH = makeRng(991);
  for (let i = 0; i < 40; i++) {
    addBevelBox(rngH() < 0.5 ? kit.part('hay') : kit.part('hay_shade'), rngH.range(4.3, 8.6), 0.09, rngH.range(0.2, 4.8),
      rngH.range(0.10, 0.38), 0.022, rngH.range(0.03, 0.11), { bevel: 0.008, rot: [0, rngH.range(0, TAU), 0], uvTile: 0.6 });
  }
}

/* ================================================================ first-person rocket launcher
 * Local space = camera space (x right, y up, -z forward). The mesh nodes are
 * parented to the camera so the viewmodel follows the camera transform.
 */
export function buildRocketLauncher(kit) {
  const axisA = [0.585, -0.445, -0.54];
  const axisB = [0.225, -0.255, -1.56];
  const dir = vnorm(vsub(axisB, axisA));
  const L = vlen(vsub(axisB, axisA));
  const at = (t) => vlerp(axisA, axisB, t);
  const olive = kit.part('gun_olive');
  const body = kit.part('gun_body');
  const dark = kit.part('gun_dark');
  const black = kit.part('gun_black');
  const silver = kit.part('gun_silver');
  const yellow = kit.part('gun_yellow');
  const cyan = kit.part('gun_cyan');
  const orange = kit.part('gun_orange');

  /* main tube sections */
  addCylinder(body, at(0.02), at(0.17), 0.105, 0.118, 26, { rows: 2, uvTile: 0.6 });
  addCylinder(olive, at(0.15), at(0.46), 0.118, 0.112, 28, { rows: 4, uvTile: 0.58 });
  /* yellow painted band */
  addCylinder(yellow, at(0.30), at(0.385), 0.127, 0.127, 28, { rows: 2, uvTile: 0.55 });
  addCylinder(black, at(0.288), at(0.302), 0.132, 0.132, 28, { rows: 1 });
  addCylinder(black, at(0.385), at(0.398), 0.132, 0.132, 28, { rows: 1 });
  addCylinder(olive, at(0.46), at(0.70), 0.112, 0.104, 28, { rows: 3, uvTile: 0.58 });
  addCylinder(dark, at(0.70), at(0.86), 0.116, 0.12, 28, { rows: 2, uvTile: 0.6 });
  addCylinder(black, at(0.86), at(0.93), 0.126, 0.126, 28, { rows: 1 });
  addCylinder(olive, at(0.93), at(1.0), 0.108, 0.098, 28, { rows: 1, uvTile: 0.58 });
  addCylinder(black, at(1.0), at(1.02), 0.10, 0.078, 24, { rows: 1 });
  /* heating ribs / reinforcement rings around the front barrel */
  for (let i = 0; i < 10; i++) {
    const t = 0.47 + i * 0.047;
    addTorus(dark, at(t), dir, 0.111, 0.014, 24, 6);
  }
  addTorus(silver, at(0.12), dir, 0.12, 0.017, 26, 6);
  addTorus(black, at(0.45), dir, 0.12, 0.02, 26, 6);

  /* rear cap + shoulder stock shape (mostly off-screen bottom-right) */
  const back = at(-0.05);
  addCylinder(black, [back[0] + 0.02, back[1] - 0.04, back[2] + 0.06], back, 0.12, 0.13, 22, { rows: 1 });
  addCylinder(dark, [back[0] + 0.13, back[1] - 0.18, back[2] + 0.28], [back[0] + 0.03, back[1] - 0.08, back[2] + 0.04], 0.095, 0.09, 18);

  /* top rail assembly: a tall black optics rail sitting over the tube */
  const up = [0, 1, 0];
  const offUp = (p, d) => [p[0], p[1] + d, p[2]];
  for (const t of [0.10, 0.24, 0.38, 0.52, 0.66, 0.80]) {
    const p = offUp(at(t), 0.132);
    addBevelBox(black, p[0], p[1], p[2], 0.115, 0.055, 0.12, { bevel: 0.014, rot: [-0.31, 0, 0.33] });
  }
  /* long rail bar */
  {
    const a = offUp(at(0.08), 0.155), b = offUp(at(0.60), 0.155);
    const d = vsub(b, a);
    const len = vlen(d);
    const yaw = Math.atan2(-d[2], d[0]) - Math.PI * 0.5;
    addBevelBox(black, (a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5, (a[2] + b[2]) * 0.5, 0.075, 0.065, len, {
      bevel: 0.016, rot: [Math.atan2(d[1], len), 0.0, Math.atan2(-d[0], -d[2]) * 0.25],
    });
  }
  /* rear bulky sight housing */
  {
    const p = offUp(at(0.30), 0.215);
    addBevelBox(black, p[0] + 0.015, p[1] - 0.01, p[2] + 0.01, 0.095, 0.078, 0.16, { bevel: 0.024, rot: [-0.25, 0.25, 0.3] });
    addBevelBox(dark, p[0] + 0.03, p[1] + 0.045, p[2] - 0.01, 0.06, 0.035, 0.10, { bevel: 0.015, rot: [-0.25, 0.25, 0.3] });
    addBevelBox(silver, p[0] + 0.0, p[1] - 0.05, p[2] - 0.02, 0.075, 0.025, 0.11, { bevel: 0.01, rot: [-0.25, 0.25, 0.3] });
    addSphere(cyan, [p[0] + 0.06, p[1] + 0.025, p[2] - 0.085], 0.014, 0.014, 0.014, 8, 4);
    /* a second small module closer to the muzzle */
    const q = offUp(at(0.47), 0.20);
    addBevelBox(black, q[0] + 0.01, q[1], q[2], 0.075, 0.055, 0.14, { bevel: 0.02, rot: [-0.25, 0.25, 0.3] });
    addBevelBox(silver, q[0] + 0.0, q[1] - 0.04, q[2] - 0.01, 0.06, 0.018, 0.10, { bevel: 0.008, rot: [-0.25, 0.25, 0.3] });
  }
  /* front iron sight ring (the big silver ring in the reference) */
  {
    const c = [0.352, -0.132, -1.355];
    const axis = vnorm([-0.12, 0.04, 1.0]); /* facing the camera */
    addTorus(silver, c, axis, 0.064, 0.016, 28, 8, { uvTile: 0.4 });
    addTorus(black, [c[0], c[1], c[2] - 0.012], axis, 0.045, 0.009, 22, 6);
    /* crosshair inside the ring */
    addCylinder(black, [c[0] - 0.042, c[1], c[2] + 0.006], [c[0] + 0.042, c[1], c[2] + 0.006], 0.005, 0.005, 6);
    addCylinder(black, [c[0], c[1] - 0.042, c[2] + 0.006], [c[0], c[1] + 0.042, c[2] + 0.006], 0.005, 0.005, 6);
    addSphere(cyan, [c[0], c[1], c[2] + 0.01], 0.011, 0.011, 0.008, 8, 4);
    /* ring bracket down to the rail */
    addBevelBox(black, c[0] - 0.01, c[1] - 0.085, c[2] - 0.02, 0.075, 0.12, 0.085, { bevel: 0.018, rot: [0.25, 0, 0.2] });
    addBevelBox(silver, c[0] + 0.0, c[1] - 0.155, c[2] - 0.04, 0.10, 0.04, 0.15, { bevel: 0.014, rot: [0.25, 0, 0.15] });
  }
  /* side boxes, bolts and a side sling loop */
  for (const t of [0.20, 0.34, 0.55, 0.76]) {
    const p = at(t);
    addSphere(silver, [p[0] + 0.095, p[1] - 0.075, p[2] + 0.075], 0.028, 0.028, 0.022, 8, 4);
    addSphere(silver, [p[0] - 0.06, p[1] + 0.04, p[2] + 0.105], 0.022, 0.022, 0.018, 8, 4);
  }
  /* left-side boxy module + orange cable connector */
  {
    const p = at(0.28);
    addBevelBox(dark, p[0] - 0.12, p[1] - 0.06, p[2] + 0.04, 0.12, 0.2, 0.26, { bevel: 0.03, rot: [0.3, 0, -0.2] });
    addBevelBox(black, p[0] - 0.15, p[1] - 0.08, p[2] + 0.13, 0.075, 0.12, 0.14, { bevel: 0.025, rot: [0.3, 0, -0.2] });
  }
  /* M7 stencil decal on the camera-facing side of the tube */
  {
    const s = kit.part('sign_label');
    const c = [0.275, -0.305, -1.0];
    const rot = -0.56;
    const pts = [[-0.125, -0.065], [0.125, -0.065], [0.125, 0.065], [-0.125, 0.065]].map((p) => {
      const rr = rotVec(p[0], p[1], 0, 0, 0, rot);
      return [c[0] + rr[0], c[1] + rr[1], c[2] + rr[2]];
    });
    addPoly(s, pts, [0, 0, 1], [[0, 1], [1, 1], [1, 0], [0, 0]]);
  }
  /* gloved hand and grip below the tube, just peeking in from the bottom */
  const glove = kit.part('gun_glove');
  addBevelBox(glove, 0.48, -0.55, -0.72, 0.20, 0.19, 0.26, { bevel: 0.055, rot: [0.15, 0.15, 0.25] });
  for (let i = 0; i < 4; i++) {
    addBevelBox(glove, 0.40 - i * 0.025, -0.47 - i * 0.045, -0.71 + i * 0.012, 0.16, 0.055, 0.065, { bevel: 0.024, rot: [0.2, 0.1, 0.3] });
  }
  addBevelBox(glove, 0.55, -0.62, -0.78, 0.18, 0.22, 0.25, { bevel: 0.06, rot: [0.1, 0.1, 0.35] });
  /* orange sleeve/cuff peeking at the bottom center */
  addBevelBox(orange, 0.30, -0.70, -0.57, 0.17, 0.10, 0.17, { bevel: 0.04, rot: [0.3, 0.2, 0.3] });
  addBevelBox(black, 0.46, -0.46, -0.80, 0.15, 0.22, 0.10, { bevel: 0.03, rot: [0.1, 0.15, 0.22] });
}
