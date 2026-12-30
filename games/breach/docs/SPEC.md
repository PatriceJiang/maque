# NEON BREACH — build contract & art direction

> **后续迭代说明（最终交付状态）**：本文件是早期夜间赛博朋克原型的构建契约。
> 当前仓库中的 `games/breach/` 已按后续需求完整升级为：**白天屋顶堡垒 + 全 Sculta 水密 `.glb` 模型（22 份）+
> PBR 贴图/清漆/高光 + 白天 HDR IBL + 4 级 CSM 实时阴影 + 动态天气 + 指针锁定鼠标 + 全中文 UI**，
> 不再使用早期的合并 `.mesh.json` 夜间场景。最终结构、操作、材质与验收方式以 `games/breach/README.md` 为准。

> Working title: **NEON BREACH** — containment protocol / Sector 09.
> Folder: `games/breach/` (game package id `game.breach`).
> A 3D first-person wave shooter for maque, 100% `.scn` + `.js` + generated assets.
> Run from the repo root with `build-win-release\samples\player\maque_player.exe games\breach\menu.scn`
> (or `games\breach\run.cmd`).

## Fantasy / pitch

Year 2089. Aegis Spire, Sector 09. A rogue synthetic swarm has broken into the vault court.
You are BREACH-7, the last operator inside the containment ring. Hold the court through five
incursions and destroy the **WARDEN** overseer before the vault falls.

Tone: cold neon-industrial arena at night, deep navy + steel, cyan/violet architecture,
hot amber/magenta hostiles. Crisp, cinematic, angular. No cute or toy-like shapes.
UI language is English (the shared font is Latin-first); README/notes are Chinese.

Palette:
- Environment: navy `#060b16`, steel `#182437`, cyan `#35e8ff`, violet `#8b5cff`,
  warm white `#ffe6c4`, amber core `#ffb347`.
- Hostiles: hot magenta `#ff2e73` (skitter), cyan-white `#7fd8ff` with orange visor
  (sentinel), orange/red `#ff5a2a` (brute), red/gold `#ff3148` + `#ffd166` (warden).
- Pickups: health green `#58ff9a`, ammo yellow `#ffd84a`.
- Player weapon accents: cyan/white (pulse), amber/orange (scatter).

## Gameplay summary (lead implements in `scripts/game.js`)

- Scene: one circular rooftop containment arena. 1280×720 design resolution.
- Mouse sweep turns the camera, WASD moves, LMB fires, RMB focus/zoom, Space dash,
  Shift sprint, R reload, 1/2 weapons, Esc pause. Session-only FPS controls (no engine edits).
- Two weapons: VX-9 PULSE CARBINE (auto, cyan) and BR-12 SCATTER CANNON (8 pellets, amber).
- Five waves (4 escalating + WARDEN boss), score/combo, health+shield, pickups,
  headshots, wave banners, pause, win/lose screens, persistent best score via `storage`.
- Debug hooks: `MAQUE_GAME_BOT=1`, `MAQUE_GAME_START_WAVE=N`, `MAQUE_GAME_SEED=N`.
- The lead's game code uses **its own ray/AABB/sphere tests** against `ARENA.colliders`
  and enemy hit spheres; it does not rely on `scene_raycast`.

## Required folder layout (target)

```text
games/breach/
  maque.package.json              lead
  run.cmd                         lead
  arena.scn                       arena-art (script: scripts/game.js)
  menu.scn                        arena-art + menu UI (script: scripts/menu.js)
  README.md                       lead
  verify.ps1                      qa
  docs/SPEC.md                    lead (this file)
  scripts/
    game.js                       lead
    menu.js                       arena-art
    gen/arena.js                  arena-art (ARENA data, see contract)
    lib/ui.js                     lead
    lib/color.js                  lead
    lib/models.js                 models (enemy + weapon first-person models)
    lib/audio.js                  audio
  assets/
    world/*.mesh.json             arena-art (input)
    sky/breach_sky.png            arena-art (equirect 2048x1024 or 1024x512)
    tex/*.png                     arena-art (tileable environment textures)
    ui/*.png                      lead / optional ui art
    audio/*.wav                   audio
  tools/
    gen_arena.mjs (or .py)        arena-art (deterministic generator)
    gen_audio.py                  audio
    preview_models.scn/.js        models (local gallery, may remove or keep)
  sims/*.json                     qa
  shots/*.png                     qa + lead (commit final beauty shots)
  reports/*.md                    qa + lead
```

