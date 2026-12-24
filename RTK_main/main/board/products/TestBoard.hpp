// 无外设研发测试板配置（ADR-0032 §2、验证平台）。
// 纯常量数据，无平台依赖，线程/ISR 安全；主型号 00，仅 DEV 档接受。
#pragma once

#include "board/BoardProfile.hpp"

namespace app::board::products {

inline constexpr Profile kTestBoard{
    .id = BoardId::kTestBoard,
    .name = "TestBoard",
    .product = "TEST",
    .hardwareVersion = "DEV",
};

} // namespace app::board::products
