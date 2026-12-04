// N5 目录黄金值，取自任务卡与 N4 §7.3.7/§7.3.43、F9 HPG 1.51 §3.15.16。
// 只读常量，线程/ISR 安全。
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "gnss/Catalog.hpp"

namespace golden {

struct CatalogRow {
    uint16_t id;
    std::string_view name;
    gnss::MsgClass cls;
    gnss::OutputMsg appType;
    uint16_t defaultPeriodMs;
    uint16_t maxFrame;
};

inline constexpr CatalogRow kSatsInfoRow{
    2U, "SATSINFOA", gnss::MsgClass::kAsciiLog, gnss::OutputMsg::kSatsInfo, 3000U, 4096U};
inline constexpr CatalogRow kBaseInfoRow{
    12U, "BASEINFOA", gnss::MsgClass::kAsciiLog, gnss::OutputMsg::kBaseInfo, 5000U, 256U};
inline constexpr CatalogRow kNavSatRow{
    13U, "NAV-SAT", gnss::MsgClass::kBinary, gnss::OutputMsg::kNavSat, 1000U, 3076U};
inline constexpr std::array<uint16_t, 6U> kN5Periods{0U, 1000U, 2000U, 3000U, 5000U, 10000U};

} // namespace golden
