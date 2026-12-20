// OLED 页面表驱动分发、过渡动画与渲染总入口。堆档位：禁止区；不分配堆。
#include "modules/oled/OledPages.hpp"
#include "modules/oled/OledRenderCommon.hpp"

#include <utility>

namespace app::oled {
namespace render {
namespace {

constexpr int16_t kParallaxShiftPx = 42;
constexpr size_t kRowsPerPage = 8U;
constexpr size_t kHeaderTailPage = kSubBodyY / kRowsPerPage;
constexpr uint8_t kHeaderTailMask = (1U << (kSubBodyY % kRowsPerPage)) - 1U;
constexpr unsigned kBodyHeadMask = 0xFFU ^ kHeaderTailMask;

template <uint8_t Rows> constexpr auto kRows = [](const ViewModel &) noexcept { return Rows; };
constexpr auto kList = OledPageDesc::kListClick;

constexpr auto kPageDescriptors = std::to_array<OledPageDesc>(
    {{OledPage::kSystemCheck, renderSystemCheck, OledPageDesc::kCheckClick},
     {OledPage::kDialplate, renderDialplate, OledPageDesc::kDialClick},
     {OledPage::kSubSat, renderSubSat, OledPageDesc::kSatClick},
     {OledPage::kSubPos, renderSubPos, kList, kRows<kSubPosRows>},
     {OledPage::kSubComm, renderComm, kList,
      [](const ViewModel &vm) noexcept -> uint8_t {
          return vm.radioMode == RadioMode::kWifiConfig ? kSubCommWifiRows : kSubCommBtRows;
      }},
     {OledPage::kSubDevice, renderSubDevice, kList, kRows<kSubDeviceRows>},
     {OledPage::kSubPower, renderSubPower, kList, kRows<kSubPowerRows>},
     {OledPage::kChargeStandby, renderChargeStandby},
     {OledPage::kShutdown, renderShutdown},
     {OledPage::kOta, [](Canvas &canvas, const UiRenderState &,
                         const ViewModel &vm) noexcept { renderOta(canvas, vm.otaProgress); }},
     {OledPage::kSubNet,
      [](Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept {
          renderNetSummary(canvas, state, vm.net);
      },
      kList, kRows<kSubNetRows>},
     {OledPage::kNetCellular,
      [](Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept {
          renderNetCellular(canvas, state, vm.net);
      },
      kList, kRows<kNetCellularRows>},
     {OledPage::kNetNtrip,
      [](Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept {
          renderNetNtrip(canvas, state, vm.net);
      },
      kList, kRows<kNetNtripRows>},
     {OledPage::kNetMqtt, renderNetMqtt, kList, kRows<kNetMqttRows>},
     {OledPage::kAlarm,
      [](Canvas &canvas, const UiRenderState &state, const ViewModel &vm) noexcept {
          renderAlarm(canvas, state, *vm.alarm);
      }}});

static_assert([] {
    for (size_t index = 0; index < kPageDescriptors.size(); ++index) {
        if (static_cast<size_t>(kPageDescriptors[index].id) != index) {
            return false;
        }
    }
    return true;
}());

/**
 * @brief 将指定页面绘制到任意偏移与剪裁画布
 * @param canvas: 目标画布
 * @param page: 目标页面枚举
 * @param state: 渲染状态
 * @param vm: 视图数据
 * @note 编译期展开描述表，使静态栈检查可以追踪各页面的直接调用。
 */
void renderPageInto(Canvas &canvas, OledPage page, const UiRenderState &state,
                    const ViewModel &vm) noexcept
{
    const auto dispatch = [&]<size_t... Index>(std::index_sequence<Index...>) {
        return ((page == kPageDescriptors[Index].id &&
                 (kPageDescriptors[Index].renderFn(canvas, state, vm), true)) ||
                ...);
    };
    if (!dispatch(std::make_index_sequence<std::size(kPageDescriptors)>{})) {
        renderDialplate(canvas, state, vm);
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
 * @note 仅 renderBaseUi 调用。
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
        WouoUI_CanvasDrawLine_V(&full, newX, 0, pixels(kCanvasH - 1));
    }

    Canvas newCanvas{.start_x = newX,
                     .start_y = pose.contentOffsetY,
                     .w = kCanvasW,
                     .h = pixels(kCanvasH - pose.contentOffsetY)};
    drawPageHeader(newCanvas, trans.toPage, state, vm);
    renderPageInto(newCanvas, trans.toPage, state, vm);
}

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

} // namespace

/**
 * @brief 绘制非弹窗页面及页面切换。
 * @param canvas: 全屏画布。
 * @param state: 渲染状态。
 * @param vm: 视图数据。
 * @param fb: 当前帧缓冲。
 * @retval 当前帧含页头。
 * @note 表盘与子页页头样式不同，展开/收回转场按前后半程分别绘制所属页头，故每帧整体重绘页头。
 */
bool renderBaseUi(Canvas &canvas, const UiRenderState &state, const ViewModel &vm,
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

} // namespace render

using namespace render;

const OledPageDesc *OledPageDesc::find(OledPage page) noexcept
{
    const auto index = static_cast<size_t>(page);
    return index < kPageDescriptors.size() ? &kPageDescriptors[index] : nullptr;
}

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
