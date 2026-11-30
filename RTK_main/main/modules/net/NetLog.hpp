// 蜂窝状态切换日志，和控制台共用状态短文本。
// 仅 kNet 任务调用，非 ISR。
#pragma once

#include "def/NetStatusText.hpp"
#include "fw/Log.hpp"

namespace app {

/** @brief 记录 4G 状态变化。 @param previous: 先前阶段。 @param current: 当前状态。 */
inline void logLinkTransition(cellular::Phase previous,
                              const cellular::LinkSnapshot &current) noexcept
{
    FW_LOGI(fw::TraceCat::kSys, "net: phase %s->%s sim=%s reg=%s L%u csq=%u",
            net_status::phaseName(previous), net_status::phaseName(current.phase),
            net_status::simName(current.sim), net_status::regName(current.reg),
            static_cast<unsigned>(current.level), static_cast<unsigned>(current.csq));
}

} // namespace app
