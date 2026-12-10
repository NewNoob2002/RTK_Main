// CA 校期可信时间的公共数据类型。纯类型头，无模块依赖，任意任务可包含。
#pragma once

#include <cstdint>
#include <optional>

namespace app {

/** @brief CA 校期可信时间来源。 */
enum class CaTimeSource : uint8_t { kNone, kCell, kGnss };

/** @brief kNet 采集的 4G 网络 UTC 样本。 */
struct CellTimeSample {
    uint64_t epochMs{};        ///< 采集时刻的 Unix UTC 毫秒。
    uint64_t anchorUptimeMs{}; ///< 对应的 64 位单调开机毫秒。
    uint32_t seq{};            ///< 样本序号，用于冲突告警去重。
    bool valid{};              ///< 样本是否有效。
};

/** @brief kLink 仲裁后的 CA 可信时间，供校期与控制台读取。 */
struct CaTimeDecision {
    std::optional<int64_t> epochSec{};         ///< 用于 CA 校期的 Unix UTC 秒。
    CaTimeSource source = CaTimeSource::kNone; ///< 当前生效来源。
    uint32_t cellAgeSec{};                     ///< 有效 cell 样本距今秒数。
    bool hasCell{};                            ///< 存在未过期的有效 cell 样本。
    bool conflict{};                           ///< GNSS 与有效 cell 的偏差超过阈值。
};

inline constexpr uint64_t kCellTimeTtlMs = 24ULL * 3600ULL * 1000ULL;
inline constexpr uint64_t kCaTimeConflictMs = 300ULL * 1000ULL;

} // namespace app
