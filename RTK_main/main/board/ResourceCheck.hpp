// 板级配置编译期资源冲突检查（ADR-0032）。
// 纯头文件、全 constexpr、无 IDF 依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include "board/BoardProfile.hpp"

namespace app::board::resource {

/** @brief 目标芯片封装型号，决定 Flash 与 PSRAM 占用引脚集合。 */
enum class ChipPackage : uint8_t { kD0wd, kU4wdh, kD0wdr2V3, kUnknown };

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
    kCanMismatch,
};

/** @brief 默认控制台 UART0 发送与接收引脚。 */
inline constexpr int kDefaultConsoleTxGpio = 1;
inline constexpr int kDefaultConsoleRxGpio = 3;

/** @brief 芯片封装、PSRAM 开关与控制台串口约束。 */
struct Limits {
    ChipPackage package = ChipPackage::kD0wd;
    bool psram = false;
    int consoleUart = 0;
    int consoleTxGpio = kDefaultConsoleTxGpio;
    int consoleRxGpio = kDefaultConsoleRxGpio;
};

/**
 * @brief 返回指定产品族的封装与 PSRAM 资源限制（ADR-0032 §1、§3）
 * @param family: 产品族枚举
 * @retval 该产品族对应的芯片封装、PSRAM 与控制台串口约束
 * @note 纯 constexpr 函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr Limits familyLimits(ProductFamily family) noexcept
{
    switch (family) {
    case ProductFamily::kEsp324m:
        return Limits{.package = ChipPackage::kU4wdh, .psram = false};
    case ProductFamily::kEsp328m:
        return Limits{.package = ChipPackage::kD0wd, .psram = true};
    case ProductFamily::kP24m:
    default:
        return Limits{.package = ChipPackage::kD0wd, .psram = false};
    }
}

/** @brief 资源检查结果；无冲突时 issue 为 kNone，gpio/uart 为 -1。 */
struct Finding {
    Issue issue = Issue::kNone;
    int gpio = -1;
    int uart = -1;

    constexpr bool operator==(const Finding &) const noexcept = default;
};

