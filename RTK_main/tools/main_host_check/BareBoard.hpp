// 主机测试专用板型：没有 4G、OLED、充电与指示灯，用于覆盖缺少选配的分支；不对应实际产品。
// 纯常量数据，无平台依赖，线程/ISR 安全。
#pragma once

#include "board/BoardProfile.hpp"

namespace main_host_check {

inline constexpr app::board::Profile kBareBoard{
    .name = "Bare board",
    .product = "BARE",
    .hardwareVersion = "V1.1.0",
    .gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17, .powerGpio = 25, .powerActiveHigh = true},
    .powerHold = {.kind = app::board::HoldKind::kLatchGpio, .latch = {26, true}},
    // Feature 的底层值为 16 位掩码，按位或的结果仍可无损存入 uint16_t。
    .features = static_cast<uint16_t>(static_cast<uint16_t>(app::board::Feature::kRadio) |
                                      static_cast<uint16_t>(app::board::Feature::kSd)),
    .radioModel = "5002D",
};

} // namespace main_host_check
