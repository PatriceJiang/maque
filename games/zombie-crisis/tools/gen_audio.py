#!/usr/bin/env python3
"""《僵尸危机》程序化音频合成 + 校验（确定性、自包含）。

用法（在 games/zombie-crisis 下）：
  python tools/gen_audio.py          # 生成 26 条 WAV 到 assets/audio/ 并校验
  python tools/gen_audio.py --check  # 校验全部文件并写 reports/audio.md
  python tools/gen_audio.py --list   # 列出音频与设计说明
"""
from __future__ import annotations

import argparse
import math
import sys
import wave
import zlib
from pathlib import Path

import numpy as np

SR = 48000
ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "assets" / "audio"
REPORT = ROOT / "reports" / "audio.md"

NAMES = [
    "pistol", "uzi", "shotgun", "mg", "rocket_fire", "rocket_boom", "fireball", "slam",
    "hit", "kill", "hurt", "pickup", "pickup_weapon", "buff", "heal", "dash", "empty",
    "wave_start", "wave_clear", "boss_roar", "wall_break", "gameover",
    "menu_move", "menu_start", "menu_manual", "ambient",
]

DESCS = {
    "pistol": "手枪单发：干脆高频瞬态 + 中低频枪身",
    "uzi": "乌兹单发：更短更轻，适合高射速叠加",
    "shotgun": "霰弹枪：宽厚低频重击 + 泵动余韵",
    "mg": "重机枪单发：厚重冲击 + 金属余振",
    "rocket_fire": "火箭发射：喷气嘶鸣 + 上升尾焰",
    "rocket_boom": "火箭爆炸：次低频轰鸣 + 碎片残响",
    "fireball": "双焰祭司：灼热喷吐破空",
    "slam": "猩红狂王震地：低频落地 + 石屑",
    "hit": "命中血肉/护甲，短促不刺耳",
    "kill": "感染者倒下：下坠低吼 + 闷响",
    "hurt": "玩家受击：闷痛 + 轻耳鸣",
    "pickup": "拾取补给：轻快双音",
    "pickup_weapon": "获得武器：四音上扬 + 闪光",
    "buff": "增益触发：明亮上升扫频",
    "heal": "治疗：柔和三和弦",
    "dash": "闪避：短促风切",
    "empty": "空枪：干响金属轻击",
    "wave_start": "波次开始：警报号角 + 双鼓点",
    "wave_clear": "清波：上行钟音 + 空气感",
    "boss_roar": "首领咆哮：低频锯齿 + 次低音",
    "wall_break": "薄墙碎裂：混凝土崩落 + 碎片",
    "gameover": "阵亡：下行暗色长音",
    "menu_move": "菜单轻触",
    "menu_start": "开始生存：重击确认 + 上扬",
    "menu_manual": "手册翻页/轻音",
    "ambient": "16s 无缝循环：夜风 + 工业低鸣 + 金属轻响",
}

PEAKS = {
    "pistol": -1.6, "uzi": -3.2, "shotgun": -1.2, "mg": -1.6, "rocket_fire": -1.8,
    "rocket_boom": -1.0, "fireball": -4.0, "slam": -1.2, "hit": -4.6, "kill": -3.2,
    "hurt": -1.5, "pickup": -5.5, "pickup_weapon": -3.2, "buff": -4.2, "heal": -5.5,
    "dash": -4.0, "empty": -7.0, "wave_start": -1.5, "wave_clear": -3.2, "boss_roar": -1.0,
    "wall_break": -1.6, "gameover": -2.2, "menu_move": -8.0, "menu_start": -2.2,
    "menu_manual": -8.0, "ambient": -5.0,
}


def rng_for(name: str) -> np.random.Generator:
    return np.random.default_rng(zlib.crc32(name.encode("utf-8")) & 0xFFFFFFFF)


def n_of(dur: float) -> int:
    return max(1, int(round(SR * dur)))


def tt(dur: float) -> np.ndarray:
    return np.arange(n_of(dur), dtype=np.float64) / SR


def sweep(f0: float, f1: float, dur: float, exp: bool = True) -> np.ndarray:
    t = tt(dur)
    if exp:
        return f0 * (f1 / f0) ** (t / max(dur, 1e-6))
    return f0 + (f1 - f0) * (t / max(dur, 1e-6))


def _freq_arr(freq, t):
    if callable(freq):
        return freq(t)
    if np.isscalar(freq):
        return np.full(len(t), float(freq))
    return np.asarray(freq, dtype=np.float64)


def sine(freq, dur: float, phase: float = 0.0) -> np.ndarray:
    t = tt(dur)
    f = _freq_arr(freq, t)
    return np.sin(2 * np.pi * np.cumsum(f) / SR + phase)


