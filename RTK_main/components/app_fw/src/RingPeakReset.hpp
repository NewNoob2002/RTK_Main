// app_fw 环诊断复位入口。控制台请求复位，下一次 push 在已有环锁内应用。
#pragma once

#include <cstdint>

namespace fw::detail {

/** @brief 清零生产 trace 环的诊断水位。 @note 控制台任务调用，非 ISR。 */
void resetTracePeak() noexcept;

/** @brief 清零生产 log 环的诊断水位和单条记录长度。 @note 控制台任务调用，非 ISR。 */
void resetLogPeak() noexcept;

/** @brief 读取生产 log 环的最大单条记录长度。 @retval 字节数，含环记录头。 @note 任务安全。 */
[[nodiscard]] uint32_t logMaxRecord() noexcept;

} // namespace fw::detail
