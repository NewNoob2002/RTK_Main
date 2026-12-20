// OLED 弹窗、重启提示、长按浮层与 OTA 全屏页绘制。堆档位：禁止区；不分配堆。
#include "modules/oled/OledRenderCommon.hpp"

namespace app::oled::render {
namespace {

constexpr int16_t kModalMarqueeInsetX = 10; // px，弹窗内跑马灯左右缩进（避开弹窗边框）
constexpr uint8_t kProgressBarRadius = 3U;  // px，长按/OTA 进度条外框圆角

// 弹窗：外圈 1 px 纯黑呼吸缝 + 1 px 圆角线框，浮在 25% Bayer 遮罩的底层页面之上。
constexpr int16_t kModalBoxX = 6;
constexpr int16_t kModalBoxY = 4;
constexpr int16_t kModalBoxW = 116;
constexpr int16_t kModalBoxH = 56;
constexpr uint8_t kModalGapR = 4U;
constexpr int16_t kWifiModalTitleY = 13;
constexpr int16_t kWifiModalWarningY = 26;
constexpr int16_t kPairModalTitleY = 7;
constexpr int16_t kPairModalPeerY = 16;
constexpr int16_t kPairModalNumberY = 24;
constexpr int16_t kPwrModalTitleY = 12;
constexpr int16_t kRebootIconY = 8;
constexpr int16_t kRebootTitleY = 30;
constexpr int16_t kRebootSubY = 46;
constexpr int16_t kPwrModalLabelX = 12;
constexpr int16_t kPwrModalTimerY = 32; // 倒计时占满第 4 页（y 32–39），只脏 1 页
constexpr int16_t kPwrModalLineX = 34;
constexpr int16_t kPwrModalLineY = 36;
constexpr int16_t kPwrModalLineW = 76;
constexpr int16_t kPwrModalTextOffX = 11;
constexpr size_t kModalInsideX = static_cast<size_t>(kModalBoxX + 1);
constexpr size_t kModalInsideEnd = static_cast<size_t>(kModalBoxX + kModalBoxW - 1);
constexpr int16_t kModalButtonX = 12;
constexpr int16_t kModalButtonY = 43;
constexpr int16_t kModalButtonW = 48;
constexpr int16_t kModalButtonH = 11;
constexpr int16_t kModalSingleButtonW = 70; // 单选项按钮宽度，容纳 "POWER OFF"（9 字 × 6 px）
constexpr int16_t kModalSingleButtonX = (kCanvasW - kModalSingleButtonW) / 2;
constexpr int16_t kModalButtonLabelY = kModalButtonY + 2;
constexpr size_t kModalButtonPageA = 5U; // 按钮 y 43–53 跨第 5、6 页
constexpr size_t kModalButtonPageB = 6U;
constexpr size_t kModalTimerPage = 4U;
constexpr int16_t kHoldBoxY = 10;
constexpr int16_t kHoldBoxW = 116;
constexpr int16_t kHoldBoxH = 44;
constexpr int16_t kHoldCollapseMinW = 24;
constexpr int16_t kHoldContentMinH = 28;
constexpr int16_t kHoldTitleY = 5;
constexpr int16_t kHoldIconY = 17;
constexpr int16_t kHoldHintY = 34;

/**
 * @brief 绘制蓝牙配对标题、设备与数字校验码。
 * @param canvas: 目标画布。
 * @param pair: 当前配对快照。
 * @param state: 帧时刻及滚动状态。
 */
void drawPairPrompt(Canvas &canvas, const OledPairingStatus &pair,
                    const UiRenderState &state) noexcept
{
    drawCentered(canvas, kPairModalTitleY, Font_6_8, "PAIR REQUEST");
    std::array<char, kShortBufBytes> peer{};
    OledFmt{peer}
        .hex(static_cast<unsigned>(pair.suffix[0]))
        .text(":")
        .hex(static_cast<unsigned>(pair.suffix[1]))
        .text(":")
        .hex(static_cast<unsigned>(pair.suffix[2]));
    drawMarquee(
        canvas,
        {kModalMarqueeInsetX, kPairModalPeerY, kCanvasW - (2 * kModalMarqueeInsetX), kIcon8H},
        Font_6_8, pair.name[0] != '\0' ? viewOf(pair.name) : viewOf(peer), state,
        MarqueeField::kPrimary, TextAlign::kCenter);
    if (pair.hasNumber) {
        constexpr size_t kPairNumberDigits = 6U;
        OledFmt{peer}.number(pair.number, kPairNumberDigits);
        drawCentered(canvas, kPairModalNumberY, Font_8_16, viewOf(peer));
    }
}

/**
 * @brief 画出弹窗黑缝、圆角线框和提示文字。
 * @param canvas: 目标画布。
 * @param state: 弹窗类型及滚动状态。
 * @param pair: 配对信息，用于配对类型。
 * @note 先以 1 px 纯黑呼吸缝（圆角实心黑）与 Bayer 底层隔开，再画 1 px 线框。
 */
void drawModalPrompt(Canvas &canvas, const UiRenderState &state,
                     const OledPairingStatus &pair) noexcept
{
    WouoUI_GraphSetPenColor(0U);
    WouoUI_CanvasDrawRBox(&canvas, pixels(kModalBoxX - 1), pixels(kModalBoxY - 1),
                          pixels(kModalBoxW + 2), pixels(kModalBoxH + 2), kModalGapR);
    WouoUI_GraphSetPenColor(1U);
    WouoUI_CanvasDrawRBoxEmpty(&canvas, kModalBoxX, kModalBoxY, kModalBoxW, kModalBoxH,
                               kModalCornerR);
    switch (state.modal) {
    case UiModal::kPowerOffConfirm: {
        constexpr int16_t kTitleGroupW = 7 + 4 + 60; // icon 7 + gap 4 + 10 chars * 6
        const int16_t gx = pixels((kCanvasW - kTitleGroupW) / 2);
        WouoUI_CanvasDrawBMP(&canvas, gx, kPwrModalTitleY, kIcon7W, kIcon8H,
                             icons::kRowPwr7x8.data(), 1U);
        drawText(canvas, pixels(gx + kPwrModalTextOffX), kPwrModalTitleY, Font_6_8, "POWER OFF?");
        break;
    }
    case UiModal::kWifiConfirm:
        drawCentered(canvas, kWifiModalTitleY, Font_6_8, "SWITCH TO WIFI?");
        drawMarquee(canvas,
                    {kModalMarqueeInsetX, kWifiModalWarningY, kCanvasW - (2 * kModalMarqueeInsetX),
                     kIcon8H},
                    Font_6_8, "BT WILL DISCONNECT", state, MarqueeField::kPrimary,
                    TextAlign::kCenter);
        break;
    case UiModal::kPair:
        drawPairPrompt(canvas, pair, state);
        break;
    case UiModal::kNone:
    default:
        break;
    }
}

/**
 * @brief 清空一个弹窗动态页内线框以内的列，保留线框、黑缝与 Bayer 底层。
 * @param page: 128 列页缓冲。
 */
void clearModalInterior(std::span<uint8_t, kWidth> page) noexcept
{
    for (auto &byte : page.subspan(kModalInsideX, kModalInsideEnd - kModalInsideX)) {
        byte = 0U;
    }
}

/**
 * @brief 在选项区画出按钮：选中项为实心反色胶囊，未选中项为 1 px 线框。
 *        关机弹窗为单个固定的实心确认项，其余为两项，胶囊随弹簧焦点平移。
 * @param canvas: 目标画布。
 * @param state: 弹窗类型、焦点像素与挤压量。
 */
void drawModalChoices(Canvas &canvas, const UiRenderState &state) noexcept
{
    if (state.modal == UiModal::kPowerOffConfirm) {
        // OL7：只有一个居中的确认项，胶囊固定不动。
        Canvas single = canvas;
        single.start_x = kModalSingleButtonX;
        single.w = kModalSingleButtonW;
        WouoUI_CanvasDrawRBox(&canvas, kModalSingleButtonX, kModalButtonY, kModalSingleButtonW,
                              kModalButtonH, kModalCornerR);
        WouoUI_GraphSetPenColor(0U);
        drawCentered(single, kModalButtonLabelY, Font_6_8, "POWER OFF");
        WouoUI_GraphSetPenColor(1U);
        return;
    }
    const bool pairing = state.modal == UiModal::kPair;
    const std::array<const char *, 2U> labels{pairing ? "Reject" : "Cancel",
                                              pairing ? "Accept" : "OK"};
    for (int16_t i = 0; i < 2; ++i) {
        WouoUI_CanvasDrawRBoxEmpty(&canvas, pixels(kModalButtonX + (i * kModalOptionStepX)),
                                   kModalButtonY, kModalButtonW, kModalButtonH, kModalCornerR);
    }
    const int16_t inset = state.squishInset;
    const int16_t focusX = pixels(kModalButtonX + state.modalFocusX);
    WouoUI_CanvasDrawRBox(&canvas, pixels(focusX + inset), pixels(kModalButtonY + inset),
                          pixels(kModalButtonW - (2 * inset)), pixels(kModalButtonH - (2 * inset)),
                          kModalCornerR);
    for (int16_t i = 0; i < 2; ++i) {
        Canvas label = canvas;
        label.start_x = pixels(kModalButtonX + (i * kModalOptionStepX));
        label.w = kModalButtonW;
        const int16_t center = pixels(label.start_x + (kModalButtonW / 2));
        const bool covered = center >= focusX && center < (focusX + kModalButtonW);
        WouoUI_GraphSetPenColor(covered ? 0U : 1U);
        drawCentered(label, kModalButtonLabelY, Font_6_8, labels[static_cast<size_t>(i)]);
    }
    WouoUI_GraphSetPenColor(1U);
}

/**
 * @brief 绘制关机确认剩余时间：秒数 + 1 px 倒计时细线（已走过部分留虚点轨道）。
 * @param canvas: 目标画布。
 * @param remainMs: 关机确认剩余时间。
 * @note 全部落在第 4 页（y 32–39），每帧最多只脏这一页。
 */
void drawPowerConfirmTimer(Canvas &canvas, uint32_t remainMs) noexcept
{
    const uint32_t rem = std::min(remainMs, kPowerOffConfirmMs);
    std::array<char, kShortBufBytes> label{};
    const uint32_t seconds = (rem + kMsPerSec - 1U) / kMsPerSec;
    OledFmt{label}.number(seconds).text("s");
    drawText(canvas, kPwrModalLabelX, kPwrModalTimerY, Font_6_8, viewOf(label));
    for (int16_t x = 0; x < kPwrModalLineW; x = pixels(x + 2)) {
        WouoUI_CanvasDrawPoint(&canvas, pixels(kPwrModalLineX + x), kPwrModalLineY);
    }
    const auto fillW = pixels(rem * kPwrModalLineW / kPowerOffConfirmMs);
    if (fillW > 0) {
        WouoUI_CanvasDrawLine_H(&canvas, kPwrModalLineX, pixels(kPwrModalLineX + fillW - 1),
                                kPwrModalLineY);
    }
}

/**
 * @brief 判断配对弹窗标题区是否需要重绘。
 * @param a: 上次渲染的配对快照。
 * @param b: 当前配对快照。
 * @retval true 显示所需字段相同。
 */
[[nodiscard]] bool samePairPrompt(const OledPairingStatus &a, const OledPairingStatus &b) noexcept
{
    return a.id == b.id && a.name == b.name && a.suffix == b.suffix && a.hasNumber == b.hasNumber &&
           a.number == b.number;
}

/**
 * @brief 画弹窗底层：静态渲染当前页面并盖 25% Bayer 遮罩。
 * @param canvas: 全屏画布。
 * @param state: 渲染状态；底层不带过渡、跑马灯与挤压反馈，保证帧间确定。
 * @param vm: 视图数据。
 * @param fb: 唯一帧缓冲。
 */
void drawModalBackdrop(Canvas &canvas, const UiRenderState &state, const ViewModel &vm,
                       ScreenBuff &fb) noexcept
{
    UiRenderState bg = state;
    bg.modal = UiModal::kNone;
    bg.marquee = nullptr;
    bg.transition = nullptr;
    bg.squishInset = 0;
    bg.holdOverlayVisible = false;
    static_cast<void>(renderBaseUi(canvas, bg, vm, fb));
    applyBayer25(fb);
}

/**
 * @brief 将 OTA 失败原因映射到一行 OLED 文本。
 * @param code: OTA 结果
 * @retval 固定短词
 * @note 纯函数。
 */
[[nodiscard]] const char *otaFailureText(ota::ResultCode code) noexcept
{
    using ota::ResultCode;
    switch (code) {
    case ResultCode::kBusy:
        return "BUSY";
    case ResultCode::kState:
        return "SLOT NOT READY";
    case ResultCode::kLength:
        return "BAD LENGTH";
    case ResultCode::kTooLarge:
        return "IMAGE TOO LARGE";
    case ResultCode::kBadImage:
        return "BAD IMAGE";
    case ResultCode::kValidate:
        return "INVALID IMAGE";
    case ResultCode::kTimeout:
        return "TIMEOUT";
    case ResultCode::kFlash:
        return "FLASH ERROR";
    case ResultCode::kAborted:
        return "INTERRUPTED";
    case ResultCode::kOk:
    default:
        return "UNKNOWN";
    }
}

/**
 * @brief 画 OTA 静态警示条：实心反色条 + `DO NOT POWER OFF` 黑字。
 * @param canvas: 目标画布。
 * @param y: 文字顶边，条带上下各留 2 px。
 * @note 不分配堆。
 */
void drawOtaWarning(Canvas &canvas, int16_t y) noexcept
{
    constexpr std::string_view kWarning = "DO NOT POWER OFF";
    constexpr int16_t kStripW = 102;
    constexpr int16_t kStripH = 12;
    WouoUI_CanvasDrawRBox(&canvas, pixels((kCanvasW - kStripW) / 2), pixels(y - 2), kStripW,
                          kStripH, 2U);
    WouoUI_GraphSetPenColor(0U);
    drawCentered(canvas, y, Font_6_8, kWarning);
    WouoUI_GraphSetPenColor(1U);
}

} // namespace

/**
 * @brief 对整帧做 25% Bayer 遮罩：2×2 有序抖动，每个单元熄灭 1 点（奇数列的奇数行）。
 * @param fb: 已绘制底层页面的帧缓冲。
 * @note 仅弹窗底层使用；告警页严禁调用（ADR-0020 §5.3 安全红线）。
 */
void applyBayer25(ScreenBuff &fb) noexcept
{
    constexpr uint8_t kKeepEvenRows = 0x55U;
    for (auto &page : fb) {
        for (size_t x = 1U; x < kWidth; x += 2U) {
            page[x] &= kKeepEvenRows;
        }
    }
}

/**
 * @brief 复用弹窗静态区，仅重绘变化的选项页与关机倒计时页。
 * @param canvas: 目标画布。
 * @param state: 渲染状态。
 * @param vm: 视图数据（配对快照、底层页面）。
 * @param fb: 唯一帧缓冲，缓存对应此帧。
 * @param previous: 同一缓冲的弹窗缓存，可为空。
 */
void renderModal(Canvas &canvas, const UiRenderState &state, const ViewModel &vm, ScreenBuff &fb,
                 ModalFrame *previous) noexcept
{
    const OledPairingStatus &pair = vm.pairing;
    const bool scrollingPair =
        state.modal == UiModal::kPair && viewOf(pair.name).size() * Font_6_8.Width > kWidth - 20U;
    const bool reuse = !scrollingPair && previous != nullptr && previous->modal == state.modal &&
                       (state.modal != UiModal::kPair || samePairPrompt(previous->pairing, pair));
    if (reuse) {
        clearModalInterior(fb[kModalButtonPageA]);
        clearModalInterior(fb[kModalButtonPageB]);
    } else {
        drawModalBackdrop(canvas, state, vm, fb);
        drawModalPrompt(canvas, state, pair);
    }
    if (state.modal == UiModal::kPowerOffConfirm) {
        clearModalInterior(fb[kModalTimerPage]);
        drawPowerConfirmTimer(canvas, state.powerOffRemainMs);
    }
    drawModalChoices(canvas, state);
    if (previous != nullptr) {
        previous->modal = state.modal;
        if (state.modal == UiModal::kPair) {
            previous->pairing = pair;
        }
    }
}

/**
 * @brief 渲染软件重启/射频切换过渡提示帧（重启前刷出并静默 I2C，避免中断事务）
 * @param canvas: 目标画布
 * @param banner: 过渡提示类型
 * @note 不分配堆。
 */
void renderRebootBanner(Canvas &canvas, RebootBanner banner) noexcept
{
    WouoUI_CanvasDrawRBoxEmpty(&canvas, 1, 1, pixels(kCanvasW - 2), pixels(kCanvasH - 2),
                               kModalCornerR);
    const uint8_t *icon = icons::kDockPwr16x16.data();
    const char *title = "REBOOTING...";
    switch (banner) {
    case RebootBanner::kSwitchingWifi:
        icon = icons::kCardWifi16x16.data();
        title = "SWITCHING WI-FI";
        break;
    case RebootBanner::kSwitchingBt:
        icon = icons::kCardBt16x16.data();
        title = "SWITCHING BT";
        break;
    case RebootBanner::kStarting:
        icon = icons::kDockPwr16x16.data();
        title = "STARTING...";
        break;
    case RebootBanner::kRebooting:
    case RebootBanner::kKeepFrame:
    case RebootBanner::kNone:
    default:
        break;
    }
    WouoUI_CanvasDrawBMP(&canvas, pixels((kCanvasW - kDockIconSize) / 2), kRebootIconY,
                         kDockIconSize, kDockIconSize, icon, 1U);
    drawCentered(canvas, kRebootTitleY, Font_6_8, title);
    drawCentered(canvas, kRebootSubY, Font_6_8, "PLEASE WAIT");
}

/**
 * @brief 在当前页面上方叠加长按关机进度浮层（600..2500 ms 线性填充，松开 150 ms 收缩收起）
 * @param state: 渲染状态
 * @note 仅 renderUi 调用，不分配堆。
 */
void renderHoldOverlay(const UiRenderState &state) noexcept
{
    int16_t h = kHoldBoxH;
    int16_t w = kHoldBoxW;
    if (state.holdOverlayCollapsing) {
        h = lerpFixed(kHoldBoxH, 4, state.holdCollapseQ10);
        w = lerpFixed(kHoldBoxW, kHoldCollapseMinW, state.holdCollapseQ10);
    }
    const int16_t x = pixels((kCanvasW - w) / 2);
    const int16_t y = pixels(kHoldBoxY + ((kHoldBoxH - h) / 2));

    Canvas full{.start_x = 0, .start_y = 0, .w = kCanvasW, .h = kCanvasH};
    WouoUI_GraphSetPenColor(0U);
    WouoUI_CanvasDrawRBox(&full, x, y, w, h, kModalCornerR);
    WouoUI_GraphSetPenColor(1U);
    WouoUI_CanvasDrawRBoxEmpty(&full, x, y, w, h, kModalCornerR);

    if (h < kHoldContentMinH) {
        return;
    }
    Canvas box{.start_x = x, .start_y = y, .w = w, .h = h};
    drawCentered(box, kHoldTitleY, Font_6_8, "HOLD TO POWER OFF");
    WouoUI_CanvasDrawBMP(&box, 8, kHoldIconY, kDockIconSize, kDockIconSize,
                         icons::kDockPwr16x16.data(), 1U);
    // 8 px 圆角胶囊进度条：外轮廓 r=3，内部 4 px 填充 r=1，与图标垂直居中。
    constexpr int16_t kBarX = 30;
    constexpr int16_t kBarY = kHoldIconY + 4;
    constexpr int16_t kBarW = 78;
    constexpr int16_t kBarH = 8;
    WouoUI_CanvasDrawRBoxEmpty(&box, kBarX, kBarY, kBarW, kBarH, kProgressBarRadius);
    const auto fillW =
        pixels((static_cast<uint32_t>(std::min(state.holdProgressQ10, kEaseScale)) * (kBarW - 4)) /
               kEaseScale);
    if (fillW > 0) {
        WouoUI_CanvasDrawRBox(&box, pixels(kBarX + 2), pixels(kBarY + 2), fillW, 4, 1U);
    }
    drawCentered(box, kHoldHintY, Font_6_8, "RELEASE = CANCEL");
}

/**
 * @brief 绘制 OTA 接收、校验、成功或失败全屏页。
 * @param canvas: 目标画布
 * @param progress: httpd 发布的进度快照
 * @note OLED 渲染任务或主机模拟器调用，不分配堆。进度为 8 px 圆角胶囊条，静态警示为反色条。
 */
void renderOta(Canvas &canvas, const ota::Progress &progress) noexcept
{
    using ota::OtaPhase;
    constexpr int16_t kResultTitleY = 13;
    constexpr int16_t kResultBodyY = 38;
    if (progress.phase == OtaPhase::kSuccess) {
        drawCentered(canvas, kResultTitleY, Font_8_16, "OTA OK");
        drawCentered(canvas, kResultBodyY, Font_6_8, "REBOOTING...");
        return;
    }
    if (progress.phase == OtaPhase::kFailed) {
        drawCentered(canvas, kResultTitleY, Font_8_16, "OTA FAILED");
        drawCentered(canvas, kResultBodyY, Font_6_8, otaFailureText(progress.code));
        return;
    }
    if (progress.phase == OtaPhase::kVerifying) {
        constexpr int16_t kVerifyTitleY = 15;
        constexpr int16_t kVerifyWarningY = 45;
        drawCentered(canvas, kVerifyTitleY, Font_8_16, "VERIFYING");
        drawOtaWarning(canvas, kVerifyWarningY);
        return;
    }
    constexpr int16_t kReceiveTitleY = 3;
    constexpr int16_t kReceiveNumbersY = 36;
    constexpr int16_t kReceiveWarningY = 51;
    constexpr Rect kBar{9, 23, 110, 8};
    constexpr int16_t kBarPadding = 2;
    constexpr uint32_t kBytesPerKb = 1024U;
    const auto pct = progress.percent();
    drawCentered(canvas, kReceiveTitleY, Font_8_16, "OTA UPDATING");
    WouoUI_CanvasDrawRBoxEmpty(&canvas, kBar.x, kBar.y, kBar.w, kBar.h, kProgressBarRadius);
    const auto fill = pixels(pct * (kBar.w - 2 * kBarPadding) / kMaxPercent);
    if (fill > 0) {
        WouoUI_CanvasDrawRBox(&canvas, kBar.x + kBarPadding, kBar.y + kBarPadding, fill,
                              kBar.h - 2 * kBarPadding, 1U);
    }
    constexpr size_t kProgressTextBytes = 32U;
    std::array<char, kProgressTextBytes> text{};
    OledFmt{text}
        .number(pct)
        .text("%  ")
        .number(progress.receivedBytes / kBytesPerKb)
        .text("/")
        .number(progress.totalBytes / kBytesPerKb)
        .text(" KB");
    drawCentered(canvas, kReceiveNumbersY, Font_6_8, viewOf(text));
    drawOtaWarning(canvas, kReceiveWarningY);
}

} // namespace app::oled::render
