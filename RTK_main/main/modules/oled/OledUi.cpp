// OLED 自检状态机、表盘/子菜单/关机控制器、纯整数格式化与卫星摘要实现（OL2）。
// 仅 OLED 任务或主机测试串行调用；无 IDF/硬件依赖，不分配堆，非 ISR。
// 堆档位：禁止区；本文件不分配堆。
#include "modules/oled/OledUi.hpp"

#include <algorithm>
#include <cstdio>

#include "fw/Sanitize.hpp"

namespace app::oled {
namespace {

constexpr uint32_t kFnvOffsetBasis = 2166136261U;
constexpr uint32_t kFnvPrime = 16777619U;
constexpr uint32_t kMvPerVolt = 1000U;
constexpr uint32_t kMvPerCentiVolt = 10U;
constexpr int64_t kE9Scale = 1000000000LL;
constexpr int64_t kE9ToMicroDeg = 1000LL; // 1e-9 度 -> 1e-6 度（保留 6 位小数）
constexpr int32_t kMmPerMeter = 1000;
constexpr int32_t kMmPerCentiMeter = 10;
constexpr uint16_t kCmPerMeter = 100U;
constexpr uint16_t kMaxDisplayAccCm = 9999U; // cm，>= 99.99 m（含 65534 饱和值）显示 ">99m"
constexpr uint16_t kHdopScale = 100U;
constexpr uint16_t kDiffAgeScale = 10U;
constexpr uint32_t kMsPerSec = 1000U;
constexpr uint32_t kSecPerMin = 60U;
constexpr uint32_t kSecPerHour = 3600U;
constexpr uint32_t kSecPerDay = 86400U;

constexpr size_t kSlotGps = 0U;
constexpr size_t kSlotBeidou = 1U;
constexpr size_t kSlotGlonass = 2U;
constexpr size_t kSlotGalileo = 3U;
constexpr size_t kCheckIdxPower = 0U;
constexpr size_t kCheckIdxNvs = 1U;
constexpr size_t kCheckIdxRadio = 2U;
constexpr size_t kCheckIdxCharger = 3U;
constexpr size_t kCheckIdxGnss = 4U;
constexpr uint8_t kDockIdxSat = 0U;
constexpr uint8_t kDockIdxPos = 1U;
constexpr uint8_t kDockIdxComm = 2U;
constexpr uint8_t kDockIdxDevice = 3U;
constexpr uint8_t kDockIdxPower = 4U;
constexpr uint8_t kDockIdxNet = kDockItemCount;

// 关机进度条目标步进百分比（与真实阶段和 fence 一一对应）。
constexpr uint8_t kPctAnnounce = 15U;
constexpr uint8_t kPctSaveStart = 30U;
constexpr uint8_t kPctSaveFences = 45U;
constexpr uint8_t kPctSaveDone = 55U;
constexpr uint8_t kPctQuiesceStart = 65U;
constexpr uint8_t kPctRadioDone = 80U;
constexpr uint8_t kPctCutPower = 92U;
constexpr uint8_t kPctCutPowerDone = 100U;
constexpr uint8_t kShutdownStepPerTick = 5U;

/**
 * @brief 将卫星星座枚举映射为柱状图槽位下标（0:GPS 1:BDS 2:GLO 3:GAL，其他返回 kConstellationSlots）
 * @param sys: 星座枚举
 * @retval 槽位下标或越界哨兵
 * @note 纯函数。
 */
[[nodiscard]] size_t constellationSlot(gnss::Constellation sys) noexcept
{
    switch (sys) {
    case gnss::Constellation::kGps:
        return kSlotGps;
    case gnss::Constellation::kBeidou:
        return kSlotBeidou;
    case gnss::Constellation::kGlonass:
        return kSlotGlonass;
    case gnss::Constellation::kGalileo:
        return kSlotGalileo;
    case gnss::Constellation::kQzss:
    case gnss::Constellation::kNavic:
    case gnss::Constellation::kSbas:
    case gnss::Constellation::kOther:
    case gnss::Constellation::kCount:
    default:
        return kConstellationSlots;
    }
}

/**
 * @brief 将卫星星座枚举映射为单字母缩写（G/C/R/E/J/I/S/O）
 * @param sys: 星座枚举
 * @retval 单字母缩写
 * @note 纯函数。
 */
[[nodiscard]] char constellationLetter(gnss::Constellation sys) noexcept
{
    switch (sys) {
    case gnss::Constellation::kGps:
        return 'G';
    case gnss::Constellation::kBeidou:
        return 'C';
    case gnss::Constellation::kGlonass:
        return 'R';
    case gnss::Constellation::kGalileo:
        return 'E';
    case gnss::Constellation::kQzss:
        return 'J';
    case gnss::Constellation::kNavic:
        return 'I';
    case gnss::Constellation::kSbas:
        return 'S';
    case gnss::Constellation::kOther:
    case gnss::Constellation::kCount:
    default:
        return 'O';
    }
}

/**
 * @brief 判断指定页面是否为可双击返回表盘的子菜单
 * @param page: 页面枚举
 * @retval true 处于子菜单
 * @retval false 非子菜单
 * @note 纯函数。
 */
[[nodiscard]] bool isSubmenuPage(OledPage page) noexcept
{
    return (page >= OledPage::kSubSat && page <= OledPage::kSubPower) || isNetPage(page);
}

} // namespace

/**
 * @brief 复位开机自检状态机至 Logo 展开阶段
 * @param nowMs: 当前单调时间（ms）
 */
void SystemCheckSm::reset(uint32_t nowMs) noexcept
{
    phase_ = CheckPhase::kLogo;
    items_.fill(CheckStatus::kPending);
    itemResolvedMs_.fill(nowMs);
    activeIdx_ = 0U;
    phaseStartMs_ = nowMs;
    stepStartMs_ = nowMs;
    stepResolvedMs_ = nowMs;
    stepResolved_ = false;
    hasWarning_ = false;
}

CheckStatus SystemCheckSm::evaluateItem(size_t idx, const ViewModel &vm,
                                        uint32_t elapsedMs) noexcept
{
    switch (idx) {
    case kCheckIdxPower: // 电源/电池
        return (vm.powerActive && vm.batteryAdcReady) ? CheckStatus::kOk : CheckStatus::kFail;
    case kCheckIdxNvs: // 存储 NVS
        return vm.nvsReady ? CheckStatus::kOk : CheckStatus::kFail;
    case kCheckIdxRadio: // 蓝牙或 Wi-Fi 射频
        if (vm.radioMode == RadioMode::kWifiConfig) {
            return vm.wifiReady ? CheckStatus::kOk : CheckStatus::kFail;
        }
        return vm.btReady ? CheckStatus::kOk : CheckStatus::kFail;
    case kCheckIdxCharger: // 充电芯片（无芯片显示 "-" 不算失败）
        return (vm.chargerPresent || vm.chargerOk) ? CheckStatus::kOk : CheckStatus::kAbsent;
    case kCheckIdxGnss: // GNSS 探测（型号/固件）
        if (!vm.gnssEnabled) {
            return CheckStatus::kAbsent;
        }
        if (isGnssRunningLike(vm.gnssState)) {
            return CheckStatus::kOk;
        }
        if (vm.gnssState == gnss::State::kFailed) {
            return CheckStatus::kFail;
        }
        if (elapsedMs >= kGnssWaitCapMs) {
            return CheckStatus::kFail;
        }
        return CheckStatus::kPending;
    default:
        return CheckStatus::kFail;
    }
}

void SystemCheckSm::skip(const ViewModel &vm) noexcept
{
    for (size_t i = 0U; i < kCheckItemCount; ++i) {
        if (items_[i] == CheckStatus::kPending) {
            items_[i] = evaluateItem(i, vm, 0U);
        }
        if (items_[i] == CheckStatus::kFail) {
            hasWarning_ = true;
        }
    }
    phase_ = CheckPhase::kDone;
}

/**
 * @brief 按当前只读快照推进自检一步（非阻塞）
 * @param nowMs: 当前单调时间（ms）
 * @param vm: 当前只读视图模型
 * @retval true 本轮刚进入 kDone
 * @retval false 仍在进行或此前已完成
 */
bool SystemCheckSm::step(uint32_t nowMs, const ViewModel &vm) noexcept
{
    switch (phase_) {
    case CheckPhase::kLogo:
        if ((nowMs - phaseStartMs_) >= (kLogoRevealMs + kLogoHoldMs)) {
            phase_ = CheckPhase::kChecking;
            activeIdx_ = 0U;
            stepStartMs_ = nowMs;
            stepResolved_ = false;
        }
        return false;
    case CheckPhase::kChecking: {
        const uint32_t elapsed = nowMs - stepStartMs_;
        if (!stepResolved_) {
            const CheckStatus st = evaluateItem(activeIdx_, vm, elapsed);
            items_[activeIdx_] = st;
            if (st == CheckStatus::kPending) {
                return false;
            }
            stepResolved_ = true;
            stepResolvedMs_ = nowMs;
            itemResolvedMs_[activeIdx_] = nowMs;
            if (st == CheckStatus::kFail) {
                hasWarning_ = true;
            }
        }
        if ((elapsed < kMinStepMs) || ((nowMs - stepResolvedMs_) < kResultHoldMs)) {
            return false;
        }
        ++activeIdx_;
        if (activeIdx_ >= kCheckItemCount) {
            phase_ = CheckPhase::kSummary;
            phaseStartMs_ = nowMs;
            return false;
        }
        stepStartMs_ = nowMs;
        stepResolved_ = false;
        return false;
    }
    case CheckPhase::kSummary:
        if ((nowMs - phaseStartMs_) >= kSummaryHoldMs) {
            phase_ = CheckPhase::kDone;
            return true;
        }
        return false;
    case CheckPhase::kDone:
    default:
        return false;
    }
}

uint16_t SystemCheckSm::logoRevealQ10(uint32_t nowMs) const noexcept
{
    if (phase_ != CheckPhase::kLogo) {
        return kEaseScale;
    }
    return easeOutCubic(nowMs - phaseStartMs_, kLogoRevealMs);
}

Rect UiController::dockSlotRect(uint8_t idx) const noexcept
{
    return dockRect(idx, cellularDock_);
}

OledPage UiController::dockTargetPage(uint8_t idx) noexcept
{
    switch (idx) {
    case kDockIdxSat:
        return OledPage::kSubSat;
    case kDockIdxPos:
        return OledPage::kSubPos;
    case kDockIdxComm:
        return OledPage::kSubComm;
    case kDockIdxDevice:
        return OledPage::kSubDevice;
    case kDockIdxPower:
        return OledPage::kSubPower;
    case kDockIdxNet:
        return OledPage::kSubNet;
    default:
        return OledPage::kSubSat;
    }
}

uint8_t subListRowCount(OledPage page, const ViewModel &vm) noexcept
{
    switch (page) {
    case OledPage::kSubPos:
        return kSubPosRows;
    case OledPage::kSubPower:
        return kSubPowerRows;
    case OledPage::kSubDevice:
        return kSubDeviceRows;
    case OledPage::kSubNet:
        return kSubNetRows;
    case OledPage::kNetCellular:
        return kNetCellularRows;
    case OledPage::kNetNtrip:
        return kNetNtripRows;
    case OledPage::kNetMqtt:
        return kNetMqttRows;
    case OledPage::kSubComm:
        return (vm.radioMode == RadioMode::kWifiConfig) ? kSubCommWifiRows : kSubCommBtRows;
    case OledPage::kSystemCheck:
    case OledPage::kDialplate:
    case OledPage::kSubSat:
    case OledPage::kChargeStandby:
    case OledPage::kShutdown:
    default:
        return 0U;
    }
}

/**
 * @brief 按启动运行档复位 UI 控制器
 * @param bootMode: 正常启动或充电待机
 * @param nowMs: 当前单调时间（ms）
 */
void UiController::reset(board::BootMode bootMode, uint32_t nowMs) noexcept
{
    bootMode_ = bootMode;
    dockSelected_ = 0U;
    subSelected_ = 0U;
    subScrollTop_ = 0U;
    pairDecisionSent_ = false;
    suppressedPairId_ = 0U;
    satSubTab_ = 0U;
    shutdownPct_ = 0U;
    lastStepMs_ = nowMs;
    lastActivityMs_ = nowMs;
    inShutdown_ = false;
    otaVisible_ = false;
    cellularDock_ = false;
    cellularBars_ = {};
    alarmVisible_ = AlarmKind::kNone;
    timedAlarm_ = AlarmKind::kNone;
    alarmFlashing_ = false;
    alarmSequence_ = 0U;
    acknowledgedAlarms_ = 0U;
    hasWarning_ = false;
    wifiConfirm_ = false;
    powerOffConfirm_ = false;
    powerOffConfirmStartMs_ = 0U;
    pairDialogId_ = 0U;
    holdOverlayActive_ = false;
    holdOverlayCollapsing_ = false;
    holdOverlayDismissed_ = false;
    holdProgressQ10_ = 0U;
    holdCollapseStartMs_ = 0U;
    standbyRingQ10_ = 0U;
    heroPrevBadge_ = nullptr;
    heroCurrBadge_ = nullptr;
    heroChangeStartMs_ = nowMs;
    heroRolling_ = false;
    rebootBanner_ = RebootBanner::kNone;
    click_.reset();
    transition_.clear();
    squish_.clear();
    dockSpring_.snap(dockSlotRect(0U).x);
    subFocusSpring_.snap(0);
    subScrollSpring_.snap(0);
    modalFocusSpring_.snap(0);
    satsRoll_.reset();
    bars_.reset();
    if (bootMode_ == board::BootMode::kChargeStandby) {
        page_ = OledPage::kChargeStandby;
    } else {
        page_ = OledPage::kSystemCheck;
        checkSm_.reset(nowMs);
    }
}

void UiController::dismissOverlays() noexcept
{
    click_.reset();
    transition_.clear();
    squish_.clear();
    wifiConfirm_ = false;
    powerOffConfirm_ = false;
    pairDialogId_ = 0U;
    holdOverlayActive_ = false;
    holdOverlayCollapsing_ = false;
    holdOverlayDismissed_ = false;
}

UiDecision UiController::stepShutdown(uint32_t nowMs, const ViewModel &vm) noexcept
{
    static_cast<void>(nowMs);
    UiDecision out{};
    dismissOverlays();
    otaVisible_ = false;
    alarmVisible_ = AlarmKind::kNone;
    inShutdown_ = true;
    page_ = OledPage::kShutdown;
    out.page = page_;

    const uint8_t finalBits = board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady) |
                              board::shutdownDoneBit(board::ShutdownDoneBit::kBatteryOffReady);
    const bool final = (vm.shutdownDoneMask & finalBits) != 0U;
    const uint8_t target = shutdownTargetPercent(vm.shutdownStage, vm.shutdownDoneMask,
                                                 vm.shutdownDoneCount, vm.shutdownTotalCount);
    if (final || (target <= shutdownPct_)) {
        shutdownPct_ = target;
    } else {
        const uint8_t stepAmt = static_cast<uint8_t>(
            std::min<unsigned>(kShutdownStepPerTick, static_cast<unsigned>(target - shutdownPct_)));
        shutdownPct_ = static_cast<uint8_t>(shutdownPct_ + stepAmt);
    }
    out.markShutdownFinalFrame = final;
    out.markRebootFinalFrame = (vm.rebootBanner != RebootBanner::kNone);
    out.animating = (shutdownPct_ < target);
    out.nextWaitMs = out.animating ? kAnimFramePeriodMs : kWaitForEvent;
    return out;
}

