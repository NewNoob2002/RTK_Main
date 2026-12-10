// CA 校期可信时间仲裁实现，无共享状态。
#include "modules/ca/CaTime.hpp"

namespace app::ca {
namespace {
constexpr uint64_t kMsPerSecond = 1000U;
} // namespace

CaTimeDecision arbitrateCaTime(std::optional<uint64_t> gnssEpochMs, const CellTimeSample &cell,
                               uint64_t nowUptimeMs) noexcept
{
    CaTimeDecision decision{};
    const bool hasGnss = gnssEpochMs.has_value();
    if (hasGnss) {
        // uint64_t 毫秒除以 1000 后必定可用 int64_t 表示秒。
        decision.epochSec = static_cast<int64_t>(*gnssEpochMs / kMsPerSecond);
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
    decision.cellAgeSec = static_cast<uint32_t>(ageMs / kMsPerSecond);
    if (hasGnss) {
        const uint64_t diffMs =
            cellNowMs >= *gnssEpochMs ? cellNowMs - *gnssEpochMs : *gnssEpochMs - cellNowMs;
        decision.conflict = diffMs > kCaTimeConflictMs;
    } else {
        decision.epochSec = static_cast<int64_t>(cellNowMs / kMsPerSecond);
        decision.source = CaTimeSource::kCell;
    }
    return decision;
}
} // namespace app::ca
