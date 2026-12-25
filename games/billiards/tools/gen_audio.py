#!/usr/bin/env python3
"""MAQUE 8-BALL 程序化音效与环境音乐（纯标准库、确定性）。

    python3 tools/gen_audio.py

输出 assets/audio/*.wav（16-bit 单声道 PCM）。不依赖采样素材；同一输入逐字节一致。
"""
import math
import os
import random
import struct
import wave

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
OUT = os.path.join(ROOT, 'assets', 'audio')
TAU = math.pi * 2.0
rng = random.Random(20261225)


def write_wav(name, rate, samples):
    os.makedirs(OUT, exist_ok=True)
    peak = max(1e-9, max(abs(s) for s in samples))
    target = 0.82
    scale = target / peak if peak > target else 1.0
    data = bytearray()
    for s in samples:
        v = max(-1.0, min(1.0, s * scale))
        data += struct.pack('<h', int(round(v * 32767)))
    path = os.path.join(OUT, name)
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(data))
    return len(samples)


def env_ad(t, dur, attack=0.004, decay=4.0):
    if t < 0 or t > dur:
        return 0.0
    a = t / attack if attack > 0 and t < attack else 1.0
    return a * math.exp(-decay * t)


def noise():
    return rng.uniform(-1.0, 1.0)


def make_cue():
    rate = 44100
    dur = 0.22
    n = int(rate * dur)
    out = []
    for i in range(n):
        t = i / rate
        thump = math.sin(TAU * (150 - 60 * t) * t) * env_ad(t, dur, 0.002, 26)
        body = math.sin(TAU * 620 * t) * env_ad(t, dur, 0.001, 60) * 0.5
        click = noise() * env_ad(t, dur, 0.0005, 180) * 0.8
        out.append(thump * 1.0 + body + click)
    return rate, out


def make_clack():
    rate = 44100
    dur = 0.11
    n = int(rate * dur)
    out = []
    for i in range(n):
        t = i / rate
        ping = (math.sin(TAU * 2450 * t) + 0.6 * math.sin(TAU * 3720 * t) + 0.35 * math.sin(TAU * 5300 * t)) * env_ad(t, dur, 0.0006, 55)
        tick = noise() * env_ad(t, dur, 0.0004, 180) * 0.9
        low = math.sin(TAU * 480 * t) * env_ad(t, dur, 0.001, 65) * 0.4
        out.append(ping * 0.8 + tick + low)
    return rate, out


def make_rail():
    rate = 44100
    dur = 0.16
    n = int(rate * dur)
    out = []
    for i in range(n):
        t = i / rate
        thud = (math.sin(TAU * 235 * t) + 0.5 * math.sin(TAU * 470 * t)) * env_ad(t, dur, 0.002, 32)
        tick = noise() * env_ad(t, dur, 0.0006, 90) * 0.4
        out.append(thud + tick)
    return rate, out


def make_pocket():
    rate = 44100
    dur = 0.42
    n = int(rate * dur)
    out = []
    for i in range(n):
        t = i / rate
        f = 210 * math.exp(-t * 2.2) + 55
        body = math.sin(TAU * f * t) * env_ad(t, dur, 0.003, 10)
        rumble = math.sin(TAU * 82 * t) * env_ad(t, dur, 0.02, 9) * 0.45
        roll = noise() * env_ad(t, dur, 0.01, 14) * 0.25
        out.append(body + rumble + roll)
    return rate, out


def make_tone_seq(notes, dur_each, wave_fn, rate=44100, gap=0.0):
    total = dur_each * len(notes) + 0.25
    n = int(rate * total)
    out = [0.0] * n
    start = 0.0
    for f, amp in notes:
        s0 = int(start * rate)
        length = int(dur_each * rate)
        for i in range(length):
            t = i / rate
            if s0 + i >= n:
                break
            out[s0 + i] += wave_fn(f, t, dur_each) * amp
        start += dur_each + gap
    return rate, out


def bell_wave(f, t, dur):
    env = math.exp(-3.2 * t) * (1 - min(1.0, t / 0.004))
    return (math.sin(TAU * f * t) + 0.35 * math.sin(TAU * f * 2.0 * t) * math.exp(-6 * t) + 0.12 * math.sin(TAU * f * 3.0 * t)) * env


def soft_saw(f, t, dur):
    env = (1 - min(1.0, t / 0.01)) * math.exp(-6.0 * t)
    x = 0.0
    for k in range(1, 5):
        x += math.sin(TAU * f * k * t) / k
    return x * env


def make_foul():
    notes = [(392, 1.0), (330, 1.0), (262, 0.9)]
    return make_tone_seq(notes, 0.13, lambda f, t, d: soft_saw(f, t, d) * 0.7, gap=0.0)


def make_turn():
    notes = [(784, 0.5), (1046, 0.45)]
    return make_tone_seq(notes, 0.07, bell_wave, gap=0.01)


def make_win():
    notes = [(523.25, 0.8), (659.25, 0.8), (783.99, 0.85), (1046.5, 1.0), (1318.5, 0.8)]
    return make_tone_seq(notes, 0.11, bell_wave, gap=0.02)


