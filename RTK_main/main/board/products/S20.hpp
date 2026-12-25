// S20 CAN 接口验证板的引脚与外设配置（ADR-0032“首个产品：S20”）。
// 纯常量数据，无平台依赖，线程/ISR 安全。
#pragma once

#include "board/BoardProfile.hpp"

namespace app::board::products {

// 外部持续供电，无电源保持、按键、电池与显示；单天线，不置 kDualAntenna。
// GPIO5 接 UM982 复位，极性未在实物上核实，固件不驱动该脚。
// CAN 收发器 SN65HVD230：TWAI TX = GPIO22，RX = GPIO21（ADR-0032“首个产品：S20”）。
inline constexpr Profile kS20{
    .id = BoardId::kS20,
    .name = "S20",
    .product = "S20",
    .hardwareVersion = "V1.2",
    .gnss = {.uart = 2, .rxGpio = 9, .txGpio = 10, .receiverPort = 2U},
    .can = {.txGpio = 22, .rxGpio = 21},
    .features = static_cast<uint16_t>(Feature::kCan), // Feature 底层为 uint16_t，无损转换。
};

} // namespace app::board::products
