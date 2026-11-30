// UART 和堆相位测量的数据结构。UART 由各自接收任务更新，堆相位由Idle hook 维护。
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace app {

static_assert(std::atomic<uint32_t>::is_always_lock_free);

/** @brief 记录单写者的 32 位峰值（诊断任务可读或清零）。
 * @param peak: 存储。 @param sample: 本次观测值。
 * @note 单写者使用；复位并发时，当前这次观测可以归入任一窗口。 */
inline void recordPeak(std::atomic<uint32_t> &peak, uint32_t sample) noexcept
{
    if (sample > peak.load(std::memory_order_relaxed)) {
        peak.store(sample, std::memory_order_relaxed);
    }
}

struct UartRxMeasurement {
    std::atomic<uint32_t> hwm{0U};
    std::atomic<uint32_t> fifoOverflows{0U};
    std::atomic<uint32_t> bufferFull{0U};

    /** @brief 清零 UART 诊断计数。 @note 任务安全，非 ISR。 */
    void reset() noexcept
    {
        hwm.store(0U, std::memory_order_relaxed);
        fifoOverflows.store(0U, std::memory_order_relaxed);
        bufferFull.store(0U, std::memory_order_relaxed);
    }
};

enum class GnssDecoderKind : uint8_t {
    kNmea,
    kUnicoreHash,
    kUnicoreBin,
    kUbx,
    kRtcm3,
    kBestPos,
    kCount
};

struct GnssDemuxMeasurement {
    static constexpr size_t kDecoderCount = static_cast<size_t>(GnssDecoderKind::kCount);
    std::atomic<uint32_t> hwm{0U};
    std::atomic<uint32_t> tooLong{0U};
    std::atomic<uint32_t> resyncs{0U};
    std::array<std::atomic<uint32_t>, kDecoderCount> maxFrame{};

    /** @brief 记录内部解码器的最大完整帧。
     * @param decoder: 解码器类别。 @param len: 完整帧长。
     * @note 仅 kIo 写入，可与控制台复位并发。 */
    void recordFrame(GnssDecoderKind decoder, uint32_t len) noexcept
    {
        const auto index = static_cast<size_t>(decoder);
        if (index < maxFrame.size()) {
            recordPeak(maxFrame[index], len);
        }
    }

    /** @brief 清除分流器诊断窗口。 @note 任务安全，非 ISR。 */
    void reset() noexcept
    {
        hwm.store(0U, std::memory_order_relaxed);
        tooLong.store(0U, std::memory_order_relaxed);
        resyncs.store(0U, std::memory_order_relaxed);
        for (auto &peak : maxFrame) {
            peak.store(0U, std::memory_order_relaxed);
        }
    }
};

struct HeapPhase {
    uint32_t uptimeMs = 0U;
    uint32_t min = 0U;
    uint32_t free = 0U;
    uint32_t largest = 0U;
    uint8_t sppRoles = 0U; // 每槽 2 bit，0 空闲、1 探测、2 PHONE、3 ALARM。
    uint8_t inflight = 0U;
    uint8_t net = 0U;
    uint8_t ntrip = 0U;
    uint8_t gnss = 0U;
    uint8_t gnssRateHz = 0U;
    uint8_t gnssApplied = 0U;
};

class HeapPhaseHistory {
public:
    static constexpr size_t kCapacity = 4U;

    /** @brief 判断候选读数是否创新低。
     * @param min: 内部 8 位堆的历史最低读数。
     * @retval true 可追加；false 保持现有相位。
     * @note 调用方串行化。 */
    [[nodiscard]] bool isNewLow(uint32_t min) const noexcept
    {
        return min < (count_ == 0U ? baseline_ : newest().min);
    }

    /** @brief 仅保留创新低对应的近四条相位。
     * @param phase: 本次快照。
     * @note 调用方串行化。 */
    void record(HeapPhase phase) noexcept
    {
        if (isNewLow(phase.min)) {
            phases_[next_] = phase;
            next_ = (next_ + 1U) % kCapacity;
            count_ = std::min(count_ + 1U, kCapacity);
        }
    }

    /** @brief 返回当前保留条数。 @retval 0..4。 @note 调用方串行化。 */
    [[nodiscard]] size_t size() const noexcept
    {
        return count_;
    }

    /** @brief 按时间由早到晚读取。
     * @param index: 小于 size() 的下标。
     * @retval 相位只读引用。
     * @note 调用方串行化。 */
    [[nodiscard]] const HeapPhase &at(size_t index) const noexcept
    {
        return phases_[(next_ + kCapacity - count_ + index) % kCapacity];
    }

    /** @brief 清空相位窗口，以当前历史低水位作为比较基准。
     * @param min: 复位时的内部 8 位堆低水位。 @note 调用方串行化。 */
    void reset(uint32_t min) noexcept
    {
        baseline_ = min;
        count_ = 0U;
        next_ = 0U;
    }

private:
    /** @brief 返回已存在的最新条目。 @retval 最新相位。 @note 调用方串行化。 */
    [[nodiscard]] const HeapPhase &newest() const noexcept
    {
        return phases_[(next_ + kCapacity - 1U) % kCapacity];
    }

    std::array<HeapPhase, kCapacity> phases_{};
    uint32_t baseline_ = std::numeric_limits<uint32_t>::max();
    size_t next_ = 0U;
    size_t count_ = 0U;
};

/** @brief 启动低优先级堆采样。 @retval 是否成功。 @note 仅启动任务。 */
[[nodiscard]] bool startHeapPhaseSampling() noexcept;

} // namespace app
