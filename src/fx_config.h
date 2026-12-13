#pragma once
// ============================================================================
// 全局配置：声道数、效果链插槽、块大小、内存上限
// 所有模块（Effect / Preset / Chain / Engine）共用这份定义，避免循环依赖。
//
// 编译期选项（可在命令行 / ESP-IDF component 里用 -D 覆盖）：
//   FX_MONO=1            单声道模式（ESP32-S3 等算力/内存紧张的平台，CPU/内存减半）
//   FX_DELAY_MAX_MS      延迟效果最大延迟毫秒数（默认 1350；S3 建议 600）
//   FX_CAB_DEFAULT_TAPS  箱体 IR 默认抽头数（默认 512；S3 建议 128~256）
// ============================================================================
#include <cstddef>
#include <cstdint>

#ifndef FX_MONO
#define FX_MONO 0
#endif

#ifndef FX_DELAY_MAX_MS
#define FX_DELAY_MAX_MS 1350.0f
#endif

#ifndef FX_CAB_DEFAULT_TAPS
#define FX_CAB_DEFAULT_TAPS 512
#endif

namespace fx {

constexpr size_t kNumChannels = (FX_MONO != 0) ? 1 : 2;
constexpr size_t kMaxBlockFrames = 128; // 音频回调单块最大帧数（48kHz 下 2.7ms）
constexpr size_t kMaxParamsPerSlot = 6;

// 延迟效果的最大可读延迟（毫秒）。缓冲区按它分配，参数映射也以它为上界。
constexpr float kDelayMaxMs = FX_DELAY_MAX_MS;

// 箱体 IR 默认抽头数（上限见 CabIr::kMaxTaps = 1024）
constexpr size_t kCabDefaultTaps = FX_CAB_DEFAULT_TAPS;
static_assert(kCabDefaultTaps >= 8 && kCabDefaultTaps <= 1024, "FX_CAB_DEFAULT_TAPS must be 8..1024");

// 效果链插槽顺序 = 固定的信号链顺序：
// 吉他 -> Gate -> EQ -> Drive -> Chorus -> Delay -> Reverb -> Cab -> 输出
enum Slot : uint8_t {
    kSlotGate = 0,
    kSlotEq,
    kSlotDrive,
    kSlotChorus,
    kSlotDelay,
    kSlotReverb,
    kSlotCab,
    kNumSlots
};

} // namespace fx
