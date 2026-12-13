#pragma once
// ============================================================================
// 效果链（EffectChain）：把 7 个效果器串起来，并处理“旁路”的工程问题
//
// 为什么不能直接把效果器跳过？
//   1. 突然跳过会产生波形不连续 -> 爆音。这里用 15ms 的 dry/wet crossfade。
//   2. 有的效果器有延迟（如 2x 过采样的失真，延迟 15 个采样）。
//      如果旁路时直接跳过，整链延迟会变化；这里对每个插槽做延迟补偿，
//      旁路时干声也延迟同样采样数，保证整链延迟恒定。
//   3. 完全旁路且无延迟时直接跳过效果器，节省 CPU。
//
// 资源失败处理：
//   prepare() 返回 false 表示有内存分配失败。失败的效果器会被标记为
//   “not ready”，process() 中按旁路处理（绝不读空指针）。下次 prepare()
//   会重试分配，适用于上电时堆/SDRAM 尚未就绪的场景。
//
// 线程模型：process() 只在音频线程；setSlotEnabled/applyPreset 由引擎在
// 音频线程内调用（或初始化阶段），slotOn_ 是原子量，UI 也可直接切换。
// ============================================================================
#include <atomic>
#include <cstring>
#include <memory>

#include "audio/effect.h"
#include "audio/param.h"
#include "dsp/delay_line.h"
#include "fx_config.h"
#include "preset/preset.h"

namespace fx {

class EffectChain {
public:
    EffectChain();
    ~EffectChain();
    EffectChain(const EffectChain&) = delete;
    EffectChain& operator=(const EffectChain&) = delete;

    // 非音频线程：创建并初始化全部效果器、分配延迟补偿内存。
    // 返回 false 表示有资源分配失败（失败槽位会被旁路，可再次调用重试）。
    bool prepare(float sampleRate, size_t maxBlockFrames);

    // 清空所有效果器内部状态（延迟线、混响尾音等）
    void reset();

    // 音频线程：原地处理一块立体声数据
    void process(float* const* buf, size_t frames);

    Effect* effect(uint8_t slot);
    const Effect* effect(uint8_t slot) const;
    bool slotReady(uint8_t slot) const;

    // 整链延迟 = 各插槽延迟之和（1x 采样率）
    size_t latencySamples() const { return totalLatency_; }

    // 线程安全：UI/MIDI 线程可随时调用
    void setSlotEnabled(uint8_t slot, bool on);
    bool slotEnabled(uint8_t slot) const;

    // 应用整套预设（只在音频线程或音频未运行时调用）
    void applyPreset(const Preset& preset);

    // 调试：每个槽位最近一块的处理耗时（微秒）。仅 ESP32 目标有效，PC 上返回 0。
    uint32_t slotMicros(uint8_t slot) const;

    float sampleRate() const { return sampleRate_; }

private:
    void processChunk(float* const* buf, size_t frames);

    std::unique_ptr<Effect> slots_[kNumSlots];
    std::atomic<bool> slotOn_[kNumSlots];
    bool slotReady_[kNumSlots] = {};
    LinearRamp slotGain_[kNumSlots]; // 0 = 旁路，1 = 生效
    DelayLine dryAlign_[kNumSlots];  // 旁路延迟补偿
    size_t slotLatency_[kNumSlots] = {};
    size_t totalLatency_ = 0;
    float sampleRate_ = 48000.0f;
    size_t maxBlockFrames_ = kMaxBlockFrames;
    alignas(16) float dry_[kNumChannels][kMaxBlockFrames];
    alignas(16) float crossfadeGain_[kMaxBlockFrames];
    volatile uint32_t profUs_[kNumSlots] = {};
};

} // namespace fx
