// NMEA 2000 8 类 GNSS/姿态 PGN 编码与日期换算实现（ADR-0032）。
// 纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#include "n2k/Encode.hpp"

#include <array>
#include <cmath>
#include <cstdint>

#include "N2kMessages.h"

namespace n2k::detail {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kE9ToDeg = 1e-9;
constexpr double kMmToM = 1e-3;
constexpr double kCdegToDeg = 0.01;
constexpr double kDopScale = 0.01;
constexpr double kDiffAgeScale = 0.1;
constexpr double kSecondsPerHour = 3600.0;
constexpr double kSecondsPerMinute = 60.0;
constexpr double kMsToSeconds = 1e-3;
constexpr uint16_t kMaxMsInMinute = 59999U;
constexpr uint16_t kEpochYear = 1970U;
constexpr uint16_t kCenturyYears = 100U;
constexpr uint16_t kFourCenturyYears = 400U;
constexpr uint8_t kMonthsPerYear = 12U;
constexpr uint8_t kMaxHour = 23U;
constexpr uint8_t kMaxMinute = 59U;
constexpr int32_t kMaxN2kDays = 65534;

/**
 * @brief 判断公历年份是否为闰年
 * @param year: 四位年份
 * @retval true 闰年
 * @retval false 平年
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr bool isLeapYear(uint16_t year) noexcept
{
    return ((year % 4U) == 0U && (year % kCenturyYears) != 0U) ||
           ((year % kFourCenturyYears) == 0U);
}

/**
 * @brief 将角度（度）转换为弧度
 * @param deg: 角度值
 * @retval 对应弧度
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr double degToRad(double deg) noexcept
{
    return deg * kDegToRad;
}

/**
 * @brief 将 GNSS 定位质量枚举映射为 NMEA 2000 GNSS 方法枚举
 * @param quality: GGA 定位质量
 * @retval 对应的 tN2kGNSSmethod
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr tN2kGNSSmethod toN2kMethod(gnss::FixQuality quality) noexcept
{
    switch (quality) {
    case gnss::FixQuality::kSingle:
        return N2kGNSSm_GNSSfix;
    case gnss::FixQuality::kDgps:
        return N2kGNSSm_DGNSS;
    case gnss::FixQuality::kPps:
        return N2kGNSSm_PreciseGNSS;
    case gnss::FixQuality::kRtkFixed:
        return N2kGNSSm_RTKFixed;
    case gnss::FixQuality::kRtkFloat:
        return N2kGNSSm_RTKFloat;
    case gnss::FixQuality::kInvalid:
        return N2kGNSSm_noGNSS;
    case gnss::FixQuality::kDeadReckoning:
    case gnss::FixQuality::kManual:
    case gnss::FixQuality::kSimulator:
    case gnss::FixQuality::kUnknown:
    default:
        return N2kGNSSm_Unavailable;
    }
}

/**
 * @brief 将卫星使用状态映射为 NMEA 2000 PRN 用途枚举
 * @param sat: 卫星信息
 * @param differential: 当前解是否含差分改正
 * @retval 对应的 tN2kPRNUsageStatus
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr tN2kPRNUsageStatus toUsageStatus(const gnss::SatInfo &sat,
                                                         bool differential) noexcept
{
    if (sat.used) {
        return differential ? N2kDD124_UsedWithDifferentialCorrections
                            : N2kDD124_UsedInSolutionWithoutDifferentialCorrections;
    }
    return sat.snrDbhz > 0U ? N2kDD124_TrackedButNotUsedInSolution : N2kDD124_NotTracked;
}

/**
 * @brief 编码 PGN 129029 完整 GNSS 定位报文
 * @param sid: 顺序标识
 * @param fix: 有效定位解
 * @param[out] out: 输出报文
 * @retval true 编码完成
 * @note 纯函数，不分配堆。
 */
bool encodeGnss129029(uint8_t sid, const gnss::Fix &fix, tN2kMsg &out) noexcept
{
    const auto daysOpt = daysSince1970(fix.utc.year, fix.utc.month, fix.utc.day);
    const uint16_t days = daysOpt.value_or(N2kUInt16NA);
    const double secs = secondsSinceMidnight(fix.utc);
    const double lat = static_cast<double>(fix.latE9) * kE9ToDeg;
    const double lon = static_cast<double>(fix.lonE9) * kE9ToDeg;
    const double alt = static_cast<double>(fix.altMm) * kMmToM;
    const double geoid = static_cast<double>(fix.geoidMm) * kMmToM;
    const double hdop = fix.hdopX100 == gnss::kU16Unknown
                            ? N2kDoubleNA
                            : static_cast<double>(fix.hdopX100) * kDopScale;
    const double pdop = fix.pdopX100 == gnss::kU16Unknown
                            ? N2kDoubleNA
                            : static_cast<double>(fix.pdopX100) * kDopScale;
    const bool hasDiff = fix.diffAgeDs != gnss::kU16Unknown;
    const uint8_t nRef = hasDiff ? 1U : 0U;
    const uint16_t refId = fix.diffStation == gnss::kU16Unknown ? 0U : fix.diffStation;
    const double diffAge =
        hasDiff ? static_cast<double>(fix.diffAgeDs) * kDiffAgeScale : N2kDoubleNA;
    SetN2kGNSS(out, sid, days, secs, lat, lon, alt, N2kGNSSt_GPSGLONASS, toN2kMethod(fix.quality),
               fix.satsUsed, hdop, pdop, geoid, nRef, N2kGNSSt_GPS, refId, diffAge);
    return true;
}

/**
 * @brief 编码 PGN 129540 可见卫星报文（优先装入参与解算的卫星，上限 MaxSatelliteInfoCount）
 * @param sid: 顺序标识
 * @param in: 输入快照（含卫星表与可选定位质量）
 * @param[out] out: 输出报文
 * @retval true 编码成功
 * @retval false 卫星表为空或无有效卫星
 * @note 纯函数，不分配堆。
 */
bool encodeSats129540(uint8_t sid, const InputSnapshot &in, tN2kMsg &out) noexcept
{
    if (in.sats == nullptr || in.sats->count == 0U) {
        return false;
    }
    const bool differential =
        in.fix != nullptr && (in.fix->quality == gnss::FixQuality::kDgps ||
                              in.fix->quality == gnss::FixQuality::kRtkFixed ||
                              in.fix->quality == gnss::FixQuality::kRtkFloat);
    SetN2kPGN129540(out, sid, N2kDD072_Unavailable);
    const size_t total =
        in.sats->count <= gnss::kMaxSats ? static_cast<size_t>(in.sats->count) : gnss::kMaxSats;
    const auto appendSat = [&](const gnss::SatInfo &sat) noexcept {
        tSatelliteInfo info{};
        info.PRN = sat.prn;
        info.Elevation = degToRad(static_cast<double>(sat.elevDeg));
        info.Azimuth = degToRad(static_cast<double>(sat.azimDeg));
        info.SNR = sat.snrDbhz > 0U ? static_cast<double>(sat.snrDbhz) : N2kDoubleNA;
        info.RangeResiduals = N2kDoubleNA;
        info.UsageStatus = toUsageStatus(sat, differential);
        return AppendN2kPGN129540(out, info);
    };
    size_t added = 0U;
    for (size_t i = 0U; i < total; ++i) {
        if (in.sats->sats[i].used && appendSat(in.sats->sats[i])) {
            ++added;
        }
    }
    for (size_t i = 0U; i < total; ++i) {
        if (!in.sats->sats[i].used && appendSat(in.sats->sats[i])) {
            ++added;
        }
    }
    return added > 0U;
}

/**
 * @brief 编码 PGN 126992 系统时间报文
 * @param sid: 顺序标识
 * @param fix: 含 UTC 日期与时间的定位快照
 * @param[out] out: 输出报文
 * @retval true 编码成功
 * @retval false 时间或日期无效
 * @note 纯函数，不分配堆。
 */
bool encodeSystemTime126992(uint8_t sid, const gnss::Fix &fix, tN2kMsg &out) noexcept
{
    const auto daysOpt = daysSince1970(fix.utc.year, fix.utc.month, fix.utc.day);
    const double secs = secondsSinceMidnight(fix.utc);
    if (!daysOpt.has_value() || N2kIsNA(secs)) {
        return false;
    }
    SetN2kSystemTime(out, sid, *daysOpt, secs, N2ktimes_GPS);
    return true;
}

/**
 * @brief 编码 PGN 129539 GNSS DOP 报文
 * @param sid: 顺序标识
 * @param fix: 有效定位快照
 * @param[out] out: 输出报文
 * @retval true 编码成功
 * @retval false HDOP 与 VDOP 均无效
 * @note 纯函数，不分配堆。
 */
bool encodeDop129539(uint8_t sid, const gnss::Fix &fix, tN2kMsg &out) noexcept
{
    const double hdop = fix.hdopX100 == gnss::kU16Unknown
                            ? N2kDoubleNA
                            : static_cast<double>(fix.hdopX100) * kDopScale;
    const double vdop = fix.vdopX100 == gnss::kU16Unknown
                            ? N2kDoubleNA
                            : static_cast<double>(fix.vdopX100) * kDopScale;
    if (N2kIsNA(hdop) && N2kIsNA(vdop)) {
        return false;
    }
    SetN2kGNSSDOPData(out, sid, N2kGNSSdm_Auto, N2kGNSSdm_3D, hdop, vdop, N2kDoubleNA);
    return true;
}

} // namespace

