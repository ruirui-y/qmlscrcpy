#pragma once

// 单生产者单消费者的无锁环形队列。
//
// 用途：视频线程往里放帧、渲染线程取帧，两边各持一个下标，不需要锁。
// 为什么可以无锁：真正的并发只发生在两个下标上，用 acquire/release 建立先后关系就够了；
// 槽位本身同一时刻只有一个线程碰（生产者在 tail 处写、消费者在 head 处读，永不重叠）。
//
// 代价与边界：
// - 容量固定，满的时候 Push 返回 false（调用方自己决定丢谁）
// - 可用槽位是 Capacity - 1（留一格用来区分"满"和"空"）
// - Size() 只是估算值，拿来做统计可以，不要拿它做同步判断

#include <array>
#include <atomic>
#include <cstddef>
#include <utility>

namespace qsc::base
{

template <typename T, std::size_t Capacity>
class SpscQueue
{
    static_assert(Capacity >= 2, "容量至少 2 格");
    static_assert((Capacity & (Capacity - 1)) == 0, "容量必须是 2 的幂，下标用位与代替取模");

public:
    SpscQueue() = default;
    SpscQueue(const SpscQueue &) = delete;
    SpscQueue &operator=(const SpscQueue &) = delete;

    // 生产者调用：队列满返回 false
    bool Push(const T &value)
    {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t next = (tail + 1) & kMask;
        // 先看消费者走到哪了，再决定能不能覆盖这一格
        if (next == head_.load(std::memory_order_acquire))
        {
            return false;
        }
        slots_[tail] = value;
        // release：保证槽位写完之前，消费者看不到新的 tail
        tail_.store(next, std::memory_order_release);
        return true;
    }

    // 消费者调用：队列空返回 false
    bool Pop(T *out)
    {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        // acquire：保证读到的是生产者写完整的槽位
        if (head == tail_.load(std::memory_order_acquire))
        {
            return false;
        }
        *out = std::move(slots_[head]);
        head_.store((head + 1) & kMask, std::memory_order_release);
        return true;
    }

    // 估算元素个数；只给统计用，别拿来做同步
    std::size_t Size() const
    {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t head = head_.load(std::memory_order_acquire);
        return (tail - head) & kMask;
    }

    bool Empty() const { return Size() == 0; }

    // 清空：必须确保生产者已经停了（断开连接时先停读线程再调）
    void Clear()
    {
        T discarded;
        while (Pop(&discarded))
        {
        }
    }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    std::array<T, Capacity> slots_{};                                                           // 槽位本体，只用下标区分归属
    std::atomic<std::size_t> head_{0};                                                          // 消费者下标，只有消费者写
    std::atomic<std::size_t> tail_{0};                                                          // 生产者下标，只有生产者写
};

} // namespace qsc::base
