/* 回声盲道 · 引擎音频桥（实时合成 → audio_play_pcm → 3D 双耳 HRTF-lite 混音）。
 *
 * 每次敲击：即时合成拐杖声（2D 中心）+ 调用 computeEchoes() 算出一阶/二阶/地标回声 →
 * 每个回声用样本级延迟 audio_play_pcm(..., delay) 排程，并以 audio_set_spatial(..., panning=2) 定位。
 * 环境声：程序合成循环底噪 + 3D 事件（驶过车辆带移动声像、狗/猫/喇叭/滴水）；按关卡 RNG 调度。
 * 所有控制台输出由调用方负责；本模块只返回数据。
 */
import { WORLD, CANE, MATERIALS, AMBIENCE } from '../gen/config.js';
import { computeEchoes, gridToWorld, materialProps } from './maze-model.js';
import {
  synthTap, synthEchoKernel, synthLoop, synthEvent, pcmBytes, ECHO_KINDS,
  eventRate, eventDuration, clamp,
} from './audio-synth.js';

const MODEL_CFG = { cane: CANE, materials: MATERIALS };
const BUS_SFX = 0, BUS_AMBIENCE = 2, BUS_UI = 3;

function mulberry32(a) {
  return function () {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
function packSynth(clip) {
  return { rate: clip.rate, bytes: pcmBytes(clip.data), frames: clip.data.length, duration: clip.data.length / clip.rate };
}
function decodeHandle(bytes) {
  if (!bytes || bytes.length < 8) return 0;
  let v = 0, m = 1;
  for (let i = 0; i < 8; ++i) { v += bytes[i] * m; m *= 256; }
  return v;
}

export function createEchoAudio(level) {
  const enabled = audio_enabled() > 0;
  const amb = AMBIENCE[level.ambient] || { interval: [4, 8], loops: [], events: [] };
  const rng = mulberry32((level.seed ^ 0x51ed270b) + 17);
  const kernels = {};
  const loopClips = {};
  const eventClips = {};
  const loops = [];
  const moving = [];
  const recent = [];
  let clock = 0;
  let nextEventAt = 2.0 + rng() * 2.0;
  let active = true;

  function playClip(clip, volume, loop, delay, bus) {
    if (!enabled || !active || !clip) return 0;
    try {
      const bytes = audio_play_pcm(clip.bytes, clip.rate, 1, clamp(volume, 0, 4), loop ? 1 : 0, Math.max(0, delay || 0), bus | 0);
      return decodeHandle(bytes);
    } catch (e) {
      return 0;
    }
  }
  function track(voice) {
    if (!voice) return;
    recent.push(voice);
    if (recent.length > 120) recent.splice(0, recent.length - 120);
  }
  function spatial(voice, x, y, z, minD, maxD, mode) {
    if (voice) audio_set_spatial(voice, x, y, z, mode === undefined ? 2 : mode, 0, minD, maxD);
  }

  /* 预合成：回声核 + 环境循环/事件 + 提示音（均无外部音频资产）。 */
  for (const kind of ECHO_KINDS) kernels[kind] = packSynth(synthEchoKernel(kind));
  for (const lp of amb.loops) if (!loopClips[lp.clip]) loopClips[lp.clip] = packSynth(synthLoop(lp.clip));
  for (const ev of amb.events) if (!eventClips[ev.clip]) eventClips[ev.clip] = packSynth(synthEvent(ev.clip));
  for (const name of ['pickup', 'locked', 'finish']) eventClips[name] = packSynth(synthEvent(name));

  const hw = level.cols * level.cell * 0.5;
  const hd = level.rows * level.cell * 0.5;
  const eye = WORLD.eye_height;

  function anchorPos(anchor) {
    if (anchor === 'inside_corner') return { x: hw - level.cell * 0.9, y: 2.25, z: -hd + level.cell * 0.9 };
    if (anchor === 'outside_far') return { x: hw + 4.6, y: 1.25, z: -hd - 3.8 };
    if (anchor === 'center') return { x: 0, y: 2.2, z: 0 };
    return { x: hw * 0.45, y: 2.2, z: hd * 0.4 };
  }
  function startLoops() {
    if (!enabled || !active) return;
    for (const lp of amb.loops) {
      const clip = loopClips[lp.clip];
      if (!clip) continue;
      const v = playClip(clip, lp.volume, true, 0, BUS_AMBIENCE);
      if (!v) continue;
      if (lp.spatial) {
        const p = anchorPos(lp.anchor);
        spatial(v, p.x, p.y, p.z, lp.min_distance ?? 1.2, lp.max_distance ?? 20.0, 2);
      } else {
        audio_set_spatial(v, 0, 0, 0, 0, 0, 1.0, 50.0);
      }
      loops.push(v);
      track(v);
    }
  }
  startLoops();

  function stopVoices(list) {
    if (!enabled || !list) return;
    for (const v of list) if (v) audio_stop(v);
  }
  function stopAmbient() {
    stopVoices(loops);
    stopVoices(moving.map((m) => m.voice));
    loops.length = 0;
    moving.length = 0;
  }
  function shutdown() {
    if (!active) return;
    stopAmbient();
    stopVoices(recent);
    recent.length = 0;
    active = false;
  }

  /* ---------------- 环境事件（3D） ---------------- */
  function chooseEvent() {
    const evs = amb.events || [];
    let total = 0;
    for (const e of evs) total += e.weight || 1;
    let r = rng() * total;
    for (const e of evs) { r -= e.weight || 1; if (r <= 0) return e; }
    return evs[evs.length - 1] || null;
  }
  function randomWallCell() {
    const cands = [];
    for (let y = 1; y < level.rows - 1; ++y) for (let x = 1; x < level.cols - 1; ++x) if (level.grid[y][x] === '#') cands.push([x, y]);
    if (!cands.length) return null;
    const pick = cands[Math.floor(rng() * cands.length) % cands.length];
    const w = gridToWorld(level, pick[0] + 0.5, pick[1] + 0.5);
    return { x: w.x, y: 1.5, z: w.z };
  }
  function spawnEvent(ev, atTime) {
    if (!ev) return;
    const clip = eventClips[ev.clip] || (eventClips[ev.clip] = packSynth(synthEvent(ev.clip)));
    if (!clip) return;
    const minD = ev.min_distance ?? 2.0;
    const maxD = ev.max_distance ?? 40.0;
    if (ev.placement === 'car') {
      const side = rng() < 0.5 ? -1 : 1;
      const dir = rng() < 0.5 ? 1 : -1;
      const z = side * (hd + 4.4 + rng() * 1.8);
      const reach = hw + 9.0 + rng() * 2.5;
      const y = 0.95;
      const start = { x: -reach * dir, y, z };
      const end = { x: reach * dir, y, z };
      const v = playClip(clip, ev.volume, false, 0, BUS_AMBIENCE);
      if (!v) return;
      spatial(v, start.x, start.y, start.z, minD, maxD, 2);
      moving.push({ voice: v, start, end, duration: clip.duration, elapsed: 0, minD, maxD });
      track(v);
      return;
    }
    let p;
    if (ev.placement === 'corner') {
      const sx = rng() < 0.5 ? -1 : 1, sz = rng() < 0.5 ? -1 : 1;
      p = { x: sx * (hw + 3.2 + rng() * 2.4), y: 1.0 + rng() * 0.8, z: sz * (hd + 2.8 + rng() * 2.2) };
    } else if (ev.placement === 'side') {
      const side = Math.floor(rng() * 4) % 4;
      const along = (rng() * 2 - 1) * 0.8;
      if (side === 0) p = { x: hw + 2.4 + rng(), y: 1.3, z: along * hd };
      else if (side === 1) p = { x: -hw - 2.4 - rng(), y: 1.3, z: along * hd };
      else if (side === 2) p = { x: along * hw, y: 1.3, z: hd + 2.4 + rng() };
      else p = { x: along * hw, y: 1.3, z: -hd - 2.4 - rng() };
    } else if (ev.placement === 'inside') {
      p = randomWallCell() || { x: 0, y: 1.5, z: 0 };
    } else {
      p = { x: hw + 3, y: 1.2, z: hd + 3 };
    }
    const v = playClip(clip, ev.volume, false, 0, BUS_AMBIENCE);
    if (!v) return;
    spatial(v, p.x, p.y, p.z, minD, maxD, 2);
    track(v);
    void atTime;
  }
  function update(dt, pose) {
    if (!active) return;
    clock += dt;
    for (let i = moving.length - 1; i >= 0; --i) {
      const m = moving[i];
      m.elapsed += dt;
      const u = clamp(m.elapsed / m.duration, 0, 1);
      if (u >= 1) { moving.splice(i, 1); continue; }
      audio_set_spatial(m.voice, m.start.x + (m.end.x - m.start.x) * u, m.start.y, m.start.z + (m.end.z - m.start.z) * u, 2, 0, m.minD, m.maxD);
    }
    if (clock >= nextEventAt) {
      const ev = chooseEvent();
      if (ev) spawnEvent(ev, clock);
      const lo = amb.interval ? amb.interval[0] : 4.0, hi = amb.interval ? amb.interval[1] : 8.0;
      nextEventAt = clock + lo + rng() * (hi - lo);
    }
    if (pose) setListener(pose.x, pose.y, pose.z, pose.fx, pose.fz);
  }
  function setListener(wx, wy, wz, fx, fz) {
    if (!enabled) return;
    audio_set_listener_3d(wx, wy, wz, fx, 0, fz, 0, 1, 0);
  }

  /* ---------------- 拐杖敲击 ---------------- */
  function playTap(px, py, power, state) {
    const res = computeEchoes(level, px, py, power, MODEL_CFG, state || {});
    if (!enabled || !active) return res;
    const tapClip = packSynth(synthTap(power));
    const directVol = CANE.direct_gain * (0.46 + 0.54 * power);
    const vt = playClip(tapClip, directVol, false, 0, BUS_SFX);
    track(vt);
    const maxD = res.range + CANE.spatial_max_pad;
    for (const e of res.events) {
      const k = kernels[e.material] || kernels.concrete;
      if (!k) continue;
      const w = gridToWorld(level, e.hx, e.hy);
      const v = playClip(k, e.voiceGain, false, e.delay, BUS_SFX);
      if (!v) continue;
      spatial(v, w.x, eye, w.z, CANE.spatial_min, maxD, 2);
      const pitch = materialProps(MODEL_CFG, e.material).pitch;
      if (pitch && Math.abs(pitch - 1) > 1e-3) audio_set_pitch(v, pitch);
      track(v);
    }
    return res;
  }
  function playPickup() {
    const c = eventClips.pickup;
    const v = c ? playClip(c, 0.55, false, 0, BUS_UI) : 0;
    if (v) { audio_set_spatial(v, 0, 0, 0, 0, 0, 1, 50); track(v); }
  }
  function playLocked() {
    const c = eventClips.locked;
    if (!c) return;
    const w = gridToWorld(level, level.exit[0] + 0.5, level.exit[1] + 0.5);
    const v = playClip(c, 0.9, false, 0, BUS_SFX);
    if (!v) return;
    spatial(v, w.x, eye, w.z, 0.8, 12.0, 2);
    track(v);
  }
  function playFinish() {
    stopAmbient();
    const c = eventClips.finish;
    const v = c ? playClip(c, 0.58, false, 0, BUS_UI) : 0;
    if (v) { audio_set_spatial(v, 0, 0, 0, 0, 0, 1, 50); track(v); }
  }

  return {
    enabled, loopCount: loops.length,
    update, setListener, playTap, playPickup, playLocked, playFinish,
    stopAmbient, shutdown,
  };
}
