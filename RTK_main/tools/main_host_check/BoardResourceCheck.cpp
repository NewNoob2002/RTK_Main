// 主机测试 ADR-0032 板级配置编译期资源冲突检查（正例、负例与合法共用）。
// 单线程测试进程，无平台硬件、非 ISR。
#include <array>
#include <cstdio>
#include <cstdlib>

#include "BareBoard.hpp"
#include "board/BoardProfile.hpp"
#include "board/ResourceCheck.hpp"

namespace {

using app::board::BoardId;
using app::board::byId;
using app::board::HoldKind;
using app::board::Profile;
using app::board::profiles;
using app::board::SafeOutput;
using app::board::resource::accepted;
using app::board::resource::check;
using app::board::resource::ChipPackage;
using app::board::resource::Finding;
using app::board::resource::Issue;
using app::board::resource::Limits;

int s_failures = 0;

/**
 * @brief 累计并打印失败表达式
 * @param ok: 检查结果
 * @param expression: 失败时打印的文字
 * @note 单线程测试，非 ISR。
 */
void expect(bool ok, const char *expression) noexcept
{
    if (!ok) {
        std::printf("FAIL %s\n", expression);
        ++s_failures;
    }
}

#define EXPECT(condition) expect((condition), #condition)

/**
 * @brief 核对检查结果与期望的冲突类型、GPIO 及 UART 编号
 * @param actual: 实际检查结果
 * @param expected: 期望检查结果
 * @param label: 用例标签
 * @note 单线程测试，非 ISR。
 */
void expectFinding(const Finding &actual, const Finding &expected, const char *label) noexcept
{
    if (actual != expected) {
        std::printf(
            "FAIL %s: got {issue=%u, gpio=%d, uart=%d}, want {issue=%u, gpio=%d, uart=%d}\n", label,
            static_cast<unsigned>(actual.issue), actual.gpio, actual.uart,
            static_cast<unsigned>(expected.issue), expected.gpio, expected.uart);
        ++s_failures;
    }
}

// 编译期正例 1：U4WDH 下使用 GPIO9 / GPIO10 合法。
constexpr Profile kU4wdhGpio910Profile{
    .gnss = {.uart = 2, .rxGpio = 9, .txGpio = 10},
    .led = {.gpio = 13, .activeHigh = true},
};
constexpr Limits kU4wdhLimits{.package = ChipPackage::kU4wdh, .psram = false};
static_assert(accepted<check(kU4wdhGpio910Profile, kU4wdhLimits)>());

// 编译期正例 2：合法共用（同 I2C 端口共用 SDA/SCL，safeOutputs 覆盖各类输出）与启动绑定脚不报错。
constexpr std::array kSharedSafeOutputs{
    SafeOutput{13, true},  // beeper
    SafeOutput{15, false}, // motor（启动绑定脚）
    SafeOutput{23, false}, // led
    SafeOutput{26, false}, // cellular.pwrenGpio
    SafeOutput{12, false}, // oled.powerGpio（启动绑定脚）
    SafeOutput{25, false}, // gnss.powerGpio
    SafeOutput{4, false},  // powerHold.latch.gpio
    SafeOutput{19, false}, // 独立安全输出
};
constexpr Profile kSharedValidProfile{
    .batteryAdcGpio = 34,
    .gnss = {.uart = 2, .rxGpio = 35, .txGpio = 17, .powerGpio = 25},
    .powerHold = {.kind = HoldKind::kLatchGpio, .latch = {4, true}, .senseGpio = 36},
    .powerKey = {.keyDetectGpio = 0, .usbDetectGpio = 5, .chgStatGpio = 2},
    .charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22},
    .oled = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22, .powerGpio = 12},
    .cellular = {.uart = 1, .rxGpio = 39, .txGpio = 33, .pwrenGpio = 26},
    .led = {.gpio = 23, .activeHigh = true},
    .motor = {.gpio = 15, .activeHigh = true},
    .beeper = {.gpio = 13, .activeHigh = false},
    .safeOutputs = kSharedSafeOutputs,
};
static_assert(accepted<check(kSharedValidProfile, Limits{})>());

// 编译期正例 3：safeOutputs 与 powerHold.keyGpio 合法共用。
constexpr std::array kKeyHoldSafeOutputs{SafeOutput{4, false}};
constexpr Profile kKeyHoldProfile{
    .powerHold = {.kind = HoldKind::kKeyEmulate, .keyGpio = 4, .senseGpio = 37},
    .safeOutputs = kKeyHoldSafeOutputs,
};
static_assert(accepted<check(kKeyHoldProfile, Limits{})>());

