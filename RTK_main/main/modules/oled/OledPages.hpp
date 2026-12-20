// OLED 页面绘制和单键导航契约。堆档位：禁止区；不分配堆。
#pragma once

#include "modules/oled/OledUi.hpp"

namespace app::oled {
/** 页面渲染、单键动作及动态列表长度的共同入口。 */
struct OledPageDesc {
    OledPage id = OledPage::kSystemCheck;
    void (*renderFn)(Canvas &, const UiRenderState &, const ViewModel &) noexcept = nullptr;
    OledActionRequest (*onClickFn)(UiController &, ClickEvent, uint32_t,
                                   const ViewModel &) noexcept = nullptr;
    uint8_t (*rowCountFn)(const ViewModel &) noexcept = nullptr;

    /** @brief 按枚举查找页面。
     * @param page: 页面标识。
     * @retval 描述表项，未知页面返回空指针。
     */
    [[nodiscard]] static const OledPageDesc *find(OledPage page) noexcept;

    static constexpr auto kDialClick = [](UiController &ui, ClickEvent click, uint32_t nowMs,
                                          const ViewModel &) noexcept {
        ui.handleDialClick(click, nowMs);
        return OledActionRequest{};
    };
    static constexpr auto kListClick = [](UiController &ui, ClickEvent click, uint32_t nowMs,
                                          const ViewModel &vm) noexcept {
        return ui.handleSubListClick(click, nowMs, vm);
    };
    static constexpr auto kCheckClick = [](UiController &ui, ClickEvent click, uint32_t nowMs,
                                           const ViewModel &vm) noexcept {
        if (click == ClickEvent::kDouble) {
            ui.checkSm_.skip(vm);
            ui.hasWarning_ = ui.checkSm_.hasWarning();
            ui.page_ = OledPage::kDialplate;
            ui.dockSpring_.snap(ui.dockSlotRect(ui.dockSelected_).x);
            ui.transition_.start(TransitionKind::kSlideLeft, OledPage::kSystemCheck,
                                 OledPage::kDialplate, {}, nowMs);
        }
        return OledActionRequest{};
    };
    static constexpr auto kSatClick = [](UiController &ui, ClickEvent click, uint32_t nowMs,
                                         const ViewModel &) noexcept {
        if (click == ClickEvent::kDouble) {
            ui.squish_.trigger(nowMs);
            ui.leaveSubmenu(nowMs);
        } else if (click == ClickEvent::kSingle) {
            // satSubTab_ 仅取 0 或 1，异或 1 后窄化到 uint8_t 安全。
            ui.satSubTab_ = static_cast<uint8_t>(ui.satSubTab_ ^ 1U);
        }
        return OledActionRequest{};
    };
};
} // namespace app::oled
