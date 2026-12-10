// 冻结 KeyId 公共枚举后的 MQTT 身份扩展编号。
// 仅常量，任意任务及 ISR 可用。
#pragma once

#include "settings/Types.hpp"

namespace settings {

// KeyId 的底层类型为 uint8_t，追加编号 41 和 42 保持已有编号不变。
inline constexpr unsigned kMqttIntervalRaw = 40U;
static_assert(static_cast<unsigned>(KeyId::kMqttInterval) == kMqttIntervalRaw);
inline constexpr auto kMqttClientId = static_cast<KeyId>(kMqttIntervalRaw + 1U);
inline constexpr auto kMqttUser = static_cast<KeyId>(kMqttIntervalRaw + 2U);
inline constexpr int32_t kMqttIdentityMaxBytes = 63;

} // namespace settings
