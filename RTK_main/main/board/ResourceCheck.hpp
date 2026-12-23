// 板级配置编译期资源冲突检查（ADR-0032）。
// 纯头文件、全 constexpr、无 IDF 依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <array>
#include <cstdint>

#include "board/BoardProfile.hpp"

namespace app::board::resource {

/** @brief 目标芯片封装型号，决定 Flash 与 PSRAM 占用引脚集合。 */
enum class ChipPackage : uint8_t { kD0wd, kU4wdh, kD0wdr2V3 };

/** @brief 编译期资源检查发现的冲突类型。 */
enum class Issue : uint8_t {
    kNone,
    kPinRange,
    kPinFlash,
    kPinPsram,
    kPinInputOnly,
    kPinDuplicate,
    kUartRange,
    kUartDuplicate,
    kI2cMismatch,
};

/** @brief 芯片封装、PSRAM 开关与控制台串口约束。 */
struct Limits {
    ChipPackage package = ChipPackage::kD0wd;
    bool psram = false;
    int consoleUart = 0;
    int consoleTxGpio = 1;
    int consoleRxGpio = 3;
};

/** @brief 资源检查结果；无冲突时 issue 为 kNone，gpio/uart 为 -1。 */
struct Finding {
    Issue issue = Issue::kNone;
    int gpio = -1;
    int uart = -1;

    constexpr bool operator==(const Finding &) const noexcept = default;
};

namespace detail {

[[nodiscard]] constexpr bool isValidGpio(int gpio) noexcept
{
    return gpio >= 0 && gpio <= 39 && gpio != 20 && gpio != 24 && (gpio < 28 || gpio > 31);
}

[[nodiscard]] constexpr bool isFlashGpio(ChipPackage package, int gpio) noexcept
{
    switch (package) {
    case ChipPackage::kD0wd:
    case ChipPackage::kD0wdr2V3:
        return gpio >= 6 && gpio <= 11;
    case ChipPackage::kU4wdh:
        // U4WDH 内部 Flash 占用 GPIO6/7/8/11/16/17，GPIO9/10 可供外设使用。
        return gpio == 6 || gpio == 7 || gpio == 8 || gpio == 11 || gpio == 16 || gpio == 17;
    default:
        return false;
    }
}

[[nodiscard]] constexpr bool isPsramGpio(ChipPackage package, int gpio) noexcept
{
    switch (package) {
    case ChipPackage::kD0wd:
        return gpio == 16 || gpio == 17;
    case ChipPackage::kD0wdr2V3:
        return gpio == 16;
    case ChipPackage::kU4wdh:
    default:
        return false;
    }
}

[[nodiscard]] constexpr bool isInputOnlyGpio(int gpio) noexcept
{
    return gpio >= 34 && gpio <= 39;
}

[[nodiscard]] constexpr Finding checkPin(int gpio, bool outputOrBidir,
                                         const Limits &limits) noexcept
{
    if (gpio == -1) {
        return Finding{};
    }
    if (!isValidGpio(gpio)) {
        return Finding{Issue::kPinRange, gpio, -1};
    }
    if (isFlashGpio(limits.package, gpio)) {
        return Finding{Issue::kPinFlash, gpio, -1};
    }
    if (limits.psram && isPsramGpio(limits.package, gpio)) {
        return Finding{Issue::kPinPsram, gpio, -1};
    }
    if (outputOrBidir && isInputOnlyGpio(gpio)) {
        return Finding{Issue::kPinInputOnly, gpio, -1};
    }
    return Finding{};
}

[[nodiscard]] constexpr Finding checkUarts(const Profile &profile, const Limits &limits) noexcept
{
    unsigned usedMask = 0U;
    const std::array uarts{limits.consoleUart, profile.gnss.uart, profile.cellular.uart};
    for (int uart : uarts) {
        if (uart == -1) {
            continue;
        }
        if (uart < 0 || uart > 2) {
            return Finding{Issue::kUartRange, -1, uart};
        }
        const unsigned bit = 1U << static_cast<unsigned>(uart);
        if ((usedMask & bit) != 0U) {
            return Finding{Issue::kUartDuplicate, -1, uart};
        }
        usedMask |= bit;
    }
    return Finding{};
}

struct Tracker {
    uint64_t usedAll = 0U;
    uint64_t safeEligible = 0U;
    uint64_t usedSafe = 0U;