std::optional<uint16_t> daysSince1970(uint16_t year, uint8_t month, uint8_t day) noexcept
{
    if (year < kEpochYear || month < 1U || month > kMonthsPerYear || day < 1U) {
        return std::nullopt;
    }
    constexpr std::array<uint8_t, kMonthsPerYear> kDaysInMonth{
        31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U,
    };
    const uint8_t maxDay =
        (month == 2U && isLeapYear(year)) ? uint8_t{29U} : kDaysInMonth[month - 1U];
    if (day > maxDay) {
        return std::nullopt;
    }
    // Howard Hinnant 公历转天算法：纯整数运算，无时区依赖。
    const int32_t y = static_cast<int32_t>(year) - (month <= 2U ? 1 : 0);
    const int32_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = static_cast<uint32_t>(y - era * 400);
    const uint32_t m = static_cast<uint32_t>(month);
    const uint32_t doy = (153U * (m + (m > 2U ? static_cast<uint32_t>(-3) : 9U)) + 2U) / 5U +
                         static_cast<uint32_t>(day) - 1U;
    const uint32_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    const int32_t days = era * 146097 + static_cast<int32_t>(doe) - 719468;
    if (days < 0 || days > kMaxN2kDays) {
        return std::nullopt;
    }
    // 已校验 days 处于 0..65534（留 65535 给 N2kUInt16NA），转 uint16_t 安全。
    return static_cast<uint16_t>(days);
}

