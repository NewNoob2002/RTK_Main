// 5 种启动模式矩阵契约测试：正常 BT、正常 Wi-Fi、充电待机、安全默认、恢复模式。
// 覆盖模块装配隔离（RadioMode）、故障降级档位（BootGuard）、步骤降级（BootSteps）与关机仲裁（PowerRequests）。
#include <array>
#include <cassert>

#include "app/BootGuard.hpp"
#include "app/BootSteps.hpp"
#include "app/ModuleKind.hpp"
#include "app/PowerRequests.hpp"
#include "app/RadioMode.hpp"
#include "board/PowerLogic.hpp"

namespace {

using app::BootCtx;
using app::BootHeap;
using app::BootHooks;
using app::BootRecord;
using app::BootResult;
using app::BootStep;
using app::ModuleEnable;
using app::ModuleKind;
using app::OnFail;
using app::RadioMode;
using app::RadioReason;
using app::board::BootMode;
using app::board::ShutdownReason;
using app::boot_guard::ResetKind;
using app::boot_guard::Tier;

/** @brief 校验 5 种启动模式下的模块装配矩阵与互斥隔离不变量。 */
void checkFiveModeModuleMatrix() noexcept
{
    struct ModuleSpec {
        ModuleKind kind;
        ModuleEnable enable;
    };
    constexpr std::array kSpecs{
        ModuleSpec{ModuleKind::kStorage, ModuleEnable::kAlways},
        ModuleSpec{ModuleKind::kSystem, ModuleEnable::kAlways},
        ModuleSpec{ModuleKind::kPower, ModuleEnable::kAlways},
        ModuleSpec{ModuleKind::kDebug, ModuleEnable::kAlways},
        ModuleSpec{ModuleKind::kOled, ModuleEnable::kAlways},
        ModuleSpec{ModuleKind::kGnss, ModuleEnable::kNormalOnly},
        ModuleSpec{ModuleKind::kNet, ModuleEnable::kNormalOnly},
        ModuleSpec{ModuleKind::kBtLink, ModuleEnable::kBtOnly},
        ModuleSpec{ModuleKind::kRtcm, ModuleEnable::kNormalOnly},
        ModuleSpec{ModuleKind::kWeb, ModuleEnable::kWifiOnly},
    };
    const auto enabled = [](BootMode boot, RadioMode radio, bool recovery,
                            const ModuleSpec &spec) noexcept {
        return app::moduleEnabled(boot, radio, spec.enable, recovery, spec.kind);
    };

    // 模式 1：正常蓝牙启动 — BT 启用，Web 禁用，GNSS/Net/RTCM 启用。
    for (const auto &spec : kSpecs) {
        const bool on = enabled(BootMode::kNormal, RadioMode::kBluetooth, false, spec);
        assert(on == (spec.kind != ModuleKind::kWeb));
    }

    // 模式 2：正常 Wi-Fi 配置启动 — Web 启用，BT 严格禁用（已释放 BTDM 内存）。
    for (const auto &spec : kSpecs) {
        const bool on = enabled(BootMode::kNormal, RadioMode::kWifiConfig, false, spec);
        assert(on == (spec.kind != ModuleKind::kBtLink));
    }

    // 模式 3：充电待机 — 仅 kAlways 模块启用，所有射频与业务链路禁用，且关机请求被仲裁拒绝。
    app::power::PowerRequests standbyReq{};
    assert(!standbyReq.requestShutdown(BootMode::kChargeStandby, ShutdownReason::kKey));
    for (const auto &spec : kSpecs) {
        const bool on = enabled(BootMode::kChargeStandby, RadioMode::kBluetooth, false, spec);
        assert(on == (spec.enable == ModuleEnable::kAlways));
    }

    // 模式 4：安全默认档（连续失败 3..4 次）— 仍按正常档装配，但应用默认设置不进恢复档。
    assert(app::boot_guard::tierFor(3U, true) == Tier::kSafeDefaults);
    assert(app::boot_guard::tierFor(4U, true) == Tier::kSafeDefaults);

    // 模式 5：恢复模式（连续失败 >= 7 次 + Wi-Fi 恢复）— 仅装配最小 5 模块集合，禁用 BT/GNSS/Net/OLED。
    assert(app::boot_guard::tierFor(7U, true) == Tier::kRecovery);
    for (const auto &spec : kSpecs) {
        const bool on = enabled(BootMode::kNormal, RadioMode::kWifiConfig, true, spec);
        const bool expected = spec.kind == ModuleKind::kStorage ||
                              spec.kind == ModuleKind::kSystem || spec.kind == ModuleKind::kPower ||
                              spec.kind == ModuleKind::kDebug || spec.kind == ModuleKind::kWeb;
        assert(on == expected);
    }
}

/** @brief 校验一次性射频切模 RTC 记录在软件复位与上电复位下的严格消费行为。 */
void checkRadioModeWarmVsColdReset() noexcept
{
    volatile uint32_t slot = app::encodeRadioRecord(RadioMode::kWifiConfig, RadioReason::kConsole);
    // 冷上电必须丢弃旧请求并回落到蓝牙。
    const auto cold = app::consumeRadioRecord(slot, false);
    assert(cold.mode == RadioMode::kBluetooth && !cold.reason.has_value() && slot == 0U);

    // 软件复位必须精确消费一次并立即清零槽位。
    slot = app::encodeRadioRecord(RadioMode::kWifiConfig, RadioReason::kPhone);
    const auto warm = app::consumeRadioRecord(slot, true);
    assert(warm.mode == RadioMode::kWifiConfig && warm.reason == RadioReason::kPhone && slot == 0U);
    const auto second = app::consumeRadioRecord(slot, true);
    assert(second.mode == RadioMode::kBluetooth && !second.reason.has_value());
}

/** @brief 校验启动步骤表在可选步失败（kContinue）与关键步失败（kDegrade）时的状态矩阵。 */
void checkBootStepDegradeContract() noexcept
{
    static unsigned s_degrades = 0U;
    static const char *s_lastReason = nullptr;
    s_degrades = 0U;
    s_lastReason = nullptr;
    constexpr BootHooks kHooks{
        .nowMs = []() noexcept -> uint32_t { return 100U; },
        .heap = []() noexcept -> BootHeap { return {65536U, 60000U, 32768U}; },
        .onDegrade =
            [](BootCtx &, const char *reason) noexcept {
                ++s_degrades;
                s_lastReason = reason;
            },
    };
    constexpr std::array<BootStep, 3U> kSteps{{
        {"optional_fail",
         [](BootCtx &c) noexcept {
             c.reason = "opt_err";
             return BootResult::kFail;
         },
         OnFail::kContinue},
        {"critical_fail",
         [](BootCtx &c) noexcept {
             c.reason = "crit_err";
             return BootResult::kFail;
         },
         OnFail::kDegrade},
        {"never_reached", [](BootCtx &) noexcept { return BootResult::kOk; }, OnFail::kDegrade},
    }};
    BootCtx ctx{.hooks = &kHooks};
    std::array<BootRecord, 3U> records{};
    const size_t ran = app::runBootSteps(kSteps, ctx, records);
    assert(ran == 2U && s_degrades == 1U && s_lastReason != nullptr);
    assert(records[0].result == BootResult::kFail && records[1].result == BootResult::kFail &&
           records[2].result == BootResult::kPending);
}

/** @brief 校验连续启动失败从正常 -> 安全默认 -> 切槽 -> 恢复模式的完整状态转移。 */
void checkBootGuardEscalationChain() noexcept
{
    app::boot_guard::State st{};
    const auto stepFault = [&](bool recoveryAvail) noexcept {
        const uint8_t prev = app::boot_guard::previousFailures(ResetKind::kFault, st);
        const auto tier = app::boot_guard::tierFor(prev, recoveryAvail);
        st = {.count = app::boot_guard::nextCount(prev), .recovery = tier == Tier::kRecovery};
        return tier;
    };
    assert(stepFault(true) == Tier::kNormal);       // prev=0 -> count=1
    assert(stepFault(true) == Tier::kNormal);       // prev=1 -> count=2
    assert(stepFault(true) == Tier::kNormal);       // prev=2 -> count=3
    assert(stepFault(true) == Tier::kSafeDefaults); // prev=3 -> count=4
    assert(stepFault(true) == Tier::kSafeDefaults); // prev=4 -> count=5
    assert(stepFault(true) == Tier::kSwitchSlot);   // prev=5 -> count=6
    assert(stepFault(true) == Tier::kSafeDefaults); // prev=6 -> count=7
    assert(stepFault(true) == Tier::kRecovery);     // prev=7 -> count=8
}

} // namespace

/** @brief 执行 5 启动模式矩阵契约检查。 @retval 0 全部通过。 */
int main()
{
    checkFiveModeModuleMatrix();
    checkRadioModeWarmVsColdReset();
    checkBootStepDegradeContract();
    checkBootGuardEscalationChain();
    return 0;
}
