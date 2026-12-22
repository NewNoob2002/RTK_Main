// 主机测试 B2 电源按键消抖、启动分支、关机状态机与充电待机长按开机流程（无 IDF 依赖）。
// 单线程主机测试，注入时间与 GPIO 桩，支持普通与 ASan/UBSan 构建。
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "board/PowerLogic.hpp"
#include "app/PowerRequests.hpp"

namespace {

using namespace app::board;

int s_failures = 0;

/**
 * @brief 累计并打印失败断言
 * @param ok: 断言结果
 * @param expr: 断言表达式文本
 * @note 单线程主机测试，非 ISR。
 */
void check(bool ok, const char *expr) noexcept
{
    if (!ok) {
        std::printf("FAIL %s\n", expr);
        ++s_failures;
    }
}

#define CHECK(cond) check((cond), #cond)

/** @brief 验证启动分支判定：GPIO25 高 / 低+USB / 低无 USB。 */
void testBootBranch() noexcept
{
    CHECK(decidePowerOn(true, false) == PowerOnAction::kHoldConfirm);
    CHECK(decidePowerOn(true, true) == PowerOnAction::kHoldConfirm);
    CHECK(decidePowerOn(false, true) == PowerOnAction::kChargeStandby);
    CHECK(decidePowerOn(false, false) == PowerOnAction::kHoldRecoverWarn);
}

/** @brief 验证按键消抖、短按、刚好 2500 ms 长按、不重复触发与时间回绕。 */
void testKeyStateMachine() noexcept
{
    PowerKeySm sm{2500U};
    CHECK(sm.poll(0U, false) == KeyEvent::kNone);
    CHECK(!sm.armed());
    CHECK(!sm.pressed());

    // 抖动（< 30 ms）不应触发按下或短按。
    CHECK(sm.poll(10U, true) == KeyEvent::kNone);
    CHECK(sm.poll(20U, true) == KeyEvent::kNone);
    CHECK(sm.poll(30U, false) == KeyEvent::kNone);
    CHECK(!sm.pressed());
    CHECK(sm.poll(60U, false) == KeyEvent::kNone);

    // 短按（< 600 ms）：t=100 按下，t=130 稳定按下，t=500 松开，t=530 稳定松开 -> kShort。
    CHECK(sm.poll(100U, true) == KeyEvent::kNone);
    CHECK(sm.poll(120U, true) == KeyEvent::kNone);
    CHECK(!sm.pressed() && !sm.holding());
    CHECK(sm.poll(130U, true) == KeyEvent::kNone);
    CHECK(sm.pressed() && sm.holding() && sm.pressStartMs() == 100U && sm.longPressMs() == 2500U);
    CHECK(sm.poll(500U, false) == KeyEvent::kNone);
    CHECK(sm.poll(520U, false) == KeyEvent::kNone);
    CHECK(sm.poll(530U, false) == KeyEvent::kShort);
    CHECK(!sm.pressed() && !sm.holding());
    CHECK(sm.lastHoldMs() == 400U);

    // 599 ms 仍为短按，600 ms 起进入长按浮层区：600..2499 ms 松开不发 kShort 也不发 kLongHold。
    CHECK(sm.poll(600U, true) == KeyEvent::kNone);
    CHECK(sm.poll(630U, true) == KeyEvent::kNone);
    CHECK(sm.holding() && sm.pressStartMs() == 600U);
    CHECK(sm.poll(1199U, false) == KeyEvent::kNone);
    CHECK(sm.poll(1229U, false) == KeyEvent::kShort);
    CHECK(sm.lastHoldMs() == 599U);

    CHECK(sm.poll(1300U, true) == KeyEvent::kNone);
    CHECK(sm.poll(1330U, true) == KeyEvent::kNone);
    CHECK(sm.holding() && sm.pressStartMs() == 1300U);
    CHECK(sm.poll(1900U, false) == KeyEvent::kNone);
    CHECK(sm.poll(1930U, false) == KeyEvent::kNone);
    CHECK(!sm.holding() && sm.lastHoldMs() == 600U);

    // 中等按压（600..2499 ms 松开）：不发 kShort 也不发 kLongHold。
    CHECK(sm.poll(2000U, true) == KeyEvent::kNone);
    CHECK(sm.poll(2030U, true) == KeyEvent::kNone);
    CHECK(sm.poll(2500U, false) == KeyEvent::kNone);
    CHECK(sm.poll(2530U, false) == KeyEvent::kShort);
    CHECK(sm.poll(2600U, true) == KeyEvent::kNone);
    CHECK(sm.poll(2630U, true) == KeyEvent::kNone);
    CHECK(sm.poll(2900U, false) == KeyEvent::kNone);
    CHECK(sm.poll(2930U, false) == KeyEvent::kShort);
    // 刚好 2500 ms 触发一次 kLongHold，holding() 随之复位，继续按住不重复触发，松开不发 kShort。
    CHECK(sm.poll(3000U, true) == KeyEvent::kNone);
    CHECK(sm.poll(3030U, true) == KeyEvent::kNone);
    CHECK(sm.holding() && sm.pressStartMs() == 3000U);
    CHECK(sm.poll(5499U, true) == KeyEvent::kNone);
    CHECK(sm.poll(5500U, true) == KeyEvent::kLongHold);
    CHECK(!sm.holding());
    CHECK(sm.poll(5510U, true) == KeyEvent::kNone);
    CHECK(sm.poll(8000U, true) == KeyEvent::kNone);
    CHECK(sm.poll(8100U, false) == KeyEvent::kNone);
    CHECK(sm.poll(8130U, false) == KeyEvent::kNone);
    // 启动时按键仍被按住：须先看到一次稳定松开，之前的按住不触发长按也不触发短按。
    PowerKeySm bootHeld{2500U};
    CHECK(bootHeld.poll(0U, true) == KeyEvent::kNone);
    CHECK(!bootHeld.armed());
    CHECK(!bootHeld.pressed());
    CHECK(bootHeld.poll(3000U, true) == KeyEvent::kNone);
    CHECK(bootHeld.pressed());
    CHECK(bootHeld.poll(5000U, true) == KeyEvent::kNone);
    // 20 ms 松开毛刺不算稳定松开。
    CHECK(bootHeld.poll(5010U, false) == KeyEvent::kNone);
    CHECK(bootHeld.poll(5030U, true) == KeyEvent::kNone);
    CHECK(!bootHeld.armed());
    // 30 ms 稳定松开后进入 armed，但不发 kShort。
    CHECK(bootHeld.poll(5100U, false) == KeyEvent::kNone);
    CHECK(bootHeld.poll(5130U, false) == KeyEvent::kNone);
    CHECK(bootHeld.armed());
    // 之后的按下正常触发长按。
    CHECK(bootHeld.poll(5200U, true) == KeyEvent::kNone);
    CHECK(bootHeld.poll(5230U, true) == KeyEvent::kNone);
    CHECK(bootHeld.poll(7700U, true) == KeyEvent::kLongHold);

    // uint32_t 时间回绕：跨越 0xFFFFFFFF -> 0。
    PowerKeySm wrap{2500U};
    const uint32_t t0 = 0xFFFFF800U; // 距离回绕 2048 ms
    CHECK(wrap.poll(t0, false) == KeyEvent::kNone);
    CHECK(wrap.poll(t0 + 30U, false) == KeyEvent::kNone);
    CHECK(wrap.poll(t0 + 40U, true) == KeyEvent::kNone);
    CHECK(wrap.poll(t0 + 70U, true) == KeyEvent::kNone);
    CHECK(wrap.pressed());
    CHECK(wrap.poll(t0 + 2539U, true) == KeyEvent::kNone);
    CHECK(wrap.poll(t0 + 2540U, true) == KeyEvent::kLongHold);
    CHECK(wrap.poll(t0 + 2600U, true) == KeyEvent::kNone);
}

/** @brief 验证无 USB 关机序列：阶段顺序、保存超时、2 s + 3.1 s 交替、30 s 超时回退与重复请求忽略。 */
void testShutdownNoUsb() noexcept
{
    ShutdownSm sm{};
    CHECK(!sm.active());
    CHECK(!sm.request(ShutdownReason::kNone));
    CHECK(sm.request(ShutdownReason::kKey));
    CHECK(sm.active());
    // 关机中再次请求忽略。
    CHECK(!sm.request(ShutdownReason::kConsole));
    CHECK(sm.reason() == ShutdownReason::kKey);

    // 1. kAnnounce
    auto out = sm.step(100U, false, false, true, false);
    CHECK(out.stage == ShutdownStage::kAnnounce && out.stageEntered && !out.driveKeyHigh);

    // 2. kSave
    constexpr uint32_t kSaveStart = 110U;
    constexpr uint32_t kSaveTimeoutAt = kSaveStart + kShutdownSaveTimeoutMs;
    out = sm.step(kSaveStart, false, false, true, false);
    CHECK(out.stage == ShutdownStage::kSave && out.stageEntered);
    out = sm.step(kSaveTimeoutAt - 1U, false, false, true, false);
    CHECK(out.stage == ShutdownStage::kSave && !out.stageEntered && !out.saveTimedOut);
    // 保存超时（kShutdownSaveTimeoutMs = 3000 ms）继续进 kQuiesce。
    out = sm.step(kSaveTimeoutAt, false, false, true, false);
    CHECK(out.stage == ShutdownStage::kQuiesce && out.stageEntered && out.saveTimedOut);

    // 3. kQuiesce 等待日志排空。
    out = sm.step(kSaveTimeoutAt + 40U, true, false, true, false);
    CHECK(out.stage == ShutdownStage::kQuiesce && !out.stageEntered);
    constexpr uint32_t kCutStart = kSaveTimeoutAt + 90U;
    out = sm.step(kCutStart, true, true, true, false);
    CHECK(out.stage == ShutdownStage::kCutPower && out.stageEntered && out.driveKeyHigh);

    // 4. kCutPower（无 USB）：2 s 高 -> 3.1 s 低 -> 3.1 s 高 -> 3.1 s 低。
    out = sm.step(kCutStart + 1999U, true, true, true, false);
    CHECK(out.stage == ShutdownStage::kCutPower && out.driveKeyHigh);
    out = sm.step(kCutStart + 2000U, true, true, true, false);
    CHECK(out.stage == ShutdownStage::kCutPower && !out.driveKeyHigh);
    out = sm.step(kCutStart + 5099U, true, true, true, false);
    CHECK(!out.driveKeyHigh);
    out = sm.step(kCutStart + 5100U, true, true, true, false);
    CHECK(out.driveKeyHigh);
    out = sm.step(kCutStart + 8200U, true, true, true, false);
    CHECK(!out.driveKeyHigh);

    // 30 s 超时回退：t = kCutStart + 30000。
    out = sm.step(kCutStart + kShutdownCutTimeoutMs - 1U, true, true, true, false);
    CHECK(out.stage == ShutdownStage::kCutPower && !out.cutTimedOut);
    out = sm.step(kCutStart + kShutdownCutTimeoutMs, true, true, true, false);
    CHECK(out.stage == ShutdownStage::kIdle && out.cutTimedOut && !out.driveKeyHigh &&
          !out.requestRestart);
    CHECK(!sm.active());
    CHECK(sm.lastReason() == ShutdownReason::kKey);

    // 回退后可再次受理新的关机请求。
    CHECK(sm.request(ShutdownReason::kConsole));
    CHECK(sm.reason() == ShutdownReason::kConsole);
}

/** @brief 验证有 USB 关机序列：正常保存完成后拉高 GPIO4 直到 GPIO25 读低并请求重启，及 30 s 超时。 */
void testShutdownWithUsb() noexcept
{
    ShutdownSm sm{};
    CHECK(sm.request(ShutdownReason::kConsole));

    auto out = sm.step(1000U, false, false, true, true);
    CHECK(out.stage == ShutdownStage::kAnnounce && out.stageEntered);
    out = sm.step(1010U, false, false, true, true);
    CHECK(out.stage == ShutdownStage::kSave && out.stageEntered);
    // 保存立即完成，无超时。
    out = sm.step(1020U, true, false, true, true);
    CHECK(out.stage == ShutdownStage::kQuiesce && out.stageEntered && !out.saveTimedOut);
    out = sm.step(1050U, true, true, true, true);
    CHECK(out.stage == ShutdownStage::kCutPower && out.stageEntered && out.driveKeyHigh);

    // GPIO25 仍高时持续拉高 GPIO4。
    out = sm.step(4000U, true, true, true, true);
    CHECK(out.stage == ShutdownStage::kCutPower && out.driveKeyHigh && !out.requestRestart);
    // GPIO25 变低：释放 GPIO4 并请求重启进入充电待机。
    out = sm.step(4100U, true, true, false, true);
    CHECK(!out.driveKeyHigh && out.requestRestart && !out.cutTimedOut);

    // 有 USB 且 GPIO25 始终不拉低：30 s 超时回退（含时间回绕测试）。
    ShutdownSm wrapSm{};
    CHECK(wrapSm.request(ShutdownReason::kKey));
    const uint32_t base = 0xFFFFF000U;
    static_cast<void>(wrapSm.step(base, false, false, true, true));
    static_cast<void>(wrapSm.step(base + 10U, false, false, true, true));
    static_cast<void>(wrapSm.step(base + 20U, true, false, true, true));
    const uint32_t cutStart = base + 30U;
    out = wrapSm.step(cutStart, true, true, true, true);
    CHECK(out.stage == ShutdownStage::kCutPower && out.driveKeyHigh);
    out = wrapSm.step(cutStart + 29999U, true, true, true, true);
    CHECK(out.stage == ShutdownStage::kCutPower && !out.cutTimedOut);
    out = wrapSm.step(cutStart + 30000U, true, true, true, true);
    CHECK(out.stage == ShutdownStage::kIdle && out.cutTimedOut && !out.driveKeyHigh);
}

/** @brief 验证释放毛刺和长按阈值前松开均不会误触发。 */
void testKeyReleaseBoundaries() noexcept
{
    PowerKeySm key{2500U};
    CHECK(key.poll(0U, false) == KeyEvent::kNone);
    CHECK(key.poll(10U, true) == KeyEvent::kNone);
    CHECK(key.poll(2510U, true) == KeyEvent::kNone);
    CHECK(!key.armed());
    CHECK(key.poll(3000U, false) == KeyEvent::kNone);
    CHECK(key.poll(3030U, false) == KeyEvent::kNone);
    CHECK(key.poll(3100U, true) == KeyEvent::kNone);
    CHECK(key.poll(3130U, true) == KeyEvent::kNone);
    CHECK(key.poll(5590U, false) == KeyEvent::kNone);
    CHECK(key.poll(5600U, false) == KeyEvent::kNone);
    CHECK(key.poll(5620U, false) == KeyEvent::kNone);
    CHECK(key.lastHoldMs() == 2490U);

    CHECK(key.poll(6000U, true) == KeyEvent::kNone);
    CHECK(key.poll(6030U, true) == KeyEvent::kNone);
    CHECK(key.poll(8490U, false) == KeyEvent::kNone);
    CHECK(key.poll(8500U, false) == KeyEvent::kNone);
    CHECK(key.poll(8510U, true) == KeyEvent::kLongHold);
}

/** @brief 验证待机数字保持确认、低脉冲复位计数、超时释放及可重试。 */
void testChargeStandbyLongPressPowerOn() noexcept
{
    StandbyWakeSm wake{};
    constexpr uint32_t kTimeout = 5000U;
    CHECK(!wake.active());
    CHECK(wake.confirmStandbyHold(0U, false, false, kTimeout) == StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(2500U, true, true, kTimeout) == StandbyWakeAction::kPress);
    CHECK(wake.active() && wake.startedMs() == 2500U);
    CHECK(wake.confirmStandbyHold(2510U, false, true, kTimeout) == StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(2520U, false, false, kTimeout) == StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(2530U, false, true, kTimeout) == StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(2540U, false, true, kTimeout) == StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(2550U, false, true, kTimeout) == StandbyWakeAction::kHeld);
    CHECK(!wake.active());
    constexpr uint32_t kStart = 0xFFFFF000U;
    CHECK(wake.confirmStandbyHold(kStart, true, false, kTimeout) == StandbyWakeAction::kPress);
    CHECK(wake.confirmStandbyHold(kStart + kTimeout - 1U, false, false, kTimeout) ==
          StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(kStart + kTimeout, false, false, kTimeout) ==
          StandbyWakeAction::kTimeout);
    CHECK(wake.confirmStandbyHold(kStart + kTimeout + 10U, false, true, kTimeout) ==
          StandbyWakeAction::kNone);
    CHECK(wake.confirmStandbyHold(kStart + kTimeout + 20U, true, false, kTimeout) ==
          StandbyWakeAction::kPress);
}

/** @brief 验证关机关闭设置准入、等待已获准入队、排除待机及普通重启。 */
void testPowerArbitration() noexcept
{
    app::power::PowerRequests requests{};
    CHECK(!requests.requestShutdown(BootMode::kChargeStandby, ShutdownReason::kConsole));
    CHECK(requests.canScheduleRestart());
    CHECK(requests.beginSetting());
    CHECK(requests.requestShutdown(BootMode::kNormal, ShutdownReason::kKey));
    CHECK(requests.shutdownReason() == ShutdownReason::kKey);
    CHECK(!requests.beginSetting());
    CHECK(!requests.settingsSubmitted());
    CHECK(!requests.canScheduleRestart());
    CHECK(!requests.claimRestart());
    CHECK(!requests.requestShutdown(BootMode::kNormal, ShutdownReason::kConsole));
    requests.endSetting();
    CHECK(requests.settingsSubmitted());
    requests.releaseAction();
    CHECK(requests.claimRestart());
    CHECK(!requests.requestShutdown(BootMode::kNormal, ShutdownReason::kKey));
    requests.releaseAction();
    CHECK(requests.beginSetting());
    requests.endSetting();
}

/** @brief 验证 U3 已关直接重启、保存期限回绕及切换 USB 协议后脉冲保持完整。 */
void testCutPowerBoundaries() noexcept
{
    ShutdownSm sm{};
    constexpr uint32_t kStart = 0xFFFFFF00U;
    CHECK(sm.request(ShutdownReason::kKey));
    static_cast<void>(sm.step(kStart, false, false, true, true));
    static_cast<void>(sm.step(kStart + 10U, false, false, true, true));
    CHECK(sm.step(kStart + 10U + kShutdownSaveTimeoutMs - 1U, false, false, true, true).stage ==
          ShutdownStage::kSave);
    CHECK(sm.step(kStart + 10U + kShutdownSaveTimeoutMs, false, false, true, true).saveTimedOut);
    const auto u3AlreadyOff = sm.step(1000U, true, true, false, true);
    CHECK(u3AlreadyOff.stageEntered && u3AlreadyOff.requestRestart && !u3AlreadyOff.driveKeyHigh);

    sm = {};
    CHECK(sm.request(ShutdownReason::kKey));
    static_cast<void>(sm.step(10U, false, false, true, false));
    static_cast<void>(sm.step(20U, false, false, true, false));
    static_cast<void>(sm.step(30U, true, false, true, false));
    CHECK(sm.step(50U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(2150U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(2160U, true, true, true, true).driveKeyHigh);
    CHECK(sm.step(5260U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(7259U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(7260U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(10359U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(10360U, true, true, true, false).driveKeyHigh);
}

/** @brief 验证 kCutPower 从未知 USB 样本恢复为无 USB 时的首段 2 s 高电平与交替时序。 */
void testCutPowerNulloptRecovery() noexcept
{
    ShutdownSm sm{};
    CHECK(sm.request(ShutdownReason::kKey));
    static_cast<void>(sm.step(10U, false, false, true, false));
    static_cast<void>(sm.step(20U, false, false, true, false));
    static_cast<void>(sm.step(30U, true, false, true, false));
    // 首拍未知样本（A2）：GPIO4 保持低。
    const auto firstUnknown = sm.step(50U, true, true, false, std::nullopt);
    CHECK(firstUnknown.stage == ShutdownStage::kCutPower && firstUnknown.stageEntered &&
          !firstUnknown.driveKeyHigh && !firstUnknown.requestRestart);
    // 恢复为无 USB 后立即拉高，持续满 2000 ms 再进入 3.1 s 低/高交替。
    CHECK(sm.step(60U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(2059U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(2060U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(5159U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(5160U, true, true, true, false).driveKeyHigh);

    // true -> nullopt -> false 序列：恢复无 USB 后同样拉高满 2000 ms 再交替。
    sm = {};
    CHECK(sm.request(ShutdownReason::kConsole));
    static_cast<void>(sm.step(10U, false, false, true, true));
    static_cast<void>(sm.step(20U, false, false, true, true));
    static_cast<void>(sm.step(30U, true, false, true, true));
    CHECK(sm.step(50U, true, true, true, true).driveKeyHigh);
    CHECK(!sm.step(100U, true, true, false, std::nullopt).driveKeyHigh);
    CHECK(sm.step(110U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(2109U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(2110U, true, true, true, false).driveKeyHigh);
    CHECK(!sm.step(5209U, true, true, true, false).driveKeyHigh);
    CHECK(sm.step(5210U, true, true, true, false).driveKeyHigh);
}

/** @brief 验证冷启动 GPIO27 或 REG08 迟到、有界无 USB 和 U3 已高快速退出。 */
void testBootUsbDelay() noexcept
{
    uint32_t now = 0U;
    const auto clock = [&] { return now; };
    const auto wait = [&](uint32_t ms) { now += ms; };
    const auto readLateUsb = [&] {
        return decideUsbPresent(std::nullopt, decodeSgmReg08(now >= 240U ? kSgmReg08PgBit : 0U),
                                false);
    };
    const auto first = readLateUsb();
    CHECK(!waitForBootUsb(true, first, clock, wait, readLateUsb).present);
    CHECK(now == 0U);
    CHECK(waitForBootUsb(false, first, clock, wait, readLateUsb).present);
    CHECK(now == 240U);
    now = 0U;
    CHECK(!waitForBootUsb(false, first, clock, wait, [&] { return first; }).present);
    CHECK(now == kBootUsbDetectionMs);

    now = 0U;
    const auto readLateGpio = [&] {
        return decideUsbPresent(now >= 60U, decodeSgmReg08(kSgmReg08PgBit), true);
    };
    const auto gpio = waitForBootUsb(false, readLateGpio(), clock, wait, readLateGpio);
    CHECK(gpio.present && gpio.source == UsbSource::kGpio && now == 60U);
}

/** @brief 验证 USB 在位来源优先级、REG08 解码与缓存。 */
void testUsbPresentAndChargerCache() noexcept
{
    // 1. REG08 解码与 I2C 在位判定。
    const ChargerInputStatus pgOnly = decodeSgmReg08(kSgmReg08PgBit);
    CHECK(pgOnly.ok && pgOnly.powerGood && pgOnly.vbusStat == 0U && pgOnly.chrgStat == 0U);
    const UsbDetection dPg = decideUsbPresent(std::nullopt, pgOnly, false);
    CHECK(dPg.present && dPg.source == UsbSource::kI2c);

    const ChargerInputStatus vbusOnly =
        decodeSgmReg08(static_cast<uint8_t>(1U << kSgmReg08VbusShift));
    CHECK(vbusOnly.ok && !vbusOnly.powerGood && vbusOnly.vbusStat == 1U);
    const UsbDetection dVbus = decideUsbPresent(std::nullopt, vbusOnly, false);
    CHECK(dVbus.present && dVbus.source == UsbSource::kI2c);

    const ChargerInputStatus noUsb = decodeSgmReg08(0x00U);
    CHECK(noUsb.ok && !noUsb.powerGood && noUsb.vbusStat == 0U);
    // I2C 成功且无输入电源时，不回退到 STAT。
    const UsbDetection dNoneI2c = decideUsbPresent(std::nullopt, noUsb, true);
    CHECK(!dNoneI2c.present && dNoneI2c.source == UsbSource::kI2c);

    // 2. I2C 失败退化到 STAT(GPIO2)。
    constexpr ChargerInputStatus kI2cFail{};
    const UsbDetection dStatLow = decideUsbPresent(std::nullopt, kI2cFail, true);
    CHECK(dStatLow.present && dStatLow.source == UsbSource::kStat);
    const UsbDetection dStatHigh = decideUsbPresent(std::nullopt, kI2cFail, false);
    CHECK(!dStatHigh.present && dStatHigh.source == UsbSource::kStat);
    const UsbDetection dNoHardware = decideUsbPresent(std::nullopt, kI2cFail, std::nullopt);
    CHECK(!dNoHardware.present && dNoHardware.source == UsbSource::kNone);

    // GPIO 高低均覆盖 REG08 和 STAT；缺失 GPIO 再按后两路优先级判定。
    for (const auto &i2c : {pgOnly, noUsb, kI2cFail}) {
        for (const bool stat : {false, true}) {
            const auto high = decideUsbPresent(true, i2c, stat);
            const auto low = decideUsbPresent(false, i2c, stat);
            CHECK(high.present && high.source == UsbSource::kGpio);
            CHECK(!low.present && low.source == UsbSource::kGpio);
            const auto missing = decideUsbPresent(std::nullopt, i2c, stat);
            CHECK(missing.source == (i2c.ok ? UsbSource::kI2c : UsbSource::kStat));
            CHECK(missing.present == (i2c.ok ? i2c.powerGood : stat));
        }
    }
    // 诊断占锁保留已有有效样本，通信故障则清除并走 STAT。
    auto cached = pgOnly;
    updateChargerSample(cached, fw::Status::kBusy, 0U);
    CHECK(decideUsbPresent(std::nullopt, cached, false).present);
    CHECK(cached.rawReg08 == kSgmReg08PgBit);
    updateChargerSample(cached, fw::Status::kTimeout, 0U);
    CHECK(!cached.ok && decideUsbPresent(std::nullopt, cached, true).source == UsbSource::kStat);
    updateChargerSample(cached, fw::Status::kOk, 0U);
    CHECK(cached.ok && !decideUsbPresent(std::nullopt, cached, true).present);
}

/** @brief 验证旧曲线节点、边界、插值与全量程单调性。 */
void testBatteryPercent() noexcept
{
    constexpr std::array<uint32_t, 11> kNodes{3340U, 3440U, 3540U, 3600U, 3630U, 3670U,
                                              3750U, 3860U, 3940U, 4050U, 4150U};
    for (size_t i = 0U; i < kNodes.size(); ++i) {
        CHECK(batteryPercent(kNodes[i]) == i * 10U);
    }
    CHECK(batteryPercent(0U) == 0U);
    CHECK(batteryPercent(3390U) == 5U);
    CHECK(batteryPercent(3439U) == 9U);
    CHECK(batteryPercent(4149U) == 99U);
    CHECK(batteryPercent(UINT32_MAX) == 100U);
    for (uint32_t mv = 3300U; mv < 4200U; ++mv) {
        CHECK(batteryPercent(mv) <= batteryPercent(mv + 1U));
    }
}

/**
 * @brief 用旧电压表构造估算采样
 * @param mv: ADC 电压（mV）
 * @param usb: USB 在位
 * @param stat: STAT 有效电平
 * @param chrgStat: 本轮成功读取的 REG08 充电位
 * @retval 估算输入
 */
BatteryEstimateInput estimateIn(uint32_t mv, bool usb, bool stat = false,
                                std::optional<uint8_t> chrgStat = std::nullopt) noexcept
{
    return {.mv = mv,
            .rawPct = batteryPercent(mv),
            .usbPresent = usb,
            .statActive = stat,
            .chrgStat = chrgStat};
}

/** @brief 验证 REG08 的四种报告值、失读沿用与慢速升格。 */
void testI2cBatteryEstimate() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kI2cCharger;
    BatteryEstimator est{};
    BatteryBars bars{};
    const auto sample = [&](uint32_t nowMs, const BatteryEstimateInput &in) noexcept {
        const BatteryEstimate out = est.update(kKind, nowMs, in);
        bars.update(nowMs, {.pct = out.pct,
                            .usbPresent = in.usbPresent,
                            .charging = out.charging,
                            .chargeFull = out.chargeFull});
        return out;
    };
    CHECK(sample(0U, estimateIn(3627U, false)).pct == 39U);
    const auto plugged = sample(2000U, estimateIn(4200U, true, false, 1U));
    CHECK(plugged.pct == 39U && plugged.charging && !plugged.chargeFull);
    CHECK(bars.view(2000U).bars == 2U && bars.view(2500U).bars == 3U);
    CHECK(sample(4000U, estimateIn(4200U, true, false, 2U)).charging);
    const auto missed = sample(6000U, estimateIn(4200U, true));
    CHECK(missed.charging && !missed.chargeFull && missed.pct == 39U);
    CHECK(sample(61999U, estimateIn(4200U, true)).pct == 39U);
    // 充电中冻结显示值，不按带载电压上涨。
    CHECK(sample(62000U, estimateIn(4200U, true)).pct == 39U);
    const auto idle = sample(64000U, estimateIn(4200U, true, true, 0U));
    CHECK(!idle.charging && !idle.chargeFull && idle.pct == 39U);
    // CHRG_STAT=0 且电池掉电时按放电限速（90 s/1%，自 62000 ms 起算）缓降，不冻结在高位。
    for (uint32_t t = 65000U; t <= 152000U; t += 1000U) {
        CHECK(sample(t, estimateIn(3600U, true, false, 0U)).pct == 39U);
    }
    // 平滑值从停充时的高读数回落后开始降，仍为一次 1%。
    for (uint32_t t = 153000U; t < 210000U; t += 1000U) {
        CHECK(sample(t, estimateIn(3600U, true, false, 0U)).pct >= 38U);
    }
    CHECK(sample(210000U, estimateIn(3600U, true, false, 0U)).pct == 38U);
    const auto full = sample(216000U, estimateIn(4200U, true, false, 3U));
    CHECK(!full.charging && full.chargeFull && full.pct == 100U);
    CHECK(bars.view(216000U).bars == 5U && bars.nextWakeMs(216000U) == UINT32_MAX);
    CHECK(sample(218000U, estimateIn(4200U, true)).chargeFull);
    CHECK(!sample(218001U, estimateIn(4200U, false, false, 3U)).chargeFull);
    const auto replug = sample(219000U, estimateIn(4200U, true));
    CHECK(!replug.charging && !replug.chargeFull && replug.pct == 99U);
}

/** @brief 验证 REG08 档充电中冻结显示值，拔电后向上对齐或逐级下降（HIL 2026-12-09 P2）。 */
void testI2cChargeNoFakeRise() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kI2cCharger;
    BatteryEstimator est{};
    const uint8_t before = batteryPercent(3988U);
    CHECK(est.update(kKind, 0U, estimateIn(3988U, false)).pct == before);
    // HIL 2026-12-09：插电后带载 ADC 从 4,166 mV 爬到 4,196 mV（超过 CV 门槛），充电中显示值保持不动。
    for (uint32_t t = 2000U; t <= 362000U; t += 10000U) {
        const uint32_t mv = t < 120000U ? 4166U : 4196U;
        const auto out = est.update(kKind, t, estimateIn(mv, true, false, 2U));
        CHECK(out.charging && out.pct == before);
    }
    // 拔电后读数高于显示值：保持 60 s 后向上对齐。
    CHECK(est.update(kKind, 370000U, estimateIn(4004U, false)).pct == before);
    CHECK(est.update(kKind, 430000U, estimateIn(4004U, false)).pct == batteryPercent(4004U));

    // 读数低于显示值：保持 60 s 后按 90 s/1% 缓降，不整段跳回。
    BatteryEstimator down{};
    CHECK(down.update(kKind, 0U, estimateIn(4050U, false)).pct == 90U);
    CHECK(down.update(kKind, 2000U, estimateIn(4252U, true, false, 2U)).pct == 90U);
    CHECK(down.update(kKind, 10000U, estimateIn(4000U, false)).pct == 90U);
    CHECK(down.update(kKind, 69999U, estimateIn(4000U, false)).pct == 90U);
    CHECK(down.update(kKind, 99999U, estimateIn(4000U, false)).pct == 90U);
    CHECK(down.update(kKind, 100000U, estimateIn(4000U, false)).pct == 89U);
    CHECK(down.update(kKind, 189999U, estimateIn(4000U, false)).pct == 89U);
    CHECK(down.update(kKind, 190000U, estimateIn(4000U, false)).pct == 88U);

    // 芯片判满（CHRG_STAT=3）后显示 100%。
    CHECK(down.update(kKind, 210000U, estimateIn(4200U, true, false, 3U)).pct == 100U);
}

/** @brief 验证 STAT 充放电去抖、必须先充过电才判满、门槛电压、闪烁与时钟回绕（RN9523 CHG#）。 */
void testStatBatteryEstimate() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kStatPin;
    constexpr uint32_t kStart = UINT32_MAX - 5000U;
    const auto low = estimateIn(4300U, true, true);
    const auto high = estimateIn(4300U, true);
    BatteryEstimator est{};
    CHECK(est.update(kKind, kStart - 2001U, estimateIn(3670U, false)).pct == 50U);
    CHECK(!est.update(kKind, kStart - 2000U, low).charging);
    CHECK(!est.update(kKind, kStart - 1U, low).charging);
    const auto charging = est.update(kKind, kStart, low);
    CHECK(charging.charging && !charging.chargeFull && charging.pct == 50U);
    // STAT 变高后满 10 s 才结束充电并判满，中途变低重新计时。
    CHECK(est.update(kKind, kStart + 1U, high).charging);
    CHECK(!est.update(kKind, kStart + 9999U, high).chargeFull);
    (void)est.update(kKind, kStart + 10000U, low);
    CHECK(!est.update(kKind, kStart + 10001U, high).chargeFull);
    CHECK(!est.update(kKind, kStart + 20000U, high).chargeFull);
    CHECK(!est.update(kKind, kStart + 20001U, estimateIn(4199U, true)).chargeFull);
    const auto full = est.update(kKind, kStart + 20002U, estimateIn(4200U, true));
    CHECK(full.chargeFull && !full.charging && full.pct == 100U);
    // 再充电：稳定变低 2 s 后撤销满电。
    CHECK(est.update(kKind, kStart + 20003U, low).chargeFull);
    const auto again = est.update(kKind, kStart + 22003U, low);
    CHECK(again.charging && !again.chargeFull && again.pct == 99U);
    CHECK(!est.update(kKind, kStart + 22004U, estimateIn(4300U, false, true)).charging);

    // 从未变低（引脚无信号，或插电时已满）：不判满、不显示充电，电量冻结。
    BatteryEstimator silent{};
    CHECK(silent.update(kKind, 0U, estimateIn(3670U, false)).pct == 50U);
    for (uint32_t t = 1000U; t <= 4U * 3600000U; t += 10000U) {
        const auto out = silent.update(kKind, t, high);
        CHECK(!out.charging && !out.chargeFull && out.pct == 50U);
    }

    // NTC 异常闪烁（0.5 s 翻转）：充电结论最多保留 10 s，始终不判满。
    BatteryEstimator blink{};
    CHECK(blink.update(kKind, 0U, estimateIn(3670U, false)).pct == 50U);
    (void)blink.update(kKind, 1000U, low);
    CHECK(blink.update(kKind, 3000U, low).charging);
    for (uint32_t t = 3500U; t <= 600000U; t += 500U) {
        const auto out = blink.update(kKind, t, (t / 500U) % 2U != 0U ? high : low);
        CHECK(!out.chargeFull && out.charging == (t < 13000U));
    }
}

/** @brief 验证 USB+ADC 15 s 最大跃升、500 mV 上限及插电冻结。 */
void testUsbAdcJump() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kUsbAdcOnly;
    BatteryEstimator est{};
    CHECK(est.update(kKind, 0U, estimateIn(3600U, false)).pct == 30U);
    const auto first = est.update(kKind, 1U, estimateIn(3950U, true));
    CHECK(first.charging && !first.chargeFull && first.pct == 30U && first.jumpMv == 350U);
    CHECK(est.update(kKind, 15000U, estimateIn(4000U, true)).jumpMv == 400U);
    CHECK(est.update(kKind, 15001U, estimateIn(4200U, true)).jumpMv == 400U);
    // 充电器端电压不反映电量：插电期间冻结，不随电压上涨。
    for (uint32_t t = 60001U; t <= 600001U; t += 60000U) {
        CHECK(est.update(kKind, t, estimateIn(4150U, true)).pct == 30U);
    }

    BatteryEstimator capped{};
    CHECK(capped.update(kKind, 0U, estimateIn(3600U, false)).pct == 30U);
    CHECK(capped.update(kKind, 1U, estimateIn(4200U, true)).jumpMv == 500U);
    BatteryEstimator boot{};
    const auto bootUsb = boot.update(kKind, 0U, estimateIn(4200U, true));
    CHECK(bootUsb.jumpMv == 180U && bootUsb.pct == batteryPercent(4020U));
    BatteryEstimator high{};
    const auto highUsb = high.update(kKind, 0U, estimateIn(4500U, true));
    CHECK(highUsb.pct == 99U && highUsb.charging && !highUsb.chargeFull);

    // 拔电保持期内重插：有电池样本时用新基线算跃升；尚无电池样本时回退默认偏置 180 mV。
    BatteryEstimator replug{};
    CHECK(replug.update(kKind, 0U, estimateIn(3600U, false)).pct == 30U);
    CHECK(replug.update(kKind, 1000U, estimateIn(3950U, true)).jumpMv == 350U);
    CHECK(replug.update(kKind, 10000U, estimateIn(3960U, false)).pct == 30U);
    CHECK(replug.update(kKind, 15000U, estimateIn(4100U, true)).jumpMv == 140U);
    CHECK(replug.update(kKind, 20000U, {.usbPresent = false}).pct == 30U);
    CHECK(replug.update(kKind, 21000U, estimateIn(4100U, true)).jumpMv == 180U);
}

/** @brief 验证带 USB 冷启动按默认偏置估算初值并冻结，软件复位接续后不变，拔电后按实测值对齐。 */
void testUsbAdcBootFreeze() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kUsbAdcOnly;
    constexpr uint32_t kStart = UINT32_MAX - 600000U; // 跨 uint32_t 回绕
    constexpr uint32_t kFlatMv = 3778U;               // 1825L0001 插电 4 h 的实测平台
    const uint8_t boot = batteryPercent(kFlatMv - 180U);
    BatteryEstimator est{};
    CHECK(est.update(kKind, kStart, estimateIn(kFlatMv, true)).jumpMv == 180U);
    for (uint32_t t = 10000U; t <= 70U * 60000U; t += 10000U) {
        CHECK(est.update(kKind, kStart + t, estimateIn(kFlatMv, true)).pct == boot);
    }
    const auto state = est.resumeState();
    CHECK(state.has_value() && state->pct == boot);
    BatteryEstimator resumed{};
    resumed.resume(*state, 0U);
    CHECK(resumed.update(kKind, 0U, estimateIn(kFlatMv, true)).pct == boot);
    CHECK(resumed.update(kKind, 1000U, estimateIn(3750U, false)).pct == boot);
    CHECK(resumed.update(kKind, 91000U, estimateIn(3750U, false)).pct == 60U);
}

/** @brief 验证 RTC 延续记录编解码、校验与越界拒绝。 */
void testBatteryResumeCodec() noexcept
{
    constexpr BatteryResume kState{
        .preMv = 3598U, .jumpMv = 180U, .pct = 34U, .usbPresent = true, .bootBias = true};
    std::array<uint32_t, 2U> words{};
    CHECK(encodeBatteryResume(kState, words));
    const auto decoded = decodeBatteryResume(words);
    CHECK(decoded.has_value() && decoded->preMv == 3598U && decoded->jumpMv == 180U &&
          decoded->pct == 34U && decoded->usbPresent && decoded->bootBias);
    for (unsigned word = 0U; word < 2U; ++word) {
        for (unsigned bit = 0U; bit < 32U; ++bit) {
            auto flipped = words;
            flipped[word] ^= 1U << bit;
            CHECK(!decodeBatteryResume(flipped).has_value());
        }
    }
    CHECK(!decodeBatteryResume(std::array<uint32_t, 2U>{}).has_value());
    CHECK(!decodeBatteryResume(std::array<uint32_t, 2U>{UINT32_MAX, UINT32_MAX}).has_value());
    auto untouched = words;
    CHECK(!encodeBatteryResume({.pct = 101U}, untouched) && untouched == words);
    CHECK(!encodeBatteryResume({.jumpMv = 0x8000U, .pct = 50U}, untouched) && untouched == words);
    CHECK(encodeBatteryResume({.pct = 100U}, words));
    const auto off = decodeBatteryResume(words);
    CHECK(off.has_value() && off->pct == 100U && !off->usbPresent && !off->bootBias);
}

/** @brief 验证插电软件复位后接续显示值与跃升，不再按默认 180 mV 重算（复现 63%→40%→34%）。 */
void testBatteryResumeAcrossReset() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kUsbAdcOnly;
    BatteryEstimator before{};
    CHECK(before.update(kKind, 0U, estimateIn(3750U, false)).pct == 60U);
    CHECK(before.update(kKind, 1000U, estimateIn(3790U, true)).jumpMv == 40U);
    uint8_t shown = 60U;
    for (uint32_t t = 60000U; t <= 10U * 60000U; t += 60000U) {
        shown = before.update(kKind, t, estimateIn(3800U, true)).pct;
    }
    CHECK(shown == 60U);
    const auto state = before.resumeState();
    CHECK(state.has_value() && state->usbPresent && state->pct == shown && state->jumpMv == 40U &&
          state->preMv == 3750U && !state->bootBias);

    // 复位后：同样 USB 在位、同样电压，显示值保持，不扣默认偏置。
    BatteryEstimator after{};
    after.resume(*state, 5U);
    const auto out = after.update(kKind, 5U, estimateIn(3800U, true));
    CHECK(out.pct == shown && out.jumpMv == 40U && out.charging);
    CHECK(after.update(kKind, 60005U, estimateIn(3800U, true)).pct >= shown);

    // 对照：不接续时冷启动重算得到更低的值。
    BatteryEstimator cold{};
    CHECK(cold.update(kKind, 5U, estimateIn(3800U, true)).pct < shown);

    // 满电记录接续为 99%，需重新判满。
    BatteryEstimator full{};
    full.resume({.preMv = 4000U, .jumpMv = 100U, .pct = 100U, .usbPresent = true}, 0U);
    const auto fullOut = full.update(kKind, 0U, estimateIn(4180U, true));
    CHECK(fullOut.pct == 99U && !fullOut.chargeFull);

    // 电池供电接续：启动时空载回弹读数高于记录值也不回升。
    BatteryEstimator battery{};
    battery.resume({.preMv = 3700U, .pct = 54U}, 0U);
    CHECK(battery.update(kKind, 0U, estimateIn(3900U, false)).pct == 54U);
    CHECK(battery.update(kKind, 15000U, estimateIn(3900U, false)).pct == 54U);
    CHECK(!BatteryEstimator{}.resumeState().has_value());
}

/** @brief 验证纯 ADC 来源任何插电前电量都不按电压与时长判满（VPS 遥测 2026-12-19~22 的 40 min 假充满）。 */
void testUsbAdcNeverFull() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kUsbAdcOnly;
    constexpr uint32_t kStart = UINT32_MAX - 7000U;
    for (const uint32_t preMv : std::array<uint32_t, 5U>{3460U, 3600U, 3750U, 4050U, 0U}) {
        BatteryEstimator est{};
        if (preMv != 0U) {
            (void)est.update(kKind, kStart - 1U, estimateIn(preMv, false));
        }
        const uint8_t start = est.update(kKind, kStart, estimateIn(4350U, true)).pct;
        CHECK(preMv == 0U || start == batteryPercent(preMv));
        for (uint32_t t = 10000U; t <= 6U * 3600000U; t += 10000U) {
            const auto out = est.update(kKind, kStart + t, estimateIn(4350U, true));
            CHECK(out.charging && !out.chargeFull && out.pct == start);
        }
    }
}

/** @brief 验证 STAT/纯 ADC 来源拔电 90 s 后双向一次对齐、保持期复位、时钟回绕及之后的放电限速。 */
void testBatteryEstimateDischarge() noexcept
{
    constexpr uint32_t kUnplug = UINT32_MAX - 30000U;
    for (const auto kind : {ChargeDetectKind::kUsbAdcOnly, ChargeDetectKind::kStatPin}) {
        for (const uint32_t restMv : std::array<uint32_t, 2U>{3600U, 4050U}) {
            BatteryEstimator est{};
            CHECK(est.update(kind, kUnplug - 60000U, estimateIn(3860U, false)).pct == 70U);
            CHECK(est.update(kind, kUnplug - 1U, estimateIn(4200U, true, true)).pct == 70U);
            CHECK(est.update(kind, kUnplug, estimateIn(4100U, false)).pct == 70U);
            // 对齐前不导出记录，此时复位应直接用实测值起步，而不是接续冻结值。
            CHECK(!est.resumeState().has_value());
            CHECK(est.update(kind, kUnplug + 89999U, estimateIn(restMv, false)).pct == 70U);
            // 对齐时刻样本无效：等到下一有效样本，不退回逐级下降。
            CHECK(est.update(kind, kUnplug + 90000U, {}).pct == kBatteryPctUnknown);
            const uint8_t rest = batteryPercent(restMv);
            CHECK(est.update(kind, kUnplug + 91000U, estimateIn(restMv, false)).pct == rest);
            CHECK(est.resumeState().has_value() && est.resumeState()->pct == rest);
            // 对齐后恢复 90 s/1% 限速，短期回弹不回升。
            CHECK(est.update(kind, kUnplug + 180999U, estimateIn(3560U, false)).pct == rest);
            CHECK(est.update(kind, kUnplug + 181000U, estimateIn(3560U, false)).pct == rest - 1U);
            CHECK(est.update(kind, kUnplug + 200000U, estimateIn(4150U, false)).pct == rest - 1U);
        }
    }
    // 4G 负载噪声：按 60~90 s 窗口平均电压对齐，不受前 60 s 极化和到期时刻的单次读数影响。
    BatteryEstimator noisy{};
    CHECK(noisy.update(ChargeDetectKind::kStatPin, 0U, estimateIn(3700U, false)).pct == 53U);
    CHECK(noisy.update(ChargeDetectKind::kStatPin, 1000U, estimateIn(4350U, true, true)).pct ==
          53U);
    for (uint32_t t = 2000U; t < 92000U; t += 1000U) {
        const uint32_t mv = t < 62000U ? 3810U : (t / 1000U % 2U != 0U ? 3730U : 3770U);
        CHECK(noisy.update(ChargeDetectKind::kStatPin, t, estimateIn(mv, false)).pct == 53U);
    }
    CHECK(noisy.update(ChargeDetectKind::kStatPin, 92000U, estimateIn(3665U, false)).pct == 60U);

    // 保持期内确认低电：不等满 90 s，与报警同时显示实测值。
    BatteryEstimator low{};
    CHECK(low.update(ChargeDetectKind::kStatPin, 0U, estimateIn(3860U, false)).pct == 70U);
    CHECK(low.update(ChargeDetectKind::kStatPin, 1000U, estimateIn(4200U, true, true)).pct == 70U);
    CHECK(low.update(ChargeDetectKind::kStatPin, 2000U, estimateIn(3390U, false)).pct == 70U);
    CHECK(low.update(ChargeDetectKind::kStatPin, 31999U, estimateIn(3390U, false)).pct == 70U);
    CHECK(low.update(ChargeDetectKind::kStatPin, 32000U, estimateIn(3390U, false)).pct == 5U);
}

/** @brief 验证 4G 负载的周期性瞬间压降不把显示拉到谷值，持续下降仍能跟随。 */
void testBatteryLoadDips() noexcept
{
    constexpr uint32_t kStart = UINT32_MAX - 600000U; // 跨 uint32_t 回绕
    for (const auto kind : {ChargeDetectKind::kStatPin, ChargeDetectKind::kI2cCharger}) {
        BatteryEstimator est{};
        CHECK(est.update(kind, kStart, {.rawPct = 40U}).pct == 40U);
        // 每 10 s 有 1.2 s 掉到 20%：平均约 37.6%，1 h 后显示仍应贴近平均值。
        for (uint32_t t = 100U; t <= 3600000U; t += 100U) {
            const uint8_t raw = t % 10000U < 1200U ? 20U : 40U;
            CHECK(est.update(kind, kStart + t, {.rawPct = raw}).pct >= 36U);
        }
        // 真实下降到 30%：按 90 s/1% 跟随，平滑只带来约一个时间常数的延迟。
        const uint32_t drop = kStart + 3600000U;
        uint8_t shown = 0U;
        for (uint32_t t = 100U; t <= 1200000U; t += 100U) {
            shown = est.update(kind, drop + t, {.rawPct = 30U}).pct;
        }
        CHECK(shown == 30U);
    }
}

/** @brief 验证低电解除后显示回到实测值，不再锁在低位。 */
void testBatteryLowRecovery() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kI2cCharger;
    BatteryEstimator est{};
    CHECK(est.update(kKind, 0U, {.rawPct = 60U}).pct == 60U);
    (void)est.update(kKind, 1000U, {.rawPct = 3U});
    CHECK(est.update(kKind, 31000U, {.rawPct = 3U}).pct == 3U);
    CHECK(est.update(kKind, 32000U, {.rawPct = 11U}).pct == 11U);
    // 解除确认期间不超过解除阈值，满 30 s 后一次回到实测值。
    CHECK(est.update(kKind, 40000U, {.rawPct = 55U}).pct == 11U);
    CHECK(est.update(kKind, 69999U, {.rawPct = 55U}).pct == 11U);
    CHECK(est.update(kKind, 70000U, {.rawPct = 55U}).pct == 55U);
    CHECK(est.update(kKind, 71000U, {.rawPct = 58U}).pct == 55U);
    // 低电中样本失效再恢复：同样回到实测值。
    (void)est.update(kKind, 80000U, {.rawPct = 5U});
    CHECK(est.update(kKind, 110000U, {.rawPct = 5U}).pct == 5U);
    CHECK(est.update(kKind, 111000U, {}).pct == kBatteryPctUnknown);
    CHECK(est.update(kKind, 112000U, {.rawPct = 55U}).pct == 55U);
}

/**
 * @brief 回放现场充放电过程（1825L0001）：2026-12-22 48% 插电与 12-21 91%→7%
 * @note 遥测只有电量没有电压，端电压按电压表反推，只用于验证逻辑，不代表实测波形。
 */
void testFieldReplayFalseFull() noexcept
{
    for (const auto kind : {ChargeDetectKind::kUsbAdcOnly, ChargeDetectKind::kStatPin}) {
        BatteryEstimator est{};
        LowBatteryMonitor monitor{};
        const uint8_t before = est.update(kind, 0U, estimateIn(3662U, false)).pct;
        CHECK(before == 48U);
        uint32_t now = 1000U;
        // 充电 106 min，端电压始终高于旧的 4.18 V 判满门槛，芯片一直报充电。
        for (; now <= 106U * 60000U; now += 1000U) {
            const auto out = est.update(kind, now, estimateIn(4300U, true, true));
            CHECK(!out.chargeFull && out.pct == before);
        }
        // 拔电后实际约 30%，54 min 内放到 5%；显示须在 90 s 内对齐，此后不出现大跳变。
        const uint32_t unplug = now;
        uint8_t prev = before;
        for (; now - unplug <= 54U * 60000U; now += 1000U) {
            const uint32_t mv = 3600U - (now - unplug) / 1000U * 210U / 3240U;
            const uint8_t raw = batteryPercent(mv);
            const auto status = monitor.update(now, true, raw);
            const uint8_t pct = est.update(kind, now, estimateIn(mv, false)).pct;
            if (now - unplug >= 90000U) {
                CHECK(pct <= raw + 2U);
                CHECK(now - unplug == 90000U || prev - pct <= 2);
                CHECK(!status.low || pct < kLowBatteryClearPct);
            }
            prev = pct;
        }
        CHECK(prev <= 6U && monitor.update(now, true, 5U).shutdownDue);
    }
}

/** @brief 验证短时压降仍限速，连续低电跨时钟回绕满 30 s 才直接跟踪。 */
void testBatteryLowDrop() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kUsbAdcOnly;
    constexpr uint32_t kStart = UINT32_MAX - 5000U;
    constexpr BatteryEstimateInput kLow{.rawPct = 5U};
    BatteryEstimator est{};
    CHECK(est.update(kKind, kStart - 90000U, {.rawPct = 50U}).pct == 50U);
    CHECK(est.update(kKind, kStart - 89000U, kLow).pct == 50U);
    CHECK(est.update(kKind, kStart - 88000U, {.rawPct = 60U}).pct == 50U);
    CHECK(est.update(kKind, kStart, kLow).pct == 49U);
    CHECK(est.update(kKind, kStart + 29999U, kLow).pct == 49U);
    auto recovered = est;
    CHECK(recovered.update(kKind, kStart + 30000U, {.rawPct = 60U}).pct == 49U);
    CHECK(est.update(kKind, kStart + 30000U, kLow).pct == 5U);
}

/** @brief 验证阈值、未知读数和插 USB 均中断低电直降计时。 */
void testBatteryLowDropReset() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kI2cCharger;
    constexpr BatteryEstimateInput kLow{.rawPct = 5U};
    BatteryEstimator est{};
    CHECK(est.update(kKind, 0U, {.rawPct = 50U}).pct == 50U);
    CHECK(est.update(kKind, 1U, kLow).pct == 50U);
    CHECK(est.update(kKind, 29000U, {.rawPct = 10U}).pct == 50U);
    CHECK(est.update(kKind, 30001U, kLow).pct == 50U);
    CHECK(est.update(kKind, 58000U, {}).pct == kBatteryPctUnknown);
    CHECK(est.update(kKind, 90001U, kLow).pct == 49U);
    CHECK(est.update(kKind, 119000U, {.rawPct = 5U, .usbPresent = true}).pct == 49U);
    CHECK(est.update(kKind, 130000U, {.rawPct = 5U, .usbPresent = true}).pct == 49U);
    CHECK(est.update(kKind, 130001U, kLow).pct == 49U);
    CHECK(est.update(kKind, 190001U, kLow).pct == 5U);
}

/** @brief 验证低温压降缓降、回温慢回弹边界、中断复位、高电量死区、USB 暂停禁回弹及回绕。 */
void testBatteryColdDischargeAndRebound() noexcept
{
    constexpr auto kKind = ChargeDetectKind::kI2cCharger;
    BatteryEstimator est{};
    CHECK(est.update(kKind, 0U, estimateIn(3940U, false)).pct == 80U);
    // 室外低温持续压降 5 min（原始查表 30%）：90 s/1% 限速，5 min 内最多降 3% 到 77%。
    uint8_t cur = 80U;
    for (uint32_t t = 10000U; t <= 300000U; t += 10000U) {
        cur = est.update(kKind, t, estimateIn(3600U, false)).pct;
    }
    CHECK(cur == 77U);
    const auto run = [&](uint32_t from, uint32_t to, uint8_t raw) noexcept {
        uint8_t pct = 0U;
        for (uint32_t t = from; t <= to; t += 1000U) {
            pct = est.update(kKind, t, {.rawPct = raw}).pct;
        }
        return pct;
    };
    // 回温：平滑值追上之前最多再降 1%；此后差值 9%（85% vs 76%）持续 10 min 也不回弹。
    CHECK(run(301000U, 1000000U, 85U) == 76U);
    // 回弹中途落回死区或遇未知样本均重置 3 min 计时。
    CHECK(run(1001000U, 1060000U, 88U) == 76U);
    CHECK(run(1061000U, 1400000U, 85U) == 76U);
    CHECK(run(1401000U, 1520000U, 88U) == 76U);
    CHECK(est.update(kKind, 1521000U, {}).pct == kBatteryPctUnknown);
    CHECK(run(1522000U, 1701000U, 88U) == 76U);
    CHECK(run(1702000U, 1702000U, 88U) == 77U);
    // 88% 时每 3 min 升 1%，到 79%（差 9%）停止。
    CHECK(run(1703000U, 2061000U, 88U) == 78U);
    CHECK(run(2062000U, 2062000U, 88U) == 79U);
    CHECK(run(2063000U, 3000000U, 88U) == 79U);

    // 高电量（>90%）仍严格遵守 ≥10% 死区，不误回弹；100% 稳定运行不误刷 stepMs_。
    BatteryEstimator high{};
    CHECK(high.update(kKind, 0U, {.rawPct = 95U}).pct == 95U);
    for (uint32_t t = 60000U; t <= 600000U; t += 60000U) {
        CHECK(high.update(kKind, t, {.rawPct = 100U}).pct == 95U);
    }
    BatteryEstimator full{};
    CHECK(full.update(kKind, 0U, {.rawPct = 100U}).pct == 100U);
    CHECK(full.update(kKind, 180000U, {.rawPct = 100U}).pct == 100U);
    // 已稳定超过 90 s：电压下降后只等平滑值离开显示值（数秒），不再重新等满 90 s。
    CHECK(full.update(kKind, 181000U, {.rawPct = 90U}).pct == 100U);
    CHECK(full.update(kKind, 186000U, {.rawPct = 90U}).pct == 99U);

    // USB 在位但暂停充电（CHRG_STAT=0）时走 stepUsb→stepDischarge，禁止触发放电回弹涨电。
    BatteryEstimator paused{};
    CHECK(paused.update(kKind, 0U, estimateIn(3670U, false)).pct == 50U);
    CHECK(paused.update(kKind, 1000U, estimateIn(4150U, true, false, 2U)).pct == 50U);
    for (uint32_t t = 10000U; t <= 600000U; t += 60000U) {
        const auto out = paused.update(kKind, t, estimateIn(4150U, true, false, 0U));
        CHECK(!out.charging && !out.chargeFull && out.pct == 50U);
    }

    // uint32_t 时钟回绕下的 3 min 慢回弹计时。
    BatteryEstimator wrap{};
    const uint32_t t0 = UINT32_MAX - 60000U;
    CHECK(wrap.update(kKind, t0 - 1000U, {.rawPct = 60U}).pct == 60U);
    // 平滑值升到 70% 需约 60 s，随后满 3 min 升 1%。
    for (uint32_t t = 0U; t <= 230000U; t += 1000U) {
        CHECK(wrap.update(kKind, t0 + t, {.rawPct = 75U}).pct == 60U);
    }
    CHECK(wrap.update(kKind, t0 + 250000U, {.rawPct = 75U}).pct == 61U);
}

/** @brief 验证低电进入、解除、关机边界，USB 插入/样本失效复位及毫秒回绕。 */
void testLowBatteryMonitor() noexcept
{
    constexpr uint32_t kStart = UINT32_MAX - 10000U;
    LowBatteryMonitor mon{};
    CHECK(!mon.update(kStart, true, 9U).low);
    CHECK(!mon.update(kStart + 29999U, true, 9U).low);
    CHECK(mon.update(kStart + 30000U, true, 9U).low);
    CHECK(!mon.update(kStart + kLowBatteryHoldMs - 1U, true, 9U).shutdownDue);
    CHECK(mon.update(kStart + kLowBatteryHoldMs, true, 9U).shutdownDue);
    CHECK(!mon.update(kStart + kLowBatteryHoldMs + 1U, false, 9U).low);

    // 去抖期内回到 10% 即清零；进入后 10%~11% 仍为低电且继续计关机时长。
    LowBatteryMonitor edge{};
    CHECK(!edge.update(0U, true, 9U).low);
    CHECK(!edge.update(29000U, true, 10U).low);
    CHECK(!edge.update(30000U, true, 9U).low);
    CHECK(edge.update(60000U, true, 9U).low);
    CHECK(edge.update(61000U, true, 11U).low);
    CHECK(edge.update(150000U, true, 11U).shutdownDue);

    // ≥12% 持续 30 s 解除，确认期内不关机；中途回落重新计时。
    LowBatteryMonitor clear{};
    (void)clear.update(0U, true, 3U);
    CHECK(clear.update(30000U, true, 3U).low);
    CHECK(clear.update(110000U, true, 12U).low);
    const auto confirming = clear.update(125000U, true, 12U);
    CHECK(confirming.low && !confirming.shutdownDue);
    CHECK(clear.update(126000U, true, 11U).shutdownDue);
    CHECK(clear.update(127000U, true, 12U).low);
    CHECK(clear.update(156999U, true, 12U).low);
    CHECK(!clear.update(157000U, true, 12U).low);
    CHECK(!clear.update(158000U, true, 9U).low);

    // 样本失效清零。
    LowBatteryMonitor lost{};
    (void)lost.update(0U, true, 9U);
    CHECK(lost.update(30000U, true, 9U).low);
    CHECK(!lost.update(31000U, true, kBatteryPctUnknown).low);
    CHECK(!lost.update(32000U, true, 9U).low);

    // 自定义测试保持时长短于去抖时，进入与关机同时成立；kWeb 关机来源名。
    LowBatteryMonitor custom{};
    CHECK(!custom.update(100U, true, 9U, 5000U).low);
    CHECK(!custom.update(5099U, true, 9U, 5000U).shutdownDue);
    CHECK(custom.update(5100U, true, 9U, 5000U).shutdownDue);
    CHECK(std::string_view{shutdownReasonName(ShutdownReason::kWeb)} == "web");
}

} // namespace

/**
 * @brief 运行 B2 电源按键与关机状态机主机用例
 * @retval EXIT_SUCCESS 全部用例通过
 * @retval EXIT_FAILURE 存在失败用例
 * @note 单线程主机测试，非 ISR。
 */
/** @brief 构造一次电量格采样。 @param pct: 电量。 @param usb: USB 在位。 @param chg: 充电。 @param sess: simbat 会话。 @retval 采样。 */
BatteryBarsInput barsIn(uint8_t pct, bool usb = false, bool chg = false,
                        uint32_t sess = 0U) noexcept
{
    return BatteryBarsInput{.pct = pct, .usbPresent = usb, .charging = chg, .simSession = sess};
}

/** @brief OL7：首个有效样本直接定格，格边界 20/40/60/80，未知为 0 格。 */
void testBatteryBarsLatchAndBoundaries() noexcept
{
    struct Case {
        uint8_t pct;
        uint8_t bars;
    };
    constexpr std::array<Case, 12U> kCases{{{0U, 1U},
                                            {19U, 1U},
                                            {20U, 2U},
                                            {39U, 2U},
                                            {40U, 3U},
                                            {59U, 3U},
                                            {60U, 4U},
                                            {79U, 4U},
                                            {80U, 5U},
                                            {99U, 5U},
                                            {100U, 5U},
                                            {55U, 3U}}};
    for (const auto &c : kCases) {
        BatteryBars b{};
        b.update(1000U, barsIn(c.pct));
        CHECK(b.view(1000U).bars == c.bars);
    }
    BatteryBars unknown{};
    unknown.update(0U, barsIn(kBatteryPctUnknown));
    CHECK(unknown.view(0U).bars == 0U && !unknown.view(0U).blinking);
    CHECK(unknown.nextWakeMs(0U) == UINT32_MAX);
    // 未知后恢复有效样本：直接定格。
    unknown.update(10U, barsIn(85U));
    CHECK(unknown.view(10U).bars == 5U);
}

/** @brief OL7：放电降格需低于当前格下界 3 个百分点并持续 30 s（±1 ms 边界）。 */
void testBatteryBarsDischargeHysteresis() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(65U)); // 4 格（60..79）
    CHECK(b.view(0U).bars == 4U);
    // 58 仍在 3 点范围内（下界 60，需 <=57）。
    b.update(1000U, barsIn(58U));
    b.update(40000U, barsIn(58U));
    CHECK(b.view(40000U).bars == 4U);
    // 57 开始计时，29999 ms 不降，30000 ms 降一格。
    b.update(50000U, barsIn(57U));
    b.update(79999U, barsIn(57U));
    CHECK(b.view(79999U).bars == 4U);
    b.update(80000U, barsIn(57U));
    CHECK(b.view(80000U).bars == 3U);
    // 中途回到范围内清除计时：再次低于需重新累计 30 s。
    BatteryBars c{};
    c.update(0U, barsIn(65U));
    c.update(1000U, barsIn(50U));
    c.update(20000U, barsIn(61U)); // 清除计时
    c.update(21000U, barsIn(50U));
    c.update(50999U, barsIn(50U));
    CHECK(c.view(50999U).bars == 4U);
    c.update(51000U, barsIn(50U));
    CHECK(c.view(51000U).bars == 3U);
    // 骤降多格时每 30 s 只降一格。
    BatteryBars d{};
    d.update(0U, barsIn(95U)); // 5 格
    d.update(1U, barsIn(30U));
    d.update(30000U, barsIn(30U));
    CHECK(d.view(30000U).bars == 5U);
    d.update(30001U, barsIn(30U));
    CHECK(d.view(30001U).bars == 4U);
    d.update(60000U, barsIn(30U)); // 降格后以降格时刻重新武装，差 1 ms 到期
    CHECK(d.view(60000U).bars == 4U);
    d.update(60001U, barsIn(30U));
    CHECK(d.view(60001U).bars == 3U);
    d.update(90000U, barsIn(30U));
    CHECK(d.view(90000U).bars == 3U);
    d.update(90001U, barsIn(30U)); // 3 格下界 40，30 <= 37 继续降到 2
    CHECK(d.view(90001U).bars == 2U);
    // 最低一格不再降。
    BatteryBars e{};
    e.update(0U, barsIn(30U));
    e.update(1U, barsIn(0U));
    e.update(40000U, barsIn(0U));
    e.update(80000U, barsIn(0U));
    CHECK(e.view(80000U).bars == 1U);
    // uint32_t 时钟回绕：计时跨越 0 仍按 30 s 判定。
    BatteryBars w{};
    const uint32_t t0 = UINT32_MAX - 9999U;
    w.update(t0 - 1U, barsIn(65U));
    w.update(t0, barsIn(50U));
    w.update(t0 + 29999U, barsIn(50U));
    CHECK(w.view(t0 + 29999U).bars == 4U);
    w.update(t0 + 30000U, barsIn(50U));
    CHECK(w.view(t0 + 30000U).bars == 3U);
}

