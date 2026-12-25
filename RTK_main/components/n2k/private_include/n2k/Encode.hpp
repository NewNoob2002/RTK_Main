// NMEA 2000 PGN 编码与日期换算内部接口（仅 components/n2k 与主机测试使用）。
// 纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <cstdint>
#include <optional>

#include "N2kMsg.h"
#include "n2k/Types.hpp"

namespace n2k::detail {

/**
 * @brief 将 UTC 公历日期换算为自 1970-01-01 起的天数（NMEA 2000 DaysSince1970）
 * @param year: 四位年份（须 >= 1970）
 * @param month: 月份（1..12）
 * @param day: 日期（1..当月天数）
 * @retval 合法日期返回天数；非法或越界返回 std::nullopt
 * @note 纯函数，不依赖时区或 mktime，线程/ISR 安全。
 */
[[nodiscard]] std::optional<uint16_t> daysSince1970(uint16_t year, uint8_t month,
                                                    uint8_t day) noexcept;

/**
 * @brief 将 UTC 时分秒毫秒换算为当日秒数
 * @param utc: GNSS UTC 时间结构
 * @retval 0..86399.999 秒；字段无效时返回 N2kDoubleNA
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] double secondsSinceMidnight(const gnss::UtcTime &utc) noexcept;

/**
 * @brief 将定位/卫星/航向/姿态快照编码为指定 PGN 的 NMEA 2000 报文
 * @param pgn: 目标 PGN 枚举
 * @param sid: 顺序标识（Sequence ID）
 * @param in: 只读输入快照
 * @param[out] out: 输出报文
 * @retval true 编码成功，可交给协议栈发送
 * @retval false 所需数据无效或能力不支持，不发送
 * @note 纯函数，不分配堆，线程/ISR 安全。
 */
[[nodiscard]] bool encodePgn(Pgn pgn, uint8_t sid, const InputSnapshot &in, tN2kMsg &out) noexcept;

} // namespace n2k::detail
