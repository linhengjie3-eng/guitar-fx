#pragma once
// ============================================================================
// 2x 过采样器（Oversampler2x）
//
// 为什么失真效果一定要过采样？
//   非线性运算（tanh、削波）会产生远高于原信号带宽的谐波。
//   48kHz 采样率下，超过 24kHz 的谐波会“折返”到可听频段（混叠），
//   听感就是失真“发毛、发砂”。先把信号升到 96kHz 做非线性，再降回 48kHz，
//   混叠就被推到 48kHz 以上，可听频段干净很多。
//
// 实现：插零升采样 -> 半带 FIR 低通 -> 非线性 -> FIR 低通 -> 抽取
// 采用 31 抽头窗函数 sinc 滤波器，延迟 15 个 1x 采样（约 0.31ms@48k）。
//
// 滤波器系数在 prepare() 里设计，音频线程只做乘加。
// ============================================================================
#include <cmath>
#include <cstddef>
#include <cstring>

namespace fx {

// 窗函数 sinc 低通（Hamming 窗），归一化到指定直流增益。
class FirFilter {
public:
    static constexpr size_t kMaxTaps = 63;

    void design(size_t taps, float cutoffNorm, float dcGain) {
        if (taps < 3) taps = 3;
        if (taps > kMaxTaps) taps = kMaxTaps;
        if ((taps & 1u) == 0u) --taps;
        if (taps < 3) taps = 3;
        taps_ = static_cast<int>(taps);
        center_ = taps_ / 2;

        double sum = 0.0;
        for (int i = 0; i < taps_; ++i) {
            const int n = i - center_;
            const double sinc = (n == 0) ? (2.0 * static_cast<double>(cutoffNorm))
                                         : (std::sin(2.0 * 3.14159265358979323846 * cutoffNorm * n) /
                                            (3.14159265358979323846 * n));
            const double w = 0.54 - 0.46 * std::cos(2.0 * 3.14159265358979323846 * i /
                                                    static_cast<double>(taps_ - 1));
            h_[i] = static_cast<float>(sinc * w);
            sum += h_[i];
        }
        if (std::fabs(sum) < 1.0e-12) sum = 1.0;
        const float norm = static_cast<float>(static_cast<double>(dcGain) / sum);
        for (int i = 0; i < taps_; ++i) h_[i] *= norm;
        // 镜像历史缓冲用升序读取：rev_[k] 对应最老 -> 最新的系数
        for (int i = 0; i < taps_; ++i) hr_[i] = h_[taps_ - 1 - i];

        std::memset(hist_, 0, sizeof(hist_));
        pos_ = 0;
    }

    void clear() {
        std::memset(hist_, 0, sizeof(hist_));
        pos_ = 0;
    }

    // 每个采样一次乘加（直接型卷积，O(taps)）
    // 历史缓冲写两份（pos 与 pos+taps），读取变成连续升序，循环里没有取模/回绕分支
    float process(float x) {
        hist_[pos_] = x;
        hist_[pos_ + static_cast<size_t>(taps_)] = x;
        const float* p = &hist_[pos_ + 1];
        float y = 0.0f;
        for (int i = 0; i < taps_; ++i) y += hr_[i] * p[i];
        if (++pos_ >= static_cast<size_t>(taps_)) pos_ = 0;
        return y;
    }

    int latency() const { return center_; }

private:
    float h_[kMaxTaps]{};
    float hr_[kMaxTaps]{};
    float hist_[2 * kMaxTaps]{};
    int taps_ = 0;
    int center_ = 0;
    size_t pos_ = 0;
};

class Oversampler2x {
public:
    // 15 抽头：48k 下每块 64 帧的 FIR 开销约为 31 抽头的一半，
    // 配合削波前 9kHz 低通，混叠抑制对吉他失真够用。
    static constexpr size_t kTaps = 15;

    void prepare() {
        // 2x 采样率域里，截止 0.25（= 原始采样率的 Nyquist）
        // 升采样滤波器直流增益 2：补偿插零后幅度减半
        up_.design(kTaps, 0.25f, 2.0f);
        down_.design(kTaps, 0.25f, 1.0f);
    }

    void clear() {
        up_.clear();
        down_.clear();
    }

    // 升/降采样单步，供 Oversampler4x 级联使用
    float upSample(float x) { return up_.process(x); }
    float downSample(float x) { return down_.process(x); }

    // 处理一个 2x 域采样：内部再升到 4x 做 shaper，再降回 2x
    template <typename Shaper>
    float processSample(float x, Shaper shaper) {
        const float u0 = up_.process(x);
        const float u1 = up_.process(0.0f);
        const float v0 = shaper(u0);
        const float v1 = shaper(u1);
        const float y = down_.process(v0);
        (void)down_.process(v1);
        return y;
    }

    // 原地处理一块单声道数据：每输入 1 个采样，产生 2 个 2x 采样交给 shaper，
    // 再降采样回 1 个采样写回 buf。shaper 是形如 float(float) 的可调用对象。
    template <typename Shaper>
    void process(float* buf, size_t frames, Shaper shaper) {
        for (size_t n = 0; n < frames; ++n) {
            const float x = buf[n];
            const float u0 = up_.process(x);
            const float u1 = up_.process(0.0f);
            const float v0 = shaper(u0);
            const float v1 = shaper(u1);
            // 保留偶数相位输出：总群延迟恰好等于标称的 (kTaps-1)/2 个 1x 采样
            buf[n] = down_.process(v0);
            (void)down_.process(v1); // 推进 2x 域滤波器状态
        }
    }

    // 1x 采样率下的总延迟：
    //   上采样滤波器群延迟 (kTaps-1)/2 个 2x 采样
    // + 下采样滤波器群延迟 (kTaps-1)/2 个 2x 采样
    // = (kTaps-1) 个 2x 采样 = (kTaps-1)/2 个 1x 采样 = 7 @ 48kHz（15 抽头）
    static constexpr int latencySamples() { return static_cast<int>((kTaps - 1) / 2); }

private:
    FirFilter up_;
    FirFilter down_;
};

// ============================================================================
// 4x 过采样：两级 2x 级联
//   48k -> 96k -> 192k 做非线性 -> 96k -> 48k
// 两级各用 31 抽头半带 FIR；延迟 = 15 + 15/2 ≈ 23 个 1x 采样。
// 相比 2x，高增益失真的高频“发砂/混叠”明显更少。
// ============================================================================
class Oversampler4x {
public:
    void prepare() {
        stage1_.prepare();
        stage2_.prepare();
    }

    void clear() {
        stage1_.clear();
        stage2_.clear();
    }

    template <typename Shaper>
    void process(float* buf, size_t frames, Shaper shaper) {
        for (size_t n = 0; n < frames; ++n) {
            const float x = buf[n];
            // 第一级升到 2x
            const float u0 = stage1_.upSample(x);
            const float u1 = stage1_.upSample(0.0f);
            // 第二级把每个 2x 采样升到 4x、做非线性、降回 2x
            const float w0 = stage2_.processSample(u0, shaper);
            const float w1 = stage2_.processSample(u1, shaper);
            // 第一级降回 1x，保留偶数相位
            buf[n] = stage1_.downSample(w0);
            (void)stage1_.downSample(w1);
        }
    }

    static constexpr int latencySamples() {
        return Oversampler2x::latencySamples() +
               (Oversampler2x::latencySamples() + 1) / 2; // 15 + 8 = 23
    }

private:
    Oversampler2x stage1_;
    Oversampler2x stage2_;
};

} // namespace fx
