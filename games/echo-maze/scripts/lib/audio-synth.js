/* 回声盲道 · 运行时音频合成（纯 JS、确定性、无音频资产）。
 *
 * 所有函数返回 { rate, data: Float32Array }（mono）。
 * 48 kHz：拐杖敲击、各材质回声、钥匙/门/结算提示音；24 kHz：环境事件；16 kHz：环境循环底噪。
 * 噪声全部由固定种子的 PRNG 生成，不使用 Math.random / 墙钟。
 */
export const TAP_RATE = 48000;
export const ECHO_RATE = 48000;
export const LOOP_RATE = 16000;
export const EVENT_RATE = 24000;
export const UI_RATE = 48000;
const TAU = Math.PI * 2;

export function clamp(v, a, b) { return v < a ? a : v > b ? b : v; }
function makeRng(seed) {
  let a = seed >>> 0;
  return function () {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
function normalize(data, peakTarget) {
  let peak = 0;
  for (let i = 0; i < data.length; ++i) { const a = Math.abs(data[i]); if (a > peak) peak = a; }
  if (peak > 1e-7) {
    const g = peakTarget / peak;
    for (let i = 0; i < data.length; ++i) data[i] *= g;
  }
  return data;
}
function edgeFade(data, rate, fadeIn, fadeOut) {
  const n = data.length;
  const fi = Math.min(n, Math.floor(rate * fadeIn));
  const fo = Math.min(n, Math.floor(rate * fadeOut));
  for (let i = 0; i < fi; ++i) data[i] *= i / fi;
  for (let i = 0; i < fo; ++i) data[n - 1 - i] *= i / fo;
  return data;
}
/** 生成 frames+fade 帧再交叉淡入开头 → 无缝循环。 */
function seamless(frames, fade, rate, fn) {
  const raw = new Float32Array(frames + fade);
  for (let i = 0; i < raw.length; ++i) raw[i] = fn(i / rate, i);
  const out = new Float32Array(frames);
  for (let i = 0; i < frames; ++i) {
    if (i < fade) {
      const a = i / fade;
      out[i] = raw[i] * a + raw[frames + i] * (1 - a);
    } else {
      out[i] = raw[i];
    }
  }
  return out;
}
function smoothstep01(t) { t = clamp(t, 0, 1); return t * t * (3 - 2 * t); }

/* ================= 拐杖敲击（实时合成，力度控制亮度/厚度） ================= */
export function synthTap(power) {
  const rate = TAP_RATE;
  const dur = 0.125;
  const n = Math.floor(rate * dur);
  const p = clamp(power, 0, 1);
  const rng = makeRng(9001 + Math.round(p * 997));
  const data = new Float32Array(n);
  let prev = 0;
  for (let i = 0; i < n; ++i) {
    const t = i / rate;
    const white = rng() * 2 - 1;
    const hp = white - prev; prev = white;
    const click = hp * Math.exp(-t / 0.0030) * (0.28 + 0.42 * p);
    const tick = white * Math.exp(-t / 0.0011) * (0.3 + 0.45 * p);
    const fThud = 96 - 34 * Math.min(1, t / 0.085);
    const thud = Math.sin(TAU * fThud * t + 0.55 * Math.exp(-t * 42)) * Math.exp(-t * 42) * (0.5 + 0.32 * p);
    const fWood = 455 + 130 * p;
    const wood = (Math.sin(TAU * fWood * t) + 0.45 * Math.sin(TAU * fWood * 1.68 * t)) * Math.exp(-t * 76) * (0.22 + 0.22 * p);
    const bright = Math.sin(TAU * (1850 + 600 * p) * t) * Math.exp(-t * 128) * 0.3 * p;
    const scuff = white * Math.exp(-t * 24) * 0.07 * (1 - p * 0.5);
    data[i] = Math.tanh((click * 0.55 + tick * 0.35 + thud + wood + bright + scuff) * 1.12);
  }
  normalize(data, 0.82);
  edgeFade(data, rate, 0.0005, 0.012);
  return { rate, data };
}

/* ================= 各材质回声核（方向无关的短脉冲响应） ================= */
function kernelConcrete(rate) {
  const dur = 0.058, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3101);
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    d[i] = w * Math.exp(-t * 78) * 0.78 + Math.sin(TAU * 186 * t) * Math.exp(-t * 48)
      + 0.55 * Math.sin(TAU * 430 * t) * Math.exp(-t * 66) + 0.24 * Math.sin(TAU * 880 * t) * Math.exp(-t * 96);
  }
  edgeFade(normalize(d, 0.8), rate, 0.0004, 0.01);
  return d;
}
function kernelWood(rate) {
  const dur = 0.095, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3102);
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    d[i] = Math.sin(TAU * 312 * t) * Math.exp(-t * 33) + 0.56 * Math.sin(TAU * 506 * t) * Math.exp(-t * 44)
      + 0.3 * Math.sin(TAU * 758 * t) * Math.exp(-t * 60) + w * Math.exp(-t * 155) * 0.5;
  }
  edgeFade(normalize(d, 0.78), rate, 0.0004, 0.015);
  return d;
}
function kernelMetal(rate) {
  const dur = 0.18, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3103);
  const parts = [[1680, 22, 1.0], [2390, 28, 0.7], [3320, 34, 0.46], [4540, 43, 0.26]];
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    let s = 0;
    for (let k = 0; k < parts.length; ++k) {
      const p = parts[k];
      s += p[2] * Math.sin(TAU * p[0] * t + 0.35 * Math.sin(TAU * 7.5 * t + k)) * Math.exp(-t * p[1]);
    }
    d[i] = s + w * Math.exp(-t * 160) * 0.45;
  }
  edgeFade(normalize(d, 0.68), rate, 0.0003, 0.025);
  return d;
}
function kernelGlass(rate) {
  const dur = 0.12, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3104);
  const parts = [[2750, 40, 1.0], [4120, 52, 0.64], [5590, 65, 0.38]];
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    let s = 0;
    for (let k = 0; k < parts.length; ++k) s += parts[k][2] * Math.sin(TAU * parts[k][0] * t) * Math.exp(-t * parts[k][1]);
    d[i] = s + w * Math.exp(-t * 170) * 0.7;
  }
  edgeFade(normalize(d, 0.72), rate, 0.0003, 0.018);
  return d;
}
function kernelFabric(rate) {
  const dur = 0.07, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3105);
  let lp = 0;
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    lp += 0.055 * (w - lp);
    d[i] = lp * Math.exp(-t * 26) * 1.15 + Math.sin(TAU * 118 * t) * Math.exp(-t * 36) * 0.52;
  }
  edgeFade(normalize(d, 0.52), rate, 0.0006, 0.018);
  return d;
}
function kernelDoor(rate) {
  const dur = 0.26, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3106);
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    const thud = Math.sin(TAU * 148 * t) * Math.exp(-t * 22) + 0.56 * Math.sin(TAU * 226 * t) * Math.exp(-t * 31);
    const latch = 0.22 * (Math.sin(TAU * 1320 * t) * Math.exp(-t * 18) + 0.6 * Math.sin(TAU * 1980 * t) * Math.exp(-t * 22));
    d[i] = thud + latch + w * Math.exp(-t * 140) * 0.38;
  }
  edgeFade(normalize(d, 0.86), rate, 0.0004, 0.035);
  return d;
}
function kernelKey(rate) {
  const dur = 0.3, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(3107);
  const parts = [[3150, 15, 1.0], [4300, 17, 0.8], [5400, 20, 0.55], [6900, 23, 0.3]];
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    let s = w * Math.exp(-t * 180) * 0.25;
    for (let burst = 0; burst < 2; ++burst) {
      const t0 = burst === 0 ? 0.0 : 0.078;
      const dt = t - t0;
      if (dt < 0) continue;
      const amp = burst === 0 ? 1.0 : 0.78;
      const trem = 0.82 + 0.18 * Math.sin(TAU * 23 * dt);
      for (let k = 0; k < parts.length; ++k) {
        const p = parts[k];
        s += amp * p[2] * Math.sin(TAU * (p[0] + burst * 90) * dt) * Math.exp(-dt * p[1]) * trem;
      }
    }
    d[i] = s;
  }
  edgeFade(normalize(d, 0.7), rate, 0.0004, 0.04);
  return d;
}