UiDecision UiController::stepChargeStandby(uint32_t nowMs, uint32_t dtMs,
                                           const ViewModel &vm) noexcept
{
    click_.reset();
    page_ = OledPage::kChargeStandby;
    const bool confirmed =
        vm.keyHold.standbyConfirm || (vm.rebootBanner == RebootBanner::kStarting);
    if (confirmed) {
        standbyRingQ10_ = kEaseScale;
    } else if (vm.keyHold.active) {
        const uint32_t heldMs = nowMs - vm.keyHold.startMs;
        const uint32_t thresh = std::max<uint32_t>(vm.keyHold.thresholdMs, 1U);
        const uint32_t clamped = std::min(heldMs, thresh);
        standbyRingQ10_ =
            static_cast<uint16_t>((static_cast<uint64_t>(clamped) * kEaseScale) / thresh);
    } else if (standbyRingQ10_ > 0U) {
        const uint32_t decay =
            static_cast<uint32_t>((static_cast<uint64_t>(dtMs) * kEaseScale) / kStandbyRingDecayMs);
        const uint16_t stepAmt =
            static_cast<uint16_t>(std::max<uint32_t>(decay, (dtMs > 0U) ? 1U : 0U));
        standbyRingQ10_ =
            (standbyRingQ10_ > stepAmt) ? static_cast<uint16_t>(standbyRingQ10_ - stepAmt) : 0U;
    }

    const bool fastAnim = vm.keyHold.active || ((standbyRingQ10_ > 0U) && !confirmed);
    uint32_t waitMs = kWaitForEvent;
    if (fastAnim) {
        waitMs = kAnimFramePeriodMs;
    } else {
        // 充电填充 / 低电闪烁 / 迟滞计时都是低帧率节拍，由电量格状态机给出下一次唤醒。
        waitMs = barsWaitMs(nowMs);
    }
    return UiDecision{
        .page = page_,
        .markRebootFinalFrame = (vm.rebootBanner != RebootBanner::kNone),
        .animating = fastAnim,
        .nextWaitMs = waitMs,
    };
}

