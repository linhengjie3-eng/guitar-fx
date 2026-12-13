#pragma once
// ============================================================================
// ESP32-S3 音频输出：I2S 只开 TX（ESP-IDF 5.x）
//
// 硬件假设：
//   - DAC 模块（UDA1334A / PCM5102A）三线 I2S，不需要 MCLK
//   - ESP32-S3 做主：输出 BCLK / WS / DOUT
//
// 引脚定义统一在 bsp_pins.h。
// ============================================================================
#include <cstddef>
#include <cstdint>

#include "bsp_pins.h"
#include "freertos/FreeRTOS.h"

// 初始化 I2S TX（默认 48kHz、32bit slot、立体声）。成功返回 true。
bool audio_i2s_init(uint32_t sampleRate, size_t framesPerBlock);

// 写一块交错 int32 数据（frames 帧 × 2 声道）。
bool audio_i2s_write(const int32_t* src, size_t frames, TickType_t timeout);