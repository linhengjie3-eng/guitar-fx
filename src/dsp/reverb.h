#pragma once
// ============================================================================
// 混响（Reverb）：Freeverb 结构
//
// 原理：8 个并联的梳状滤波器（Comb）制造密集的早期反射，
// 再串 4 个全通滤波器（Allpass）让回声更平滑、更扩散。
// 左右声道使用略微错开的延迟长度（stereo spread），得到自然的立体声混响。
//
// 参数：
//   size     -> 房间大小（反馈量 0.70..0.98）
//   damping  -> 高频阻尼（越高高频衰减越快，像有地毯的房间）
//   mix      -> 干湿比
//   preDelay -> 0..90ms 预延迟（干声与混响之间留空隙，声音更清晰）
//
// 内存：约 150KB（48kHz 立体声），量产板建议放 SDRAM。
// ============================================================================
#include <cmath>
#include <cstring>
#include <new>

#include "audio/effect.h"
#include "audio/param_ids.h"
#include "dsp/delay_line.h"

namespace fx {

class Reverb : public Effect {
public:
    static constexpr size_t kNumCombs = 8;
    static constexpr size_t kNumAllpass = 4;
    static constexpr size_t kStereoSpread = 23;

    Reverb() {
        setParam(reverb::kSize, 0.5f);
        setParam(reverb::kDamping, 0.5f);
        setParam(reverb::kMix, 0.0f);
        setParam(reverb::kPreDelay, 0.2f);
    }

    ~Reverb() override { freeBuffers(); }

    const char* name() const override { return "Reverb"; }

    bool prepare(float sampleRate, size_t maxBlockFrames) override {
        sampleRate_ = sampleRate;
        freeBuffers();
        ok_ = true;

        const float scale = sampleRate_ / 44100.0f;
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t i = 0; i < kNumCombs; ++i) {
                size_t len = static_cast<size_t>(kCombTuning[i] * scale) + 1;
                if (ch == 1) len += kStereoSpread;
                if (!comb_[ch][i].init(len)) ok_ = false;
            }
            for (size_t i = 0; i < kNumAllpass; ++i) {
                size_t len = static_cast<size_t>(kAllpassTuning[i] * scale) + 1;
                if (ch == 1) len += kStereoSpread;
                if (!ap_[ch][i].init(len)) ok_ = false;
            }
        }

        const size_t preMax = static_cast<size_t>(sampleRate_ * 0.090f) + 2;
        if (!preLine_.prepare(preMax)) ok_ = false;

        const float blockRate = sampleRate_ / static_cast<float>(maxBlockFrames > 0 ? maxBlockFrames : 1);
        sizeSm_.prepareBlockRate(blockRate, 0.02f);
        dampSm_.prepareBlockRate(blockRate, 0.02f);
        preDelaySm_.prepare(sampleRate_, 0.05f);

        mix_.prepare(sampleRate_, 0.03f);
        mix_.reset(getParam(reverb::kMix));
        sizeSm_.reset(mapLin(getParam(reverb::kSize), 0.0f, 1.0f));
        dampSm_.reset(mapLin(getParam(reverb::kDamping), 0.0f, 1.0f));
        preDelaySm_.reset(mapLin(getParam(reverb::kPreDelay), 0.0f, 90.0f) * sampleRate_ * 0.001f);
        reset();
        return ok_;
    }

    void reset() override {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t i = 0; i < kNumCombs; ++i) comb_[ch][i].clear();
            for (size_t i = 0; i < kNumAllpass; ++i) ap_[ch][i].clear();
        }
        preLine_.clear();
    }

    void process(float* const* buf, size_t frames) override {
        if (!ok_) return; // 内存分配失败：干声直通，绝不读取空缓冲区

        sizeSm_.setTarget(mapLin(paramTarget(reverb::kSize), 0.0f, 1.0f));
        dampSm_.setTarget(mapLin(paramTarget(reverb::kDamping), 0.0f, 1.0f));
        preDelaySm_.setTarget(mapLin(paramTarget(reverb::kPreDelay), 0.0f, 90.0f) * sampleRate_ * 0.001f);

        const float room = sizeSm_.next();
        const float feedback = 0.70f + room * 0.28f;                            // 0.70..0.98
        const float damp = dampSm_.next() * 0.4f;

        constexpr float kInputGain = 0.015f; // Freeverb 的固定输入增益
        constexpr float kWetGain = 3.0f;

        mix_.setTarget(paramTarget(reverb::kMix));
        const float mixTarget = paramTarget(reverb::kMix);
        if (mixTarget <= 0.0f && mix_.current() <= 1.0e-5f) return; // 完全干声时省 CPU

        for (size_t n = 0; n < frames; ++n) {
            float mono = 0.0f;
            for (size_t ch = 0; ch < kNumChannels; ++ch) mono += buf[ch][n];
            mono /= static_cast<float>(kNumChannels);

            // 预延迟：让干声先出来，混响稍后再到，声音更清晰
            const float preSamples = preDelaySm_.next();
            const float pd = preLine_.read(preSamples + 1.0f);
            preLine_.write(mono);

            const float in = pd * kInputGain;

            float out[kNumChannels] = {};
            for (size_t i = 0; i < kNumCombs; ++i) {
                for (size_t ch = 0; ch < kNumChannels; ++ch) {
                    out[ch] += comb_[ch][i].process(in, feedback, damp);
                }
            }
            for (size_t i = 0; i < kNumAllpass; ++i) {
                for (size_t ch = 0; ch < kNumChannels; ++ch) {
                    out[ch] = ap_[ch][i].process(out[ch]);
                }
            }

            const float mix = mix_.next();
            for (size_t ch = 0; ch < kNumChannels; ++ch) {
                buf[ch][n] = buf[ch][n] * (1.0f - mix) + out[ch] * kWetGain * mix;
            }
        }
    }

    uint8_t paramCount() const override { return reverb::kNumParams; }

