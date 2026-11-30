// GNSS App 输出环的类型优先级（P1 Rev B 与 ADR-0023）。
// 配置为纯函数，环由 kIo 写，PHONE 读者由 spp_worker 消费。
#pragma once

#include "fw/PriorityFanoutRing.hpp"
#include "gnss/Types.hpp"

namespace app::data {

struct GnssAppPriority {
    static constexpr uint8_t kProtectedType = static_cast<uint8_t>(::gnss::OutputMsg::kGga);

    /** @brief 返回满环保留优先级，GGA 最高。任务及 ISR 安全。
     * @param type: OutputMsg 下标。 @retval 数值越低越早淘汰。 */
    static constexpr uint8_t priority(uint8_t type) noexcept
    {
        constexpr uint8_t kGstPriority = 3U;
        constexpr uint8_t kGgaPriority = 10U;
        switch (type) {
        case static_cast<uint8_t>(::gnss::OutputMsg::kGsv):
            return 1U;
        case static_cast<uint8_t>(::gnss::OutputMsg::kGsa):
            return 2U;
        case static_cast<uint8_t>(::gnss::OutputMsg::kGst):
            return kGstPriority;
        case static_cast<uint8_t>(::gnss::OutputMsg::kRmc):
            return 4U;
        case kProtectedType:
            return kGgaPriority;
        default:
            return 0U;
        }
    }
};

using GnssAppRing = fw::PriorityFanoutRing<::gnss::kOutputMsgCount, GnssAppPriority>;

} // namespace app::data
