// OLED 卫星、位置、通信、设备与电源子页绘制。堆档位：禁止区；不分配堆。
#include "modules/oled/OledRenderCommon.hpp"

namespace app::oled::render {
namespace {

constexpr size_t kSubSatHdrBufBytes = 20U;
constexpr size_t kIpv4TextBytes = 16U;

// 卫星子页像素常量（页头复用 drawSubHeader `< SAT`，内容区顶部 12–19 显示子标签/卫星数/页点）。
constexpr int16_t kSubSatBarY = 12;
constexpr int16_t kSubSatCountY = 22;
constexpr int16_t kSubSatLabelY = 56;
constexpr int16_t kSubSatNoDataY = 36;
constexpr int16_t kSubSnrStartX = 4;
constexpr int16_t kSubSnrStepX = 15;
constexpr int16_t kSubSnrBarW = 10;
constexpr int16_t kSubSnrLetterOffX = 3;

/**
 * @brief 渲染卫星子菜单子页 0：GPS/BDS/GLO/GAL 四行横向双段柱状图（空心 visible + 实心 used）
 * @param canvas: 目标画布
 * @param vm: 视图数据
 * @note 仅 renderSubSat 调用。每行 10 px：星座名、横向柱（满量程 20 颗）、右对齐 `used/visible`。
 */
void renderSubSatSys(Canvas &canvas, const ViewModel &vm) noexcept
{
    constexpr std::array<const char *, kConstellationSlots> kLabels{"GPS", "BDS", "GLO", "GAL"};
    constexpr int16_t kRowY0 = 23;
    constexpr int16_t kRowStepY = 10;
    constexpr int16_t kLabelX = 2;
    constexpr int16_t kBarX = 24;
    constexpr int16_t kBarMaxW = 70;
    constexpr int16_t kBarH = 7;
    constexpr int16_t kCountRight = 126;
    constexpr uint8_t kMaxScaleSats = 20U;
    for (size_t i = 0U; i < kConstellationSlots; ++i) {
        const auto textY = pixels(kRowY0 + (pixels(i) * kRowStepY));
        const SatGroupStat &g = vm.satGroups[i];
        drawText(canvas, kLabelX, textY, Font_6_8, kLabels[i]);
        const uint8_t visClamped = std::min(g.visible, kMaxScaleSats);
        const uint8_t usedClamped = std::min(g.used, visClamped);
        const auto visW = pixels((static_cast<uint32_t>(visClamped) * kBarMaxW) / kMaxScaleSats);
        const auto usedW = pixels((static_cast<uint32_t>(usedClamped) * kBarMaxW) / kMaxScaleSats);
        // 圆角框宽度不足 3 px 时 WouoUI 圆角会退化，改画起点刻度。
        constexpr int16_t kMinRBoxW = 3;
        constexpr int16_t kStartTickH = 5;
        if (visW >= kMinRBoxW) {
            WouoUI_CanvasDrawRBoxEmpty(&canvas, kBarX, textY, visW, kBarH, 1U);
        } else {
            // 无可见卫星时只留 1 px 起点刻度，保持行对齐。
            WouoUI_CanvasDrawLine_V(&canvas, kBarX, pixels(textY + 1), pixels(textY + kStartTickH));
        }
        if (usedW >= kMinRBoxW) {
            WouoUI_CanvasDrawRBox(&canvas, kBarX, textY, usedW, kBarH, 1U);
        }
        std::array<char, 8U> cnt{};
        OledFmt{cnt}.number(g.used).text("/").number(g.visible);
        const auto cntW = pixels(WouoUI_GetStrWidth(cnt.data(), Font_6_8));
        drawText(canvas, pixels(kCountRight - cntW), textY, Font_6_8, viewOf(cnt));
    }
}

/**
 * @brief 渲染卫星子菜单子页 1（Top-8 载噪比 CN0 柱状图 + 40 dB-Hz 虚线参考线）
 * @param canvas: 目标画布
 * @param vm: 视图数据
 * @note 仅 renderSubSat 调用。参考线先画，柱体后画，实心柱遮住线、空心柱透出线。
 */
void renderSubSatCn0(Canvas &canvas, const ViewModel &vm) noexcept
{
    if (vm.topSnrCount == 0U) {
        drawCentered(canvas, kSubSatNoDataY, Font_6_8, "NO SIGNAL DATA");
        return;
    }
    constexpr int16_t kSnrBottomY = 54;
    constexpr int16_t kSnrMaxH = 22;
    constexpr uint8_t kSnrMaxDb = 55U;
    constexpr uint8_t kSnrRefDb = 40U;
    constexpr int16_t kRefY = kSnrBottomY - ((kSnrRefDb * kSnrMaxH) / kSnrMaxDb);
    WouoUI_GraphDrawDashedLine_H(&canvas, 0, pixels(kCanvasW - 1), kRefY, kDashStyle, kDashUnit);
    for (size_t i = 0U; i < vm.topSnrCount; ++i) {
        const auto barX = pixels(kSubSnrStartX + (pixels(i) * kSubSnrStepX));
        const SatSnrItem &item = vm.topSnr[i];
        const uint8_t snrClamped = std::min(item.snrDbhz, kSnrMaxDb);
        const auto barH = pixels((static_cast<uint32_t>(snrClamped) * kSnrMaxH) / kSnrMaxDb);
        std::array<char, 4U> valBuf{};
        OledFmt{valBuf}.number(item.snrDbhz);
        drawText(canvas, barX, kSubSatCountY, Font_6_8, viewOf(valBuf));
        if (barH > 0) {
            if (item.used) {
                WouoUI_CanvasDrawRBox(&canvas, pixels(barX + 1), pixels(kSnrBottomY - barH),
                                      kSubSnrBarW, barH, 0U);
            } else {
                WouoUI_CanvasDrawRBoxEmpty(&canvas, pixels(barX + 1), pixels(kSnrBottomY - barH),
                                           kSubSnrBarW, barH, 0U);
            }
        }
        std::array<char, 2U> letter{item.sysLetter, '\0'};
        drawText(canvas, pixels(barX + kSubSnrLetterOffX), kSubSatLabelY, Font_6_8, viewOf(letter));
    }
}

/**
 * @brief 绘制 Wi-Fi 模式 COMM 全宽列表：模式、客户端数、SSID 与 IP。
 * @param canvas: 目标画布。
 * @param state: 渲染状态。
 * @param vm: 已发布的 SoftAP 数据与客户端数。
 */
void renderCommWifi(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    std::array<char, kShortBufBytes> clients{};
    OledFmt{clients}.number(vm.wifiClients);
    const auto ssid = vm.wifiReady ? viewOf(vm.wifiSsid) : std::string_view{"OFF"};
    std::array<char, kIpv4TextBytes> ip{};
    if (vm.wifiReady) {
        const auto [first, second, third, fourth] = vm.wifiIpv4;
        OledFmt{ip}.number(first).text(".").number(second).text(".").number(third).text(".").number(
            fourth);
    }
    const auto ipView = viewOf(ip);
    const std::array<SubListRow, kSubCommWifiRows> rows{{
        makeRow(icons::kRowRf7x8.data(), "Switch", "BT", true),
        makeRow(icons::kRowPeer7x8.data(), "STA", viewOf(clients)),
        makeRow(icons::kRowInfo7x8.data(), "", ssid.empty() ? "--" : ssid),
        makeRow(nullptr, "IP", ipView.empty() ? "--" : ipView),
    }};
    drawSubList(canvas, state, rows);
}

} // namespace

/**
 * @brief 绘制卫星子页内容区顶部子栏（SYS/CN0、`used/visible` 与 2 颗分页圆点）及对应图表。
 * @param canvas: 目标画布。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 */
void renderSubSat(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    constexpr int16_t kBarTextX = 2;
    constexpr int16_t kPageDotX0 = 114;
    constexpr int16_t kPageDotStepX = 7;
    constexpr int16_t kPageDotY = kSubSatBarY + 2;
    constexpr int16_t kPageDotSize = 4;
    const bool sys = state.satSubTab == 0U;
    std::array<char, kSubSatHdrBufBytes> subTitle{};
    const uint32_t used = vm.fixValid ? static_cast<uint32_t>(vm.satsUsed) : 0U;
    OledFmt{subTitle}.text(sys ? "SYS " : "CN0 ").number(used).text("/").number(vm.satsVisible);
    drawText(canvas, kBarTextX, kSubSatBarY, Font_6_8, viewOf(subTitle));
    for (int16_t i = 0; i < 2; ++i) {
        const auto x = pixels(kPageDotX0 + (i * kPageDotStepX));
        if (i == pixels(state.satSubTab)) {
            WouoUI_CanvasDrawRBox(&canvas, x, kPageDotY, kPageDotSize, kPageDotSize, 1U);
        } else {
            WouoUI_CanvasDrawRBoxEmpty(&canvas, x, kPageDotY, kPageDotSize, kPageDotSize, 1U);
        }
    }
    if (sys) {
        renderSubSatSys(canvas, vm);
    } else {
        renderSubSatCn0(canvas, vm);
    }
}

/**
 * @brief 渲染位置子页：概览行（解状态 + 水平精度）、经纬度、海拔、HDOP/龄期与差分来源。
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 不分配堆。
 */
void renderSubPos(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    std::array<char, kShortBufBytes> accBuf{};
    if (!formatHorizontalAcc(vm.fixValid, vm.hAccMm, accBuf)) {
        sanitizeCopy("--", accBuf);
    }

    std::array<char, kShortBufBytes> latBuf{};
    std::array<char, kShortBufBytes> lonBuf{};
    std::array<char, kShortBufBytes> altBuf{};
    std::array<char, kShortBufBytes> dopBuf{};
    formatCoordE9(vm.latE9, 'N', 'S', vm.fixValid, latBuf);
    formatCoordE9(vm.lonE9, 'E', 'W', vm.fixValid, lonBuf);
    formatAltMm(vm.altMm, vm.fixValid, altBuf);

    OledFmt dop{dopBuf};
    if (!vm.fixValid || (vm.hdopX100 == gnss::kU16Unknown)) {
        dop.text("--");
    } else {
        dop.number(static_cast<uint32_t>(vm.hdopX100 / kHdopScale))
            .text(".")
            .number(static_cast<uint32_t>(vm.hdopX100 % kHdopScale), 2U);
    }
    dop.text(" ");
    if (!vm.fixValid || (vm.diffAgeDs == gnss::kU16Unknown)) {
        dop.text("--");
    } else {
        dop.number(static_cast<uint32_t>(vm.diffAgeDs / kDiffAgeScale))
            .text(".")
            .number(static_cast<uint32_t>(vm.diffAgeDs % kDiffAgeScale))
            .text("s");
    }

    std::array<SubListRow, kSubPosRows> rows{{
        makeRow(icons::kRowInfo7x8.data(), dialHeroBadge(vm), viewOf(accBuf)),
        makeRow(icons::kRowLat7x8.data(), "", viewOf(latBuf)),
        makeRow(icons::kRowLon7x8.data(), "", viewOf(lonBuf)),
        makeRow(icons::kRowAlt7x8.data(), "ALT", viewOf(altBuf)),
        makeRow(icons::kRowDop7x8.data(), "HA", viewOf(dopBuf)),
        makeRow(nullptr, "SRC",
                vm.diffSource == DiffSource::kPhone   ? "BT APP"
                : vm.diffSource == DiffSource::kNtrip ? "4G NTRIP"
                                                      : "--"),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 渲染通信子页，按当前射频模式选择列表。
 * @param canvas: 目标画布。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 */
void renderComm(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    if (vm.radioMode == RadioMode::kWifiConfig) {
        renderCommWifi(canvas, state, vm);
        return;
    }
    std::array<char, kShortBufBytes> pairVal{};
    const int32_t remaining = static_cast<int32_t>(vm.pairing.windowDeadlineMs - state.nowMs);
    if (vm.pairing.windowOpen && (remaining > 0)) {
        const uint32_t seconds = (static_cast<uint32_t>(remaining) - 1U) / kMsPerSec + 1U;
        OledFmt{pairVal}.number(seconds).text("s");
    } else {
        sanitizeCopy("OPEN", pairVal);
    }
    // 设备行合并原左卡的连接数：多于 1 个会话时显示 `N CON`，否则显示对端名。
    std::array<char, kShortBufBytes> devVal{};
    const std::string_view peer = viewOf(vm.btPeerLabel);
    if (vm.btSessions > 1U) {
        OledFmt{devVal}.number(vm.btSessions).text(" CON");
    } else if (vm.btSessions == 1U) {
        sanitizeCopy(peer.empty() ? std::string_view{"LINK"} : peer, devVal);
    } else {
        sanitizeCopy("NONE", devVal);
    }

    std::array<SubListRow, kSubCommBtRows> rows{{
        makeRow(icons::kRowRf7x8.data(), vm.wifiSupported ? "Switch" : "Mode",
                vm.wifiSupported ? "WiFi" : "BT", vm.wifiSupported),
        makeRow(icons::kRowPair7x8.data(), "Pair", viewOf(pairVal), true),
        makeRow(icons::kRowPeer7x8.data(), "Dev", viewOf(devVal)),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 渲染设备子页，包含概览（型号 + 硬件版本）、身份、运行时间和最近关机信息。
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 不分配堆。
 */
void renderSubDevice(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    const std::string_view prod = viewOf(vm.product);
    const std::string_view hw = viewOf(vm.hwVer);
    std::array<char, kShortBufBytes> upBuf{};
    formatUptime(vm.uptimeMs, upBuf);
    const std::string_view fw = viewOf(vm.fwVer);
    const std::string_view sn = viewOf(vm.sn);
    const std::string_view pn = viewOf(vm.pn);
    const std::string_view dev = viewOf(vm.deviceName);

    std::array<SubListRow, kSubDeviceRows> rows{{
        makeRow(icons::kRowInfo7x8.data(), prod.empty() ? "RTK" : vm.product.data(),
                hw.empty() ? "--" : hw),
        makeRow(icons::kRowInfo7x8.data(), "FW", fw.empty() ? "--" : fw),
        makeRow(icons::kRowInfo7x8.data(), "SN", sn.empty() ? "--" : sn),
        makeRow(icons::kRowInfo7x8.data(), "PN", pn.empty() ? "--" : pn),
        makeRow(icons::kRowRf7x8.data(), "", dev.empty() ? "--" : dev),
        makeRow(icons::kRowClock7x8.data(), "UP", viewOf(upBuf)),
        makeRow(nullptr, "OFF",
                vm.shutdownReason == board::ShutdownReason::kNone
                    ? "--"
                    : shutdownReasonText(vm.shutdownReason)),
        makeRow(nullptr, "FAULT", vm.shutdownFault == nullptr ? "--" : vm.shutdownFault),
    }};
    drawSubList(canvas, state, rows);
}

/**
 * @brief 渲染电源子页（全宽列表：电压、充电状态、USB、Power off）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 不分配堆。电池格已在页头迷你电池显示，不再有左侧大电池卡。
 */
void renderSubPower(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    const bool effChg = isEffectiveCharging(vm);
    std::array<char, kShortBufBytes> voltBuf{};
    formatBatteryVoltage(vm.batteryMv, voltBuf);
    // 有无 I2C 充电芯片（SGM41513 / RN9523）共用同一套文字；
    // 芯片探测失败只在自检页和启动日志体现，避免 RN9523 板显示 "NO IC" 误导用户。
    const char *chgState = effChg ? "CHARGING" : (vm.chargeFull ? "FULL" : "IDLE");
    std::array<SubListRow, kSubPowerRows> rows{{
        makeRow(icons::kRowVolt7x8.data(), "VOLT", viewOf(voltBuf)),
        makeRow(icons::kRowBolt7x8.data(), "CHG", chgState),
        makeRow(icons::kRowUsb7x8.data(), "USB", vm.usbPresent ? "ON" : "OFF"),
        makeRow(icons::kRowPwr7x8.data(), "Power off", "", true),
    }};
    drawSubList(canvas, state, rows);
}

} // namespace app::oled::render
