// 围栏日志时间来源优先级与单调时钟映射。
// 纯 C++，调用方串行访问，无阻塞，非 ISR。
#pragma once

#include <cstdint>

namespace app::fence {
enum class TimeSource : uint8_t { kUptime, kCell, kHost, kServer, kGnss };
struct Stamp {
    uint64_t ms{};
    TimeSource source{};
};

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

    uint64_t offset_{};
    TimeSource source_{};
};
} // namespace app::fence
