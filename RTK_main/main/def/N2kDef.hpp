// NMEA 2000 跨模块状态快照与控制台命令动词定义（ADR-0032）。
// 纯值类型，无平台依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <cstdint>

#include "board/TwaiBus.hpp"
#include "n2k/Types.hpp"

namespace app {

/** N2kModule 命令动词。 */
enum class N2kVerb : uint8_t {
    kSetPeriod = 0U, ///< 设置单条 PGN 发送周期：args[0]=Pgn，args[1..2]=uint16_t 小端周期（ms）
};

inline constexpr uint8_t kN2kSetPeriodArgLen = 3U;

/**
 * @brief 将 N2kVerb 转为底层 uint8_t 编号
 * @param value: 动词枚举
 * @retval 底层 uint8_t 值
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t verb(N2kVerb value) noexcept
{
    return static_cast<uint8_t>(value); // N2kVerb 底层为 uint8_t，转换无损。
}

/** 跨任务共享的 NMEA 2000 状态快照（kLink 单写，控制台只读）。 */
struct N2kStatus {
    bool active = false;
    int8_t txGpio = -1;
    int8_t rxGpio = -1;
    uint32_t uniqueNumber = 0U;
    n2k::Stats stack{};
    n2k::PgnConfig config{};
    board::TwaiStats bus{};
};

} // namespace app