double secondsSinceMidnight(const gnss::UtcTime &utc) noexcept
{
    if (utc.year == 0U || utc.hour > kMaxHour || utc.minute > kMaxMinute ||
        utc.ms > kMaxMsInMinute) {
        return N2kDoubleNA;
    }
    return static_cast<double>(utc.hour) * kSecondsPerHour +
           static_cast<double>(utc.minute) * kSecondsPerMinute +
           static_cast<double>(utc.ms) * kMsToSeconds;
}

bool encodePgn(Pgn pgn, uint8_t sid, const InputSnapshot &in, tN2kMsg &out) noexcept
{
    if ((in.availableMask & pgnBit(pgn)) == 0U) {
        return false;
    }
    switch (pgn) {
    case Pgn::kLatLonRapid:
        if (in.fix == nullptr || !in.fix->valid) {
            return false;
        }
        SetN2kLatLonRapid(out, static_cast<double>(in.fix->latE9) * kE9ToDeg,
                          static_cast<double>(in.fix->lonE9) * kE9ToDeg);
        return true;
    case Pgn::kCogSogRapid:
        if (in.fix == nullptr || !in.fix->valid) {
            return false;
        }
        SetN2kCOGSOGRapid(out, sid, N2khr_true,
                          degToRad(static_cast<double>(in.fix->courseCdeg) * kCdegToDeg),
                          static_cast<double>(in.fix->speedMmps) * kMmToM);
        return true;
    case Pgn::kGnss:
        return in.fix != nullptr && in.fix->valid && encodeGnss129029(sid, *in.fix, out);
    case Pgn::kSystemTime:
        return in.fix != nullptr && encodeSystemTime126992(sid, *in.fix, out);
    case Pgn::kGnssDop:
        return in.fix != nullptr && in.fix->valid && encodeDop129539(sid, *in.fix, out);
    case Pgn::kGnssSatsInView:
        return encodeSats129540(sid, in, out);
    case Pgn::kHeading:
        if (!in.heading.valid) {
            return false;
        }
        SetN2kTrueHeading(out, sid,
                          degToRad(static_cast<double>(in.heading.headingCdeg) * kCdegToDeg));
        return true;
    case Pgn::kAttitude:
        if (!in.attitude.valid) {
            return false;
        }
        SetN2kAttitude(out, sid, degToRad(static_cast<double>(in.attitude.yawCdeg) * kCdegToDeg),
                       degToRad(static_cast<double>(in.attitude.pitchCdeg) * kCdegToDeg),
                       degToRad(static_cast<double>(in.attitude.rollCdeg) * kCdegToDeg));
        return true;
    case Pgn::kCount:
    default:
        return false;
    }
}

} // namespace n2k::detail