/** @brief OL7：升格需高于当前格上界 5 个百分点并持续 60 s；短暂回弹不抬格。 */
void testBatteryBarsRecoveryHysteresis() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(45U)); // 3 格（40..59）
    // 上界 60：64 点仍在 5 点范围内，不升。
    b.update(1000U, barsIn(64U));
    b.update(200000U, barsIn(64U));
    CHECK(b.view(200000U).bars == 3U);
    // 65 开始计时：59999 ms 不升，60000 ms 升一格。
    b.update(300000U, barsIn(65U));
    b.update(359999U, barsIn(65U));
    CHECK(b.view(359999U).bars == 3U);
    b.update(360000U, barsIn(65U));
    CHECK(b.view(360000U).bars == 4U);
    // 短暂回弹（< 60 s）后回落：不升格；重新回弹需重新累计 60 s。
    BatteryBars c{};
    c.update(0U, barsIn(45U));
    c.update(1000U, barsIn(70U));
    c.update(30000U, barsIn(70U));
    c.update(30001U, barsIn(50U)); // 清除计时
    c.update(100000U, barsIn(70U));
    c.update(159999U, barsIn(70U));
    CHECK(c.view(159999U).bars == 3U);
    c.update(160000U, barsIn(70U));
    CHECK(c.view(160000U).bars == 4U);
    // 最高一格不再升。
    BatteryBars top{};
    top.update(0U, barsIn(85U));
    top.update(1U, barsIn(99U));
    top.update(70000U, barsIn(99U));
    CHECK(top.view(70000U).bars == 5U);
}

