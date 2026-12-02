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
    return {uptimeMs + offset_, source_};
}

/** @brief 采纳满足优先级及范围的时间。 @param src: 来源。 @param epochMs: Unix 毫秒。 @param uptimeMs: 开机毫秒。 */
void TimeBase::update(TimeSource src, uint64_t epochMs, uint64_t uptimeMs) noexcept
{
    // 日志使用 u32 Unix 秒，拒绝无法表示或早于开机的来源。
    if (src >= source_ && epochMs > uptimeMs && epochMs / 1000U <= UINT32_MAX) {
        offset_ = epochMs - uptimeMs;
        source_ = src;
    }
}
} // namespace app::fence
