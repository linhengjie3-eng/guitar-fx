#pragma once
// ============================================================================
// 噪声门（NoiseGate）：高增益音色的第一道关口
//
// 原理：跟踪输入包络，低于阈值时把增益平滑拉到 0。
// 关键细节：
//   - 开/关用不同阈值（滞回），避免信号在阈值附近抖动时反复开关
//   - 增益变化用 1ms 快速打开、可调释放时间平滑关闭，避免“咔哒”声
//   - 立体声共用同一个包络和增益，保证声像不漂移
// ============================================================================
#include <algorithm>
#include <cmath>

#include "audio/effect.h"
#include "audio/param_ids.h"

namespace fx {

class NoiseGate : public Effect {
public:
    NoiseGate() {
        setParam(gate::kThreshold, 0.15f);
        setParam(gate::kRelease, 0.5f);
    }

    const char* name() const override { return "Gate"; }

    bool prepare(float sampleRate, size_t maxBlockFrames) override {
        sampleRate_ = sampleRate;
        const float blockRate = sampleRate / static_cast<float>(maxBlockFrames > 0 ? maxBlockFrames : 1);
        threshDb_.prepareBlockRate(blockRate, 0.02f);
        releaseMs_.prepareBlockRate(blockRate, 0.02f);
        threshDb_.reset(mapLin(getParam(gate::kThreshold), -60.0f, -10.0f));
        releaseMs_.reset(mapExp(getParam(gate::kRelease), 20.0f, 500.0f));
        attackCoeff_ = 1.0f - std::exp(-1.0f / (sampleRate * 0.001f)); // 1ms
        lastThreshDb_ = 1.0e9f;
        lastReleaseMs_ = 1.0e9f;
        reset();
        return true;
    }

    void reset() override {
        env_ = 0.0f;
        gain_ = 1.0f;
        open_ = false;
    }

    void process(float* const* buf, size_t frames) override {
        // 阈值/释放时间按块平滑，避免扫参数时的阶梯噪声
        threshDb_.setTarget(mapLin(paramTarget(gate::kThreshold), -60.0f, -10.0f));
        releaseMs_.setTarget(mapExp(paramTarget(gate::kRelease), 20.0f, 500.0f));

        const float threshDb = threshDb_.next();
        const float releaseMs = releaseMs_.next();

        // powf/expf 在 S3 上每次要几微秒，参数没变就不要重算
        if (std::fabs(threshDb - lastThreshDb_) > 0.05f) {
            lastThreshDb_ = threshDb;
            openLin_ = dbToGain(threshDb);
            closeLin_ = dbToGain(threshDb - 6.0f);
        }
        if (std::fabs(releaseMs - lastReleaseMs_) > 0.5f) {
            lastReleaseMs_ = releaseMs;
            releaseCoeff_ = 1.0f - std::exp(-1.0f / (sampleRate_ * releaseMs * 0.001f));
        }

        const float openLin = openLin_;
        const float closeLin = closeLin_;
        const float attackCoeff = attackCoeff_;
        const float releaseCoeff = releaseCoeff_;

        for (size_t n = 0; n < frames; ++n) {
            float x = 0.0f;
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                x = std::max(x, std::fabs(buf[ch][n]));
            }

            // 包络跟随：起音快、释放慢
            env_ += (x - env_) * (x > env_ ? attackCoeff : releaseCoeff);

            // 滞回比较
            if (env_ > openLin) open_ = true;
            else if (env_ < closeLin) open_ = false;

            const float target = open_ ? 1.0f : 0.0f;
            const float coeff = open_ ? attackCoeff : releaseCoeff;
            gain_ += (target - gain_) * coeff;

            for (size_t ch = 0; ch < kNumChannels; ++ch) buf[ch][n] *= gain_;
        }
    }

    uint8_t paramCount() const override { return gate::kNumParams; }

private:
    float env_ = 0.0f;
    float gain_ = 1.0f;
    bool open_ = false;
    float attackCoeff_ = 0.02f;
    float releaseCoeff_ = 0.002f;
    float openLin_ = 0.0f;
    float closeLin_ = 0.0f;
    float lastThreshDb_ = 1.0e9f;
    float lastReleaseMs_ = 1.0e9f;
    SmoothedParam threshDb_;
    SmoothedParam releaseMs_;
};

} // namespace fx