/** @brief 电池格随估算值升格，只有明确满电标志结束充电动画。 */
void testBatteryBarsCharging() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(45U, true, true)); // 3 格充电
    // 3,4,5 循环，每 500 ms 一步。
    CHECK(b.view(0U).bars == 3U);
    CHECK(b.view(499U).bars == 3U);
    CHECK(b.view(500U).bars == 4U);
    CHECK(b.view(1000U).bars == 5U);
    CHECK(b.view(1500U).bars == 3U);
    CHECK(b.nextWakeMs(1100U) == 400U);
    CHECK(!b.view(500U).blinking);
    b.update(3000U, barsIn(100U, true, true));
    CHECK(b.view(3000U).bars == 3U && b.nextWakeMs(3000U) == 500U);
    b.update(360000U, barsIn(60U, true, true));
    CHECK(b.view(360000U).bars == 4U && b.view(360500U).bars == 5U);
    // 充满：5 格常亮，不再要求定时唤醒。
    b.update(400500U, {.pct = 100U, .usbPresent = true, .chargeFull = true});
    CHECK(b.view(400500U).bars == 5U && b.view(401000U).bars == 5U);
    CHECK(b.nextWakeMs(401000U) == UINT32_MAX);
    // 99% 仍以 4/5 格循环，等待截止。
    BatteryBars full{};
    full.update(0U, barsIn(95U, true, true));
    CHECK(full.view(0U).bars == 4U && full.view(700U).bars == 5U);
    CHECK(full.nextWakeMs(0U) == 500U);
}

