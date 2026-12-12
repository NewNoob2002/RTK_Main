// 将指示输出引擎接到板级 GPIO 和单个 ESP_TIMER_TASK 单次定时器。
// 启动初始化后由生产者任务及定时任务共享短临界区；panic 路径只写 GPIO，不取锁。
// 堆档位：启动期一次性；仅 esp_timer_create 建立一个定时器，失败不启用指示输出。
#include "modules/indicator/IndicatorModule.hpp"

#include <algorithm>
#include <limits>

#include "driver/gpio.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "AppContext.hpp"
#include "board/BoardProfile.hpp"
#include "board/PowerLogic.hpp"
#include "fw/Log.hpp"
#include "fw/Module.hpp"
#include "modules/indicator/IndicatorEngine.hpp"
#include "rtos/CriticalSection.hpp"
#include "rtos/EspStatus.hpp"

namespace app::indicator {
namespace {

constexpr uint64_t kUsPerMs = 1000U;
constexpr std::array kPins{&board::Profile::led, &board::Profile::motor, &board::Profile::beeper};

struct Driver {
    IndicatorEngine engine{};
    portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
    esp_timer_handle_t timer = nullptr;
    const board::Profile *profile = nullptr;
    uint64_t alarmUs = 0U;
    uint32_t maxLateUs = 0U;
    Mask applied = 0U;
    bool ready = false;
    bool inhibited = false;
    bool fault = false;
};

constinit Driver s_driver{};
static_assert(sizeof(Driver) <= 512U);

/**
 * @brief 读取单调微秒时钟
 * @retval 自定时器启动以来的微秒数
 */
uint64_t clockUs() noexcept
{
    // esp_timer_get_time 返回非负的启动后时长，可转为同宽无符号类型。
    return static_cast<uint64_t>(esp_timer_get_time());
}

/**
 * @brief 应用指定输出的逻辑电平，任一路失败时仍尝试其余输出
 * @param changed: 需要写入的通道位
 * @param on: 应当导通的通道位
 * @retval true 所有受影响的 GPIO 写入成功或缺席
 * @retval false 至少一个 GPIO 写入失败
 * @note 任务调用须持锁；panic 已停另一核，可直接写 GPIO。
 */
[[nodiscard]] bool writeLevels(Mask changed, Mask on) noexcept
{
    if (s_driver.profile == nullptr) {
        return true;
    }
    bool ok = true;
    for (size_t i = 0U; i < kOutputs.size(); ++i) {
        const auto &pin = s_driver.profile->*kPins[i];
        const Mask mask = bit(kOutputs[i]);
        if (pin.gpio >= 0 && (changed & mask) != 0U) {
            const bool high = ((on & mask) != 0U) == pin.activeHigh;
            // 板表有效引脚已由启动代码配置为输出，可转到 IDF 枚举。
            const auto gpio = static_cast<gpio_num_t>(pin.gpio);
            ok = fw::isOk(rtos::fromEspErr(gpio_set_level(gpio, high ? 1U : 0U))) && ok;
        }
    }
    return ok;
}

/**
 * @brief 尝试将所有 GPIO 写为安全态
 * @note 任务调用须持锁；panic 已停另一核，可直接写 GPIO。
 */
void forceOff() noexcept
{
    if (writeLevels(kAll, 0U)) {
        s_driver.applied = 0U;
    }
}

/**
 * @brief 用引擎给出的绝对截止时刻更新唯一的单次定时器
 * @param deadlineUs: 下次截止时刻（µs），0 表示取消
 * @retval true 已取消或成功安排单次触发
 * @retval false 定时器故障
 * @note 持有指示临界区；IDF start/stop 只取内部自旋锁，释放后才调用回调。
 */
[[nodiscard]] bool arm(uint64_t deadlineUs) noexcept
{
    if (deadlineUs == s_driver.alarmUs) {
        return true;
    }
    const auto stopped = rtos::fromEspErr(esp_timer_stop(s_driver.timer));
    if (stopped != fw::Status::kOk && stopped != fw::Status::kInvalidState) {
        return false;
    }
    s_driver.alarmUs = deadlineUs;
    if (deadlineUs == 0U) {
        return true;
    }
    const uint64_t nowUs = clockUs();
    const uint64_t delayUs = deadlineUs > nowUs ? deadlineUs - nowUs : 1U;
    return fw::isOk(rtos::fromEspErr(esp_timer_start_once(s_driver.timer, delayUs)));
}

/**
 * @brief 刷新三路 GPIO 与定时器，失败时清空请求并尝试关断三路
 * @param nowUs: 当前单调微秒时间
 * @retval kOk 输出和定时器已同步
 * @retval kIoError 驱动进入故障态，直到重启
 * @note 仅持有指示临界区时调用，回调和实时任务均不打印日志。
 */
[[nodiscard]] fw::Status refresh(uint64_t nowUs) noexcept
{
    if (s_driver.timer == nullptr) {
        return fw::Status::kOk;
    }
    if (s_driver.fault) {
        return fw::Status::kIoError;
    }
    const Frame frame = s_driver.engine.update(nowUs / kUsPerMs);
    // 先保证下一次可被唤醒，再允许点亮新输出。
    if (arm(frame.nextMs * kUsPerMs) && writeLevels(s_driver.applied ^ frame.on, frame.on)) {
        s_driver.applied = frame.on;
        return fw::Status::kOk;
    }
    s_driver.fault = true;
    s_driver.engine.stopAll();
    forceOff();
    return fw::Status::kIoError;
}

/**
 * @brief 单次定时到期后按单调时间更新输出并安排下一边沿
 * @note 仅 ESP_TIMER_TASK 调用；无阻塞、无日志、无分配。
 */
void timerExpired(void * /*arg*/) noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    const uint64_t nowUs = clockUs();
    const uint64_t alarmUs = s_driver.alarmUs;
    if (alarmUs == 0U || nowUs < alarmUs) {
        return; // 已在派发中的旧回调可能遇到另一任务刚取消或重排的定时器。
    }
    // 限幅后窄化安全；只记录当前有效截止时刻的派发迟到量。
    const auto lateUs = static_cast<uint32_t>(
        std::min<uint64_t>(nowUs - alarmUs, std::numeric_limits<uint32_t>::max()));
    s_driver.maxLateUs = std::max(s_driver.maxLateUs, lateUs);
    // 可能是旧回调恰好赶上新截止，保留 alarmUs 让 arm 原子取消仍挂起的定时器。
    static_cast<void>(refresh(nowUs)); // refresh 已锁存故障并尝试关断。
}

/**
 * @brief 校验、入队并同步当前输出
 * @param source: 请求来源
 * @param spec: 节奏描述符
 * @param label: 用于状态显示的名称编号
 * @retval kOk 已接受或无可用引脚
 * @retval kInvalidArg 描述符非法
 * @retval kNoSpace 请求表满
 * @retval kIoError 定时器或 GPIO 失效
 * @note 调用方持有指示临界区，活动请求表就是有界邮箱。
 */
[[nodiscard]] fw::Status submit(Source source, const PatternSpec &spec, PatternId label) noexcept
{
    if (s_driver.fault) {
        return fw::Status::kIoError;
    }
    const uint64_t nowUs = clockUs();
    const auto queued = s_driver.engine.enqueue(nowUs / kUsPerMs, source, spec, label);
    const auto io = refresh(nowUs);
    return fw::isOk(io) ? queued : io;
}

/**
 * @brief 检查运行状态后提交播放
 * @param source: 请求来源
 * @param spec: 节奏描述符
 * @param label: 用于状态显示的名称编号
 * @retval kOk 已接受或无可用引脚
 * @retval kInvalidState 未初始化或已进入关机
 * @retval kInvalidArg 描述符非法
 * @retval kNoSpace 请求表满
 * @retval kIoError 定时器或 GPIO 失效
 * @note 任意任务可调用，非 ISR，不阻塞。
 */
[[nodiscard]] fw::Status request(Source source, const PatternSpec &spec, PatternId label) noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    if (!s_driver.ready || s_driver.inhibited) {
        return fw::Status::kInvalidState;
    }
    return submit(source, spec, label);
}

} // namespace

