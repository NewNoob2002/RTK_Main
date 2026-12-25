// S20 CAN 接口验证板的引脚与外设配置（ADR-0032“首个产品：S20”）。
// 纯常量数据，无平台依赖，线程/ISR 安全。
#pragma once

#include "board/BoardProfile.hpp"

namespace app::board::products {

// 外部持续供电，无电源保持、按键、电池与显示。
// GPIO5 接 UM982 复位，极性未在实物上核实，固件不驱动该脚。
inline constexpr Profile kS20{
    .id = BoardId::kS20,
    .name = "S20",
    .product = "S20",
    .hardwareVersion = "V1.2",
    .gnss = {.uart = 2, .rxGpio = 9, .txGpio = 10, .receiverPort = 2U},
};

} // namespace app::board::products
