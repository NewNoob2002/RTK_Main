// NMEA 2000 节点 21 位唯一号派生（ADR-0032）。
// 纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "n2k/Types.hpp"

namespace n2k {

/**
 * @brief 由设备 SN 或 6 字节 MAC 确定性派生 21 位非零 NMEA 2000 唯一号
 * @param sn: 设备序列号；非空时优先使用
 * @param mac: 6 字节芯片 MAC；sn 为空时作为输入
 * @retval 范围 1..0x1FFFFE 的非零 21 位唯一号，避免多台设备上总线冲突
 * @note 纯函数，线程/ISR 安全，不分配堆。
 */
[[nodiscard]] uint32_t deriveUniqueNumber(std::string_view sn,
                                          std::span<const uint8_t, kMacBytes> mac) noexcept;

} // namespace n2k