fw::Status play(Source source, PatternId pattern, Mask mask) noexcept
{
    const auto *spec = defaultPattern(pattern);
    if (spec == nullptr || (mask & ~kAll) != 0U) {
        return fw::Status::kInvalidArg;
    }
    return request(source,
                   applyMask(*spec, (mask & bit(Output::kLed)) != 0U,
                             (mask & bit(Output::kBeep)) != 0U, (mask & bit(Output::kMotor)) != 0U),
                   pattern);
}

fw::Status play(Source source, const PatternSpec &pattern) noexcept
{
    return request(source, pattern, PatternId::kCustom);
}

fw::Status test(Mask mask, uint32_t ms) noexcept
{
    if (ms == 0U || ms > kMaxDurationMs) {
        return fw::Status::kInvalidArg;
    }
    for (size_t i = 0U; i < kOutputs.size(); ++i) {
        if (bit(kOutputs[i]) == mask) {
            const uint32_t capMs = kOnLimitMs[i];
            PatternSpec spec{.durationMs = capMs == 0U ? ms : std::min(ms, capMs),
                             .priority = kDiagnosticPriority};
            spec.*kTracks[i] = {.onMs = kMinPulseMs, .enabled = true};
            return request(Source::kConsole, spec, PatternId::kTest);
        }
    }
    return fw::Status::kInvalidArg;
}

