// ADR-0015 配置表、窗口匹配与电源保持判定。
// 静态只读表；纯函数可从任意任务或 ISR 调用。
#include "board/BoardProfile.hpp"

#include <array>
#include <cstddef>
#include <utility>

#include "board/PartNumber.hpp"
#include "board/ResourceCheck.hpp"
#if defined(CONFIG_RTK_FAMILY_ESP32_8M) && CONFIG_RTK_FAMILY_ESP32_8M
#include "board/products/TestBoard.hpp"
#elif defined(CONFIG_RTK_FAMILY_ESP32_4M) && CONFIG_RTK_FAMILY_ESP32_4M
#include "board/products/S20.hpp"
#else
#include "board/products/P2V141.hpp"
#endif

namespace app::board {
namespace {

// 各产品族只编入自己的 Profile（ADR-0032 §1）。
#if defined(CONFIG_RTK_FAMILY_ESP32_8M) && CONFIG_RTK_FAMILY_ESP32_8M
constexpr std::array kProfiles{
    products::kTestBoard,
};
#elif defined(CONFIG_RTK_FAMILY_ESP32_4M) && CONFIG_RTK_FAMILY_ESP32_4M
constexpr std::array kProfiles{
    products::kS20,
};
#else
constexpr std::array kProfiles{
    products::kP2V141,
};
#endif

// 每项以 Profile 的板型与硬件版本为键；仅登记已验证的产品改版。
constexpr std::array<Profile, 0U> kRevisions{};

struct PnBinding {
    uint8_t mainModel = 0U;
    BoardId boardId = BoardId::kUnknown;
    bool devOnly = false;
};

constexpr std::array kPnBindings{
    PnBinding{pn::main_model::kP2, BoardId::kP2V141, false},
    PnBinding{pn::main_model::kTestBoard, BoardId::kTestBoard, true},
    PnBinding{pn::main_model::kS20, BoardId::kS20, false},
};

// 封装与 PSRAM 是产品族属性（ADR-0032 §1），编译期按当前族限制逐项检查。
constexpr resource::Limits kFamilyLimits = resource::familyLimits(kProductFamily);

/**
 * @brief 逐项检查注册表的引脚与串口冲突
 * @retval true 全部产品通过；任一冲突直接编译失败，诊断含冲突类型与编号
 * @note 仅编译期执行。在注册表处检查，新登记的产品不会漏检。
 */
template <size_t... Index> consteval bool registryAccepted(std::index_sequence<Index...>) noexcept
{
    return (resource::accepted<resource::check(kProfiles[Index], kFamilyLimits)>() && ...);
}
static_assert(registryAccepted(std::make_index_sequence<kProfiles.size()>{}));
static_assert([] {
    for (const auto &revision : kRevisions) {
        if (resource::check(revision, kFamilyLimits).issue != resource::Issue::kNone) {
            return false;
        }
    }
    return true;
}());

#if !defined(ESP_PLATFORM) && defined(CONFIG_RTK_GNSS_UART_NUM)
static_assert([] {
    for (const Profile &profile : kProfiles) {
        if (profile.gnss.uart >= 0 && profile.gnss.uart != CONFIG_RTK_GNSS_UART_NUM) {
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

const Profile *matchByPn(const pn::PartNumber &part, bool allowDev) noexcept
{
    if (part.state != pn::ParseState::kValid) {
        return nullptr;
    }
    for (const PnBinding &binding : kPnBindings) {
        if (binding.mainModel != part.mainModel) {
            continue;
        }
        if (binding.devOnly && !allowDev) {
            return nullptr;
        }
        return byId(binding.boardId);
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

const Profile *byRevision(const Profile *product, std::string_view revision) noexcept
{
    for (const auto &profile : kRevisions) {
        if (profile.id == product->id && revision == profile.hardwareVersion) {
            return &profile;
        }
    }
    return product;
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