    [[nodiscard]] constexpr Finding claim(int gpio, bool outputOrBidir, bool allowSafeOverlap,
                                          const Limits &limits) noexcept
    {
        if (gpio == -1) {
            return Finding{};
        }
        if (const Finding f = checkPin(gpio, outputOrBidir, limits); f.issue != Issue::kNone) {
            return f;
        }
        const uint64_t bit = uint64_t{1U} << static_cast<unsigned>(gpio);
        if ((usedAll & bit) != 0U) {
            return Finding{Issue::kPinDuplicate, gpio, -1};
        }
        usedAll |= bit;
        if (allowSafeOverlap) {
            safeEligible |= bit;
        }
        return Finding{};
    }

    [[nodiscard]] constexpr Finding claimSafe(int gpio, const Limits &limits) noexcept
    {
        if (gpio == -1) {
            return Finding{};
        }
        if (const Finding f = checkPin(gpio, true, limits); f.issue != Issue::kNone) {
            return f;
        }
        const uint64_t bit = uint64_t{1U} << static_cast<unsigned>(gpio);
        if ((usedSafe & bit) != 0U) {
            return Finding{Issue::kPinDuplicate, gpio, -1};
        }
        if ((usedAll & bit) != 0U && (safeEligible & bit) == 0U) {
            return Finding{Issue::kPinDuplicate, gpio, -1};
        }
        usedSafe |= bit;
        return Finding{};
    }
};

[[nodiscard]] constexpr Finding checkI2cDevice(int port, int sda, int scl) noexcept
{
    if (port == -1) {
        if (sda != -1) {
            return Finding{Issue::kI2cMismatch, sda, -1};
        }
        if (scl != -1) {
            return Finding{Issue::kI2cMismatch, scl, -1};
        }
        return Finding{};
    }
    if (port < 0 || port > 1 || sda == -1 || scl == -1) {
        return Finding{Issue::kI2cMismatch, sda != -1 ? sda : scl, -1};
    }
    return Finding{};
}

[[nodiscard]] constexpr Finding checkI2c(const Profile &profile, const Limits &limits,
                                         Tracker &tracker) noexcept
{
    const std::array i2cPins{profile.charger.sdaGpio, profile.charger.sclGpio, profile.oled.sdaGpio,
                             profile.oled.sclGpio};
    for (int gpio : i2cPins) {
        if (const Finding f = checkPin(gpio, true, limits); f.issue != Issue::kNone) {
            return f;
        }
    }
    if (const Finding f = checkI2cDevice(profile.charger.i2cPort, profile.charger.sdaGpio,
                                         profile.charger.sclGpio);
        f.issue != Issue::kNone) {
        return f;
    }
    if (const Finding f =
            checkI2cDevice(profile.oled.i2cPort, profile.oled.sdaGpio, profile.oled.sclGpio);
        f.issue != Issue::kNone) {
        return f;
    }

    if (profile.charger.i2cPort >= 0) {
        if (const Finding f = tracker.claim(profile.charger.sdaGpio, true, false, limits);
            f.issue != Issue::kNone) {
            return f;
        }
        if (const Finding f = tracker.claim(profile.charger.sclGpio, true, false, limits);
            f.issue != Issue::kNone) {
            return f;
        }
    }

    if (profile.oled.i2cPort >= 0) {
        if (profile.charger.i2cPort >= 0 && profile.oled.i2cPort == profile.charger.i2cPort) {
            // 同 I2C 端口允许充电芯片与 OLED 共用总线，但 SDA/SCL 必须一致。
            if (profile.oled.sdaGpio != profile.charger.sdaGpio) {
                return Finding{Issue::kI2cMismatch, profile.oled.sdaGpio, -1};
            }
            if (profile.oled.sclGpio != profile.charger.sclGpio) {
                return Finding{Issue::kI2cMismatch, profile.oled.sclGpio, -1};
            }
        } else {
            if (const Finding f = tracker.claim(profile.oled.sdaGpio, true, false, limits);
                f.issue != Issue::kNone) {
                return f;
            }
            if (const Finding f = tracker.claim(profile.oled.sclGpio, true, false, limits);
                f.issue != Issue::kNone) {
                return f;
            }
        }
    }
    return Finding{};
}

/**
 * @brief 展开 Profile 及嵌套引脚结构的全部字段，字段数变化时编译失败
 * @param profile: 任意板级配置
 * @retval true 恒为真
 * @note 仅作编译期守卫。因此报错时，先把新引脚或端口加入 check()，再更新此处的展开。
 */
[[nodiscard]] constexpr bool fieldsCovered(const Profile &profile) noexcept
{
    [[maybe_unused]] const auto &[id, name, product, hardware, battery, idMin, idMax, gnss, hold,
                                  key, charger, oled, cellular, led, motor, beeper, safe, features,
                                  radio] = profile;
    [[maybe_unused]] const auto &[gUart, gRx, gTx, gPower, gHigh, gPort] = gnss;
    [[maybe_unused]] const auto &[hKind, hLatch, hKey, hSense, hOnMv, hTimeout] = hold;
    [[maybe_unused]] const auto &[kKey, kUsb, kChg, kKeyLow, kUsbLow, kChgLow, kReliable] = key;
    [[maybe_unused]] const auto &[cPort, cSda, cScl, cAddr, cReg02, cReg03] = charger;
    [[maybe_unused]] const auto &[oPort, oSda, oScl, oPower, oAddr, oRotated] = oled;
    [[maybe_unused]] const auto &[mUart, mRx, mTx, mPwren] = cellular;
    [[maybe_unused]] const auto &[iGpio, iHigh] = led;
    return true;
}
static_assert(fieldsCovered(Profile{}));

template <Issue I, int Gpio, int Uart> struct AssertAccepted {
    static_assert(I == Issue::kNone,
                  "board resource conflict (see template arguments: Issue, Gpio, Uart)");
    static constexpr bool value = (I == Issue::kNone);
};

} // namespace detail

/**
 * @brief 在编译期或运行期检查板级配置的引脚、UART 与 I2C 资源冲突
 * @param profile: 待检查的板级配置
 * @param limits: 芯片封装、PSRAM 与控制台资源约束
 * @retval Finding 首个冲突详情；无冲突时返回默认 Finding{Issue::kNone, -1, -1}
 * @note 纯 constexpr 函数，无平台依赖，不分配堆，线程/ISR 安全。
 */
[[nodiscard]] constexpr Finding check(const Profile &profile, const Limits &limits) noexcept
{
    if (limits.psram && limits.package == ChipPackage::kU4wdh) {
        return Finding{Issue::kPinPsram, -1, -1};
    }
    if (const Finding f = detail::checkUarts(profile, limits); f.issue != Issue::kNone) {
        return f;
    }

    detail::Tracker tracker{};
    if (const Finding f = tracker.claim(limits.consoleTxGpio, true, false, limits);
        f.issue != Issue::kNone) {
        return f;
    }
    if (const Finding f = tracker.claim(limits.consoleRxGpio, false, false, limits);
        f.issue != Issue::kNone) {
        return f;
    }

    const std::array inputs{
        profile.batteryAdcGpio,         profile.gnss.rxGpio,
        profile.cellular.rxGpio,        profile.powerHold.senseGpio,
        profile.powerKey.keyDetectGpio, profile.powerKey.usbDetectGpio,
        profile.powerKey.chgStatGpio,
    };
    for (int gpio : inputs) {
        if (const Finding f = tracker.claim(gpio, false, false, limits); f.issue != Issue::kNone) {
            return f;
        }
    }

    const std::array uartTxPins{profile.gnss.txGpio, profile.cellular.txGpio};
    for (int gpio : uartTxPins) {
        if (const Finding f = tracker.claim(gpio, true, false, limits); f.issue != Issue::kNone) {
            return f;
        }
    }

    const std::array safeOverlapOutputs{
        profile.gnss.powerGpio,       profile.cellular.pwrenGpio, profile.oled.powerGpio,
        profile.powerHold.latch.gpio, profile.powerHold.keyGpio,  profile.led.gpio,
        profile.motor.gpio,           profile.beeper.gpio,
    };
    for (int gpio : safeOverlapOutputs) {
        if (const Finding f = tracker.claim(gpio, true, true, limits); f.issue != Issue::kNone) {
            return f;
        }
    }

    if (const Finding f = detail::checkI2c(profile, limits, tracker); f.issue != Issue::kNone) {
        return f;
    }

    for (const SafeOutput &out : profile.safeOutputs) {
        if (const Finding f = tracker.claimSafe(out.gpio, limits); f.issue != Issue::kNone) {
            return f;
        }
    }
    return Finding{};
}

/**
 * @brief 编译期断言入口，用于在 static_assert 失败时将冲突类型与编号打印到诊断中
 * @tparam F: resource::check(...) 返回的检查结果
 * @retval true 检查通过（无冲突）
 * @note 若 F.issue != Issue::kNone，实例化即触发 static_assert，模板参数含 Issue/Gpio/Uart。
 */
template <Finding F> [[nodiscard]] constexpr bool accepted() noexcept
{
    return detail::AssertAccepted<F.issue, F.gpio, F.uart>::value;
}

} // namespace app::board::resource
