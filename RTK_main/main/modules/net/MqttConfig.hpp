// MQTT 连接配置值类型，供协议、网络和存储层共享。
// 纯值类型，无堆分配。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace app::mqtt {

inline constexpr uint16_t kTlsPort = 8883U;
inline constexpr uint16_t kDefaultIntervalS = 5U;
inline constexpr uint16_t kMaxIntervalS = 3600U;
inline constexpr size_t kIdentityBytes = 64U;

using Identity = std::array<char, kIdentityBytes>;

struct Config {
    std::array<char, 64U> host{};
    std::array<char, 64U> pass{};
    Identity clientId{};
    Identity user{};
    uint16_t port = kTlsPort;
    uint16_t interval = kDefaultIntervalS;
    bool tls = true;
    bool enable = false;
    bool caCustom = false;

    /** @brief 比较完整配置。 @param other: 待比较的配置。 @retval 所有字段均相等。 @note 纯函数，线程/ISR 安全。 */
    bool operator==(const Config &other) const noexcept = default;
};

/** @brief 解析 CONNECT 身份。 @param value: NUL 结尾的配置。 @param sn: NUL 结尾的设备 SN。 @retval 借用的有效身份。 @note 纯函数，线程/ISR 安全。 */
[[nodiscard]] constexpr const char *identityOrSn(const Identity &value, const char *sn) noexcept
{
    return value.front() == '\0' ? sn : value.data();
}

/** @brief 暂存承载组候选快照。 @note DataCenter 单写（kLink）多读（kNet）。 */
struct BearerCandidate {
    Config mqtt{};
    uint32_t generation{};
    bool netChanged{};
    bool mqttChanged{};
    bool valid{};
};

} // namespace app::mqtt
