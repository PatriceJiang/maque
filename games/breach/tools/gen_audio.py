#!/usr/bin/env python3
"""NEON BREACH — deterministic SFX + ambience synthesizer.

Generates every sound heard in NEON BREACH: 48 kHz / 16-bit PCM WAV, written
in-repo into ``games/breach/assets/audio/``.  Nothing is downloaded and no
external samples are used; every byte comes from the oscillators, noise,
filters and synthetic reverb rooms defined below.

Design notes
------------
* Cohesive palette: D minor / Phrygian colour, cold cyan glass bells (D6/A6),
  amber sub thumps (40-170 Hz), dark steel-hall reverb, band-limited saw/FM
  synthesis.  Every one-shot is layered: transient -> body -> tail.
* Punch: sub layer + transient click + soft-knee limiter; one-shots are peak
  normalised (never above -1.2 dBFS; UI blips intentionally lower so they sit
  under the mix at volume 1).
* No clipping: all peaks <= -1.2 dBFS inside the files (ceiling is -1.0 dBFS).
* No DC: high-passed and mean-subtracted; verified by ``--check``.
* Ambient: 12.0 s STEREO loop built *circularly* — every partial sits on the
  k/12 Hz grid, every LFO has an integer number of cycles, filters and the
  reverb are circular FFT convolutions.  The loop is therefore seamless by
  construction (the wrap is just another sample step; no fade dip).  ``--check``
  asserts the wrap discontinuity is no worse than ordinary interior steps.
* Deterministic: fixed seeds derived from the sound name via crc32 (no
  ``hash()``), no wall-clock, sequential numpy ops.  Re-running produces
  byte-identical WAVs.

Usage
-----
    python tools/gen_audio.py                 # render all 23 WAVs
    python tools/gen_audio.py --check         # validate files + print table
    python tools/gen_audio.py --sheet PATH    # diagnostic waveform/spectrum sheet
    python tools/gen_audio.py --list          # names + descriptions

Requires numpy (the bundled DSH Python has it); PIL is optional and only used
by --sheet.  System Python 3.14 without numpy can still run ``--check`` using
the stdlib ``wave`` module? No — keep it simple: numpy is required.
"""
from __future__ import annotations

import argparse
import hashlib
import math
import sys
import wave
import zlib
from pathlib import Path

import numpy as np

SR = 48000
ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "assets" / "audio"
TWO_PI = 2.0 * math.pi
LN1000 = math.log(1000.0)

# ---- note table (Hz, equal temperament A4=440) ----------------------------
A1 = 55.00
Bb1 = 58.27
C2 = 65.41
D2 = 73.42
E2 = 82.41
F2 = 87.31
G2 = 98.00
A2 = 110.00
Bb2 = 116.54
C3 = 130.81
Csharp3 = 138.59
D3 = 146.83
Eb3 = 155.56
E3 = 164.81
F3 = 174.61
Fsharp3 = 185.00
G3 = 196.00
A3 = 220.00
Bb3 = 233.08
C4 = 261.63
D4 = 293.66
E4 = 329.63
F4 = 349.23
Fsharp4 = 369.99
G4 = 392.00
A4 = 440.00
Bb4 = 466.16
C5 = 523.25
D5 = 587.33
E5 = 659.25
F5 = 698.46
Fsharp5 = 739.99
G5 = 783.99
A5 = 880.00
Bb5 = 932.33
C6 = 1046.50
D6 = 1174.66
E6 = 1318.51
F6 = 1396.91
Fsharp6 = 1479.98
G6 = 1567.98
A6 = 1760.00
C7 = 2093.00
D7 = 2349.32


# ===========================================================================
# Basic helpers
# ===========================================================================
def db_to_lin(db: float) -> float:
    return 10.0 ** (db / 20.0)


def to_db(x) -> float:
    return 20.0 * math.log10(max(float(x), 1e-12))


def nsamp(dur: float) -> int:
    return int(round(dur * SR))


def taxis(dur: float) -> np.ndarray:
    return np.arange(nsamp(dur), dtype=np.float64) / SR


def rng_for(name: str, salt: int = 0) -> np.random.Generator:
    """Stable per-sound RNG (crc32, not Python's randomised hash())."""
    seed = (zlib.crc32(name.encode("utf-8")) ^ (0x9E3779B9 + salt * 0x85EBCA6B)) & 0xFFFFFFFF
    return np.random.default_rng(seed)


