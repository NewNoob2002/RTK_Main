// OLED 开机自检页与主表盘绘制。堆档位：禁止区；不分配堆。
#include "modules/oled/OledRenderCommon.hpp"

namespace app::oled::render {
namespace {

// 开机自检页像素常量。
constexpr uint8_t kBootCapsuleR = 3U;
constexpr int16_t kLogoTitleY = 12;
constexpr int16_t kLogoLineX0 = 18;
constexpr int16_t kLogoLineInset = 19;
constexpr int16_t kLogoLineY = 38;
constexpr int16_t kLogoFwY = 43;
constexpr int16_t kCheckFracX = 106;
constexpr int16_t kCheckRowStartY = 13;
constexpr int16_t kCheckRowStepY = 10;
constexpr size_t kCheckVisibleRows = 4U;
constexpr int16_t kCheckLabelX = 4;
constexpr int16_t kCheckGnssInfoX = 44;
constexpr int16_t kCheckFailX = 82;
constexpr int16_t kCheckWaitX = 94;
constexpr int16_t kCheckIconX = 116;
constexpr int16_t kCheckSpinX = 117;
constexpr int16_t kCheckScrollX = 126;
constexpr int16_t kCheckScrollY0 = 13;
constexpr int16_t kCheckScrollH = 38;
constexpr int16_t kCheckScrollThumbH = 30;
constexpr int16_t kCheckScrollShiftPx = 8;
constexpr int16_t kCheckBarY = 55;
constexpr int16_t kCheckBarW = 124;
constexpr int16_t kCheckBarH = 7;
constexpr int16_t kCheckBarFillY = 57;
constexpr int16_t kCheckBarFillH = 3;
constexpr uint32_t kCheckBarFillMaxW = 120U;
constexpr uint32_t kSpinStepMs = 100U;
constexpr size_t kCheckIdxGnss = 4U;
constexpr size_t kGnssTagBufBytes = kGnssFwBufBytes + 16U;
constexpr size_t kWaitBufBytes = 12U;

// 表盘中部与 Dock 像素常量。
constexpr int16_t kDialHeroX = 2;
constexpr int16_t kDialHeroY = 12;
constexpr int16_t kDialHeroW = 60;
constexpr int16_t kDialHeroH = 24;
constexpr int16_t kDialInfoMinX = 62;
constexpr int16_t kDialRightEdgeX = kCanvasW - 2; // 右侧留 2 px 边距，与左侧 kDialHeroX 对称
constexpr int16_t kDialInfoTopY = 11;             // Font_8_16 大字水平精度：11–26
constexpr int16_t kDialInfoBigH = 16;
constexpr int16_t kDialInfoBotY = 27; // Font_6_8 卫星数与差分龄期：27–34，避让 Dock 胶囊（y=36）
constexpr int16_t kDockPillY = 36;
constexpr int16_t kDockPillH = 9;
constexpr int16_t kDockLabelY = 37;
constexpr int16_t kDockIconY = 47;
constexpr int16_t kDockBracketLen = 4; // 四角取景框每条边臂长（px）

/**
 * @brief 绘制开机/自检页底部胶囊进度条（轮廓 124×7 圆角 + 内部 3 px 圆角填充）。
 * @param canvas: 目标画布
 * @param fillW: 填充宽度（0..kCheckBarFillMaxW）
 * @note 仅开机页调用，不分配堆。
 */
void drawBootCapsule(Canvas &canvas, int16_t fillW) noexcept
{
    WouoUI_CanvasDrawRBoxEmpty(&canvas, 2, kCheckBarY, kCheckBarW, kCheckBarH, kBootCapsuleR);
    if (fillW > 0) {
        WouoUI_CanvasDrawRBox(&canvas, 4, kCheckBarFillY, fillW, kCheckBarFillH, 1U);
    }
}

/**
 * @brief 渲染开机字标展开帧：去外框，产品字标 + 下划线 + 固件版本逐列展开，底部胶囊进度条先画空轨
 * @param canvas: 目标画布
 * @param sm: 自检状态机（可为 nullptr）
 * @param nowMs: 当前单调时间（ms）
 * @param vm: 视图数据
 * @note 仅 renderSystemCheck 调用。
 */
void renderSystemCheckLogo(const Canvas &canvas, const SystemCheckSm *sm, uint32_t nowMs,
                           const ViewModel &vm) noexcept
{
    const uint16_t reveal = (sm != nullptr) ? sm->logoRevealQ10(nowMs) : kEaseScale;
    const int16_t revealW = lerpFixed(0, kCanvasW, reveal);
    Canvas logoClip{
        .start_x = canvas.start_x,
        .start_y = canvas.start_y,
        .w = revealW,
        .h = canvas.h,
    };
    const std::string_view prod = viewOf(vm.product);
    const std::string_view fw = viewOf(vm.fwVer);
    drawCentered(logoClip, kLogoTitleY, Font_12_24, prod.empty() ? "RTK" : prod);
    WouoUI_CanvasDrawLine_H(&logoClip, kLogoLineX0, pixels(kCanvasW - kLogoLineInset), kLogoLineY);
    drawCentered(logoClip, kLogoFwY, Font_6_8, fw.empty() ? "BOOTING" : fw);
    Canvas full = canvas;
    drawBootCapsule(full, 0);
}

/**
 * @brief 渲染自检列表单行（名称、GNSS 型号/固件、逐项打勾展开动画或 Pending 旋转动画）
 * @param canvas: 目标画布
 * @param idx: 自检项下标（0..4）
 * @param rowY: 本行顶边像素 Y 坐标
 * @param label: 左侧名称
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 仅 renderSystemCheck 调用。
 */
void renderSystemCheckRow(Canvas &canvas, size_t idx, int16_t rowY, const char *label,
                          const UiRenderState &state, const ViewModel &vm) noexcept
{
    constexpr std::array<char, 4U> kSpinner{'|', '/', '-', '\\'};
    const SystemCheckSm *sm = state.checkSm;
    drawText(canvas, kCheckLabelX, rowY, Font_6_8, label);

    const CheckStatus st = sm->itemStatus(idx);
    if (st == CheckStatus::kOk) {
        if ((idx == kCheckIdxGnss) && (vm.gnssModel != gnss::Model::kUnknown)) {
            std::array<char, kGnssTagBufBytes> gnssTag{};
            const std::string_view fw = viewOf(vm.gnssFwVer);
            if (!fw.empty()) {
                formatLabelValue(gnss::modelName(vm.gnssModel), fw, gnssTag);
            } else {
                sanitizeCopy(gnss::modelName(vm.gnssModel), gnssTag);
            }
            drawMarquee(canvas, {kCheckGnssInfoX, rowY, kCheckIconX - kCheckGnssInfoX - 1, kIcon8H},
                        Font_6_8, viewOf(gnssTag), state, MarqueeField::kPrimary, TextAlign::kLeft);
        }
        // 逐项打勾左向右展开动画（150 ms）。
        const uint32_t sinceOk = state.nowMs - sm->itemResolvedMs(idx);
        const uint16_t tickProg = easeOutCubic(sinceOk, kCheckTickAnimMs);
        const int16_t clipW = std::max<int16_t>(1, lerpFixed(1, kIcon7W, tickProg));
        Canvas tickClip{
            .start_x = pixels(canvas.start_x + kCheckIconX),
            .start_y = pixels(canvas.start_y + rowY),
            .w = clipW,
            .h = kIcon8H,
        };
        WouoUI_CanvasDrawBMP(&tickClip, 0, 0, kIcon7W, kIcon8H, icons::kCheck7x8.data(), 1U);
        return;
    }
    if (st == CheckStatus::kFail) {
        drawText(canvas, kCheckFailX, rowY, Font_6_8, "FAIL");
        WouoUI_CanvasDrawBMP(&canvas, kCheckIconX, rowY, kIcon7W, kIcon8H, icons::kCross7x8.data(),
                             1U);
        return;
    }
    if (st == CheckStatus::kAbsent) {
        WouoUI_CanvasDrawBMP(&canvas, kCheckIconX, rowY, kIcon7W, kIcon8H, icons::kDash7x8.data(),
                             1U);
        return;
    }
    if ((sm->phase() == CheckPhase::kChecking) && (idx == sm->currentIndex())) {
        const uint32_t waitS = sm->stepElapsedMs(state.nowMs) / kMsPerSec;
        if (waitS >= 1U) {
            std::array<char, kWaitBufBytes> waitBuf{};
            OledFmt{waitBuf}.number(waitS).text("s");
            drawText(canvas, kCheckWaitX, rowY, Font_6_8, viewOf(waitBuf));
        }
        const size_t spinIdx = (state.nowMs / kSpinStepMs) % kSpinner.size();
        std::array<char, 2U> sp{kSpinner[spinIdx], '\0'};
        drawText(canvas, kCheckSpinX, rowY, Font_6_8, viewOf(sp));
    }
}

/**
 * @brief 格式化表盘右侧大字水平精度与第二行卫星数/差分龄期（GNSS 运行中分支）
 * @param vm: 视图数据
 * @param[out] topOut: 顶行（`Font_8_16` 大字）输出缓冲区
 * @param[out] botOut: 底行（`Font_6_8`）输出缓冲区，形如 `21/29 A1s`
 * @note 仅 formatDialRightInfo 调用，不分配堆。无定位解或精度/龄期未知时降级为占位符。
 */
void formatDialGnssRight(const ViewModel &vm, std::span<char> topOut,
                         std::span<char> botOut) noexcept
{
    std::array<char, kShortBufBytes> accBuf{};
    if (formatHorizontalAcc(vm.fixValid, vm.hAccMm, accBuf)) {
        sanitizeCopy(viewOf(accBuf), topOut);
    } else {
        sanitizeCopy(vm.fixValid ? "ACC --" : "NO FIX", topOut);
    }
    const uint32_t used = vm.fixValid ? static_cast<uint32_t>(vm.satsUsed) : 0U;
    OledFmt bot{botOut};
    bot.number(used);
    if (vm.satsVisible > 0U) {
        bot.text("/").number(vm.satsVisible);
    }
    // 差分龄期单位 0.1 s，表盘只取整秒；无定位解或未知显示 `A--`。
    if (!vm.fixValid || (vm.diffAgeDs == gnss::kU16Unknown)) {
        bot.text(" A--");
    } else {
        bot.text(" A").number(static_cast<uint32_t>(vm.diffAgeDs / kDiffAgeScale)).text("s");
    }
}

/**
 * @brief 绘制底部 Dock：16×16 入口图标、四角取景框与随弹簧平移的反色小标签条。
 * @param canvas: 目标画布。
 * @param state: 选择框与动画状态。
 * @param cellular: 是否增加 NET 入口。
 * @note 仅渲染线程调用。无外框、无分页点；5 项或蜂窝 6 项均在屏。
 */
void drawDock(Canvas &canvas, const UiRenderState &state, bool cellular) noexcept
{
    const auto count = cellular ? kCellularDockItemCount : kDockItemCount;
    const auto focus = dockRect(state.dockSelected, cellular);
    const char *const dockName = dockItemName(state.dockSelected);
    const int16_t nameW = pixels(WouoUI_GetStrWidth(dockName, Font_6_8));
    const int16_t pillW = pixels(nameW + 4);
    const auto width = pixels(focus.w + state.dockStretch);
    const int16_t centerX = pixels(state.dockFocusX + (width / 2));
    const int16_t pillX =
        std::clamp<int16_t>(pixels(centerX - (pillW / 2)), 0, pixels(kCanvasW - pillW));
    WouoUI_CanvasDrawRBox(&canvas, pillX, kDockPillY, pillW, kDockPillH, 0U);
    WouoUI_GraphSetPenColor(0U);
    drawText(canvas, pixels(pillX + 2), kDockLabelY, Font_6_8, dockName);
    WouoUI_GraphSetPenColor(1U);
    const std::array<const uint8_t *, kCellularDockItemCount> kDockIcons{
        icons::kDockSat16x16.data(), icons::kDockPos16x16.data(), icons::kDockComm16x16.data(),
        icons::kDockDev16x16.data(), icons::kDockPwr16x16.data(), icons::kDockNet16x16.data(),
    };
    for (uint8_t i = 0U; i < count; ++i) {
        const auto slot = dockRect(i, cellular);
        const auto iconX = pixels(slot.x + (slot.w - kDockIconSize) / 2);
        WouoUI_CanvasDrawBMP(&canvas, iconX, kDockIconY, kDockIconSize, kDockIconSize,
                             kDockIcons[i], 1U);
    }
    const int16_t inset = (state.page == OledPage::kDialplate) ? state.squishInset : 0;
    WouoUI_CanvasDrawBoxRightAngle(&canvas, pixels(state.dockFocusX + inset),
                                   pixels(kDockY + inset), pixels(width - (2 * inset)),
                                   pixels(kDockH - (2 * inset)),
                                   // kDockBracketLen == 4，窄化到 uint8_t 安全。
                                   static_cast<uint8_t>(kDockBracketLen));
}

} // namespace

/**
 * @brief 渲染开机自检页（Logo 逐列展开 -> 5 项逐项打勾列表与平滑进度条）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 不分配堆。
 */
void renderSystemCheck(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    const SystemCheckSm *sm = state.checkSm;
    const CheckPhase phase = (sm != nullptr) ? sm->phase() : CheckPhase::kLogo;
    if (phase == CheckPhase::kLogo) {
        renderSystemCheckLogo(canvas, sm, state.nowMs, vm);
        return;
    }

    drawText(canvas, 0, kHeaderTextY, Font_6_8, "SYSTEM CHECK");
    const size_t doneCount =
        (phase == CheckPhase::kChecking) ? sm->currentIndex() : kCheckItemCount;
    std::array<char, 8U> stepFrac{};
    OledFmt{stepFrac}
        .number(static_cast<uint32_t>(doneCount))
        .text("/")
        .number(static_cast<uint32_t>(kCheckItemCount));
    drawText(canvas, kCheckFracX, kHeaderTextY, Font_6_8, viewOf(stepFrac));
    drawDashedRule(canvas, kHeaderLineY);

    const std::array<const char *, kCheckItemCount> kNames{
        "PWR/BAT", "NVS",  (vm.radioMode == RadioMode::kWifiConfig) ? "WIFI AP" : "BT SPP",
        "CHARGER", "GNSS",
    };
    // 每屏最多显示 4 行（行距 10 px 避免 6×8 字体上下粘连），检查到第 5 项或完成时滚动显示后 4 项。
    const size_t activeIdx =
        (phase == CheckPhase::kChecking) ? sm->currentIndex() : (kCheckItemCount - 1U);
    const size_t firstIdx =
        (activeIdx >= kCheckVisibleRows) ? (kCheckItemCount - kCheckVisibleRows) : 0U;
    for (size_t slot = 0U; slot < kCheckVisibleRows; ++slot) {
        const size_t idx = firstIdx + slot;
        const auto rowY = pixels(kCheckRowStartY + (pixels(slot) * kCheckRowStepY));
        renderSystemCheckRow(canvas, idx, rowY, kNames[idx], state, vm);
    }
    for (int16_t y = kCheckScrollY0; y < (kCheckScrollY0 + kCheckScrollH); y = pixels(y + 2)) {
        WouoUI_CanvasDrawPoint(&canvas, kCheckScrollX, y);
    }
    const auto thumbY = pixels(kCheckScrollY0 + ((firstIdx > 0U) ? kCheckScrollShiftPx : 0));
    WouoUI_CanvasDrawRBox(&canvas, kCheckScrollX, thumbY, 2, kCheckScrollThumbH, 0U);
    uint32_t smoothUnits = static_cast<uint32_t>(doneCount) * kEaseScale;
    if ((phase == CheckPhase::kChecking) && (sm->itemStatus(doneCount) != CheckStatus::kPending)) {
        smoothUnits += easeOutCubic(state.nowMs - sm->itemResolvedMs(doneCount), kCheckTickAnimMs);
    }
    const auto fillW = pixels((smoothUnits * kCheckBarFillMaxW) /
                              (kCheckItemCount * static_cast<uint32_t>(kEaseScale)));
    drawBootCapsule(canvas, fillW);
}

/**
 * @brief 格式化表盘右侧双行摘要文本
 * @param vm: 视图数据
 * @param[out] topOut: 顶行输出缓冲区
 * @param[out] botOut: 底行输出缓冲区
 * @note 仅 renderDialplate 与 formatDialRightSummary 调用，不分配堆。
 */
void formatDialRightInfo(const ViewModel &vm, std::span<char> topOut,
                         std::span<char> botOut) noexcept
{
    if (vm.workModeActive && (vm.workMode != WorkModeKind::kRover)) {
        OledFmt{topOut}.number(vm.workModeElapsedS).text("s");
        sanitizeCopy(vm.workModeState == WorkModeState::kBaseTx ? "TX RTCM" : "BASE", botOut);
        return;
    }
    if (vm.gnssEnabled && isGnssRunningLike(vm.gnssState)) {
        formatDialGnssRight(vm, topOut, botOut);
        return;
    }
    const DialGnssDetail detail = dialGnssDetail(vm);
    sanitizeCopy(detail.top, topOut);
    sanitizeCopy(detail.bot, botOut);
}

/**
 * @brief 渲染主表盘（顶栏状态 + 大字解状态 + 大字水平精度 + 卫星/龄期 + 取景框 Dock）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 不分配堆。
 */
void renderDialplate(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    // 左侧大号解状态，支持状态切换 180 ms 竖向滚动切入。
    const char *const badge = dialHeroBadge(vm);
    Canvas heroClip{
        .start_x = pixels(canvas.start_x + kDialHeroX),
        .start_y = pixels(canvas.start_y + kDialHeroY),
        .w = kDialHeroW,
        .h = kDialHeroH,
    };
    if ((state.heroRollQ10 < kEaseScale) && (state.heroPrevBadge != nullptr)) {
        const int16_t offset = lerpFixed(0, kDialHeroH, state.heroRollQ10);
        drawText(heroClip, 0, pixels(-offset), Font_12_24, state.heroPrevBadge);
        drawText(heroClip, 0, pixels(kDialHeroH - offset), Font_12_24, badge);
    } else {
        drawText(heroClip, 0, 0, Font_12_24, badge);
    }

    std::array<char, kShortBufBytes> rightTop{};
    std::array<char, kShortBufBytes> rightBot{};
    formatDialRightInfo(vm, rightTop, rightBot);
    constexpr int16_t kInfoWidth = kDialRightEdgeX - kDialInfoMinX;
    drawMarquee(canvas, {kDialInfoMinX, kDialInfoTopY, kInfoWidth, kDialInfoBigH}, Font_8_16,
                viewOf(rightTop), state, MarqueeField::kPrimary, TextAlign::kRight);
    drawMarquee(canvas, {kDialInfoMinX, kDialInfoBotY, kInfoWidth, kIcon8H}, Font_6_8,
                viewOf(rightBot), state, MarqueeField::kSecondary, TextAlign::kRight);
    drawDock(canvas, state, vm.net.supported);
}

} // namespace app::oled::render
