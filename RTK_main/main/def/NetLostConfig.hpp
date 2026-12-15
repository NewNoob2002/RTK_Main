// 断网告警配置，供存储层与纯逻辑共用。
#pragma once
#include <cstdint>
namespace app::store {
struct NetLostConfig {
    static constexpr uint16_t kMinSeconds = 10U;
    static constexpr uint16_t kMaxSeconds = 3600U;
    static constexpr uint16_t kDefaultSeconds = 300U;
    static constexpr uint8_t kAllLinks = 7U;
    bool enable = true;
    uint16_t thresholdS = kDefaultSeconds;
    bool beep = false;
    uint8_t monitorMask = kAllLinks; // bit0 PDP，bit1 NTRIP，bit2 MQTT。

    /** @brief 检查配置范围。 @retval true 可持久化。 @note 纯函数。 */
    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return thresholdS >= kMinSeconds && thresholdS <= kMaxSeconds && monitorMask >= 1U &&
               monitorMask <= kAllLinks;
    }
};
} // namespace app::store