def add(buf: np.ndarray, x: np.ndarray, at: float = 0.0, gain: float = 1.0,
        tail: float = 0.006) -> None:
    """Mix layer ``x`` into ``buf`` starting at ``at`` seconds (clipped to buf).

    A short raised-cosine tail fade (``tail`` s) is applied to the *end of the
    layer* so layers whose envelope does not reach zero never click or cut
    abruptly inside a longer buffer.  (Buffer-end fades live in ``finish``.)
    """
    i0 = int(round(at * SR))
    if i0 >= len(buf) or i0 < 0:
        return
    n = min(len(x), len(buf) - i0)
    if n <= 0:
        return
    seg = np.array(x[:n], dtype=np.float64, copy=True)
    fn = min(int(tail * SR), n // 2)
    if fn > 1:
        w = 0.5 + 0.5 * np.cos(np.linspace(0.0, np.pi, fn))
        if seg.ndim == 2:
            seg[-fn:] *= w[:, None]
        else:
            seg[-fn:] *= w
    if buf.ndim == 2 and seg.ndim == 1:
        buf[i0:i0 + n, 0] += seg * gain
        buf[i0:i0 + n, 1] += seg * gain
    elif buf.ndim == 1 and seg.ndim == 2:
        buf[i0:i0 + n] += seg.mean(axis=1) * gain
    else:
        buf[i0:i0 + n] += seg * gain


def curve(t: np.ndarray, pts, mode: str = "log") -> np.ndarray:
    """Piecewise frequency curve; log interpolation for pitch glides."""
    tt = np.array([p[0] for p in pts], dtype=np.float64)
    vv = np.array([p[1] for p in pts], dtype=np.float64)
    if mode == "log":
        return np.exp(np.interp(t, tt, np.log(vv)))
    return np.interp(t, tt, vv)


# ===========================================================================
# Envelopes
# ===========================================================================
def exp_env(t: np.ndarray, attack: float = 0.002, decay: float = 0.1,
            hold: float = 0.0) -> np.ndarray:
    """Raised-cosine attack -> optional hold -> exponential decay (tau)."""
    a = np.clip(t / max(attack, 1e-6), 0.0, 1.0)
    a = 0.5 - 0.5 * np.cos(np.pi * a)
    d = np.where(t > hold, np.exp(-(t - hold) / max(decay, 1e-6)), 1.0)
    return a * d


def smooth_attack(t: np.ndarray, attack: float, decay: float, hold: float = 0.0) -> np.ndarray:
    """Raised-cosine attack + hold + raised-cosine-ish exponential release."""
    return exp_env(t, attack, decay, hold)


def fade_edges(x: np.ndarray, fade_in: float = 0.001, fade_out: float = 0.02) -> None:
    n = len(x)
    ni = min(int(fade_in * SR), n // 2)
    no = min(int(fade_out * SR), n // 2)
    if ni > 1:
        w = 0.5 - 0.5 * np.cos(np.linspace(0.0, np.pi, ni))
        if x.ndim == 2:
            x[:ni] *= w[:, None]
        else:
            x[:ni] *= w
    if no > 1:
        w = 0.5 + 0.5 * np.cos(np.linspace(0.0, np.pi, no))
        if x.ndim == 2:
            x[-no:] *= w[:, None]
        else:
            x[-no:] *= w


# ===========================================================================
# Oscillators (band-limited where it matters)
# ===========================================================================
def saturate(x: np.ndarray, drive: float = 1.5) -> np.ndarray:
    """Odd tanh waveshaper with unity small-signal gain (drive -> 0 => x)."""
    if drive <= 0.0:
        return x
    return np.tanh(x * drive) / math.tanh(drive)


def _polyblep(ph: np.ndarray, dt: np.ndarray) -> np.ndarray:
    out = np.zeros_like(ph)
    m = ph < dt
    if np.any(m):
        x = ph[m] / dt[m]
        out[m] = x + x - x * x - 1.0
    m = ph > 1.0 - dt
    if np.any(m):
        x = (ph[m] - 1.0) / dt[m]
        out[m] = x * x + x + x + 1.0
    return out


def saw_blep(freq, n: int, phase0: float = 0.0) -> np.ndarray:
    """PolyBLEP sawtooth.  ``freq`` scalar or per-sample array.  If freq is a
    constant k/T with integer k and n = T*SR the result is exactly periodic."""
    f = np.full(n, float(freq)) if np.isscalar(freq) else np.asarray(freq, dtype=np.float64)
    dt = f / SR
    ph = (phase0 + np.cumsum(dt)) % 1.0
    return 2.0 * ph - 1.0 - _polyblep(ph, dt)


def square_blep(freq, n: int, phase0: float = 0.0) -> np.ndarray:
    f = np.full(n, float(freq)) if np.isscalar(freq) else np.asarray(freq, dtype=np.float64)
    dt = f / SR
    ph = (phase0 + np.cumsum(dt)) % 1.0
    y = np.where(ph < 0.5, 1.0, -1.0)
    return y + _polyblep(ph, dt) - _polyblep((ph + 0.5) % 1.0, dt)


def sine_blip(dur: float, f0: float, f1: float, f_tau: float = 0.04,
              attack: float = 0.001, decay: float = 0.08, hold: float = 0.0,
              drive: float = 0.0, phase0: float = 0.0) -> np.ndarray:
    """Exponential pitch drop f0 -> f1 with exponential amplitude decay."""
    t = taxis(dur)
    f = f1 + (f0 - f1) * np.exp(-t / max(f_tau, 1e-6))
    x = np.sin(TWO_PI * (np.cumsum(f) / SR + phase0))
    if drive > 0.0:
        x = saturate(x, drive)
    return x * exp_env(t, attack, decay, hold)


def fm_blip(dur: float, f0: float, f1: float, f_tau: float = 0.04,
            ratio: float = 1.5, index: float = 2.0, index_tau: float = 0.04,
            attack: float = 0.001, decay: float = 0.08, hold: float = 0.0,
            drive: float = 0.0, phase0: float = 0.0) -> np.ndarray:
    """Two-operator FM blip with exponential pitch/index envelopes."""
    t = taxis(dur)
    f = f1 + (f0 - f1) * np.exp(-t / max(f_tau, 1e-6))
    ph = np.cumsum(f) / SR + phase0
    idx = index * np.exp(-t / max(index_tau, 1e-6))
    x = np.sin(TWO_PI * ph + idx * np.sin(TWO_PI * ratio * ph))
    if drive > 0.0:
        x = saturate(x, drive)
    return x * exp_env(t, attack, decay, hold)


def fm_bell(freq: float, dur: float, ratio: float = 2.0, index: float = 2.5,
            decay: float = 0.15, attack: float = 0.0015, index_tau: float = 0.06,
            pure: float = 0.3, drive: float = 0.0) -> np.ndarray:
    """Glassy FM bell with a pure-sine body (the neon 'ding')."""
    t = taxis(dur)
    ph = freq * t
    idx = index * np.exp(-t / max(index_tau, 1e-6))
    fm = np.sin(TWO_PI * ph + idx * np.sin(TWO_PI * ratio * ph))
    x = (1.0 - pure) * fm + pure * np.sin(TWO_PI * ph)
    if drive > 0.0:
        x = saturate(x, drive)
    return x * exp_env(t, attack, decay)


def saw_blip(dur: float, f0: float, f1: float, f_tau: float = 0.1,
             attack: float = 0.005, decay: float = 0.2, hold: float = 0.0,
             drive: float = 0.0, detune_cents=(-7.0, 0.0, 7.0),
             lp=None, q: float = 0.8, lp_order: int = 1) -> np.ndarray:
    """Detuned polyBLEP saw stack with pitch/amplitude envelopes."""
    t = taxis(dur)
    n = len(t)
    f = f1 + (f0 - f1) * np.exp(-t / max(f_tau, 1e-6)) if f_tau else np.linspace(f0, f1, n)
    out = np.zeros(n)
    for i, c in enumerate(detune_cents):
        out += saw_blep(f * (2.0 ** (c / 1200.0)), n, phase0=0.113 * i)
    out /= max(len(detune_cents), 1)
    if lp:
        out = filter_fft(out, "lp", lp, q, order=lp_order)
    if drive > 0.0:
        out = saturate(out, drive)
    return out * exp_env(t, attack, decay, hold)


def saw_stack(freq, n: int, detune_cents=(-7.0, 0.0, 7.0), phase_base: float = 0.0,
              f_curve=None) -> np.ndarray:
    """Raw detuned saw stack, no envelope (for chords/pads)."""
    out = np.zeros(n)
    for i, c in enumerate(detune_cents):
        base = np.asarray(freq, dtype=np.float64) if f_curve is None else np.asarray(f_curve, float)
        out += saw_blep(base * (2.0 ** (c / 1200.0)), n, phase0=phase_base + 0.137 * i)
    return out / max(len(detune_cents), 1)


# ===========================================================================
# Filters (RBJ biquads evaluated in the frequency domain = exact steady state,
# vectorised, deterministic; circular mode keeps loops periodic)
# ===========================================================================
def _biquad_H(kind: str, freq: float, q: float, gain_db: float, freqs: np.ndarray) -> np.ndarray:
    freq = float(np.clip(freq, 10.0, SR * 0.47))
    w0 = TWO_PI * freq / SR
    cw, sw = math.cos(w0), math.sin(w0)
    alpha = sw / (2.0 * max(q, 1e-3))
    A = 10.0 ** (gain_db / 40.0)
    if kind == "lp":
        b0, b1, b2 = (1.0 - cw) * 0.5, 1.0 - cw, (1.0 - cw) * 0.5
        a0, a1, a2 = 1.0 + alpha, -2.0 * cw, 1.0 - alpha
    elif kind == "hp":
        b0, b1, b2 = (1.0 + cw) * 0.5, -(1.0 + cw), (1.0 + cw) * 0.5
        a0, a1, a2 = 1.0 + alpha, -2.0 * cw, 1.0 - alpha
    elif kind == "bp":
        b0, b1, b2 = alpha, 0.0, -alpha
        a0, a1, a2 = 1.0 + alpha, -2.0 * cw, 1.0 - alpha
    elif kind == "notch":
        b0, b1, b2 = 1.0, -2.0 * cw, 1.0
        a0, a1, a2 = 1.0 + alpha, -2.0 * cw, 1.0 - alpha
    elif kind == "peak":
        b0, b1, b2 = 1.0 + alpha * A, -2.0 * cw, 1.0 - alpha * A
        a0, a1, a2 = 1.0 + alpha / A, -2.0 * cw, 1.0 - alpha / A
    else:
        raise ValueError(f"unknown biquad kind {kind!r}")
    z1 = np.exp(-1j * TWO_PI * freqs / SR)
    z2 = z1 * z1
    return (b0 + b1 * z1 + b2 * z2) / (a0 + a1 * z1 + a2 * z2)


def filter_fft(x: np.ndarray, kind: str, freq: float, q: float = 0.70710678,
               gain_db: float = 0.0, order: int = 1, circular: bool = False) -> np.ndarray:
    """Apply an RBJ biquad (cascaded ``order`` times) via FFT convolution.

    Non-circular: zero-padded so no tail wraps; result trimmed to len(x).
    Circular: FFT length == len(x) => output stays exactly periodic.
    """
    x = np.asarray(x, dtype=np.float64)
    n = len(x)
    if n == 0:
        return x.copy()
    if circular:
        nfft = n
    else:
        pad = 24000
        nfft = 1 << int(math.ceil(math.log2(n + pad)))
    freqs = np.fft.rfftfreq(nfft, 1.0 / SR)
    H = _biquad_H(kind, freq, q, gain_db, freqs)
    if order > 1:
        H = H ** order
    X = np.fft.rfft(x, nfft, axis=0)
    if x.ndim == 2:
        H = H[:, None]
    y = np.fft.irfft(X * H, nfft, axis=0)[:n]
    return y


def sweep_band_noise(dur: float, rng: np.random.Generator, points, width_oct: float = 0.9,
                     q: float = 1.6, bands: int = 10, attack: float = 0.005,
                     decay: float = 0.15, hold: float = 0.0, circular: bool = False,
                     env: np.ndarray | None = None) -> np.ndarray:
    """Filter-bank noise sweep: white noise through a bank of band-passes whose
    weights follow a log-frequency centre curve (smooth 'whoosh'/'riser')."""
    n = nsamp(dur)
    t = taxis(dur)
    fcurve = curve(t, points, "log")
    lo = float(np.min(fcurve)) * 0.62
    hi = float(np.max(fcurve)) * 1.55
    centers = np.geomspace(max(lo, 40.0), min(hi, SR * 0.45), bands)
    lf = np.log2(centers)[:, None]
    lc = np.log2(fcurve)[None, :]
    w = np.exp(-0.5 * ((lf - lc) / max(width_oct, 0.05)) ** 2)
    w /= np.maximum(w.sum(axis=0, keepdims=True), 1e-9)
    nfft = n if circular else (1 << int(math.ceil(math.log2(n + 24000))))
    freqs = np.fft.rfftfreq(nfft, 1.0 / SR)
    noise = rng.standard_normal(n)
    X = np.fft.rfft(noise, nfft)
    out = np.zeros(n)
    for k, c in enumerate(centers):
        H = _biquad_H("bp", float(c), q, 0.0, freqs)
        out += np.fft.irfft(X * H, nfft)[:n] * w[k]
    if env is None:
        env = exp_env(t, attack, decay, hold)
    return out * env


# ===========================================================================
# Reverb (synthetic steel-hall impulse responses, FFT convolution)
# ===========================================================================
_IR_CACHE: dict[str, np.ndarray] = {}
IR_SPECS = {
    # tight mechanical room: weapons / UI
    "room": dict(seed=0xA11CE, t60=0.32, lp=5200.0, hp=240.0, pre=0.006, metallic=0.20, stereo=False),
    # vault hall: impacts, kills, stings
    "hall": dict(seed=0xB0B, t60=1.10, lp=4500.0, hp=170.0, pre=0.016, metallic=0.38, stereo=False),
    # deep containment void: boss / victory / gameover
    "void": dict(seed=0xC0FFEE, t60=2.50, lp=3600.0, hp=130.0, pre=0.028, metallic=0.32, stereo=False),
    # wide ambient space (stereo, used circularly)
    "amb": dict(seed=0xD00D, t60=2.30, lp=3200.0, hp=150.0, pre=0.02, metallic=0.40, stereo=True),
}

_IR_MODES = [
    (173.0, 0.90, 1.10), (239.0, 0.70, 0.80), (317.0, 0.55, 1.25),
    (431.0, 0.45, 0.70), (587.0, 0.35, 1.40), (743.0, 0.28, 0.90),
]


def _make_ir(*, seed: int, t60: float, lp: float, hp: float, pre: float,
             metallic: float, stereo: bool) -> np.ndarray:
    n = int(round(t60 * 1.08 * SR)) + 16
    t = np.arange(n, dtype=np.float64) / SR
    rng = np.random.default_rng(seed)
    ch = 2 if stereo else 1
    ir = rng.standard_normal((n, ch))
    ir *= np.exp(-t * (LN1000 / t60))[:, None]
    ir = filter_fft(ir, "hp", hp, 0.707, circular=True)
    ir = filter_fft(ir, "lp", lp, 0.707, circular=True)
    if metallic > 0.0:
        att = np.clip(t / 0.012, 0.0, 1.0)
        for i, (f, a, tm) in enumerate(_IR_MODES):
            envm = np.exp(-t * (LN1000 / (t60 * 0.62 * tm))) * att
            for c in range(ch):
                ph = rng.uniform(0.0, TWO_PI)
                ir[:, c] += metallic * a * np.sin(TWO_PI * f * t + ph) * envm
    pre_n = int(round(pre * SR))
    if pre_n > 0:
        ir = np.concatenate([np.zeros((pre_n, ch)), ir], axis=0)
    ir -= ir.mean(axis=0, keepdims=True)
    fade_edges(ir, 0.002, 0.04)
    ir /= np.sqrt(np.sum(ir * ir, axis=0, keepdims=True))
    return ir[:, 0] if ch == 1 else ir


def ir(name: str) -> np.ndarray:
    if name not in _IR_CACHE:
        _IR_CACHE[name] = _make_ir(**IR_SPECS[name])
    return _IR_CACHE[name]


def convolve(x: np.ndarray, kernel: np.ndarray, circular: bool = False) -> np.ndarray:
    """FFT convolution, channel-matched, trimmed to len(x)."""
    x = np.asarray(x, dtype=np.float64)
    kernel = np.asarray(kernel, dtype=np.float64)
    n = len(x)
    if kernel.ndim == 1 and x.ndim == 2:
        kernel = np.stack([kernel, kernel], axis=1)
    if kernel.ndim == 2 and x.ndim == 1:
        x = np.stack([x, x], axis=1)
    if circular:
        nfft = n
        if len(kernel) > n:
            kernel = kernel[:n]
        y = np.fft.irfft(np.fft.rfft(x, nfft, axis=0) * np.fft.rfft(kernel, nfft, axis=0), nfft, axis=0)
    else:
        nfft = 1 << int(math.ceil(math.log2(len(x) + len(kernel) - 1)))
        y = np.fft.irfft(np.fft.rfft(x, nfft, axis=0) * np.fft.rfft(kernel, nfft, axis=0), nfft, axis=0)[:n]
    return y


def reverb_add(buf: np.ndarray, send: np.ndarray, room: str, wet: float,
               circular: bool = False) -> None:
    """Adds ``wet`` x reverb(send, IR(room)) into ``buf`` (in place)."""
    y = convolve(send, ir(room), circular=circular)
    if buf.ndim == 2 and y.ndim == 1:
        y = np.stack([y, y], axis=1)
    elif buf.ndim == 1 and y.ndim == 2:
        y = y.mean(axis=1)
    buf += y[:len(buf)] * wet


# ===========================================================================
# Noise helpers
# ===========================================================================
def noise_burst(dur: float, rng: np.random.Generator, hp: float | None = None,
                lp: float | None = None, bp: tuple[float, float] | None = None,
                attack: float = 0.001, decay: float = 0.05, hold: float = 0.0,
                drive: float = 0.0) -> np.ndarray:
    n = nsamp(dur)
    x = rng.standard_normal(n)
    if bp is not None:
        x = filter_fft(x, "bp", bp[0], bp[1])
    if hp:
        x = filter_fft(x, "hp", hp, 0.707)
    if lp:
        x = filter_fft(x, "lp", lp, 0.707)
    if drive > 0.0:
        x = saturate(x, drive)
    return x * exp_env(taxis(dur), attack, decay, hold)


def spark_noise(dur: float, rng: np.random.Generator, rate: float = 420.0,
                hp: float = 2200.0, lp: float = 7800.0, attack: float = 0.002,
                decay: float = 0.09) -> np.ndarray:
    """Sparse crackle/debris: Poisson-ish impulses through a bright band."""
    n = nsamp(dur)
    p = min(rate / SR, 1.0)
    impulses = np.where(rng.random(n) < p, rng.standard_normal(n), 0.0)
    x = filter_fft(impulses, "hp", hp, 0.707)
    x = filter_fft(x, "lp", lp, 0.707)
    return x * exp_env(taxis(dur), attack, decay)


def fm_partials(dur: float, parts, rng: np.random.Generator | None = None) -> np.ndarray:
    """Sum of decaying inharmonic partials: parts = [(freq, decay, gain, ratio)]."""
    t = taxis(dur)
    x = np.zeros(len(t))
    for i, p in enumerate(parts):
        f, d, g = p[0], p[1], p[2]
        ratio = p[3] if len(p) > 3 else 2.31
        ph = rng.uniform(0, TWO_PI) if rng is not None else 0.3 * i
        idx = 1.8 * np.exp(-t / max(d * 0.7, 1e-4))
        x += g * np.sin(TWO_PI * f * t + ph + idx * np.sin(TWO_PI * ratio * f * t)) * exp_env(t, 0.0015, d)
    return x


# ===========================================================================
# Master chain
# ===========================================================================
def soft_limit(x: np.ndarray, ceiling: float = 1.0, knee: float = 0.66) -> np.ndarray:
    """Linear below knee*ceiling, smooth tanh compression above (only peaks)."""
    a = np.abs(x)
    y = x.copy()
    over = a > knee * ceiling
    if np.any(over):
        span = ceiling - knee * ceiling
        y[over] = np.sign(x[over]) * (knee * ceiling + span * np.tanh((a[over] - knee * ceiling) / span))
    return y


def finish(x: np.ndarray, peak_db: float, *, hp: float = 22.0, fade_in: float = 0.0008,
           fade_out: float = 0.02, circular: bool = False) -> np.ndarray:
    """High-pass, fade, DC-remove, soft-limit, normalise to peak_db."""
    x = np.asarray(x, dtype=np.float64).copy()
    if hp and hp > 0.0:
        x = filter_fft(x, "hp", hp, 0.707, circular=circular)
    if not circular:
        fade_edges(x, fade_in, fade_out)
    x -= np.mean(x, axis=0, keepdims=True)
    x = soft_limit(x, 1.0, 0.66)
    pk = float(np.max(np.abs(x)))
    if pk <= 0.0:
        raise RuntimeError("silent sound")
    x *= db_to_lin(peak_db) / pk
    x -= np.mean(x, axis=0, keepdims=True)
    pk = float(np.max(np.abs(x)))
    ceil = db_to_lin(-1.0)
    if pk > ceil:
        x *= ceil / pk
    return x


# ===========================================================================
# One-shot recipes — weapons & feedback
# ===========================================================================
def snd_rifle() -> np.ndarray:
    """VX-9 PULSE CARBINE: tight cyan energy bolt — click + FM zap + sub thump."""
    dur = 0.24
    rng = rng_for("rifle")
    buf = np.zeros(nsamp(dur))
    # 1) transient click
    add(buf, noise_burst(0.012, rng, hp=3200.0, attack=0.0002, decay=0.0018), 0.0, 0.85)
    # 2) FM pulse core: 1250 -> 250 Hz downward chirp with decaying index
    core = fm_blip(0.20, 1250.0, 250.0, f_tau=0.024, ratio=1.5, index=3.0,
                   index_tau=0.030, attack=0.0008, decay=0.048, drive=2.2)
    core = filter_fft(core, "lp", 7500.0, 0.7)
    core = filter_fft(core, "hp", 190.0, 0.7)
    add(buf, core, 0.0, 1.00)
    # 2b) high laser crack for the cyan 'pew'
    crack = fm_blip(0.16, 2100.0, 520.0, f_tau=0.026, ratio=2.0, index=2.6, index_tau=0.024,
                    attack=0.0006, decay=0.036, drive=1.7)
    add(buf, crack, 0.0, 0.95)
    # 3) sub thump (the punch)
    add(buf, sine_blip(0.16, 175.0, 56.0, f_tau=0.022, attack=0.001, decay=0.055, drive=2.2), 0.0, 0.50)
    # 4) mid noise bark
    add(buf, noise_burst(0.09, rng, bp=(1400.0, 0.9), attack=0.0008, decay=0.024), 0.0005, 1.05)
    # 5) coil ring (inharmonic FM)
    add(buf, fm_bell(1480.0, 0.12, ratio=2.41, index=1.3, decay=0.028, index_tau=0.02, pure=0.4), 0.002, 0.24)
    add(buf, fm_bell(2217.0, 0.10, ratio=1.83, index=1.2, decay=0.022, index_tau=0.016, pure=0.5), 0.003, 0.16)
    reverb_add(buf, buf.copy(), "room", 0.16)
    return finish(buf, -2.0, fade_out=0.018)


def snd_scatter() -> np.ndarray:
    """BR-12 SCATTER CANNON: amber blast — deep boom + broadband fizz + grit."""
    dur = 0.62
    rng = rng_for("scatter")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.02, rng, hp=2200.0, attack=0.0003, decay=0.003), 0.0, 0.75)
    add(buf, sine_blip(0.55, 105.0, 38.0, f_tau=0.055, attack=0.0015, decay=0.12, drive=2.2), 0.0, 0.66)
    add(buf, sine_blip(0.32, 190.0, 70.0, f_tau=0.04, attack=0.001, decay=0.07, drive=1.6), 0.0, 0.34)
    blast = noise_burst(0.45, rng, hp=150.0, lp=7200.0, attack=0.001, decay=0.055, drive=2.0)
    add(buf, blast, 0.0, 1.75)
    add(buf, noise_burst(0.26, rng, bp=(1700.0, 0.8), attack=0.0006, decay=0.04), 0.0, 1.15, tail=0.05)
    add(buf, noise_burst(0.30, rng, hp=2600.0, lp=9500.0, attack=0.0006, decay=0.032, drive=1.4), 0.0, 0.42, tail=0.05)
    grit = fm_blip(0.30, 160.0, 62.0, f_tau=0.05, ratio=2.03, index=4.0, index_tau=0.08,
                   attack=0.001, decay=0.09, drive=2.5)
    grit = filter_fft(grit, "bp", 420.0, 0.9)
    add(buf, grit, 0.0, 0.85)
    add(buf, noise_burst(0.60, rng, hp=35.0, lp=220.0, attack=0.012, decay=0.16, drive=1.4), 0.02, 0.22)
    add(buf, spark_noise(0.42, rng, rate=340.0, hp=2200.0, lp=7000.0, attack=0.004, decay=0.09), 0.04, 0.32)
    reverb_add(buf, buf.copy(), "hall", 0.16)
    return finish(buf, -2.0, fade_out=0.03)


def snd_empty() -> np.ndarray:
    """Dry power-cell click + dull thunk; deliberately quieter than gunfire."""
    dur = 0.18
    rng = rng_for("empty")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.010, rng, hp=3600.0, attack=0.0002, decay=0.0013), 0.0, 0.72)
    add(buf, fm_bell(1350.0, 0.08, ratio=3.31, index=1.8, decay=0.020, index_tau=0.012, pure=0.45), 0.0, 0.60)
    add(buf, fm_bell(2480.0, 0.06, ratio=2.37, index=2.0, decay=0.013, index_tau=0.010, pure=0.4), 0.001, 0.42)
    add(buf, sine_blip(0.10, 140.0, 78.0, f_tau=0.02, attack=0.001, decay=0.020, drive=1.3), 0.0, 0.28)
    add(buf, noise_burst(0.08, rng, bp=(820.0, 0.9), attack=0.001, decay=0.020), 0.0, 0.74)
    add(buf, noise_burst(0.04, rng, bp=(1900.0, 0.8), attack=0.0006, decay=0.010), 0.001, 0.38)
    add(buf, noise_burst(0.05, rng, hp=5000.0, attack=0.002, decay=0.012), 0.0, 0.18)
    reverb_add(buf, buf.copy(), "room", 0.12)
    return finish(buf, -4.0, fade_out=0.02)


