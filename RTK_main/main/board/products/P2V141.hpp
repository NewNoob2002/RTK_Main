// P2 v1.41 板级引脚与外设配置（ADR-0015、ADR-0032）。
// 纯常量数据，无平台依赖，线程/ISR 安全。
#pragma once

#include <array>

#include "board/BoardProfile.hpp"

namespace app::board::products {
namespace detail {

inline constexpr IndicatorPins kP2Beeper{13, false};
inline constexpr IndicatorPins kP2Motor{15, true};
inline constexpr IndicatorPins kP2Led{23, true};
inline constexpr std::array kP2SafeOutputs{SafeOutput{kP2Beeper.gpio, !kP2Beeper.activeHigh},
                                           SafeOutput{kP2Motor.gpio, !kP2Motor.activeHigh},
                                           SafeOutput{kP2Led.gpio, !kP2Led.activeHigh},
                                           SafeOutput{26, false}, SafeOutput{4, false}};

// Feature 的底层值为 16 位掩码，按位或的结果仍可无损存入 uint16_t。
inline constexpr uint16_t kP2Features =
    static_cast<uint16_t>(Feature::kCellular) | // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kOled) |     // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kImu) |      // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kCharger) |  // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kBeeper) |   // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kMotor) |    // Feature 底层为 uint16_t，无损
    static_cast<uint16_t>(Feature::kLeds);      // Feature 底层为 uint16_t，无损

} // namespace detail

// P2 的 GPIO2：RN9523 板接其 CHG#（经 10 kΩ，V2 与 2023-12-26 原理图），SGM41513 板接其 STAT。
// 均为低有效开漏，前者没有外部上拉，由固件开启内部上拉。
inline constexpr Profile kP2V141{
    .id = BoardId::kP2V141,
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
    .charger =
        {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22, .addr = 0x1AU, .reg02 = 0x34U, .reg03 = 0xAAU},
    .oled = {.i2cPort = 0,
             .sdaGpio = 21,
             .sclGpio = 22,
             .powerGpio = 12,
             .addr = 0x3CU,
             .rotated180 = true},
    .cellular = {.uart = 1, .rxGpio = 32, .txGpio = 33, .pwrenGpio = 26},
    .led = detail::kP2Led,
    .motor = detail::kP2Motor,
    .beeper = detail::kP2Beeper,
    .safeOutputs = detail::kP2SafeOutputs,
    .features = detail::kP2Features,
};

} // namespace app::board::products
