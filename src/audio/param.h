#pragma once
// ============================================================================
// 参数映射 + 参数平滑
//
// 设计约定（整个工程统一遵守）：
//   1. 预设/UI/MIDI 里保存和传递的参数永远是 0..1 的归一化值；
//      效果器内部用 mapLin / mapExp 映射到物理量（dB、Hz、ms、倍数）。
//   2. UI 线程写目标值（setTarget），音频线程每采样调用 next() 得到平滑值。
//      这样旋钮快速转动时不会出现“拉链噪声”（zipper noise）。
//   3. 参数平滑器只允许音频线程读，写目标是原子操作，是线程安全的。
// ============================================================================
#include <atomic>
#include <cmath>

namespace fx {

constexpr float kPi = 3.14159265358979323846f;

// 线性映射：x ∈ [0,1] -> [lo, hi]
inline float mapLin(float x, float lo, float hi) { return lo + (hi - lo) * x; }

// 指数映射：常用于频率、时间、增益倍数（听感上是均匀的）
inline float mapExp(float x, float lo, float hi) {
    if (lo <= 0.0f) return lo + (hi - lo) * x;
    return lo * std::pow(hi / lo, x);
}

// dB <-> 线性增益
inline float dbToGain(float db) { return std::pow(10.0f, db * 0.05f); }
inline float gainToDb(float g) { return 20.0f * std::log10(g > 1.0e-9f ? g : 1.0e-9f); }

inline float clamp01(float x) {
    if (!std::isfinite(x)) return 0.0f; // NaN/Inf 一律回到安全值，防止污染整条反馈链
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}
inline float clampf(float x, float lo, float hi) {
    if (!std::isfinite(x)) return lo;
    return x < lo ? lo : (x > hi ? hi : x);
}

// 快速 tanh 近似（3/3 有理式，|x|>=3 直接饱和到 ±1）。
// 单精度 FPU 上 newlib 的 tanhf 约 600 周期，失真/软限幅每块要算几百次，
// 换成 6 次乘加后听感差异在 2% 以内，CPU 占用下降一个数量级。
inline float fastTanh(float x) {
    if (x >= 3.0f) return 1.0f;
    if (x <= -3.0f) return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

// ----------------------------------------------------------------------------
// 一阶低通式平滑（指数趋近）。
// 用法：prepare() 里设置采样率和时间常数；音频线程每个采样调用 next()。
// 写目标值可以来自任意线程（内部用 atomic）。
// ----------------------------------------------------------------------------
class SmoothedParam {
public:
    void prepare(float sampleRate, float rampSeconds = 0.02f) {
        const float rc = sampleRate * rampSeconds;
        coeff_ = (rc > 0.0f) ? (1.0f - std::exp(-1.0f / rc)) : 1.0f;
        if (coeff_ > 1.0f) coeff_ = 1.0f;
    }
    // 按“块速率”配置平滑：每块只调用一次 next() 时使用。
    // 用于滤波器系数类参数（EQ、tone、混响 size 等），避免每块跳变的阶梯噪声。
    void prepareBlockRate(float blocksPerSecond, float rampSeconds = 0.02f) {
        const float rc = blocksPerSecond * rampSeconds;
        coeff_ = (rc > 0.0f) ? (1.0f - std::exp(-1.0f / rc)) : 1.0f;
        if (coeff_ > 1.0f) coeff_ = 1.0f;
    }
    void setTarget(float v) { target_.store(v, std::memory_order_relaxed); }
    float target() const { return target_.load(std::memory_order_relaxed); }
    void reset(float v) {
        current_ = v;
        target_.store(v, std::memory_order_relaxed);
    }
    float next() {
        const float t = target_.load(std::memory_order_relaxed);
        current_ += coeff_ * (t - current_);
        return current_;
    }
    float current() const { return current_; }

private:
    std::atomic<float> target_{0.0f};
    float current_ = 0.0f;
    float coeff_ = 0.01f;
};

// ----------------------------------------------------------------------------
// 线性斜坡：用于旁路切换的 dry/wet crossfade。
// 与指数平滑不同，它能在固定采样数内精确到达目标，切换时长可控。
// ----------------------------------------------------------------------------
class LinearRamp {
public:
    void prepare(float sampleRate, float seconds = 0.02f) {
        const float samples = sampleRate * seconds;
        step_ = (samples > 0.0f) ? (1.0f / samples) : 1.0f;
    }
    void snap(float v) {
        current_ = v;
        target_ = v;
    }
    void setTarget(float v) { target_ = v; }
    float target() const { return target_; }
    float current() const { return current_; }
    float next() {
        if (current_ < target_) {
            current_ += step_;
            if (current_ > target_) current_ = target_;
        } else if (current_ > target_) {
            current_ -= step_;
            if (current_ < target_) current_ = target_;
        }
        return current_;
    }

private:
    float current_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.001f;
};

} // namespace fx