def saw(freq, dur: float, phase: float = 0.0) -> np.ndarray:
    t = tt(dur)
    f = _freq_arr(freq, t)
    ph = np.cumsum(f) / SR + phase
    return 2.0 * (ph - np.floor(ph + 0.5))


def tri(freq, dur: float) -> np.ndarray:
    t = tt(dur)
    f = _freq_arr(freq, t)
    ph = np.cumsum(f) / SR
    return 2.0 * np.abs(2.0 * (ph - np.floor(ph + 0.5))) - 1.0


def fft_filter(x: np.ndarray, kind: str, f0: float, f1: float | None = None, slope: float = 2.0) -> np.ndarray:
    n = len(x)
    if n < 8:
        return x.copy()
    f = np.fft.rfftfreq(n, 1.0 / SR)
    f[0] = 1e-6
    if kind == "lp":
        h = 1.0 / np.sqrt(1.0 + (f / f0) ** (2 * slope))
    elif kind == "hp":
        h = 1.0 / np.sqrt(1.0 + (f0 / f) ** (2 * slope))
    else:
        hi = f1 if f1 else f0 * 4
        h = 1.0 / np.sqrt(1.0 + (f0 / f) ** (2 * slope)) / np.sqrt(1.0 + (f / hi) ** (2 * slope))
    return np.fft.irfft(np.fft.rfft(x) * h, n=n)


def noise(rng: np.random.Generator, dur: float) -> np.ndarray:
    return rng.standard_normal(n_of(dur))


def band_noise(rng: np.random.Generator, dur: float, lo: float, hi: float, slope: float = 2.0) -> np.ndarray:
    x = fft_filter(noise(rng, dur), "bp", lo, hi, slope)
    return x / (np.sqrt(np.mean(x * x)) + 1e-9)


def env_exp(n: int, attack: float, decay: float) -> np.ndarray:
    t = np.arange(n, dtype=np.float64) / SR
    return np.clip(t / max(attack, 1e-5), 0.0, 1.0) * np.exp(-np.maximum(t - attack, 0.0) / max(decay, 1e-5))


def mix(*parts: np.ndarray) -> np.ndarray:
    parts = [p for p in parts if p is not None]
    n = max(len(p) for p in parts)
    out = np.zeros(n, dtype=np.float64)
    for p in parts:
        out[: len(p)] += p
    return out


def pad(x: np.ndarray, tail: float) -> np.ndarray:
    return np.concatenate([x, np.zeros(n_of(tail), dtype=np.float64)])


def reverb(x: np.ndarray, rng: np.random.Generator, decay: float = 0.25, mix_amt: float = 0.18, damp: float = 3600.0, tail: float = 0.0) -> np.ndarray:
    x = pad(x, max(tail, decay * 1.3))
    n_ir = n_of(max(0.08, decay * 1.6))
    ir = rng.standard_normal(n_ir) * np.exp(-np.arange(n_ir) / (SR * decay / 5.5))
    ir = fft_filter(ir, "lp", damp)
    ir[0] += 1.2
    ir /= np.sqrt(np.sum(ir * ir)) + 1e-9
    n = len(x) + n_ir - 1
    wet = np.fft.irfft(np.fft.rfft(x, n=n) * np.fft.rfft(ir, n=n), n=n)[: len(x)]
    wet *= (np.max(np.abs(x)) + 1e-9) / (np.max(np.abs(wet)) + 1e-9)
    return x * (1.0 - mix_amt * 0.45) + wet * mix_amt


def soft_clip(x: np.ndarray, drive: float = 1.0) -> np.ndarray:
    if drive <= 0:
        return x
    peak = np.max(np.abs(x)) + 1e-9
    return np.tanh(x / peak * drive) / np.tanh(drive) * peak


