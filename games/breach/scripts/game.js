/* NEON BREACH — gameplay runtime (arena.scn).
 *
 * 单人第一人称波次射击：5 波（4 普通 + WARDEN 首领）、两把武器、护盾/生命、
 * 拾取物、连击计分、爆头、暂停/阵亡/胜利界面、最高分存档。
 *
 * 所有玩法/碰撞/命中判定都在脚本内（mathx.js 的射线 vs 掩体/OBB + 敌球），
 * 不依赖 scene_raycast —— 这样第一人称武器模型不会挡住射线。
 * 确定性：固定 dt 驱动，只用 mulberry32 自有 RNG，不读墙钟/不用 Math.random。
 */
import { ARENA } from './gen/arena.js';
import { createFx } from './lib/fx.js';
import { createHud, C } from './lib/hud.js';
import { buildEnemy, animateEnemy, buildWeapon, animateWeapon } from './lib/models.js';
import { initAudio, play } from './lib/audio.js';
import { GAME, WEAPONS, ENEMIES, WAVES, WAVE_COUNT, buildWaveQueue } from './lib/data.js';
import * as M from './lib/mathx.js';

const EYE = GAME.eyeHeight;
const SWITCH_DUR = 0.34;
const INTERMISSION_TIME = 3.6;
const BOSS_DOWN_TIME = 1.85;
const INTRO_TIME = 1.8;

const KEY = {
  ESC: 1, SPACE: 2, ENTER: 3, LEFT: 6, RIGHT: 7, UP: 8, DOWN: 9,
  W: 87, A: 65, S: 83, D: 68, R: 82, F: 70, M: 77, V: 86, T: 84, L: 76, ONE: 49, TWO: 50,
};
const KEY_NAMES = ['esc', 'enter', 'r', 'space', 'm', 'v', 't', 'l', 'one', 'two', 'w', 'a', 's', 'd', 'f', 'left', 'right', 'up', 'down'];
const KEY_CODES = {
  esc: KEY.ESC, enter: KEY.ENTER, r: KEY.R, space: KEY.SPACE, m: KEY.M, v: KEY.V, t: KEY.T, l: KEY.L, one: KEY.ONE, two: KEY.TWO,
  w: KEY.W, a: KEY.A, s: KEY.S, d: KEY.D, f: KEY.F,
  left: KEY.LEFT, right: KEY.RIGHT, up: KEY.UP, down: KEY.DOWN,
};

const WEATHER_NAMES = ['CLEAR', 'CLOUDY', 'OVERCAST', 'RAIN', 'STORM', 'SNOW', 'FOGGY'];
const WEATHER_ZH = { CLEAR: '晴朗', CLOUDY: '多云', OVERCAST: '阴天', RAIN: '降雨', STORM: '雷暴', SNOW: '降雪', FOGGY: '大雾' };
const WAVE_WEATHER = [
  { preset: 0, time: 9.0, wind: 3.6 },
  { preset: 1, time: 11.2, wind: 5.4 },
  { preset: 2, time: 13.6, wind: 7.2 },
  { preset: 3, time: 15.4, wind: 9.4 },
  { preset: 4, time: 16.9, wind: 11.8 },
];
const TIME_STOPS = [9.0, 13.0, 15.2, 16.8, 7.2];

function fmtClock(hours) {
  let h = ((hours % 24) + 24) % 24;
  const hh = Math.floor(h);
  const mm = Math.floor((h - hh) * 60);
  return (hh < 10 ? '0' : '') + hh + ':' + (mm < 10 ? '0' : '') + mm;
}

function envNumber(name, def) {
  const v = env(name);
  if (v === '' || v === null || v === undefined) return def;
  const n = parseFloat(v);
  return isFinite(n) ? n : def;
}

function scenePath(name) {
  const d = scene_dir();
  if (!d) return name;
  return (d.charAt(d.length - 1) === '/' ? d : d + '/') + name;
}

function accuracy(S) {
  return S.shots > 0 ? Math.round(100 * S.hits / S.shots) : 0;
}

function loadBest() {
  try {
    const raw = storage.get('breach.best');
    const n = parseInt(raw, 10);
    return isFinite(n) && n > 0 ? n : 0;
  } catch (e) { return 0; }
}

