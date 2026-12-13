#include "audio/audio_engine.h"

#include <algorithm>
#include <cmath>

namespace fx {
namespace {

// 主音量映射：归一化 0..1 -> 线性增益 0..1（平方曲线，听感更均匀）
inline float mapMasterGain(float normalized) {
    const float x = clamp01(normalized);
    return x * x;
}

// 输出软限幅：0.95 以下完全透明，超过后平滑压到 ±1，保护 DAC 不硬削顶
inline float softLimit(float x) {
    constexpr float kKnee = 0.95f;
    const float a = std::fabs(x);
    if (a <= kKnee) return x;
    const float over = a - kKnee;
    const float limited = kKnee + (1.0f - kKnee) * fastTanh(over / (1.0f - kKnee));
    return std::copysign(limited, x);
}

bool presetIsFinite(const Preset& p) {
    for (size_t s = 0; s < kNumSlots; ++s) {
        for (size_t i = 0; i < kMaxParamsPerSlot; ++i) {
            if (!std::isfinite(p.params[s][i])) return false;
        }
    }
    return std::isfinite(p.masterGain) && std::isfinite(p.tempoBpm);
}

} // namespace

AudioEngine::AudioEngine() {
    uiPreset_.init();
}

bool AudioEngine::prepare(float sampleRate, size_t maxBlockFrames) {
    if (!(sampleRate >= 8000.0f && sampleRate <= 192000.0f)) return false;
    if (maxBlockFrames == 0) return false;

    sampleRate_ = sampleRate;
    maxBlockFrames_ = std::clamp(maxBlockFrames, size_t(16), kMaxBlockFrames);

    bool ok = chain_.prepare(sampleRate_, maxBlockFrames_);

    const size_t latency = chain_.latencySamples();
    for (size_t ch = 0; ch < kNumChannels; ++ch) {
        const size_t need = (latency > 0) ? (latency + 2) : 2;
        if (!dryLine_[ch].prepare(need)) ok = false;
    }

    masterGain_.prepare(sampleRate_, 0.02f);
    pedalGain_.prepare(sampleRate_, 0.02f);

    Preset init;
    init.init();
    applyPresetImmediate(init);
    reset();
    return ok;
}

void AudioEngine::reset() {
    chain_.reset();

    for (size_t ch = 0; ch < kNumChannels; ++ch) {
        dryLine_[ch].clear();
        dcX_[ch] = 0.0f;
        dcY_[ch] = 0.0f;
    }

    masterGain_.reset(mapMasterGain(masterGainTarget_.load(std::memory_order_relaxed)));
    pedalGain_.snap(pedalBypass_.load(std::memory_order_relaxed) ? 0.0f : 1.0f);

    lastTempo_ = tempoBpm_.load(std::memory_order_relaxed);
    for (size_t s = 0; s < kNumSlots; ++s) {
        if (Effect* e = chain_.effect(static_cast<uint8_t>(s))) {
            e->setTempoBpm(lastTempo_);
        }
    }
}

void AudioEngine::processBlock(const float* const* in, float* const* out, size_t frames) {
    drainControl(); // 音频线程开头处理预设队列（无锁、非阻塞）

    // 支持原地处理：先把输入拷到内部缓冲，后续都从拷贝读
    bool aliased = false;
    for (size_t ch = 0; ch < kNumChannels; ++ch) {
        if (in[ch] == out[ch]) aliased = true;
    }

    size_t off = 0;
    while (off < frames) {
        const size_t n = std::min(frames - off, maxBlockFrames_);
        const float* chunkIn[kNumChannels];
        float* chunkOut[kNumChannels];

        if (aliased) {
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                std::memcpy(inputCopy_[ch], in[ch] + off, n * sizeof(float));
                chunkIn[ch] = inputCopy_[ch];
            }
        } else {
            for (size_t ch = 0; ch < kNumChannels; ++ch) chunkIn[ch] = in[ch] + off;
        }
        for (size_t ch = 0; ch < kNumChannels; ++ch) chunkOut[ch] = out[ch] + off;

        processChunk(chunkIn, chunkOut, n);
        off += n;
    }
}

