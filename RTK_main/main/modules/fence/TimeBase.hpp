// 围栏日志时间来源优先级与单调时钟映射。
// 纯 C++，调用方串行访问，无阻塞，非 ISR。
#pragma once

#include <cstdint>
#include <optional>

namespace app::fence {
enum class TimeSource : uint8_t { kUptime, kCell, kHost, kServer, kGnss };
struct Stamp {
    uint64_t ms{};
    TimeSource source{};
};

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

/**
 * @brief 将公历 UTC 转为 Unix Epoch 毫秒。
 * @param year: 年 [2024, 2080)。
 * @param month: 月 [1, 12]。
 * @param day: 日 [1, 当月天数]。
 * @param hour: 时 [0, 23]。
 * @param minute: 分 [0, 59]。
 * @param second: 秒 [0, 59]。
 * @param ms: 毫秒 [0, 999]。
 * @retval Unix Epoch 毫秒，任一字段越界时为 0。
 * @note 纯函数，无条件编译，线程及 ISR 安全。
 */
[[nodiscard]] uint64_t utcToEpochMs(uint16_t year, uint8_t month, uint8_t day, uint8_t hour,
                                    uint8_t minute, uint8_t second, uint16_t ms = 0U) noexcept;

/**
 * @brief 按 GNSS、24 h 内的 4G 网络时间、无可信来源的顺序仲裁 CA 校期。
 * @param gnssStamp: TimeBase::stamp() 的快照，仅 kGnss 来源可信。
 * @param cell: kNet 写入的网络时间样本。
 * @param nowUptimeMs: 当前 64 位单调开机毫秒。
 * @retval 含可信来源、cell 年龄与超过 300 秒冲突标志的快照。
 * @note 纯函数，线程及 ISR 安全，不分配堆。
 */
[[nodiscard]] CaTimeDecision arbitrateCaTime(Stamp gnssStamp, const CellTimeSample &cell,
                                             uint64_t nowUptimeMs) noexcept;

class TimeBase {
public:
    /** @brief 接受 GNSS UTC。 @param epochMs: Unix 毫秒。 @param uptimeMs: 同时刻的开机毫秒。 */
    void setGnssEpoch(uint64_t epochMs, uint64_t uptimeMs) noexcept;
    /** @brief 接受服务器时间。 @param epochMs: Unix 毫秒。 @param uptimeMs: 同时刻的开机毫秒。 */
    void setServerEpoch(uint64_t epochMs, uint64_t uptimeMs) noexcept;
    /** @brief 接受网页主机时间。 @param epochMs: Unix 毫秒。 @param uptimeMs: 同时刻的开机毫秒。 */
    void setHostEpoch(uint64_t epochMs, uint64_t uptimeMs) noexcept;
    /** @brief 获取时间与来源。 @param uptimeMs: 开机毫秒。 @retval Unix 毫秒或开机毫秒。 */
    [[nodiscard]] Stamp stamp(uint64_t uptimeMs) const noexcept;

private:
    /** @brief 采纳满足优先级及范围的时间。 @param src: 来源。 @param epochMs: Unix 毫秒。 @param uptimeMs: 开机毫秒。 */
    void update(TimeSource src, uint64_t epochMs, uint64_t uptimeMs) noexcept;

    int64_t offset_{};
    TimeSource source_{};
};
} // namespace app::fence
