#pragma once
// ============================================================================
// 预设（Preset）：综合效果器的一整套参数快照
//
// 存储设计：
//   - 内存里是简单的 POD 结构；写 Flash 时用 serialize() 明确按小端排布，
//     不直接 memcpy 结构体，避免编译器对齐/填充随版本变化导致数据损坏。
//   - 带 magic + version + CRC32：掉电写坏/版本不匹配都能被检测出来。
//   - 每个插槽参数统一 0..1 归一化，效果器内部再映射为物理量。
// ============================================================================
#include <cstddef>
#include <cstdint>

#include "fx_config.h"

namespace fx {

constexpr size_t kPresetNameLen = 16;

struct Preset {
    static constexpr uint32_t kMagic = 0x31584647u; // "GFX1" (小端)
    static constexpr uint16_t kVersion = 1;

    // 4 magic + 2 version + 2 total size + 16 name + 4 enabledMask
    // + kNumSlots*kMaxParamsPerSlot*4 params + 4 masterGain + 4 tempo + 4 crc
    static constexpr size_t kSerializedSize =
        4 + 2 + 2 + kPresetNameLen + 4 + (kNumSlots * kMaxParamsPerSlot * 4) + 4 + 4 + 4;

    char name[kPresetNameLen];                      // 以 0 结尾
    float params[kNumSlots][kMaxParamsPerSlot];     // 归一化参数值 0..1
    uint32_t enabledMask;                           // bit i = 1 表示插槽 i 生效
    float masterGain;                               // 0..1
    float tempoBpm;                                 // 40..240

    // 填充为“出厂 Init 音色”（EQ 平坦、其他效果旁路）
    void init();

    void setSlotEnabled(uint8_t slot, bool on) {
        if (slot >= kNumSlots) return;
        if (on) enabledMask |= (1u << slot);
        else enabledMask &= ~(1u << slot);
    }
    bool slotEnabled(uint8_t slot) const {
        return (slot < kNumSlots) && ((enabledMask >> slot) & 1u) != 0u;
    }
    float param(uint8_t slot, uint8_t id) const {
        return (slot < kNumSlots && id < kMaxParamsPerSlot) ? params[slot][id] : 0.0f;
    }
    void setParam(uint8_t slot, uint8_t id, float v) {
        if (slot < kNumSlots && id < kMaxParamsPerSlot) params[slot][id] = v;
    }

    // 序列化到 out（小端、含 CRC），返回写入字节数；cap 不够返回 0。
    size_t serialize(uint8_t* out, size_t cap) const;

    // 从字节流恢复并校验；失败返回 false 且不修改自身。
    bool deserialize(const uint8_t* in, size_t len);
};

// 标准 CRC32（IEEE 802.3，多项式 0xEDB88320）
uint32_t crc32(const uint8_t* data, size_t len);

} // namespace fx