/** @brief OL7：拔 USB 后保持原格数 60 s 再按新样本重新定格（跳过滞回）。 */
void testBatteryBarsUnplugHold() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(95U, true, true)); // 充电中，4 格起点
    b.update(1000U, barsIn(70U, true, true));
    b.update(2000U, barsIn(70U, false, false)); // 拔出，充电抬升读数仍高
    CHECK(b.view(2000U).bars == 4U);
    b.update(61999U, barsIn(55U));
    CHECK(b.view(61999U).bars == 4U);
    CHECK(b.nextWakeMs(61999U) == 1U);
    b.update(62000U, barsIn(55U)); // 保持期满：直接定格为 3 格，不经 30 s 迟滞
    CHECK(b.view(62000U).bars == 3U);
    // 保持期内重新插入：回到充电逻辑，不再按旧样本定格。
    BatteryBars c{};
    c.update(0U, barsIn(65U, true, true));
    c.update(1000U, barsIn(65U));
    c.update(2000U, barsIn(65U, true, true));
    c.update(70000U, barsIn(65U, true, true));
    CHECK(c.view(70000U).bars >= 4U);
    // 保持期内低电 <10% 不闪烁（沿用旧格数展示）；期满后闪烁。
    BatteryBars low{};
    low.update(0U, barsIn(60U, true, true));
    low.update(1000U, barsIn(5U));
    CHECK(low.view(1000U).bars == 4U);
}