void stop(Source source) noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    s_driver.engine.stop(source);
    static_cast<void>(refresh(clockUs())); // refresh 已锁存故障并尝试关断。
}

void stopAll() noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    s_driver.engine.stopAll();
    static_cast<void>(refresh(clockUs())); // refresh 已锁存故障并尝试关断。
}

Snapshot snapshot() noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    auto result = s_driver.engine.snapshot();
    result.on = s_driver.applied;
    result.maxTimerLateUs = s_driver.maxLateUs;
    result.fault = s_driver.fault;
    return result;
}

void playBootCue() noexcept
{
    const auto status = play(Source::kBoot, PatternId::kBoot);
    if (!fw::isOk(status)) {
        FW_LOGW(fw::TraceCat::kSys, "<ind> Boot cue failed (%s).", fw::toString(status));
    }
}

void beginShutdown() noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    if (!s_driver.ready || s_driver.inhibited) {
        return;
    }
    s_driver.inhibited = true;
    // 清掉告警但保留物理导通历史，避免把正在响的蜂鸣器当成一次新导通。
    s_driver.engine.clearRequests();
    auto spec = *defaultPattern(PatternId::kShutdown);
    spec.durationMs = std::min(spec.durationMs, board::kShutdownFinalVisibleMs);
    const auto status = submit(Source::kShutdown, spec, PatternId::kShutdown);
    if (!fw::isOk(status)) {
        // 内置节奏与掩码恒合法，清空后必有空位；故障由 refresh 记录。
        s_driver.fault = true;
    }
}

void quiesce() noexcept
{
    const rtos::CriticalSection guard{s_driver.lock};
    s_driver.inhibited = true;
    s_driver.engine.stopAll();
    if (s_driver.fault) {
        forceOff();
    } else {
        static_cast<void>(refresh(clockUs())); // refresh 已锁存故障并尝试关断。
    }
}

} // namespace app::indicator