void UiController::enterPowerOffConfirm(uint32_t nowMs) noexcept
{
    powerOffConfirm_ = true;
    resetModalFocus();
    powerOffConfirmStartMs_ = nowMs;
    wifiConfirm_ = false;
    pairDialogId_ = 0U;
    pairDecisionSent_ = false;
    holdOverlayActive_ = false;
    holdOverlayCollapsing_ = false;
    click_.reset();
    transition_.clear();
    lastActivityMs_ = nowMs;
}

void UiController::updateHoldOverlay(uint32_t nowMs, const ViewModel &vm,
                                     bool longKeyArrived) noexcept
{
    if (longKeyArrived) {
        holdOverlayDismissed_ = true;
        enterPowerOffConfirm(nowMs);
        return;
    }
    if (powerOffConfirm_) {
        if (!vm.keyHold.active) {
            holdOverlayDismissed_ = false;
        }
        if ((nowMs - powerOffConfirmStartMs_) >= kPowerOffConfirmMs) {
            powerOffConfirm_ = false;
            click_.reset();
            lastActivityMs_ = nowMs;
        }
        return;
    }
    if (!vm.keyHold.active) {
        holdOverlayDismissed_ = false;
        if (holdOverlayActive_) {
            holdOverlayActive_ = false;
            holdOverlayCollapsing_ = true;
            holdCollapseStartMs_ = nowMs;
        }
    } else if (!holdOverlayDismissed_) {
        const uint32_t heldMs = nowMs - vm.keyHold.startMs;
        if (heldMs >= board::kKeyHoldOverlayStartMs) {
            const uint32_t thresh =
                std::max<uint32_t>(vm.keyHold.thresholdMs, board::kKeyHoldOverlayStartMs + 1U);
            const uint32_t span = thresh - board::kKeyHoldOverlayStartMs;
            const uint32_t progMs = std::min(heldMs - board::kKeyHoldOverlayStartMs, span);
            holdOverlayActive_ = true;
            holdOverlayCollapsing_ = false;
            holdProgressQ10_ =
                static_cast<uint16_t>((static_cast<uint64_t>(progMs) * kEaseScale) / span);
            lastActivityMs_ = nowMs;
        }
    }
    if (holdOverlayCollapsing_ && ((nowMs - holdCollapseStartMs_) >= kHoldCollapseMs)) {
        holdOverlayCollapsing_ = false;
        holdProgressQ10_ = 0U;
    }
}

void UiController::leaveSubmenu(uint32_t nowMs) noexcept
{
    const OledPage from = page_;
    page_ = OledPage::kDialplate;
    dockSpring_.snap(dockSlotRect(dockSelected_).x);
    transition_.start(TransitionKind::kCollapseToIcon, from, OledPage::kDialplate,
                      dockSlotRect(dockSelected_), nowMs);
    lastActivityMs_ = nowMs;
}

void UiController::advanceSubFocus(uint8_t headerIdx) noexcept
{
    // 行号 ≤ 行数 ≤ 9，不溢出 uint8_t
    subSelected_ = (subSelected_ < headerIdx) ? static_cast<uint8_t>(subSelected_ + 1U) : 0U;
    if (subSelected_ == headerIdx) {
        // 页头取得焦点：胶囊光标隐藏，列表缓动回顶部，等待下一次单击从首行重新开始。
        subScrollTop_ = 0U;
        subFocusSpring_.snap(0);
    } else if (subSelected_ < subScrollTop_) {
        subScrollTop_ = subSelected_;
        // 滚动顶行 ≤ 行数 ≤ 9，加 3 行可见数仍在 uint8_t 内
    } else if (subSelected_ >= static_cast<uint8_t>(subScrollTop_ + kSubVisibleRows)) {
        // 本分支 subSelected_ ≥ 可见行数，相减不下溢且 ≤ 9
        subScrollTop_ = static_cast<uint8_t>(subSelected_ - kSubVisibleRows + 1U);
    }
    if (subSelected_ != headerIdx) {
        // 行号 ≤ 行数 ≤ 9，乘 17 px 仍在 int16_t 内
        subFocusSpring_.retarget(static_cast<int16_t>(subSelected_ * kSubRowStepY));
    }
    // 滚动顶行 ≤ 9，乘 17 px 仍在 int16_t 内
    subScrollSpring_.retarget(static_cast<int16_t>(subScrollTop_ * kSubRowStepY));
}

OledActionRequest UiController::activateCommRow(const ViewModel &vm) noexcept
{
    const bool wifi = vm.radioMode == RadioMode::kWifiConfig;
    if (subSelected_ == 0U) {
        if (wifi) {
            return {OledAction::kBluetooth};
        }
        if (vm.wifiSupported) {
            wifiConfirm_ = true;
            resetModalFocus();
            transition_.clear();
        }
    } else if (!wifi && (subSelected_ == 1U)) {
        return {OledAction::kTogglePair};
    }
    return {};
}

OledActionRequest UiController::handleSubListClick(ClickEvent click, uint32_t nowMs,
                                                   const ViewModel &vm) noexcept
{
    const uint8_t count = subListRowCount(page_, vm);
    if (count == 0U) {
        return {};
    }
    // 光标下标 0..count-1 为内容行，下标 == count 为页头返回项（方案 A，ADR-0020 §5.2）。
    const uint8_t headerIdx = count;
    if (click == ClickEvent::kSingle) {
        advanceSubFocus(headerIdx);
        return {};
    }
    if (click != ClickEvent::kDouble) {
        return {};
    }
    squish_.trigger(nowMs);
    if (subSelected_ >= headerIdx) {
        leaveSubPage(nowMs);
        return {};
    }
    if (page_ == OledPage::kSubNet) {
        constexpr std::array kDetails{OledPage::kNetCellular, OledPage::kNetNtrip,
                                      OledPage::kNetMqtt};
        if (subSelected_ < kDetails.size()) {
            page_ = kDetails[subSelected_];
            resetSubList();
            transition_.clear();
        }
        return {};
    }
    if (page_ == OledPage::kSubComm) {
        return activateCommRow(vm);
    }
    if (page_ == OledPage::kSubPower) {
        constexpr uint8_t kPowerOffRowIdx = 3U;
        if (subSelected_ == kPowerOffRowIdx) {
            enterPowerOffConfirm(nowMs);
            return {};
        }
        leaveSubPage(nowMs);
        return {};
    }
    // 位置、设备与 NET 详情页的只读信息行双击同样快捷返回上一级，页头返回也在上方统一处理。
    leaveSubPage(nowMs);
    return {};
}

void UiController::resetSubList(uint8_t selected) noexcept
{
    subSelected_ = selected;
    subScrollTop_ = 0U;
    subFocusSpring_.snap(static_cast<int16_t>(selected * kSubRowStepY));
    subScrollSpring_.snap(0);
}

void UiController::leaveSubPage(uint32_t nowMs) noexcept
{
    if (page_ >= OledPage::kNetCellular && page_ <= OledPage::kNetMqtt) {
        // 三个详情枚举连续，返回 NET 摘要时恢复原选中行。
        const auto selected = static_cast<uint8_t>(static_cast<unsigned>(page_) -
                                                   static_cast<unsigned>(OledPage::kNetCellular));
        page_ = OledPage::kSubNet;
        resetSubList(selected);
        transition_.clear();
        return;
    }
    leaveSubmenu(nowMs);
}

UiModal UiController::visibleModal() const noexcept
{
    if (powerOffConfirm_) {
        return UiModal::kPowerOffConfirm;
    }
    if (pairDialogId_ != 0U && !pairDecisionSent_) {
        return UiModal::kPair;
    }
    return wifiConfirm_ ? UiModal::kWifiConfirm : UiModal::kNone;
}

