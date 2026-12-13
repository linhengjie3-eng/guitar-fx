#pragma once
// ============================================================================
// 三段式 EQ：低架（Low Shelf） + 中频峰值（Peaking） + 高架（High Shelf）
//
// 参数映射（归一化 0..1）：
//   lowGain   -> -15..+15 dB @ 120Hz
//   midGain   -> -15..+15 dB @ midFreq
//   midFreq   -> 200..5000 Hz（指数映射）
//   highGain  -> -15..+15 dB @ 4kHz
//
// 平滑策略：四个物理量都按“块速率”做一阶平滑（约 20ms），
// 再重算 biquad 系数，避免扫参数时 1ms 一跳的阶梯噪声。
// 两声道共用一组系数（只复制系数，不复制滤波器状态）。
// ============================================================================
#include <cmath>

#include "audio/effect.h"
#include "audio/param_ids.h"
#include "dsp/biquad.h"

namespace fx {

class ParametricEq : public Effect {
public:
    ParametricEq() {
        setParam(eq::kLowGain, 0.5f);
        setParam(eq::kMidGain, 0.5f);
        setParam(eq::kMidFreq, 0.5f);
        setParam(eq::kHighGain, 0.5f);
    }

    const char* name() const override { return "EQ"; }

    bool prepare(float sampleRate, size_t maxBlockFrames) override {
        sampleRate_ = sampleRate;
        const float blockRate = sampleRate / static_cast<float>(maxBlockFrames > 0 ? maxBlockFrames : 1);

        lowGainSm_.prepareBlockRate(blockRate, 0.02f);
        midGainSm_.prepareBlockRate(blockRate, 0.02f);
        midFreqSm_.prepareBlockRate(blockRate, 0.02f);
        highGainSm_.prepareBlockRate(blockRate, 0.02f);

        lowGainSm_.reset(mapLin(getParam(eq::kLowGain), -15.0f, 15.0f));
        midGainSm_.reset(mapLin(getParam(eq::kMidGain), -15.0f, 15.0f));
        midFreqSm_.reset(mapExp(getParam(eq::kMidFreq), 200.0f, 5000.0f));
        highGainSm_.reset(mapLin(getParam(eq::kHighGain), -15.0f, 15.0f));

        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            low_[ch].reset();
            mid_[ch].reset();
            high_[ch].reset();
        }
        return true;
    }

    void reset() override {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            low_[ch].reset();
            mid_[ch].reset();
            high_[ch].reset();
        }
    }

    void process(float* const* buf, size_t frames) override {
        lowGainSm_.setTarget(mapLin(paramTarget(eq::kLowGain), -15.0f, 15.0f));
        midGainSm_.setTarget(mapLin(paramTarget(eq::kMidGain), -15.0f, 15.0f));
        midFreqSm_.setTarget(mapExp(paramTarget(eq::kMidFreq), 200.0f, 5000.0f));
        highGainSm_.setTarget(mapLin(paramTarget(eq::kHighGain), -15.0f, 15.0f));

        const float lowGain = lowGainSm_.next();
        const float midGain = midGainSm_.next();
        const float midFreq = midFreqSm_.next();
        const float highGain = highGainSm_.next();

        // 系数只算一次，两声道复制（滤波器状态各自独立）。
        // 只有参数真的在变时才重算：Biquad::set 用双精度 sin/cos/pow，
        // 每块无条件重算 3 个滤波器约 500us，静止时完全没必要。
        const bool changed = std::fabs(lowGain - lastLow_) > 1.0e-4f ||
                             std::fabs(midGain - lastMid_) > 1.0e-4f ||
                             std::fabs(midFreq - lastMidFreq_) > 0.05f ||
                             std::fabs(highGain - lastHigh_) > 1.0e-4f;
        if (changed) {
            lastLow_ = lowGain;
            lastMid_ = midGain;
            lastMidFreq_ = midFreq;
            lastHigh_ = highGain;

            Biquad lowTmp;
            Biquad midTmp;
            Biquad highTmp;
            lowTmp.set(Biquad::kLowShelf, sampleRate_, 120.0f, lowGain, 0.707f, 1.0f);
            midTmp.set(Biquad::kPeaking, sampleRate_, midFreq, midGain, 0.9f);
            highTmp.set(Biquad::kHighShelf, sampleRate_, 4000.0f, highGain, 0.707f, 1.0f);
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                low_[ch].copyCoefficientsFrom(lowTmp);
                mid_[ch].copyCoefficientsFrom(midTmp);
                high_[ch].copyCoefficientsFrom(highTmp);
            }
        }

        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            float* p = buf[ch];
            Biquad& low = low_[ch];
            Biquad& mid = mid_[ch];
            Biquad& high = high_[ch];
            for (size_t n = 0; n < frames; ++n) {
                float x = low.process(p[n]);
                x = mid.process(x);
                x = high.process(x);
                p[n] = x;
            }
        }
    }

    uint8_t paramCount() const override { return eq::kNumParams; }

private:
    Biquad low_[kNumChannels];
    Biquad mid_[kNumChannels];
    Biquad high_[kNumChannels];
    SmoothedParam lowGainSm_;
    SmoothedParam midGainSm_;
    SmoothedParam midFreqSm_;
    SmoothedParam highGainSm_;
    float lastLow_ = 1.0e9f;
    float lastMid_ = 1.0e9f;
    float lastMidFreq_ = 1.0e9f;
    float lastHigh_ = 1.0e9f;
};

} // namespace fx
