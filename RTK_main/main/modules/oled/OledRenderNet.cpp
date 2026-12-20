// OLED 网络（4G/NTRIP/MQTT）子页与分级硬直角全屏告警绘制。堆档位：禁止区；不分配堆。
#include "modules/oled/OledRenderCommon.hpp"

namespace app::oled::render {
namespace {

struct AlarmContent {
    const char *title = "ALARM";
    const icons::AlarmBitmap *icon = &icons::kAlarmGeneric;
    std::string_view detail = "--";
};

/**
 * @brief 选取告警标题、图标及内容。
 * @param kind: 告警类型。
 * @param alarm: 告警批次与围栏名称。
 * @retval 当前告警的静态图标与文本视图。
 * @note 纯函数，不分配堆。
 */
[[nodiscard]] AlarmContent alarmContent(AlarmKind kind, const AlarmSnapshot &alarm) noexcept
{
    switch (kind) {
    case AlarmKind::kFenceEnter:
        return {"FENCE ENTER", &icons::kAlarmFenceEnter, viewOf(alarm.fenceEnterName)};
    case AlarmKind::kFenceExit:
        return {"FENCE LEAVE", &icons::kAlarmFenceExit, viewOf(alarm.fenceExitName)};
    case AlarmKind::kPrecisionLost:
        return {"PRECISION LOST", &icons::kAlarmPrecisionLost, "No precise fix"};
    case AlarmKind::kLowBattery:
        return {"LOW BATTERY", &icons::kAlarmLowBattery, "Connect USB"};
    case AlarmKind::kNetwork:
        return {"NETWORK ALERT", &icons::kAlarmGeneric, "Check network"};
    case AlarmKind::kNone:
    default:
        return {};
    }
}

} // namespace

/**
 * @brief 绘制 NET 一级摘要。
 * @param canvas: 目标画布。
 * @param state: 列表滚动和焦点。
 * @param net: 蜂窝和会话状态。
 * @note 仅渲染线程调用。
 */
void renderNetSummary(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept
{
    const char *const cellStatus = cellularIcon(net) == CellularIcon::kSimError
                                       ? net_status::simName(net.sim)
                                       : net_status::phaseName(net.phase);
    // csqBars 返回 0..4，落入 int8_t 范围
    const auto bars = static_cast<int8_t>(csqBars(net.csq));
    const std::array<SubListRow, kSubNetRows> rows{{
        // 行尾已画信号格，行首用 SIM 图标避免两处信号图标重复。
        makeRow(icons::kRowSim7x8.data(), "4G", cellStatus, true, bars),
        makeRow(icons::kRowRf7x8.data(), "NTRIP", net.ntripConnected ? "UP" : "--", true),
        makeRow(icons::kRowServer7x8.data(), "MQTT",
                net.mqttConnected                                   ? "UP"
                : net.mqtt != nullptr && net.mqtt->state != nullptr ? net.mqtt->state
                                                                    : "--",
                true),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 绘制 4G 状态、SIM、承载与恢复信息。
 * @param canvas: 目标画布。
 * @param state: 列表滚动和焦点。
 * @param net: 已掩码的蜂窝只读视图。
 * @note 仅渲染线程调用。
 */
void renderNetCellular(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept
{
    std::array<char, kShortBufBytes> recovery{};
    std::array<char, 4U> csq{};
    OledFmt{csq}.number(net.csq);
    OledFmt{recovery}
        .text("L")
        .number(static_cast<uint32_t>(net.recoveryLevel))
        .text(" / ")
        .number(net.recoveryCount);
    const auto imei = viewOf(net.imei);
    const auto iccid = viewOf(net.maskedIccid);
    const auto ip = net.ip != nullptr ? viewOf(*net.ip) : std::string_view{};
    const std::array<SubListRow, kNetCellularRows> rows{{
        makeRow(icons::kRowRf7x8.data(), "STATE",
                cellularIcon(net) == CellularIcon::kSimError ? net_status::simName(net.sim)
                                                             : net_status::phaseName(net.phase)),
        makeRow(icons::kRowSig7x8.data(), "CSQ", csqBars(net.csq) == 0U ? "--" : viewOf(csq)),
        makeRow(icons::kRowLon7x8.data(), "REG", net_status::regName(net.reg)),
        makeRow(icons::kRowServer7x8.data(), "PDP", net.pdpUp ? "UP" : "DOWN"),
        makeRow(icons::kRowLat7x8.data(), "IP", ip.empty() ? "--" : ip),
        makeRow(icons::kRowSim7x8.data(), "OPER", "--"),
        makeRow(icons::kRowInfo7x8.data(), "IMEI", imei.empty() ? "--" : imei),
        makeRow(icons::kRowSim7x8.data(), "ICCID", iccid.empty() ? "--" : iccid),
        makeRow(icons::kWarn7x8.data(), "RCVR", viewOf(recovery)),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 绘制 NTRIP 会话、主机、挂载点、下行字节与差分龄期。
 * @param canvas: 目标画布。
 * @param state: 列表滚动和焦点。
 * @param net: 蜂窝与 NTRIP 快照。
 * @note 仅渲染线程调用。
 */
void renderNetNtrip(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept
{
    const auto *detail = net.ntrip;
    const auto caster = detail != nullptr ? viewOf(detail->caster) : std::string_view{};
    const auto mount = detail != nullptr ? viewOf(detail->mount) : std::string_view{};
    const bool error = detail != nullptr && detail->ntripState == cellular::NtripState::kError;
    const char *label = error ? "ERR" : "STATE";
    const char *session = detail == nullptr ? "--"
                          : error           ? cellular::ntripErrorName(detail->ntripError)
                                            : cellular::ntripStateName(detail->ntripState);
    const std::array<SubListRow, kNetNtripRows> rows{{
        makeRow(error ? icons::kWarn7x8.data() : icons::kRowRf7x8.data(), label, session),
        makeRow(icons::kRowServer7x8.data(), "HOST", caster.empty() ? "--" : caster),
        makeRow(icons::kRowMount7x8.data(), "MOUNT", mount.empty() ? "--" : mount),
        makeRow(icons::kRowDown7x8.data(), "RX",
                detail != nullptr && detail->bytes[0] != '\0' ? viewOf(detail->bytes) : "--"),
        makeRow(icons::kRowClock7x8.data(), "AGE",
                detail != nullptr && detail->age[0] != '\0' ? viewOf(detail->age) : "--"),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 绘制 MQTT 会话、主机、设备 ID、收发和围栏版本。
 * @param canvas: 目标画布。
 * @param state: 列表滚动和焦点。
 * @param vm: MQTT 快照与设备 SN。
 * @note 仅渲染线程调用。
 */
void renderNetMqtt(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    const auto *detail = vm.net.mqtt;
    const auto sn = viewOf(vm.sn);
    const std::array<SubListRow, kNetMqttRows> rows{{
        makeRow(icons::kRowRf7x8.data(), "STATE",
                detail != nullptr && detail->state != nullptr ? detail->state : "--"),
        makeRow(icons::kRowServer7x8.data(), "HOST",
                detail != nullptr && detail->server[0] != '\0' ? viewOf(detail->server) : "--"),
        makeRow(icons::kRowPeer7x8.data(), "ID", sn.empty() ? "--" : sn),
        makeRow(icons::kRowUp7x8.data(), "TX",
                detail != nullptr && detail->lastTx[0] != '\0' ? viewOf(detail->lastTx) : "--"),
        makeRow(icons::kRowDown7x8.data(), "RX",
                detail != nullptr && detail->lastRx[0] != '\0' ? viewOf(detail->lastRx) : "--"),
        makeRow(icons::kRowFence7x8.data(), "FENCE",
                detail != nullptr && detail->fenceVer[0] != '\0' ? viewOf(detail->fenceVer) : "--"),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 绘制全屏告警（安全红线：硬直角、无 Bayer/抖动、高对比），按严重度分级：
 *        围栏进出 = 全屏反色闪烁（闪烁结束后降为反色顶栏，避免长时间整屏点亮）；
 *        低电 = 3 px 粗框；精度丢失/网络等 = 反色顶栏。
 *        正文为告警图标、详情与单行 `PRESS = ACK`。
 * @param canvas: 目标画布。
 * @param state: 当前告警和闪烁相位。
 * @param alarm: 告警批次与围栏名称。
 * @note 仅渲染线程调用，不分配堆；所有矩形圆角半径均为 0。
 */
void renderAlarm(Canvas &canvas, const UiRenderState &state, const AlarmSnapshot &alarm) noexcept
{
    constexpr int16_t kTitleY = 4;
    constexpr int16_t kTitleBarH = 20;
    constexpr int16_t kRuleY = 21;
    constexpr int16_t kIconX = 8;
    constexpr int16_t kIconY = 27;
    constexpr int16_t kDetailX = 40;
    constexpr int16_t kDetailY = 35;
    constexpr int16_t kDetailW = kCanvasW - kDetailX - 5;
    constexpr int16_t kAckY = 52;
    constexpr int16_t kThickFrame = 3;
    const auto content = alarmContent(state.alarm, alarm);
    const bool fence =
        state.alarm == AlarmKind::kFenceEnter || state.alarm == AlarmKind::kFenceExit;
    const bool lowBattery = state.alarm == AlarmKind::kLowBattery;
    // 闪烁期内亮相强调，暗相退回细框；闪烁结束（稳态）与亮相同样强调，保证确认前始终醒目。
    const bool emphasis = !state.alarmFlashing || state.alarmHighlighted;
    const bool fullInvert = fence && state.alarmFlashing && state.alarmHighlighted;
    const bool titleBar = !lowBattery && emphasis && !fullInvert;
    const bool thickFrame = lowBattery && emphasis;

    if (fullInvert) {
        WouoUI_CanvasDrawRBox(&canvas, 0, 0, kCanvasW, kCanvasH, 0U);
        WouoUI_GraphSetPenColor(0U);
    } else {
        const int16_t frames = thickFrame ? kThickFrame : 1;
        for (int16_t i = 0; i < frames; ++i) {
            WouoUI_CanvasDrawRBoxEmpty(&canvas, i, i, pixels(kCanvasW - (2 * i)),
                                       pixels(kCanvasH - (2 * i)), 0U);
        }
        if (titleBar) {
            WouoUI_CanvasDrawRBox(&canvas, 1, 1, pixels(kCanvasW - 2), kTitleBarH, 0U);
            WouoUI_GraphSetPenColor(0U);
        }
    }
    drawCentered(canvas, kTitleY, Font_8_16, content.title);
    WouoUI_GraphSetPenColor(fullInvert ? 0U : 1U);
    if (!titleBar) {
        const int16_t ruleInset = thickFrame ? kThickFrame : 1;
        WouoUI_CanvasDrawLine_H(&canvas, ruleInset, pixels(kCanvasW - 1 - ruleInset), kRuleY);
    }
    WouoUI_CanvasDrawBMP(&canvas, kIconX, kIconY, icons::kAlarmIconSize, icons::kAlarmIconSize,
                         content.icon->data(), 1U);
    drawMarquee(canvas, {kDetailX, kDetailY, kDetailW, kIcon8H}, Font_6_8,
                content.detail.empty() ? "--" : content.detail, state, MarqueeField::kPrimary,
                TextAlign::kLeft);
    drawCentered(canvas, kAckY, Font_6_8, "PRESS = ACK");
    WouoUI_GraphSetPenColor(1U);
}

} // namespace app::oled::render
