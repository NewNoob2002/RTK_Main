// 测量 NTRIP 写入 RTCM 管道后连续收到的最长 CRC 合格帧，涵盖跨网络块的帧。
// kNet 单写，控制台仅通过 32 位原子读取和复位峰值。无堆、非 ISR。
#pragma once

#include <span>

#include "demux/Crc.hpp"
#include "modules/gnss/RtcmTxFramer.hpp"
#include "modules/system/BufferMeasurements.hpp"

namespace app {

class NtripRtcmPeak {
public:
    /** @brief 在断链或未能将网络块写入管道时丢弃未完成的诊断帧。 @note 仅 kNet。 */
    void discontinuity() noexcept
    {
        consumed_ = 0U;
        frameBytes_ = 0U;
        crc_ = 0U;
    }

    /** @brief 观测已经写入管道的网络块。
     * @param data: 已接纳的连续数据。 @note 仅 kNet，非阻塞。 */
    void observe(std::span<const uint8_t> data) noexcept
    {
        constexpr size_t kHeaderBytes = 3U;
        while (!data.empty()) {
            const uint8_t byte = data.front();
            if (consumed_ == 0U && byte != RtcmTxFramer::kPreamble) {
                data = data.subspan(1U);
                continue;
            }
            if (consumed_ == 1U && (byte & RtcmTxFramer::kReservedMask) != 0U) {
                discontinuity();
                continue; // 本字节还可能是下一帧的 0xD3。
            }
            if (consumed_ == 1U) {
                // 屏蔽至两位后左移，结果最大 768，转换为 uint16_t 无损。
                frameBytes_ = static_cast<uint16_t>((byte & RtcmTxFramer::kLenHighMask)
                                                    << RtcmTxFramer::kLenHighShift);
            }
            if (consumed_ == 2U) {
                // 载荷最大 1023 B，累加头与 CRC 后最多 1029 B。
                frameBytes_ += static_cast<uint16_t>(byte + kHeaderBytes + RtcmTxFramer::kCrcBytes);
            }
            const size_t count = consumed_ < kHeaderBytes
                                     ? 1U
                                     : std::min<size_t>(data.size(), frameBytes_ - consumed_);
            crc_ = demux::crc::crc24q(data.first(count), crc_);
            data = data.subspan(count);
            consumed_ += static_cast<uint16_t>(count); // 不超过 RTCM3 线路帧上限。
            if (consumed_ >= kHeaderBytes && consumed_ == frameBytes_) {
                if (crc_ == 0U) {
                    recordPeak(maxFrame_, frameBytes_);
                }
                discontinuity();
            }
        }
    }

    /** @brief 读最大 CRC 合格帧长。 @retval 线路字节数。 @note 任务安全。 */
    [[nodiscard]] uint32_t maxFrame() const noexcept
    {
        return maxFrame_.load(std::memory_order_relaxed);
    }

    /** @brief 清零峰值，保留正在接收的帧边界。 @note 任务安全。 */
    void resetPeak() noexcept
    {
        maxFrame_.store(0U, std::memory_order_relaxed);
    }

private:
    uint32_t crc_ = 0U;
    uint16_t frameBytes_ = 0U;
    uint16_t consumed_ = 0U;
    std::atomic<uint32_t> maxFrame_{0U};
};

} // namespace app
