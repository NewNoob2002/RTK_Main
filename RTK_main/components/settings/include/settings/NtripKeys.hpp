// 冻结 KeyId 公共枚举后的 NTRIP TLS 扩展编号。
#pragma once

#include "settings/MqttKeys.hpp"

namespace settings {

inline constexpr auto kNtripTls = static_cast<KeyId>(static_cast<unsigned>(kMqttUser) + 1U);

} // namespace settings
