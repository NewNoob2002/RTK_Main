// ADR-0015 配置表、窗口匹配与电源保持判定。
// 静态只读表；纯函数可从任意任务或 ISR 调用。
#include "board/BoardProfile.hpp"

#include <array>

#include "board/products/E1DevKit.hpp"
#include "board/products/P2V141.hpp"

namespace app::board {
namespace {

constexpr std::array kProfiles{
    products::kP2V141,
    products::kE1DevKit,
};

#if !defined(ESP_PLATFORM) && defined(CONFIG_RTK_GNSS_UART_NUM)
static_assert([] {
    for (const Profile &profile : kProfiles) {
        if (profile.gnss.uart != CONFIG_RTK_GNSS_UART_NUM) {
            return false;
        }
    }
    return true;
}());
#endif

} // namespace

std::span<const Profile> profiles() noexcept
{
    return kProfiles;
}

const Profile *matchById(uint32_t mv) noexcept
{
    for (const Profile &profile : kProfiles) {
        if (profile.idMinMv != 0U && mv >= profile.idMinMv && mv <= profile.idMaxMv) {
            return &profile;
        }
    }
    return nullptr;
}

const Profile *byId(BoardId id) noexcept
{
    for (const Profile &profile : kProfiles) {
        if (profile.id == id) {
            return &profile;
        }
    }
    return nullptr;
}

HoldDecision checkHold(const PowerHold &hold, uint32_t mv, uint32_t elapsedMs,
                       uint8_t &streak) noexcept
{
    constexpr uint8_t kRequiredSamples = 3U;
    if (elapsedMs >= hold.holdTimeoutMs) {
        return HoldDecision::kTimeout;
    }
    if (mv < hold.senseOnMv) {
        streak = 0U;
    } else if (streak < kRequiredSamples) {
        ++streak;
    }
    return streak == kRequiredSamples ? HoldDecision::kHeld : HoldDecision::kContinue;
}

} // namespace app::board
