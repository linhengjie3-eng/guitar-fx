#pragma once
// ============================================================================
// 箱体/麦克风模拟（CabIr）
//
// 原理：真实吉他箱体+话筒的冲激响应（IR）是一个 FIR 滤波器。
// 把吉他信号与 IR 做卷积，就能得到“像录出来的箱体声”。
// 现场演出和录音里最常见的用法就是加载第三方 IR（.wav，48kHz/24bit）。
//
// 本文件：
//   - CabIr 类：直接型 FIR 卷积 + 低切/高切 + 干湿比
//   - generateDemoIr()：程序生成一个演示用 IR（指数扫频之外最省事的做法：
//     把单位冲激过一个滤波器组），没有 IR 文件时也能听出“箱体味”
//
// 参数：
//   mix      -> 干湿比（0 = 纯干声）
//   highCut  -> 3..12kHz 低通（模拟话筒高频滚降）
//   lowCut   -> 60..250Hz 高通（去掉箱体轰鸣/舞台低频）
//
// 性能说明：直接卷积 512 taps 立体声 @48kHz 约 49M MAC/s，
// Cortex-M7 可以承受；若要做 1024 taps 以上，请换成
// “分区 FFT 卷积（uniform partitioned convolution）”。
// ============================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "audio/effect.h"
#include "audio/param_ids.h"
#include "dsp/biquad.h"

namespace fx {

// 生成演示用箱体 IR：
//   喇叭单元模态响应 + 早期反射 + 扩散尾音 + 箱体/话筒频响 -> 归一化
// 比“单个冲激过几个 biquad”更接近真实箱体 IR 的时域/频域特征。
inline void generateDemoIr(float* dst, size_t taps, float sampleRate) {
    if (dst == nullptr || taps < 64) return;
    const float sr = sampleRate;
    const size_t n = taps;
    std::vector<float> acc(n, 0.0f);

    // 1) 喇叭单元：直接声 + 若干低 Q 模态
    acc[0] = 1.0f;
    {
        struct Mode {
            float freq;
            float gainDb;
            float q;
        };
        const Mode modes[] = {
            {95.0f, 2.5f, 0.9f},  {185.0f, 1.5f, 1.0f}, {420.0f, -1.5f, 1.4f},
            {900.0f, 1.0f, 1.2f}, {1700.0f, 2.0f, 1.0f}, {2800.0f, 0.5f, 0.9f},
            {3600.0f, -2.0f, 0.8f},
        };
        for (const Mode& m : modes) {
            Biquad bq;
            bq.set(Biquad::kPeaking, sr, m.freq, m.gainDb, m.q);
            for (size_t i = 0; i < n; ++i) {
                acc[i] += bq.process((i == 0) ? 1.0f : 0.0f) * 0.6f;
            }
        }
    }

    // 2) 早期反射（箱体/话筒环境）
    {
        const float delaysMs[] = {0.6f, 1.1f, 1.7f, 2.4f, 3.2f, 4.3f, 5.6f, 7.1f, 9.0f, 11.5f};
        const float gains[] = {0.55f, 0.42f, 0.34f, 0.28f, 0.22f, 0.17f, 0.13f, 0.10f, 0.075f, 0.05f};
        const std::vector<float> src = acc;
        constexpr float kLpCoeff = 0.35f;
        for (size_t k = 0; k < sizeof(delaysMs) / sizeof(delaysMs[0]); ++k) {
            const size_t delay = static_cast<size_t>(delaysMs[k] * 0.001f * sr);
            if (delay >= n) break;
            float lp = 0.0f;
            const float sign = (k % 2 == 0) ? 1.0f : -0.7f;
            for (size_t i = delay; i < n; ++i) {
                lp += kLpCoeff * (src[i - delay] - lp);
                acc[i] += sign * gains[k] * lp;
            }
        }
    }

    // 3) 扩散尾音（衰减滤波噪声），模拟箱体表面的复杂反射
    {
        uint32_t rng = 0x12345678u;
        float lp = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            rng = rng * 1664525u + 1013904223u;
            const float white = (static_cast<float>(rng >> 8) / 8388608.0f) - 1.0f;
            lp += 0.25f * (white - lp);
            const float t = static_cast<float>(i) / sr;
            acc[i] += lp * std::exp(-t / 0.0045f) * 0.06f;
        }
    }

