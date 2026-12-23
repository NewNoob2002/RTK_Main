// ADR-0015 配置表、窗口匹配与电源保持判定。
// 静态只读表；纯函数可从任意任务或 ISR 调用。
#include "board/BoardProfile.hpp"

#include <array>

namespace app::board {
namespace {

constexpr IndicatorPins kP2Beeper{13, false};
constexpr IndicatorPins kP2Motor{15, true};
constexpr IndicatorPins kP2Led{23, true};
constexpr std::array kP2SafeOutputs{SafeOutput{kP2Beeper.gpio, !kP2Beeper.activeHigh},
                                    SafeOutput{kP2Motor.gpio, !kP2Motor.activeHigh},
                                    SafeOutput{kP2Led.gpio, !kP2Led.activeHigh},
                                    SafeOutput{26, false}, SafeOutput{4, false}};

// Feature 的底层值为 16 位掩码，按位或的结果仍可无损存入 uint16_t。
constexpr uint16_t kP2Features =
    static_cast<uint16_t>(Feature::kCellular) | static_cast<uint16_t>(Feature::kOled) |
    static_cast<uint16_t>(Feature::kImu) | static_cast<uint16_t>(Feature::kCharger) |
    static_cast<uint16_t>(Feature::kBeeper) | static_cast<uint16_t>(Feature::kMotor) |
    static_cast<uint16_t>(Feature::kLeds);
constexpr uint16_t kE1Features =
    static_cast<uint16_t>(Feature::kRadio) | static_cast<uint16_t>(Feature::kSd);

// P2 的 GPIO2：RN9523 板接其 CHG#（经 10 kΩ，V2 与 2023-12-26 原理图），SGM41513 板接其 STAT。均为低有效开漏，
// 前者没有外部上拉，由固件开启内部上拉。
constexpr std::array kProfiles{
    Profile{.id = BoardId::kP2V141,
            .name = "P2 v1.41",
            .product = "P2",
            .hardwareVersion = "V1.41",
            .batteryAdcGpio = 34,
            .idMinMv = 1500U,
            .idMaxMv = 1800U,
            .gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17, .receiverPort = 1U},
            .powerHold = {.kind = HoldKind::kKeyEmulate,
                          .keyGpio = 4,
                          .senseGpio = 25,
                          .senseOnMv = 1600U,
                          .holdTimeoutMs = 5000U},
            .powerKey = {.keyDetectGpio = 18,
                         .usbDetectGpio = 27, // VBUS_DET_ESP32，板上 R164/R165 分压
                         .chgStatGpio = 2,
                         .keyActiveLow = true,
                         .usbActiveLow = false,
                         .chgActiveLow = true,
                         .chgStatReliable = true},
            .charger = {.i2cPort = 0,
                        .sdaGpio = 21,
                        .sclGpio = 22,
                        .addr = 0x1AU,
                        .reg02 = 0x34U,
                        .reg03 = 0xAAU},
            .oled = {.i2cPort = 0,
                     .sdaGpio = 21,
                     .sclGpio = 22,
                     .powerGpio = 12,
                     .addr = 0x3CU,
                     .rotated180 = true},
            .cellular = {.uart = 1, .rxGpio = 32, .txGpio = 33, .pwrenGpio = 26},
            .led = kP2Led,
            .motor = kP2Motor,
            .beeper = kP2Beeper,
            .safeOutputs = kP2SafeOutputs,
            .features = kP2Features},
    Profile{
        .id = BoardId::kE1DevKit,
        .name = "E1 DevKit",
        .product = "E1",
        .hardwareVersion = "V1.1.0",
        .gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17, .powerGpio = 25, .powerActiveHigh = true},
        .powerHold = {.kind = HoldKind::kLatchGpio, .latch = {26, true}},
        .features = kE1Features,
        .radioModel = "5002D"},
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
