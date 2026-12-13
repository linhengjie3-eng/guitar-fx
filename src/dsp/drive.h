#pragma once
// ============================================================================
// 过载/失真（Overdrive）
//
// 信号链：预增益 -> 2x 过采样 -> 软/硬混合削波 -> tilt 音色 -> 电平
//
// 参数：
//   drive -> 1x..80x 预增益（指数映射，听感均匀，带自动增益补偿）
//   tone  -> 0..1 tilt：0 偏暗厚，1 偏亮
//   level -> 0..2 输出电平（0.5 = 1.0x）
//
// 关键点：
//   - 2x 过采样（48k -> 96k 做非线性）：ESP32-S3 单核要同时跑
//     IR 卷积/延迟/混响，4x 实测会把 64 帧块拖到 2.4ms（实时预算 1.33ms），
//     所以这里用 2x + 削波前 9kHz 低通控制高频毛刺
//   - 软 tanh 与硬削波按 drive 混合，高增益时更“利”
//   - 自动增益 1/sqrt(drive)，换增益时音量不跳
//   - 后级 tilt 音色替代单一低通，更接近音箱 tone
//   - 本效果器有 7 个采样延迟，引擎会自动做旁路延迟补偿
// ============================================================================
#include <algorithm>
#include <cmath>

#include "audio/effect.h"
#include "audio/param_ids.h"
#include "dsp/oversampler.h"

namespace fx {

class Overdrive : public Effect {
public:
    Overdrive() {
        setParam(drive::kDrive, 0.2f);
        setParam(drive::kTone, 0.6f);
        setParam(drive::kLevel, 0.5f);
    }

    const char* name() const override { return "Drive"; }

    bool prepare(float sampleRate, size_t maxBlockFrames) override {
        sampleRate_ = sampleRate;
        for (size_t ch = 0; ch < kNumChannels; ++ch) os_[ch].prepare();

        driveLin_.prepare(sampleRate_, 0.02f);
        level_.prepare(sampleRate_, 0.02f);
        toneSm_.prepare(sampleRate_, 0.02f);

        driveLin_.reset(mapExp(getParam(drive::kDrive), 1.0f, 80.0f));
        level_.reset(mapLin(getParam(drive::kLevel), 0.0f, 2.0f));
        toneSm_.reset(getParam(drive::kTone));
        reset();
        return true;
    }

    void reset() override {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            os_[ch].clear();
            toneState_[ch] = 0.0f;
            preState_[ch] = 0.0f;
            preHpState_[ch] = 0.0f;
        }
    }

    void process(float* const* buf, size_t frames) override {
        // 每块读一次目标；连续量逐采样平滑
        driveLin_.setTarget(mapExp(paramTarget(drive::kDrive), 1.0f, 80.0f));
        level_.setTarget(mapLin(paramTarget(drive::kLevel), 0.0f, 2.0f));

        toneSm_.setTarget(paramTarget(drive::kTone));
        const float tone = toneSm_.next();
        // 固定 800Hz 分频，tone 只调低频/高频比例，比单一低通更接近音箱
        const float splitCoeff = 1.0f - std::exp(-2.0f * kPi * 800.0f / sampleRate_);
        // 削波前先收一点 9k 以上高频，减少“数字毛刺/发砂”
        const float preCoeff = 1.0f - std::exp(-2.0f * kPi * 9000.0f / sampleRate_);
        // 模拟放大器输入耦合：90Hz 一阶高通，去掉过载时的低频糊/轰鸣
        const float hpCoeff = 1.0f - std::exp(-2.0f * kPi * 90.0f / sampleRate_);

        // 1) 预增益 + 自动增益 + 前置低通 + 输入高通
        // 自动增益每块算一次：sqrt 在 S3 上也不便宜，旋钮平滑到块级听不出台阶
        const float autoComp = 1.0f / std::sqrt(std::max(driveLin_.current(), 1.0e-3f));
        for (size_t n = 0; n < frames; ++n) {
            const float g = driveLin_.next();
            const float comp = autoComp;
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                const float x = buf[ch][n] * g;
                preState_[ch] += preCoeff * (x - preState_[ch]);
                preHpState_[ch] += hpCoeff * (preState_[ch] - preHpState_[ch]);
                buf[ch][n] = (preState_[ch] - preHpState_[ch]) * comp;
            }
        }

        // 2) 2x 过采样 + 软/硬混合削波；drive 越大硬削比例越高，金属/punk 更利
        const float blend = 0.2f * std::clamp(paramTarget(drive::kDrive), 0.0f, 1.0f);
        const float bias = 0.12f;
        const float biasComp = fastTanh(bias);
        auto shaper = [&](float x) {
            const float soft = fastTanh(x + bias) - biasComp;
            const float hard = std::clamp(x, -1.0f, 1.0f);
            return soft + (hard - soft) * blend;
        };
        for (size_t ch = 0; ch < kNumChannels; ++ch) os_[ch].process(buf[ch], frames, shaper);

        // 3) tilt 音色 + 电平
        const float lowGain = 1.3f - 0.6f * tone;
        const float highGain = 0.3f + 0.9f * tone;
        for (size_t n = 0; n < frames; ++n) {
            const float lg = level_.next();
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                toneState_[ch] += splitCoeff * (buf[ch][n] - toneState_[ch]);
                const float low = toneState_[ch];
                const float high = buf[ch][n] - low;
                buf[ch][n] = (low * lowGain + high * highGain) * lg;
            }
        }
    }

    uint8_t paramCount() const override { return drive::kNumParams; }
    size_t latencySamples() const override { return static_cast<size_t>(Oversampler2x::latencySamples()); }

private:
    Oversampler2x os_[kNumChannels];
    SmoothedParam driveLin_;
    SmoothedParam level_;
    SmoothedParam toneSm_;
    float toneState_[kNumChannels] = {};
    float preState_[kNumChannels] = {};
    float preHpState_[kNumChannels] = {};
};

} // namespace fx