Do not edit files outside your assigned scope. Never edit engine C++ or another game.
Do not use external images/audio: everything must be generated deterministically in-repo.

---

## ARENA contract (arena-art → lead)

`games/breach/scripts/gen/arena.js` must export `ARENA` (ESM):

```js
export const ARENA = {
  id: 'court',
  name: 'VAULT COURT',
  actorRadius: 16.6,            // actors (player/enemies) are constrained inside this XZ circle
  shotRadius: 18.2,             // shots collide with the inner wall cylinder at this radius
  playerSpawn: { x: 0, z: 11.2, yaw: 0 },   // yaw 0 faces -Z (toward the core)
  enemySpawns: [[x,z], ...],    // >= 10 open points, inside actorRadius-1, >= 6m from player spawn
  pickupSpots: [[x,z], ...],    // >= 8 open points, not inside colliders
  colliders: [
    { kind: 'box', x: 0, z: 0, hx: 1, hz: 1, y0: 0, y1: 1.2 },
    { kind: 'cylinder', x: 0, z: 0, r: 1.6, y0: 0, y1: 3.2 },
  ],
};
export default ARENA;
```

- Collision boxes are **axis-aligned** (hx/hz half extents) and must match visible cover.
- Every collider must be spaced so the arena stays navigable: keep a 2.2m-wide corridor
  around cover, never enclose the center completely, keep playerSpawn and enemySpawns open.
- `arena.scn` must contain an entity named `cam` with `scene.Transform3D` +
  `render.Camera3D` (`orbit_controls: false`, `clear_mode: 0` so the sky is visible,
  near ≤ 0.08, far ≥ 250, fov_y ~ 74–80, exposure tuned). Game sets its transform/fov.
- Environment: equirect sky via `env_texture: "assets/sky/breach_sky.png"` +
  `env_background: true`; fog + ACES tone mapping recommended; MSAA 4 if performance allows.
- Lights: up to 8 (incl. sun/fill). Include `sun` directional with shadows
  (`shadow_mode: 2`, 1024–2048), a cool fill, and 3–5 colored point lights
  (cyan/violet on pylons, amber at core). Avoid washing out the scene.
- Static world should be **merged** by material into ~8–16 `.mesh.json` draws
  (floor, wall band, trim, cover, props, city, neon_cyan, neon_magenta, neon_amber…).
  Use procedural geometry + generated tileable textures/PBR. No per-prop entity spam.
- Add 1–3 ambient `render.ParticleEmitter3D` emitters (embers at core, dust) if cheap.
- `menu.scn`: a live 3D hero view of the arena (camera slowly orbiting; no enemies) with
  `script: "scripts/menu.js"`; script owns all 2D UI. Must look good as a 1280×720
  screenshot: large title **NEON BREACH**, kicker "AEGIS SPIRE // SECTOR 09", subtitle
  "CONTAINMENT PROTOCOL", menu items **START BREACH / FIELD MANUAL / QUIT**, best score,
  and a one-line controls hint. Menu logic: Up/Down/W/S select, Enter/Space confirm,
  Esc quit, Field Manual overlay (toggle with Enter/Esc), then calls
  `director_load_scene(scenePath('arena.scn'))`. Log `breach menu ready best=<n>` on start.
  Read best from `storage.get('breach.best')` (default 0). Keep UI readable over the
  3D backdrop (gradient panels / dark scrims). Use the shared font (default works).

Arena visual requirements:
- Circular containment court: dark panel floor with ring markings/hazard arcs, tall
  segmented walls with neon slots, a glowing vault core at center, 4–8 cover pieces
  (barricades/crates/holo-shields), neon pylons/gantry frames, and a distant megacity
  skyline silhouette beyond the walls. Open sky above with dramatic clouds/stars/glow.
- The arena must look authored from first-person eye height (1.62m): foreground cover,
  midground core/pylons, background walls/skyline. Avoid huge flat empty surfaces.
- The player spawn must have a strong initial composition facing the core.

## Models contract (models → lead)

`games/breach/scripts/lib/models.js` exports:

