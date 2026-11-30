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

// 缓存行大小：x86/ARM 主流都是 64 字节。
// 标准里有 std::hardware_destructive_interference_size，但 MSVC/GCC 的支持情况不一致，
// 这里直接写 64，代价是常量可能不准，收益是两个下标一定不会挤在同一行
constexpr std::size_t kCacheLine = 64;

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
    // 两个下标各占一条缓存行：假共享（false sharing）是"物理同房、逻辑无关"的代价，
    // 分开之后生产者写 tail_ 不会让消费者核里的 head_ 行失效
    alignas(kCacheLine) std::atomic<std::size_t> head_{0};                                      // 消费者下标，只有消费者写
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};                                      // 生产者下标，只有生产者写
};


// 同一条流水线的"批量"版本：一次读/写一大段（音频样本这种按帧连续的数据）。
// 生产者只写 write_，消费者只写 head_，与上面那个队列同一套内存序。
template <typename T, std::size_t Capacity>
class SpscRingBuffer
{
    static_assert(Capacity >= 2, "容量至少 2");
    static_assert((Capacity & (Capacity - 1)) == 0, "容量必须是 2 的幂");

public:
    SpscRingBuffer() = default;
    SpscRingBuffer(const SpscRingBuffer &) = delete;
    SpscRingBuffer &operator=(const SpscRingBuffer &) = delete;

    // 生产者：写进去几个，返回实际写入数量（放不下就少写，不覆盖旧数据）
    std::size_t Write(const T *src, std::size_t count)
    {
        const std::size_t head = head_.load(std::memory_order_acquire);
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t used = (tail - head) & kMask;
        const std::size_t space = kMask - used;                                                 // 留一格，用来区分满/空
        const std::size_t n = count < space ? count : space;
        for (std::size_t i = 0; i < n; ++i)
        {
            slots_[(tail + i) & kMask] = src[i];
        }
        if (n > 0)
        {
            tail_.store((tail + n) & kMask, std::memory_order_release);
        }
        return n;
    }

    // 消费者：读出来几个，返回实际读出数量
    std::size_t Read(T *dst, std::size_t count)
    {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t used = (tail - head) & kMask;
        const std::size_t n = count < used ? count : used;
        for (std::size_t i = 0; i < n; ++i)
        {
            dst[i] = slots_[(head + i) & kMask];
        }
        if (n > 0)
        {
            head_.store((head + n) & kMask, std::memory_order_release);
        }
        return n;
    }

    // 消费者：丢掉最旧的 n 个，返回实际丢掉几个（水位超了就靠它裁剪）
    std::size_t Skip(std::size_t count)
    {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t used = (tail - head) & kMask;
        const std::size_t n = count < used ? count : used;
        if (n > 0)
        {
            head_.store((head + n) & kMask, std::memory_order_release);
        }
        return n;
    }

    // 估算已写入元素个数；只给统计用
    std::size_t Size() const
    {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t head = head_.load(std::memory_order_acquire);
        return (tail - head) & kMask;
    }

    // 清空：必须确保生产者也停了（断开连接时先停读线程）
    void Clear()
    {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
    }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    std::array<T, Capacity> slots_{};
    // 同样各占一条缓存行，批量版同样怕假共享
    alignas(kCacheLine) std::atomic<std::size_t> head_{0};                                      // 消费者写
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};                                      // 生产者写
};} // namespace qsc::base