/** @brief OL7：<10% 最后一格 1 Hz 闪烁；未知不闪烁；10% 不闪烁。 */
void testBatteryBarsLowBlink() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(9U));
    CHECK(b.view(0U).bars == 1U && b.view(0U).blinking && !b.view(0U).blinkOff);
    CHECK(b.view(500U).blinkOff);
    CHECK(!b.view(1000U).blinkOff);
    CHECK(b.nextWakeMs(100U) == 400U);
    BatteryBars ten{};
    ten.update(0U, barsIn(10U));
    CHECK(!ten.view(0U).blinking && ten.nextWakeMs(0U) == UINT32_MAX);
    // 低电时充电：显示循环填充动画而非闪烁。
    BatteryBars chg{};
    chg.update(0U, barsIn(5U, true, true));
    CHECK(!chg.view(500U).blinking && chg.view(500U).bars == 2U);
}

/** @brief OL7：5 格突降到 10% 时每 30 s 连降一格，nextWakeMs 覆盖整个多格序列。 */
void testBatteryBarsMultiStepDrop() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(100U - 1U)); // 5 格
    CHECK(b.view(0U).bars == 5U);
    b.update(1000U, barsIn(10U)); // 开始计时（10% 不闪烁）
    CHECK(b.nextWakeMs(1000U) == kBatteryBarDownHoldMs);
    b.update(31000U - 1U, barsIn(10U));
    CHECK(b.view(31000U - 1U).bars == 5U);
    b.update(31000U, barsIn(10U)); // 降到 4，并以 31000 重新武装
    CHECK(b.view(31000U).bars == 4U && b.nextWakeMs(31000U) == kBatteryBarDownHoldMs);
    b.update(61000U - 1U, barsIn(10U));
    CHECK(b.view(61000U - 1U).bars == 4U);
    b.update(61000U, barsIn(10U)); // 3
    CHECK(b.view(61000U).bars == 3U && b.nextWakeMs(61000U) == kBatteryBarDownHoldMs);
    b.update(91000U, barsIn(10U)); // 2
    CHECK(b.view(91000U).bars == 2U && b.nextWakeMs(91000U) == kBatteryBarDownHoldMs);
    b.update(121000U, barsIn(10U)); // 1：已到 10% 所在格，不再降
    CHECK(b.view(121000U).bars == 1U && b.nextWakeMs(121000U) == UINT32_MAX);
    // 对称：1 格突升到 100%（满电前的非充电读数）每 60 s 连升一格。
    BatteryBars u{};
    u.update(0U, barsIn(10U));
    u.update(1000U, barsIn(99U));
    CHECK(u.nextWakeMs(1000U) == kBatteryBarUpHoldMs);
    u.update(61000U, barsIn(99U));
    CHECK(u.view(61000U).bars == 2U && u.nextWakeMs(61000U) == kBatteryBarUpHoldMs);
}

