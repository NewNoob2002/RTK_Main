// 公历 UTC 到 Unix Epoch 的纯换算，无共享状态。
#include "support/UtcTime.hpp"

#include <array>

namespace app {
uint64_t utcToEpochMs(uint16_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute,
                      uint8_t second, uint16_t ms) noexcept
{
    if (year < 2024U || year >= 2080U || month == 0U || month > 12U || day == 0U || hour > 23U ||
        minute > 59U || second > 59U || ms > 999U) {
        return 0U;
    }
    constexpr std::array<uint8_t, 12> kDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const uint32_t monthIndex = month - 1U;
    const bool leap = year % 4U == 0U;
    if (day > kDays[monthIndex] + (monthIndex == 1U && leap ? 1U : 0U)) {
        return 0U;
    }
    // 1970–2079 不跨过公历闰年规则排除的世纪年份。
    uint64_t days = 365U * (year - 1970U) + (year - 1969U) / 4U + day - 1U;
    for (uint32_t index = 0U; index < monthIndex; ++index) {
        days += kDays[index] + (index == 1U && leap ? 1U : 0U);
    }
    return (days * 24U + hour) * 3600000U + minute * 60000U + second * 1000U + ms;
}
} // namespace app
