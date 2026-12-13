#pragma once
// ============================================================================
// 合唱（Chorus）
//
// 原理：用 LFO 调制短延迟线的读取位置（约 5~19ms），
// 让左右声道产生轻微的音高/相位差，听起来像两把琴一起演奏。
//
// 参数：
//   rate  -> 0.1..6 Hz（LFO 速度）
//   depth -> 0..7ms 调制深度
//   mix   -> 干湿比 0..1
//
// 左右声道 LFO 相差 90 度，得到自然的立体声宽度。
// ============================================================================
#include <cmath>

#include "audio/effect.h"
#include "audio/param_ids.h"
#include "dsp/delay_line.h"

namespace fx {

class Chorus : public Effect {
public:
    Chorus() {
        setParam(chorus::kRate, 0.3f);
        setParam(chorus::kDepth, 0.4f);
        setParam(chorus::kMix, 0.0f);
    }

    const char* name() const override { return "Chorus"; }

    bool prepare(float sampleRate, size_t) override {
        sampleRate_ = sampleRate;
        const size_t maxDelay = static_cast<size_t>(sampleRate_ * 0.030f) + 2; // 30ms
        bool ok = true;
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            ok = line_[ch].prepare(maxDelay) && ok;
            phase_[ch] = (ch == 0) ? 0.0f : 0.25f; // 右声道相位偏移 90 度
            line_[ch].clear();
        }
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            sinState_[ch] = std::sin(2.0f * kPi * phase_[ch]);
            cosState_[ch] = std::cos(2.0f * kPi * phase_[ch]);
        }
        mix_.prepare(sampleRate_, 0.02f);
        mix_.reset(getParam(chorus::kMix));
        ready_ = ok;
        return ok;
    }

    void reset() override {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            line_[ch].clear();
            phase_[ch] = (ch == 0) ? 0.0f : 0.25f;
            sinState_[ch] = std::sin(2.0f * kPi * phase_[ch]);
            cosState_[ch] = std::cos(2.0f * kPi * phase_[ch]);
        }
    }

    void process(float* const* buf, size_t frames) override {
        if (!ready_) return; // 内存分配失败：保持干声直通，绝不读取空指针
        const float rate = mapExp(paramTarget(chorus::kRate), 0.1f, 6.0f);
        const float depthMs = mapLin(paramTarget(chorus::kDepth), 0.0f, 7.0f);
        const float baseMs = 12.0f;
        const float phaseInc = rate / sampleRate_;
        const float samplesPerMs = sampleRate_ * 0.001f;

        mix_.setTarget(paramTarget(chorus::kMix));

        // LFO 用正弦递推（s' = s·cos + c·sin），每采样只有 4 次乘加；
        // 原来每采样调一次 std::sin，在 S3 上要 ~250us/块。
        const float incRad = 2.0f * kPi * phaseInc;
        const float sinInc = std::sin(incRad);
        const float cosInc = std::cos(incRad);

        for (size_t n = 0; n < frames; ++n) {
            const float mix = mix_.next();
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                const float lfo = sinState_[ch];
                const float s2 = lfo * cosInc + cosState_[ch] * sinInc;
                cosState_[ch] = cosState_[ch] * cosInc - lfo * sinInc;
                sinState_[ch] = s2;

                float delayMs = baseMs + depthMs * lfo;
                if (delayMs < 1.0f) delayMs = 1.0f;

                const float wet = line_[ch].read(delayMs * samplesPerMs);
                line_[ch].write(buf[ch][n]);
                buf[ch][n] = buf[ch][n] * (1.0f - mix) + wet * mix;
            }
        }
    }

    uint8_t paramCount() const override { return chorus::kNumParams; }

private:
    DelayLine line_[kNumChannels];
    SmoothedParam mix_;
    float phase_[kNumChannels] = {};
    float sinState_[kNumChannels] = {};
    float cosState_[kNumChannels] = {1.0f};
    bool ready_ = false;
};

} // namespace fx