namespace app {

// makeOps 会静默忽略签名不匹配的可选轮询钩子。
static_assert(fw::makeOps<IndicatorModule>().poll != nullptr);

namespace {
/** @brief 独立读取 4G NTRIP 启用位，避免与大配置快照同帧驻留 kLink 栈。 @param data: 数据中心。 @retval true 已启用。 @note 仅 kLink。 */
[[gnu::noinline]] bool readNtripEnabled(const data::DataCenter &data) noexcept
{
    return data.ntripConfig.read().enable;
}

/** @brief 独立读取 MQTT 启用位，避免 262 B 配置快照与其余快照叠加占栈。 @param data: 数据中心。 @retval true 已启用。 @note 仅 kLink。 */
[[gnu::noinline]] bool readMqttEnabled(const data::DataCenter &data) noexcept
{
    return data.mqttConfig.read().enable;
}

/** @brief 独立读取蜂窝板型支持与使能标志。 @param data: 数据中心。 @param[out] available: 支持蜂窝。 @param[out] enabled: 已启用。 @note 仅 kLink。 */
[[gnu::noinline]] void readNetFlags(const data::DataCenter &data, bool &available,
                                    bool &enabled) noexcept
{
    const auto net = data.netConfig.read();
    available = net.available;
    enabled = net.enable;
}

/** @brief 取 kLink 当前围栏赢家及启用状态。 @param module: 围栏模块。 @param[out] in: 本拍输入。 @note 只读内存短索引。 */
void sampleFences(const FenceModule &module, indicator::AlarmInputs &in) noexcept
{
    const auto &store = module.store();
    if (!store.readable()) {
        return;
    }
    const auto &list = store.list();
    in.hasEnabledFence = std::any_of(list.begin(), list.end(),
                                     [](const auto &entry) { return (entry.flags & 1U) != 0U; });
    const auto slot = module.status().alarmSlot;
    if (slot >= list.size() || (list[slot].flags & 1U) == 0U) {
        return;
    }
    const auto &entry = list[slot];
    const bool enter = (entry.type >> fence::kNibbleBits) == fence::kWarnEnter;
    auto &name = enter ? in.fence.fenceEnterName : in.fence.fenceExitName;
    static_assert(fence::kNameBytes < oled::AlarmSnapshot::kFenceNameBytes);
    for (size_t i = 0U; i < entry.name.size() && entry.name[i] != '\0'; ++i) {
        const char ch = entry.name[i];
        name[i] = (ch >= ' ' && ch <= '~') ? ch : '?';
    }
    in.fence.pending = alarmBit(enter ? oled::AlarmKind::kFenceEnter : oled::AlarmKind::kFenceExit);
}

/** @brief 读取供电、链路及定位快照。 @param app: 应用上下文。 @param nowMs: 单调毫秒。 @retval 本拍输入。 @note 仅 kLink。 */
indicator::AlarmInputs sampleAlarms(const AppContext &app, [[maybe_unused]] uint32_t nowMs) noexcept
{
    const auto &data = app.data;
    const auto power = data.powerStatus.read();
    bool netAvailable = false;
    bool netEnabled = false;
    readNetFlags(data, netAvailable, netEnabled);
    const auto state = data.ntripStatus.read().state;
    indicator::AlarmInputs in{
        .normalBoot = app.bootMode == board::BootMode::kNormal,
        .recoveryMode = app.recoveryMode,
        .shutdown = power.shutdownStage != board::ShutdownStage::kIdle,
        .netAvailable = netAvailable && app.net.present(),
        .netEnabled = netEnabled,
        .pdpUp = data.netStatus.read().pdpUp,
        .ntripEnabled = readNtripEnabled(data),
        .ntripUp = state == cellular::NtripState::kStreaming ||
                   state == cellular::NtripState::kFetchingTable,
        .mqttEnabled = readMqttEnabled(data),
        .mqttUp = data.mqttStatus.read().state == mqtt::State::kOnline,
        .usbKnown = power.usbKnown,
        .usbPresent = power.usbPresent,
        .batteryPct = power.batteryPct,
    };
#if RTK_GNSS_ENABLED
    const auto fix = data.gnssFix.read().fix;
    // 与围栏定位过期窗口一致；有符号差避免 kIo 新于 nowMs 时无符号下溢。
    constexpr uint32_t kFixExpiryMs = 2000U;
    const int32_t ageMs = static_cast<int32_t>(nowMs - fix.updateMs);
    in.fixValid = fix.valid && fix.quality != gnss::FixQuality::kInvalid &&
                  fix.quality != gnss::FixQuality::kUnknown &&
                  ageMs <= static_cast<int32_t>(kFixExpiryMs); // kFixExpiryMs=2000，无损转 int32。
#endif
    sampleFences(app.fence, in);
    return in;
}
} // namespace

bool IndicatorModule::poll(uint32_t nowMs) noexcept
{
    using namespace indicator;
    auto &data = context_->data;
    const auto cfg = data.netLostConfig.read();
    const auto out =
        alarms_.update(sampleAlarms(*context_, nowMs), cfg, data.oledTestAlarm.read(), nowMs);
    if (out.wake) {
        data.oledAlarm.write(out.display);
        data.uiEvents.notifyWake();
    }
    struct Cue {
        oled::AlarmKind kind;
        Source source;
        PatternId pattern;
    };
    constexpr std::array kCues{
        Cue{oled::AlarmKind::kPrecisionLost, Source::kPrecision, PatternId::kPrecisionLost},
        Cue{oled::AlarmKind::kLowBattery, Source::kBattery, PatternId::kLowBattery},
        Cue{oled::AlarmKind::kNetwork, Source::kNetLost, PatternId::kNetLost}};
    for (const auto &cue : kCues) {
        const unsigned flag = alarmBit(cue.kind);
        const bool playing = (playing_ & flag) != 0U;
        const bool network = cue.source == Source::kNetLost;
        if ((out.business & flag) == 0U) {
            if (playing) {
                stop(cue.source);
                playing_ &= ~flag;
            }
        } else if (!playing || (network && networkBeep_ != cfg.beep)) {
            const auto mask = network && !cfg.beep ? bit(Output::kLed) : kAll;
            if (fw::isOk(play(cue.source, cue.pattern, mask))) {
                playing_ |= flag;
                if (network) {
                    networkBeep_ = cfg.beep;
                }
            }
        }
    }
    return false;
}

fw::Result IndicatorModule::init() noexcept
{
    using namespace indicator;
    // 此时模块尚未对生产者开放；先登记引脚供 panic 路径使用。
    if (context_ == nullptr) {
        return fw::Result::kInvalidState;
    }
    s_driver.profile = context_->boardProfile;
    Mask available = 0U;
    if (s_driver.profile != nullptr) {
        for (size_t i = 0U; i < kPins.size(); ++i) {
            if ((s_driver.profile->*kPins[i]).gpio >= 0) {
                available |= bit(kOutputs[i]);
            }
        }
    }
    if (available != 0U) {
        const esp_timer_create_args_t args{
            .callback = &timerExpired,
            .arg = nullptr,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "ind",
            .skip_unhandled_events = false,
        };
        const auto status = rtos::fromEspErr(esp_timer_create(&args, &s_driver.timer));
        if (!fw::isOk(status)) {
            FW_LOGE(fw::TraceCat::kSys, "<ind> Timer creation failed (%s).", fw::toString(status));
            return status == fw::Status::kNoSpace ? fw::Result::kNoSpace : fw::Result::kIoError;
        }
    }
    s_driver.engine.configure(available);
    s_driver.ready = true;
    return fw::Result::kOk;
}

} // namespace app

