// NTRIP 发送前独立复核定位和缓存帧。
#pragma once
#include "data/AppData.hpp"
#include "cellular/NtripClient.hpp"

#if RTK_GNSS_ENABLED
namespace app {
/**
 * @brief 从最新缓存复制允许发送的定位帧。
 * @param data: GNSS 发布的共享快照。
 * @param buffer: 本次发送的独占暂存区。
 * @param nowMs: 单调毫秒。
 * @retval 暂存区内的帧，门控拒绝时为空。
 * @note 仅 kNet，不阻塞，独立检查两个异步更新的主题。
 */
[[nodiscard]] inline auto ntripGga(data::DataCenter &data, std::span<uint8_t> buffer,
                                   uint32_t nowMs) noexcept -> std::span<const uint8_t>
{
    constexpr uint32_t kGgaFixMaxAgeMs = 5000U;
    constexpr auto kGga = static_cast<uint8_t>(gnss::OutputMsg::kGga); // 枚举底层为 u8。
    const auto latest = data.gnssLatest.query(kGga, buffer);
    const auto fix = data.gnssFix.read().fix;
    // 跨任务单调时间差远小于 2^31 ms，有符号差可避免 kIo 更新晚于 nowMs 时的无符号下溢。
    const int32_t ageMs = static_cast<int32_t>(nowMs - fix.updateMs);
    if (!latest.ok || !data.ggaAllowed() || !fix.valid ||
        fix.quality == gnss::FixQuality::kInvalid || fix.quality == gnss::FixQuality::kUnknown ||
        ageMs > static_cast<int32_t>(kGgaFixMaxAgeMs)) { // kGgaFixMaxAgeMs=5000，无损转 int32。
        return {};
    }
    const std::span<const uint8_t> frame = buffer.first(latest.len);
    return cellular::hasValidGgaFix(frame) ? frame : std::span<const uint8_t>{};
}
} // namespace app
#endif
