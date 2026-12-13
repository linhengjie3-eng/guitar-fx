#!/usr/bin/env python3
"""
生成“物理建模拨弦”的吉他 DI 演示音频（Karplus-Strong），比正弦叠加更接近真实吉他。

输出：out/demo_v2_di.wav（48kHz / 16bit / 单声道）
然后可以过效果器：
    out\\render_wav.exe out\\demo_v2_di.wav out\\demo_v2_crunch.wav crunch

依赖：numpy
"""
import math
import os
import wave

import numpy as np

SR = 48000
DURATION = 8.0
OUT_PATH = "out/demo_v2_di.wav"


def midi_to_hz(m: int) -> float:
    return 440.0 * (2.0 ** ((m - 69) / 12.0))


def ks_note(buf: np.ndarray, start: int, midi: int, dur: float, amp: float, palm: bool, seed: int) -> None:
    """Karplus-Strong 拨弦，直接叠加到 buf。"""
    f0 = midi_to_hz(midi)
    n_delay = max(2, int(round(SR / f0)))
    rng = np.random.default_rng(seed)

    # 初始波形：1/h 谐波 + 拨弦位置梳状加权 + 随机相位。
    # 比白噪声激励更接近真实弦的振动形态（基频强、谐波自然）。
    H = min(24, max(2, n_delay // 2))
    idxs = np.arange(n_delay)
    exc = np.zeros(n_delay, dtype=np.float32)
    phases = rng.uniform(0.0, 2.0 * math.pi, H)
    pick_pos = 0.14 if not palm else 0.24   # 拨弦点：越靠近琴桥越亮
    for h in range(1, H + 1):
        amp_h = math.sin(math.pi * h * pick_pos) / (h ** 0.85)
        exc += (amp_h * np.sin(2.0 * math.pi * h * idxs / n_delay + phases[h - 1])).astype(np.float32)
    rms = float(np.sqrt(np.mean(exc * exc))) + 1e-9
    exc *= 1.0 / rms

    if palm:  # 闷音：额外低通，去掉刺耳高频
        lp = 0.0
        for i in range(n_delay):
            lp += 0.25 * (exc[i] - lp)
            exc[i] = lp

    T60 = 0.12 if palm else 1.6  # 振幅衰减到 0.1% 的时间（秒）
    damp = 0.001 ** (1.0 / (T60 * SR))  # 每采样衰减系数

    n = int(dur * SR)
    if start >= len(buf):
        return
    n = min(n, len(buf) - start)
    idx = 0
    lp_state = 0.0
    for i in range(n):
        v = float(exc[idx])
        nxt = float(exc[(idx + 1) % n_delay])
        # 环路低通 + 阻尼：高频衰减稍快，避免金属感，但保留拨弦亮度
        lp_state += 0.10 * (0.5 * (v + nxt) - lp_state)
        exc[idx] = damp * lp_state
        idx = (idx + 1) % n_delay
        buf[start + i] += v * amp

    # 拨片/指甲的瞬态（2ms 高通噪声），增加真实拨弦攻击感
    click_len = min(int(0.002 * SR), n)
    click_rng = np.random.default_rng(seed * 7 + 1)
    click = np.diff(click_rng.normal(0.0, 1.0, click_len).astype(np.float32), prepend=0.0)
    buf[start:start + click_len] += click * (amp * 0.25)


def biquad_coeffs(kind: str, f0: float, gain_db: float, q: float = 0.707):
    """RBJ cookbook 系数（返回 b, a，均已归一化）。"""
    A = 10.0 ** (gain_db / 40.0)
    w0 = 2.0 * math.pi * f0 / SR
    cw, sw = math.cos(w0), math.sin(w0)
    if kind == "highpass":
        alpha = sw / (2.0 * q)
        b = [(1 + cw) / 2, -(1 + cw), (1 + cw) / 2]
        a = [1 + alpha, -2 * cw, 1 - alpha]
    elif kind == "lowpass":
        alpha = sw / (2.0 * q)
        b = [(1 - cw) / 2, 1 - cw, (1 - cw) / 2]
        a = [1 + alpha, -2 * cw, 1 - alpha]
    elif kind == "peaking":
        alpha = sw / (2.0 * q)
        b = [1 + alpha * A, -2 * cw, 1 - alpha * A]
        a = [1 + alpha / A, -2 * cw, 1 - alpha / A]
    elif kind == "lowshelf":
        alpha = sw * 0.5 * math.sqrt((A + 1 / A) * (1 / 1.0 - 1.0) + 2.0)
        sa = 2.0 * math.sqrt(A) * alpha
        b = [A * ((A + 1) - (A - 1) * cw + sa),
             2 * A * ((A - 1) - (A + 1) * cw),
             A * ((A + 1) - (A - 1) * cw - sa)]
        a = [(A + 1) + (A - 1) * cw + sa,
             -2 * ((A - 1) + (A + 1) * cw),
             (A + 1) + (A - 1) * cw - sa]
    else:
        raise ValueError(kind)
    a0 = a[0]
    return np.array(b) / a0, np.array(a) / a0


def apply_biquad(x: np.ndarray, b: np.ndarray, a: np.ndarray) -> np.ndarray:
    y = np.zeros_like(x)
    x1 = x2 = y1 = y2 = 0.0
    for i, v in enumerate(x):
        out = b[0] * v + b[1] * x1 + b[2] * x2 - a[1] * y1 - a[2] * y2
        x2, x1 = x1, v
        y2, y1 = y1, out
        y[i] = out
    return y


def write_wav(path: str, mix: np.ndarray) -> None:
    peak = float(np.max(np.abs(mix)))
    if peak > 1e-6:
        mix *= 0.5 / peak
    fade = int(0.05 * SR)
    if fade > 0:
        mix[-fade:] *= np.linspace(1.0, 0.0, fade, dtype=np.float32)
    pcm = np.clip(mix * 32767.0, -32768, 32767).astype("<i2")
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())
    print(f"wrote {path}: {len(mix) / SR:.2f}s")


def make_arpeggio_demo() -> None:
    """清音分解和弦演示：比闷音 riff 更“像人弹的”。"""
    total = int(SR * DURATION)
    mix = np.zeros(total, dtype=np.float32)
    # 4 个和弦，每个 2 秒：E / A / D / G（开放把位常用音）
    chords = [
        [40, 47, 52, 56, 59],  # E
        [45, 52, 57, 61, 64],  # A
        [38, 45, 50, 54, 57],  # D
        [43, 50, 55, 59, 62],  # G
    ]
    # 分解和弦指法（相对和弦内音的索引），每个和弦 8 个八分音符
    pattern = [0, 2, 3, 4, 3, 2, 1, 2]
    seed = 777
    step = 0.25
    for c_index, chord in enumerate(chords):
        base = c_index * 8
        for k in range(8):
            start = int((base + k) * step * SR)
            note = chord[pattern[k] % len(chord)]
            seed += 1
            ks_note(mix, start, note, 1.2, 0.30, False, seed)
        # 和弦头再加一个轻扫弦，让和声更完整
        for j, note in enumerate(chord):
            seed += 1
            ks_note(mix, int(base * step * SR) + int(j * 0.006 * SR), note, 1.6, 0.10, False, seed)

    for kind, f0, gain, q in [
        ("highpass", 55.0, 0.0, 0.707),
        ("lowshelf", 120.0, 1.5, 0.707),
        ("peaking", 420.0, -2.0, 1.0),
        ("peaking", 1800.0, 2.0, 1.0),
        ("peaking", 2600.0, 4.0, 0.7),
        ("lowpass", 9000.0, 0.0, 0.707),
    ]:
        b, a = biquad_coeffs(kind, f0, gain, q)
        mix = apply_biquad(mix, b, a).astype(np.float32)
    write_wav("out/demo_v2_arp_di.wav", mix)


def main() -> None:
    os.makedirs("out", exist_ok=True)
    total = int(SR * DURATION)
    mix = np.zeros(total, dtype=np.float32)

    # 4 小节 × 2 秒（120 BPM，八分音符 = 0.25s）
    # 每小节 8 个八分音符：(根音 MIDI, 是否闷音)
    bars = [
        [(40, True), (40, True), (40, True), (43, False), (40, True), (40, True), (38, False), (40, True)],
        [(40, True), (40, True), (40, True), (43, False), (45, False), (45, True), (43, False), (40, True)],
        [(45, True), (45, True), (45, True), (43, False), (45, True), (45, True), (47, False), (45, True)],
        [(40, True), (40, True), (40, True), (43, False), (45, False), (47, False), (50, False), (52, False)],
    ]

    seed = 12345
    step = 0.25
    for bar_index, bar in enumerate(bars):
        for step_index, (root, palm) in enumerate(bar):
            start = int((bar_index * 8 + step_index) * step * SR)
            # 强力和弦：根音 + 五度（+ 八度），带一点扫弦时间差
            intervals = [0, 7] if palm else [0, 7, 12]
            strum_ms = [0.0, 4.0, 8.0]
            for k, interval in enumerate(intervals):
                offset = int(strum_ms[k] * 0.001 * SR)
                amp = (0.34 if palm else 0.26) / len(intervals)
                dur = 0.22 if palm else 0.7
                seed += 1
                ks_note(mix, start + offset, root + interval, dur, amp, palm, seed)

    # 简单箱体/人体共鸣 EQ，让 DI 不那么“电”
    for kind, f0, gain, q in [
        ("highpass", 55.0, 0.0, 0.707),
        ("lowshelf", 120.0, 2.0, 0.707),
        ("peaking", 420.0, -2.0, 1.0),
        ("peaking", 1800.0, 2.0, 1.0),
        ("peaking", 2600.0, 5.0, 0.7),
        ("lowpass", 9000.0, 0.0, 0.707),
    ]:
        b, a = biquad_coeffs(kind, f0, gain, q)
        mix = apply_biquad(mix, b, a).astype(np.float32)

    write_wav(OUT_PATH, mix)
    make_arpeggio_demo()


if __name__ == "__main__":
    main()
