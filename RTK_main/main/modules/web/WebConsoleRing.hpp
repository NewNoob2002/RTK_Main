// 维护终端 O/L 通道定长无阻塞字节环形缓冲（ADR-0031）：支持主机单测与目标板临界区锁注入。
// 线程安全：通过 fw::LockOps 保护读写与丢弃计数；满时绝不阻塞，直接丢弃新增字节并累加 dropped()。
// 堆：纯静态定长数组，不分配堆。
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

#include "fw/Lock.hpp"

namespace app::web_console {

/**
 * @brief 定长字节环形缓冲，满时丢弃新写入并单调累计丢弃字节数
 * @tparam Capacity 缓冲容量（字节），须大于 0
 */
template <size_t Capacity> class ByteRing final {
    static_assert(Capacity > 0U, "ByteRing capacity must be non-zero");

public:
    /** @brief 默认构造，未绑定锁（单线程/主机测试默认无锁）。 */
    constexpr ByteRing() noexcept = default;

    /**
     * @brief 绑定临界区锁表（目标板传 rtos::spinLockOps）
     * @param ops: 锁操作表，寿命须覆盖本对象
     * @note 仅初始化阶段调用。
     */
    void bindLock(fw::LockOps ops) noexcept
    {
        lockOps_ = ops;
    }

    /**
     * @brief 非阻塞写入字节；超出剩余容量的字节直接丢弃并计入 dropped()
     * @param bytes: 待写入字节视图
     * @retval 实际写入字节数
     * @note 任意任务可调用，锁内仅做有界 memcpy，绝不阻塞。
     */
    [[nodiscard]] size_t write(std::span<const char> bytes) noexcept
    {
        if (bytes.empty()) {
            return 0U;
        }
        const fw::LockGuard guard(lockOps_);
        const size_t freeBytes = Capacity - count_;
        const size_t toWrite = std::min(bytes.size(), freeBytes);
        const size_t droppedNow = bytes.size() - toWrite;
        if (toWrite > 0U) {
            const size_t tail = (head_ + count_) % Capacity;
            const size_t first = std::min(toWrite, Capacity - tail);
            std::memcpy(&bytes_[tail], bytes.data(), first);
            const size_t second = toWrite - first;
            if (second > 0U) {
                std::memcpy(bytes_.data(), bytes.subspan(first).data(), second);
            }
            count_ += toWrite;
        }
        if (droppedNow > 0U) {
            const uint32_t maxU32 = std::numeric_limits<uint32_t>::max();
            const uint32_t add = (droppedNow > maxU32) ? maxU32 : static_cast<uint32_t>(droppedNow);
            dropped_ = (add > (maxU32 - dropped_)) ? maxU32 : (dropped_ + add);
        }
        return toWrite;
    }

    /**
     * @brief 非阻塞读取最多 out.size() 字节
     * @param[out] out: 目标缓冲
     * @retval 实际读取字节数
     * @note 任意任务可调用，锁内仅做有界 memcpy。
     */
    [[nodiscard]] size_t read(std::span<char> out) noexcept
    {
        if (out.empty()) {
            return 0U;
        }
        const fw::LockGuard guard(lockOps_);
        const size_t toRead = std::min(out.size(), count_);
        if (toRead > 0U) {
            const size_t first = std::min(toRead, Capacity - head_);
            std::memcpy(out.data(), &bytes_[head_], first);
            const size_t second = toRead - first;
            if (second > 0U) {
                std::memcpy(out.subspan(first).data(), bytes_.data(), second);
            }
            head_ = (head_ + toRead) % Capacity;
            count_ -= toRead;
        }
        return toRead;
    }

    /** @brief 查询当前待读字节数。 @retval 当前占用字节数。 */
    [[nodiscard]] size_t size() const noexcept
    {
        const fw::LockGuard guard(lockOps_);
        return count_;
    }

    /** @brief 查询自上次 resetAll() 以来累计丢弃字节数。 @retval 累计丢弃字节数。 */
    [[nodiscard]] uint32_t dropped() const noexcept
    {
        const fw::LockGuard guard(lockOps_);
        return dropped_;
    }

    /** @brief 清空尚未读出的字节，但保留累计 dropped() 计数。 */
    void clearData() noexcept
    {
        const fw::LockGuard guard(lockOps_);
        head_ = 0U;
        count_ = 0U;
    }

    /** @brief 复位缓冲内容与累计丢弃计数（仅在新维护会话建立时调用）。 */
    void resetAll() noexcept
    {
        const fw::LockGuard guard(lockOps_);
        head_ = 0U;
        count_ = 0U;
        dropped_ = 0U;
    }

private:
    std::array<char, Capacity> bytes_{};
    fw::LockOps lockOps_{fw::kNoLock};
    size_t head_ = 0U;
    size_t count_ = 0U;
    uint32_t dropped_ = 0U;
};

} // namespace app::web_console