private:
    class Comb {
    public:
        ~Comb() { release(); }
        bool init(size_t size) {
            release();
            if (size == 0) return true;
            buf_ = new (std::nothrow) float[size];
            if (buf_ == nullptr) return false;
            size_ = size;
            std::memset(buf_, 0, size_ * sizeof(float));
            return true;
        }
        void release() {
            delete[] buf_;
            buf_ = nullptr;
            size_ = 0;
            idx_ = 0;
            store_ = 0.0f;
        }
        void clear() {
            if (buf_ != nullptr) std::memset(buf_, 0, size_ * sizeof(float));
            idx_ = 0;
            store_ = 0.0f;
        }
        float process(float in, float feedback, float damp) {
            const float out = buf_[idx_];
            store_ = out * (1.0f - damp) + store_ * damp;
            buf_[idx_] = in + store_ * feedback;
            if (++idx_ >= size_) idx_ = 0;
            return out;
        }
    private:
        float* buf_ = nullptr;
        size_t size_ = 0;
        size_t idx_ = 0;
        float store_ = 0.0f;
    };

    class Allpass {
    public:
        ~Allpass() { release(); }
        bool init(size_t size) {
            release();
            if (size == 0) return true;
            buf_ = new (std::nothrow) float[size];
            if (buf_ == nullptr) return false;
            size_ = size;
            std::memset(buf_, 0, size_ * sizeof(float));
            return true;
        }
        void release() {
            delete[] buf_;
            buf_ = nullptr;
            size_ = 0;
            idx_ = 0;
        }
        void clear() {
            if (buf_ != nullptr) std::memset(buf_, 0, size_ * sizeof(float));
            idx_ = 0;
        }
        float process(float in) {
            const float bufout = buf_[idx_];
            const float out = -in + bufout;
            buf_[idx_] = in + bufout * 0.5f;
            if (++idx_ >= size_) idx_ = 0;
            return out;
        }
    private:
        float* buf_ = nullptr;
        size_t size_ = 0;
        size_t idx_ = 0;
    };

    void freeBuffers() {
        for (size_t ch = 0; ch < kNumChannels; ++ch) {
            for (size_t i = 0; i < kNumCombs; ++i) comb_[ch][i].release();
            for (size_t i = 0; i < kNumAllpass; ++i) ap_[ch][i].release();
        }
    }

    static constexpr unsigned kCombTuning[kNumCombs] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
    static constexpr unsigned kAllpassTuning[kNumAllpass] = {556, 441, 341, 225};

    Comb comb_[kNumChannels][kNumCombs];
    Allpass ap_[kNumChannels][kNumAllpass];
    DelayLine preLine_;
    SmoothedParam mix_;
    SmoothedParam sizeSm_;
    SmoothedParam dampSm_;
    SmoothedParam preDelaySm_;
    bool ok_ = false;
};

} // namespace fx
