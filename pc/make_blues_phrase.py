#!/usr/bin/env python3
"""
生成一条 E 小调布鲁斯乐句（单音 lead，带推弦/揉弦），作为效果器试听 DI。

输出：out/blues_di.wav（48kHz / 16bit / 单声道）
然后过效果器：
    out\\render_wav.exe out\\blues_di.wav out\\blues_gdd.wav gdd
    out\\render_wav.exe out\\blues_di.wav out\\blues_gdd_wet.wav gddw

依赖：numpy
"""
import math
import os
import random
import wave

import numpy as np

from make_guitar_demo import SR, apply_biquad, biquad_coeffs

DURATION = 8.0


def midi_to_hz(m: float) -> float:
    return 440.0 * (2.0 ** ((m - 69.0) / 12.0))


def ks_raw(midi: float, dur: float, seed: int) -> np.ndarray:
    """生成一段原始 Karplus-Strong 拨弦波形（固定音高）。"""
    f0 = midi_to_hz(midi)
    n_delay = max(2, int(round(SR / f0)))
    rng = np.random.default_rng(seed)

    H = min(24, max(2, n_delay // 2))
    idxs = np.arange(n_delay)
    exc = np.zeros(n_delay, dtype=np.float32)
    phases = rng.uniform(0.0, 2.0 * math.pi, H)
    pick_pos = 0.15
    for h in range(1, H + 1):
        amp_h = math.sin(math.pi * h * pick_pos) / (h ** 0.9)
        exc += (amp_h * np.sin(2.0 * math.pi * h * idxs / n_delay + phases[h - 1])).astype(np.float32)
    rms = float(np.sqrt(np.mean(exc * exc))) + 1e-9
    exc *= 1.0 / rms

    n = int(dur * SR)
    out = np.zeros(n, dtype=np.float32)
    idx = 0
    lp_state = 0.0
    damp = 0.001 ** (1.0 / (1.8 * SR))
    for i in range(n):
        v = float(exc[idx])
        nxt = float(exc[(idx + 1) % n_delay])
        lp_state += 0.12 * (0.5 * (v + nxt) - lp_state)
        exc[idx] = damp * lp_state
        idx = (idx + 1) % n_delay
        out[i] = v
    return out


def add_expression(mix: np.ndarray, start: float, midi_from: float, midi_to: float, dur: float,
                   amp: float, seed: int, vibrato: bool, rng: random.Random) -> None:
    """把一个音符叠加到 mix：支持推弦（midi_from -> midi_to）和揉弦。"""
    start_sample = int(start * SR)
    if start_sample >= len(mix):
        return
    semis = midi_to - midi_from
    max_ratio = 2.0 ** (max(0.0, semis) / 12.0)
    raw = ks_raw(midi_from, dur * max_ratio + 0.4, seed)

    n = int(dur * SR)
    pos = 0.0
    bend_start = dur * 0.18
    bend_len = max(0.08, dur * 0.26)
    for i in range(n):
        t = i / SR
        semis_now = 0.0
        if abs(semis) > 1e-6:
            u = (t - bend_start) / bend_len
            u = min(1.0, max(0.0, u))
            curve = u * u * (3.0 - 2.0 * u)  # smoothstep：推弦/滑弦更自然
            semis_now = semis * curve
        vib = 0.0
        if vibrato and t > dur * 0.35:
            vib = 0.006 * math.sin(2.0 * math.pi * 5.2 * t)  # 约 ±10 音分

        ratio = (2.0 ** (semis_now / 12.0)) * (1.0 + vib)
        idx = int(pos)
        if idx + 1 >= len(raw):
            break
        frac = pos - idx
        s = float(raw[idx]) * (1.0 - frac) + float(raw[idx + 1]) * frac
        if start_sample + i >= len(mix):
            break
        mix[start_sample + i] += s * amp
        pos += ratio

    # 拨片瞬态
    click_len = min(int(0.0015 * SR), n)
    click_rng = np.random.default_rng(seed * 13 + 5)
    click = np.diff(click_rng.normal(0.0, 1.0, click_len).astype(np.float32), prepend=0.0)
    end = min(start_sample + click_len, len(mix))
    mix[start_sample:end] += click[:end - start_sample] * (amp * 0.3)


def main() -> None:
    os.makedirs("out", exist_ok=True)
    total = int(SR * DURATION)
    mix = np.zeros(total, dtype=np.float32)
    rng = random.Random(42)

    # (开始秒, 起点音, 终点音, 时长, 音量, 揉弦)  —— E 小调布鲁斯
    # 音名：E3=52, G3=55, A3=57, Bb3=58, B3=59, D4=62, E4=64, G4=67
    phrase = [
        (0.00, 52, 52, 0.42, 0.85, False),  # E3
        (0.48, 55, 55, 0.30, 0.80, False),  # G3
        (0.85, 57, 57, 0.28, 0.80, False),  # A3
        (1.20, 58, 58, 0.26, 0.80, False),  # Bb3（蓝调音）
        (1.52, 59, 62, 0.62, 0.95, False),  # B3 推弦到 D4
        (2.25, 59, 59, 0.35, 0.80, True),   # B3 揉弦
        (2.70, 57, 57, 0.30, 0.80, False),  # A3
        (3.05, 55, 55, 0.30, 0.80, False),  # G3
        (3.40, 52, 55, 0.70, 0.95, False),  # E3 推弦到 G3（小三度）
        (4.20, 57, 57, 0.55, 0.85, True),   # A3 长揉弦
        (4.85, 55, 55, 0.25, 0.78, False),  # G3
        (5.15, 52, 52, 0.28, 0.80, False),  # E3
        (5.48, 50, 50, 0.30, 0.78, False),  # D3
        (5.82, 52, 52, 0.30, 0.80, False),  # E3
        (6.18, 57, 57, 0.50, 0.82, True),   # A3
        (6.75, 62, 62, 0.35, 0.85, True),   # D4
        (7.15, 59, 59, 0.25, 0.78, False),  # B3
        (7.42, 57, 57, 0.25, 0.78, False),  # A3
        (7.68, 52, 52, 0.30, 0.80, False),  # E3 收尾
    ]

    seed = 100
    for start, m_from, m_to, dur, amp, vib in phrase:
        seed += 1
        # 人性化：时间 ±8ms、音量 ±6%
        t = max(0.0, start + rng.uniform(-0.008, 0.008))
        a = amp * rng.uniform(0.94, 1.06)
        add_expression(mix, t, m_from, m_to, dur, a, seed, vib, rng)

    # 电吉他 DI 的频响塑形：去低频浑浊、保留中频咬字
    for kind, f0, gain, q in [
        ("highpass", 80.0, 0.0, 0.707),
        ("lowshelf", 120.0, 1.0, 0.707),
        ("peaking", 400.0, -2.0, 1.0),
        ("peaking", 1200.0, 3.0, 0.9),
        ("peaking", 2800.0, 2.0, 0.8),
        ("lowpass", 7500.0, 0.0, 0.707),
    ]:
        b, a = biquad_coeffs(kind, f0, gain, q)
        mix = apply_biquad(mix, b, a).astype(np.float32)

    peak = float(np.max(np.abs(mix)))
    if peak > 1e-6:
        mix *= 0.5 / peak
    fade = int(0.05 * SR)
    mix[-fade:] *= np.linspace(1.0, 0.0, fade, dtype=np.float32)

    path = "out/blues_di.wav"
    pcm = np.clip(mix * 32767.0, -32768, 32767).astype("<i2")
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())
    print(f"wrote {path}: {len(mix) / SR:.2f}s, peak=0.5")


if __name__ == "__main__":
    main()
