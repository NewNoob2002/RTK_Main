// 外置喇叭链路控制事件具名常量与无锁位掩码投递（ADR-0027）。
// 仅跨模块通知使用，不改冻结协议头 DevProtoAlarmV2.h。
#pragma once

#include <atomic>
#include <cstdint>

namespace app::speaker_ctrl {

// 对应 SPK_CONTROL (0xB5) 载荷中的事件编号。
inline constexpr uint8_t kEventPowerOff = 1U;
inline constexpr uint8_t kEventRestart = 2U;
inline constexpr uint8_t kEventRemoved = 3U;
inline constexpr uint8_t kEventPairing = 4U;

inline constexpr uint8_t kBitPowerOff = 1U << 0U;
inline constexpr uint8_t kBitRestart = 1U << 1U;
inline constexpr uint8_t kBitRemoved = 1U << 2U;
inline constexpr uint8_t kBitPairing = 1U << 3U;

/** @brief 原子置位一条待发控制事件，避免并发覆盖。 @param mask: AppData 事件位图。 @param bit: 事件位。 */
inline void post(std::atomic<uint8_t> &mask, uint8_t bit) noexcept
{
    mask.fetch_or(bit, std::memory_order_acq_rel);
}

/** @brief 按优先级取出并清除下一条待发控制事件（关机 > 解绑 > 重启 > 开窗）。 @param[in,out] bits: 已取出的位图。
 * @retval 0 无待发事件；1..4 对应协议事件编号。 */
[[nodiscard]] inline uint8_t popNext(uint8_t &bits) noexcept
{
    if ((bits & kBitPowerOff) != 0U) {
        bits = static_cast<uint8_t>(bits & ~kBitPowerOff); // 清除单 bit，值域仍在 uint8_t 内。
        return kEventPowerOff;
    }
    if ((bits & kBitRemoved) != 0U) {
        bits = static_cast<uint8_t>(bits & ~kBitRemoved); // 清除单 bit，值域仍在 uint8_t 内。
        return kEventRemoved;
    }
    if ((bits & kBitRestart) != 0U) {
        bits = static_cast<uint8_t>(bits & ~kBitRestart); // 清除单 bit，值域仍在 uint8_t 内。
        return kEventRestart;
    }
    if ((bits & kBitPairing) != 0U) {
        bits = static_cast<uint8_t>(bits & ~kBitPairing); // 清除单 bit，值域仍在 uint8_t 内。
        return kEventPairing;
    }
    return 0U;
}

} // namespace app::speaker_ctrl