export const ECHO_KINDS = ['concrete', 'wood', 'metal', 'glass', 'fabric', 'door', 'key'];
export function synthEchoKernel(kind) {
  const rate = ECHO_RATE;
  switch (kind) {
    case 'wood': return { rate, data: kernelWood(rate) };
    case 'metal': return { rate, data: kernelMetal(rate) };
    case 'glass': return { rate, data: kernelGlass(rate) };
    case 'fabric': return { rate, data: kernelFabric(rate) };
    case 'door': return { rate, data: kernelDoor(rate) };
    case 'key': return { rate, data: kernelKey(rate) };
    case 'concrete':
    default: return { rate, data: kernelConcrete(rate) };
  }
}

/* ================= 环境循环（16 kHz，无缝） ================= */
function loopTraffic() {
  const rate = LOOP_RATE, seconds = 2.4, frames = Math.round(rate * seconds), fade = Math.round(rate * 0.3);
  const rng = makeRng(5101);
  let lp1 = 0, lp2 = 0;
  const d = seamless(frames, fade, rate, (t) => {
    const w = rng() * 2 - 1;
    lp1 += 0.018 * (w - lp1);
    lp2 += 0.05 * ((rng() * 2 - 1) - lp2);
    const swell = 0.62 + 0.24 * Math.sin(TAU * 0.417 * t + 0.4) + 0.14 * Math.sin(TAU * 0.833 * t + 1.3);
    const mid = 0.3 * Math.sin(TAU * 62 * t + 0.3 * Math.sin(TAU * 0.5 * t)) * (0.6 + 0.4 * Math.sin(TAU * 0.25 * t));
    return (lp1 * 2.4 + lp2 * 1.1 + mid) * swell;
  });
  return normalize(d, 0.62);
}
function loopRain() {
  const rate = LOOP_RATE, seconds = 2.6, frames = Math.round(rate * seconds), fade = Math.round(rate * 0.32);
  const rng = makeRng(5102);
  let lp = 0, hp = 0;
  const d = seamless(frames, fade, rate, (t) => {
    const w = rng() * 2 - 1;
    lp += 0.12 * (w - lp);
    const high = w - lp; hp += 0.3 * (high - hp);
    let s = hp * 0.5 * (0.72 + 0.28 * Math.sin(TAU * 0.6 * t));
    if (rng() < 0.0035) s += 0.7;   // 稀疏雨点
    return s;
  });
  return normalize(d, 0.5);
}
function loopVent() {
  const rate = LOOP_RATE, seconds = 2.3, frames = Math.round(rate * seconds), fade = Math.round(rate * 0.28);
  const rng = makeRng(5103);
  let lp = 0;
  const d = seamless(frames, fade, rate, (t) => {
    const w = rng() * 2 - 1;
    lp += 0.08 * (w - lp);
    const hum = 0.5 * Math.sin(TAU * 50 * t) + 0.3 * Math.sin(TAU * 100 * t + 0.4) + 0.16 * Math.sin(TAU * 150 * t + 0.9);
    const air = lp * 1.3 * (0.75 + 0.25 * Math.sin(TAU * 0.87 * t + 0.3));
    return hum * (0.82 + 0.18 * Math.sin(TAU * 0.435 * t)) + air;
  });
  return normalize(d, 0.58);
}
function loopHum() {
  const rate = LOOP_RATE, seconds = 2.5, frames = Math.round(rate * seconds), fade = Math.round(rate * 0.3);
  const rng = makeRng(5104);
  let lp = 0;
  const d = seamless(frames, fade, rate, (t) => {
    const w = rng() * 2 - 1;
    lp += 0.035 * (w - lp);
    return 0.62 * Math.sin(TAU * 38 * t) + 0.36 * Math.sin(TAU * 76 * t + 0.7) + 0.2 * Math.sin(TAU * 114 * t + 1.1)
      + lp * 1.6 * (0.7 + 0.3 * Math.sin(TAU * 0.4 * t));
  });
  return normalize(d, 0.56);
}
export const LOOP_CLIPS = ['traffic_bed', 'rain', 'vent', 'hum'];
export function synthLoop(name) {
  const rate = LOOP_RATE;
  switch (name) {
    case 'rain': return { rate, data: loopRain() };
    case 'vent': return { rate, data: loopVent() };
    case 'hum': return { rate, data: loopHum() };
    case 'traffic_bed':
    default: return { rate, data: loopTraffic() };
  }
}