void UiController::resetModalFocus() noexcept
{
    modalFocusSpring_.snap(0);
    squish_.clear();
}

OledActionRequest UiController::handleModalClick(UiModal modal, ClickEvent click,
                                                 uint32_t nowMs) noexcept
{
    if (modal == UiModal::kPowerOffConfirm) {
        // OL7：关机弹窗只有一个确认项，单击或双击都确认；取消只靠 5 s 超时。
        click_.reset();
        resetModalFocus();
        powerOffConfirm_ = false;
        return {OledAction::kShutdownKey};
    }
    const bool accept = modalFocusSpring_.target() == kModalOptionStepX;
    if (click == ClickEvent::kSingle) {
        modalFocusSpring_.retarget(accept ? 0 : kModalOptionStepX);
        squish_.trigger(nowMs);
        return {};
    }
    click_.reset();
    resetModalFocus();
    switch (modal) {
    case UiModal::kPair:
        pairDecisionSent_ = true;
        return {accept ? OledAction::kPairAccept : OledAction::kPairReject, pairDialogId_};
    case UiModal::kWifiConfirm:
        wifiConfirm_ = false;
        return {accept ? OledAction::kWifi : OledAction::kNone};
    case UiModal::kNone:
    default:
        return {};
    }
}

void UiController::handleDialClick(ClickEvent click, uint32_t nowMs) noexcept
{
    if (click == ClickEvent::kSingle) {
        const auto count = cellularDock_ ? kCellularDockItemCount : kDockItemCount;
        dockSelected_ = static_cast<uint8_t>((dockSelected_ + 1U) % count);
        dockSpring_.retarget(dockSlotRect(dockSelected_).x);
        return;
    }
    if (click == ClickEvent::kDouble) {
        const OledPage target = dockTargetPage(dockSelected_);
        satSubTab_ = 0U;
        resetSubList();
        squish_.trigger(nowMs);
        transition_.start(TransitionKind::kExpandFromIcon, OledPage::kDialplate, target,
                          dockSlotRect(dockSelected_), nowMs);
        page_ = target;
    }
}

OledActionRequest UiController::dispatchClick(ClickEvent click, uint32_t nowMs,
                                              const ViewModel &vm) noexcept
{
    if (click == ClickEvent::kNone) {
        return {};
    }
    lastActivityMs_ = nowMs;
    if (!powerOffConfirm_ && pairDialogId_ != 0U && pairDecisionSent_) {
        return {}; // 等待配对判定出队，防止点击落到恢复中的页面。
    }
    if (const UiModal modal = visibleModal(); modal != UiModal::kNone) {
        return handleModalClick(modal, click, nowMs);
    }
    if (page_ == OledPage::kSystemCheck) {
        if (click == ClickEvent::kDouble) {
            checkSm_.skip(vm);
            hasWarning_ = checkSm_.hasWarning();
            page_ = OledPage::kDialplate;
            dockSpring_.snap(dockSlotRect(dockSelected_).x);
            transition_.start(TransitionKind::kSlideLeft, OledPage::kSystemCheck,
                              OledPage::kDialplate, {}, nowMs);
        }
        return {};
    }
    if (page_ == OledPage::kDialplate) {
        handleDialClick(click, nowMs);
        return {};
    }
    if (page_ == OledPage::kSubSat) {
        if (click == ClickEvent::kDouble) {
            squish_.trigger(nowMs);
            leaveSubmenu(nowMs);
        } else if (click == ClickEvent::kSingle) {
            satSubTab_ = static_cast<uint8_t>(satSubTab_ ^ 1U);
        }
        return {};
    }
    return isSubmenuPage(page_) ? handleSubListClick(click, nowMs, vm) : OledActionRequest{};
}

bool UiController::updatePairPrompt(uint32_t nowMs, const ViewModel &vm) noexcept
{
    if (powerOffConfirm_) {
        return false;
    }
    const bool available = vm.pairing.id != suppressedPairId_ &&
                           remainingMs(nowMs, vm.pairing.requestDeadlineMs) != 0U;
    const uint32_t id = available ? vm.pairing.id : 0U;
    if (id == pairDialogId_) {
        return false;
    }
    pairDialogId_ = id;
    pairDecisionSent_ = false;
    resetModalFocus();
    click_.reset();
    transition_.clear();
    lastActivityMs_ = nowMs;
    return true;
}

OledActionRequest UiController::handleInput(uint32_t nowMs, std::span<const uint32_t> times,
                                            const ViewModel &vm) noexcept
{
    if (updatePairPrompt(nowMs, vm)) {
        return {}; // 不把弹窗出现前的短按用于确认或拒绝。
    }
    // 防止无线模式异步切换导致子页选中项越界；越界时落到页头 BACK（下标 == 行数）。
    if (const uint8_t count = subListRowCount(page_, vm); count > 0U && subSelected_ > count) {
        subSelected_ = count;
        subScrollTop_ = 0U;
        subFocusSpring_.snap(0);
        subScrollSpring_.snap(0);
    }
    if (!times.empty()) {
        lastActivityMs_ = nowMs;
    }
    for (const uint32_t pressMs : times) {
        const UiModal before = visibleModal();
        if (const auto action = dispatchClick(click_.onPress(pressMs), nowMs, vm);
            action.action != OledAction::kNone || before != visibleModal()) {
            return action;
        }
    }
    return dispatchClick(click_.pollTimeout(nowMs), nowMs, vm);
}

void UiController::recoverFromShutdown() noexcept
{
    inShutdown_ = false;
    shutdownPct_ = 0U;
    click_.reset();
    squish_.clear();
    page_ = (bootMode_ == board::BootMode::kChargeStandby) ? OledPage::kChargeStandby
                                                           : OledPage::kDialplate;
    dockSpring_.snap(dockSlotRect(dockSelected_).x);
}

void UiController::updateHeroBadgeRoll(uint32_t nowMs, const ViewModel &vm) noexcept
{
    const char *const curBadge = dialHeroBadge(vm);
    if (heroCurrBadge_ == nullptr) {
        heroCurrBadge_ = curBadge;
        heroPrevBadge_ = curBadge;
        return;
    }
    if (curBadge != heroCurrBadge_) {
        heroPrevBadge_ = heroCurrBadge_;
        heroCurrBadge_ = curBadge;
        heroChangeStartMs_ = nowMs;
        heroRolling_ = true;
    } else if (heroRolling_ && ((nowMs - heroChangeStartMs_) >= kNumberRollMs)) {
        heroRolling_ = false;
        heroPrevBadge_ = heroCurrBadge_;
    }
}

uint32_t UiController::barsWaitMs(uint32_t nowMs) const noexcept
{
    const uint32_t wake = bars_.nextWakeMs(nowMs);
    return (wake == UINT32_MAX) ? kWaitForEvent : std::max<uint32_t>(wake, 1U);
}

UiDecision UiController::buildActiveDecision(uint32_t nowMs, const ViewModel &vm,
                                             bool animating) const noexcept
{
    UiDecision out{};
    out.page = page_;
    out.animating = animating;
    uint32_t waitMs = animating ? kAnimFramePeriodMs : barsWaitMs(nowMs);
    if (page_ != OledPage::kSystemCheck) {
        waitMs = std::min(waitMs, cellularWaitMs(nowMs, vm.net));
    }
    if (!powerOffConfirm_ && vm.keyHold.active && !holdOverlayDismissed_ && !holdOverlayActive_) {
        const uint32_t heldMs = nowMs - vm.keyHold.startMs;
        if (heldMs < board::kKeyHoldOverlayStartMs) {
            waitMs = std::min(waitMs, board::kKeyHoldOverlayStartMs - heldMs);
        }
    }
    if (isSubmenuPage(page_) && !wifiConfirm_ && !powerOffConfirm_ && pairDialogId_ == 0U &&
        !vm.keyHold.active && !holdOverlayActive_) {
        waitMs = std::min(waitMs, remainingMs(nowMs, lastActivityMs_ + kSubpageIdleTimeoutMs));
    }
    if (page_ == OledPage::kSubDevice || page_ == OledPage::kSubNet ||
        page_ == OledPage::kNetMqtt || (page_ == OledPage::kSubComm && vm.pairing.windowOpen)) {
        waitMs = std::min(waitMs, kMsPerSec - (nowMs % kMsPerSec));
    }
    if (powerOffConfirm_) {
        waitMs = std::min(waitMs, remainingMs(nowMs, powerOffConfirmStartMs_ + kPowerOffConfirmMs));
    } else if (pairDialogId_ != 0U) {
        waitMs = std::min(waitMs, remainingMs(nowMs, vm.pairing.requestDeadlineMs));
    }
    if (click_.pending()) {
        out.hasClickDeadline = true;
        out.clickDeadlineMs = click_.deadlineMs();
        waitMs = std::min(waitMs, click_.remainingMs(nowMs));
    }
    out.nextWaitMs = waitMs;
    return out;
}

