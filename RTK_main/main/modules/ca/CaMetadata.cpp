// CA 显示与线路元数据转换，无存储依赖。
#include "modules/ca/CaStore.hpp"

#include <ctime>

namespace app::ca {
namespace {
constexpr std::array kKeys{"", "mqtt", "ntrip", "http"};
constexpr int kTmYearOffset = 1900;
} // namespace

Target targetOf(std::string_view name) noexcept
{
    for (size_t i = 1U; i < kKeys.size(); ++i) {
        if (name == kKeys[i]) {
            return static_cast<Target>(i);
        }
    }
    return Target::kInvalid;
}

const char *nameOf(Target target) noexcept
{
    const auto index = static_cast<size_t>(target);
    return kKeys[index < kKeys.size() ? index : 0U];
}

const char *nameOf(State state) noexcept
{
    constexpr std::array kNames{"none", "valid", "expired", "time_unknown"};
    return kNames[static_cast<size_t>(state)];
}

HexHash hexOf(const Hash &hash) noexcept
{
    constexpr std::string_view kDigits = "0123456789abcdef";
    constexpr unsigned kNibbleBits = 4;
    constexpr unsigned kNibbleMask = 0xFU;
    HexHash out{};
    for (size_t i = 0; i < hash.size(); ++i) {
        out[i * 2U] = kDigits[hash[i] >> kNibbleBits];
        out[i * 2U + 1U] = kDigits[hash[i] & kNibbleMask];
    }
    return out;
}

Date dateOf(uint32_t seconds) noexcept
{
    const std::time_t timestamp = seconds;
    std::tm date{};
    if (gmtime_r(&timestamp, &date) == nullptr) {
        return {};
    }
    return {static_cast<uint16_t>(date.tm_year + kTmYearOffset),
            static_cast<uint8_t>(date.tm_mon + 1), static_cast<uint8_t>(date.tm_mday)};
}
} // namespace app::ca
