// 逐毫秒核对默认节奏、自定义轨道及指示输出的仲裁和保护。
// 仅单线程主机测试调用，使用注入的单调时间，无 GPIO 或 ISR。
#include <cstdio>
#include <cstdlib>
#include <source_location>

#include "modules/indicator/IndicatorEngine.hpp"
#include "modules/indicator/AlarmCoordinator.hpp"

namespace {

using namespace app::indicator;
using fw::Status;

constexpr auto kLed = bit(Output::kLed);
constexpr auto kMotor = bit(Output::kMotor);
constexpr auto kBeep = bit(Output::kBeep);
constexpr uint64_t kStart = 1000U;
constexpr TrackSpec kSteady{.onMs = 100U, .enabled = true};
constexpr uint8_t kHigh = 7U;

/**
 * @brief 断言测试条件，失败时打印位置与时间
 * @param ok: 待检查的条件
 * @param timeMs: 报告的时间（ms）
 * @param location: 调用位置
 * @note 单线程主机测试，非 ISR。
 */
void check(bool ok, uint64_t timeMs = 0U,
           std::source_location location = std::source_location::current()) noexcept
{
    if (!ok) {
        std::fprintf(stderr, "%s:%u: indicator assertion failed at %llu ms\n", location.file_name(),
                     location.line(), static_cast<unsigned long long>(timeMs));
        std::exit(EXIT_FAILURE);
    }
}

/**
 * @brief 核对每毫秒的掩码和真实单次定时推进能否观察到每个边沿
 * @param id: 预置节奏编号
 * @param endMs: 需要覆盖的末尾毫秒
 * @param expected: 给定相对毫秒数时应当出现的输出掩码
 * @note 单线程主机测试，非 ISR。
 */
void timeline(PatternId id, uint32_t endMs, Mask (*expected)(uint32_t)) noexcept
{
    IndicatorEngine everyMs;
    IndicatorEngine oneShot;
    everyMs.configure(kAll);
    oneShot.configure(kAll);
    const auto *spec = defaultPattern(id);
    check(spec != nullptr && validate(*spec) == PatternError::kOk);
    check(everyMs.enqueue(kStart, Source::kConsole, *spec) == Status::kOk);
    check(oneShot.enqueue(kStart, Source::kConsole, *spec) == Status::kOk);
    auto timed = oneShot.update(kStart);
    for (uint32_t elapsed = 0U; elapsed <= endMs; ++elapsed) {
        const uint64_t nowMs = kStart + elapsed;
        if (timed.nextMs == nowMs) {
            timed = oneShot.update(nowMs);
        }
        const auto stepped = everyMs.update(nowMs);
        check(stepped.on == expected(elapsed), elapsed);
        check(timed.on == stepped.on, elapsed);
        check(timed.nextMs == 0U || timed.nextMs > nowMs, elapsed);
    }
    check(oneShot.snapshot().capHits == 0U);
}

/** @brief 核对规格中的七个默认节奏。 */
void checkDefaults() noexcept
{
    timeline(PatternId::kFenceEnter, 30100U,
             [](uint32_t ms) { return ms < 30000U && ms % 200U < 100U ? kAll : 0U; });
    timeline(PatternId::kFenceExit, 30100U,
             [](uint32_t ms) { return ms < 30000U && ms % 1000U < 500U ? kAll : 0U; });
    timeline(PatternId::kPrecisionLost, 9300U, [](uint32_t ms) {
        const auto phase = ms % 3000U;
        return kLed | ((phase < 100U || (phase >= 200U && phase < 300U)) ? kBeep : 0U);
    });
    timeline(PatternId::kLowBattery, 60300U,
             [](uint32_t ms) { return ms % 30000U < 100U ? kBeep : 0U; });
    timeline(PatternId::kBoot, 200U, [](uint32_t ms) { return ms < 100U ? kBeep : 0U; });
    timeline(PatternId::kShutdown, 900U, [](uint32_t ms) { return ms < 800U ? kBeep : 0U; });
    timeline(PatternId::kLocate, 1300U,
             [](uint32_t ms) { return ms < 1200U && ms % 400U < 200U ? kAll : 0U; });
    timeline(PatternId::kServerWarning, 2100U,
             [](uint32_t ms) { return ms % 1000U < 500U ? kAll : 0U; });
    check(defaultPattern(PatternId::kServerWarning)->durationMs == kMaxDurationMs);
    timeline(PatternId::kNetLost, 10400U, [](uint32_t ms) {
        const uint32_t phase = ms % 5000U;
        const bool beep = phase < 100U || (phase >= 200U && phase < 300U);
        return (ms % 2000U < 1000U ? kLed : 0U) | (beep ? kBeep : 0U);
    });
    check(defaultPattern(PatternId::kNetLost)->priority == 1U);
    check(defaultPattern(PatternId::kCustom) == nullptr);
}

/** @brief 检查范围、错误码和有限常亮的边界。 */
void checkValidation() noexcept
{
    PatternSpec spec{};
    check(validate(spec) == PatternError::kOk);
    spec.durationMs = 600001U;
    check(validate(spec) == PatternError::kDurationMs);
    spec.durationMs = 600000U;
    spec.led = {49U, 50U, 60000U, 8U, true};
    check(validate(spec) == PatternError::kOnMs);
    spec.led.onMs = 5001U;
    check(validate(spec) == PatternError::kOnMs);
    spec.led.onMs = 5000U;
    spec.led.offMs = 1U;
    check(validate(spec) == PatternError::kOffMs);
    spec.led.offMs = 5000U;
    spec.led.burst = 0U;
    check(validate(spec) == PatternError::kBurst);
    spec.led.burst = 9U;
    check(validate(spec) == PatternError::kBurst);
    spec.led.burst = 8U;
    spec.led.gapMs = 60001U;
    check(validate(spec) == PatternError::kGapMs);
    spec.led.gapMs = 60000U;
    check(validate(spec) == PatternError::kOk);
    spec.motor = kSteady;
    spec.durationMs = 0U;
    check(validate(spec) == PatternError::kSteadyLimit);
    spec.durationMs = 2001U;
    check(validate(spec) == PatternError::kSteadyLimit);
    spec.durationMs = 2000U;
    check(validate(spec) == PatternError::kOk);
    spec.motor.enabled = false;
    spec.beep = kSteady;
    spec.durationMs = 3001U;
    check(validate(spec) == PatternError::kSteadyLimit);
    spec.durationMs = 3000U;
    check(validate(spec) == PatternError::kOk);
}

/** @brief 核对每路独立计算、自定义描述符副本和输出取与。 */
void checkTracks() noexcept
{
    IndicatorEngine engine;
    engine.configure(kAll);
    PatternSpec spec{.led = kSteady,
                     .motor = {50U, 100U, 0U, 1U, true},
                     .beep = {100U, 50U, 500U, 2U, true},
                     .durationMs = 1900U};
    check(engine.enqueue(kStart, Source::kFenceFirst, spec) == Status::kOk);
    spec = {};
    for (uint32_t t = 0U; t < 2000U; ++t) {
        const auto phase = t % 800U;
        const bool beep = phase < 100U || (phase >= 150U && phase < 250U);
        const bool motor = t % 150U < 50U;
        const Mask expected = t < 1900U ? kLed | (beep ? kBeep : 0U) | (motor ? kMotor : 0U) : 0U;
        check(engine.update(kStart + t).on == expected, t);
    }
    spec = applyMask(*defaultPattern(PatternId::kPrecisionLost), false, true, true);
    check(!spec.led.enabled && !spec.motor.enabled && spec.beep.enabled);
    check(engine.enqueue(kStart + 2000U, Source::kConsole, spec) == Status::kOk);
    check(engine.update(kStart + 2000U).on == kBeep);
}

/** @brief 检查抢占时的关断相位、最新者覆盖，以及结束后按原起点恢复。 */
void checkArbitration() noexcept
{
    IndicatorEngine engine;
    engine.configure(kAll);
    const PatternSpec low{.led = kSteady, .beep = {150U, 50U, 0U, 1U, true}, .priority = 2U};
    const PatternSpec high{
        .beep = {50U, 150U, 0U, 1U, true}, .durationMs = 180U, .priority = kHigh};
    auto newest = high;
    newest.beep = {.enabled = true}; // 高优先级静默仍占据蜂鸣器，LED 独立。
    newest.durationMs = 50U;
    check(engine.enqueue(1000U, Source::kBattery, low) == Status::kOk);
    check(engine.update(1000U).on == (kBeep | kLed));
    check(engine.enqueue(1050U, Source::kFenceFirst, high) == Status::kOk);
    check(engine.update(1050U).on == (kBeep | kLed));
    check(engine.enqueue(1060U, Source::kConsole, newest) == Status::kOk);
    check(engine.update(1060U).on == kLed);
    engine.stop(Source::kConsole);
    check(engine.update(1070U).on == (kBeep | kLed));
    check(engine.update(1100U).on == kLed);
    check(engine.update(1230U).on == (kBeep | kLed));
    check(engine.update(1350U).on == kLed);
    engine.stopAll();
    const auto frame = engine.update(1350U);
    check(frame.on == 0U && frame.nextMs == 0U && engine.snapshot().count == 0U);
}

/** @brief 核对有界请求数量、同源替换、无引脚板和非法请求不覆盖旧请求。 */
void checkCapacity() noexcept
{
    IndicatorEngine engine;
    const PatternSpec steady{.led = kSteady};
    check(engine.enqueue(0U, Source::kBattery, steady) == Status::kOk);
    check(engine.update(0U).nextMs == 0U && engine.snapshot().count == 0U);
    engine.configure(kLed);
    for (size_t i = 0U; i < kMaxRequests; ++i) {
        // 小于 6 的索引可转换为 uint16_t 来源编号。
        check(engine.enqueue(0U, static_cast<Source>(i), steady) == Status::kOk);
    }
    check(engine.enqueue(1U, Source::kFenceFirst, steady) == Status::kNoSpace);
    check(engine.snapshot().count == kMaxRequests && engine.snapshot().rejected == 1U);
    check(engine.enqueue(1U, Source::kBoot, steady) == Status::kOk);
    check(engine.snapshot().requests.back().source == Source::kBoot);
    PatternSpec invalid = steady;
    invalid.led.onMs = 1U;
    check(engine.enqueue(2U, Source::kBoot, invalid) == Status::kInvalidArg);
    check(engine.snapshot().requests.back().source == Source::kBoot);
    check(engine.enqueue(2U, Source::kBoot, applyMask(steady, false, true, true)) == Status::kOk);
    check(engine.enqueue(3U, Source::kFenceFirst, steady) == Status::kOk);
}

/** @brief 核对延时上限按实际连续导通跟踪，且关断窗口不能被新请求覆盖。 */
void checkCaps() noexcept
{
    IndicatorEngine engine;
    engine.configure(kAll);
    const TrackSpec longOn{5000U, 50U, 0U, 1U, true};
    const PatternSpec spec{.led = kSteady, .motor = longOn, .beep = longOn};
    check(engine.enqueue(kStart, Source::kConsole, spec) == Status::kOk);
    check(engine.update(kStart).on == kAll);
    check(engine.update(2999U).on == kAll);
    check(engine.enqueue(2999U, Source::kConsole, spec) == Status::kOk);
    check(engine.update(3000U).on == (kLed | kBeep));
    check(engine.update(3099U).on == (kLed | kBeep));
    check(engine.update(3100U).on == kAll);
    check(engine.update(4000U).on == (kLed | kMotor));
    check(engine.snapshot().capHits == 2U);
    check(engine.update(4100U).on == kAll);
    engine.stopAll();
    check(engine.update(4100U).on == 0U);
}

/** @brief 验证链路选择、共用失联窗口、时钟回绕及恢复。 @note 主机单线程。 */
void checkNetwork()
{
    using namespace app::oled;
    AlarmCoordinator alarms;
    AlarmInputs in{.normalBoot = true, .netAvailable = true, .netEnabled = true};
    app::store::NetLostConfig cfg{true, 10U, false, 7U};
    const auto step = [&](uint32_t now) { return alarms.update(in, cfg, {}, now); };
    check(!step(UINT32_MAX - 999U).wake && !step(8999U).wake);
    const auto first = step(9000U);
    check(first.wake && first.business == alarmBit(AlarmKind::kNetwork));
    check(!step(9001U).wake);
    in.pdpUp = true;
    const auto clear = step(9002U);
    check(clear.wake && !clear.business && clear.display.sequence == first.display.sequence);
    in.ntripEnabled = true;
    check(!step(10000U).wake);
    in.ntripUp = true;
    in.mqttEnabled = true;
    check(!step(19999U).wake && step(20000U).business != 0U);
    cfg.monitorMask = 2U;
    check(!step(20001U).business);
    in.ntripUp = false;
    check(!step(21000U).business);
    in.netEnabled = false;
    check(!step(31000U).business);
    in.netEnabled = true;
    check(!step(41000U).business && step(51000U).business != 0U);
    cfg.enable = false;
    check(!step(51001U).business);
    cfg.enable = true;
    in.netAvailable = false;
    check(!step(62000U).business && !step(73000U).business);
}

/** @brief 验证低电迟滞、失锁延迟、确认后不重弹和测试覆盖。 @note 主机单线程。 */
void checkBatches()
{
    using namespace app::oled;
    using enum AlarmKind;
    AlarmCoordinator alarms;
    AlarmInputs in{.normalBoot = true, .batteryPct = 9U, .hasEnabledFence = true};
    AlarmSnapshot test{};
    const auto step = [&](uint32_t now) { return alarms.update(in, {}, test, now); };
    check(!step(0U).wake && !step(6000U).wake);
    in.usbKnown = true;
    in.fixValid = true;
    check(step(6100U).business == alarmBit(kLowBattery));
    in.batteryPct = 11U;
    in.fixValid = false;
    check(!step(6200U).wake && !step(11199U).wake);
    check(highestAlarm(step(11200U).business) == kPrecisionLost);
    in.hasEnabledFence = false;
    check(step(11300U).business == alarmBit(kLowBattery));
    in.batteryPct = 12U;
    check(!step(11400U).business);
    in.batteryPct = 9U;
    check(step(11500U).wake);
    in.usbPresent = true;
    check(!step(11600U).business);
    test = {.sequence = 1U, .pending = alarmBit(kNetwork)};
    check(step(11700U).display.pending == test.pending && !step(11800U).wake);
    in.fence.pending = alarmBit(kFenceExit);
    in.fence.fenceExitName[0] = 'A';
    const auto leave = step(11900U);
    check(leave.display.pending == in.fence.pending && leave.display.fenceExitName[0] == 'A');
    in.fence.fenceExitName[0] = 'B';
    check(step(12000U).display.sequence == leave.display.sequence + 1U);
    check(!step(12100U).wake);
    in.fence.pending |= alarmBit(kFenceEnter);
    in.fence.fenceEnterName[0] = 'C';
    const auto enter = step(12200U);
    check(highestAlarm(enter.business) == kFenceEnter && enter.display.fenceEnterName[0] == 'C');
    ++test.sequence;
    check(step(12300U).display.pending == test.pending);
    test = {.sequence = 3U};
    check(step(12400U).display.pending == in.fence.pending);
    in.recoveryMode = true;
    check(!step(12500U).business);
    in.recoveryMode = false;
    in.normalBoot = false;
    check(!step(12600U).business);
    in.normalBoot = true;
    in.shutdown = true;
    check(!step(12700U).business);
}

} // namespace

/**
 * @brief 执行所有指示引擎回归检查
 * @retval 0 全部通过
 * @note 单线程主机测试入口，非 ISR。
 */
int main()
{
    checkDefaults();
    checkNetwork();
    checkBatches();
    checkValidation();
    checkTracks();
    checkArbitration();
    checkCapacity();
    checkCaps();
    return 0;
}
