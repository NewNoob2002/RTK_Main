// 公历 UTC 到 Unix Epoch 的纯换算，供围栏、4G 授时和系统模块共用。
// 无共享状态，无条件编译，线程及 ISR 安全。
#pragma once

#include <cstdint>

namespace app {

inline constexpr uint32_t kMsPerSec = 1000U;
inline constexpr uint32_t kUsPerMsec = 1000U;
inline constexpr uint32_t kMsPerMin = 60U * kMsPerSec;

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

} // namespace app