/* ================= 环境事件（24 kHz） ================= */
function eventCar() {
  const rate = EVENT_RATE, dur = 2.6, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(5201);
  let phase = 0, lp = 0, hp = 0;
  for (let i = 0; i < n; ++i) {
    const t = i / rate, u = t / dur;
    const env = Math.pow(Math.sin(Math.PI * clamp(u, 0, 1)), 1.5);
    const f = 72 + 26 * Math.exp(-Math.pow((u - 0.46) / 0.2, 2)) - 18 * u;
    phase += TAU * f / rate;
    let eng = 0;
    for (let h = 1; h <= 6; ++h) eng += Math.sin(phase * h + h * 0.3) / Math.pow(h, 1.15);
    eng *= 0.68 + 0.32 * Math.sin(TAU * 4.3 * t + 0.3 * Math.sin(TAU * 1.1 * t));
    const w = rng() * 2 - 1;
    lp += 0.22 * (w - lp);
    const high = w - lp; hp += 0.45 * (high - hp);
    const tire = hp * 0.85 + lp * 0.5;
    d[i] = env * (0.56 * eng + 0.52 * tire * (0.7 + 0.3 * Math.sin(TAU * 2.7 * t)));
  }
  normalize(d, 0.76);
  return edgeFade(d, rate, 0.08, 0.12);
}
function eventHorn() {
  const rate = EVENT_RATE, dur = 0.58, n = Math.floor(rate * dur), d = new Float32Array(n);
  for (let i = 0; i < n; ++i) {
    const t = i / rate, u = t / dur;
    const env = Math.min(1, t / 0.02) * Math.min(1, (dur - t) / 0.08) * (0.88 + 0.12 * Math.sin(TAU * 5 * t));
    const vib = 0.004 * Math.sin(TAU * 6.5 * t);
    const s1 = Math.sin(TAU * 392 * (1 + vib) * t) + 0.42 * Math.sin(TAU * 784 * (1 + vib) * t) + 0.18 * Math.sin(TAU * 1176 * t);
    const s2 = Math.sin(TAU * 494 * (1 + vib) * t) + 0.4 * Math.sin(TAU * 988 * (1 + vib) * t) + 0.16 * Math.sin(TAU * 1482 * t);
    d[i] = Math.tanh((s1 + s2) * 0.55) * env;
  }
  normalize(d, 0.68);
  return edgeFade(d, rate, 0.004, 0.03);
}
function eventDog() {
  const rate = EVENT_RATE, dur = 0.72, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(5203);
  const barks = [
    { t0: 0.015, f0: 196, f1: 112, len: 0.17, amp: 1.0 },
    { t0: 0.225, f0: 176, f1: 104, len: 0.145, amp: 0.82 },
    { t0: 0.41, f0: 212, f1: 124, len: 0.16, amp: 0.92 },
  ];
  const phase = new Float64Array(barks.length);
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    let s = 0;
    for (let b = 0; b < barks.length; ++b) {
      const k = barks[b], dt = t - k.t0;
      if (dt < 0 || dt > k.len) continue;
      const u = dt / k.len, f = k.f0 * (1 - u) + k.f1 * u;
      phase[b] += TAU * f / rate;
      const ph = phase[b];
      const env = (1 - Math.exp(-dt * 280)) * Math.exp(-dt * 12) * Math.pow(1 - u, 0.55) * k.amp;
      const formant = 0.62 * Math.sin(ph) + 0.4 * Math.sin(2 * ph + 0.2) + 0.32 * Math.sin(3 * ph + 0.5)
        + 0.22 * Math.sin(4 * ph + 0.1) + 0.14 * Math.sin(6 * ph + 0.8);
      s += env * (formant + w * 0.32 * Math.exp(-dt * 16));
    }
    d[i] = Math.tanh(s * 0.9);
  }
  normalize(d, 0.8);
  return edgeFade(d, rate, 0.003, 0.03);
}
function eventCat() {
  const rate = EVENT_RATE, dur = 0.88, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(5204);
  let phase = 0;
  for (let i = 0; i < n; ++i) {
    const t = i / rate, u = t / dur;
    const rise = Math.pow(Math.sin(Math.PI * Math.min(1, u * 1.15)), 1.25);
    const f = 520 + 390 * rise - 150 * u + 9 * Math.sin(TAU * 5.5 * t) * Math.min(1, t / 0.1);
    phase += TAU * f / rate;
    const env = smoothstep01(t / 0.06) * smoothstep01((dur - t) / 0.16) * (0.76 + 0.24 * Math.sin(Math.PI * u));
    const s = Math.sin(phase) + 0.56 * Math.sin(2 * phase + 0.15) + 0.32 * Math.sin(3 * phase + 0.4)
      + 0.17 * Math.sin(4 * phase + 0.2) + 0.1 * Math.sin(5 * phase + 0.7);
    d[i] = env * (s + (rng() * 2 - 1) * 0.045);
  }
  normalize(d, 0.7);
  return edgeFade(d, rate, 0.01, 0.04);
}
function eventDrip() {
  const rate = EVENT_RATE, dur = 0.4, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(5205);
  const drops = [{ t0: 0.0, f0: 1300, f1: 760, amp: 1.0, len: 0.18 }, { t0: 0.145, f0: 1680, f1: 960, amp: 0.58, len: 0.14 }, { t0: 0.255, f0: 1480, f1: 840, amp: 0.34, len: 0.12 }];
  const ph = new Float64Array(drops.length);
  for (let i = 0; i < n; ++i) {
    const t = i / rate;
    let s = 0;
    for (let k = 0; k < drops.length; ++k) {
      const dr = drops[k], dt = t - dr.t0;
      if (dt < 0 || dt > dr.len) continue;
      const u = dt / dr.len, f = dr.f0 * (1 - u) + dr.f1 * u;
      ph[k] += TAU * f / rate;
      s += dr.amp * Math.sin(ph[k]) * Math.exp(-dt * 34) * (1 - Math.exp(-dt * 400));
      s += dr.amp * 0.35 * Math.sin(TAU * 205 * dt) * Math.exp(-dt * 42);
    }
    s += (rng() * 2 - 1) * Math.exp(-t * 90) * 0.06;
    d[i] = s;
  }
  normalize(d, 0.74);
  return edgeFade(d, rate, 0.001, 0.02);
}

