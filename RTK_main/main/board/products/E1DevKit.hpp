// E1 DevKit 板级引脚与外设配置（ADR-0015、ADR-0032）。
// 纯常量数据，无平台依赖，线程/ISR 安全。
#pragma once

#include "board/BoardProfile.hpp"

namespace app::board::products {
namespace detail {

// Feature 的底层值为 16 位掩码，按位或的结果仍可无损存入 uint16_t。
inline constexpr uint16_t kE1Features =
    static_cast<uint16_t>(Feature::kRadio) | // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kSd);     // Feature 底层为 uint16_t，无损

} // namespace detail

inline constexpr Profile kE1DevKit{
    .id = BoardId::kE1DevKit,
    .name = "E1 DevKit",
    .product = "E1",
    .hardwareVersion = "V1.1.0",
    .gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17, .powerGpio = 25, .powerActiveHigh = true},
    .powerHold = {.kind = HoldKind::kLatchGpio, .latch = {26, true}},
    .features = detail::kE1Features,
    .radioModel = "5002D",
};

} // namespace app::board::products