def snd_reload() -> np.ndarray:
    """Multi-stage cell swap: latch click, servo slides, release clunk, lock-in, charge whine."""
    dur = 0.72
    rng = rng_for("reload")
    buf = np.zeros(nsamp(dur))
    # latch release @ 0.00
    add(buf, noise_burst(0.014, rng, hp=3200.0, attack=0.0002, decay=0.0022), 0.0, 0.70)
    add(buf, fm_bell(1900.0, 0.07, ratio=2.7, index=1.6, decay=0.018, index_tau=0.012, pure=0.5), 0.0, 0.46)
    # spent cell slides out @ 0.06
    slide = sweep_band_noise(0.22, rng, [(0.0, 520.0), (0.10, 1650.0), (0.22, 680.0)], width_oct=0.8,
                             q=1.8, bands=8, attack=0.035, decay=0.09, hold=0.04)
    add(buf, slide, 0.06, 0.85)
    whirr = saw_blip(0.22, 180.0, 280.0, f_tau=0.12, attack=0.03, decay=0.10, hold=0.05,
                     detune_cents=(-4.0, 5.0), lp=2800.0)
    add(buf, whirr, 0.06, 0.34)
    # cell release clunk @ 0.24
    add(buf, noise_burst(0.10, rng, bp=(900.0, 0.7), attack=0.001, decay=0.020), 0.24, 0.66)
    add(buf, sine_blip(0.14, 170.0, 85.0, f_tau=0.03, attack=0.001, decay=0.03, drive=1.5), 0.24, 0.18)
    add(buf, noise_burst(0.012, rng, hp=3000.0, attack=0.0003, decay=0.002), 0.24, 0.36)
    # fresh cell slides in @ 0.33
    slide2 = sweep_band_noise(0.20, rng, [(0.0, 620.0), (0.12, 1500.0), (0.20, 950.0)], width_oct=0.8,
                              q=1.8, bands=8, attack=0.03, decay=0.08, hold=0.03)
    add(buf, slide2, 0.33, 0.80)
    whirr2 = saw_blip(0.20, 220.0, 360.0, f_tau=0.12, attack=0.03, decay=0.09, hold=0.04,
                      detune_cents=(-4.0, 5.0), lp=3000.0)
    add(buf, whirr2, 0.33, 0.34)
    # lock-in clunk @ 0.55
    add(buf, sine_blip(0.20, 138.0, 60.0, f_tau=0.035, attack=0.001, decay=0.042, drive=1.9), 0.55, 0.32)
    add(buf, noise_burst(0.14, rng, bp=(1300.0, 0.8), attack=0.0008, decay=0.020), 0.55, 0.72)
    add(buf, noise_burst(0.014, rng, hp=2800.0, attack=0.0002, decay=0.002), 0.55, 0.42)
    clank = fm_partials(0.28, [(622.0, 0.055, 0.9, 2.37), (934.0, 0.038, 0.55, 1.83),
                               (1410.0, 0.025, 0.30, 2.11), (2110.0, 0.018, 0.18, 2.41)], rng)
    add(buf, clank, 0.552, 0.38)
    # charge-up whine @ 0.57
    whine = fm_blip(0.15, 300.0, 890.0, f_tau=0.07, ratio=1.0, index=0.8, index_tau=0.10,
                    attack=0.02, decay=0.06)
    add(buf, whine, 0.56, 0.22)
    add(buf, fm_bell(A6, 0.08, ratio=2.0, index=1.4, decay=0.03, index_tau=0.02, pure=0.5), 0.62, 0.10)
    reverb_add(buf, buf.copy(), "room", 0.13)
    return finish(buf, -2.5, fade_out=0.03)


def snd_reload_done() -> np.ndarray:
    """Latch snap + rising glass confirmation (D6 -> A6 -> D7)."""
    dur = 0.36
    rng = rng_for("reload_done")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.012, rng, hp=3000.0, attack=0.0002, decay=0.002), 0.0, 0.30)
    add(buf, sine_blip(0.12, 165.0, 85.0, f_tau=0.028, attack=0.001, decay=0.028, drive=1.5), 0.0, 0.42)
    clank = fm_partials(0.16, [(820.0, 0.030, 0.8, 2.37), (1230.0, 0.022, 0.5, 1.83)], rng)
    add(buf, clank, 0.0, 0.10)
    add(buf, fm_bell(D6, 0.22, ratio=2.0, index=2.4, decay=0.075, index_tau=0.045), 0.012, 0.34)
    add(buf, fm_bell(A6, 0.26, ratio=1.5, index=2.0, decay=0.10, index_tau=0.05), 0.085, 0.34)
    add(buf, fm_bell(D7, 0.18, ratio=2.0, index=1.6, decay=0.07, index_tau=0.04), 0.16, 0.14)
    add(buf, sine_blip(0.16, D3, D3, f_tau=1.0, attack=0.004, decay=0.07), 0.0, 0.20)
    reverb_add(buf, buf.copy(), "hall", 0.13)
    return finish(buf, -3.5, fade_out=0.03)


def snd_hit() -> np.ndarray:
    """Crisp hit-marker tick: glass ping + tiny crunch (sits above gunfire)."""
    dur = 0.10
    rng = rng_for("hit")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.008, rng, hp=3800.0, attack=0.0002, decay=0.0014), 0.0, 0.48)
    add(buf, fm_bell(A6, 0.09, ratio=2.0, index=2.8, decay=0.020, index_tau=0.012, pure=0.35), 0.0, 0.55)
    add(buf, fm_bell(2637.0, 0.06, ratio=1.5, index=1.8, decay=0.013, index_tau=0.008, pure=0.5), 0.0, 0.26)
    add(buf, fm_bell(3520.0, 0.04, ratio=2.0, index=1.3, decay=0.008, index_tau=0.006, pure=0.5), 0.0, 0.12)
    add(buf, sine_blip(0.06, 480.0, 250.0, f_tau=0.012, attack=0.0006, decay=0.018, drive=1.4), 0.0, 0.30)
    add(buf, noise_burst(0.06, rng, bp=(1800.0, 0.8), attack=0.0005, decay=0.014), 0.0, 0.42)
    reverb_add(buf, buf.copy(), "room", 0.09)
    return finish(buf, -2.5, fade_out=0.012)


def snd_headshot() -> np.ndarray:
    """Brighter metallic ding + crunch + sub punch + sparkle."""
    dur = 0.32
    rng = rng_for("headshot")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.010, rng, hp=3000.0, attack=0.0002, decay=0.0016), 0.0, 0.40)
    add(buf, fm_bell(A6, 0.30, ratio=2.0, index=3.6, decay=0.065, index_tau=0.035, pure=0.25), 0.0, 0.50)
    add(buf, fm_bell(2637.0, 0.20, ratio=1.5, index=2.4, decay=0.045, index_tau=0.025, pure=0.4), 0.0, 0.28)
    add(buf, fm_bell(D7, 0.26, ratio=2.0, index=2.6, decay=0.09, index_tau=0.04, pure=0.35), 0.050, 0.26)
    add(buf, noise_burst(0.10, rng, bp=(1300.0, 0.9), attack=0.0006, decay=0.020), 0.0, 0.38)
    add(buf, sine_blip(0.16, 190.0, 70.0, f_tau=0.03, attack=0.001, decay=0.045, drive=2.0), 0.0, 0.45)
    add(buf, noise_burst(0.22, rng, hp=5500.0, attack=0.010, decay=0.055), 0.01, 0.05)
    reverb_add(buf, buf.copy(), "hall", 0.15)
    return finish(buf, -2.5, fade_out=0.025)


