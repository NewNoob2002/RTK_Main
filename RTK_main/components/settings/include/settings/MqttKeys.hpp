// 冻结 KeyId 公共枚举后的 MQTT 身份扩展编号。
// 仅常量，任意任务及 ISR 可用。
#pragma once

#include "settings/Types.hpp"

namespace settings {

// KeyId 的底层类型为 uint8_t，追加编号 41 和 42 保持已有编号不变。
static_assert(static_cast<unsigned>(KeyId::kMqttInterval) == 40U);
inline constexpr auto kMqttClientId = static_cast<KeyId>(41U);
inline constexpr auto kMqttUser = static_cast<KeyId>(42U);
inline constexpr int32_t kMqttIdentityMaxBytes = 15;

} // namespace settings
