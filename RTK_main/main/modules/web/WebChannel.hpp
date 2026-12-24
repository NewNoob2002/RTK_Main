// SoftAP 信道选择（ADR-0017 §2.3）：按周围热点的信号与频谱重叠给 1、6、11 信道打分，取最空的一个。
// 纯 C++20 无 IDF 依赖；仅启动任务使用，不阻塞、不分配堆，非 ISR。
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace app::web_cfg {

constexpr uint8_t kMinApChannel = 1U;
constexpr uint8_t kMaxApChannel = 11U;
/** 扫描失败时的信道，与固定信道时期的默认值相同。 */
constexpr uint8_t kFallbackApChannel = 1U;
/** 自动选择的候选：三者互不重叠；中间信道会同时受两侧热点干扰，也干扰两侧，故不选。 */
constexpr std::array<uint8_t, 3U> kAutoApChannels{1U, 6U, 11U};

/**
 * @brief 检查 Kconfig 信道设置是否合法
 * @param setting: RTK_WIFI_AP_CHANNEL 的值
 * @retval true 0（自动选择）或 1..11（固定信道）
 * @retval false 超出范围
 * @note 纯函数，供编译期检查。
 */
[[nodiscard]] constexpr bool validApChannelSetting(int setting) noexcept
{
    return (setting >= 0) && (setting <= kMaxApChannel);
}

/** 累计各信道受到的干扰；同一扫描结果内逐个 add()，最后 pick()。 */
class ApChannelPicker final {
public:
    /**
     * @brief 计入一个扫描到的热点
     * @param channel: 热点主信道（1..14，越界忽略）
     * @param rssiDbm: 信号强度（dBm）
     * @note 仅启动任务调用，不阻塞，非 ISR。20 MHz 信号约占 5 个信道，故间隔不足 5 的信道按重叠比例计入。
     */
    constexpr void add(uint8_t channel, int rssiDbm) noexcept
    {
        if ((channel < kMinApChannel) || (channel > kMaxScanChannel)) {
            return;
        }
        // 弱热点仍会占用空口时间，至少计 1；强度上限防止单个近处热点掩盖其余信道的拥挤程度。
        const int strength = std::clamp(rssiDbm - kNoiseFloorDbm, 1, kMaxStrength);
        for (size_t i = 0U; i < load_.size(); ++i) {
            const int candidate = static_cast<int>(i) + kMinApChannel;
            const int distance = std::max(candidate - channel, channel - candidate);
            if (distance < kOverlapSpan) {
                load_[i] += static_cast<uint32_t>(strength * (kOverlapSpan - distance));
            }
        }
    }

    /**
     * @brief 取干扰最小的信道
     * @retval 1、6 或 11；并列时取编号最小者，周围没有热点时为 1
     * @note 仅启动任务调用，不阻塞，非 ISR。
     */
    [[nodiscard]] constexpr uint8_t pick() const noexcept
    {
        uint8_t best = kAutoApChannels.front();
        for (const uint8_t candidate : kAutoApChannels) {
            if (load_[candidate - kMinApChannel] < load_[best - kMinApChannel]) {
                best = candidate;
            }
        }
        return best;
    }

private:
    static constexpr uint8_t kMaxScanChannel = 14U;
    static constexpr int kNoiseFloorDbm = -95;
    static constexpr int kMaxStrength = 60;
    static constexpr int kOverlapSpan = 5;

    std::array<uint32_t, kMaxApChannel> load_{};
};

} // namespace app::web_cfg
