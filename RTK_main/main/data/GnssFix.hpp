// 主程序共享定位快照，附带毫米精度。
// 值类型，跨任务由定位槽锁保护。无堆，不阻塞。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "gnss/Types.hpp"

namespace app::data {

inline constexpr uint32_t kUnknownHAccMm = UINT32_MAX;

struct GnssFix {
    gnss::Fix fix{};
    uint32_t hAccMm = kUnknownHAccMm;
};

/** Nav 发送端按接收时间和周期重新检查这组 CM680 标准差。 */
struct GnssGstAccuracy {
    static constexpr size_t kAxisCount = 3U;
    std::array<uint32_t, kAxisCount> axisMm{};
    uint32_t receivedMs = 0U;
    uint8_t rateHz = 0U; // 0 表示当前无有效 BESTPOS。
};

} // namespace app::data