def snd_kill() -> np.ndarray:
    """Hostile destroyed: crunchy burst + sub thump + power-down + reward chime."""
    dur = 0.52
    rng = rng_for("kill")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.014, rng, hp=2400.0, attack=0.0002, decay=0.002), 0.0, 0.60)
    crunch = noise_burst(0.44, rng, bp=(700.0, 0.6), attack=0.0012, decay=0.075, drive=1.6)
    add(buf, crunch, 0.0, 0.95)
    add(buf, noise_burst(0.30, rng, bp=(1900.0, 0.8), attack=0.001, decay=0.05, drive=1.4), 0.0, 0.38, tail=0.06)
    add(buf, sine_blip(0.45, 135.0, 44.0, f_tau=0.045, attack=0.0015, decay=0.11, drive=2.2), 0.0, 0.70)
    pd = saw_blip(0.36, 520.0, 130.0, f_tau=0.09, attack=0.003, decay=0.15, drive=1.5,
                  detune_cents=(-5.0, 6.0), lp=1900.0)
    add(buf, pd, 0.0, 0.46)
    add(buf, fm_bell(D6, 0.30, ratio=2.0, index=2.2, decay=0.11, index_tau=0.05), 0.03, 0.27, tail=0.06)
    add(buf, fm_bell(A6, 0.30, ratio=1.5, index=2.0, decay=0.13, index_tau=0.05), 0.09, 0.20, tail=0.06)
    add(buf, spark_noise(0.36, rng, rate=380.0, hp=2400.0, lp=7200.0, attack=0.004, decay=0.10), 0.03, 0.28)
    reverb_add(buf, buf.copy(), "hall", 0.18)
    return finish(buf, -2.0, fade_out=0.03)


def snd_hurt() -> np.ndarray:
    """Player damage: dissonant detuned stab + sub hit + shield static."""
    dur = 0.42
    rng = rng_for("hurt")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.014, rng, hp=2000.0, attack=0.0002, decay=0.002), 0.0, 0.48)
    t = taxis(0.42)
    n = len(t)
    stab = np.zeros(n)
    for i, f in enumerate((233.08, 311.13, 329.63, 466.16)):  # Bb3 + Eb4 + E4 + Bb4 = minor-2nd grind
        ff = f * (1.0 - 0.18 * (1.0 - np.exp(-t / 0.09)))
        stab += saw_blep(ff, n, phase0=0.17 * i)
    stab /= 4.0
    stab = filter_fft(stab, "lp", 3200.0, 0.9)
    stab = filter_fft(stab, "hp", 180.0, 0.7)
    add(buf, saturate(stab, 2.8) * exp_env(t, 0.002, 0.10), 0.0, 1.15)
    add(buf, sine_blip(0.34, 125.0, 48.0, f_tau=0.04, attack=0.0015, decay=0.085, drive=2.2), 0.0, 0.62)
    add(buf, spark_noise(0.30, rng, rate=520.0, hp=1800.0, lp=5200.0, attack=0.002, decay=0.10), 0.004, 0.62)
    growl = saw_blip(0.30, 96.0, 68.0, f_tau=0.10, attack=0.004, decay=0.12, drive=1.8,
                     detune_cents=(-9.0, 7.0), lp=520.0)
    add(buf, growl, 0.0, 0.34)
    reverb_add(buf, buf.copy(), "hall", 0.14)
    return finish(buf, -2.0, fade_out=0.03)


def snd_shield_break() -> np.ndarray:
    """Energy shield collapse: glass shards, electric zap, descending sub, depower tone."""
    dur = 0.85
    rng = rng_for("shield_break")
    buf = np.zeros(nsamp(dur))
    shards = [(3100.0, 0.000, 0.05, 0.60), (4100.0, 0.012, 0.04, 0.50), (2700.0, 0.030, 0.06, 0.55),
              (5230.0, 0.045, 0.035, 0.41), (6250.0, 0.070, 0.03, 0.31), (3450.0, 0.095, 0.08, 0.46),
              (7400.0, 0.110, 0.025, 0.22)]
    for i, (f, at, d, g) in enumerate(shards):
        add(buf, fm_bell(f, 0.22, ratio=1.41 + 0.37 * (i % 3), index=2.0, decay=d,
                         index_tau=0.025, pure=0.45), at, g, tail=0.04)
    add(buf, noise_burst(0.30, rng, hp=3500.0, attack=0.001, decay=0.055), 0.0, 0.95)
    add(buf, spark_noise(0.36, rng, rate=620.0, hp=2000.0, lp=6800.0, attack=0.002, decay=0.11), 0.01, 0.62)
    zap = fm_blip(0.26, 1600.0, 180.0, f_tau=0.06, ratio=1.5, index=3.0, index_tau=0.05,
                  attack=0.001, decay=0.06, drive=2.2)
    add(buf, zap, 0.0, 0.85)
    add(buf, sine_blip(0.80, 160.0, 42.0, f_tau=0.08, attack=0.0015, decay=0.17, drive=2.4), 0.0, 0.46)
    add(buf, noise_burst(0.78, rng, hp=30.0, lp=180.0, attack=0.012, decay=0.20, drive=1.4), 0.01, 0.20)
    dep = saw_blip(0.70, 320.0, 85.0, f_tau=0.15, attack=0.004, decay=0.25, drive=1.6,
                   detune_cents=(-6.0, 6.0), lp=2400.0)
    add(buf, dep, 0.03, 0.38, tail=0.10)
    reverb_add(buf, buf.copy(), "hall", 0.26)
    return finish(buf, -2.0, fade_out=0.04)


def snd_dash() -> np.ndarray:
    """Quick thruster whoosh: airy sweep + soft push + thrust tone."""
    dur = 0.38
    rng = rng_for("dash")
    buf = np.zeros(nsamp(dur))
    t = taxis(dur)
    # whoosh: 420 -> 2100 -> 500 Hz, rising then falling
    env = exp_env(t, 0.035, 0.095, hold=0.055)
    whoosh = sweep_band_noise(dur, rng, [(0.0, 420.0), (0.10, 2100.0), (0.22, 1500.0), (0.38, 500.0)],
                              width_oct=0.9, q=1.3, bands=10, env=env)
    add(buf, whoosh, 0.0, 0.75)
    add(buf, noise_burst(0.36, rng, hp=5000.0, attack=0.030, decay=0.085), 0.0, 0.10)
    # soft launch push + thrust tone
    add(buf, noise_burst(0.12, rng, hp=60.0, lp=300.0, attack=0.006, decay=0.045), 0.0, 0.42)
    f_t = curve(t, [(0.0, 170.0), (0.09, 330.0), (0.24, 170.0), (0.38, 140.0)], "log")
    thrust = np.sin(TWO_PI * np.cumsum(f_t) / SR) * exp_env(t, 0.018, 0.09, hold=0.02)
    add(buf, thrust, 0.0, 0.22)
    reverb_add(buf, buf.copy(), "room", 0.18)
    return finish(buf, -3.0, fade_out=0.03)


def snd_pickup() -> np.ndarray:
    """Reward chime: D6 -> A6 -> D7 glass bells with a warm sub."""
    dur = 0.48
    rng = rng_for("pickup")
    buf = np.zeros(nsamp(dur))
    add(buf, fm_bell(D6, 0.44, ratio=2.0, index=2.4, decay=0.11, index_tau=0.05), 0.0, 0.45)
    add(buf, fm_bell(A6, 0.40, ratio=1.5, index=2.2, decay=0.14, index_tau=0.055), 0.065, 0.42)
    add(buf, fm_bell(D7, 0.30, ratio=2.0, index=1.8, decay=0.11, index_tau=0.04), 0.13, 0.18)
    add(buf, sine_blip(0.24, D3, D3, f_tau=1.0, attack=0.004, decay=0.09), 0.0, 0.22)
    add(buf, noise_burst(0.30, rng, hp=6000.0, attack=0.03, decay=0.10), 0.01, 0.05)
    reverb_add(buf, buf.copy(), "hall", 0.26)
    return finish(buf, -2.5, fade_out=0.04)


def snd_enemy_shoot() -> np.ndarray:
    """Hostile energy bolt: lower, buzzier, meaner than the player's pulse carbine."""
    dur = 0.30
    rng = rng_for("enemy_shoot")
    buf = np.zeros(nsamp(dur))
    t = taxis(dur)
    n = len(t)
    add(buf, noise_burst(0.012, rng, hp=2400.0, attack=0.0002, decay=0.002), 0.0, 0.45)
    # buzzy saw/square zap
    f = 320.0 + (1100.0 - 320.0) * np.exp(-t / 0.055)
    buzz = 0.65 * saw_blep(f, n, 0.0) + 0.35 * square_blep(f * 0.75, n, 0.13)
    buzz = filter_fft(buzz, "lp", 4600.0, 0.8)
    buzz = filter_fft(buzz, "hp", 190.0, 0.7)
    add(buf, saturate(buzz, 2.8) * exp_env(t, 0.0015, 0.075), 0.0, 1.05)
    # higher saw bite
    f2 = 380.0 + (1500.0 - 380.0) * np.exp(-t / 0.045)
    bite = saw_blep(f2, n, 0.21)
    bite = filter_fft(bite, "lp", 5200.0, 0.8)
    add(buf, saturate(bite, 1.8) * exp_env(t, 0.0012, 0.045), 0.0, 0.95, tail=0.03)
    add(buf, fm_blip(0.22, 900.0, 260.0, f_tau=0.05, ratio=1.5, index=3.0, index_tau=0.05,
                     attack=0.001, decay=0.06, drive=1.8), 0.0, 0.55)
    add(buf, sine_blip(0.20, 130.0, 52.0, f_tau=0.04, attack=0.0012, decay=0.06, drive=2.0), 0.0, 0.34)
    add(buf, noise_burst(0.16, rng, bp=(1200.0, 0.8), attack=0.0008, decay=0.045), 0.0, 0.95)
    add(buf, fm_bell(360.0, 0.20, ratio=2.37, index=1.8, decay=0.08, index_tau=0.04, pure=0.4), 0.015, 0.26)
    reverb_add(buf, buf.copy(), "hall", 0.15)
    return finish(buf, -2.5, fade_out=0.022)


# ===========================================================================
# One-shot recipes — hostile heavies and stingers
# ===========================================================================
def chord_saw(notes, dur: float, detune=(-8.0, 0.0, 8.0), lp: float = 900.0,
              q: float = 0.75, attack: float = 0.02, hold: float = 0.2,
              decay: float = 0.4, open: float = 0.0,
              env: np.ndarray | None = None) -> np.ndarray:
    """Saw-stack chord with optional filter 'opening' (brass-like bloom)."""
    n = nsamp(dur)
    t = taxis(dur)
    raw = np.zeros(n)
    for i, f in enumerate(notes):
        raw += saw_stack(f, n, detune, phase_base=0.173 * i + 0.05 * (i % 2))
    raw /= max(len(notes), 1)
    base = filter_fft(raw, "lp", lp, q)
    if open > 0.0:
        hi = filter_fft(raw, "lp", lp * (1.0 + open), q)
        m = np.clip(t / max(attack * 2.5, 0.03), 0.0, 1.0)
        base = base * (1.0 - m) + hi * m
    if env is None:
        env = exp_env(t, attack, decay, hold)
    return base * env


def snd_slam() -> np.ndarray:
    """Ground slam (brute / boss): huge descending sub + low noise impact + metal clang."""
    dur = 0.95
    rng = rng_for("slam")
    buf = np.zeros(nsamp(dur))
    add(buf, noise_burst(0.018, rng, hp=1800.0, attack=0.0003, decay=0.003), 0.0, 0.55)
    add(buf, sine_blip(0.90, 110.0, 33.0, f_tau=0.075, attack=0.002, decay=0.20, drive=2.4), 0.0, 0.66)
    add(buf, sine_blip(0.60, 58.0, 42.0, f_tau=0.10, attack=0.004, decay=0.18, drive=1.5), 0.0, 0.28)
    add(buf, noise_burst(0.72, rng, hp=70.0, lp=2400.0, attack=0.002, decay=0.07, drive=2.0), 0.0, 1.25)
    add(buf, noise_burst(0.36, rng, bp=(1500.0, 0.7), attack=0.001, decay=0.045, drive=1.4), 0.0, 0.85, tail=0.06)
    clang = fm_partials(0.70, [(233.0, 0.22, 0.22, 2.37), (367.0, 0.16, 0.18, 1.83),
                               (571.0, 0.11, 0.14, 2.11), (842.0, 0.07, 0.10, 2.63),
                               (1210.0, 0.05, 0.07, 2.41)], rng)
    add(buf, filter_fft(clang, "lp", 3800.0, 0.7), 0.004, 1.35, tail=0.12)
    add(buf, noise_burst(0.85, rng, hp=40.0, lp=320.0, attack=0.02, decay=0.28, drive=1.3), 0.02, 0.40)
    reverb_add(buf, buf.copy(), "hall", 0.27)
    return finish(buf, -2.0, fade_out=0.05)