UiDecision UiController::finishActiveStep(uint32_t nowMs, uint32_t dtMs,
                                          const ViewModel &vm) noexcept
{
    if ((page_ == OledPage::kSystemCheck) && (pairDialogId_ == 0U) && !powerOffConfirm_ &&
        checkSm_.step(nowMs, vm)) {
        hasWarning_ = checkSm_.hasWarning();
        page_ = OledPage::kDialplate;
        lastActivityMs_ = nowMs;
        dockSpring_.snap(dockSlotRect(dockSelected_).x);
        transition_.start(TransitionKind::kSlideLeft, OledPage::kSystemCheck, OledPage::kDialplate,
                          {}, nowMs);
    }
    if ((page_ != OledPage::kSystemCheck) && vm.gnssEnabled &&
        (vm.gnssState == gnss::State::kFailed)) {
        hasWarning_ = true;
    }
    updateHeroBadgeRoll(nowMs, vm);

    const bool noModal = !wifiConfirm_ && !powerOffConfirm_ && (pairDialogId_ == 0U);
    if (isSubmenuPage(page_) && noModal && !vm.keyHold.active && !holdOverlayActive_ &&
        ((nowMs - lastActivityMs_) >= kSubpageIdleTimeoutMs)) {
        leaveSubmenu(nowMs);
    }

    if (!noModal) {
        const bool modalAnimating = !modalFocusSpring_.settled() || squish_.pollActive(nowMs) ||
                                    holdOverlayActive_ || holdOverlayCollapsing_ ||
                                    powerOffConfirm_;
        return buildActiveDecision(nowMs, vm, modalAnimating);
    }

    dockSpring_.step(dtMs);
    subFocusSpring_.step(dtMs, FixedSpring::kRowStiffness, FixedSpring::kRowDamping);
    subScrollSpring_.step(dtMs, FixedSpring::kRowStiffness, FixedSpring::kRowDamping);

    const bool subSpring =
        isSubmenuPage(page_) && (!subFocusSpring_.settled() || !subScrollSpring_.settled());
    const bool springActive =
        ((page_ == OledPage::kDialplate) && !dockSpring_.settled()) || subSpring;
    const bool rollNow = satsRoll_.active(nowMs);
    const bool rollAnim = ((page_ == OledPage::kDialplate) && (rollNow || heroRolling_)) ||
                          (isSubmenuPage(page_) && rollNow);
    const bool animating = transition_.pollActive(nowMs) || squish_.pollActive(nowMs) ||
                           springActive ||
                           ((page_ == OledPage::kSystemCheck) && checkSm_.animating()) ||
                           rollAnim || holdOverlayActive_ || holdOverlayCollapsing_;
    return buildActiveDecision(nowMs, vm, animating);
}

uint32_t UiController::cellularWaitMs(uint32_t nowMs, const NetView &net) const noexcept
{
    if (cellularIcon(net) == CellularIcon::kSearching) {
        return kSignalSearchFrameMs - (nowMs % kSignalSearchFrameMs);
    }
    if (cellularBars_.shown < cellularBars_.candidate) {
        return remainingMs(nowMs, cellularBars_.sinceMs + kSignalRiseMs);
    }
    return kWaitForEvent;
}

/**
 * @brief 确认当前告警，保留同批次其余待处理告警。
 * @param nowMs: 单调毫秒。
 * @param[in,out] keys: 本帧收到的短按；覆盖变化或确认时丢弃。
 * @param vm: 当前告警批次与配对请求快照。
 * @retval 全屏告警决策，无告警时返回空值。
 * @note 仅 OLED 任务。
 */
std::optional<UiDecision> UiController::stepAlarm(uint32_t nowMs, std::span<const uint32_t> &keys,
                                                  const ViewModel &vm) noexcept
{
    const auto &alarm = *vm.alarm;
    const bool newBatch = alarm.sequence != alarmSequence_;
    if (newBatch) {
        alarmSequence_ = alarm.sequence;
        acknowledgedAlarms_ = 0U;
    }
    const auto next = highestAlarm(alarm.pending & ~acknowledgedAlarms_);
    if (next != AlarmKind::kNone) {
        suppressedPairId_ = vm.pairing.id; // 告警覆盖期间的请求由蓝牙端按原超时处理。
    }
    if (newBatch || next != alarmVisible_) {
        if (next != AlarmKind::kNone || alarmVisible_ != AlarmKind::kNone) {
            keys = {};
            dismissOverlays();
        }
        alarmVisible_ = next;
    }
    if (alarmVisible_ != AlarmKind::kNone && !keys.empty()) {
        acknowledgedAlarms_ |= alarmBit(alarmVisible_);
        alarmVisible_ = highestAlarm(alarm.pending & ~acknowledgedAlarms_);
        lastActivityMs_ = nowMs;
        keys = {};
    }
    if (alarmVisible_ == AlarmKind::kNone) {
        timedAlarm_ = AlarmKind::kNone;
        return std::nullopt;
    }
    if (newBatch || alarmVisible_ != timedAlarm_) {
        timedAlarm_ = alarmVisible_;
        alarmShownMs_ = nowMs;
        alarmFlashing_ = true;
    }
    // 到期后保持稳态，避免同一告警在单调计时回绕后重新闪烁。
    alarmFlashing_ = alarmFlashing_ && (nowMs - alarmShownMs_) < kAlarmFlashDurationMs;
    return UiDecision{.page = OledPage::kAlarm,
                      .animating = alarmFlashing_,
                      .nextWaitMs = alarmFlashing_ ? kAnimFramePeriodMs : kWaitForEvent};
}

std::optional<UiDecision> UiController::stepOta(uint32_t nowMs, const ViewModel &vm) noexcept
{
    const auto &ota = vm.otaProgress;
    using ota::OtaPhase;
    const uint32_t failureAge = nowMs - ota.changedMs;
    const bool showFailure =
        ota.phase == OtaPhase::kFailed && failureAge < ota::Progress::kFailureVisibleMs;
    if (ota.phase != OtaPhase::kReceiving && ota.phase != OtaPhase::kVerifying &&
        ota.phase != OtaPhase::kSuccess && !showFailure) {
        return std::nullopt;
    }
    dismissOverlays();
    suppressedPairId_ = vm.pairing.id; // 已覆盖的请求由蓝牙端按原超时处理。
    holdOverlayDismissed_ = vm.keyHold.active;
    otaVisible_ = true;
    alarmVisible_ = AlarmKind::kNone;
    return UiDecision{
        .page = OledPage::kOta,
        .markRebootFinalFrame = vm.rebootBanner != RebootBanner::kNone,
        .nextWaitMs = showFailure ? ota::Progress::kFailureVisibleMs - failureAge : kWaitForEvent,
    };
}

/**
 * @brief 推进一轮 UI 状态机、按生产时间戳消歧双击、动画物理与帧周期调度
 * @param nowMs: 当前单调时间（ms）
 * @param shortKeyTimes: 本轮自 UiEventBus 弹出的消抖短按生产时间戳序列
 * @param vm: 当前只读视图模型
 * @param longKeyArrived: 本轮是否收到长按 2.5 s 到达事件
 * @retval 本轮渲染页、USB 终帧通知、双击绝对截止与下一帧精确等待时长
 */
