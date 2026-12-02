// 基站 RTCM 上行直推跨任务单生产单消费环形缓冲（2 KiB 静态存储，kIo 写 / spp_worker 读）。
// 线程安全：通过注入的 LockOps 保护全部读写；不分配堆、不阻塞，非 ISR。
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "fw/Lock.hpp"

namespace app::data {

/**
 * 2 KiB 按帧定界 RTCM3 环形缓冲：每条记录 2 B 小端长度 + 完整 RTCM3 线路帧。
 * 满时丢整帧并累计 dropFrames，绝不写入半帧，绝不阻塞生产者 kIo。
 */
class BaseRtcmRing {
public:
    static constexpr size_t kCap = 2048U;
    static constexpr size_t kLenHeaderBytes = 2U;
    static constexpr size_t kMaxFrameBytes = 1029U;
    static constexpr size_t kByteShift = 8U;
    static constexpr uint32_t kByteMask = 0xFFU;

    constexpr BaseRtcmRing() noexcept = default;

    /**
     * @brief 绑定跨任务自旋锁（仅启动前调用一次）。
     * @param lock: 锁操作表。
     */
    void bindLock(fw::LockOps lock) noexcept
    {
        lock_ = lock;
    }

    /**
     * @brief 推入一条完整 RTCM3 帧；空间不足时丢弃整帧并计数。
     * @param frame: 完整 RTCM3 字节切片（1..kMaxFrameBytes）。
     * @retval true: 整帧已入环。
     * @retval false: 参数越界或环形空间不足，已计入 dropFrames。
     */
    [[nodiscard]] bool push(std::span<const uint8_t> frame) noexcept
    {
        if (frame.empty() || (frame.size() > kMaxFrameBytes)) {
            return false;
        }
        const size_t need = kLenHeaderBytes + frame.size();
        const fw::LockGuard guard(lock_);
        // 输入已验证为 <=1029 B。满时也保留待送帧的长度。
        maxFrame_ = std::max(maxFrame_, static_cast<uint16_t>(frame.size()));
        if ((kCap - used_) < need) {
            ++dropFrames_;
            return false;
        }
        const auto lenLo = static_cast<uint8_t>(frame.size() & kByteMask);
        const auto lenHi = static_cast<uint8_t>((frame.size() >> kByteShift) & kByteMask);
        const std::array<uint8_t, kLenHeaderBytes> hdr{lenLo, lenHi};
        writeLocked(hdr);
        writeLocked(frame);
        used_ += need;
        // 使用量至多 4096 B，转换无损。
        hwm_ = std::max(hwm_, static_cast<uint16_t>(used_));
        return true;
    }

    /**
     * @brief 弹出一条完整 RTCM3 帧到调用方缓冲。
     * @param dst: 输出缓冲（至少 kMaxFrameBytes）。
     * @param outLen: 实际弹出帧长（字节）。
     * @retval true: 成功弹出一帧。
     * @retval false: 环空或目标缓冲不足。
     */
    [[nodiscard]] bool pop(std::span<uint8_t> dst, size_t &outLen) noexcept
    {
        outLen = 0U;
        const fw::LockGuard guard(lock_);
        if (used_ < kLenHeaderBytes) {
            return false;
        }
        std::array<uint8_t, kLenHeaderBytes> hdr{};
        readLocked(hdr);
        const size_t len =
            static_cast<size_t>(hdr[0U]) | (static_cast<size_t>(hdr[1U]) << kByteShift);
        if ((len == 0U) || (len > kMaxFrameBytes) || (used_ < (kLenHeaderBytes + len)) ||
            (dst.size() < len)) {
            head_ = 0U;
            tail_ = 0U;
            used_ = 0U;
            ++dropFrames_;
            return false;
        }
        readLocked(dst.first(len));
        used_ -= (kLenHeaderBytes + len);
        outLen = len;
        return true;
    }

    /** @brief 读取队首完整帧长度，供 worker 检查发送预算。任务安全。
     * @retval 队首负载长度，环空时为 0。 */
    [[nodiscard]] size_t nextLength() const noexcept
    {
        const fw::LockGuard guard(lock_);
        return nextLengthLocked();
    }

