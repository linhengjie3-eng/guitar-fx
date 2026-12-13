#pragma once
// ============================================================================
// 吉他输入：ESP32-S3 内置 ADC（ADC1 通道 0 = GPIO1）
//
// 外部电路（最简）：
//   6.35 输入 → 100nF → GPIO1
//   GPIO1 → 1M → 3.3V
//   GPIO1 → 1M → GND          （偏置到 1.65V）
// ============================================================================
#include <cstddef>
#include <cstdint>

// 初始化 ADC 连续采样（48kHz、12bit）。成功返回 true。
bool adc_input_init(uint32_t sampleRate, size_t framesPerBlock);

// 读一块单声道样本到 dst（float，约 -1..1），超时单位毫秒。成功返回 true。
bool adc_input_read(float* dst, size_t frames, uint32_t timeoutMs);