// 驱动目录共用的常量构造器与既有基站 RTCM 行。
// 线程安全：纯 constexpr，ISR 安全。
#pragma once

#include <array>

#include "demux/decoders/Nmea.hpp"
#include "demux/decoders/Rtcm3.hpp"
#include "gnss/Catalog.hpp"

namespace gnss::detail {

/** @brief 构造 NMEA 目录项。 @param id: 稳定 ID。 @param name: 报文名称。 @param period: 默认周期。 @param periods: 可设周期。 @param app: App 类型。 @param sinks: 读者标志。 @retval 静态目录项。 */
[[nodiscard]] constexpr MsgDesc nmeaMsg(uint16_t id, std::string_view name, uint16_t period,
                                        std::span<const uint16_t> periods,
                                        OutputMsg app = OutputMsg::kNone,
                                        uint8_t sinks = kSinkLog) noexcept
{
    return {id, name, MsgClass::kNmea, period, periods, demux::nmea::kMaxFrame, app, sinks};
}

inline constexpr std::array<uint16_t, 5U> kRtcmPeriods{0U, 1000U, 2000U, 5000U, 10000U};

/** @brief 构造 RTCM 目录项。 @param id: RTCM 报文号。 @param name: 设置名称。 @param period: 基站默认周期。 @retval 静态目录项。 */
[[nodiscard]] constexpr MsgDesc rtcmMsg(uint16_t id, std::string_view name,
                                        uint16_t period) noexcept
{
    return {id,
            name,
            MsgClass::kRtcm,
            period,
            kRtcmPeriods,
            demux::rtcm3::kMaxFrame,
            OutputMsg::kNone,
            kSinkLog};
}

inline constexpr auto kRtcm1005 = rtcmMsg(1005U, "RTCM1005", 1000U);
inline constexpr auto kRtcm1006 = rtcmMsg(1006U, "RTCM1006", 0U);
inline constexpr auto kRtcm1033 = rtcmMsg(1033U, "RTCM1033", 10000U);
inline constexpr auto kRtcm1230 = rtcmMsg(1230U, "RTCM1230", 10000U);
inline constexpr auto kRtcm1074 = rtcmMsg(1074U, "RTCM1074", 1000U);
inline constexpr auto kRtcm1084 = rtcmMsg(1084U, "RTCM1084", 1000U);
inline constexpr auto kRtcm1094 = rtcmMsg(1094U, "RTCM1094", 1000U);
inline constexpr auto kRtcm1124 = rtcmMsg(1124U, "RTCM1124", 1000U);
inline constexpr auto kRtcm1077 = rtcmMsg(1077U, "RTCM1077", 0U);
inline constexpr auto kRtcm1087 = rtcmMsg(1087U, "RTCM1087", 0U);
inline constexpr auto kRtcm1097 = rtcmMsg(1097U, "RTCM1097", 0U);
inline constexpr auto kRtcm1127 = rtcmMsg(1127U, "RTCM1127", 0U);

} // namespace gnss::detail
