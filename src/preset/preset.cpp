#include "preset/preset.h"

#include <cmath>
#include <cstring>

#include "audio/param.h"
#include "audio/param_ids.h"

namespace fx {
namespace {

void writeU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void writeU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void writeF32(uint8_t* p, float v) {
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    writeU32(p, u);
}

float readF32(const uint8_t* p) {
    const uint32_t u = readU32(p);
    float v = 0.0f;
    std::memcpy(&v, &u, sizeof(v));
    return v;
}

} // namespace

uint32_t crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void Preset::init() {
    std::memset(name, 0, sizeof(name));
    std::memcpy(name, "Init", 4);

    // 所有参数先给 0.5，再按模块覆盖成“中性/安全”的默认值
    for (size_t s = 0; s < kNumSlots; ++s) {
        for (size_t p = 0; p < kMaxParamsPerSlot; ++p) {
            params[s][p] = 0.5f;
        }
    }

    // Gate：阈值很低，默认处于打开状态
    params[kSlotGate][gate::kThreshold] = 0.15f;
    params[kSlotGate][gate::kRelease] = 0.5f;

    // EQ：全部 0.5 = 0 dB 平坦响应
    params[kSlotEq][eq::kLowGain] = 0.5f;
    params[kSlotEq][eq::kMidGain] = 0.5f;
    params[kSlotEq][eq::kMidFreq] = 0.5f;
    params[kSlotEq][eq::kHighGain] = 0.5f;

    // Drive：最小增益、中性音色、单位电平
    params[kSlotDrive][drive::kDrive] = 0.2f;
    params[kSlotDrive][drive::kTone] = 0.6f;
    params[kSlotDrive][drive::kLevel] = 0.5f;

    // Chorus / Delay / Reverb：mix = 0，默认不染色
    params[kSlotChorus][chorus::kRate] = 0.3f;
    params[kSlotChorus][chorus::kDepth] = 0.4f;
    params[kSlotChorus][chorus::kMix] = 0.0f;

    params[kSlotDelay][delay::kTime] = 0.4f;
    params[kSlotDelay][delay::kFeedback] = 0.35f;
    params[kSlotDelay][delay::kTone] = 0.6f;
    params[kSlotDelay][delay::kMix] = 0.0f;

    params[kSlotReverb][reverb::kSize] = 0.5f;
    params[kSlotReverb][reverb::kDamping] = 0.5f;
    params[kSlotReverb][reverb::kMix] = 0.0f;
    params[kSlotReverb][reverb::kPreDelay] = 0.2f;

    // Cab：mix = 0（干声），高频/低频中性
    params[kSlotCab][cab::kMix] = 0.0f;
    params[kSlotCab][cab::kHighCut] = 0.6f;
    params[kSlotCab][cab::kLowCut] = 0.3f;

    // 出厂 Init：只开 EQ，保证是干净的直通音色
    enabledMask = (1u << kSlotEq);
    masterGain = 0.8f;
    tempoBpm = 120.0f;
}

size_t Preset::serialize(uint8_t* out, size_t cap) const {
    if (out == nullptr || cap < kSerializedSize) return 0;

    // 拒绝把非法浮点（NaN/Inf）写进预设：否则会污染整条反馈链
    for (size_t s = 0; s < kNumSlots; ++s) {
        for (size_t p = 0; p < kMaxParamsPerSlot; ++p) {
            if (!std::isfinite(params[s][p])) return 0;
        }
    }
    if (!std::isfinite(masterGain) || !std::isfinite(tempoBpm)) return 0;

    size_t o = 0;
    writeU32(out + o, kMagic); o += 4;
    writeU16(out + o, kVersion); o += 2;
    writeU16(out + o, static_cast<uint16_t>(kSerializedSize)); o += 2;

    std::memset(out + o, 0, kPresetNameLen);
    std::memcpy(out + o, name, kPresetNameLen);
    out[o + kPresetNameLen - 1] = 0; // 强制以 0 结尾
    o += kPresetNameLen;

    writeU32(out + o, enabledMask); o += 4;

    for (size_t s = 0; s < kNumSlots; ++s) {
        for (size_t p = 0; p < kMaxParamsPerSlot; ++p) {
            writeF32(out + o, params[s][p]);
            o += 4;
        }
    }

    writeF32(out + o, masterGain); o += 4;
    writeF32(out + o, tempoBpm); o += 4;

    const uint32_t crc = crc32(out, kSerializedSize - 4);
    writeU32(out + o, crc);

    return kSerializedSize;
}

bool Preset::deserialize(const uint8_t* in, size_t len) {
    if (in == nullptr || len < kSerializedSize) return false;
    if (readU32(in) != kMagic) return false;
    if (readU16(in + 4) != kVersion) return false;
    if (readU16(in + 6) != static_cast<uint16_t>(kSerializedSize)) return false;

    const uint32_t expected = readU32(in + kSerializedSize - 4);
    if (crc32(in, kSerializedSize - 4) != expected) return false;

    Preset tmp;
    size_t o = 8;
    std::memcpy(tmp.name, in + o, kPresetNameLen);
    tmp.name[kPresetNameLen - 1] = 0;
    o += kPresetNameLen;

    tmp.enabledMask = readU32(in + o); o += 4;
    if ((tmp.enabledMask & ~((1u << kNumSlots) - 1u)) != 0u) return false; // 非法位

    for (size_t s = 0; s < kNumSlots; ++s) {
        for (size_t p = 0; p < kMaxParamsPerSlot; ++p) {
            const float v = readF32(in + o);
            if (!std::isfinite(v)) return false; // 合法 CRC 但内容非法也要拒绝
            tmp.params[s][p] = clamp01(v);
            o += 4;
        }
    }

    const float master = readF32(in + o);
    const float tempo = readF32(in + o + 4);
    if (!std::isfinite(master) || !std::isfinite(tempo)) return false;
    tmp.masterGain = clamp01(master);
    tmp.tempoBpm = clampf(tempo, 40.0f, 240.0f);
    o += 8;

    *this = tmp;
    return true;
}

} // namespace fx
