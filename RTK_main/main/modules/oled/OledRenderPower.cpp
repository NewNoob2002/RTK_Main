// OLED 充电待机与关机进度页绘制。堆档位：禁止区；不分配堆。
#include "modules/oled/OledRenderCommon.hpp"

namespace app::oled::render {
namespace {

// 充电待机页像素常量（左侧大号 5 格电池，右侧保持进度环，底部 FW/HW）。
constexpr int16_t kStandbyStatusY = 2;
constexpr int16_t kStandbyVoltX = 30;
constexpr int16_t kStandbyStatusX = 2;
constexpr int16_t kStandbyBatX = 2;
constexpr int16_t kStandbyBatY = 14;
constexpr int16_t kStandbyBatW = 58;
constexpr int16_t kStandbyBatH = 34;
constexpr int16_t kStandbyBatTipX = 60;
constexpr int16_t kStandbyBatTipY = 25;
constexpr int16_t kStandbyBatTipW = 3;
constexpr int16_t kStandbyBatTipH = 12;
constexpr int16_t kStandbySegX0 = 5;
constexpr int16_t kStandbySegStepX = 11; // 格宽 9 + 间隙 2
constexpr int16_t kStandbySegW = 9;
constexpr int16_t kStandbySegY = 18;
constexpr int16_t kStandbySegH = 26;
constexpr int16_t kStandbyRingCx = 98;
constexpr int16_t kStandbyRingCy = 20;
constexpr int16_t kStandbyHintX = 68;
constexpr int16_t kStandbyHintY = 40;
constexpr int16_t kStandbyStartingX = 74;
constexpr int16_t kStandbyFooterLineY = 52;
constexpr int16_t kStandbyFooterTextY = 54;

// 关机页像素常量。
constexpr int16_t kRingCx = 26;
constexpr int16_t kRingCy = 38;
constexpr int16_t kShutPctY = 34;
constexpr int16_t kShutRightX = 50;
constexpr int16_t kShutStageY = 17;
constexpr int16_t kShutBarY = 30;
constexpr int16_t kShutBarW = 74;
constexpr int16_t kShutFillX = 52;
constexpr int16_t kShutFillY = 32;
constexpr uint32_t kShutFillMaxW = 70U;
constexpr int16_t kShutStepsY = 44;
constexpr int16_t kShutPendingDotOffY = 3;

/**
 * @brief 绘制充电待机页左侧大号 5 格电池（充电时格数循环填充，充满常亮，低电闪烁）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @note 仅 renderChargeStandby 调用，不分配堆。
 */
void drawStandbyBattery(Canvas &canvas, const UiRenderState &state) noexcept
{
    WouoUI_CanvasDrawRBoxEmpty(&canvas, kStandbyBatX, kStandbyBatY, kStandbyBatW, kStandbyBatH, 2U);
    WouoUI_CanvasDrawRBox(&canvas, kStandbyBatTipX, kStandbyBatTipY, kStandbyBatTipW,
                          kStandbyBatTipH, 0U);
    const uint8_t lit = visibleBars(state.batBars);
    for (uint8_t i = 0U; i < lit; ++i) {
        WouoUI_CanvasDrawRBox(&canvas, pixels(kStandbySegX0 + (i * kStandbySegStepX)), kStandbySegY,
                              kStandbySegW, kStandbySegH, 1U);
    }
}

/**
 * @brief 绘制关机收尾三个小图标勾选里程碑（保存 / 射频 / 外设断电）
 * @param canvas: 目标画布
 * @param vm: 视图数据
 * @note 仅 renderShutdown 调用。
 */
void drawShutdownMilestones(Canvas &canvas, const ViewModel &vm) noexcept
{
    const bool saveOk =
        (vm.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kSaveFlushed)) != 0U;
    const bool saveDeg =
        (vm.shutdownDegradedMask &
         board::shutdownDegradedBit(board::ShutdownDegradedBit::kSaveTimeout)) != 0U;
    const bool rfOk = (vm.shutdownDoneMask &
                       board::shutdownDoneBit(board::ShutdownDoneBit::kRadioQuiesced)) != 0U;
    const bool rfDeg =
        (vm.shutdownDegradedMask &
         board::shutdownDegradedBit(board::ShutdownDegradedBit::kRadioTimeout)) != 0U;
    const bool safeOk = (vm.shutdownDoneMask &
                         board::shutdownDoneBit(board::ShutdownDoneBit::kPeripheralsSafe)) != 0U;
    const bool safeDeg =
        (vm.shutdownDegradedMask &
         board::shutdownDegradedBit(board::ShutdownDegradedBit::kPeripheralsFailed)) != 0U;
    const bool cutOk =
        (vm.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kCutPower)) != 0U;

    struct Milestone {
        const uint8_t *icon;
        bool ok;
        bool deg;
    };
    const std::array<Milestone, 3U> items{{
        {icons::kRowSave7x8.data(), saveOk, saveDeg},
        {icons::kRowRf7x8.data(), rfOk, rfDeg},
        {icons::kRowPwr7x8.data(), safeOk && cutOk && !safeDeg, safeDeg},
    }};
    constexpr int16_t kStepW = 26;
    for (size_t i = 0U; i < items.size(); ++i) {
        const auto bx = pixels(kShutRightX + (pixels(i) * kStepW));
        WouoUI_CanvasDrawBMP(&canvas, bx, kShutStepsY, kIcon7W, kIcon8H, items[i].icon, 1U);
        const auto markX = pixels(bx + 9);
        if (items[i].deg) {
            WouoUI_CanvasDrawBMP(&canvas, markX, kShutStepsY, kIcon7W, kIcon8H,
                                 icons::kCross7x8.data(), 1U);
        } else if (items[i].ok) {
            WouoUI_CanvasDrawBMP(&canvas, markX, kShutStepsY, kIcon7W, kIcon8H,
                                 icons::kCheck7x8.data(), 1U);
        } else {
            WouoUI_CanvasDrawRBox(&canvas, pixels(markX + 2),
                                  pixels(kShutStepsY + kShutPendingDotOffY), 2, 2, 0U);
        }
    }
}

} // namespace

