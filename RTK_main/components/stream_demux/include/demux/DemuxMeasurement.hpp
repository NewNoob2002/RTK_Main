// 分流器单次 feed 的诊断接口，由拥有 Demux 实例的任务采集，非阻塞。
#pragma once

#include "demux/Demux.hpp"

#include <limits>

namespace demux {

struct FeedMeasurement {
    size_t highWater = 0U;
    uint32_t tooLong = 0U;
};

// 内置解码器用 need 在 kReject 上携带长度原因。正常解析只在 kNeedMore 上使用 need。
inline constexpr size_t kRejectedTooLong = std::numeric_limits<size_t>::max();

/** @brief 喂入字节并测量移动缓冲前的占用和超长拒绝数。
 * @param dmx: 调用方独占的实例。
 * @param data: 本次输入。
 * @param measurement: 本次测量输出。
 * @retval 分流器 feed 结果。
 * @note 同 Demux::feed，禁止同实例重入。 */
[[nodiscard]] Error feedMeasured(Demux &dmx, std::span<const uint8_t> data,
                                 FeedMeasurement &measurement) noexcept;

} // namespace demux
