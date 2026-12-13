#pragma once
// ============================================================================
// Biquad（二阶 IIR 滤波器）：EQ、分频、箱体/拾音器模拟的通用积木
//
// 使用 Robert Bristow-Johnson 的 "Audio EQ Cookbook" 系数公式。
// 系数只在参数变化时（每块一次）重新计算，音频线程逐采样只做 5 次乘加。
//
// 注意：低频 + 大增益 + 低 Q 时系数较敏感，因此系数用 double 计算后再转 float。
// ============================================================================
#include <cmath>

#include "audio/param.h"

namespace fx {

class Biquad {
public:
    enum Type { kLowShelf, kPeaking, kHighShelf, kLowpass, kHighpass };

    void reset() { x1_ = x2_ = y1_ = y2_ = 0.0f; }

    // 只复制系数（不复制滤波器状态），用于两个声道共用同一组系数
    void copyCoefficientsFrom(const Biquad& other) {
        b0_ = other.b0_;
        b1_ = other.b1_;
        b2_ = other.b2_;
        a1_ = other.a1_;
        a2_ = other.a2_;
    }

    void set(Type type, float sampleRate, float freq, float gainDb, float q, float shelfSlope = 1.0f) {
        const double fs = static_cast<double>(sampleRate);
        double f = static_cast<double>(freq);
        if (f < 10.0) f = 10.0;
        if (f > fs * 0.49) f = fs * 0.49;
        const double A = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
        const double w0 = 2.0 * 3.14159265358979323846 * f / fs;
        const double cosw = std::cos(w0);
        const double sinw = std::sin(w0);
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;

        switch (type) {
        case kLowShelf: {
            const double alpha = sinw * 0.5 * std::sqrt((A + 1.0 / A) * (1.0 / static_cast<double>(shelfSlope) - 1.0) + 2.0);
            const double sqA2 = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1.0) - (A - 1.0) * cosw + sqA2);
            b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cosw);
            b2 = A * ((A + 1.0) - (A - 1.0) * cosw - sqA2);
            a0 = (A + 1.0) + (A - 1.0) * cosw + sqA2;
            a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cosw);
            a2 = (A + 1.0) + (A - 1.0) * cosw - sqA2;
            break;
        }
        case kHighShelf: {
            const double alpha = sinw * 0.5 * std::sqrt((A + 1.0 / A) * (1.0 / static_cast<double>(shelfSlope) - 1.0) + 2.0);
            const double sqA2 = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1.0) + (A - 1.0) * cosw + sqA2);
            b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw);
            b2 = A * ((A + 1.0) + (A - 1.0) * cosw - sqA2);
            a0 = (A + 1.0) - (A - 1.0) * cosw + sqA2;
            a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosw);
            a2 = (A + 1.0) - (A - 1.0) * cosw - sqA2;
            break;
        }
        case kPeaking: {
            const double alpha = sinw / (2.0 * static_cast<double>(q));
            b0 = 1.0 + alpha * A;
            b1 = -2.0 * cosw;
            b2 = 1.0 - alpha * A;
            a0 = 1.0 + alpha / A;
            a1 = -2.0 * cosw;
            a2 = 1.0 - alpha / A;
            break;
        }
        case kLowpass: {
            const double alpha = sinw / (2.0 * static_cast<double>(q));
            b0 = (1.0 - cosw) * 0.5;
            b1 = 1.0 - cosw;
            b2 = (1.0 - cosw) * 0.5;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosw;
            a2 = 1.0 - alpha;
            break;
        }
        case kHighpass: {
            const double alpha = sinw / (2.0 * static_cast<double>(q));
            b0 = (1.0 + cosw) * 0.5;
            b1 = -(1.0 + cosw);
            b2 = (1.0 + cosw) * 0.5;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosw;
            a2 = 1.0 - alpha;
            break;
        }
        }

        const double inv = 1.0 / a0;
        b0_ = static_cast<float>(b0 * inv);
        b1_ = static_cast<float>(b1 * inv);
        b2_ = static_cast<float>(b2 * inv);
        a1_ = static_cast<float>(a1 * inv);
        a2_ = static_cast<float>(a2 * inv);
    }

    float process(float x) {
        const float y = b0_ * x + b1_ * x1_ + b2_ * x2_ - a1_ * y1_ - a2_ * y2_;
        x2_ = x1_;
        x1_ = x;
        y2_ = y1_;
        y1_ = y;
        return y;
    }

private:
    float b0_ = 1.0f, b1_ = 0.0f, b2_ = 0.0f, a1_ = 0.0f, a2_ = 0.0f;
    float x1_ = 0.0f, x2_ = 0.0f, y1_ = 0.0f, y2_ = 0.0f;
};

} // namespace fx
