#pragma once
// ============================================================================
// 音频引擎（AudioEngine）：固件里“音频线程”的入口
//
// 职责：
//   - 持有整条效果链 + 主音量 + 整机旁路
//   - 音频回调里 processBlock()/processInterleaved() 被调用
//   - 提供线程安全的控制接口给 UI / MIDI / 预设系统
//
// 整机旁路设计：
//   - 数字旁路同样做 crossfade，避免爆音
//   - 保持恒定延迟：旁路时干声也延迟“整链延迟”个采样，
//     所以踩下/抬起踏板时不会有时间跳变（只有音色变化）
//   - 完全旁路时跳过效果链处理，节省 CPU
//   - 主音量在 crossfade 之后统一施加，旁路/生效切换时音量不跳变
//
// 线程规则（再强调一次）：
//   UI 线程调 setXxx()/queuePreset()；音频线程调 processBlock()。
//   processBlock() 内部绝不加锁、不分配内存。
//   控制侧 API 约定由“同一个控制线程”调用（UI 任务或 MIDI 任务二选一，
//   或在外层加锁串行化）；SPSC 队列和 uiPreset_ 都不是多生产者安全的。
// ============================================================================
#include <atomic>
#include <cstring>

#include "audio/effect_chain.h"
#include "audio/param.h"
#include "audio/spsc_queue.h"
#include "dsp/delay_line.h"
#include "fx_config.h"
#include "preset/preset.h"

namespace fx {

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine() = default;
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // ---- 非音频线程（初始化 / 采样率变更）----
    // 返回 false 表示有资源分配失败（效果链会降级运行，建议上报/重试）。
    bool prepare(float sampleRate, size_t maxBlockFrames);
    void reset();

    // ---- 音频线程 ----
    // 非交错（planar）输入输出。支持 in == out 的原地处理。
    void processBlock(const float* const* in, float* const* out, size_t frames);
    // 交错（interleaved）输入输出，方便直接对接 Daisy Seed 的回调。
    // 格式：{ L0, R0, L1, R1, ... }
    // 参数 framesPerChannel 是“每声道帧数”，不是交错采样总数！
    // 缓冲区长度必须为 framesPerChannel * kNumChannels。
    void processInterleaved(const float* in, float* out, size_t framesPerChannel);

    // ---- 控制线程（UI / MIDI），线程安全（但约定单一控制线程）----
    void setSlotParam(uint8_t slot, uint8_t param, float normalized);
    void setSlotEnabled(uint8_t slot, bool on);
    void setPedalBypass(bool bypassed);
    bool pedalBypassed() const { return pedalBypass_.load(std::memory_order_relaxed); }
    void setMasterGain(float normalized);
    void setTempoBpm(float bpm);
    // 返回 false 表示队列满/预设非法，调用方应重试或提示用户
    bool queuePreset(const Preset& preset);
    void applyPresetImmediate(const Preset& preset); // 只在音频停止时调用

    // ---- UI 线程读取（约定：只由控制线程调用）----
    const Preset& uiPreset() const { return uiPreset_; }
    EffectChain& chain() { return chain_; }
    const EffectChain& chain() const { return chain_; }
    size_t latencySamples() const { return chain_.latencySamples(); }
    float sampleRate() const { return sampleRate_; }
    size_t maxBlockFrames() const { return maxBlockFrames_; }
    // 累计触顶采样数（主音量之后、软限幅之前）。UI 用它闪 CLIP 指示。
    uint32_t clipCount() const { return clipCount_.load(std::memory_order_relaxed); }

private:
    void processChunk(const float* const* in, float* const* out, size_t frames);
    void drainControl();

    EffectChain chain_;
    Preset uiPreset_;
    SpscQueue<Preset, 4> presetQueue_;
    std::atomic<uint32_t> clipCount_{0};

    std::atomic<float> masterGainTarget_{0.8f}; // 归一化值 0..1
    std::atomic<bool> pedalBypass_{false};
    std::atomic<float> tempoBpm_{120.0f};

    SmoothedParam masterGain_;
    LinearRamp pedalGain_;
    DelayLine dryLine_[kNumChannels]; // 旁路/交叉淡化时对齐干声

    float sampleRate_ = 48000.0f;
    size_t maxBlockFrames_ = kMaxBlockFrames;
    float lastTempo_ = 120.0f;
    float dcX_[kNumChannels] = {};
    float dcY_[kNumChannels] = {};

    alignas(16) float dryAligned_[kNumChannels][kMaxBlockFrames];
    alignas(16) float inputCopy_[kNumChannels][kMaxBlockFrames]; // in == out 时保存输入
    alignas(16) float interleavedIn_[kNumChannels][kMaxBlockFrames];
    alignas(16) float interleavedOut_[kNumChannels][kMaxBlockFrames];
};

} // namespace fx