def snd_boss_roar() -> np.ndarray:
    """WARDEN overseer roar: sub rumble + formant-moving saw growl + turbulent noise + metal shriek."""
    dur = 2.60
    rng = rng_for("boss_roar")
    n = nsamp(dur)
    t = taxis(dur)
    buf = np.zeros(n)
    env_dry = exp_env(t, 0.10, 0.42, hold=1.25)

    # 1) sub rumble with slow wobble + fast flutter
    f_sub = curve(t, [(0.0, 46.0), (0.35, 60.0), (1.30, 52.0), (2.30, 34.0)], "log")
    sub = saturate(np.sin(TWO_PI * np.cumsum(f_sub) / SR), 1.5)
    sub *= (0.82 + 0.18 * np.sin(TWO_PI * 13.0 * t + 0.4)) * env_dry
    add(buf, sub, 0.0, 0.30, tail=0.15)

    # 2) growl: detuned saw stack pushed through a moving formant bank
    f_gl = curve(t, [(0.0, 52.0), (0.30, 74.0), (1.20, 62.0), (2.30, 40.0)], "log")
    gl = (0.62 * saw_stack(0.0, n, (-9.0, 0.0, 8.0), 0.1, f_curve=f_gl)
          + 0.42 * saw_stack(0.0, n, (-5.0, 5.0), 0.4, f_curve=f_gl * 1.5)
          + 0.40 * saw_stack(0.0, n, (-4.0, 4.0), 0.7, f_curve=f_gl * 2.0)
          + 0.26 * saw_stack(0.0, n, (-3.0, 3.0), 0.9, f_curve=f_gl * 3.0))
    gl = filter_fft(gl, "hp", 150.0, 0.7)
    lc = np.log2(curve(t, [(0.0, 320.0), (0.32, 1300.0), (0.80, 1000.0), (1.30, 560.0), (2.30, 340.0)], "log"))
    bands = np.geomspace(160.0, 3600.0, 10)
    weights = np.exp(-0.5 * ((np.log2(bands)[:, None] - lc[None, :]) / 0.90) ** 2)
    weights /= np.maximum(weights.sum(axis=0, keepdims=True), 1e-9)
    nfft = 1 << int(math.ceil(math.log2(n + 24000)))
    freqs = np.fft.rfftfreq(nfft, 1.0 / SR)
    X = np.fft.rfft(gl, nfft)
    growl = np.zeros(n)
    for k, c in enumerate(bands):
        H = _biquad_H("bp", float(c), 1.7, 0.0, freqs)
        growl += np.fft.irfft(X * H, nfft)[:n] * weights[k]
    growl *= (0.78 + 0.22 * np.sin(TWO_PI * 27.0 * t + 0.9)) * env_dry
    add(buf, saturate(growl, 1.25), 0.0, 1.25, tail=0.15)

    # 3) FM grind (mid growl)
    grind = fm_blip(2.30, 84.0, 60.0, f_tau=0.9, ratio=1.48, index=4.5, index_tau=0.9,
                    attack=0.10, decay=0.9, hold=0.5, drive=1.8)
    grind = filter_fft(grind, "bp", 500.0, 0.8)
    add(buf, grind, 0.0, 0.55, tail=0.15)

    # 4) turbulent noise roar (swept band)
    env_noise = exp_env(t, 0.12, 0.42, hold=0.95)
    roar = sweep_band_noise(dur, rng, [(0.0, 260.0), (0.40, 850.0), (1.20, 620.0), (2.30, 350.0)],
                            width_oct=1.1, q=1.1, bands=10, env=env_noise)
    roar *= 0.70 + 0.30 * np.sin(TWO_PI * 15.0 * t + 0.2) * np.sin(TWO_PI * 3.7 * t)
    add(buf, roar, 0.0, 0.85, tail=0.15)
    # 4b) high breath / rasp layer (keeps the roar from turning into pure sub)
    env_hi = exp_env(t, 0.16, 0.40, hold=0.85)
    hi_rasp = sweep_band_noise(dur, rng, [(0.0, 1200.0), (0.40, 3000.0), (1.20, 2200.0), (2.30, 1400.0)],
                               width_oct=0.9, q=1.2, bands=8, env=env_hi)
    add(buf, hi_rasp, 0.0, 0.30, tail=0.15)

    # 5) bowed metallic shriek partials (inharmonic, pitch bent)
    env_sc = exp_env(t, 0.18, 0.35, hold=0.55)
    bend = 1.0 + 0.11 * np.exp(-((t - 0.45) / 0.35) ** 2)
    for i, (f, a) in enumerate([(392.0, 0.26), (588.0, 0.21), (880.0, 0.16), (1320.0, 0.10),
                                (1760.0, 0.06), (2340.0, 0.04)]):
        ph = np.cumsum(f * bend * (1.0 + 0.004 * np.sin(TWO_PI * (6.0 + i) * t))) / SR
        part = np.sin(TWO_PI * ph + 1.2 * np.sin(TWO_PI * 1.58 * ph)) * env_sc
        add(buf, part, 0.0, a, tail=0.15)

    # 6) distant alarm-like gliss
    f_al = curve(t, [(0.0, 740.0), (0.30, 740.0), (1.10, 520.0), (2.00, 480.0)], "log")
    ph_al = np.cumsum(f_al) / SR
    al = np.sin(TWO_PI * ph_al + 0.8 * np.sin(TWO_PI * 2.0 * ph_al))
    al *= np.clip(t / 0.18, 0.0, 1.0) * np.where(t < 1.15, 1.0, np.exp(-(t - 1.15) / 0.35))
    add(buf, al, 0.0, 0.11, tail=0.15)

    reverb_add(buf, buf.copy(), "void", 0.30)
    return finish(buf, -2.5, fade_out=0.12, hp=24.0)


def snd_boss_phase() -> np.ndarray:
    """Phase-change stinger: 0.86 s riser -> tritone alarm + sub impact -> dark chord + depower pings."""
    dur = 2.40
    rng = rng_for("boss_phase")
    n = nsamp(dur)
    t = taxis(dur)
    buf = np.zeros(n)
    hit_at = 0.86

    # --- riser 0 .. 0.86 s
    r_dur = hit_at
    tr = taxis(r_dur)
    env_r = (tr / r_dur) ** 2.2 * (1.0 - np.clip((tr - (r_dur - 0.03)) / 0.03, 0.0, 1.0))
    riser = sweep_band_noise(r_dur, rng, [(0.0, 180.0), (r_dur, 3400.0)], width_oct=0.8, q=1.6,
                             bands=11, env=env_r)
    add(buf, riser, 0.0, 0.60, tail=0.03)
    nfr = len(tr)
    fr = curve(tr, [(0.0, D3), (r_dur, D5)], "log")
    tone = np.zeros(nfr)
    for i, c in enumerate((-6.0, 0.0, 6.0)):
        tone += saw_blep(fr * (2.0 ** (c / 1200.0)), nfr, phase0=0.13 * i)
    tone = filter_fft(tone / 3.0, "lp", 1800.0, 0.8)
    trem = 0.65 + 0.35 * np.sin(TWO_PI * np.cumsum(8.0 + 16.0 * tr / r_dur) / SR)
    add(buf, saturate(tone, 1.4) * env_r * trem, 0.0, 0.46, tail=0.03)
    fsub_r = curve(tr, [(0.0, D2), (r_dur, D3)], "log")
    sub_r = np.sin(TWO_PI * np.cumsum(fsub_r) / SR) * (tr / r_dur) ** 1.6
    add(buf, sub_r, 0.0, 0.20, tail=0.03)

    # --- impact @ 0.86 s
    add(buf, noise_burst(0.018, rng, hp=1500.0, attack=0.0003, decay=0.003), hit_at, 0.35)
    add(buf, sine_blip(0.95, 115.0, 36.0, f_tau=0.07, attack=0.002, decay=0.24, drive=2.4), hit_at, 0.60)
    add(buf, noise_burst(0.60, rng, hp=90.0, lp=3800.0, attack=0.001, decay=0.10, drive=1.8), hit_at, 0.85)
    clang = fm_partials(0.70, [(310.0, 0.20, 0.20, 2.37), (466.0, 0.15, 0.17, 1.83),
                               (698.0, 0.11, 0.14, 2.11), (1046.0, 0.08, 0.10, 2.63)], rng)
    add(buf, clang, hit_at + 0.005, 0.75, tail=0.14)
    # tritone alarm stab: D5 + G#5
    for i, f in enumerate((D5, 830.61)):
        stab = saw_blip(0.40, f, f, f_tau=1.0, attack=0.004, decay=0.12, hold=0.10, drive=1.8,
                        detune_cents=(-6.0, 0.0, 6.0), lp=2600.0)
        add(buf, stab, hit_at, 0.42, tail=0.10)
    # dark Dm + tritone chord
    dark = chord_saw([D2, A2, D3, Eb3, Bb3], 1.50, detune=(-9.0, 0.0, 9.0), lp=1300.0,
                     attack=0.05, hold=0.30, decay=0.45, open=2.4)
    add(buf, dark, hit_at + 0.04, 0.52, tail=0.18)
    # power-down sub sweep
    add(buf, sine_blip(1.50, 95.0, 42.0, f_tau=0.50, attack=0.04, decay=0.60, hold=0.10, drive=1.8),
        hit_at + 0.06, 0.30, tail=0.2)
    # descending system pings (A5 -> D5)
    add(buf, fm_bell(A5, 0.9, ratio=2.0, index=2.2, decay=0.26, index_tau=0.08), 1.10, 0.18, tail=0.2)
    add(buf, fm_bell(D5, 1.0, ratio=2.0, index=2.0, decay=0.34, index_tau=0.10), 1.50, 0.18, tail=0.25)
    reverb_add(buf, buf.copy(), "void", 0.26)
    return finish(buf, -2.5, fade_out=0.08, hp=24.0)


def snd_wave_start() -> np.ndarray:
    """'Incursion inbound': Dm -> Bb -> C saw stabs, riser, sub impact with Dm/A6 ring."""
    dur = 1.50
    rng = rng_for("wave_start")
    n = nsamp(dur)
    t = taxis(dur)
    buf = np.zeros(n)
    add(buf, chord_saw([D2, A2], 1.45, lp=420.0, attack=0.18, hold=0.35, decay=0.55,
                       detune=(-9.0, 0.0, 9.0)), 0.0, 0.13, tail=0.2)
    stabs = [(0.05, [D4, F4, A4]), (0.34, [Bb3, D4, F4]), (0.63, [C4, E4, G4])]
    for at, notes in stabs:
        ch = chord_saw(notes, 0.46, detune=(-8.0, 0.0, 8.0), lp=1000.0, attack=0.008,
                       hold=0.05, decay=0.16, open=2.4)
        add(buf, ch, at, 1.35, tail=0.09)
        add(buf, fm_bell(notes[-1] * 2.0, 0.34, ratio=2.0, index=1.8, decay=0.12, index_tau=0.06),
            at, 0.18, tail=0.08)
    # riser 0.30 -> 0.92
    r_dur = 0.62
    tr = taxis(r_dur)
    env_r = (tr / r_dur) ** 2.0 * (1.0 - np.clip((tr - (r_dur - 0.03)) / 0.03, 0.0, 1.0))
    riser = sweep_band_noise(r_dur, rng, [(0.0, 280.0), (r_dur, 3600.0)], width_oct=0.8, q=1.6,
                             bands=10, env=env_r)
    add(buf, riser, 0.30, 0.80, tail=0.03)
    fsub = curve(t, [(0.0, 55.0), (0.92, D2), (1.5, 55.0)], "log")
    sub = np.sin(TWO_PI * np.cumsum(fsub) / SR) * np.clip(t / 0.25, 0.0, 1.0) * \
        np.where(t < 0.92, 1.0, np.exp(-(t - 0.92) / 0.22))
    add(buf, sub, 0.0, 0.12)
    # impact @ 0.92
    hit_at = 0.92
    add(buf, noise_burst(0.016, rng, hp=1500.0, attack=0.0003, decay=0.0025), hit_at, 0.35)
    add(buf, sine_blip(0.55, 105.0, 38.0, f_tau=0.06, attack=0.002, decay=0.16, drive=2.2), hit_at, 0.48)
    add(buf, noise_burst(0.44, rng, hp=120.0, lp=4200.0, attack=0.001, decay=0.07, drive=1.6), hit_at, 0.90)
    add(buf, chord_saw([D3, A3, D4, A4], 0.56, detune=(-7.0, 0.0, 7.0), lp=1400.0, attack=0.008,
                       hold=0.06, decay=0.18, open=2.0), hit_at, 0.88, tail=0.10)
    add(buf, fm_bell(A6, 0.50, ratio=2.0, index=2.4, decay=0.22, index_tau=0.08), hit_at + 0.01, 0.28, tail=0.12)
    add(buf, fm_bell(D7, 0.40, ratio=1.5, index=1.8, decay=0.18, index_tau=0.06), hit_at + 0.09, 0.18, tail=0.10)
    reverb_add(buf, buf.copy(), "hall", 0.24)
    return finish(buf, -2.5, fade_out=0.06)