/** @brief OL7：power simbat 会话变化立即重新定格，跳过滞回与保持。 */
void testBatteryBarsSimSession() noexcept
{
    BatteryBars b{};
    b.update(0U, barsIn(85U, false, false, 1U));
    CHECK(b.view(0U).bars == 5U);
    b.update(100U, barsIn(15U, false, false, 1U)); // 同会话：需 30 s
    CHECK(b.view(100U).bars == 5U);
    b.update(200U, barsIn(15U, false, false, 2U)); // 新会话：立即定格
    CHECK(b.view(200U).bars == 1U);
    // 拔出保持期内也被会话变化打断。
    BatteryBars c{};
    c.update(0U, barsIn(90U, true, true, 1U));
    c.update(1000U, barsIn(90U, false, false, 1U));
    c.update(2000U, barsIn(30U, false, false, 2U));
    CHECK(c.view(2000U).bars == 2U);
    // reset 后下一样本直接定格。
    c.reset();
    c.update(3000U, barsIn(65U));
    CHECK(c.view(3000U).bars == 4U);
}

/** @brief 5 条物理工况回放轨迹：5 连软重启、15 s 毛刺 vs 30 s 真低电、充 10 min 拔电 360 s、边界抖动与全板型矩阵。 */
void testPhysicalReplayTrajectories() noexcept
{
    // 轨迹 1：无 I2C 充电器板型连续 5 次软重启（通过 RTC resumeState 接续），电量不得逐次暴跌。
    {
        constexpr auto kKind = ChargeDetectKind::kUsbAdcOnly;
        BatteryEstimator est{};
        CHECK(est.update(kKind, 0U, estimateIn(3750U, false)).pct == 60U);
        CHECK(est.update(kKind, 1000U, estimateIn(3800U, true)).jumpMv == 50U);
        const uint8_t initialPct = est.update(kKind, 120000U, estimateIn(3800U, true)).pct;
        for (unsigned rebootIdx = 0U; rebootIdx < 5U; ++rebootIdx) {
            const auto saved = est.resumeState();
            CHECK(saved.has_value());
            BatteryEstimator next{};
            next.resume(*saved, 0U);
            const auto after = next.update(kKind, 1000U, estimateIn(3800U, true));
            CHECK(after.pct >= initialPct && after.jumpMv == 50U);
            est = next;
        }
    }

    // 轨迹 2：室外 15 s 瞬态拉流压降 (< 10%) 恢复不锁低电；持续 30 s 真实低电立刻跟踪。
    {
        constexpr auto kKind = ChargeDetectKind::kI2cCharger;
        BatteryEstimator est{};
        CHECK(est.update(kKind, 0U, estimateIn(3750U, false)).pct == 60U);
        for (uint32_t t = 1000U; t <= 15000U; t += 1000U) {
            CHECK(est.update(kKind, t, estimateIn(3380U, false)).pct >= 59U);
        }
        // 15 s 后恢复正常电压：保持高位，未锁低电。
        CHECK(est.update(kKind, 16000U, estimateIn(3750U, false)).pct >= 59U);
        // 持续 30 s 真低电：满 30 s 立即直降到真实低电值。
        const uint32_t dropStart = 20000U;
        for (uint32_t t = 0U; t < 30000U; t += 1000U) {
            CHECK(est.update(kKind, dropStart + t, estimateIn(3380U, false)).pct > 10U);
        }
        CHECK(est.update(kKind, dropStart + 30000U, estimateIn(3380U, false)).pct ==
              batteryPercent(3380U));
    }

    // 轨迹 3：充电 10 min 后拔电 360 s，前 60 s 稳态保持，之后按 90 s/1% 缓降，不瞬间跌穿。
    {
        constexpr auto kKind = ChargeDetectKind::kI2cCharger;
        BatteryEstimator est{};
        const uint8_t startPct = est.update(kKind, 0U, estimateIn(3860U, false)).pct;
        CHECK(startPct == 70U);
        for (uint32_t t = 10000U; t <= 600000U; t += 10000U) {
            const auto chg = est.update(kKind, t, estimateIn(4160U, true, false, 2U));
            CHECK(chg.charging && chg.pct == startPct);
        }
        const uint32_t unplugAt = 601000U;
        CHECK(est.update(kKind, unplugAt, estimateIn(3750U, false)).pct == startPct);
        CHECK(est.update(kKind, unplugAt + 59999U, estimateIn(3750U, false)).pct == startPct);
        uint8_t prev = startPct;
        for (uint32_t dt = 90000U; dt <= 360000U; dt += 90000U) {
            const uint8_t cur = est.update(kKind, unplugAt + dt, estimateIn(3750U, false)).pct;
            CHECK(cur == prev - 1U || cur == batteryPercent(3750U));
            prev = cur;
        }
        CHECK(prev > batteryPercent(3750U));
    }

    // 轨迹 4：四条电量格边界来回 ±1% 抖动（10 s 周期），不发生闪烁。
    {
        for (const uint8_t boundary : std::array<uint8_t, 4U>{20U, 40U, 60U, 80U}) {
            BatteryBars bars{};
            bars.update(0U, barsIn(boundary));
            const uint8_t initial = bars.view(0U).bars;
            for (uint32_t step = 1U; step <= 10U; ++step) {
                const uint8_t pct =
                    (step % 2U == 1U) ? static_cast<uint8_t>(boundary - 1U) : boundary;
                bars.update(step * 10000U, barsIn(pct));
                CHECK(bars.view(step * 10000U).bars == initial);
            }
        }
    }

    // 轨迹 5：三种充电检测硬件类型在无 USB 时均不报 charging/chargeFull。
    for (const auto kind : {ChargeDetectKind::kI2cCharger, ChargeDetectKind::kStatPin,
                            ChargeDetectKind::kUsbAdcOnly}) {
        BatteryEstimator est{};
        const auto off = est.update(kind, 0U, estimateIn(4150U, false, true, 3U));
        CHECK(!off.charging && !off.chargeFull);
    }
}