namespace detail {

inline constexpr int kUnused = -1;
inline constexpr int kGpioLast = 39;
inline constexpr int kInputOnlyFirst = 34;
inline constexpr int kUartLast = 2;
inline constexpr int kI2cPortLast = 1;

inline constexpr std::array kMissingPins{20, 24, 28, 29, 30, 31};
inline constexpr std::array kD0wdFlashPins{6, 7, 8, 9, 10, 11};
// U4WDH 内部 Flash 占用 GPIO6/7/8/11/16/17，GPIO9/10 可供外设使用。
inline constexpr std::array kU4wdhFlashPins{6, 7, 8, 11, 16, 17};
inline constexpr std::array kD0wdPsramPins{16, 17};
inline constexpr std::array kD0wdr2V3PsramPins{16};

/** @brief 判断引脚是否在列表中。 @param pins: 引脚列表。 @param gpio: 引脚编号。 @retval true 在列表中。 @note 纯函数。 */
[[nodiscard]] constexpr bool contains(std::span<const int> pins, int gpio) noexcept
{
    return std::ranges::find(pins, gpio) != pins.end();
}

/** @brief 取得封装内部 Flash 占用的引脚。 @param package: 芯片封装。 @retval 静态引脚列表。 @note 纯函数。 */
[[nodiscard]] constexpr std::span<const int> flashPins(ChipPackage package) noexcept
{
    if (package == ChipPackage::kU4wdh) {
        return kU4wdhFlashPins;
    }
    return kD0wdFlashPins;
}

/** @brief 取得启用 PSRAM 时占用的引脚。 @param package: 芯片封装。 @retval 静态引脚列表，不支持 PSRAM 时为空。 @note 纯函数。 */
[[nodiscard]] constexpr std::span<const int> psramPins(ChipPackage package) noexcept
{
    switch (package) {
    case ChipPackage::kD0wd:
        return kD0wdPsramPins;
    case ChipPackage::kD0wdr2V3:
        return kD0wdr2V3PsramPins;
    case ChipPackage::kU4wdh:
    default:
        return {};
    }
}

/** @brief 检查单个引脚能否用于指定方向，不判断重复。 @param gpio: 引脚编号，-1 跳过。 @param output: 是否输出或双向。 @param limits: 芯片约束。 @retval 首个冲突。 @note 纯函数。 */
[[nodiscard]] constexpr Finding checkPin(int gpio, bool output, const Limits &limits) noexcept
{
    if (gpio == kUnused) {
        return Finding{};
    }
    if (gpio < 0 || gpio > kGpioLast || contains(kMissingPins, gpio)) {
        return Finding{Issue::kPinRange, gpio, kUnused};
    }
    if (contains(flashPins(limits.package), gpio)) {
        return Finding{Issue::kPinFlash, gpio, kUnused};
    }
    if (limits.psram && contains(psramPins(limits.package), gpio)) {
        return Finding{Issue::kPinPsram, gpio, kUnused};
    }
    if (output && gpio >= kInputOnlyFirst) {
        return Finding{Issue::kPinInputOnly, gpio, kUnused};
    }
    return Finding{};
}

/** @brief 检查控制台、GNSS 与 4G 的 UART 编号范围和重复。 @param profile: 板级配置。 @param limits: 控制台约束。 @retval 首个冲突。 @note 纯函数。 */
[[nodiscard]] constexpr Finding checkUarts(const Profile &profile, const Limits &limits) noexcept
{
    unsigned usedMask = 0U;
    const std::array uarts{limits.consoleUart, profile.gnss.uart, profile.cellular.uart};
    for (const int uart : uarts) {
        if (uart == kUnused) {
            continue;
        }
        if (uart < 0 || uart > kUartLast) {
            return Finding{Issue::kUartRange, kUnused, uart};
        }
        const unsigned bit = 1U << static_cast<unsigned>(uart);
        if ((usedMask & bit) != 0U) {
            return Finding{Issue::kUartDuplicate, kUnused, uart};
        }
        usedMask |= bit;
    }
    return Finding{};
}

/** 引脚用途：安全电平可覆盖的输出允许同时出现在 safeOutputs 中。 */
enum class Use : uint8_t { kInput, kOutput, kSafeCoveredOutput };

/** 已占用引脚的位掩码；仅在 check() 内按值使用。 */
struct Tracker {
    uint64_t used = 0U;
    uint64_t safeCovered = 0U;
    uint64_t safe = 0U;

    /** @brief 依次登记一组同用途引脚。 @param pins: 引脚编号，-1 跳过。 @param use: 用途。 @param limits: 芯片约束。 @retval 首个冲突。 @note 纯计算，非 ISR 限制。 */
    [[nodiscard]] constexpr Finding claim(std::span<const int> pins, Use use,
                                          const Limits &limits) noexcept
    {
        for (const int gpio : pins) {
            if (gpio == kUnused) {
                continue;
            }
            const Finding found = checkPin(gpio, use != Use::kInput, limits);
            if (found.issue != Issue::kNone) {
                return found;
            }
            const uint64_t bit = uint64_t{1U} << static_cast<unsigned>(gpio);
            if ((used & bit) != 0U) {
                return Finding{Issue::kPinDuplicate, gpio, kUnused};
            }
            used |= bit;
            safeCovered |= use == Use::kSafeCoveredOutput ? bit : 0U;
        }
        return Finding{};
    }