def snd_wave_clear() -> np.ndarray:
    """Relief stinger: warm Dm9 pad + rising glass arpeggio D5-F5-A5-D6-A6."""
    dur = 1.80
    rng = rng_for("wave_clear")
    buf = np.zeros(nsamp(dur))
    add(buf, chord_saw([D3, A3, D4, F4], 1.70, detune=(-7.0, 0.0, 7.0), lp=900.0,
                       attack=0.18, hold=0.35, decay=0.55), 0.0, 0.48, tail=0.25)
    add(buf, sine_blip(0.70, 110.0, 60.0, f_tau=0.12, attack=0.005, decay=0.09, drive=1.4), 0.0, 0.40)
    t_wc = taxis(dur)
    bed_env = exp_env(t_wc, 0.22, 0.55, hold=0.40)
    bed = (np.sin(TWO_PI * D2 * t_wc) * 0.50 + np.sin(TWO_PI * A2 * t_wc + 0.4) * 0.35
           + np.sin(TWO_PI * D3 * t_wc + 0.9) * 0.30 + np.sin(TWO_PI * F3 * t_wc + 1.3) * 0.22) * bed_env
    add(buf, bed, 0.0, 0.26, tail=0.3)
    bells = [(0.00, D4, 0.42, 0.30), (0.07, A4, 0.38, 0.28),
             (0.02, D5, 0.36, 0.32), (0.16, F5, 0.32, 0.28), (0.30, A5, 0.36, 0.32),
             (0.44, D6, 0.36, 0.32), (0.60, A6, 0.34, 0.24), (0.92, D6, 0.30, 0.12),
             (1.04, A6, 0.28, 0.10)]
    for at, f, d, g in bells:
        add(buf, fm_bell(f, 0.70, ratio=2.0, index=2.2, decay=d, index_tau=0.07), at, g, tail=0.20)
    add(buf, noise_burst(1.20, rng, hp=6000.0, attack=0.30, decay=0.45), 0.10, 0.05)
    reverb_add(buf, buf.copy(), "hall", 0.30)
    return finish(buf, -3.0, fade_out=0.07)


def snd_victory() -> np.ndarray:
    """Victory fanfare: Dm -> Bb -> F -> C -> D major, brass saws, lead line, impacts, bells."""
    dur = 3.60
    rng = rng_for("victory")
    n = nsamp(dur)
    t = taxis(dur)
    buf = np.zeros(n)
    chords = [
        (0.00, 0.92, [D3, A3, D4, F4], 0.42),
        (0.55, 0.92, [Bb2, F3, Bb3, D4], 0.42),
        (1.10, 0.92, [F2, C3, F3, A3, C4], 0.44),
        (1.65, 0.92, [C3, G3, C4, E4, G4], 0.42),
        (2.20, 1.40, [D2, A2, D3, Fsharp3, A3, D4, Fsharp4, A4], 0.54),
    ]
    for at, d, notes, g in chords:
        final = at > 2.1
        ch = chord_saw(notes, d, detune=(-8.0, 0.0, 8.0), lp=1400.0, attack=0.022,
                       hold=0.38 if final else 0.24, decay=0.42 if final else 0.24, open=3.0)
        add(buf, ch, at, g, tail=0.22 if final else 0.12)
        add(buf, sine_blip(0.55, notes[0], notes[0], f_tau=1.0, attack=0.010, decay=0.18, hold=0.06, drive=1.6),
            at, 0.20)
        add(buf, sine_blip(0.50, 105.0, 40.0, f_tau=0.055, attack=0.002, decay=0.16, drive=2.2),
            at, 0.64 if final else 0.44)
        add(buf, noise_burst(0.30, rng, hp=90.0, lp=3200.0, attack=0.0015, decay=0.045, drive=1.5),
            at, 0.54 if final else 0.38)
    # heroic lead line: A4 -> D5 -> A5 -> G5 -> D6
    leads = [(0.00, 0.48, A4), (0.55, 0.48, D5), (1.10, 0.48, A5), (1.65, 0.48, G5), (2.20, 0.95, D6)]
    for at, d, f in leads:
        lead = saw_blip(d, f, f, f_tau=1.0, attack=0.022, decay=0.20, hold=max(d - 0.26, 0.05),
                        drive=1.3, detune_cents=(-5.0, 0.0, 5.0), lp=3600.0)
        add(buf, lead, at, 0.38, tail=0.08)
        low = saw_blip(d, f * 0.5, f * 0.5, f_tau=1.0, attack=0.025, decay=0.18,
                       hold=max(d - 0.28, 0.04), drive=1.1, detune_cents=(-4.0, 4.0), lp=1400.0)
        add(buf, low, at, 0.20, tail=0.08)
        add(buf, fm_bell(f * 2.0, 0.50, ratio=2.0, index=1.8, decay=0.20, index_tau=0.06), at, 0.11, tail=0.12)
    # snare-ish off-beat pulse
    for at in (0.275, 0.825, 1.375, 1.925, 2.475, 2.75, 3.025):
        g = 0.16 if at < 2.2 else 0.12 * max(0.3, 1.0 - (at - 2.2) / 1.2)
        add(buf, noise_burst(0.16, rng, hp=1400.0, lp=6500.0, attack=0.002, decay=0.045), at, g)
    # riser into final chord
    r_dur = 0.48
    tr = taxis(r_dur)
    env_r = (tr / r_dur) ** 2.0 * (1.0 - np.clip((tr - (r_dur - 0.025)) / 0.025, 0.0, 1.0))
    riser = sweep_band_noise(r_dur, rng, [(0.0, 400.0), (r_dur, 4200.0)], width_oct=0.8, q=1.5,
                             bands=10, env=env_r)
    add(buf, riser, 1.72, 0.42, tail=0.03)
    # final ascending bells D6 F#6 A6 D7 A6
    for at, f, g in [(2.20, D6, 0.28), (2.44, Fsharp6, 0.25), (2.68, A6, 0.25), (2.92, D7, 0.21), (3.14, A6, 0.15)]:
        add(buf, fm_bell(f, 0.46, ratio=2.0, index=2.2, decay=0.28, index_tau=0.08), at, g, tail=0.14)
    # high shimmer pad on the final D major
    add(buf, chord_saw([D5, A5, D6], 1.35, detune=(-6.0, 0.0, 6.0), lp=3200.0,
                       attack=0.20, hold=0.35, decay=0.5), 2.20, 0.15, tail=0.25)
    add(buf, noise_burst(1.20, rng, hp=5000.0, attack=0.25, decay=0.50), 2.20, 0.04, tail=0.3)
    reverb_add(buf, buf.copy(), "void", 0.34)
    return finish(buf, -2.5, fade_out=0.16, hp=24.0)


def snd_gameover() -> np.ndarray:
    """Defeat: Dm -> C -> Bb -> A descent, dark brass saws, tolling metal bells, wind, lament line."""
    dur = 3.80
    rng = rng_for("gameover")
    n = nsamp(dur)
    t = taxis(dur)
    buf = np.zeros(n)
    prog = [
        (0.00, 1.05, [D2, A2, D3, F3, A3], D2, 0.50),
        (0.85, 1.05, [C2, G2, C3, E3, G3], C2, 0.46),
        (1.70, 1.05, [Bb1, F2, Bb2, D3, F3], Bb1, 0.48),
        (2.55, 1.25, [A1, E2, A2, Csharp3, E3], A1, 0.50),
    ]
    for at, d, notes, root, g in prog:
        ch = chord_saw(notes, d, detune=(-9.0, 0.0, 9.0), lp=1400.0, attack=0.10, hold=0.30,
                       decay=0.38, open=2.6)
        add(buf, ch, at, g, tail=0.18)
        add(buf, sine_blip(min(d, 1.0), root, root, f_tau=1.0, attack=0.04, decay=0.5, hold=0.32, drive=1.8),
            at, 0.26, tail=0.2)
    # opening hit
    add(buf, sine_blip(0.75, 90.0, 38.0, f_tau=0.07, attack=0.003, decay=0.22, drive=2.2), 0.0, 0.38)
    add(buf, noise_burst(0.40, rng, hp=70.0, lp=1400.0, attack=0.002, decay=0.10, drive=1.5), 0.0, 0.36)
    # tolling dark metal bells
    for at, f, d, g in [(0.12, A2, 0.8, 0.42), (1.82, E3, 0.8, 0.34), (2.62, A2, 0.7, 0.34)]:
        add(buf, fm_bell(f, 2.0, ratio=2.76, index=3.2, decay=d, index_tau=0.22, pure=0.25), at, g, tail=0.35)
        add(buf, fm_bell(f * 2.0, 1.6, ratio=2.76, index=3.4, decay=d * 0.8, index_tau=0.18, pure=0.2),
            at + 0.01, g * 0.34, tail=0.30)
    # lament line: A5 -> G5 -> F5 -> E5
    for at, d, f in [(0.15, 0.70, A5), (0.90, 0.70, G5), (1.75, 0.70, F5), (2.60, 0.95, E5)]:
        lm = saw_blip(d, f, f, f_tau=1.0, attack=0.07, decay=0.26, hold=max(d - 0.32, 0.10),
                      drive=1.1, detune_cents=(-5.0, 0.0, 5.0), lp=2200.0)
        add(buf, lm, at, 0.40, tail=0.18)
        add(buf, sine_blip(d, f * 0.5, f * 0.5, f_tau=1.0, attack=0.10, decay=0.22, hold=max(d - 0.34, 0.08)),
            at, 0.17, tail=0.18)
    # wind bed
    env_w = exp_env(t, 0.50, 1.60, hold=0.80)
    wind = sweep_band_noise(dur, rng, [(0.0, 220.0), (1.2, 680.0), (2.4, 320.0), (3.8, 460.0)],
                            width_oct=1.0, q=1.1, bands=9, env=env_w)
    add(buf, wind, 0.0, 0.26, tail=0.2)
    add(buf, noise_burst(3.40, rng, hp=2500.0, lp=9000.0, attack=0.80, decay=1.40), 0.20, 0.05, tail=0.3)
    # dissonant high drone (D4 vs Eb4), slow swell
    drone_env = np.clip(t / 1.6, 0.0, 1.0) ** 1.5 * np.where(t < 2.6, 1.0, np.exp(-(t - 2.6) / 0.55))
    drone = (np.sin(TWO_PI * D4 * t + 0.32 * np.sin(TWO_PI * 4.3 * t)) +
             np.sin(TWO_PI * (D4 * 1.0595) * t + 0.6)) * 0.5
    add(buf, drone * drone_env, 0.0, 0.15, tail=0.2)
    # low rumble
    add(buf, noise_burst(3.60, rng, hp=30.0, lp=120.0, attack=0.30, decay=1.80), 0.05, 0.10, tail=0.25)
    reverb_add(buf, buf.copy(), "void", 0.36)
    return finish(buf, -2.5, fade_out=0.20, hp=24.0)


def snd_menu_move() -> np.ndarray:
    """UI cursor blip: tiny glass D6/A6 tick, intentionally quiet (peak -9 dBFS)."""
    dur = 0.08
    rng = rng_for("menu_move")
    buf = np.zeros(nsamp(dur))
    add(buf, fm_bell(D6, 0.08, ratio=2.0, index=1.5, decay=0.018, index_tau=0.012, pure=0.5), 0.0, 0.70, tail=0.02)
    add(buf, fm_bell(A6, 0.06, ratio=2.0, index=1.2, decay=0.010, index_tau=0.008, pure=0.5), 0.0, 0.25, tail=0.02)
    add(buf, noise_burst(0.012, rng, hp=5000.0, attack=0.0003, decay=0.002), 0.0, 0.08)
    reverb_add(buf, buf.copy(), "room", 0.12)
    return finish(buf, -9.0, fade_out=0.02)


def snd_menu_confirm() -> np.ndarray:
    """UI confirm: rising A5 -> D6 -> A6 glass arpeggio + soft sub (peak -4.5 dBFS)."""
    dur = 0.32
    rng = rng_for("menu_confirm")
    buf = np.zeros(nsamp(dur))
    add(buf, fm_bell(A5, 0.30, ratio=2.0, index=2.2, decay=0.075, index_tau=0.04), 0.0, 0.42, tail=0.03)
    add(buf, fm_bell(D6, 0.30, ratio=2.0, index=2.4, decay=0.105, index_tau=0.05), 0.065, 0.44, tail=0.03)
    add(buf, fm_bell(A6, 0.26, ratio=1.5, index=1.9, decay=0.09, index_tau=0.04), 0.13, 0.18, tail=0.03)
    add(buf, sine_blip(0.22, D3, D3, f_tau=1.0, attack=0.006, decay=0.08), 0.0, 0.24)
    add(buf, noise_burst(0.22, rng, hp=5500.0, attack=0.03, decay=0.08), 0.01, 0.04)
    reverb_add(buf, buf.copy(), "hall", 0.22)
    return finish(buf, -4.5, fade_out=0.04)


