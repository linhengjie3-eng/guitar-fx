#pragma once
// ============================================================================
// 延迟线（DelayLine）：数字效果器最基础的内存结构
//
// - 环形缓冲区；read() 支持小数延迟（线性插值），用于合唱/镶边/磁带式延迟
// - prepare() 会分配内存，只能在非音频线程调用
// - 音频线程只调用 read()/write()，不做任何分配
// - 内存量估算：48kHz 下 1 秒单声道 = 48000 * 4B ≈ 187.5KB
//   多效果器工程里延迟/混响内存较大，量产板通常放到 SDRAM（见移植文档）
// ============================================================================
#include <cmath>
#include <cstddef>
#include <cstring>
#include <new>

namespace fx {

class DelayLine {
public:
    DelayLine() = default;
    ~DelayLine() {
        if (owned_) delete[] buf_;
    }
    DelayLine(const DelayLine&) = delete;
    DelayLine& operator=(const DelayLine&) = delete;

    // 分配“最大可读延迟 maxDelaySamples”所需的内存（内部多留 3 个采样）。
    // 返回是否成功；失败后 read() 返回 0、write() 无操作（不会崩溃）。
    bool prepare(size_t maxDelaySamples) {
        return prepareWithStorage(nullptr, maxDelaySamples, true);
    }

    // 使用外部内存（例如 SDRAM 或静态数组），不参与释放。
    // storageSamples 必须 >= maxDelaySamples + 3。
    bool prepareWithStorage(float* storage, size_t storageSamples) {
        return prepareWithStorage(storage, storageSamples, false);
    }

    void clear() {
        if (buf_ != nullptr) {
            std::memset(buf_, 0, size_ * sizeof(float));
            write_ = 0;
        }
    }

    // 读延迟 delaySamples 处的采样（线性插值）。
    // 调用 read 时尚未写入当前采样：read(1) 得到上一个写入的采样。
    float read(float delaySamples) const {
        if (buf_ == nullptr || size_ < 4) return 0.0f;
        if (!std::isfinite(delaySamples)) return 0.0f; // 防止 NaN 转 size_t 的未定义行为
        if (delaySamples < 1.0f) delaySamples = 1.0f;
        const float maxDelay = static_cast<float>(size_ - 3);
        if (delaySamples > maxDelay) delaySamples = maxDelay;

        const size_t d = static_cast<size_t>(delaySamples);
        const float frac = delaySamples - static_cast<float>(d);

        const size_t i0 = (write_ + size_ - d) % size_;
        const size_t i1 = (i0 + size_ - 1) % size_;
        return buf_[i0] + frac * (buf_[i1] - buf_[i0]);
    }

    // 写入当前采样，指针前进。
    void write(float x) {
        if (buf_ == nullptr) return;
        buf_[write_] = x;
        if (++write_ >= size_) write_ = 0;
    }

private:
    bool prepareWithStorage(float* storage, size_t storageSamples, bool allocate) {
        if (allocate) {
            if (storageSamples < 2) storageSamples = 2;
            const size_t newSize = storageSamples + 3;
            if (owned_) {
                delete[] buf_;
                buf_ = nullptr;
                owned_ = false;
            }
            buf_ = new (std::nothrow) float[newSize];
            if (buf_ == nullptr) {
                size_ = 0;
                return false;
            }
            owned_ = true;
            size_ = newSize;
        } else {
            if (storage == nullptr || storageSamples < 4) return false;
            if (owned_) {
                delete[] buf_;
                buf_ = nullptr;
                owned_ = false;
            }
            buf_ = storage;
            size_ = storageSamples;
        }
        std::memset(buf_, 0, size_ * sizeof(float));
        write_ = 0;
        return true;
    }

    float* buf_ = nullptr;
    size_t size_ = 0;
    size_t write_ = 0;
    bool owned_ = false;
};

} // namespace fx
