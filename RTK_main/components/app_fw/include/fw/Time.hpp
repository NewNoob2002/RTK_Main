// 无符号单调毫秒的回绕与跨任务微倒挂安全差值工具（纯 constexpr，无平台依赖）。
// 线程：纯函数，任意任务或 ISR 均可调用；不分配堆，不阻塞。
#pragma once

#include <cstdint>

namespace fw {

/**
 * @brief 计算从 sinceMs 到 nowMs 的已经过毫秒数，免疫 32 位回绕与跨任务微倒挂
 * @param nowMs: 当前单调时间（毫秒）
 * @param sinceMs: 起始单调时间（毫秒）
 * @retval 已经过的毫秒数；若 nowMs 在有符号意义上不晚于 sinceMs（含跨核/跨任务倒挂），返回 0
 * @note 适用于间隔小于 2^31 ms（约 24.8 天）的超时与新鲜度判定。
 */
[[nodiscard]] constexpr uint32_t elapsedMs(uint32_t nowMs, uint32_t sinceMs) noexcept
{
    const auto delta = static_cast<int32_t>(nowMs - sinceMs);
    return delta > 0 ? static_cast<uint32_t>(delta) : 0U;
}

/**
 * @brief 判断从 sinceMs 起至 nowMs 是否已达到或超过超时阈值 limitMs
 * @param nowMs: 当前单调时间（毫秒）
 * @param sinceMs: 起始单调时间（毫秒）
 * @param limitMs: 超时阈值（毫秒）
 * @retval true 已经过时间达到或超过 limitMs
 * @retval false 尚未超时，或发生跨任务微倒挂（elapsedMs 为 0 且 limitMs > 0）
 * @note 适用于间隔小于 2^31 ms 的超时判定；limitMs 为 0 时恒为 true。
 */
[[nodiscard]] constexpr bool isExpired(uint32_t nowMs, uint32_t sinceMs, uint32_t limitMs) noexcept
{
    return elapsedMs(nowMs, sinceMs) >= limitMs;
}

} // namespace fw