# ===========================================================================
# Ambient loop (12.0 s, STEREO, circular / seamless)
# ===========================================================================
AMB_T = 12.0


def snd_ambient() -> np.ndarray:
    """12 s dark-neon vault drone.  STEREO.

    Seamless by construction: every tonal frequency is an integer multiple of
    1/12 Hz (so each partial completes an integer number of cycles in the
    loop), every LFO uses an integer number of cycles, and all filters plus the
    reverb are circular FFT convolutions.  The wrap from sample N-1 to sample 0
    is therefore just another step of the waveform.
    """
    T = AMB_T
    n = nsamp(T)
    t = np.arange(n, dtype=np.float64) / SR
    L = np.zeros(n)
    R = np.zeros(n)

    def qf(f: float) -> float:
        return round(f * T) / T

    def lfo(cycles: float, phase: float = 0.0, lo: float = 0.0, hi: float = 1.0) -> np.ndarray:
        return lo + (hi - lo) * (0.5 + 0.5 * np.sin(TWO_PI * cycles * t / T + phase))

    # ---- 1) sub drone: D1 + D2, slow 3-cycle breathing, A1 swell -----------
    f_d1 = qf(36.71)                  # 36.75 Hz = 441/12
    f_d2 = round(2.0 * f_d1 * T) / T  # 73.5 Hz
    f_a1 = qf(55.0)                   # 55.0 Hz
    sub = 0.55 * np.sin(TWO_PI * f_d1 * t) + 0.45 * np.sin(TWO_PI * f_d2 * t + 0.7)
    sub = saturate(sub, 1.7)
    sub *= 0.72 + 0.20 * np.sin(TWO_PI * 3 * t / T + 0.4) + 0.08 * np.sin(TWO_PI * 5 * t / T + 1.3)
    fifth = np.sin(TWO_PI * f_a1 * t + 0.2) * (0.5 + 0.5 * np.sin(TWO_PI * 2 * t / T + 1.9))
    sub_bus = sub * 0.17 + fifth * 0.05
    L += sub_bus
    R += sub_bus

    # ---- 2) dark pad: detuned saw chord, slow filter opening, stereo motion --
    pad_notes = [(D2, 0.50), (A2, 0.45), (D3, 0.72), (F3, 0.65), (A3, 0.60), (C4, 0.72),
                 (E4, 0.64), (G4, 0.36), (A4, 0.24)]
    padL = np.zeros(n)
    padR = np.zeros(n)
    for i, (f0, amp) in enumerate(pad_notes):
        for j, (cents, pan0) in enumerate(((-6.0, -0.55), (5.0, 0.55))):
            ff = round(qf(f0 * (2.0 ** (cents / 1200.0))) * T) / T
            sa = saw_blep(ff, n, phase0=0.13 * i + 0.21 * j)
            sb = saw_blep(ff, n, phase0=0.13 * i + 0.21 * j + 0.37)
            w = lfo(1 + (i + j) % 3, phase=0.7 * i + 1.1 * j)
            gl = math.sqrt((1.0 - pan0) * 0.5)
            gr = math.sqrt((1.0 + pan0) * 0.5)
            padL += amp * (sa * (0.55 + 0.45 * (1.0 - w)) + sb * 0.25) * gl
            padR += amp * (sb * (0.55 + 0.45 * w) + sa * 0.25) * gr
    padL /= len(pad_notes) * 0.55
    padR /= len(pad_notes) * 0.55
    darkL = filter_fft(padL, "lp", 380.0, 0.8, order=2, circular=True)
    openL = filter_fft(padL, "lp", 2000.0, 0.7, order=1, circular=True)
    darkR = filter_fft(padR, "lp", 380.0, 0.8, order=2, circular=True)
    openR = filter_fft(padR, "lp", 2000.0, 0.7, order=1, circular=True)
    m = lfo(1, phase=0.3, lo=0.28, hi=0.80)
    padL_f = filter_fft(darkL * (1.0 - m) + openL * m, "hp", 78.0, 0.7, circular=True)
    padR_f = filter_fft(darkR * (1.0 - m) + openR * m, "hp", 78.0, 0.7, circular=True)
    pad_am = 0.70 + 0.30 * np.sin(TWO_PI * 2 * t / T + 0.9)
    L += padL_f * pad_am * 0.95
    R += padR_f * pad_am * 0.95

    # ---- 3) neon shimmer: high glass partials, slow pulsing + panning --------
    shimmer_notes = [(D5, 1.0), (A5, 0.7), (D6, 0.55), (F6, 0.35), (A6, 0.25)]
    shL = np.zeros(n)
    shR = np.zeros(n)
    for i, (f0, amp) in enumerate(shimmer_notes):
        f_lo = round(qf(f0 * (2.0 ** (-4.0 / 1200.0))) * T) / T
        f_hi = round(qf(f0 * (2.0 ** (4.0 / 1200.0))) * T) / T
        a = np.sin(TWO_PI * f_lo * t + 0.3 * i) + np.sin(TWO_PI * f_hi * t + 0.8 * i)
        a *= 0.55 + 0.45 * np.sin(TWO_PI * (2 + i % 3) * t / T + 0.6 * i)
        a *= 0.50 + 0.50 * np.sin(TWO_PI * (1 + i) * t / T + 1.7 * i)
        p = 0.65 * np.sin(TWO_PI * (1 + i % 2) * t / T + 0.9 * i)
        shL += amp * a * np.sqrt((1.0 - p) * 0.5)
        shR += amp * a * np.sqrt((1.0 + p) * 0.5)
    shL = filter_fft(shL, "hp", 420.0, 0.7, circular=True)
    shR = filter_fft(shR, "hp", 420.0, 0.7, circular=True)
    L += shL * 0.110
    R += shR * 0.110

    # ---- 4) breathing air / vent noise (decorrelated stereo, circular) -------
    centers = np.geomspace(160.0, 4200.0, 9)

    def air_layer(seed: int, ph: float, gain: float) -> np.ndarray:
        r = np.random.default_rng(seed)
        fc = 760.0 * 2.0 ** (0.85 * np.sin(TWO_PI * t / T + ph))
        lf = np.log2(centers)[:, None]
        w = np.exp(-0.5 * ((lf - np.log2(fc)[None, :]) / 0.95) ** 2)
        w /= np.maximum(w.sum(axis=0, keepdims=True), 1e-9)
        X = np.fft.rfft(r.standard_normal(n), n)           # circular noise
        freqs = np.fft.rfftfreq(n, 1.0 / SR)
        out = np.zeros(n)
        for k, c in enumerate(centers):
            H = _biquad_H("bp", float(c), 1.2, 0.0, freqs)
            out += np.fft.irfft(X * H, n) * w[k]
        am = 0.45 + 0.35 * (0.5 + 0.5 * np.sin(TWO_PI * 2 * t / T + ph * 2.0)) + \
            0.20 * (0.5 + 0.5 * np.sin(TWO_PI * 3 * t / T + ph))
        return out * am * gain

    L += air_layer(1001, 0.4, 0.72)
    R += air_layer(1002, 2.1, 0.72)

    def hiss(seed: int, ph: float) -> np.ndarray:
        r = np.random.default_rng(seed)
        x = filter_fft(r.standard_normal(n), "hp", 3600.0, 0.7, circular=True)
        x = filter_fft(x, "lp", 9000.0, 0.7, circular=True)
        return x * (0.35 + 0.35 * (0.5 + 0.5 * np.sin(TWO_PI * 3 * t / T + ph)))

    L += hiss(2001, 0.2) * 0.050
    R += hiss(2002, 1.7) * 0.050

    # ---- 5) distant steel resonances -----------------------------------------
    metals = [(196.0, 0.250, 1), (293.5, 0.180, 2), (392.0, 0.140, 1), (466.5, 0.120, 2),
              (587.5, 0.090, 3), (784.5, 0.060, 1), (932.0, 0.050, 2), (1176.0, 0.035, 3)]
    mL = np.zeros(n)
    mR = np.zeros(n)
    for i, (f0, amp, cyc) in enumerate(metals):
        f = round(qf(f0) * T) / T
        a = np.sin(TWO_PI * f * t + 0.4 * i)
        a *= (0.5 + 0.5 * np.sin(TWO_PI * cyc * t / T + 0.8 * i)) ** 2
        p = 0.7 * np.sin(TWO_PI * (1 + i % 2) * t / T + 0.5 * i)
        mL += amp * a * np.sqrt((1.0 - p) * 0.5)
        mR += amp * a * np.sqrt((1.0 + p) * 0.5)
    mL = filter_fft(mL, "hp", 150.0, 0.7, circular=True)
    mR = filter_fft(mR, "hp", 150.0, 0.7, circular=True)
    L += mL * 0.24
    R += mR * 0.24

    # ---- 6) sparse sonar motif + deep vault pulses (movement, not melody) ----
    motif = np.zeros(n)
    for at, f, g in [(3.10, A5, 0.085), (3.55, D6, 0.070), (9.10, A5, 0.075), (9.55, D6, 0.060)]:
        b = fm_bell(f, 1.60, ratio=2.0, index=1.9, decay=0.45, index_tau=0.10)
        fade_edges(b, 0.01, 0.30)
        add(motif, b, at, g, tail=0.0)
    pulse = np.zeros(n)
    for at in (0.25, 6.00, 10.15):
        b = sine_blip(1.50, 74.0, 44.0, f_tau=0.30, attack=0.06, decay=0.55, drive=1.5)
        fade_edges(b, 0.01, 0.30)
        add(pulse, b, at, 0.30, tail=0.0)
    L += motif * 0.90 + pulse * 0.42
    R += motif * 0.58 + pulse * 0.42

    # ---- master: circular reverb + circular finish ---------------------------
    buf = np.stack([L, R], axis=1)
    reverb_add(buf, buf.copy(), "amb", 0.30, circular=True)
    return finish(buf, -7.0, circular=True, hp=24.0)


# ===========================================================================
# Registry
# ===========================================================================
SOUNDS = [
    dict(name="rifle", fn=snd_rifle, channels=1, dur=0.24, peak=-2.0,
         desc="VX-9 pulse carbine shot (click + FM zap + sub thump)"),
    dict(name="scatter", fn=snd_scatter, channels=1, dur=0.62, peak=-2.0,
         desc="BR-12 scatter cannon blast (boom + broadband fizz + grit)"),
    dict(name="empty", fn=snd_empty, channels=1, dur=0.18, peak=-5.0,
         desc="Dry cell click + dull thunk"),
    dict(name="reload", fn=snd_reload, channels=1, dur=0.72, peak=-3.5,
         desc="Cell swap sequence (latch, servo slides, clunks, charge whine)"),
    dict(name="reload_done", fn=snd_reload_done, channels=1, dur=0.36, peak=-3.5,
         desc="Latch snap + D6-A6-D7 glass confirmation"),
    dict(name="hit", fn=snd_hit, channels=1, dur=0.10, peak=-2.5,
         desc="Crisp hit-marker glass ping + crunch"),
    dict(name="headshot", fn=snd_headshot, channels=1, dur=0.32, peak=-2.5,
         desc="Metallic crit ding + crunch + sub punch + sparkle"),
    dict(name="kill", fn=snd_kill, channels=1, dur=0.52, peak=-2.0,
         desc="Crunchy destroy burst + sub + power-down + reward chime"),
    dict(name="hurt", fn=snd_hurt, channels=1, dur=0.42, peak=-2.0,
         desc="Player damage: dissonant saw stab + sub + shield static"),
    dict(name="shield_break", fn=snd_shield_break, channels=1, dur=0.85, peak=-2.0,
         desc="Shield collapse: glass shards, zap, descending sub, depower"),
    dict(name="dash", fn=snd_dash, channels=1, dur=0.38, peak=-3.0,
         desc="Thruster whoosh + soft push + thrust tone"),
    dict(name="pickup", fn=snd_pickup, channels=1, dur=0.48, peak=-2.5,
         desc="Reward chime: D6-A6-D7 bells + warm sub"),
    dict(name="enemy_shoot", fn=snd_enemy_shoot, channels=1, dur=0.30, peak=-2.5,
         desc="Hostile buzz-zap bolt (lower/wider than rifle)"),
    dict(name="slam", fn=snd_slam, channels=1, dur=0.95, peak=-2.0,
         desc="Ground slam: huge sub drop + low impact + metal clang"),
    dict(name="boss_roar", fn=snd_boss_roar, channels=1, dur=2.60, peak=-2.5,
         desc="WARDEN roar: sub rumble + formant saw growl + noise + metal shriek"),
    dict(name="boss_phase", fn=snd_boss_phase, channels=1, dur=2.40, peak=-2.5,
         desc="Phase change: riser -> tritone alarm + impact -> dark chord + pings"),
    dict(name="wave_start", fn=snd_wave_start, channels=1, dur=1.50, peak=-2.5,
         desc="Incursion warning: Dm-Bb-C stabs, riser, sub impact"),
    dict(name="wave_clear", fn=snd_wave_clear, channels=1, dur=1.80, peak=-3.0,
         desc="Relief: warm Dm9 pad + rising D5-F5-A5-D6-A6 glass arpeggio"),
    dict(name="victory", fn=snd_victory, channels=1, dur=3.60, peak=-2.5,
         desc="Victory fanfare Dm-Bb-F-C-D major with brass, lead, bells"),
    dict(name="gameover", fn=snd_gameover, channels=1, dur=3.80, peak=-2.5,
         desc="Defeat: Dm-C-Bb-A descent, tolling bells, wind, lament"),
    dict(name="menu_move", fn=snd_menu_move, channels=1, dur=0.08, peak=-9.0,
         desc="Quiet UI cursor glass tick"),
    dict(name="menu_confirm", fn=snd_menu_confirm, channels=1, dur=0.32, peak=-4.5,
         desc="UI confirm A5-D6-A6 glass arpeggio + soft sub"),
    dict(name="ambient", fn=snd_ambient, channels=2, dur=AMB_T, peak=-7.0,
         desc="12 s stereo dark-neon vault drone, circular seamless loop"),
]
SOUND_BY_NAME = {s["name"]: s for s in SOUNDS}


