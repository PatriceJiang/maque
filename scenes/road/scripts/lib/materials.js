/* Material palette for the runtime-built street set.
 * Albedo textures are generated procedurally (tools/gen_textures.py); geometry UVs are
 * authored in "tiles" so materials only carry look parameters here.
 */
const T = 'textures/';

function m(tex, color, rough, metal, extra) {
  return Object.assign({
    tex: tex ? T + tex + '.png' : '',
    color: color || [1, 1, 1],
    rough: rough === undefined ? 0.75 : rough,
    metal: metal || 0,
  }, extra || {});
}

export const MATERIALS = {
  /* ground */
  grass: m('grass', [1.08, 1.12, 0.92], 0.95, 0, { env: 0.55 }),
  grass_dark: m('grass', [0.72, 0.83, 0.68], 0.95, 0, { env: 0.5 }),
  soil: m('rubble_dark', [0.46, 0.34, 0.26], 0.98, 0),
  asphalt: m('asphalt', [1.0, 1.0, 1.0], 0.9, 0, { env: 0.35 }),
  asphalt_patch: m('asphalt', [0.72, 0.73, 0.76], 0.92, 0),
  sidewalk: m('sidewalk', [1.0, 0.99, 0.96], 0.9, 0),
  curb: m('sidewalk', [0.9, 0.9, 0.88], 0.86, 0),
  road_yellow: m(null, [0.95, 0.68, 0.10], 0.72, 0, { env: 0.3 }),
  road_white: m(null, [0.86, 0.86, 0.8], 0.8, 0),
  concrete: m('sidewalk', [0.88, 0.87, 0.83], 0.88, 0),
  concrete_pale: m(null, [0.74, 0.74, 0.71], 0.9, 0),
  concrete_dark: m('rubble_concrete', [0.62, 0.62, 0.61], 0.92, 0),

  /* buildings */
  wall_white: m('clapboard_white', [1.08, 1.03, 0.95], 0.82, 0, { env: 0.52 }),
  wall_cream: m('clapboard_cream', [1.0, 0.98, 0.9], 0.84, 0, { env: 0.45 }),
  wall_blue: m('clapboard_white', [0.64, 0.78, 0.88], 0.84, 0, { env: 0.45 }),
  wall_sage: m('clapboard_white', [0.71, 0.83, 0.72], 0.84, 0, { env: 0.45 }),
  wall_yellow: m('clapboard_cream', [1.0, 0.8, 0.46], 0.84, 0, { env: 0.4 }),
  wall_orange: m('clapboard_cream', [0.94, 0.57, 0.34], 0.84, 0, { env: 0.4 }),
  wall_grey: m('clapboard_white', [0.64, 0.66, 0.68], 0.86, 0, { env: 0.4 }),
  wall_brick: m('brick_light', [1.0, 0.95, 0.9], 0.86, 0, { env: 0.4 }),
  wall_red: m('brick_light', [0.86, 0.56, 0.46], 0.86, 0, { env: 0.4 }),
  wall_store: m('clapboard_cream', [0.6, 0.58, 0.52], 0.88, 0, { env: 0.35 }),
  brick_red: m('brick_red', [1.0, 0.97, 0.9], 0.86, 0, { env: 0.4 }),
  brick_chimney: m('brick_red', [1.16, 0.97, 0.8], 0.86, 0, { env: 0.4 }),
  roof_orange: m('roof_orange', [1.0, 0.95, 0.9], 0.7, 0, { env: 0.5 }),
  roof_dark: m('roof_dark', [1.0, 0.98, 0.94], 0.82, 0),
  roof_brown: m('roof_dark', [1.1, 0.86, 0.66], 0.82, 0),
  roof_grey: m('roof_dark', [0.78, 0.82, 0.88], 0.82, 0),
  trim_white: m(null, [0.93, 0.93, 0.9], 0.7, 0),
  trim_cream: m(null, [0.86, 0.82, 0.7], 0.75, 0),
  trim_dark: m(null, [0.12, 0.13, 0.15], 0.7, 0),
  trim_black: m(null, [0.035, 0.036, 0.04], 0.55, 0.15),
  trim_green: m(null, [0.08, 0.27, 0.15], 0.62, 0),
  shutter_green: m(null, [0.07, 0.25, 0.14], 0.62, 0),
  shutter_blue: m(null, [0.18, 0.29, 0.4], 0.62, 0),
  shutter_white: m(null, [0.88, 0.86, 0.78], 0.68, 0),
  glass: m(null, [0.045, 0.07, 0.11], 0.09, 0.15, { env: 1.25, clearcoat: 0.4 }),
  glass_warm: m(null, [0.13, 0.11, 0.075], 0.12, 0.1, { env: 1.3 }),
  foundation: m('sidewalk', [0.62, 0.61, 0.58], 0.92, 0, { env: 0.3 }),
  wood_orange: m('wood_planks', [1.0, 0.67, 0.33], 0.8, 0, { env: 0.35 }),
  wood_brown: m('wood_planks', [0.82, 0.62, 0.42], 0.86, 0, { env: 0.3 }),
  wood_pale: m('wood_planks', [0.95, 0.9, 0.77], 0.88, 0),
  wood_dark: m('wood_planks', [0.43, 0.32, 0.23], 0.86, 0),
  wood_red: m('wood_planks', [0.75, 0.28, 0.18], 0.8, 0),

  /* rubble & debris */
  rubble_brick: m('rubble_brick', [0.94, 0.83, 0.72], 0.92, 0, { env: 0.28 }),
  rubble_brick_light: m('rubble_brick', [1.05, 0.92, 0.79], 0.92, 0, { env: 0.28 }),
  rubble_brick_dark: m('rubble_brick', [0.7, 0.53, 0.43], 0.94, 0, { env: 0.25 }),
  rubble_concrete: m('rubble_concrete', [0.6, 0.59, 0.56], 0.94, 0, { env: 0.26 }),
  rubble_concrete_white: m('rubble_concrete', [0.73, 0.71, 0.67], 0.92, 0, { env: 0.28 }),
  rubble_dark: m('rubble_dark', [0.9, 0.9, 0.9], 0.94, 0, { env: 0.22 }),
  rubble_dark_brown: m('rubble_dark', [1.08, 0.83, 0.64], 0.94, 0, { env: 0.22 }),
  rock: m('stone', [0.64, 0.59, 0.5], 0.95, 0, { env: 0.26 }),
  rock_warm: m('stone', [0.72, 0.62, 0.49], 0.95, 0, { env: 0.26 }),
  rock_pale: m('stone', [0.76, 0.73, 0.66], 0.94, 0, { env: 0.27 }),
  red_panel: m(null, [0.85, 0.08, 0.035], 0.55, 0.05, { env: 0.5 }),
  green_panel: m(null, [0.06, 0.34, 0.25], 0.62, 0.05),
  metal_beam: m('metal_white', [0.4, 0.42, 0.44], 0.55, 0.5, { env: 0.7 }),
  metal_bar: m(null, [0.32, 0.34, 0.36], 0.45, 0.75, { env: 0.8 }),

  /* truck / haul */
  metal_white: m('metal_white', [0.5, 0.535, 0.58], 0.74, 0.05, { env: 0.4 }),
  metal_white_edge: m('metal_white', [0.47, 0.5, 0.545], 0.62, 0.28, { env: 0.55 }),
  metal_trim: m(null, [0.58, 0.61, 0.65], 0.4, 0.7, { env: 0.85 }),
  metal_dark: m(null, [0.075, 0.08, 0.09], 0.5, 0.35, { env: 0.55 }),
  metal_black: m(null, [0.025, 0.026, 0.03], 0.5, 0.25, { env: 0.45 }),
  metal_rivet: m(null, [0.42, 0.44, 0.46], 0.35, 0.85, { env: 0.8 }),
  hay: m('hay', [0.78, 0.62, 0.36], 0.86, 0, { env: 0.34 }),
  hay_shade: m('hay', [0.65, 0.49, 0.28], 0.88, 0, { env: 0.3 }),
  strap_white: m(null, [0.86, 0.85, 0.79], 0.72, 0, { env: 0.45 }),
  truck_bed: m('rubble_dark', [0.24, 0.25, 0.27], 0.82, 0.1, { env: 0.4 }),
  truck_tread: m('rubble_dark', [0.16, 0.17, 0.18], 0.86, 0.08, { env: 0.35 }),

  /* kiosk */
  kiosk_green: m(null, [0.022, 0.19, 0.15], 0.5, 0.1, { env: 0.45 }),
  kiosk_green_light: m(null, [0.032, 0.26, 0.2], 0.5, 0.1, { env: 0.45 }),
  kiosk_teal: m(null, [0.018, 0.14, 0.145], 0.52, 0.15, { env: 0.45 }),
  kiosk_yellow: m(null, [0.95, 0.72, 0.04], 0.45, 0.1, { env: 0.6 }),
  kiosk_hazard_dark: m(null, [0.035, 0.04, 0.035], 0.6, 0.1),
  kiosk_red: m(null, [0.82, 0.16, 0.06], 0.38, 0.2, { env: 0.7, emissive: [0.35, 0.04, 0.01], emissiveIntensity: 0.55 }),
  kiosk_interior: m(null, [0.016, 0.018, 0.02], 0.85, 0, { env: 0.12 }),
  kiosk_seat: m(null, [0.05, 0.055, 0.062], 0.82, 0, { env: 0.25 }),
  kiosk_silver: m(null, [0.7, 0.72, 0.72], 0.35, 0.8, { env: 0.85 }),
  glass_dark: m(null, [0.015, 0.02, 0.026], 0.12, 0.2, { env: 0.8 }),
  sign_keep: m('keep_back', [1, 1, 1], 0.52, 0.05, { env: 0.5, unlitBoost: 0.18 }),
  sign_street: m('street_sign', [1.14, 1.14, 1.12], 0.55, 0.05, { env: 0.35 }),
  sign_stop: m('stop_sign', [1.1, 1.1, 1.08], 0.48, 0.05, { env: 0.4, alphaMode: 1, alphaCutoff: 0.35 }),
  sign_hardware: m('hardware_sign', [1.06, 1.06, 1.04], 0.6, 0, { env: 0.35 }),
  sign_label: m('gun_label', [1, 1, 1], 0.5, 0.1, { env: 0.4, alphaMode: 1, alphaCutoff: 0.35, side: 2 }),

  /* street furniture / cars */
  black_paint: m(null, [0.035, 0.037, 0.042], 0.34, 0.55, { env: 0.85 }),
  lamp_glass: m(null, [0.78, 0.76, 0.58], 0.25, 0.0, { env: 1.0, emissive: [1.0, 0.82, 0.45], emissiveIntensity: 0.75 }),
  brass: m(null, [0.62, 0.42, 0.16], 0.35, 0.8, { env: 0.9 }),
  hydrant_red: m(null, [0.82, 0.085, 0.04], 0.48, 0.2, { env: 0.65 }),
  hydrant_silver: m(null, [0.62, 0.64, 0.65], 0.35, 0.85, { env: 0.9 }),
  car_blue: m(null, [0.13, 0.21, 0.28], 0.28, 0.55, { env: 0.85, clearcoat: 0.5 }),
  car_silver: m(null, [0.62, 0.66, 0.68], 0.3, 0.7, { env: 1.0 }),
  car_white: m(null, [0.88, 0.9, 0.91], 0.3, 0.35, { env: 0.9 }),
  car_yellow: m(null, [0.94, 0.68, 0.07], 0.38, 0.3, { env: 0.85 }),
  car_red: m(null, [0.68, 0.11, 0.07], 0.3, 0.45, { env: 0.9 }),
  rubber: m(null, [0.028, 0.029, 0.032], 0.9, 0, { env: 0.2 }),
  chrome: m(null, [0.82, 0.84, 0.86], 0.18, 0.95, { env: 1.1 }),
  car_glass: m(null, [0.04, 0.065, 0.09], 0.08, 0.25, { env: 1.8 }),
  light_red: m(null, [0.85, 0.07, 0.04], 0.25, 0.1, { env: 0.8, emissive: [0.9, 0.08, 0.03], emissiveIntensity: 0.7 }),
  light_amber: m(null, [0.95, 0.55, 0.06], 0.25, 0.1, { env: 0.8, emissive: [0.9, 0.45, 0.04], emissiveIntensity: 0.6 }),
  light_white: m(null, [0.95, 0.93, 0.82], 0.2, 0.1, { env: 0.8, emissive: [1.0, 0.95, 0.78], emissiveIntensity: 0.8 }),
  sign_back: m(null, [0.5, 0.52, 0.53], 0.5, 0.6, { env: 0.7 }),

  /* vegetation */
  leaves: m('leaves', [0.74, 0.9, 0.6], 0.9, 0, { env: 0.42, alphaMode: 1, alphaCutoff: 0.34, side: 2, castShadow: 2, noShadowCull: false }),
  leaves_deep: m('leaves', [0.55, 0.74, 0.47], 0.9, 0, { env: 0.36, alphaMode: 1, alphaCutoff: 0.34, side: 2, castShadow: 2 }),
  leaves_sun: m('leaves', [0.9, 0.99, 0.68], 0.9, 0, { env: 0.5, alphaMode: 1, alphaCutoff: 0.34, side: 2, castShadow: 2 }),
  leaves_red: m('leaves', [1.2, 0.55, 0.32], 0.9, 0, { env: 0.5, alphaMode: 1, alphaCutoff: 0.34, side: 2, castShadow: 2 }),
  bark: m('bark', [1.0, 0.95, 0.88], 0.96, 0, { env: 0.3 }),
  bark_dark: m('bark', [0.72, 0.68, 0.63], 0.96, 0, { env: 0.28 }),
  flower_red: m(null, [0.88, 0.1, 0.09], 0.75, 0),
  flower_pink: m(null, [0.94, 0.42, 0.55], 0.75, 0),
  flower_white: m(null, [0.93, 0.92, 0.87], 0.78, 0),
  flower_yellow: m(null, [0.94, 0.74, 0.18], 0.78, 0),
  flower_purple: m(null, [0.5, 0.32, 0.75], 0.78, 0),
  urn_white: m('metal_white', [0.9, 0.9, 0.86], 0.6, 0, { env: 0.45 }),
  planter_brick: m('brick_red', [0.9, 0.8, 0.72], 0.9, 0),
  mint: m(null, [0.46, 0.82, 0.64], 0.6, 0, { env: 0.45 }),

  /* held rocket launcher */
  gun_body: m('gun_metal', [0.52, 0.55, 0.46], 0.48, 0.38, { env: 0.6 }),
  gun_dark: m('gun_metal', [0.24, 0.26, 0.23], 0.5, 0.45, { env: 0.42 }),
  gun_olive: m('gun_metal', [0.6, 0.64, 0.47], 0.56, 0.28, { env: 0.5 }),
  gun_yellow: m(null, [0.78, 0.49, 0.02], 0.42, 0.2, { env: 0.5 }),
  gun_black: m(null, [0.03, 0.032, 0.035], 0.42, 0.4, { env: 0.55 }),
  gun_silver: m(null, [0.65, 0.67, 0.68], 0.28, 0.9, { env: 0.95 }),
  gun_cyan: m(null, [0.1, 0.55, 0.6], 0.3, 0.2, { env: 0.8, emissive: [0.05, 0.3, 0.32], emissiveIntensity: 0.5 }),
  gun_orange: m(null, [0.88, 0.3, 0.08], 0.45, 0.15, { env: 0.65 }),
  gun_glove: m('bark', [0.22, 0.2, 0.18], 0.9, 0),

  /* soft unlit cumulus cards in the far sky (generated by tools/gen_clouds.py) */
  cloud: Object.assign(m(null, [1.0, 1.0, 1.0], 1.0, 0), {
    tex: 'sky/clouds.png', unlit: true, alphaMode: 2, side: 2, env: 0.0, castShadow: 0,
  }),
};