int main()
{
    testBootBranch();
    testKeyStateMachine();
    testKeyReleaseBoundaries();
    testBootUsbDelay();
    testPowerArbitration();
    testCutPowerBoundaries();
    testCutPowerNulloptRecovery();
    testShutdownNoUsb();
    testShutdownWithUsb();
    testChargeStandbyLongPressPowerOn();
    testUsbPresentAndChargerCache();
    testBatteryPercent();
    testI2cBatteryEstimate();
    testI2cChargeNoFakeRise();
    testStatBatteryEstimate();
    testUsbAdcJump();
    testUsbAdcBootFreeze();
    testBatteryResumeCodec();
    testBatteryResumeAcrossReset();
    testUsbAdcNeverFull();
    testBatteryEstimateDischarge();
    testBatteryLoadDips();
    testBatteryLowRecovery();
    testFieldReplayFalseFull();
    testBatteryLowDrop();
    testBatteryLowDropReset();
    testBatteryColdDischargeAndRebound();
    testLowBatteryMonitor();
    testBatteryBarsLatchAndBoundaries();
    testBatteryBarsDischargeHysteresis();
    testBatteryBarsRecoveryHysteresis();
    testBatteryBarsCharging();
    testBatteryBarsUnplugHold();
    testBatteryBarsLowBlink();
    testBatteryBarsMultiStepDrop();
    testBatteryBarsSimSession();
    testPhysicalReplayTrajectories();
    return s_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
