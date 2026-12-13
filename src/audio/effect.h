#pragma once
// ============================================================================
// 所有效果器的统一接口（Effect）
//
// 线程模型（非常重要）：
//   prepare()/reset()  只在非音频线程调用（上电、切换采样率、停止音频后）
//   process()          只在音频线程（I2S DMA 中断回调）调用
//   setParam()         可从 UI/MIDI 线程调用，内部只写 atomic，不阻塞
//   getParam()         可从 UI 线程调用，返回当前目标值
//
// 音频线程铁律：
//   - process() 里不 new/delete、不 malloc、不加锁、不 printf、不写 Flash
//   - 参数在块开头读一次目标值，需要连续变化的量用 SmoothedParam 逐采样平滑
// ============================================================================
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "audio/param.h"
#include "fx_config.h"

namespace fx {

class Effect {
public:
    virtual ~Effect() = default;

    virtual const char* name() const = 0;

    // 采样率/块大小变化时调用；这里可以做内存分配（非音频线程）。
    // 返回 false 表示资源分配失败，引擎应将该效果器标记为不可用（旁路）。
    virtual bool prepare(float sampleRate, size_t maxBlockFrames) = 0;

    // 清空内部状态（延迟线、滤波器历史等）
    virtual void reset() = 0;

    // 原地处理一块音频。buf[ch] 指向第 ch 声道的连续 frames 个采样。
    virtual void process(float* const* buf, size_t frames) = 0;

    // 本效果器实际使用的参数个数（<= kMaxParamsPerSlot）
    virtual uint8_t paramCount() const = 0;

    // 本效果器引入的延迟（1x 采样率下的采样数）。引擎会用它做旁路延迟补偿。
    virtual size_t latencySamples() const { return 0; }

    // 需要跟节拍同步的效果器（延迟等）会用到
    virtual void setTempoBpm(float) {}

    // ---- 参数存储：线程安全的归一化值（0..1） ----
    void setParam(uint8_t id, float normalized) {
        if (id < kMaxParamsPerSlot) {
            params_[id].store(clamp01(normalized), std::memory_order_relaxed);
        }
    }
    float getParam(uint8_t id) const {
        return (id < kMaxParamsPerSlot) ? params_[id].load(std::memory_order_relaxed) : 0.0f;
    }

protected:
    // 音频线程里读参数目标值
    float paramTarget(uint8_t id) const { return params_[id].load(std::memory_order_relaxed); }

    float sampleRate_ = 48000.0f;

private:
    std::atomic<float> params_[kMaxParamsPerSlot]{};
};

} // namespace fx
