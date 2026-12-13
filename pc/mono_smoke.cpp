// ============================================================================
// 单声道构建冒烟测试（ESP32-S3 用 FX_MONO=1 编译）
//
// 编译（在 build_pc.bat 里会自动执行）：
//   cl /std:c++17 /O2 /DFX_MONO=1 /I src pc/mono_smoke.cpp ...
//
// 目的：验证 FX_MONO=1 时所有效果器/引擎在 1 声道下能编译、能运行、输出有限。
// ============================================================================
#include <cmath>
#include <cstdio>
#include <vector>

#include "audio/audio_engine.h"
#include "audio/param_ids.h"
#include "preset/preset.h"

using namespace fx;

int main() {
    std::printf("=== FX_MONO=%d 单声道冒烟测试 ===\n", FX_MONO);
    if (kNumChannels != 1) {
        std::printf("[FAIL] 该测试必须用 -DFX_MONO=1 编译\n");
        return 1;
    }

    AudioEngine engine;
    if (!engine.prepare(48000.0f, 64)) {
        std::printf("[FAIL] 引擎初始化失败\n");
        return 1;
    }

    // 打开全部效果，验证单声道下每个效果器都能处理
    Preset p;
    p.init();
    p.enabledMask = 0;
    for (uint8_t s = 0; s < kNumSlots; ++s) p.setSlotEnabled(s, true);
    p.setParam(kSlotDrive, drive::kDrive, 0.5f);
    p.setParam(kSlotDelay, delay::kMix, 0.3f);
    p.setParam(kSlotReverb, reverb::kMix, 0.2f);
    p.setParam(kSlotCab, cab::kMix, 0.7f);
    p.setParam(kSlotChorus, chorus::kMix, 0.3f);
    p.masterGain = 0.8f;
    engine.applyPresetImmediate(p);
    engine.reset();

    constexpr size_t kBlock = 64;
    std::vector<float> in(kBlock), out(kBlock);
    bool finite = true;
    float peak = 0.0f;
    double sumSq = 0.0;
    size_t count = 0;

    for (size_t b = 0; b < 2000; ++b) {
        for (size_t i = 0; i < kBlock; ++i) {
            const size_t n = b * kBlock + i;
            in[i] = 0.2f * std::sin(2.0f * kPi * 220.0f * static_cast<float>(n) / 48000.0f);
        }
        const float* pin[1] = {in.data()};
        float* pout[1] = {out.data()};
        engine.processBlock(pin, pout, kBlock);
        for (float v : out) {
            if (!std::isfinite(v)) finite = false;
            peak = std::max(peak, std::fabs(v));
            sumSq += static_cast<double>(v) * v;
            ++count;
        }
    }

    const double rms = std::sqrt(sumSq / static_cast<double>(count));
    std::printf("声道数=%zu  整链延迟=%zu 采样  峰值=%.3f  RMS=%.4f\n", kNumChannels,
                engine.latencySamples(), peak, rms);
    const bool ok = finite && peak < 2.0f && rms > 1.0e-4;
    std::printf("结果: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