export function boot() {
  const seed = (envNumber('MAQUE_GAME_SEED', 20261229) >>> 0) || 1;
  const startWave = M.clamp(Math.floor(envNumber('MAQUE_GAME_START_WAVE', 1)), 1, WAVE_COUNT);
  const startDef = WAVES[startWave - 1];
  const spawn = ARENA.playerSpawn || { x: 0, z: 11.2, yaw: 0 };

  const S = {
    t: 0, frame: 0, phase: 'intro', paused: false, ready: false,
    introT: 0, interT: 0, bossdownT: 0,
    locked: false, unlockedPrompt: false, relockGuard: false, prevDown: false,
    core: { heart: -1, ringA: -1, ringB: -1, light: -1 },
    weatherPreset: 0, weatherTime: 9.0, weatherManual: false, weatherName: 'CLEAR',
    weatherWind: 3.6, wetness: 0, snow: 0, timeStopIdx: 0, autoTime: false, uiInited: false,
    wave: startWave, waveCount: WAVE_COUNT, waveDef: startDef,
    queue: [], spawnTimer: 0, spawnInterval: startDef.interval, spawnCursor: 0,
    enemies: [], projectiles: [], pickups: [],
    boss: null, bossPhase: 1, bossNextPhase: 2,
    hp: GAME.maxHp, maxHp: GAME.maxHp, shield: GAME.maxShield, maxShield: GAME.maxShield, shieldDelay: 0,
    px: spawn.x, pz: spawn.z, camX: spawn.x, camY: EYE, camZ: spawn.z, x: spawn.x, y: EYE, z: spawn.z,
    yaw: spawn.yaw || 0, pitch: 0, fov: GAME.baseFov,
    aim: 0, bobPhase: 0, moveAmt: 0, recoil: 0, shake: 0, hurtFlash: 0, invulnT: 0,
    vx: 0, vz: 0, sprintT: 0, sprinting: false, dashT: 0, dashCd: 0, dashX: 0, dashZ: 0,
    cur: 0, weapons: WEAPONS.map((w) => Object.assign({}, w, { mag: w.startMag, reserve: w.startReserve })),
    cooldown: 0, reloading: false, reloadT: 0, reloadDur: 1, switchT: 0, shotFlash: 0, dryPlayed: false,
    score: 0, best: 0, newBest: false, combo: 1.0, comboT: 0, kills: 0, headshots: 0, shots: 0, hits: 0,
    enemiesLeft: 0, timeText: '00:00.0',
    bot: env('MAQUE_GAME_BOT') === '1', god: env('MAQUE_GAME_GOD') === '1',
    debug: env('MAQUE_GAME_DEBUG') === '1', skipIntro: env('MAQUE_GAME_SKIP_INTRO') === '1',
    seed, seedWave: startWave, rng: M.mulberry32(seed),
    cam: -1, fx: null, hud: null, weaponModels: [], muzzleLocal: { x: 0.3, y: -0.18, z: -0.86 },
    lastPx: null, lastPy: null, prevKeys: {}, prevPad: 0,
    botState: { side: 1, sideT: 1.6, targetId: -1 },
  };

  const B = M.cameraBasis(0, 0);

  const HAS_LOCK = typeof input_set_pointer_lock === 'function' && typeof input_pointer_locked === 'function';
  const HAS_DELTA = typeof input_dx === 'function' && typeof input_dy === 'function';
  const HAS_WEATHER = typeof weather_set_preset === 'function';

  function applyWeather(preset, time, wind, transition) {
    S.weatherPreset = ((preset % WEATHER_NAMES.length) + WEATHER_NAMES.length) % WEATHER_NAMES.length;
    S.weatherName = WEATHER_NAMES[S.weatherPreset];
    if (typeof time === 'number' && isFinite(time)) S.weatherTime = time;
    if (typeof wind === 'number' && isFinite(wind)) S.weatherWind = wind;
    if (!HAS_WEATHER) return;
    weather_set_preset(S.weatherPreset, transition === undefined ? 2.0 : transition);
    if (typeof time === 'number' && isFinite(time)) weather_set_time(S.weatherTime);
    if (typeof wind === 'number' && isFinite(wind)) weather_set_wind(0.88, 0.47, S.weatherWind, S.weatherWind * 0.25);
  }
  function syncWeatherStats(dt) {
    if (!HAS_WEATHER) return;
    if (S.autoTime && !S.paused) weather_set_time(weather_get_time() + dt * 0.6);
    S.weatherTime = weather_get_time();
    S.wetness = weather_get_wetness();
    S.snow = weather_get_snow();
  }
  function drawWeatherImGui() {
    if (typeof imgui_enabled !== 'function' || !imgui_enabled()) return;
    if (!S.uiInited) {
      imgui_set_pos(920.0, 110.0);
      imgui_set_size(330.0, 235.0);
      S.uiInited = true;
    }
    if (imgui_begin('Breach Weather & Time')) {
      const np = Math.round(imgui_combo('Weather (V)', S.weatherPreset, 'Clear,Cloudy,Overcast,Rain,Storm,Snow,Foggy'));
      if (np !== S.weatherPreset) {
        S.weatherManual = true;
        applyWeather(np, undefined, undefined, 1.4);
      }
      const curH = HAS_WEATHER ? weather_get_time() : S.weatherTime;
      const newH = imgui_slider_float('Time of Day (T)', curH, 0.0, 24.0);
      if (Math.abs(newH - curH) > 0.005) {
        S.weatherManual = true;
        S.weatherTime = newH;
        if (HAS_WEATHER) weather_set_time(newH);
      }
      S.autoTime = imgui_checkbox('Auto Daylight Cycle', S.autoTime ? 1.0 : 0.0) !== 0.0;
      const nw = imgui_slider_float('Wind Speed', S.weatherWind, 0.0, 16.0);
      if (Math.abs(nw - S.weatherWind) > 0.02) {
        S.weatherWind = nw;
        if (HAS_WEATHER) weather_set_wind(0.88, 0.47, nw, nw * 0.25);
      }
      if (imgui_button('Trigger Lightning (L)') && typeof weather_trigger_lightning === 'function') {
        weather_trigger_lightning();
      }
    }
    imgui_end();
  }

  function setLock(on) {
    if (!HAS_LOCK) return false;
    const r = input_set_pointer_lock(on ? 1 : 0) > 0.5;
    S.locked = r;
    if (r) S.lastPx = null;
    return r;
  }
  function isLocked() {
    return HAS_LOCK && input_pointer_locked() > 0.5;
  }

  function cacheArenaCore() {
    S.core.heart = entity_find('core_heart');
    S.core.ringA = entity_find('core_ring_a');
    S.core.ringB = entity_find('core_ring_b');
    S.core.light = entity_find('core_light');
  }
  function animateArenaCore(t) {
    const cr = S.core;
    const mult = S.boss ? 1.8 : 1.0;
    if (cr.heart >= 0) {
      node_set_local_position(cr.heart, 0, 4.55 + Math.sin(t * 0.9 * mult) * 0.08, 0);
      node_set_local_rotation(cr.heart, 0, 0.35 + t * 0.38 * mult, 0);
    }
    if (cr.ringA >= 0) node_set_local_rotation(cr.ringA, 0.52, 0.35 + t * 0.45 * mult, 0.30);
    if (cr.ringB >= 0) node_set_local_rotation(cr.ringB, -0.38, -0.55 - t * 0.34 * mult, -0.42);
    if (cr.light >= 0) {
      node_set_number(cr.light, 'render.Light', 'intensity', 5.2 + Math.sin(t * 1.9 * mult) * 0.55 + Math.sin(t * 3.7) * 0.2);
    }
  }

  /* =====================================================================
   * 基础工具
   * ===================================================================== */
  /* 宿主日志（脚本全局 log）。内部统一走 out()，避免与局部函数重名。 */
  let dbgLogged = false;
  function out(msg) { log(msg); }

  function fmtPct() { return accuracy(S) + '%'; }
  function countAlive() {
    let n = 0;
    for (let i = 0; i < S.enemies.length; ++i) if (S.enemies[i].hp > 0) ++n;
    return n;
  }
  function refreshEnemiesLeft() {
    S.enemiesLeft = countAlive() + S.queue.length;
  }

  /* =====================================================================
   * 生命周期 / 初始化
   * ===================================================================== */
  function onStart() {
    S.cam = entity_find('cam');
    if (S.cam < 0) { out('EXC arena cam not found'); return; }
    cacheArenaCore();
    S.best = loadBest();
    S.hud = createHud();
    S.hud.build(S);

    for (let i = 0; i < WEAPONS.length; ++i) {
      const wm = buildWeapon(WEAPONS[i].kind);
      S.weaponModels.push(wm);
      if (wm && wm.root >= 0) {
        node_set_parent(wm.root, S.cam);
        node_set_active(wm.root, i === 0 ? 1 : 0);
      }
    }

    S.fx = createFx();
    S.fx.init(S.cam);

    // 初始相机 & 第一人称武器
    updateCameraVisual(0);
    updateWeaponVisual(0);
    animateArenaCore(0);
    try { initAudio(); } catch (e) { out('EXC audio init: ' + (e && e.message ? e.message : e)); }
    if (!S.bot) setLock(true);

    S.introT = S.skipIntro ? 0.25 : INTRO_TIME;
    S.phase = 'intro';
    S.wave = S.seedWave;
    S.waveDef = WAVES[S.wave - 1];
    const envW = env('MAQUE_GAME_WEATHER');
    const envT = env('MAQUE_GAME_TIME');
    const wCfg = WAVE_WEATHER[Math.min(S.wave - 1, WAVE_WEATHER.length - 1)];
    if (envW !== '' || envT !== '') {
      S.weatherManual = true;
      const wp = envW !== '' ? (parseInt(envW, 10) || 0) : wCfg.preset;
      const wt = envT !== '' ? parseFloat(envT) : wCfg.time;
      applyWeather(wp, isFinite(wt) ? wt : wCfg.time, wCfg.wind, 0.0);
    } else {
      applyWeather(wCfg.preset, wCfg.time, wCfg.wind, 0.0);
    }
    syncWeatherStats(0);
    S.hud.banner('苍穹尖塔 // 09 区', '霓虹破阵', '收容协议 // 守住中庭', C.cyan, S.introT + 0.45);
    S.ready = true;
    refreshEnemiesLeft();
    S.hud.update(S, 0);
    out('breach ready wave=' + S.wave + ' best=' + S.best + ' bot=' + (S.bot ? 1 : 0) + ' seed=' + S.seed + ' god=' + (S.god ? 1 : 0) + ' lock=' + (S.locked ? 1 : 0) + ' weather=' + S.weatherName + ' time=' + fmtClock(S.weatherTime));
  }

  function updateCameraVisual(dt) {
    B.fx = Math.sin(S.yaw) * Math.cos(S.pitch);
    B.fy = Math.sin(S.pitch);
    B.fz = -Math.cos(S.yaw) * Math.cos(S.pitch);
    B.rx = Math.cos(S.yaw); B.ry = 0; B.rz = Math.sin(S.yaw);
    B.ux = -Math.sin(S.yaw) * Math.sin(S.pitch); B.uy = Math.cos(S.pitch); B.uz = Math.cos(S.yaw) * Math.sin(S.pitch);

    const bobY = Math.sin(S.bobPhase * 2.0) * 0.028 * S.moveAmt;
    const bobX = Math.cos(S.bobPhase) * 0.018 * S.moveAmt;
    const sx = (Math.sin(S.t * 53.0) * 0.022 + Math.sin(S.t * 31.0 + 0.7) * 0.014) * S.shake;
    const sy = Math.sin(S.t * 47.0 + 1.3) * 0.018 * S.shake;
    S.camX = S.px + B.rx * bobX;
    S.camY = EYE + bobY;
    S.camZ = S.pz + B.rz * bobX;
    S.x = S.camX; S.y = S.camY; S.z = S.camZ;
    node_set_local_position(S.cam, S.camX, S.camY, S.camZ);
    node_look_at(S.cam,
      S.camX + B.fx * 10.0 + B.rx * sx,
      S.camY + B.fy * 10.0 + sy,
      S.camZ + B.fz * 10.0 + B.rz * sx);
    node_set_number(S.cam, 'render.Camera3D', 'fov_y', S.fov);
  }

  function updateWeaponVisual(dt) {
    const wm = S.weaponModels[S.cur];
    if (!wm) return;
    const w = S.weapons[S.cur];
    const reloadP = S.reloading ? M.clamp(1 - S.reloadT / S.reloadDur, 0, 1) : 0;
    const switchP = S.switchT > 0 ? M.clamp(S.switchT / SWITCH_DUR, 0, 1) : 0;
    const moving = M.clamp(Math.hypot(S.vx, S.vz) / GAME.walkSpeed, 0, 1.4);
    let mz = null;
    try {
      mz = animateWeapon(wm, w.kind, S.t, {
        recoil: Math.min(1.2, S.recoil), reload: reloadP, switching: switchP, moving,
        aimed: S.aim, sprint: S.sprinting ? 1 : 0, firing: S.shotFlash > 0,
      });
    } catch (e) {
      mz = null;
    }
    if (mz && typeof mz.x === 'number') S.muzzleLocal = mz;
    else if (wm.muzzle) S.muzzleLocal = wm.muzzle;
  }

  function cameraLocalToWorld(l) {
    return {
      x: S.camX + B.rx * l.x + B.ux * l.y + B.fx * (-l.z),
      y: S.camY + B.ry * l.x + B.uy * l.y + B.fy * (-l.z),
      z: S.camZ + B.rz * l.x + B.uz * l.y + B.fz * (-l.z),
    };
  }

  /* =====================================================================
   * 输入
   * ===================================================================== */
  function readKeys() {
    const k = {};
    for (let i = 0; i < KEY_NAMES.length; ++i) {
      const name = KEY_NAMES[i];
      k[name] = input_key(KEY_CODES[name]) > 0;
    }
    return k;
  }
  function keyEdges(cur) {
    const e = {};
    for (let i = 0; i < KEY_NAMES.length; ++i) {
      const name = KEY_NAMES[i];
      e[name] = !!cur[name] && !S.prevKeys[name];
    }
    return e;
  }
  function readPad() {
    const none = { connected: false, lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0, buttons: 0, a: false, x: false, y: false, start: false, back: false };
    if (S.bot || input_gamepad_connected() <= 0) return none;
    const buttons = input_gamepad_buttons(0) >>> 0;
    return {
      connected: true, lx: input_axis(0), ly: input_axis(1), rx: input_axis(2), ry: input_axis(3),
      lt: input_axis(4), rt: input_axis(5), buttons,
      a: (buttons & 1) !== 0, x: (buttons & 4) !== 0, y: (buttons & 8) !== 0,
      start: (buttons & 64) !== 0, back: (buttons & 16) !== 0,
    };
  }
  function padEdges(p) {
    const prev = S.prevPad;
    return {
      a: p.a && !(prev & 1), x: p.x && !(prev & 4), y: p.y && !(prev & 8),
      start: p.start && !(prev & 64), back: p.back && !(prev & 16),
    };
  }

  function onPointerMove(target, x, y) {
    if (!S.ready) return;
    if (S.bot || S.paused || S.phase === 'gameover' || S.phase === 'victory') { S.lastPx = null; return; }
    if (HAS_LOCK && isLocked()) { S.lastPx = null; return; } // 锁定模式下在 update 中消费 input_dx/dy
    if (HAS_LOCK) { S.lastPx = null; return; }               // 未锁定时先点击窗口重锁，不误转视角
    if (S.lastPx === null || S.lastPy === null) { S.lastPx = x; S.lastPy = y; return; }
    let dx = x - S.lastPx;
    let dy = y - S.lastPy;
    S.lastPx = x; S.lastPy = y;
    dx = M.clamp(dx, -160, 160);
    dy = M.clamp(dy, -160, 160);
    const sens = S.aim > 0.5 ? 0.72 : 1.0;
    S.yaw += dx * GAME.mouseYaw * sens;
    S.pitch = M.clamp(S.pitch + dy * GAME.mousePitch * sens, -GAME.pitchLimit, GAME.pitchLimit);
  }

  /* =====================================================================
   * 武器 / 装填 / 切换 / 冲刺
   * ===================================================================== */
  function curDef() { return WEAPONS[S.cur]; }

  function startReload() {
    if (S.reloading || S.switchT > 0 || S.paused) return false;
    const w = S.weapons[S.cur];
    if (w.mag >= w.magMax || w.reserve <= 0) return false;
    S.reloading = true;
    S.reloadDur = w.reloadDur;
    S.reloadT = w.reloadDur;
    S.cooldown = Math.max(S.cooldown, 0.12);
    play('reload', 0.7);
    return true;
  }

  function finishReload() {
    S.reloading = false;
    const w = S.weapons[S.cur];
    const need = w.magMax - w.mag;
    const take = Math.min(need, w.reserve);
    w.mag += take;
    w.reserve -= take;
    play('reload_done', 0.7);
  }

  function switchWeapon(slot) {
    if (slot === S.cur || slot < 0 || slot >= S.weapons.length) return false;
    if (S.switchT > 0.08) return false;
    for (let i = 0; i < S.weaponModels.length; ++i) {
      const wm = S.weaponModels[i];
      if (wm && wm.root >= 0) node_set_active(wm.root, i === slot ? 1 : 0);
    }
    S.cur = slot;
    S.switchT = SWITCH_DUR;
    S.reloading = false;
    S.reloadT = 0;
    S.cooldown = Math.max(S.cooldown, 0.16);
    S.shotFlash = 0;
    S.muzzleLocal = (S.weaponModels[slot] && S.weaponModels[slot].muzzle) || { x: 0.3, y: -0.18, z: -0.86 };
    return true;
  }

  function doDash(mx, mz) {
    if (S.dashCd > 0 || S.dashT > 0 || S.paused) return false;
    if (S.phase === 'gameover' || S.phase === 'victory') return false;
    let dx = mx, dz = mz;
    const l = Math.hypot(dx, dz);
    if (l < 0.15) { dx = B.fx; dz = B.fz; }
    else { dx /= l; dz /= l; }
    S.dashX = dx; S.dashZ = dz;
    S.dashT = GAME.dashTime;
    S.dashCd = GAME.dashCooldown;
    S.invulnT = Math.max(S.invulnT, GAME.dashIFrame);
    S.sprintT = 0;
    play('dash', 0.65);
    S.fx.ring(S.px, S.pz, 1.4, [0.25, 0.9, 1.0], 'wave', 0.3);
    S.fx.burst(S.px, 0.15, S.pz, { color: [0.25, 0.85, 1.0], count: 16, onT: 0.04, lifetime: 0.34, speed: 3.4, spread: 0.7, gravity: -2.0, size0: 0.18, size1: 0.02, dir: [-dx, 0.25, -dz] });
    return true;
  }

  /* =====================================================================
   * 场景查询（命中判定）
   * ===================================================================== */
  function enemySphereWorld(e, hs) {
    const c = Math.cos(e.yaw), s = Math.sin(e.yaw);
    return {
      x: e.x + hs.x * c + hs.z * s,
      y: e.y + hs.y,
      z: e.z - hs.x * s + hs.z * c,
    };
  }

  function zoneFor(e, hs) {
    let z = hs.zone || 'body';
    if (e.isBoss && z !== 'body') z = 'core';
    return z;
  }

  function rayVsEnemies(ox, oy, oz, dx, dy, dz, maxT) {
    let bestT = maxT;
    let best = null;
    for (let i = 0; i < S.enemies.length; ++i) {
      const e = S.enemies[i];
      if (e.hp <= 0) continue;
      const spheres = e.hitSpheres;
      for (let k = 0; k < spheres.length; ++k) {
        const hs = spheres[k];
        const c = enemySphereWorld(e, hs);
        const t = M.raySphere(ox, oy, oz, dx, dy, dz, c.x, c.y, c.z, hs.r, bestT);
        if (t !== null && t < bestT - 0.0005) {
          bestT = t;
          best = { enemy: e, hs, zone: zoneFor(e, hs), t };
        }
      }
    }
    return best;
  }

  function castShot(ox, oy, oz, dx, dy, dz, range) {
    const wh = M.rayWorld(ARENA, ox, oy, oz, dx, dy, dz, range);
    const wt = wh ? wh.t : range;
    const eh = rayVsEnemies(ox, oy, oz, dx, dy, dz, wt);
    if (eh) {
      return { kind: 'enemy', t: eh.t, enemy: eh.enemy, hs: eh.hs, zone: eh.zone };
    }
    if (wh) return { kind: 'world', t: wh.t, nx: wh.nx, ny: wh.ny, nz: wh.nz };
    return { kind: 'none', t: range };
  }

  function hasLOS(e, extra) {
    const oy = e.y + (e.kind === 'warden' ? 2.0 : 1.15);
    const tx = S.px, ty = 1.15, tz = S.pz;
    const dx = tx - e.x, dy = ty - oy, dz = tz - e.z;
    const d = Math.hypot(dx, dy, dz);
    if (d < 0.05) return true;
    const h = M.rayWorld(ARENA, e.x, oy, e.z, dx / d, dy / d, dz / d, d);
    return !h || h.t >= d - (extra === undefined ? 0.7 : extra);
  }

  /* =====================================================================
   * 枪械开火
   * ===================================================================== */
  function spreadDir(fwdX, fwdY, fwdZ, spread, rng) {
    const ang = rng() * M.TAU;
    const rad = Math.sqrt(rng()) * spread;
    const cx = Math.cos(ang) * rad;
    const cy = Math.sin(ang) * rad;
    const dx = fwdX + B.rx * cx + B.ux * cy;
    const dy = fwdY + B.ry * cx + B.uy * cy;
    const dz = fwdZ + B.rz * cx + B.uz * cy;
    const l = Math.hypot(dx, dy, dz) || 1;
    return { x: dx / l, y: dy / l, z: dz / l };
  }

  function tryFire() {
    const w = S.weapons[S.cur];
    if (S.cooldown > 0 || S.reloading || S.switchT > 0) return false;
    if (w.mag <= 0) {
      if (w.reserve > 0) startReload();
      else if (!S.dryPlayed) { S.dryPlayed = true; play('empty', 0.7); }
      return false;
    }
    w.mag -= 1;
    S.cooldown = w.interval;
    S.shots += 1;
    S.dryPlayed = false;
    S.recoil = Math.min(1.25, S.recoil + w.recoilKick * 0.55);
    S.shotFlash = 0.075;
    S.shake = Math.max(S.shake, w.kind === 'scatter' ? 0.22 : 0.06);

    const ox = S.camX, oy = S.camY, oz = S.camZ;
    const iyaw = S.pitch;
    const fx = B.fx, fy = B.fy, fz = B.fz;
    const spread = (w.spread + (w.aimSpread - w.spread) * S.aim) * (1.0 + 0.28 * S.moveAmt * (1.0 - 0.6 * S.aim));
    const muzzleW = cameraLocalToWorld(S.muzzleLocal);
    const hits = [];
    const worldImpacts = [];
    const endpoints = [];
    let anyEnemy = false;

    for (let p = 0; p < w.pellets; ++p) {
      const dir = spreadDir(fx, fy, fz, spread, S.rng);
      const hit = castShot(ox, oy, oz, dir.x, dir.y, dir.z, w.range);
      const hx = ox + dir.x * hit.t, hy = oy + dir.y * hit.t, hz = oz + dir.z * hit.t;
      if (hit.kind === 'enemy') {
        anyEnemy = true;
        let acc = null;
        for (let j = 0; j < hits.length; ++j) if (hits[j].enemy === hit.enemy) { acc = hits[j]; break; }
        if (!acc) {
          acc = { enemy: hit.enemy, dmg: 0, zone: hit.zone, x: hx, y: hy, z: hz, head: hit.zone !== 'body' };
          hits.push(acc);
        }
        acc.dmg += w.damage;
        if (hit.zone !== 'body') acc.head = true;
        acc.zone = hit.zone;
        acc.x = hx; acc.y = hy; acc.z = hz;
        if (endpoints.length < 6) endpoints.push({ x: hx, y: hy, z: hz });
      } else if (hit.kind === 'world') {
        if (worldImpacts.length < 3) worldImpacts.push({ x: hx, y: hy, z: hz, nx: hit.nx, ny: hit.ny, nz: hit.nz });
        if (endpoints.length < 6) endpoints.push({ x: hx, y: hy, z: hz });
      } else {
        if (p === 0) endpoints.push({ x: ox + dir.x * Math.min(w.range, 40), y: oy + dir.y * Math.min(w.range, 40), z: oz + dir.z * Math.min(w.range, 40) });
      }
    }

    // 命中反馈
    const traceN = Math.min(endpoints.length, w.kind === 'scatter' ? 4 : 1);
    for (let i = 0; i < traceN; ++i) {
      const ep = endpoints[i];
      S.fx.tracer(muzzleW.x, muzzleW.y, muzzleW.z, ep.x, ep.y, ep.z, w.tracer, w.tracerW);
    }

    // 枪口焰 & 粒子
    S.fx.muzzle(S.muzzleLocal, w.flash, w.kind === 'scatter' ? 0.95 : 0.7);
    S.fx.burst(muzzleW.x, muzzleW.y, muzzleW.z, {
      color: w.flash, count: w.kind === 'scatter' ? 10 : 5, onT: 0.03, rate: w.kind === 'scatter' ? 280 : 160,
      lifetime: 0.10, speed: 3.2, spread: 0.45, gravity: 0.2, size0: 0.09, size1: 0.015, dir: [B.fx, B.fy, B.fz],
    });
    for (let i = 0; i < worldImpacts.length; ++i) {
      const im = worldImpacts[i];
      S.fx.burst(im.x, im.y, im.z, {
        color: w.kind === 'scatter' ? [1.0, 0.72, 0.38] : [1.0, 0.82, 0.55], count: 8, onT: 0.035, rate: 200,
        lifetime: 0.24, speed: 4.5, spread: 0.9, gravity: -7.5, size0: 0.10, size1: 0.018,
        dir: [im.nx * 0.8, im.ny * 0.8 + 0.45, im.nz * 0.8],
      });
    }

    play(w.kind === 'scatter' ? 'scatter' : 'rifle', w.kind === 'scatter' ? 0.82 : 0.62);

    if (anyEnemy) S.hits += 1;

    for (let i = 0; i < hits.length; ++i) {
      const h = hits[i];
      if (h.enemy.hp <= 0) continue;
      const ecol = ENEMIES[h.enemy.kind].color;
      S.fx.burst(h.x, h.y, h.z, {
        color: ecol, count: 16, onT: 0.045, rate: 340, lifetime: 0.36, speed: 5.6, spread: 0.95,
        gravity: -7.5, size0: 0.19, size1: 0.025, dir: [-B.fx * 0.5, 0.6, -B.fz * 0.5],
      });
      applyHit(h.enemy, h.dmg, h.zone, h.x, h.y, h.z, w);
    }

    // 后坐力
    S.pitch = M.clamp(S.pitch + w.recoilPitch * (0.85 + 0.3 * S.rng()), -GAME.pitchLimit, GAME.pitchLimit);
    S.yaw += (S.rng() * 2 - 1) * w.recoilYaw;
    return true;
  }

  function applyHit(e, dmg, zone, hx, hy, hz, w) {
    if (e.hp <= 0) return;
    let mult = 1.0;
    if (zone === 'head') mult = w.headMult;
    else if (zone === 'core') mult = w.coreMult;
    const actual = dmg * mult;
    e.hp -= actual;
    e.hitT = 0.14;
    const killed = e.hp <= 0;
    S.hud.hitmark(killed ? 'kill' : (zone !== 'body' ? 'head' : 'body'));
    S.hud.addDamage(hx, hy + 0.18, hz, actual, killed ? 'kill' : zone);
    if (killed) {
      killEnemy(e, zone, w);
    } else {
      play(zone === 'body' ? 'hit' : 'headshot', zone === 'body' ? 0.48 : 0.58);
    }
  }

  /* =====================================================================
   * 敌人 / 波次
   * ===================================================================== */
  let nextEnemyId = 1;

  function spawnEnemy(kind) {
    const def = ENEMIES[kind];
    const spots = (ARENA.enemySpawns && ARENA.enemySpawns.length) ? ARENA.enemySpawns : [[0, -13], [10, -7], [-10, -7], [13, 6], [-13, 6], [5, 12], [-5, 12]];
    const tries = Math.min(3, spots.length);
    let bestIdx = 0, bestScore = -1e9;
    for (let k = 0; k < tries; ++k) {
      const idx = (S.spawnCursor + k) % spots.length;
      const sp = spots[idx];
      const d = Math.hypot(sp[0] - S.px, sp[1] - S.pz);
      let clearance = 12;
      for (let j = 0; j < S.enemies.length; ++j) {
        const o = S.enemies[j];
        if (o.hp > 0) clearance = Math.min(clearance, Math.hypot(sp[0] - o.x, sp[1] - o.z));
      }
      const sc = d * 0.75 + clearance * 0.9 + S.rng() * 0.4;
      if (sc > bestScore) { bestScore = sc; bestIdx = idx; }
    }
    S.spawnCursor = (bestIdx + 1) % spots.length;
    const sp = spots[bestIdx];
    let x = sp[0], z = sp[1];
    if (kind === 'warden') {
      const ang = Math.atan2(z, x) + 0.4;
      x = Math.cos(ang) * (def.orbitRadius || 8.4);
      z = Math.sin(ang) * (def.orbitRadius || 8.4);
    }
    const r = M.resolveActor(ARENA, x, z, def.radius + 0.15);
    x = r.x; z = r.z;
    const dx = S.px - x, dz = S.pz - z;
    const d = Math.hypot(dx, dz) || 1;
    let yaw = Math.atan2(-dx / d, -dz / d);
    const model = buildEnemy(kind);
    const root = model.root;
    const e = {
      id: nextEnemyId++, kind, def, isBoss: kind === 'warden', model, root,
      hitSpheres: model.hitSpheres || [], height: model.height || def.height, radius: def.radius,
      x, z, y: kind === 'warden' ? 0.3 : 0, yaw, hp: def.hp, maxHp: def.hp, age: 0,
      state: 'move', windupT: 0, windupDur: def.windup || 0.35, attack: 0, hitT: 0,
      deadT: 0, deadDur: 0, cd: 0.75 + S.rng() * 0.9, speedVar: 0.9 + S.rng() * 0.2,
      strafeDir: S.rng() < 0.5 ? -1 : 1, strafeT: 1.2 + S.rng() * 2.0,
      orbitA: Math.atan2(z, x), orbitDir: S.rng() < 0.5 ? -1 : 1,
      pattern: 0, atkSeq: 0, seed: S.rng() * 6.28,
    };
    if (e.isBoss) {
      e.cd = 1.5; e.orbitA = Math.atan2(z, x);
      S.boss = e; S.bossPhase = 1; S.bossNextPhase = 2;
      play('boss_roar', 0.95);
      if (typeof weather_trigger_lightning === 'function') weather_trigger_lightning();
      S.shake = Math.max(S.shake, 0.7);
      S.fx.ring(x, z, 4.2, [1.0, 0.3, 0.28], 'wave', 0.6);
      S.fx.burst(x, 1.8, z, { color: [1.0, 0.35, 0.28], count: 46, onT: 0.09, rate: 520, lifetime: 0.7, speed: 7.5, spread: 1.0, gravity: -3.0, size0: 0.28, size1: 0.03, dir: [0, 0.7, 0] });
      out('boss spawn hp=' + e.maxHp + ' phase=1');
    }
    node_set_local_position(root, e.x, e.y, e.z);
    node_set_local_rotation(root, 0, e.yaw, 0);
    S.enemies.push(e);
    S.fx.ring(x, z, 1.8, kind === 'brute' ? [1.0, 0.45, 0.2] : kind === 'sentinel' ? [0.4, 0.8, 1.0] : [1.0, 0.24, 0.5], 'wave', 0.4);
    S.fx.burst(x, 0.8, z, { color: def.color, count: 22, onT: 0.055, rate: 380, lifetime: 0.45, speed: 4.6, spread: 0.95, gravity: -2.5, size0: 0.22, size1: 0.03, dir: [0, 0.8, 0] });
    if (S.debug) out('spawn kind=' + kind + ' at=' + x.toFixed(1) + ',' + z.toFixed(1) + ' alive=' + countAlive());
    return e;
  }

  function beginWave(n) {
    if (n > WAVE_COUNT) { enterVictory(); return; }
    S.wave = n;
    S.waveDef = WAVES[n - 1];
    S.phase = 'combat';
    S.queue = buildWaveQueue(n);
    S.spawnInterval = S.waveDef.interval;
    S.spawnTimer = S.waveDef.boss ? 1.1 : 0.55;
    S.boss = null;
    S.bossPhase = 1;
    S.bossNextPhase = 2;
    S.spawnCursor = 0;
    refreshEnemiesLeft();
    if (!S.weatherManual) {
      const wc = WAVE_WEATHER[Math.min(n - 1, WAVE_WEATHER.length - 1)];
      applyWeather(wc.preset, wc.time, wc.wind, 3.8);
    }
    S.hud.banner('第 0' + n + ' 波 // 来袭', S.waveDef.name, S.waveDef.sub, S.waveDef.color, 2.5);
    play('wave_start', 0.85);
    if (S.waveDef.boss) { S.fx.ring(0, 0, 3.2, [1.0, 0.3, 0.3], 'wave', 0.8); }
    ensureWavePickups();
    out('wave start wave=' + n + ' name=' + S.waveDef.name + ' total=' + S.queue.length);
  }

  function updateSpawner(dt) {
    if (S.phase !== 'combat' || S.queue.length === 0) return;
    S.spawnTimer -= dt;
    if (S.spawnTimer > 0) return;
    if (countAlive() >= GAME.spawnCap) { S.spawnTimer = 0.25; return; }
    const kind = S.queue.shift();
    spawnEnemy(kind);
    S.spawnTimer = S.spawnInterval * (0.86 + S.rng() * 0.28);
  }

  function waveCleared() {
    if (S.phase !== 'combat') return;
    if (S.wave >= WAVE_COUNT) { enterVictory(); return; }
    clearProjectiles(true);
    S.phase = 'intermission';
    S.interT = INTERMISSION_TIME;
    S.reloading = false;
    S.cooldown = Math.max(S.cooldown, 0.25);
    const bonus = GAME.scoreWaveBonus * S.wave;
    S.score += bonus;
    S.hp = Math.min(S.maxHp, S.hp + GAME.waveClearHeal);
    S.shield = Math.min(S.maxShield, S.shield + 20);
    S.weapons[0].reserve = Math.min(S.weapons[0].reserveMax, S.weapons[0].reserve + GAME.waveClearPulseAmmo);
    S.weapons[1].reserve = Math.min(S.weapons[1].reserveMax, S.weapons[1].reserve + GAME.waveClearScatterAmmo);
    S.hud.banner('第 0' + S.wave + ' 波 已肃清', '区域安全', '重新装填 // 得分 +' + bonus + ' // 生命 +' + GAME.waveClearHeal, C.green, 2.5);
    S.hud.killFeed('区域肃清  +' + bonus, C.green);
    S.hud.toast('生命 +' + GAME.waveClearHeal + '  ·  弹药已补给  ·  得分 +' + bonus, C.green, 1.9);
    play('wave_clear', 0.9);
    out('wave clear wave=' + S.wave + ' score=' + Math.round(S.score) + ' hp=' + Math.round(S.hp) + ' sh=' + Math.round(S.shield));
  }

  function bossPhaseChange(e, np) {
    S.bossPhase = np;
    S.bossNextPhase = np + 1;
    S.shake = Math.max(S.shake, 1.1);
    if (typeof weather_trigger_lightning === 'function') weather_trigger_lightning();
    play('boss_phase', 0.95);
    play('boss_roar', 0.8);
    S.fx.ring(e.x, e.z, 6.4, [1.0, 0.32, 0.3], 'wave', 0.7);
    S.fx.ring(e.x, e.z, 3.8, [1.0, 0.62, 0.3], 'wave', 0.5);
    S.fx.burst(e.x, e.y + 2.0, e.z, { color: [1.0, 0.32, 0.28], count: 84, onT: 0.1, rate: 700, lifetime: 0.8, speed: 9.0, spread: 1.0, gravity: -3.0, size0: 0.32, size1: 0.03, dir: [0, 0.3, 0] });
    S.fx.smoke(e.x, e.y + 1.2, e.z, { color: [0.3, 0.14, 0.14], onT: 0.12, rate: 150, lifetime: 1.3, speed: 2.4, size0: 0.7, size1: 2.0 });
    S.hud.banner(np === 2 ? '监管者 // 阶段 II' : '监管者 // 阶段 III', np === 2 ? '武器解锁' : '核心过载', np === 2 ? '监工释放增援部队' : '核心暴露 // 全单位压上', C.red, 1.7);
    S.hud.toast('监管者进入阶段 ' + np, C.red, 1.8);
    const adds = S.waveDef.phaseAdds && S.waveDef.phaseAdds[np - 2] ? S.waveDef.phaseAdds[np - 2] : [];
    for (let i = 0; i < adds.length; ++i) S.queue.push(adds[i]);
    e.cd = Math.max(e.cd, 0.95);
    if (np === 3) e.orbitDir = -e.orbitDir;
    out('boss phase=' + np + ' hp=' + Math.ceil(e.hp) + ' adds=' + adds.length);
  }

  /* =====================================================================
   * 敌方弹丸
   * ===================================================================== */
  function spawnProjectile(x, y, z, vx, vy, vz, color, radius, damage, life) {
    const orb = S.fx.makeOrb(x, y, z, color, radius);
    S.projectiles.push({ x, y, z, vx, vy, vz, color, r: radius, damage, life, age: 0, orb });
  }

  function fireSentinel(e) {
    const def = e.def;
    const ox = e.x, oy = e.y + 1.35, oz = e.z;
    const d = Math.hypot(S.px - ox, S.pz - oz);
    const lead = d / def.projectileSpeed * 0.5;
    let tx = S.px + S.vx * lead - ox;
    let ty = 1.08 - oy;
    let tz = S.pz + S.vz * lead - oz;
    let l = Math.hypot(tx, ty, tz) || 1;
    tx /= l; ty /= l; tz /= l;
    const ang = (S.rng() - 0.5) * 0.075;
    const ca = Math.cos(ang), sa = Math.sin(ang);
    const rx = tx * ca - tz * sa;
    const rz = tx * sa + tz * ca;
    spawnProjectile(ox + rx * 0.7, oy, oz + rz * 0.7, rx * def.projectileSpeed, ty * def.projectileSpeed, rz * def.projectileSpeed, [0.42, 0.82, 1.0], def.projectileRadius, def.damage, 5.0);
    S.fx.burst(ox + rx * 0.7, oy, oz + rz * 0.7, { color: [0.45, 0.85, 1.0], count: 12, onT: 0.04, rate: 300, lifetime: 0.22, speed: 6.0, spread: 0.8, gravity: 0, size0: 0.18, size1: 0.02, dir: [rx, 0.2, rz] });
    play('enemy_shoot', 0.42);
  }

  function bossFire(e) {
    const phase = S.bossPhase;
    const pat = e.pattern;
    e.pattern = 1 - e.pattern;
    e.attack = 1.0;
    const ux = (S.px - e.x), uz = (S.pz - e.z);
    const dl = Math.hypot(ux, uz) || 1;
    const nx = ux / dl, nz = uz / dl;
    if (pat === 0) {
      const n = 9 + 2 * (phase - 1);
      const off = e.atkSeq * 0.39;
      e.atkSeq += 1;
      const speed = 7.0 + 0.75 * (phase - 1);
      for (let i = 0; i < n; ++i) {
        const a = off + i * M.TAU / n;
        const dx = Math.cos(a), dz = Math.sin(a);
        spawnProjectile(e.x + dx * 1.2, 1.12, e.z + dz * 1.2, dx * speed, 0, dz * speed, [1.0, 0.22, 0.34], 0.29, 8, 5.2);
      }
      e.cd = 1.55 - 0.16 * (phase - 1);
      S.shake = Math.max(S.shake, 0.25);
      play('enemy_shoot', 0.75);
      S.fx.ring(e.x, e.z, 2.6, [1.0, 0.28, 0.32], 'wave', 0.38);
    } else {
      const n = phase >= 2 ? 4 : 3;
      const speed = 12.5 + 0.8 * phase;
      const srcY = e.y + 2.05;
      for (let i = 0; i < n; ++i) {
        const spread = (i - (n - 1) * 0.5) * 0.135;
        const ca = Math.cos(spread), sa = Math.sin(spread);
        const rx = nx * ca - nz * sa;
        const rz = nx * sa + nz * ca;
        const dy = (1.02 - srcY) / dl;
        spawnProjectile(e.x + rx * 1.5, srcY, e.z + rz * 1.5, rx * speed, dy * speed, rz * speed, [1.0, 0.52, 0.22], 0.25, 10, 4.5);
      }
      e.cd = 1.05 - 0.1 * (phase - 1);
      S.shake = Math.max(S.shake, 0.2);
      play('enemy_shoot', 0.7);
      S.fx.burst(e.x + nx * 1.2, srcY, e.z + nz * 1.2, { color: [1.0, 0.46, 0.2], count: 20, onT: 0.045, rate: 360, lifetime: 0.28, speed: 7.5, spread: 0.7, gravity: 0, size0: 0.24, size1: 0.02, dir: [nx, -0.1, nz] });
    }
  }

  function updateProjectiles(dt) {
    for (let i = S.projectiles.length - 1; i >= 0; --i) {
      const p = S.projectiles[i];
      p.age += dt;
      if (p.age >= p.life) { S.fx.destroyOrb(p.orb); S.projectiles.splice(i, 1); continue; }
      let vx = p.vx, vy = p.vy, vz = p.vz;
      const speed = Math.hypot(vx, vy, vz);
      const step = speed * dt;
      const inv = speed > 1e-6 ? 1 / speed : 0;
      const dx = vx * inv, dy = vy * inv, dz = vz * inv;
      const hit = M.rayWorld(ARENA, p.x, p.y, p.z, dx, dy, dz, step + 0.08);
      let hitPlayer = false;
      if (S.phase !== 'gameover' && S.phase !== 'victory' && S.invulnT <= 0) {
        const seg = M.pointSegmentDist2(S.px, 1.0, S.pz, p.x, p.y, p.z, p.x + vx * dt, p.y + vy * dt, p.z + vz * dt);
        const pr = 0.52 + p.r;
        if (seg.d2 <= pr * pr) {
          const along = seg.t * step;
          if (!hit || along <= hit.t + 0.05) hitPlayer = true;
        }
      }
      if (hitPlayer) {
        S.fx.burst(p.x, p.y, p.z, { color: p.color, count: 18, onT: 0.045, rate: 360, lifetime: 0.34, speed: 5.0, spread: 0.95, gravity: -3.0, size0: 0.22, size1: 0.02, dir: [-dx, 0.4, -dz] });
        S.fx.destroyOrb(p.orb);
        S.projectiles.splice(i, 1);
        hurtPlayer(p.damage, p.x, p.z);
        continue;
      }
      const maxStep = hit ? Math.max(0, hit.t - 0.02) : step;
      p.x += vx * dt * (maxStep / Math.max(step, 1e-6));
      p.y += vy * dt * (maxStep / Math.max(step, 1e-6));
      p.z += vz * dt * (maxStep / Math.max(step, 1e-6));
      if (hit) {
        const hx = p.x, hy = p.y, hz = p.z;
        S.fx.burst(hx, hy, hz, { color: p.color, count: 16, onT: 0.045, rate: 340, lifetime: 0.32, speed: 5.0, spread: 0.95, gravity: -6.0, size0: 0.22, size1: 0.02, dir: [hit.nx * 0.8, hit.ny * 0.8 + 0.4, hit.nz * 0.8] });
        S.fx.destroyOrb(p.orb);
        S.projectiles.splice(i, 1);
        continue;
      }
      node_set_local_position(p.orb.root, p.x, p.y, p.z);
    }
  }

  function clearProjectiles(harmless) {
    for (let i = 0; i < S.projectiles.length; ++i) {
      const p = S.projectiles[i];
      if (harmless) S.fx.burst(p.x, p.y, p.z, { color: p.color, count: 8, onT: 0.04, rate: 220, lifetime: 0.26, speed: 3.4, spread: 0.9, gravity: -2.0, size0: 0.18, size1: 0.02, dir: [0, 0.4, 0] });
      S.fx.destroyOrb(p.orb);
    }
    S.projectiles.length = 0;
  }

  /* =====================================================================
   * 玩家受伤 / 死亡 / 胜利
   * ===================================================================== */
  function hurtPlayer(dmg, sx, sz) {
    if (S.god) return;
    if (S.phase === 'gameover' || S.phase === 'victory' || S.phase === 'bossdown' || S.paused) return;
    if (S.invulnT > 0 || S.dashT > 0) return;
    let rem = dmg;
    let hitShield = false;
    let broke = false;
    if (S.shield > 0) {
      const was = S.shield;
      const ab = Math.min(S.shield, rem);
      S.shield -= ab;
      rem -= ab;
      if (ab > 0) hitShield = true;
      if (was > 0 && S.shield <= 1e-6) broke = true;
    }
    if (rem > 0) S.hp = Math.max(0, S.hp - rem);
    S.shieldDelay = GAME.shieldDelay;
    S.hurtFlash = Math.min(1.0, S.hurtFlash + 0.44 + dmg * 0.012);
    S.shake = Math.min(1.6, S.shake + 0.32 + dmg * 0.014);
    S.invulnT = Math.max(S.invulnT, 0.085);
    if (broke) play('shield_break', 0.78);
    if (rem <= 0 && hitShield) { if (!broke) play('hurt', 0.32); }
    else play('hurt', 0.86);
    if (S.hp <= 0) gameOver();
  }

  function commitBest() {
    const old = S.best;
    if (S.score > S.best) {
      S.best = Math.round(S.score);
      try { storage.set('breach.best', String(S.best)); } catch (e) { /* ignore */ }
    }
    if (S.score > old && S.score > 0) S.newBest = true;
    return S.best;
  }

  function gameOver() {
    if (S.phase === 'gameover' || S.phase === 'victory') return;
    S.phase = 'gameover';
    S.paused = false;
    S.reloading = false;
    S.timeText = M.fmtTime(S.t);
    commitBest();
    setLock(false);
    play('gameover', 0.9);
    S.lastPx = null;
    S.hurtFlash = 1.0;
    out('gameover wave=' + S.wave + ' score=' + Math.round(S.score) + ' kills=' + S.kills + ' headshots=' + S.headshots + ' accuracy=' + fmtPct() + ' time=' + S.t.toFixed(1));
  }

  function enterVictory() {
    if (S.phase === 'victory') return;
    S.phase = 'victory';
    S.paused = false;
    S.reloading = false;
    S.timeText = M.fmtTime(S.t);
    commitBest();
    setLock(false);
    play('victory', 0.95);
    S.lastPx = null;
    out('victory score=' + Math.round(S.score) + ' kills=' + S.kills + ' headshots=' + S.headshots + ' accuracy=' + fmtPct() + ' time=' + S.t.toFixed(1) + ' best=' + S.best);
  }

  function restartRun() {
    commitBest();
    setLock(false);
    director_load_scene(scenePath('arena.scn'));
  }

  function toMenu() {
    commitBest();
    setLock(false);
    director_load_scene(scenePath('menu.scn'));
  }

  function pauseGame() {
    if (S.paused) return;
    if (S.phase !== 'intro' && S.phase !== 'combat' && S.phase !== 'intermission' && S.phase !== 'bossdown') return;
    S.paused = true;
    setLock(false);
    S.lastPx = null;
    S.dryPlayed = false;
    if (S.debug) out('breach pause lock=' + (isLocked() ? 1 : 0));
  }

  /* =====================================================================
   * 敌人 AI
   * ===================================================================== */
  function turnToward(cur, target, rate, dt) {
    const d = M.wrapPi(target - cur);
    const step = rate * dt;
    return Math.abs(d) <= step ? target : cur + Math.sign(d) * step;
  }

  function updateEnemies(dt) {
    // 1) AI 决策 + 位移（死亡单位只播放消散动画）
    for (let i = 0; i < S.enemies.length; ++i) {
      const e = S.enemies[i];
      if (e.hp <= 0) continue;
      e.age += dt;
      const toX = S.px - e.x, toZ = S.pz - e.z;
      const dist = Math.hypot(toX, toZ) || 1e-6;
      const ux = toX / dist, uz = toZ / dist;
      const targetYaw = Math.atan2(-ux, -uz);
      let mvx = 0, mvz = 0, moving = false;
      let attack = e.attack;
      let movingSpeed = 0;

      if (e.kind === 'skitter') {
        if (e.state === 'windup') {
          e.yaw = turnToward(e.yaw, targetYaw, 10.0, dt);
          e.windupT -= dt;
          e.attack = 1 - M.clamp(e.windupT / e.windupDur, 0, 1);
          attack = e.attack;
          if (e.windupT <= 0) {
            if (dist <= e.def.attackRange) {
              hurtPlayer(e.def.damage, e.x, e.z);
              S.fx.burst(e.x + ux * 0.8, 0.8, e.z + uz * 0.8, { color: [1.0, 0.3, 0.5], count: 10, onT: 0.035, rate: 280, lifetime: 0.25, speed: 3.0, spread: 0.9, gravity: -3.0, size0: 0.16, size1: 0.02, dir: [ux, 0.3, uz] });
            }
            e.state = 'move';
            e.cd = e.def.cooldown * (0.86 + S.rng() * 0.3);
            e.attack = 0.85;
            attack = e.attack;
          }
        } else {
          e.yaw = turnToward(e.yaw, targetYaw, 8.0, dt);
          e.cd -= dt;
          attack = Math.max(0, e.attack - dt * 4.0);
          e.attack = attack;
          const weave = 0.55 * Math.sin(e.age * 2.6 + e.seed);
          let mx = ux - uz * weave;
          let mz = uz + ux * weave;
          const ml = Math.hypot(mx, mz) || 1;
          mx /= ml; mz /= ml;
          movingSpeed = e.def.speed * e.speedVar * (dist < 2.2 ? 0.5 : 1.0);
          mvx = mx * movingSpeed; mvz = mz * movingSpeed;
          moving = true;
          if (dist < e.def.meleeRange && e.cd <= 0) {
            e.state = 'windup'; e.windupT = e.def.windup; e.windupDur = e.def.windup; e.cd = 0; e.attack = 0;
          }
        }
      } else if (e.kind === 'sentinel') {
        e.yaw = turnToward(e.yaw, targetYaw, 5.5, dt);
        e.cd -= dt;
        e.strafeT -= dt;
        if (e.strafeT <= 0) { e.strafeDir *= -1; e.strafeT = 1.4 + S.rng() * 2.0; }
        const los = hasLOS(e);
        let radial = 0;
        if (!los) radial = 1;
        else if (dist > e.def.keepMax) radial = 0.9;
        else if (dist < e.def.keepMin) radial = -0.85;
        const tx2 = -uz * e.strafeDir, tz2 = ux * e.strafeDir;
        let mx = ux * radial + tx2 * 0.8;
        let mz = uz * radial + tz2 * 0.8;
        const ml = Math.hypot(mx, mz);
        if (ml > 1e-4) { mx /= ml; mz /= ml; } else { mx = 0; mz = 0; }
        movingSpeed = e.def.speed * (e.state === 'windup' ? 0.2 : 1.0);
        mvx = mx * movingSpeed; mvz = mz * movingSpeed; moving = ml > 0.05;
        if (e.state === 'windup') {
          e.windupT -= dt;
          e.attack = 1 - M.clamp(e.windupT / e.windupDur, 0, 1);
          attack = e.attack;
          if (e.windupT <= 0) {
            fireSentinel(e);
            e.state = 'move';
            e.cd = e.def.cooldown * (0.85 + S.rng() * 0.35);
            e.attack = 0;
            attack = 0;
          }
        } else {
          e.attack = Math.max(0, e.attack - dt * 4.0);
          attack = e.attack;
          if (e.cd <= 0 && dist < 26 && los && S.phase === 'combat') {
            e.state = 'windup'; e.windupT = e.def.windup; e.windupDur = e.def.windup; e.attack = 0;
          }
        }
      } else if (e.kind === 'brute') {
        e.yaw = turnToward(e.yaw, targetYaw, 4.2, dt);
        e.cd -= dt;
        if (e.state === 'windup') {
          e.windupT -= dt;
          e.attack = 1 - M.clamp(e.windupT / e.windupDur, 0, 1);
          attack = e.attack;
          if (e.windupT <= 0) {
            // 落锤：预警圈范围伤害，掩体可挡
            const R = e.def.slamRadius;
            S.fx.ring(e.x, e.z, R, [1.0, 0.42, 0.2], 'wave', 0.5);
            S.fx.smoke(e.x, 0.3, e.z, { color: [0.34, 0.22, 0.18], onT: 0.08, rate: 130, lifetime: 1.0, speed: 2.8, size0: 0.5, size1: 1.6 });
            S.fx.burst(e.x, 0.25, e.z, { color: [1.0, 0.5, 0.22], count: 36, onT: 0.06, rate: 500, lifetime: 0.55, speed: 6.4, spread: 1.0, gravity: -8.0, size0: 0.24, size1: 0.025, dir: [0, 0.5, 0] });
            S.shake = Math.max(S.shake, 0.62);
            play('slam', 0.9);
            if (dist <= R) {
              const h = M.rayWorld(ARENA, e.x, 1.1, e.z, ux, 0, uz, dist);
              if (!h || h.t >= dist - 0.7) hurtPlayer(e.def.damage, e.x, e.z);
            }
            e.state = 'move'; e.cd = e.def.cooldown * (0.9 + S.rng() * 0.2); e.attack = 0; attack = 0;
          }
        } else {
          attack = Math.max(0, e.attack - dt * 2.8);
          e.attack = attack;
          const spd = e.def.speed * (e.hp < e.def.hp * 0.5 ? 1.24 : 1.0);
          mvx = ux * spd; mvz = uz * spd; moving = true; movingSpeed = spd;
          if (dist < e.def.meleeRange && e.cd <= 0) {
            e.state = 'windup'; e.windupT = e.def.windup; e.windupDur = e.def.windup; e.attack = 0;
            S.fx.ring(e.x, e.z, e.def.slamRadius, [1.0, 0.42, 0.2], 'tele', e.def.windup);
            S.fx.burst(e.x, 1.2, e.z, { color: [1.0, 0.5, 0.22], count: 14, onT: 0.05, rate: 260, lifetime: 0.4, speed: 3.0, spread: 0.8, gravity: -1.0, size0: 0.2, size1: 0.03, dir: [0, 0.5, 0] });
          }
        }
      } else if (e.kind === 'warden') {
        updateWarden(e, dt, ux, uz, dist);
        attack = e.attack;
        moving = true;
        continue; // warden 自己设置位置/旋转
      }

      e.attack = M.clamp(attack, 0, 1);
      if (mvx !== 0 || mvz !== 0) {
        const rr = M.resolveActor(ARENA, e.x + mvx * dt, e.z + mvz * dt, e.radius);
        e.x = rr.x; e.z = rr.z;
      }
      e.hitT = Math.max(0, e.hitT - dt);
      e._moving = moving;
    }

    // 2) 敌人之间 / 敌人与玩家分离
    for (let i = 0; i < S.enemies.length; ++i) {
      const a = S.enemies[i];
      if (a.hp <= 0) continue;
      for (let j = i + 1; j < S.enemies.length; ++j) {
        const b = S.enemies[j];
        if (b.hp <= 0) continue;
        let dx = b.x - a.x, dz = b.z - a.z;
        let d = Math.hypot(dx, dz);
        const minD = a.radius + b.radius + 0.12;
        if (d < minD) {
          if (d < 1e-4) { dx = 1; dz = 0; d = 1; }
          const push = (minD - d) * 0.5;
          const nx = dx / d, nz = dz / d;
          const ar = M.resolveActor(ARENA, a.x - nx * push, a.z - nz * push, a.radius);
          const br = M.resolveActor(ARENA, b.x + nx * push, b.z + nz * push, b.radius);
          a.x = ar.x; a.z = ar.z; b.x = br.x; b.z = br.z;
        }
      }
    }
    for (let i = 0; i < S.enemies.length; ++i) {
      const e = S.enemies[i];
      if (e.hp <= 0) continue;
      let dx = e.x - S.px, dz = e.z - S.pz;
      let d = Math.hypot(dx, dz);
      const minD = e.radius + 0.48;
      if (d < minD) {
        if (d < 1e-4) { dx = 1; dz = 0; d = 1; }
        const push = minD - d;
        const rr = M.resolveActor(ARENA, e.x + dx / d * push, e.z + dz / d * push, e.radius);
        e.x = rr.x; e.z = rr.z;
      }
    }

    // 3) 写回节点 + 动画；移除已消散的
    for (let i = S.enemies.length - 1; i >= 0; --i) {
      const e = S.enemies[i];
      if (e.hp <= 0) {
        e.deadT -= dt;
        const k = 1 - M.clamp(e.deadT / Math.max(e.deadDur, 0.01), 0, 1);
        if (e.isBoss) {
          e.y = 0.3 - k * 0.5;
          node_set_local_position(e.root, e.x, e.y, e.z);
          try { animateEnemy(e.model, e.kind, e.age, { moving: false, attack: 0, hit: 0, charge: 1, dead: k }); } catch (err) { /* ignore */ }
        } else {
          e.y = -k * 0.55;
          node_set_local_position(e.root, e.x, e.y, e.z);
          try { animateEnemy(e.model, e.kind, e.age, { moving: false, attack: 0, hit: 0, charge: 0, dead: k }); } catch (err) { /* ignore */ }
        }
        if (e.deadT <= 0) {
          entity_destroy(e.root);
          S.enemies.splice(i, 1);
        }
        continue;
      }
      if (e.kind !== 'warden') {
        node_set_local_position(e.root, e.x, e.y, e.z);
        node_set_local_rotation(e.root, 0, e.yaw, 0);
      }
      const charge = e.isBoss ? M.clamp((S.bossPhase - 1) / 2, 0, 1) : 0;
      try {
        animateEnemy(e.model, e.kind, e.age, {
          moving: !!e._moving, attack: e.attack, hit: M.clamp(e.hitT / 0.14, 0, 1), charge, dead: 0,
        });
      } catch (err) { /* ignore */ }
    }
  }

  function updateWarden(e, dt, ux, uz, dist) {
    const phase = S.bossPhase;
    // 阶段推进（由伤害触发；作为保险也在这里检查）
    const frac = e.hp / e.maxHp;
    const want = frac > 0.66 ? 1 : frac > 0.33 ? 2 : 3;
    if (want > S.bossPhase) bossPhaseChange(e, want);

    const targetYaw = Math.atan2(-ux, -uz);
    e.yaw = turnToward(e.yaw, targetYaw, 3.2, dt);

    // 绕场慢速环绕；靠近玩家时略后退
    e.orbitA += e.orbitDir * ((e.def.orbitSpeed || 0.3) + 0.1 * (S.bossPhase - 1)) * dt;
    const R = e.def.orbitRadius || 8.4;
    const tx = Math.cos(e.orbitA) * R;
    const tz = Math.sin(e.orbitA) * R;
    let mx = tx - e.x, mz = tz - e.z;
    const ml = Math.hypot(mx, mz);
    if (ml > 0.15) { mx /= ml; mz /= ml; } else { mx = 0; mz = 0; }
    if (dist < 5.2) { mx -= ux * 0.9; mz -= uz * 0.9; }
    const spd = (e.def.speed || 1.35) * (1 + 0.18 * (S.bossPhase - 1));
    if (mx !== 0 || mz !== 0) {
      const rr = M.resolveActor(ARENA, e.x + mx * spd * dt, e.z + mz * spd * dt, e.radius);
      e.x = rr.x; e.z = rr.z;
    }
    e.y = 0.3 + Math.sin(e.age * 1.35) * 0.15;
    e.hitT = Math.max(0, e.hitT - dt);
    node_set_local_position(e.root, e.x, e.y, e.z);
    node_set_local_rotation(e.root, 0, e.yaw, 0);

    e.cd -= dt;
    if (e.state === 'windup') {
      e.windupT -= dt;
      e.attack = 1 - M.clamp(e.windupT / e.windupDur, 0, 1);
      if (e.windupT <= 0) {
        bossFire(e);
        e.state = 'move';
        e.attack = 0.8;
      }
    } else {
      e.attack = Math.max(0, e.attack - dt * 2.4);
      if (e.cd <= 0 && S.phase === 'combat') {
        e.state = 'windup'; e.windupT = 0.33; e.windupDur = 0.33; e.attack = 0;
        if (S.bossPhase >= 3) { S.fx.ring(e.x, e.z, 2.4, [1.0, 0.25, 0.3], 'tele', 0.33); }
      }
    }
  }

  /* =====================================================================
   * 拾取物
   * ===================================================================== */
  function safePickupSpot(x, z) {
    let r = M.resolveActor(ARENA, x, z, 0.7);
    if (M.inCollider(ARENA, r.x, r.z, 0.5)) {
      const spots = ARENA.pickupSpots || [];
      let best = null, bd = 1e18;
      for (let i = 0; i < spots.length; ++i) {
        const s = spots[i];
        if (M.inCollider(ARENA, s[0], s[1], 0.5)) continue;
        const d = Math.hypot(s[0] - r.x, s[1] - r.z);
        if (d < bd) { bd = d; best = s; }
      }
      if (best) { r = M.resolveActor(ARENA, best[0], best[1], 0.7); }
    }
    return r;
  }

  function spawnPickupAt(x, z, type) {
    if (S.pickups.length >= 10) return null;
    const p = safePickupSpot(x, z);
    let ok = true;
    for (let i = 0; i < S.pickups.length; ++i) {
      if (Math.hypot(S.pickups[i].x - p.x, S.pickups[i].z - p.z) < 0.9) { ok = false; break; }
    }
    if (!ok) return null;
    const root = S.fx.makePickup(type, p.x, p.z);
    const pk = { root, x: p.x, z: p.z, type, age: 0, life: GAME.pickupLife, phase: S.rng() * 6.28 };
    S.pickups.push(pk);
    S.fx.burst(p.x, 0.9, p.z, { color: type === 'health' ? [0.3, 1.0, 0.55] : [1.0, 0.78, 0.28], count: 14, onT: 0.04, rate: 300, lifetime: 0.42, speed: 2.8, spread: 0.8, gravity: -1.5, size0: 0.18, size1: 0.025, dir: [0, 0.6, 0] });
    return pk;
  }

  function ensureWavePickups() {
    const spots = ARENA.pickupSpots || [];
    if (!spots.length) return;
    let hasHealth = false, hasAmmo = false;
    for (let i = 0; i < S.pickups.length; ++i) {
      if (S.pickups[i].type === 'health') hasHealth = true;
      else hasAmmo = true;
    }
    const a = spots[(S.wave * 2 - 2) % spots.length];
    const b = spots[(S.wave * 2 - 1) % spots.length];
    if (!hasHealth) spawnPickupAt(a[0], a[1], 'health');
    if (!hasAmmo) spawnPickupAt(b[0], b[1], 'ammo');
  }

  function dropPickup(x, z, type) { return spawnPickupAt(x, z, type); }

  function pickupUseful(pk) {
    if (pk.type === 'health') return S.hp < S.maxHp - 0.5;
    return S.weapons[0].reserve < S.weapons[0].reserveMax || S.weapons[1].reserve < S.weapons[1].reserveMax;
  }

  function updatePickups(dt) {
    for (let i = S.pickups.length - 1; i >= 0; --i) {
      const pk = S.pickups[i];
      pk.age += dt;
      if (pk.age >= pk.life) {
        entity_destroy(pk.root);
        S.pickups.splice(i, 1);
        continue;
      }
      const bob = Math.sin(S.t * 2.2 + pk.phase) * 0.07;
      node_set_local_position(pk.root, pk.x, 0.98 + bob, pk.z);
      node_set_local_rotation(pk.root, 0, S.t * 1.9 + pk.phase, 0);
      const d = Math.hypot(pk.x - S.px, pk.z - S.pz);
      if (d < GAME.pickupRadius && pickupUseful(pk)) {
        if (pk.type === 'health') {
          S.hp = Math.min(S.maxHp, S.hp + GAME.healthPickup);
          S.hud.toast('生命 +' + GAME.healthPickup, C.green, 1.5);
          play('pickup', 0.8);
          S.fx.burst(pk.x, 1.0, pk.z, { color: [0.3, 1.0, 0.55], count: 24, onT: 0.05, rate: 360, lifetime: 0.45, speed: 3.4, spread: 0.9, gravity: -3.0, size0: 0.2, size1: 0.025, dir: [0, 0.8, 0] });
        } else {
          S.weapons[0].reserve = Math.min(S.weapons[0].reserveMax, S.weapons[0].reserve + GAME.ammoPulse);
          S.weapons[1].reserve = Math.min(S.weapons[1].reserveMax, S.weapons[1].reserve + GAME.ammoScatter);
          S.hud.toast('弹药补给  脉冲 +' + GAME.ammoPulse + ' / 散射 +' + GAME.ammoScatter, C.amber, 1.5);
          play('pickup', 0.8);
          S.fx.burst(pk.x, 1.0, pk.z, { color: [1.0, 0.78, 0.28], count: 24, onT: 0.05, rate: 360, lifetime: 0.45, speed: 3.4, spread: 0.9, gravity: -3.0, size0: 0.2, size1: 0.025, dir: [0, 0.8, 0] });
        }
        entity_destroy(pk.root);
        S.pickups.splice(i, 1);
      }
    }
  }

  /* =====================================================================
   * 击杀 / 掉落 / 首领死亡
   * ===================================================================== */
  function killEnemy(e, zone, w) {
    if (e.hp > 0) e.hp = 0;
    if (e.deadDur > 0) return;
    const def = e.def;
    const critical = zone === 'head' || zone === 'core';
    const pts = Math.round(def.score * S.combo * (critical ? 1.5 : 1.0));
    S.score += pts;
    S.kills += 1;
    if (zone === 'head') S.headshots += 1;
    S.combo = Math.min(GAME.comboMax, S.combo + GAME.comboStep);
    S.comboT = GAME.comboTimer;
    S.hud.killFeed((critical ? '暴击  ' : '') + def.feed + '  +' + pts, e.isBoss ? [1.0, 0.82, 0.55] : [0.9, 0.95, 1.0]);
    S.hud.hitmark('kill');
    e.deadDur = e.isBoss ? 1.8 : 0.42;
    e.deadT = e.deadDur;
    e.state = 'dead';
    e.attack = 0;
    e.cd = 0;

    const cx = e.x, cy = e.y + (e.height || def.height) * 0.55, cz = e.z;
    S.fx.burst(cx, cy, cz, {
      color: def.color, count: e.isBoss ? 110 : (e.kind === 'brute' ? 54 : 34),
      onT: e.isBoss ? 0.15 : 0.07, rate: e.isBoss ? 800 : 520, lifetime: e.isBoss ? 0.9 : 0.5,
      speed: e.isBoss ? 9.5 : (e.kind === 'brute' ? 7.2 : 6.2), spread: 1.0, gravity: -6.0,
      size0: e.isBoss ? 0.34 : 0.24, size1: 0.03, dir: [0, 0.6, 0],
    });
    if (e.kind === 'brute' || e.isBoss) {
      S.fx.smoke(cx, cy, cz, { color: e.isBoss ? [0.32, 0.13, 0.13] : [0.32, 0.25, 0.2], onT: e.isBoss ? 0.2 : 0.1, rate: e.isBoss ? 220 : 110, lifetime: e.isBoss ? 1.8 : 1.2, speed: e.isBoss ? 3.2 : 2.2, size0: e.isBoss ? 0.8 : 0.5, size1: e.isBoss ? 2.6 : 1.6 });
    }
    play('kill', e.isBoss ? 1.0 : (e.kind === 'brute' ? 0.85 : 0.68));
    S.shake = Math.min(1.8, S.shake + (e.isBoss ? 1.5 : e.kind === 'brute' ? 0.5 : 0.07));
    if (S.debug) out('kill kind=' + e.kind + ' zone=' + zone + ' pts=' + pts + ' combo=' + S.combo.toFixed(2) + ' score=' + Math.round(S.score));

    if (e.isBoss) {
      // 首领倒下：清场、清弹、进入结算倒计时
      S.boss = null;
      S.queue.length = 0;
      clearProjectiles(true);
      const adds = S.enemies.slice();
      for (let i = 0; i < adds.length; ++i) {
        const o = adds[i];
        if (o === e || o.hp <= 0) continue;
        o.hp = 0; o.deadDur = 0.45; o.deadT = 0.45; o.state = 'dead'; o.attack = 0;
        S.fx.burst(o.x, o.y + 1.0, o.z, { color: o.def.color, count: 26, onT: 0.05, rate: 380, lifetime: 0.4, speed: 5.5, spread: 1.0, gravity: -6.0, size0: 0.22, size1: 0.03, dir: [0, 0.5, 0] });
      }
      S.phase = 'bossdown';
      S.bossdownT = BOSS_DOWN_TIME;
      S.fx.ring(cx, cz, 9.0, [1.0, 0.42, 0.3], 'wave', 0.9);
      S.fx.ring(cx, cz, 5.5, [1.0, 0.75, 0.4], 'wave', 0.65);
      S.hud.banner('监管者已摧毁', '中庭已封锁', '监管者信号中断 // 坚守阵地', C.green, 2.2);
      play('boss_roar', 1.0);
      out('boss defeated score=' + Math.round(S.score) + ' time=' + S.t.toFixed(1));
      return;
    }

    // 掉落
    if (e.kind === 'brute') {
      const a = safePickupSpot(cx + 0.8, cz);
      const b = safePickupSpot(cx - 0.8, cz);
      dropPickup(a.x, a.z, 'health');
      dropPickup(b.x, b.z, 'ammo');
    } else if (def.pickupChance > 0 && S.rng() < def.pickupChance) {
      let type;
      if (S.hp < S.maxHp * 0.6 && S.rng() < 0.62) type = 'health';
      else type = S.rng() < 0.48 ? 'ammo' : 'health';
      dropPickup(cx, cz, type);
    }
  }

  /* =====================================================================
   * Bot（确定性自动玩家；QA/无人值守通关用）
   * ===================================================================== */
  function botTargetPoint(e) {
    let best = null;
    for (let i = 0; i < e.hitSpheres.length; ++i) {
      const hs = e.hitSpheres[i];
      const z = zoneFor(e, hs);
      if (z !== 'body') { best = hs; break; }
    }
    if (!best) best = e.hitSpheres.length ? e.hitSpheres[0] : { x: 0, y: (e.height || 1.5) * 0.6, z: 0, r: 0.5 };
    return enemySphereWorld(e, best);
  }

  function botThink(dt) {
    const BS = S.botState;
    let mx = 0, mz = 0, fire = false, wantSwitch = -1, dash = null;
    BS.sideT -= dt;
    if (BS.sideT <= 0) { BS.side = -BS.side; BS.sideT = 1.7 + S.rng() * 1.3; }

    // 选取目标：最近的敌人（略偏好普通单位清场；首领也可打）
    let target = null, tdist = 1e9;
    for (let i = 0; i < S.enemies.length; ++i) {
      const e = S.enemies[i];
      if (e.hp <= 0) continue;
      const d = Math.hypot(e.x - S.px, e.z - S.pz);
      const score = d + (e.isBoss ? 2.5 : 0);
      if (score < tdist) { tdist = score; target = e; }
    }
    BS.targetId = target ? target.id : -1;

    // 目标点 / 瞄准
    let aimDx = 0, aimDy = 0, aimDz = 0, aimDist = 0;
    let fireWanted = false;
    if (target) {
      const sp = botTargetPoint(target);
      aimDx = sp.x - S.camX; aimDy = sp.y - S.camY; aimDz = sp.z - S.camZ;
      aimDist = Math.hypot(aimDx, aimDy, aimDz) || 1;
      const jx = Math.sin(S.t * 1.7 + 0.3) * 0.012 + Math.sin(S.t * 4.3) * 0.006;
      const jy = Math.cos(S.t * 1.3) * 0.009;
      const desYaw = Math.atan2(aimDx, -aimDz) + jx;
      const desPitch = M.clamp(Math.asin(M.clamp(aimDy / aimDist, -1, 1)) + jy, -GAME.pitchLimit, GAME.pitchLimit);
      S.yaw = turnToward(S.yaw, desYaw, 8.0, dt);
      S.pitch = turnToward(S.pitch, desPitch, 6.0, dt);
      const err = Math.abs(M.wrapPi(desYaw - S.yaw)) + Math.abs(desPitch - S.pitch) * 0.6;
      const h = M.rayWorld(ARENA, S.camX, S.camY, S.camZ, aimDx / aimDist, aimDy / aimDist, aimDz / aimDist, aimDist);
      const los = !h || h.t >= aimDist - 0.7;
      fireWanted = err < 0.16 && los;
    }

    // 武器选择
    const pulse = S.weapons[0], scatter = S.weapons[1];
    let want = S.cur;
    const scatterAmmo = scatter.mag + scatter.reserve;
    const pulseAmmo = pulse.mag + pulse.reserve;
    if (target && tdist < 5.6 && scatterAmmo > 0) want = 1;
    else if (pulseAmmo > 0) want = 0;
    else if (scatterAmmo > 0) want = 1;
    if (want !== S.cur && S.switchT <= 0) wantSwitch = want;

    const activeKind = want;
    fire = fireWanted && (activeKind === 0 || tdist < 9.0);

    // 移动：目标附近环绕；拾取物优先；躲弹/重击用冲刺
    let px = 0, pz = 0, hasMove = false;
    // 拾取物优先
    let pkTarget = null, pkd = 1e9;
    for (let i = 0; i < S.pickups.length; ++i) {
      const pk = S.pickups[i];
      if (!pickupUseful(pk)) continue;
      const needHealth = pk.type === 'health' && S.hp < S.maxHp * 0.72;
      const needAmmo = pk.type === 'ammo' && (pulse.reserve < pulse.reserveMax * 0.45 || scatter.reserve < 8);
      if (!needHealth && !needAmmo) continue;
      const d = Math.hypot(pk.x - S.px, pk.z - S.pz);
      if (d < pkd) { pkd = d; pkTarget = pk; }
    }
    if (target) {
      const tx = target.x - S.px, tz = target.z - S.pz;
      const dd = Math.hypot(tx, tz) || 1;
      const ux = tx / dd, uz = tz / dd;
      let radial = 0;
      if (tdist < 6.2 || target.kind === 'brute' && tdist < 5.2) radial = -1.0;
      else if (tdist > 12.5) radial = 0.7;
      const side = BS.side;
      mx = ux * radial + (-uz * side) * 0.95;
      mz = uz * radial + (ux * side) * 0.95;
      hasMove = true;
      // 躲弹：3.4m 内来弹 → 向侧向冲刺
      for (let i = 0; i < S.projectiles.length; ++i) {
        const p = S.projectiles[i];
        const ddx = S.px - p.x, ddz = S.pz - p.z;
        const pd = Math.hypot(ddx, ddz);
        if (pd < 3.6 && S.dashCd <= 0 && S.dashT <= 0) {
          const closing = ddx * p.vx + ddz * p.vz > -1.0;
          if (closing) { dash = [(-uz * side), (ux * side)]; break; }
        }
      }
      if (!dash && target.kind === 'brute' && target.state === 'windup' && tdist < 4.6 && S.dashCd <= 0 && S.dashT <= 0) {
        dash = [-ux, -uz];
      }
    } else {
      // 无目标：向中心附近游走
      const ang = Math.atan2(S.pz, S.px) + 0.6;
      const gx = Math.cos(ang) * 8.5, gz = Math.sin(ang) * 8.5;
      mx = gx - S.px; mz = gz - S.pz;
      const l = Math.hypot(mx, mz);
      if (l > 0.6) { mx /= l; mz /= l; hasMove = true; }
    }
    if (pkTarget && (pkd < 11.0 || !target)) {
      const tx = pkTarget.x - S.px, tz = pkTarget.z - S.pz;
      const dd = Math.hypot(tx, tz);
      if (dd > 0.8) { mx = tx / dd; mz = tz / dd; hasMove = true; }
    }
    const ml = Math.hypot(mx, mz);
    if (ml > 1e-4 && hasMove) { mx /= Math.max(ml, 1); mz /= Math.max(ml, 1); } else { mx = 0; mz = 0; }
    return { mx, mz, fire, wantSwitch, dash };
  }

  /* =====================================================================
   * 主循环
   * ===================================================================== */
  function movePlayer(dx, dz) {
    let nx = S.px + dx, nz = S.pz + dz;
    let r = M.resolveActor(ARENA, nx, nz, GAME.playerRadius);
    nx = r.x; nz = r.z;
    // 与存活敌人保持体积分离
    for (let i = 0; i < S.enemies.length; ++i) {
      const e = S.enemies[i];
      if (e.hp <= 0) continue;
      const ddx = nx - e.x, ddz = nz - e.z;
      const d = Math.hypot(ddx, ddz);
      const minD = e.radius + GAME.playerRadius + 0.12;
      if (d < minD) {
        if (d < 1e-4) { nx = e.x + minD; nz = e.z; }
        else { nx = e.x + ddx / d * minD; nz = e.z + ddz / d * minD; }
      }
    }
    r = M.resolveActor(ARENA, nx, nz, GAME.playerRadius);
    S.px = r.x; S.pz = r.z;
  }

  function updateTimers(dt) {
    S.cooldown = Math.max(0, S.cooldown - dt);
    S.switchT = Math.max(0, S.switchT - dt);
    S.shotFlash = Math.max(0, S.shotFlash - dt);
    S.recoil *= Math.exp(-9.0 * dt);
    if (S.recoil < 0.002) S.recoil = 0;
    S.shake = Math.max(0, S.shake - dt * 2.7);
    S.hurtFlash = Math.max(0, S.hurtFlash - dt * 1.9);
    S.invulnT = Math.max(0, S.invulnT - dt);
    S.dashCd = Math.max(0, S.dashCd - dt);
    if (S.dashT > 0) S.dashT = Math.max(0, S.dashT - dt);
    if (S.reloading) {
      S.reloadT -= dt;
      if (S.reloadT <= 0) finishReload();
    }
    if (S.comboT > 0) {
      S.comboT -= dt;
      if (S.comboT <= 0) { S.comboT = 0; S.combo = 1.0; }
    }
    if (S.shieldDelay > 0) S.shieldDelay = Math.max(0, S.shieldDelay - dt);
    if (S.shieldDelay <= 0 && S.shield < S.maxShield) S.shield = Math.min(S.maxShield, S.shield + GAME.shieldRegen * dt);
  }

  function updateActive(dt, K, E, P, PE) {
    S.t += dt;
    updateTimers(dt);

    const canFire = S.phase === 'combat';
    let mx = 0, mz = 0;
    let firing = false;
    let aimHeld = false;
    let botBS = null;

    if (S.bot) {
      botBS = botThink(dt);
      mx = botBS.mx; mz = botBS.mz; firing = botBS.fire;
      if (botBS.dash) doDash(botBS.dash[0], botBS.dash[1]);
      if (botBS.wantSwitch >= 0 && S.switchT <= 0) switchWeapon(botBS.wantSwitch);
      S.aim = M.damp(S.aim, 0, 10, dt);
      S.sprinting = false;
    } else {
      S.locked = isLocked();
      const downNow = input_down() > 0;
      const downEdge = downNow && !S.prevDown;
      S.prevDown = downNow;
      if (!downNow) S.relockGuard = false;
      if (HAS_LOCK && !S.locked) {
        if (downEdge) {
          setLock(true);
          S.relockGuard = true;
        }
      }
      S.unlockedPrompt = HAS_LOCK && !S.locked;
      if (HAS_DELTA && S.locked) {
        const dx = M.clamp(input_dx(), -240, 240);
        const dy = M.clamp(input_dy(), -240, 240);
        if (dx !== 0 || dy !== 0) {
          const sens = S.aim > 0.5 ? 0.65 : 1.0;
          S.yaw += dx * GAME.mouseYaw * sens;
          S.pitch = M.clamp(S.pitch + dy * GAME.mousePitch * sens, -GAME.pitchLimit, GAME.pitchLimit);
        }
      }

      let fwd = (K.w ? 1 : 0) - (K.s ? 1 : 0);
      let str = (K.d ? 1 : 0) - (K.a ? 1 : 0);
      if (P.connected) { fwd += -P.ly; str += P.lx; }
      fwd = M.clamp(fwd, -1, 1); str = M.clamp(str, -1, 1);
      // 键盘方向键也可辅助转向/抬头
      if (K.left) S.yaw -= 2.25 * dt;
      if (K.right) S.yaw += 2.25 * dt;
      if (K.up) S.pitch += 1.5 * dt;
      if (K.down) S.pitch -= 1.5 * dt;
      if (P.connected) {
        const sens = S.aim > 0.5 ? 0.72 : 1.0;
        S.yaw += P.rx * 2.7 * sens * dt;
        S.pitch = M.clamp(S.pitch - P.ry * 1.95 * sens * dt, -GAME.pitchLimit, GAME.pitchLimit);
      }
      S.pitch = M.clamp(S.pitch, -GAME.pitchLimit, GAME.pitchLimit);
      mx = Math.sin(S.yaw) * fwd + Math.cos(S.yaw) * str;
      mz = -Math.cos(S.yaw) * fwd + Math.sin(S.yaw) * str;
      const ml = Math.hypot(mx, mz);
      if (ml > 1) { mx /= ml; mz /= ml; }

      aimHeld = !!K.f || (P.connected && P.lt > 0.25);
      S.aim = M.damp(S.aim, aimHeld ? 1 : 0, 11, dt);
      if (fwd > 0.25 && !aimHeld) S.sprintT += dt; else S.sprintT = 0;
      S.sprinting = S.sprintT > GAME.autoSprintAfter && !aimHeld;

      const mouseCanFire = downNow && !S.relockGuard && (!HAS_LOCK || S.locked);
      firing = mouseCanFire || (P.connected && P.rt > 0.3);
      if (E.r || (PE && PE.x)) {
        if (S.reloading) { /* 重新装填无意义，忽略 */ }
        else startReload();
      }
      if (E.one) switchWeapon(0);
      if (E.two) switchWeapon(1);
      if (PE && PE.y) switchWeapon(1 - S.cur);
      if (E.space || (PE && PE.a)) doDash(mx, mz);
      if (E.v) {
        S.weatherManual = true;
        applyWeather(S.weatherPreset + 1, undefined, undefined, 1.8);
        S.hud.toast('天气切换 // ' + (WEATHER_ZH[S.weatherName] || S.weatherName), C.cyan, 1.6);
        if (S.debug) out('breach weather=' + S.weatherName);
      }
      if (E.t) {
        S.weatherManual = true;
        S.timeStopIdx = (S.timeStopIdx + 1) % TIME_STOPS.length;
        const nt = TIME_STOPS[S.timeStopIdx];
        S.weatherTime = nt;
        if (HAS_WEATHER) weather_set_time(nt);
        S.hud.toast('时刻切换 // ' + fmtClock(nt), C.amber, 1.5);
        if (S.debug) out('breach time=' + fmtClock(nt));
      }
      if (E.l && typeof weather_trigger_lightning === 'function') {
        weather_trigger_lightning();
        S.hud.toast('闪电脉冲', C.amber, 1.1);
      }
    }

    // 移动
    if (S.dashT > 0) {
      const step = GAME.dashSpeed * dt;
      movePlayer(S.dashX * step, S.dashZ * step);
      S.vx = S.dashX * GAME.dashSpeed * 0.8;
      S.vz = S.dashZ * GAME.dashSpeed * 0.8;
    } else {
      let speed = S.sprinting ? GAME.sprintSpeed : GAME.walkSpeed;
      if (S.aim > 0.5) speed = GAME.aimSpeed;
      if (S.bot) speed = Math.min(speed, GAME.walkSpeed * 0.94);
      if (S.phase === 'bossdown' || S.phase === 'victory' || S.phase === 'gameover') speed = Math.min(speed, GAME.walkSpeed);
      const desVx = mx * speed, desVz = mz * speed;
      S.vx = M.damp(S.vx, desVx, 13, dt);
      S.vz = M.damp(S.vz, desVz, 13, dt);
      movePlayer(S.vx * dt, S.vz * dt);
    }

    const speedNow = Math.hypot(S.vx, S.vz);
    S.bobPhase += dt * (2.2 + speedNow * 1.25);
    S.moveAmt = M.damp(S.moveAmt, M.clamp(speedNow / GAME.walkSpeed, 0, 1.35), 8.0, dt);
    const fovTarget = S.aim > 0.5 ? GAME.aimFov : GAME.baseFov + (S.sprinting ? 1.5 : 0) + (S.dashT > 0 ? 4.0 : 0);
    S.fov = M.damp(S.fov, fovTarget, 9.0, dt);

    updateCameraVisual(dt);
    updateWeaponVisual(dt);
    animateArenaCore(S.t);
    syncWeatherStats(dt);
    drawWeatherImGui();

    // 开火 / 自动装填
    if (firing && canFire) {
      if (S.cooldown <= 0) tryFire();
      S.dryPlayed = S.weapons[S.cur].mag > 0 ? false : S.dryPlayed;
    } else if (!firing) {
      S.dryPlayed = false;
    }
    const cw = S.weapons[S.cur];
    if ((S.phase === 'combat' || S.phase === 'intermission') && cw.mag <= 0 && cw.reserve > 0 && !S.reloading && S.switchT <= 0) {
      startReload();
    }

    // 阶段逻辑
    if (S.phase === 'intro') {
      S.introT -= dt;
      if (S.introT <= 0) beginWave(S.wave);
    } else if (S.phase === 'combat') {
      updateSpawner(dt);
      updateEnemies(dt);
      if (S.phase === 'combat' && S.queue.length === 0 && countAlive() === 0) waveCleared();
    } else if (S.phase === 'intermission') {
      updateEnemies(dt);
      S.interT -= dt;
      if (S.interT <= 0) beginWave(S.wave + 1);
    } else if (S.phase === 'bossdown') {
      updateEnemies(dt);
      S.bossdownT -= dt;
      if (S.bossdownT <= 0) enterVictory();
    }

    if (S.phase !== 'gameover' && S.phase !== 'victory') {
      updateProjectiles(dt);
      updatePickups(dt);
    }
    S.fx.update(dt);
    refreshEnemiesLeft();
    S.hud.update(S, dt);

    // 状态日志（QA 回放/一致性）
    if (S.frame % 180 === 0) {
      out('breach status frame=' + S.frame + ' t=' + S.t.toFixed(2) + ' phase=' + S.phase + ' wave=' + S.wave +
        ' hp=' + Math.ceil(S.hp) + ' sh=' + Math.ceil(S.shield) + ' enemies=' + S.enemiesLeft +
        ' score=' + Math.round(S.score) + ' yaw=' + S.yaw.toFixed(3) + ' lock=' + (isLocked() ? 1 : 0) + ' hash=' + stateHash());
    }
  }

  function stateHash() {
    const parts = [S.phase, S.wave, Math.round(S.hp * 100), Math.round(S.shield * 100), Math.round(S.px * 1000), Math.round(S.pz * 1000),
      Math.round(S.yaw * 1000), Math.round(S.pitch * 1000), Math.round(S.score), S.kills, S.headshots, S.shots, S.hits, S.cur,
      Math.round(S.weapons[0].mag), Math.round(S.weapons[0].reserve), Math.round(S.weapons[1].mag), Math.round(S.weapons[1].reserve)];
    for (let i = 0; i < S.enemies.length; ++i) {
      const e = S.enemies[i];
      parts.push(e.kind, Math.round(e.hp * 10), Math.round(e.x * 100), Math.round(e.z * 100), Math.round(e.age * 100));
    }
    for (let i = 0; i < S.projectiles.length; ++i) {
      const p = S.projectiles[i];
      parts.push('p', Math.round(p.x * 100), Math.round(p.y * 100), Math.round(p.z * 100));
    }
    for (let i = 0; i < S.pickups.length; ++i) parts.push('k', S.pickups[i].type, Math.round(S.pickups[i].x * 100), Math.round(S.pickups[i].z * 100));
    return M.fnv1a(parts.join(','));
  }

  function update(dt) {
    if (!S.ready) { return; }
    if (!(dt > 0)) dt = 0;
    if (dt > 0.05) dt = 0.05;
    S.frame += 1;

    const K = readKeys();
    const E = keyEdges(K);
    const P = readPad();
    const PE = padEdges(P);
    const finishInput = () => { S.prevKeys = K; S.prevPad = P.buttons; };

    // ---- 模态：暂停 / 阵亡 / 胜利 ----
    if (S.paused) {
      S.lastPx = null;
      drawWeatherImGui();
      if (E.esc || E.enter || (PE && (PE.a || PE.start))) {
        S.paused = false; S.lastPx = null; S.prevPad = P.buttons; finishInput();
        if (!S.bot) {
          setLock(true);
          S.relockGuard = input_down() > 0;
          S.prevDown = S.relockGuard;
        }
        if (S.debug) out('breach resume lock=' + (isLocked() ? 1 : 0));
        S.hud.update(S, 0);
        return;
      }
      if (E.r) { finishInput(); restartRun(); return; }
      if (E.m) { finishInput(); toMenu(); return; }
      if (PE && PE.back) { finishInput(); toMenu(); return; }
      finishInput();
      S.hud.update(S, 0);
      return;
    }
    if (S.phase === 'gameover' || S.phase === 'victory') {
      S.lastPx = null;
      if (E.enter || E.r || (PE && (PE.a || PE.start))) { finishInput(); restartRun(); return; }
      if (E.m || E.esc || (PE && PE.back)) { finishInput(); toMenu(); return; }
      finishInput();
      S.fx.update(dt * 0.35);
      S.hud.update(S, dt);
      return;
    }
    // 激活态：ESC/START 暂停
    if (E.esc || (PE && PE.start)) {
      pauseGame(); finishInput();
      S.hud.update(S, 0);
      return;
    }

    updateActive(dt, K, E, P, PE);
    finishInput();

    if (S.phase === 'gameover' || S.phase === 'victory') {
      S.lastPx = null;
      S.fx.update(dt);
      S.hud.update(S, dt);
    }
  }

  function safeStart() {
    try { onStart(); } catch (e) {
      dbgLogged = true;
      out('EXC on_start ' + (e && e.message ? e.message : e) + ' | ' + (e && e.stack ? e.stack : ''));
    }
  }

  function safeUpdate(dt) {
    try { update(dt); } catch (e) {
      if (!dbgLogged) {
        dbgLogged = true;
        out('EXC ' + (e && e.message ? e.message : e) + ' | ' + (e && e.stack ? e.stack : ''));
      }
    }
  }

  return { on_start: safeStart, update: safeUpdate, on_pointer_move: onPointerMove };
}

export default function () { return boot(); }
