// OLED WouoUI 图形渲染器（OL4，P2 精致视觉改版）：自检打勾动画、表盘（顶栏卫星/告警/差分/射频/4G/云/电源 /
// 大字精度 / 四角取景框 Dock）、统一全宽列表子页（10 px 合并页头 + 反色胶囊光标）、充电待机、长按胶囊浮层、
// 25% Bayer 弹窗、关机原因与图标里程碑、分级硬直角告警、展开错峰过渡。
// 仅 OLED 任务或主机测试单线程串行调用；无 IDF/硬件依赖，无浮点、不分配堆，非 ISR。
// 堆档位：禁止区；本文件不分配堆。
#include "cellular/NtripClient.hpp"
#include "modules/oled/OledUi.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

#include "def/NetStatusText.hpp"
#include "modules/oled/OledIcons.hpp"

namespace app::oled {
namespace {

constexpr int16_t kCanvasW = static_cast<int16_t>(kWidth);
constexpr int16_t kCanvasH = static_cast<int16_t>(kHeight);
constexpr char kMinPrintableAscii = ' ';
constexpr char kMaxPrintableAscii = '~';
constexpr uint8_t kMaxPercent = 100U;
constexpr uint32_t kMsPerSec = 1000U;
constexpr uint16_t kHdopScale = 100U;
constexpr uint16_t kDiffAgeScale = 10U;

// 通用 10 px 顶栏与基础布局像素常量。
constexpr int16_t kHeaderTextY = 1;
constexpr int16_t kHeaderLineY = 10;
constexpr int16_t kDockIconY = 47;
constexpr int16_t kDockIconSize = 16;
constexpr int16_t kDockLabelY = 37;
constexpr int16_t kDockBracketLen = 4; // 四角取景框每条边臂长（px）
constexpr uint8_t kDashStyle = 0x03U;  // 虚线样式：2 px 亮 + 2 px 灭
constexpr uint8_t kDashUnit = 4U;
constexpr int16_t kParallaxShiftPx = 42;
constexpr size_t kShortBufBytes = 16U;
constexpr size_t kGnssTagBufBytes = kGnssFwBufBytes + 16U;
constexpr size_t kWaitBufBytes = 12U;
constexpr size_t kSubSatHdrBufBytes = 20U;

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
constexpr int16_t kIcon7W = 7;
constexpr int16_t kIcon8H = 8;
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

// 表盘中部像素常量。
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
constexpr int16_t kModalMarqueeInsetX = 10; // px，弹窗内跑马灯左右缩进（避开弹窗边框）
constexpr uint8_t kProgressBarRadius = 3U;  // px，长按/OTA 进度条外框圆角
constexpr int16_t kDockPillH = 9;
// 统一子页框架（10 px 合并页头 + 全宽 3 行 × 17 px 列表 + 3 px 滚动条）像素常量。
constexpr int16_t kSubBodyY = 12;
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
constexpr size_t kIpv4TextBytes = 16U;
static_assert(kSubDeviceRows <= kMarqueeRowCount);
static_assert(kNetCellularRows <= kMarqueeRowCount);
static_assert(kSubPosRows <= kMarqueeRowCount);

// 卫星子页像素常量（页头复用 drawSubHeader `< SAT`，内容区顶部 12–19 显示子标签/卫星数/页点）。
constexpr int16_t kSubSatBarY = 12;
constexpr int16_t kSubSatCountY = 22;
constexpr int16_t kSubSatLabelY = 56;
constexpr int16_t kSubSatNoDataY = 36;
constexpr int16_t kSubSnrStartX = 4;
constexpr int16_t kSubSnrStepX = 15;
constexpr int16_t kSubSnrBarW = 10;
constexpr int16_t kSubSnrLetterOffX = 3;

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

// 关机页与弹窗/浮层像素常量。
constexpr int16_t kRingCx = 26;
constexpr int16_t kRingCy = 38;
constexpr int16_t kRingDotSize = 3;
constexpr int16_t kShutPctY = 34;
constexpr int16_t kShutRightX = 50;
constexpr int16_t kShutStageY = 17;
constexpr int16_t kShutBarY = 30;
constexpr int16_t kShutBarW = 74;
constexpr int16_t kShutFillX = 52;
constexpr int16_t kShutFillY = 32;
constexpr uint32_t kShutFillMaxW = 70U;
constexpr int16_t kShutStepsY = 44;
constexpr uint8_t kModalCornerR = 3U;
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
constexpr int16_t kShutPendingDotOffY = 3;
constexpr int16_t kHoldBoxY = 10;
constexpr int16_t kHoldBoxW = 116;
constexpr int16_t kHoldBoxH = 44;
constexpr int16_t kHoldCollapseMinW = 24;
constexpr int16_t kHoldContentMinH = 28;
constexpr int16_t kHoldTitleY = 5;
constexpr int16_t kHoldIconY = 17;
constexpr int16_t kHoldHintY = 34;

/** 统一子页列表项描述（零堆定长结构）。 */
struct SubListRow {
    const uint8_t *icon7x8 = nullptr;
    const char *label = ""; // 静态文本或 ViewModel 内 NUL 结尾缓冲。
    std::string_view value{};
    bool action = false;    // 双击可执行动作：行尾画 `›` 提示；只读行保持纯文本。
    int8_t signalBars = -1; // >= 0 时在右对齐值左侧绘制 4 格迷你信号条（0–4 格）。
};

/**
 * @brief 在 NUL 结尾字符数组中取得有效文本视图
 * @param buf: 字符数组
 * @retval 不含末尾 NUL 的字符串视图
 * @note 纯函数。
 */
[[nodiscard]] std::string_view viewOf(std::span<const char> buf) noexcept
{
    size_t len = 0U;
    while ((len < buf.size()) && (buf[len] != '\0')) {
        ++len;
    }
    return {buf.data(), len};
}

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
    const int16_t x = (static_cast<int32_t>(width) < canvas.w)
                          ? static_cast<int16_t>(
                                (static_cast<int32_t>(canvas.w) - static_cast<int32_t>(width)) / 2)
                          : int16_t{0};
    drawText(canvas, x, y, font, text);
}

enum class TextAlign : uint8_t { kLeft, kCenter, kRight };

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
    const auto bottom = std::min<int16_t>(static_cast<int16_t>(box.y + box.h), parent.h);
    if (text.empty() || box.w <= 0 || bottom <= top) {
        return;
    }
    // 文本来源均为有界字段，最宽小于 1 Ki 像素。
    const auto spare = static_cast<int16_t>(box.w - static_cast<int16_t>(text.size() * font.Width));
    int16_t x = 0;
    if (spare >= 0) {
        x = align == TextAlign::kCenter ? static_cast<int16_t>(spare / 2)
                                        : (align == TextAlign::kRight ? spare : int16_t{0});
    } else if (state.marquee != nullptr) {
        const auto shift =
            state.marquee->offset(field, text, static_cast<int16_t>(-spare), state.nowMs);
        // shift 非负且小于全文像素宽，跳过的完整字形在文本范围内。
        text.remove_prefix(static_cast<size_t>(shift / font.Width));
        x = static_cast<int16_t>(-(shift % font.Width));
    }
    Canvas clip{
        .start_x = static_cast<int16_t>(parent.start_x + box.x),
        .start_y = static_cast<int16_t>(parent.start_y + top),
        .w = static_cast<int16_t>(box.w - 1), // WouoUI 的横向裁剪包含右端坐标。
        .h = static_cast<int16_t>(bottom - top),
    };
    drawText(clip, x, static_cast<int16_t>(box.y - top), font, text);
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
        static_cast<void>(
            std::snprintf(text.data(), text.size(), "%u", static_cast<unsigned>(value)));
        drawText(clip, 0, y, Font_6_8, viewOf(text));
        return;
    }

    int16_t x = 0;
    for (const unsigned divisor : {kHundreds, kDecimalBase, 1U}) {
        const auto digit = (value / divisor) % kDecimalBase;
        // y 为动画帧偏移（±8 px），加 1 仍在 int16_t 安全范围。
        WouoUI_CanvasDrawBMP(&clip, x, static_cast<int16_t>(y + 1), kMiniDigitW, kMiniDigitH,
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
    Canvas clip{.start_x = static_cast<int16_t>(canvas.start_x + kStatusSatTextX),
                .start_y = static_cast<int16_t>(canvas.start_y + kHeaderTextY),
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
    const int16_t prevY = roll->increasing() ? static_cast<int16_t>(-offset) : offset;
    const int16_t curY = roll->increasing() ? static_cast<int16_t>(kIcon8H - offset)
                                            : static_cast<int16_t>(offset - kIcon8H);
    // NumberRoll 的卫星计数来源为 uint8_t。
    drawStatusSatNumber(clip, prevY, static_cast<uint8_t>(roll->previous()));
    drawStatusSatNumber(clip, curY, value);
}

/**
 * @brief 取得实际应点亮的格数（低电闪烁熄灭相位少画最后一格）
 * @param bars: 电量格结论
 * @retval 0..5 点亮格数
 */
[[nodiscard]] uint8_t visibleBars(const board::BatteryBarsView &bars) noexcept
{
    return (bars.blinkOff && bars.bars > 0U) ? static_cast<uint8_t>(bars.bars - 1U) : bars.bars;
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
    WouoUI_CanvasDrawLine_V(&canvas, static_cast<int16_t>(x + kBatTipX1),
                            static_cast<int16_t>(y + kBatTipY0),
                            static_cast<int16_t>(y + kBatTipY1));
    WouoUI_CanvasDrawLine_V(&canvas, static_cast<int16_t>(x + kBatTipX2),
                            static_cast<int16_t>(y + kBatTipY0),
                            static_cast<int16_t>(y + kBatTipY1));
    const uint8_t lit = visibleBars(bars);
    for (uint8_t i = 0U; i < lit; ++i) {
        WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>(x + kBatSegX0 + (i * kBatSegStepX)),
                              static_cast<int16_t>(y + kBatSegY), kBatSegW, kBatFillH, 0U);
    }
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
        const int16_t px = static_cast<int16_t>(cx + icons::kRingPts32[i].dx);
        const int16_t py = static_cast<int16_t>(cy + icons::kRingPts32[i].dy);
        if (i < litCount) {
            WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>(px - 1),
                                  static_cast<int16_t>(py - 1), kRingDotSize, kRingDotSize, 0U);
        } else if ((i & 1U) == 0U) {
            WouoUI_CanvasDrawPoint(&canvas, px, py);
        }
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
        // 格号 0..3，x/h/y 均在 0..127 安全范围内。
        const auto x = static_cast<int16_t>(kStatusCellularBarsX + i * kBarStepX);
        const auto h = std::max(kMinBarHeight, static_cast<int16_t>(2 + i * 2));
        const auto y = static_cast<int16_t>(kBarBottom - h);
        const bool lit =
            icon == CellularIcon::kSearching ? i == active : registered && i < state.cellularBars;
        if (lit) {
            WouoUI_CanvasDrawRBox(&canvas, x, y, kBarWidth, h, 0U);
        } else {
            // 两列画闭合轮廓会变成满格，留空右列中部便于区分未点亮的格。
            WouoUI_CanvasDrawLine_V(&canvas, x, y, kBarBottom - 1);
            // x ≤ 68，加 1 不溢出 int16_t。
            WouoUI_CanvasDrawPoint(&canvas, static_cast<int16_t>(x + 1), y);
            // x ≤ 68，加 1 不溢出 int16_t。
            WouoUI_CanvasDrawPoint(&canvas, static_cast<int16_t>(x + 1), kBarBottom - 1);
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
        // radioX ≤ 81，加 kStatusRadioCountOffX（9）仍在 0..127 范围内。
        WouoUI_CanvasDrawBMP(&canvas, static_cast<int16_t>(radioX + kStatusRadioCountOffX),
                             kStatusRadioCountY, kMiniDigitW, kMiniDigitH,
                             kMiniDigits3x5[digit].data(), 1U);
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
 * @brief 画整屏宽虚线分隔（2 px 亮 + 2 px 灭），表盘与子页页头共用。
 * @param canvas: 目标画布。
 * @param y: 虚线所在行。
 * @note 不分配堆。
 */
void drawDashedRule(Canvas &canvas, int16_t y) noexcept
{
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    WouoUI_GraphDrawDashedLine_H(&canvas, 0, static_cast<int16_t>(kCanvasW - 1), y, kDashStyle,
                                 kDashUnit);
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
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    WouoUI_CanvasDrawLine_V(&canvas, static_cast<int16_t>(x + kSubHeaderBatW),
                            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                            static_cast<int16_t>(y + 2), static_cast<int16_t>(y + 4));
    const uint8_t lit = visibleBars(bars);
    for (uint8_t i = 0U; i < lit; ++i) {
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>(x + 2 + (i * kSegStepX)),
                              // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                              static_cast<int16_t>(y + 2), kSegW, kSegH, 0U);
    }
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
    static_cast<void>(std::snprintf(title.data(), title.size(), "< %s", subHeaderTitle(page)));
    drawText(canvas, kSubHeaderTitleX, kHeaderTextY, Font_6_8, viewOf(title));
    const char *const badge = dialHeroBadge(vm);
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    const auto badgeW = static_cast<int16_t>(WouoUI_GetStrWidth(badge, Font_6_8));
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    drawText(canvas, static_cast<int16_t>(kSubHeaderBadgeRight - badgeW), kHeaderTextY, Font_6_8,
             badge);
    drawMiniBattery(canvas, kSubHeaderBatX, kHeaderTextY, state.batBars);
    if (focused) {
        WouoUI_GraphSetPenColor(1U);
    }
    drawDashedRule(canvas, kHeaderLineY);
}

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
    WouoUI_CanvasDrawLine_H(&logoClip, kLogoLineX0, static_cast<int16_t>(kCanvasW - kLogoLineInset),
                            kLogoLineY);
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
            .start_x = static_cast<int16_t>(canvas.start_x + kCheckIconX),
            .start_y = static_cast<int16_t>(canvas.start_y + rowY),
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
            static_cast<void>(
                std::snprintf(waitBuf.data(), waitBuf.size(), "%us", static_cast<unsigned>(waitS)));
            drawText(canvas, kCheckWaitX, rowY, Font_6_8, viewOf(waitBuf));
        }
        const size_t spinIdx = (state.nowMs / kSpinStepMs) % kSpinner.size();
        std::array<char, 2U> sp{kSpinner[spinIdx], '\0'};
        drawText(canvas, kCheckSpinX, rowY, Font_6_8, viewOf(sp));
    }
}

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
    static_cast<void>(std::snprintf(stepFrac.data(), stepFrac.size(), "%u/%u",
                                    static_cast<unsigned>(doneCount),
                                    static_cast<unsigned>(kCheckItemCount)));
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
        const auto rowY =
            static_cast<int16_t>(kCheckRowStartY + (static_cast<int16_t>(slot) * kCheckRowStepY));
        renderSystemCheckRow(canvas, idx, rowY, kNames[idx], state, vm);
    }
    for (int16_t y = kCheckScrollY0; y < (kCheckScrollY0 + kCheckScrollH);
         y = static_cast<int16_t>(y + 2)) {
        WouoUI_CanvasDrawPoint(&canvas, kCheckScrollX, y);
    }
    const auto thumbY =
        static_cast<int16_t>(kCheckScrollY0 + ((firstIdx > 0U) ? kCheckScrollShiftPx : 0));
    WouoUI_CanvasDrawRBox(&canvas, kCheckScrollX, thumbY, 2, kCheckScrollThumbH, 0U);
    uint32_t smoothUnits = static_cast<uint32_t>(doneCount) * kEaseScale;
    if ((phase == CheckPhase::kChecking) && (sm->itemStatus(doneCount) != CheckStatus::kPending)) {
        smoothUnits += easeOutCubic(state.nowMs - sm->itemResolvedMs(doneCount), kCheckTickAnimMs);
    }
    const auto fillW = static_cast<int16_t>((smoothUnits * kCheckBarFillMaxW) /
                                            (kCheckItemCount * static_cast<uint32_t>(kEaseScale)));
    drawBootCapsule(canvas, fillW);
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
    const unsigned used = vm.fixValid ? static_cast<unsigned>(vm.satsUsed) : 0U;
    std::array<char, kShortBufBytes> satBuf{};
    if (vm.satsVisible > 0U) {
        static_cast<void>(std::snprintf(satBuf.data(), satBuf.size(), "%u/%u", used,
                                        static_cast<unsigned>(vm.satsVisible)));
    } else {
        static_cast<void>(std::snprintf(satBuf.data(), satBuf.size(), "%u", used));
    }
    // 差分龄期单位 0.1 s，表盘只取整秒；无定位解或未知显示 `A--`。
    if (!vm.fixValid || (vm.diffAgeDs == gnss::kU16Unknown)) {
        static_cast<void>(std::snprintf(botOut.data(), botOut.size(), "%s A--", satBuf.data()));
    } else {
        static_cast<void>(std::snprintf(botOut.data(), botOut.size(), "%s A%us", satBuf.data(),
                                        static_cast<unsigned>(vm.diffAgeDs / kDiffAgeScale)));
    }
}