def finish(x: np.ndarray, peak_db: float, fade_in: float = 0.002, fade_out: float = 0.02, hp: float = 22.0) -> np.ndarray:
    x = np.asarray(x, dtype=np.float64)
    x = x - np.mean(x)
    x = fft_filter(x, "hp", hp, slope=2.0)
    n = len(x)
    fi = min(n // 2, max(1, n_of(fade_in)))
    fo = min(n // 2, max(1, n_of(fade_out)))
    if fi > 1:
        x[:fi] *= np.linspace(0.0, 1.0, fi) ** 0.6
    if fo > 1:
        x[-fo:] *= np.linspace(1.0, 0.0, fo) ** 0.8
    peak = np.max(np.abs(x))
    if peak < 1e-9:
        return x
    return x * (10.0 ** (peak_db / 20.0) / peak)


def impact_body(rng, dur, crack_lo, crack_hi, crack_decay, thump_f0, thump_f1, thump_decay, crack_gain=1.0, thump_gain=1.0, body_lo=300, body_hi=1000, body_decay=0.05, body_gain=0.4):
    t = tt(dur)
    n = len(t)
    crack = band_noise(rng, dur, crack_lo, crack_hi, 1.8) * env_exp(n, 0.0008, crack_decay)
    thump = sine(sweep(thump_f0, thump_f1, dur), dur) * env_exp(n, 0.002, thump_decay)
    body = band_noise(rng, dur, body_lo, body_hi, 1.8) * env_exp(n, 0.0015, body_decay)
    click = noise(rng, dur) * env_exp(n, 0.0004, 0.0025)
    return crack * crack_gain + thump * thump_gain + body * body_gain + click * 0.22


def build_sfx():
    out = {}

    # --- 枪械 ---
    r = rng_for("pistol")
    x = impact_body(r, 0.16, 1400, 6500, 0.017, 300, 85, 0.048, 1.0, 1.0, 320, 1100, 0.05, 0.5)
    out["pistol"] = finish(reverb(x, r, 0.11, 0.10), PEAKS["pistol"])

    r = rng_for("uzi")
    x = impact_body(r, 0.10, 1900, 7500, 0.010, 260, 105, 0.026, 0.82, 0.72, 500, 1600, 0.028, 0.35)
    x = mix(x, sine(1850, 0.10) * env_exp(n_of(0.10), 0.0005, 0.013) * 0.12)
    out["uzi"] = finish(reverb(x, r, 0.07, 0.06), PEAKS["uzi"])

    r = rng_for("shotgun")
    t = tt(0.42)
    n = len(t)
    boom = band_noise(r, 0.42, 70, 900, 1.8) * env_exp(n, 0.002, 0.105)
    sub = sine(sweep(125, 42, 0.42), 0.42) * env_exp(n, 0.002, 0.15)
    crack = band_noise(r, 0.42, 1200, 5200, 1.8) * env_exp(n, 0.0008, 0.022)
    x = boom * 1.25 + sub * 1.1 + crack * 0.75
    t2 = tt(0.11)
    n2 = len(t2)
    pump = band_noise(r, 0.11, 380, 1900, 1.8) * env_exp(n2, 0.003, 0.028) * np.sin(np.pi * np.clip(t2 / 0.11, 0, 1)) ** 1.2
    pump_late = np.concatenate([np.zeros(n_of(0.20)), pump * 0.24, noise(r, 0.015) * env_exp(n_of(0.015), 0.0005, 0.004) * 0.18])
    x = mix(x, pump_late)
    out["shotgun"] = finish(reverb(x, r, 0.26, 0.2), PEAKS["shotgun"], fade_out=0.03)

    r = rng_for("mg")
    x = impact_body(r, 0.14, 1000, 5600, 0.015, 220, 72, 0.055, 0.95, 1.05, 260, 900, 0.06, 0.6)
    x = mix(x, sine(1720, 0.14) * env_exp(n_of(0.14), 0.0006, 0.02) * 0.13)
    out["mg"] = finish(reverb(x, r, 0.13, 0.12), PEAKS["mg"])

    r = rng_for("rocket_fire")
    dur = 0.52
    t = tt(dur)
    n = len(t)
    hiss = band_noise(r, dur, 700, 5200, 1.6) * (np.clip(t / 0.025, 0, 1) * np.exp(-np.maximum(t - 0.025, 0) / 0.16))
    whoosh = band_noise(r, dur, 120, 950, 1.8) * (np.sin(np.pi * np.clip(t / 0.42, 0, 1)) ** 1.3) * 0.9
    sub = sine(sweep(95, 52, dur), dur) * env_exp(n, 0.012, 0.16) * 0.8
    out["rocket_fire"] = finish(reverb(hiss * 0.8 + whoosh + sub, r, 0.2, 0.14), PEAKS["rocket_fire"], fade_out=0.04)

    r = rng_for("rocket_boom")
    dur = 1.1
    t = tt(dur)
    n = len(t)
    sub = sine(sweep(88, 26, dur), dur) * env_exp(n, 0.003, 0.32) * 1.35
    rumble = band_noise(r, dur, 24, 260, 1.8) * env_exp(n, 0.004, 0.34) * 1.15
    crack = band_noise(r, dur, 650, 4200, 1.5) * env_exp(n, 0.001, 0.04) * 1.0
    debris = np.zeros(n)
    rr = rng_for("rocket_boom_rubble")
    for _ in range(18):
        pos = int(rr.uniform(0.05, 0.72) * SR)
        ln = n_of(rr.uniform(0.01, 0.035))
        if pos + ln < n:
            debris[pos : pos + ln] += rr.standard_normal(ln) * np.linspace(1, 0, ln) * rr.uniform(0.1, 0.25)
    debris = fft_filter(debris, "bp", 900, 5000, 1.8) * 0.8
    x = soft_clip(sub + rumble + crack + debris, 1.2)
    out["rocket_boom"] = finish(reverb(x, r, 0.5, 0.25, 2600), PEAKS["rocket_boom"], fade_out=0.06)

    r = rng_for("fireball")
    dur = 0.34
    t = tt(dur)
    n = len(t)
    whoosh = band_noise(r, dur, 300, 1600, 1.7) * env_exp(n, 0.02, 0.11)
    hiss = band_noise(r, dur, 1500, 4200, 1.8) * env_exp(n, 0.008, 0.055) * 0.55
    low = sine(sweep(170, 105, dur), dur) * env_exp(n, 0.01, 0.1) * 0.5
    out["fireball"] = finish(reverb(whoosh + hiss + low, r, 0.16, 0.13), PEAKS["fireball"])

    r = rng_for("slam")
    dur = 0.72
    t = tt(dur)
    n = len(t)
    sub = sine(sweep(84, 30, dur), dur) * env_exp(n, 0.003, 0.24) * 1.35
    low = band_noise(r, dur, 45, 520, 1.8) * env_exp(n, 0.003, 0.19) * 1.05
    debris = band_noise(r, dur, 500, 3600, 1.6) * env_exp(n, 0.004, 0.07) * 0.55
    out["slam"] = finish(reverb(soft_clip(sub + low + debris, 1.1), r, 0.4, 0.22, 2800), PEAKS["slam"], fade_out=0.05)

    # --- 命中 / 死亡 / 受击 ---
    r = rng_for("hit")
    x = impact_body(r, 0.10, 480, 2000, 0.017, 185, 70, 0.035, 0.8, 0.9, 250, 900, 0.026, 0.4)
    out["hit"] = finish(x, PEAKS["hit"])

    r = rng_for("kill")
    dur = 0.34
    t = tt(dur)
    n = len(t)
    f = sweep(155, 58, dur)
    growl = saw(f + 4 * np.sin(2 * np.pi * 11 * t), dur)
    growl = fft_filter(growl, "lp", 680, slope=2.0) * env_exp(n, 0.012, 0.115)
    grit = band_noise(r, dur, 220, 1300, 1.8) * env_exp(n, 0.006, 0.07) * 0.7
    out["kill"] = finish(reverb(growl * 0.85 + grit, r, 0.2, 0.15, 2400), PEAKS["kill"])

    r = rng_for("hurt")
    dur = 0.42
    t = tt(dur)
    n = len(t)
    thump = sine(sweep(128, 54, dur), dur) * env_exp(n, 0.002, 0.085) * 1.1
    body = band_noise(r, dur, 180, 1100, 1.8) * env_exp(n, 0.004, 0.06) * 0.7
    ring = sine(2650, dur) * env_exp(n, 0.03, 0.12) * 0.1
    out["hurt"] = finish(reverb(thump + body + ring, r, 0.22, 0.15), PEAKS["hurt"])

    # --- 拾取 / 增益 ---
    r = rng_for("pickup")
    dur = 0.22
    x = np.zeros(n_of(dur))
    for i, (f, st, d) in enumerate([(660, 0.0, 0.055), (990, 0.065, 0.09)]):
        seg = sine(f, d + 0.05) * env_exp(n_of(d + 0.05), 0.003, d)
        s = n_of(st)
        x[s : s + len(seg)] += seg * (0.8 + 0.2 * i)
    out["pickup"] = finish(reverb(x, r, 0.12, 0.12, 5000), PEAKS["pickup"])

    r = rng_for("pickup_weapon")
    x = np.zeros(n_of(0.52))
    for i, (f, st) in enumerate([(440, 0.0), (660, 0.075), (880, 0.15), (1320, 0.225)]):
        seg = sine(f, 0.24) * env_exp(n_of(0.24), 0.003, 0.09)
        seg += sine(f * 2, 0.24) * env_exp(n_of(0.24), 0.002, 0.05) * 0.22
        s = n_of(st)
        x[s : s + len(seg)] += seg * (0.7 + 0.1 * i)
    out["pickup_weapon"] = finish(reverb(x, r, 0.22, 0.18, 5200), PEAKS["pickup_weapon"], fade_out=0.03)

    r = rng_for("buff")
    dur = 0.42
    t = tt(dur)
    n = len(t)
    sweep_tone = sine(sweep(360, 960, dur), dur) * np.clip(t / 0.04, 0, 1) * np.exp(-np.maximum(t - 0.06, 0) / 0.12)
    harm = tri(sweep(180, 480, dur), dur) * env_exp(n, 0.05, 0.14) * 0.35
    shimmer = sine(1440, dur) * env_exp(n, 0.05, 0.1) * 0.12
    out["buff"] = finish(reverb(sweep_tone + harm + shimmer, r, 0.2, 0.16, 5000), PEAKS["buff"], fade_out=0.04)

    r = rng_for("heal")
    dur = 0.55
    t = tt(dur)
    n = len(t)
    x = np.zeros(n)
    for i, f in enumerate([440.0, 554.37, 659.25]):
        x += sine(f, dur) * env_exp(n, 0.045 + i * 0.012, 0.17) * (0.55 - i * 0.08)
    out["heal"] = finish(reverb(x, r, 0.28, 0.2, 4200), PEAKS["heal"], fade_out=0.05)

    r = rng_for("dash")
    dur = 0.26
    t = tt(dur)
    n = len(t)
    a = band_noise(r, dur, 480, 1700, 1.8) * (np.clip(t / 0.018, 0, 1) * np.exp(-np.maximum(t - 0.02, 0) / 0.06))
    b = band_noise(r, dur, 1200, 4600, 1.8) * env_exp(n, 0.035, 0.055) * 0.5
    out["dash"] = finish(reverb(a + b, r, 0.12, 0.1), PEAKS["dash"])

    r = rng_for("empty")
    t = tt(0.1)
    n = len(t)
    x = noise(r, 0.1) * env_exp(n, 0.0004, 0.0035) * 0.7 + sine(960, 0.1) * env_exp(n, 0.0008, 0.011) * 0.35 + sine(420, 0.1) * env_exp(n, 0.001, 0.015) * 0.25
    out["empty"] = finish(x, PEAKS["empty"])

    # --- 波次 / 首领 / 场面 ---
    r = rng_for("wave_start")
    dur = 1.25
    n = n_of(dur)
    horn = np.zeros(n)
    for st in (0.0, 0.58):
        seg_t = np.arange(n_of(0.55)) / SR
        env = np.clip(seg_t / 0.055, 0, 1) * np.exp(-np.maximum(seg_t - 0.16, 0) / 0.17)
        seg = (saw(110, 0.55) * 0.6 + saw(165, 0.55) * 0.45 + sine(55, 0.55) * 0.5)
        seg = fft_filter(seg, "lp", 950, slope=2.0) * env
        s = n_of(st)
        horn[s : s + len(seg)] += seg * 0.7
    drums = np.zeros(n)
    for st in (0.0, 0.58):
        seg = sine(sweep(78, 40, 0.28), 0.28) * env_exp(n_of(0.28), 0.002, 0.11) * 1.1
        seg += band_noise(r, 0.28, 80, 520, 1.8) * env_exp(n_of(0.28), 0.003, 0.06) * 0.6
        s = n_of(st)
        drums[s : s + len(seg)] += seg
    x = soft_clip(horn + drums, 1.05)
    out["wave_start"] = finish(reverb(x, r, 0.3, 0.2, 3200), PEAKS["wave_start"], fade_out=0.06)

    r = rng_for("wave_clear")
    dur = 1.05
    x = np.zeros(n_of(dur))
    for i, (f, st) in enumerate([(523.25, 0.0), (659.25, 0.11), (783.99, 0.22), (1046.5, 0.33)]):
        seg = sine(f, 0.48) * env_exp(n_of(0.48), 0.006, 0.16) * (0.75 - 0.08 * i)
        seg += sine(f * 2, 0.48) * env_exp(n_of(0.48), 0.004, 0.08) * 0.16
        s = n_of(st)
        x[s : s + len(seg)] += seg
    air = band_noise(r, dur, 1800, 6500, 1.7) * (np.sin(np.pi * np.clip(tt(dur) / dur, 0, 1)) ** 2) * 0.1
    out["wave_clear"] = finish(reverb(x + air, r, 0.36, 0.22, 5600), PEAKS["wave_clear"], fade_out=0.06)

    r = rng_for("boss_roar")
    dur = 1.45
    t = tt(dur)
    n = len(t)
    vib = 4.5 * np.sin(2 * np.pi * 5.5 * t) + 2.5 * np.sin(2 * np.pi * 9.0 * t)
    base = sweep(66, 42, dur) + vib
    growl = saw(base, dur) * 0.75 + saw(base * 1.5, dur) * 0.35 + saw(base * 0.5, dur) * 0.4
    growl = fft_filter(growl, "lp", 820, slope=2.0)
    am = 0.72 + 0.28 * np.sin(2 * np.pi * 8.2 * t)
    env = np.clip(t / 0.08, 0, 1) * np.exp(-np.maximum(t - 0.55, 0) / 0.36)
    rumble = band_noise(r, dur, 28, 360, 1.8) * env * 0.8
    sub = sine(sweep(44, 30, dur), dur) * env * 0.8
    x = soft_clip(growl * env * am + rumble + sub, 1.25)
    out["boss_roar"] = finish(reverb(x, r, 0.55, 0.26, 2400), PEAKS["boss_roar"], fade_out=0.08)

    r = rng_for("wall_break")
    dur = 0.62
    t = tt(dur)
    n = len(t)
    boom = sine(sweep(95, 43, dur), dur) * env_exp(n, 0.003, 0.11) * 1.0
    crumble = band_noise(r, dur, 140, 1500, 1.7) * env_exp(n, 0.005, 0.12) * 1.1
    dust = band_noise(r, dur, 500, 3200, 1.7) * env_exp(n, 0.01, 0.075) * 0.45
    deb = np.zeros(n)
    rr = rng_for("wall_break_rubble")
    for _ in range(22):
        pos = int(rr.uniform(0.02, 0.5) * n)
        ln = n_of(rr.uniform(0.008, 0.025))
        if pos + ln < n:
            deb[pos : pos + ln] += rr.standard_normal(ln) * np.linspace(1, 0, ln) * rr.uniform(0.15, 0.4)
    deb = fft_filter(deb, "bp", 700, 4800, 1.8)
    out["wall_break"] = finish(reverb(soft_clip(boom + crumble + dust + deb, 1.1), r, 0.3, 0.2, 3400), PEAKS["wall_break"], fade_out=0.05)

    r = rng_for("gameover")
    dur = 1.8
    t = tt(dur)
    n = len(t)
    drone = saw(sweep(160, 52, dur), dur) * 0.65 + saw(sweep(120, 39, dur), dur) * 0.45 + sine(sweep(80, 32, dur), dur) * 0.7
    drone = fft_filter(drone, "lp", 560, slope=2.0) * (np.clip(t / 0.07, 0, 1) * np.exp(-np.maximum(t - 0.35, 0) / 0.52))
    low = band_noise(r, dur, 25, 240, 1.8) * env_exp(n, 0.08, 0.55) * 0.4
    bell = sine(sweep(330, 220, dur), dur) * env_exp(n, 0.06, 0.35) * 0.18
    out["gameover"] = finish(reverb(drone + low + bell, r, 0.7, 0.3, 2200), PEAKS["gameover"], fade_out=0.1)

    # --- 菜单 ---
    r = rng_for("menu_move")
    t = tt(0.09)
    n = len(t)
    x = sine(760, 0.09) * env_exp(n, 0.002, 0.021) * 0.8 + sine(1140, 0.09) * env_exp(n, 0.002, 0.013) * 0.3
    out["menu_move"] = finish(reverb(x, r, 0.09, 0.1, 5500), PEAKS["menu_move"])

    r = rng_for("menu_start")
    dur = 0.62
    t = tt(dur)
    n = len(t)
    sub = sine(sweep(112, 44, dur), dur) * env_exp(n, 0.002, 0.15) * 1.2
    hit = band_noise(r, dur, 250, 1900, 1.8) * env_exp(n, 0.002, 0.045) * 0.8
    rise = band_noise(r, dur, 500, 3000, 1.6) * (np.sin(np.pi * np.clip(t / 0.4, 0, 1)) ** 1.5) * 0.3
    stab = (sine(220, dur) + sine(330, dur) * 0.7 + sine(440, dur) * 0.45) * env_exp(n, 0.025, 0.16) * 0.35
    out["menu_start"] = finish(reverb(soft_clip(sub + hit + rise + stab, 1.05), r, 0.32, 0.2, 3600), PEAKS["menu_start"], fade_out=0.05)

    r = rng_for("menu_manual")
    dur = 0.2
    t = tt(dur)
    n = len(t)
    paper = band_noise(r, dur, 900, 4200, 1.6) * env_exp(n, 0.004, 0.028) * 0.7
    tick = sine(430, dur) * env_exp(n, 0.001, 0.012) * 0.3
    out["menu_manual"] = finish(reverb(paper + tick, r, 0.1, 0.1, 5000), PEAKS["menu_manual"])

    return out


def periodic_noise(rng: np.random.Generator, n: int, lo: float, hi: float, tilt: float = 0.0) -> np.ndarray:
    """按周期长度 n 构造严格周期性的带限噪声（无首尾跃变）。"""
    nf = n // 2 + 1
    freqs = np.arange(nf, dtype=np.float64) * (SR / n)
    f = np.maximum(freqs, 1e-6)
    band = 1.0 / np.sqrt(1.0 + (lo / f) ** 4) / np.sqrt(1.0 + (f / hi) ** 4)
    if tilt != 0.0:
        band *= (np.maximum(freqs, 20.0) / 200.0) ** tilt
    mag = np.zeros(nf)
    mag[1:] = band[1:]
    phases = rng.uniform(0.0, 2.0 * np.pi, nf)
    spec = mag * np.exp(1j * phases)
    spec[0] = 0.0
    x = np.fft.irfft(spec, n=n)
    return x / (np.sqrt(np.mean(x * x)) + 1e-9)


def build_ambient() -> np.ndarray:
    dur = 16.0
    n = n_of(dur)
    t = np.arange(n, dtype=np.float64) / SR
    chans = []
    for ch in range(2):
        rr = rng_for(f"ambient-{ch}")
        wind_lo = periodic_noise(rr, n, 70, 380, tilt=-0.3)
        wind_hi = periodic_noise(rr, n, 260, 1100, tilt=-0.5)
        lfo1 = 0.55 + 0.3 * np.sin(2 * np.pi * 1 * t / dur + ch * 0.7) + 0.15 * np.sin(2 * np.pi * 2 * t / dur + 1.3)
        lfo2 = 0.45 + 0.35 * np.sin(2 * np.pi * 1 * t / dur + 2.1 + ch * 0.4) + 0.2 * np.sin(2 * np.pi * 3 * t / dur + 0.4)
        wind = wind_lo * lfo1 * 0.55 + wind_hi * lfo2 * 0.24
        hum = (
            np.sin(2 * np.pi * 55.0 * t + 0.2 + ch * 0.5) * 0.11
            + np.sin(2 * np.pi * 110.0 * t + 1.4) * 0.055
            + np.sin(2 * np.pi * 82.5 * t + 0.8 + ch * 0.6) * 0.04
            + np.sin(2 * np.pi * 164.8125 * t + 0.3) * 0.018
        )
        hum *= 0.8 + 0.2 * np.sin(2 * np.pi * 1 * t / dur + 0.9 + ch * 0.3)
        rumble = periodic_noise(rr, n, 24, 85, tilt=-0.2) * 0.38
        creak = np.zeros(n)
        for ct, cf, cg, pan in [(3.2, 520.0, 0.12, 0.3), (10.7, 760.0, 0.09, -0.35), (13.4, 410.0, 0.08, 0.1)]:
            ln = n_of(0.85)
            seg_t = np.arange(ln) / SR
            env = np.clip(seg_t / 0.06, 0, 1) * np.exp(-np.maximum(seg_t - 0.12, 0) / 0.2)
            tone = (sine(cf * (1 + 0.006 * np.sin(2 * np.pi * 5 * seg_t)), 0.85) + sine(cf * 2.01, 0.85) * 0.3 + sine(cf * 0.5, 0.85) * 0.35) * env * cg
            pos = int(ct * SR)
            if pos + ln < n:
                creak[pos : pos + ln] += tone * (1.0 if ch == 0 else (1.0 - 0.6 * abs(pan)))
        distant = np.zeros(n)
        for ct, cg in [(6.7, 0.05), (14.2, 0.04)]:
            ln = n_of(0.5)
            seg = band_noise(rng_for("amb-far"), 0.5, 1200, 3000, 1.8) * env_exp(ln, 0.003, 0.05) * cg
            pos = int(ct * SR)
            if pos + ln < n:
                distant[pos : pos + ln] += seg
        chans.append(wind + hum + rumble + creak + distant)
    stereo = np.stack(chans, axis=1)
    for c in range(2):
        stereo[:, c] = fft_filter(stereo[:, c], "lp", 5200, slope=1.5)
    stereo -= np.mean(stereo, axis=0, keepdims=True)
    peak = np.max(np.abs(stereo))
    stereo *= (10.0 ** (PEAKS["ambient"] / 20.0)) / (peak + 1e-9)
    return stereo


def write_wav(path: Path, x: np.ndarray):
    path.parent.mkdir(parents=True, exist_ok=True)
    arr = np.asarray(x, dtype=np.float64)
    if arr.ndim == 1:
        ch = 1
        data = arr
    else:
        ch = arr.shape[1]
        data = arr.reshape(-1)
    data = np.clip(data, -1.0, 1.0)
    pcm = np.round(data * 32767.0).astype("<i2")
    with wave.open(str(path), "wb") as w:
        w.setnchannels(ch)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())


def read_wav(path: Path):
    with wave.open(str(path), "rb") as w:
        ch = w.getnchannels()
        sr = w.getframerate()
        n = w.getnframes()
        raw = w.readframes(n)
    data = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    if ch > 1:
        data = data.reshape(-1, ch)
    return data, sr, ch


def generate():
    sfx = build_sfx()
    ambient = build_ambient()
    OUT.mkdir(parents=True, exist_ok=True)
    for name in NAMES:
        if name == "ambient":
            write_wav(OUT / "ambient.wav", ambient)
        else:
            write_wav(OUT / f"{name}.wav", np.asarray(sfx[name], dtype=np.float64))
    print(f"generated {len(NAMES)} wav files -> {OUT}")


def check(write_report: bool = True) -> int:
    rows = []
    fails = []
    for name in NAMES:
        p = OUT / f"{name}.wav"
        if not p.exists():
            fails.append(f"missing {name}.wav")
            rows.append((name, 0.0, 0, 0.0, 0.0, 0.0, 0, "MISSING"))
            continue
        data, sr, ch = read_wav(p)
        mono = data if data.ndim == 1 else np.mean(data, axis=1)
        n = len(mono)
        dur = n / sr if sr else 0.0
        peak = float(np.max(np.abs(data))) if n else 0.0
        rms = float(np.sqrt(np.mean(mono * mono))) if n else 0.0
        dc = float(np.mean(mono)) if n else 0.0
        clip = int(np.sum(np.abs(data) >= 0.9999))
        peak_db = 20 * math.log10(max(peak, 1e-9))
        rms_db = 20 * math.log10(max(rms, 1e-9))
        if sr != SR:
            fails.append(f"{name}: sample rate {sr} != {SR}")
        if ch not in (1, 2):
            fails.append(f"{name}: channels {ch}")
        if rms < 1e-4:
            fails.append(f"{name}: silent (rms={rms:.6f})")
        if peak_db > -0.9:
            fails.append(f"{name}: peak {peak_db:.2f} dBFS too hot")
        if clip > 0:
            fails.append(f"{name}: {clip} clipped samples")
        if abs(dc) > 0.01:
            fails.append(f"{name}: DC {dc:.4f}")
        note = ""
        if name == "ambient":
            if not (12.0 <= dur <= 16.1):
                fails.append(f"ambient: duration {dur:.2f}s outside 12-16s")
            step = float(np.mean(np.abs(np.diff(data, axis=0)))) if ch > 1 else float(np.mean(np.abs(np.diff(mono))))
            seam = float(np.max(np.abs(data[0] - data[-1]))) if ch > 1 else float(abs(mono[0] - mono[-1]))
            ratio = seam / (step + 1e-9)
            if ratio > 6.0:
                fails.append(f"ambient: seam discontinuity {ratio:.2f}x average step")
            note = f"seam={ratio:.2f}x step"
        rows.append((name, dur, ch, peak_db, rms_db, dc, clip, note))

    print(f"{'name':<14} {'dur(s)':>7} {'ch':>3} {'peak dB':>8} {'rms dB':>8} {'DC':>8} {'clip':>5}  notes")
    for name, dur, ch, pk, rms, dc, clip, note in rows:
        print(f"{name:<14} {dur:7.3f} {ch:3d} {pk:8.2f} {rms:8.2f} {dc:8.4f} {clip:5d}  {note}")
    if fails:
        print("\nFAIL:")
        for f in fails:
            print(" -", f)
    else:
        print("\nOK: 26 files present, non-silent, peaks <= -1 dBFS, no clipping, ambient loop seam OK.")

    if write_report:
        REPORT.parent.mkdir(parents=True, exist_ok=True)
        lines = [
            "# 《僵尸危机》音频报告",
            "",
            "由 `tools/gen_audio.py` 程序化合成（确定性、自包含、无外部采样）。48 kHz / 16-bit PCM；SFX 单声道，`ambient` 立体声。",
            "环境循环 16 秒，全部元素按循环长度周期化构造（周期化带限噪声 + 整数周期正弦 + 循环内衰减的金属轻响），首尾天然连续。",
            "",
            "## 复现",
            "",
            "```powershell",
            "cd games/zombie-crisis",
            "python tools/gen_audio.py          # 生成 26 条 WAV 并校验",
            "python tools/gen_audio.py --check  # 仅校验并刷新本报告",
            "```",
            "",
            "## 校验结果",
            "",
            "| 名称 | 时长(s) | 声道 | 峰值(dBFS) | RMS(dBFS) | DC | 削波 | 备注 |",
            "|---|---:|---:|---:|---:|---:|---:|---|",
        ]
        for name, dur, ch, pk, rms, dc, clip, note in rows:
            lines.append(f"| `{name}` | {dur:.3f} | {ch} | {pk:.2f} | {rms:.2f} | {dc:.4f} | {clip} | {note} |")
        lines += ["", "## 设计说明", ""]
        for name in NAMES:
            lines.append(f"- **{name}**：{DESCS[name]}")
        lines += ["", "结论：" + ("全部 26 条通过校验。" if not fails else "存在失败项：" + "; ".join(fails))]
        REPORT.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"report -> {REPORT}")
    return 0 if not fails else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--no-report", action="store_true")
    args = ap.parse_args()
    if args.list:
        for name in NAMES:
            print(f"{name:<14} {DESCS[name]}")
        return 0
    if args.check:
        return check(write_report=not args.no_report)
    generate()
    return check(write_report=not args.no_report)


if __name__ == "__main__":
    sys.exit(main())
