// CA 校期可信时间仲裁。纯函数，无共享状态，不依赖围栏模块。
#pragma once

#include <cstdint>
#include <optional>

#include "def/TimeDef.hpp"

namespace app::ca {

/**
 * @brief 按 GNSS、24 h 内的 4G 网络时间、无可信来源的顺序仲裁 CA 校期。
 * @param gnssEpochMs: 当前 GNSS UTC 的 Unix 毫秒，无 GNSS 锚点时为空。
 * @param cell: kNet 写入的网络时间样本。
 * @param nowUptimeMs: 当前 64 位单调开机毫秒。
 * @retval 含可信来源、cell 年龄与超过 300 秒冲突标志的快照。
 * @note 纯函数，线程及 ISR 安全，不分配堆。调用方须先读取 cell 再取 nowUptimeMs，
 *       否则并发写入的新锚点可能晚于 nowUptimeMs 而被当作无效样本。
 */
[[nodiscard]] CaTimeDecision arbitrateCaTime(std::optional<uint64_t> gnssEpochMs,
                                             const CellTimeSample &cell,
                                             uint64_t nowUptimeMs) noexcept;

} // namespace app::ca
