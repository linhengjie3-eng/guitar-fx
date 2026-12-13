#pragma once
// ============================================================================
// 延迟（DelayFx）
//
// 原理：把输入写入延迟线，按设定时间读出并混回干声；反馈把输出再次送回输入，
// 形成多次回声。反馈路径里的低通模拟老式磁带回声的“变暗”特性。
//
// 参数：
//   time     -> 20..1200 ms（指数映射）
//   feedback -> 0..0.95（越大回声次数越多）
//   tone     -> 400..9000 Hz（反馈路径低通）
//   mix      -> 干湿比
//
// 关键点：
//   - 延迟时间做 60ms 平滑，转动旋钮时产生磁带式变调，而不是“咔”的跳变
//   - 反馈系数上限 0.95，保证稳定不发散
//   - 内存：单声道 1350ms @48k ≈ 260KB，立体声约 520KB（量产建议放 SDRAM）
// ============================================================================
#include <cmath>

#include "audio/effect.h"
#include "audio/param_ids.h"
#include "dsp/delay_line.h"

namespace fx {

class DelayFx : public Effect {
public:
    DelayFx() {
        setParam(delay::kTime, 0.4f);
        setParam(delay::kFeedback, 0.35f);
        setParam(delay::kTone, 0.6f);
        setParam(delay::kMix, 0.0f);
    }

    const char* name() const override { return "Delay"; }

    bool prepare(float sampleRate, size_t maxBlockFrames) override {
        sampleRate_ = sampleRate;
        const size_t maxSamples = static_cast<size_t>(sampleRate_ * (kDelayMaxMs * 0.001f)) + 4;
        bool ok = true;
        for (size_t ch = 0; ch < kNumChannels; ++ch) ok = line_[ch].prepare(maxSamples) && ok;

        delaySamples_.prepare(sampleRate_, 0.06f);
        mix_.prepare(sampleRate_, 0.02f);
        feedback_.prepare(sampleRate_, 0.02f);
        const float blockRate = sampleRate_ / static_cast<float>(maxBlockFrames > 0 ? maxBlockFrames : 1);
        toneSm_.prepareBlockRate(blockRate, 0.02f);

        delaySamples_.reset(targetDelaySamples());
        mix_.reset(getParam(delay::kMix));
        feedback_.reset(mapLin(getParam(delay::kFeedback), 0.0f, 0.95f));
        toneSm_.reset(mapExp(getParam(delay::kTone), 400.0f, 9000.0f));
        ready_ = ok;
        reset();
        return ok;
    }

    void reset() override {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            line_[ch].clear();
            toneState_[ch] = 0.0f;
        }
    }

    void process(float* const* buf, size_t frames) override {
        if (!ready_) return; // 内存分配失败：干声直通
        delaySamples_.setTarget(targetDelaySamples());
        mix_.setTarget(paramTarget(delay::kMix));
        feedback_.setTarget(mapLin(paramTarget(delay::kFeedback), 0.0f, 0.95f));
        toneSm_.setTarget(mapExp(paramTarget(delay::kTone), 400.0f, 9000.0f));

        const float toneHz = toneSm_.next();
        const float toneCoeff = 1.0f - std::exp(-2.0f * kPi * toneHz / sampleRate_);

        for (size_t n = 0; n < frames; ++n) {
            const float d = delaySamples_.next();
            const float fb = feedback_.next();
            const float mix = mix_.next();

            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                const float dry = buf[ch][n];
                const float wet = line_[ch].read(d);

                // 反馈路径低通（模拟磁带/模拟延迟变暗）
                toneState_[ch] += toneCoeff * (wet - toneState_[ch]);
                line_[ch].write(dry + toneState_[ch] * fb);

                buf[ch][n] = dry * (1.0f - mix) + wet * mix;
            }
        }
    }

    uint8_t paramCount() const override { return delay::kNumParams; }

private:
    float targetDelaySamples() const {
        const float maxMs = (kDelayMaxMs < 1200.0f) ? kDelayMaxMs : 1200.0f;
        const float ms = mapExp(paramTarget(delay::kTime), 20.0f, maxMs);
        return ms * sampleRate_ * 0.001f;
    }

    DelayLine line_[kNumChannels];
    SmoothedParam delaySamples_;
    SmoothedParam mix_;
    SmoothedParam feedback_;
    SmoothedParam toneSm_;
    float toneState_[kNumChannels] = {};
    bool ready_ = false;
};

} // namespace fx