UiDecision UiController::step(uint32_t nowMs, std::span<const uint32_t> shortKeyTimes,
                              const ViewModel &vm, bool longKeyArrived) noexcept
{
    const uint32_t dtMs = nowMs - lastStepMs_;
    lastStepMs_ = nowMs;
    rebootBanner_ = vm.rebootBanner;
    cellularDock_ = vm.net.supported;
    const auto icon = cellularIcon(vm.net);
    const bool hasSignal = icon == CellularIcon::kSignal || icon == CellularIcon::kPdp;
    cellularBars_ = updateSignalBars(cellularBars_, hasSignal ? csqBars(vm.net.csq) : 0U, nowMs);

    if (vm.shutdownStage != board::ShutdownStage::kIdle) {
        return stepShutdown(nowMs, vm);
    }
    if (inShutdown_) {
        recoverFromShutdown();
        shortKeyTimes = {};
        longKeyArrived = false;
    }

    bars_.update(nowMs, board::BatteryBarsInput{.pct = vm.batteryPct,
                                                .usbPresent = vm.usbPresent,
                                                .charging = isEffectiveCharging(vm),
                                                .chargeFull = vm.chargeFull,
                                                .simSession = vm.batterySimSession});
    if (vm.gnssEnabled && isGnssRunningLike(vm.gnssState)) {
        satsRoll_.update(vm.fixValid ? static_cast<int32_t>(vm.satsUsed) : 0, nowMs);
    }
    if (bootMode_ == board::BootMode::kChargeStandby) {
        return stepChargeStandby(nowMs, dtMs, vm);
    }
    if (const auto ota = stepOta(nowMs, vm); ota.has_value()) {
        return *ota;
    }
    if (otaVisible_) {
        otaVisible_ = false;
        lastActivityMs_ = nowMs; // 恢复原页面，重新计时并丢弃覆盖期间排队的按键。
        shortKeyTimes = {};
        longKeyArrived = false;
    }
    if (vm.rebootBanner != RebootBanner::kNone) {
        alarmVisible_ = AlarmKind::kNone;
        dismissOverlays();
        return UiDecision{
            .page = page_,
            .markRebootFinalFrame = true,
            .nextWaitMs = kWaitForEvent,
        };
    }
    return stepActive(nowMs, dtMs, shortKeyTimes, vm, longKeyArrived);
}

UiDecision UiController::stepActive(uint32_t nowMs, uint32_t dtMs, std::span<const uint32_t> keys,
                                    const ViewModel &vm, bool longKeyArrived) noexcept
{
    const bool wasPowerOffConfirm = powerOffConfirm_;
    updateHoldOverlay(nowMs, vm, longKeyArrived);
    if (wasPowerOffConfirm != powerOffConfirm_ || longKeyArrived) {
        keys = {}; // 弹窗切换时丢弃旧上下文的待处理短按。
    }
    if (powerOffConfirm_) {
        alarmVisible_ = AlarmKind::kNone;
    } else if (const auto alarm = stepAlarm(nowMs, keys, vm); alarm.has_value()) {
        return *alarm;
    }
    // 必须先按生产顺序消费队列内全部消抖短按时间戳，再检查绝对截止，避免 OLED 刷屏延迟误拆双击（R2OL2-03）。
    modalFocusSpring_.step(dtMs, FixedSpring::kRowStiffness, FixedSpring::kRowDamping);
    const auto action = handleInput(nowMs, keys, vm);
    if (wasPowerOffConfirm && !powerOffConfirm_ && action.action == OledAction::kNone) {
        static_cast<void>(updatePairPrompt(nowMs, vm)); // 取消后立即显示已排队的配对请求。
    }
    auto out = finishActiveStep(nowMs, dtMs, vm);
    out.action = action;
    return out;
}

UiRenderState UiController::renderState(uint32_t nowMs) const noexcept
{
    const uint32_t confirmElapsed = powerOffConfirm_ ? (nowMs - powerOffConfirmStartMs_) : 0U;
    const uint32_t confirmRemain = (powerOffConfirm_ && (confirmElapsed < kPowerOffConfirmMs))
                                       ? (kPowerOffConfirmMs - confirmElapsed)
                                       : 0U;
    const uint16_t collapseQ10 =
        holdOverlayCollapsing_ ? easeOutCubic(nowMs - holdCollapseStartMs_, kHoldCollapseMs) : 0U;
    const uint16_t heroQ10 =
        heroRolling_ ? easeOutCubic(nowMs - heroChangeStartMs_, kNumberRollMs) : kEaseScale;
    const uint32_t alarmElapsed = nowMs - alarmShownMs_;
    const uint32_t alarmPeriod = alarmFlashPeriodMs(alarmVisible_);
    const bool alarmFlashing =
        alarmVisible_ != AlarmKind::kNone && alarmFlashing_ && alarmElapsed < kAlarmFlashDurationMs;
    return UiRenderState{
        .page = page(),
        .dockSelected = dockSelected_,
        .dockFocusX = dockSpring_.position(),
        .satSubTab = satSubTab_,
        .hasCheckWarning = hasWarning_,
        .shutdownPct = shutdownPct_,
        .subSelected = subSelected_,
        .subFocusY = subFocusSpring_.position(),
        .subScrollY = subScrollSpring_.position(),
        .squishInset = squish_.insetPx(nowMs),
        .holdOverlayVisible =
            alarmVisible_ == AlarmKind::kNone && (holdOverlayActive_ || holdOverlayCollapsing_),
        .holdOverlayCollapsing = holdOverlayCollapsing_,
        .holdProgressQ10 = holdProgressQ10_,
        .holdCollapseQ10 = collapseQ10,
        .powerOffRemainMs = confirmRemain,
        .standbyRingQ10 = standbyRingQ10_,
        .heroPrevBadge = heroPrevBadge_,
        .heroRollQ10 = heroQ10,
        .modal = visibleModal(),
        .modalFocusX = modalFocusSpring_.position(),
        .rebootBanner = rebootBanner_,
        .nowMs = nowMs,
        .checkSm = &checkSm_,
        .transition = &transition_,
        .satsRoll = &satsRoll_,
        .cellularBars = cellularBars_.shown,
        .alarm = alarmVisible_,
        .alarmFlashing = alarmFlashing,
        .alarmHighlighted = alarmFlashing && (alarmElapsed % alarmPeriod) < alarmPeriod / 2U,
        .batBars = bars_.view(nowMs),
    };
}

void FrameTracker::invalidate() noexcept
{
    validMask_ = 0U;
}

void FrameTracker::invalidatePage(uint8_t page) noexcept
{
    if (page < kPages) {
        // 页号小于 8，反码只保留低 8 位对应的页有效位。
        validMask_ &= static_cast<uint8_t>(~(1U << page));
    }
}

FrameTracker::Columns FrameTracker::dirtyColumns(uint8_t page,
                                                 std::span<const uint8_t, kWidth> data,
                                                 PageHashes &hashes, bool forceFull) const noexcept
{
    Columns dirty{};
    for (size_t block = 0U; block < hashes.size(); ++block) {
        uint32_t hash = kFnvOffsetBasis;
        for (const uint8_t value : data.subspan(block * kBlockWidth, kBlockWidth)) {
            hash = (hash ^ value) * kFnvPrime;
        }
        hashes[block] = hash;
        if (hash != committedHashes_[page][block]) {
            if (dirty.end == 0U) {
                dirty.first = block * kBlockWidth;
            }
            dirty.end = (block + 1U) * kBlockWidth;
        }
    }
    return (forceFull || (validMask_ & (1U << page)) == 0U) ? Columns{0U, kWidth} : dirty;
}

void FrameTracker::commitPage(uint8_t page, const PageHashes &hashes) noexcept
{
    committedHashes_[page] = hashes;
    // page < 8，位掩码转换安全。
    validMask_ |= static_cast<uint8_t>(1U << page);
}

void sanitizeCopy(std::string_view src, std::span<char> dst) noexcept
{
    static_cast<void>(fw::sanitizeDisplayAscii(src, dst, '?'));
}

AlarmSnapshot makeTestAlarm(std::string_view type) noexcept
{
    AlarmSnapshot sample{};
    if (type == "enter") {
        sample.pending = alarmBit(AlarmKind::kFenceEnter);
        sanitizeCopy("TEST FENCE", sample.fenceEnterName);
    } else if (type == "leave") {
        sample.pending = alarmBit(AlarmKind::kFenceExit);
        sanitizeCopy("TEST FENCE", sample.fenceExitName);
    } else if (type == "precision") {
        sample.pending = alarmBit(AlarmKind::kPrecisionLost);
    } else if (type == "lowbat") {
        sample.pending = alarmBit(AlarmKind::kLowBattery);
    } else if (type == "network") {
        sample.pending = alarmBit(AlarmKind::kNetwork);
    }
    return sample;
}

