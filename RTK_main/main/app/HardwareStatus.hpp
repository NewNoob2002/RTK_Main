// 从 DataCenter 现有快照得出 PN 比对结论（ADR-0032 §2、§5）。
// 每次调用现算，不缓存：PN、GNSS 型号与 4G 状态由不同任务更新，缓存副本会过期。
#pragma once

#include "board/HardwareReport.hpp"
#include "cellular/Types.hpp"

namespace app::data {
struct DataCenter;
} // namespace app::data

namespace app {

/**
 * @brief 由 4G 链路快照判断模块是否有应答
 * @param link: kNet 发布的链路快照
 * @retval kPresent AT 已同步过本轮；kAbsent 断电失败或上电后经恢复仍无应答；kUnknown 未开启或首次上电中
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] board::Presence cellularPresence(const cellular::LinkSnapshot &link) noexcept;

/**
 * @brief 比对当前 PN 与已观测硬件
 * @param data: 数据中心
 * @retval 比对结论与组件状态
 * @note 任意任务可调用，非 ISR；只读快照，不阻塞、不分配堆。
 */
[[nodiscard]] board::HardwareReport readHardwareReport(const data::DataCenter &data) noexcept;

} // namespace app
