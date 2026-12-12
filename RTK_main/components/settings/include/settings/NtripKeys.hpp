// 冻结 KeyId 公共枚举后的 NTRIP TLS 与 Rev2 扩展编号。
#pragma once

#include "settings/MqttKeys.hpp"

namespace settings {

inline constexpr auto kNtripTls = static_cast<KeyId>(static_cast<unsigned>(kMqttUser) + 1U);

inline constexpr auto kNtripRev2 = static_cast<KeyId>(static_cast<unsigned>(kNtripTls) + 1U);

} // namespace settings