// 编译期正例 4：D0WDR2-V3 开启 PSRAM 时仅占 GPIO16，GPIO17 仍可用。
constexpr Profile kR2V3Gpio17Profile{
    .gnss = {.uart = 2, .rxGpio = 18, .txGpio = 17},
};
constexpr Limits kR2V3PsramLimits{.package = ChipPackage::kD0wdr2V3, .psram = true};
static_assert(accepted<check(kR2V3Gpio17Profile, kR2V3PsramLimits)>());

/** @brief 验证正例：P2/无选配板、U4WDH GPIO9/10、合法共用、启动绑定脚、多 I2C 端口；非 ISR。 */
void checkPositive() noexcept
{
    const auto all = profiles();
    EXPECT(!all.empty());
    const Profile *p2 = byId(BoardId::kP2V141);
    const Profile *bare = &main_host_check::kBareBoard;
    EXPECT(p2 != nullptr && bare != nullptr);
    const Limits d0wd{};
    for (const Profile &profile : all) {
        expectFinding(check(profile, d0wd), Finding{}, "registered profile on kD0wd");
    }
    if (p2 != nullptr) {
        expectFinding(check(*p2, Limits{.package = ChipPackage::kD0wdr2V3, .psram = false}),
                      Finding{}, "P2 on kD0wdr2V3 without psram");
    }
    if (bare != nullptr) {
        expectFinding(check(*bare, Limits{.package = ChipPackage::kD0wdr2V3, .psram = false}),
                      Finding{}, "bare board on kD0wdr2V3 without psram");
    }

    // U4WDH 允许 GPIO9/10。
    expectFinding(check(kU4wdhGpio910Profile, kU4wdhLimits), Finding{}, "U4WDH GPIO9/10");

    // 合法共用与启动绑定脚（0、2、5、12、15）。
    expectFinding(check(kSharedValidProfile, d0wd), Finding{}, "shared I2C + safeOutputs + strap");

    // 不同 I2C 端口使用互不重叠引脚。
    constexpr Profile kTwoI2cBuses{
        .charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22},
        .oled = {.i2cPort = 1, .sdaGpio = 18, .sclGpio = 19},
    };
    expectFinding(check(kTwoI2cBuses, d0wd), Finding{}, "two disjoint I2C buses");

    // 仅输入脚 34-39 允许用于全部输入角色（含 consoleRxGpio）。
    constexpr Profile kAllInputsOn34To39{
        .batteryAdcGpio = 34,
        .gnss = {.uart = 2, .rxGpio = 35, .txGpio = 17},
        .powerHold = {.senseGpio = 36},
        .powerKey = {.keyDetectGpio = 37, .usbDetectGpio = 38, .chgStatGpio = 39},
    };
    expectFinding(check(kAllInputsOn34To39, d0wd), Finding{}, "inputs on 34-39");

    constexpr Limits kConsoleRx35{.consoleRxGpio = 35};
    expectFinding(check(Profile{}, kConsoleRx35), Finding{}, "console RX on GPIO35");

    // 空配置与禁用控制台均通过。
    constexpr Limits kNoConsole{.consoleUart = -1, .consoleTxGpio = -1, .consoleRxGpio = -1};
    expectFinding(check(Profile{}, kNoConsole), Finding{}, "empty profile without console");
}