    // 4) 箱体 + 话筒频响：70Hz 低切、4.8k 高切、一点低频厚度
    {
        Biquad hp;
        Biquad lp1;
        Biquad lp2;
        Biquad shelf;
        hp.set(Biquad::kHighpass, sr, 70.0f, 0.0f, 0.707f);
        lp1.set(Biquad::kLowpass, sr, 4800.0f, 0.0f, 0.707f);
        lp2.set(Biquad::kLowpass, sr, 5200.0f, 0.0f, 0.707f);
        shelf.set(Biquad::kLowShelf, sr, 150.0f, 1.5f, 0.707f);
        for (size_t i = 0; i < n; ++i) {
            float x = hp.process(acc[i]);
            x = lp1.process(x);
            x = lp2.process(x);
            x = shelf.process(x);
            acc[i] = x;
        }
    }

    // 5) 尾部淡出，避免截断爆音
    const size_t fadeStart = n * 3 / 4;
    for (size_t i = fadeStart; i < n; ++i) {
        const float t = static_cast<float>(i - fadeStart) / static_cast<float>(n - fadeStart);
        acc[i] *= 0.5f * (1.0f + std::cos(kPi * t));
    }

    // 6) 归一化：按“频响最大增益 = 1”，避免接入后整体电平暴涨
    {
        const double twoPi = 2.0 * 3.14159265358979323846;
        float maxMag = 0.0f;
        constexpr size_t kPoints = 64;
        for (size_t p = 0; p < kPoints; ++p) {
            const float f = 40.0f * std::pow(12000.0f / 40.0f,
                                             static_cast<float>(p) / static_cast<float>(kPoints - 1));
            const double w = twoPi * static_cast<double>(f) / static_cast<double>(sr);
            double re = 0.0;
            double im = 0.0;
            for (size_t k = 0; k < n; ++k) {
                const double ph = w * static_cast<double>(k);
                re += static_cast<double>(acc[k]) * std::cos(ph);
                im -= static_cast<double>(acc[k]) * std::sin(ph);
            }
            maxMag = std::max(maxMag, static_cast<float>(std::sqrt(re * re + im * im)));
        }
        const float norm = (maxMag > 1.0e-6f) ? (1.0f / maxMag) : 1.0f;
        for (size_t i = 0; i < n; ++i) dst[i] = acc[i] * norm;
    }
}

class CabIr : public Effect {
public:
    static constexpr size_t kMaxTaps = 1024;
    static constexpr size_t kDefaultTaps = (kCabDefaultTaps <= kMaxTaps) ? kCabDefaultTaps : kMaxTaps;

    CabIr() {
        setParam(cab::kMix, 0.0f);
        setParam(cab::kHighCut, 0.6f);
        setParam(cab::kLowCut, 0.3f);
    }

    const char* name() const override { return "Cab"; }

    bool prepare(float sampleRate, size_t maxBlockFrames) override {
        sampleRate_ = sampleRate;
        if (!irLoaded_) {
            generateDemoIr(coefs_, kDefaultTaps, sampleRate_);
            taps_ = kDefaultTaps;
            rebuildReversed();
        }
        mix_.prepare(sampleRate_, 0.02f);
        mix_.reset(getParam(cab::kMix));
        const float blockRate = sampleRate_ / static_cast<float>(maxBlockFrames > 0 ? maxBlockFrames : 1);
        highCutSm_.prepareBlockRate(blockRate, 0.02f);
        lowCutSm_.prepareBlockRate(blockRate, 0.02f);
        highCutSm_.reset(mapExp(getParam(cab::kHighCut), 3000.0f, 12000.0f));
        lowCutSm_.reset(mapExp(getParam(cab::kLowCut), 60.0f, 250.0f));
        reset();
        return true;
    }

