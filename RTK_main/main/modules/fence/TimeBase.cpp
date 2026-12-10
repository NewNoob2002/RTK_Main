// 基于开机时间戳的日志 UTC 偏移。
// 仅由其所有者调用，不阻塞、不写接收机。
#include "modules/fence/TimeBase.hpp"

#include <array>

namespace app::fence {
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

CaTimeDecision arbitrateCaTime(Stamp gnssStamp, const CellTimeSample &cell,
                               uint64_t nowUptimeMs) noexcept
{
    CaTimeDecision decision{};
    const bool hasGnss = gnssStamp.source == TimeSource::kGnss;
    if (hasGnss) {
        // uint64_t 毫秒除以 1000 后必定可用 int64_t 表示秒。
        decision.epochSec = static_cast<int64_t>(gnssStamp.ms / 1000U);
        decision.source = CaTimeSource::kGnss;
    }
    if (!cell.valid || cell.epochMs == 0U || nowUptimeMs < cell.anchorUptimeMs) {
        return decision;
    }
    const uint64_t ageMs = nowUptimeMs - cell.anchorUptimeMs;
    if (ageMs > kCellTimeTtlMs) {
        return decision;
    }

    const uint64_t cellNowMs = cell.epochMs + ageMs;
    decision.hasCell = true;
    // 样本年龄不超过 24 h，秒数可用 uint32_t 表示。
    decision.cellAgeSec = static_cast<uint32_t>(ageMs / 1000U);
    if (hasGnss) {
        const uint64_t diffMs =
            cellNowMs >= gnssStamp.ms ? cellNowMs - gnssStamp.ms : gnssStamp.ms - cellNowMs;
        decision.conflict = diffMs > kCaTimeConflictMs;
    } else {
        decision.epochSec = static_cast<int64_t>(cellNowMs / 1000U);
        decision.source = CaTimeSource::kCell;
    }
    return decision;
}

void TimeBase::setGnssEpoch(uint64_t epochMs, uint64_t uptimeMs) noexcept
{
    update(TimeSource::kGnss, epochMs, uptimeMs);
}

void TimeBase::setServerEpoch(uint64_t epochMs, uint64_t uptimeMs) noexcept
{
    update(TimeSource::kServer, epochMs, uptimeMs);
}

void TimeBase::setHostEpoch(uint64_t epochMs, uint64_t uptimeMs) noexcept
{
    update(TimeSource::kHost, epochMs, uptimeMs);
}

Stamp TimeBase::stamp(uint64_t uptimeMs) const noexcept
{
    if (uptimeMs > uint64_t{INT64_MAX}) {
        return {uptimeMs, TimeSource::kUptime};
    }
    // 开机时间非负，先检查加法上界；负 UTC 不可对外宣告。
    const auto up = static_cast<int64_t>(uptimeMs);
    if (offset_ > INT64_MAX - up || up + offset_ < 0) {
        return {uptimeMs, TimeSource::kUptime};
    }
    return {static_cast<uint64_t>(up + offset_), source_};
}

/** @brief 采纳满足优先级及范围的时间。 @param src: 来源。 @param epochMs: Unix 毫秒。 @param uptimeMs: 开机毫秒。 */
void TimeBase::update(TimeSource src, uint64_t epochMs, uint64_t uptimeMs) noexcept
{
    constexpr uint64_t kMaxEpochMs = (uint64_t{1U} << 53U) - 1U;
    if (src >= source_ && epochMs <= kMaxEpochMs && uptimeMs <= uint64_t{INT64_MAX}) {
        // 两个非负、可用 int64 表示的值相减，结果可表示且允许负偏移。
        offset_ = static_cast<int64_t>(epochMs) - static_cast<int64_t>(uptimeMs);
        source_ = src;
    }
}
} // namespace app::fence