void formatLabelValue(std::string_view label, std::string_view value, std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    const std::string_view effective = value.empty() ? std::string_view{"--"} : value;
    const size_t maxChars = out.size() - 1U;
    size_t pos = 0U;
    const auto appendClean = [&](std::string_view part) noexcept {
        for (const char ch : part) {
            if (pos >= maxChars) {
                break;
            }
            const auto byte = static_cast<unsigned char>(ch);
            out[pos++] =
                (byte >= fw::kAsciiPrintableMin && byte <= fw::kAsciiPrintableMax) ? ch : '?';
        }
    };
    appendClean(label);
    if ((pos < maxChars) && !label.empty() && (label.back() != ' ')) {
        out[pos++] = ' ';
    }
    appendClean(effective);
    out[pos] = '\0';
}

void formatBatteryVoltage(uint32_t mv, std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    if (mv == 0U) {
        sanitizeCopy("--.-V", out);
        return;
    }
    const uint32_t volts = mv / kMvPerVolt;
    const uint32_t centi = (mv % kMvPerVolt) / kMvPerCentiVolt;
    static_cast<void>(std::snprintf(out.data(), out.size(), "%u.%02uV",
                                    static_cast<unsigned>(volts), static_cast<unsigned>(centi)));
}

bool formatHorizontalAcc(bool fixValid, uint32_t hAccMm, std::span<char> out) noexcept
{
    if (out.empty()) {
        return false;
    }
    if (!fixValid || (hAccMm == data::kUnknownHAccMm)) {
        out[0] = '\0';
        return false;
    }
    constexpr auto kMmPerCm = static_cast<uint32_t>(kMmPerCentiMeter);
    // 两位小数向上取整，非零的标准差至少显示 0.01m。
    const uint32_t hAccCm = hAccMm / kMmPerCm + ((hAccMm % kMmPerCm) != 0U ? 1U : 0U);
    if (hAccCm >= kMaxDisplayAccCm) {
        sanitizeCopy(">99m", out);
        return true;
    }
    static_cast<void>(std::snprintf(out.data(), out.size(), "%u.%02um",
                                    static_cast<unsigned>(hAccCm / kCmPerMeter),
                                    static_cast<unsigned>(hAccCm % kCmPerMeter)));
    return true;
}

void formatStatusUtc(const ViewModel &vm, std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    if (!vm.utcValid) {
        sanitizeCopy("--:--Z", out);
        return;
    }
    static_cast<void>(std::snprintf(out.data(), out.size(), "%02u:%02uZ",
                                    static_cast<unsigned>(vm.utcHour),
                                    static_cast<unsigned>(vm.utcMinute)));
}

void formatCoordE9(int64_t degE9, char posHemisphere, char negHemisphere, bool valid,
                   std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    if (!valid) {
        sanitizeCopy("--.------", out);
        return;
    }
    const bool neg = degE9 < 0;
    const uint64_t mag = neg ? (0ULL - static_cast<uint64_t>(degE9)) : static_cast<uint64_t>(degE9);
    const uint64_t deg = mag / static_cast<uint64_t>(kE9Scale);
    const uint64_t fracMicro =
        (mag % static_cast<uint64_t>(kE9Scale)) / static_cast<uint64_t>(kE9ToMicroDeg);
    const char hemi = neg ? negHemisphere : posHemisphere;
    static_cast<void>(std::snprintf(out.data(), out.size(), "%u.%06u%c", static_cast<unsigned>(deg),
                                    static_cast<unsigned>(fracMicro), hemi));
}

void formatAltMm(int32_t altMm, bool valid, std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    if (!valid) {
        sanitizeCopy("--.--m", out);
        return;
    }
    const bool neg = altMm < 0;
    const uint32_t mag =
        neg ? static_cast<uint32_t>(-static_cast<int64_t>(altMm)) : static_cast<uint32_t>(altMm);
    const uint32_t meters = mag / static_cast<uint32_t>(kMmPerMeter);
    const uint32_t cm =
        (mag % static_cast<uint32_t>(kMmPerMeter)) / static_cast<uint32_t>(kMmPerCentiMeter);
    static_cast<void>(std::snprintf(out.data(), out.size(), "%s%u.%02um", neg ? "-" : "",
                                    static_cast<unsigned>(meters), static_cast<unsigned>(cm)));
}

void formatHdopAge(uint16_t hdopX100, uint16_t diffAgeDs, bool valid, std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    std::array<char, 8U> hdopBuf{};
    std::array<char, 8U> ageBuf{};
    if (!valid || (hdopX100 == gnss::kU16Unknown)) {
        sanitizeCopy("--", hdopBuf);
    } else {
        static_cast<void>(std::snprintf(hdopBuf.data(), hdopBuf.size(), "%u.%02u",
                                        static_cast<unsigned>(hdopX100 / kHdopScale),
                                        static_cast<unsigned>(hdopX100 % kHdopScale)));
    }
    if (!valid || (diffAgeDs == gnss::kU16Unknown)) {
        sanitizeCopy("--", ageBuf);
    } else {
        static_cast<void>(std::snprintf(ageBuf.data(), ageBuf.size(), "%u.%us",
                                        static_cast<unsigned>(diffAgeDs / kDiffAgeScale),
                                        static_cast<unsigned>(diffAgeDs % kDiffAgeScale)));
    }
    static_cast<void>(
        std::snprintf(out.data(), out.size(), "HDOP %s AGE %s", hdopBuf.data(), ageBuf.data()));
}

void formatUptime(uint32_t uptimeMs, std::span<char> out) noexcept
{
    if (out.empty()) {
        return;
    }
    const uint32_t totalSec = uptimeMs / kMsPerSec;
    const uint32_t days = totalSec / kSecPerDay;
    const uint32_t remDay = totalSec % kSecPerDay;
    const uint32_t hours = remDay / kSecPerHour;
    const uint32_t mins = (remDay % kSecPerHour) / kSecPerMin;
    const uint32_t secs = remDay % kSecPerMin;
    if (days > 0U) {
        static_cast<void>(std::snprintf(out.data(), out.size(), "%ud %02u:%02u",
                                        static_cast<unsigned>(days), static_cast<unsigned>(hours),
                                        static_cast<unsigned>(mins)));
        return;
    }
    static_cast<void>(std::snprintf(out.data(), out.size(), "%02u:%02u:%02u",
                                    static_cast<unsigned>(hours), static_cast<unsigned>(mins),
                                    static_cast<unsigned>(secs)));
}

const char *dialHeroBadge(const ViewModel &vm) noexcept
{
    if (!vm.gnssEnabled) {
        return "OFF";
    }
    switch (vm.gnssState) {
    case gnss::State::kOff:
        return "OFF";
    case gnss::State::kPowerUp:
        return "BOOT";
    case gnss::State::kProbing:
        return "PROBE";
    case gnss::State::kConfiguring:
    case gnss::State::kOutput:
    case gnss::State::kMaintenance:
        return "CFG";
    case gnss::State::kFailed:
        return "FAIL";
    case gnss::State::kRunning:
    case gnss::State::kReadback:
        break;
    default:
        return "OFF";
    }
    if (vm.workModeActive && (vm.workMode != WorkModeKind::kRover)) {
        return (vm.workModeState == WorkModeState::kSurvey) ? "SVY" : "BASE";
    }
    if (!vm.fixValid) {
        return "NONE";
    }
    switch (vm.fixQuality) {
    case gnss::FixQuality::kSingle:
        return "SPS";
    case gnss::FixQuality::kDgps:
    case gnss::FixQuality::kPps:
        return "DGPS";
    case gnss::FixQuality::kRtkFloat:
        return "FLOAT";
    case gnss::FixQuality::kRtkFixed:
        return "FIX";
    case gnss::FixQuality::kDeadReckoning:
        return "DR";
    case gnss::FixQuality::kManual:
        return "BASE";
    case gnss::FixQuality::kSimulator:
        return "SIM";
    case gnss::FixQuality::kInvalid:
    case gnss::FixQuality::kUnknown:
    default:
        return "NONE";
    }
}

DialGnssDetail dialGnssDetail(const ViewModel &vm) noexcept
{
    if (!vm.gnssEnabled) {
        return DialGnssDetail{.top = "GNSS", .bot = "DISABLED"};
    }
    switch (vm.gnssState) {
    case gnss::State::kOff:
        return DialGnssDetail{.top = "GNSS", .bot = "DISABLED"};
    case gnss::State::kPowerUp:
        return DialGnssDetail{.top = "GNSS", .bot = "POWER UP"};
    case gnss::State::kProbing:
        return DialGnssDetail{.top = "GNSS", .bot = "PROBING"};
    case gnss::State::kConfiguring:
        return DialGnssDetail{.top = "GNSS", .bot = "CONFIG"};
    case gnss::State::kOutput:
        return DialGnssDetail{.top = "GNSS", .bot = "SET OUT"};
    case gnss::State::kMaintenance:
        return DialGnssDetail{.top = "GNSS", .bot = "MAINT"};
    case gnss::State::kFailed:
        return DialGnssDetail{.top = "GNSS", .bot = "FAULT"};
    case gnss::State::kRunning:
    case gnss::State::kReadback:
    default:
        return DialGnssDetail{.top = "GNSS", .bot = "READY"};
    }
}