# ===========================================================================
# WAV I/O
# ===========================================================================
def write_wav(path: Path, x: np.ndarray) -> None:
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 1:
        ch = 1
        flat = x
    else:
        ch = x.shape[1]
        flat = x.reshape(-1)
    pcm = np.rint(np.clip(flat, -1.0, 1.0) * 32767.0).astype("<i2")
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(ch)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())


def read_pcm(path: Path):
    with wave.open(str(path), "rb") as w:
        ch = w.getnchannels()
        width = w.getsampwidth()
        rate = w.getframerate()
        frames = w.getnframes()
        raw = w.readframes(frames)
    pcm = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    x = pcm.reshape(-1, ch)[:, 0] if ch == 1 else pcm.reshape(-1, ch)
    return x, dict(channels=ch, width=width, rate=rate, frames=frames)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def render_all(only: list[str] | None = None) -> list[Path]:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    written: list[Path] = []
    for spec in SOUNDS:
        if only and spec["name"] not in only:
            continue
        x = np.asarray(spec["fn"](), dtype=np.float64)
        if spec["channels"] == 2 and x.ndim != 2:
            raise RuntimeError(f"{spec['name']}: expected stereo, got shape {x.shape}")
        if spec["channels"] == 1 and x.ndim != 1:
            raise RuntimeError(f"{spec['name']}: expected mono, got shape {x.shape}")
        path = OUT_DIR / f"{spec['name']}.wav"
        write_wav(path, x)
        written.append(path)
        print(f"  rendered {spec['name']:<12} {len(x) / SR:5.2f}s  {path.stat().st_size:>8d} B  {sha256_file(path)[:10]}")
    return written


# ===========================================================================
# Validation (reads the WAVs back; independent of the synthesis path)
# ===========================================================================
def analyze_file(path: Path, spec: dict) -> dict:
    x, info = read_pcm(path)
    n = info["frames"]
    dur = n / SR
    peak_lin = float(np.max(np.abs(x)))
    rms_lin = float(np.sqrt(np.mean(x * x)))
    dc_lin = float(np.max(np.abs(x.mean(axis=0)))) if x.ndim == 2 else float(abs(np.mean(x)))
    r = dict(
        name=spec["name"], channels=info["channels"], width=info["width"], rate=info["rate"],
        frames=n, dur=dur, peak_db=to_db(peak_lin), rms_db=to_db(rms_lin),
        crest_db=to_db(peak_lin) - to_db(rms_lin), dc_db=to_db(dc_lin),
        dc_lin=dc_lin, peak_lin=peak_lin, rms_lin=rms_lin, sha256=sha256_file(path),
        path=path, spec=spec,
    )
    # Ambience seam diagnostics: wrap step vs ordinary interior steps + edge RMS.
    if spec["channels"] == 2:
        d = np.abs(np.diff(x, axis=0))
        wrap = np.abs(x[0] - x[-1])
        r["seam_ratio"] = float(np.max(wrap) / max(float(np.max(d)), 1e-9))
        r["seam_wrap_max"] = float(np.max(wrap))
        r["interior_max_step"] = float(np.max(d))
        w = int(0.25 * SR)
        r["head_rms"] = float(np.sqrt(np.mean(x[:w] * x[:w])))
        r["tail_rms"] = float(np.sqrt(np.mean(x[-w:] * x[-w:])))
    return r


def validate(rows: list[dict]) -> list[str]:
    fails: list[str] = []
    for r in rows:
        name = r["name"]
        spec = r["spec"]
        if r["rate"] != 48000:
            fails.append(f"{name}: sample rate {r['rate']} != 48000")
        if r["width"] != 2:
            fails.append(f"{name}: sample width {r['width']} != 16-bit")
        if r["channels"] != spec["channels"]:
            fails.append(f"{name}: channels {r['channels']} != {spec['channels']}")
        if abs(r["dur"] - spec["dur"]) > 0.002:
            fails.append(f"{name}: duration {r['dur']:.3f}s != expected {spec['dur']:.3f}s")
        if r["peak_db"] > -1.0 + 1e-6:
            fails.append(f"{name}: peak {r['peak_db']:.2f} dBFS > -1.0 dBFS")
        if r["dc_lin"] > 2.0e-4:
            fails.append(f"{name}: DC {r['dc_db']:.1f} dBFS too high")
        if r["rms_db"] < -35.0:
            fails.append(f"{name}: nearly silent (RMS {r['rms_db']:.1f} dBFS)")
        if spec["channels"] == 2:
            if r["seam_ratio"] > 1.25:
                fails.append(f"{name}: loop seam jump is {r['seam_ratio']:.2f}x the max interior step")
            overall = r["rms_lin"]
            if r["head_rms"] < 0.55 * overall or r["tail_rms"] < 0.55 * overall:
                fails.append(f"{name}: loop edge RMS dips (head/tail vs overall too low)")
    return fails


def print_check(rows: list[dict], fails: list[str]) -> None:
    print()
    print("name          ch   dur(s)  peak dBFS  RMS dBFS  crest  DC dBFS   wrap  hash")
    print("-" * 86)
    for r in rows:
        seam = f"{r['seam_ratio']:.2f}x" if "seam_ratio" in r else "   -"
        print(f"{r['name']:<12} {r['channels']:>2}   {r['dur']:6.3f}   {r['peak_db']:8.2f}  {r['rms_db']:8.2f}  "
              f"{r['crest_db']:5.2f}  {r['dc_db']:8.1f}  {seam:>5}  {r['sha256'][:10]}")
    amb = [r for r in rows if r["name"] == "ambient"]
    if amb:
        a = amb[0]
        print(f"\nambient loop: wrap max |step| = {a['seam_wrap_max']:.5f} vs max interior |step| = "
              f"{a['interior_max_step']:.5f} (ratio {a['seam_ratio']:.2f}x); "
              f"head RMS {to_db(a['head_rms']):.2f} dBFS / tail RMS {to_db(a['tail_rms']):.2f} dBFS "
              f"/ overall {a['rms_db']:.2f} dBFS (no edge fade dip)")
    print()
    if fails:
        print(f"FAIL — {len(fails)} constraint(s) broken:")
        for f in fails:
            print("  - " + f)
    else:
        print(f"PASS — {len(rows)} files: 48 kHz / 16-bit PCM, all peaks <= -1.0 dBFS, no DC, "
              f"durations + ambient seam within tolerance")


# ===========================================================================
# Optional diagnostic contact sheet (Pillow; not needed for generation)
# ===========================================================================
def make_sheet(path: Path, rows: list[dict]) -> None:
    try:
        from PIL import Image, ImageDraw, ImageFont
    except Exception as exc:  # pragma: no cover
        print(f"sheet skipped (Pillow unavailable: {exc})")
        return
    W = 1600
    row_h = 54
    top = 76
    H = top + row_h * len(rows) + 24
    img = Image.new("RGB", (W, H), (7, 12, 22))
    d = ImageDraw.Draw(img)
    try:
        f_title = ImageFont.load_default(size=26)
        f_small = ImageFont.load_default(size=13)
        f_name = ImageFont.load_default(size=16)
    except Exception:
        f_title = f_small = f_name = ImageFont.load_default()
    d.text((24, 16), "NEON BREACH  //  ACOUSTIC DIAGNOSTIC", fill=(120, 232, 255), font=f_title)
    d.text((24, 50), "23 generated cues - 48 kHz / 16-bit PCM - waveform normalised per row - "
                     "cyan = mono, cyan/violet = ambient L/R", fill=(130, 160, 190), font=f_small)
    wx0, wx1 = 300, W - 24
    for i, r in enumerate(rows):
        y0 = top + i * row_h
        x, _ = read_pcm(r["path"])
        scale = 1.0 / max(float(np.max(np.abs(x))), 1e-9)
        hh = 17
        cy = y0 + 24
        if i % 2 == 0:
            d.rectangle([0, y0, W, y0 + row_h - 2], fill=(10, 17, 30))
        d.text((24, y0 + 13), r["name"], fill=(236, 244, 255), font=f_name)
        d.text((190, y0 + 16), f"{r['dur']:.2f}s  {r['peak_db']:.1f}/{r['rms_db']:.1f} dB", fill=(120, 160, 195), font=f_small)
        cols = wx1 - wx0
        if r["channels"] == 1:
            seg = x
            step = max(1, len(seg) // cols)
            for c in range(cols):
                a0 = c * step
                a1 = min(len(seg), a0 + step)
                if a1 <= a0:
                    break
                mn = float(np.min(seg[a0:a1])) * scale
                mx = float(np.max(seg[a0:a1])) * scale
                d.line([(wx0 + c, cy - mx * hh), (wx0 + c, cy - mn * hh)], fill=(70, 210, 255))
            d.line([(wx0, cy), (wx1, cy)], fill=(22, 40, 62))
        else:
            step = max(1, len(x) // cols)
            for ch, col in ((0, (70, 210, 255)), (1, (168, 120, 255))):
                seg = x[:, ch]
                for c in range(cols):
                    a0 = c * step
                    a1 = min(len(seg), a0 + step)
                    if a1 <= a0:
                        break
                    mn = float(np.min(seg[a0:a1])) * scale
                    mx = float(np.max(seg[a0:a1])) * scale
                    d.line([(wx0 + c, cy - mx * hh), (wx0 + c, cy - mn * hh)], fill=col)
            d.line([(wx0, cy), (wx1, cy)], fill=(22, 40, 62))
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path)
    print(f"sheet -> {path}")


# ===========================================================================
# CLI
# ===========================================================================
def main(argv: list[str] | None = None) -> int:
    global OUT_DIR
    ap = argparse.ArgumentParser(description="NEON BREACH deterministic audio generator")
    ap.add_argument("--out", default=str(OUT_DIR), help="output directory (default assets/audio)")
    ap.add_argument("--check", action="store_true", help="validate existing WAVs and print levels")
    ap.add_argument("--sheet", metavar="PNG", help="optional diagnostic waveform contact sheet")
    ap.add_argument("--list", action="store_true", help="list logical names and descriptions")
    ap.add_argument("--only", metavar="NAMES", help="comma-separated subset to render")
    args = ap.parse_args(argv)

    if args.list:
        for s in SOUNDS:
            print(f"{s['name']:<12} {s['dur']:5.2f}s  ch={s['channels']}  peak<={s['peak']:5.1f} dBFS  {s['desc']}")
        return 0

    out_dir = Path(args.out)
    if not args.check:
        OUT_DIR = out_dir
        only = [n.strip() for n in args.only.split(",") if n.strip()] if args.only else None
        print(f"NEON BREACH audio -> {out_dir}")
        render_all(only)

    names = [x.strip() for x in args.only.split(",") if x.strip()] if args.only else [s["name"] for s in SOUNDS]
    rows: list[dict] = []
    missing: list[str] = []
    for name in names:
        spec = SOUND_BY_NAME[name]
        p = out_dir / f"{name}.wav"
        if not p.is_file():
            missing.append(name)
            continue
        rows.append(analyze_file(p, spec))
    fails = [f"missing file: {m}" for m in missing] + validate(rows)
    print_check(rows, fails)
    if args.sheet:
        make_sheet(Path(args.sheet), rows)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