/** @brief 验证引脚范围与 Flash/PSRAM 负例；单线程测试，非 ISR。 */
void checkPinRangeFlashPsramNegative() noexcept
{
    const Limits d0wd{};

    // kPinRange：越界与不存在引脚（< -1、> 39、20、24、28-31）。
    constexpr std::array kInvalidPins{-2, 20, 24, 28, 29, 30, 31, 40};
    for (int pin : kInvalidPins) {
        Profile p{};
        p.led.gpio = pin;
        expectFinding(check(p, d0wd), Finding{Issue::kPinRange, pin, -1}, "kPinRange led");
    }
    expectFinding(check(Profile{}, Limits{.consoleTxGpio = 20}), Finding{Issue::kPinRange, 20, -1},
                  "kPinRange consoleTx");

    // kPinFlash：D0WD / D0WDR2-V3 禁止 6-11。
    for (int pin = 6; pin <= 11; ++pin) {
        Profile p{};
        p.led.gpio = pin;
        expectFinding(check(p, d0wd), Finding{Issue::kPinFlash, pin, -1}, "kPinFlash D0WD");
        expectFinding(check(p, Limits{.package = ChipPackage::kD0wdr2V3}),
                      Finding{Issue::kPinFlash, pin, -1}, "kPinFlash D0WDR2-V3");
    }
    // kPinFlash：U4WDH 禁止 6、7、8、11、16、17（允许 9、10）。
    constexpr std::array kU4wdhFlashPins{6, 7, 8, 11, 16, 17};
    for (int pin : kU4wdhFlashPins) {
        Profile p{};
        p.led.gpio = pin;
        expectFinding(check(p, kU4wdhLimits), Finding{Issue::kPinFlash, pin, -1},
                      "kPinFlash U4WDH");
    }
    // P2 在 U4WDH 下必须报 kPinFlash（GPIO16/17 被 GNSS 占用）。
    const Profile *p2 = byId(BoardId::kP2V141);
    EXPECT(p2 != nullptr);
    if (p2 != nullptr) {
        const Finding f = check(*p2, kU4wdhLimits);
        EXPECT(f.issue == Issue::kPinFlash && (f.gpio == 16 || f.gpio == 17) && f.uart == -1);
    }

    // kPinPsram：P2 在 psram = true 下必须报 kPinPsram。
    const Limits d0wdPsram{.package = ChipPackage::kD0wd, .psram = true};
    if (p2 != nullptr) {
        const Finding f = check(*p2, d0wdPsram);
        EXPECT(f.issue == Issue::kPinPsram && (f.gpio == 16 || f.gpio == 17) && f.uart == -1);
    }
    // D0WD + PSRAM 禁止 16、17。
    for (int pin : std::array{16, 17}) {
        Profile p{};
        p.led.gpio = pin;
        expectFinding(check(p, d0wdPsram), Finding{Issue::kPinPsram, pin, -1}, "kPinPsram D0WD");
    }
    // D0WDR2-V3 + PSRAM 仅禁止 16，允许 17。
    {
        Profile p{};
        p.led.gpio = 16;
        expectFinding(check(p, kR2V3PsramLimits), Finding{Issue::kPinPsram, 16, -1},
                      "kPinPsram D0WDR2-V3 GPIO16");
    }
    // U4WDH 不支持 PSRAM。
    expectFinding(check(Profile{}, Limits{.package = ChipPackage::kU4wdh, .psram = true}),
                  Finding{Issue::kPinPsram, -1, -1}, "kPinPsram U4WDH unsupported");
}