/* Flat highlight/shadow proxy for plants etc. kept for readability. */
export function matColor(key) {
  const c = MATERIALS[key] ? MATERIALS[key].color : [1, 1, 1];
  return c;
}

export function applyMaterial(pm, cfg) {
  pm.base_color = color(cfg.color[0], cfg.color[1], cfg.color[2], 1.0);
  pm.metallic = cfg.metal || 0.0;
  pm.roughness = cfg.rough === undefined ? 0.75 : cfg.rough;
  if (cfg.tex) pm.base_color_texture = cfg.tex;
  if (cfg.emissive) {
    pm.emissive = vec3(cfg.emissive[0], cfg.emissive[1], cfg.emissive[2]);
    pm.emissive_intensity = cfg.emissiveIntensity === undefined ? 1.0 : cfg.emissiveIntensity;
  }
  if (cfg.alphaMode !== undefined) {
    pm.alpha_mode = cfg.alphaMode;
    pm.alpha_cutoff = cfg.alphaCutoff === undefined ? 0.35 : cfg.alphaCutoff;
  }
  if (cfg.side !== undefined) pm.side = cfg.side;
  if (cfg.clearcoat !== undefined) pm.clearcoat = cfg.clearcoat;
  if (cfg.env !== undefined) pm.env_intensity = cfg.env;
  if (cfg.unlitBoost) pm.emissive_intensity = 0.0;
  if (cfg.unlit) {
    pm.shading_model = 2;   /* Basic / unlit */
    pm.opacity = 1.0;
  }
}
