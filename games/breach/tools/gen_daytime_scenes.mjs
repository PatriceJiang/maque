#!/usr/bin/env node
/* Generate daytime rooftop fortress scenes (arena.scn + menu.scn) for NEON BREACH.
 * 100% Sculta GLB models + engine dynamic render.Weather + 4-cascade CSM sun shadows.
 */
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function glbEntity(name, meshPath, pos, rot = [0, 0, 0], scale = [1, 1, 1], opts = {}) {
  return {
    name,
    components: [
      {
        type: 'scene.Transform3D',
        local: {
          position: { x: pos[0], y: pos[1], z: pos[2] },
          rotation: { x: rot[0], y: rot[1], z: rot[2] },
          scale: { x: scale[0], y: scale[1], z: scale[2] },
        },
      },
      {
        type: 'render.MeshRenderer',
        mesh_path: meshPath,
        cast_shadow: opts.castShadow === false ? 0 : 1,
        receive_shadow: opts.receiveShadow !== false,
        frustum_culled: opts.cull !== false,
        occlusion_culled: opts.occCull !== false,
      },
    ],
  };
}

function buildEntities(isMenu) {
  const ents = [];

  // Main camera (game.js takes over in arena; menu.js orbits in menu)
  ents.push({
    name: 'cam',
    components: [
      {
        type: 'scene.Transform3D',
        local: {
          position: isMenu ? { x: -3.0, y: 4.35, z: 16.65 } : { x: 0.0, y: 1.62, z: 11.2 },
          rotation: { x: 0.0, y: 0.0, z: 0.0 },
          scale: { x: 1.0, y: 1.0, z: 1.0 },
        },
      },
      {
        type: 'render.Camera3D',
        active: true,
        priority: 0,
        fov_y: isMenu ? 58.0 : 76.0,
        near: 0.06,
        far: 420.0,
        clear_mode: 0,
        clear_color: { r: 0.36, g: 0.56, b: 0.82, a: 1.0 },
        exposure: 1.08,
        orbit_controls: false,
        occlusion_culling: false,
      },
    ],
  });

  // Dynamic Weather System (daytime morning start, procedural sky + clouds + wind + rain/snow/storm)
  ents.push({
    name: 'weather',
    components: [
      {
        type: 'render.Weather',
        enabled: true,
        preset: 0,
        time_of_day: 9.0,
        time_speed: 0.0,
        sun_azimuth: 44.0,
        auto_sun_light: true,
        procedural_sky: true,
        cloud_coverage: 0.36,
        cloud_density: 1.0,
        cloud_speed: 1.2,
        cloud_altitude: 115.0,
        wind_direction: { x: 0.88, y: 0.47 },
        wind_speed: 3.6,
        wind_gust_strength: 0.7,
        wind_gust_frequency: 0.45,
        wind_turbulence: 0.5,
        fog_height: 1.5,
        fog_height_falloff: 0.06,
        fog_inscatter: 0.65,
      },
    ],
  });

  // Primary sun directional light with 4-cascade CSM shadows (direction/color synced by render.Weather)
  ents.push({
    name: 'sun',
    components: [
      {
        type: 'scene.Transform3D',
        local: { rotation: { x: -0.72, y: 0.58, z: 0.0 } },
      },
      {
        type: 'render.Light',
        intensity: 2.85,
        color: { r: 1.0, g: 0.96, b: 0.90, a: 1.0 },
        shadow_mode: 2,
        shadow_distance: 68.0,
        shadow_cascades: 4,
        shadow_resolution: 1024,
        shadow_split_lambda: 0.65,
        shadow_cascade_blend: 0.15,
        shadow_normal_bias: 0.025,
        shadow_fade_distance: 0.16,
      },
    ],
  });

  // Cool sky hemisphere fill light from opposite azimuth (keeps shadowed faces crisp & legible)
  ents.push({
    name: 'sky_fill',
    components: [
      {
        type: 'scene.Transform3D',
        local: { rotation: { x: -0.45, y: -2.4, z: 0.0 } },
      },
      {
        type: 'render.Light',
        intensity: 0.22,
        color: { r: 0.58, g: 0.76, b: 1.0, a: 1.0 },
        shadow_mode: 0,
      },
    ],
  });

  // Warm solar reactor core point light (subtle local bounce on center court)
  ents.push({
    name: 'core_light',
    components: [
      {
        type: 'scene.Transform3D',
        local: { position: { x: 0.0, y: 4.55, z: 0.0 } },
      },
      {
        type: 'render.Light',
        type: 1,
        intensity: 2.2,
        range: 14.0,
        shadow_mode: 0,
        color: { r: 1.0, g: 0.68, b: 0.28, a: 1.0 },
      },
    ],
  });

  // ---- Sculta GLB Arena Architecture ----
  ents.push(glbEntity('arena_floor', 'assets/models/arena_floor.glb', [0, 0, 0], [0, 0, 0], [1, 1, 1], { castShadow: false, cull: false }));
  ents.push(glbEntity('arena_wall', 'assets/models/arena_wall.glb', [0, 0, 0], [0, 0, 0], [1, 1, 1], { castShadow: true, cull: false }));
  ents.push(glbEntity('arena_skyline', 'assets/models/arena_skyline.glb', [0, 0, 0], [0, 0, 0], [1, 1, 1], { castShadow: false, receiveShadow: false, cull: false }));

  // Central Solar Reactor Pedestal + animated core orb + 2 orbital gimbal rings
  ents.push(glbEntity('arena_core_base', 'assets/models/arena_core_base.glb', [0, 0, 0]));
  ents.push(glbEntity('core_heart', 'assets/models/arena_core_orb.glb', [0, 4.55, 0], [0, 0.35, 0], [1, 1, 1], { castShadow: false }));
  ents.push(glbEntity('core_ring_a', 'assets/models/arena_core_ring.glb', [0, 4.55, 0], [0.52, 0.35, 0.30], [1.0, 1.0, 1.0], { castShadow: false }));
  ents.push(glbEntity('core_ring_b', 'assets/models/arena_core_ring.glb', [0, 4.55, 0], [-0.38, -0.55, -0.42], [0.80, 0.80, 0.80], { castShadow: false }));

  // Tactical Cover — aligned 1:1 with ARENA.colliders in scripts/gen/arena.js
  ents.push(glbEntity('shield_l', 'assets/models/arena_shield_frame.glb', [-2.6, 0, 8.0]));
  ents.push(glbEntity('shield_r', 'assets/models/arena_shield_frame.glb', [ 2.6, 0, 8.0]));

  ents.push(glbEntity('barricade_fl', 'assets/models/arena_barricade.glb', [-7.2, 0, 5.4]));
  ents.push(glbEntity('barricade_fr', 'assets/models/arena_barricade.glb', [ 7.2, 0, 5.4]));
  ents.push(glbEntity('barricade_sl', 'assets/models/arena_barricade.glb', [-10.2, 0, -1.4], [0, Math.PI * 0.5, 0]));
  ents.push(glbEntity('barricade_sr', 'assets/models/arena_barricade.glb', [ 10.2, 0, -1.4], [0, Math.PI * 0.5, 0]));

  ents.push(glbEntity('crate_l', 'assets/models/arena_crate.glb', [-6.4, 0, -7.6]));
  ents.push(glbEntity('crate_r', 'assets/models/arena_crate.glb', [ 6.4, 0, -7.6]));

  // 8 Perimeter Weather / Solar Masts around the circular fortress wall (r=17.55)
  for (let i = 0; i < 8; ++i) {
    const a = (i * 45 + 22.5) * Math.PI / 180;
    const x = Math.cos(a) * 17.55;
    const z = Math.sin(a) * 17.55;
    const yaw = Math.atan2(x, z); // face inward toward (0,0,0)
    ents.push(glbEntity('pylon_' + i, 'assets/models/arena_pylon.glb', [+x.toFixed(3), 0, +z.toFixed(3)], [0, +yaw.toFixed(4), 0]));
  }

  return ents;
}