    /** @brief 登记上电安全输出；它是既有输出的初始电平，只与非输出用途或自身重复冲突。 @param outputs: 安全输出表。 @param limits: 芯片约束。 @retval 首个冲突。 @note 须在其他引脚登记之后调用。 */
    [[nodiscard]] constexpr Finding claimSafe(std::span<const SafeOutput> outputs,
                                              const Limits &limits) noexcept
    {
        for (const SafeOutput &output : outputs) {
            if (output.gpio == kUnused) {
                continue;
            }
            const Finding found = checkPin(output.gpio, true, limits);
            if (found.issue != Issue::kNone) {
                return found;
            }
            const uint64_t bit = uint64_t{1U} << static_cast<unsigned>(output.gpio);
            if (((safe | (used & ~safeCovered)) & bit) != 0U) {
                return Finding{Issue::kPinDuplicate, output.gpio, kUnused};
            }
            safe |= bit;
        }
        return Finding{};
    }
};

/** I2C 设备的端口与引脚。 */
struct I2cBus {
    int port = kUnused;
    int sda = kUnused;
    int scl = kUnused;
};

/** @brief 检查单个 I2C 设备的引脚可用性，以及端口与引脚是否成套填写。 @param bus: 端口与引脚。 @param limits: 芯片约束。 @retval 首个冲突。 @note 纯函数。 */
[[nodiscard]] constexpr Finding checkI2cBus(const I2cBus &bus, const Limits &limits) noexcept
{
    for (const int gpio : std::array{bus.sda, bus.scl}) {
        const Finding found = checkPin(gpio, true, limits);
        if (found.issue != Issue::kNone) {
            return found;
        }
    }
    const int anyPin = bus.sda != kUnused ? bus.sda : bus.scl;
    const bool absent = bus.port == kUnused && anyPin == kUnused;
    const bool complete =
        bus.port >= 0 && bus.port <= kI2cPortLast && bus.sda != kUnused && bus.scl != kUnused;
    return absent || complete ? Finding{} : Finding{Issue::kI2cMismatch, anyPin, kUnused};
}

/** @brief 检查充电芯片与 OLED 的 I2C 引脚；同端口须使用相同引脚，只登记一次。 @param profile: 板级配置。 @param limits: 芯片约束。 @param[in,out] tracker: 占用记录。 @retval 首个冲突。 @note 纯计算。 */
[[nodiscard]] constexpr Finding checkI2c(const Profile &profile, const Limits &limits,
                                         Tracker &tracker) noexcept
{
    const I2cBus charger{profile.charger.i2cPort, profile.charger.sdaGpio, profile.charger.sclGpio};
    const I2cBus oled{profile.oled.i2cPort, profile.oled.sdaGpio, profile.oled.sclGpio};
    for (const I2cBus &bus : std::array{charger, oled}) {
        const Finding found = checkI2cBus(bus, limits);
        if (found.issue != Issue::kNone) {
            return found;
        }
    }
    const Finding found = tracker.claim(std::array{charger.sda, charger.scl}, Use::kOutput, limits);
    if (found.issue != Issue::kNone) {
        return found;
    }
    if (oled.port == kUnused || oled.port != charger.port) {
        return tracker.claim(std::array{oled.sda, oled.scl}, Use::kOutput, limits);
    }
    if (oled.sda != charger.sda) {
        return Finding{Issue::kI2cMismatch, oled.sda, kUnused};
    }
    if (oled.scl != charger.scl) {
        return Finding{Issue::kI2cMismatch, oled.scl, kUnused};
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
    [[maybe_unused]] const auto &[id, name, product, hardware, battery, gnss, hold, key, charger,
                                  oled, cellular, can, led, motor, beeper, safe, features, radio] =
        profile;
    [[maybe_unused]] const auto &[gUart, gRx, gTx, gPower, gHigh, gPort] = gnss;
    [[maybe_unused]] const auto &[hKind, hLatch, hKey, hSense, hOnMv, hTimeout] = hold;
    [[maybe_unused]] const auto &[kKey, kUsb, kChg, kKeyLow, kUsbLow, kChgLow, kReliable] = key;
    [[maybe_unused]] const auto &[cPort, cSda, cScl, cAddr, cReg02, cReg03] = charger;
    [[maybe_unused]] const auto &[oPort, oSda, oScl, oPower, oAddr, oRotated] = oled;
    [[maybe_unused]] const auto &[mUart, mRx, mTx, mPwren] = cellular;
    [[maybe_unused]] const auto &[canTx, canRx] = can;
    [[maybe_unused]] const auto &[iGpio, iHigh] = led;
    return true;
}
static_assert(fieldsCovered(Profile{}));

template <Issue I, int Gpio, int Uart> struct AssertAccepted {
    static_assert(I == Issue::kNone,
                  "board resource conflict (see template arguments: Issue, Gpio, Uart)");
    static constexpr bool kValue = I == Issue::kNone;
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
    using detail::Use;
    if (limits.psram && detail::psramPins(limits.package).empty()) {
        return Finding{Issue::kPinPsram, detail::kUnused, detail::kUnused};
    }
    const std::array consoleTx{limits.consoleTxGpio};
    const std::array inputs{
        limits.consoleRxGpio,
        profile.batteryAdcGpio,
        profile.gnss.rxGpio,
        profile.cellular.rxGpio,
        profile.can.rxGpio,
        profile.powerHold.senseGpio,
        profile.powerKey.keyDetectGpio,
        profile.powerKey.usbDetectGpio,
        profile.powerKey.chgStatGpio,
    };
    const std::array uartTx{profile.gnss.txGpio, profile.cellular.txGpio, profile.can.txGpio};
    const std::array outputs{
        profile.gnss.powerGpio,       profile.cellular.pwrenGpio, profile.oled.powerGpio,
        profile.powerHold.latch.gpio, profile.powerHold.keyGpio,  profile.led.gpio,
        profile.motor.gpio,           profile.beeper.gpio,
    };

    const bool canPartial =
        (profile.can.txGpio == detail::kUnused) != (profile.can.rxGpio == detail::kUnused);
    if (canPartial) {
        const int pin =
            profile.can.txGpio != detail::kUnused ? profile.can.txGpio : profile.can.rxGpio;
        return Finding{Issue::kCanMismatch, pin, detail::kUnused};
    }

    detail::Tracker tracker{};
    Finding found = detail::checkUarts(profile, limits);
    // 按序执行，保留首个冲突；safeOutputs 依赖前面的登记结果，必须最后检查。
    found = found.issue == Issue::kNone ? tracker.claim(consoleTx, Use::kOutput, limits) : found;
    found = found.issue == Issue::kNone ? tracker.claim(inputs, Use::kInput, limits) : found;
    found = found.issue == Issue::kNone ? tracker.claim(uartTx, Use::kOutput, limits) : found;
    found = found.issue == Issue::kNone ? tracker.claim(outputs, Use::kSafeCoveredOutput, limits)
                                        : found;
    found = found.issue == Issue::kNone ? detail::checkI2c(profile, limits, tracker) : found;
    return found.issue == Issue::kNone ? tracker.claimSafe(profile.safeOutputs, limits) : found;
}

/**
 * @brief 检查单个 GPIO 在当前芯片/产品族约束下是否合法（不检查多外设重复）
 * @param gpio: 引脚编号，-1 表示跳过
 * @param output: true 表示需要输出/双向能力，false 表示仅输入
 * @param limits: 芯片封装与 PSRAM 约束
 * @retval 首个冲突；无冲突时 issue 为 Issue::kNone
 * @note 纯 constexpr 函数，可供运行期诊断命令复用来拦截 Flash/PSRAM/只输入脚。
 */
[[nodiscard]] constexpr Finding checkPin(int gpio, bool output, const Limits &limits) noexcept
{
    return detail::checkPin(gpio, output, limits);
}

/**
 * @brief 编译期断言入口，用于在 static_assert 失败时将冲突类型与编号打印到诊断中
 * @tparam F: resource::check(...) 返回的检查结果
 * @retval true 检查通过（无冲突）
 * @note 若 F.issue != Issue::kNone，实例化即触发 static_assert，模板参数含 Issue/Gpio/Uart。
 */
template <Finding F> [[nodiscard]] constexpr bool accepted() noexcept
{
    return detail::AssertAccepted<F.issue, F.gpio, F.uart>::kValue;
}

} // namespace app::board::resource