void AudioEngine::processChunk(const float* const* in, float* const* out, size_t frames) {
    const size_t latency = chain_.latencySamples();

    // 控制量：只读原子 + 平滑器内部状态（音频线程独占）
    const bool bypassTarget = pedalBypass_.load(std::memory_order_relaxed);
    pedalGain_.setTarget(bypassTarget ? 0.0f : 1.0f);
    masterGain_.setTarget(mapMasterGain(masterGainTarget_.load(std::memory_order_relaxed)));

    const float tempo = tempoBpm_.load(std::memory_order_relaxed);
    if (tempo != lastTempo_) {
        lastTempo_ = tempo;
        for (size_t s = 0; s < kNumSlots; ++s) {
            if (Effect* e = chain_.effect(static_cast<uint8_t>(s))) e->setTempoBpm(tempo);
        }
    }

    const bool fullyBypassed = bypassTarget && pedalGain_.current() == 0.0f;

    if (fullyBypassed) {
        // 整机旁路：输出干声，但保持与效果链相同的延迟
        if (latency == 0) {
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                std::memcpy(out[ch], in[ch], frames * sizeof(float));
            }
        } else {
            const float d = static_cast<float>(latency);
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                for (size_t n = 0; n < frames; ++n) {
                    // 先读后写：read(d) 得到的是 d 次写入之前的采样
                    const float x = in[ch][n];
                    out[ch][n] = dryLine_[ch].read(d);
                    dryLine_[ch].write(x);
                }
            }
        }
        // 主音量统一在最后施加，旁路/生效音量一致
        for (size_t n = 0; n < frames; ++n) {
            const float g = masterGain_.next();
            for (size_t ch = 0; ch < kNumChannels; ++ch) out[ch][n] *= g;
        }
        // 旁路也要保护 DAC
        uint32_t clips = 0;
        for (size_t n = 0; n < frames; ++n) {
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                if (std::fabs(out[ch][n]) > 1.0f) ++clips;
                out[ch][n] = softLimit(out[ch][n]);
            }
        }
        if (clips) clipCount_.fetch_add(clips, std::memory_order_relaxed);
        return;
    }

    // ---- 干声对齐 ----
    if (latency == 0) {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t n = 0; n < frames; ++n) dryAligned_[ch][n] = in[ch][n];
        }
    } else {
        const float d = static_cast<float>(latency);
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t n = 0; n < frames; ++n) {
                // 先读后写：干声延迟 latency 个采样，与效果链输出对齐
                dryAligned_[ch][n] = dryLine_[ch].read(d);
                dryLine_[ch].write(in[ch][n]);
            }
        }
    }

    // ---- 湿声：效果链原地处理 ----
    for (size_t ch = 0; ch < kNumChannels; ++ch) {
        std::memcpy(out[ch], in[ch], frames * sizeof(float));
    }
    chain_.process(out, frames);

    // ---- 湿声 DC 阻断（防止非线性/IIR 累积直流偏移）----
    for (size_t n = 0; n < frames; ++n) {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            const float w = out[ch][n];
            const float y = w - dcX_[ch] + 0.995f * dcY_[ch];
            dcX_[ch] = w;
            dcY_[ch] = y;
            out[ch][n] = y;
        }
    }

    // ---- 整机 dry/wet crossfade（干声已按整链延迟对齐，保证无爆音/无时间跳变）----
    for (size_t n = 0; n < frames; ++n) {
        const float g = pedalGain_.next();
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            out[ch][n] = dryAligned_[ch][n] * (1.0f - g) + out[ch][n] * g;
        }
    }

    // ---- 主音量：crossfade 之后统一施加，旁路/生效切换时音量不跳变 ----
    for (size_t n = 0; n < frames; ++n) {
        const float g = masterGain_.next();
        for (size_t ch = 0; ch < kNumChannels; ++ch) out[ch][n] *= g;
    }

    // ---- 输出软限幅 + 触顶计数 ----
    uint32_t clips = 0;
    for (size_t n = 0; n < frames; ++n) {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            if (std::fabs(out[ch][n]) > 1.0f) ++clips;
            out[ch][n] = softLimit(out[ch][n]);
        }
    }
    if (clips) clipCount_.fetch_add(clips, std::memory_order_relaxed);
}

void AudioEngine::processInterleaved(const float* in, float* out, size_t framesPerChannel) {
    size_t off = 0;
    while (off < framesPerChannel) {
        const size_t n = std::min(framesPerChannel - off, maxBlockFrames_);
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t i = 0; i < n; ++i) {
                interleavedIn_[ch][i] = in[(off + i) * kNumChannels + ch];
            }
        }
        const float* chunkIn[kNumChannels];
        float* chunkOut[kNumChannels];
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            chunkIn[ch] = interleavedIn_[ch];
            chunkOut[ch] = interleavedOut_[ch];
        }
        processBlock(chunkIn, chunkOut, n);
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t i = 0; i < n; ++i) {
                out[(off + i) * kNumChannels + ch] = interleavedOut_[ch][i];
            }
        }
        off += n;
    }
}

void AudioEngine::drainControl() {
    Preset p;
    // 每块最多应用 2 个预设，避免音频线程被异常频率的预设切换拖住
    for (int i = 0; i < 2 && presetQueue_.pop(p); ++i) {
        if (!presetIsFinite(p)) continue;
        chain_.applyPreset(p);
        masterGainTarget_.store(clamp01(p.masterGain), std::memory_order_relaxed);
        tempoBpm_.store(clampf(p.tempoBpm, 40.0f, 240.0f), std::memory_order_relaxed);
    }
}

void AudioEngine::setSlotParam(uint8_t slot, uint8_t param, float normalized) {
    if (slot >= kNumSlots) return;
    const float v = clamp01(normalized);
    if (Effect* e = chain_.effect(slot)) e->setParam(param, v);
    uiPreset_.setParam(slot, param, v);
}

void AudioEngine::setSlotEnabled(uint8_t slot, bool on) {
    if (slot >= kNumSlots) return;
    chain_.setSlotEnabled(slot, on);
    uiPreset_.setSlotEnabled(slot, on);
}

void AudioEngine::setPedalBypass(bool bypassed) {
    pedalBypass_.store(bypassed, std::memory_order_relaxed);
}

void AudioEngine::setMasterGain(float normalized) {
    const float v = clamp01(normalized);
    masterGainTarget_.store(v, std::memory_order_relaxed);
    uiPreset_.masterGain = v;
}

void AudioEngine::setTempoBpm(float bpm) {
    const float v = clampf(bpm, 40.0f, 240.0f);
    tempoBpm_.store(v, std::memory_order_relaxed);
    uiPreset_.tempoBpm = v;
}

bool AudioEngine::queuePreset(const Preset& preset) {
    if (!presetIsFinite(preset)) return false;
    if (!presetQueue_.push(preset)) return false; // 队列满：UI 状态不更新，由调用方重试
    uiPreset_ = preset;
    return true;
}

void AudioEngine::applyPresetImmediate(const Preset& preset) {
    if (!presetIsFinite(preset)) return;
    uiPreset_ = preset;
    chain_.applyPreset(preset);
    masterGainTarget_.store(clamp01(preset.masterGain), std::memory_order_relaxed);
    tempoBpm_.store(clampf(preset.tempoBpm, 40.0f, 240.0f), std::memory_order_relaxed);
}

} // namespace fx