/** @brief 验证仅输入脚、引脚重复、UART 与 I2C 负例；单线程测试，非 ISR。 */
void checkInputDupUartI2cNegative() noexcept
{
    const Limits d0wd{};

    // kPinInputOnly：输出与双向引脚不得使用 34-39。
    {
        Profile p{};
        p.gnss.txGpio = 34;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 34, -1},
                      "kPinInputOnly gnss.tx");
    }
    {
        Profile p{};
        p.cellular.txGpio = 35;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 35, -1},
                      "kPinInputOnly cellular.tx");
    }
    expectFinding(check(Profile{}, Limits{.consoleTxGpio = 36}),
                  Finding{Issue::kPinInputOnly, 36, -1}, "kPinInputOnly consoleTx");
    {
        Profile p{};
        p.gnss.powerGpio = 37;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 37, -1},
                      "kPinInputOnly gnss.power");
    }
    {
        Profile p{};
        p.cellular.pwrenGpio = 38;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 38, -1},
                      "kPinInputOnly cellular.pwren");
    }
    {
        Profile p{};
        p.oled.powerGpio = 39;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 39, -1},
                      "kPinInputOnly oled.power");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 34, .sclGpio = 22};
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 34, -1},
                      "kPinInputOnly charger.sda");
    }
    {
        Profile p{};
        p.oled = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 35};
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 35, -1},
                      "kPinInputOnly oled.scl");
    }
    {
        Profile p{};
        p.led.gpio = 36;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 36, -1}, "kPinInputOnly led");
    }
    {
        Profile p{};
        p.motor.gpio = 37;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 37, -1}, "kPinInputOnly motor");
    }
    {
        Profile p{};
        p.beeper.gpio = 38;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 38, -1},
                      "kPinInputOnly beeper");
    }
    {
        Profile p{};
        p.powerHold.latch.gpio = 39;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 39, -1},
                      "kPinInputOnly powerHold.latch");
    }
    {
        Profile p{};
        p.powerHold.keyGpio = 34;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 34, -1},
                      "kPinInputOnly powerHold.key");
    }
    {
        constexpr std::array kBadSafe{SafeOutput{35, false}};
        Profile p{};
        p.safeOutputs = kBadSafe;
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 35, -1},
                      "kPinInputOnly safeOutputs");
    }

    // kPinDuplicate：普通冲突、与控制台冲突、safeOutputs 自身/非允许对象冲突、跨 I2C 端口冲突。
    {
        Profile p{};
        p.led.gpio = 23;
        p.motor.gpio = 23;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 23, -1},
                      "kPinDuplicate led/motor");
    }
    {
        Profile p{};
        p.led.gpio = 1;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 1, -1},
                      "kPinDuplicate consoleTx");
    }
    {
        Profile p{};
        p.powerKey.keyDetectGpio = 3;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 3, -1},
                      "kPinDuplicate consoleRx");
    }
    {
        constexpr std::array kDupSafe{SafeOutput{13, true}, SafeOutput{13, false}};
        Profile p{};
        p.beeper.gpio = 13;
        p.safeOutputs = kDupSafe;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 13, -1},
                      "kPinDuplicate safeOutputs self");
    }
    {
        constexpr std::array kSafeOnInput{SafeOutput{18, false}};
        Profile p{};
        p.powerKey.keyDetectGpio = 18;
        p.safeOutputs = kSafeOnInput;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 18, -1},
                      "kPinDuplicate safeOutputs vs input");
    }
    {
        constexpr std::array kSafeOnUartTx{SafeOutput{17, false}};
        Profile p{};
        p.gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17};
        p.safeOutputs = kSafeOnUartTx;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 17, -1},
                      "kPinDuplicate safeOutputs vs UART TX");
    }
    {
        constexpr std::array kSafeOnUartRx{SafeOutput{16, false}};
        Profile p{};
        p.gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17};
        p.safeOutputs = kSafeOnUartRx;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 16, -1},
                      "kPinDuplicate safeOutputs vs UART RX");
    }
    {
        constexpr std::array kSafeOnI2c{SafeOutput{21, false}};
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22};
        p.safeOutputs = kSafeOnI2c;
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 21, -1},
                      "kPinDuplicate safeOutputs vs I2C");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22};
        p.oled = {.i2cPort = 1, .sdaGpio = 21, .sclGpio = 19};
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 21, -1},
                      "kPinDuplicate different I2C ports");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 21};
        expectFinding(check(p, d0wd), Finding{Issue::kPinDuplicate, 21, -1},
                      "kPinDuplicate I2C sda==scl");
    }

    // kUartRange：有效编号 0-2，-1 为未使用。
    {
        Profile p{};
        p.gnss.uart = 3;
        expectFinding(check(p, d0wd), Finding{Issue::kUartRange, -1, 3}, "kUartRange gnss=3");
    }
    {
        Profile p{};
        p.cellular.uart = -2;
        expectFinding(check(p, d0wd), Finding{Issue::kUartRange, -1, -2}, "kUartRange cellular=-2");
    }
    expectFinding(check(Profile{}, Limits{.consoleUart = 3}), Finding{Issue::kUartRange, -1, 3},
                  "kUartRange console=3");

    // kUartDuplicate：GNSS、4G、控制台不得重复。
    {
        Profile p{};
        p.gnss.uart = 0;
        expectFinding(check(p, d0wd), Finding{Issue::kUartDuplicate, -1, 0},
                      "kUartDuplicate gnss vs console");
    }
    {
        Profile p{};
        p.gnss.uart = 1;
        p.cellular.uart = 1;
        expectFinding(check(p, d0wd), Finding{Issue::kUartDuplicate, -1, 1},
                      "kUartDuplicate gnss vs cellular");
    }

    // kI2cMismatch：同端口 SDA/SCL 不一致、交换或端口/引脚不完整。
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22};
        p.oled = {.i2cPort = 0, .sdaGpio = 19, .sclGpio = 22};
        expectFinding(check(p, d0wd), Finding{Issue::kI2cMismatch, 19, -1},
                      "kI2cMismatch same port SDA");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22};
        p.oled = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 19};
        expectFinding(check(p, d0wd), Finding{Issue::kI2cMismatch, 19, -1},
                      "kI2cMismatch same port SCL");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = 22};
        p.oled = {.i2cPort = 0, .sdaGpio = 22, .sclGpio = 21};
        expectFinding(check(p, d0wd), Finding{Issue::kI2cMismatch, 22, -1},
                      "kI2cMismatch same port swapped");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = -1};
        expectFinding(check(p, d0wd), Finding{Issue::kI2cMismatch, 21, -1},
                      "kI2cMismatch incomplete bus");
    }
    {
        Profile p{};
        p.oled = {.i2cPort = -1, .sdaGpio = 21, .sclGpio = -1};
        expectFinding(check(p, d0wd), Finding{Issue::kI2cMismatch, 21, -1},
                      "kI2cMismatch pin without port");
    }
    {
        Profile p{};
        p.charger = {.i2cPort = 2, .sdaGpio = 21, .sclGpio = 22};
        expectFinding(check(p, d0wd), Finding{Issue::kI2cMismatch, 21, -1},
                      "kI2cMismatch invalid port 2");
    }
    {
        Profile p{};
        p.can = {.txGpio = 22, .rxGpio = -1};
        expectFinding(check(p, d0wd), Finding{Issue::kCanMismatch, 22, -1},
                      "kCanMismatch tx without rx");
    }
    {
        Profile p{};
        p.can = {.txGpio = -1, .rxGpio = 21};
        expectFinding(check(p, d0wd), Finding{Issue::kCanMismatch, 21, -1},
                      "kCanMismatch rx without tx");
    }
    {
        Profile p{};
        p.can = {.txGpio = 34, .rxGpio = 21};
        expectFinding(check(p, d0wd), Finding{Issue::kPinInputOnly, 34, -1},
                      "kPinInputOnly can tx");
    }
}