    /** @brief 复制当前帧的一块，末块消费整帧。仅 worker，任务安全。
     * @param dst: 本块输出。 @param offset: 帧内偏移。
     * @retval true 已复制。 @retval false 队首或参数无效。 */
    [[nodiscard]] bool copyChunk(std::span<uint8_t> dst, size_t offset) noexcept
    {
        const fw::LockGuard guard(lock_);
        const size_t len = nextLengthLocked();
        if (offset > len || dst.empty() || dst.size() > len - offset) {
            return false;
        }
        const size_t pos = (tail_ + kLenHeaderBytes + offset) % kCap;
        const size_t first = std::min(dst.size(), kCap - pos);
        std::memcpy(dst.data(), std::span{buf_}.subspan(pos).data(), first);
        if (first < dst.size()) {
            std::memcpy(dst.subspan(first).data(), buf_.data(), dst.size() - first);
        }
        if (offset + dst.size() == len) {
            tail_ = (tail_ + kLenHeaderBytes + len) % kCap;
            used_ -= kLenHeaderBytes + len;
        }
        return true;
    }

    /**
     * @brief 断开会话时清空未发出帧（保留 dropFrames 统计）。
     */
    void clearFrames() noexcept
    {
        const fw::LockGuard guard(lock_);
        head_ = 0U;
        tail_ = 0U;
        used_ = 0U;
    }

    /**
     * @brief 读取环溢出累计丢帧数。
     * @retval dropFrames: 因环满丢弃的整帧次数。
     */
    [[nodiscard]] uint32_t dropFrames() const noexcept
    {
        const fw::LockGuard guard(lock_);
        return dropFrames_;
    }

    struct Peaks {
        uint16_t hwm = 0U;
        uint16_t maxFrame = 0U;
        uint32_t drops = 0U;
    };

    /** @brief 复制基站环诊断窗口。 @retval 当前峰值及满丢。 @note 任务安全，非 ISR。 */
    [[nodiscard]] Peaks peaks() const noexcept
    {
        const fw::LockGuard guard(lock_);
        return {hwm_, maxFrame_, dropFrames_ - dropBaseline_};
    }

    /** @brief 清除基站环诊断窗口。 @note 任务安全，非 ISR。 */
    void resetPeaks() noexcept
    {
        const fw::LockGuard guard(lock_);
        hwm_ = 0U;
        maxFrame_ = 0U;
        dropBaseline_ = dropFrames_; // 现有链路统计继续读累计值。
    }

private:
    /** @brief 读取队首长度头。调用者持锁。 @retval 队首负载长度或 0。 */
    [[nodiscard]] size_t nextLengthLocked() const noexcept
    {
        if (used_ < kLenHeaderBytes) {
            return 0U;
        }
        return size_t{buf_[tail_]} | (size_t{buf_[(tail_ + 1U) % kCap]} << kByteShift);
    }

    /**
     * @brief 在已持锁前提下用最多两段 std::memcpy 写入跨越环形边界的数据并前移写游标。
     * @param src: 待写入的连续字节切片。
     */
    void writeLocked(std::span<const uint8_t> src) noexcept
    {
        const size_t first = std::min(src.size(), kCap - head_);
        std::memcpy(std::span{buf_}.subspan(head_, first).data(), src.data(), first);
        const size_t rest = src.size() - first;
        if (rest > 0U) {
            std::memcpy(buf_.data(), src.subspan(first, rest).data(), rest);
        }
        head_ = (head_ + src.size()) % kCap;
    }

    /**
     * @brief 在已持锁前提下用最多两段 std::memcpy 读出跨越环形边界的数据并前移读游标。
     * @param dst: 目标连续字节切片。
     */
    void readLocked(std::span<uint8_t> dst) noexcept
    {
        const size_t first = std::min(dst.size(), kCap - tail_);
        std::memcpy(dst.data(), std::span{buf_}.subspan(tail_, first).data(), first);
        const size_t rest = dst.size() - first;
        if (rest > 0U) {
            std::memcpy(dst.subspan(first, rest).data(), buf_.data(), rest);
        }
        tail_ = (tail_ + dst.size()) % kCap;
    }

    fw::LockOps lock_{};
    std::array<uint8_t, kCap> buf_{};
    size_t head_ = 0U;
    size_t tail_ = 0U;
    size_t used_ = 0U;
    uint32_t dropFrames_ = 0U;
    uint32_t dropBaseline_ = 0U;
    uint16_t hwm_ = 0U;
    uint16_t maxFrame_ = 0U;
};

} // namespace app::data