def make_lose():
    notes = [(392.0, 0.8), (349.23, 0.8), (293.66, 0.85), (261.63, 0.9)]
    return make_tone_seq(notes, 0.17, lambda f, t, d: (math.sin(TAU * f * t) + 0.3 * math.sin(TAU * f * 2 * t)) * math.exp(-3.5 * t) * (1 - min(1.0, t / 0.01)), gap=0.02)


def midi(note):
    return 440.0 * (2.0 ** ((note - 69) / 12.0))


def make_ambience():
    """16 秒柔和 lounge 循环：4 个 4 秒和弦 + EP 分解 + 轻刷子/底鼓；尾音回卷保证循环无缝。"""
    rate = 22050
    dur = 16.0
    N = int(rate * dur)
    buf = [0.0] * N

    def add(idx, val):
        buf[idx % N] += val

    chords = [
        [48, 55, 59, 64],   # Cmaj7
        [45, 52, 55, 60],   # Am7
        [50, 57, 60, 65],   # Dm7
        [43, 50, 53, 59],   # G7
    ]
    # 柔和铺底 pad（交叉淡入淡出 0.7s）
    for ci, chord in enumerate(chords):
        t0 = ci * 4.0
        start = int(t0 * rate)
        length = int(4.9 * rate)
        for i in range(length):
            t = i / rate
            env = 1.0
            if t < 0.7:
                env = t / 0.7
            elif t > 4.0:
                env = max(0.0, 1.0 - (t - 4.0) / 0.9)
            trem = 0.85 + 0.15 * math.sin(TAU * 0.22 * t + ci * 0.8)
            s = 0.0
            for ni, note in enumerate(chord):
                f = midi(note)
                det = 1.0 + (ni - 1.5) * 0.0015
                s += math.sin(TAU * f * det * t + ni * 0.7) + 0.18 * math.sin(TAU * f * 2.0 * t)
            add(start + i, s * env * trem * 0.035)

    # EP 分解和弦：八分音符律动（offbeat 轻微 swing），从和弦音里取音
    beat = 0.5  # 60 BPM 的一半 = 0.5s 一拍；八分=0.25s
    pattern = [0, 2, 1, 3, 2, 1, 3, 2, 0, 2, 1, 3, 2, 3, 1, 2]
    for ci, chord in enumerate(chords):
        for k in range(16):
            t0 = ci * 4.0 + k * 0.25
            if k % 2 == 1:
                t0 += 0.035  # swing
            note = chord[pattern[(k + ci * 3) % len(pattern)] % len(chord)] + 12
            f = midi(note)
            amp = 0.14 if k % 4 == 0 else (0.10 if k % 2 == 0 else 0.075)
            length = int(1.6 * rate)
            start = int(t0 * rate)
            for i in range(length):
                t = i / rate
                env = math.exp(-4.2 * t) * (1 - min(1.0, t / 0.006))
                val = (math.sin(TAU * f * t) + 0.28 * math.sin(TAU * f * 2.0 * t) * math.exp(-7 * t)
                       + 0.10 * math.sin(TAU * f * 3.01 * t) * math.exp(-9 * t)) * env * amp
                add(start + i, val)

    # 低音：每小节 1、3 拍（根音 + 五度）
    bass_notes = [36, 33, 38, 31]
    for ci, note in enumerate(bass_notes):
        for b in range(4):
            if b % 2 == 0:
                f = midi(note if b == 0 else note + 7)
                length = int(0.5 * rate)
                start = int((ci * 4.0 + b) * rate)
                for i in range(length):
                    t = i / rate
                    env = math.exp(-6.0 * t) * (1 - min(1.0, t / 0.01))
                    add(start + i, math.sin(TAU * f * t) * env * 0.20)

    # 轻底鼓 + 刷子噪声（音量低，只给律动）
    nrng = random.Random(9917)
    for b in range(64):  # 4 小节 × 16 拍
        t0 = b * 0.25
        if b % 4 == 0:
            f0 = 110.0
            for i in range(int(0.12 * rate)):
                t = i / rate
                f = f0 * math.exp(-t * 18) + 42
                add(int(t0 * rate) + i, math.sin(TAU * f * t) * math.exp(-22 * t) * 0.11)
        if b % 2 == 1:
            for i in range(int(0.05 * rate)):
                t = i / rate
                add(int(t0 * rate) + i, nrng.uniform(-1, 1) * math.exp(-55 * t) * 0.022)

    # 去掉可能的直流并轻微软限幅
    mean = sum(buf) / N
    buf = [max(-0.95, min(0.95, (v - mean) * 1.35)) for v in buf]
    return rate, buf


def main():
    gens = [
        ('cue.wav', make_cue), ('clack.wav', make_clack), ('rail.wav', make_rail),
        ('pocket.wav', make_pocket), ('foul.wav', make_foul), ('turn.wav', make_turn),
        ('win.wav', make_win), ('lose.wav', make_lose), ('ambience.wav', make_ambience),
    ]
    total = 0
    for name, fn in gens:
        rate, samples = fn()
        write_wav(name, rate, samples)
        total += len(samples)
        print(f'audio: {name:14s} {rate} Hz  {len(samples) / rate:.2f}s')
    print(f'audio: {len(gens)} files -> assets/audio ({total} frames)')


if __name__ == '__main__':
    main()
