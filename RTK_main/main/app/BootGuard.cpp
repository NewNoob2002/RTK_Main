// 启动计数的结算、分级和持久化格式。
#include "app/BootGuard.hpp"

namespace app::boot_guard {
namespace {

constexpr uint8_t kMaxCount = UINT8_MAX;
constexpr uint32_t kStableFlag = 1U << 0U;
constexpr uint32_t kRecoveryFlag = 1U << 1U;
constexpr uint32_t kFlagMask = kStableFlag | kRecoveryFlag;
constexpr unsigned kFlagShift = 8U;
constexpr uint32_t kRtcMask = (kFlagMask << kFlagShift) | kMaxCount;
constexpr uint32_t kRtcMagic = 0x52544B47U;

} // namespace

State merge(std::optional<State> nvs, std::optional<State> rtc) noexcept
{
    if (!nvs.has_value()) {
        return rtc.value_or(State{});
    }
    if (!rtc.has_value() || nvs->count > rtc->count) {
        return *nvs;
    }
    if (rtc->count > nvs->count) {
        return *rtc;
    }
    return {nvs->count, nvs->stable && rtc->stable, nvs->recovery || rtc->recovery};
}

uint8_t previousFailures(ResetKind reset, State merged) noexcept
{
    if (reset == ResetKind::kSoftware) {
        if (merged.recovery || merged.stable || merged.count == 0U) {
            return 0U;
        }
        // 非零检查保证撤销计数后仍在 u8 范围内。
        return static_cast<uint8_t>(merged.count - 1U);
    }
    return (reset == ResetKind::kPowerOn && merged.stable) ? uint8_t{0U} : merged.count;
}

Tier tierFor(uint8_t previous, bool recoveryAvailable) noexcept
{
    if (previous >= kRecoveryThreshold && recoveryAvailable) {
        return Tier::kRecovery;
    }
    if (previous == kSwitchThreshold) {
        return Tier::kSwitchSlot;
    }
    return previous >= kSafeThreshold ? Tier::kSafeDefaults : Tier::kNormal;
}

uint8_t nextCount(uint8_t previous) noexcept
{
    // 仅在未达上限时递增，结果仍在 u8 范围内。
    return previous < kMaxCount ? static_cast<uint8_t>(previous + 1U) : kMaxCount;
}

State attemptState(uint8_t previous, bool recovery, bool chargeStandby) noexcept
{
    if (chargeStandby) {
        return {.count = previous};
    }
    return {.count = nextCount(previous), .recovery = recovery};
}

State standbyWakeState(uint8_t previous) noexcept
{
    return {.count = nextCount(previous)};
}

RtcRecord encodeRtc(State state) noexcept
{
    const uint32_t value = (uint32_t{encodeFlags(state)} << kFlagShift) | state.count;
    return {value, value ^ kRtcMagic};
}

std::optional<State> decodeRtc(uint32_t value, uint32_t check) noexcept
{
    if ((value ^ kRtcMagic) != check || (value & ~kRtcMask) != 0U) {
        return std::nullopt;
    }
    // 掩码与保留位检查保证两个字段均可无损转为 u8。
    return decodeState(static_cast<uint8_t>(value & kMaxCount),
                       static_cast<uint8_t>(value >> kFlagShift)); // 标志字段仅占低两位，转换无损。
}

uint8_t encodeFlags(State state) noexcept
{
    // 标志仅占低两位，转换无损。
    return static_cast<uint8_t>((state.stable ? kStableFlag : 0U) |
                                (state.recovery ? kRecoveryFlag : 0U));
}

State decodeState(uint8_t count, uint8_t flags) noexcept
{
    return {count, (flags & kStableFlag) != 0U, (flags & kRecoveryFlag) != 0U};
}

} // namespace app::boot_guard
