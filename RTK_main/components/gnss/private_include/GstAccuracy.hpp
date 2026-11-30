// NMEA GST 水平精度的内部接口，供定位解析与主程序共用。
// 纯计算，不阻塞，线程/ISR 安全。
#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace gnss {

/**
 * @brief 读取已校验 GST 正文的水平标准差。
 * @param body: 去掉 '$'、'*hh' 和行尾的 GST 正文。
 * @param[out] outMm: 水平精度（毫米），空字段时置空。
 * @retval false 格式错误，true 已解析（允许空字段）。
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool parseGstAccuracy(std::span<const uint8_t> body,
                                    std::optional<uint32_t> &outMm) noexcept;

} // namespace gnss
