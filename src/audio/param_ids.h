#pragma once
// ============================================================================
// 每个效果器的参数 ID（统一用 0..1 的归一化值存进预设）。
// 参数名字只在这里定义一次，效果器实现和预设默认值都引用这里。
// ============================================================================
#include <cstdint>

namespace fx {
namespace gate {
enum : uint8_t { kThreshold = 0, kRelease, kNumParams };
}
namespace eq {
enum : uint8_t { kLowGain = 0, kMidGain, kMidFreq, kHighGain, kNumParams };
}
namespace drive {
enum : uint8_t { kDrive = 0, kTone, kLevel, kNumParams };
}
namespace chorus {
enum : uint8_t { kRate = 0, kDepth, kMix, kNumParams };
}
namespace delay {
enum : uint8_t { kTime = 0, kFeedback, kTone, kMix, kNumParams };
}
namespace reverb {
enum : uint8_t { kSize = 0, kDamping, kMix, kPreDelay, kNumParams };
}
namespace cab {
enum : uint8_t { kMix = 0, kHighCut, kLowCut, kNumParams };
}
} // namespace fx