PostFlushDecision settleFrameWait(const UiDecision &dec, FlushOutcome outcome,
                                  uint32_t frameStartMs, uint32_t postFlushNowMs) noexcept
{
    if (outcome == FlushOutcome::kInterrupted) {
        return PostFlushDecision{.nextWaitMs = 0U};
    }
    PostFlushDecision out{};
    if (dec.markShutdownFinalFrame) {
        if ((outcome == FlushOutcome::kWritten) || (outcome == FlushOutcome::kSkipped)) {
            out.markFinalFlushed = true;
        } else if ((outcome == FlushOutcome::kError) || (outcome == FlushOutcome::kBackoff)) {
            out.markFinalFlushed = false;
            out.nextWaitMs = kShutdownFinalRetryMs;
            return out;
        }
    }
    uint32_t waitMs = kWaitForEvent;
    if (dec.nextWaitMs != kWaitForEvent &&
        (!dec.animating || dec.nextWaitMs != kAnimFramePeriodMs)) {
        waitMs = remainingMs(postFlushNowMs, frameStartMs + dec.nextWaitMs);
    }
    if (dec.hasClickDeadline) {
        waitMs = std::min(waitMs, remainingMs(postFlushNowMs, dec.clickDeadlineMs));
    }
    out.nextWaitMs = waitMs;
    return out;
}

uint8_t shutdownTargetPercent(board::ShutdownStage stage, uint8_t doneMask, uint8_t doneCount,
                              uint8_t totalCount) noexcept
{
    if (stage == board::ShutdownStage::kIdle) {
        return 0U;
    }
    const uint8_t finalBits = board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady) |
                              board::shutdownDoneBit(board::ShutdownDoneBit::kBatteryOffReady);
    if ((doneMask & finalBits) != 0U) {
        return kPctCutPowerDone;
    }
    if (stage == board::ShutdownStage::kCutPower) {
        // 断电阶段终帧未确认前固定停在 92%：参与者计数不含终帧项，按比例会让进度条回落（基线即为 92%）。
        return kPctCutPower;
    }
    if (totalCount > 0U) {
        const uint8_t clampedDone = std::min(doneCount, totalCount);
        constexpr uint32_t kParticipantSpan =
            static_cast<uint32_t>(kPctCutPower) - static_cast<uint32_t>(kPctAnnounce);
        const uint32_t scaled =
            static_cast<uint32_t>(kPctAnnounce) +
            ((static_cast<uint32_t>(clampedDone) * kParticipantSpan) / totalCount);
        // scaled 落在 [kPctAnnounce, kPctCutPower]（15..92），窄化到 uint8_t 安全。
        return static_cast<uint8_t>(scaled);
    }
    switch (stage) {
    case board::ShutdownStage::kAnnounce:
        return kPctAnnounce;
    case board::ShutdownStage::kSave:
        if ((doneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kSaveFlushed)) != 0U) {
            return kPctSaveDone;
        }
        if ((doneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kSaveFences)) != 0U) {
            return kPctSaveFences;
        }
        return kPctSaveStart;
    case board::ShutdownStage::kQuiesce:
        if ((doneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kRadioQuiesced)) != 0U) {
            return kPctRadioDone;
        }
        return kPctQuiesceStart;
    case board::ShutdownStage::kCutPower:
        return kPctCutPower;
    case board::ShutdownStage::kIdle:
    default:
        return 0U;
    }
}

const char *shutdownStageText(board::ShutdownStage stage, uint8_t doneMask, uint8_t degradedMask,
                              RadioMode radioMode) noexcept
{
    const bool saveTimeout =
        (degradedMask & board::shutdownDegradedBit(board::ShutdownDegradedBit::kSaveTimeout)) != 0U;
    const bool radioTimeout =
        (degradedMask & board::shutdownDegradedBit(board::ShutdownDegradedBit::kRadioTimeout)) !=
        0U;
    const bool safeFailed =
        (degradedMask &
         board::shutdownDegradedBit(board::ShutdownDegradedBit::kPeripheralsFailed)) != 0U;
    const auto degradedText = [&]() noexcept -> const char * {
        if (saveTimeout) {
            return "SAVE TIMEOUT";
        }
        if (radioTimeout) {
            return "RF TIMEOUT";
        }
        if (safeFailed) {
            return "SAFE IO ERR";
        }
        return nullptr;
    };
    if ((doneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady)) != 0U) {
        if (const char *deg = degradedText(); deg != nullptr) {
            return deg;
        }
        return "CHARGE STBY";
    }
    switch (stage) {
    case board::ShutdownStage::kAnnounce:
        return "PREPARING";
    case board::ShutdownStage::kSave:
        return "SAVING CFG";
    case board::ShutdownStage::kQuiesce:
        if (safeFailed) {
            return "SAFE IO ERR";
        }
        if (saveTimeout) {
            return "SAVE TIMEOUT";
        }
        if ((doneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kRadioQuiesced)) != 0U) {
            return radioMode == RadioMode::kBluetooth ? "SCAN REQ OK" : "AP MODE OFF";
        }
        return radioMode == RadioMode::kBluetooth ? "CLOSING SPP" : "CLOSING AP";
    case board::ShutdownStage::kCutPower:
        if (const char *deg = degradedText(); deg != nullptr) {
            return deg;
        }
        return "CUTTING PWR";
    case board::ShutdownStage::kIdle:
    default:
        return "READY";
    }
}

const char *shutdownReasonText(board::ShutdownReason reason) noexcept
{
    switch (reason) {
    case board::ShutdownReason::kKey:
        return "KEY";
    case board::ShutdownReason::kConsole:
        return "CONSOLE";
    case board::ShutdownReason::kLowBattery:
        return "LOW BATTERY";
    case board::ShutdownReason::kPhone:
        return "PHONE";
    case board::ShutdownReason::kWeb:
        return "WEB";
    case board::ShutdownReason::kNone:
    default:
        return "SHUTDOWN";
    }
}

const char *dockItemName(uint8_t idx) noexcept
{
    switch (idx) {
    case kDockIdxSat:
        return "SATS";
    case kDockIdxPos:
        return "POS";
    case kDockIdxComm:
        return "COMM";
    case kDockIdxDevice:
        return "DEVICE";
    case kDockIdxPower:
        return "POWER";
    case kDockIdxNet:
        return "NET";
    default:
        return "";
    }
}

void summarizeSatTable(const gnss::SatTable &table, ViewModel &vm, bool detail) noexcept
{
    vm.satGroups = {};
    vm.topSnr = {};
    vm.topSnrCount = 0U;
    const size_t total = std::min<size_t>(table.count, gnss::kMaxSats);
    // total <= 63，窄化到 uint8_t 安全。
    vm.satsVisible = static_cast<uint8_t>(total);
    if (!detail) {
        return;
    }

    for (size_t i = 0U; i < total; ++i) {
        const gnss::SatInfo &sat = table.sats[i];
        const size_t slot = constellationSlot(sat.system);
        if (slot < kConstellationSlots) {
            ++vm.satGroups[slot].visible;
            if (sat.used) {
                ++vm.satGroups[slot].used;
            }
        }
        if (sat.snrDbhz == 0U) {
            continue;
        }
        const SatSnrItem cand{
            .sysLetter = constellationLetter(sat.system),
            .prn = sat.prn,
            .snrDbhz = sat.snrDbhz,
            .used = sat.used,
        };
        // 按 SNR 降序插入前 8 槽（零堆分配）。
        size_t pos = vm.topSnrCount;
        while ((pos > 0U) && (vm.topSnr[pos - 1U].snrDbhz < cand.snrDbhz)) {
            if (pos < kTopSnrBars) {
                vm.topSnr[pos] = vm.topSnr[pos - 1U];
            }
            --pos;
        }
        if (pos < kTopSnrBars) {
            vm.topSnr[pos] = cand;
            if (vm.topSnrCount < kTopSnrBars) {
                ++vm.topSnrCount;
            }
        }
    }
}

} // namespace app::oled