function makeScene(isMenu) {
  return {
    title: isMenu ? 'NEON BREACH // MENU' : 'NEON BREACH // SOLAR SPIRE',
    script: isMenu ? 'scripts/menu.js' : 'scripts/game.js',
    width: 1280,
    height: 720,
    views: 1,
    seed: 2026,
    tone_mapping: 4,
    msaa_samples: 4,
    env_color: { r: 0.24, g: 0.34, b: 0.48, a: 1.0 },
    env_intensity: 0.42,
    env_sky_color: { r: 0.42, g: 0.64, b: 0.94, a: 1.0 },
    env_ground_color: { r: 0.16, g: 0.17, b: 0.19, a: 1.0 },
    env_highlight: 1.1,
    env_texture: 'assets/sky/day_ibl.hdr',
    env_background: false,
    entities: buildEntities(isMenu),
  };
}

// Note: render.Light uses duplicate "type" key in JSON for Point lights (component type + LightType enum).
// JSON.stringify deduplicates keys, so patch "type": "render.Light" on core_light cleanly.
function serializeScene(obj) {
  let json = JSON.stringify(obj, null, 2) + '\n';
  json = json.replace(
    /("name": "core_light"[\s\S]*?"components": \[\s*\{[\s\S]*?\},\s*\{\s*)"type": 1,/,
    '$1"type": "render.Light",\n        "type": 1,'
  );
  return json;
}

fs.writeFileSync(path.join(ROOT, 'arena.scn'), serializeScene(makeScene(false)));
fs.writeFileSync(path.join(ROOT, 'menu.scn'), serializeScene(makeScene(true)));
console.log('generated daytime arena.scn and menu.scn (100% Sculta GLB + render.Weather + 4-cascade CSM)');
