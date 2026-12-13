#pragma once
// ============================================================================
// 单生产者 / 单消费者无锁环形队列（SPSC）。
//
// 用途：UI/主线程 发命令给 音频线程（例如“加载预设”这种较大数据），
// 音频线程在音频回调开头 pop，绝不加锁、绝不阻塞。
//
// 使用约束：
//   - push() 只允许一个线程调用（UI 线程）
//   - pop()  只允许一个线程调用（音频线程）
//   - T 必须可平凡拷贝（不会在音频线程触发堆分配/析构）
// ============================================================================
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace fx {

template <typename T, size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2, "Capacity must be >= 2");
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
    static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");

public:
    bool push(const T& item) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & (Capacity - 1);
        if (next == tail_.load(std::memory_order_acquire)) {
            return false; // 队列满：调用方需要处理（丢弃或重试），不能阻塞
        }
        items_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& item) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false; // 队列空
        }
        item = items_[tail];
        tail_.store((tail + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

    bool empty() const { return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire); }

private:
    T items_[Capacity]{};
    std::atomic<size_t> head_{0}; // 生产者写
    std::atomic<size_t> tail_{0}; // 消费者写
};

} // namespace fx