    void reset() override {
        std::memset(hist_, 0, sizeof(hist_));
        pos_ = 0;
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            hpX_[ch] = 0.0f;
            hpY_[ch] = 0.0f;
            lpState_[ch] = 0.0f;
        }
    }

    // 加载 IR（非音频线程调用：上电加载 Flash 里的 IR，或从文件读取）。
    // 注意：运行中切换 IR 需要双缓冲/原子发布（v0.2），当前实现只适用于
    // 音频停止时加载。会校验 NaN/Inf 并清空卷积状态。
    void loadIr(const float* ir, size_t taps) {
        if (ir == nullptr || taps < 8) return;
        if (taps > kMaxTaps) taps = kMaxTaps;
        for (size_t i = 0; i < taps; ++i) {
            if (!std::isfinite(ir[i])) return; // 非法 IR：拒绝加载
        }
        std::memcpy(coefs_, ir, taps * sizeof(float));
        for (size_t i = taps; i < kMaxTaps; ++i) coefs_[i] = 0.0f;
        taps_ = taps;
        rebuildReversed();
        irLoaded_ = true;
        reset();
    }

    void process(float* const* buf, size_t frames) override {
        const float mixTarget = paramTarget(cab::kMix);
        mix_.setTarget(mixTarget);
        highCutSm_.setTarget(mapExp(paramTarget(cab::kHighCut), 3000.0f, 12000.0f));
        lowCutSm_.setTarget(mapExp(paramTarget(cab::kLowCut), 60.0f, 250.0f));
        if (mixTarget <= 0.0f && mix_.current() <= 1.0e-5f) return; // 纯干声时省 CPU

        const float hpHz = lowCutSm_.next();
        const float lpHz = highCutSm_.next();
        const float hpA = 1.0f / (1.0f + 2.0f * kPi * hpHz / sampleRate_);
        const float lpCoeff = 1.0f - std::exp(-2.0f * kPi * lpHz / sampleRate_);

        for (size_t n = 0; n < frames; ++n) {
            const float mix = mix_.next();
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                const float dry = buf[ch][n];

                // 一阶高通（低切）
                const float hp = hpA * (hpY_[ch] + dry - hpX_[ch]);
                hpX_[ch] = dry;
                hpY_[ch] = hp;

                // 直接型 FIR 卷积：历史缓冲写两份，读取连续升序，无取模分支
                hist_[ch][pos_] = hp;
                hist_[ch][pos_ + taps_] = hp;
                const float* p = &hist_[ch][pos_ + 1];
                float y = 0.0f;
                for (size_t k = 0; k < taps_; ++k) y += rev_[k] * p[k];

                // 一阶低通（高切）
                lpState_[ch] += lpCoeff * (y - lpState_[ch]);
                buf[ch][n] = dry * (1.0f - mix) + lpState_[ch] * mix;
            }
            if (++pos_ >= taps_) pos_ = 0;
        }
    }

    uint8_t paramCount() const override { return cab::kNumParams; }

private:
    void rebuildReversed() {
        for (size_t i = 0; i < taps_; ++i) rev_[taps_ - 1 - i] = coefs_[i];
    }

    float coefs_[kMaxTaps]{};
    float rev_[kMaxTaps]{};                          // 反向系数，配合升序读取
    float hist_[kNumChannels][2 * kMaxTaps]{};       // 镜像历史，免取模
    size_t taps_ = 0;
    size_t pos_ = 0;
    bool irLoaded_ = false;
    float hpX_[kNumChannels] = {};
    float hpY_[kNumChannels] = {};
    float lpState_[kNumChannels] = {};
    SmoothedParam mix_;
    SmoothedParam highCutSm_;
    SmoothedParam lowCutSm_;
};

} // namespace fx