/** @brief 逐个把每个引脚字段设为控制台 TX，确认没有字段漏检；单线程测试，非 ISR。 */
void checkEveryPinField() noexcept
{
    using Setter = void (*)(Profile &, int) noexcept;
    constexpr std::array<Setter, 24U> kSetters{
        [](Profile &p, int g) noexcept { p.batteryAdcGpio = g; },
        [](Profile &p, int g) noexcept { p.gnss.rxGpio = g; },
        [](Profile &p, int g) noexcept { p.gnss.txGpio = g; },
        [](Profile &p, int g) noexcept { p.gnss.powerGpio = g; },
        [](Profile &p, int g) noexcept { p.powerHold.latch.gpio = g; },
        [](Profile &p, int g) noexcept { p.powerHold.keyGpio = g; },
        [](Profile &p, int g) noexcept { p.powerHold.senseGpio = g; },
        [](Profile &p, int g) noexcept { p.powerKey.keyDetectGpio = g; },
        [](Profile &p, int g) noexcept { p.powerKey.usbDetectGpio = g; },
        [](Profile &p, int g) noexcept { p.powerKey.chgStatGpio = g; },
        [](Profile &p, int g) noexcept { p.charger = {.i2cPort = 0, .sdaGpio = g, .sclGpio = 22}; },
        [](Profile &p, int g) noexcept { p.charger = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = g}; },
        [](Profile &p, int g) noexcept { p.oled = {.i2cPort = 0, .sdaGpio = g, .sclGpio = 22}; },
        [](Profile &p, int g) noexcept { p.oled = {.i2cPort = 0, .sdaGpio = 21, .sclGpio = g}; },
        [](Profile &p, int g) noexcept { p.oled.powerGpio = g; },
        [](Profile &p, int g) noexcept { p.cellular.rxGpio = g; },
        [](Profile &p, int g) noexcept { p.cellular.txGpio = g; },
        [](Profile &p, int g) noexcept { p.cellular.pwrenGpio = g; },
        [](Profile &p, int g) noexcept { p.can = {.txGpio = g, .rxGpio = 21}; },
        [](Profile &p, int g) noexcept { p.can = {.txGpio = 22, .rxGpio = g}; },
        [](Profile &p, int g) noexcept { p.led.gpio = g; },
        [](Profile &p, int g) noexcept { p.motor.gpio = g; },
        [](Profile &p, int g) noexcept { p.beeper.gpio = g; },
        [](Profile &p, int g) noexcept {
            static constexpr std::array kConsoleTx{SafeOutput{1, false}};
            if (g == kConsoleTx.front().gpio) {
                p.safeOutputs = kConsoleTx;
            }
        },
    };
    for (const Setter set : kSetters) {
        Profile p{};
        set(p, 1);
        expectFinding(check(p, Limits{}), Finding{Issue::kPinDuplicate, 1, -1},
                      "pin field unchecked");
    }
}

} // namespace

/**
 * @brief 运行板级资源冲突检查正反用例
 * @retval EXIT_SUCCESS 用例全通过
 * @retval EXIT_FAILURE 存在失败用例
 * @note 单线程主机测试，非 ISR。
 */
int main()
{
    checkPositive();
    checkPinRangeFlashPsramNegative();
    checkInputDupUartI2cNegative();
    checkEveryPinField();
    return s_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