/* 结算/提示（48 kHz） */
function uiPickup() {
  const rate = UI_RATE, dur = 0.62, n = Math.floor(rate * dur), d = new Float32Array(n);
  const notes = [{ t0: 0.0, f: 880.0, amp: 1.0 }, { t0: 0.13, f: 1318.5, amp: 0.85 }];
  for (let i = 0; i < n; ++i) {
    const t = i / rate;
    let s = 0;
    for (const nt of notes) {
      const dt = t - nt.t0;
      if (dt < 0) continue;
      const env = (1 - Math.exp(-dt * 260)) * Math.exp(-dt * 5.2) * nt.amp;
      s += env * (Math.sin(TAU * nt.f * dt) + 0.32 * Math.sin(TAU * nt.f * 2.01 * dt) + 0.14 * Math.sin(TAU * nt.f * 3.03 * dt));
    }
    d[i] = s;
  }
  normalize(d, 0.62);
  return edgeFade(d, rate, 0.002, 0.06);
}
function uiLocked() {
  const rate = EVENT_RATE, dur = 0.46, n = Math.floor(rate * dur), d = new Float32Array(n), rng = makeRng(5207);
  let lp = 0;
  for (let i = 0; i < n; ++i) {
    const t = i / rate, w = rng() * 2 - 1;
    lp += 0.16 * (w - lp);
    let s = 0;
    for (const t0 of [0.0, 0.11, 0.21]) {
      const dt = t - t0;
      if (dt < 0) continue;
      s += lp * Math.exp(-dt * 48) * 1.45 + Math.sin(TAU * 112 * dt) * Math.exp(-dt * 26) * 0.75;
    }
    d[i] = s;
  }
  normalize(d, 0.72);
  return edgeFade(d, rate, 0.002, 0.03);
}
function uiFinish() {
  const rate = UI_RATE, dur = 2.2, n = Math.floor(rate * dur), d = new Float32Array(n);
  const notes = [{ t0: 0.0, f: 261.63 }, { t0: 0.1, f: 329.63 }, { t0: 0.2, f: 392.0 }, { t0: 0.33, f: 523.25 }, { t0: 0.72, f: 659.25 }, { t0: 0.86, f: 783.99 }];
  for (let i = 0; i < n; ++i) {
    const t = i / rate;
    let s = 0;
    for (let k = 0; k < notes.length; ++k) {
      const nt = notes[k], dt = t - nt.t0;
      if (dt < 0) continue;
      const env = (1 - Math.exp(-dt * 45)) * Math.exp(-dt * (k < 4 ? 1.8 : 2.6)) * (k < 4 ? 0.75 : 0.42);
      const f = nt.f;
      s += env * (Math.sin(TAU * f * dt) + 0.3 * Math.sin(TAU * f * 2 * dt + 0.2) + 0.12 * Math.sin(TAU * f * 3 * dt + 0.4));
    }
    d[i] = s;
  }
  normalize(d, 0.62);
  return edgeFade(d, rate, 0.02, 0.35);
}
function uiMove() {
  const rate = UI_RATE, dur = 0.07, n = Math.floor(rate * dur), d = new Float32Array(n);
  for (let i = 0; i < n; ++i) { const t = i / rate; d[i] = Math.sin(TAU * 720 * t) * Math.exp(-t * 52) * 0.5; }
  normalize(d, 0.46);
  return edgeFade(d, rate, 0.001, 0.01);
}
function uiConfirm() {
  const rate = UI_RATE, dur = 0.32, n = Math.floor(rate * dur), d = new Float32Array(n);
  for (let i = 0; i < n; ++i) {
    const t = i / rate, dt = t - 0.075;
    let s = Math.sin(TAU * 660 * t) * Math.exp(-t * 22);
    if (dt >= 0) s += 0.8 * Math.sin(TAU * 990 * dt) * Math.exp(-dt * 16);
    d[i] = s;
  }
  normalize(d, 0.56);
  return edgeFade(d, rate, 0.002, 0.04);
}

