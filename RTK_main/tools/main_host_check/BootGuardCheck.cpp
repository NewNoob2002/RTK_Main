// 在主机验证启动保底的计数结算、分级与记录兼容。
#include "app/BootGuard.hpp"

#include <array>
#include <cassert>

namespace {

using app::boot_guard::ResetKind;
using app::boot_guard::State;
using app::boot_guard::Tier;

/** @brief 验证稳定重启、连续故障、掉电与恢复退出。 @note 单线程主机测试。 */
void checkReset() noexcept
{
    using app::boot_guard::nextCount;
    using app::boot_guard::previousFailures;
    assert(previousFailures(ResetKind::kPowerOn, {.count = 1U, .stable = true}) == 0U);
    assert(previousFailures(ResetKind::kSoftware, {.count = 1U, .stable = true}) == 0U);
    assert(previousFailures(ResetKind::kPowerOn, {.count = 2U}) == 2U);
    State state{.count = 1U, .stable = true};
    for (const uint8_t failures : std::array<uint8_t, 3U>{1U, 2U, 3U}) {
        const auto previous = previousFailures(ResetKind::kFault, state);
        assert(previous == failures);
        state = {.count = nextCount(previous)};
    }
    assert(previousFailures(ResetKind::kSoftware, state) == 3U);
    assert(previousFailures(ResetKind::kSoftware, {}) == 0U);
    assert(previousFailures(ResetKind::kSoftware, {.count = 9U, .recovery = true}) == 0U);
    assert(previousFailures(ResetKind::kPowerOn, {.count = 9U, .recovery = true}) == 9U);
}

/** @brief 验证档位边界、切槽后结算以及计数饱和。 @note 单线程主机测试。 */
void checkTiers() noexcept
{
    using app::boot_guard::tierFor;
    assert(tierFor(2U, true) == Tier::kNormal);
    assert(tierFor(3U, true) == Tier::kSafeDefaults);
    assert(tierFor(4U, true) == Tier::kSafeDefaults);
    assert(tierFor(5U, true) == Tier::kSwitchSlot);
    assert(tierFor(5U, false) == Tier::kSwitchSlot);
    assert(tierFor(6U, true) == Tier::kSafeDefaults);
    assert(tierFor(7U, true) == Tier::kRecovery);
    assert(tierFor(7U, false) == Tier::kSafeDefaults);
    assert(tierFor(UINT8_MAX, true) == Tier::kRecovery);
    assert(app::boot_guard::nextCount(UINT8_MAX) == UINT8_MAX);

    const auto afterSwitch = app::boot_guard::previousFailures(
        ResetKind::kSoftware, {.count = app::boot_guard::kSwitchMark});
    assert(afterSwitch == 6U && tierFor(afterSwitch, true) == Tier::kSafeDefaults);
    const auto afterFault = app::boot_guard::previousFailures(
        ResetKind::kFault, {.count = app::boot_guard::nextCount(afterSwitch)});
    assert(tierFor(afterFault, true) == Tier::kRecovery);
    const auto afterStandbyWake = app::boot_guard::previousFailures(
        ResetKind::kSoftware, {.count = app::boot_guard::nextCount(afterFault)});
    assert(tierFor(afterStandbyWake, true) == Tier::kRecovery);
}

/** @brief 验证持久化副本失效和分歧时的计数与标志优先规则。 @note 单线程主机测试。 */
void checkMerge() noexcept
{
    using app::boot_guard::merge;
    const State normal{.count = 3U, .stable = true};
    const State recovery{.count = 9U, .recovery = true};
    const auto empty = merge(std::nullopt, std::nullopt);
    assert(empty.count == 0U && !empty.stable && !empty.recovery);
    const auto rtcOnly = merge(std::nullopt, recovery);
    assert(rtcOnly.count == 9U && !rtcOnly.stable && rtcOnly.recovery);
    const auto nvsOnly = merge(normal, std::nullopt);
    assert(nvsOnly.count == 3U && nvsOnly.stable && !nvsOnly.recovery);
    const auto rtcHigher = merge(normal, recovery);
    const auto nvsHigher = merge(recovery, normal);
    assert(rtcHigher.count == 9U && !rtcHigher.stable && rtcHigher.recovery);
    assert(nvsHigher.count == 9U && !nvsHigher.stable && nvsHigher.recovery);
    const auto tied = merge(normal, State{.count = 3U, .recovery = true});
    assert(tied.count == 3U && !tied.stable && tied.recovery);
    const auto agreed = merge(normal, normal);
    assert(agreed.count == 3U && agreed.stable && !agreed.recovery);
}

/** @brief 验证 NVS 标志和 RTC 记录往返，以及 RTC 校验与保留位拒绝规则。 @note 单线程主机测试。 */
void checkRecords() noexcept
{
    using app::boot_guard::decodeRtc;
    using app::boot_guard::decodeState;
    using app::boot_guard::encodeFlags;
    using app::boot_guard::encodeRtc;
    for (const auto state : {State{}, State{.count = 1U, .stable = true},
                             State{.count = 9U, .recovery = true}, State{UINT8_MAX, true, true}}) {
        const auto nvs = decodeState(state.count, encodeFlags(state));
        assert(nvs.count == state.count && nvs.stable == state.stable &&
               nvs.recovery == state.recovery);
        const auto record = encodeRtc(state);
        const auto rtc = decodeRtc(record.value, record.check);
        assert(rtc.has_value() && rtc->count == state.count && rtc->stable == state.stable &&
               rtc->recovery == state.recovery);
        assert(!decodeRtc(record.value, record.check ^ 1U).has_value());
        constexpr uint32_t kReservedBit = 1U << 10U;
        assert(!decodeRtc(record.value | kReservedBit, record.check ^ kReservedBit).has_value());
    }
    constexpr uint32_t kRtcMagic = 0x52544B47U;
    const auto record = encodeRtc({.count = 9U, .stable = true, .recovery = true});
    assert(record.value == 0x309U && record.check == (record.value ^ kRtcMagic));
    assert(encodeFlags({.stable = true}) == 1U);
    assert(encodeFlags({.recovery = true}) == 2U);
}

} // namespace

/** @brief 执行启动保底纯逻辑检查。 @retval 0 全部断言通过。 @note 单线程主机测试。 */
int main()
{
    checkReset();
    checkTiers();
    checkMerge();
    checkRecords();
    return 0;
}
