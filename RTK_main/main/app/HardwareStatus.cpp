// PN 比对的数据来源（ADR-0032 §2、§5）；判定规则见 board/HardwareReport.cpp。
#include "app/HardwareStatus.hpp"

#include "AppConfig.hpp"
#include "app/BootFaults.hpp"
#include "data/AppData.hpp"

namespace app {

board::Presence cellularPresence(const cellular::LinkSnapshot &link) noexcept
{
    using cellular::Phase;
    switch (link.phase) {
    case Phase::kSimCheck:
    case Phase::kRegister:
    case Phase::kPdpUp:
    case Phase::kReady:
        return board::Presence::kPresent; // 进入这些阶段的前提是 AT 已同步
    case Phase::kPowerFault:
        return board::Presence::kAbsent;
    case Phase::kPowerCycle:
    case Phase::kPowerOn:
    case Phase::kSync:
        // 首次上电需要数秒，未经恢复动作前不能断定无应答。
        return link.recoveryCount > 0U ? board::Presence::kAbsent : board::Presence::kUnknown;
    case Phase::kStandby:
        if (link.standbySampled) {
            return board::Presence::kPresent;
        }
        return link.channelDead ? board::Presence::kAbsent : board::Presence::kUnknown;
    case Phase::kOff:
        break;
    }
    return board::Presence::kUnknown;
}

board::HardwareReport readHardwareReport(const data::DataCenter &data) noexcept
{
    board::Observed observed{};
#if RTK_GNSS_ENABLED
    observed.gnssModel = data.gnssStatus.read().model;
#endif
#if RTK_CELLULAR_ENABLED
    // 启动失败的 4G 不会再发布链路状态，不能按“未开启”上报为正常。
    const bool cellularFailed =
        (data.bootFaults.load(std::memory_order_acquire) & faultBit(BootFault::kCellular)) != 0U;
    observed.cellular =
        cellularFailed ? board::Presence::kAbsent : cellularPresence(data.netStatus.read());
#endif
#if RTK_OLED_ENABLED
    observed.oled =
        data.uiEvents.oledActive() ? board::Presence::kPresent : board::Presence::kAbsent;
#endif
    const auto pn = data.phonePn.read();
    return board::evaluate(board::pn::parse(pn), board::current(), observed,
                           {.cellular = RTK_CELLULAR_ENABLED != 0, .oled = RTK_OLED_ENABLED != 0});
}

} // namespace app
