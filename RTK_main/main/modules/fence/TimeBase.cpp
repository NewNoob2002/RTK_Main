// 基于开机时间戳的日志 UTC 偏移。
// 仅由其所有者调用，不阻塞、不写接收机。
#include "modules/fence/TimeBase.hpp"

namespace app::fence {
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
