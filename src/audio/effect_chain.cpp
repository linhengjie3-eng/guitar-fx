#include "audio/effect_chain.h"

#include <algorithm>
#include <new>

#ifdef ESP_PLATFORM
#include "esp_timer.h"
#endif

#include "dsp/cab_ir.h"
#include "dsp/chorus.h"
#include "dsp/delay.h"
#include "dsp/drive.h"
#include "dsp/eq.h"
#include "dsp/gate.h"
#include "dsp/reverb.h"

namespace fx {

EffectChain::EffectChain() {
    for (size_t s = 0; s < kNumSlots; ++s) {
        slotOn_[s].store(true, std::memory_order_relaxed);
    }
}

EffectChain::~EffectChain() = default;

bool EffectChain::prepare(float sampleRate, size_t maxBlockFrames) {
    sampleRate_ = sampleRate;
    maxBlockFrames_ = std::min(maxBlockFrames, kMaxBlockFrames);
    if (maxBlockFrames_ < 16) maxBlockFrames_ = 16;

    // 逐槽创建：某个槽分配失败不影响其他槽，下次 prepare 会重试
    if (!slots_[kSlotGate]) slots_[kSlotGate].reset(new (std::nothrow) NoiseGate());
    if (!slots_[kSlotEq]) slots_[kSlotEq].reset(new (std::nothrow) ParametricEq());
    if (!slots_[kSlotDrive]) slots_[kSlotDrive].reset(new (std::nothrow) Overdrive());
    if (!slots_[kSlotChorus]) slots_[kSlotChorus].reset(new (std::nothrow) Chorus());
    if (!slots_[kSlotDelay]) slots_[kSlotDelay].reset(new (std::nothrow) DelayFx());
    if (!slots_[kSlotReverb]) slots_[kSlotReverb].reset(new (std::nothrow) Reverb());
    if (!slots_[kSlotCab]) slots_[kSlotCab].reset(new (std::nothrow) CabIr());

    bool allReady = true;
    for (size_t s = 0; s < kNumSlots; ++s) {
        Effect* e = slots_[s].get();
        slotReady_[s] = (e != nullptr) && e->prepare(sampleRate_, maxBlockFrames_);
        slotLatency_[s] = slotReady_[s] ? e->latencySamples() : 0;
        allReady = allReady && slotReady_[s];

        slotGain_[s].prepare(sampleRate_, 0.015f); // 15ms crossfade
        slotGain_[s].snap(slotOn_[s].load(std::memory_order_relaxed) ? 1.0f : 0.0f);

        if (slotReady_[s] && slotLatency_[s] > 0) {
            if (!dryAlign_[s].prepare(slotLatency_[s] + 2)) {
                // 延迟补偿内存失败：该槽降级为旁路（宁可不处理，也不能让延迟跳变）
                slotReady_[s] = false;
                slotLatency_[s] = 0;
                allReady = false;
            }
        }
    }

    totalLatency_ = 0;
    for (size_t s = 0; s < kNumSlots; ++s) totalLatency_ += slotLatency_[s];

    reset();
    return allReady;
}

void EffectChain::reset() {
    for (size_t s = 0; s < kNumSlots; ++s) {
        Effect* e = slots_[s].get();
        if (e != nullptr && slotReady_[s]) e->reset();
        dryAlign_[s].clear();
        slotGain_[s].snap(slotOn_[s].load(std::memory_order_relaxed) ? 1.0f : 0.0f);
    }
}

Effect* EffectChain::effect(uint8_t slot) {
    return (slot < kNumSlots) ? slots_[slot].get() : nullptr;
}

const Effect* EffectChain::effect(uint8_t slot) const {
    return (slot < kNumSlots) ? slots_[slot].get() : nullptr;
}

bool EffectChain::slotReady(uint8_t slot) const {
    return (slot < kNumSlots) && slotReady_[slot];
}

void EffectChain::setSlotEnabled(uint8_t slot, bool on) {
    if (slot < kNumSlots) slotOn_[slot].store(on, std::memory_order_relaxed);
}

bool EffectChain::slotEnabled(uint8_t slot) const {
    return (slot < kNumSlots) && slotOn_[slot].load(std::memory_order_relaxed);
}

uint32_t EffectChain::slotMicros(uint8_t slot) const {
    return (slot < kNumSlots) ? profUs_[slot] : 0;
}

void EffectChain::applyPreset(const Preset& preset) {
    for (size_t s = 0; s < kNumSlots; ++s) {
        Effect* e = slots_[s].get();
        if (e == nullptr) continue;
        const uint8_t count = e->paramCount();
        for (uint8_t id = 0; id < count; ++id) {
            e->setParam(id, preset.param(static_cast<uint8_t>(s), id));
        }
        setSlotEnabled(static_cast<uint8_t>(s), preset.slotEnabled(static_cast<uint8_t>(s)));
    }
}

void EffectChain::process(float* const* buf, size_t frames) {
    size_t off = 0;
    while (off < frames) {
        const size_t n = std::min(frames - off, maxBlockFrames_);
        float* chunk[kNumChannels];
        for (size_t ch = 0; ch < kNumChannels; ++ch) chunk[ch] = buf[ch] + off;
        processChunk(chunk, n);
        off += n;
    }
}

void EffectChain::processChunk(float* const* buf, size_t frames) {
    for (size_t s = 0; s < kNumSlots; ++s) {
        Effect* e = slots_[s].get();
        if (e == nullptr || !slotReady_[s]) continue; // 资源失败的槽位按旁路处理

        const bool on = slotOn_[s].load(std::memory_order_relaxed);
        const float target = on ? 1.0f : 0.0f;
        if (slotGain_[s].target() != target) slotGain_[s].setTarget(target);

        const float gainNow = slotGain_[s].current();
        const bool fullyBypassed = (!on && gainNow == 0.0f);

        // 完全旁路且该效果器没有延迟：直接跳过，省 CPU
        if (fullyBypassed && slotLatency_[s] == 0) continue;

        // ---- 保存/对齐干声 ----
        if (slotLatency_[s] == 0) {
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                std::memcpy(dry_[ch], buf[ch], frames * sizeof(float));
            }
        } else {
            // 效果器有延迟 L：干声也要延迟 L，保证 crossfade 时相位对齐、整链延迟恒定
            const float delaySamples = static_cast<float>(slotLatency_[s]);
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                for (size_t n = 0; n < frames; ++n) {
                    // 先读后写：read(L) 得到的是 L 次写入之前的采样
                    dry_[ch][n] = dryAlign_[s].read(delaySamples);
                    dryAlign_[s].write(buf[ch][n]);
                }
            }
        }

        // ---- 处理 ----
        if (!fullyBypassed) {
#ifdef ESP_PLATFORM
            const int64_t t0 = esp_timer_get_time();
            e->process(buf, frames);
            profUs_[s] = static_cast<uint32_t>(esp_timer_get_time() - t0);
#else
            e->process(buf, frames);
#endif
            for (size_t n = 0; n < frames; ++n) {
                crossfadeGain_[n] = slotGain_[s].next();
            }
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                float* p = buf[ch];
                const float* d = dry_[ch];
                for (size_t n = 0; n < frames; ++n) {
                    const float g = crossfadeGain_[n];
                    p[n] = d[n] * (1.0f - g) + p[n] * g;
                }
            }
        } else {
            // 旁路但需要保留延迟：输出对齐后的干声
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                std::memcpy(buf[ch], dry_[ch], frames * sizeof(float));
            }
        }
    }
}

} // namespace fx