/**
 * @brief 渲染重做后的充电待机页（左侧大号 5 格电池图标+状态/电压，右侧保持环+HOLD 2s ON，底行 FW/HW）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 充电中动画 <= 2 fps，充满停止保持 0 写入。
 */
void renderChargeStandby(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    const char *statusWord = isEffectiveCharging(vm)
                                 ? "CHG"
                                 : (vm.chargeFull ? "FULL" : (vm.usbPresent ? "USB" : "BAT"));
    drawText(canvas, kStandbyStatusX, kStandbyStatusY, Font_6_8, statusWord);
    if (vm.batteryMv > 0U) {
        std::array<char, kShortBufBytes> voltBuf{};
        formatBatteryVoltage(vm.batteryMv, voltBuf);
        drawText(canvas, kStandbyVoltX, kStandbyStatusY, Font_6_8, viewOf(voltBuf));
    }

    drawStandbyBattery(canvas, state);

    // 右侧电源图标 + 保持开机实时进度环 + HOLD 2s ON。
    drawProgressRing(canvas, kStandbyRingCx, kStandbyRingCy, state.standbyRingQ10);
    WouoUI_CanvasDrawBMP(&canvas, pixels(kStandbyRingCx - 8), pixels(kStandbyRingCy - 8),
                         kDockIconSize, kDockIconSize, icons::kDockPwr16x16.data(), 1U);
    if (vm.keyHold.standbyConfirm || (state.rebootBanner == RebootBanner::kStarting)) {
        drawText(canvas, kStandbyStartingX, kStandbyHintY, Font_6_8, "STARTING");
    } else {
        drawText(canvas, kStandbyHintX, kStandbyHintY, Font_6_8, "HOLD 2s ON");
    }

    // 底部一行 FW / HW。
    WouoUI_CanvasDrawLine_H(&canvas, 0, pixels(kCanvasW - 1), kStandbyFooterLineY);
    std::array<char, kFwVerBufBytes + kHwVerBufBytes + 8U> footer{};
    const std::string_view fw = viewOf(vm.fwVer);
    const std::string_view hw = viewOf(vm.hwVer);
    OledFmt{footer}
        .text("FW ")
        .text(fw.empty() ? "--" : fw)
        .text("  HW ")
        .text(hw.empty() ? "--" : hw);
    drawMarquee(canvas, {0, kStandbyFooterTextY, kCanvasW, kIcon8H}, Font_6_8, viewOf(footer),
                state, MarqueeField::kPrimary, TextAlign::kCenter);
}

/**
 * @brief 渲染关机页（首行原因 + 终态，左侧进度环，右侧阶段名、进度条与三图标勾选里程碑）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 不分配堆，无浮点。
 */
void renderShutdown(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    const bool usbFinal =
        (vm.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady)) != 0U;
    const bool batteryFinal =
        (vm.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kBatteryOffReady)) !=
        0U;
    const char *const reasonStr = shutdownReasonText(vm.shutdownReason);
    const char *const rightTag = usbFinal ? "RESTART" : (batteryFinal ? "POWER OFF" : "SHUTDOWN");
    if (vm.shutdownReason == board::ShutdownReason::kNone) {
        drawCentered(canvas, kHeaderTextY, Font_6_8, rightTag);
    } else {
        drawText(canvas, 1, kHeaderTextY, Font_6_8, reasonStr);
        const uint16_t rw = WouoUI_GetStrWidth(rightTag, Font_6_8);
        const int16_t rx = (rw < kWidth) ? pixels(kWidth - 1 - rw) : int16_t{0};
        drawText(canvas, rx, kHeaderTextY, Font_6_8, rightTag);
    }
    WouoUI_CanvasDrawLine_H(&canvas, 0, pixels(kCanvasW - 1), kHeaderLineY);

    const uint8_t pct = std::min(state.shutdownPct, kMaxPercent);
    const uint16_t ringQ10 =
        // pct <= 100，缩放后不超过 kEaseScale（1024），窄化到 uint16_t 安全。
        static_cast<uint16_t>((static_cast<uint32_t>(pct) * kEaseScale) / kMaxPercent);
    drawProgressRing(canvas, kRingCx, kRingCy, ringQ10);

    std::array<char, 8U> pctBuf{};
    OledFmt{pctBuf}.number(pct).text("%");
    const uint16_t pw = WouoUI_GetStrWidth(pctBuf.data(), Font_6_8);
    const int16_t pctX = pixels(kRingCx - pixels(pw / 2U));
    drawText(canvas, pctX, kShutPctY, Font_6_8, viewOf(pctBuf));

    drawText(canvas, kShutRightX, kShutStageY, Font_6_8,
             shutdownStageText(vm.shutdownStage, vm.shutdownDoneMask, vm.shutdownDegradedMask,
                               vm.radioMode));
    WouoUI_CanvasDrawRBoxEmpty(&canvas, kShutRightX, kShutBarY, kShutBarW, 8, 2U);
    const auto barW = pixels((static_cast<uint32_t>(pct) * kShutFillMaxW) / kMaxPercent);
    if (barW > 0) {
        WouoUI_CanvasDrawRBox(&canvas, kShutFillX, kShutFillY, barW, 4, 0U);
    }

    drawShutdownMilestones(canvas, vm);
}

} // namespace app::oled::render
