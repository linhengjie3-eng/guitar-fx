#pragma once
// ============================================================================
// PC 试听工具共用预设（与离线测试/演示音频保持一致）
// 目标：真实 DI 输入时尽量接近“放大器 + 箱体”的听感，不要塑料味。
// ============================================================================
#include <cstring>

#include "audio/param_ids.h"
#include "preset/preset.h"

namespace demopresets {

inline void set_name(fx::Preset& p, const char* name) {
    std::memset(p.name, 0, sizeof(p.name));
    std::strncpy(p.name, name, sizeof(p.name) - 1);
}

// 干声（仅确认输入/直通，不做染色）
inline fx::Preset makeDry() {
    fx::Preset p;
    p.init();
    set_name(p, "Dry");
    p.enabledMask = 0;
    p.setSlotEnabled(fx::kSlotEq, true); // EQ 全 0.5 = 0dB 平坦
    p.masterGain = 0.8f;
    return p;
}

inline fx::Preset makeClean() {
    fx::Preset p;
    p.init();
    set_name(p, "Clean");
    p.enabledMask = 0;
    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.45f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.5f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.55f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.54f);
    p.setSlotEnabled(fx::kSlotDelay, true);
    p.setParam(fx::kSlotDelay, fx::delay::kTime, 0.32f);
    p.setParam(fx::kSlotDelay, fx::delay::kFeedback, 0.2f);
    p.setParam(fx::kSlotDelay, fx::delay::kTone, 0.5f);
    p.setParam(fx::kSlotDelay, fx::delay::kMix, 0.08f);
    p.setSlotEnabled(fx::kSlotReverb, true);
    p.setParam(fx::kSlotReverb, fx::reverb::kSize, 0.45f);
    p.setParam(fx::kSlotReverb, fx::reverb::kDamping, 0.55f);
    p.setParam(fx::kSlotReverb, fx::reverb::kMix, 0.10f);
    p.setParam(fx::kSlotReverb, fx::reverb::kPreDelay, 0.3f);
    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.72f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.55f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.28f);
    p.masterGain = 0.85f;
    return p;
}

inline fx::Preset makeCrunch() {
    fx::Preset p;
    p.init();
    set_name(p, "Crunch");
    p.enabledMask = 0;
    p.setSlotEnabled(fx::kSlotGate, true);
    p.setParam(fx::kSlotGate, fx::gate::kThreshold, 0.2f);
    p.setParam(fx::kSlotGate, fx::gate::kRelease, 0.3f);
    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.45f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.55f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.5f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.55f);
    p.setSlotEnabled(fx::kSlotDrive, true);
    p.setParam(fx::kSlotDrive, fx::drive::kDrive, 0.45f);
    p.setParam(fx::kSlotDrive, fx::drive::kTone, 0.7f);
    p.setParam(fx::kSlotDrive, fx::drive::kLevel, 0.46f);
    p.setSlotEnabled(fx::kSlotReverb, true);
    p.setParam(fx::kSlotReverb, fx::reverb::kSize, 0.32f);
    p.setParam(fx::kSlotReverb, fx::reverb::kDamping, 0.62f);
    p.setParam(fx::kSlotReverb, fx::reverb::kMix, 0.06f);
    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.9f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.55f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.28f);
    p.masterGain = 0.8f;
    return p;
}

inline fx::Preset makeLead() {
    fx::Preset p;
    p.init();
    set_name(p, "Lead");
    p.enabledMask = 0;
    p.setSlotEnabled(fx::kSlotGate, true);
    p.setParam(fx::kSlotGate, fx::gate::kThreshold, 0.24f);
    p.setParam(fx::kSlotGate, fx::gate::kRelease, 0.38f);
    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.45f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.6f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.55f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.53f);
    p.setSlotEnabled(fx::kSlotDrive, true);
    p.setParam(fx::kSlotDrive, fx::drive::kDrive, 0.55f);
    p.setParam(fx::kSlotDrive, fx::drive::kTone, 0.7f);
    p.setParam(fx::kSlotDrive, fx::drive::kLevel, 0.5f);
    p.setSlotEnabled(fx::kSlotChorus, true);
    p.setParam(fx::kSlotChorus, fx::chorus::kRate, 0.3f);
    p.setParam(fx::kSlotChorus, fx::chorus::kDepth, 0.35f);
    p.setParam(fx::kSlotChorus, fx::chorus::kMix, 0.12f);
    p.setSlotEnabled(fx::kSlotDelay, true);
    p.setParam(fx::kSlotDelay, fx::delay::kTime, 0.35f);
    p.setParam(fx::kSlotDelay, fx::delay::kFeedback, 0.35f);
    p.setParam(fx::kSlotDelay, fx::delay::kTone, 0.55f);
    p.setParam(fx::kSlotDelay, fx::delay::kMix, 0.2f);
    p.setSlotEnabled(fx::kSlotReverb, true);
    p.setParam(fx::kSlotReverb, fx::reverb::kSize, 0.5f);
    p.setParam(fx::kSlotReverb, fx::reverb::kDamping, 0.55f);
    p.setParam(fx::kSlotReverb, fx::reverb::kMix, 0.12f);
    p.setParam(fx::kSlotReverb, fx::reverb::kPreDelay, 0.3f);
    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.9f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.55f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.3f);
    p.masterGain = 0.8f;
    return p;
}

// Gate + Drive + Delay（用户指定组合：一个降噪、一个过载、一个 Delay）
// Delay 用 ~400ms、反馈 0.4、mix 0.3，给音色加空间感，解决“太干”。
inline fx::Preset makeGateDriveDelay() {
    fx::Preset p;
    p.init();
    set_name(p, "GateDriveDelay");
    p.enabledMask = 0;

    p.setSlotEnabled(fx::kSlotGate, true);
    p.setParam(fx::kSlotGate, fx::gate::kThreshold, 0.16f);
    p.setParam(fx::kSlotGate, fx::gate::kRelease, 0.3f);

    p.setSlotEnabled(fx::kSlotDrive, true);
    p.setParam(fx::kSlotDrive, fx::drive::kDrive, 0.5f);
    p.setParam(fx::kSlotDrive, fx::drive::kTone, 0.68f);
    p.setParam(fx::kSlotDrive, fx::drive::kLevel, 0.48f);

    p.setSlotEnabled(fx::kSlotDelay, true);
    p.setParam(fx::kSlotDelay, fx::delay::kTime, 0.72f); // ~400ms
    p.setParam(fx::kSlotDelay, fx::delay::kFeedback, 0.42f);
    p.setParam(fx::kSlotDelay, fx::delay::kTone, 0.7f);
    p.setParam(fx::kSlotDelay, fx::delay::kMix, 0.3f);

    p.masterGain = 0.85f;
    return p;
}

// 同上，但多一个轻混响，更“湿”（如果 Gate+Drive+Delay 还觉得干就用这个）
inline fx::Preset makeGateDriveDelayWet() {
    fx::Preset p = makeGateDriveDelay();
    set_name(p, "GDD Wet");
    p.setSlotEnabled(fx::kSlotReverb, true);
    p.setParam(fx::kSlotReverb, fx::reverb::kSize, 0.5f);
    p.setParam(fx::kSlotReverb, fx::reverb::kDamping, 0.55f);
    p.setParam(fx::kSlotReverb, fx::reverb::kMix, 0.18f);
    p.setParam(fx::kSlotReverb, fx::reverb::kPreDelay, 0.3f);
    return p;
}

} // namespace demopresets
