#!/usr/bin/env python3
"""
分析 PC 离线测试渲染出的 WAV：峰值/RMS/直流偏移、频段能量分布、主要频谱峰。
用法：
    python pc/analyze_wav.py out/demo_clean.wav out/demo_crunch.wav out/demo_lead.wav
依赖：numpy（pip install numpy）
"""
import sys
import wave

import numpy as np


def analyze(path: str) -> None:
    with wave.open(path, "rb") as w:
        channels = w.getnchannels()
        sample_rate = w.getframerate()
        sample_width = w.getsampwidth()
        frames = w.getnframes()
        raw = w.readframes(frames)

    if sample_width != 2:
        print(f"{path}: 仅支持 16bit PCM（当前 {sample_width * 8}bit）")
        return

    data = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    data = data.reshape(-1, channels)
    mono = data.mean(axis=1)
    duration = frames / sample_rate

    peak = float(np.max(np.abs(data)))
    rms = float(np.sqrt(np.mean(mono ** 2)))
    dc = float(np.mean(mono))

    # 取前 2 秒做频谱（加汉宁窗）
    seg = mono[: min(len(mono), int(sample_rate * 2))]
    window = np.hanning(len(seg))
    spec = np.abs(np.fft.rfft(seg * window))
    freqs = np.fft.rfftfreq(len(seg), 1.0 / sample_rate)
    total = float(np.sum(spec ** 2)) + 1e-30

    bands = [(20, 200), (200, 1000), (1000, 3000), (3000, 6000), (6000, 12000), (12000, 20000)]
    band_pct = []
    for lo, hi in bands:
        energy = float(np.sum(spec[(freqs >= lo) & (freqs < hi)] ** 2))
        band_pct.append(100.0 * energy / total)

    # 主要频谱峰（局部极大值里取功率最大的 5 个）
    order = np.argsort(spec)[::-1]
    peaks = []
    for idx in order:
        f = freqs[idx]
        if f < 30:
            continue
        if all(abs(f - p) > 20 for p in peaks):
            peaks.append(f)
        if len(peaks) >= 5:
            break

    print(f"\n{path}")
    print(f"  采样率 {sample_rate} Hz, {channels} 声道, {sample_width * 8} bit, 时长 {duration:.2f}s")
    print(f"  峰值 {peak:.3f}   RMS {rms:.4f}   直流偏移 {dc:+.2e}")
    print("  频段能量占比: " + "  ".join(
        f"{lo}-{hi}Hz {pct:4.1f}%" for (lo, hi), pct in zip(bands, band_pct)))
    print("  主要频谱峰: " + ", ".join(f"{p:.0f}Hz" for p in peaks))


def main() -> int:
    # Windows 控制台默认 GBK，中文会乱码；有 UTF-8 终端时切过去。
    # 如果仍乱码，先执行 `chcp 65001`。
    if hasattr(sys.stdout, "reconfigure"):
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        except Exception:  # noqa: BLE001
            pass

    paths = sys.argv[1:]
    if not paths:
        paths = ["out/demo_clean.wav", "out/demo_crunch.wav", "out/demo_lead.wav"]
    for path in paths:
        try:
            analyze(path)
        except Exception as exc:  # noqa: BLE001 - 命令行工具，打印错误即可
            print(f"{path}: 读取失败: {exc}")
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
