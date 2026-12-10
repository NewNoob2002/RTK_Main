// 公历 UTC 到 Unix Epoch 的纯换算，无共享状态。
#include "support/UtcTime.hpp"

#include <array>

namespace app {
namespace {
constexpr uint16_t kMinYear = 2024U; // 早于本固件发布的时间视为未校时。
constexpr uint16_t kEndYear = 2080U; // 换算只覆盖到 2079 年（见下方闰年说明）。
constexpr uint8_t kMonthsPerYear = 12U;
constexpr uint8_t kMaxHour = 23U;
constexpr uint8_t kMaxMinute = 59U;
constexpr uint8_t kMaxSecond = 59U;
constexpr uint16_t kMaxMs = 999U;
constexpr uint32_t kDaysPerYear = 365U;
constexpr uint32_t kEpochYear = 1970U;
constexpr uint32_t kLeapCycleYears = 4U;
constexpr uint64_t kHoursPerDay = 24U;
constexpr uint64_t kMsPerHour = 3600000U;
constexpr uint64_t kMsPerMinute = 60000U;
constexpr uint64_t kMsPerSecond = 1000U;
} // namespace

uint64_t utcToEpochMs(uint16_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute,
                      uint8_t second, uint16_t ms) noexcept
{
    if (year < kMinYear || year >= kEndYear || month == 0U || month > kMonthsPerYear || day == 0U ||
        hour > kMaxHour || minute > kMaxMinute || second > kMaxSecond || ms > kMaxMs) {
        return 0U;
    }
    constexpr std::array<uint8_t, kMonthsPerYear> kDays{31, 28, 31, 30, 31, 30,
                                                        31, 31, 30, 31, 30, 31};
    const uint32_t monthIndex = month - 1U;
    const bool leap = year % kLeapCycleYears == 0U;
    if (day > kDays[monthIndex] + (monthIndex == 1U && leap ? 1U : 0U)) {
        return 0U;
    }
    // 1970–2079 不跨过公历闰年规则排除的世纪年份。
    uint64_t days = kDaysPerYear * (year - kEpochYear) +
                    (year - (kEpochYear - 1U)) / kLeapCycleYears + day - 1U;
    for (uint32_t index = 0U; index < monthIndex; ++index) {
        days += kDays[index] + (index == 1U && leap ? 1U : 0U);
    }
    return (days * kHoursPerDay + hour) * kMsPerHour + minute * kMsPerMinute +
           second * kMsPerSecond + ms;
}
} // namespace app
