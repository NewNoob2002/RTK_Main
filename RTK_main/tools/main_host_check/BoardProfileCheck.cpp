// 主机测试 ADR-0015 的窗口、安全输出表及电源保持判定。
// 单线程测试进程，无平台硬件、非 ISR。
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "board/BoardProfile.hpp"

namespace {

using namespace app::board;

int s_failures = 0;

/**
 * @brief 累计并打印失败表达式
 * @param ok: 检查结果
 * @param expression: 失败时打印的文字
 * @note 单线程测试，非 ISR。
 */
void check(bool ok, const char *expression) noexcept
{
    if (!ok) {
        std::printf("FAIL %s\n", expression);
        ++s_failures;
    }
}

#define CHECK(condition) check((condition), #condition)

/**
 * @brief 检查指示引脚、特性位和安全态是否一致
 * @param profile: 被检查的板型
 * @note 单线程主机测试，非 ISR。
 */
void checkIndicators(const Profile &profile) noexcept
{
    constexpr std::array kFeatures{Feature::kLeds, Feature::kMotor, Feature::kBeeper};
    const std::array pins{profile.led, profile.motor, profile.beeper};
    for (size_t i = 0U; i < pins.size(); ++i) {
        const auto &pin = pins[i];
        CHECK(hasFeature(profile, kFeatures[i]) == (pin.gpio >= 0));
        bool safe = pin.gpio < 0;
        for (const auto &output : profile.safeOutputs) {
            safe = safe || (output.gpio == pin.gpio && output.high != pin.activeHigh);
        }
        CHECK(safe);
    }
    if (profile.id == BoardId::kP2V141) {
        CHECK(profile.led.gpio == 23 && profile.led.activeHigh);
        CHECK(profile.motor.gpio == 15 && profile.motor.activeHigh);
        CHECK(profile.beeper.gpio == 13 && !profile.beeper.activeHigh);
    } else {
        CHECK(profile.led.gpio == -1 && profile.motor.gpio == -1 && profile.beeper.gpio == -1);
    }
}

/** @brief 验证配置表的区间、电台标识及安全输出约束；单线程测试，非 ISR。 */
void checkProfiles() noexcept
{
    const auto all = profiles();
    CHECK(all.size() == 2U);
    for (const Profile &profile : all) {
        checkIndicators(profile);
        CHECK(byId(profile.id) == &profile);
        CHECK(profile.product != nullptr && std::string_view{profile.product}.size() > 0U);
        CHECK(profile.gnss.uart == CONFIG_RTK_GNSS_UART_NUM);
        CHECK(hasFeature(profile, Feature::kRadio) == (profile.radioModel != "NONE"));
        CHECK(!profile.radioModel.empty() && profile.radioModel.size() <= 8U);
        if (profile.id == BoardId::kE1DevKit) {
            CHECK(profile.idMinMv == 0U && profile.idMaxMv == 0U);
            CHECK(profile.safeOutputs.empty());
        } else {
            CHECK(profile.idMinMv >= 150U && profile.idMaxMv <= 2450U);
            CHECK(profile.idMinMv <= profile.idMaxMv);
            for (const Profile &other : all) {
                if (&profile != &other && other.id != BoardId::kE1DevKit) {
                    CHECK(profile.idMaxMv + 100U <= other.idMinMv ||
                          other.idMaxMv + 100U <= profile.idMinMv);
                }
            }
        }
        // 4G 引脚仅 kCellular 板型填写；PWREN 必须是 P2 安全输出（上电前低电平，模块断电）。
        if (hasFeature(profile, Feature::kCellular)) {
            CHECK(profile.cellular.uart == 1 && profile.cellular.rxGpio == 32);
            CHECK(profile.cellular.txGpio == 33 && profile.cellular.pwrenGpio == 26);
            bool pwrenSafeLow = false;
            for (const SafeOutput &output : profile.safeOutputs) {
                pwrenSafeLow =
                    pwrenSafeLow || (output.gpio == profile.cellular.pwrenGpio && !output.high);
            }
            CHECK(pwrenSafeLow);
        } else {
            CHECK(profile.cellular.uart < 0 && profile.cellular.pwrenGpio < 0);
        }
        CHECK(profile.safeOutputs.size() <= 8U);
        for (const SafeOutput &output : profile.safeOutputs) {
            CHECK(output.gpio >= 0 && output.gpio < 34);
            CHECK(output.gpio != profile.gnss.rxGpio && output.gpio != profile.gnss.txGpio &&
                  output.gpio != profile.gnss.powerGpio);
            for (const SafeOutput &other : profile.safeOutputs) {
                CHECK(&other == &output || other.gpio != output.gpio);
            }
        }
    }
    CHECK(byId(BoardId::kUnknown) == nullptr);
    constexpr Profile kUnknown{};
    checkIndicators(kUnknown);
    CHECK(std::string_view{kUnknown.product} == "RTK");
    CHECK(std::string_view{productName(nullptr)} == "RTK");
    constexpr Profile kNullProduct{.product = nullptr};
    CHECK(std::string_view{productName(&kNullProduct)} == "RTK");
    const Profile *e1 = byId(BoardId::kE1DevKit);
    CHECK(e1 != nullptr && std::string_view{e1->product} == "E1");
    CHECK(std::string_view{productName(e1)} == "E1");
    if (e1 != nullptr) {
        CHECK(linkIdleWaitMs(e1->powerHold) == 20U);
        CHECK(e1->batteryAdcGpio == -1 && std::string_view{e1->hardwareVersion} == "V1.1.0");
        CHECK(e1->powerKey.keyDetectGpio == -1 && e1->powerKey.usbDetectGpio == -1 &&
              e1->powerKey.chgStatGpio == -1);
        CHECK(e1->charger.i2cPort == -1 && e1->charger.sdaGpio == -1 && e1->charger.sclGpio == -1);
        CHECK(e1->oled.i2cPort == -1 && e1->oled.powerGpio == -1 &&
              !hasFeature(*e1, Feature::kOled));
        CHECK(hasFeature(*e1, Feature::kRadio) && hasFeature(*e1, Feature::kSd));
        CHECK(e1->radioModel == "5002D");
    }
    const Profile *p2 = byId(BoardId::kP2V141);
    CHECK(p2 != nullptr);
    if (p2 == nullptr) {
        return;
    }
    CHECK(linkIdleWaitMs(p2->powerHold) == 10U);
    CHECK(std::string_view{p2->product} == "P2");
    CHECK(p2->batteryAdcGpio == 34 && std::string_view{p2->hardwareVersion} == "V1.41");
    CHECK(std::string_view{productName(p2)} == "P2");
    CHECK(p2->gnss.receiverPort == 1U && p2->gnss.powerGpio == -1);
    CHECK(p2->powerKey.keyDetectGpio == 18 && p2->powerKey.usbDetectGpio == 27 &&
          p2->powerKey.chgStatGpio == 2 && p2->powerKey.chgStatReliable);
    CHECK(p2->powerKey.keyActiveLow && !p2->powerKey.usbActiveLow && p2->powerKey.chgActiveLow);
    CHECK(p2->charger.i2cPort == 0 && p2->charger.sdaGpio == 21 && p2->charger.sclGpio == 22);
    CHECK(p2->charger.addr == 0x1AU && p2->charger.reg02 == 0x34U && p2->charger.reg03 == 0xAAU);
    CHECK(hasFeature(*p2, Feature::kOled));
    CHECK(!hasFeature(*p2, Feature::kRadio) && !hasFeature(*p2, Feature::kSd));
    CHECK(p2->radioModel == "NONE");
    CHECK(p2->oled.i2cPort == 0 && p2->oled.sdaGpio == 21 && p2->oled.sclGpio == 22);
    CHECK(p2->oled.powerGpio == 12 && p2->oled.addr == 0x3CU && p2->oled.rotated180);
    constexpr std::array kOutputs{SafeOutput{13, true}, SafeOutput{15, false},
                                  SafeOutput{23, false}, SafeOutput{26, false},
                                  SafeOutput{4, false}};
    CHECK(p2->safeOutputs.size() == kOutputs.size());
    for (const SafeOutput &expected : kOutputs) {
        bool found = false;
        for (const SafeOutput &actual : p2->safeOutputs) {
            found = found || (actual.gpio == expected.gpio && actual.high == expected.high);
        }
        CHECK(found);
    }
    CHECK(matchById(1499U) == nullptr);
    CHECK(matchById(1500U) == p2);
    CHECK(matchById(1650U) == p2);
    CHECK(matchById(1800U) == p2);
    CHECK(matchById(1801U) == nullptr);
    CHECK(matchById(0U) == nullptr);
    CHECK(matchById(3300U) == nullptr);
}

/** @brief 验证连续三次、抖动复位和截止边界；单线程测试，非 ISR。 */
void checkPowerHold() noexcept
{
    const Profile *p2 = byId(BoardId::kP2V141);
    if (p2 == nullptr) {
        return;
    }
    const PowerHold &hold = p2->powerHold;
    CHECK(hold.kind == HoldKind::kKeyEmulate && hold.keyGpio == 4 && hold.senseGpio == 25);
    CHECK(hold.senseOnMv == 1600U && hold.holdTimeoutMs == 5000U);

    uint8_t streak = 0U;
    CHECK(checkHold(hold, 1600U, 10U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1630U, 20U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1650U, 30U, streak) == HoldDecision::kHeld);

    streak = 0U;
    CHECK(checkHold(hold, 1600U, 10U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1630U, 20U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1599U, 30U, streak) == HoldDecision::kContinue && streak == 0U);
    CHECK(checkHold(hold, 1650U, 40U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1630U, 50U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1600U, 60U, streak) == HoldDecision::kHeld);

    streak = 0U;
    CHECK(checkHold(hold, 1600U, 4980U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1600U, 4990U, streak) == HoldDecision::kContinue);
    CHECK(checkHold(hold, 1600U, 5000U, streak) == HoldDecision::kTimeout);
    CHECK(checkHold(hold, 1600U, 4999U, streak) == HoldDecision::kHeld);

    streak = 0U;
    for (uint32_t ms = 10U; ms < 5000U; ms += 10U) {
        CHECK(checkHold(hold, 1599U, ms, streak) == HoldDecision::kContinue);
    }
    CHECK(checkHold(hold, 1599U, 5000U, streak) == HoldDecision::kTimeout);
}

/**
 * @brief 用结构化绑定逐字段比对两个板型快照，增减任何字段均无法编译
 * @param actual: 待核对的配置表项
 * @param expected: 以字面量写出的期望快照
 * @note 单线程主机测试，非 ISR。
 */
void checkProfileSnapshot(const Profile &actual, const Profile &expected) noexcept
{
    const auto &[aId, aName, aProduct, aHwVer, aBatAdc, aIdMin, aIdMax, aGnss, aHold, aKey,
                 aCharger, aOled, aCellular, aLed, aMotor, aBeeper, aSafe, aFeatures, aRadio] =
        actual;
    const auto &[eId, eName, eProduct, eHwVer, eBatAdc, eIdMin, eIdMax, eGnss, eHold, eKey,
                 eCharger, eOled, eCellular, eLed, eMotor, eBeeper, eSafe, eFeatures, eRadio] =
        expected;

    CHECK(aId == eId);
    CHECK(aName != nullptr && eName != nullptr && std::string_view{aName} == eName);
    CHECK(aProduct != nullptr && eProduct != nullptr && std::string_view{aProduct} == eProduct);
    CHECK(aHwVer != nullptr && eHwVer != nullptr && std::string_view{aHwVer} == eHwVer);
    CHECK(aBatAdc == eBatAdc);
    CHECK(aIdMin == eIdMin && aIdMax == eIdMax);

    {
        const auto &[aUart, aRx, aTx, aPwr, aPwrHigh, aRecvPort] = aGnss;
        const auto &[eUart, eRx, eTx, ePwr, ePwrHigh, eRecvPort] = eGnss;
        CHECK(aUart == eUart && aRx == eRx && aTx == eTx && aPwr == ePwr && aPwrHigh == ePwrHigh &&
              aRecvPort == eRecvPort);
    }
    {
        const auto &[aKind, aLatch, aKeyGpio, aSense, aSenseMv, aTimeout] = aHold;
        const auto &[eKind, eLatch, eKeyGpio, eSense, eSenseMv, eTimeout] = eHold;
        const auto &[aLatchGpio, aLatchHigh] = aLatch;
        const auto &[eLatchGpio, eLatchHigh] = eLatch;
        CHECK(aKind == eKind && aLatchGpio == eLatchGpio && aLatchHigh == eLatchHigh &&
              aKeyGpio == eKeyGpio && aSense == eSense && aSenseMv == eSenseMv &&
              aTimeout == eTimeout);
    }
    {
        const auto &[aKeyDet, aUsbDet, aChgStat, aKeyLow, aUsbLow, aChgLow, aChgRel] = aKey;
        const auto &[eKeyDet, eUsbDet, eChgStat, eKeyLow, eUsbLow, eChgLow, eChgRel] = eKey;
        CHECK(aKeyDet == eKeyDet && aUsbDet == eUsbDet && aChgStat == eChgStat &&
              aKeyLow == eKeyLow && aUsbLow == eUsbLow && aChgLow == eChgLow && aChgRel == eChgRel);
    }
    {
        const auto &[aPort, aSda, aScl, aAddr, aReg02, aReg03] = aCharger;
        const auto &[ePort, eSda, eScl, eAddr, eReg02, eReg03] = eCharger;
        CHECK(aPort == ePort && aSda == eSda && aScl == eScl && aAddr == eAddr &&
              aReg02 == eReg02 && aReg03 == eReg03);
    }
    {
        const auto &[aPort, aSda, aScl, aPwr, aAddr, aRot] = aOled;
        const auto &[ePort, eSda, eScl, ePwr, eAddr, eRot] = eOled;
        CHECK(aPort == ePort && aSda == eSda && aScl == eScl && aPwr == ePwr && aAddr == eAddr &&
              aRot == eRot);
    }
    {
        const auto &[aUart, aRx, aTx, aPwren] = aCellular;
        const auto &[eUart, eRx, eTx, ePwren] = eCellular;
        CHECK(aUart == eUart && aRx == eRx && aTx == eTx && aPwren == ePwren);
    }
    {
        const auto &[aGpio, aHigh] = aLed;
        const auto &[eGpio, eHigh] = eLed;
        CHECK(aGpio == eGpio && aHigh == eHigh);
    }
    {
        const auto &[aGpio, aHigh] = aMotor;
        const auto &[eGpio, eHigh] = eMotor;
        CHECK(aGpio == eGpio && aHigh == eHigh);
    }
    {
        const auto &[aGpio, aHigh] = aBeeper;
        const auto &[eGpio, eHigh] = eBeeper;
        CHECK(aGpio == eGpio && aHigh == eHigh);
    }

    CHECK(aSafe.size() == eSafe.size());
    if (aSafe.size() == eSafe.size()) {
        for (size_t i = 0U; i < eSafe.size(); ++i) {
            const auto &[aGpio, aHigh] = aSafe[i];
            const auto &[eGpio, eHigh] = eSafe[i];
            CHECK(aGpio == eGpio && aHigh == eHigh);
        }
    }

    CHECK(aFeatures == eFeatures);
    CHECK(aRadio == eRadio);
}

/**
 * @brief 以字面量核对 P2 与 E1 的全部字段及配置表顺序
 * @note 单线程主机测试，非 ISR。
 */
void checkSnapshot() noexcept
{
    static constexpr std::array<SafeOutput, 5U> kExpectedP2SafeOutputs{
        SafeOutput{.gpio = 13, .high = true},  SafeOutput{.gpio = 15, .high = false},
        SafeOutput{.gpio = 23, .high = false}, SafeOutput{.gpio = 26, .high = false},
        SafeOutput{.gpio = 4, .high = false},
    };
    constexpr Profile kExpectedP2{
        .id = BoardId::kP2V141,
        .name = "P2 v1.41",
        .product = "P2",
        .hardwareVersion = "V1.41",
        .batteryAdcGpio = 34,
        .idMinMv = 1500U,
        .idMaxMv = 1800U,
        .gnss = {.uart = 2,
                 .rxGpio = 16,
                 .txGpio = 17,
                 .powerGpio = -1,
                 .powerActiveHigh = false,
                 .receiverPort = 1U},
        .powerHold = {.kind = HoldKind::kKeyEmulate,
                      .latch = {.gpio = -1, .high = false},
                      .keyGpio = 4,
                      .senseGpio = 25,
                      .senseOnMv = 1600U,
                      .holdTimeoutMs = 5000U},
        .powerKey = {.keyDetectGpio = 18,
                     .usbDetectGpio = 27,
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
        .led = {.gpio = 23, .activeHigh = true},
        .motor = {.gpio = 15, .activeHigh = true},
        .beeper = {.gpio = 13, .activeHigh = false},
        .safeOutputs = kExpectedP2SafeOutputs,
        .features = 0x007FU,
        .radioModel = "NONE",
    };
    constexpr Profile kExpectedE1{
        .id = BoardId::kE1DevKit,
        .name = "E1 DevKit",
        .product = "E1",
        .hardwareVersion = "V1.1.0",
        .batteryAdcGpio = -1,
        .idMinMv = 0U,
        .idMaxMv = 0U,
        .gnss = {.uart = 2,
                 .rxGpio = 16,
                 .txGpio = 17,
                 .powerGpio = 25,
                 .powerActiveHigh = true,
                 .receiverPort = 0U},
        .powerHold = {.kind = HoldKind::kLatchGpio,
                      .latch = {.gpio = 26, .high = true},
                      .keyGpio = -1,
                      .senseGpio = -1,
                      .senseOnMv = 0U,
                      .holdTimeoutMs = 0U},
        .powerKey = {.keyDetectGpio = -1,
                     .usbDetectGpio = -1,
                     .chgStatGpio = -1,
                     .keyActiveLow = true,
                     .usbActiveLow = true,
                     .chgActiveLow = true,
                     .chgStatReliable = false},
        .charger =
            {.i2cPort = -1, .sdaGpio = -1, .sclGpio = -1, .addr = 0U, .reg02 = 0U, .reg03 = 0U},
        .oled = {.i2cPort = -1,
                 .sdaGpio = -1,
                 .sclGpio = -1,
                 .powerGpio = -1,
                 .addr = 0U,
                 .rotated180 = false},
        .cellular = {.uart = -1, .rxGpio = -1, .txGpio = -1, .pwrenGpio = -1},
        .led = {.gpio = -1, .activeHigh = false},
        .motor = {.gpio = -1, .activeHigh = false},
        .beeper = {.gpio = -1, .activeHigh = false},
        .safeOutputs = {},
        .features = 0x0180U,
        .radioModel = "5002D",
    };

    const auto all = profiles();
    CHECK(all.size() == 2U);
    if (all.size() == 2U) {
        checkProfileSnapshot(all[0], kExpectedP2);
        checkProfileSnapshot(all[1], kExpectedE1);
    }
}

} // namespace

/**
 * @brief 运行配置表和保持判定用例
 * @retval EXIT_SUCCESS 用例全通过
 * @retval EXIT_FAILURE 存在失败用例
 * @note 单线程主机测试，非 ISR。
 */
int main()
{
    checkProfiles();
    checkSnapshot();
    checkPowerHold();
    return s_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
