// OLED 公共文字、状态栏、统一页头、滚动列表与进度环绘制。堆档位：禁止区；不分配堆。
#include "modules/oled/OledRenderCommon.hpp"

namespace app::oled::render {
namespace {

constexpr char kMinPrintableAscii = ' ';
constexpr char kMaxPrintableAscii = '~';

// 10 px 状态栏像素常量（表盘顶栏）。
// 4G 版型分区（0..127）：
//   卫星 0–7、计数 9–20、告警 23–29、差分 32–43（图标 32–38 + 来源 40–43）、
//   BT/Wi-Fi 46–57（图标 46–53 + 计数 55–57）、4G 60–82（格 60–70 + 标签 72–78 + 收发箭头 80–82）、
//   云 85–92、USB 95–99、电池 102–126，col 127 留空。
// 非 4G 版型隐藏 4G 与云，BT/Wi-Fi 收拢到 81–92（图标 81–88 + 计数 90–92）。
constexpr int16_t kBatBoxW = 23;
constexpr int16_t kBatBoxH = 8;
constexpr int16_t kBatTipX1 = 23;
constexpr int16_t kBatTipX2 = 24;
constexpr int16_t kBatTipY0 = 2;
constexpr int16_t kBatTipY1 = 5;
constexpr int16_t kBatSegX0 = 2;    // 第一格左缘（相对图标 x）
constexpr int16_t kBatSegStepX = 4; // 格距：格宽 3 + 间隙 1
constexpr int16_t kBatSegW = 3;
constexpr int16_t kBatSegY = 2;
constexpr int16_t kBatFillH = 4;
constexpr int16_t kStatusSatTextX = 9;
constexpr int16_t kStatusSatTextW = 12;
constexpr int16_t kStatusWarnX = 23;
constexpr int16_t kStatusDiffIconX = 32;
constexpr int16_t kStatusDiffTagX = 40;
constexpr int16_t kStatusDiffTagY = 2;
constexpr int16_t kStatusDiffTagW = 4;
constexpr int16_t kStatusDiffTagH = 5;
constexpr int16_t kStatusRadioWithCellularX = 46;
constexpr int16_t kStatusRadioWithoutCellularX = 81;
constexpr int16_t kStatusRadioCountOffX = 9; // 8 px 图标 + 1 px 间隔
constexpr int16_t kStatusRadioCountY = 3;
constexpr int16_t kStatusCellularBarsX = 60;
constexpr int16_t kStatusCellularTagX = 72;
constexpr int16_t kStatusCellularArrowX = 80;
constexpr int16_t kStatusCloudX = 85;
constexpr int16_t kStatusBoltX = 95;
constexpr int16_t kBoltW = 5;
constexpr int16_t kMiniDigitW = 3;
constexpr int16_t kMiniDigitH = 5;
constexpr uint8_t kMaxSingleDigit = 9U;
constexpr unsigned kDecimalBase = 10U;
constexpr int16_t kStatusBatIconX = 102; // 102–126（含正极凸起），最后一列留空。

// 3×5 紧凑数字字形（列主序，供三位卫星数与 BT/Wi-Fi 连接数共用）。
constexpr std::array<std::array<uint8_t, kMiniDigitW>, kDecimalBase> kMiniDigits3x5{{
    {0x1FU, 0x11U, 0x1FU},
    {0x12U, 0x1FU, 0x10U},
    {0x1DU, 0x15U, 0x17U},
    {0x15U, 0x15U, 0x1FU},
    {0x07U, 0x04U, 0x1FU},
    {0x17U, 0x15U, 0x1DU},
    {0x1FU, 0x15U, 0x1DU},
    {0x01U, 0x01U, 0x1FU},
    {0x1FU, 0x15U, 0x1FU},
    {0x17U, 0x15U, 0x1FU},
}};

// 统一子页框架（10 px 合并页头 + 全宽 3 行 × 17 px 列表 + 3 px 滚动条）像素常量。
constexpr int16_t kSubListW = 124;
constexpr int16_t kSubListH = 52;
constexpr int16_t kSubCapsuleOffY = 1; // 胶囊相对行顶的上留白，行高 17 = 1 + 15 + 1
constexpr int16_t kSubCapsuleH = 15;
constexpr uint8_t kSubCapsuleR = 3U;
constexpr int16_t kSubRowTextYOff = 4; // Font_6_8 在 17 px 行内垂直居中
constexpr int16_t kSubRowIconX = 4;
constexpr int16_t kSubRowLabelX = 13;
constexpr int16_t kSubRowPlainX = 4;
constexpr int16_t kSubValueRightInset = 4;
constexpr int16_t kSubChevronW = 3;
constexpr int16_t kSubChevronH = 5;
constexpr int16_t kSubChevronRightInset = 8;
constexpr int16_t kSubChevronYOff = 6;
constexpr int16_t kSubScrollX = 125;
constexpr int16_t kSubScrollTrackY0 = 12;
constexpr int16_t kSubScrollTrackH = 51;
constexpr int16_t kSubScrollThumbW = 3;
constexpr int16_t kSubScrollMinThumbH = 10;

// 合并页头：`< 标题` + 右侧状态徽章 + 迷你电池（19×7）。
constexpr int16_t kSubHeaderTitleX = 1;
constexpr int16_t kSubHeaderBatX = 106;
constexpr int16_t kSubHeaderBatW = 18;
constexpr int16_t kSubHeaderBatH = 7;
constexpr int16_t kSubHeaderBadgeRight = 102;
constexpr int16_t kRingDotSize = 3;

static_assert(kSubDeviceRows <= kMarqueeRowCount);
static_assert(kNetCellularRows <= kMarqueeRowCount);
static_assert(kSubPosRows <= kMarqueeRowCount);

/**
 * @brief 将可打印 ASCII 字符串转为无符号字节数组供 WouoUI 绘制
 * @param src: 源文本
 * @param[out] out: NUL 结尾的无符号字节缓冲
 * @note 纯函数，越界字符替换为 '?'。
 */
void toWouoBytes(std::string_view src, std::span<uint8_t> out) noexcept
{
    if (out.empty()) {
        return;
    }
    const size_t maxChars = out.size() - 1U;
    const size_t count = std::min(src.size(), maxChars);
    for (size_t i = 0U; i < count; ++i) {
        const char ch = src[i];
        const char safe = ((ch >= kMinPrintableAscii) && (ch <= kMaxPrintableAscii)) ? ch : '?';
        // safe 位于 0x20..0x7E，转为 uint8_t 安全。
        out[i] = static_cast<uint8_t>(safe);
    }
    out[count] = 0U;
}

/**
 * @brief 在固定卫星数字槽内绘制一帧计数。三位数用 3×5 数字保留完整数值。
 * @param clip: 数字槽画布。
 * @param y: 当前滚动帧相对数字槽顶部的偏移。
 * @param value: 卫星数，范围 0–255。
 * @note 仅渲染线程调用，不分配堆。
 */
void drawStatusSatNumber(Canvas &clip, int16_t y, uint8_t value) noexcept
{
    constexpr unsigned kHundreds = 100U;
    if (value < kHundreds) {
        constexpr size_t kTwoDigitTextBytes = 3U;
        std::array<char, kTwoDigitTextBytes> text{};
        OledFmt{text}.number(value);
        drawText(clip, 0, y, Font_6_8, viewOf(text));
        return;
    }

    int16_t x = 0;
    for (const unsigned divisor : {kHundreds, kDecimalBase, 1U}) {
        const auto digit = (value / divisor) % kDecimalBase;
        // y 为动画帧偏移（±8 px），加 1 仍在 int16_t 安全范围。
        WouoUI_CanvasDrawBMP(&clip, x, pixels(y + 1), kMiniDigitW, kMiniDigitH,
                             kMiniDigits3x5[digit].data(), 1U);
        x += kMiniDigitW + 1;
    }
}

/**
 * @brief 在 9–20 列绘制卫星数或未知占位，裁剪滚动过程中的新旧数字。
 * @param canvas: 状态栏所在画布。
 * @param state: 计数滚动状态。
 * @param vm: GNSS 状态与当前计数。
 * @note 仅渲染线程调用，不分配堆。
 */
void drawStatusSatCount(const Canvas &canvas, const UiRenderState &state,
                        const ViewModel &vm) noexcept
{
    Canvas clip{.start_x = pixels(canvas.start_x + kStatusSatTextX),
                .start_y = pixels(canvas.start_y + kHeaderTextY),
                .w = kStatusSatTextW - 1, // WouoUI 横向裁剪含右端列。
                .h = kIcon8H};
    if (!vm.gnssEnabled || !isGnssRunningLike(vm.gnssState)) {
        drawText(clip, 0, 0, Font_6_8, "--");
        return;
    }
    const uint8_t value = vm.fixValid ? vm.satsUsed : 0U;
    const auto *roll = state.satsRoll;
    if (roll == nullptr || !roll->active(state.nowMs)) {
        drawStatusSatNumber(clip, 0, value);
        return;
    }
    const int16_t offset = lerpFixed(0, kIcon8H, roll->progressQ10(state.nowMs));
    const int16_t prevY = roll->increasing() ? pixels(-offset) : offset;
    const int16_t curY = roll->increasing() ? pixels(kIcon8H - offset) : pixels(offset - kIcon8H);
    // NumberRoll 的卫星计数来源为 uint8_t。
    drawStatusSatNumber(clip, prevY, static_cast<uint8_t>(roll->previous()));
    drawStatusSatNumber(clip, curY, value);
}

/**
 * @brief 绘制 25x8 单色电池图标（含右端正极凸起），内部按 5 格显示电量
 * @param canvas: 目标画布
 * @param x: 左上角 x
 * @param y: 左上角 y
 * @param bars: 电量格结论（bars==0 表示未知，仅画外框）
 * @note 不分配堆。低电闪烁熄灭相位隐藏最后一格。
 */
void drawBatteryIcon(Canvas &canvas, int16_t x, int16_t y,
                     const board::BatteryBarsView &bars) noexcept
{
    WouoUI_CanvasDrawRBoxEmpty(&canvas, x, y, kBatBoxW, kBatBoxH, 1U);
    WouoUI_CanvasDrawLine_V(&canvas, pixels(x + kBatTipX1), pixels(y + kBatTipY0),
                            pixels(y + kBatTipY1));
    WouoUI_CanvasDrawLine_V(&canvas, pixels(x + kBatTipX2), pixels(y + kBatTipY0),
                            pixels(y + kBatTipY1));
    const uint8_t lit = visibleBars(bars);
    for (uint8_t i = 0U; i < lit; ++i) {
        WouoUI_CanvasDrawRBox(&canvas, pixels(x + kBatSegX0 + (i * kBatSegStepX)),
                              pixels(y + kBatSegY), kBatSegW, kBatFillH, 0U);
    }
}

/**
 * @brief 在 60–70 列绘制底边对齐的蜂窝格，72–78 列绘制 SIM 错误或 4G，80–82 列上下叠画收发箭头。
 *        每格宽 2 列、隔 1 列；TX 上箭头占第 0–3 行，RX 下箭头占第 5–8 行，中间留 1 px。
 * @param canvas: 目标画布。
 * @param state: 信号格和动画时刻。
 * @param net: 蜂窝快照。
 * @note 仅 OLED 任务或主机测试渲染，不分配堆。
 */
void drawCellularIcon(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept
{
    const auto icon = cellularIcon(net);
    if (icon == CellularIcon::kHidden) {
        return;
    }
    constexpr int16_t kBarWidth = 2;
    constexpr int16_t kBarStepX = kBarWidth + 1;
    constexpr int16_t kMinBarHeight = 3;
    constexpr int16_t kGlyphW = 3;
    constexpr int16_t kCrossH = 3;
    constexpr int16_t kArrowH = 4;
    constexpr int16_t k4gW = 7;
    constexpr int16_t k4gH = 5;
    constexpr int16_t kBarBottom = 9;
    const auto active = (state.nowMs / kSignalSearchFrameMs) % kSignalBarCount;
    const bool registered = icon == CellularIcon::kSignal || icon == CellularIcon::kPdp;
    for (uint8_t i = 0U; i < kSignalBarCount; ++i) {
        const auto x = pixels(kStatusCellularBarsX + i * kBarStepX);
        const auto h = std::max(kMinBarHeight, pixels(2 + i * 2));
        const auto y = pixels(kBarBottom - h);
        const bool lit =
            icon == CellularIcon::kSearching ? i == active : registered && i < state.cellularBars;
        if (lit) {
            WouoUI_CanvasDrawRBox(&canvas, x, y, kBarWidth, h, 0U);
        } else {
            // 两列画闭合轮廓会变成满格，留空右列中部便于区分未点亮的格。
            WouoUI_CanvasDrawLine_V(&canvas, x, y, kBarBottom - 1);
            WouoUI_CanvasDrawPoint(&canvas, pixels(x + 1), y);
            WouoUI_CanvasDrawPoint(&canvas, pixels(x + 1), kBarBottom - 1);
        }
    }
    constexpr std::array<uint8_t, 7U> k4g{0x0EU, 0x08U, 0x1FU, 0U, 0x1FU, 0x11U, 0x1DU};
    constexpr std::array<uint8_t, 3U> kCross{0x05U, 0x02U, 0x05U};
    constexpr int16_t kTagY = 3;
    constexpr int16_t kCrossY = 4;
    constexpr int16_t kTxArrowY = 0;
    constexpr int16_t kRxArrowY = 5;
    if (icon == CellularIcon::kSimError) {
        WouoUI_CanvasDrawBMP(&canvas, kStatusCellularTagX, kCrossY, kGlyphW, kCrossH, kCross.data(),
                             1U);
    } else if (icon == CellularIcon::kPdp) {
        WouoUI_CanvasDrawBMP(&canvas, kStatusCellularTagX, kTagY, k4gW, k4gH, k4g.data(), 1U);
        constexpr std::array<uint8_t, 3U> kTxArrow{0x02U, 0x0FU, 0x02U};
        constexpr std::array<uint8_t, 3U> kRxArrow{0x04U, 0x0FU, 0x04U};
        if (net.ntripTx) {
            WouoUI_CanvasDrawBMP(&canvas, kStatusCellularArrowX, kTxArrowY, kGlyphW, kArrowH,
                                 kTxArrow.data(), 1U);
        }
        if (net.ntripRx) {
            WouoUI_CanvasDrawBMP(&canvas, kStatusCellularArrowX, kRxArrowY, kGlyphW, kArrowH,
                                 kRxArrow.data(), 1U);
        }
    }
}

/**
 * @brief 绘制状态栏差分数据指示（32–43 列）：有差分画实心菱形+来源字母（N/P），无差分画空心菱形。
 * @param canvas: 目标画布。
 * @param vm: 视图数据（diffSource）。
 * @note 不分配堆。
 */
void drawStatusDiff(Canvas &canvas, const ViewModel &vm) noexcept
{
    constexpr std::array<uint8_t, kStatusDiffTagW> kGlyphN{0x1FU, 0x02U, 0x04U, 0x1FU};
    constexpr std::array<uint8_t, kStatusDiffTagW> kGlyphP{0x1FU, 0x05U, 0x05U, 0x02U};
    if (vm.diffSource == DiffSource::kUnknown) {
        WouoUI_CanvasDrawBMP(&canvas, kStatusDiffIconX, kHeaderTextY, kIcon7W, kIcon8H,
                             icons::kDiffIdle7x8.data(), 1U);
        return;
    }
    WouoUI_CanvasDrawBMP(&canvas, kStatusDiffIconX, kHeaderTextY, kIcon7W, kIcon8H,
                         icons::kDiffActive7x8.data(), 1U);
    const auto &tagGlyph = (vm.diffSource == DiffSource::kNtrip) ? kGlyphN : kGlyphP;
    WouoUI_CanvasDrawBMP(&canvas, kStatusDiffTagX, kStatusDiffTagY, kStatusDiffTagW,
                         kStatusDiffTagH, tagGlyph.data(), 1U);
}

/**
 * @brief 绘制状态栏射频图标及已连设备数（宽 12 px：8 px 图标 + 1 px 间隔 + 3×5 数字）。
 * @param canvas: 目标画布。
 * @param radioX: 射频图标起始列（有 4G 时 46，无 4G 时 81）。
 * @param vm: 视图数据（radioMode / btReady / btSessions / wifiClients）。
 * @note 连接数为 0 时不画数字；>9 显示 9。不分配堆。
 */
void drawStatusRadio(Canvas &canvas, int16_t radioX, const ViewModel &vm) noexcept
{
    uint8_t count = 0U;
    if (vm.radioMode == RadioMode::kWifiConfig) {
        WouoUI_CanvasDrawBMP(&canvas, radioX, kHeaderTextY, kIcon8H, kIcon8H,
                             icons::kWifi8x8.data(), 1U);
        count = vm.wifiClients;
    } else if (vm.btReady) {
        const uint8_t *btBmp =
            (vm.btSessions > 0U) ? icons::kBtConn8x8.data() : icons::kBtWait8x8.data();
        WouoUI_CanvasDrawBMP(&canvas, radioX, kHeaderTextY, kIcon8H, kIcon8H, btBmp, 1U);
        count = vm.btSessions;
    } else {
        return;
    }
    if (count > 0U) {
        const uint8_t digit = std::min(count, kMaxSingleDigit);
        WouoUI_CanvasDrawBMP(&canvas, pixels(radioX + kStatusRadioCountOffX), kStatusRadioCountY,
                             kMiniDigitW, kMiniDigitH, kMiniDigits3x5[digit].data(), 1U);
    }
}

/**
 * @brief 在 85–92 列绘制 4G 板型 MQTT 云端连接图标（在线实心云、已配置未在线空心云、未配置/idle 不画）。
 * @param canvas: 目标画布。
 * @param net: 蜂窝与 MQTT 视图。
 * @note 仅当蜂窝图标可见时显示；不分配堆。
 */
void drawStatusCloud(Canvas &canvas, const NetView &net) noexcept
{
    if (cellularIcon(net) == CellularIcon::kHidden) {
        return;
    }
    if (net.mqttConnected) {
        WouoUI_CanvasDrawBMP(&canvas, kStatusCloudX, kHeaderTextY, kIcon8H, kIcon8H,
                             icons::kCloudSolid8x8.data(), 1U);
        return;
    }
    if (net.mqtt == nullptr || net.mqtt->state == nullptr) {
        return;
    }
    // 状态文本来自 OledModule.cpp 的 mqttStateText：仅未启用时为 "OFF"；
    // 已启用但未上线（IDLE 等待 PDP、CONNECTING、BACKOFF、CLOSING）都画空心云。
    const std::string_view mqttState{net.mqtt->state};
    if (mqttState.empty() || mqttState == "OFF") {
        return;
    }
    WouoUI_CanvasDrawBMP(&canvas, kStatusCloudX, kHeaderTextY, kIcon8H, kIcon8H,
                         icons::kCloudHollow8x8.data(), 1U);
}

/**
 * @brief 取得统一子页页头标题。
 * @param page: 子页页面枚举。
 * @retval 静态短标题。
 * @note 纯函数。
 */
[[nodiscard]] const char *subHeaderTitle(OledPage page) noexcept
{
    switch (page) {
    case OledPage::kSubSat:
        return "SAT";
    case OledPage::kSubPos:
        return "POS";
    case OledPage::kSubComm:
        return "COMM";
    case OledPage::kSubDevice:
        return "DEV";
    case OledPage::kSubPower:
        return "PWR";
    case OledPage::kSubNet:
        return "NET";
    case OledPage::kNetCellular:
        return "4G";
    case OledPage::kNetNtrip:
        return "NTRIP";
    case OledPage::kNetMqtt:
        return "MQTT";
    default:
        return "";
    }
}

/**
 * @brief 绘制 18×7 迷你电池（右侧正极凸起 + 5 格，每格 2 px 宽、间隔 1 px）。
 * @param canvas: 目标画布。
 * @param x: 左上角 x。
 * @param y: 左上角 y。
 * @param bars: 电量格结论（0 格仅画外框）。
 * @note 不分配堆。低电闪烁熄灭相位少画最后一格。
 */
void drawMiniBattery(Canvas &canvas, int16_t x, int16_t y,
                     const board::BatteryBarsView &bars) noexcept
{
    constexpr int16_t kSegStepX = 3;
    constexpr int16_t kSegW = 2;
    constexpr int16_t kSegH = 3;
    WouoUI_CanvasDrawRBoxEmpty(&canvas, x, y, kSubHeaderBatW, kSubHeaderBatH, 1U);
    WouoUI_CanvasDrawLine_V(&canvas, pixels(x + kSubHeaderBatW), pixels(y + 2), pixels(y + 4));
    const uint8_t lit = visibleBars(bars);
    for (uint8_t i = 0U; i < lit; ++i) {
        WouoUI_CanvasDrawRBox(&canvas, pixels(x + 2 + (i * kSegStepX)), pixels(y + 2), kSegW, kSegH,
                              0U);
    }
}

/**
 * @brief 在行尾画 3×5 `›` 提示（双击可执行动作的行）。
 * @param canvas: 列表裁剪画布。
 * @param rowY: 本行顶边相对画布的偏移。
 * @note 仅 drawSubRow 调用。
 */
void drawRowChevron(Canvas &canvas, int16_t rowY) noexcept
{
    constexpr std::array<uint8_t, 3U> kChevron{0x11U, 0x0AU, 0x04U};
    WouoUI_CanvasDrawBMP(&canvas, pixels(canvas.w - kSubChevronRightInset),
                         pixels(rowY + kSubChevronYOff), kSubChevronW, kSubChevronH,
                         kChevron.data(), 1U);
}

/**
 * @brief 在列表行内绘制 4 格迷你信号条（总宽 11 px，高 7 px；已点亮实心，未点亮底线刻度）。
 * @param canvas: 列表裁剪画布。
 * @param x: 左缘 x 坐标。
 * @param y: 顶边 y 坐标（与 Font_6_8 行文本对齐）。
 * @param bars: 点亮格数（0–4）。
 * @note 沿用调用方当前笔色，在反色胶囊中自动反相。
 */
void drawRowSignalBars(Canvas &canvas, int16_t x, int16_t y, uint8_t bars) noexcept
{
    constexpr std::array<int16_t, kSignalBarCount> kHeights{2, 4, 6, 7};
    constexpr int16_t kBarW = 2;
    constexpr int16_t kBarStepX = 3;
    constexpr int16_t kBaseOffY = 7;
    const auto bottom = pixels(y + kBaseOffY);
    for (uint8_t i = 0U; i < kSignalBarCount; ++i) {
        const auto barX = pixels(x + (pixels(i) * kBarStepX));
        if (i < bars) {
            const int16_t h = kHeights[i];
            WouoUI_CanvasDrawRBox(&canvas, barX, pixels(bottom - h), kBarW, h, 0U);
        } else {
            WouoUI_CanvasDrawLine_H(&canvas, barX, pixels(barX + kBarW - 1), pixels(bottom - 1));
        }
    }
}

/**
 * @brief 在子页列表裁剪区中绘制单行条目（图标、名称、可选迷你信号条、右对齐或滚动值、可选 `›` 动作提示）
 * @param listClip: 列表裁剪画布
 * @param row: 列表项数据
 * @param rowY: 本行顶边相对 listClip 的 Y 偏移（px）
 * @param state: 帧时刻及滚动状态
 * @param field: 本行滚动字段
 * @note 仅 drawSubList 调用，不分配堆。反色行由调用方预先设置笔色。
 */
void drawSubRow(Canvas &listClip, const SubListRow &row, int16_t rowY, const UiRenderState &state,
                MarqueeField field) noexcept
{
    const int16_t contentY = pixels(rowY + kSubRowTextYOff);
    if (row.icon7x8 != nullptr) {
        WouoUI_CanvasDrawBMP(&listClip, kSubRowIconX, contentY, kIcon7W, kIcon8H, row.icon7x8, 1U);
    }
    const int16_t labelX = row.icon7x8 != nullptr ? kSubRowLabelX : kSubRowPlainX;
    int16_t minValX = labelX;
    const std::string_view label{row.label};
    if (!label.empty()) {
        drawText(listClip, labelX, contentY, Font_6_8, label);
        const auto labelWidth = pixels(label.size() * Font_6_8.Width);
        constexpr int16_t kLabelValueGap = 3; // px，标签与值之间最小留白
        minValX = pixels(labelX + labelWidth + kLabelValueGap);
    }
    if (row.action) {
        drawRowChevron(listClip, rowY);
    }
    // 挤压期间的胶囊边线内移，文字框也避开这两列。
    minValX = std::max<int16_t>(minValX, pixels(1 + state.squishInset));
    const int16_t rightInset = row.action ? pixels(kSubChevronRightInset + 3) : kSubValueRightInset;
    const auto right = pixels(listClip.w - std::max(rightInset, pixels(state.squishInset + 1)));
    if (row.signalBars >= 0) {
        constexpr int16_t kSigBarsW = 11;
        constexpr int16_t kSigBarsGap = 4;
        const auto valW = pixels(row.value.size() * Font_6_8.Width);
        const auto barsX = pixels(right - valW - kSigBarsGap - kSigBarsW);
        if (barsX >= minValX) {
            // signalBars 已判定 >= 0 且上限为 kSignalBarCount(4)
            drawRowSignalBars(listClip, barsX, contentY, static_cast<uint8_t>(row.signalBars));
            minValX = pixels(barsX + kSigBarsW + kSigBarsGap);
        }
    }
    const auto width = pixels(right - minValX);
    drawMarquee(listClip, {minValX, contentY, width, kIcon8H}, Font_6_8, row.value, state, field,
                TextAlign::kRight);
}

/**
 * @brief 绘制统一子页右侧虚线轨道 + 实心滑块滚动条
 * @param canvas: 目标画布
 * @param scrollY: 当前滚动像素偏移
 * @param rowCount: 列表总行数（须大于 kSubVisibleRows）
 * @note 仅 drawSubList 调用。
 */
void drawSubScrollbar(Canvas &canvas, int16_t scrollY, size_t rowCount) noexcept
{
    for (int16_t y = kSubScrollTrackY0; y < (kSubScrollTrackY0 + kSubScrollTrackH);
         y = pixels(y + 2)) {
        WouoUI_CanvasDrawPoint(&canvas, pixels(kSubScrollX + 1), y);
    }
    const int16_t thumbH = std::max<int16_t>(
        kSubScrollMinThumbH, pixels((kSubScrollTrackH * kSubVisibleRows) / pixels(rowCount)));
    const int16_t maxScrollPx = pixels((pixels(rowCount) - kSubVisibleRows) * kSubRowStepY);
    const int16_t clampedScroll = std::clamp<int16_t>(scrollY, 0, maxScrollPx);
    const int16_t travel = pixels(kSubScrollTrackH - thumbH);
    const int16_t thumbY = pixels(
        kSubScrollTrackY0 +
        ((maxScrollPx > 0) ? ((static_cast<int32_t>(travel) * clampedScroll) / maxScrollPx) : 0));
    WouoUI_CanvasDrawRBox(&canvas, kSubScrollX, thumbY, kSubScrollThumbW, thumbH, 1U);
}

/**
 * @brief 把列表行绘制到纵向带 [top, bottom) 内（带外像素由裁剪丢弃），可选整带反色。
 * @param listClip: 列表裁剪画布。
 * @param state: 渲染状态。
 * @param rows: 列表项视图。
 * @param top: 带顶（相对 listClip）。
 * @param bottom: 带底（开区间）。
 * @param inverted: true 时黑字绘制在已填白的胶囊上。
 * @note 同一行跨带时两次绘制，文字各自裁剪；跑马灯对同字段同一时刻取值幂等。
 */
void drawSubRowsInBand(const Canvas &listClip, const UiRenderState &state,
                       std::span<const SubListRow> rows, int16_t top, int16_t bottom,
                       bool inverted) noexcept
{
    if (bottom <= top) {
        return;
    }
    Canvas band{.start_x = listClip.start_x,
                .start_y = pixels(listClip.start_y + top),
                .w = listClip.w,
                .h = pixels(bottom - top)};
    if (inverted) {
        WouoUI_GraphSetPenColor(0U);
    }
    for (size_t i = 0U; i < rows.size(); ++i) {
        const int16_t stagger =
            (state.transition != nullptr)
                // 行数受固定子页表限制（<= 9），窄化到 uint8_t 安全。
                ? state.transition->rowOffsetY(state.nowMs, static_cast<uint8_t>(i))
                : 0;
        const int16_t rowY = pixels((pixels(i) * kSubRowStepY) - state.subScrollY + stagger);
        if ((rowY >= bottom) || ((rowY + kSubRowStepY) <= top)) {
            continue;
        }
        drawSubRow(band, rows[i], pixels(rowY - top), state, static_cast<MarqueeField>(i));
    }
    WouoUI_GraphSetPenColor(1U);
}

} // namespace

/**
 * @brief 在 NUL 结尾字符数组中取得有效文本视图
 * @param buf: 字符数组
 * @retval 不含末尾 NUL 的字符串视图
 * @note 纯函数。
 */
std::string_view viewOf(std::span<const char> buf) noexcept
{
    size_t len = 0U;
    while ((len < buf.size()) && (buf[len] != '\0')) {
        ++len;
    }
    return {buf.data(), len};
}

/**
 * @brief 按坐标绘制单行文本
 * @param canvas: 目标画布
 * @param x: 起始 x 坐标
 * @param y: 起始 y 坐标
 * @param font: WouoUI 字体
 * @param text: 文本视图
 * @note 不分配堆。
 */
void drawText(Canvas &canvas, int16_t x, int16_t y, const sFONT &font,
              std::string_view text) noexcept
{
    // 最多绘制一屏和左右各一列部分可见字符。
    std::array<uint8_t, kMaxLineChars + 2U + 1U> bytes{};
    toWouoBytes(text, bytes);
    WouoUI_CanvasDrawStr(&canvas, x, y, font, bytes.data());
}

/**
 * @brief 在画布水平居中绘制单行文本
 * @param canvas: 目标画布
 * @param y: 起始 y 坐标
 * @param font: WouoUI 字体
 * @param text: 文本视图
 * @note 不分配堆。
 */
void drawCentered(Canvas &canvas, int16_t y, const sFONT &font, std::string_view text) noexcept
{
    const size_t width = text.size() * font.Width;
    // width < canvas.w 时差值一半位于 0..63，转 int16_t 安全。
    const int16_t x =
        (static_cast<int32_t>(width) < canvas.w)
            ? pixels((static_cast<int32_t>(canvas.w) - static_cast<int32_t>(width)) / 2)
            : int16_t{0};
    drawText(canvas, x, y, font, text);
}

/**
 * @brief 在指定像素框绘制单行文字，超宽时按可见时间水平滚动。
 * @param parent: 父画布，文字框需与其相交。
 * @param box: 相对父画布的文本框，宽高为像素数，纵向可部分可见。
 * @param font: 单行字体。
 * @param text: 完整文本。
 * @param state: 帧时刻及滚动状态。
 * @param field: 同一页面内唯一的字段。
 * @param align: 可完整显示时的对齐方式。
 * @note 只绘制当前可见字形，WouoUI 负责逐像素裁剪。
 */
void drawMarquee(const Canvas &parent, Rect box, const sFONT &font, std::string_view text,
                 const UiRenderState &state, MarqueeField field, TextAlign align) noexcept
{
    const auto top = std::max<int16_t>(box.y, 0);
    const auto bottom = std::min<int16_t>(pixels(box.y + box.h), parent.h);
    if (text.empty() || box.w <= 0 || bottom <= top) {
        return;
    }
    const auto spare = pixels(box.w - pixels(text.size() * font.Width));
    int16_t x = 0;
    if (spare >= 0) {
        x = align == TextAlign::kCenter ? pixels(spare / 2)
                                        : (align == TextAlign::kRight ? spare : int16_t{0});
    } else if (state.marquee != nullptr) {
        const auto shift = state.marquee->offset(field, text, pixels(-spare), state.nowMs);
        // shift 非负且小于全文像素宽，跳过的完整字形在文本范围内。
        text.remove_prefix(static_cast<size_t>(shift / font.Width));
        x = pixels(-(shift % font.Width));
    }
    Canvas clip{
        .start_x = pixels(parent.start_x + box.x),
        .start_y = pixels(parent.start_y + top),
        .w = pixels(box.w - 1), // WouoUI 的横向裁剪包含右端坐标。
        .h = pixels(bottom - top),
    };
    drawText(clip, x, pixels(box.y - top), font, text);
}

/**
 * @brief 取得实际应点亮的格数（低电闪烁熄灭相位少画最后一格）
 * @param bars: 电量格结论
 * @retval 0..5 点亮格数
 */
uint8_t visibleBars(const board::BatteryBarsView &bars) noexcept
{
    // bars.bars > 0 时减 1 仍在 0..4，窄化到 uint8_t 安全。
    return (bars.blinkOff && bars.bars > 0U) ? static_cast<uint8_t>(bars.bars - 1U) : bars.bars;
}

/**
 * @brief 绘制 32 点圆形进度环（半径 15 px，外圈未亮段用点状底轨表示）
 * @param canvas: 目标画布
 * @param cx: 圆心 x
 * @param cy: 圆心 y
 * @param progressQ10: 进度（0..1024）
 * @note 供关机页和充电待机唤醒环共用。
 */
void drawProgressRing(Canvas &canvas, int16_t cx, int16_t cy, uint16_t progressQ10) noexcept
{
    const uint16_t clamped = std::min(progressQ10, kEaseScale);
    const size_t litCount =
        (static_cast<size_t>(clamped) * icons::kRingPts32.size()) / static_cast<size_t>(kEaseScale);
    for (size_t i = 0U; i < icons::kRingPts32.size(); ++i) {
        const int16_t px = pixels(cx + icons::kRingPts32[i].dx);
        const int16_t py = pixels(cy + icons::kRingPts32[i].dy);
        if (i < litCount) {
            WouoUI_CanvasDrawRBox(&canvas, pixels(px - 1), pixels(py - 1), kRingDotSize,
                                  kRingDotSize, 0U);
        } else if ((i & 1U) == 0U) {
            WouoUI_CanvasDrawPoint(&canvas, px, py);
        }
    }
}

/**
 * @brief 画整屏宽虚线分隔（2 px 亮 + 2 px 灭），表盘与子页页头共用。
 * @param canvas: 目标画布。
 * @param y: 虚线所在行。
 * @note 不分配堆。
 */
void drawDashedRule(Canvas &canvas, int16_t y) noexcept
{
    WouoUI_GraphDrawDashedLine_H(&canvas, 0, pixels(kCanvasW - 1), y, kDashStyle, kDashUnit);
}

/**
 * @brief 绘制表盘固定状态栏：卫星数、告警、差分指示、射频+连接数、4G/云、USB 与 5 格电池。
 *        分区（4G 可见时）：卫星 0–7、计数 9–20、告警 23–29、差分 32–43、
 *        BT/Wi-Fi+数 46–57、4G 格+标签+收发箭头 60–82、云 85–92、USB 95–99、电池 102–126。
 *        无 4G 时隐藏 4G 与云，BT/Wi-Fi+数收拢至 81–92。
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 图标间至少 1 px、组间至少 2 px，不分配堆。
 */
void drawStatusBar(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    WouoUI_CanvasDrawBMP(&canvas, 0, kHeaderTextY, kIcon8H, kIcon8H, icons::kSat8x8.data(), 1U);
    drawStatusSatCount(canvas, state, vm);

    if (state.hasCheckWarning) {
        WouoUI_CanvasDrawBMP(&canvas, kStatusWarnX, kHeaderTextY, kIcon7W, kIcon8H,
                             icons::kWarn7x8.data(), 1U);
    }

    drawStatusDiff(canvas, vm);

    const int16_t radioX = cellularIcon(vm.net) == CellularIcon::kHidden
                               ? kStatusRadioWithoutCellularX
                               : kStatusRadioWithCellularX;
    drawStatusRadio(canvas, radioX, vm);

    drawCellularIcon(canvas, state, vm.net);
    drawStatusCloud(canvas, vm.net);

    if (vm.usbPresent) {
        const auto &usbIcon = isEffectiveCharging(vm) ? icons::kBolt5x8 : icons::kPlug5x8;
        WouoUI_CanvasDrawBMP(&canvas, kStatusBoltX, kHeaderTextY, kBoltW, kIcon8H, usbIcon.data(),
                             1U);
    }
    drawBatteryIcon(canvas, kStatusBatIconX, kHeaderTextY, state.batBars);
    drawDashedRule(canvas, kHeaderLineY);
}

/**
 * @brief 绘制统一子页 10 px 合并页头：`< 标题` + 右侧解状态徽章 + 迷你电池 + y=10 虚线。
 *        光标循环到页头（下标 == 行数）时整条页头反色并保留原 `< 标题` 与状态，双击返回上一级。
 * @param canvas: 目标画布。
 * @param page: 子页页面枚举。
 * @param state: 渲染状态（subSelected 判定页头焦点）。
 * @param vm: 视图数据。
 * @note 不分配堆。
 */
void drawSubHeader(Canvas &canvas, OledPage page, const UiRenderState &state,
                   const ViewModel &vm) noexcept
{
    const uint8_t rows = subListRowCount(page, vm);
    const bool focused = rows > 0U && state.subSelected >= rows;
    if (focused) {
        WouoUI_CanvasDrawRBox(&canvas, 0, 0, kCanvasW, kHeaderLineY, 0U);
        WouoUI_GraphSetPenColor(0U);
    }
    std::array<char, kShortBufBytes> title{};
    OledFmt{title}.text("< ").text(subHeaderTitle(page));
    drawText(canvas, kSubHeaderTitleX, kHeaderTextY, Font_6_8, viewOf(title));
    const char *const badge = dialHeroBadge(vm);
    const auto badgeW = pixels(WouoUI_GetStrWidth(badge, Font_6_8));
    drawText(canvas, pixels(kSubHeaderBadgeRight - badgeW), kHeaderTextY, Font_6_8, badge);
    drawMiniBattery(canvas, kSubHeaderBatX, kHeaderTextY, state.batBars);
    if (focused) {
        WouoUI_GraphSetPenColor(1U);
    }
    drawDashedRule(canvas, kHeaderLineY);
}

/**
 * @brief 绘制统一子页全宽列表（3 行 × 17 px 可见 + 实心圆角反色胶囊光标 + 虚线轨道滚动条）
 * @param canvas: 目标画布
 * @param state: 渲染状态
 * @param rows: 列表项视图（不含页头 BACK）
 * @note 仅统一子页渲染函数调用，不分配堆。光标落在页头（subSelected >= 行数）时不画胶囊。
 */
void drawSubList(Canvas &canvas, const UiRenderState &state,
                 std::span<const SubListRow> rows) noexcept
{
    const Canvas listClip{
        .start_x = canvas.start_x,
        .start_y = pixels(canvas.start_y + kSubBodyY),
        .w = kSubListW,
        .h = kSubListH,
    };
    const bool capsule = !rows.empty() && (state.subSelected < rows.size());
    int16_t bandTop = kSubListH;
    int16_t bandBottom = kSubListH;
    const int16_t inset = state.squishInset;
    if (capsule) {
        const int16_t selY = pixels(state.subFocusY - state.subScrollY);
        const int16_t capY = pixels(selY + kSubCapsuleOffY + inset);
        bandTop = std::clamp<int16_t>(capY, 0, kSubListH);
        bandBottom = std::clamp<int16_t>(
            pixels(capY + kSubCapsuleH + state.subStretch - (2 * inset)), 0, kSubListH);
    }
    // 带外正常白字；带内先填实心胶囊再用黑字反色重绘，弹簧移动途中跨行文字也各自正确。
    drawSubRowsInBand(listClip, state, rows, 0, bandTop, false);
    drawSubRowsInBand(listClip, state, rows, bandBottom, kSubListH, false);
    if (capsule && (bandBottom > bandTop)) {
        Canvas fill = listClip;
        WouoUI_CanvasDrawRBox(&fill, inset, bandTop, pixels(kSubListW - (2 * inset)),
                              pixels(bandBottom - bandTop), kSubCapsuleR);
        drawSubRowsInBand(listClip, state, rows, bandTop, bandBottom, true);
    }
    if (rows.size() > kSubVisibleRows) {
        drawSubScrollbar(canvas, state.subScrollY, rows.size());
    }
}

/**
 * @brief 构造单条普通子页列表行
 * @param icon: 7×8 行图标（可为空指针）
 * @param label: 左侧名称（可为空串）
 * @param value: 右对齐值文本
 * @param action: 双击可执行动作时为 true，行尾画 `›`
 * @param signalBars: >= 0 时在值左侧绘制 4 格迷你信号条（0–4 格），-1 不绘制
 * @retval 填充好的 SubListRow
 * @note 纯辅助函数。
 */
SubListRow makeRow(const uint8_t *icon, const char *label, std::string_view value, bool action,
                   int8_t signalBars) noexcept
{
    return {.icon7x8 = icon,
            .label = label,
            .value = value,
            .action = action,
            .signalBars = signalBars};
}

} // namespace app::oled::render