/**
 * @brief 格式化表盘右侧双行摘要文本
 * @param vm: 视图数据
 * @param[out] topOut: 顶行输出缓冲区
 * @param[out] botOut: 底行输出缓冲区
 * @note 仅 renderDialplate 调用，不分配堆。
 */
void formatDialRightInfo(const ViewModel &vm, std::span<char> topOut,
                         std::span<char> botOut) noexcept
{
    if (vm.workModeActive && (vm.workMode != WorkModeKind::kRover)) {
        static_cast<void>(std::snprintf(topOut.data(), topOut.size(), "%us",
                                        static_cast<unsigned>(vm.workModeElapsedS)));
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
    const int16_t nameW = static_cast<int16_t>(WouoUI_GetStrWidth(dockName, Font_6_8));
    const int16_t pillW = static_cast<int16_t>(nameW + 4);
    const int16_t centerX = static_cast<int16_t>(state.dockFocusX + (focus.w / 2));
    const int16_t pillX = std::clamp<int16_t>(static_cast<int16_t>(centerX - (pillW / 2)), 0,
                                              static_cast<int16_t>(kCanvasW - pillW));
    WouoUI_CanvasDrawRBox(&canvas, pillX, kDockPillY, pillW, kDockPillH, 0U);
    WouoUI_GraphSetPenColor(0U);
    drawText(canvas, static_cast<int16_t>(pillX + 2), kDockLabelY, Font_6_8, dockName);
    WouoUI_GraphSetPenColor(1U);
    const std::array<const uint8_t *, kCellularDockItemCount> kDockIcons{
        icons::kDockSat16x16.data(), icons::kDockPos16x16.data(), icons::kDockComm16x16.data(),
        icons::kDockDev16x16.data(), icons::kDockPwr16x16.data(), icons::kDockNet16x16.data(),
    };
    for (uint8_t i = 0U; i < count; ++i) {
        const auto slot = dockRect(i, cellular);
        const auto iconX = static_cast<int16_t>(slot.x + (slot.w - kDockIconSize) / 2);
        WouoUI_CanvasDrawBMP(&canvas, iconX, kDockIconY, kDockIconSize, kDockIconSize,
                             kDockIcons[i], 1U);
    }
    const int16_t inset = (state.page == OledPage::kDialplate) ? state.squishInset : 0;
    WouoUI_CanvasDrawBoxRightAngle(
        &canvas,
        static_cast<int16_t>(state.dockFocusX + inset), // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        static_cast<int16_t>(kDockY + inset), static_cast<int16_t>(focus.w - (2 * inset)),
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        static_cast<int16_t>(kDockH - (2 * inset)), static_cast<uint8_t>(kDockBracketLen));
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
        .start_x = static_cast<int16_t>(canvas.start_x + kDialHeroX),
        .start_y = static_cast<int16_t>(canvas.start_y + kDialHeroY),
        .w = kDialHeroW,
        .h = kDialHeroH,
    };
    if ((state.heroRollQ10 < kEaseScale) && (state.heroPrevBadge != nullptr)) {
        const int16_t offset = lerpFixed(0, kDialHeroH, state.heroRollQ10);
        drawText(heroClip, 0, static_cast<int16_t>(-offset), Font_12_24, state.heroPrevBadge);
        drawText(heroClip, 0, static_cast<int16_t>(kDialHeroH - offset), Font_12_24, badge);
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

/**
 * @brief 在行尾画 3×5 `›` 提示（双击可执行动作的行）。
 * @param canvas: 列表裁剪画布。
 * @param rowY: 本行顶边相对画布的偏移。
 * @note 仅 drawSubRow 调用。
 */
void drawRowChevron(Canvas &canvas, int16_t rowY) noexcept
{
    constexpr std::array<uint8_t, 3U> kChevron{0x11U, 0x0AU, 0x04U};
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    WouoUI_CanvasDrawBMP(&canvas, static_cast<int16_t>(canvas.w - kSubChevronRightInset),
                         // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                         static_cast<int16_t>(rowY + kSubChevronYOff), kSubChevronW, kSubChevronH,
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
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    const auto bottom = static_cast<int16_t>(y + kBaseOffY);
    for (uint8_t i = 0U; i < kSignalBarCount; ++i) {
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const auto barX = static_cast<int16_t>(x + (static_cast<int16_t>(i) * kBarStepX));
        if (i < bars) {
            const int16_t h = kHeights[i];
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            WouoUI_CanvasDrawRBox(&canvas, barX, static_cast<int16_t>(bottom - h), kBarW, h, 0U);
        } else {
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            WouoUI_CanvasDrawLine_H(&canvas, barX, static_cast<int16_t>(barX + kBarW - 1),
                                    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                                    static_cast<int16_t>(bottom - 1));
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
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    const int16_t contentY = static_cast<int16_t>(rowY + kSubRowTextYOff);
    if (row.icon7x8 != nullptr) {
        WouoUI_CanvasDrawBMP(&listClip, kSubRowIconX, contentY, kIcon7W, kIcon8H, row.icon7x8, 1U);
    }
    const int16_t labelX = row.icon7x8 != nullptr ? kSubRowLabelX : kSubRowPlainX;
    int16_t minValX = labelX;
    const std::string_view label{row.label};
    if (!label.empty()) {
        drawText(listClip, labelX, contentY, Font_6_8, label);
        // 标签均为固定短词，像素宽可收窄到 int16_t。
        const auto labelWidth = static_cast<int16_t>(label.size() * Font_6_8.Width);
        constexpr int16_t kLabelValueGap = 3; // px，标签与值之间最小留白
        minValX = static_cast<int16_t>(labelX + labelWidth +
                                       kLabelValueGap); // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    }
    if (row.action) {
        drawRowChevron(listClip, rowY);
    }
    // 挤压期间的胶囊边线内移，文字框也避开这两列。
    minValX = std::max<int16_t>(minValX, static_cast<int16_t>(1 + state.squishInset));
    const int16_t rightInset =
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        row.action ? static_cast<int16_t>(kSubChevronRightInset + 3) : kSubValueRightInset;
    const auto right = static_cast<int16_t>(
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        listClip.w - std::max(rightInset, static_cast<int16_t>(state.squishInset + 1)));
    if (row.signalBars >= 0) {
        constexpr int16_t kSigBarsW = 11;
        constexpr int16_t kSigBarsGap = 4;
        // 值文本长度有限，像素宽远小于 int16_t 上限
        const auto valW = static_cast<int16_t>(row.value.size() * Font_6_8.Width);
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const auto barsX = static_cast<int16_t>(right - valW - kSigBarsGap - kSigBarsW);
        if (barsX >= minValX) {
            // signalBars 已判定 >= 0 且上限为 kSignalBarCount(4)
            drawRowSignalBars(listClip, barsX, contentY, static_cast<uint8_t>(row.signalBars));
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            minValX = static_cast<int16_t>(barsX + kSigBarsW + kSigBarsGap);
        }
    }
    const auto width = static_cast<int16_t>(right - minValX);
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
         y = static_cast<int16_t>(y + 2)) {
        WouoUI_CanvasDrawPoint(&canvas, static_cast<int16_t>(kSubScrollX + 1), y);
    }
    const int16_t thumbH = std::max<int16_t>(
        kSubScrollMinThumbH, static_cast<int16_t>((kSubScrollTrackH * kSubVisibleRows) /
                                                  static_cast<int16_t>(rowCount)));
    const int16_t maxScrollPx =
        static_cast<int16_t>((static_cast<int16_t>(rowCount) - kSubVisibleRows) * kSubRowStepY);
    const int16_t clampedScroll = std::clamp<int16_t>(scrollY, 0, maxScrollPx);
    const int16_t travel = static_cast<int16_t>(kSubScrollTrackH - thumbH);
    const int16_t thumbY = static_cast<int16_t>(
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
                // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                .start_y = static_cast<int16_t>(listClip.start_y + top),
                .w = listClip.w,
                .h = static_cast<int16_t>(bottom - top)}; // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    if (inverted) {
        WouoUI_GraphSetPenColor(0U);
    }
    for (size_t i = 0U; i < rows.size(); ++i) {
        const int16_t stagger =
            (state.transition != nullptr)
                ? state.transition->rowOffsetY(state.nowMs, static_cast<uint8_t>(i))
                : 0;
        const int16_t rowY = static_cast<int16_t>((static_cast<int16_t>(i) * kSubRowStepY) -
                                                  state.subScrollY + stagger);
        if ((rowY >= bottom) || ((rowY + kSubRowStepY) <= top)) {
            continue;
        }
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        drawSubRow(band, rows[i], static_cast<int16_t>(rowY - top), state,
                   static_cast<MarqueeField>(i));
    }
    WouoUI_GraphSetPenColor(1U);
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
        .start_y =
            static_cast<int16_t>(canvas.start_y + kSubBodyY), // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        .w = kSubListW,
        .h = kSubListH,
    };
    const bool capsule = !rows.empty() && (state.subSelected < rows.size());
    int16_t bandTop = kSubListH;
    int16_t bandBottom = kSubListH;
    const int16_t inset = state.squishInset;
    if (capsule) {
        const int16_t selY = static_cast<int16_t>(state.subFocusY - state.subScrollY);
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const int16_t capY = static_cast<int16_t>(selY + kSubCapsuleOffY + inset);
        bandTop = std::clamp<int16_t>(capY, 0, kSubListH);
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        bandBottom = std::clamp<int16_t>(static_cast<int16_t>(capY + kSubCapsuleH - (2 * inset)), 0,
                                         kSubListH);
    }
    // 带外正常白字；带内先填实心胶囊再用黑字反色重绘，弹簧移动途中跨行文字也各自正确。
    drawSubRowsInBand(listClip, state, rows, 0, bandTop, false);
    drawSubRowsInBand(listClip, state, rows, bandBottom, kSubListH, false);
    if (capsule && (bandBottom > bandTop)) {
        Canvas fill = listClip;
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        WouoUI_CanvasDrawRBox(&fill, inset, bandTop, static_cast<int16_t>(kSubListW - (2 * inset)),
                              // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                              static_cast<int16_t>(bandBottom - bandTop), kSubCapsuleR);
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
[[nodiscard]] SubListRow makeRow(const uint8_t *icon, const char *label, std::string_view value,
                                 bool action = false, int8_t signalBars = -1) noexcept
{
    return {.icon7x8 = icon,
            .label = label,
            .value = value,
            .action = action,
            .signalBars = signalBars};
}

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
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const auto textY = static_cast<int16_t>(kRowY0 + (static_cast<int16_t>(i) * kRowStepY));
        const SatGroupStat &g = vm.satGroups[i];
        drawText(canvas, kLabelX, textY, Font_6_8, kLabels[i]);
        const uint8_t visClamped = std::min(g.visible, kMaxScaleSats);
        const uint8_t usedClamped = std::min(g.used, visClamped);
        const auto visW =
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            static_cast<int16_t>((static_cast<uint32_t>(visClamped) * kBarMaxW) / kMaxScaleSats);
        const auto usedW =
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            static_cast<int16_t>((static_cast<uint32_t>(usedClamped) * kBarMaxW) / kMaxScaleSats);
        // 圆角框宽度不足 3 px 时 WouoUI 圆角会退化，改画起点刻度。
        constexpr int16_t kMinRBoxW = 3;
        constexpr int16_t kStartTickH = 5;
        if (visW >= kMinRBoxW) {
            WouoUI_CanvasDrawRBoxEmpty(&canvas, kBarX, textY, visW, kBarH, 1U);
        } else {
            // 无可见卫星时只留 1 px 起点刻度，保持行对齐。
            WouoUI_CanvasDrawLine_V(
                &canvas, kBarX, static_cast<int16_t>(textY + 1), // 坐标 ≤ 128 px，不溢出
                static_cast<int16_t>(textY + kStartTickH)); // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        }
        if (usedW >= kMinRBoxW) {
            WouoUI_CanvasDrawRBox(&canvas, kBarX, textY, usedW, kBarH, 1U);
        }
        std::array<char, 8U> cnt{};
        static_cast<void>(std::snprintf(cnt.data(), cnt.size(), "%u/%u",
                                        static_cast<unsigned>(g.used),
                                        static_cast<unsigned>(g.visible)));
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const auto cntW = static_cast<int16_t>(WouoUI_GetStrWidth(cnt.data(), Font_6_8));
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        drawText(canvas, static_cast<int16_t>(kCountRight - cntW), textY, Font_6_8, viewOf(cnt));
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
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    WouoUI_GraphDrawDashedLine_H(&canvas, 0, static_cast<int16_t>(kCanvasW - 1), kRefY, kDashStyle,
                                 kDashUnit);
    for (size_t i = 0U; i < vm.topSnrCount; ++i) {
        const auto barX =
            static_cast<int16_t>(kSubSnrStartX + (static_cast<int16_t>(i) * kSubSnrStepX));
        const SatSnrItem &item = vm.topSnr[i];
        const uint8_t snrClamped = std::min(item.snrDbhz, kSnrMaxDb);
        const auto barH =
            static_cast<int16_t>((static_cast<uint32_t>(snrClamped) * kSnrMaxH) / kSnrMaxDb);
        std::array<char, 4U> valBuf{};
        static_cast<void>(
            std::snprintf(valBuf.data(), valBuf.size(), "%u", static_cast<unsigned>(item.snrDbhz)));
        drawText(canvas, barX, kSubSatCountY, Font_6_8, viewOf(valBuf));
        if (barH > 0) {
            if (item.used) {
                WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>(barX + 1),
                                      static_cast<int16_t>(kSnrBottomY - barH), kSubSnrBarW, barH,
                                      0U);
            } else {
                WouoUI_CanvasDrawRBoxEmpty(&canvas, static_cast<int16_t>(barX + 1),
                                           static_cast<int16_t>(kSnrBottomY - barH), kSubSnrBarW,
                                           barH, 0U);
            }
        }
        std::array<char, 2U> letter{item.sysLetter, '\0'};
        drawText(canvas, static_cast<int16_t>(barX + kSubSnrLetterOffX), kSubSatLabelY, Font_6_8,
                 viewOf(letter));
    }
}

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
    const auto used = vm.fixValid ? static_cast<unsigned>(vm.satsUsed) : 0U;
    const auto visible = static_cast<unsigned>(vm.satsVisible);
    static_cast<void>(std::snprintf(subTitle.data(), subTitle.size(), "%s %u/%u",
                                    sys ? "SYS" : "CN0", used, visible));
    drawText(canvas, kBarTextX, kSubSatBarY, Font_6_8, viewOf(subTitle));
    for (int16_t i = 0; i < 2; ++i) {
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const auto x = static_cast<int16_t>(kPageDotX0 + (i * kPageDotStepX));
        if (i == static_cast<int16_t>(state.satSubTab)) { // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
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
 * @note 内联使定位行缓冲与互斥页面共用栈帧；不分配堆。
 */
[[gnu::always_inline]] inline void renderSubPos(Canvas &canvas, const UiRenderState &state,
                                                const ViewModel &vm) noexcept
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

    std::array<char, 8U> hdopStr{};
    std::array<char, 8U> ageStr{};
    if (!vm.fixValid || (vm.hdopX100 == gnss::kU16Unknown)) {
        sanitizeCopy("--", hdopStr);
    } else {
        static_cast<void>(std::snprintf(hdopStr.data(), hdopStr.size(), "%u.%02u",
                                        static_cast<unsigned>(vm.hdopX100 / kHdopScale),
                                        static_cast<unsigned>(vm.hdopX100 % kHdopScale)));
    }
    if (!vm.fixValid || (vm.diffAgeDs == gnss::kU16Unknown)) {
        sanitizeCopy("--", ageStr);
    } else {
        static_cast<void>(std::snprintf(ageStr.data(), ageStr.size(), "%u.%us",
                                        static_cast<unsigned>(vm.diffAgeDs / kDiffAgeScale),
                                        static_cast<unsigned>(vm.diffAgeDs % kDiffAgeScale)));
    }
    static_cast<void>(
        std::snprintf(dopBuf.data(), dopBuf.size(), "%s %s", hdopStr.data(), ageStr.data()));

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
 * @brief 绘制 Wi-Fi 模式 COMM 全宽列表：模式、客户端数、SSID 与 IP。
 * @param canvas: 目标画布。
 * @param state: 渲染状态。
 * @param vm: 已发布的 SoftAP 数据与客户端数。
 */
void renderCommWifi(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept
{
    std::array<char, kShortBufBytes> clients{};
    static_cast<void>(
        std::snprintf(clients.data(), clients.size(), "%u", static_cast<unsigned>(vm.wifiClients)));
    const auto ssid = vm.wifiReady ? viewOf(vm.wifiSsid) : std::string_view{"OFF"};
    std::array<char, kIpv4TextBytes> ip{};
    if (vm.wifiReady) {
        const auto [first, second, third, fourth] = vm.wifiIpv4;
        static_cast<void>(std::snprintf(ip.data(), ip.size(), "%u.%u.%u.%u",
                                        static_cast<unsigned>(first), static_cast<unsigned>(second),
                                        static_cast<unsigned>(third),
                                        static_cast<unsigned>(fourth)));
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
        const unsigned seconds = (static_cast<uint32_t>(remaining) - 1U) / kMsPerSec + 1U;
        static_cast<void>(std::snprintf(pairVal.data(), pairVal.size(), "%us", seconds));
    } else {
        sanitizeCopy("OPEN", pairVal);
    }
    // 设备行合并原左卡的连接数：多于 1 个会话时显示 `N CON`，否则显示对端名。
    std::array<char, kShortBufBytes> devVal{};
    const std::string_view peer = viewOf(vm.btPeerLabel);
    if (vm.btSessions > 1U) {
        static_cast<void>(std::snprintf(devVal.data(), devVal.size(), "%u CON",
                                        static_cast<unsigned>(vm.btSessions)));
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
        WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>(kStandbySegX0 + (i * kStandbySegStepX)),
                              kStandbySegY, kStandbySegW, kStandbySegH, 1U);
    }
}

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
    WouoUI_CanvasDrawBMP(&canvas, static_cast<int16_t>(kStandbyRingCx - 8),
                         static_cast<int16_t>(kStandbyRingCy - 8), kDockIconSize, kDockIconSize,
                         icons::kDockPwr16x16.data(), 1U);
    if (vm.keyHold.standbyConfirm || (state.rebootBanner == RebootBanner::kStarting)) {
        drawText(canvas, kStandbyStartingX, kStandbyHintY, Font_6_8, "STARTING");
    } else {
        drawText(canvas, kStandbyHintX, kStandbyHintY, Font_6_8, "HOLD 2s ON");
    }

    // 底部一行 FW / HW。
    WouoUI_CanvasDrawLine_H(&canvas, 0, static_cast<int16_t>(kCanvasW - 1), kStandbyFooterLineY);
    std::array<char, kFwVerBufBytes + kHwVerBufBytes + 8U> footer{};
    const std::string_view fw = viewOf(vm.fwVer);
    const std::string_view hw = viewOf(vm.hwVer);
    static_cast<void>(std::snprintf(
        footer.data(), footer.size(), "FW %.*s  HW %.*s",
        static_cast<int>(fw.empty() ? 2U : fw.size()), fw.empty() ? "--" : fw.data(),
        static_cast<int>(hw.empty() ? 2U : hw.size()), hw.empty() ? "--" : hw.data()));
    drawMarquee(canvas, {0, kStandbyFooterTextY, kCanvasW, kIcon8H}, Font_6_8, viewOf(footer),
                state, MarqueeField::kPrimary, TextAlign::kCenter);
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
        const auto bx = static_cast<int16_t>(kShutRightX + (static_cast<int16_t>(i) * kStepW));
        WouoUI_CanvasDrawBMP(&canvas, bx, kShutStepsY, kIcon7W, kIcon8H, items[i].icon, 1U);
        const auto markX = static_cast<int16_t>(bx + 9);
        if (items[i].deg) {
            WouoUI_CanvasDrawBMP(&canvas, markX, kShutStepsY, kIcon7W, kIcon8H,
                                 icons::kCross7x8.data(), 1U);
        } else if (items[i].ok) {
            WouoUI_CanvasDrawBMP(&canvas, markX, kShutStepsY, kIcon7W, kIcon8H,
                                 icons::kCheck7x8.data(), 1U);
        } else {
            WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>(markX + 2),
                                  static_cast<int16_t>(kShutStepsY + kShutPendingDotOffY), 2, 2,
                                  0U);
        }
    }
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
        const int16_t rx = (rw < kWidth) ? static_cast<int16_t>(kWidth - 1 - rw) : int16_t{0};
        drawText(canvas, rx, kHeaderTextY, Font_6_8, rightTag);
    }
    WouoUI_CanvasDrawLine_H(&canvas, 0, static_cast<int16_t>(kCanvasW - 1), kHeaderLineY);

    const uint8_t pct = std::min(state.shutdownPct, kMaxPercent);
    const uint16_t ringQ10 =
        static_cast<uint16_t>((static_cast<uint32_t>(pct) * kEaseScale) / kMaxPercent);
    drawProgressRing(canvas, kRingCx, kRingCy, ringQ10);

    std::array<char, 8U> pctBuf{};
    static_cast<void>(
        std::snprintf(pctBuf.data(), pctBuf.size(), "%u%%", static_cast<unsigned>(pct)));
    const uint16_t pw = WouoUI_GetStrWidth(pctBuf.data(), Font_6_8);
    const int16_t pctX = static_cast<int16_t>(kRingCx - static_cast<int16_t>(pw / 2U));
    drawText(canvas, pctX, kShutPctY, Font_6_8, viewOf(pctBuf));

    drawText(canvas, kShutRightX, kShutStageY, Font_6_8,
             shutdownStageText(vm.shutdownStage, vm.shutdownDoneMask, vm.shutdownDegradedMask,
                               vm.radioMode));
    WouoUI_CanvasDrawRBoxEmpty(&canvas, kShutRightX, kShutBarY, kShutBarW, 8, 2U);
    const auto barW =
        static_cast<int16_t>((static_cast<uint32_t>(pct) * kShutFillMaxW) / kMaxPercent);
    if (barW > 0) {
        WouoUI_CanvasDrawRBox(&canvas, kShutFillX, kShutFillY, barW, 4, 0U);
    }

    drawShutdownMilestones(canvas, vm);
}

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
    static_cast<void>(std::snprintf(
        peer.data(), peer.size(), "%02X:%02X:%02X", static_cast<unsigned>(pair.suffix[0]),
        static_cast<unsigned>(pair.suffix[1]), static_cast<unsigned>(pair.suffix[2])));
    drawMarquee(
        canvas,
        {kModalMarqueeInsetX, kPairModalPeerY, kCanvasW - (2 * kModalMarqueeInsetX), kIcon8H},
        Font_6_8, pair.name[0] != '\0' ? viewOf(pair.name) : viewOf(peer), state,
        MarqueeField::kPrimary, TextAlign::kCenter);
    if (pair.hasNumber) {
        static_cast<void>(
            std::snprintf(peer.data(), peer.size(), "%06u", static_cast<unsigned>(pair.number)));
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
    WouoUI_CanvasDrawRBox(
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        &canvas, static_cast<int16_t>(kModalBoxX - 1), static_cast<int16_t>(kModalBoxY - 1),
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        static_cast<int16_t>(kModalBoxW + 2), static_cast<int16_t>(kModalBoxH + 2), kModalGapR);
    WouoUI_GraphSetPenColor(1U);
    WouoUI_CanvasDrawRBoxEmpty(&canvas, kModalBoxX, kModalBoxY, kModalBoxW, kModalBoxH,
                               kModalCornerR);
    switch (state.modal) {
    case UiModal::kPowerOffConfirm: {
        constexpr int16_t kTitleGroupW = 7 + 4 + 60; // icon 7 + gap 4 + 10 chars * 6
        const int16_t gx = static_cast<int16_t>((kCanvasW - kTitleGroupW) / 2);
        WouoUI_CanvasDrawBMP(&canvas, gx, kPwrModalTitleY, kIcon7W, kIcon8H,
                             icons::kRowPwr7x8.data(), 1U);
        drawText(canvas, static_cast<int16_t>(gx + kPwrModalTextOffX), kPwrModalTitleY, Font_6_8,
                 "POWER OFF?");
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
        WouoUI_CanvasDrawRBoxEmpty(&canvas,
                                   // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                                   static_cast<int16_t>(kModalButtonX + (i * kModalOptionStepX)),
                                   kModalButtonY, kModalButtonW, kModalButtonH, kModalCornerR);
    }
    const int16_t inset = state.squishInset;
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    const int16_t focusX = static_cast<int16_t>(kModalButtonX + state.modalFocusX);
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    WouoUI_CanvasDrawRBox(
        &canvas, static_cast<int16_t>(focusX + inset), // 坐标 ≤ 128 px，不溢出
        static_cast<int16_t>(kModalButtonY + inset),   // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        static_cast<int16_t>(kModalButtonW - (2 * inset)),
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        static_cast<int16_t>(kModalButtonH - (2 * inset)), kModalCornerR);
    for (int16_t i = 0; i < 2; ++i) {
        Canvas label = canvas;
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        label.start_x = static_cast<int16_t>(kModalButtonX + (i * kModalOptionStepX));
        label.w = kModalButtonW;
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        const int16_t center = static_cast<int16_t>(label.start_x + (kModalButtonW / 2));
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
    const unsigned seconds = (rem + kMsPerSec - 1U) / kMsPerSec;
    static_cast<void>(std::snprintf(label.data(), label.size(), "%us", seconds));
    drawText(canvas, kPwrModalLabelX, kPwrModalTimerY, Font_6_8, viewOf(label));
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    for (int16_t x = 0; x < kPwrModalLineW; x = static_cast<int16_t>(x + 2)) {
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        WouoUI_CanvasDrawPoint(&canvas, static_cast<int16_t>(kPwrModalLineX + x), kPwrModalLineY);
    }
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    const auto fillW = static_cast<int16_t>(rem * kPwrModalLineW / kPowerOffConfirmMs);
    if (fillW > 0) {
        WouoUI_CanvasDrawLine_H(&canvas, kPwrModalLineX,
                                // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                                static_cast<int16_t>(kPwrModalLineX + fillW - 1), kPwrModalLineY);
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

[[nodiscard]] bool renderBaseUi(Canvas &canvas, const UiRenderState &state, const ViewModel &vm,
                                ScreenBuff &fb) noexcept;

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
    WouoUI_CanvasDrawRBoxEmpty(&canvas, 1, 1, static_cast<int16_t>(kCanvasW - 2),
                               static_cast<int16_t>(kCanvasH - 2), kModalCornerR);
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
    WouoUI_CanvasDrawBMP(&canvas, static_cast<int16_t>((kCanvasW - kDockIconSize) / 2),
                         kRebootIconY, kDockIconSize, kDockIconSize, icon, 1U);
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
    const int16_t x = static_cast<int16_t>((kCanvasW - w) / 2);
    const int16_t y = static_cast<int16_t>(kHoldBoxY + ((kHoldBoxH - h) / 2));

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
    const auto fillW = static_cast<int16_t>(
        (static_cast<uint32_t>(std::min(state.holdProgressQ10, kEaseScale)) * (kBarW - 4)) /
        kEaseScale);
    if (fillW > 0) {
        WouoUI_CanvasDrawRBox(&box, static_cast<int16_t>(kBarX + 2),
                              // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                              static_cast<int16_t>(kBarY + 2), fillW, 4, 1U);
    }
    drawCentered(box, kHoldHintY, Font_6_8, "RELEASE = CANCEL");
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
    // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
    WouoUI_CanvasDrawRBox(&canvas, static_cast<int16_t>((kCanvasW - kStripW) / 2),
                          // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                          static_cast<int16_t>(y - 2), kStripW, kStripH, 2U);
    WouoUI_GraphSetPenColor(0U);
    drawCentered(canvas, y, Font_6_8, kWarning);
    WouoUI_GraphSetPenColor(1U);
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
    // pct 最多 100，填充宽度不超过进度条内部。
    const auto fill = static_cast<int16_t>(pct * (kBar.w - 2 * kBarPadding) / kMaxPercent);
    if (fill > 0) {
        WouoUI_CanvasDrawRBox(&canvas, kBar.x + kBarPadding, kBar.y + kBarPadding, fill,
                              kBar.h - 2 * kBarPadding, 1U);
    }
    constexpr size_t kProgressTextBytes = 32U;
    std::array<char, kProgressTextBytes> text{};
    static_cast<void>(std::snprintf(text.data(), text.size(), "%u%%  %u/%u KB",
                                    static_cast<unsigned>(pct),
                                    static_cast<unsigned>(progress.receivedBytes / kBytesPerKb),
                                    static_cast<unsigned>(progress.totalBytes / kBytesPerKb)));
    drawCentered(canvas, kReceiveNumbersY, Font_6_8, viewOf(text));
    drawOtaWarning(canvas, kReceiveWarningY);
}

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
    static_cast<void>(std::snprintf(csq.data(), csq.size(), "%u", static_cast<unsigned>(net.csq)));
    static_cast<void>(std::snprintf(recovery.data(), recovery.size(), "L%u / %u",
                                    static_cast<unsigned>(net.recoveryLevel),
                                    static_cast<unsigned>(net.recoveryCount)));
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
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            WouoUI_CanvasDrawRBoxEmpty(&canvas, i, i, static_cast<int16_t>(kCanvasW - (2 * i)),
                                       // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
                                       static_cast<int16_t>(kCanvasH - (2 * i)), 0U);
        }
        if (titleBar) {
            // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
            WouoUI_CanvasDrawRBox(&canvas, 1, 1, static_cast<int16_t>(kCanvasW - 2), kTitleBarH,
                                  0U);
            WouoUI_GraphSetPenColor(0U);
        }
    }
    drawCentered(canvas, kTitleY, Font_8_16, content.title);
    WouoUI_GraphSetPenColor(fullInvert ? 0U : 1U);
    if (!titleBar) {
        const int16_t ruleInset = thickFrame ? kThickFrame : 1;
        // 坐标/尺寸 ≤ 128 px，不溢出 int16_t
        WouoUI_CanvasDrawLine_H(&canvas, ruleInset, static_cast<int16_t>(kCanvasW - 1 - ruleInset),
                                kRuleY);
    }
    WouoUI_CanvasDrawBMP(&canvas, kIconX, kIconY, icons::kAlarmIconSize, icons::kAlarmIconSize,
                         content.icon->data(), 1U);
    drawMarquee(canvas, {kDetailX, kDetailY, kDetailW, kIcon8H}, Font_6_8,
                content.detail.empty() ? "--" : content.detail, state, MarqueeField::kPrimary,
                TextAlign::kLeft);
    drawCentered(canvas, kAckY, Font_6_8, "PRESS = ACK");
    WouoUI_GraphSetPenColor(1U);
}

/**
 * @brief 将指定页面绘制到任意偏移与剪裁画布
 * @param canvas: 目标画布
 * @param page: 目标页面枚举
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 供静态渲染和过渡动画复用，不分配堆。
 */
void renderPageInto(Canvas &canvas, OledPage page, const UiRenderState &state,
                    const ViewModel &vm) noexcept
{
    switch (page) {
    case OledPage::kSystemCheck:
        renderSystemCheck(canvas, state, vm);
        break;
    case OledPage::kDialplate:
        renderDialplate(canvas, state, vm);
        break;
    case OledPage::kSubSat:
        renderSubSat(canvas, state, vm);
        break;
    case OledPage::kSubPos:
        renderSubPos(canvas, state, vm);
        break;
    case OledPage::kSubComm:
        renderComm(canvas, state, vm);
        break;
    case OledPage::kSubDevice:
        renderSubDevice(canvas, state, vm);
        break;
    case OledPage::kSubPower:
        renderSubPower(canvas, state, vm);
        break;
    case OledPage::kChargeStandby:
        renderChargeStandby(canvas, state, vm);
        break;
    case OledPage::kSubNet:
        renderNetSummary(canvas, state, vm.net);
        break;
    case OledPage::kNetCellular:
        renderNetCellular(canvas, state, vm.net);
        break;
    case OledPage::kNetNtrip:
        renderNetNtrip(canvas, state, vm.net);
        break;
    case OledPage::kNetMqtt:
        renderNetMqtt(canvas, state, vm);
        break;
    case OledPage::kAlarm:
        renderAlarm(canvas, state, *vm.alarm);
        break;
    case OledPage::kOta:
        renderOta(canvas, vm.otaProgress);
        break;
    case OledPage::kShutdown:
        renderShutdown(canvas, state, vm);
        break;
    default:
        renderDialplate(canvas, state, vm);
        break;
    }
}

/**
 * @brief 判断页面是否带顶部页头（表盘状态栏、卫星页头或统一子页合并页头）。
 * @param page: 页面枚举。
 * @retval true 带页头。
 * @note 纯函数。
 */
[[nodiscard]] bool pageHasHeader(OledPage page) noexcept
{
    return (page >= OledPage::kDialplate && page <= OledPage::kSubPower) || isNetPage(page);
}

/**
 * @brief 按页面绘制 10 px 页头：表盘状态栏 / 卫星页头 / 统一子页合并页头。
 * @param canvas: 目标画布。
 * @param page: 页头所属页面。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 * @note 仅 renderBaseUi 与滑入过渡调用。
 */
void drawPageHeader(Canvas &canvas, OledPage page, const UiRenderState &state,
                    const ViewModel &vm) noexcept
{
    if (page == OledPage::kDialplate) {
        drawStatusBar(canvas, state, vm);
    } else {
        drawSubHeader(canvas, page, state, vm);
    }
}

/**
 * @brief 渲染开机滑动视差过渡（旧页左移 1/3 视差，新页从右侧滑入）。
 * @param trans: 过渡动画状态。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 * @param fb: 当前帧缓冲。
 * @note 仅 renderUi 调用。
 */
void renderSlideLeft(const PageTransition &trans, const UiRenderState &state, const ViewModel &vm,
                     ScreenBuff &fb) noexcept
{
    const uint16_t prog = trans.progressQ10(state.nowMs);
    const auto pose = trans.pose(state.nowMs, {0, 0, kCanvasW, kCanvasH});
    const int16_t newX = pose.viewport.x;
    const int16_t oldX = lerpFixed(0, -kParallaxShiftPx, prog);

    Canvas oldCanvas{.start_x = oldX, .start_y = 0, .w = kCanvasW, .h = kCanvasH};
    renderPageInto(oldCanvas, trans.fromPage, state, vm);

    // 新页覆盖整个列高，以页内连续清零代替逐像素填充。
    for (auto &page : fb) {
        // newX 由屏宽插值限定在 0..kWidth。
        std::ranges::fill(std::span{page}.subspan(static_cast<size_t>(newX)), 0U);
    }
    Canvas full{.start_x = 0, .start_y = 0, .w = kCanvasW, .h = kCanvasH};
    if (newX > 0) {
        WouoUI_CanvasDrawLine_V(&full, newX, 0, static_cast<int16_t>(kCanvasH - 1));
    }

    Canvas newCanvas{.start_x = newX,
                     .start_y = pose.contentOffsetY,
                     .w = kCanvasW,
                     .h = static_cast<int16_t>(kCanvasH - pose.contentOffsetY)};
    drawPageHeader(newCanvas, trans.toPage, state, vm);
    renderPageInto(newCanvas, trans.toPage, state, vm);
}

constexpr size_t kRowsPerPage = 8U;
constexpr size_t kHeaderTailPage = kSubBodyY / kRowsPerPage;
constexpr uint8_t kHeaderTailMask = (1U << (kSubBodyY % kRowsPerPage)) - 1U;
constexpr unsigned kBodyHeadMask = 0xFFU ^ kHeaderTailMask;

/**
 * @brief 在原地将内容下移，在状态栏之下进行裁剪。
 * @param fb: 已渲染的帧缓冲。
 * @param rows: 下移像素行数。
 */
void shiftBodyDown(ScreenBuff &fb, size_t rows) noexcept
{
    const size_t wholePages = rows / kRowsPerPage;
    const size_t bits = rows % kRowsPerPage;
    for (size_t dest = kPages - 1U; dest >= kHeaderTailPage; --dest) {
        for (size_t x = 0U; x < kWidth; ++x) {
            unsigned content = 0U;
            if (dest >= kHeaderTailPage + wholePages) {
                const size_t src = dest - wholePages;
                const unsigned low =
                    src == kHeaderTailPage ? fb[src][x] & kBodyHeadMask : fb[src][x];
                content = low << bits;
                if (bits != 0U && src > kHeaderTailPage) {
                    const unsigned high = src - 1U == kHeaderTailPage
                                              ? fb[src - 1U][x] & kBodyHeadMask
                                              : fb[src - 1U][x];
                    content |= high >> (kRowsPerPage - bits);
                }
            }
            if (dest == kHeaderTailPage) {
                content |= fb[dest][x] & kHeaderTailMask;
            }
            // 位移可能跨页，当前页只保留低 8 位。
            fb[dest][x] = static_cast<uint8_t>(content);
        }
    }
}

/**
 * @brief 从底部收起旧内容，再推入新内容，每帧只绘制当前可见页。
 * @param canvas: 内容绘图所用的全屏坐标系。
 * @param trans: 转场状态。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 * @param fb: 唯一帧缓冲，顶部 12 行在转场期间保留。
 */
void renderIconMorph(Canvas &canvas, const PageTransition &trans, const UiRenderState &state,
                     const ViewModel &vm, ScreenBuff &fb) noexcept
{
    const uint32_t half = trans.durationMs / 2U;
    const uint32_t elapsed = std::min(state.nowMs - trans.startMs, trans.durationMs);
    const bool entering = elapsed >= half;
    const uint32_t distance = entering ? trans.durationMs - elapsed : elapsed;
    const size_t rows = (kHeight - kSubBodyY) * distance / std::max<uint32_t>(half, 1U);
    if (rows < kHeight - kSubBodyY) {
        renderPageInto(canvas, entering ? trans.toPage : trans.fromPage, state, vm);
        if (rows != 0U) {
            shiftBodyDown(fb, rows);
        }
    }
}

/**
 * @brief 绘制非弹窗页面及页面切换。
 * @param canvas: 全屏画布。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 * @param fb: 当前帧缓冲。
 * @retval 当前帧含页头。
 * @note 表盘与子页页头样式不同，展开/收回转场按前后半程分别绘制所属页头，故每帧整体重绘页头。
 */
[[nodiscard]] bool renderBaseUi(Canvas &canvas, const UiRenderState &state, const ViewModel &vm,
                                ScreenBuff &fb) noexcept
{
    const auto *trans = state.transition;
    if (trans != nullptr && trans->kind == TransitionKind::kSlideLeft) {
        WouoUI_BuffClear();
        renderSlideLeft(*trans, state, vm, fb);
        return false;
    }
    const bool showHeader = pageHasHeader(state.page);
    const bool morph = showHeader && trans != nullptr &&
                       (trans->kind == TransitionKind::kExpandFromIcon ||
                        trans->kind == TransitionKind::kCollapseToIcon);
    WouoUI_BuffClear();
    if (showHeader) {
        OledPage headerPage = state.page;
        if (morph) {
            const uint32_t half = trans->durationMs / 2U;
            const uint32_t elapsed = std::min(state.nowMs - trans->startMs, trans->durationMs);
            headerPage = elapsed >= half ? trans->toPage : trans->fromPage;
        }
        drawPageHeader(canvas, headerPage, state, vm);
    }
    if (morph) {
        renderIconMorph(canvas, *trans, state, vm, fb);
    } else {
        renderPageInto(canvas, state.page, state, vm);
    }
    return showHeader;
}

} // namespace

bool renderUi(const UiRenderState &state, const ViewModel &vm, ScreenBuff &fb,
              bool previousStatusBar, ModalFrame *modalFrame) noexcept
{
    // 页头每帧整体重绘（表盘/子页页头样式不同），不再复用上一帧页头。
    static_cast<void>(previousStatusBar);
    Pen pen{.color_mode = PEN_MODE_NORMAL, .color = PEN_COLOR_WHITE, .rev_color_flag = false};
    WouoUI_GraphSetBuff(&fb);
    WouoUI_GraphSetPen(&pen);
    WouoUI_GraphSetPenColor(1U);
    const bool showOtaSuccess =
        state.page == OledPage::kOta && vm.otaProgress.phase == ota::OtaPhase::kSuccess;
    const bool showRebootOverlay = !showOtaSuccess && (state.rebootBanner != RebootBanner::kNone) &&
                                   (state.rebootBanner != RebootBanner::kKeepFrame) &&
                                   (state.page != OledPage::kChargeStandby) &&
                                   (state.page != OledPage::kShutdown);
    const bool showModal = !showRebootOverlay && state.modal != UiModal::kNone;
    Canvas full{.start_x = 0, .start_y = 0, .w = kCanvasW, .h = kCanvasH};
    if (state.marquee != nullptr) {
        const bool stationaryPage =
            state.transition == nullptr || state.transition->kind == TransitionKind::kNone;
        state.marquee->begin(state.page, stationaryPage && !state.holdOverlayVisible &&
                                             state.rebootBanner == RebootBanner::kNone);
    }
    bool showStatusBar = false;
    if (showRebootOverlay) {
        WouoUI_BuffClear();
        renderRebootBanner(full, state.rebootBanner);
    } else if (showModal) {
        renderModal(full, state, vm, fb, modalFrame);
    } else {
        showStatusBar = renderBaseUi(full, state, vm, fb);
    }

    if (state.holdOverlayVisible) {
        renderHoldOverlay(state);
    }
    if (modalFrame != nullptr && (!showModal || state.holdOverlayVisible)) {
        modalFrame->modal = UiModal::kNone;
    }
    if (state.marquee != nullptr) {
        state.marquee->finish();
    }
    // 解除栈局部画笔注册，避免 WouoUI 静态 p_cur_pen 悬垂（ROL1-06）。
    WouoUI_GraphSetPen(nullptr);
    return showStatusBar && !state.holdOverlayVisible;
}

void renderPage(OledPage page, const ViewModel &vm, ScreenBuff &fb) noexcept
{
    UiRenderState st{};
    st.page = page;
    st.dockFocusX = kDockStartX;
    st.shutdownPct = shutdownTargetPercent(vm.shutdownStage, vm.shutdownDoneMask,
                                           vm.shutdownDoneCount, vm.shutdownTotalCount);
    static_cast<void>(renderUi(st, vm, fb));
}

void formatDialRightSummary(const ViewModel &vm, std::span<char> topOut,
                            std::span<char> botOut) noexcept
{
    formatDialRightInfo(vm, topOut, botOut);
}

} // namespace app::oled
