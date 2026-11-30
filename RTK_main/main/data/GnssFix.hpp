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

enum class GnssAccuracySource : uint8_t { kUnknown, kBestPos, kGst };

/** 当前选用的水平精度与来源。 */
struct GnssAccuracy {
    uint32_t hAccMm = kUnknownHAccMm;
    GnssAccuracySource source = GnssAccuracySource::kUnknown;
};

} // namespace app::data
