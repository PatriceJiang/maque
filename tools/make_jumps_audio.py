"""生成 samples/jumps（微信小游戏《跳一跳》复刻）的短音效（确定性、无外部素材）。

  * 全部 44100Hz / 16-bit / mono WAV，写到 samples/jumps/audio；
  * 蓄力 loop 是整周期正弦（0.4s × 180Hz 恰好 72 个周期）→ 循环点无爆音，
    游戏里用 audio_set_pitch 随蓄力升高音调（原版手感）；
  * 只依赖 Python 标准库，重跑逐字节确定。

用法： python tools/make_jumps_audio.py
"""
from __future__ import annotations

import math
import os
import random
import struct
import wave

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OUT = os.path.join(ROOT, "samples", "jumps", "audio")
RATE = 44100


def write(name: str, samples: list[float]) -> None:
    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, name)
    n = len(samples)
    # 首尾 1.5ms 淡入淡出，避免非循环音效的起止爆音（loop 素材自己保证整周期）
    fade = min(n // 2, int(RATE * 0.0015))
    out = list(samples)
    for i in range(fade):
        k = i / max(1, fade)
        out[i] *= k
        out[-1 - i] *= k
    peak = max(1e-9, max(abs(s) for s in out))
    data = b"".join(struct.pack("<h", int(max(-1.0, min(1.0, s / peak * 0.9)) * 32767)) for s in out)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(data)
    print(f"  {name:20s} {n / RATE:5.2f}s  {os.path.getsize(path)} bytes")


def tri(phase: float) -> float:
    p = phase % 1.0
    return 4.0 * abs(p - 0.5) - 1.0


def sine(phase: float) -> float:
    return math.sin(2.0 * math.pi * phase)


def note(freq: float, dur: float, decay: float = 4.0, harm: float = 0.25,
         wave_fn=sine, vel: float = 0.8, attack: float = 0.004) -> list[float]:
    """一个带指数衰减的音符（music-box / chime 用）。"""
    n = int(RATE * dur)
    out = []
    for i in range(n):
        t = i / RATE
        amp = (t / attack if t < attack else 1.0) * math.exp(-decay * t)
        base = wave_fn(freq * t)
        hi = sine(freq * 2.0 * t) * harm + sine(freq * 3.0 * t) * harm * 0.35
        out.append((base + hi) * amp * vel)
    return out


def place(dst: list[float], src: list[float], at: float) -> None:
    """把 src 叠加到 dst 的 at 秒位置（自动扩展长度）。"""
    start = int(at * RATE)
    need = start + len(src)
    if need > len(dst):
        dst.extend([0.0] * (need - len(dst)))
    for i, v in enumerate(src):
        dst[start + i] += v


def sweep(f0: float, f1: float, dur: float, amp_fn, wave_fn=sine, harm: float = 0.0) -> list[float]:
    n = int(RATE * dur)
    out = []
    phase = 0.0
    for i in range(n):
        t = i / RATE
        k = i / max(1, n - 1)
        f = f0 * (f1 / f0) ** k
        phase += f / RATE
        out.append((wave_fn(phase) + sine(phase * 2.0) * harm) * amp_fn(t, dur))
    return out


def noise(dur: float, seed: int, amp_fn, lowpass: float = 0.9) -> list[float]:
    rng = random.Random(seed)
    out = []
    last = 0.0
    for i in range(int(RATE * dur)):
        t = i / RATE
        v = rng.uniform(-1.0, 1.0)
        last = last * lowpass + v * (1.0 - lowpass)
        out.append(last * amp_fn(t, dur))
    return out


def mix(*tracks: list[float]) -> list[float]:
    n = max(len(t) for t in tracks)
    out = [0.0] * n
    for tr in tracks:
        for i, v in enumerate(tr):
            out[i] += v
    return out


def make_sfx() -> None:
    # 开始：三连上行清脆铃音
    s: list[float] = []
    place(s, note(659.25, 0.18, 7.0, 0.35), 0.00)
    place(s, note(783.99, 0.18, 7.0, 0.35), 0.08)
    place(s, note(1046.50, 0.40, 5.5, 0.4), 0.16)
    write("start.wav", s)

    # 蓄力 loop：0.4s，180Hz 整周期三角+正弦；首尾同相，loop 无缝
    n = int(RATE * 0.4)
    loop = []
    for i in range(n):
        t = i / RATE
        v = tri(180.0 * t) * 0.55 + sine(180.0 * t) * 0.35 + sine(360.0 * t) * 0.10
        # 轻微颤动增加“充能”感（调制周期 0.2s，整周期）
        v *= 0.90 + 0.10 * sine(5.0 * t)
        loop.append(v * 0.85)
    # 用自定义写盘避免首尾淡入淡出破坏循环
    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, "charge_loop.wav")
    peak = max(1e-9, max(abs(x) for x in loop))
    data = b"".join(struct.pack("<h", int(max(-1.0, min(1.0, x / peak * 0.72)) * 32767)) for x in loop)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(data)
    print(f"  {'charge_loop.wav':20s} {len(loop) / RATE:5.2f}s  {os.path.getsize(path)} bytes")

    # 起跳：向上弹的短滑音 + 一点气流
    jump = sweep(240.0, 760.0, 0.24, lambda t, d: (1.0 - t / d) ** 1.4 * 0.7, wave_fn=tri, harm=0.25)
    air = noise(0.20, 7, lambda t, d: (1.0 - t / d) ** 2.2 * 0.28, lowpass=0.55)
    write("jump.wav", mix(jump, air))

    # 落地：闷响
    thump = sweep(170.0, 90.0, 0.14, lambda t, d: (1.0 - t / d) ** 2.0 * 0.9, wave_fn=tri, harm=0.1)
    click = noise(0.08, 13, lambda t, d: (1.0 - t / d) ** 3.0 * 0.30, lowpass=0.8)
    write("land.wav", mix(thump, click))

    # 完美：三连亮音（E6-G6-C7）
    p: list[float] = []
    place(p, note(1318.51, 0.16, 8.0, 0.45, vel=0.65), 0.00)
    place(p, note(1567.98, 0.16, 8.0, 0.45, vel=0.65), 0.055)
    place(p, note(2093.00, 0.38, 6.0, 0.5, vel=0.75), 0.11)
    write("perfect.wav", p)

    # 特殊盒（井盖/便利店）：收银叮咚
    b: list[float] = []
    place(b, note(1567.98, 0.16, 9.0, 0.5, vel=0.7), 0.0)
    place(b, note(2093.00, 0.30, 6.0, 0.5, vel=0.8), 0.11)
    place(b, note(2637.02, 0.35, 7.0, 0.4, vel=0.5), 0.18)
    write("bonus.wav", b)

    # 音乐盒：完整的八音盒小旋律（C6 E6 G6 C7 B6 G6 C7）
    m: list[float] = []
    for at, f in ((0.00, 1046.50), (0.12, 1318.51), (0.24, 1567.98), (0.36, 2093.00),
                  (0.50, 1975.53), (0.62, 1567.98), (0.74, 2093.00)):
        place(m, note(f, 0.44, 5.5, 0.45, vel=0.72, attack=0.002), at)
        place(m, note(f * 2.0, 0.22, 9.0, 0.2, vel=0.18, attack=0.002), at)
    write("music.wav", m)

    # 失败：下行滑音 + 落地闷响
    fail = sweep(440.0, 110.0, 0.46, lambda t, d: (1.0 - t / d) ** 1.2 * 0.65, wave_fn=tri, harm=0.2)
    thud = noise(0.30, 21, lambda t, d: (1.0 - t / d) ** 2.5 * 0.45, lowpass=0.92)
    write("fail.wav", mix(fail, thud))


def main() -> int:
    make_sfx()
    print(f"jumps audio -> {OUT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
