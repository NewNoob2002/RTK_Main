// OLED WouoUI 图形渲染器公共声明与基础常量（OL4，P2 精致视觉改版）。
// 仅 OLED 任务或主机测试单线程串行调用；无 IDF/硬件依赖，无浮点、不分配堆，非 ISR。
// 堆档位：禁止区；本文件不分配堆。
#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

#include "cellular/NtripClient.hpp"
#include "def/NetStatusText.hpp"
#include "modules/oled/OledFmt.hpp"
#include "modules/oled/OledIcons.hpp"
#include "modules/oled/OledUi.hpp"

namespace app::oled::render {

/**
 * @brief 将屏幕坐标、字形宽度或裁剪偏移转换为 WouoUI 像素单位。
 * @param value: 定长画布上的像素值。
 * @retval 有符号像素坐标。
 */
template <typename Integer> [[nodiscard]] constexpr int16_t pixels(Integer value) noexcept
{
    // 固定 128×64 画布和定长标签，偏移与字形总宽均在 int16_t 范围内。
    return static_cast<int16_t>(value);
}

// 128×64 固定屏幕尺寸，转为有符号像素坐标安全。
constexpr int16_t kCanvasW = pixels(kWidth);
constexpr int16_t kCanvasH = pixels(kHeight);
constexpr uint8_t kMaxPercent = 100U;
constexpr uint32_t kMsPerSec = 1000U;
constexpr uint16_t kHdopScale = 100U;
constexpr uint16_t kDiffAgeScale = 10U;

// 通用 10 px 顶栏与基础布局像素常量。
constexpr int16_t kHeaderTextY = 1;
constexpr int16_t kHeaderLineY = 10;
constexpr int16_t kDockIconSize = 16;
constexpr uint8_t kDashStyle = 0x03U; // 虚线样式：2 px 亮 + 2 px 灭
constexpr uint8_t kDashUnit = 4U;
constexpr size_t kShortBufBytes = 16U;
constexpr int16_t kIcon7W = 7;
constexpr int16_t kIcon8H = 8;
constexpr int16_t kSubBodyY = 12;
constexpr uint8_t kModalCornerR = 3U;

/** 统一子页列表项描述（零堆定长结构）。 */
struct SubListRow {
    const uint8_t *icon7x8 = nullptr;
    const char *label = ""; // 静态文本或 ViewModel 内 NUL 结尾缓冲。
    std::string_view value{};
    bool action = false;    // 双击可执行动作：行尾画 `›` 提示；只读行保持纯文本。
    int8_t signalBars = -1; // >= 0 时在右对齐值左侧绘制 4 格迷你信号条（0–4 格）。
};

enum class TextAlign : uint8_t { kLeft, kCenter, kRight };

[[nodiscard]] std::string_view viewOf(std::span<const char> buf) noexcept;
void drawText(Canvas &canvas, int16_t x, int16_t y, const sFONT &font,
              std::string_view text) noexcept;
void drawCentered(Canvas &canvas, int16_t y, const sFONT &font, std::string_view text) noexcept;
void drawMarquee(const Canvas &parent, Rect box, const sFONT &font, std::string_view text,
                 const UiRenderState &state, MarqueeField field, TextAlign align) noexcept;
[[nodiscard]] uint8_t visibleBars(const board::BatteryBarsView &bars) noexcept;
void drawProgressRing(Canvas &canvas, int16_t cx, int16_t cy, uint16_t progressQ10) noexcept;
void drawDashedRule(Canvas &canvas, int16_t y) noexcept;
void drawStatusBar(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void drawSubHeader(Canvas &canvas, OledPage page, const UiRenderState &state,
                   const ViewModel &vm) noexcept;
void drawSubList(Canvas &canvas, const UiRenderState &state,
                 std::span<const SubListRow> rows) noexcept;
[[nodiscard]] SubListRow makeRow(const uint8_t *icon, const char *label, std::string_view value,
                                 bool action = false, int8_t signalBars = -1) noexcept;

void renderSystemCheck(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void formatDialRightInfo(const ViewModel &vm, std::span<char> topOut,
                         std::span<char> botOut) noexcept;
void renderDialplate(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;

void renderSubSat(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void renderSubPos(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void renderComm(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void renderSubDevice(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void renderSubPower(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;

void renderChargeStandby(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void renderShutdown(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;

/**
 * @brief 对整帧做 25% Bayer 遮罩：2×2 有序抖动，每个单元熄灭 1 点（奇数列的奇数行）。
 * @param fb: 已绘制底层页面的帧缓冲。
 * @note 仅弹窗底层使用；告警页严禁调用（ADR-0020 §5.3 安全红线）。
 */
void applyBayer25(ScreenBuff &fb) noexcept;
void renderModal(Canvas &canvas, const UiRenderState &state, const ViewModel &vm, ScreenBuff &fb,
                 ModalFrame *previous) noexcept;
void renderRebootBanner(Canvas &canvas, RebootBanner banner) noexcept;
void renderHoldOverlay(const UiRenderState &state) noexcept;
void renderOta(Canvas &canvas, const ota::Progress &progress) noexcept;

void renderNetSummary(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept;
void renderNetCellular(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept;
void renderNetNtrip(Canvas &canvas, const UiRenderState &state, const NetView &net) noexcept;
void renderNetMqtt(Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept;
void renderAlarm(Canvas &canvas, const UiRenderState &state, const AlarmSnapshot &alarm) noexcept;

[[nodiscard]] bool renderBaseUi(Canvas &canvas, const UiRenderState &state, const ViewModel &vm,
                                ScreenBuff &fb) noexcept;

} // namespace app::oled::render