```js
// Enemy: root entity at ground y=0, facing -Z, built from primitives / small meshes.
// Game moves/rotates `root`; models must not overwrite root transform after build.
export function buildEnemy(kind) // 'skitter' | 'sentinel' | 'brute' | 'warden'
// -> { root, parts: [entityIds], hitSpheres: [{x,y,z,r,zone:'body'|'head'|'core'}],
//      height, radius, handles }
// hitSpheres are in root-local coords (root at origin, facing -Z), approximate the
// visual volumes tightly; include a head/core weak point sphere.

export function animateEnemy(model, kind, t, s)
// t = seconds, s = { moving: bool, attack: 0..1, hit: 0..1, charge: 0..1, dead: 0..1 }
// Deterministic, cheap (only node_set_local_* / node_set_number when needed).
// Drives parts: bob, legs, ring rotation, arm/core motion. Do NOT touch root.

// Weapon: first-person view model built in CAMERA-LOCAL space (camera looks -Z,
// +X right, +Y up). Root is an empty entity; game parents root to the camera.
export function buildWeapon(kind) // 'pulse' | 'scatter'
// -> { root, parts: [ids], muzzle: {x,y,z}, handles }
// Visible in the lower-right of a 78° vertical FOV frame at 16:9:
// roughly x 0.22..0.62, y -0.38..-0.04, z -0.45..-1.05.

export function animateWeapon(model, kind, t, s)
// s = { recoil:0..1, reload:0..1 (progress 0→1), switching:0..1, moving:0..1,
//       aimed:0..1, sprint:0..1, firing:bool }
// Drives idle sway, recoil kick, reload dip/roll, sprint tilt, aim centering.
// Returns the current muzzle point in camera-local space {x,y,z}.
```

- Budget: skitter ≤ 8 render parts, sentinel ≤ 10, brute ≤ 10, warden ≤ 18,
  each weapon ≤ 12 render parts. Use PBR materials + emissive accents (no per-part
  `node_add_component` in the animation loop; only transforms at runtime).
- Silhouette/reads at 6–35m: skitter = low four-legged spider drone, glowing magenta
  core/eye; sentinel = ~1.9m humanoid security android with cyan armor panels and an
  orange visor, rifle arm; brute = ~2.8m heavy juggernaut with huge shoulders, orange
  reactor chest, heavy arms; warden = ~4.2m hovering overseer with red/gold core,
  rotating armor rings and cannons. Player must tell them apart instantly.
- Models preview: build `tools/preview_models.scn/.js` (can live in `games/breach/`),
  render `shots/preview_enemies.png` and `shots/preview_weapons.png`, iterate until good.
  Report part counts and the two shots when done.
- Local +Z? No: all models face **-Z**.

## Audio contract (audio → lead)

`games/breach/scripts/lib/audio.js` exports:

```js
export function initAudio()               // called once from game start; starts ambient loop
export function play(name, volume = 1)    // one-shot SFX by logical name
export function setMuted(on)
export function isMuted()
export function stopAll()
```

- `audio_play` needs a VFS path; determine the working path under the scene root
  (likely `/assets/audio/<name>.wav`) and verify with `MAQUE_TRACE_AUDIO=1`.
- Required logical names: `rifle`, `scatter`, `empty`, `reload`, `reload_done`,
  `hit`, `headshot`, `kill`, `hurt`, `shield_break`, `dash`, `pickup`,
  `enemy_shoot`, `slam`, `boss_roar`, `boss_phase`, `wave_start`, `wave_clear`,
  `victory`, `gameover`, `menu_move`, `menu_confirm`, `ambient`.
- 48 kHz, 16-bit PCM WAV. Short musical/synth SFX, punchy and not harsh; ambient is a
  loopable dark sci-fi drone (8–12s, seamless edge fade). Peak ≤ -1 dBFS, no DC.
- Generate deterministically via `tools/gen_audio.py` (stdlib + numpy allowed) into
  `assets/audio/`. Also log/verify each name loads (audio may be null in headless);
  write a short `reports/audio.md` with durations/levels and how it was verified.
- `audio.js` must tolerate `audio_play` returning 0 (audio device missing) and be cheap
  to call every shot. Menu script may import `play`/`initAudio` for menu sounds
  (ui sounds optional if menu.js doesn't call them).

---

## Rules for everyone

- Work only inside `games/breach/` and only on files in your scope.
- Use `node`/`python` for generation; check in generators + generated assets.
- Screenshots: run from repo root, e.g.
  `build-win-release\samples\player\maque_player.exe --shot games\breach\shots\<name>.png --shot-frame 90 games\breach\<scene>.scn`
  with `MAQUE_WINDOW=1280x720`, `MAQUE_PACE=0`. Inspect the result yourself and iterate.
- Bash/pwsh is Windows PowerShell 5.1-safe; avoid non-ASCII in `.ps1`.
- Report back: files touched, what works, screenshots, remaining risks.
- Lead owns `game.js`, HUD/menu integration decisions, README, final verification.