// GNU ld 包装 IDF 的入口。ESP32 panic 端口已重新启用 flash cache，且已停住另一核心。
// 若选择将 SDK panic 放入 IRAM，不能从这里依赖 flash，须重新审查该接缝。
#if defined(CONFIG_ESP_PANIC_HANDLER_IRAM)
#error "Indicator panic hook requires the ESP32 flash panic configuration"
#endif
extern "C" void realPanicHandler(panic_info_t *info) noexcept asm("__real_esp_panic_handler");
extern "C" [[noreturn]] void realRestart() noexcept asm("__real_esp_restart");
extern "C" void indicatorPanicHook(panic_info_t *info) noexcept asm("__wrap_esp_panic_handler");
extern "C" [[noreturn]] void indicatorRestartHook() noexcept asm("__wrap_esp_restart");

/**
 * @brief 在 IDF 打印 panic 或复位前关断指示输出
 * @param info: IDF 填好的 panic 上下文
 * @note panic 上下文，禁止取锁、调用 RTOS 或记录日志。
 */
extern "C" void indicatorPanicHook(panic_info_t *info) noexcept
{
    app::indicator::s_driver.fault = true;
    app::indicator::forceOff();
    realPanicHandler(info);
}

/** @brief 在正常重启（含 OTA）开始时停止指示输出，非 ISR。 */
extern "C" [[noreturn]] void indicatorRestartHook() noexcept
{
    app::indicator::quiesce();
    realRestart();
}