const EVENT_DUR = { car: 2.6, horn: 0.58, dog: 0.72, cat: 0.88, drip: 0.4, pickup: 0.62, locked: 0.46, finish: 2.2, ui_move: 0.07, ui_confirm: 0.32 };
const EVENT_RATES = { pickup: UI_RATE, locked: EVENT_RATE, finish: UI_RATE, ui_move: UI_RATE, ui_confirm: UI_RATE };
export const EVENT_CLIPS = Object.keys(EVENT_DUR);
export function eventRate(name) { return EVENT_RATES[name] || EVENT_RATE; }
export function eventDuration(name) { return EVENT_DUR[name] || 0.5; }

export function synthEvent(name) {
  const rate = eventRate(name);
  switch (name) {
    case 'car': return { rate, data: eventCar() };
    case 'horn': return { rate, data: eventHorn() };
    case 'dog': return { rate, data: eventDog() };
    case 'cat': return { rate, data: eventCat() };
    case 'drip': return { rate, data: eventDrip() };
    case 'pickup': return { rate, data: uiPickup() };
    case 'locked': return { rate, data: uiLocked() };
    case 'finish': return { rate, data: uiFinish() };
    case 'ui_move': return { rate, data: uiMove() };
    case 'ui_confirm': return { rate, data: uiConfirm() };
    default: return { rate, data: eventDrip() };
  }
}

/** 把 Float32Array 转成可直接传给 audio_play_pcm 的 Uint8Array 视图。 */
export function pcmBytes(f32) {
  return new Uint8Array(f32.buffer, f32.byteOffset, f32.byteLength);
}
