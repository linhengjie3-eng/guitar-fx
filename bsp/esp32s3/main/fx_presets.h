#pragma once
// ============================================================================
// ESP32-S3 验证板预设
//
// 目标：在 S3 上尽量多开效果（配合 FX_MONO=1、延迟 600ms、IR 128 抽头）。
// 上板后逐个试听/测 CPU，再决定保留哪些。
// ============================================================================
#include <cstring>

#include "audio/param_ids.h"
#include "preset/preset.h"

namespace s3fx {

// 出厂音色版本号：音色是编译进固件包的，随 OTA 一起下发。
// 每次修改本文件里的预设（音色）就把它 +1；设备升级后第一次启动发现
// NVS 里的旧版本号不一致，只会在 Web App 里提示“有新音色”，
// 由用户确认后才恢复出厂音色——升级绝不自动覆盖用户自己调的预设。
constexpr uint32_t kFactoryPresetRevision = 4;

// 清音：EQ + 延迟 + 混响 + 轻箱体
inline fx::Preset makeClean() {
    fx::Preset p;
    p.init();
    std::memset(p.name, 0, sizeof(p.name));
    std::memcpy(p.name, "S3 Clean", 8);
    p.enabledMask = 0;

    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.52f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.5f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.58f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.56f);

    p.setSlotEnabled(fx::kSlotDelay, true);
    p.setParam(fx::kSlotDelay, fx::delay::kTime, 0.3f);
    p.setParam(fx::kSlotDelay, fx::delay::kFeedback, 0.2f);
    p.setParam(fx::kSlotDelay, fx::delay::kTone, 0.55f);
    p.setParam(fx::kSlotDelay, fx::delay::kMix, 0.12f);

    p.setSlotEnabled(fx::kSlotReverb, true);
    p.setParam(fx::kSlotReverb, fx::reverb::kSize, 0.45f);
    p.setParam(fx::kSlotReverb, fx::reverb::kDamping, 0.55f);
    p.setParam(fx::kSlotReverb, fx::reverb::kMix, 0.12f);
    p.setParam(fx::kSlotReverb, fx::reverb::kPreDelay, 0.3f);

    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.6f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.55f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.3f);

    p.masterGain = 0.85f;
    return p;
}

// 通用 solo：中频靠前、延音长、带一点延迟/混响，适合主音
inline fx::Preset makeRock() {
    fx::Preset p;
    p.init();
    std::memset(p.name, 0, sizeof(p.name));
    std::memcpy(p.name, "S3 Rock", 8);
    p.enabledMask = 0;

    p.setSlotEnabled(fx::kSlotGate, true);
    p.setParam(fx::kSlotGate, fx::gate::kThreshold, 0.14f);
    p.setParam(fx::kSlotGate, fx::gate::kRelease, 0.5f);

    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.54f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.58f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.5f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.54f);

    p.setSlotEnabled(fx::kSlotDrive, true);
    p.setParam(fx::kSlotDrive, fx::drive::kDrive, 0.62f);
    p.setParam(fx::kSlotDrive, fx::drive::kTone, 0.53f);
    p.setParam(fx::kSlotDrive, fx::drive::kLevel, 0.53f);

    p.setSlotEnabled(fx::kSlotDelay, true);
    p.setParam(fx::kSlotDelay, fx::delay::kTime, 0.38f);
    p.setParam(fx::kSlotDelay, fx::delay::kFeedback, 0.3f);
    p.setParam(fx::kSlotDelay, fx::delay::kTone, 0.58f);
    p.setParam(fx::kSlotDelay, fx::delay::kMix, 0.15f);

    p.setSlotEnabled(fx::kSlotReverb, true);
    p.setParam(fx::kSlotReverb, fx::reverb::kSize, 0.42f);
    p.setParam(fx::kSlotReverb, fx::reverb::kDamping, 0.5f);
    p.setParam(fx::kSlotReverb, fx::reverb::kMix, 0.12f);
    p.setParam(fx::kSlotReverb, fx::reverb::kPreDelay, 0.35f);

    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.8f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.5f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.3f);

    p.masterGain = 0.78f;
    return p;
}

// 金属：高增益但收住 4kHz 以上的“炸”，低频紧、中频略凹
inline fx::Preset makeMetal() {
    fx::Preset p;
    p.init();
    std::memset(p.name, 0, sizeof(p.name));
    std::memcpy(p.name, "S3 Metal", 8);
    p.enabledMask = 0;

    p.setSlotEnabled(fx::kSlotGate, true);
    p.setParam(fx::kSlotGate, fx::gate::kThreshold, 0.28f);
    p.setParam(fx::kSlotGate, fx::gate::kRelease, 0.24f);

    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.58f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.45f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.38f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.47f);

    p.setSlotEnabled(fx::kSlotDrive, true);
    p.setParam(fx::kSlotDrive, fx::drive::kDrive, 0.84f);
    p.setParam(fx::kSlotDrive, fx::drive::kTone, 0.5f);
    p.setParam(fx::kSlotDrive, fx::drive::kLevel, 0.47f);

    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.88f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.36f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.4f);

    p.masterGain = 0.72f;
    return p;
}

// 朋克：中频突出、失真中等、几乎无空间效果，干、冲
inline fx::Preset makePunk() {
    fx::Preset p;
    p.init();
    std::memset(p.name, 0, sizeof(p.name));
    std::memcpy(p.name, "S3 Punk", 7);
    p.enabledMask = 0;

    p.setSlotEnabled(fx::kSlotGate, true);
    p.setParam(fx::kSlotGate, fx::gate::kThreshold, 0.2f);
    p.setParam(fx::kSlotGate, fx::gate::kRelease, 0.28f);

    p.setSlotEnabled(fx::kSlotEq, true);
    p.setParam(fx::kSlotEq, fx::eq::kLowGain, 0.54f);
    p.setParam(fx::kSlotEq, fx::eq::kMidGain, 0.64f);
    p.setParam(fx::kSlotEq, fx::eq::kMidFreq, 0.62f);
    p.setParam(fx::kSlotEq, fx::eq::kHighGain, 0.58f);

    p.setSlotEnabled(fx::kSlotDrive, true);
    p.setParam(fx::kSlotDrive, fx::drive::kDrive, 0.62f);
    p.setParam(fx::kSlotDrive, fx::drive::kTone, 0.6f);
    p.setParam(fx::kSlotDrive, fx::drive::kLevel, 0.5f);

    p.setSlotEnabled(fx::kSlotCab, true);
    p.setParam(fx::kSlotCab, fx::cab::kMix, 0.72f);
    p.setParam(fx::kSlotCab, fx::cab::kHighCut, 0.55f);
    p.setParam(fx::kSlotCab, fx::cab::kLowCut, 0.3f);

    p.masterGain = 0.8f;
    return p;
}

} // namespace s3fx
