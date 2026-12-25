// 真实组合根、LinkService/解析器与 SppTransport 的 host 回归；仅替换 IDF/存储/字节传输边界。
// 虚拟时钟验证非阻塞提交与 RX 预算；驱动事件/并发在 t13 检查真实实现。
#include "core/AlarmExtV2.hpp"
#include <algorithm>
#include <bit>
#include <utility>
#include <charconv>
#include <chrono>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <semaphore>
#include "support/ConsoleSupport.hpp"

extern "C" {
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
}

#include "AppTestAdapter.hpp"
#include "CaFixtures.hpp"
#include "NvsPowerLossFuzzer.hpp"
#include "driver/uart.h"
#include "app/BootFaults.hpp"
#include "app/BootGuard.hpp"
#include "board/PinOverrideStore.hpp"
#include "app/HardwareStatus.hpp"
#include "app/PowerRequests.hpp"
#include "app/SettingsBackend.hpp"
#include "PhoneCompatService.hpp"
#include "board/BatteryAdc.hpp"
#include "BareBoard.hpp"
#include "board/BoardProfile.hpp"
#include "board/BoardStartup.hpp"
#include "board/Charger.hpp"
#include "driver/gpio.h"
#include "def/GnssSubDef.hpp"
#include "def/SpeakerStatus.hpp"
#include "modules/ca/CaPhone.hpp"
#include "modules/ca/CaStore.hpp"
#include "proto/Bytes.hpp"
#include "modules/debug/TraceText.hpp"
#include "modules/debug/DebugKeys.hpp"
#include "modules/gnss/RtcmPipe.hpp"
#include "modules/net/NetLog.hpp"
#include "modules/net/MqttCfg.hpp"
#include "modules/net/MqttProto.hpp"
#include "modules/net/NetStore.hpp"
#include "modules/net/StagedApply.hpp"
#include "web_proto/Writer.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "modules/storage/CfgRecords.hpp"
#include "modules/storage/StoreCatalog.hpp"
#include "cli/Out.hpp"
#include "fw/Log.hpp"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "SppServerPairing.h"
#include "modules/storage/StoreWriteGate.hpp"
#include "modules/system/FactoryReset.hpp"
#include "modules/system/SystemModule.hpp"

#include "modules/indicator/IndicatorModule.hpp"

namespace app::indicator {
/** @brief 控制台联测不驱动物理指示器。 @retval 未支持。 */
fw::Status play(Source, PatternId, Mask) noexcept
{
    return fw::Status::kNotSupported;
}
/** @brief 主机不播放自定义节奏。 @retval 未支持。 */
fw::Status play(Source, const PatternSpec &) noexcept
{
    return fw::Status::kNotSupported;
}
/** @brief 主机无输出。 */
void stopAll() noexcept {}
/** @brief 读取空快照。 @retval 默认状态。 */
Snapshot snapshot() noexcept
{
    return {};
}
/** @brief 主机不测试 GPIO。 @retval 未支持。 */
fw::Status test(Mask, uint32_t) noexcept
{
    return fw::Status::kNotSupported;
}
} // namespace app::indicator

namespace app {
constinit bool s_factory_unlocked = false;
/** @brief 模拟工厂命令状态。 @retval 当前解锁状态。 */
bool factoryUnlocked() noexcept
{
    return s_factory_unlocked;
}
} // namespace app

// 测试向量、故障注入时刻与协议原始数值直接对照断言；不用于产品逻辑。
namespace {
std::atomic<uint32_t> s_clock{100U};
thread_local const std::chrono::steady_clock::time_point *s_wall_clock_start = nullptr;

struct PowerWaitClock {
    uint32_t firstGapMs = 0U;
    unsigned waits = 0U;
};
thread_local PowerWaitClock *s_power_wait_clock = nullptr;

struct UartWaitProbe {
    pthread_cond_t *cond;
    std::binary_semaphore entered{0};
};
thread_local UartWaitProbe *s_uart_wait_probe = nullptr;

uint32_t s_write_delay = 0U;
std::array<size_t, 2> s_tx_used{};
std::array<bool, 2> s_tx_reserved{};
bool s_tx_hold = false;
uint32_t s_tx_serial = 0;
uint32_t s_tx_cancels = 0;
size_t s_write_calls = 0U;
std::array<uint32_t, 64> s_write_handles{};
std::array<uint32_t, 64> s_write_timeouts{};
std::array<std::array<uint8_t, proto::kMaxFrame>, 64> s_write_bytes{};
std::array<size_t, 64> s_write_sizes{};
std::array<size_t, 64> s_store_at_write{};
size_t s_store_calls = 0U;
esp_err_t s_store_result = ESP_OK;
esp_err_t s_nvs_init_result = ESP_OK;
unsigned s_nvs_init_calls = 0U;
unsigned s_user_erases = 0U;
unsigned s_factory_erases = 0U;
std::atomic<unsigned> s_restarts{0U};
esp_err_t s_erase_result = ESP_OK;
std::array<uint8_t, core::kAddrLen> s_bt_mac{0x10U, 0x20U, 0x30U, 0x40U, 0xB5U, 0xF2U};
esp_err_t s_bt_mac_result = ESP_OK;
esp_err_t s_spp_init_result = ESP_OK;
unsigned s_spp_init_calls = 0U;
std::array<char, app::kDeviceNameBuf> s_spp_init_name{};
spp_server_pair_query_t s_pair_query = nullptr;
size_t s_saved_count = 0U;
app::WhitelistRaw s_saved{};
std::array<std::array<uint8_t, 4096>, 2> s_input{};
std::array<size_t, 2> s_input_size{};
std::array<size_t, 2> s_input_offset{};
std::array<spp_server_evt_t, 32> s_events{};
size_t s_event_size = 0U;
size_t s_event_offset = 0U;
uint32_t s_read_delay = 0U;
uint32_t s_poll_wait = 0U;
spp_server_rx_wake_fn s_rx_wake_fn = nullptr;
void *s_rx_wake_ctx = nullptr;
uint32_t s_rx_wake_calls = 0U;
StaticTask_t s_host_task{};
bool s_use_host_task = false;
std::array<int, 40U> s_gpioLevels{};
unsigned s_gpio4Presses = 0U;
bool s_chargerBusy = false;
bool s_chargerReadFails = false;
bool s_chargerReady = true;
bool s_usbGpioConfigFails = false;
fw::Status s_safeOutputsStatus = fw::Status::kOk;
bool s_batteryReadFails = false;
uint32_t s_batteryMv = 0U;
uint64_t s_gpioPullUps = 0U; // 当前开启内部上拉的输入脚
uint8_t s_chargerReg = app::board::kSgmReg08PgBit;
unsigned s_chargerReads = 0U;
esp_err_t s_scanResult = ESP_OK;
bool s_scanModePaused = false;
unsigned s_scanCalls = 0U;
void (*s_consoleDelay)() noexcept = nullptr;
unsigned s_disconnectCalls = 0U;
int s_failures = 0;
constexpr core::BtAddr kPhone{{1, 2, 3, 4, 5, 6}};
constexpr core::BtAddr kAlarm{{7, 8, 9, 10, 11, 12}};
constexpr core::BtAddr kOtherAlarm{{13, 14, 15, 16, 17, 18}};
void check(bool value, const char *expression, int line)
{
    if (!value) {
        std::array<char, 16> text{};
        const auto converted = std::to_chars(text.data(), &text.back(), line);
        *converted.ptr = '\0';
        std::fputs("FAIL ", stderr);
        std::fputs(text.data(), stderr);
        std::fputs(": ", stderr);
        std::fputs(expression, stderr);
        std::fputc('\n', stderr);
        ++s_failures;
    }
}
#define CHECK(value) check((value), #value, __LINE__)

void setup(std::span<const core::BtAddr> whitelist = {},
           core::Policy policy = core::Policy::kConcurrent)
{
    using namespace app;
    appContext().data.init();
    LinkStatus link{};
    link.policy = policy;
    link.whitelistCount = whitelist.size();
    std::copy(whitelist.begin(), whitelist.end(), link.whitelist.begin());
    appContext().data.linkStatus.write(link);
    SystemStatus system{};
    system.btReady = true;
    appContext().data.systemStatus.write(system);
    CHECK(appContext().bt_link.init() == fw::Result::kOk);
    CHECK(s_command_queue.init() == fw::Status::kOk);
    CHECK(s_result_queue.init() == fw::Status::kOk);
}

void event(spp_server_evt_type_t type, uint32_t handle, const core::BtAddr &addr = {})
{
    spp_server_evt_t evt{};
    evt.type = type;
    evt.handle = handle;
    for (size_t idx = 0U; idx < addr.bytes.size(); ++idx) {
        evt.addr[idx] = addr.bytes[idx];
    }
    s_events[s_event_size++] = evt;
}

void open(uint32_t handle, const core::BtAddr &addr)
{
    spp_server_evt_t evt{};
    evt.type = SPP_SERVER_EVT_OPEN;
    evt.handle = handle;
    for (size_t idx = 0U; idx < addr.bytes.size(); ++idx) {
        evt.addr[idx] = addr.bytes[idx];
    }
    app::handleEvent(evt, s_clock);
}

void append(size_t session, uint16_t msg, uint8_t sender, uint8_t type,
            std::span<const uint8_t> payload = {})
{
    size_t count = 0U;
    auto &bytes = s_input[session];
    CHECK(proto::buildFrame(std::span<uint8_t>{bytes}.subspan(s_input_size[session]), msg, sender,
                            type, payload, count) == fw::Status::kOk);
    s_input_size[session] += count;
}

void dirty(size_t session)
{
    spp_server_evt_t evt{};
    evt.type = SPP_SERVER_EVT_DATA;
    evt.handle = session + 1U;
    app::handleEvent(evt, s_clock);
}

void saveRecovery()
{
    using namespace app;
    const std::array whitelist{kAlarm};
    setup(whitelist);
    open(1U, kPhone);
    const std::array<uint8_t, 1> clear{0};
    append(0U, 0x44, 0, proto::msg_type::kSet, clear);
    dirty(0U);
    s_store_result = ESP_FAIL;
    uint32_t tick = s_clock;
    link_round(tick);
    CHECK(s_write_calls == 1U); // RAM 接受 ACK 仍先于 app 保存。
    CHECK(s_store_calls == 0U && s_whitelist_pending);
    CHECK(s_link_manager.whitelist().empty());
    CHECK(s_snapshot.whitelistPending && s_snapshot.whitelistError == ESP_OK);
    s_clock += 499U;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == 0U);
    ++s_clock;
    persistWhitelist(s_clock);
    publish_snapshot(s_clock);
    CHECK(s_store_calls == 1U && s_snapshot.whitelistError == ESP_FAIL);
    s_store_result = ESP_OK;
    s_clock = s_whitelist_attempt_ms + 999U;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == 1U && s_whitelist_pending);
    ++s_clock;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == 2U && !s_whitelist_pending && s_saved_count == 0U);

    // 配对升级本身触发 dirty，第一次落盘失败仍保留，重试不需要新 dirty。
    s_link_manager.pairOpen(s_clock);
    open(2U, kAlarm);
    const std::array<uint8_t, 8> hello{1, 0, 80, 0, 0, 0, 0, 0};
    append(1U, core::kHelloMsgId, proto::sender::kAlarm, proto::msg_type::kPush, hello);
    dirty(1U);
    drainRx(s_clock);
    collectWhitelistDirty();
    CHECK(s_link_manager.whitelist().size() == 1U && s_whitelist_pending);
    s_store_result = ESP_FAIL;
    s_clock += 500U;
    persistWhitelist(s_clock);
    const size_t before = s_store_calls;
    CHECK(s_whitelist_pending);
    s_clock = s_whitelist_attempt_ms + 999U;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == before);
    s_store_result = ESP_OK;
    ++s_clock;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == before + 1U && !s_whitelist_pending);
    CHECK(s_saved_count == 1U && s_saved[0] == kAlarm.bytes);

    // 控制台清空走相同 pending，失败仍返回 StoreError；之后覆盖落盘为空表。
    Command command{};
    command.id = CommandId::kWhitelistClear;
    command.seq = 7U;
    CHECK(s_command_queue.send(command, 0U));
    s_store_result = ESP_FAIL;
    process_commands(s_clock);
    CommandResult result{};
    CHECK(s_result_queue.receive(result, 0U));
    CHECK(result.seq == 7U && result.status == CommandStatus::kStoreError);
    CHECK(s_whitelist_pending && s_link_manager.whitelist().empty());
    s_clock += kWhitelistRetryMs;
    s_store_result = ESP_OK;
    persistWhitelist(s_clock);
    CHECK(!s_whitelist_pending && s_saved_count == 0U);
    publish_snapshot(s_clock);
    CHECK(!s_snapshot.whitelistPending && s_snapshot.whitelistError == ESP_OK);
    CHECK(s_store_at_write[0] == 0U); // 0x44 接受 ACK 未等待落盘。

    // 已有 pending 的冷却比较容忍 32 位毫秒回绕。
    s_whitelist_pending = true;
    s_store_result = ESP_FAIL;
    s_clock = UINT32_MAX - 500U;
    persistWhitelist(s_clock, true);
    CHECK(s_whitelist_pending);
    s_store_result = ESP_OK;
    s_clock += kWhitelistRetryMs;
    persistWhitelist(s_clock);
    CHECK(!s_whitelist_pending && s_saved_count == 0U);
}

void storageBackoff()
{
    using namespace app;
    setup();
    const std::array whitelist{kAlarm};
    markWhitelistDirty(whitelist, s_clock);
    s_store_result = ESP_FAIL;
    s_clock += 499U;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == 0U);
    ++s_clock;
    persistWhitelist(s_clock);
    CHECK(s_store_calls == 1U);
    const std::array<uint32_t, 7> delays{1000, 2000, 4000, 8000, 16000, 30000, 30000};
    for (const auto delay : delays) {
        CHECK(appContext().data.storeStatus.read().retryMs == delay);
        const size_t attempts = s_store_calls;
        s_clock = s_whitelist_attempt_ms + 5U;
        markWhitelistDirty({}, s_clock); // 重试仍保存最新 RAM 值，变化不缩短退避。
        s_clock = s_whitelist_attempt_ms + delay - 1U;
        persistWhitelist(s_clock);
        CHECK(s_store_calls == attempts);
        ++s_clock;
        persistWhitelist(s_clock);
        CHECK(s_store_calls == attempts + 1U && s_whitelist_pending);
    }
    s_store_result = ESP_OK;
    s_clock += 30000U;
    persistWhitelist(s_clock);
    CHECK(!s_whitelist_pending && s_saved_count == 0U);
    CHECK(appContext().data.storeStatus.read().failures == 8U &&
          appContext().data.storeStatus.read().retryMs == 0U);
}

/** @brief 关机首次冲刷缩短去抖，连续轮询保留本次失败的退避。 */
void powerSaveBackoff()
{
    using namespace app;
    setup();
    auto &storage = appContext().storage;
    storage.markWhitelistDirty(std::array{kAlarm}, s_clock);
    s_store_result = ESP_FAIL;
    CHECK(power::s_power_requests.requestShutdown(board::BootMode::kNormal,
                                                  board::ShutdownReason::kKey));
    static_cast<void>(storage.poll(s_clock));
    CHECK(s_store_calls == 0U);
    storage.expeditePendingWrites();
    static_cast<void>(storage.poll(s_clock));
    CHECK(s_store_calls == 1U && storage.hasPendingWrites());
    for (unsigned step = 0U; step < 99U; ++step) {
        s_clock += 10U;
        static_cast<void>(storage.poll(s_clock));
    }
    CHECK(s_store_calls == 1U && storage.hasPendingWrites());
    s_store_result = ESP_OK;
    s_clock += 10U;
    static_cast<void>(storage.poll(s_clock));
    CHECK(s_store_calls == 2U && !storage.hasPendingWrites());
    power::s_power_requests.releaseAction();
}

/**
 * @brief 配置真实电源模块，GPIO、充电芯片和时间由主机提供
 * @param mode: 本次运行档
 * @param profile: 测试板表，空指针时使用产品板表
 */
void setupPower(app::board::BootMode mode, const app::board::Profile *profile = nullptr)
{
    using namespace app;
    setup();
    auto &ctx = appContext();
    ctx.boardProfile = profile == nullptr ? board::byId(board::BoardId::kP2V141) : profile;
    ctx.bootMode = mode;
    s_gpioLevels[18] = 1;
    s_gpioLevels[27] = (s_chargerReg & board::kSgmReg08PgBit) != 0U ? 1 : 0;
    CHECK(fw::isOk(ctx.power.init()));
}

/**
 * @brief 按固定周期推进真实电源模块
 * @param ticks: 轮数
 * @param stepMs: 每轮间隔（ms）
 */
void pollPower(unsigned ticks, uint32_t stepMs = 10U)
{
    for (unsigned n = 0U; n < ticks && s_restarts == 0U; ++n) {
        s_clock += stepMs;
        static_cast<void>(app::appContext().power.poll(s_clock));
    }
}

/** @brief 验证待机拒绝关机、保持超时释放 GPIO4、再次长按成功后才重启。 */
void powerStandby()
{
    using namespace app;
    setupPower(board::BootMode::kChargeStandby);
    CHECK(!power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(4U);
    CHECK(s_gpio4Presses == 0U);
    s_gpioLevels[18] = 0;
    pollPower(251U);
    CHECK(s_gpioLevels[4] == 1 && s_gpio4Presses == 1U && s_restarts == 0U);
    pollPower(500U);
    CHECK(s_gpioLevels[4] == 0 && s_restarts == 0U);
    s_gpioLevels[18] = 1;
    pollPower(4U);
    s_gpioLevels[18] = 0;
    pollPower(251U);
    CHECK(s_gpioLevels[4] == 1 && s_gpio4Presses == 2U);
    CHECK(appContext().data.uiEvents.readKeyHold().standbyConfirm);
    s_gpioLevels[25] = 1;
    pollPower(3U);
    CHECK(s_gpioLevels[4] == 0 && s_restarts == 0U);
    CHECK(!power::s_power_requests.claimRestart());
    // 触发重启后松开物理按键，standbyConfirm 必须保持 true（防止待机唤醒环回退）。
    s_gpioLevels[18] = 1;
    pollPower(1U);
    CHECK(appContext().data.uiEvents.readKeyHold().standbyConfirm);
    pollPower(15U);
    CHECK(s_restarts == 1U);
}

/** @brief 验证无充电芯片时插拔 USB（GPIO27 变化）更新快照并立即唤醒 OLED 任务。 */
void powerUsbChangeWakesUi()
{
    using namespace app;
    s_chargerReady = false;
    setupPower(board::BootMode::kNormal);
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    auto &ctx = appContext();
    pollPower(2U);
    CHECK(!ctx.data.powerStatus.read().usbPresent && !ctx.data.powerStatus.read().chargerPresent);
    unsigned wakes = 0U;
    ctx.data.uiEvents.setWakeHook([](void *arg) noexcept { ++(*static_cast<unsigned *>(arg)); },
                                  &wakes);
    s_gpioLevels[27] = 1;
    pollPower(1U);
    CHECK(ctx.data.powerStatus.read().usbPresent && wakes == 1U);
    s_gpioLevels[27] = 0;
    pollPower(1U);
    CHECK(!ctx.data.powerStatus.read().usbPresent && wakes == 2U);
    ctx.data.uiEvents.setWakeHook(nullptr, nullptr);
}

/** @brief 验证 PowerModule 短按经 UiEventBus 通知 UI，且关机阶段唤醒必在 powerStatus 发布之后（ROL1-03）。 */
void powerShortKeyUi()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    s_gpioLevels[25] = 1; // U3 上电保持中，直到测试显式模拟 U3 关断
    auto &ctx = appContext();
    struct WakeObserver {
        AppContext *app = nullptr;
        uint32_t wakes = 0U;
        uint32_t sawAnnounceOnWake = 0U;
        uint32_t sawCutPowerOnWake = 0U;
        board::ShutdownStage lastStage = board::ShutdownStage::kIdle;
    };
    WakeObserver obs{.app = &ctx};
    ctx.data.uiEvents.setWakeHook(
        [](void *arg) noexcept {
            // 测试观察者固定为 WakeObserver*。
            auto &o = *static_cast<WakeObserver *>(arg);
            ++o.wakes;
            o.lastStage = o.app->data.powerStatus.read().shutdownStage;
            if (o.lastStage == board::ShutdownStage::kAnnounce) {
                ++o.sawAnnounceOnWake;
            } else if (o.lastStage == board::ShutdownStage::kCutPower) {
                ++o.sawCutPowerOnWake;
            }
        },
        &obs);
    // 初始先观测松开（GPIO18=1）以完成开机按住保护。
    s_gpioLevels[18] = 1;
    pollPower(4U);
    CHECK(ctx.data.uiEvents.shortKeyCount() == 0U && obs.wakes == 0U);
    // 按下 100 ms 后松开 -> 触发 KeyEvent::kShort。
    s_gpioLevels[18] = 0;
    pollPower(10U);
    s_gpioLevels[18] = 1;
    pollPower(4U);
    CHECK(ctx.data.uiEvents.shortKeyCount() == 1U && obs.wakes >= 1U);
    CHECK(ctx.data.powerStatus.read().shortPresses == 1U);
    // OLED 在线时：正常模式长按 2.5 s 仅通知 UI（longKeyCount 递增），不直接发起关机。
    ctx.data.uiEvents.setOledActive(true);
    s_gpioLevels[18] = 0;
    pollPower(100U); // 1000 ms：应处于 holding 态
    CHECK(ctx.data.uiEvents.readKeyHold().active);
    pollPower(160U); // 2600 ms：越过 2500 ms 长按阈值
    CHECK(ctx.data.uiEvents.longKeyCount() == 1U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);
    s_gpioLevels[18] = 1;
    pollPower(5U);
    CHECK(!ctx.data.uiEvents.readKeyHold().active);
    ctx.data.uiEvents.setOledActive(false);
    // 发起关机 -> 唤醒回调执行瞬间 powerStatus.shutdownStage 必须已发布为 kAnnounce（不得为旧值 kIdle）。
    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(1U);
    CHECK(obs.sawAnnounceOnWake == 1U);
    CHECK(ctx.data.powerStatus.read().shutdownDoneMask ==
          board::shutdownDoneBit(board::ShutdownDoneBit::kAnnounced));
    // 推进至 kCutPower -> 唤醒瞬间 powerStatus.shutdownStage 必须已发布为 kCutPower。
    pollPower(80U);
    CHECK(obs.sawCutPowerOnWake == 1U);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kCutPower)) != 0U);
    // USB 路径 + OLED 在线：U3 翻转前全程保持 s_restarts == 0（不清零，R2OL2-05）；
    // U3 掉电后先发布 kUsbOffReady，越过 30 ms 日志排空点后再过 20 ms（共 50 ms）仍被拦住，
    // OLED 标记终帧刷出后，为用户保留 300 ms 停留。
    CHECK(s_restarts == 0U);
    ctx.data.uiEvents.setOledActive(true);
    s_gpioLevels[27] = 1; // USB 在位
    s_gpioLevels[25] = 0; // U3 关断
    pollPower(1U);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady)) != 0U);
    CHECK(s_restarts == 0U);
    pollPower(3U); // +30 ms：日志排空点到达，锁存日志放行并开始计 OLED 30 ms 绝对截止
    CHECK(s_restarts == 0U);
    pollPower(2U); // +50 ms（日志排空后 +20 ms < 30 ms 上限）：仍不得重启
    CHECK(s_restarts == 0U);
    ctx.data.uiEvents.markShutdownFinalFrameFlushed();
    pollPower(1U, 5U); // +55 ms：观察刷出并开始停留
    pollPower(1U, board::kShutdownFinalVisibleMs - 1U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U);
    CHECK(s_restarts == 1U);
    ctx.data.uiEvents.setOledActive(false);
    ctx.data.uiEvents.setWakeHook(nullptr, nullptr);
}

/** @brief 验证无 OLED（oledActive=false）时正常模式长按 2.5 s 保持直接关机行为。 */
void powerLongKeyNoOled()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    s_gpioLevels[25] = 1;
    auto &ctx = appContext();
    ctx.data.uiEvents.setOledActive(false);
    // 初始观测松开解除开机按住保护。
    s_gpioLevels[18] = 1;
    pollPower(4U);
    // 长按 2.4 s 松开不关机、不发短按。
    s_gpioLevels[18] = 0;
    pollPower(240U);
    CHECK(ctx.data.uiEvents.readKeyHold().active);
    s_gpioLevels[18] = 1;
    pollPower(5U);
    CHECK(!ctx.data.uiEvents.readKeyHold().active);
    CHECK(ctx.data.uiEvents.shortKeyCount() == 0U && ctx.data.uiEvents.longKeyCount() == 0U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);
    // 长按满 2.5 s 且无 OLED：直接发起 kKey 关机。
    s_gpioLevels[18] = 0;
    pollPower(260U);
    CHECK(ctx.data.powerStatus.read().shutdownStage != board::ShutdownStage::kIdle);
    CHECK(ctx.data.powerStatus.read().lastShutdown == board::ShutdownReason::kKey);
}
/** @brief 验证 OLED 在线但 UI 不消费长按事件时，持续按住 8 s 触发强制关机兜底。 */
void powerForceOffFallback()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    s_gpioLevels[25] = 1;
    auto &ctx = appContext();
    ctx.data.uiEvents.setOledActive(true);
    s_gpioLevels[18] = 1;
    pollPower(4U);
    // 按住 2.5 s：投递长按给 UI，但不消费且不关机。
    s_gpioLevels[18] = 0;
    pollPower(260U);
    CHECK(ctx.data.uiEvents.longKeyCount() == 1U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);
    // 持续按住至 7.9 s：仍未达 8 s 兜底阈值。
    pollPower(530U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);
    // 达到 8.0 s（kForcePowerOffHoldMs）：不经 UI 直接触发 kKey 关机。
    pollPower(20U);
    CHECK(ctx.data.powerStatus.read().shutdownStage != board::ShutdownStage::kIdle);
    CHECK(ctx.data.powerStatus.read().lastShutdown == board::ShutdownReason::kKey);
}

/** @brief 验证 OLED 由在线转离线（清除 kOledActive）后，后续 2.5 s 长按直接走关机。 */
void powerOledOfflineDirectShutdown()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    s_gpioLevels[25] = 1;
    auto &ctx = appContext();
    ctx.data.uiEvents.setOledActive(true);
    s_gpioLevels[18] = 1;
    pollPower(4U);
    // 在线时长按 2.5 s 仅通知 UI，松开不关机。
    s_gpioLevels[18] = 0;
    pollPower(260U);
    CHECK(ctx.data.uiEvents.longKeyCount() == 1U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);
    s_gpioLevels[18] = 1;
    pollPower(5U);
    // OLED 连续 I2C 失败进入离线态后清除 kOledActive，再次长按 2.5 s 直接关机。
    ctx.data.uiEvents.setOledActive(false);
    s_gpioLevels[18] = 0;
    pollPower(260U);
    CHECK(ctx.data.powerStatus.read().shutdownStage != board::ShutdownStage::kIdle);
    CHECK(ctx.data.powerStatus.read().lastShutdown == board::ShutdownReason::kKey);
}
/**
 * @brief 驱动电源模块完成正常关机前序阶段并触发 USB 关机 U3 掉电进入 restartPending
 * @param oledActive: 模拟 OLED 刷新任务是否在线
 */
void driveToUsbCutRestart(bool oledActive)
{
    using namespace app;
    CHECK(s_restarts == 0U);
    setupPower(board::BootMode::kNormal);
    s_gpioLevels[25] = 1; // U3 上电保持中
    auto &ctx = appContext();
    ctx.data.uiEvents.setOledActive(oledActive);
    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(160U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    // R2OL2-05：绝不清零 s_restarts，在 U3 翻转前显式断言未发生过误重启。
    CHECK(s_restarts == 0U);
    s_gpioLevels[27] = 1; // USB 在位
    s_gpioLevels[25] = 0; // U3 关断
    pollPower(1U);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady)) != 0U);
    CHECK(s_restarts == 0U);
}

/**
 * @brief 验证关机各阶段从确认刷出算起停留，电池断电等待终帧或走超时兜底
 * @param flush: 是否模拟电池终帧写出成功
 */
void powerBatteryDisplayShutdown(bool flush)
{
    using namespace app;
    namespace b = board;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    setupPower(b::BootMode::kNormal);
    auto &ctx = appContext();
    auto &events = ctx.data.uiEvents;
    events.setOledActive(true);
    CHECK(power::requestShutdown(b::ShutdownReason::kConsole));
    pollPower(1U);
    for (const auto stage :
         {b::ShutdownStage::kAnnounce, b::ShutdownStage::kSave, b::ShutdownStage::kQuiesce}) {
        CHECK(ctx.data.powerStatus.read().shutdownStage == stage);
        pollPower(2U);
        events.markShutdownStageFlushed(stage);
        pollPower(1U, 1U);
        pollPower(1U, b::kMinStageVisibleMs - 1U);
        CHECK(ctx.data.powerStatus.read().shutdownStage == stage);
        CHECK(s_gpio4Presses == 0U);
        pollPower(1U, 1U);
    }
    const auto snapshot = ctx.data.powerStatus.read();
    CHECK(snapshot.shutdownStage == b::ShutdownStage::kCutPower);
    CHECK((snapshot.shutdownDoneMask & b::shutdownDoneBit(b::ShutdownDoneBit::kBatteryOffReady)) !=
          0U);
    CHECK(s_gpio4Presses == 0U);
    events.markShutdownFinalFrameFlushed(true); // USB 凭据不能放行电池路径。
    if (flush) {
        pollPower(1U, 40U);
        CHECK(s_gpio4Presses == 0U);
        events.markShutdownFinalFrameFlushed(false);
        pollPower(1U, 1U);
        pollPower(1U, b::kShutdownFinalVisibleMs - 1U);
    } else {
        pollPower(1U, b::kShutdownDisplayGraceMs - 1U);
    }
    CHECK(s_gpio4Presses == 0U);
    pollPower(1U, 1U);
    CHECK(s_gpio4Presses == 1U && s_gpioLevels[4] == 1 && s_restarts == 0U);
    pollPower(1U, b::kShutdownCutInitHighMs - 1U);
    CHECK(s_gpioLevels[4] == 1);
    pollPower(1U, 1U);
    CHECK(s_gpioLevels[4] == 0);
}

/** @brief 验证 USB 关机 + OLED 在线：日志排空后等待终帧，刷出后再停留 300 ms。 */
void powerOledUsbFinalFlush()
{
    driveToUsbCutRestart(true);
    auto &ctx = app::appContext();
    pollPower(3U, 10U); // +30 ms 日志排空点
    CHECK(s_restarts == 0U);
    pollPower(2U, 10U); // 日志排空后 +20 ms：OLED 尚未刷完终帧，不得重启
    CHECK(s_restarts == 0U);
    ctx.data.uiEvents.markShutdownFinalFrameFlushed();
    pollPower(1U, 5U); // 观察终帧已写出
    pollPower(1U, app::board::kShutdownFinalVisibleMs - 1U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U);
    CHECK(s_restarts == 1U);
    ctx.data.uiEvents.setOledActive(false);
}

/** @brief 验证 USB 关机 + OLED 终帧永不置位：日志排空后严格等满 30 ms 额外上限才兜底重启（ROL2-01/02）。 */
void powerOledUsbFinalTimeout()
{
    driveToUsbCutRestart(true);
    pollPower(3U, 10U); // +30 ms 日志排空点，启动 30 ms OLED 上限计时
    CHECK(s_restarts == 0U);
    pollPower(1U, 29U); // 日志排空后 +29 ms：尚未满 30 ms 上限，不得重启
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U); // 日志排空后恰好 +30 ms：触发超时兜底重启
    CHECK(s_restarts == 1U);
    app::appContext().data.uiEvents.setOledActive(false);
}

/** @brief 验证无 OLED 板型 USB 关机：在 30 ms 日志排空点 0 额外等待立即重启（ROL2-01/02）。 */
void powerOledUsbAbsentNoWait()
{
    driveToUsbCutRestart(false);
    pollPower(2U, 10U); // +20 ms：日志最小等待尚未满足
    CHECK(s_restarts == 0U);
    pollPower(1U, 10U); // +30 ms：日志排空即刻重启（0 ms 额外等待）
    CHECK(s_restarts == 1U);
}

/** @brief 验证 OLED 在日志排空前已刷出终帧：日志放行后进入终帧停留。 */
void powerOledUsbAlreadyFlushed()
{
    driveToUsbCutRestart(true);
    auto &ctx = app::appContext();
    pollPower(1U, 10U); // +10 ms：OLED 已提前刷完终帧
    CHECK(s_restarts == 0U);
    ctx.data.uiEvents.markShutdownFinalFrameFlushed();
    pollPower(1U, 10U); // +20 ms：仍等日志排空
    CHECK(s_restarts == 0U);
    pollPower(1U, 10U); // +30 ms：日志放行并观察终帧
    pollPower(1U, app::board::kShutdownFinalVisibleMs - 1U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U);
    CHECK(s_restarts == 1U);
    ctx.data.uiEvents.setOledActive(false);
}

/** @brief 验证首次日志排空锁存后即便日志环重新变忙，仍在 +30 ms 绝对截止重启而非拖到 +150 ms（R2OL2-01）。 */
void powerOledUsbLogRebusy()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    auto &debug = ctx.debug;
    std::array<fw::TraceEvent, DebugModule::kRingEvents> trace{};
    std::array<uint8_t, DebugModule::kLogRingBytes> log{};
    std::array<StackType_t, DebugModule::kTaskStackBytes / sizeof(StackType_t)> stack{};
    CHECK(fw::isOk(debug.bindStorage({trace, log, stack})));
    CHECK(fw::isOk(debug.init()));
    CHECK(fw::isOk(debug.attachLog()));

    s_gpioLevels[25] = 1;
    ctx.data.uiEvents.setOledActive(true);
    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(160U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    CHECK(s_restarts == 0U);

    s_gpioLevels[27] = 1;
    s_gpioLevels[25] = 0;
    pollPower(1U);
    CHECK(s_restarts == 0U);
    // 排空日志并推进至 +30 ms：首次排空锁存放行，开启 30 ms OLED 截止计时。
    while (ModuleTestAccess::pumpLogs()) {
    }
    CHECK(debug.logOutputIdle());
    pollPower(3U, 10U); // +30 ms
    CHECK(s_restarts == 0U);

    // 注入新日志令日志环重新变忙（!logOutputIdle()）：不得推翻已锁存的放行状态。
    FW_LOGI(fw::TraceCat::kSys, "late log during oled final flush");
    CHECK(!debug.logOutputIdle());
    pollPower(1U, 29U); // +59 ms（+29 ms）
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U); // +60 ms（+30 ms）：绝对截止触发重启，而非拖到 +150 ms
    CHECK(s_restarts == 1U);
    ctx.data.uiEvents.setOledActive(false);
}

/**
 * @brief 验证非整除 11 ms 轮询与真实任务唤醒：终帧完成事件或精确 30 ms 截止直接唤醒重启路径（R2OL2-01）
 * @param wakeByFlush: true 验证终帧完成即时唤醒；false 验证 30 ms 绝对截止唤醒（无需 +66 ms 轮询）
 */
void powerOledUsbNonalignedWake(bool wakeByFlush)
{
    using namespace app;
    driveToUsbCutRestart(true);
    auto &ctx = appContext();
    // 按 11 ms 非整除序列推进至 +22 ms（尚未到达 30 ms 日志最小窗口）。
    pollPower(2U, 11U);
    CHECK(s_restarts == 0U);

    struct WakeTaskArg {
        AppContext *app = nullptr;
        std::binary_semaphore entered{0};
        std::binary_semaphore finished{0};
        uint32_t elapsedWallMs = 0U;
    };
    static StaticTask_t s_wakeTcb{};
    static std::array<StackType_t, 64U> s_wakeStack{};
    WakeTaskArg arg{.app = &ctx};
    const TaskHandle_t handle = xTaskCreateStaticPinnedToCore(
        [](void *raw) {
            auto &a = *static_cast<WakeTaskArg *>(raw);
            const auto t0 = std::chrono::steady_clock::now();
            s_wall_clock_start = &t0;
            a.entered.release();
            s_clock += 11U; // +33 ms 非整除轮询点：锁存放行并在真实任务中进入 waitOledFinalFrame
            static_cast<void>(a.app->power.poll(s_clock));
            s_wall_clock_start = nullptr;
            const auto t1 = std::chrono::steady_clock::now();
            a.elapsedWallMs = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
            a.finished.release();
        },
        "pwr_wake", static_cast<uint32_t>(s_wakeStack.size()), &arg, 10U, s_wakeStack.data(),
        &s_wakeTcb, 1);
    CHECK(handle != nullptr);
    arg.entered.acquire();
    if (wakeByFlush) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(s_restarts == 0U);
        ctx.data.uiEvents.markShutdownFinalFrameFlushed();
    }
    arg.finished.acquire();
    if (wakeByFlush) {
        CHECK(s_restarts == 0U);
        pollPower(31U);
        CHECK(s_restarts == 1U);
        // 由终帧完成钩子直接唤醒，明显短于 30 ms 截止上限。
        CHECK(arg.elapsedWallMs < 25U);
    } else {
        CHECK(s_restarts == 1U);
        // 由 30 ms 截止 tick 直接唤醒并重启，无需等到下一个 11 ms 轮询点（+66 ms）。
        CHECK(arg.elapsedWallMs >= 25U && arg.elapsedWallMs <= 80U);
    }
    ctx.data.uiEvents.setOledActive(false);
}

/**
 * @brief 模拟从读取截止时钟到进入 RTOS 相对等待之间被抢占
 * @param gapMs: 首次等待前流逝的时间，覆盖未到期和已过期两种恢复场景
 */
void powerOledUsbPreemptedWait(uint32_t gapMs)
{
    driveToUsbCutRestart(true);
    pollPower(2U, 11U);
    s_clock += 11U;
    const uint32_t gateMs = s_clock;
    PowerWaitClock clock{.firstGapMs = gapMs};
    s_use_host_task = true;
    s_power_wait_clock = &clock;
    static_cast<void>(app::appContext().power.poll(gateMs));
    s_power_wait_clock = nullptr;
    s_use_host_task = false;

    const uint32_t elapsed = s_clock - gateMs;
    CHECK(clock.waits > 0U);
    CHECK(elapsed >= std::max(30U, gapMs));
    CHECK(elapsed <= std::max(30U, gapMs) + 1U);
    CHECK(s_restarts == 1U);
}

/** @brief 验证保存超时、射频静默超时与安全输出电平失败不伪造完成位，独立暴露降级掩码并沿用基线兜底重启（R2OL2-02）。 */
void powerShutdownDegradedMasks()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    s_gpioLevels[25] = 1;
    // 1. 注入保存失败（待写 NVS 不清）、BT 连接不响应暂停、外设安全输出失败。
    ctx.storage.markWhitelistDirty(std::array{kAlarm}, s_clock);
    s_store_result = ESP_FAIL;
    open(1U, kPhone);
    s_safeOutputsStatus = fw::Status::kIoError;

    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    // 推进 3.15 s 令 kSave 超时进入 kQuiesce（kShutdownSaveTimeoutMs = 3000 ms）。
    pollPower(315U);
    const PowerSnapshot qSnap = ctx.data.powerStatus.read();
    CHECK(qSnap.shutdownStage == board::ShutdownStage::kQuiesce);
    CHECK((qSnap.shutdownTotalCount > 0U) && (qSnap.shutdownDoneCount < qSnap.shutdownTotalCount));
    CHECK((qSnap.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kSaveFlushed)) ==
          0U);
    CHECK((qSnap.shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kPeripheralsSafe)) == 0U);
    CHECK((qSnap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kSaveTimeout)) != 0U);
    CHECK((qSnap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kPeripheralsFailed)) != 0U);

    // 推进 200 ms 令 BT 静默超时进入 kCutPower：射频完成位必须仍为 0，降级位含 kRadioTimeout。
    pollPower(20U);
    const PowerSnapshot cSnap = ctx.data.powerStatus.read();
    CHECK(cSnap.shutdownStage == board::ShutdownStage::kCutPower);
    CHECK(cSnap.lastShutdown == board::ShutdownReason::kConsole);
    CHECK(cSnap.lastShutdownFault != nullptr &&
          std::string_view{cSnap.lastShutdownFault} == "radio_pause");
    CHECK((cSnap.shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kRadioQuiesced)) == 0U);
    CHECK((cSnap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kRadioTimeout)) != 0U);
    CHECK(s_restarts == 0U);

    // USB 在位且 U3 关断：完成位仍不含失败项、降级位保留，并按基线策略执行 USB 兜底重启。
    s_gpioLevels[27] = 1;
    s_gpioLevels[25] = 0;
    pollPower(1U);
    const PowerSnapshot uSnap = ctx.data.powerStatus.read();
    CHECK((uSnap.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kUsbOffReady)) !=
          0U);
    CHECK((uSnap.shutdownDoneMask & board::shutdownDoneBit(board::ShutdownDoneBit::kSaveFlushed)) ==
          0U);
    CHECK((uSnap.shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kPeripheralsSafe)) == 0U);
    CHECK((uSnap.shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kRadioQuiesced)) == 0U);
    CHECK((uSnap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kSaveTimeout)) != 0U);
    CHECK((uSnap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kPeripheralsFailed)) != 0U);
    CHECK((uSnap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kRadioTimeout)) != 0U);
    pollPower(4U);
    CHECK(s_restarts == 1U);
    s_safeOutputsStatus = fw::Status::kOk;
}

struct CapturedLogBuf {
    std::array<char, 4096> data{};
    size_t len = 0U;
};

CapturedLogBuf *s_capturedLog = nullptr;

/**
 * @brief 测试日志输出钩子，将 DebugModule 吐出的文本追加到静态缓冲。
 * @param text: 日志片段指针
 * @param len: 日志片段长度
 */
void captureLogSink(const char *text, size_t len) noexcept
{
    if ((s_capturedLog == nullptr) || (text == nullptr) || (len == 0U)) {
        return;
    }
    const size_t avail = s_capturedLog->data.size() - 1U - s_capturedLog->len;
    const size_t copyLen = (len < avail) ? len : avail;
    if (copyLen > 0U) {
        std::memcpy(s_capturedLog->data.data() + s_capturedLog->len, text, copyLen);
        s_capturedLog->len += copyLen;
        s_capturedLog->data[s_capturedLog->len] = '\0';
    }
}

/** @brief 验证新增收尾参与者阻塞断电直到超时且超时日志列出名称，并校验全部 ShutdownReason trace 文案（PW1 A/C）。 */
void powerParticipantBlocksAndTimeoutNames()
{
    using namespace app;
    power::clearExtraShutdownParticipants();
    // 注册边界校验：非法参数与重名必须被拒绝。
    struct ParticipantState {
        uint32_t beginCount = 0U;
        uint32_t timeoutCount = 0U;
        uint32_t deadlineMs = 0U;
        uint32_t beginClockMs = 0U; // begin 被调用时的主机时钟（= PW1 poll 的 nowMs）
        bool done = false;
    };
    ParticipantState saveState{};
    ParticipantState quiesceState{};
    ParticipantState
        netState{}; // 4G 里程碑参与者：2000 ms 上限，用于断言 PW1 传入的精确截止（r5 F7）
    netState.done = true;
    const auto onBegin = [](board::ShutdownStage /*stage*/, uint32_t deadlineMs,
                            void *arg) noexcept {
        // 由本测试显式绑定为 ParticipantState*。
        auto *state = static_cast<ParticipantState *>(arg);
        ++state->beginCount;
        state->deadlineMs = deadlineMs;
        state->beginClockMs = s_clock.load();
    };
    const auto checkDone = [](void *arg) noexcept {
        // 由本测试显式绑定为 ParticipantState*。
        return static_cast<const ParticipantState *>(arg)->done;
    };
    const auto onTimeout = [](void *arg) noexcept {
        // 由本测试显式绑定为 ParticipantState*。
        ++static_cast<ParticipantState *>(arg)->timeoutCount;
    };
    using fw::Status;
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = nullptr, .isDone = checkDone, .stage = board::ShutdownStage::kSave}) ==
          Status::kInvalidArg);
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "", .isDone = checkDone, .stage = board::ShutdownStage::kSave}) ==
          Status::kInvalidArg);
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "bad_null_fn", .isDone = nullptr, .stage = board::ShutdownStage::kSave}) ==
          Status::kInvalidArg);
    // 外部登记只接受 kSave / kQuiesce（评审 1）：其余阶段一律 kInvalidArg。
    for (const auto badStage : {board::ShutdownStage::kIdle, board::ShutdownStage::kAnnounce,
                                board::ShutdownStage::kCutPower}) {
        CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
                  .name = "bad_stage", .isDone = checkDone, .stage = badStage}) ==
              Status::kInvalidArg);
    }
    // 名字过长（33 字符）与内置同名（评审 6）必须拒绝。
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "name_that_is_exactly_33_chars_xxx",
              .isDone = checkDone,
              .stage = board::ShutdownStage::kSave}) == Status::kInvalidArg);
    // 控制字符（CR/LF/TAB/DEL）会让日志中的名字与内置名无法区分，必须拒绝。
    for (const char *badName :
         {"storage_flush\n", "storage_flush\r", "bad\tname", "bad\x01name", "bad\x7f"}) {
        CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
                  .name = badName, .isDone = checkDone, .stage = board::ShutdownStage::kSave}) ==
              Status::kInvalidArg);
    }
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "safe_gpio", .isDone = checkDone, .stage = board::ShutdownStage::kQuiesce}) ==
          Status::kInvalidArg);
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "oled_final_usb",
              .isDone = checkDone,
              .stage = board::ShutdownStage::kQuiesce}) == Status::kInvalidArg);
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "test_extra_save",
              .begin = onBegin,
              .isDone = checkDone,
              .userCtx = &saveState,
              .stage = board::ShutdownStage::kSave,
              .onTimeout = onTimeout,
          }) == Status::kOk);
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "test_extra_save",
              .isDone = checkDone,
              .stage = board::ShutdownStage::kSave,
          }) == Status::kBusy);
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "test_extra_quiesce",
              .begin = onBegin,
              .isDone = checkDone,
              .userCtx = &quiesceState,
              .stage = board::ShutdownStage::kQuiesce,
              .onTimeout = onTimeout,
          }) == Status::kOk);

    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "test_net_power",
              .begin = onBegin,
              .isDone = checkDone,
              .userCtx = &netState,
              .stage = board::ShutdownStage::kQuiesce,
              .milestone = power::ShutdownMilestone::kNetPower,
              .onTimeout = onTimeout,
          }) == Status::kOk);

    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    std::array<fw::TraceEvent, DebugModule::kRingEvents> trace{};
    std::array<uint8_t, DebugModule::kLogRingBytes> log{};
    std::array<StackType_t, DebugModule::kTaskStackBytes / sizeof(StackType_t)> stack{};
    CHECK(fw::isOk(ctx.debug.bindStorage({trace, log, stack})));
    CHECK(fw::isOk(ctx.debug.init()));
    CHECK(fw::isOk(ctx.debug.attachLog()));

    CapturedLogBuf captured{};
    s_capturedLog = &captured;
    cli::setOutSink(&captureLogSink, false);
    s_gpioLevels[25] = 1;

    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    // 2.95 s 未达 3 s 保存上限：未完成的 test_extra_save 必须阻塞进入 kQuiesce 与断电。
    pollPower(295U);
    const PowerSnapshot midSave = ctx.data.powerStatus.read();
    CHECK(midSave.shutdownStage == board::ShutdownStage::kSave);
    CHECK(saveState.beginCount == 1U);
    CHECK((midSave.shutdownTotalCount > 0U) &&
          (midSave.shutdownDoneCount < midSave.shutdownTotalCount));
    CHECK((s_gpio4Presses == 0U) && (s_restarts == 0U));

    // 跨过 3 s 保存上限（总 3.05 s，刚进入 kQuiesce 约 40 ms）：超时降级并列出未完成参与者名。
    pollPower(10U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    CHECK((ctx.data.powerStatus.read().shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kSaveTimeout)) != 0U);
    CHECK(quiesceState.beginCount == 1U);
    CHECK(ModuleTestAccess::pumpLogs());
    const std::string_view saveLogs{captured.data.data(), captured.len};
    CHECK(saveLogs.find("test_extra_save") != std::string_view::npos);
    // 超时兜底回调（4G 硬切 PWREN 的入口）：保存阶段超时恰调用一次，静默阶段尚未到限。
    CHECK(saveState.timeoutCount == 1U && quiesceState.timeoutCount == 0U);

    // 约 90 ms 仍未达 150 ms 静默上限：test_extra_quiesce 持续阻塞 kCutPower。
    pollPower(5U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    CHECK(s_gpio4Presses == 0U);

    // 跨过 150 ms 静默上限：超时降级进入 kCutPower，日志列出 test_extra_quiesce。
    pollPower(10U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    CHECK(ModuleTestAccess::pumpLogs());
    const std::string_view quiesceLogs{captured.data.data(), captured.len};
    CHECK(quiesceLogs.find("test_extra_quiesce") != std::string_view::npos);
    // 保存阶段恰一次；静默阶段到点即调用并按轮重试（r3 I5：兜底不依赖 quiesceDone/OLED 时序）。
    CHECK(saveState.timeoutCount == 1U && quiesceState.timeoutCount >= 1U);
    // PW1 把同一个绝对截止时刻传给参与者：静默阶段非 0（= PW1 起点 + 150 ms），保存阶段无截止。
    CHECK(quiesceState.deadlineMs != 0U && saveState.deadlineMs == 0U);
    // r5 F7（终裁）：绝对等式——参与者收到的截止 == kQuiesce 起点（begin 被调用时的时钟）+ 各自允许时长
    // （通用 150 ms，kNetPower 里程碑 2000 ms）。起点由测试自行记录，不用两截止之差，
    // 因此两截止同时偏移时断言必然失败。
    CHECK(netState.beginCount == 1U);
    CHECK(quiesceState.deadlineMs == quiesceState.beginClockMs + 150U);
    CHECK(netState.deadlineMs == netState.beginClockMs + 2000U);
    CHECK(netState.beginClockMs == quiesceState.beginClockMs);
    // r4 R5：PW1 进入 kCutPower 后，kQuiesce 兜底每轮继续重试直到 isDone（总窗口不延长）。
    const unsigned before = quiesceState.timeoutCount;
    pollPower(1U);
    CHECK(quiesceState.timeoutCount == before + 1U);
    pollPower(1U);
    CHECK(quiesceState.timeoutCount == before + 2U);
    quiesceState.done = true; // 兜底成功：之后不再调用
    const unsigned settled = quiesceState.timeoutCount;
    pollPower(2U);
    CHECK(quiesceState.timeoutCount == settled);

    cli::setOutSink(nullptr, false);
    s_capturedLog = nullptr;
    power::clearExtraShutdownParticipants();

    // 校验 trace 文本覆盖全部 ShutdownReason（含预留 kWeb）。
    const std::array<std::pair<board::ShutdownReason, const char *>, 5U> reasons{{
        {board::ShutdownReason::kKey, "reason=key"},
        {board::ShutdownReason::kConsole, "reason=console"},
        {board::ShutdownReason::kLowBattery, "reason=low_battery"},
        {board::ShutdownReason::kPhone, "reason=phone"},
        {board::ShutdownReason::kWeb, "reason=web"},
    }};
    std::array<char, 128> line{};
    for (const auto &[reason, expected] : reasons) {
        const fw::TraceEvent stageEv{
            .cat = fw::TraceCat::kSys,
            .code = static_cast<uint8_t>(PowerTrace::kShutdownStage),
            .a = static_cast<uint32_t>(board::ShutdownStage::kSave),
            .b = static_cast<uint32_t>(reason),
        };
        debug::formatEvent(stageEv, line.data(), line.size());
        const std::string_view text{line.data()};
        CHECK(text.find("stage=save") != std::string_view::npos);
        CHECK(text.find(expected) != std::string_view::npos);

        const fw::TraceEvent abortEv{
            .cat = fw::TraceCat::kSys,
            .code = static_cast<uint8_t>(PowerTrace::kShutdownAbort),
            .a = static_cast<uint32_t>(reason),
            .b = 30000U,
        };
        debug::formatEvent(abortEv, line.data(), line.size());
        CHECK(std::string_view{line.data()}.find(expected) != std::string_view::npos);
    }
}

/** @brief 验证电池终帧停留期间插入 USB 不复用电池终帧状态，仍完整等待 USB RESTARTING 终帧与 300 ms 停留（PW1 D）。 */
void powerOledBatteryToUsbFinalFrame()
{
    using namespace app;
    namespace b = board;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(b::BootMode::kNormal);
    auto &ctx = appContext();
    auto &events = ctx.data.uiEvents;
    events.setOledActive(true);

    CHECK(power::requestShutdown(b::ShutdownReason::kConsole));
    pollPower(1U);
    for (const auto stage :
         {b::ShutdownStage::kAnnounce, b::ShutdownStage::kSave, b::ShutdownStage::kQuiesce}) {
        CHECK(ctx.data.powerStatus.read().shutdownStage == stage);
        pollPower(2U);
        events.markShutdownStageFlushed(stage);
        pollPower(1U, 1U);
        pollPower(1U, b::kMinStageVisibleMs);
    }
    CHECK(ctx.data.powerStatus.read().shutdownStage == b::ShutdownStage::kCutPower);
    CHECK(s_gpio4Presses == 0U && s_restarts == 0U);

    // 电池路径终帧与 kCutPower 阶段已刷出，停留 250 ms（满足阶段可见但仍处 300 ms 电池终帧停留期）。
    events.markShutdownStageFlushed(b::ShutdownStage::kCutPower);
    events.markShutdownFinalFrameFlushed(false);
    pollPower(1U, 1U);
    pollPower(1U, b::kMinStageVisibleMs);
    CHECK(s_gpio4Presses == 0U && s_restarts == 0U);

    // 此时插入 USB 且 U3 掉电：进入 USB RESTARTING 路径，不得沿用电池终帧标志跳过 RESTARTING 帧。
    s_gpioLevels[27] = 1;
    s_gpioLevels[25] = 0;
    pollPower(1U, 10U);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           b::shutdownDoneBit(b::ShutdownDoneBit::kUsbOffReady)) != 0U);
    CHECK(s_restarts == 0U);

    // 等待 30 ms 日志排空后再推 20 ms：USB 终帧尚未刷出，即使已超过原电池终帧停留期限也不得重启。
    pollPower(3U, 10U);
    CHECK(s_restarts == 0U);
    pollPower(2U, 10U);
    CHECK(s_restarts == 0U);

    // 刷出 USB RESTARTING 终帧后，必须完整停留 kShutdownFinalVisibleMs（300 ms）。
    events.markShutdownFinalFrameFlushed(true);
    pollPower(1U, 5U);
    pollPower(1U, b::kShutdownFinalVisibleMs - 1U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U);
    CHECK(s_restarts == 1U);
}

/** @brief 验证 HIL 模拟电量接口可触发低电关机且清除后恢复真实 ADC，不改产品默认阈值（PW1 HIL）。 */
void powerSimBatteryLowShutdown()
{
    using namespace app;
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    s_batteryMv = 4150U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    CHECK(ctx.data.powerStatus.read().batteryPct >= 90U);

    // 注入 5% 模拟电量，未满 120 s 前不得关机。
    power::setSimulatedBatteryPct(5U);
    pollPower(1U, 100U);
    CHECK(ctx.data.powerStatus.read().batteryPct == 5U);
    pollPower(1198U, 100U);
    CHECK(power::s_power_requests.canScheduleRestart());

    // 清除模拟后低电计时归零并恢复真实 ADC 高电量。
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    pollPower(120U, 10U);
    CHECK(ctx.data.powerStatus.read().batteryPct >= 90U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);

    // 再次注入 5% 并持续满 120 s：触发 kLowBattery 关机。
    power::setSimulatedBatteryPct(5U);
    pollPower(1200U, 100U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(2U, 100U);
    const PowerSnapshot snap = ctx.data.powerStatus.read();
    CHECK(snap.shutdownStage == board::ShutdownStage::kSave);
    CHECK(snap.lastShutdown == board::ShutdownReason::kLowBattery);
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
}

/** @brief 驱动 OLED 在线的真实电源模块走完 kAnnounce/kSave/kQuiesce，停在 kCutPower 入口。 */
void driveOledShutdownToCutPower()
{
    using namespace app;
    namespace b = board;
    auto &ctx = appContext();
    auto &events = ctx.data.uiEvents;
    events.setOledActive(true);
    CHECK(power::requestShutdown(b::ShutdownReason::kConsole));
    pollPower(1U);
    for (const auto stage :
         {b::ShutdownStage::kAnnounce, b::ShutdownStage::kSave, b::ShutdownStage::kQuiesce}) {
        CHECK(ctx.data.powerStatus.read().shutdownStage == stage);
        pollPower(2U);
        events.markShutdownStageFlushed(stage);
        pollPower(1U, 1U);
        pollPower(1U, b::kMinStageVisibleMs);
    }
    CHECK(ctx.data.powerStatus.read().shutdownStage == b::ShutdownStage::kCutPower);
}

/**
 * @brief 验证 USB 终帧停留从确认被观察到之后才开始计时（评审 4，任务卡 D）。
 * @note 模拟 kLink 取时后被抢占：poll 入参比确认事件早 100 ms，停留必须仍满 300 ms。
 */
void powerOledUsbFinalFrameStaleClock()
{
    using namespace app;
    namespace b = board;
    s_chargerReg = b::kSgmReg08PgBit;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 1;
    setupPower(b::BootMode::kNormal);
    auto &ctx = appContext();
    auto &events = ctx.data.uiEvents;
    driveOledShutdownToCutPower();
    // USB 在位：GPIO4 动作由 U3 掉电后触发 USB 重启路径；先发 kCutPower 阶段确认。
    events.markShutdownStageFlushed(b::ShutdownStage::kCutPower);
    pollPower(1U, 1U);
    pollPower(1U, b::kMinStageVisibleMs);
    // GPIO4 动作先于 U3 关断：确认已拉高后才模拟 U3 掉电。
    CHECK(s_gpio4Presses == 1U && s_gpioLevels[4] == 1);
    s_gpioLevels[25] = 0;
    pollPower(1U, 10U);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           b::shutdownDoneBit(b::ShutdownDoneBit::kUsbOffReady)) != 0U);
    // 等日志排空后进入等待 USB 终帧确认的有界窗口（30 ms），确认前不重启。
    pollPower(3U, 10U);
    CHECK(s_restarts == 0U);

    // 先推进时钟 100 ms 模拟「取时后被抢占」，再发布确认，最后用旧时间调用 poll。
    s_clock += 100U;
    const uint32_t confirmMs = s_clock;
    events.markShutdownFinalFrameFlushed(true);
    static_cast<void>(appContext().power.poll(confirmMs - 100U));
    CHECK(s_restarts == 0U);
    // 以确认时刻为基准：+250 / +299 ms 不得重启，+300 ms 才允许。
    s_clock = confirmMs + 249U;
    static_cast<void>(appContext().power.poll(s_clock));
    pollPower(1U, 1U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 49U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U);
    CHECK(s_restarts == 1U);
}

/** @brief 验证电池终帧停留同样从确认被观察到之后才开始计时（评审 4）。 */
void powerOledBatteryFinalFrameStaleClock()
{
    using namespace app;
    namespace b = board;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(b::BootMode::kNormal);
    auto &ctx = appContext();
    auto &events = ctx.data.uiEvents;
    driveOledShutdownToCutPower();
    events.markShutdownStageFlushed(b::ShutdownStage::kCutPower);
    pollPower(1U, 1U);
    s_clock += 100U;
    const uint32_t confirmMs = s_clock;
    events.markShutdownFinalFrameFlushed(false);
    static_cast<void>(appContext().power.poll(confirmMs - 100U));
    // 确认后 299 ms 内不得驱动 GPIO4（电池路径断电动作由终帧握手放行）。
    s_clock = confirmMs + 298U;
    static_cast<void>(appContext().power.poll(s_clock));
    pollPower(1U, 1U);
    CHECK(s_gpio4Presses == 0U && s_gpioLevels[4] == 0);
    pollPower(1U, 1U);
    CHECK(s_gpio4Presses == 1U);
}

/** @brief 验证满 4 槽外部参与者（32 字符名）超时日志每个未完成名字完整可见；safe_gpio 失败不波及额外项（评审 2/6）。 */
void powerParticipantFourSlotNames()
{
    using namespace app;
    power::clearExtraShutdownParticipants();
    struct SlotState {
        bool done = false;
    };
    SlotState saveDone{true};
    SlotState savePending{false};
    SlotState quiesceDone{true};
    SlotState quiescePending{false};
    const auto checkDone = [](void *arg) noexcept {
        // 由本测试显式绑定为 SlotState*。
        return static_cast<const SlotState *>(arg)->done;
    };
    constexpr const char *kSaveDoneName = "slot1_save_done_xxxxxxxxxxxxxxxx";
    constexpr const char *kSavePendingName = "slot2_save_pending_xxxxxxxxxxxxx";
    constexpr const char *kQuiesceDoneName = "slot3_quiesce_done_xxxxxxxxxxxxx";
    constexpr const char *kQuiescePendingName = "slot4_quiesce_pending_xxxxxxxxxx";
    const auto reg = [&](const char *name, SlotState *state, board::ShutdownStage stage,
                         power::ShutdownMilestone milestone) {
        return power::registerShutdownParticipant(
            power::ShutdownParticipant{.name = name,
                                       .isDone = checkDone,
                                       .userCtx = state,
                                       .stage = stage,
                                       .milestone = milestone});
    };
    CHECK(reg(kSaveDoneName, &saveDone, board::ShutdownStage::kSave,
              power::ShutdownMilestone::kSaveFlush) == fw::Status::kOk);
    CHECK(reg(kSavePendingName, &savePending, board::ShutdownStage::kSave,
              power::ShutdownMilestone::kSaveFlush) == fw::Status::kOk);
    CHECK(reg(kQuiesceDoneName, &quiesceDone, board::ShutdownStage::kQuiesce,
              power::ShutdownMilestone::kSafeGpio) == fw::Status::kOk);
    CHECK(reg(kQuiescePendingName, &quiescePending, board::ShutdownStage::kQuiesce,
              power::ShutdownMilestone::kSafeGpio) == fw::Status::kOk);
    CHECK(reg("slot5_overflow", &saveDone, board::ShutdownStage::kSave,
              power::ShutdownMilestone::kNone) == fw::Status::kNoSpace);

    s_safeOutputsStatus =
        fw::Status::kIoError; // 内置 safe_gpio 失败：不得连带短路额外 kSafeGpio 项。
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    std::array<fw::TraceEvent, DebugModule::kRingEvents> trace{};
    std::array<uint8_t, DebugModule::kLogRingBytes> log{};
    std::array<StackType_t, DebugModule::kTaskStackBytes / sizeof(StackType_t)> stack{};
    CHECK(fw::isOk(ctx.debug.bindStorage({trace, log, stack})));
    CHECK(fw::isOk(ctx.debug.init()));
    CHECK(fw::isOk(ctx.debug.attachLog()));
    CapturedLogBuf captured{};
    s_capturedLog = &captured;
    cli::setOutSink(&captureLogSink, false);
    s_gpioLevels[25] = 1;

    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(305U); // 超过 3 s 保存上限，刚进入 kQuiesce。
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kSaveFlushed)) == 0U);
    // 额外 kSafeGpio 项与内置失败无关：未完成时必须按 150 ms 通用超时等待，不能零等待放行。
    pollPower(5U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    pollPower(12U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    const PowerSnapshot snap = ctx.data.powerStatus.read();
    CHECK((snap.shutdownDegradedMask &
           board::shutdownDegradedBit(board::ShutdownDegradedBit::kPeripheralsFailed)) != 0U);
    CHECK((snap.shutdownDoneMask &
           board::shutdownDoneBit(board::ShutdownDoneBit::kPeripheralsSafe)) == 0U);

    CHECK(ModuleTestAccess::pumpLogs());
    const std::string_view logs{captured.data.data(), captured.len};
    CHECK(logs.find(kSavePendingName) != std::string_view::npos);
    CHECK(logs.find(kQuiescePendingName) != std::string_view::npos);
    CHECK(logs.find("safe_gpio") != std::string_view::npos);
    CHECK(logs.find(kSaveDoneName) == std::string_view::npos);
    CHECK(logs.find(kQuiesceDoneName) == std::string_view::npos);

    cli::setOutSink(nullptr, false);
    s_capturedLog = nullptr;
    power::clearExtraShutdownParticipants();
    s_safeOutputsStatus = fw::Status::kOk;
}

/** @brief 验证模拟电量低电计时边界：119999 ms 不触发、120000 ms 触发（评审 3）。 */
void powerSimBatteryBoundary()
{
    using namespace app;
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    s_batteryMv = 4150U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(board::BootMode::kNormal);
    power::setSimulatedBatteryPct(5U);
    pollPower(1U, 100U); // 计时起点
    pollPower(1U, 119999U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(1U, 1U);
    CHECK(!power::s_power_requests.canScheduleRestart());
    CHECK(appContext().data.powerStatus.read().lastShutdown == board::ShutdownReason::kLowBattery);
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
}

/** @brief 验证真实 ADC 成功读到 0 mV 时低电计时不被重置（评审 3）。 */
void powerLowBatteryRealZeroMv()
{
    using namespace app;
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    s_batteryMv = 3390U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    CHECK(ctx.data.powerStatus.read().batteryPct == 5U);
    pollPower(600U, 100U);
    s_batteryMv = 0U; // 读取成功但电压为 0：不是模拟会话，计时必须继续累计。
    pollPower(550U, 100U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(120U, 100U);
    CHECK(!power::s_power_requests.canScheduleRestart());
    CHECK(ctx.data.powerStatus.read().lastShutdown == board::ShutdownReason::kLowBattery);
}

/** @brief 验证两次模拟注入之间的「清除后立即重注入」不会合并低电计时（评审 8）。 */
void powerSimBatteryReinject()
{
    using namespace app;
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    s_batteryMv = 4150U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(board::BootMode::kNormal);
    power::setSimulatedBatteryPct(5U);
    pollPower(1100U, 100U); // 110 s
    CHECK(power::s_power_requests.canScheduleRestart());
    // 两次调用发生在同一个 poll 间隔内，消费者看不到中间的「未知」值，但会话代号必须变化。
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    power::setSimulatedBatteryPct(5U);
    pollPower(1100U, 100U); // 若被合并，累计 220 s 早已关机；正确实现只从重注入后算起。
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(110U, 100U);
    CHECK(!power::s_power_requests.canScheduleRestart());
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
}

/** @brief 验证 U3 在接近 30 s 时才关断，USB 终帧仍须满 300 ms 停留，不被 30 s 兜底提前放行（复审 Important 1）。 */
void powerOledUsbLateU3FinalFrameHold()
{
    using namespace app;
    namespace b = board;
    s_chargerReg = b::kSgmReg08PgBit;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 1;
    setupPower(b::BootMode::kNormal);
    auto &ctx = appContext();
    auto &events = ctx.data.uiEvents;
    driveOledShutdownToCutPower();
    events.markShutdownStageFlushed(b::ShutdownStage::kCutPower);
    pollPower(1U, 1U);
    pollPower(1U, b::kMinStageVisibleMs);
    CHECK(s_gpio4Presses == 1U && s_gpioLevels[4] == 1);
    const uint32_t cutMs = s_clock;
    // U3 保持高到 cutStartMs_ + 29,900 ms（距 30 s 回退只剩 100 ms）。
    pollPower(1U, 29900U - b::kMinStageVisibleMs - 1U);
    CHECK(s_restarts == 0U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == b::ShutdownStage::kCutPower);
    s_gpioLevels[25] = 0;
    pollPower(1U, 10U);
    CHECK((ctx.data.powerStatus.read().shutdownDoneMask &
           b::shutdownDoneBit(b::ShutdownDoneBit::kUsbOffReady)) != 0U);
    pollPower(3U, 10U); // 日志放行后进入终帧等待窗口
    CHECK(s_restarts == 0U);
    // 终帧确认发布时已越过 30 s：必须仍满 300 ms 停留才重启。
    s_clock = cutMs + 30050U;
    const uint32_t confirmMs = s_clock;
    events.markShutdownFinalFrameFlushed(true);
    static_cast<void>(appContext().power.poll(confirmMs));
    pollPower(1U, 100U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 199U);
    CHECK(s_restarts == 0U);
    pollPower(1U, 1U);
    CHECK(s_restarts == 1U);
}

/** @brief 验证模拟已关闭时重复 `simbat off` 幂等，不重置真实低电计时（复审 Important 2）。 */
void powerSimBatteryRedundantOff()
{
    using namespace app;
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    s_batteryMv = 3390U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    s_gpioLevels[27] = 0;
    setupPower(board::BootMode::kNormal);
    CHECK(appContext().data.powerStatus.read().batteryPct == 5U);
    const auto before = power::simulatedBatterySession();
    pollPower(1190U, 100U); // 119 s
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    CHECK(power::simulatedBatterySession().session == before.session);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(20U, 100U); // 超过 120 s
    CHECK(!power::s_power_requests.canScheduleRestart());
    CHECK(appContext().data.powerStatus.read().lastShutdown == board::ShutdownReason::kLowBattery);
}

struct ExecutorRound {
    std::binary_semaphore ready{0};
    std::binary_semaphore run{0};
    std::array<uint8_t, 8> verbs{};
    size_t count = 0U;
};

constinit ExecutorRound s_linkRound{};
constinit ExecutorRound s_ioRound{};

/** @brief 暂停执行器在本轮出队前。 @param ctx: 测试轮次控制。 @param maxMs: 执行器等待预算。 */
void waitExecutorRound(void *ctx, uint32_t maxMs) noexcept
{
    static_cast<void>(maxMs);
    // 两个测试执行器各绑定其对应的控制对象。
    auto &round = *static_cast<ExecutorRound *>(ctx);
    round.ready.release();
    round.run.acquire();
}

/** @brief 放行一个完整轮次并等到下轮边界。 @param round: 测试轮次控制。 */
void runExecutorRound(ExecutorRound &round)
{
    round.run.release();
    round.ready.acquire();
}

/** @brief 用真实队列验证关机保存栅栏的 FIFO、等待以及超时取消。 @param timeout: 注入 kIo 超时。 */
void powerNoReopen(bool timeout)
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    constexpr auto kLink = id(ExecKind::kLink);
    constexpr auto kIo = id(ExecKind::kIo);
    constexpr auto kSetOut = static_cast<uint8_t>(GnssSubVerb::kSetOut);
    constexpr auto kSetGga = static_cast<uint8_t>(GnssSubVerb::kSetGgaGate);
    constexpr auto kIoFence = kGnssSaveFenceVerb;
    constexpr auto kTrust = verb(LinkVerb::kWhitelistAdd);
    static constexpr fw::ModuleOps kLinkOps{
        nullptr, nullptr, nullptr,
        [](void *, const fw::Command &cmd, fw::CommandResult &result) noexcept {
            s_linkRound.verbs.at(s_linkRound.count++) = cmd.verb;
            if (cmd.target == id(ModuleKind::kStorage)) {
                appContext().storage.onCommand(cmd, result);
            } else {
                appContext().bt_link.onCommand(cmd, result);
            }
        }};
    static constexpr fw::ModuleOps kIoOps{
        nullptr, nullptr, nullptr,
        [](void *, const fw::Command &cmd, fw::CommandResult &) noexcept {
            s_ioRound.verbs.at(s_ioRound.count++) = cmd.verb;
        }};
    static constinit std::array<fw::Module, 3> modules{{
        {"store", id(ModuleKind::kStorage), kLink, 0U, nullptr, &kLinkOps},
        {"link", id(ModuleKind::kBtLink), kLink, 0U, nullptr, &kLinkOps},
        {"gnss", id(ModuleKind::kGnss), kIo, 0U, nullptr, &kIoOps},
    }};
    static constinit rtos::Executor link{};
    static constinit rtos::Executor io{};
    static constinit rtos::ExecutorStorage<4096, 8> linkStorage{};
    static constinit rtos::ExecutorStorage<4096, 8> ioStorage{};
    const rtos::ExecutorConfig linkCfg{.name = "save_link",
                                       .id = kLink,
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    const rtos::ExecutorConfig ioCfg{.name = "save_io",
                                     .id = kIo,
                                     .yieldTicks = 0U,
                                     .wait = &waitExecutorRound,
                                     .waitCtx = &s_ioRound};
    CHECK(fw::isOk(ctx.storage.init()));
    CHECK(fw::isOk(link.init(linkCfg, modules, viewOf(linkStorage))));
    CHECK(fw::isOk(io.init(ioCfg, modules, viewOf(ioStorage))));
    CHECK(fw::isOk(link.start()));
    CHECK(fw::isOk(io.start()));
    s_linkRound.ready.acquire();
    s_ioRound.ready.acquire();
    ctx.linkExecutor = &link;
    ctx.ioExecutor = &io;
    s_gpioLevels[25] = 1;

    // 控制台已准入的信任命令在等待回执期间关闭设置门。命令必须仍能落盘。
    fw::Command trust{.target = id(ModuleKind::kBtLink), .verb = kTrust, .argLen = core::kAddrLen};
    std::ranges::copy(kAlarm.bytes, trust.args.begin());
    fw::CommandResult result{};
    s_consoleDelay = +[]() noexcept {
        CHECK(power::s_power_requests.settingsSubmitted());
        CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
        pollPower(3U); // 发出两个队尾凭据，队列消费由测试控制。
        CHECK(appContext().data.powerStatus.read().shutdownStage == board::ShutdownStage::kSave);
        runExecutorRound(s_linkRound);
    };

    rtos::Ticket gga{};
    CHECK(fw::isOk(io.post(fw::Command{.target = id(ModuleKind::kGnss), .verb = kSetGga},
                           rtos::Caller::kWeb, gga)));
    CHECK(submitRawTo(link, ModuleKind::kBtLink, nullptr, trust, result));
    CHECK(fw::isOk(result.status) && s_saved_count == 1U && s_saved[0] == kAlarm.bytes);
    CHECK(!submitRawTo(link, ModuleKind::kBtLink, nullptr, trust, result));
    CHECK(!submitRawTo(io, ModuleKind::kGnss, nullptr,
                       fw::Command{.target = id(ModuleKind::kGnss), .verb = kSetGga}, result));
    CHECK(!submitRawTo(io, ModuleKind::kGnss, nullptr,
                       fw::Command{.target = id(ModuleKind::kGnss), .verb = kSetOut}, result));
    CHECK(s_linkRound.count == 2U && s_linkRound.verbs[0] == kTrust &&
          s_linkRound.verbs[1] == StorageModule::kSaveFence);
    CHECK(s_gpio4Presses == 0U && s_restarts == 0U);

    if (timeout) {
        pollPower(300U);
        CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    }
    runExecutorRound(s_ioRound);
    CHECK(io.poll(gga, result) == rtos::PollState::kDone);
    CHECK(s_ioRound.count == (timeout ? 1U : 2U) && s_ioRound.verbs[0] == kSetGga);
    CHECK(timeout || s_ioRound.verbs[1] == kIoFence);
    s_gpioLevels[25] = 0;
    pollPower(35U);
    CHECK(s_gpio4Presses == 0U && s_restarts == 1U);
}

/** @brief 交给 UART 前观察最后一条日志已离开环。 @param text: 待输出文本。 @param len: 文本长度。 */
void observeLastPowerLog(const char *text, size_t len) noexcept
{
    if (std::string_view{text, len}.find("restarting") == std::string_view::npos) {
        return;
    }
    auto &ctx = app::appContext();
    CHECK(ctx.debug.logRingUsed() == 0U && !ctx.debug.logOutputIdle());
    pollPower(3U);
    CHECK(s_restarts == 0U);
}

/** @brief 模拟日志任务在 pop 与提交 UART 之间被抢占。 */
void powerLogDrain()
{
    using namespace app;
    setupPower(board::BootMode::kChargeStandby);
    auto &debug = appContext().debug;
    std::array<fw::TraceEvent, DebugModule::kRingEvents> trace{};
    std::array<uint8_t, DebugModule::kLogRingBytes> log{};
    std::array<StackType_t, DebugModule::kTaskStackBytes / sizeof(StackType_t)> stack{};
    CHECK(fw::isOk(debug.bindStorage({trace, log, stack})));
    CHECK(fw::isOk(debug.init()));
    CHECK(fw::isOk(debug.attachLog()));
    pollPower(4U);
    s_gpioLevels[18] = 0;
    pollPower(251U);
    s_gpioLevels[25] = 1;
    pollPower(3U);
    CHECK(s_restarts == 0U && !debug.logOutputIdle());
    cli::setOutSink(&observeLastPowerLog, false);
    CHECK(ModuleTestAccess::pumpLogs());
    cli::setOutSink(nullptr, false);
    CHECK(debug.logOutputIdle() && s_restarts == 0U);
    pollPower(1U);
    CHECK(s_restarts == 1U);
}

/**
 * @brief 回归：4G 长收尾（约 2000 ms 且完成轮才打日志）不得让 log_drain 误报超时（N1 HIL）。
 * @note log_drain 须在其它 kQuiesce 参与者完成后才开始并起算 150 ms；
 *       "device powered down" 必须晚于长参与者的完成日志，总耗时不超过 PW1 原上限。
 */
void powerLogDrainAfterLongNetQuiesce()
{
    using namespace app;
    power::clearExtraShutdownParticipants();
    struct LongState {
        uint32_t beginClockMs = 0U;
        bool logged = false;
    };
    static LongState state{};
    state = LongState{};
    const auto onBegin = [](board::ShutdownStage /*stage*/, uint32_t /*deadlineMs*/,
                            void *arg) noexcept {
        // 由本测试显式绑定为 LongState*。
        static_cast<LongState *>(arg)->beginClockMs = s_clock.load();
    };
    const auto checkDone = [](void *arg) noexcept {
        // 由本测试显式绑定为 LongState*。
        auto *st = static_cast<LongState *>(arg);
        if ((s_clock.load() - st->beginClockMs) < 1800U) {
            return false;
        }
        if (!st->logged) {
            st->logged = true; // 完成轮才产出日志，模拟 4G 断电收尾日志
            FW_LOGI(fw::TraceCat::kSys, "net power done marker");
        }
        return true;
    };
    CHECK(power::registerShutdownParticipant(power::ShutdownParticipant{
              .name = "test_net_long",
              .begin = onBegin,
              .isDone = checkDone,
              .userCtx = &state,
              .stage = board::ShutdownStage::kQuiesce,
              .milestone = power::ShutdownMilestone::kNetPower,
          }) == fw::Status::kOk);

    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    std::array<fw::TraceEvent, DebugModule::kRingEvents> trace{};
    std::array<uint8_t, DebugModule::kLogRingBytes> log{};
    std::array<StackType_t, DebugModule::kTaskStackBytes / sizeof(StackType_t)> stack{};
    CHECK(fw::isOk(ctx.debug.bindStorage({trace, log, stack})));
    CHECK(fw::isOk(ctx.debug.init()));
    CHECK(fw::isOk(ctx.debug.attachLog()));
    CapturedLogBuf captured{};
    s_capturedLog = &captured;
    cli::setOutSink(&captureLogSink, false);
    s_gpioLevels[25] = 1;

    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    const uint32_t startMs = s_clock.load();
    // 每个 10 ms 轮后泵日志，模拟日志任务正常排空；到 PW1 断电（kCutPower 后 GPIO4 动作或重启）为止。
    for (uint32_t i = 0U; i < 600U && s_restarts == 0U && s_gpio4Presses == 0U; ++i) {
        pollPower(1U);
        (void)ModuleTestAccess::pumpLogs();
    }
    const uint32_t totalMs = s_clock.load() - startMs;
    (void)ModuleTestAccess::pumpLogs();
    const std::string_view logs{captured.data.data(), captured.len};
    CHECK(state.logged);
    CHECK(logs.find("timeout pending=log_drain") == std::string_view::npos);
    const size_t markerPos = logs.find("net power done marker");
    const size_t poweredDownPos = logs.find("device powered down");
    CHECK(markerPos != std::string_view::npos && poweredDownPos != std::string_view::npos);
    CHECK(poweredDownPos > markerPos);
    // 总时长不超过原 PW1 上限：保存 3 s + 静默（净 2 s + 150 ms 排空）+ 余量。
    CHECK(totalMs < (board::kShutdownSaveTimeoutMs + 2500U));
    cli::setOutSink(nullptr, false);
    s_capturedLog = nullptr;
    power::clearExtraShutdownParticipants();
}

/** @brief 复现切断入口 REG08 争用，检查下一轮重试且无 GPIO4 高沿。 */
void powerBusyAtCut()
{
    using namespace app;
    s_chargerReg = 0U;
    s_usbGpioConfigFails = true;
    s_gpioLevels[2] = 1;
    s_gpioLevels[25] = 1;
    setupPower(board::BootMode::kNormal);
    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(3U);
    CHECK(appContext().data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    s_chargerReg = board::kSgmReg08PgBit;
    s_gpioLevels[25] = 0;
    s_chargerBusy = true;
    pollPower(4U);
    CHECK(appContext().data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    CHECK(s_gpioLevels[4] == 0 && s_gpio4Presses == 0U && s_restarts == 0U);
    const auto reads = s_chargerReads;
    s_chargerBusy = false;
    pollPower(1U);
    CHECK(s_chargerReads == reads + 1U && appContext().data.powerStatus.read().usbPresent);
    pollPower(15U);
    CHECK(s_gpio4Presses == 0U && s_restarts == 1U);
}

/**
 * @brief 查询手机 0x03 并校验供电来源与电量字节
 * @param onBattery: 预期的电池供电标记
 * @param batteryPct: 预期的电量字节
 */
void checkBatteryReport(uint8_t onBattery, uint8_t batteryPct)
{
    using namespace app;
    const size_t index = s_write_calls;
    append(0U, 0x03U, 0U, proto::msg_type::kQuery);
    dirty(0U);
    uint32_t tick = s_clock;
    link_round(tick);
    CHECK(s_write_calls == index + 1U);
    proto::FrameParser parser{};
    proto::FrameView reply{};
    bool gotFrame = false;
    for (size_t i = 0U; i < s_write_sizes[index]; ++i) {
        if (parser.feed(s_write_bytes[index][i], reply) == proto::ParseResult::kFrame) {
            gotFrame = true;
        }
    }
    CHECK(gotFrame && reply.msgId == 0x03U && reply.payload.size() == 16U);
    if (gotFrame && reply.payload.size() == 16U) {
        CHECK(reply.payload[0] == onBattery && reply.payload[2] == batteryPct);
    }
}

/** @brief 持续低电时插 USB 取消计时；拔出后重新计满并进入 B2 保存阶段。 */
void powerLowBattery()
{
    using namespace app;
    s_batteryMv = 3390U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    const auto initial = ctx.data.powerStatus.read();
    CHECK(initial.batteryMv == 3390U && initial.batteryPct == 5U);
    CHECK(!initial.usbPresent && initial.usbSource == board::UsbSource::kGpio);
    open(1U, kPhone);
    checkBatteryReport(1U, 5U);
    pollPower(1200U, 100U);
    s_gpioLevels[27] = 1;
    pollPower(1205U, 100U);
    checkBatteryReport(0U, 5U);
    CHECK(power::s_power_requests.canScheduleRestart());
    s_gpioLevels[27] = 0;
    pollPower(1200U, 100U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(2U, 100U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kSave);
    CHECK(!power::s_power_requests.canScheduleRestart());
}

/** @brief 即使 GPIO27 有效也按 2 s 轮询；REG08 忙和通信失败保留上次充电状态。 */
void powerBatteryChargerPolling()
{
    using namespace app;
    constexpr uint8_t kPg = board::kSgmReg08PgBit;
    constexpr unsigned kShift = board::kSgmReg08ChrgShift;
    s_batteryMv = 3600U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    setupPower(board::BootMode::kNormal);
    auto &pwr = appContext().data.powerStatus;
    CHECK(s_chargerReads == 1U && pwr.read().batteryPct == 30U);

    s_gpioLevels[27] = 1;
    s_chargerReg = kPg | (2U << kShift);
    s_batteryMv = 4200U;
    pollPower(199U);
    CHECK(s_chargerReads == 1U && pwr.read().batteryRawPct == 100U && pwr.read().batteryPct == 30U);
    pollPower(1U);
    const auto charging = pwr.read();
    CHECK(s_chargerReads == 2U && charging.usbSource == board::UsbSource::kGpio);
    CHECK(charging.chargeDetectKind == board::ChargeDetectKind::kI2cCharger);
    CHECK(charging.charging && !charging.chargeFull && charging.batteryPct == 30U);

    s_chargerBusy = true;
    s_chargerReg = kPg | (3U << kShift);
    pollPower(200U);
    CHECK(s_chargerReads == 3U && pwr.read().charging && !pwr.read().chargeFull);
    s_chargerBusy = false;
    s_chargerReadFails = true;
    pollPower(1U);
    CHECK(s_chargerReads == 4U && !pwr.read().chargerOk && pwr.read().charging);
    s_chargerReadFails = false;
    pollPower(199U);
    CHECK(s_chargerReads == 4U && !pwr.read().chargeFull);
    pollPower(1U);
    CHECK(s_chargerReads == 5U && pwr.read().chargeFull && pwr.read().batteryPct == 100U);

    s_gpioLevels[27] = 0;
    pollPower(1U);
    s_gpioLevels[27] = 1;
    pollPower(1U);
    CHECK(s_chargerReads == 5U && !pwr.read().chargeFull && pwr.read().batteryPct == 99U);
}

/** @brief 无充电状态信号的板型插电冻结，拔电保持期间 PW1 从首个低电均值起满 120 s 关机，并先发布低电标志。 */
void powerBatteryUsbAdcSafety()
{
    using namespace app;
    auto profile = *board::byId(board::BoardId::kP2V141);
    profile.powerKey.chgStatReliable = false;
    s_chargerReady = false;
    s_chargerReg = 0U;
    s_gpioLevels[2] = 1;
    s_gpioLevels[25] = 1;
    s_batteryMv = 3600U;
    setupPower(board::BootMode::kNormal, &profile);
    auto &pwr = appContext().data.powerStatus;
    CHECK(pwr.read().chargeDetectKind == board::ChargeDetectKind::kUsbAdcOnly);
    s_gpioLevels[27] = 1;
    s_batteryMv = 4200U;
    pollPower(121U);
    const auto usb = pwr.read();
    CHECK(usb.charging && !usb.chargeFull && usb.batteryPct == 30U);
    CHECK(usb.chargeJumpMv == 500U && usb.batteryRawPct == 100U && s_chargerReads == 0U);

    power::setSimulatedBatteryPct(100U);
    pollPower(1U);
    CHECK(pwr.read().chargeFull && !pwr.read().charging && pwr.read().batteryPct == 100U);
    power::setSimulatedBatteryPct(39U);
    pollPower(1U);
    CHECK(!pwr.read().chargeFull && pwr.read().charging && pwr.read().batteryPct == 39U);
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    pollPower(21U);
    const auto beforeUnplug = pwr.read();
    CHECK(beforeUnplug.charging && beforeUnplug.batteryPct == 30U);

    s_batteryMv = 3390U;
    s_gpioLevels[27] = 0;
    for (unsigned n = 0; n < 130U && pwr.read().batteryRawPct != 5U; ++n) {
        pollPower(1U);
    }
    CHECK(pwr.read().batteryRawPct == 5U && pwr.read().batteryPct == beforeUnplug.batteryPct);
    CHECK(!pwr.read().batteryLow);
    pollPower(299U, 100U);
    CHECK(!pwr.read().batteryLow);
    pollPower(1U, 100U);
    CHECK(pwr.read().batteryLow && pwr.read().batteryPct == 5U);
    pollPower(899U, 100U);
    pollPower(1U, 99U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(1U, 1U);
    CHECK(pwr.read().lastShutdown == board::ShutdownReason::kLowBattery);
}

/** @brief RN9523 板（I2C 无应答）默认走 STAT，GPIO2 开内部上拉；CHG# 由低变高并静默 10 s 才报满。 */
void powerBatteryStatPin()
{
    using namespace app;
    s_chargerReady = false;
    s_chargerReg = board::kSgmReg08PgBit;
    s_gpioLevels[2] = 0;
    s_gpioLevels[25] = 1;
    s_batteryMv = 4300U;
    setupPower(board::BootMode::kNormal);
    CHECK(s_gpioPullUps == (1ULL << 2U));
    auto &pwr = appContext().data.powerStatus;
    CHECK(pwr.read().chargeDetectKind == board::ChargeDetectKind::kStatPin);
    const uint8_t boot = pwr.read().batteryPct;
    CHECK(pwr.read().usbPresent && !pwr.read().charging && !pwr.read().chargeFull);
    pollPower(201U);
    CHECK(pwr.read().charging && !pwr.read().chargeFull && pwr.read().batteryPct == boot);
    s_gpioLevels[2] = 1;
    pollPower(1000U);
    CHECK(!pwr.read().chargeFull && s_chargerReads == 0U);
    pollPower(1U);
    CHECK(pwr.read().chargeFull && !pwr.read().charging && pwr.read().batteryPct == 100U);
}

/** @brief 验证运行期 ADC 失败清空电量、上报 0xFF，恢复后重新计满 120 s。 */
void powerBatteryReadFailure()
{
    using namespace app;
    s_batteryMv = 3390U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    setupPower(board::BootMode::kNormal);
    auto &ctx = appContext();
    open(1U, kPhone);
    checkBatteryReport(1U, 5U);
    pollPower(1190U, 100U);
    s_batteryReadFails = true;
    pollPower(130U);
    const auto invalid = ctx.data.powerStatus.read();
    CHECK(invalid.batteryMv == 0U && invalid.batteryPct == 0xFFU);
    CHECK(invalid.shutdownStage == board::ShutdownStage::kIdle);
    checkBatteryReport(1U, 0xFFU);

    s_batteryReadFails = false;
    for (unsigned i = 0U; i < 130U && ctx.data.powerStatus.read().batteryPct == 0xFFU; ++i) {
        pollPower(1U);
    }
    CHECK(ctx.data.powerStatus.read().batteryPct == 5U);
    pollPower(1199U, 100U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(2U, 100U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kSave);
}

/**
 * @brief 验证 USB 未知或充电待机均可阻止持续低电关机
 * @param mode: 正常模式测试 USB 未知，待机模式测试已知无 USB
 */
void powerLowBatteryInhibited(app::board::BootMode mode)
{
    using namespace app;
    const bool unknownUsb = mode == board::BootMode::kNormal;
    s_batteryMv = 3390U;
    s_chargerReg = 0U;
    s_chargerReady = !unknownUsb;
    s_usbGpioConfigFails = unknownUsb;
    s_gpioLevels[2] = 1;
    s_gpioLevels[25] = 1;
    setupPower(mode);
    pollPower(1215U, 100U);
    const auto snapshot = appContext().data.powerStatus.read();
    CHECK(snapshot.batteryPct == 5U && !snapshot.usbPresent);
    CHECK(snapshot.usbSource == (unknownUsb ? board::UsbSource::kStat : board::UsbSource::kGpio));
    CHECK(snapshot.shutdownStage == board::ShutdownStage::kIdle);
    CHECK(power::s_power_requests.shutdownReason() == board::ShutdownReason::kNone);
    CHECK((s_chargerReads == 0U) == unknownUsb && s_restarts == 0U);
}

/** @brief 验证新电量使用 20 点 [10..15] 上半稳健均值，可剔除 50% 4G 脉冲谷值与 20% 高尖峰。 */
void powerBatteryMedian()
{
    using namespace app;
    s_batteryMv = 3390U;
    setupPower(board::BootMode::kNormal);
    auto &powerStatus = appContext().data.powerStatus;
    CHECK(powerStatus.read().batteryMv == 3390U);
    pollPower(99U);
    s_batteryMv = 4400U;
    pollPower(1U);
    s_batteryMv = 3750U;
    pollPower(18U);
    CHECK(powerStatus.read().batteryMv == 3390U);
    pollPower(1U);
    const auto filtered = powerStatus.read();
    CHECK(filtered.batteryMv == 3750U && filtered.batteryRawPct == 60U);
    // 默认带 USB 冷启动：显示值扣除 180 mV 默认插电偏置，且不随滤波电压跳到 60% 而跃升。
    CHECK(filtered.batteryPct == board::batteryPercent(3390U - 180U));

    // 10 个 4G 发射压降谷值（50%）+ 6 个稳态值 + 4 个高尖峰（20%）：[10..15] 稳健均值不受谷值与尖峰影响。
    pollPower(99U);
    s_batteryMv = 3400U;
    pollPower(10U);
    s_batteryMv = 3750U;
    pollPower(6U);
    s_batteryMv = 4400U;
    pollPower(4U);
    CHECK(powerStatus.read().batteryMv == 3750U && powerStatus.read().batteryRawPct == 60U);

    // 精确验证 [10..15] 切片均值：(3700+3710+3720+3730+3740+3750)/6 = 3725 mV。
    pollPower(99U);
    s_batteryMv = 3300U;
    pollPower(10U);
    for (uint32_t mv = 3700U; mv <= 3750U; mv += 10U) {
        s_batteryMv = mv;
        pollPower(1U);
    }
    s_batteryMv = 4300U;
    pollPower(4U);
    CHECK(powerStatus.read().batteryMv == 3725U);
}

/** @brief 验证慢轮询的有效样本可维持低电计时，采样中断超期后重新起算。 */
void powerBatteryFreshness()
{
    using namespace app;
    s_batteryMv = 3390U;
    s_chargerReg = 0U;
    s_gpioLevels[25] = 1;
    setupPower(board::BootMode::kNormal);
    pollPower(476U, 250U);
    CHECK(power::s_power_requests.canScheduleRestart());
    // 两秒内无成功采样，即使本轮恢复 ADC，也要重新累积 120 s。
    pollPower(1U, 2000U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(479U, 250U);
    CHECK(power::s_power_requests.canScheduleRestart());
    pollPower(3U, 250U);
    CHECK(appContext().data.powerStatus.read().shutdownStage == board::ShutdownStage::kSave);
}

/** @brief 验证保存截止先拦重试，扫描提交拥塞下仍断电，30 s 后恢复写和 BT。 */
void powerTimeoutRecovery()
{
    using namespace app;
    setupPower(board::BootMode::kNormal);
    uint32_t traceElapsed = 0U;
    const auto traceShutdownAbort = [](void *data, const fw::TraceEvent &event) noexcept {
        if (event.cat == fw::TraceCat::kSys &&
            event.code == static_cast<uint8_t>(PowerTrace::kShutdownAbort)) {
            // traceInstall 原样转发本场景提供的 uint32_t 指针。
            *static_cast<uint32_t *>(data) = event.b;
        }
    };
    CHECK(fw::isOk(fw::traceInstall(traceShutdownAbort, &traceElapsed, &rtos::nowMs)));
    fw::traceSetMask(fw::traceBit(fw::TraceCat::kSys));
    auto &ctx = appContext();
    s_gpioLevels[25] = 1;
    s_scanResult = ESP_ERR_NOT_FINISHED;
    ctx.storage.markWhitelistDirty(std::array{kAlarm}, s_clock);
    s_store_result = ESP_FAIL;
    CHECK(power::requestShutdown(board::ShutdownReason::kKey));
    pollPower(2U);
    const uint32_t saveStart = s_clock;
    static_cast<void>(ctx.storage.poll(saveStart));
    CHECK(s_store_calls == 1U && ctx.storage.hasPendingWrites());
    // Storage 先轮询，精确到保存截止 tick 时重试恰好到期。
    s_clock = saveStart + board::kShutdownSaveTimeoutMs;
    s_store_result = ESP_OK;
    static_cast<void>(ctx.storage.poll(s_clock));
    CHECK(s_store_calls == 1U && ctx.storage.hasPendingWrites());
    static_cast<void>(ctx.power.poll(s_clock));
    CHECK(!ctx.bt_link.powerPauseDone() && s_scanCalls == 1U);
    open(1U, kPhone);
    CHECK(s_disconnectCalls == 1U);
    pollPower(15U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    CHECK(s_gpioLevels[4] == 1 && s_restarts == 0U);
    static_cast<void>(ctx.storage.poll(s_clock));
    CHECK(s_store_calls == 1U);
    const uint32_t cutStart = s_clock;
    s_clock = cutStart + board::kShutdownCutTimeoutMs - 10U;
    static_cast<void>(ctx.power.poll(s_clock));
    CHECK(s_gpioLevels[4] == 1);
    pollPower(1U);
    CHECK(s_gpioLevels[4] == 0 &&
          ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kIdle);
    CHECK(traceElapsed == board::kShutdownCutTimeoutMs);
    CHECK(s_restarts == 0U && power::s_power_requests.canScheduleRestart());
    s_scanResult = ESP_OK;
    static_cast<void>(ctx.bt_link.poll(s_clock));
    CHECK(!s_scanModePaused);
    open(1U, kPhone);
    CHECK(s_disconnectCalls == 1U);
    static_cast<void>(ctx.storage.poll(s_clock));
    CHECK(s_store_calls == 2U && !ctx.storage.hasPendingWrites());
    CHECK(power::requestShutdown(board::ShutdownReason::kConsole));
    pollPower(3U);
    CHECK(ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    CHECK(s_scanModePaused);
}

/** @brief 白名单清表实际走手机协议，验证失败码、RAM 和已写 NVS。 @param admitted: 关门前发送。 */
void powerPhoneWhitelist(bool admitted)
{
    using namespace app;
    s_saved[0] = kAlarm.bytes;
    s_saved_count = 1U;
    setup(std::array{kAlarm});
    appContext().bootConfig.userNvsReady = true;
    open(1U, kPhone);
    if (!admitted) {
        CHECK(power::s_power_requests.requestShutdown(board::BootMode::kNormal,
                                                      board::ShutdownReason::kKey));
    }
    const std::array<uint8_t, 1> clear{0U};
    append(0U, 0x44U, 0U, proto::msg_type::kSet, clear);
    dirty(0U);
    uint32_t tick = s_clock;
    link_round(tick);
    CHECK(s_write_calls == 1U);
    proto::FrameParser parser{};
    proto::FrameView reply{};
    for (const uint8_t byte : std::span{s_write_bytes[0]}.first(s_write_sizes[0])) {
        static_cast<void>(parser.feed(byte, reply));
    }
    const uint8_t expected = admitted ? 1U : 2U;
    CHECK(reply.msgId == 0x44U && reply.payload.size() == 2U && reply.payload[0] == expected &&
          reply.payload[1] == expected);
    CHECK(s_link_manager.whitelist().empty() == admitted);
    CHECK(s_whitelist_pending == admitted && power::s_power_requests.settingsSubmitted());
    if (admitted) {
        CHECK(power::s_power_requests.requestShutdown(board::BootMode::kNormal,
                                                      board::ShutdownReason::kKey));
    }
    persistWhitelist(s_clock, admitted);
    CHECK(s_store_calls == (admitted ? 1U : 0U));
    CHECK(s_saved_count == (admitted ? 0U : 1U));

    s_link_manager.pairOpen(s_clock);
    open(2U, kOtherAlarm);
    std::array<uint8_t, 8U> hello{};
    append(1U, core::kHelloMsgId, proto::sender::kAlarm, proto::msg_type::kPush, hello);
    dirty(1U);
    link_round(tick);
    CHECK(s_link_manager.whitelist().size() == s_saved_count && !s_whitelist_pending);
    CHECK(!ModuleTestAccess::writePhoneJsonServer(s_clock));
    CHECK(!appContext().storage.hasPendingWrites());
}

/** @brief 蓝牙静默等待 CLOSE、拒绝晚到 OPEN，关机回退后接受新连接。 */
void powerBtPause()
{
    using namespace app;
    setup();
    auto &link = appContext().bt_link;
    open(1U, kPhone);
    link.setPowerPaused(true);
    CHECK(s_disconnectCalls == 1U);
    CHECK(!link.powerPauseDone());
    open(2U, kOtherAlarm);
    CHECK(s_disconnectCalls == 2U);
    event(SPP_SERVER_EVT_CLOSE, 1U);
    link.wait(0U);
    CHECK(link.powerPauseDone());
    link.setPowerPaused(false);
    open(1U, kPhone);
    CHECK(s_disconnectCalls == 2U);
    CHECK(!link.powerPauseDone());
}

/** @brief 验证真实路由、协议协商、事件边沿与句柄复用。 @note 主机 SPP 替身。 */
void speakerSession()
{
    using namespace app;
    setup(std::array{kAlarm});
    open(1U, kAlarm);
    uint32_t tick = s_clock;
    const auto send = [&](uint16_t id, std::span<const uint8_t> data) {
        append(0U, id, proto::sender::kAlarm, proto::msg_type::kPush, data);
        dirty(0U);
        link_round(tick);
    };
    // 心跳 [2] 电量 66、[3] 本地状态 0、[4] v2 power_flags = 充电|USB。
    const std::array<uint8_t, 8> hb{0, 0, 66, 0, 3, 0, 0, 0};
    send(0x41U, hb);
    std::array<uint8_t, 36> hello{2, 1, 0x71, 1};
    std::ranges::copy(std::string_view{"ES-1.2.3"}, hello.begin() + 4);
    std::ranges::copy(std::string_view{"SPK0001"}, hello.begin() + 16);
    hello[32] = 4U;
    send(SPK_HELLO, hello);
    link_round(tick);
    CHECK(s_write_calls >= 3U);
    if (s_write_calls < 3U) {
        return;
    }
    const auto n = s_write_calls;
    CHECK(s_write_bytes[n - 3][4] == SPK_HELLO && s_write_bytes[n - 3][21] == 1U);
    // SPK1：P2 未显式设置喇叭参数时握手后只发 0xB3 QUERY（type 0x00、空载荷），不下发 SET。
    CHECK(s_write_bytes[n - 2][4] == SPK_PARAMS &&
          s_write_bytes[n - 2][proto::kOfsType] == proto::msg_type::kQuery &&
          s_write_sizes[n - 2] == DEV_PROTO_HEADER_LEN + DEV_PROTO_CRC_LEN);
    CHECK(s_write_sizes[n - 1] == 48U && s_write_bytes[n - 1][18] == 2U);
    CHECK(speaker::s_state.queryPending && !speaker::s_state.queried);
    // 喇叭回读：上位机设的音量 55、断链延时 20 s 成为生效值，来源为喇叭。
    auto readback = spk_params_t SPK_DEFAULTS;
    readback.volume = 55U;
    readback.delay_s = 20U;
    std::array<uint8_t, SPK_PARAMS_LEN> readbackBytes{};
    CHECK(spk_encode_params(&readback, readbackBytes.data(), readbackBytes.size()) ==
          SPK_PARAMS_LEN);
    append(0U, SPK_PARAMS, proto::sender::kAlarm, proto::msg_type::kQueryRes, readbackBytes);
    dirty(0U);
    link_round(tick);
    CHECK(speaker::s_state.queried && !speaker::s_state.queryPending &&
          speaker::s_state.readbackValid && speaker::s_state.readback.volume == 55U);
    link_round(tick); // 快照在每轮 pollSpeaker 发布，比 RX 处理晚一轮。
    {
        const auto snap = appContext().data.speakerStatus.read();
        CHECK(snap.link == SpeakerLink::kOnlineV2 && snap.mac == kAlarm);
        CHECK(snap.proto == 2U && snap.caps == 0x0171U && snap.tones == 4U);
        CHECK(std::string_view(snap.fw.data(), 8U) == "ES-1.2.3" &&
              std::string_view(snap.serial.data(), 7U) == "SPK0001");
        CHECK(snap.battery == 66U && snap.localState == 0U && snap.powerFlags == 3U &&
              snap.heartbeatValid);
        CHECK(snap.paramsSrc == SpeakerParamsSrc::kSpeaker && snap.params.volume == 55U &&
              snap.params.delay_s == 20U);
        // 0x45 编码与快照一致。
        const auto reply = speaker_status::encodePhone(snap, snap.heartbeatMs);
        CHECK(reply[0] == 1U && reply[1] == 3U && reply[2] == 66U && reply[4] == 3U &&
              reply[6] == 0x71U && reply[7] == 0x01U && reply[8] == 4U && reply[9] == 1U &&
              reply[10] == 7U && reply[15] == 12U && reply[16] == 'E' && reply[28] == 'S' &&
              reply[44] == 55U && reply[62] == 0U && reply[63] == 0U);
    }
    // 回归：手机等其他会话发帧覆写 s_speaker.current 后，快照仍保持 kOnlineV2 与 powerFlags。
    {
        const auto savedCurrent = core::s_speaker.current;
        core::s_speaker.current = core::SessionHandle{0xFFFFU};
        link_round(tick);
        const auto snap = appContext().data.speakerStatus.read();
        CHECK(snap.link == SpeakerLink::kOnlineV2 && snap.powerFlags == 3U);
        core::s_speaker.current = savedCurrent;
    }
    // 回读不会触发 SET：再跑若干轮也只有 0x40。
    const auto afterQuery = s_write_calls;
    s_clock += speaker::kParamRetryMs;
    tick = s_clock;
    link_round(tick);
    for (size_t i = afterQuery; i < s_write_calls; ++i) {
        CHECK(s_write_bytes[i][4] != SPK_PARAMS);
    }
    // P2 显式设置后转为下发 SET；C03：未收到 0xB3 ACK 时到期重试；收到成功应答 (code=1) 后停止重试。
    appContext().data.speakerParamsExplicit.store(true);
    appContext().data.speakerParams.write(readback);
    link_round(tick);
    CHECK(s_write_bytes[s_write_calls - 2U][4] == SPK_PARAMS &&
          s_write_bytes[s_write_calls - 2U][proto::kOfsType] == proto::msg_type::kSet &&
          s_write_bytes[s_write_calls - 2U][20] == 55U);
    const std::array<uint8_t, 2> paramsOk{1U, 1U};
    append(0U, SPK_PARAMS, proto::sender::kAlarm, proto::msg_type::kSetRes, paramsOk);
    dirty(0U);
    link_round(tick);
    CHECK(speaker::s_state.acked && speaker::s_state.retries == 0U);
    link_round(tick);
    CHECK(appContext().data.speakerStatus.read().paramsSrc == SpeakerParamsSrc::kP2Acked);
    const auto nBase = s_write_calls;
    // C01/C12：通过 FenceAlarmSnapshot 驱动外置喇叭；仅光模式 (audible=false) 下 level 置 0 保持静默。
    appContext().data.fenceAlarm.write({.slot = 3U,
                                        .warnType = 1U,
                                        .activeOutputs = 5U,
                                        .sound = 2U,
                                        .hasAlarm = true,
                                        .audible = true,
                                        .fixValid = true});
    s_alarm.setFence(1U);
    link_round(tick);
    CHECK(s_write_calls == nBase + 1U);
    const auto &v = s_write_bytes[nBase];
    CHECK(v[23] == 2U && v[36] == 1U && v[37] == 3U && v[38] == 1U && v[42] == 2U);
    appContext().data.fenceAlarm.write({.slot = 3U,
                                        .warnType = 1U,
                                        .activeOutputs = 1U,
                                        .sound = 2U,
                                        .hasAlarm = true,
                                        .audible = false,
                                        .fixValid = true});
    link_round(tick);
    CHECK(s_write_calls == nBase + 2U);
    const auto &silent = s_write_bytes[nBase + 1];
    CHECK(silent[22] == 1U && silent[23] == 0U && silent[36] == 0U && silent[42] == 255U);
    appContext().data.remoteSpeaker.store(true);
    link_round(tick);
    CHECK(s_write_calls == nBase + 3U && s_write_bytes[nBase + 2][23] == 2U &&
          s_write_bytes[nBase + 2][36] == 255U && s_write_bytes[nBase + 2][42] == 255U &&
          s_write_bytes[nBase + 2][38] == 2U);
    auto params = spk_params_t SPK_DEFAULTS;
    params.volume = 72U;
    appContext().data.speakerParams.write(params);
    link_round(tick);
    CHECK(s_write_bytes[nBase + 3][4] == SPK_PARAMS && s_write_bytes[nBase + 3][20] == 72U &&
          !speaker::s_state.acked);
    // 未收到新版本 ACK，超过重试周期后重发一次，不阻断正常推送。
    const auto beforeRetry = s_write_calls;
    s_clock += speaker::kParamRetryMs;
    tick = s_clock;
    link_round(tick);
    CHECK(s_write_calls > beforeRetry && speaker::s_state.retries == 1U);
    append(0U, SPK_PARAMS, proto::sender::kAlarm, proto::msg_type::kSetRes, paramsOk);
    dirty(0U);
    link_round(tick);
    CHECK(speaker::s_state.acked && speaker::s_state.retries == 0U);
    fw::Command cmd{};
    cmd.verb = verb(LinkVerb::kSpeakerTest);
    cmd.argLen = SPK_TEST_LEN;
    cmd.args[0] = 3U;
    cmd.args[1] = 255U;
    cmd.args[2] = 4U;
    fw::CommandResult result{};
    appContext().bt_link.onCommand(cmd, result);
    CHECK(fw::isOk(result.status) && s_write_bytes[s_write_calls - 1U][4] == SPK_TEST);
    // C11：并发投递两个控制事件时按位掩码优先级依次发送，互不覆盖。
    speaker_ctrl::post(appContext().data.speakerEventMask, speaker_ctrl::kBitRestart);
    speaker_ctrl::post(appContext().data.speakerEventMask, speaker_ctrl::kBitPowerOff);
    link_round(tick);
    CHECK(s_write_bytes[s_write_calls - 2U][4] == SPK_CONTROL &&
          s_write_bytes[s_write_calls - 2U][20] == speaker_ctrl::kEventPowerOff);
    CHECK(s_write_bytes[s_write_calls - 1U][4] == SPK_CONTROL &&
          s_write_bytes[s_write_calls - 1U][20] == speaker_ctrl::kEventRestart);
    CHECK(s_link_manager.whitelistRemove(kAlarm) == core::WhitelistEdit::kDone);
    link_round(tick);
    CHECK(s_write_bytes[s_write_calls - 1U][4] == SPK_CONTROL &&
          s_write_bytes[s_write_calls - 1U][20] == 3U);
    CHECK(s_link_manager.whitelistAdd(kAlarm) == core::WhitelistEdit::kDone);
    spp_server_evt_t evt{};
    evt.type = SPP_SERVER_EVT_CLOSE;
    evt.handle = 1U;
    handleEvent(evt, s_clock);
    open(1U, kAlarm);
    append(0U, 0x40U, proto::sender::kAlarm, proto::msg_type::kQuery);
    dirty(0U);
    link_round(tick);
    CHECK(s_write_sizes[s_write_calls - 1U] == 40U);
    {
        // 重连后未发 HELLO：在线 v1，供电标志未知，身份保留上次值。
        const auto snap = appContext().data.speakerStatus.read();
        CHECK(snap.link == SpeakerLink::kOnlineV1 && snap.powerFlags == kSpeakerUnknown &&
              snap.tones == 4U && snap.mac == kAlarm);
    }
    evt.type = SPP_SERVER_EVT_CLOSE;
    evt.handle = 1U;
    handleEvent(evt, s_clock);
    link_round(tick);
    {
        // 断链：离线，电量/状态/供电标志 0xFF，身份与 MAC 保留，0x45 心跳间隔未知。
        const auto snap = appContext().data.speakerStatus.read();
        CHECK(snap.link == SpeakerLink::kOffline && snap.battery == kSpeakerUnknown &&
              snap.localState == kSpeakerUnknown && snap.powerFlags == kSpeakerUnknown &&
              snap.mac == kAlarm && snap.caps == 0x0171U && snap.level == 0U);
        const auto reply = speaker_status::encodePhone(snap, s_clock);
        CHECK(reply[1] == 1U && reply[2] == 0xFFU && reply[62] == 0xFFU && reply[63] == 0xFFU);
    }
    // SPK3：70 B HELLO 扩展在会话中保存并在断链后保留。
    open(1U, kAlarm);
    send(0x41U, hb);
    std::array<uint8_t, 70> hello70{2, 1, 0x71, 1};
    std::ranges::copy(std::string_view{"ES-1.2.3"}, hello70.begin() + 4);
    std::ranges::copy(std::string_view{"SPK0009"}, hello70.begin() + 16);
    hello70[32] = 4U;
    hello70[36] = 1U;
    hello70[37] = 1U;
    std::ranges::copy(std::string_view{"P2-SPK-09"}, hello70.begin() + 38);
    std::ranges::copy(std::string_view{"V1.0"}, hello70.begin() + 54);
    send(SPK_HELLO, hello70);
    link_round(tick);
    link_round(tick);
    {
        const auto snap = appContext().data.speakerStatus.read();
        CHECK(snap.identValid && snap.provisioned);
        CHECK(std::string_view(snap.serial.data(), 7U) == "SPK0009");
        CHECK(std::string_view(snap.pn.data(), 9U) == "P2-SPK-09");
        CHECK(std::string_view(snap.hw.data(), 4U) == "V1.0");
    }
    evt.type = SPP_SERVER_EVT_CLOSE;
    evt.handle = 1U;
    handleEvent(evt, s_clock);
    link_round(tick);
    {
        const auto snap = appContext().data.speakerStatus.read();
        CHECK(snap.link == SpeakerLink::kOffline);
        CHECK(snap.identValid && snap.provisioned);
        CHECK(std::string_view(snap.pn.data(), 9U) == "P2-SPK-09");
        CHECK(std::string_view(snap.hw.data(), 4U) == "V1.0");
    }
}

/** @brief SPK1 纯函数：0x45 四种链路状态字节、心跳间隔封顶与生效参数选择。 */
void speakerStatusEncode()
{
    using namespace app;
    SpeakerSnapshot none{};
    auto reply = speaker_status::encodePhone(none, 0U);
    CHECK(reply.size() == 97U && reply[0] == 1U && reply[1] == 0U && reply[2] == 0xFFU &&
          reply[3] == 0xFFU && reply[4] == 0xFFU && reply[9] == 0U && reply[61] == 0xFFU &&
          reply[62] == 0xFFU && reply[63] == 0xFFU && reply[96] == 0U);
    // 默认参数 16 B 落在 @44：volume 80、mute_s 300（小端 2C 01）、delay 10、lost_volume 255。
    CHECK(reply[44] == 80U && reply[48] == 0x2CU && reply[49] == 0x01U && reply[51] == 10U &&
          reply[52] == 255U);
    SpeakerSnapshot v2{};
    v2.link = SpeakerLink::kOnlineV2;
    v2.heartbeatValid = true;
    v2.heartbeatMs = 1000U;
    v2.level = 2U;
    v2.sound = 3U;
    reply = speaker_status::encodePhone(v2, 4500U);
    CHECK(reply[1] == 3U && reply[60] == 2U && reply[61] == 3U && reply[62] == 3U &&
          reply[63] == 0U);
    // 心跳间隔封顶 0xFFFE；uint32 回绕按无符号差计算。
    reply = speaker_status::encodePhone(v2, 1000U + 0x10000U * 1000U);
    CHECK(reply[62] == 0xFEU && reply[63] == 0xFFU);
    v2.heartbeatMs = 0xFFFFFC18U; // nowMs 回绕前 1 s
    reply = speaker_status::encodePhone(v2, 0U);
    CHECK(reply[62] == 1U && reply[63] == 0U);
    v2.link = SpeakerLink::kOnlineV1;
    v2.heartbeatValid = false;
    reply = speaker_status::encodePhone(v2, 0U);
    CHECK(reply[1] == 2U && reply[62] == 0xFFU);
    v2.link = SpeakerLink::kOffline;
    CHECK(speaker_status::encodePhone(v2, 0U)[1] == 1U);
    // 生效参数：显式设置取 P2；未设置且有回读取喇叭；未设置无回读取 P2（协议默认）。
    auto p2 = spk_params_t SPK_DEFAULTS;
    p2.volume = 72U;
    SpeakerSnapshot snap{};
    snap.params.volume = 55U;
    snap.paramsSrc = SpeakerParamsSrc::kSpeaker;
    CHECK(speaker_status::effectiveParams(true, p2, snap).volume == 72U);
    CHECK(speaker_status::effectiveParams(false, p2, snap).volume == 55U);
    snap.paramsSrc = SpeakerParamsSrc::kUnknown;
    CHECK(speaker_status::effectiveParams(false, p2, snap).volume == 72U);
    CHECK(speaker_status::sameSnapshot(snap, snap));
    auto changed = snap;
    changed.params.mute_s = 1U;
    CHECK(!speaker_status::sameSnapshot(snap, changed));
    // SPK3：HELLO 70 B 扩展解析（70 B、>70 B 多余忽略、36 B 旧格式、ext_ver=0、69 B 截断）。
    std::array<uint8_t, 74U> extBuf{};
    extBuf[36] = 1U;
    extBuf[37] = 1U;
    std::ranges::copy(std::string_view{"P2-BUZ-1.0"}, extBuf.begin() + 38);
    std::ranges::copy(std::string_view{"V1.0"}, extBuf.begin() + 54);
    speaker_status::HelloExt ext{};
    CHECK(speaker_status::decodeHelloExt(std::span{extBuf}.first(70U), ext));
    CHECK(ext.provisioned && std::string_view(ext.pn.data(), 10U) == "P2-BUZ-1.0" &&
          std::string_view(ext.hw.data(), 4U) == "V1.0");
    CHECK(speaker_status::decodeHelloExt(extBuf, ext)); // >70 B 多余字节忽略
    CHECK(!speaker_status::decodeHelloExt(std::span{extBuf}.first(36U), ext));
    CHECK(!speaker_status::decodeHelloExt(std::span{extBuf}.first(69U), ext));
    extBuf[36] = 0U;
    CHECK(!speaker_status::decodeHelloExt(std::span{extBuf}.first(70U), ext));
    // SPK3：0x45 首版即固定 97 B（@0=1、@44–@59 保持 0xB3 原样、@64 PN[16]、@80 HW[16]、@96 bit0=provisioned）。
    SpeakerSnapshot s3 = v2;
    s3.link = SpeakerLink::kOnlineV2;
    s3.identValid = true;
    s3.provisioned = true;
    std::ranges::copy(std::string_view{"P2-BUZ-1.0"}, s3.pn.begin());
    std::ranges::copy(std::string_view{"V1.0"}, s3.hw.begin());
    const auto s3Reply = speaker_status::encodePhone(s3, 0U);
    CHECK(s3Reply.size() == 97U && s3Reply[0] == 1U && s3Reply[59] == 0U && s3Reply[96] == 1U);
    CHECK(std::string_view(reinterpret_cast<const char *>(s3Reply.data() + 64), 10U) ==
          "P2-BUZ-1.0");
    CHECK(std::string_view(reinterpret_cast<const char *>(s3Reply.data() + 80), 4U) == "V1.0");
    auto s3Changed = s3;
    s3Changed.pn[0] = 'X';
    CHECK(!speaker_status::sameSnapshot(s3, s3Changed));
    // SPK3：离线保留 provisioned；未收到扩展（identValid=false）不置 provisioned。
    s3.link = SpeakerLink::kOffline;
    CHECK(speaker_status::encodePhone(s3, 0U)[96] == 1U);
    s3.identValid = false;
    CHECK(speaker_status::encodePhone(s3, 0U)[96] == 0U);
}

void rxFairness()
{
    using namespace app;
    const std::array whitelist{kAlarm};
    setup(whitelist);
    open(1U, kPhone);
    open(2U, kAlarm);
    // 30 条查询 (>512B 轮次字节预算) + ALARM 心跳：验证多帧连续 feed 与跨轮起点轮换公平性。
    for (size_t idx = 0U; idx < 30U; ++idx) {
        append(0U, static_cast<uint16_t>(idx + 1U), 0U, proto::msg_type::kQuery);
    }
    const std::array<uint8_t, 8> heartbeat{5, 0, 80, 0, 0, 0, 0, 0};
    append(1U, proto::alarm::kMsgHeartbeat, proto::sender::kAlarm, proto::msg_type::kPush,
           heartbeat);
    dirty(0U);
    dirty(1U);
    uint32_t tick = s_clock;
    const uint32_t start = s_clock;
    link_round(tick);
    // 支持单轮多帧连续消费，受 512B 字节预算限制而不是 1 帧上限。
    CHECK(s_write_calls > 1U && s_clock == start);
    CHECK(s_sessions[0].drainPending && s_input_offset[0] < s_input_size[0]);
    Command cmd{};
    cmd.id = CommandId::kAlarmSet;
    cmd.state = 1U;
    cmd.level = 2U;
    CHECK(s_command_queue.send(cmd, 0U));
    s_clock += app::kTickPeriodMs;
    // 第 2 轮起点轮换到 ALARM，优先投递心跳并响应命令，不让 PHONE 高频流饿死 ALARM。
    link_round(tick);
    CHECK(s_alarm.isOverride());
    CHECK(s_service->lastHeartbeat().has_value());
    if (s_service->lastHeartbeat().has_value()) {
        CHECK(s_service->lastHeartbeat()->seq == 5U);
    }
    for (size_t idx = 0U; idx < 6U && s_service->stats().framesRx < 31U; ++idx) {
        link_round(tick);
    }
    CHECK(s_service->stats().framesRx == 31U);
    CHECK(s_write_timeouts[0] == 0U);
}

void rxFastPartial()
{
    using namespace app;
    setup();
    open(1U, kPhone);
    for (size_t idx = 0U; idx < 10U; ++idx) {
        append(0U, 1U, 0U, proto::msg_type::kQuery);
    }
    dirty(0U);
    uint32_t tick = s_clock;
    // 多帧连续 feed：10 条小查询 (<=512B) 在首轮即可全部完成，无需等 10 轮。
    link_round(tick);
    CHECK(s_write_calls == 10U && s_poll_wait == 0U);
    CHECK(s_service->stats().framesRx == 10U);
    link_round(tick); // 非空标志直到 read=0 才清除。
    CHECK(!s_sessions[0].drainPending);

    append(0U, 1U, 0U, proto::msg_type::kQuery);
    const size_t full = s_input_size[0];
    s_input_size[0] -= 5U;
    dirty(0U);
    link_round(tick);
    CHECK(s_service->stats().framesRx == 10U);
    s_input_size[0] = full;
    dirty(0U);
    link_round(tick);
    CHECK(s_service->stats().framesRx == 11U);

    append(0U, 1U, 0U, proto::msg_type::kQuery);
    dirty(0U);
    s_read_delay = 20U; // 完成一次非阻塞读前发生抢占，整轮预算已耗尽。
    const uint32_t frames = s_service->stats().framesRx;
    link_round(tick);
    CHECK(s_service->stats().framesRx == frames);
    CHECK(s_sessions[0].rxOffset == 0U && s_sessions[0].rxSize > 0U);
    s_read_delay = 0U;
    if (s_service->stats().framesRx == frames) {
        link_round(tick);
    }
    CHECK(s_service->stats().framesRx == frames + 1U);
}

void rxTickBudget()
{
    using namespace app;
    const std::array whitelist{kAlarm, kOtherAlarm};
    setup(whitelist);
    open(1U, kAlarm);
    open(2U, kOtherAlarm);
    const std::array<uint8_t, 8> heartbeat{5, 0, 80, 0, 0, 0, 0, 0};
    append(0U, proto::alarm::kMsgHeartbeat, proto::sender::kAlarm, proto::msg_type::kPush,
           heartbeat);
    dirty(0U);
    s_write_delay = 200U;
    uint32_t tick = 0U;
    const uint32_t before = s_clock;
    link_round(tick);
    CHECK(s_write_calls == 2U && s_clock == before);
    CHECK(s_service->stats().framesRx == 1U && s_service->lastHeartbeat().has_value());
    CHECK(s_write_timeouts[0] == 0U && s_write_timeouts[1] == 0U);
}

// 自测 oracle 用逐位 CRC，独立于产品的 CRC 查表实现。
uint32_t crc24Reference(std::span<const uint8_t> wire)
{
    uint32_t crc = 0;
    for (const uint8_t byte : wire) {
        crc ^= static_cast<uint32_t>(byte) << 16U; // uint8_t 扩展到 uint32_t 无损。
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc << 1U) ^ ((crc & 0x800000U) != 0U ? 0x1864CFBU : 0U);
        }
    }
    return crc & 0xFFFFFFU;
}

uint32_t crc32Reference(std::span<const uint8_t> wire, uint32_t initial = 0)
{
    uint32_t crc = initial ^ UINT32_MAX;
    for (const uint8_t byte : wire) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0U ? 0xEDB88320U : 0U);
        }
    }
    return crc ^ UINT32_MAX;
}

std::span<const uint8_t> appendRtcm(size_t session, uint16_t message, size_t payloadSize = 8)
{
    CHECK(payloadSize >= 2 && payloadSize <= 1023);
    const auto wire = std::span{s_input[session]}.subspan(s_input_size[session], payloadSize + 6);
    wire[0] = 0xD3;
    // 载荷长度 <= 1023，上半部分 <= 3，掩码后的下半部分 <= 255，收窄安全。
    wire[1] = static_cast<uint8_t>(payloadSize >> 8U);
    wire[2] = static_cast<uint8_t>(payloadSize & 0xFFU);
    std::fill(wire.begin() + 3, wire.end() - 3, 0x11);
    // 测试消息号限制为 12 bit，上 8 位及掩码后的低半字节收窄安全。
    CHECK(message <= 4095);
    wire[3] = static_cast<uint8_t>(message >> 4U);
    wire[4] = static_cast<uint8_t>((message & 0xFU) << 4U);
    const uint32_t crc = crc24Reference(wire.first(payloadSize + 3));
    // CRC-24Q 的三个字节逐一取低 8 bit，均在 uint8_t 范围内。
    wire[payloadSize + 3] = static_cast<uint8_t>((crc >> 16U) & 0xFFU);
    wire[payloadSize + 4] = static_cast<uint8_t>((crc >> 8U) & 0xFFU);
    wire[payloadSize + 5] = static_cast<uint8_t>(crc & 0xFFU);
    s_input_size[session] += wire.size();
    return wire;
}

void appendBytes(size_t session, std::span<const uint8_t> bytes)
{
    CHECK(bytes.size() <= s_input[session].size() - s_input_size[session]);
    std::memcpy(std::span{s_input[session]}.subspan(s_input_size[session]).data(), bytes.data(),
                bytes.size());
    s_input_size[session] += bytes.size();
}

void checkReply(size_t index, uint16_t message)
{
    CHECK(index < s_write_calls);
    proto::FrameParser parser;
    proto::FrameView frame;
    size_t frames = 0;
    for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
        if (parser.feed(byte, frame) == proto::ParseResult::kFrame) {
            ++frames;
            CHECK(frame.msgId == message);
            CHECK(frame.sender == proto::sender::kDevice &&
                  frame.type == proto::msg_type::kQueryRes);
        }
    }
    CHECK(frames == 1 && parser.crcErrors() == 0 && parser.lengthErrors() == 0);
    CHECK(s_write_handles[index] == 1);
}

void rtcmMix()
{
    using namespace app;
    setup({}, policyFromConfig());
    open(1, kPhone);
    append(0, 1, 0, proto::msg_type::kQuery);
    const auto first = appendRtcm(0, 1005);
    const auto second = appendRtcm(0, 1077, 11);
    const uint32_t expectedCrc = crc32Reference(second, crc32Reference(first));
    constexpr std::array<uint8_t, 4> kGarbage{0, 0x7F, 0xFF, 0x55};
    appendBytes(0, kGarbage);
    append(0, 2, 0, proto::msg_type::kQuery);
    event(SPP_SERVER_EVT_DATA, 1);
    uint32_t tick = s_clock;
    link_round(tick);
    // 支持单轮多帧连续 feed（<=512B）：混杂的 2 条产品帧与 2 条 RTCM 帧在同一轮直推完成。
    CHECK(s_write_calls == 2 && s_service->stats().framesRx == 2);
    checkReply(0, 1);
    checkReply(1, 2);
    CHECK(s_snapshot.rtcm_frames == 2 && s_snapshot.rtcm_bytes == first.size() + second.size());
    CHECK(s_snapshot.rtcm_crc32 == expectedCrc && s_snapshot.rtcm_last_msg == 1077);
    CHECK(s_snapshot.rtcm_rejected_role == 0 && s_snapshot.demux_unknown_bytes == kGarbage.size());
    CHECK(s_snapshot.parserCrcErrors == 0 && s_snapshot.parserLengthErrors == 0);
    CHECK(s_snapshot.rx_dropped == 0 && s_poll_wait == 0);
}

void rtcmRoles()
{
    using namespace app;
    const std::array whitelist{kAlarm};
    setup(whitelist, policyFromConfig());
    open(1, kAlarm);
    CHECK(s_link_manager.role(1) == core::Role::kAlarm);
    appendRtcm(0, 1005);
    dirty(0);
    drainRx(s_clock);
    CHECK(s_rtcm.stats().rejectedRole == 1 && s_rtcm.stats().frames == 0);
    spp_server_evt_t close{};
    close.type = SPP_SERVER_EVT_CLOSE;
    close.handle = 1;
    handleEvent(close, s_clock);
    open(1, kPhone);
    s_link_manager.pairOpen(s_clock);
    open(2, kOtherAlarm);
    CHECK(s_link_manager.role(2) == core::Role::kPending);
    appendRtcm(1, 1077);
    dirty(1);
    drainRx(s_clock);
    CHECK(s_rtcm.stats().rejectedRole == 2 && s_rtcm.stats().frames == 0);
    // 主动断开到物理 CLOSE 之间角色已经是 NONE，也不能接受 RTCM。
    s_service->onClose(2);
    appendRtcm(1, 1077);
    dirty(1);
    drainRx(s_clock);
    CHECK(s_rtcm.stats().rejectedRole == 3);
    publish_snapshot(s_clock);
    CHECK(s_snapshot.rtcm_frames == 0 && s_snapshot.rtcm_bytes == 0 && s_snapshot.rtcm_crc32 == 0);
    CHECK(s_snapshot.rtcm_last_msg == 0 && s_snapshot.rtcm_rejected_role == 3 &&
          s_write_calls == 0);
}

void rtcmReplayBudget()
{
    using namespace app;
    setup({}, policyFromConfig());
    open(1, kPhone);
    constexpr std::array<uint8_t, 3> kHeader{0xD3, 0, 0};
    appendBytes(0, kHeader);
    append(0, 1, 0, proto::msg_type::kQuery);
    const auto rtcm = appendRtcm(0, 1005);
    const uint32_t expectedCrc = crc32Reference(rtcm);
    append(0, 2, 0, proto::msg_type::kQuery);
    // 外层假 RTCM 把两条产品帧暂时认作载荷；长度为 62，转换到 uint8_t 无损。
    CHECK(s_input_size[0] - 3 < 256);
    s_input[0][2] = static_cast<uint8_t>(s_input_size[0] - 3);
    CHECK(crc24Reference(std::span{s_input[0]}.first(s_input_size[0])) != 0);
    constexpr std::array<uint8_t, 3> kBadCrc{0, 0, 0};
    appendBytes(0, kBadCrc);
    dirty(0);
    uint32_t tick = s_clock;
    link_round(tick);
    CHECK(s_service->stats().framesRx == 2 && s_write_calls == 2);
    CHECK(s_snapshot.rtcm_frames == 1 && s_snapshot.rtcm_crc32 == expectedCrc);
    CHECK(s_snapshot.demux_rtcm_rejects == 1 && s_snapshot.demux_unknown_bytes == 6);
    CHECK(s_snapshot.parserCrcErrors == 0 && s_snapshot.parserLengthErrors == 0);
    checkReply(0, 1);
    checkReply(1, 2);
}

void rtcmResetLifecycle()
{
    using namespace app;
    setup({}, policyFromConfig());
    open(1, kPhone);
    constexpr std::array<uint8_t, 10> kInvalid{0xAA, 0x44, 0x18, 0x19, 0xD3,
                                               0xFC, 0,    0x7F, 0xFF, 0x55};
    appendBytes(0, kInvalid);
    const size_t badBegin = s_input_size[0];
    append(0, 1, 0, proto::msg_type::kQuery);
    const size_t badSize = s_input_size[0] - badBegin;
    CHECK(crc32Reference(std::span{s_input[0]}.subspan(badBegin, badSize - proto::kCrcLen)) != 0);
    const auto badCrc =
        std::span{s_input[0]}.subspan(s_input_size[0] - proto::kCrcLen, proto::kCrcLen);
    std::fill(badCrc.begin(), badCrc.end(), 0);
    const auto wire = appendRtcm(0, 1005);
    const size_t full = s_input_size[0];
    s_input_size[0] = full - wire.size() + 4;
    dirty(0);
    drainRx(s_clock);
    publish_snapshot(s_clock);
    CHECK(s_sessions[0].demux->busy());
    CHECK(s_snapshot.demux_unknown_bytes == kInvalid.size() + badSize);
    CHECK(s_snapshot.demux_product_rejects == 2 && s_snapshot.demux_rtcm_rejects == 1);
    CHECK(s_snapshot.parserCrcErrors == 0 && s_snapshot.parserLengthErrors == 0);
    Command command{};
    command.id = CommandId::kRtcmReset;
    command.seq = 17;
    CHECK(s_command_queue.send(command, 0));
    process_commands(s_clock);
    CommandResult result;
    CHECK(s_result_queue.receive(result, 0));
    CHECK(result.seq == 17 && result.status == CommandStatus::kOk);
    publish_snapshot(s_clock);
    CHECK(s_sessions[0].demux->busy());
    CHECK(s_snapshot.rtcm_frames == 0 && s_snapshot.rtcm_bytes == 0 && s_snapshot.rtcm_crc32 == 0);
    CHECK(s_snapshot.rtcm_last_msg == 0 && s_snapshot.rtcm_rejected_role == 0);
    CHECK(s_snapshot.demux_unknown_bytes == 0 && s_snapshot.demux_product_rejects == 0 &&
          s_snapshot.demux_rtcm_rejects == 0);
    s_input_size[0] = full;
    dirty(0);
    drainRx(s_clock);
    CHECK(s_rtcm.stats().frames == 1 && s_rtcm.stats().crc32 == crc32Reference(wire));

    constexpr std::array<uint8_t, 3> kPartial{0xD3, 0, 6};
    appendBytes(0, kPartial);
    dirty(0);
    drainRx(s_clock);
    CHECK(s_sessions[0].demux->busy());
    spp_server_evt_t close{};
    close.type = SPP_SERVER_EVT_CLOSE;
    close.handle = 1;
    handleEvent(close, s_clock);
    handleEvent(close, s_clock); // 重复 CLOSE 不得重复累计。
    publish_snapshot(s_clock);
    CHECK(s_snapshot.demux_unknown_bytes == 3 && s_snapshot.demux_rtcm_rejects == 1);
    CHECK(!s_sessions[0].used && !s_sessions[0].demux->busy());
    open(1, kPhone);
    const auto next = appendRtcm(0, 1077);
    dirty(0);
    drainRx(s_clock);
    publish_snapshot(s_clock);
    CHECK(s_snapshot.rtcm_frames == 2 && s_snapshot.rtcm_last_msg == 1077);
    CHECK(s_snapshot.rtcm_crc32 == crc32Reference(next, crc32Reference(wire)));
    CHECK(s_snapshot.demux_unknown_bytes == 3 && s_snapshot.demux_rtcm_rejects == 1);
    // 已关闭会话的统计也属于 rtcm reset 的清零范围。
    CHECK(s_command_queue.send(command, 0));
    process_commands(s_clock);
    publish_snapshot(s_clock);
    CHECK(s_snapshot.rtcm_frames == 0 && s_snapshot.rtcm_crc32 == 0 &&
          s_snapshot.demux_unknown_bytes == 0 && s_snapshot.demux_rtcm_rejects == 0);
}

void rtcmByteBudget()
{
    using namespace app;
    setup({}, policyFromConfig());
    open(1, kPhone);
    const auto first = appendRtcm(0, 1005, 1023);
    const auto second = appendRtcm(0, 1077);
    const uint32_t expectedCrc = crc32Reference(second, crc32Reference(first));
    dirty(0);
    uint32_t tick = s_clock;
    size_t consumed = 0;
    for (size_t round = 0; round < 6 && s_rtcm.stats().frames < 2; ++round) {
        link_round(tick);
        const auto &entry = s_sessions[0];
        const size_t next = s_input_offset[0] - (entry.rxSize - entry.rxOffset);
        CHECK(next - consumed <= kRxBudgetBytes);
        consumed = next;
        if (consumed < first.size()) {
            CHECK(s_rtcm.stats().frames == 0);
        }
    }
    CHECK(s_rtcm.stats().frames == 2 && s_rtcm.stats().bytes == first.size() + second.size());
    CHECK(s_rtcm.stats().crc32 == expectedCrc && s_write_calls == 0);
}

void lifecycleApplication()
{
    using namespace app;
    setup();
    event(SPP_SERVER_EVT_OPEN, 1U, kPhone);
    event(SPP_SERVER_EVT_CLOSE, 1U);
    event(SPP_SERVER_EVT_OPEN, 1U, kAlarm);
    event(SPP_SERVER_EVT_DATA, 1U);
    append(0U, 1U, 0U, proto::msg_type::kQuery);
    uint32_t tick = s_clock;
    link_round(tick);
    CHECK(s_link_manager.role(1U) == core::Role::kPhone);
    CHECK(s_snapshot.session_count == 1U && s_snapshot.sessions[0].addr == kAlarm);
    CHECK(s_service->stats().framesRx == 1U && s_write_calls == 1U);
}
} // namespace

namespace rtos {
uint32_t nowMs() noexcept
{
    const auto elapsed = s_wall_clock_start == nullptr
                             ? 0
                             : std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - *s_wall_clock_start)
                                   .count();
    return s_clock + static_cast<uint32_t>(elapsed);
}
fw::Status fromEspErr(esp_err_t err) noexcept
{
    return (err == ESP_OK) ? fw::Status::kOk : fw::Status::kTimeout;
}
} // namespace rtos

extern "C" uint32_t __real_ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t ticks);

/** @brief 在真实主机替身等待前注入可控的抢占间隙，事件通知用例仍走原替身。 */
extern "C" uint32_t __wrap_ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t ticks)
{
    if (s_power_wait_clock == nullptr) {
        return __real_ulTaskNotifyTake(clearOnExit, ticks);
    }
    if (s_power_wait_clock->waits++ == 0U) {
        s_clock += s_power_wait_clock->firstGapMs;
    }
    s_clock += ticks;
    return 0U;
}

extern "C" int __real_pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *lock,
                                             const timespec *deadline);

/** @brief 确认 UART 队列为空且即将阻塞，此时等待线程仍持有队列锁。
 * @param cond: 等待的条件变量。 @param lock: 关联的互斥锁。 @param deadline: 截止时刻。
 * @retval 原始等待结果。
 */
extern "C" int __wrap_pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *lock,
                                             const timespec *deadline)
{
    if (s_uart_wait_probe != nullptr && s_uart_wait_probe->cond == cond) {
        std::exchange(s_uart_wait_probe, nullptr)->entered.release();
    }
    return __real_pthread_cond_timedwait(cond, lock, deadline);
}

extern "C" {
void fake_log(const char *, const char *, const char *, ...) {}
const char *esp_err_to_name(esp_err_t err)
{
    return (err == ESP_OK) ? "OK" : "FAIL";
}
uint32_t esp_get_free_heap_size(void)
{
    return 0U;
}
uint32_t esp_get_minimum_free_heap_size(void)
{
    return 0U;
}
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    if (mac == nullptr || type != ESP_MAC_BT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_bt_mac_result != ESP_OK) {
        return s_bt_mac_result;
    }
    std::memcpy(mac, s_bt_mac.data(), s_bt_mac.size());
    return ESP_OK;
}
esp_err_t spp_server_init(const char *device_name)
{
    ++s_spp_init_calls;
    s_spp_init_name.fill('\0');
    if (device_name != nullptr) {
        static_cast<void>(
            std::snprintf(s_spp_init_name.data(), s_spp_init_name.size(), "%s", device_name));
    }
    return s_spp_init_result;
}
esp_err_t esp_task_wdt_add(TaskHandle_t)
{
    return ESP_OK;
}
esp_err_t esp_task_wdt_reset(void)
{
    return ESP_OK;
}
void vTaskDelete(TaskHandle_t)
{
    /* host 替身：pthread 入口返回即结束线程；追踪任务不在 host 场景启动，这里只是链接占位。 */
}
void vTaskDelay(TickType_t ticks)
{
    s_clock += ticks;
    if (ticks != 0U && s_consoleDelay != nullptr && fake_current_task == nullptr) {
        const auto callback = s_consoleDelay;
        s_consoleDelay = nullptr;
        callback();
    }
}
TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return fake_current_task != nullptr ? fake_current_task
                                        : (s_use_host_task ? &s_host_task : nullptr);
}
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t)
{
    return 0U;
}
bool spp_server_poll_event(spp_server_evt_t *evt, uint32_t timeout)
{
    if (s_event_offset < s_event_size) {
        *evt = s_events[s_event_offset++];
        return true;
    }
    s_poll_wait += timeout;
    s_clock += timeout;
    return false;
}
size_t spp_server_read(uint32_t handle, uint8_t *bytes, size_t capacity)
{
    const size_t idx = handle - 1U;
    const size_t available = s_input_size[idx] - s_input_offset[idx];
    const size_t count = (available < capacity) ? available : capacity;
    std::memcpy(bytes, std::span<const uint8_t>{s_input[idx]}.subspan(s_input_offset[idx]).data(),
                count);
    s_input_offset[idx] += count;
    s_clock += s_read_delay;
    return count;
}
esp_err_t spp_server_write(uint32_t handle, const uint8_t *bytes, size_t size, uint32_t timeout)
{
    CHECK(s_write_calls < s_write_bytes.size() && size <= s_write_bytes[0].size());
    if (s_write_calls >= s_write_bytes.size() || size > s_write_bytes[0].size()) {
        return ESP_FAIL;
    }
    std::memcpy(s_write_bytes[s_write_calls].data(), bytes, size);
    s_write_sizes[s_write_calls] = size;
    s_write_handles[s_write_calls] = handle;
    s_store_at_write[s_write_calls] = s_store_calls;
    s_write_timeouts[s_write_calls++] = timeout;
    CHECK(timeout == 0U || timeout == 200U);
    s_clock += (timeout == 0U) ? 0U : s_write_delay;
    return (timeout != 0U && s_write_delay != 0U) ? ESP_ERR_TIMEOUT : ESP_OK;
}
esp_err_t spp_server_reply_reserve(uint32_t handle, spp_server_tx_token_t *token)
{
    if (handle < 1U || handle > 2U) {
        return ESP_ERR_NOT_FOUND;
    }
    const auto index = handle - 1U;
    if (s_tx_reserved[index] ||
        s_tx_used[index] + SPP_SERVER_REPLY_RESERVE > SPP_SERVER_REPLY_CAPACITY) {
        return ESP_ERR_TIMEOUT;
    }
    s_tx_reserved[index] = true;
    // 两槽索引<=1，收窄安全。
    *token = {1U, ++s_tx_serial, SPP_SERVER_REPLY_RESERVE, static_cast<uint8_t>(index), 0U};
    return ESP_OK;
}
esp_err_t spp_server_tx_commit(const spp_server_tx_token_t *token, const uint8_t *data, size_t size)
{
    CHECK(s_tx_reserved[token->slot] && size <= token->capacity);
    s_tx_reserved[token->slot] = false;
    s_tx_used[token->slot] += s_tx_hold ? size : 0U;
    return spp_server_write(token->slot + 1U, data, size, 0U);
}
esp_err_t spp_server_tx_commit2(const spp_server_tx_token_t *token, const uint8_t *a, size_t alen,
                                const uint8_t *b, size_t blen)
{
    // 替身按真实语义拼成一条记录后走单段路径，便于逐字节断言。
    static std::array<uint8_t, SPP_SERVER_REPLY_CAPACITY> joined{};
    CHECK(alen != 0U && blen != 0U && alen + blen <= joined.size());
    std::memcpy(joined.data(), a, alen);
    std::memcpy(joined.data() + alen, b, blen);
    return spp_server_tx_commit(token, joined.data(), alen + blen);
}
void spp_server_tx_cancel(const spp_server_tx_token_t *token)
{
    CHECK(s_tx_reserved[token->slot]);
    s_tx_reserved[token->slot] = false;
    ++s_tx_cancels;
}
bool spp_server_reply_ready(uint32_t handle)
{
    return handle >= 1U && handle <= 2U && !s_tx_reserved[handle - 1U] &&
           s_tx_used[handle - 1U] + SPP_SERVER_REPLY_RESERVE <= SPP_SERVER_REPLY_CAPACITY;
}
esp_err_t spp_server_push_latest(uint32_t handle, const uint8_t *data, size_t size)
{
    CHECK(size <= SPP_SERVER_PUSH_CAPACITY);
    return spp_server_write(handle, data, size, 0U);
}
esp_err_t spp_server_set_pull(uint32_t, spp_server_pull_fn, void *)
{
    return ESP_OK;
}
void spp_server_pull_wake() {}
void spp_server_tx_stats(spp_server_tx_stats_t *stats)
{
    *stats = {};
}
/** @brief 模拟 GAP 投递结果。 @param paused: 目标扫描模式。 @retval SDK 投递结果。 */
extern "C" esp_err_t spp_server_scan_pause(bool paused)
{
    ++s_scanCalls;
    if (s_scanResult == ESP_OK) {
        s_scanModePaused = paused;
    }
    return s_scanResult;
}

esp_err_t spp_server_disconnect(uint32_t)
{
    ++s_disconnectCalls;
    return ESP_OK;
}
/* host 无 SPP 驱动：追踪钩子与 RX 查询/唤醒替身。 */
void spp_server_set_trace_hook(spp_server_trace_fn) {}
void spp_server_set_rx_wake_hook(spp_server_rx_wake_fn fn, void *ctx)
{
    s_rx_wake_fn = fn;
    s_rx_wake_ctx = ctx;
}
bool spp_server_rx_ready(uint32_t handle)
{
    if (handle < 1U || handle > 2U) {
        return false;
    }
    const size_t idx = handle - 1U;
    return s_input_offset[idx] < s_input_size[idx];
}
bool spp_server_any_rx_ready(void)
{
    return spp_server_rx_ready(1U) || spp_server_rx_ready(2U);
}
void spp_server_rx_stats(spp_server_rx_stats_t *stats)
{
    if (stats != nullptr) {
        *stats = {};
        stats->wake_calls = s_rx_wake_calls;
    }
}
void spp_server_set_pair_query(spp_server_pair_query_t query)
{
    s_pair_query = query;
}

void esp_restart(void)
{
    ++s_restarts;
    app::power::s_power_requests.releaseAction();
}

esp_err_t nvs_store_erase_user(void)
{
    ++s_user_erases;
    return s_erase_result;
}

esp_err_t nvs_store_erase_factory(void)
{
    ++s_factory_erases;
    return ESP_OK;
}

esp_err_t nvs_store_init(void)
{
    ++s_nvs_init_calls;
    return s_nvs_init_result;
}
esp_err_t nvs_store_get_sn(char *out, size_t size)
{
    constexpr char kSerial[] = "TEST";
    if (size < sizeof(kSerial)) {
        return ESP_ERR_INVALID_SIZE;
    }
    std::memcpy(out, std::data(kSerial), sizeof(kSerial));
    return ESP_OK;
}
esp_err_t nvs_store_set_sn(const char *)
{
    return ESP_OK;
}
esp_err_t nvs_store_set_alarms(const uint8_t (*alarms)[NVS_STORE_ADDR_LEN], size_t count)
{
    ++s_store_calls;
    if (s_store_result == ESP_OK) {
        s_saved_count = count;
        const std::span rows{alarms, count};
        for (size_t idx = 0U; idx < count; ++idx) {
            // C ABI 二维数组行交给 memcpy，长度固定为 NVS_STORE_ADDR_LEN。
            std::memcpy(s_saved[idx].data(), rows[idx], NVS_STORE_ADDR_LEN);
        }
    }
    return s_store_result;
}
esp_err_t nvs_store_get_alarms(uint8_t (*alarms)[NVS_STORE_ADDR_LEN], size_t maxCount,
                               size_t *count)
{
    const size_t n = std::min(s_saved_count, maxCount);
    const std::span rows{alarms, n};
    for (size_t idx = 0U; idx < n; ++idx) {
        std::memcpy(rows[idx], s_saved[idx].data(), NVS_STORE_ADDR_LEN);
    }
    *count = n;
    return ESP_OK;
}
}

// 真实 LinkService + SppTransport：16 请求跨过旧8项队列，满时保留尾帧并只暂停 PHONE。
void creditWindow()
{
    using namespace app;
    const std::array whitelist{kAlarm};
    setup(whitelist);
    open(1U, kPhone);
    open(2U, kAlarm);
    s_tx_hold = true;
    ModuleTestAccess::last_tick_ms() = s_clock; // 本场景固定时钟，推送时序由其它场景覆盖。
    constexpr uint16_t kSmallQuery = 6U; // 卫星跟踪占位应答26B，16条连同最坏预留仍小于2048B。
    for (size_t index = 0; index < 16U; ++index) {
        append(0U, kSmallQuery, proto::sender::kApp, proto::msg_type::kQuery);
    }
    dirty(0U);
    const auto round = [] {
        appContext().bt_link.wait(0U); // 交付生命周期/接收通知，不推进假时钟。
        static_cast<void>(appContext().bt_link.poll(s_clock));
    };
    const uint32_t start = s_clock;
    for (size_t index = 0; index < 20U; ++index) {
        round();
    }
    CHECK(s_clock == start && s_write_calls == 16U && s_service->stats().framesRx == 16U);
    CHECK(s_tx_used[0] < SPP_SERVER_REPLY_CAPACITY && !s_service->paused(1U));
    // 模拟另一生产者已占满容量；不得消费后续 RX 或重复路由完整 pending 帧。
    s_tx_used[0] = SPP_SERVER_REPLY_CAPACITY;
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    const std::array<uint8_t, 8> heartbeat{5, 0, 80, 0, 0, 0, 0, 0};
    append(1U, proto::alarm::kMsgHeartbeat, proto::sender::kAlarm, proto::msg_type::kPush,
           heartbeat);
    dirty(0U);
    dirty(1U);
    round();
    round(); // 全局每轮只分发一条产品帧：先服务 ALARM 后再触达 PHONE 的满窗口。
    CHECK(s_service->paused(1U) && s_write_calls == 16U);
    const size_t offset = s_input_offset[0];
    round();
    CHECK(s_service->lastHeartbeat().has_value() && !s_tx_reserved[1] && s_tx_cancels == 1U);
    CHECK(s_input_offset[0] == offset && s_service->paused(1U));
    for (size_t index = 0; index < 3U; ++index) {
        round();
    }
    CHECK(s_write_calls == 16U && s_input_offset[0] == offset);
    // 即使不发送 TX_SPACE，睡眠前重查 level 仍会恢复，且每个请求恰好一次。
    s_tx_used[0] = 0;
    round();
    round();
    CHECK(!s_service->paused(1U) && s_write_calls == 18U);
    s_tx_used[0] = SPP_SERVER_REPLY_CAPACITY;
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    dirty(0U);
    round();
    CHECK(s_service->paused(1U));
    event(SPP_SERVER_EVT_CLOSE, 1U);
    s_tx_used[0] = 0;
    round();
    CHECK(!s_service->paused(1U) && s_write_calls == 18U &&
          s_service->stats().dispatchCancelled == 1U);
}

// 验证 RX level 兜底、paused replyReady 复查与 BTC 通知唤醒（不依赖轮询睡死）。
void rxWakeLevelRecheck()
{
    using namespace app;
    setup();
    open(1U, kPhone);
    // 1) 模拟 evt_queue 满丢掉 DATA 事件：仅缓冲可读，wait(20) 仍须立即醒来并标记 drainPending。
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    appContext().bt_link.wait(20U);
    CHECK(s_poll_wait == 0U && s_sessions[0].drainPending);
    static_cast<void>(appContext().bt_link.poll(s_clock));
    CHECK(s_service->stats().framesRx == 1U && s_write_calls == 1U);

    // 2) 模拟 TX_SPACE 丢失：paused 下 replyReady 恢复时 wait(20) 立即返回。
    s_tx_hold = true;
    s_tx_used[0] = SPP_SERVER_REPLY_CAPACITY;
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    dirty(0U);
    appContext().bt_link.wait(0U);
    static_cast<void>(appContext().bt_link.poll(s_clock));
    CHECK(s_service->paused(1U) && s_write_calls == 1U);
    s_tx_used[0] = 0U;
    appContext().bt_link.wait(20U);
    static_cast<void>(appContext().bt_link.poll(s_clock));
    CHECK(!s_service->paused(1U) && s_write_calls == 2U);

    // 3) 真实任务通知唤醒：空等 wait(500)，后台线程注入帧并调用 rx_wake_fn 应立刻唤醒。
    s_tx_hold = false;
    // 清空上一帧残留的 drainPending，确保真正进入阻塞等待分支。
    appContext().bt_link.wait(0U);
    static_cast<void>(appContext().bt_link.poll(s_clock));
    CHECK(!s_sessions[0].drainPending);
    pthread_mutex_init(&s_host_task.lock, nullptr);
    pthread_condattr_t condAttr{};
    pthread_condattr_init(&condAttr);
    pthread_condattr_setclock(&condAttr, CLOCK_MONOTONIC);
    pthread_cond_init(&s_host_task.cond, &condAttr);
    pthread_condattr_destroy(&condAttr);
    s_host_task.notif = 0U;
    s_host_task.started = true;
    fake_current_task = &s_host_task;
    s_use_host_task = true;
    CHECK(s_rx_wake_fn != nullptr);

    // 模拟先于 wait 到达的 MQTT 通知，此时 SPP 没有事件或数据可读。
    xTaskNotifyGive(&s_host_task);
    const auto prepostedAt = std::chrono::steady_clock::now();
    appContext().bt_link.wait(500U);
    CHECK(std::chrono::steady_clock::now() - prepostedAt < std::chrono::milliseconds(250));

    std::thread waker([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
        ++s_rx_wake_calls;
        s_rx_wake_fn(s_rx_wake_ctx);
    });
    const auto t0 = std::chrono::steady_clock::now();
    appContext().bt_link.wait(500U);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    waker.join();
    s_use_host_task = false;
    fake_current_task = nullptr;
    CHECK(elapsedMs < 250);
    static_cast<void>(appContext().bt_link.poll(s_clock));
    CHECK(s_service->stats().framesRx == 3U && s_write_calls == 3U);
}

// 验证 512B 读缓冲尾切片保留、单会话暂停不阻塞另一会话、以及 CLOSE 清理。
void rx512PartialAndPauseIsolation()
{
    using namespace app;
    const std::array whitelist{kAlarm};
    setup(whitelist);
    open(1U, kPhone);
    open(2U, kAlarm);
    s_tx_hold = true;
    // 预留空间只够 1 条回复，确保第 1 帧成功、第 2 帧在 512B 读缓冲中触发 pause。
    s_tx_used[0] = SPP_SERVER_REPLY_CAPACITY - SPP_SERVER_REPLY_RESERVE;
    for (size_t i = 0U; i < 20U; ++i) {
        append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    }
    const std::array<uint8_t, 8> heartbeat{9, 0, 85, 0, 0, 0, 0, 0};
    append(1U, proto::alarm::kMsgHeartbeat, proto::sender::kAlarm, proto::msg_type::kPush,
           heartbeat);
    dirty(0U);
    dirty(1U);
    uint32_t tick = s_clock;
    // 第 1 轮：单次 spp_server_read 读入 <=512B；PHONE 发 1 帧后第 2 帧 pause，同轮仍服务 ALARM 心跳。
    link_round(tick);
    CHECK(s_sessions[0].rxSize > 256U && s_sessions[0].rxOffset < s_sessions[0].rxSize);
    CHECK(s_service->paused(1U) && s_write_calls == 1U);
    CHECK(s_service->lastHeartbeat().has_value() && s_service->lastHeartbeat()->seq == 9U);
    const size_t pausedOffset = s_sessions[0].rxOffset;

    // 再次从 ALARM 发送心跳，不得被 PHONE 暂停阻塞。
    const std::array<uint8_t, 8> heartbeat2{10, 0, 86, 0, 0, 0, 0, 0};
    append(1U, proto::alarm::kMsgHeartbeat, proto::sender::kAlarm, proto::msg_type::kPush,
           heartbeat2);
    dirty(1U);
    link_round(tick);
    CHECK(s_service->lastHeartbeat()->seq == 10U && s_write_calls == 1U);
    CHECK(s_sessions[0].rxOffset == pausedOffset);

    // 释放 PHONE 回复信用后，保留在 512B 缓冲里的尾切片继续逐帧无损投递。
    s_tx_hold = false;
    s_tx_used[0] = 0U;
    for (size_t i = 0U; i < 6U && s_service->stats().framesRx < 22U; ++i) {
        link_round(tick);
    }
    CHECK(!s_service->paused(1U) && s_service->stats().framesRx == 22U && s_write_calls == 20U);

    // CLOSE 时取消在途挂起请求并丢弃未消费尾部。
    s_tx_used[0] = SPP_SERVER_REPLY_CAPACITY;
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    append(0U, 1U, proto::sender::kApp, proto::msg_type::kQuery);
    dirty(0U);
    link_round(tick);
    CHECK(s_service->paused(1U) && s_sessions[0].rxOffset < s_sessions[0].rxSize);
    event(SPP_SERVER_EVT_CLOSE, 1U);
    s_tx_used[0] = 0U;
    link_round(tick);
    CHECK(!s_service->paused(1U) && s_write_calls == 20U &&
          s_service->stats().dispatchCancelled == 1U);
}

/** @brief 校验最大 RTCM 帧接纳、余量不足整帧丢弃与 UART 写入统计。 @note 主机单线程。 */
void rtcmPipeDirectAndIoStats()
{
    app::RtcmPipe pipe;
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipeBuf{};
    CHECK(pipe.bindStorage(pipeBuf) == fw::Status::kOk);
    CHECK(pipe.init() == fw::Status::kOk);
    std::array<uint8_t, demux::rtcm3::kMaxFrame> frame{};
    frame.fill(0xA5U);
    CHECK(pipe.push(frame));
    const std::array<uint8_t, frame.size()> rejected{};
    CHECK(!pipe.push(rejected));
    auto stats = pipe.stats();
    CHECK(stats.pushedFrames == 1U && stats.pushedBytes == frame.size());
    CHECK(stats.droppedFrames == 1U && stats.droppedBytes == rejected.size());
    CHECK(pipe.available() == frame.size());

    std::array<uint8_t, 512> chunk{};
    CHECK(pipe.read(chunk) == chunk.size());
    CHECK(std::equal(chunk.begin(), chunk.end(), frame.begin()));
    pipe.noteWritten(256U);
    pipe.setPending(256U, true);
    auto io = pipe.ioStats();
    CHECK(io.pendingBytes == 256U && io.paused);
    pipe.noteWriteError(256U);
    pipe.noteDiscarded(128U);
    pipe.discard();
    io = pipe.ioStats();
    stats = pipe.stats();
    CHECK(pipe.available() == 0U && stats.writtenBytes == 256U);
    CHECK(io.uartWriteErrors == 1U && !io.paused && io.pendingBytes == 0U);
    CHECK(io.discardedBytes == (256U + 128U + (frame.size() - chunk.size())));

    // 主机 StreamBuffer 替身可使用全部存储，先留出恰好一个最大帧的空位。
    const std::array<uint8_t, pipeBuf.size() - frame.size()> filler{};
    CHECK(pipe.push(filler));
    CHECK(pipe.push(frame));
    CHECK(pipe.available() == pipeBuf.size());
}

namespace {

struct StoreLogCapture {
    std::array<char, 2048U> log{};
    std::array<char, 1024U> console{};
    size_t logSize = 0U;
    size_t consoleSize = 0U;
    size_t warnings = 0U;
};

constinit StoreLogCapture s_store_log{};

/**
 * @brief 收集同一个主机测试中的启动存储日志。
 * @param ctx: 未使用。
 * @param hdr: 日志分类与级别。
 * @param payload: 日志正文。
 * @note 单线程主机测试。
 */
void captureStoreLog(void * /*ctx*/, const fw::LogHeader &hdr,
                     std::span<const uint8_t> payload) noexcept
{
    auto &out = s_store_log.log;
    auto &size = s_store_log.logSize;
    if (hdr.cat == fw::TraceCat::kStore && payload.size() < out.size() - size) {
        s_store_log.warnings += hdr.level == fw::LogLevel::kWarn ? 1U : 0U;
        std::memcpy(out.data() + size, payload.data(), payload.size());
        size += payload.size();
        out[size++] = '\n';
    }
}

/**
 * @brief 收集 config 命令写入控制台的文本。
 * @param text: 待输出字节。
 * @param len: 字节数。
 * @note 单线程主机测试。
 */
void captureStoreConsole(const char *text, size_t len) noexcept
{
    auto &out = s_store_log.console;
    auto &size = s_store_log.consoleSize;
    if (len <= out.size() - size) {
        std::memcpy(out.data() + size, text, len);
        size += len;
    }
}

/**
 * @brief 校验目录加载分类与 config、启动日志的逐键格式一致性。
 * @note 单线程主机场景，每次在新进程运行。
 */
void storageStartup()
{
    auto &storage = app::appContext().storage;
    const auto &keys = app::debug::kKeys;
    const auto defaults = storage.loadKeys(keys);
    CHECK(defaults.saved == 0U && defaults.defaults == keys.size() && defaults.failed == 0U);

    CHECK(app::store::writeValue(keys[app::debug::kIdxMask], 1U) == ESP_OK);
    const auto partial = storage.loadKeys(keys);
    CHECK(partial.saved == 1U && partial.defaults == keys.size() - 1U && partial.failed == 0U);

    const auto &report = keys[app::debug::kIdxReport];
    CHECK(app::store::writeValue(report, static_cast<uint32_t>(report.max) + 1U) == ESP_OK);
    const auto failed = storage.loadKeys(keys);
    CHECK(failed.saved == 1U && failed.defaults == keys.size() - 2U && failed.failed == 1U);

    CHECK(fw::isOk(fw::logInstallDirect(&captureStoreLog, nullptr, &rtos::nowMs)));
    app::loadEarlyConfig(app::appContext(), nvs_store_init());
    CHECK(fw::isOk(storage.init()));
    cli::setOutSink(&captureStoreConsole, false);
    char command[] = "config";
    char group[] = "debug";
    std::array<char *, 2U> argv{command, group};
    const auto &config = app::configCmds().front();
    CHECK(config.handler(config.ctx, static_cast<int>(argv.size()), argv.data()) == 0);
    cli::setOutSink(nullptr, false);
    const std::string_view log{s_store_log.log.data(), s_store_log.logSize};
    std::string_view console{s_store_log.console.data(), s_store_log.consoleSize};
    CHECK(log.find("Could not load dbg/report: invalid value 3601\n") != std::string_view::npos);
    CHECK(log.find("debug: 1 saved, 2 default\n") != std::string_view::npos);
    const size_t header = console.find('\n');
    CHECK(header != std::string_view::npos);
    if (header != std::string_view::npos) {
        console.remove_prefix(header + 1U);
        CHECK(!console.empty() && log.find(console) != std::string_view::npos);
    }

    s_store_log.consoleSize = 0U;
    char buildGroup[] = "build";
    argv[1] = buildGroup;
    cli::setOutSink(&captureStoreConsole, false);
    CHECK(config.handler(config.ctx, static_cast<int>(argv.size()), argv.data()) == 0);
    cli::setOutSink(nullptr, false);
    const std::string_view build{s_store_log.console.data(), s_store_log.consoleSize};
    CHECK(build.starts_with("[build]\n  console        UART0 2000000 baud\n"
                            "  console_profile dev\n"));
}

/** @brief 验证天线高去抖与 NVS 重读，以及 PPP 启动恢复。 */
void phoneNvsReadback()
{
    auto &context = app::appContext();
    auto &storage = context.storage;
    context.data.init();
    app::loadEarlyConfig(context, nvs_store_init());
    CHECK(fw::isOk(storage.init()));
    CHECK(storage.phoneHeight() == core::AntennaHeight{});
    CHECK(!context.data.gnssPppEnabled.read().has_value());

    constexpr core::AntennaHeight kHeight{0, 0, 0, 0, 0, 0, 0xF8, 0x3F};
    CHECK(storage.setPhoneHeight(kHeight, s_clock));
    const auto group = std::ranges::find(app::storeCatalog(), "phone", &app::StoreGroup::name);
    CHECK(group != app::storeCatalog().end());
    const auto keys = group->keys;
    CHECK(storage.loadKeys(keys).defaults == keys.size());
    core::PhoneSnPn snPn{};
    std::memcpy(snPn.data(), "RTK20260001", 11U);
    std::memcpy(snPn.data() + core::kPhoneSnBytes, "1000190000002001", 16U);
    fw::Command snPnCmd{};
    snPnCmd.target = app::id(app::ModuleKind::kStorage);
    snPnCmd.verb = app::verb(app::StorageVerb::kSetSnPn);
    snPnCmd.argLen = static_cast<uint8_t>(snPn.size());
    std::copy(snPn.begin(), snPn.end(), snPnCmd.args.begin());
    fw::CommandResult snPnRes{};
    storage.onCommand(snPnCmd, snPnRes);
    CHECK(fw::isOk(snPnRes.status));
    core::PhoneJsonServerConfig jsonSrv{};
    jsonSrv[0U] = 'j';
    jsonSrv[36U] = 1U;
    CHECK(storage.setPhoneJsonServer(jsonSrv, s_clock));
    const core::PhoneJsonServerExt jsonExt{core::kPhoneJsonServerExtVersion, 1U, 0U, 0U};
    CHECK(storage.setPhoneJsonServerExt(jsonExt, s_clock));

    s_clock += 499U;
    static_cast<void>(storage.poll(s_clock));
    CHECK(storage.loadKeys(keys).defaults == keys.size());
    s_clock += 1U;
    static_cast<void>(storage.poll(s_clock));
    CHECK(app::store::writeValue(app::store::kPhonePppKey, 1U) == ESP_OK);
    const core::SatTrackConfig satCfg{
        .cutoffDeg = 12U, .gps = 1U, .glo = 0U, .bds = 1U, .gal = 1U, .sbas = 1U};
    CHECK(app::store::writeBlob(app::store::kPhoneSatCfgKey, core::encodeSatTrackConfig(satCfg)) ==
          ESP_OK);

    // 清空内存值后通过 StoreCatalog 重新回读，验证全部手机键完整持久化。
    CHECK(storage.setPhoneHeight(core::AntennaHeight{}, s_clock));
    CHECK(storage.setPhoneJsonServer(core::PhoneJsonServerConfig{}, s_clock));
    CHECK(storage.setPhoneJsonServerExt({core::kPhoneJsonServerExtVersion}, s_clock));
    context.data.gnssSatTrack.write(std::nullopt);
    const auto loaded = storage.loadKeys(keys);
    CHECK(loaded.saved == keys.size() && loaded.failed == 0U);
    CHECK(storage.phoneHeight() == kHeight);
    CHECK(context.data.phoneHeight.read() == kHeight);
    CHECK(context.data.gnssPppEnabled.read() == true);
    CHECK(context.data.gnssSatTrack.read() == satCfg);
    CHECK(storage.phoneSnPn() == snPn);
    CHECK(storage.phoneJsonServer() == jsonSrv);
    CHECK(storage.phoneJsonServerExt() == jsonExt);

    // 验证 0x1E 延迟 >=200 ms 才执行重启与恢复出厂（先让应答发出）。
    auto sys = context.data.systemStatus.read();
    sys.btReady = true;
    context.data.systemStatus.write(sys);
    CHECK(fw::isOk(context.bt_link.init()));
    s_restarts = 0U;
    s_user_erases = 0U;
    CHECK(context.bt_link.schedulePhoneReset(false, true, s_clock));
    auto &requests = app::power::s_power_requests;
    using app::board::BootMode;
    using app::board::ShutdownReason;
    CHECK(requests.requestShutdown(BootMode::kNormal, ShutdownReason::kKey));
    CHECK(!context.bt_link.schedulePhoneReset(true, false, s_clock));
    s_clock += 250U;
    static_cast<void>(context.bt_link.poll(s_clock));
    CHECK(s_restarts == 0U && s_user_erases == 0U);
    requests.releaseAction();

    CHECK(context.bt_link.schedulePhoneReset(false, true, s_clock));
    s_clock += 249U;
    static_cast<void>(context.bt_link.poll(s_clock));
    CHECK(s_restarts == 0U && s_user_erases == 0U);
    s_clock += 1U;
    static_cast<void>(context.bt_link.poll(s_clock));
    CHECK(s_restarts == 1U && s_user_erases == 0U);

    CHECK(context.bt_link.schedulePhoneReset(true, false, s_clock));
    s_clock += 250U;
    static_cast<void>(context.bt_link.poll(s_clock));
    CHECK(s_restarts == 2U && s_user_erases == 1U);
}

/** @brief 验证 factory.pn 同步落盘、清除、拒绝非法值，并作废手机尚未落盘的旧 PN。 */
void factoryPnWrite()
{
    auto &context = app::appContext();
    auto &storage = context.storage;
    context.data.init();
    app::loadEarlyConfig(context, nvs_store_init());
    CHECK(fw::isOk(storage.init()));
    const auto send = [&storage](app::StorageVerb verb, std::string_view text) {
        fw::Command cmd{};
        cmd.target = app::id(app::ModuleKind::kStorage);
        cmd.verb = app::verb(verb);
        cmd.argLen = static_cast<uint8_t>(text.size());
        std::copy(text.begin(), text.end(), cmd.args.begin());
        fw::CommandResult result{};
        storage.onCommand(cmd, result);
        return result.status;
    };
    const auto stored = []() {
        core::PhonePn raw{};
        size_t len = raw.size();
        CHECK(app::store::readBlob(app::store::kPhonePnKey, raw, len) == ESP_OK);
        return raw;
    };
    const auto field = [](std::string_view text) {
        core::PhonePn raw{};
        std::copy(text.begin(), text.end(), raw.begin());
        return raw;
    };
    // 手机写入先进入去抖队列，随后的工厂写入必须覆盖它且不被稍后的轮询改回。
    std::string both(core::kPhoneSnPnBytes, '\0');
    both.replace(0U, 7U, "P2A0001");
    both.replace(core::kPhoneSnBytes, 13U, "1111111111111");
    CHECK(fw::isOk(send(app::StorageVerb::kSetSnPn, both)));
    CHECK(fw::isOk(send(app::StorageVerb::kSetPn, "1221160311112")));
    CHECK(stored() == field("1221160311112")); // 应答成功即已落盘
    s_clock += 10000U;
    static_cast<void>(storage.poll(s_clock));
    CHECK(stored() == field("1221160311112"));
    CHECK(context.data.phonePn.read() == field("1221160311112"));

    for (const std::string_view bad : {"122116031111", "12211603111121", "122116031111A"}) {
        CHECK(send(app::StorageVerb::kSetPn, bad) == fw::Result::kInvalidArg);
    }
    CHECK(context.data.phonePn.read() == field("1221160311112"));
    CHECK(fw::isOk(send(app::StorageVerb::kSetPn, "")));
    CHECK(stored() == core::PhonePn{} && context.data.phonePn.read() == core::PhonePn{});

    const auto hwIs = [&context](std::string_view expected) {
        std::array<char, NVS_STORE_HW_REV_MAX + 1U> raw{};
        static_cast<void>(nvs_store_get_hw_rev(raw.data(), raw.size()));
        const auto live = context.data.hwRev.read();
        return std::string_view{raw.data()} == expected &&
               std::string_view{live.data()} == expected;
    };
    CHECK(hwIs(""));
    CHECK(fw::isOk(send(app::StorageVerb::kSetHwRev, "V1.42")));
    CHECK(hwIs("V1.42"));
    CHECK(send(app::StorageVerb::kSetHwRev, "V1.42-longer1") == fw::Result::kInvalidArg);
    CHECK(hwIs("V1.42"));

    // 恢复启动时仍须能改 PN 和硬件版本，否则写错后无法更正；用户区不可用时拒绝。
    const auto savedBoot = context.bootConfig;
    context.bootConfig.safeDefaults = true;
    CHECK(fw::isOk(send(app::StorageVerb::kSetPn, "1221160311112")));
    CHECK(fw::isOk(send(app::StorageVerb::kSetHwRev, "")));
    CHECK(stored() == field("1221160311112") && hwIs(""));
    context.bootConfig.userNvsReady = false;
    CHECK(!fw::isOk(send(app::StorageVerb::kSetPn, "")));
    CHECK(!fw::isOk(send(app::StorageVerb::kSetHwRev, "V2")));
    CHECK(stored() == field("1221160311112") && hwIs(""));
    context.bootConfig = savedBoot;
    CHECK(fw::isOk(send(app::StorageVerb::kSetPn, "")));

    // 4G 启动失败必须上报为故障，不能当作“用户未开启”。
    context.data.bootFaults.store(app::faultBit(app::BootFault::kCellular));
    const auto *previous = context.boardProfile;
    context.boardProfile = app::board::byId(app::board::BoardId::kP2V141);
    CHECK(app::readHardwareReport(context.data).cellular == app::board::ComponentState::kFault);
    context.boardProfile = previous;
    context.data.bootFaults.store(0U);
}

/** @brief 验证 phone_json_ext_ 零初值下未设置读取、v0 路径落盘重读与 v1 往返。 */
void phoneHttpV0Readback()
{
    auto &context = app::appContext();
    auto &storage = context.storage;
    context.data.init();
    app::loadEarlyConfig(context, nvs_store_init());
    CHECK(fw::isOk(storage.init()));

    constexpr core::PhoneJsonServerExt kDefaultExt{core::kPhoneJsonServerExtVersion, 0U, 0U, 0U};
    // 未设置过扩展时，读取侧返回版本 1、其余字节全 0。
    CHECK(storage.phoneJsonServerExt() == kDefaultExt);

    const auto group = std::ranges::find(app::storeCatalog(), "phone", &app::StoreGroup::name);
    CHECK(group != app::storeCatalog().end());
    const auto httpKey = std::ranges::find_if(group->keys, [](const fw::StoreKey &key) noexcept {
        return key.ns == app::store::kHttpRecordKey.ns && key.key == app::store::kHttpRecordKey.key;
    });
    CHECK(httpKey != group->keys.end());

    // 仅调用 v0 路径 setPhoneJsonServer() 后去抖落盘，原始记录与重读均须带版本 1。
    core::PhoneJsonServerConfig v0Srv{};
    v0Srv[0U] = 'v';
    v0Srv[1U] = '0';
    v0Srv[36U] = 2U;
    CHECK(storage.setPhoneJsonServer(v0Srv, s_clock));
    s_clock += 500U;
    static_cast<void>(storage.poll(s_clock));

    std::array<uint8_t, sizeof(app::store::HttpRecord)> rawV0{};
    size_t used = 0U;
    CHECK(app::store::readBlob(app::store::kHttpRecordKey, rawV0, used) == ESP_OK);
    CHECK(used == rawV0.size());
    const auto recV0 = std::bit_cast<app::store::HttpRecord>(rawV0);
    CHECK(recV0.ver == app::store::HttpRecord::kVersion);
    CHECK(recV0.base == v0Srv);
    CHECK(recV0.ext[0U] == core::kPhoneJsonServerExtVersion);
    CHECK(recV0.ext == kDefaultExt);

    // 首次显式写入默认扩展值不得改变最终落盘字节内容。
    CHECK(storage.setPhoneJsonServerExt(kDefaultExt, s_clock));
    s_clock += 500U;
    static_cast<void>(storage.poll(s_clock));
    std::array<uint8_t, sizeof(app::store::HttpRecord)> rawAfterDefaultExt{};
    used = 0U;
    CHECK(app::store::readBlob(app::store::kHttpRecordKey, rawAfterDefaultExt, used) == ESP_OK);
    CHECK(used == rawAfterDefaultExt.size());
    CHECK(rawAfterDefaultExt == rawV0);

    // 改写内存后从 NVS 重新加载，验证 v0 落盘记录可被 validHttpExt() 接受并完整恢复。
    CHECK(storage.setPhoneJsonServer(core::PhoneJsonServerConfig{}, s_clock));
    const auto loadedV0 = storage.loadKeys(std::span{&*httpKey, 1U});
    CHECK(loadedV0.saved == 1U && loadedV0.failed == 0U);
    CHECK(storage.phoneJsonServer() == v0Srv);
    CHECK(storage.phoneJsonServerExt() == kDefaultExt);

    // 已有扩展配置（v1）写入与重新加载往返保持不变。
    core::PhoneJsonServerConfig v1Srv{};
    v1Srv[0U] = 'v';
    v1Srv[1U] = '1';
    v1Srv[36U] = 3U;
    constexpr core::PhoneJsonServerExt kV1Ext{core::kPhoneJsonServerExtVersion, 1U,
                                              core::kPhoneJsonServerCaCustom, 0U};
    CHECK(storage.setPhoneJsonServer(v1Srv, s_clock));
    CHECK(storage.setPhoneJsonServerExt(kV1Ext, s_clock));
    s_clock += 500U;
    static_cast<void>(storage.poll(s_clock));
    CHECK(storage.setPhoneJsonServer(core::PhoneJsonServerConfig{}, s_clock));
    CHECK(storage.setPhoneJsonServerExt(kDefaultExt, s_clock));
    const auto loadedV1 = storage.loadKeys(std::span{&*httpKey, 1U});
    CHECK(loadedV1.saved == 1U && loadedV1.failed == 0U);
    CHECK(storage.phoneJsonServer() == v1Srv);
    CHECK(storage.phoneJsonServerExt() == kV1Ext);
}

/** @brief 验证启动计数、诊断校验、存储阶段只装载剩余键及不可用时的降级。 */
void earlyConfig(unsigned previous, bool nvsAvailable)
{
    auto &context = app::appContext();
    const auto &keys = app::debug::kKeys;
    const auto &mask = keys[app::debug::kIdxMask];
    const auto &report = keys[app::debug::kIdxReport];
    const auto &hex = keys[app::debug::kIdxHex];
    const auto &levels = keys[app::debug::kIdxLogLevel];
    constexpr fw::StoreKey kFails{.ns = "boot",
                                  .key = "fails",
                                  .type = fw::StoreType::kU8,
                                  .maxSize = 1U,
                                  .max = 255,
                                  .help = "boot count"};
    constexpr uint32_t kSavedLevels = fw::logLevelsAll(fw::LogLevel::kWarn);
    constexpr uint32_t kStoreInfo =
        fw::traceBit(fw::TraceCat::kStore) *
        (static_cast<uint32_t>(fw::LogLevel::kInfo) - static_cast<uint32_t>(fw::LogLevel::kWarn));
    constexpr uint32_t kFixtureLevels =
        kSavedLevels | (kStoreInfo << static_cast<unsigned>(fw::TraceCat::kStore));
    CHECK(app::store::writeValue(mask, 1U) == ESP_OK);
    CHECK(app::store::writeValue(report, 3601U) == ESP_OK);
    CHECK(app::store::writeValue(hex, fw::kTraceAllMask + 1U) == ESP_OK);
    CHECK(app::store::writeValue(levels, kFixtureLevels) == ESP_OK);
    if (previous != 0U) {
        CHECK(app::store::writeValue(kFails, previous) == ESP_OK);
    }
    s_nvs_init_result = nvsAvailable ? ESP_OK : ESP_FAIL;
    CHECK(fw::isOk(fw::logInstallDirect(&captureStoreLog, nullptr, &rtos::nowMs)));
    app::loadEarlyConfig(context, nvs_store_init());
    const bool safeDefaults = previous >= 3U;
    const bool readUser = nvsAvailable && !safeDefaults;
    CHECK(context.bootConfig.userNvsReady == nvsAvailable);
    CHECK(context.bootConfig.previousFailures == previous);
    CHECK(context.bootConfig.safeDefaults == safeDefaults);
    CHECK(context.bootConfig.traceMask == (readUser ? 1U : 0U));
    CHECK(context.bootConfig.debugCounts.failed == (readUser ? 2U : 0U));
    CHECK(fw::traceMask() == context.bootConfig.traceMask);
    CHECK(fw::logLevels() == (readUser ? kFixtureLevels : fw::kLogLevelsDefault));
    CHECK(fw::logHexMask() == 0U && context.debug.reportPeriodS() == 0U);
    CHECK(s_store_log.warnings == (readUser ? 2U : safeDefaults ? 1U : 0U));
    uint32_t failures = 0U;
    if (nvsAvailable) {
        CHECK(app::store::readValue(kFails, failures) == ESP_OK && failures == previous + 1U);
    } else {
        CHECK(app::store::readValue(kFails, failures) == ESP_ERR_NVS_NOT_FOUND);
    }

    CHECK(app::store::writeValue(mask, 2U) == ESP_OK);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(s_nvs_init_calls == 1U);
    CHECK(fw::traceMask() == (readUser ? 1U : 0U));
    CHECK(context.debug.reportPeriodS() == 0U);
    if (safeDefaults) {
        uint32_t value = 0U;
        CHECK(app::store::readValue(mask, value) == ESP_OK && value == 2U);
        cli::setOutSink(&captureStoreConsole, false);
        char command[] = "config";
        char group[] = "debug";
        std::array<char *, 2U> argv{command, group};
        const auto &config = app::configCmds().front();
        CHECK(config.handler(config.ctx, static_cast<int>(argv.size()), argv.data()) == 0);
        cli::setOutSink(nullptr, false);
        const std::string_view console{s_store_log.console.data(), s_store_log.consoleSize};
        CHECK(console.find("safe defaults") != std::string_view::npos);
    }
    const std::string_view log{s_store_log.log.data(), s_store_log.logSize};
    CHECK((log.find("Previous boot did not complete") != std::string_view::npos) ==
          (previous != 0U));
    CHECK((log.find("Boot failed 3 times, using default settings") != std::string_view::npos) ==
          safeDefaults);
    CHECK((log.find("store init failed") != std::string_view::npos) == !nvsAvailable);
    constexpr fw::StoreKey kState{.ns = "boot",
                                  .key = "state",
                                  .type = fw::StoreType::kU8,
                                  .maxSize = 1U,
                                  .max = 3U,
                                  .help = "boot flags"};
    constexpr uint32_t kStableMs = 30'000U;
    if (nvsAvailable) {
        uint32_t flags = 0U;
        CHECK(app::store::readValue(kState, flags) == ESP_OK && flags == 0U);
        app::pollBootStable(s_clock);
        s_clock += kStableMs;
        app::pollBootStable(s_clock);
        CHECK(app::store::readValue(kState, flags) == ESP_OK && flags == 0U);

        context.recoveryMode = true;
        context.bootPhase.store(app::BootPhase::kRunning, std::memory_order_release);
        app::pollBootStable(s_clock);
        s_clock += kStableMs;
        app::pollBootStable(s_clock);
        CHECK(app::store::readValue(kState, flags) == ESP_OK && flags == 0U);

        context.recoveryMode = false;
        s_clock = UINT32_MAX - 500U; // 稳定窗口跨时钟回绕仍须等满。
        app::pollBootStable(s_clock);
        s_clock += kStableMs - 1U;
        app::pollBootStable(s_clock);
        CHECK(app::store::readValue(kState, flags) == ESP_OK && flags == 0U);
        app::pollBootStable(++s_clock);
        CHECK(app::store::readValue(kState, flags) == ESP_OK && flags == 1U);
        CHECK(app::store::readValue(kFails, failures) == ESP_OK && failures == previous + 1U);
    } else {
        context.bootPhase.store(app::BootPhase::kRunning, std::memory_order_release);
        app::pollBootStable(s_clock);
        s_clock += kStableMs;
        app::pollBootStable(s_clock);
        CHECK(app::store::readValue(kState, failures) == ESP_ERR_NVS_NOT_FOUND);
    }
}

/** @brief 经真实控制台处理器与执行器验证确认、排他与重启。 */
void factoryReset()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    constexpr auto kStorage = id(ModuleKind::kStorage);
    constexpr auto kLink = id(ExecKind::kLink);
    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array<fw::Module, 1> kModules{{
        {"storage", kStorage, kLink, 0U, &context.storage, &kOps},
    }};
    static constinit rtos::Executor sExecutor{};
    static std::array<StackType_t, AppContext::kLinkStackBytes / sizeof(StackType_t)> sStack{};
    context.linkExecutor = &sExecutor;
    const rtos::ExecutorConfig cfg{.name = "reset_test", .id = kLink, .priority = 5U, .core = 1};
    CHECK(fw::isOk(sExecutor.init(cfg, kModules, viewOf(context.linkStorage, sStack))));
    CHECK(fw::isOk(sExecutor.start()));
    pthread_mutex_init(&s_host_task.lock, nullptr);
    pthread_condattr_t condAttr{};
    pthread_condattr_init(&condAttr);
    pthread_condattr_setclock(&condAttr, CLOCK_MONOTONIC);
    pthread_cond_init(&s_host_task.cond, &condAttr);
    pthread_condattr_destroy(&condAttr);
    s_host_task.notif = 0U;
    s_host_task.started = true;
    fake_current_task = &s_host_task;
    s_use_host_task = true;
    cli::setOutSink(&captureStoreConsole, false);
    char command[] = "freset";
    char yes[] = "yes";
    char no[] = "no";
    std::array<char *, 2> args{command, no};
    const auto &entry = factoryResetCmds().front();
    CHECK(entry.handler(entry.ctx, 1, args.data()) == 0);
    CHECK(entry.handler(entry.ctx, 2, args.data()) != 0 && s_user_erases == 0U);
    args[1] = yes;
    {
        const store::WriteGuard busy;
        CHECK(busy.active());
        CHECK(entry.handler(entry.ctx, 2, args.data()) != 0 && s_user_erases == 0U);
    }
    s_erase_result = ESP_FAIL;
    CHECK(entry.handler(entry.ctx, 2, args.data()) != 0);
    CHECK(s_user_erases == 1U && s_factory_erases == 0U && s_restarts == 0U);
    s_erase_result = ESP_OK;
    CHECK(entry.handler(entry.ctx, 2, args.data()) == 0);
    CHECK(s_user_erases == 2U && s_factory_erases == 0U && s_restarts == 1U);
    const store::WriteGuard after;
    CHECK(!after.active());
    s_use_host_task = false;
    fake_current_task = nullptr;
    if (s_failures != 0) {
        static_cast<void>(
            std::fwrite(s_store_log.console.data(), 1U, s_store_log.consoleSize, stderr));
    }
    cli::setOutSink(nullptr, false);
}

/** @brief 应用开窗、GAP 查询和 LinkManager 角色转移共享同一个到期点。 */
void pairingWindow()
{
    using namespace app;
    const std::array whitelist{kOtherAlarm};
    setup(whitelist);
    auto &link = appContext().bt_link;
    link.installPairingPolicy();
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_DENY);
    CHECK(s_pair_query(kOtherAlarm.bytes.data()) == SPP_SERVER_PAIR_TRUSTED);
    s_link_manager.pairOpen(s_clock);
    CHECK(link.pairStatus(s_clock).remainingMs == core::kPairWindowMs);
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_CONFIRM);
    s_factory_unlocked = true;
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_ALLOW);
    CHECK(s_pair_query(kOtherAlarm.bytes.data()) == SPP_SERVER_PAIR_ALLOW);
    appContext().data.pairPolicy.write({false, false});
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_CONFIRM);
    static_cast<void>(link.poll(s_clock));
    s_link_manager.pairOpen(s_clock);
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_ALLOW);
    fw::Command cmd{.verb = verb(LinkVerb::kPair)};
    cmd.args[0] = 0x58U;
    cmd.args[1] = 0x02U;
    cmd.args[2] = 1U;
    cmd.argLen = 3U;
    fw::CommandResult result{};
    link.onCommand(cmd, result);
    CHECK(fw::isOk(result.status));
    CHECK(link.pairStatus(s_clock).remainingMs == 600000U);
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_CONFIRM);
    core::Actions actions{};
    CHECK(s_link_manager.onOpen(1U, kPhone, s_clock, actions) == core::Role::kPhone);
    s_clock += 599999U;
    CHECK(s_link_manager.onOpen(2U, kAlarm, s_clock, actions) == core::Role::kPending);
    ++s_clock;
    CHECK(s_pair_query(kAlarm.bytes.data()) == SPP_SERVER_PAIR_DENY);
    CHECK(s_link_manager.onFrame(2U, core::kHelloSender, core::kHelloMsgId, s_clock, actions) ==
          core::Role::kNone);
    s_link_manager.tick(s_clock, actions);
    CHECK(!s_link_manager.isPairing());
    s_link_manager.pairOpen(s_clock);
    link.onCommand(fw::Command{.verb = verb(LinkVerb::kPairClose)}, result);
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_DENY);
    CHECK(s_pair_query(kOtherAlarm.bytes.data()) == SPP_SERVER_PAIR_TRUSTED);
    appContext().data.pairPolicy.write({});
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_ALLOW);
    s_factory_unlocked = false;
    CHECK(s_pair_query(kPhone.bytes.data()) == SPP_SERVER_PAIR_DENY);
}

/**
 * @brief 验证 S2：Wi-Fi 模式下经 storage 写白名单与 pair_next，重启进入 BT 模式读到同一白名单且 pair_next 仅生效一次
 * @note 单线程主机测试，非 ISR。
 */
void webS2StorageBt()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    context.radioMode = RadioMode::kWifiConfig;
    s_saved_count = 0U;
    s_saved = {};
    s_store_result = ESP_OK;

    // 1. Wi-Fi 模式启动（不启动 bt_link）：经 storage 写白名单与 pair_next。
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.linkStatus.read().whitelistCount == 0U);
    CHECK(!context.storage.btPairNext());

    const auto makeWlCmd = [](StorageVerb v, const core::BtAddr &addr) {
        fw::Command cmd{};
        cmd.target = id(ModuleKind::kStorage);
        cmd.verb = verb(v);
        cmd.argLen = static_cast<uint8_t>(core::kAddrLen);
        std::copy(addr.bytes.begin(), addr.bytes.end(), cmd.args.begin());
        return cmd;
    };
    const core::BtAddr kThirdAlarm{{21U, 22U, 23U, 24U, 25U, 26U}};
    const core::BtAddr kFourthAlarm{{31U, 32U, 33U, 34U, 35U, 36U}};
    const core::BtAddr kFifthAlarm{{41U, 42U, 43U, 44U, 45U, 46U}};

    fw::CommandResult res{};
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistAdd, kAlarm), res);
    CHECK(res.status == fw::Result::kOk);
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistAdd, kAlarm), res);
    CHECK(res.status == fw::Result::kInvalidState);
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistAdd, kOtherAlarm), res);
    CHECK(res.status == fw::Result::kOk);
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistAdd, kThirdAlarm), res);
    CHECK(res.status == fw::Result::kOk);
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistAdd, kFourthAlarm), res);
    CHECK(res.status == fw::Result::kOk);
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistAdd, kFifthAlarm), res);
    CHECK(res.status == fw::Result::kNoSpace);

    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistDel, kAlarm), res);
    CHECK(res.status == fw::Result::kOk);
    context.storage.onCommand(makeWlCmd(StorageVerb::kWhitelistDel, kAlarm), res);
    CHECK(res.status == fw::Result::kNotFound);

    const auto wifiLink = context.data.linkStatus.read();
    CHECK(wifiLink.whitelistCount == 3U);
    CHECK(wifiLink.whitelist[0] == kOtherAlarm);
    CHECK(wifiLink.whitelist[1] == kThirdAlarm);
    CHECK(wifiLink.whitelist[2] == kFourthAlarm);

    fw::Command pairCmd{};
    pairCmd.target = id(ModuleKind::kStorage);
    pairCmd.verb = verb(StorageVerb::kSetPairNext);
    pairCmd.argLen = 1U;
    pairCmd.args[0] = 1U;
    context.storage.onCommand(pairCmd, res);
    CHECK(res.status == fw::Result::kOk);
    CHECK(context.storage.btPairNext());
    CHECK(context.data.storeStatus.read().btPairNext);
    CHECK(context.storage.savePairPolicy({false, false}));

    // 2. 模拟首次重启进入 BT 模式但 NVS 清零失败：保留 pair_next 待重试且本次不开配对窗口（P2 #7）。
    ModuleTestAccess::resetStorageForReboot();
    context.radioMode = RadioMode::kBluetooth;
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.storage.btPairNext());
    auto sys = context.data.systemStatus.read();
    sys.btReady = true;
    context.data.systemStatus.write(sys);
    nvs_shim_set_write_fail(ESP_FAIL);
    context.bt_link.installPairingPolicy();
    CHECK(fw::isOk(context.bt_link.init()));
    nvs_shim_set_write_fail(ESP_OK);
    CHECK(context.bt_link.pairStatus(s_clock).remainingMs == 0U);
    CHECK(context.storage.btPairNext());
    uint32_t persistedPairNext = 99U;
    CHECK(store::readValue(store::kBtPairNextKey, persistedPairNext) == ESP_OK);
    CHECK(persistedPairNext == 1U);

    // 3. 模拟 NVS 恢复后再次重启进入 BT 模式：读到同一白名单，先清零持久化再自动开启配对窗口。
    ModuleTestAccess::resetStorageForReboot();
    ModuleTestAccess::resetBtLinkForReboot();
    context.radioMode = RadioMode::kBluetooth;
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.storage.btPairNext());
    sys = context.data.systemStatus.read();
    sys.btReady = true;
    context.data.systemStatus.write(sys);
    context.bt_link.installPairingPolicy();
    CHECK(fw::isOk(context.bt_link.init()));

    const auto btWl = s_link_manager.whitelist();
    CHECK(btWl.size() == 3U);
    CHECK(btWl[0] == kOtherAlarm && btWl[1] == kThirdAlarm && btWl[2] == kFourthAlarm);
    CHECK(context.bt_link.pairStatus(s_clock).remainingMs == core::kPairWindowMs);
    CHECK(!context.data.pairPolicy.read().phone0x44Confirm);
    CHECK(context.bt_link.pairStatus(s_clock).confirm);
    CHECK(!context.storage.btPairNext());
    persistedPairNext = 99U;
    CHECK(store::readValue(store::kBtPairNextKey, persistedPairNext) == ESP_OK);
    CHECK(persistedPairNext == 0U);

    // 4. 模拟第三次 BT 重启：pair_next 已清零，不再自动开窗；白名单保持不变。
    ModuleTestAccess::resetStorageForReboot();
    ModuleTestAccess::resetBtLinkForReboot();
    CHECK(fw::isOk(context.storage.init()));
    CHECK(!context.storage.btPairNext());
    sys = context.data.systemStatus.read();
    sys.btReady = true;
    context.data.systemStatus.write(sys);
    context.bt_link.installPairingPolicy();
    CHECK(fw::isOk(context.bt_link.init()));
    CHECK(context.bt_link.pairStatus(s_clock).remainingMs == 0U);
    const auto btWl2 = s_link_manager.whitelist();
    CHECK(btWl2.size() == 3U && btWl2[0] == kOtherAlarm);
}

/** @brief 构造一条 net.* 存储命令（文本类带 payload，使能带单字节）。 */
fw::Command makeNetCmd(app::StorageVerb verbId, std::string_view text, uint8_t enable = 0U)
{
    fw::Command cmd{};
    cmd.target = app::id(app::ModuleKind::kStorage);
    cmd.verb = app::verb(verbId);
    if (verbId == app::StorageVerb::kSetNetEnable) {
        cmd.argLen = 1U;
        cmd.args[0] = enable;
    } else {
        const size_t len = std::min(text.size(), cmd.args.size());
        cmd.argLen = static_cast<uint8_t>(len);
        std::copy_n(text.begin(), len, cmd.args.begin());
    }
    return cmd;
}

/**
 * @brief 验证 net.* 持久化（N1 复审 #10/#12/#13）：NVS 成功为提交点、失败不改视图与 configRev、读回与重启生效
 * @note 单线程主机测试，非 ISR。
 */
void netSettingsPersistence()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    context.bootConfig.safeDefaults = false;
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    auto view = context.data.netConfig.read();
    CHECK(view.available && !view.enable && !view.passSet && view.enableToken == 0U);

    const uint32_t rev0 = context.data.configRev.load(std::memory_order_acquire);
    fw::CommandResult res{};
    auto writes = nvs_shim_blob_writes();
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "cmnet"), res);
    CHECK(fw::isOk(res.status) && nvs_shim_blob_writes() == writes + 1U);
    view = context.data.netConfig.read();
    CHECK(std::string_view{view.apn.data()} == "cmnet" && view.enableToken == 0U);
    CHECK(context.data.configRev.load(std::memory_order_acquire) == rev0 + 1U);
    writes = nvs_shim_blob_writes();
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetUser, "u1"), res);
    CHECK(fw::isOk(res.status) && nvs_shim_blob_writes() == writes + 1U);
    writes = nvs_shim_blob_writes();
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetPass, "secret"), res);
    CHECK(fw::isOk(res.status) && nvs_shim_blob_writes() == writes + 1U);
    writes = nvs_shim_blob_writes();
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 1U), res);
    CHECK(fw::isOk(res.status) && nvs_shim_blob_writes() == writes + 1U);
    view = context.data.netConfig.read();
    CHECK(view.enable && view.passSet && std::string_view{view.user.data()} == "u1");
    CHECK(view.enableToken != 0U && net_store::loadEnable());

    // 非法输入：引号、反斜杠、超长、使能值越界 → kInvalidArg，视图与 configRev 不变。
    const uint32_t rev1 = context.data.configRev.load(std::memory_order_acquire);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "a\"b"), res);
    CHECK(res.status == fw::Result::kInvalidArg);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "a\\b"), res);
    CHECK(res.status == fw::Result::kInvalidArg);
    context.storage.onCommand(
        makeNetCmd(StorageVerb::kSetNetApn, "0123456789012345678901234567890123456789"), res);
    CHECK(res.status == fw::Result::kInvalidArg);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 2U), res);
    CHECK(res.status == fw::Result::kInvalidArg);
    CHECK(context.data.configRev.load(std::memory_order_acquire) == rev1);
    CHECK(std::string_view{context.data.netConfig.read().apn.data()} == "cmnet");

    // NVS 写失败：返回 kIoError，RAM 视图保持旧值，configRev 不递增（先提交后发布）。
    nvs_shim_add_key_fail("apn_v3", ESP_FAIL, 0U);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "other"), res);
    CHECK(res.status == fw::Result::kIoError);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 0U), res);
    CHECK(res.status == fw::Result::kIoError);
    nvs_shim_clear_key_fail();
    view = context.data.netConfig.read();
    CHECK(std::string_view{view.apn.data()} == "cmnet" && view.enable);
    CHECK(context.data.configRev.load(std::memory_order_acquire) == rev1);

    // commitApn 参数校验失败返回 kInvalidArg（非 kIoError），不触发写盘也不发布快照。
    {
        ApnPatch badPatch{};
        badPatch.token = 41U;
        badPatch.mask = 8U;
        badPatch.value.auth = 4U;
        context.data.apnPatch.write(badPatch);
        context.data.ntripToken.store(badPatch.token);
        fw::Command groupCmd{.verb = verb(StorageVerb::kSetApnGroup),
                             .argLen = sizeof(badPatch.token)};
        std::memcpy(groupCmd.args.data(), &badPatch.token, sizeof(badPatch.token));
        const auto writesBeforeBad = nvs_shim_blob_writes();
        context.storage.onCommand(groupCmd, res);
        CHECK(res.status == fw::Result::kInvalidArg && nvs_shim_blob_writes() == writesBeforeBad);
        CHECK(context.data.configRev.load(std::memory_order_acquire) == rev1);
        CHECK(std::string_view{context.data.netConfig.read().apn.data()} == "cmnet");
    }

    // 清空密码 → passSet=false；safeDefaults/NVS 未就绪 → kInvalidState；无 kCellular 板 → kNotSupported。
    const uint32_t stale = view.enableToken;
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetPass, {}), res);
    CHECK(fw::isOk(res.status) && !context.data.netConfig.read().passSet);
    view = context.data.netConfig.read();
    CHECK(view.enableToken != 0U && view.enableToken != stale);
    context.bootConfig.safeDefaults = true;
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "x"), res);
    CHECK(res.status == fw::Result::kInvalidState);
    context.bootConfig.safeDefaults = false;
    context.boardProfile = &main_host_check::kBareBoard;
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "x"), res);
    CHECK(res.status == fw::Result::kNotSupported);
    context.boardProfile = board::byId(board::BoardId::kP2V141);

    // 拨号就绪前重启：apn_v3 已持久化 enable=1，重启后恢复已提交开关。
    CHECK(net_store::loadEnable());
    ModuleTestAccess::resetStorageForReboot();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    CHECK(context.bootConfig.netEnable);
    CHECK(fw::isOk(context.storage.init()));
    view = context.data.netConfig.read();
    CHECK(view.enable && !view.passSet && view.enableToken == 0U);
    CHECK(std::string_view{view.apn.data()} == "cmnet" &&
          std::string_view{view.user.data()} == "u1");

    // 关闭后再开启：运行期保留 PDP 待就绪令牌，旧令牌不清除，匹配令牌清除且不重复写盘。
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 0U), res);
    CHECK(fw::isOk(res.status) && !net_store::loadEnable());
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 1U), res);
    view = context.data.netConfig.read();
    CHECK(fw::isOk(res.status) && net_store::loadEnable() && view.enableToken != 0U);
    const uint32_t beforeReady = view.enableToken;
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetApn, "cmnet"), res);
    view = context.data.netConfig.read();
    CHECK(view.enableToken != 0U && view.enableToken != beforeReady);
    writes = nvs_shim_blob_writes();
    context.data.netReadyToken.store(beforeReady);
    static_cast<void>(context.storage.poll(s_clock));
    CHECK(context.data.netConfig.read().enableToken == view.enableToken);
    context.data.netReadyToken.store(view.enableToken);
    static_cast<void>(context.storage.poll(s_clock));
    CHECK(context.data.netConfig.read().enableToken == 0U && nvs_shim_blob_writes() == writes);

    // 长度不符、字段越界或仅有旧键时均回退默认配置，不读取旧格式。
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("net", NVS_READWRITE, &nvs) == ESP_OK);
    std::array<uint8_t, 99U> raw{};
    size_t rawLen = raw.size();
    CHECK(nvs_get_blob(nvs, "apn_v3", raw.data(), &rawLen) == ESP_OK && rawLen == raw.size());
    CHECK(nvs_set_blob(nvs, "apn_v3", raw.data(), raw.size() - 1U) == ESP_OK);
    CHECK(!net_store::load().enable && !net_store::load().apn.configured);
    auto badAuth = raw;
    badAuth[96U] = 4U;
    CHECK(nvs_set_blob(nvs, "apn_v3", badAuth.data(), badAuth.size()) == ESP_OK);
    CHECK(!net_store::load().enable && !net_store::load().apn.configured);
    auto badEnable = raw;
    badEnable[97U] = 2U;
    CHECK(nvs_set_blob(nvs, "apn_v3", badEnable.data(), badEnable.size()) == ESP_OK);
    CHECK(!net_store::load().enable && !net_store::load().apn.configured);
    auto badNul = raw;
    badNul[31U] = 'a';
    CHECK(nvs_set_blob(nvs, "apn_v3", badNul.data(), badNul.size()) == ESP_OK);
    CHECK(!net_store::load().enable && !net_store::load().apn.configured);
    CHECK(nvs_erase_key(nvs, "apn_v3") == ESP_OK);
    CHECK(nvs_set_u8(nvs, "en", 1U) == ESP_OK);
    CHECK(nvs_set_blob(nvs, "apn_v2", raw.data(), 97U) == ESP_OK);
    CHECK(nvs_set_blob(nvs, "apn_v1", raw.data(), 96U) == ESP_OK);
    const std::array<uint8_t, 6U> legacyApn{5U, 'c', 'm', 'n', 'e', 't'};
    CHECK(nvs_set_blob(nvs, "apn", legacyApn.data(), legacyApn.size()) == ESP_OK);
    CHECK(!net_store::loadEnable() && !net_store::load().apn.configured);
    CHECK(nvs_erase_all(nvs) == ESP_OK);
    nvs_close(nvs);
}

/** @brief 验证配网模式通过 Web 设置入口启停蜂窝，设置时单次落盘并保留运行期 PDP 待就绪状态。 */
void wifiNetEnable()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    context.radioMode = RadioMode::kWifiConfig;
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    CHECK(fw::isOk(context.storage.init()));

    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig execCfg{.name = "web_net_test",
                                       .id = id(ExecKind::kLink),
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(execCfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    NetModule::Runtime rt{};
    context.net.bindContext(context);
    context.net.bindRuntime(rt);
    CHECK(fw::isOk(context.net.init()) && context.net.present() && rt.uartInstalled);

    struct Modem {
        std::string_view reply{};
        bool powered = false;
        bool pdpUp = false;
    } modem;
    rt.engine.bind(
        {.ctx = &modem, .write = +[](void *raw, std::span<const uint8_t> bytes) noexcept {
             auto &sim = *static_cast<Modem *>(raw);
             const std::string_view command{std::bit_cast<const char *>(bytes.data()),
                                            bytes.size()};
             sim.reply = "\r\nOK\r\n";
             if (command.starts_with("AT+CPIN?")) {
                 sim.reply = "\r\n+CPIN: READY\r\nOK\r\n";
             } else if (command.starts_with("AT+CEREG?") || command.starts_with("AT+CREG?")) {
                 sim.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
             } else if (command.starts_with("AT+QIACT=1")) {
                 sim.pdpUp = true;
             } else if (command.starts_with("AT+QIACT?") && sim.pdpUp) {
                 sim.reply = "\r\n+QIACT: 1,1,1,\"10.0.0.2\"\r\nOK\r\n";
             } else if (command.starts_with("AT+QIDEACT=1")) {
                 sim.pdpUp = false;
             }
             return true;
         }});
    rt.fsm.bind(rt.engine,
                {.ctx = &modem,
                 .setPower =
                     +[](void *raw, bool on) noexcept {
                         static_cast<Modem *>(raw)->powered = on;
                         return true;
                     }},
                {});
    uint32_t now = 1000U;
    const auto tick = [&] {
        now += 20U;
        const auto reply = std::exchange(modem.reply, {});
        rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, now);
        static_cast<void>(context.net.poll(now));
        static_cast<void>(context.storage.poll(now));
    };
    const auto enable = [&](std::string_view value) {
        const uint32_t revision = context.data.configRev.load();
        settings::Ticket ticket{};
        CHECK(context.settings.set("net.enable", value, settings::Caller::kWeb, ticket) ==
              settings::Error::kOk);
        runExecutorRound(s_linkRound);
        fw::CommandResult result{};
        CHECK(context.settings.poll(ticket, result) == settings::PollState::kDone &&
              fw::isOk(result.status));
        CHECK(context.data.configRev.load() != revision);
        CHECK(context.data.netConfig.read().enable == (value == "1"));
    };

    tick();
    CHECK(!modem.powered && !net_store::loadEnable());
    auto power = context.data.powerStatus.read();
    power.batteryPct = 50U;
    power.batteryRawPct = 9U;
    context.data.powerStatus.write(power);
    auto writes = nvs_shim_blob_writes();
    enable("1");
    CHECK(nvs_shim_blob_writes() == writes + 1U && net_store::loadEnable());
    CHECK(context.data.netConfig.read().enableToken != 0U);
    tick();
    CHECK(!modem.powered && context.data.netConfig.read().enableToken != 0U);
    // 显示仍低，原始读数回到解除阈值即可新上电。
    power.batteryPct = 5U;
    power.batteryRawPct = 15U;
    context.data.powerStatus.write(power);
    tick();
    CHECK(modem.powered && context.data.netConfig.read().enableToken != 0U);
    writes = nvs_shim_blob_writes();
    const uint32_t deadline = now + 30000U;
    while (!rt.fsm.configReady() && now < deadline) {
        CHECK(context.data.netConfig.read().enableToken != 0U);
        tick();
    }
    CHECK(rt.fsm.configReady() && context.data.netStatus.read().pdpUp && net_store::loadEnable());
    CHECK(context.data.netConfig.read().enableToken == 0U && nvs_shim_blob_writes() == writes);

    writes = nvs_shim_blob_writes();
    enable("0");
    CHECK(!net_store::loadEnable() && nvs_shim_blob_writes() == writes + 1U);
    CHECK(context.data.netConfig.read().enableToken == 0U);
    const uint32_t offDeadline = now + 2020U;
    while (modem.powered && now < offDeadline) {
        tick();
    }
    CHECK(!modem.powered && !modem.pdpUp);
}

/** @brief 验证 Wi-Fi 模式下的 MQTT 会话。 @param tls: 验证 TLS CA 更新与重连。 */
void wifiMqttAllowed(bool tls = false, bool stream = false)
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    context.radioMode = RadioMode::kWifiConfig;
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    CHECK(fw::isOk(context.storage.init()));

    std::array<char, 17U> sn{};
    std::memcpy(sn.data(), "P2WIFI01", sizeof("P2WIFI01"));
    context.data.settingsSn.write(sn);

    NetConfigView netCfg = context.data.netConfig.read();
    netCfg.available = true;
    netCfg.enable = true;
    netCfg.enableRevision = 1U;
    context.data.netConfig.write(netCfg);

    mqtt::Config mqttCfg{};
    std::memcpy(mqttCfg.host.data(), "broker.test", sizeof("broker.test"));
    mqttCfg.port = tls ? 8883U : 1883U;
    mqttCfg.tls = tls;
    mqttCfg.enable = true;
    mqttCfg.interval = 60U;
    context.data.mqttConfig.write(mqttCfg);
    if (stream) {
        // 持续 NTRIP 读流：QIRD 应答永远非空，AT 引擎在 LinkFsm 轮询之后几乎总被占用。
        cellular::NtripConfig ntripCfg{.enable = true};
        std::memcpy(ntripCfg.host.data(), "caster.example", 14U);
        std::memcpy(ntripCfg.mount.data(), "ABCDEFGHIJKLMNOP", 16U);
        context.data.ntripConfig.write(ntripCfg);
    }

    auto power = context.data.powerStatus.read();
    power.batteryPct = 80U;
    context.data.powerStatus.write(power);

    NetModule::Runtime rt{};
    context.net.bindContext(context);
    context.net.bindRuntime(rt);
    CHECK(fw::isOk(context.net.init()) && context.net.present() && rt.uartInstalled);

    struct Modem {
        std::string reply{};
        std::string urc{};
        std::string rxPayload{};
        bool powered = false;
        bool pdpUp = false;
        bool expectingPayload = false;
        bool expectingWill = false;
        bool expectingCa = false;
        bool caCacheHit = false;
        std::string caPath{};
        std::string boundCa{};
        std::string caUploadCmd{};
        std::string uploadedCa{};
        unsigned uploads = 0U;
        unsigned sessionCacheDisabled = 0U;
        unsigned opens = 0U;
        unsigned discs = 0U;
        unsigned qirds = 0U;
        unsigned pubMsgId = 0U;
        bool expectingNtripReq = false;
        bool flood = false;
    } modem;

    // onUrc 需要访问 runtime，而 write 需要 modem；通过包装 struct 统一透传。
    struct HookCtx {
        Modem *modem;
        NetModule::Runtime *rt;
    } hookCtx{&modem, &rt};
    rt.engine.bind(
        {.ctx = &hookCtx,
         .write =
             +[](void *raw, std::span<const uint8_t> bytes) noexcept {
                 auto &sim = *static_cast<HookCtx *>(raw)->modem;
                 const std::string_view cmd{std::bit_cast<const char *>(bytes.data()),
                                            bytes.size()};
                 if (sim.expectingCa) {
                     sim.expectingCa = false;
                     sim.uploadedCa = cmd;
                     unsigned checksum = 0U;
                     for (size_t i = 0; i < bytes.size(); ++i) {
                         checksum ^= static_cast<unsigned>(bytes[i]) << (i % 2U == 0U ? 8U : 0U);
                     }
                     std::array<char, 64> reply{};
                     std::snprintf(reply.data(), reply.size(), "\r\n+QFUPL: %zu,%04x\r\nOK\r\n",
                                   bytes.size(), checksum);
                     sim.reply = reply.data();
                     return true;
                 }
                 if (sim.expectingWill) {
                     sim.expectingWill = false;
                     sim.reply = "\r\nOK\r\n";
                     return true;
                 }
                 if (sim.expectingNtripReq) {
                     sim.expectingNtripReq = false;
                     sim.reply = "\r\nSEND OK\r\n";
                     sim.urc = "\r\n+QIURC: \"recv\",0\r\n";
                     return true;
                 }
                 if (sim.expectingPayload) {
                     sim.expectingPayload = false;
                     sim.reply =
                         "\r\nOK\r\n+QMTPUBEX: 2," + std::to_string(sim.pubMsgId) + ",0\r\n";
                     return true;
                 }
                 sim.reply = "\r\nOK\r\n";
                 if (cmd.starts_with("AT+CPIN?")) {
                     sim.reply = "\r\n+CPIN: READY\r\nOK\r\n";
                 } else if (cmd.starts_with("AT+CEREG?") || cmd.starts_with("AT+CREG?")) {
                     sim.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
                 } else if (cmd.starts_with("AT+QIACT=1")) {
                     sim.pdpUp = true;
                 } else if (cmd.starts_with("AT+QIACT?") && sim.pdpUp) {
                     sim.reply = "\r\n+QIACT: 1,1,1,\"10.0.0.2\"\r\nOK\r\n";
                 } else if (cmd.starts_with("AT+QFLST=")) {
                     sim.caPath = cmd;
                     if (sim.caCacheHit) {
                         const auto path = cmd.substr(sizeof("AT+QFLST=\"") - 1U);
                         sim.reply = "\r\n+QFLST: \"" +
                                     std::string{path.substr(0U, path.size() - 1U)} + "," +
                                     std::to_string(sim.uploadedCa.size()) + "\r\nOK\r\n";
                     }
                 } else if (cmd.starts_with("AT+QFUPL=")) {
                     ++sim.uploads;
                     sim.caUploadCmd = cmd;
                     sim.expectingCa = true;
                     sim.reply = "\r\nCONNECT\r\n";
                 } else if (cmd.starts_with("AT+QSSLCFG=\"cacert\"")) {
                     sim.boundCa = cmd;
                 } else if (cmd == "AT+QSSLCFG=\"session_cache\",2,0\r") {
                     ++sim.sessionCacheDisabled;
                 } else if (cmd.starts_with("AT+QMTCFG=\"willex\"")) {
                     sim.expectingWill = true;
                     sim.reply = "\r\n>";
                 } else if (cmd.starts_with("AT+QMTOPEN=")) {
                     ++sim.opens;
                     sim.reply = "\r\nOK\r\n+QMTOPEN: 2,0\r\n";
                 } else if (cmd.starts_with("AT+QMTCONN=")) {
                     sim.reply = "\r\nOK\r\n+QMTCONN: 2,0,0\r\n";
                 } else if (cmd.starts_with("AT+QMTSUB=")) {
                     unsigned msgId = 0U;
                     static_cast<void>(std::sscanf(cmd.data(), "AT+QMTSUB=2,%u", &msgId));
                     sim.reply = "\r\nOK\r\n+QMTSUB: 2," + std::to_string(msgId) + ",0,1,1\r\n";
                 } else if (cmd.starts_with("AT+QMTPUBEX=")) {
                     unsigned msgId = 0U;
                     static_cast<void>(std::sscanf(cmd.data(), "AT+QMTPUBEX=2,%u", &msgId));
                     sim.pubMsgId = msgId;
                     sim.expectingPayload = true;
                     sim.reply = "\r\n>";
                 } else if (cmd.starts_with("AT+QMTRECV=")) {
                     sim.reply = sim.rxPayload;
                 } else if (cmd.starts_with("AT+QMTDISC=")) {
                     ++sim.discs;
                     sim.reply = "\r\nOK\r\n+QMTDISC: 2,0\r\n";
                 } else if (cmd.starts_with("AT+QMTCLOSE=")) {
                     sim.reply = "\r\nOK\r\n+QMTCLOSE: 2,0\r\n";
                 } else if (cmd.starts_with("AT+QIOPEN=1,0,")) {
                     sim.urc = "\r\n+QIOPEN: 0,0\r\n";
                 } else if (cmd.starts_with("AT+QISEND=0,")) {
                     sim.expectingNtripReq = true;
                     sim.reply = "\r\n> ";
                 } else if (cmd.starts_with("AT+QIRD=0,")) {
                     // 永远非空：每次读取后 recvPending 保持置位，LinkFsm 立即排队下一次 QIRD。
                     ++sim.qirds;
                     if (sim.qirds == 1U) {
                         sim.reply = "\r\n+QIRD: 14\r\nICY 200 OK\r\n\r\n\r\nOK\r\n";
                     } else if (sim.flood) {
                         sim.reply = "\r\n+QIRD: 4\r\nabcd\r\nOK\r\n";
                     } else {
                         sim.reply = "\r\n+QIRD: 0\r\n\r\nOK\r\n";
                     }
                 }
                 return true;
             },
         .onUrc =
             +[](void *raw, std::string_view line) noexcept {
                 auto *runtime = static_cast<HookCtx *>(raw)->rt;
                 if (line.starts_with("+QMT")) {
                     runtime->mqtt.onUrc(line, s_clock);
                 } else {
                     runtime->fsm.onUrc(line, s_clock);
                 }
             },
         .urcPrefixes = mqtt::Client::prefixes()});
    rt.fsm.bind(rt.engine,
                {.ctx = &modem,
                 .setPower =
                     +[](void *raw, bool on) noexcept {
                         static_cast<Modem *>(raw)->powered = on;
                         return true;
                     }},
                {});

    s_clock = 1000U;
    const auto tick = [&] {
        s_clock += 50U;
        if (!modem.reply.empty()) {
            const auto reply = std::exchange(modem.reply, {});
            rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, s_clock);
        }
        if (!modem.urc.empty()) {
            const auto urc = std::exchange(modem.urc, {});
            rt.engine.feed({std::bit_cast<const uint8_t *>(urc.data()), urc.size()}, s_clock);
        }
        static_cast<void>(context.net.poll(s_clock));
    };

    if (stream) {
        // 持续非空 QIRD 下 CA 变为过期：TLS 会话必须被关闭；明文会话不受影响。
        const auto online = [&] {
            return context.data.mqttStatus.read().state == mqtt::State::kOnline;
        };
        const auto runUntil = [&](auto ready, uint32_t ms) {
            const uint32_t deadline = s_clock + ms;
            while (!ready() && s_clock < deadline) {
                tick();
            }
            return ready();
        };
        ca::setTime(ca_fixture::kNow);
        if (tls) {
            constexpr auto kOwner = ca::Owner::kHttp;
            const std::string_view pem = ca_fixture::kValid;
            CHECK(ca::begin(kOwner, ca::Target::kMqtt, pem.size(), s_clock) == ca::Result::kOk);
            CHECK(ca::append(kOwner, 0U, ca_fixture::bytes(pem), s_clock) == ca::Result::kOk);
            CHECK(ca::seal(kOwner, s_clock) == ca::Result::kOk);
            ca::Info meta{};
            CHECK(ca::finish(ca::time(), {}, nullptr, meta) == ca::Result::kOk);
        }
        // 先让 MQTT 在空闲链路上完成建链，再放开持续非空读流。
        CHECK(runUntil(online, 60000U));
        CHECK(rt.ntrip.state() == cellular::NtripState::kStreaming || modem.qirds > 0U);
        modem.flood = true;
        modem.urc = "\r\n+QIURC: \"recv\",0\r\n";
        CHECK(runUntil([&] { return modem.qirds > 20U; }, 20000U));
        CHECK(online() && modem.discs == 0U);
        // 把时钟推过证书有效期上沿；CA 在有效期内曾被判定可用，之后变为过期。
        ca::setTime(ca_fixture::kNow + 100LL * 365LL * 86400LL);
        const unsigned before = modem.qirds;
        if (tls) {
            CHECK(runUntil([&] { return modem.discs > 0U; }, 15000U));
            CHECK(!online());
        } else {
            CHECK(!runUntil([&] { return modem.discs > 0U; }, 15000U));
            CHECK(online());
        }
        // 关闭窗口之后 NTRIP 读流继续推进，不会被优先关闭标记卡死。
        CHECK(runUntil([&] { return modem.qirds > before + 20U; }, 20000U));
        CHECK(rt.mqttCaCloseDeadline == 0U);
        return;
    }

    if (tls) {
        const auto noCa = [&] {
            const auto status = context.data.mqttStatus.read();
            return status.state == mqtt::State::kBackoff &&
                   std::string_view{mqtt::errorText(status)} == "no CA imported";
        };
        const auto runUntil = [&](auto ready) {
            const uint32_t deadline = s_clock + 60000U;
            while (!ready() && s_clock < deadline) {
                tick();
            }
            CHECK(ready());
        };
        runUntil(noCa);
        CHECK(modem.opens == 0U && modem.caPath.empty());
        ca::setTime(ca_fixture::kNow);
        const auto import = [&](std::string_view pem) {
            constexpr auto kOwner = ca::Owner::kHttp;
            CHECK(ca::begin(kOwner, ca::Target::kMqtt, pem.size(), s_clock) == ca::Result::kOk);
            CHECK(ca::append(kOwner, 0U, ca_fixture::bytes(pem), s_clock) == ca::Result::kOk);
            CHECK(ca::seal(kOwner, s_clock) == ca::Result::kOk);
            ca::Info meta{};
            CHECK(ca::finish(ca::time(), {}, nullptr, meta) == ca::Result::kOk);
            return "UFS:n3a_" + std::string{ca::hexOf(meta.hash).data(), 16U} + ".pem";
        };
        const auto online = [&] {
            return context.data.mqttStatus.read().state == mqtt::State::kOnline;
        };
        const auto checkCa = [&](std::string_view path, std::string_view pem, unsigned opens) {
            runUntil([&] { return modem.opens == opens && online(); });
            CHECK(modem.caPath == "AT+QFLST=\"" + std::string{path} + "\"\r");
            CHECK(modem.boundCa == "AT+QSSLCFG=\"cacert\",2,\"" + std::string{path} + "\"\r");
            CHECK(modem.sessionCacheDisabled == opens);
            CHECK(modem.uploadedCa == pem);
        };
        CHECK(import(ca_fixture::kValid) == "UFS:n3a_97f8b56f34d00ce4.pem");
        constexpr auto kPhoneOwner = ca::Owner::kPhone;
        CHECK(ca::begin(kPhoneOwner, ca::Target::kNtrip, 1U, s_clock) == ca::Result::kOk);
        runUntil([&] {
            const auto status = context.data.mqttStatus.read();
            return std::string_view{mqtt::errorText(status)} == "CA storage busy";
        });
        CHECK(modem.uploads == 0U);
        ca::cancel(kPhoneOwner);
        runUntil([&] { return modem.expectingCa; });
        CHECK(ca::begin(kPhoneOwner, ca::Target::kNtrip, 1U, s_clock) == ca::Result::kBusy);
        modem.reply.clear(); // 取消仍在等待 CONNECT 的 QFUPL，模块尚未收到 PEM。
        modem.expectingCa = false;
        rt.engine.reset(s_clock);
        CHECK(ca::begin(kPhoneOwner, ca::Target::kNtrip, 1U, s_clock) == ca::Result::kOk);
        ca::cancel(kPhoneOwner);
        checkCa("UFS:n3a_97f8b56f34d00ce4.pem", ca_fixture::kValid, 1U);
        CHECK(modem.uploads == 2U);
        const auto changed = std::string{ca_fixture::kValid} + std::string{ca_fixture::kValid} +
                             std::string{ca_fixture::kValid};
        const auto nextPath = import(changed);
        CHECK(nextPath != "UFS:n3a_97f8b56f34d00ce4.pem");
        checkCa(nextPath, changed, 2U);
        CHECK(modem.caUploadCmd ==
              "AT+QFUPL=\"" + nextPath + "\"," + std::to_string(changed.size()) + ",3,0\r");
        CHECK(modem.uploads == 3U);
        modem.caCacheHit = true;
        CHECK(ca::begin(kPhoneOwner, ca::Target::kNtrip, 1U, s_clock) == ca::Result::kOk);
        rt.mqtt.reconnect();
        checkCa(nextPath, changed, 3U);
        CHECK(modem.uploads == 3U);
        ca::cancel(kPhoneOwner);
        CHECK(ca::erase(ca::Target::kMqtt) == ca::Result::kOk);
        runUntil(noCa);
        CHECK(modem.opens == 3U);
        return;
    }

    const uint32_t onlineDeadline = s_clock + 60000U;
    while (context.data.mqttStatus.read().state != mqtt::State::kOnline &&
           s_clock < onlineDeadline) {
        tick();
    }
    CHECK(context.radioMode == RadioMode::kWifiConfig);
    CHECK(context.data.mqttStatus.read().state == mqtt::State::kOnline);
    CHECK(modem.sessionCacheDisabled == 0U);

    // 模拟低电锁存只限制新上电，退出模拟后按真实 ADC 解除。
    power::setSimulatedBatteryPct(5U);
    power.batterySimSession = power::simulatedBatterySession().session;
    power.batteryPct = 5U;
    power.batteryRawPct = board::kBatteryPctUnknown;
    context.data.powerStatus.write(power);
    for (unsigned i = 0U; i < 20U; ++i) {
        tick();
        CHECK(rt.gate.lowLatched() && context.data.mqttStatus.read().state == mqtt::State::kOnline);
    }
    CHECK(modem.discs == 0U);
    power::setSimulatedBatteryPct(board::kBatteryPctUnknown);
    power.batterySimSession = power::simulatedBatterySession().session;
    power.batteryRawPct = 60U;
    context.data.powerStatus.write(power);
    tick();
    CHECK(!rt.gate.lowLatched());

    // Wi-Fi 模式下收到标准 S0 alarm.remote active=1：stepServerWarning 启动并保持活跃。
    constexpr std::string_view kWarnStart1 =
        R"({"v":1,"id":101,"op":"alarm.remote","args":{"active":1}})";
    modem.rxPayload = "\r\n+QMTRECV: 2,50,\"p2/P2WIFI01/req\"," +
                      std::to_string(kWarnStart1.size()) + ",\"" + std::string(kWarnStart1) +
                      "\"\r\nOK\r\n";
    constexpr std::string_view kUrc = "+QMTRECV: 2,0\r\n";
    rt.engine.feed({std::bit_cast<const uint8_t *>(kUrc.data()), kUrc.size()}, s_clock);
    for (int i = 0; i < 20 && !rt.serverWarning.active; ++i) {
        tick();
    }
    CHECK(rt.mqtt.warning().present && rt.mqtt.warning().value == 1U);
    CHECK(rt.serverWarning.active && context.data.remoteSpeaker.load());
    // 多轮 Wi-Fi 轮询不得把服务器报警停掉。
    for (int i = 0; i < 5; ++i) {
        tick();
    }
    CHECK(rt.serverWarning.active && context.data.remoteSpeaker.load());

    // 收到 active=0 后正常停止报警。
    constexpr std::string_view kWarnStop =
        R"({"v":1,"id":102,"op":"alarm.remote","args":{"active":0}})";
    modem.rxPayload = "\r\n+QMTRECV: 2,51,\"p2/P2WIFI01/req\"," + std::to_string(kWarnStop.size()) +
                      ",\"" + std::string(kWarnStop) + "\"\r\nOK\r\n";
    rt.engine.feed({std::bit_cast<const uint8_t *>(kUrc.data()), kUrc.size()}, s_clock);
    for (int i = 0; i < 20 && rt.serverWarning.active; ++i) {
        tick();
    }
    CHECK(rt.mqtt.warning().value == 2U && !rt.serverWarning.active &&
          !context.data.remoteSpeaker.load());

    // 再次激活后通过 kMqttDisconnect 手动停用：stepServerWarning 同步停止报警。
    constexpr std::string_view kWarnStart2 =
        R"({"v":1,"id":103,"op":"alarm.remote","args":{"active":1}})";
    modem.rxPayload = "\r\n+QMTRECV: 2,52,\"p2/P2WIFI01/req\"," +
                      std::to_string(kWarnStart2.size()) + ",\"" + std::string(kWarnStart2) +
                      "\"\r\nOK\r\n";
    rt.engine.feed({std::bit_cast<const uint8_t *>(kUrc.data()), kUrc.size()}, s_clock);
    for (int i = 0; i < 20 && !rt.serverWarning.active; ++i) {
        tick();
    }
    CHECK(rt.serverWarning.active && context.data.remoteSpeaker.load());
    fw::CommandResult cmdRes{};
    context.net.onCommand({.verb = static_cast<uint8_t>(NetVerb::kMqttDisconnect)}, cmdRes);
    CHECK(fw::isOk(cmdRes.status));
    tick();
    CHECK(!rt.serverWarning.active && !context.data.remoteSpeaker.load());
}

/** @brief 验证 HTTPS 证书探测经 kNet 命令、URC 分发与 DataCenter 状态的完整链路。 */
void httpProbeThroughNet()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    context.radioMode = RadioMode::kWifiConfig;
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    CHECK(fw::isOk(context.storage.init()));

    NetConfigView netCfg = context.data.netConfig.read();
    netCfg.available = true;
    netCfg.enable = true;
    netCfg.enableRevision = 1U;
    context.data.netConfig.write(netCfg);
    auto power = context.data.powerStatus.read();
    power.batteryPct = 80U;
    context.data.powerStatus.write(power);

    NetModule::Runtime rt{};
    context.net.bindContext(context);
    context.net.bindRuntime(rt);
    CHECK(fw::isOk(context.net.init()) && context.net.present() && rt.uartInstalled);

    struct Modem {
        std::string reply{};
        std::string uploadedCa{};
        std::string url{};
        bool pdpUp = false;
        bool expectingCa = false;
        bool expectingUrl = false;
        bool holdGet = false; // true：QHTTPGET 只回 OK，不给结果 URC
        bool getSent = false;
        unsigned uploads = 0U;
        unsigned stops = 0U;
    };
    static Modem s_modem{};
    s_modem = {};
    ModuleTestAccess::bindNetModem(
        context.net, +[](void *, std::span<const uint8_t> bytes) noexcept {
            auto &sim = s_modem;
            const std::string_view cmd{std::bit_cast<const char *>(bytes.data()), bytes.size()};
            if (sim.expectingCa) {
                sim.expectingCa = false;
                sim.uploadedCa = cmd;
                unsigned checksum = 0U;
                for (size_t i = 0; i < bytes.size(); ++i) {
                    checksum ^= static_cast<unsigned>(bytes[i]) << (i % 2U == 0U ? 8U : 0U);
                }
                std::array<char, 64> reply{};
                std::snprintf(reply.data(), reply.size(), "\r\n+QFUPL: %zu,%04x\r\nOK\r\n",
                              bytes.size(), checksum);
                sim.reply = reply.data();
                return true;
            }
            if (sim.expectingUrl) {
                sim.expectingUrl = false;
                sim.url = cmd;
                sim.reply = "\r\nOK\r\n";
                return true;
            }
            sim.reply = "\r\nOK\r\n";
            if (cmd.starts_with("AT+CPIN?")) {
                sim.reply = "\r\n+CPIN: READY\r\nOK\r\n";
            } else if (cmd.starts_with("AT+CEREG?") || cmd.starts_with("AT+CREG?")) {
                sim.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
            } else if (cmd.starts_with("AT+QIACT=1")) {
                sim.pdpUp = true;
            } else if (cmd.starts_with("AT+QIACT?") && sim.pdpUp) {
                sim.reply = "\r\n+QIACT: 1,1,1,\"10.0.0.2\"\r\nOK\r\n";
            } else if (cmd.starts_with("AT+QFLST=")) {
                sim.reply = "\r\n+CME ERROR: 405\r\n";
            } else if (cmd.starts_with("AT+QFUPL=")) {
                ++sim.uploads;
                sim.expectingCa = true;
                sim.reply = "\r\nCONNECT\r\n";
            } else if (cmd.starts_with("AT+QHTTPURL=")) {
                sim.expectingUrl = true;
                sim.reply = "\r\nCONNECT\r\n";
            } else if (cmd.starts_with("AT+QHTTPGET=")) {
                sim.getSent = true;
                sim.reply = sim.holdGet ? "\r\nOK\r\n" : "\r\nOK\r\n\r\n+QHTTPGET: 0,200,15\r\n";
            } else if (cmd.starts_with("AT+QHTTPSTOP")) {
                ++sim.stops;
            }
            return true;
        });
    rt.fsm.bind(rt.engine,
                {.ctx = &s_modem, .setPower = +[](void *, bool) noexcept { return true; }}, {});

    s_clock = 1000U;
    const auto tick = [&] {
        s_clock += 50U;
        if (!s_modem.reply.empty()) {
            const auto reply = std::exchange(s_modem.reply, {});
            rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, s_clock);
        }
        static_cast<void>(context.net.poll(s_clock));
    };
    const auto runUntil = [&](auto done) {
        const uint32_t deadline = s_clock + 60000U;
        while (!done() && s_clock < deadline) {
            tick();
        }
        CHECK(done());
    };
    const auto status = [&] { return context.data.httpStatus.read(); };
    uint32_t token = 0U;
    // 与控制台一致：先写请求槽，再用小端令牌投递命令。
    const auto probe = [&](std::string_view url, bool readBody, uint32_t cmdToken) {
        HttpProbeRequest req{};
        std::memcpy(req.url.data(), url.data(), url.size());
        req.token = token;
        req.readBody = readBody;
        context.data.httpRequest.write(req);
        fw::Command cmd{};
        cmd.verb = static_cast<uint8_t>(NetVerb::kHttpProbe);
        cmd.argLen = sizeof(cmdToken);
        for (size_t i = 0U; i < sizeof(cmdToken); ++i) {
            cmd.args[i] = static_cast<uint8_t>(cmdToken >> (8U * i));
        }
        fw::CommandResult res{};
        context.net.onCommand(cmd, res);
        return res;
    };
    const auto nextToken = [&] { return ++token; };
    constexpr std::string_view kUrl = "https://example.com/ca-probe";

    runUntil([&] { return rt.fsm.configReady(); });
    CHECK(status().state == http::State::kIdle);

    // 无 CA：命令被同步拒绝，原因经 httpStatus 暴露。
    auto res = probe(kUrl, false, nextToken());
    CHECK(res.status == fw::Result::kInvalidState && res.detail == http::kNoCa);
    CHECK(status().state == http::State::kFailed && status().error == http::kNoCa);

    ca::setTime(ca_fixture::kNow);
    constexpr auto kOwner = ca::Owner::kHttp;
    CHECK(ca::begin(kOwner, ca::Target::kHttp, ca_fixture::kValid.size(), s_clock) ==
          ca::Result::kOk);
    CHECK(ca::append(kOwner, 0U, ca_fixture::bytes(ca_fixture::kValid), s_clock) ==
          ca::Result::kOk);
    CHECK(ca::seal(kOwner, s_clock) == ca::Result::kOk);
    ca::Info meta{};
    CHECK(ca::finish(ca::time(), {}, nullptr, meta) == ca::Result::kOk);
    tick(); // refreshHttpCa 在 poll 中绑定新版本

    // URL 非法 / 令牌过期。
    res = probe("http://example.com/", false, nextToken());
    CHECK(res.status == fw::Result::kInvalidArg && res.detail == http::kBadUrl);
    CHECK(status().state == http::State::kFailed && status().error == http::kBadUrl);
    nextToken();
    res = probe(kUrl, false, token - 1U);
    CHECK(res.status == fw::Result::kInvalidState && res.detail == 0);

    // 成功路径：QHTTPGET 结果 URC 经 NetModule 的 URC 钩子路由到探测器。
    res = probe(kUrl, false, nextToken());
    CHECK(res.status == fw::Result::kOk);
    CHECK(status().state == http::State::kRunning);
    CHECK(probe(kUrl, false, nextToken()).status == fw::Result::kBusy);
    CHECK(status().state == http::State::kRunning); // 拒绝重复启动不破坏在途探测
    runUntil([&] { return status().state != http::State::kRunning; });
    const auto done = status();
    CHECK(done.state == http::State::kOk && done.httpCode == 200U && done.contentLen == 15U);
    CHECK(done.step == http::Step::kDone && done.error == 0);
    CHECK(s_modem.uploads == 1U && s_modem.uploadedCa == ca_fixture::kValid);
    CHECK(s_modem.url == kUrl);
    const auto hashHex = ca::hexOf(meta.hash); // 持有数组，避免 string_view 悬空
    const std::string_view expectedHash{hashHex.data(), 16U};
    CHECK(std::string_view{done.caHashPrefix.data()} == expectedHash);
    // 借用的 CA 事务缓冲已归还，其他所有者可立即开始上传。
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kNtrip, 1U, s_clock) == ca::Result::kOk);
    ca::cancel(ca::Owner::kPhone);

    // 中止：结果 URC 不来，kHttpAbort 立即进入失败并清理会话、归还 CA。
    s_modem.holdGet = true;
    s_modem.getSent = false;
    res = probe(kUrl, false, nextToken());
    CHECK(res.status == fw::Result::kOk);
    runUntil([&] { return s_modem.getSent; });
    CHECK(status().state == http::State::kRunning);
    fw::CommandResult abortRes{};
    context.net.onCommand({.verb = static_cast<uint8_t>(NetVerb::kHttpAbort)}, abortRes);
    CHECK(abortRes.status == fw::Result::kOk);
    runUntil([&] { return !rt.httpProbe.active(); });
    CHECK(status().state == http::State::kFailed);
    CHECK(s_modem.stops == 1U);
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kNtrip, 1U, s_clock) == ca::Result::kOk);
    ca::cancel(ca::Owner::kPhone);
}

/** @brief 验证未绑定 UART 时可安全唤醒，绑定后唤醒事件能打断等待。 */
void netWake()
{
    using namespace app;
    auto &net = appContext().net;
    net.wake();
    NetModule::Runtime rt{};
    ModuleTestAccess::bindNet(rt);
    net.wake();

    constexpr unsigned kQueueLength = 2U;
    std::array<uint8_t, kQueueLength * sizeof(uart_event_t)> storage{};
    StaticQueue_t queue{};
    rt.uartQueue = xQueueCreateStatic(kQueueLength, sizeof(uart_event_t), storage.data(), &queue);
    CHECK(rt.uartQueue != nullptr);
    if (rt.uartQueue == nullptr) {
        return;
    }

    UartWaitProbe wait{.cond = &queue.cond};
    std::thread waiter([&] {
        s_uart_wait_probe = &wait;
        net.wait(2000U);
    });
    CHECK(wait.entered.try_acquire_for(std::chrono::seconds(2)));
    net.wake();
    waiter.join();
    CHECK(queue.head == 1U && queue.count == 0U);
    CHECK(rt.uartOverflows == 0U);
    vQueueDelete(&queue);
}

/** @brief 截获生产路径使用的 4G 日志，核对阶段、SIM 和注册状态短文本。 */
void netLogWords()
{
    bool matched = false;
    const auto capture =
        +[](void *ctx, const fw::LogHeader &header, std::span<const uint8_t> payload) noexcept {
            if (header.cat == fw::TraceCat::kSys) {
                constexpr std::string_view kExpected =
                    "net: phase sim_check->register sim=ready reg=searching L0 csq=99";
                *static_cast<bool *>(ctx) = std::ranges::equal(payload, kExpected);
            }
        };
    CHECK(fw::isOk(fw::logInstallDirect(capture, &matched, &rtos::nowMs)));
    app::logLinkTransition(cellular::Phase::kSimCheck, {.phase = cellular::Phase::kRegister,
                                                        .sim = cellular::SimStatus::kReady,
                                                        .reg = cellular::RegStatus::kSearching});
    CHECK(matched);
}

/** @brief 经真实路由校验 NAV 0x09、0x02 及 APN 原子组写结果。 */
void phoneGsmConfig()
{
    using namespace app;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    setup();
    CHECK(fw::isOk(context.storage.init()));
    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig cfg{.name = "gsm_test",
                                   .id = id(ExecKind::kLink),
                                   .yieldTicks = 0U,
                                   .wait = &waitExecutorRound,
                                   .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(cfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    open(1U, kPhone);
    uint32_t tick = s_clock;
    const auto send = [&](uint16_t msg, uint8_t type, std::span<const uint8_t> payload = {},
                          uint8_t sender = proto::sender::kApp) {
        append(0U, msg, sender, type, payload);
        dirty(0U);
        link_round(tick);
    };
    const auto expect = [&](size_t index, uint16_t msg, uint8_t type,
                            std::span<const uint8_t> want) {
        CHECK(s_write_calls == index + 1U);
        proto::FrameParser parser{};
        proto::FrameView frame{};
        bool complete = false;
        for (auto byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == msg && frame.type == type &&
              std::ranges::equal(frame.payload, want));
    };
    fw::CommandResult result{};
    CHECK(!net_store::loadEnable());
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 1U), result);
    CHECK(fw::isOk(result.status) && net_store::loadEnable() &&
          context.data.netConfig.read().enableToken != 0U);
    context.storage.onCommand(
        makeNetCmd(StorageVerb::kSetNetApn, "abcdefghijklmnopqrstuvwxyz12345"), result);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetUser, "0123456789abcdefghijklmnop"),
                              result);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetPass, "keep-me"), result);
    auto snap =
        cellular::LinkSnapshot{.sim = cellular::SimStatus::kReady, .pdpUp = true, .csq = 16U};
    context.data.netStatus.write(snap);
    std::array<uint8_t, 96U> want{};
    want[1] = 16U;
    want[2] = 1U;
    want[3] = 1U;
    std::memcpy(want.data() + 16, "abcdefghijklmnopqrstuvwxyz12345", 31);
    std::memcpy(want.data() + 52, "0123456789abcdef", 16);
    want[89] = 1U; // 旧配置用户名非空时沿用 PAP。
    want[92] = 1U;
    send(9U, proto::msg_type::kQuery);
    expect(0U, 9U, proto::msg_type::kQueryRes, want);
    std::array<uint8_t, core::kDevStateLen> dev{3U, 1U, 1U, 0x83U, 0x81U, 0x81U};
    dev[9] = dev[10] = dev[11] = 0x81U;
    dev[13] = 1U;
    send(2U, proto::msg_type::kQuery);
    expect(1U, 2U, proto::msg_type::kQueryRes, dev);
    snap.csq = 99U;
    context.data.netStatus.write(snap);
    want[1] = 0U;
    send(9U, proto::msg_type::kQuery);
    expect(2U, 9U, proto::msg_type::kQueryRes, want);

    std::array<uint8_t, 96U> input{};
    std::memcpy(input.data() + 16, "new-apn", 7);
    std::memcpy(input.data() + 52, "new-user", 8);
    const auto apply = [&](size_t index, bool succeed, uint8_t sender = proto::sender::kApp) {
        send(9U, proto::msg_type::kSet, input, sender);
        CHECK(s_write_calls == index); // 提交动作产生结果前不能应答。
        runExecutorRound(s_linkRound);
        link_round(tick);
        expect(index, 9U, proto::msg_type::kSetRes,
               std::array<uint8_t, 2U>{1U, succeed ? uint8_t{1} : uint8_t{0}});
    };
    input[89] = 2U;
    input[92] = 1U;
    const auto writesBefore09 = nvs_shim_blob_writes();
    apply(3U, true);
    CHECK(net_store::loadEnable() && nvs_shim_blob_writes() == writesBefore09 + 1U);
    CHECK(std::string_view{context.data.apnConfig.read().pass.data()} == "keep-me");
    auto view = context.data.netConfig.read();
    CHECK(std::string_view{view.apn.data()} == "new-apn" &&
          std::string_view{view.user.data()} == "new-user" && view.passSet && view.enable);
    std::memcpy(input.data() + 72, "new-pass", 8);
    apply(4U, true);
    input[16] = 'x';
    nvs_shim_add_key_fail("apn_v3", ESP_FAIL, 0U);
    apply(5U, false);
    nvs_shim_clear_key_fail();
    auto saved = context.data.netConfig.read();
    CHECK(saved.apn == view.apn && saved.user == view.user && saved.passSet);
    const auto persisted = net_store::load().apn;
    CHECK(persisted.apn == view.apn && persisted.user == view.user &&
          std::string_view{persisted.pass.data()} == "new-pass");
    input[53] = '"';
    send(9U, proto::msg_type::kSet, input);
    expect(6U, 9U, proto::msg_type::kSetRes, std::array<uint8_t, 2U>{1U, 0U});

    input[89] = 0xFFU;
    input[92] = 0U;
    apply(7U, true); // 即使其余字段非法，仍应关闭并保留配置。
    CHECK(!net_store::loadEnable() && context.data.netConfig.read().navProbeAllowed);
    want = {};
    std::memcpy(want.data() + 16, "new-apn", 7);
    std::memcpy(want.data() + 52, "new-user", 8);
    want[89] = 2U;
    send(9U, proto::msg_type::kQuery);
    expect(8U, 9U, proto::msg_type::kQueryRes, want);
    dev[5] = 0U;
    send(2U, proto::msg_type::kQuery);
    expect(9U, 2U, proto::msg_type::kQueryRes, dev);

    // 模拟保存关闭后重启。首次查询异步唤醒，AT 链路完全由注入时钟和假模块推进。
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    NetModule::Runtime rt{};
    CHECK(fw::isOk(context.net.init()) && !context.net.present());
    ModuleTestAccess::bindNet(rt);
    struct Modem {
        std::string_view reply{};
        size_t powerOns = 0U;
        size_t dialCount = 0U;
        size_t deactCount = 0U;
        bool powered = false;
        bool pdp = false;
        bool newApn = false;
    } modem;
    rt.engine.bind(
        {.ctx = &modem, .write = +[](void *raw, std::span<const uint8_t> bytes) noexcept {
             auto &m = *static_cast<Modem *>(raw);
             const std::string_view at{std::bit_cast<const char *>(bytes.data()), bytes.size()};
             m.reply = "\r\nOK\r\n";
             if (at.starts_with("AT+CPIN?")) {
                 m.reply = "\r\n+CPIN: READY\r\nOK\r\n";
             } else if (at.starts_with("AT+CSQ")) {
                 m.reply = "\r\n+CSQ: 23,99\r\nOK\r\n";
             } else if (at.starts_with("AT+CEREG?")) {
                 m.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
             } else if (at.starts_with("AT+QICSGP=")) {
                 m.newApn = at.starts_with(R"(AT+QICSGP=1,1,"next-apn","next-user","next-pass",3)");
             } else if (at.starts_with("AT+QIACT=1")) {
                 ++m.dialCount;
                 m.pdp = true;
             } else if (at.starts_with("AT+QIACT?") && m.pdp) {
                 m.reply = "\r\n+QIACT: 1,1,1,\"10.0.0.2\"\r\nOK\r\n";
             } else if (at.starts_with("AT+QIDEACT=1")) {
                 ++m.deactCount;
                 m.pdp = false;
             } else if (at.starts_with("AT+QPOWD=1")) {
                 m.reply = "\r\nOK\r\nPOWERED DOWN\r\n";
             }
             return true;
         }});
    rt.fsm.bind(rt.engine,
                {.ctx = &modem,
                 .setPower =
                     +[](void *raw, bool on) noexcept {
                         auto &m = *static_cast<Modem *>(raw);
                         m.powered = on;
                         if (on) {
                             ++m.powerOns;
                         } else {
                             m.pdp = false;
                         }
                         return true;
                     }},
                {});
    uint32_t now = UINT32_MAX - 10000U;
    const uint32_t start = now;
    const auto pollNet = [&] {
        const auto reply = std::exchange(modem.reply, {});
        rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, now);
        static_cast<void>(context.net.poll(now));
    };
    const auto runNet = [&](uint32_t duration) {
        for (uint32_t elapsed = 0U; elapsed < duration; elapsed += 20U) {
            now += 20U;
            pollNet();
        }
    };
    pollNet();
    CHECK(!modem.powered);
    send(9U, proto::msg_type::kQuery);
    CHECK(s_write_calls == 10U); // 首次查询等真实读数。
    pollNet();
    runNet(4000U);
    CHECK(modem.powered && modem.powerOns == 1U && modem.dialCount == 0U && !modem.pdp);
    CHECK(rt.fsm.phase() == cellular::Phase::kStandby);
    want[1] = 23U;
    want[2] = 1U;
    link_round(tick);
    expect(10U, 9U, proto::msg_type::kQueryRes, want);
    send(9U, proto::msg_type::kQuery);
    expect(11U, 9U, proto::msg_type::kQueryRes, want);
    dev[5] = 0x81U;
    send(2U, proto::msg_type::kQuery);
    expect(12U, 2U, proto::msg_type::kQueryRes, dev);

    now = start + 299999U;
    pollNet();
    CHECK(modem.powered && rt.fsm.phase() == cellular::Phase::kStandby && rt.standby);
    ++now;
    pollNet();
    CHECK(!rt.standby);
    runNet(2020U);
    CHECK(!modem.powered && rt.fsm.phase() == cellular::Phase::kOff);
    send(9U, proto::msg_type::kQuery);
    pollNet();
    CHECK(modem.powerOns == 1U); // 关机后的查询落在冷却期。
    s_clock += 5000U;
    link_round(tick);
    want[1] = 0U;
    want[2] = 0U;
    expect(13U, 9U, proto::msg_type::kQueryRes, want);

    apply(14U, true); // Nav 再次请求关闭，开启新的待机窗口。
    pollNet();
    runNet(5000U);
    CHECK(modem.powerOns == 2U && rt.fsm.phase() == cellular::Phase::kStandby);
    CHECK(modem.dialCount == 0U && !modem.pdp);
    input = {};
    std::memcpy(input.data() + 16, "next-apn", 8U);
    std::memcpy(input.data() + 52, "next-user", 9U);
    std::memcpy(input.data() + 72, "next-pass", 9U);
    input[89] = 3U;
    input[92] = 1U;
    apply(15U, true);
    runNet(3000U);
    CHECK(modem.powerOns == 2U && modem.newApn && modem.dialCount == 1U && modem.pdp);
    CHECK(rt.fsm.configReady());

    input[92] = 0U;
    apply(16U, true);
    runNet(3000U);
    CHECK(modem.powerOns == 2U && modem.powered && modem.deactCount == 1U && !modem.pdp);
    CHECK(rt.fsm.phase() == cellular::Phase::kStandby);
    context.storage.onCommand(makeNetCmd(StorageVerb::kSetNetEnable, {}, 0U), result);
    CHECK(fw::isOk(result.status) && !context.data.netConfig.read().navProbeAllowed);
    runNet(3000U);
    CHECK(rt.fsm.phase() == cellular::Phase::kOff && !modem.powered);
    send(9U, proto::msg_type::kQuery);
    runNet(6000U);
    CHECK(modem.powerOns == 2U && !modem.powered);

    apply(18U, true);
    runNet(5000U);
    CHECK(rt.fsm.phase() == cellular::Phase::kStandby);
    constexpr uint8_t kSurvey = 0x03U; // 非零 sender 走 Survey 路由。
    apply(19U, true, kSurvey);
    runNet(3000U);
    CHECK(!context.data.netConfig.read().navProbeAllowed && !modem.powered);
}

/** @brief N8：验证 Nav 会话首帧预热（含各门控与新会话重触发）及 0x09 2400 ms 首等窗口。 */
void navLteSessionPrewarm()
{
    using namespace app;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    const std::array whitelist{kAlarm};
    setup(whitelist);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(fw::isOk(context.net.init()) && !context.net.present());

    uint32_t tick = s_clock;
    const auto closeSession = [&](uint32_t handle) {
        spp_server_evt_t evt{};
        evt.type = SPP_SERVER_EVT_CLOSE;
        evt.handle = handle;
        app::handleEvent(evt, s_clock);
        const size_t idx = handle - 1U;
        s_input_size[idx] = 0U;
        s_input_offset[idx] = 0U;
    };
    const auto send = [&](size_t session, uint16_t msg, uint8_t sender = proto::sender::kApp,
                          uint8_t type = proto::msg_type::kQuery,
                          std::span<const uint8_t> payload = {}) {
        append(session, msg, sender, type, payload);
        dirty(session);
        link_round(tick);
    };
    const auto decodeReply = [&](size_t index, uint16_t msg, uint8_t type) {
        CHECK(s_write_calls > index);
        proto::FrameParser parser{};
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == msg && frame.type == type);
        core::PhoneGsmInfo out{};
        if (frame.payload.size() == out.size()) {
            std::ranges::copy(frame.payload, out.begin());
        }
        return out;
    };

    // 1. Net 未在位时，Nav 首帧不得崩溃或投递。
    open(1U, kPhone);
    send(0U, 0x02U);
    CHECK(s_write_calls == 1U);
    closeSession(1U);

    // 接入假 EC600U，保持出厂状态（available=true, enable=false, navProbeAllowed=true）。
    NetModule::Runtime rt{};
    ModuleTestAccess::bindNet(rt);
    struct Modem {
        std::string_view reply{};
        size_t powerOns = 0U;
        size_t dialCount = 0U;
        bool powered = false;
        bool respondAt = true;
    } modem;
    rt.engine.bind(
        {.ctx = &modem, .write = +[](void *raw, std::span<const uint8_t> bytes) noexcept {
             auto &m = *static_cast<Modem *>(raw);
             if (!m.respondAt) {
                 m.reply = {};
                 return true;
             }
             const std::string_view at{std::bit_cast<const char *>(bytes.data()), bytes.size()};
             m.reply = "\r\nOK\r\n";
             if (at.starts_with("AT+CPIN?")) {
                 m.reply = "\r\n+CPIN: READY\r\nOK\r\n";
             } else if (at.starts_with("AT+CSQ")) {
                 m.reply = "\r\n+CSQ: 23,99\r\nOK\r\n";
             } else if (at.starts_with("AT+CEREG?")) {
                 m.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
             } else if (at.starts_with("AT+QIACT=1")) {
                 ++m.dialCount;
             } else if (at.starts_with("AT+QPOWD=1")) {
                 m.reply = "\r\nOK\r\nPOWERED DOWN\r\n";
             }
             return true;
         }});
    rt.fsm.bind(rt.engine,
                {.ctx = &modem,
                 .setPower =
                     +[](void *raw, bool on) noexcept {
                         auto &m = *static_cast<Modem *>(raw);
                         m.powered = on;
                         if (on) {
                             ++m.powerOns;
                         }
                         return true;
                     }},
                {});

    uint32_t netNow = 10000U;
    const auto pollNet = [&] {
        const auto reply = std::exchange(modem.reply, {});
        rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, netNow);
        static_cast<void>(context.net.poll(netNow));
    };
    const auto runNet = [&](uint32_t duration) {
        for (uint32_t elapsed = 0U; elapsed < duration; elapsed += 20U) {
            netNow += 20U;
            pollNet();
        }
    };
    pollNet();
    CHECK(!modem.powered);

    // 2. Survey sender（非 0x00）不触发预热。
    open(1U, kPhone);
    send(0U, 0x02U, 0x02U);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    // 3. 报警器会话不触发预热。
    open(1U, kAlarm);
    send(0U, 0x40U, proto::sender::kAlarm);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    // 4. 4G 开启、navProbeAllowed=false、!available 均不触发预热。
    const auto baseCfg = context.data.netConfig.read();
    CHECK(baseCfg.available && !baseCfg.enable && baseCfg.navProbeAllowed);
    auto cfg = baseCfg;
    cfg.enable = true;
    context.data.netConfig.write(cfg);
    open(1U, kPhone);
    send(0U, 0x02U);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    cfg = baseCfg;
    cfg.navProbeAllowed = false;
    context.data.netConfig.write(cfg);
    open(1U, kPhone);
    send(0U, 0x02U);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    cfg = baseCfg;
    cfg.available = false;
    context.data.netConfig.write(cfg);
    open(1U, kPhone);
    send(0U, 0x02U);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    // 4b. 同会话内门控先不满足、后满足（如配置变化）：仅触发一次，后续帧不再触发。
    cfg = baseCfg;
    cfg.enable = true;
    context.data.netConfig.write(cfg);
    open(1U, kPhone);
    send(0U, 0x02U);
    CHECK(!rt.mailbox.takeNavProbe());
    context.data.netConfig.write(baseCfg);
    send(0U, 0x01U);
    CHECK(rt.mailbox.takeNavProbe());
    send(0U, 0x02U);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    context.data.netConfig.write(baseCfg);

    // 5. Nav 首帧（非 0x09 命令 0x02）触发一次预热，进入 kStandby 采样；同会话第二帧不再触发。
    open(1U, kPhone);
    send(0U, 0x02U);
    // 配对窗口内第二台未知设备（Role::kPending）发 sender=0x00 也不触发。
    s_link_manager.pairOpen(s_clock);
    open(2U, core::BtAddr{{9U, 9U, 9U, 9U, 9U, 9U}});
    CHECK(s_link_manager.role(2U) == core::Role::kPending);
    CHECK(rt.mailbox.takeNavProbe()); // 首帧已投递。
    send(1U, 0x02U);                  // Pending 会话被拒且不投递。
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(2U);
    // 同会话第二帧（0x01）不再触发。
    send(0U, 0x01U);
    CHECK(!rt.mailbox.takeNavProbe());
    closeSession(1U);

    // 6. 新会话再次触发预热并实际拉起 EC600U 进入 kStandby；随后 0x09 立即带值返回。
    open(1U, kPhone);
    send(0U, 0x02U);
    pollNet();
    runNet(4000U);
    CHECK(modem.powered && modem.powerOns == 1U && modem.dialCount == 0U);
    CHECK(rt.fsm.phase() == cellular::Phase::kStandby &&
          context.data.netStatus.read().standbySampled);
    const size_t gsmReplyIdx = s_write_calls;
    send(0U, 0x09U);
    const auto readyGsm = decodeReply(gsmReplyIdx, 0x09U, proto::msg_type::kQueryRes);
    CHECK(readyGsm[1U] == 23U && readyGsm[2U] == 1U && readyGsm[3U] == 0U && readyGsm[92U] == 0U);
    closeSession(1U);

    // 7. 5 分钟待机到期断电后，静默窗内重连受 kNavProbeQuietMs 合并；超过静默窗+冷却后新会话再次上电。
    netNow += 5U * 60U * 1000U;
    pollNet();
    CHECK(!rt.standby);
    runNet(2020U);
    CHECK(!modem.powered && rt.fsm.phase() == cellular::Phase::kOff);
    // 刚收到一次探测（置 lastNavProbeMs=netNow），2000 ms 内重连被静默窗合并。
    rt.lastNavProbeMs = netNow;
    rt.navProbeSeen = true;
    netNow += 2000U;
    open(1U, kPhone);
    send(0U, 0x02U);
    pollNet();
    CHECK(modem.powerOns == 1U && !modem.powered);
    closeSession(1U);

    // 跨过静默窗与断电冷却，测试 0x09 2400 ms 超时回快照与 2400 ms 前采样完成带值应答。
    netNow += 6000U;
    modem.respondAt = false;
    open(1U, kPhone);
    const size_t timeoutIdx = s_write_calls;
    send(0U, 0x09U);
    CHECK(s_write_calls == timeoutIdx); // 首次未采样进入等待。
    pollNet();
    CHECK(modem.powerOns == 2U && modem.powered);
    s_clock += 2399U;
    link_round(tick);
    CHECK(s_write_calls == timeoutIdx); // 2399 ms 仍未超时。
    s_clock += 1U;
    link_round(tick);
    const auto timeoutGsm = decodeReply(timeoutIdx, 0x09U, proto::msg_type::kQueryRes);
    CHECK(timeoutGsm[1U] == 0U && timeoutGsm[2U] == 0U);

    // 再次发起 0x09 并在 2400 ms 前完成采样：带值应答。
    modem.respondAt = true;
    const size_t sampledIdx = s_write_calls;
    send(0U, 0x09U);
    CHECK(s_write_calls == sampledIdx);
    s_clock += 2000U;
    runNet(4000U);
    CHECK(context.data.netStatus.read().standbySampled);
    link_round(tick);
    const auto sampledGsm = decodeReply(sampledIdx, 0x09U, proto::msg_type::kQueryRes);
    CHECK(sampledGsm[1U] == 23U && sampledGsm[2U] == 1U && sampledGsm[3U] == 0U);
    closeSession(1U);
}

/** @brief Nav 原样提交 0x12 查询负载后，从 NVS 重载配置核对 16 字节密码。 */
void phoneNtripQueryWriteback()
{
    using namespace app;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    setup();
    CHECK(fw::isOk(context.storage.init()));

    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig execCfg{.name = "ntrip_test",
                                       .id = id(ExecKind::kLink),
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(execCfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    cellular::NtripConfig cfg{.enable = true};
    constexpr std::string_view kPassword = "test-password-16";
    std::memcpy(cfg.host.data(), "caster.example", 14U);
    std::ranges::copy(kPassword, cfg.pass.begin());
    std::fill_n(cfg.user.begin(), 63, 'u');
    context.data.ntripConfig.write(cfg);
    settings::Ticket rev2Ticket{};
    CHECK(context.settings.set("ntrip.rev2", "1", settings::Caller::kConsole, rev2Ticket) ==
          settings::Error::kOk);
    runExecutorRound(s_linkRound);
    fw::CommandResult rev2Result{};
    CHECK(context.settings.poll(rev2Ticket, rev2Result) == settings::PollState::kDone &&
          fw::isOk(rev2Result.status));
    settings::Value value{};
    CHECK(context.settings.get("ntrip.rev2", value) && value.boolVal);
    CHECK(context.settings.get("ntrip.user", value) && value.fullTextView() == cfg.user.data());
    cfg.rev2 = true;
    context.data.ntripStatus.write({.state = cellular::NtripState::kStreaming});

    constexpr uint16_t kMsg = 0x12U;
    open(1U, kPhone);
    uint32_t tick = s_clock;
    const auto send = [&](uint8_t type, std::span<const uint8_t> payload = {}) {
        if (s_input_offset[0U] == s_input_size[0U]) {
            s_input_offset[0U] = s_input_size[0U] = 0U;
        }
        append(0U, kMsg, proto::sender::kApp, type, payload);
        dirty(0U);
        link_round(tick);
    };
    const auto parse = [](size_t index, uint8_t type, proto::FrameParser &parser) {
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == kMsg && frame.type == type);
        return frame.payload;
    };

    send(proto::msg_type::kQuery);
    CHECK(s_write_calls == 1U);
    proto::FrameParser queryParser{};
    const auto query = parse(0U, proto::msg_type::kQueryRes, queryParser);
    CHECK(query.size() == 112U && query[108U] == 1U);
    CHECK(std::ranges::equal(query.subspan(60U, 16U), std::array<uint8_t, 16U>{}));
    send(proto::msg_type::kSet, query);
    CHECK(s_write_calls == 1U);
    runExecutorRound(s_linkRound);
    link_round(tick);
    CHECK(s_write_calls == 2U);
    proto::FrameParser setParser{};
    CHECK(std::ranges::equal(parse(1U, proto::msg_type::kSetRes, setParser),
                             std::array<uint8_t, 2U>{1U, 1U}));

    context.data.ntripConfig.write({});
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    const auto saved = context.data.ntripConfig.read();
    CHECK(saved == cfg);

    const auto queryV1 = [&] {
        const size_t before = s_write_calls;
        send(proto::msg_type::kQuery, std::array<uint8_t, 1U>{1U});
        CHECK(s_write_calls == before + 1U);
        proto::FrameParser parser{};
        const auto payload = parse(before, proto::msg_type::kQueryRes, parser);
        core::PhoneNtripReply reply{};
        CHECK(payload.size() == reply.size());
        if (payload.size() == reply.size()) {
            std::ranges::copy(payload, reply.begin());
        }
        return reply;
    };
    const auto expectSet = [&](size_t index, uint8_t result) {
        CHECK(s_write_calls == index + 1U);
        proto::FrameParser parser{};
        CHECK(std::ranges::equal(parse(index, proto::msg_type::kSetRes, parser),
                                 std::array<uint8_t, 2U>{1U, result}));
    };
    const auto configVersion = [&] {
        uint32_t revision = 0U;
        static_cast<void>(context.data.ntripConfig.read(revision));
        return revision;
    };
    const auto rejected = [&](std::span<const uint8_t> raw, uint8_t error) {
        const size_t before = s_write_calls;
        const auto version = configVersion();
        send(proto::msg_type::kSet, raw);
        expectSet(before, 0U);
        const auto status = queryV1();
        CHECK(status[118] == error && configVersion() == version);
        return status;
    };
    const auto finish = [&](uint8_t result) {
        const size_t before = s_write_calls;
        runExecutorRound(s_linkRound);
        link_round(tick);
        expectSet(before, result);
    };

    // 0x12 查询会截断域名和挂载点，超长凭证各自清零。只改 GGA 后必须整条无损落盘。
    std::fill_n(cfg.host.begin(), 40, 'h');
    std::fill_n(cfg.mount.begin(), 24, 'm');
    std::fill_n(cfg.pass.begin(), 32, 'p');
    context.data.ntripConfig.write(cfg);
    auto v1 = queryV1();
    CHECK(v1[39] == 'h' && v1[107] == 'm' && v1[112] == 1U);
    CHECK(std::ranges::all_of(std::span{v1}.subspan(60U, 32U), [](uint8_t b) { return b == 0U; }));
    v1[122] = 17U;
    const auto writes = nvs_shim_blob_writes();
    const size_t before = s_write_calls;
    send(proto::msg_type::kSet, v1);
    CHECK(s_write_calls == before && !s_tx_reserved[0]);
    auto second = v1;
    second[122] = 19U;
    static_cast<void>(rejected(second, 10U));
    finish(1U);
    CHECK(nvs_shim_blob_writes() == writes + 1U && queryV1()[118] == 10U);
    cfg.ggaIntervalS = 17U;
    context.data.ntripConfig.write({});
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == cfg);

    auto invalid = v1;
    invalid[56] = invalid[57] = 0U;
    invalid[58] = 1U; // 旧版端口 65536。
    static_cast<void>(rejected(std::span{invalid}.first(112U), 6U));
    invalid = v1;
    invalid[60] = ':';
    static_cast<void>(rejected(invalid, 6U));
    context.data.ntripToken.store(42U);
    static_cast<void>(rejected(v1, 10U));
    context.data.ntripToken.store(0U);
    invalid = v1;
    invalid[113] = 1U;
    const auto noCa = rejected(invalid, 7U);
    CHECK(noCa[113] == 0U && noCa[114] == 3U);

    // 投递时保留上一次错误，实际保存失败才替换为存储错误。
    send(proto::msg_type::kSet, second);
    CHECK(queryV1()[118] == 7U);
    nvs_shim_set_write_fail(ESP_FAIL);
    finish(0U);
    nvs_shim_set_write_fail(ESP_OK);
    CHECK(queryV1()[118] == 5U && context.data.ntripConfig.read() == cfg);

    // 关闭时允许预存严格 TLS；旧版不能在没有 CA 时重新启用。
    invalid[1] = 0U;
    send(proto::msg_type::kSet, invalid);
    finish(1U);
    CHECK(queryV1()[118] == 0U && context.data.ntripConfig.read().tls);
    static_cast<void>(rejected(std::span{v1}.first(112U), 7U));

    // 新配置尚未被 kNet 应用，不能用旧明文收流状态冒充 TLS 握手已完成。
    context.data.ntripConfig.write(cfg);
    context.data.ntripStatus.write({.configRev = configVersion(),
                                    .state = cellular::NtripState::kStreaming,
                                    .casterCode = 200U});
    CHECK(queryV1()[108] == 1U);
    v1[113] = 1U;
    v1[115] = 0U;
    send(proto::msg_type::kSet, v1);
    finish(1U);
    const auto switched = queryV1();
    CHECK(switched[108] == 0U && switched[113] == 1U && switched[114] == 0U &&
          switched[117] != 4U && switched[118] == 0U && switched[119] == 0U);
}

/** @brief 验证 Nav 0x32 v0/v1 配置持久化、TLS/CA 开关与状态、参数校验及连接测试错误码。 */
void phoneHttpServerV1()
{
    using namespace app;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    setup();
    CHECK(fw::isOk(context.storage.init()));

    NetConfigView netCfg = context.data.netConfig.read();
    netCfg.available = true;
    netCfg.enable = true;
    netCfg.enableRevision = 1U;
    context.data.netConfig.write(netCfg);
    auto power = context.data.powerStatus.read();
    power.batteryPct = 80U;
    context.data.powerStatus.write(power);

    NetModule::Runtime rt{};
    context.net.bindContext(context);
    context.net.bindRuntime(rt);

    struct Modem {
        std::string reply{};
        std::string url{};
        std::string getReply{"\r\nOK\r\n\r\n+QHTTPGET: 0,200,15\r\n"};
        bool pdpUp = false;
        bool expectingCa = false;
        bool expectingUrl = false;
        bool sawSecLevel0 = false;
        bool sawSecLevel1 = false;
        bool sawSslCtx = false;
        unsigned stops = 0U;
    };
    static Modem s_modem{};
    s_modem = {};

    static constexpr auto kNetOps = fw::makeOps<NetModule>();
    static const std::array kNetModules{
        fw::Module{"net", id(ModuleKind::kNet), id(ExecKind::kNet), 0U, &context.net, &kNetOps}};
    static constinit rtos::Executor sNetExec{};
    static constinit rtos::ExecutorStorage<4096, 4> sNetStorage{};
    const rtos::ExecutorConfig netExecCfg{.name = "http32_net",
                                          .id = id(ExecKind::kNet),
                                          .yieldTicks = 0U,
                                          .wait = &waitExecutorRound,
                                          .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sNetExec.init(netExecCfg, kNetModules, viewOf(sNetStorage))));
    CHECK(context.net.present() && rt.uartInstalled);
    ModuleTestAccess::bindNetModem(
        context.net, +[](void *, std::span<const uint8_t> bytes) noexcept {
            auto &sim = s_modem;
            const std::string_view cmd{std::bit_cast<const char *>(bytes.data()), bytes.size()};
            if (sim.expectingCa) {
                sim.expectingCa = false;
                unsigned checksum = 0U;
                for (size_t i = 0U; i < bytes.size(); ++i) {
                    checksum ^= static_cast<unsigned>(bytes[i]) << (i % 2U == 0U ? 8U : 0U);
                }
                std::array<char, 64> reply{};
                std::snprintf(reply.data(), reply.size(), "\r\n+QFUPL: %zu,%04x\r\nOK\r\n",
                              bytes.size(), checksum);
                sim.reply = reply.data();
                return true;
            }
            if (sim.expectingUrl) {
                sim.expectingUrl = false;
                sim.url = cmd;
                sim.reply = "\r\nOK\r\n";
                return true;
            }
            sim.reply = "\r\nOK\r\n";
            if (cmd.starts_with("AT+CPIN?")) {
                sim.reply = "\r\n+CPIN: READY\r\nOK\r\n";
            } else if (cmd.starts_with("AT+CEREG?") || cmd.starts_with("AT+CREG?")) {
                sim.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
            } else if (cmd.starts_with("AT+QIACT=1")) {
                sim.pdpUp = true;
            } else if (cmd.starts_with("AT+QIACT?") && sim.pdpUp) {
                sim.reply = "\r\n+QIACT: 1,1,1,\"10.0.0.2\"\r\nOK\r\n";
            } else if (cmd.starts_with("AT+QFLST=")) {
                sim.reply = "\r\n+CME ERROR: 405\r\n";
            } else if (cmd.starts_with("AT+QFUPL=")) {
                sim.expectingCa = true;
                sim.reply = "\r\nCONNECT\r\n";
            } else if (cmd.starts_with("AT+QSSLCFG=\"seclevel\",3,0")) {
                sim.sawSecLevel0 = true;
            } else if (cmd.starts_with("AT+QSSLCFG=\"seclevel\",3,1")) {
                sim.sawSecLevel1 = true;
            } else if (cmd.starts_with("AT+QHTTPCFG=\"sslctxid\",3")) {
                sim.sawSslCtx = true;
            } else if (cmd.starts_with("AT+QHTTPURL=")) {
                sim.expectingUrl = true;
                sim.reply = "\r\nCONNECT\r\n";
            } else if (cmd.starts_with("AT+QHTTPGET=")) {
                sim.reply = sim.getReply;
            } else if (cmd.starts_with("AT+QHTTPSTOP")) {
                ++sim.stops;
            }
            return true;
        });
    rt.fsm.bind(rt.engine,
                {.ctx = &s_modem, .setPower = +[](void *, bool) noexcept { return true; }}, {});
    CHECK(fw::isOk(sNetExec.start()));
    s_linkRound.ready.acquire();
    context.netExecutor = &sNetExec;
    s_clock = 1000U;

    const auto netTick = [&] {
        s_clock += 50U;
        if (!s_modem.reply.empty()) {
            const auto reply = std::exchange(s_modem.reply, {});
            rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, s_clock);
        }
        runExecutorRound(s_linkRound);
    };
    const auto runNetUntil = [&](auto done) {
        const uint32_t deadline = s_clock + 60000U;
        while (!done() && s_clock < deadline) {
            netTick();
        }
        CHECK(done());
    };
    runNetUntil([&] { return rt.fsm.configReady(); });

    open(1U, kPhone);
    uint32_t linkTick = s_clock;
    constexpr uint16_t kMsg = 0x32U;
    constexpr std::array<uint8_t, 2U> kOk{1U, 1U};
    constexpr std::array<uint8_t, 2U> kFail{2U, 2U};
    constexpr std::array<uint8_t, 1U> kV1{1U};
    const auto send = [&](uint8_t type, std::span<const uint8_t> payload = {}) {
        if (s_input_offset[0U] == s_input_size[0U]) {
            s_input_offset[0U] = s_input_size[0U] = 0U;
        }
        append(0U, kMsg, proto::sender::kApp, type, payload);
        dirty(0U);
        link_round(linkTick);
    };
    proto::FrameParser parser{};
    const auto parse = [&](size_t index, uint8_t type) {
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == kMsg && frame.type == type);
        return frame.payload;
    };
    const auto query = [&](std::span<const uint8_t> req, size_t len) {
        const size_t index = s_write_calls;
        send(proto::msg_type::kQuery, req);
        CHECK(s_write_calls == index + 1U);
        const auto reply = parse(index, proto::msg_type::kQueryRes);
        CHECK(reply.size() == len);
        return reply;
    };
    const auto set = [&](std::span<const uint8_t> payload, bool deferred, bool ok) {
        const size_t index = s_write_calls;
        send(proto::msg_type::kSet, payload);
        if (deferred) {
            CHECK(s_write_calls == index);
            netTick();
            link_round(linkTick);
        }
        CHECK(s_write_calls == index + 1U);
        CHECK(std::ranges::equal(parse(index, proto::msg_type::kSetRes), ok ? kOk : kFail));
    };

    // v0 42 B 与 v1 52 B 初始查询。
    CHECK(query({}, 42U).size() == 42U);
    {
        const auto initV1 = query(kV1, 52U);
        CHECK(initV1[42U] == 1U && initV1[43U] == 0U && initV1[44U] == 0U && initV1[45U] == 0U &&
              initV1[46U] == 0U && initV1[47U] == 0U && initV1[48U] == 0U && initV1[49U] == 0U &&
              initV1[50U] == 0U && initV1[51U] == 0U);
    }

    // 含首尾空格的 host、越界端口、非法 tls/ca/action 均被拒绝并报告 conn_error=6。
    std::array<uint8_t, 52U> cfg{};
    cfg[42U] = 1U;
    std::memcpy(cfg.data(), " api.example.com", 16U);
    cfg[32U] = 0xBBU;
    cfg[33U] = 0x01U; // 443
    cfg[43U] = 1U;
    set(cfg, false, false);
    CHECK(query(kV1, 52U)[48U] == http::kPhoneErrBadConfig);

    std::fill_n(cfg.begin(), 32U, 0U);
    std::memcpy(cfg.data(), "api.example.com ", 16U);
    set(cfg, false, false);
    CHECK(query(kV1, 52U)[48U] == http::kPhoneErrBadConfig);

    // 未导入 ca/http 时勾选 ca_custom=1 拒绝并报告 conn_error=7。
    std::fill_n(cfg.begin(), 32U, 0U);
    std::memcpy(cfg.data(), "api.example.com", 15U);
    cfg[43U] = 1U;
    cfg[45U] = 1U;
    set(cfg, false, false);
    {
        const auto noCa = query(kV1, 52U);
        CHECK(noCa[48U] == http::kPhoneErrNoCa);
    }

    // 合法配置（TLS=1, CA=0, port=8443）保存并经 NVS 重启回读。
    cfg[32U] = 0xFBU;
    cfg[33U] = 0x20U; // 8443
    cfg[45U] = 0U;
    cfg[51U] = 0U;
    set(cfg, false, true);
    {
        const auto saved = query(kV1, 52U);
        CHECK(saved[43U] == 1U && saved[45U] == 0U && saved[48U] == http::kPhoneErrNone);
    }
    context.storage.expeditePendingWrites();
    static_cast<void>(context.storage.poll(s_clock));
    CHECK(!context.storage.hasPendingWrites());
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    context.data.netConfig.write(netCfg);
    {
        const auto reloaded = query(kV1, 52U);
        const std::string_view hostText{std::bit_cast<const char *>(reloaded.data())};
        CHECK(hostText == "api.example.com");
        CHECK(reloaded[32U] == 0xFBU && reloaded[33U] == 0x20U && reloaded[43U] == 1U &&
              reloaded[45U] == 0U);
    }

    // action=1：TLS=1 且不使用自定义 CA（seclevel=0）发起 HTTPS 连接测试成功。
    cfg[51U] = 1U;
    set(cfg, true, true);
    runNetUntil([&] { return context.data.httpStatus.read().state != http::State::kRunning; });
    CHECK(s_modem.sawSecLevel0 && !s_modem.sawSecLevel1 && s_modem.sawSslCtx);
    CHECK(s_modem.url == "https://api.example.com:8443/");
    {
        const auto okTls = query(kV1, 52U);
        CHECK(okTls[43U] == 1U && okTls[44U] == http::kPhoneTlsConnected && okTls[45U] == 0U &&
              okTls[47U] == http::kPhoneConnOk && okTls[48U] == http::kPhoneErrNone &&
              okTls[49U] == 200U && okTls[50U] == 0U);
    }

    // 导入 ca/http 后开启 ca_custom=1 发起严格 TLS+CA 测试，覆盖 HTTP 401 与 TLS 732 失败。
    ca::setTime(ca_fixture::kNow);
    CHECK(ca::begin(ca::Owner::kHttp, ca::Target::kHttp, ca_fixture::kValid.size(), s_clock) ==
          ca::Result::kOk);
    CHECK(ca::append(ca::Owner::kHttp, 0U, ca_fixture::bytes(ca_fixture::kValid), s_clock) ==
          ca::Result::kOk);
    CHECK(ca::seal(ca::Owner::kHttp, s_clock) == ca::Result::kOk);
    ca::Info meta{};
    CHECK(ca::finish(ca::time(), {}, nullptr, meta) == ca::Result::kOk);
    netTick();

    s_modem.sawSecLevel0 = s_modem.sawSecLevel1 = s_modem.sawSslCtx = false;
    s_modem.getReply = "\r\nOK\r\n\r\n+QHTTPGET: 0,401,0\r\n";
    cfg[45U] = 1U;
    cfg[51U] = 1U;
    set(cfg, true, true);
    runNetUntil([&] { return context.data.httpStatus.read().state != http::State::kRunning; });
    CHECK(s_modem.sawSecLevel1 && !s_modem.sawSecLevel0);
    {
        const auto authFail = query(kV1, 52U);
        CHECK(authFail[44U] == http::kPhoneTlsConnected && authFail[45U] == 1U &&
              authFail[46U] == static_cast<uint8_t>(ca::State::kValid) &&
              authFail[47U] == http::kPhoneConnFailed && authFail[48U] == http::kPhoneErrAuth &&
              authFail[49U] == 0x91U && authFail[50U] == 0x01U); // 401 LE
    }

    s_modem.getReply = "\r\nOK\r\n\r\n+QHTTPGET: 732\r\n";
    set(cfg, true, true);
    runNetUntil([&] { return context.data.httpStatus.read().state != http::State::kRunning; });
    {
        const auto tlsFail = query(kV1, 52U);
        CHECK(tlsFail[44U] == http::kPhoneTlsFailed && tlsFail[47U] == http::kPhoneConnFailed &&
              tlsFail[48U] == http::kPhoneErrLinkOrTls && tlsFail[49U] == 0U && tlsFail[50U] == 0U);
    }

    // 明文 HTTP（tls=0, ca=0, port=80）跳过 SSL 配置并返回 http_code=200。
    s_modem.sawSecLevel0 = s_modem.sawSecLevel1 = s_modem.sawSslCtx = false;
    s_modem.getReply = "\r\nOK\r\n\r\n+QHTTPGET: 0,200,4\r\n";
    cfg[32U] = 80U;
    cfg[33U] = 0U;
    cfg[43U] = 0U;
    cfg[45U] = 0U;
    cfg[51U] = 1U;
    set(cfg, true, true);
    runNetUntil([&] { return context.data.httpStatus.read().state != http::State::kRunning; });
    CHECK(!s_modem.sawSslCtx && s_modem.url == "http://api.example.com:80/");
    {
        const auto plainOk = query(kV1, 52U);
        CHECK(plainOk[43U] == 0U && plainOk[44U] == http::kPhoneTlsIdle &&
              plainOk[47U] == http::kPhoneConnOk && plainOk[48U] == http::kPhoneErrNone &&
              plainOk[49U] == 200U && plainOk[50U] == 0U);
    }

    // action=2 中止在途连接测试。
    s_modem.getReply = "\r\nOK\r\n";
    set(cfg, true, true);
    runNetUntil([&] { return context.data.httpStatus.read().state == http::State::kRunning; });
    std::array<uint8_t, 52U> abortReq{};
    abortReq[42U] = 1U;
    abortReq[43U] = 0xFFU;
    abortReq[45U] = 0xFFU;
    abortReq[51U] = 2U;
    set(abortReq, true, true);
    runNetUntil([&] { return !rt.httpProbe.active(); });
    CHECK(query(kV1, 52U)[48U] == http::kPhoneErrBusyOrAborted);

    context.netExecutor = nullptr;
}

/** @brief 经 PHONE 路由验证上传事务、延期提交和 MQTT CA 扩展状态。 */
void phoneCa()
{
    using namespace app;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    setup();
    ca::setTime(ca_fixture::kNow);
    open(1U, kPhone);
    uint32_t tick = s_clock;
    proto::FrameParser parser{};
    const auto send = [&](uint8_t type, std::span<const uint8_t> payload,
                          uint16_t id = ca::kPhoneCaId) {
        const auto startOffset = s_input_size[0];
        append(0U, id, proto::sender::kApp, type, payload);
        dirty(0U);
        // 最大 DATA 分片加协议头后超过单轮 RX 预算。
        const auto wireSize = s_input_size[0] - startOffset;
        for (size_t consumed = 0; consumed < wireSize; consumed += kRxBudgetBytes) {
            link_round(tick);
        }
    };
    const auto reply = [&](size_t index, uint16_t id, uint8_t type) {
        CHECK(s_write_calls == index + 1U);
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == id && frame.type == type);
        return frame.payload;
    };
    const auto set = [&](std::span<const uint8_t> payload, uint8_t code, bool deferred = false) {
        const size_t index = s_write_calls;
        send(proto::msg_type::kSet, payload);
        if (deferred) {
            CHECK(s_write_calls == index);
            ca::servicePhoneWork();
            link_round(tick);
        }
        const auto result = reply(index, ca::kPhoneCaId, proto::msg_type::kSetRes);
        CHECK(!result.empty() && result.front() == code);
        return result;
    };
    const auto query = [&](uint16_t id, std::span<const uint8_t> request) {
        const size_t index = s_write_calls;
        send(proto::msg_type::kQuery, request, id);
        return reply(index, id, proto::msg_type::kQueryRes);
    };
    const std::array<uint8_t, 2> infoRequest{0, 1};
    const std::array<uint8_t, 2> del{4, 1};
    const std::array<uint8_t, 1> end{3};
    const std::array<uint8_t, 1> ext{1};
    const auto pem = ca_fixture::bytes(ca_fixture::kValid);
    std::array<uint8_t, 8> start{};
    proto::ByteWriter begin{start};
    begin.u8(1);
    begin.u8(1);
    begin.u16(static_cast<uint16_t>(pem.size())); // 夹具小于 u16 上限。
    begin.u32(proto::crc32(pem));
    const auto data = [&](size_t offset, std::span<const uint8_t> bytes, uint8_t code) {
        std::array<uint8_t, 518> packet{};
        proto::ByteWriter out{packet};
        out.u8(2);
        // 夹具偏移和分片长度均小于 u16 上限。
        out.u16(static_cast<uint16_t>(offset));
        out.u16(static_cast<uint16_t>(bytes.size()));
        out.bytes(bytes);
        set(out.written(), code);
    };
    const auto none = query(ca::kPhoneCaId, infoRequest);
    CHECK(none.size() == 41U && std::ranges::all_of(none, [](uint8_t v) { return v == 0U; }));
    CHECK(query(ca::kPhoneCaId, std::array<uint8_t, 2>{0, 0}).front() == 9U);
    set(del, 10, true);
    set(start, 0);
    set(start, 1);
    constexpr std::array<uint8_t, 3> kOldData{1, 2, 3};
    data(0U, kOldData, 0);
    data(4U, pem.first(3U), 3); // 偏移不连续
    set(start, 0);
    data(3U, pem.first(3U), 3); // 新事务不能继承旧偏移
    set(start, 0);
    data(0U, {}, 3); // 空片
    set(start, 0);
    data(0U, pem.first(513U), 3); // 超过分片上限
    set(start, 0);
    data(0U, pem.first(512U), 0);
    data(512U, pem.last(pem.size() - 511U), 3); // 超过声明总长
    set(start, 0);
    set(std::array<uint8_t, 6>{2, 0, 0, 2, 0, 1}, 3); // len 与帧内字节数不符
    set(start, 0);
    data(0U, pem.first(3U), 0);
    s_clock += 30000U;
    link_round(tick);
    data(3U, pem.subspan(3U, 3U), 3);

    set(start, 0);
    data(0U, pem.first(512U), 0);
    event(SPP_SERVER_EVT_CLOSE, 1U);
    link_round(tick);
    open(1U, kPhone);
    data(512U, pem.subspan(512U), 3);

    set(start, 0);
    data(0U, pem.first(512U), 0);
    data(512U, pem.subspan(512U), 0);
    const auto beforeClose = s_write_calls;
    send(proto::msg_type::kSet, end);
    CHECK(s_write_calls == beforeClose);
    event(SPP_SERVER_EVT_CLOSE, 1U);
    link_round(tick);
    open(1U, kPhone);
    set(del, 1); // 被取消的工作任务退出前，不接收下一会话的后台命令。
    ca::servicePhoneWork();
    const auto abandoned = query(ca::kPhoneCaId, infoRequest);
    CHECK(abandoned.size() == 41U &&
          std::ranges::all_of(abandoned, [](uint8_t v) { return v == 0U; }));

    set(start, 0);
    data(0U, pem.first(512U), 0);
    data(512U, pem.subspan(512U), 0);
    const auto written = set(end, 0, true);
    ca::Hash hash{};
    CHECK(written.size() == 1U + hash.size());
    std::ranges::copy(written.subspan(1U), hash.begin());
    CHECK(std::string_view{ca::hexOf(hash).data()} == ca_fixture::kValidSha);
    proto::ByteReader meta{query(ca::kPhoneCaId, infoRequest)};
    CHECK(meta.u8() == 0U && meta.u8() == 1U && meta.u16() == pem.size());
    CHECK(std::ranges::equal(meta.take(hash.size()), hash));
    CHECK(meta.u16() == 2027U && meta.u8() == 12U && meta.u8() == 7U);
    constexpr std::string_view kCn = "CA1 valid";
    CHECK(meta.u8() == kCn.size() && meta.remaining() == kCn.size());
    CHECK(std::ranges::equal(meta.take(kCn.size()), ca_fixture::bytes(kCn)));
    const auto extended = query(0x33U, ext);
    CHECK(extended.size() == 89U && extended[87U] == 1U && extended[88U] == 1U);
    set(del, 0, true);
    const auto deleted = query(0x33U, ext);
    CHECK(deleted.size() == 89U && deleted[87U] == 0U && deleted[88U] == 0U);
}

/** @brief 经 Nav 路由和 Storage 执行器验证 MQTT 线格式、持久化与组写结果。 */
void phoneMqttConfig()
{
    using namespace app;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    setup();

    constexpr fw::StoreKey kMqttKey{
        .ns = "mqtt", .key = "cfg", .type = fw::StoreType::kBlob, .maxSize = 166U, .help = "MQTT"};
    constexpr fw::StoreKey kObsoleteKey{.ns = "rtk",
                                        .key = "tb_cfg",
                                        .type = fw::StoreType::kBlob,
                                        .maxSize = 86U,
                                        .help = "Legacy"};
    std::array<uint8_t, 166U> seededMqtt{};
    std::memcpy(seededMqtt.data(), "old-broker.example", 18U);
    seededMqtt[128U] = 0xB3U;
    seededMqtt[129U] = 0x22U; // 8883，小端。
    seededMqtt[130U] = 60U;
    seededMqtt[132U] = 1U; // 启用 TLS，使用默认 CA。
    std::array<uint8_t, 86U> obsolete{};
    obsolete[0U] = 1U;
    CHECK(store::writeBlob(kMqttKey, seededMqtt) == ESP_OK);
    CHECK(store::writeBlob(kObsoleteKey, obsolete) == ESP_OK);
    CHECK(fw::isOk(context.storage.init()));
    auto cfg = context.data.mqttConfig.read();
    CHECK(!cfg.enable && cfg.tls && !cfg.caCustom && cfg.port == 8883U && cfg.interval == 60U);
    CHECK(std::string_view{cfg.host.data()} == "old-broker.example");

    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig execCfg{.name = "mqtt_test",
                                       .id = id(ExecKind::kLink),
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(execCfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    constexpr uint16_t kMsg = 0x33U;
    constexpr std::array<uint8_t, 2U> kOk{1U, 1U};
    constexpr std::array<uint8_t, 2U> kFail{2U, 2U};
    constexpr std::array<uint8_t, 1U> kExt{1U};
    constexpr std::array<uint8_t, 1U> kV2{2U};
    constexpr std::array<uint8_t, 1U> kV3{3U};
    constexpr std::array<uint8_t, 1U> kFutureExt{9U};
    constexpr std::array<uint8_t, NVS_STORE_SN_MAX> kSn{'N', 'A', 'V', '1', '2', '3', '4', '5',
                                                        '6', '7', '8', '9', '0', '1', '2', '3'};
    std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
    std::memcpy(sn.data(), kSn.data(), kSn.size());
    context.data.settingsSn.write(sn);
    context.data.mqttStatus.write({.state = mqtt::State::kConnecting});

    open(1U, kPhone);
    uint32_t tick = s_clock;
    const auto send = [&](uint8_t type, std::span<const uint8_t> payload = {}) {
        if (s_input_offset[0U] == s_input_size[0U]) {
            s_input_offset[0U] = s_input_size[0U] = 0U;
        }
        append(0U, kMsg, proto::sender::kApp, type, payload);
        dirty(0U);
        link_round(tick);
    };
    proto::FrameParser parser{};
    const auto parse = [&](size_t index, uint8_t type) {
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == kMsg && frame.type == type);
        return frame.payload;
    };
    const auto query = [&](std::span<const uint8_t> request, size_t len) {
        const size_t index = s_write_calls;
        send(proto::msg_type::kQuery, request);
        CHECK(s_write_calls == index + 1U);
        const auto reply = parse(index, proto::msg_type::kQueryRes);
        CHECK(reply.size() == len);
        return reply;
    };
    const auto set = [&](std::span<const uint8_t> payload, bool deferred, bool ok) {
        const size_t index = s_write_calls;
        send(proto::msg_type::kSet, payload);
        if (deferred) {
            CHECK(s_write_calls == index);
            CHECK(context.bt_link.hasPendingSettings());
            runExecutorRound(s_linkRound);
            link_round(tick);
            CHECK(!context.bt_link.hasPendingSettings());
        }
        CHECK(s_write_calls == index + 1U);
        CHECK(std::ranges::equal(parse(index, proto::msg_type::kSetRes), ok ? kOk : kFail));
    };

    const auto initial = query({}, 86U);
    CHECK(initial[0U] == 0U && initial[1U] == 0U && initial[82U] == 0xB3U &&
          initial[83U] == 0x22U && initial[84U] == 0U && initial[85U] == 0U);
    CHECK(std::ranges::equal(initial.subspan(2U, 16U), kSn) &&
          std::ranges::equal(initial.subspan(18U, 16U), kSn));
    const auto connecting = query(kV2, 91U);
    CHECK(connecting[1U] == 0U && connecting[86U] == 2U && connecting[89U] == 0U &&
          connecting[90U] == 0U); // MQTT 关闭时状态和原因均为 0。

    constexpr std::string_view kHost = "12345678901234567890123.example"; // 31 B
    constexpr std::string_view kInitialPass = "old-password";
    constexpr std::string_view kPass = "syntheticpass15";
    constexpr std::string_view kLongHost = "123456789012345678901234.example"; // 32 B
    constexpr char kClientId[] = "metro-unit-0001";                            // 15 B
    constexpr char kUser[] = "subway1";
    const std::array fields{settings::FieldWrite{settings::KeyId::kMqttHost, kLongHost}};
    settings::Ticket ticket{};
    std::array<uint8_t, 88U> update{};
    update[0U] = 1U;
    update[1U] = 0xFFU;
    std::memcpy(update.data() + 2U, kClientId, sizeof(kClientId));
    std::memcpy(update.data() + 18U, kUser, sizeof(kUser));
    std::memcpy(update.data() + 34U, kInitialPass.data(), kInitialPass.size());
    std::memcpy(update.data() + 50U, kHost.data(), kHost.size());
    update[82U] = update[83U] = 0xFFU; // 65535，小端。
    update[86U] = 1U;

    const size_t firstReply = s_write_calls;
    send(proto::msg_type::kSet, std::span{update}.first(86U));
    CHECK(s_write_calls == firstReply && context.bt_link.hasPendingSettings());
    const auto firstToken = context.data.ntripToken.load();
    CHECK(firstToken != 0U && firstToken == context.data.mqttPatch.read().token);
    auto repeat = update;
    repeat[0U] = 0U;
    set(repeat, false, false);
    CHECK(context.bt_link.hasPendingSettings() && context.data.ntripToken.load() == firstToken);
    CHECK(context.settings.setNetGroup(fields, settings::Caller::kWeb, ticket) ==
          settings::Error::kBusy);
    CHECK(context.data.mqttPatch.read().token == firstToken);
    runExecutorRound(s_linkRound);
    link_round(tick);
    CHECK(s_write_calls == firstReply + 2U && !context.bt_link.hasPendingSettings());
    CHECK(std::ranges::equal(parse(firstReply + 1U, proto::msg_type::kSetRes), kOk));

    cfg = context.data.mqttConfig.read();
    CHECK(cfg.enable && cfg.tls && cfg.port == 65535U && cfg.interval == 60U);
    CHECK(std::string_view{cfg.host.data()} == kHost &&
          std::string_view{cfg.pass.data()} == kInitialPass);
    CHECK(std::string_view{cfg.clientId.data()} == kClientId &&
          std::string_view{cfg.user.data()} == kUser);

    auto passwordOnly = update;
    std::fill(passwordOnly.begin() + 2, passwordOnly.begin() + 82, 0U);
    std::memcpy(passwordOnly.data() + 34U, kPass.data(), kPass.size());
    set(passwordOnly, true, true); // 两个身份字段全零，仅更新密码。
    const auto withNewPassword = context.data.mqttConfig.read();
    CHECK(std::string_view{withNewPassword.pass.data()} == kPass &&
          withNewPassword.clientId == cfg.clientId && withNewPassword.user == cfg.user);
    for (const size_t offset : {2U, 18U}) {
        auto invalid = update;
        invalid[0U] = 0U;
        std::copy(kSn.begin(), kSn.end(), invalid.begin() + offset);
        invalid[offset + kSn.size() - 1U] = 'X'; // 满长且与本机 SN 相差一个字节。
        set(invalid, false, false);
    }
    auto invalidIdentity = update;
    invalidIdentity[0U] = 0U;
    invalidIdentity[18U] = ',';
    set(invalidIdentity, false, false);
    CHECK(context.data.mqttConfig.read() == withNewPassword);

    context.data.mqttStatus.write({.state = mqtt::State::kOnline});
    const auto extended = query(kExt, 89U);
    const auto allZero = [](auto bytes) {
        return std::ranges::all_of(bytes, [](uint8_t byte) { return byte == 0U; });
    };
    CHECK(extended[0U] == 1U && extended[1U] == 1U);
    CHECK(std::ranges::equal(extended.subspan(2U, 32U), std::span{update}.subspan(2U, 32U)));
    CHECK(allZero(extended.subspan(34U, 16U)) && extended[81U] == 0U);
    CHECK(extended[86U] == 1U && extended[87U] == 0U && extended[88U] == 0U);
    std::array<uint8_t, 89U> writeback{};
    std::copy(extended.begin(), extended.end(), writeback.begin());
    std::copy(kSn.begin(), kSn.end(), writeback.begin() + 2);
    std::copy(kSn.begin(), kSn.end(), writeback.begin() + 18);
    set(writeback, true, true);
    const auto cleared = context.data.mqttConfig.read();
    CHECK(cleared.clientId == mqtt::Identity{} && cleared.user == mqtt::Identity{});
    const auto fallback = query(kExt, 89U);
    CHECK(std::ranges::equal(fallback.subspan(2U, 16U), kSn) &&
          std::ranges::equal(fallback.subspan(18U, 16U), kSn));
    std::copy(fallback.begin(), fallback.end(), writeback.begin());
    set(writeback, true, true); // 直接回写查询所得的 16 B SN。
    CHECK(context.data.mqttConfig.read() == cleared);
    writeback[88U] = 0xFFU;
    set(writeback, true, true);
    writeback[87U] = writeback[88U] = 1U;
    set(writeback, false, false); // 请求中伪造的 CA 状态不能授权启用自定义 CA。
    writeback[87U] = 0U;
    writeback[86U] = 2U;
    set(writeback, false, false);

    auto invalid = update;
    invalid[0U] = 0U; // 验证被拒的事务也不改变其他字段。
    invalid[87U] = 1U;
    set(invalid, false, false);
    invalid = update;
    invalid[0U] = 2U;
    set(invalid, false, false);
    invalid = update;
    invalid[82U] = invalid[83U] = 0U;
    set(invalid, false, false);
    invalid[84U] = 1U;
    set(invalid, false, false);
    invalid = update;
    invalid[50U] = '/';
    set(invalid, false, false);
    invalid = update;
    invalid[34U] = ';';
    set(invalid, false, false);
    for (const size_t offset : {2U, 18U, 34U, 50U}) {
        invalid = update;
        invalid[offset] = 0U; // 字段剩余部分非零，不是保留现值的全零编码。
        set(invalid, false, false);
    }
    invalid = update;
    invalid[81U] = 'a';
    set(invalid, false, false);
    invalid = passwordOnly;
    invalid[49U] = 'b';
    set(invalid, false, false);
    invalid = update;
    invalid[86U] = 2U;
    set(invalid, false, false);
    invalid = update;
    invalid[87U] = 2U;
    set(invalid, false, false);
    set(std::span{update}.first(85U), false, false);
    set(std::span{update}.first(87U), false, false);

    // v2 附带折算后的状态；v3 附带 TLS 与间隔，并与基础字段同组提交。
    CHECK(query(kV2, 91U)[89U] == 3U);
    context.data.mqttStatus.write({.state = mqtt::State::kBackoff,
                                   .lastStep = mqtt::Action::kConnect,
                                   .lastErrorSource = mqtt::ErrorSource::kConnAck,
                                   .lastError = 5});
    std::array<uint8_t, 91U> v2Write{};
    {
        const auto v2 = query(kV2, 91U);
        CHECK(v2[86U] == 2U && v2[89U] == 4U && v2[90U] == 3U);
        std::copy(v2.begin(), v2.end(), v2Write.begin());
    }
    std::array<uint8_t, 94U> v3Write{};
    {
        const auto v3 = query(kV3, 94U);
        CHECK(v3[86U] == 3U && v3[89U] == 4U && v3[90U] == 3U && v3[91U] == 1U && v3[92U] == 60U &&
              v3[93U] == 0U);
        std::copy(v3.begin(), v3.end(), v3Write.begin());
    }
    CHECK(std::ranges::equal(std::span{v3Write}.first(86U), std::span{v2Write}.first(86U)));
    CHECK(std::ranges::equal(std::span{v3Write}.subspan(87U, 4U),
                             std::span{v2Write}.subspan(87U, 4U)));
    CHECK(query(kFutureExt, 94U)[86U] == 3U);
    const auto beforeV2 = context.data.mqttConfig.read();
    set(v2Write, true, true); // v2 回写只含基础字段与 CA 选择。
    CHECK(context.data.mqttConfig.read() == beforeV2);
    v3Write[82U] = 0x5BU; // 1883，小端。
    v3Write[83U] = 0x07U;
    v3Write[91U] = 0U;
    v3Write[92U] = 0x2CU; // 300 s，小端。
    v3Write[93U] = 0x01U;
    set(v3Write, true, true);
    cfg = context.data.mqttConfig.read();
    CHECK(cfg.enable && !cfg.tls && cfg.port == 1883U && cfg.interval == 300U);
    v3Write[91U] = 0xFFU; // 保持 TLS 与间隔，仅改端口。
    v3Write[92U] = v3Write[93U] = 0U;
    v3Write[82U] = v3Write[83U] = 0xFFU;
    set(v3Write, true, true);
    cfg = context.data.mqttConfig.read();
    CHECK(!cfg.tls && cfg.port == 65535U && cfg.interval == 300U);
    const auto beforeBad = cfg;
    auto badV3 = v3Write;
    badV3[91U] = 2U;
    set(badV3, false, false);
    badV3 = v3Write;
    badV3[92U] = 0x11U; // 3601 s。
    badV3[93U] = 0x0EU;
    set(badV3, false, false);
    badV3 = v3Write;
    badV3[86U] = 2U;
    set(badV3, false, false);
    set(std::span{v3Write}.first(93U), false, false);
    CHECK(context.data.mqttConfig.read() == beforeBad);
    v3Write[91U] = 1U;
    v3Write[92U] = 60U;
    set(v3Write, true, true);
    cfg = context.data.mqttConfig.read();
    CHECK(cfg.tls && cfg.interval == 60U && cfg.port == 65535U);
    context.data.mqttStatus.write({.state = mqtt::State::kOnline});

    for (const auto caller : {settings::Caller::kWeb, settings::Caller::kConsole}) {
        CHECK(context.settings.setNetGroup(fields, caller, ticket) == settings::Error::kOk);
        const auto pending = context.data.mqttPatch.read();
        CHECK(pending.token == ticket.payloadToken &&
              context.data.ntripToken.load() == pending.token);
        set(repeat, false, false);
        const auto retained = context.data.mqttPatch.read();
        CHECK(context.data.ntripToken.load() == pending.token && retained.token == pending.token &&
              retained.mask == pending.mask && retained.value.host == pending.value.host &&
              retained.value.pass == pending.value.pass &&
              retained.value.port == pending.value.port &&
              retained.value.enable == pending.value.enable &&
              retained.value.tls == pending.value.tls &&
              retained.value.interval == pending.value.interval &&
              retained.value.caCustom == pending.value.caCustom);
        runExecutorRound(s_linkRound);
        fw::CommandResult result{};
        CHECK(context.settings.poll(ticket, result) == settings::PollState::kDone &&
              fw::isOk(result.status));
    }
    const auto stillOn = context.data.mqttConfig.read();
    CHECK(stillOn.enable && std::string_view{stillOn.pass.data()} == kPass);

    // 构造已有 CA 选择，验证旧 App 回写只修改基础字段，扩展帧可显式清除。
    cfg = context.data.mqttConfig.read();
    cfg.caCustom = true;
    context.data.mqttConfig.write(cfg);
    const auto masked = query({}, 86U);
    CHECK(allZero(masked.subspan(34U, 48U)));
    std::copy(masked.begin(), masked.end(), update.begin());
    update[82U] = 0xFEU; // 旧 App 修改端口，同时保留已有 CA 选择。
    set(std::span{update}.first(86U), true, true);
    CHECK(query(kExt, 89U)[87U] == 0U);       // 查询兼容标志由实际证书决定。
    std::fill_n(update.begin() + 2, 32U, 0U); // 后续只修改基础字段和 CA 选择。
    context.data.mqttConfig.write({});
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.mqttConfig.read().caCustom && context.data.mqttConfig.read().port == 65534U);

    update[0U] = 0U;
    update[82U] = 0xFFU;
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    set(update, true, false);
    CHECK(context.data.mqttConfig.read().enable && context.data.mqttConfig.read().caCustom);
    nvs_shim_clear_key_fail();
    set(update, true, true);

    // 验证首尾空格/非法参数在 0x33 SET 拒绝后通过 mqtt_error=6 暴露，缺失 CA 通过 mqtt_error=7 暴露，
    // 且在 MQTT 处于关闭态时也可见；下一次成功提交或上线后自动清零。
    update[0U] = 0U;
    update[82U] = 0xFFU;
    set(update, true, true);
    CHECK(!context.data.mqttConfig.read().enable);
    CHECK(query(kV3, 94U)[90U] == mqtt::kPhoneErrNone);

    auto spaceHost = v3Write;
    spaceHost[0U] = 1U;
    std::fill_n(spaceHost.begin() + 2, 80U, 0U);
    constexpr std::string_view kSpacedHost = "broker.example ";
    std::memcpy(spaceHost.data() + 50U, kSpacedHost.data(), kSpacedHost.size());
    spaceHost[87U] = 0U;
    set(spaceHost, false, false);
    const auto afterSpace = query(kV3, 94U);
    CHECK(afterSpace[89U] == mqtt::kPhoneStateOff && afterSpace[90U] == mqtt::kPhoneErrBadConfig);

    auto leadSpaceUser = spaceHost;
    std::fill_n(leadSpaceUser.begin() + 50, 32U, 0U);
    constexpr std::string_view kLeadUser = " user1";
    std::memcpy(leadSpaceUser.data() + 18U, kLeadUser.data(), kLeadUser.size());
    set(leadSpaceUser, false, false);
    CHECK(query(kV3, 94U)[90U] == mqtt::kPhoneErrBadConfig);

    auto noCaSet = v3Write;
    noCaSet[0U] = 1U;
    std::fill_n(noCaSet.begin() + 2, 80U, 0U);
    noCaSet[87U] = 1U;
    set(noCaSet, false, false);
    CHECK(query(kV3, 94U)[90U] == mqtt::kPhoneErrNoCa);

    set(std::span{v3Write}.first(93U), false, false);
    CHECK(query(kV3, 94U)[90U] == mqtt::kPhoneErrBadConfig);

    set(update, true, true);
    CHECK(query(kV3, 94U)[90U] == mqtt::kPhoneErrNone);

    // 执行前断开应取消旧凭据，避免提交已经无应答会话的设置。
    update[0U] = 1U;
    const size_t replies = s_write_calls;
    send(proto::msg_type::kSet, update);
    CHECK(s_write_calls == replies && context.bt_link.hasPendingSettings());
    event(SPP_SERVER_EVT_CLOSE, 1U);
    link_round(tick);
    CHECK(!context.bt_link.hasPendingSettings());
    runExecutorRound(s_linkRound);
    CHECK(!context.data.mqttConfig.read().enable && s_write_calls == replies);

    context.data.mqttConfig.write({});
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    cfg = context.data.mqttConfig.read();
    CHECK(!cfg.enable && !cfg.caCustom && cfg.port == 65535U && cfg.tls && cfg.interval == 60U);
    CHECK(std::string_view{cfg.host.data()} == kLongHost &&
          std::string_view{cfg.pass.data()} == kPass);
    std::array<uint8_t, 86U> actual{};
    size_t used = 0U;
    CHECK(store::readBlob(kObsoleteKey, actual, used) == ESP_OK && used == actual.size() &&
          actual == obsolete);

    open(1U, kPhone);
    CHECK(context.data.netConfig.read().available && context.data.ntripToken.load() == 0U);
    CHECK(power::s_power_requests.requestShutdown(board::BootMode::kNormal,
                                                  board::ShutdownReason::kKey));
    const auto nextToken = context.data.ntripNextToken.load();
    set(update, false, false);
    // 已过设置注册表并进入后端，SettingAdmission 拒绝后释放令牌，没有在途命令。
    CHECK(context.data.ntripNextToken.load() == nextToken + 1U &&
          context.data.ntripToken.load() == 0U && !context.bt_link.hasPendingSettings());
    runExecutorRound(s_linkRound);
    CHECK(!context.data.mqttConfig.read().enable);
    power::s_power_requests.releaseAction();

    seededMqtt[132U] = 0x08U; // 其余字段有效，未知标志位使整组记录失效。
    CHECK(store::writeBlob(kMqttKey, seededMqtt) == ESP_OK);
    context.data.mqttConfig.write({});
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    cfg = context.data.mqttConfig.read();
    CHECK(!cfg.enable && cfg.tls && !cfg.caCustom && cfg.port == mqtt::kTlsPort &&
          cfg.interval == mqtt::kDefaultIntervalS && cfg.host[0U] == '\0');

    context.boardProfile = &main_host_check::kBareBoard;
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    CHECK(!context.data.netConfig.read().available);
    const auto unavailableToken = context.data.ntripNextToken.load();
    set(update, false, false);
    CHECK(context.data.ntripNextToken.load() == unavailableToken &&
          !context.bt_link.hasPendingSettings());
}

/** @brief 经真实手机路由与 kNet 拉表状态验证成功、失败、超时和重复刷新。 */
void phoneNtripTable()
{
    using namespace app;
    auto &context = appContext();
    setup();
    NetModule::Runtime rt{};
    ModuleTestAccess::bindNet(rt);
    rt.enabled = true;
    context.data.netConfig.write({.enable = true, .available = true});
    cellular::NtripConfig cfg{};
    std::memcpy(cfg.host.data(), "caster.example", 14U);
    context.data.ntripConfig.write(cfg);
    static_cast<void>(context.data.ntripConfig.read(rt.configRev));
    bool loggedLink = false;
    const auto capture =
        +[](void *ctx, const fw::LogHeader &, std::span<const uint8_t> payload) noexcept {
            constexpr std::string_view kExpected = "ntrip: table failed error=link";
            if (std::ranges::equal(payload, kExpected)) {
                *static_cast<bool *>(ctx) = true;
            }
        };
    CHECK(fw::isOk(fw::logInstallDirect(capture, &loggedLink, &rtos::nowMs)));
    open(1U, kPhone);
    uint32_t tick = s_clock;
    const auto query = [&]() {
        append(0U, 0x11U, proto::sender::kApp, proto::msg_type::kQuery);
        dirty(0U);
        link_round(tick);
    };
    const auto expect = [](size_t index, bool found) {
        proto::FrameParser parser{};
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == 0x11U && frame.type == proto::msg_type::kQueryRes);
        CHECK(frame.payload.size() == (found ? 20U : 4U));
        if (frame.payload.size() >= 4U) {
            CHECK(frame.payload[0] == 1U && frame.payload[1] == (found ? 1U : 0U));
        }
        if (found && frame.payload.size() == 20U) {
            constexpr std::array<uint8_t, 6U> kOffice{'O', 'f', 'f', 'i', 'c', 'e'};
            CHECK(std::ranges::equal(frame.payload.subspan(4U, kOffice.size()), kOffice));
        }
    };
    query();
    query();
    CHECK(s_write_calls == 0U);
    static_cast<void>(context.net.poll(tick));
    rt.ntrip.opened(tick);
    constexpr char kTable[] = "SOURCETABLE 200 OK\r\nSTR;Office;x\r\nENDSOURCETABLE\r\n";
    static_cast<void>(
        rt.ntrip.receive({reinterpret_cast<const uint8_t *>(kTable), sizeof(kTable) - 1U}, tick));
    static_cast<void>(context.net.poll(tick));
    link_round(tick);
    CHECK(s_write_calls == 2U);
    expect(0U, true);
    expect(1U, true);

    query();
    CHECK(s_write_calls == 2U);
    static_cast<void>(context.net.poll(tick));
    rt.ntrip.closed();
    static_cast<void>(context.net.poll(tick));
    link_round(tick);
    CHECK(s_write_calls == 3U && loggedLink);
    expect(2U, false);

    query();
    static_cast<void>(context.net.poll(tick));
    CHECK(s_write_calls == 3U);
    tick += 30000U;
    s_clock = tick;
    static_cast<void>(context.net.poll(tick));
    link_round(tick);
    CHECK(s_write_calls == 4U);
    expect(3U, false);

    // 未装配 nav.reserve（仅 256 B 短负载缓冲）且源表 >= 16 项时，回 4 B 空表并完成延迟应答，不得挂起。
    query();
    static_cast<void>(context.net.poll(tick));
    rt.ntrip.opened(tick);
    std::string wideTable = "SOURCETABLE 200 OK\r\n";
    for (unsigned i = 0U; i < 16U; ++i) {
        wideTable += "STR;M" + std::to_string(i) + ";x\r\n";
    }
    wideTable += "ENDSOURCETABLE\r\n";
    static_cast<void>(rt.ntrip.receive(
        {reinterpret_cast<const uint8_t *>(wideTable.data()), wideTable.size()}, tick));
    static_cast<void>(context.net.poll(tick));
    link_round(tick);
    CHECK(s_write_calls == 5U);
    expect(4U, false);

    // 后续单条源表仍可正常返回，证明 table_waiters_ 已归零。
    query();
    static_cast<void>(context.net.poll(tick));
    rt.ntrip.opened(tick);
    static_cast<void>(
        rt.ntrip.receive({reinterpret_cast<const uint8_t *>(kTable), sizeof(kTable) - 1U}, tick));
    static_cast<void>(context.net.poll(tick));
    link_round(tick);
    CHECK(s_write_calls == 6U);
    expect(5U, true);
}

/** @brief 用假 AT 应答跑真实 kNet，验证源表迟到关闭与串流恢复相互隔离。 */
void ntripTableReopen()
{
    using namespace app;
    using cellular::NtripState;
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    setup();
    context.data.netConfig.write({.enable = true, .available = true});
    cellular::NtripConfig cfg{.enable = true};
    std::memcpy(cfg.host.data(), "caster.example", 14U);
    std::memcpy(cfg.mount.data(), "ABCDEFGHIJKLMNOP", 16U);
    cfg.tls = true;
    context.data.ntripConfig.write(cfg);

    NetModule::Runtime rt{};
    context.net.bindContext(context);
    context.net.bindRuntime(rt);
    CHECK(fw::isOk(context.net.init()) && context.net.present());

    struct Modem {
        cellular::LinkFsm &fsm;
        std::string_view reply{};
        std::string_view urc{};
        unsigned streamOpens = 0U;
        unsigned tableOpens = 0U;
        unsigned closes = 0U;
        unsigned tlsCommands = 0U;
        unsigned caDeletes = 0U;
        unsigned caUploads = 0U;
        bool expectingPem = false;
        std::array<char, 48U> uploadReply{};
        unsigned streamRequests = 0U;
        unsigned tableRequests = 0U;
        bool pdp = false;
        bool tableReadable = false;
        bool sendOnTable = false;
        bool continuation = false;
        bool streamReadable = false;
        bool lateTableClose = false;
        bool rejectStream = false;
    } modem{rt.fsm};
    rt.engine.bind({
        .ctx = &modem,
        .write =
            +[](void *raw, std::span<const uint8_t> bytes) noexcept {
                auto &m = *static_cast<Modem *>(raw);
                const std::string_view at{std::bit_cast<const char *>(bytes.data()), bytes.size()};
                m.reply = "\r\nOK\r\n";
                if (m.expectingPem) {
                    m.expectingPem = false;
                    CHECK(at == ca_fixture::kValid);
                    unsigned checksum = 0U;
                    for (size_t i = 0U; i < bytes.size(); ++i) {
                        checksum ^= static_cast<unsigned>(bytes[i]) << (i % 2U == 0U ? 8U : 0U);
                    }
                    // 首次故意返回错误的校验和，确认文件未被接受且会重传。
                    if (m.caUploads == 1U) {
                        checksum ^= 1U;
                    }
                    std::snprintf(m.uploadReply.data(), m.uploadReply.size(),
                                  "\r\n+QFUPL: %zu,%04X\r\nOK\r\n", bytes.size(), checksum);
                    m.reply = m.uploadReply.data();
                } else if (at == "AT+QFDEL=\"UFS:ntrip.pem\"\r") {
                    ++m.caDeletes;
                    m.reply = "\r\nERROR\r\n"; // 第一次没有旧证书文件。
                } else if (at.starts_with("AT+QFUPL=\"UFS:ntrip.pem\",")) {
                    ++m.caUploads;
                    m.expectingPem = true;
                    m.reply = "\r\nCONNECT\r\n";
                } else if (at.starts_with("AT+QSSL")) {
                    ++m.tlsCommands;
                    m.reply = "\r\nERROR\r\n";
                } else if (at.starts_with("AT+CPIN?")) {
                    m.reply = "\r\n+CPIN: READY\r\nOK\r\n";
                } else if (at.starts_with("AT+CEREG?")) {
                    m.reply = "\r\n+CEREG: 0,1\r\nOK\r\n";
                } else if (at.starts_with("AT+QIACT=1")) {
                    m.pdp = true;
                } else if (at.starts_with("AT+QIACT?") && m.pdp) {
                    m.reply = "\r\n+QIACT: 1,1,1,\"10.0.0.2\"\r\nOK\r\n";
                } else if (at.starts_with("AT+QIOPEN=1,0,")) {
                    ++m.streamOpens;
                    if (m.streamOpens == 2U) {
                        m.lateTableClose = true;
                        m.urc = "\r\n+QIURC: \"closed\",1\r\n+QIOPEN: 0,0\r\n";
                    } else {
                        m.urc = "\r\n+QIOPEN: 0,0\r\n";
                    }
                } else if (at.starts_with("AT+QIOPEN=1,1,")) {
                    ++m.tableOpens;
                    m.urc = "\r\n+QIURC: \"closed\",0\r\n+QIOPEN: 1,0\r\n";
                } else if (at.starts_with("AT+QICLOSE=")) {
                    ++m.closes;
                } else if (at.starts_with("AT+QISEND=")) {
                    m.sendOnTable = at.starts_with("AT+QISEND=1,");
                    m.reply = "\r\n> ";
                } else if (at.starts_with("GET /")) {
                    CHECK(at.size() == 256U &&
                          at.find("Ntrip-Version: Ntrip/2.0") != std::string_view::npos);
                    CHECK(m.sendOnTable ? at.starts_with("GET / ")
                                        : at.starts_with("GET /ABCDEFGHIJKLMNOP "));
                    m.continuation = true;
                    m.reply = "\r\nSEND OK\r\n";
                } else if (m.continuation && !m.sendOnTable) {
                    CHECK(at.ends_with("Connection: close\r\n\r\n"));
                    m.continuation = false;
                    m.streamReadable = true;
                    ++m.streamRequests;
                    m.reply = "\r\nSEND OK\r\n";
                    m.urc = "\r\n+QIURC: \"recv\",0\r\n";
                } else if (m.continuation && m.sendOnTable) {
                    CHECK(at.ends_with("Connection: close\r\n\r\n"));
                    m.continuation = false;
                    ++m.tableRequests;
                    m.tableReadable = true;
                    m.reply = "\r\nSEND OK\r\n";
                    m.urc = "\r\n+QIURC: \"recv\",1\r\n";
                } else if (at.starts_with("AT+QIRD=0,")) {
                    if (!std::exchange(m.streamReadable, false)) {
                        m.reply = "\r\n+QIRD: 0\r\n\r\nOK\r\n";
                        return true;
                    }
                    if (m.streamRequests == 4U) {
                        m.reply =
                            "\r\n+QIRD: 66\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nRT\r\n2\r\nCM\r\n0\r\n\r\n\r\nOK\r\n";
                        return true;
                    }
                    m.reply = m.rejectStream
                                  ? "\r\n+QIRD: 27\r\nHTTP/1.0 401 Unauthorized\r\n\r\nOK\r\n"
                                  : "\r\n+QIRD: 14\r\nICY 200 OK\r\n\r\n\r\nOK\r\n";
                } else if (at.starts_with("AT+QIRD=1,")) {
                    m.reply =
                        std::exchange(m.tableReadable, false)
                            ? "\r\n+QIRD: 101\r\nSOURCETABLE 200 OK\r\nSTR;ABCDEFGHIJKLMNOPQ;x\r\n"
                              "STR;BAD NAME;x\r\nSTR;ABCDEFGHIJKLMNOP;x\r\nENDSOURCETABLE\r\n\r\n"
                              "OK\r\n"
                            : "\r\n+QIRD: 0\r\n\r\nOK\r\n";
                }
                return true;
            },
        .onUrc =
            +[](void *raw, std::string_view line) noexcept {
                static_cast<Modem *>(raw)->fsm.onUrc(line, s_clock);
            },
        .urcPrefixes = cellular::kUrcPrefixes,
    });
    const auto step = [&] {
        s_clock += 10U;
        const auto reply = std::exchange(modem.reply, {});
        const auto urc = std::exchange(modem.urc, {});
        rt.engine.feed({std::bit_cast<const uint8_t *>(reply.data()), reply.size()}, s_clock);
        // 模块完成命令后另行送达 URC，模拟分开的 UART 到达批次。
        rt.engine.feed({std::bit_cast<const uint8_t *>(urc.data()), urc.size()}, s_clock);
        static_cast<void>(context.net.poll(s_clock));
    };
    const auto until = [&](uint32_t ms, auto done) {
        const uint32_t start = s_clock;
        while (!done() && s_clock - start < ms) {
            step();
        }
        return done();
    };
    const auto streaming = [&] { return rt.ntrip.state() == NtripState::kStreaming; };
    CHECK(until(10000U, [&] { return rt.fsm.configReady(); }));
    CHECK(until(1000U, [&] {
        return context.data.ntripStatus.read().error == cellular::NtripError::kTlsCa;
    }));
    CHECK(modem.tlsCommands == 0U && modem.caDeletes == 0U && modem.streamOpens == 0U &&
          !rt.fsm.connOpen(0U));

    ca::setTime(ca_fixture::kNow);
    constexpr auto kOwner = ca::Owner::kPhone;
    CHECK(ca::begin(kOwner, ca::Target::kNtrip, ca_fixture::kValid.size(), s_clock) ==
          ca::Result::kOk);
    CHECK(ca::append(kOwner, 0U, ca_fixture::bytes(ca_fixture::kValid), s_clock) ==
          ca::Result::kOk);
    CHECK(ca::seal(kOwner, s_clock) == ca::Result::kOk);
    ca::Info caInfo{};
    CHECK(ca::finish(ca::time(), {}, nullptr, caInfo) == ca::Result::kOk);
    CHECK(until(2000U, [&] { return modem.expectingPem; }));
    const auto uploading = context.data.ntripStatus.read();
    CHECK(uploading.state == NtripState::kConnecting &&
          uploading.error == cellular::NtripError::kNone);
    uint32_t applied = 0U;
    static_cast<void>(context.data.ntripConfig.read(applied));
    CHECK(uploading.configRev == applied);
    CHECK(until(2000U, [&] { return rt.ntrip.error() == cellular::NtripError::kTlsSetup; }));
    CHECK(modem.tlsCommands == 0U && modem.caUploads == 1U);
    CHECK(until(2500U, [&] { return modem.tlsCommands != 0U; }));
    CHECK(modem.caUploads == 2U && modem.caDeletes == 2U);
    CHECK(rt.fsm.snapshot(s_clock).recoveryCount == 0U);
    step(); // QSSLCFG 返回 ERROR，触发一次 L1 退避，不能归到普通链路错误。
    const auto tlsRecoveries = rt.fsm.snapshot(s_clock).recoveryCount;
    CHECK(tlsRecoveries == 1U);
    CHECK(context.data.ntripStatus.read().error == cellular::NtripError::kTlsSetup);
    CHECK(ca::erase(ca::Target::kNtrip) == ca::Result::kOk);
    CHECK(until(1000U, [&] { return rt.ntrip.error() == cellular::NtripError::kTlsCa; }));
    CHECK(modem.tlsCommands == 1U && modem.streamOpens == 0U);
    cfg.tls = false;
    cfg.rev2 = true;
    std::fill_n(cfg.user.begin(), 63, 'u');
    std::fill_n(cfg.pass.begin(), 63, 'p');
    context.data.ntripConfig.write(cfg);

    CHECK(until(10000U, streaming));
    CHECK(modem.streamOpens == 1U && modem.streamRequests == 1U && rt.fsm.connOpen(0U));
    const uint32_t ticket = context.net.requestTable();
    CHECK(ticket != 0U);
    // 表请求进行中再次调用 requestTable() 必须共享同一个在途序号。
    CHECK(context.net.requestTable() == ticket);
    CHECK(until(2000U, [&] { return rt.fsm.connOpen(1U); }));
    CHECK(context.net.requestTable() == ticket);
    CHECK(!streaming() && !rt.fsm.connOpen(0U));
    CHECK(until(2000U, [&] { return !context.net.tablePending(ticket); }));
    cellular::NtripMounts result{};
    const auto copy = [](void *out, const cellular::NtripMounts &mounts) noexcept {
        *static_cast<cellular::NtripMounts *>(out) = mounts;
    };
    const auto lock = rtos::spinLockOps(app::data::DataCenter::sharedMux());
    CHECK(context.net.readTable(ticket, lock, &result, copy) == cellular::NtripError::kNone);
    CHECK(result.count == 1U && (std::string_view{result.names[0U].data(),
                                                  result.names[0U].size()} == "ABCDEFGHIJKLMNOP"));
    CHECK(context.net.readTable(ticket + 2U, lock, &result, copy) == cellular::NtripError::kLink);
    CHECK(context.data.ntripStatus.read().tableMounts == 3U);
    CHECK(context.data.ntripStatus.read().tableSkippedLong == 1U);
    CHECK(context.data.ntripStatus.read().tableSkippedInvalid == 1U);
    CHECK(until(2000U, streaming));
    CHECK(context.data.ntripStatus.read().tableSkippedLong == 1U);
    CHECK(context.data.ntripStatus.read().tableSkippedInvalid == 1U);
    CHECK(modem.lateTableClose && modem.streamOpens == 2U && modem.streamRequests == 2U);
    CHECK(modem.tableOpens == 1U && modem.tableRequests == 1U && modem.closes == 2U);
    CHECK(rt.fsm.connOpen(0U) && !rt.fsm.connOpen(1U));
    CHECK(rt.fsm.snapshot(s_clock).recoveryCount == tlsRecoveries);

    // 槽位已由 FSM 关闭，客户端仍登记旧会话，必须重新发起连接。
    CHECK(rt.fsm.closeConn(0U));
    CHECK(until(2000U, [&] { return modem.streamOpens == 3U && streaming(); }));
    CHECK(rt.fsm.snapshot(s_clock).recoveryCount == tlsRecoveries);

    // 第四次响应以正常终块结束，不等远端 URC 就重新建流。
    CHECK(rt.fsm.closeConn(0U));
    CHECK(until(3000U, [&] { return modem.streamOpens == 5U && streaming(); }));
    CHECK(rt.ntrip.streamBytes() == 4U && rt.ntrip.streamBlocks() == 2U);
    CHECK(rt.ntrip.error() == cellular::NtripError::kNone);
    // 达到认证失败限制之后，关闭槽位且不再提交新的 QIOPEN。
    modem.rejectStream = true;
    CHECK(rt.fsm.closeConn(0U));
    CHECK(until(15000U, [&] { return !rt.ntrip.retry() && !rt.fsm.connOpen(0U); }));
    const unsigned attempts = modem.streamOpens;
    CHECK(attempts == 5U + cellular::kNtripAuthFailLimit);
    static_cast<void>(until(5000U, [] { return false; }));
    CHECK(modem.streamOpens == attempts && rt.ntrip.error() == cellular::NtripError::kAuth);
    CHECK(rt.fsm.phase() == cellular::Phase::kReady);
}

/** @brief 并发提交两个来源，检查单写端只提交完整块。 */
void rtcmConcurrentSources()
{
    using namespace cellular;
    app::RtcmPipe pipe{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> storage{};
    CHECK(fw::isOk(pipe.bindStorage(storage)));
    CHECK(fw::isOk(pipe.init()));
    constexpr size_t kBlockSize = 64U;
    constexpr size_t kAttempts = 24U;
    std::array<std::atomic<size_t>, 2U> accepted{};
    std::counting_semaphore<2> start{0};

    const auto producer = [&](RtcmSource source, RtcmSourceMode mode, size_t index) {
        const auto tag = static_cast<uint8_t>(index + 1U);
        std::array<uint8_t, kBlockSize> block{};
        block.fill(tag);
        start.acquire();
        for (size_t i = 0U; i < kAttempts; ++i) {
            pipe.configureSource(mode, true, 1U);
            if (pipe.submit(source, block, false, 1U) == app::RtcmPipe::PushResult::kOk) {
                accepted[index].fetch_add(1U);
            }
        }
    };

    std::thread phone(producer, RtcmSource::kPhone, RtcmSourceMode::kPhone, 0U);
    std::thread ntrip(producer, RtcmSource::kNtrip, RtcmSourceMode::kNtrip, 1U);
    start.release(2);
    phone.join();
    ntrip.join();
    std::array<size_t, 2U> received{};
    std::array<uint8_t, kBlockSize> out{};
    while (pipe.available() != 0U) {
        CHECK(pipe.read(out) == out.size());
        CHECK(out[0] == 1U || out[0] == 2U);
        CHECK(std::ranges::all_of(out, [&](uint8_t value) { return value == out[0]; }));
        ++received[out[0] - 1U];
    }
    CHECK(received[0] + received[1] != 0U);
    CHECK(received[0] == accepted[0] && received[1] == accepted[1]);
}

/** @brief 通过已连接手机实际发送 0x44，验证保存后下次开窗使用新策略。 @note 主机替身。 */
void phonePairPolicy()
{
    using namespace app;
    auto &context = appContext();
    setup();
    context.bt_link.installPairingPolicy();
    context.bootConfig.userNvsReady = true;
    CHECK(nvs_store_init() == ESP_OK);
    open(1U, kPhone);
    uint32_t tick = s_clock;
    const auto request = [&] {
        constexpr std::array<uint8_t, 1> kOpen{1U};
        append(0U, 0x44U, 0U, proto::msg_type::kSet, kOpen);
        dirty(0U);
        link_round(tick);
        return s_pair_query(kAlarm.bytes.data());
    };
    CHECK(request() == SPP_SERVER_PAIR_CONFIRM);
    CHECK(context.storage.savePairPolicy({false, false}));
    CHECK(s_pair_query(kAlarm.bytes.data()) == SPP_SERVER_PAIR_CONFIRM);
    CHECK(request() == SPP_SERVER_PAIR_ALLOW);
    CHECK(context.storage.savePairPolicy({true, false}));
    CHECK(request() == SPP_SERVER_PAIR_CONFIRM);
}

/** @brief 验证配对策略落盘、异常回退与发布时序。 @note 主机 NVS 替身。 */
void pairPolicyPersistence()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    context.bootConfig.userNvsReady = true;
    const auto reboot = [&] {
        ModuleTestAccess::resetStorageForReboot();
        CHECK(fw::isOk(context.storage.init()));
        return context.data.pairPolicy.read();
    };
    const auto defaults = reboot();
    CHECK(defaults.phone0x44Confirm && defaults.factoryBypass);
    CHECK(context.storage.savePairPolicy({false, true}));
    CHECK(!context.data.pairPolicy.read().phone0x44Confirm);
    nvs_shim_set_write_fail(ESP_FAIL);
    CHECK(!context.storage.savePairPolicy({true, false}));
    nvs_shim_set_write_fail(ESP_OK);
    CHECK(!context.data.pairPolicy.read().phone0x44Confirm);
    const auto saved = reboot();
    CHECK(!saved.phone0x44Confirm && saved.factoryBypass);
    context.bootConfig.safeDefaults = true;
    CHECK(reboot().phone0x44Confirm);
    CHECK(!context.storage.savePairPolicy({}));
    context.bootConfig.safeDefaults = false;
    CHECK(!reboot().phone0x44Confirm);
    constexpr std::array<uint8_t, 6> kExpected{1, 0, 6, 0, 0, 1};
    CHECK((std::bit_cast<std::array<uint8_t, 6>>(store::PairPolicyRecord::encode(saved)) ==
           kExpected));
    for (size_t i = 0; i < kExpected.size(); ++i) {
        auto raw = kExpected;
        raw[i] = 2U;
        CHECK(store::writeBlob(store::kPairPolicyKey, raw) == ESP_OK);
        const auto fallback = reboot();
        CHECK(fallback.phone0x44Confirm && fallback.factoryBypass);
    }
    CHECK(store::writeBlob(store::kPairPolicyKey, std::span{kExpected}.first(5U)) == ESP_OK);
    CHECK(reboot().phone0x44Confirm);
}

/** @brief 经真实设置服务、控制台和执行器验证组写、来源、失败与重启。 */
void cfgTransactions()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    context.radioMode = RadioMode::kWifiConfig;
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    CHECK(fw::isOk(context.storage.init()));

    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig execCfg{.name = "web_net_test",
                                       .id = id(ExecKind::kLink),
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(execCfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    using namespace settings;
    struct Event {
        uint32_t revision{};
        CfgGroup group{};
        Caller src{};
        unsigned calls{};
    };
    static constinit Event s_event{};
    context.storage.bindCfgHook(+[](uint32_t rev, CfgGroup group, Caller src) noexcept {
        s_event = {rev, group, src, s_event.calls + 1U};
    });
    CHECK(context.storage.cfgRev() == 0U);
    const auto commit = [&](std::span<const FieldWrite> fields, Caller src) {
        Ticket ticket{};
        CHECK(context.settings.setNetGroup(fields, src, ticket) == Error::kOk);
        runExecutorRound(s_linkRound);
        fw::CommandResult result{};
        CHECK(context.settings.poll(ticket, result) == PollState::kDone);
        return result.status;
    };
    const std::array net{FieldWrite{kNetLostThreshold, "34"}, FieldWrite{kNetLostMask, "3"},
                         FieldWrite{kNetLostEnable, "0"}};
    const std::array speaker{FieldWrite{kSpkVolume, "23"}, FieldWrite{kSpkMute, "65535"},
                             FieldWrite{kSpkLed, "0"}};
    // SPK1：P2 未显式设置时，喇叭回读值（上位机设的默认）是生效值，单字段写入以它为底合并。
    {
        SpeakerSnapshot snap{};
        snap.paramsSrc = SpeakerParamsSrc::kSpeaker;
        snap.params.delay_s = 20U;
        snap.params.lost_tone = 2U;
        context.data.speakerStatus.write(snap);
    }
    CHECK(!context.data.speakerParamsExplicit.load());
    {
        Value readback{};
        CHECK(context.settings.get("spk.delay_s", readback) && readback.number == 20);
    }
    auto writes = nvs_shim_blob_writes();
    CHECK(fw::isOk(commit(net, Caller::kPhone)));
    CHECK(nvs_shim_blob_writes() == writes + 1U && s_event.group == CfgGroup::kNetLost &&
          s_event.src == Caller::kPhone && s_event.revision == 1U);
    CHECK(fw::isOk(commit(net, Caller::kWeb)));
    CHECK(nvs_shim_blob_writes() == writes + 1U && s_event.calls == 1U);
    nvs_shim_set_write_fail(ESP_FAIL);
    CHECK(commit(speaker, Caller::kMqtt) == fw::Result::kIoError);
    nvs_shim_set_write_fail(ESP_OK);
    CHECK(context.storage.cfgRev() == 1U && context.data.speakerParams.read().volume == 80U &&
          !context.data.speakerParamsExplicit.load());
    // shim 统计写尝试，包含上述注入失败的一次。
    CHECK(nvs_shim_blob_writes() == writes + 2U);
    writes = nvs_shim_blob_writes();
    CHECK(fw::isOk(commit(speaker, Caller::kMqtt)));
    CHECK(s_event.group == CfgGroup::kSpk && s_event.src == Caller::kMqtt &&
          s_event.revision == 2U);
    {
        const auto saved = context.data.speakerParams.read();
        CHECK(context.data.speakerParamsExplicit.load() && saved.volume == 23U &&
              saved.mute_s == 65535U && saved.led == 0U && saved.delay_s == 20U &&
              saved.lost_tone == 2U);
    }
    CHECK(fw::isOk(commit(speaker, Caller::kConsole)));
    CHECK(nvs_shim_blob_writes() == writes + 1U && s_event.calls == 2U);
    Ticket ticket{};
    const std::array invalid{FieldWrite{kNetLostEnable, "1"}, FieldWrite{kNetLostMask, "8"}};
    CHECK(context.settings.setNetGroup(invalid, Caller::kMqtt, ticket) == Error::kBadValue &&
          !ticket.seq);
    CHECK(!context.data.netLostConfig.read().enable && context.storage.cfgRev() == 2U);
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()) && context.storage.cfgRev() == 2U);
    // 重启后 NVS 记录存在即视为显式设置。
    CHECK(context.data.speakerParamsExplicit.load() &&
          context.data.speakerParams.read().delay_s == 20U);
    Value value{};
    CHECK(context.settings.get("spk.mute_s", value) && value.number == 65535);
    CHECK(context.settings.get("spk.led", value) && !value.boolVal);
    CHECK(context.settings.get("ind.netlost.threshold_s", value) && value.number == 34);
    char ind[] = "ind", name[] = "netlost", set[] = "set", enable[] = "1", threshold[] = "0010",
         beep[] = "1", mask[] = "5";
    std::array args{ind, name, set, enable, threshold, beep, mask};
    const auto &cmd = indicatorCmds().front();
    cli::setOutSink(&captureStoreConsole, false);
    s_store_log.consoleSize = 0U;
    writes = nvs_shim_blob_writes();
    s_consoleDelay = +[]() noexcept { runExecutorRound(s_linkRound); };
    CHECK(cmd.handler(cmd.ctx, 6, args.data()) == 0 && s_store_log.consoleSize == 0U);
    CHECK(s_event.src == Caller::kConsole && s_event.group == CfgGroup::kNetLost &&
          s_event.revision == 3U);
    CHECK(cmd.handler(cmd.ctx, 2, args.data()) == 0);
    const std::string_view line{s_store_log.console.data(), s_store_log.consoleSize};
    CHECK(line == "enable=1 threshold_s=10 beep=1 mask=3\n");
    s_consoleDelay = +[]() noexcept { runExecutorRound(s_linkRound); };
    CHECK(cmd.handler(cmd.ctx, 7, args.data()) == 0 &&
          context.data.netLostConfig.read().monitorMask == 5U);
    mask[0] = '8';
    CHECK(cmd.handler(cmd.ctx, 7, args.data()) != 0 && context.storage.cfgRev() == 4U);
    CHECK(nvs_shim_blob_writes() == writes + 2U);
    cli::setOutSink(nullptr, false);
    const std::array ntrip{FieldWrite{KeyId::kNtripHost, "base.test"},
                           FieldWrite{KeyId::kNtripPort, "2101"}, FieldWrite{kNtripTls, "1"},
                           FieldWrite{kNtripRev2, "1"}};
    CHECK(fw::isOk(commit(ntrip, Caller::kWeb)));
    CHECK(s_event.src == Caller::kWeb && s_event.group == CfgGroup::kNtrip &&
          s_event.revision == 5U);
    CHECK(fw::isOk(commit(ntrip, Caller::kMqtt)) && context.storage.cfgRev() == 5U);
    const std::array report{FieldWrite{KeyId::kMqttInterval, "23"}};
    CHECK(fw::isOk(commit(report, Caller::kMqtt)) && s_event.group == CfgGroup::kReport &&
          s_event.revision == 6U);
    CHECK(fw::isOk(commit(report, Caller::kWeb)) && s_event.calls == 6U);
    const std::array apn{FieldWrite{KeyId::kNetApn, "example"}};
    CHECK(fw::isOk(commit(apn, Caller::kPhone)) && s_event.group == CfgGroup::kBearer &&
          s_event.revision == 7U);
    CHECK(fw::isOk(commit(apn, Caller::kPhone)) && s_event.calls == 7U);
    // 记录已保存但序号暂时写失败，重试不重复提交或通知。
    nvs_shim_add_key_fail("cfg_rev", ESP_FAIL, 0U);
    CHECK(fw::isOk(commit(net, Caller::kWeb)) && s_event.calls == 8U);
    nvs_shim_clear_key_fail();
    s_clock += 2000U;
    static_cast<void>(context.storage.poll(s_clock));
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()) && context.storage.cfgRev() == 8U &&
          s_event.calls == 8U);

    // G6-2：本地一次同时修改 bearer 与 report 时 cfg_rev 只加一次，但两组各发一条 dev.cfg。
    {
        mqtt::CfgEvent event{};
        while (context.storage.peekCfgEvent(event)) {
            context.storage.ackCfgEvent(event.seq);
        }
        const uint32_t beforeRev = context.storage.cfgRev();
        const unsigned beforeCalls = s_event.calls;
        const std::array dual{FieldWrite{KeyId::kMqttHost, "new.broker"},
                              FieldWrite{KeyId::kMqttInterval, "19"}};
        CHECK(fw::isOk(commit(dual, Caller::kWeb)));
        CHECK(context.storage.cfgRev() == beforeRev + 1U);
        CHECK(s_event.calls == beforeCalls + 2U && s_event.revision == beforeRev + 1U &&
              s_event.group == CfgGroup::kReport && s_event.src == Caller::kWeb);
        const auto mqtt = context.data.mqttConfig.read();
        CHECK(std::string_view{mqtt.host.data()} == "new.broker" && mqtt.interval == 19U);
        mqtt::CfgEvent first{};
        mqtt::CfgEvent second{};
        CHECK(context.storage.peekCfgEvent(first));
        CHECK(first.cfgRev == beforeRev + 1U && first.group == CfgGroup::kBearer &&
              first.src == Caller::kWeb);
        context.storage.ackCfgEvent(first.seq);
        CHECK(context.storage.peekCfgEvent(second));
        CHECK(second.cfgRev == beforeRev + 1U && second.group == CfgGroup::kReport &&
              second.src == Caller::kWeb);
        context.storage.ackCfgEvent(second.seq);
        CHECK(!context.storage.peekCfgEvent(event));

        // MQTT 配置端口读取与 kLink 有界交接。
        auto port = mqtt::cfgPort();
        CHECK(port.ctx == &context && port.cfgRev(port.ctx) == context.storage.cfgRev());
        Value cfgValue{};
        CHECK(port.get != nullptr && port.get(port.ctx, kNetLostThreshold, cfgValue) &&
              cfgValue.number == 34);
        Domain cfgDomain{};
        CHECK(port.domain != nullptr && port.domain(port.ctx, kNetLostThreshold, cfgDomain) &&
              cfgDomain.supported && cfgDomain.minValue == 10 && cfgDomain.maxValue == 3600);
        bool phone = false;
        bool factory = false;
        CHECK(port.pairPolicy != nullptr && port.pairPolicy(port.ctx, phone, factory) &&
              phone == context.data.pairPolicy.read().phone0x44Confirm &&
              factory == context.data.pairPolicy.read().factoryBypass);

        mqtt::CfgWork work{};
        work.request.values[0] = '5';
        work.request.values[1] = '7';
        work.request.items[0] = {.id = kNetLostThreshold, .offset = 0U, .len = 2U};
        work.request.count = 1U;
        work.request.valueBytes = 2U;
        work.request.hasIfRev = true;
        work.request.ifRev = context.storage.cfgRev();
        CHECK(port.post(port.ctx, work));
        mqtt::CfgWork busy{};
        CHECK(!port.post(port.ctx, busy));
        for (unsigned i = 0U; i < 4U && !work.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(work.done.load(std::memory_order_acquire));
        CHECK(work.outcome.code == 0U && work.outcome.cfgRev == context.storage.cfgRev());
        CHECK(context.data.netLostConfig.read().thresholdS == 57U);
        CHECK(context.storage.cfgRev() == beforeRev + 2U);
        CHECK(context.storage.peekCfgEvent(event) && event.group == CfgGroup::kNetLost &&
              event.src == Caller::kMqtt && event.cfgRev == beforeRev + 2U);
        context.storage.ackCfgEvent(event.seq);

        mqtt::CfgWork conflict{};
        conflict.request.values[0] = '5';
        conflict.request.values[1] = '8';
        conflict.request.items[0] = {.id = kNetLostThreshold, .offset = 0U, .len = 2U};
        conflict.request.count = 1U;
        conflict.request.valueBytes = 2U;
        conflict.request.hasIfRev = true;
        conflict.request.ifRev = 1U;
        CHECK(port.post(port.ctx, conflict));
        for (unsigned i = 0U; i < 4U && !conflict.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(conflict.done.load(std::memory_order_acquire));
        CHECK(conflict.outcome.code == 9U && conflict.outcome.cfgRev == context.storage.cfgRev());
        CHECK(context.data.netLostConfig.read().thresholdS == 57U);

        // #5：全部 10 个 bearer 字段同时取最大合法长度（总值 352 B）应通过协议解析与暂存。
        mqtt::Requests proto{};
        std::array<char, mqtt::kRxBytes> rx{};
        std::array<char, mqtt::kTxBytes> tx{};
        web::JsonWriter writer{};
        const mqtt::DeviceState devState{.fix = "none"};
        std::array<char, 768U> maxBearerJson{};
        const int jsonLen =
            std::snprintf(maxBearerJson.data(), maxBearerJson.size(),
                          R"({"v":1,"id":503,"op":"cfg.set","args":{"items":{)"
                          R"("net.apn":"%.*s","net.user":"%.*s","net.pass":"%.*s","net.auth":3,)"
                          R"("mqtt.host":"%.*s","mqtt.port":65535,"mqtt.user":"%.*s",)"
                          R"("mqtt.pass":"%.*s","mqtt.client_id":"%.*s","mqtt.tls":false}}})",
                          31, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 31,
                          "uuuuuuuuuuuuuuuuuuuuuuuuuuuuuuu", 31, "ppppppppppppppppppppppppppppppp",
                          63, "hhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhhh.com", 63,
                          "mmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmm", 63,
                          "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", 63,
                          "ccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");
        CHECK(jsonLen > 0 && static_cast<size_t>(jsonLen) < maxBearerJson.size());
        CHECK(proto.handle({maxBearerJson.data(), static_cast<size_t>(jsonLen)}, rx, {}, devState,
                           30U, false, {}, true, port) == mqtt::Dispatch::kPending);
        for (unsigned i = 0U; i < 8U && !proto.complete(); ++i) {
            runExecutorRound(s_linkRound);
        }
        const auto maxResp = proto.response(writer, tx, rx, "1.0");
        CHECK(maxResp.find(R"("code":0)") != std::string_view::npos &&
              maxResp.find(R"("staged":true)") != std::string_view::npos);
        const auto maxGen = proto.takeCfgStaged();
        CHECK(maxGen.has_value());
        mqtt::BearerWork rollbackMax{};
        rollbackMax.generation = *maxGen;
        rollbackMax.reason = mqtt::CfgApplyReason::kAborted;
        CHECK(port.settleBearer(port.ctx, rollbackMax));
        for (unsigned i = 0U; i < 8U && !rollbackMax.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(rollbackMax.done.load(std::memory_order_acquire) && !mqtt::staged::anyBusy());
        while (context.storage.peekCfgEvent(event)) {
            context.storage.ackCfgEvent(event.seq);
        }
    }
}

/** @brief G6-3：验证承载组候选、提交/回滚、写失败、掉电恢复与 BUSY 门控。 @note 主机 NVS 替身。 */
void bearerStagedConfig()
{
    using namespace app;
    using settings::Caller;
    using settings::Error;
    using settings::FieldWrite;
    using settings::KeyId;
    auto &context = appContext();
    context.data.init();
    context.radioMode = RadioMode::kWifiConfig;
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    context.bootConfig.safeDefaults = false;
    CHECK(fw::isOk(context.storage.init()));

    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig execCfg{.name = "bearer_staged_test",
                                       .id = id(ExecKind::kLink),
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(execCfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    const auto commit = [&](std::span<const FieldWrite> fields, Caller src) {
        settings::Ticket ticket{};
        CHECK(context.settings.setNetGroup(fields, src, ticket) == Error::kOk);
        runExecutorRound(s_linkRound);
        fw::CommandResult result{};
        CHECK(context.settings.poll(ticket, result) == settings::PollState::kDone);
        return result.status;
    };
    const auto drainEvents = [&]() {
        mqtt::CfgEvent event{};
        while (context.storage.peekCfgEvent(event)) {
            context.storage.ackCfgEvent(event.seq);
        }
    };
    const auto mqttCandidatePresent = [&]() {
        std::array<uint8_t, store::kMqttRecordKey.maxSize> raw{};
        size_t len = 0U;
        return store::readBlob(store::kMqttCandidateKey, raw, len) == ESP_OK && len != 0U;
    };
    const auto netCandidate = [&]() {
        net_store::Config cfg{};
        CHECK(net_store::loadCandidate(cfg));
        return cfg;
    };
    const auto fill = [](mqtt::CfgWork &work, std::span<const FieldWrite> fields) {
        work.request = {};
        size_t offset = 0U;
        for (size_t i = 0U; i < fields.size(); ++i) {
            const auto text = fields[i].value;
            std::copy(text.begin(), text.end(), work.request.values.begin() + offset);
            work.request.items[i] = {.id = fields[i].id,
                                     .offset = static_cast<uint16_t>(offset),
                                     .len = static_cast<uint8_t>(text.size())};
            offset += text.size();
        }
        work.request.count = static_cast<uint8_t>(fields.size());
        work.request.valueBytes = static_cast<uint16_t>(offset);
    };
    const auto port = mqtt::cfgPort();
    const auto postCfg = [&](mqtt::CfgWork &work) {
        CHECK(port.post(port.ctx, work));
        for (unsigned i = 0U; i < 8U && !work.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(work.done.load(std::memory_order_acquire));
    };
    const auto settle = [&](mqtt::BearerWork &work) {
        CHECK(port.settleBearer(port.ctx, work));
        for (unsigned i = 0U; i < 8U && !work.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(work.done.load(std::memory_order_acquire));
    };
    const auto reboot = [&]() {
        drainEvents();
        ModuleTestAccess::resetStorageForReboot();
        CHECK(fw::isOk(context.storage.init()));
    };

    // 建立正式基线配置。
    const std::array baseMqtt{
        FieldWrite{KeyId::kMqttEnable, "1"}, FieldWrite{KeyId::kMqttHost, "old.broker"},
        FieldWrite{KeyId::kMqttPort, "8883"}, FieldWrite{KeyId::kMqttTls, "1"},
        FieldWrite{KeyId::kMqttInterval, "15"}};
    CHECK(fw::isOk(commit(baseMqtt, Caller::kWeb)));
    const std::array baseNet{
        FieldWrite{KeyId::kNetApn, "old.apn"}, FieldWrite{KeyId::kNetUser, "olduser"},
        FieldWrite{KeyId::kNetPass, "oldpass"}, FieldWrite{KeyId::kNetAuth, "1"}};
    CHECK(fw::isOk(commit(baseNet, Caller::kConsole)));
    drainEvents();
    const uint32_t baseRev = context.storage.cfgRev();

    // 暂存：正式记录和 cfg_rev 保持不变，候选记录写入两个新键。
    const std::array candidateFields{FieldWrite{KeyId::kNetApn, "new.apn"},
                                     FieldWrite{KeyId::kNetUser, "newuser"},
                                     FieldWrite{KeyId::kNetPass, "newpass"},
                                     FieldWrite{KeyId::kNetAuth, "2"},
                                     FieldWrite{KeyId::kMqttHost, "new.broker"},
                                     FieldWrite{KeyId::kMqttPort, "1884"},
                                     FieldWrite{settings::kMqttUser, "newmqttuser"},
                                     FieldWrite{KeyId::kMqttPass, "newmqttpass"},
                                     FieldWrite{settings::kMqttClientId, "newclient"}};
    mqtt::CfgWork staged{};
    fill(staged, candidateFields);
    postCfg(staged);
    CHECK(staged.outcome.code == 0U && staged.outcome.staged);
    CHECK(staged.outcome.generation != 0U && staged.outcome.cfgRev == baseRev);
    CHECK(mqtt::staged::busy(mqtt::StagedKind::kBearer) && mqtt::staged::anyBusy());
    CHECK(mqttCandidatePresent());
    const auto netCand = netCandidate();
    CHECK(netCand.apn.configured && netCand.apn.apn[0] == 'n');
    CHECK(std::string_view{netCand.apn.apn.data()} == "new.apn" &&
          std::string_view{netCand.apn.user.data()} == "newuser" &&
          std::string_view{netCand.apn.pass.data()} == "newpass" && netCand.apn.auth == 2U);
    uint32_t candidateGeneration = 0U;
    mqtt::Config candidateMqtt{};
    bool candidateNetChanged = false;
    bool candidateMqttChanged = false;
    CHECK(port.bearerConfig(port.ctx, candidateGeneration, candidateMqtt, candidateNetChanged,
                            candidateMqttChanged));
    CHECK(candidateGeneration == staged.outcome.generation && candidateNetChanged &&
          candidateMqttChanged);
    CHECK(std::string_view{candidateMqtt.host.data()} == "new.broker" &&
          candidateMqtt.port == 1884U &&
          std::string_view{candidateMqtt.user.data()} == "newmqttuser" &&
          std::string_view{candidateMqtt.pass.data()} == "newmqttpass" &&
          std::string_view{candidateMqtt.clientId.data()} == "newclient");
    const auto formalMqttBefore = context.data.mqttConfig.read();
    const auto formalApnBefore = context.data.apnConfig.read();
    CHECK(std::string_view{formalMqttBefore.host.data()} == "old.broker" &&
          std::string_view{formalApnBefore.apn.data()} == "old.apn");
    CHECK(context.storage.cfgRev() == baseRev);
    mqtt::CfgEvent event{};
    CHECK(!context.storage.peekCfgEvent(event));

    // 试连期间本地三个入口对承载组写入回 BUSY；其他组读写不受影响。
    for (const auto caller : {Caller::kWeb, Caller::kPhone, Caller::kConsole}) {
        settings::Ticket ticket{};
        const std::array blockedHost{FieldWrite{KeyId::kMqttHost, "blocked"}};
        CHECK(context.settings.setNetGroup(blockedHost, caller, ticket) == Error::kBusy &&
              ticket.seq == 0U);
        const std::array blockedApn{FieldWrite{KeyId::kNetApn, "blocked"}};
        CHECK(context.settings.setNetGroup(blockedApn, caller, ticket) == Error::kBusy &&
              ticket.seq == 0U);
    }
    const std::array report{FieldWrite{KeyId::kMqttInterval, "17"}};
    CHECK(fw::isOk(commit(report, Caller::kWeb)));
    CHECK(context.storage.cfgRev() == baseRev + 1U);
    CHECK(context.storage.peekCfgEvent(event) && !event.hasApplied &&
          event.group == settings::CfgGroup::kReport && event.src == Caller::kWeb);
    context.storage.ackCfgEvent(event.seq);
    CHECK(context.data.mqttConfig.read().interval == 17U);
    fw::CommandResult commandResult{};
    fw::Command netCmd{.verb = verb(StorageVerb::kSetNetApn), .argLen = 1U};
    netCmd.args[0] = 'x';
    context.storage.onCommand(netCmd, commandResult);
    CHECK(commandResult.status == fw::Result::kBusy);
    MqttPatch patch{};
    patch.token = 77U;
    patch.mask = 2U;
    patch.value.host[0] = 'b';
    context.data.mqttPatch.write(patch);
    context.data.ntripToken.store(patch.token);
    fw::Command mqttCmd{.verb = verb(StorageVerb::kSetMqttGroup), .argLen = sizeof(patch.token)};
    std::memcpy(mqttCmd.args.data(), &patch.token, sizeof(patch.token));
    context.storage.onCommand(mqttCmd, commandResult);
    CHECK(commandResult.status == fw::Result::kBusy);
    context.data.ntripToken.store(0U);
    context.data.mqttPatch.write({});
    CHECK(ca::erase(ca::Target::kMqtt) == ca::Result::kBusy);
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kMqtt, 3U, s_clock) == ca::Result::kBusy);
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kNtrip, 3U, s_clock) == ca::Result::kOk);
    ca::cancel(ca::Owner::kPhone);
    CHECK(ca::erase(ca::Target::kNtrip) != ca::Result::kBusy);

    // 正式提交：新记录生效，report 并发改动合并保留，候选清除，cfg_rev 仅 +1。
    mqtt::BearerWork applied{};
    applied.generation = staged.outcome.generation;
    applied.apply = true;
    settle(applied);
    CHECK(applied.ok && applied.reason == mqtt::CfgApplyReason::kNone);
    CHECK(!mqttCandidatePresent());
    mqtt::Config candidateAfter{};
    uint32_t generationAfter = 0U;
    bool netAfter = false;
    bool mqttAfter = false;
    CHECK(!port.bearerConfig(port.ctx, generationAfter, candidateAfter, netAfter, mqttAfter));
    CHECK(!mqtt::staged::anyBusy());
    const auto committedMqtt = context.data.mqttConfig.read();
    const auto committedApn = context.data.apnConfig.read();
    CHECK(std::string_view{committedMqtt.host.data()} == "new.broker" &&
          committedMqtt.port == 1884U && committedMqtt.interval == 17U &&
          std::string_view{committedMqtt.clientId.data()} == "newclient" &&
          std::string_view{committedApn.apn.data()} == "new.apn" && committedApn.auth == 2U);
    CHECK(context.storage.cfgRev() == baseRev + 2U);
    CHECK(context.storage.peekCfgEvent(event) && event.hasApplied && event.applied &&
          event.group == settings::CfgGroup::kBearer && event.src == Caller::kMqtt &&
          event.cfgRev == baseRev + 2U && event.reason == mqtt::CfgApplyReason::kNone);
    context.storage.ackCfgEvent(event.seq);

    // 回滚：清除候选、正式记录与 cfg_rev 不变、上报失败原因。
    const uint32_t rollbackRev = context.storage.cfgRev();
    const std::array rollbackFields{FieldWrite{KeyId::kMqttHost, "rollback.broker"}};
    mqtt::CfgWork rolling{};
    fill(rolling, rollbackFields);
    postCfg(rolling);
    CHECK(rolling.outcome.code == 0U && rolling.outcome.staged);
    CHECK(mqttCandidatePresent() && mqtt::staged::busy(mqtt::StagedKind::kBearer));
    // 迟到或错代次结算不得清除当前候选或改动正式记录。
    mqtt::BearerWork stale{};
    stale.generation = rolling.outcome.generation + 1U;
    stale.apply = true;
    settle(stale);
    CHECK(!stale.ok && stale.reason == mqtt::CfgApplyReason::kAborted);
    CHECK(mqttCandidatePresent() && mqtt::staged::busy(mqtt::StagedKind::kBearer));
    CHECK(context.storage.cfgRev() == rollbackRev);
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "new.broker");
    mqtt::BearerWork rejected{};
    rejected.generation = rolling.outcome.generation;
    rejected.reason = mqtt::CfgApplyReason::kTls;
    settle(rejected);
    CHECK(rejected.ok && rejected.reason == mqtt::CfgApplyReason::kTls);
    CHECK(!mqtt::staged::anyBusy() && !mqttCandidatePresent());
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "new.broker");
    CHECK(context.storage.cfgRev() == rollbackRev);
    CHECK(context.storage.peekCfgEvent(event) && event.hasApplied && !event.applied &&
          event.group == settings::CfgGroup::kBearer && event.src == Caller::kMqtt &&
          event.reason == mqtt::CfgApplyReason::kTls && event.cfgRev == rollbackRev);
    context.storage.ackCfgEvent(event.seq);

    // 仅 mqtt.* 变化：只写 mqtt 候选，netChanged=false（试连不重做 PDP）。
    const std::array mqttOnlyFields{FieldWrite{KeyId::kMqttHost, "mqttonly.broker"}};
    mqtt::CfgWork mqttOnly{};
    fill(mqttOnly, mqttOnlyFields);
    postCfg(mqttOnly);
    CHECK(mqttOnly.outcome.code == 0U && mqttOnly.outcome.staged);
    uint32_t mqttOnlyGeneration = 0U;
    mqtt::Config mqttOnlyCandidate{};
    bool mqttOnlyNet = true;
    bool mqttOnlyMqtt = false;
    CHECK(port.bearerConfig(port.ctx, mqttOnlyGeneration, mqttOnlyCandidate, mqttOnlyNet,
                            mqttOnlyMqtt));
    CHECK(mqttOnlyGeneration == mqttOnly.outcome.generation && !mqttOnlyNet && mqttOnlyMqtt);
    net_store::Config noNetCandidate{};
    CHECK(!net_store::loadCandidate(noNetCandidate));
    CHECK(mqttCandidatePresent());
    mqtt::BearerWork mqttOnlyRejected{};
    mqttOnlyRejected.generation = mqttOnly.outcome.generation;
    mqttOnlyRejected.reason = mqtt::CfgApplyReason::kAborted;
    settle(mqttOnlyRejected);
    CHECK(!mqtt::staged::anyBusy() && !mqttCandidatePresent());
    drainEvents();

    // 正式写失败：MQTT 正式记录写失败时回滚已写 Net 记录，清除候选并报 storage。
    const auto savedMqtt = context.data.mqttConfig.read();
    const auto savedApn = context.data.apnConfig.read();
    const uint32_t failRev = context.storage.cfgRev();
    const std::array failFields{FieldWrite{KeyId::kNetApn, "fail.apn"},
                                FieldWrite{KeyId::kMqttHost, "fail.broker"},
                                FieldWrite{KeyId::kMqttPort, "1885"}};
    mqtt::CfgWork failing{};
    fill(failing, failFields);
    postCfg(failing);
    CHECK(failing.outcome.code == 0U && failing.outcome.staged);
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    mqtt::BearerWork failed{};
    failed.generation = failing.outcome.generation;
    failed.apply = true;
    settle(failed);
    nvs_shim_clear_key_fail();
    CHECK(!failed.ok && failed.reason == mqtt::CfgApplyReason::kStorage);
    CHECK(!mqtt::staged::anyBusy() && !mqttCandidatePresent());
    CHECK(context.data.mqttConfig.read() == savedMqtt);
    const auto restoredFailApn = context.data.apnConfig.read();
    CHECK(restoredFailApn.apn == savedApn.apn && restoredFailApn.user == savedApn.user &&
          restoredFailApn.pass == savedApn.pass && restoredFailApn.auth == savedApn.auth &&
          restoredFailApn.configured == savedApn.configured);
    CHECK(context.storage.cfgRev() == failRev);
    CHECK(context.storage.peekCfgEvent(event) && event.hasApplied && !event.applied &&
          event.reason == mqtt::CfgApplyReason::kStorage && event.cfgRev == failRev);
    context.storage.ackCfgEvent(event.seq);
    net_store::Config persistedNet{};
    CHECK(!net_store::loadCandidate(persistedNet));
    CHECK(net_store::load().apn.apn == savedApn.apn);

    // 掉电：暂存后重启只加载旧正式记录并清除候选。
    const uint32_t lossStageRev = context.storage.cfgRev();
    const std::array lossStageFields{FieldWrite{KeyId::kMqttHost, "powerloss.stage"}};
    mqtt::CfgWork lossStaged{};
    fill(lossStaged, lossStageFields);
    postCfg(lossStaged);
    CHECK(lossStaged.outcome.staged && mqttCandidatePresent());
    reboot();
    CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "new.broker");
    CHECK(context.storage.cfgRev() == lossStageRev);

    // 掉电：提交后重启加载新正式记录且 cfg_rev 保持。
    const std::array lossCommitFields{FieldWrite{KeyId::kNetApn, "powerloss.apn"},
                                      FieldWrite{KeyId::kMqttHost, "powerloss.commit"},
                                      FieldWrite{KeyId::kMqttPort, "1886"}};
    mqtt::CfgWork lossCommitted{};
    fill(lossCommitted, lossCommitFields);
    postCfg(lossCommitted);
    CHECK(lossCommitted.outcome.staged);
    mqtt::BearerWork lossApply{};
    lossApply.generation = lossCommitted.outcome.generation;
    lossApply.apply = true;
    settle(lossApply);
    CHECK(lossApply.ok && lossApply.reason == mqtt::CfgApplyReason::kNone);
    const uint32_t committedRev = context.storage.cfgRev();
    drainEvents();
    reboot();
    CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
    const auto restored = context.data.mqttConfig.read();
    const auto restoredApn = context.data.apnConfig.read();
    CHECK(std::string_view{restored.host.data()} == "powerloss.commit" && restored.port == 1886U);
    CHECK(std::string_view{restoredApn.apn.data()} == "powerloss.apn");
    CHECK(context.storage.cfgRev() == committedRev);

    // #1：双写正式记录中途掉电（net/apn_v3 已写新值、mqtt/cfg 未写新值且保留提交标记）→ 重启前滚为完整新对。
    const std::array midLossFields{FieldWrite{KeyId::kNetApn, "midloss.apn"},
                                   FieldWrite{KeyId::kMqttHost, "midloss.broker"},
                                   FieldWrite{KeyId::kMqttPort, "1887"}};
    mqtt::CfgWork midLoss{};
    fill(midLoss, midLossFields);
    postCfg(midLoss);
    CHECK(midLoss.outcome.staged && mqttCandidatePresent());
    // 第 1 次 apn_v3 写入成功、mqtt/cfg 失败、第 2 次 apn_v3 回滚也失败，模拟双写窗口掉电留下提交标记与候选。
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    nvs_shim_add_key_fail("apn_v3", ESP_FAIL, 1U);
    mqtt::BearerWork midApply{};
    midApply.generation = midLoss.outcome.generation;
    midApply.apply = true;
    settle(midApply);
    nvs_shim_clear_key_fail();
    CHECK(!midApply.ok && midApply.reason == mqtt::CfgApplyReason::kStorage);
    CHECK(!mqtt::staged::anyBusy() && mqttCandidatePresent());
    CHECK(std::string_view{net_store::load().apn.apn.data()} == "midloss.apn");
    reboot();
    CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
    const auto rolledMqtt = context.data.mqttConfig.read();
    const auto rolledApn = context.data.apnConfig.read();
    CHECK(std::string_view{rolledApn.apn.data()} == "midloss.apn" &&
          std::string_view{rolledMqtt.host.data()} == "midloss.broker" && rolledMqtt.port == 1887U);
    CHECK(context.storage.cfgRev() == committedRev + 1U);

    // #1a：双写失败且回滚也失败留下提交标记后，后续本地 bearer 写须先清旧标记（擦除失败则拒绝写入），
    //      写入成功后重启不得用旧候选覆盖新配置。
    const std::array staleFields{FieldWrite{KeyId::kNetApn, "stale.apn"},
                                 FieldWrite{KeyId::kMqttHost, "stale.broker"},
                                 FieldWrite{KeyId::kMqttPort, "1888"}};
    mqtt::CfgWork staleLoss{};
    fill(staleLoss, staleFields);
    postCfg(staleLoss);
    CHECK(staleLoss.outcome.staged && mqttCandidatePresent());
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    nvs_shim_add_key_fail("apn_v3", ESP_FAIL, 1U);
    mqtt::BearerWork staleApply{};
    staleApply.generation = staleLoss.outcome.generation;
    staleApply.apply = true;
    settle(staleApply);
    nvs_shim_clear_key_fail();
    CHECK(!staleApply.ok && staleApply.reason == mqtt::CfgApplyReason::kStorage);
    CHECK(!mqtt::staged::anyBusy() && mqttCandidatePresent());
    const std::array afterFailMqtt{FieldWrite{KeyId::kMqttHost, "after.fail.broker"}};
    nvs_shim_add_key_fail("cfg_cmt", ESP_FAIL, 0U);
    CHECK(commit(afterFailMqtt, Caller::kWeb) == fw::Result::kIoError);
    nvs_shim_clear_key_fail();
    CHECK(fw::isOk(commit(afterFailMqtt, Caller::kWeb)));
    const uint32_t afterFailRev = context.storage.cfgRev();
    reboot();
    CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "after.fail.broker");
    CHECK(context.storage.cfgRev() == afterFailRev);

    // #1b：正式记录与 cfg_rev 均已写入、标记尚未擦除时掉电，重启前滚不得再次 cfg_rev+1；
    //      同时兼容旧版 8 B（v1）提交标记。
    const auto curApn = context.data.apnConfig.read();
    const auto curNet = context.data.netConfig.read();
    CHECK(net_store::saveCandidate({.apn = curApn, .enable = curNet.enable}) == ESP_OK);
    CHECK(store::writeBlob(store::kMqttCandidateKey, [&]() {
              std::array<uint8_t, store::kMqttRecordKey.maxSize> raw{};
              size_t len = 0U;
              CHECK(store::readBlob(store::kMqttRecordKey, raw, len) == ESP_OK &&
                    len == raw.size());
              return raw;
          }()) == ESP_OK);
    const store::BearerCommitMarker postRevMarker{.flags = store::BearerCommitMarker::kNetFlag |
                                                           store::BearerCommitMarker::kMqttFlag,
                                                  .generation = 42U,
                                                  .targetRev = afterFailRev};
    const auto postRevRaw =
        std::bit_cast<std::array<uint8_t, sizeof(postRevMarker)>>(postRevMarker);
    CHECK(store::writeBlob(store::kBearerCommitKey, postRevRaw) == ESP_OK);
    reboot();
    CHECK(!mqttCandidatePresent() && context.storage.cfgRev() == afterFailRev);
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "after.fail.broker");
    // 旧版 8 B v1 标记：正式记录已与候选一致时不重复递增 cfg_rev。
    CHECK(net_store::saveCandidate({.apn = curApn, .enable = curNet.enable}) == ESP_OK);
    CHECK(store::writeBlob(store::kMqttCandidateKey, [&]() {
              std::array<uint8_t, store::kMqttRecordKey.maxSize> raw{};
              size_t len = 0U;
              CHECK(store::readBlob(store::kMqttRecordKey, raw, len) == ESP_OK &&
                    len == raw.size());
              return raw;
          }()) == ESP_OK);
    const std::array<uint8_t, store::BearerCommitMarker::kV1Bytes> v1Raw{
        store::BearerCommitMarker::kVersionV1,
        store::BearerCommitMarker::kNetFlag | store::BearerCommitMarker::kMqttFlag,
        0U,
        0U,
        43U,
        0U,
        0U,
        0U};
    CHECK(store::writeBlob(store::kBearerCommitKey, v1Raw) == ESP_OK);
    reboot();
    CHECK(!mqttCandidatePresent() && context.storage.cfgRev() == afterFailRev);
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "after.fail.broker");

    // #2：kLink 提交时二次校验 TLS 组合约束（绕过 kNet 预检直接投递不带 host+port 的 TLS 切换）。
    const bool curMqttTls = context.data.mqttConfig.read().tls;
    const std::array badBearerTls{FieldWrite{KeyId::kMqttTls, curMqttTls ? "0" : "1"}};
    mqtt::CfgWork badBearerWork{};
    fill(badBearerWork, badBearerTls);
    postCfg(badBearerWork);
    CHECK(badBearerWork.outcome.code == mqtt::kCfgCodeBadRequest && !mqtt::staged::anyBusy());
    const bool curNtripTls = context.data.ntripConfig.read().tls;
    const std::array badNtripTls{FieldWrite{settings::kNtripTls, curNtripTls ? "0" : "1"}};
    mqtt::CfgWork badNtripWork{};
    fill(badNtripWork, badNtripTls);
    postCfg(badNtripWork);
    CHECK(badNtripWork.outcome.code == mqtt::kCfgCodeBadRequest);

    // #3：MQTT CA 写/删互斥声明持有期间，bearer 暂存必须原子返回 BUSY(5) 且不阻塞。
    CHECK(mqtt::staged::tryClaimCaMutate());
    CHECK(ca::erase(ca::Target::kMqtt) == ca::Result::kBusy);
    const std::array blockedByCaFields{FieldWrite{KeyId::kMqttHost, "blocked.by.ca"}};
    mqtt::CfgWork blockedByCa{};
    fill(blockedByCa, blockedByCaFields);
    postCfg(blockedByCa);
    CHECK(blockedByCa.outcome.code == mqtt::kCfgCodeBusy);
    mqtt::staged::releaseCaMutate();
    CHECK(!mqtt::staged::anyBusy());

    // MQTT CA 试连门控：承载组写入与 MQTT CA 写均 BUSY，其他组和 NTRIP CA 不受影响。
    drainEvents();
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kMqtt, 3U, s_clock) == ca::Result::kOk);
    const std::array<uint8_t, 3U> fakePem{'A', 'A', 'A'};
    CHECK(ca::append(ca::Owner::kPhone, 0U, fakePem, s_clock) == ca::Result::kOk);
    CHECK(ca::seal(ca::Owner::kPhone, s_clock) == ca::Result::kOk);
    mqtt::staged::activate(mqtt::StagedKind::kMqttCa, 55U);
    settings::Ticket busyTicket{};
    const std::array blocked{FieldWrite{KeyId::kMqttHost, "blocked"}};
    CHECK(context.settings.setNetGroup(blocked, Caller::kWeb, busyTicket) == Error::kBusy);
    const std::array otherGroup{FieldWrite{settings::kNetLostThreshold, "60"}};
    CHECK(fw::isOk(commit(otherGroup, Caller::kWeb)));
    ca::Info info{};
    CHECK(ca::finish(ca::time(), {}, nullptr, info) == ca::Result::kBusy);
    CHECK(ca::erase(ca::Target::kMqtt) == ca::Result::kBusy);
    CHECK(ca::erase(ca::Target::kNtrip) != ca::Result::kBusy);
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kMqtt, 3U, s_clock) == ca::Result::kBusy);
    mqtt::staged::reset();
    CHECK(ca::begin(ca::Owner::kPhone, ca::Target::kMqtt, 3U, s_clock) == ca::Result::kOk);
    ca::cancel(ca::Owner::kPhone);
    CHECK(!mqtt::staged::anyBusy());
}

/** @brief 遍历承载组双写、BootGuard 写键的全部 NVS 断电切点（0..N）并注入瞬态读错。 */
void nvsPowerLossFuzzer()
{
    using namespace app;
    using settings::Caller;
    using settings::Error;
    using settings::FieldWrite;
    using settings::KeyId;
    struct ShimBackend {
        static void snapshot() noexcept
        {
            nvs_shim_snapshot();
        }
        static void restore() noexcept
        {
            nvs_shim_restore();
        }
        static void arm(unsigned cut) noexcept
        {
            nvs_shim_power_loss_arm(cut);
        }
        static void disarm() noexcept
        {
            nvs_shim_power_loss_disarm();
        }
        static bool tripped() noexcept
        {
            return nvs_shim_power_loss_tripped();
        }
    };

    auto &context = appContext();
    context.data.init();
    context.radioMode = RadioMode::kWifiConfig;
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    context.bootConfig.safeDefaults = false;
    CHECK(fw::isOk(context.storage.init()));

    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig execCfg{.name = "nvs_fuzz_test",
                                       .id = id(ExecKind::kLink),
                                       .yieldTicks = 0U,
                                       .wait = &waitExecutorRound,
                                       .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(execCfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    const auto commit = [&](std::span<const FieldWrite> fields, Caller src) {
        settings::Ticket ticket{};
        CHECK(context.settings.setNetGroup(fields, src, ticket) == Error::kOk);
        runExecutorRound(s_linkRound);
        fw::CommandResult result{};
        CHECK(context.settings.poll(ticket, result) == settings::PollState::kDone);
        return result.status;
    };
    const auto drainEvents = [&]() {
        mqtt::CfgEvent event{};
        while (context.storage.peekCfgEvent(event)) {
            context.storage.ackCfgEvent(event.seq);
        }
    };
    const auto mqttCandidatePresent = [&]() {
        std::array<uint8_t, store::kMqttRecordKey.maxSize> raw{};
        size_t len = 0U;
        return store::readBlob(store::kMqttCandidateKey, raw, len) == ESP_OK && len != 0U;
    };
    const auto fill = [](mqtt::CfgWork &work, std::span<const FieldWrite> fields) {
        work.request = {};
        size_t offset = 0U;
        for (size_t i = 0U; i < fields.size(); ++i) {
            const auto text = fields[i].value;
            std::copy(text.begin(), text.end(), work.request.values.begin() + offset);
            work.request.items[i] = {.id = fields[i].id,
                                     .offset = static_cast<uint16_t>(offset),
                                     .len = static_cast<uint8_t>(text.size())};
            offset += text.size();
        }
        work.request.count = static_cast<uint8_t>(fields.size());
        work.request.valueBytes = static_cast<uint16_t>(offset);
    };
    const auto port = mqtt::cfgPort();
    const auto postCfg = [&](mqtt::CfgWork &work) {
        CHECK(port.post(port.ctx, work));
        for (unsigned i = 0U; i < 8U && !work.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(work.done.load(std::memory_order_acquire));
    };
    const auto settle = [&](mqtt::BearerWork &work) {
        CHECK(port.settleBearer(port.ctx, work));
        for (unsigned i = 0U; i < 8U && !work.done.load(std::memory_order_acquire); ++i) {
            runExecutorRound(s_linkRound);
        }
        CHECK(work.done.load(std::memory_order_acquire));
    };
    const auto reboot = [&]() {
        drainEvents();
        ModuleTestAccess::resetStorageForReboot();
        CHECK(fw::isOk(context.storage.init()));
    };

    // 1. 建立初始正式承载配置。
    const std::array oldMqtt{
        FieldWrite{KeyId::kMqttEnable, "1"}, FieldWrite{KeyId::kMqttHost, "fuzz.old.broker"},
        FieldWrite{KeyId::kMqttPort, "1883"}, FieldWrite{KeyId::kMqttTls, "0"}};
    CHECK(fw::isOk(commit(oldMqtt, Caller::kWeb)));
    const std::array oldNet{FieldWrite{KeyId::kNetApn, "fuzz.old.apn"},
                            FieldWrite{KeyId::kNetAuth, "1"}};
    CHECK(fw::isOk(commit(oldNet, Caller::kConsole)));
    drainEvents();
    const uint32_t baseRev = context.storage.cfgRev();

    const std::array newBearer{
        FieldWrite{KeyId::kNetApn, "fuzz.new.apn"}, FieldWrite{KeyId::kNetAuth, "2"},
        FieldWrite{KeyId::kMqttHost, "fuzz.new.broker"}, FieldWrite{KeyId::kMqttPort, "1889"}};

    // 2. 暂存阶段全切点遍历（0..N）：任意切点断电重启都必须恢复为完整旧配置且无残留候选。
    const unsigned stageTotal = test_fuzzer::traversePowerLossCuts(
        ShimBackend{}, 64U, [&]() { reboot(); },
        [&](unsigned) {
            mqtt::CfgWork staged{};
            fill(staged, newBearer);
            postCfg(staged);
        },
        [&](unsigned, bool) {
            reboot();
            CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
            CHECK(std::string_view{context.data.apnConfig.read().apn.data()} == "fuzz.old.apn");
            CHECK(std::string_view{context.data.mqttConfig.read().host.data()} ==
                  "fuzz.old.broker");
            CHECK(context.data.mqttConfig.read().port == 1883U);
            CHECK(context.storage.cfgRev() == baseRev);
        });
    CHECK(stageTotal >= 2U);

    // 3. 双写提交阶段全切点遍历（0..N）：cfg_cmt + apn_v3 + mqtt/cfg + cfg_rev + 清理候选/标记。
    //    任意切点断电重启后必须是“全旧且 rev=baseRev”或“全新且 rev=baseRev+1”，绝无撕裂或重复递增。
    bool sawOld = false;
    bool sawNew = false;
    uint32_t stagedGeneration = 0U;
    const unsigned commitTotal = test_fuzzer::traversePowerLossCuts(
        ShimBackend{}, 64U,
        [&]() {
            reboot();
            mqtt::CfgWork staged{};
            fill(staged, newBearer);
            postCfg(staged);
            CHECK(staged.outcome.staged && mqttCandidatePresent());
            stagedGeneration = staged.outcome.generation;
        },
        [&](unsigned) {
            mqtt::BearerWork apply{};
            apply.generation = stagedGeneration;
            apply.apply = true;
            settle(apply);
        },
        [&](unsigned, bool tripped) {
            reboot();
            CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
            const auto curApn = context.data.apnConfig.read();
            const auto curMqtt = context.data.mqttConfig.read();
            const uint32_t curRev = context.storage.cfgRev();
            const bool isOld = std::string_view{curApn.apn.data()} == "fuzz.old.apn" &&
                               std::string_view{curMqtt.host.data()} == "fuzz.old.broker" &&
                               curMqtt.port == 1883U && curRev == baseRev;
            const bool isNew = std::string_view{curApn.apn.data()} == "fuzz.new.apn" &&
                               std::string_view{curMqtt.host.data()} == "fuzz.new.broker" &&
                               curMqtt.port == 1889U && curRev == baseRev + 1U;
            CHECK(isOld || isNew);
            sawOld = sawOld || isOld;
            sawNew = sawNew || isNew;
            if (!tripped) {
                CHECK(isNew);
            }
        });
    CHECK(commitTotal >= 6U && sawOld && sawNew);

    // 4. 瞬态读错注入：重启读取全部失败时不得覆写或擦除已提交配置，读恢复后完整还原。
    const uint32_t committedRev = context.storage.cfgRev();
    CHECK(committedRev == baseRev + 1U);
    nvs_shim_reset_mutations();
    nvs_shim_set_read_fail(ESP_FAIL);
    reboot();
    nvs_shim_set_read_fail(ESP_OK);
    CHECK(nvs_shim_mutations() == 0U);
    reboot();
    CHECK(std::string_view{context.data.apnConfig.read().apn.data()} == "fuzz.new.apn");
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "fuzz.new.broker");
    CHECK(context.data.mqttConfig.read().port == 1889U);
    CHECK(context.storage.cfgRev() == committedRev);

    // 4b. 中途断电留下提交标记与候选后，若重启读标记遇到瞬态 I/O 错误，不得误删现场；
    //     下一次读恢复重启仍须前滚为完整新对且 cfg_rev 仅递增一次。
    const std::array readErrBearer{FieldWrite{KeyId::kNetApn, "readerr.apn"},
                                   FieldWrite{KeyId::kMqttHost, "readerr.broker"},
                                   FieldWrite{KeyId::kMqttPort, "1890"}};
    mqtt::CfgWork readErrStaged{};
    fill(readErrStaged, readErrBearer);
    postCfg(readErrStaged);
    CHECK(readErrStaged.outcome.staged && mqttCandidatePresent());
    // 模拟双写中途断电：写完 cfg_cmt 与 apn_v3 后断电。
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    nvs_shim_add_key_fail("apn_v3", ESP_FAIL, 1U);
    mqtt::BearerWork readErrApply{};
    readErrApply.generation = readErrStaged.outcome.generation;
    readErrApply.apply = true;
    settle(readErrApply);
    nvs_shim_clear_key_fail();
    CHECK(!readErrApply.ok && mqttCandidatePresent());
    // 首次重启读 cfg_cmt 遇瞬态读错：必须保留 cfg_cmt 与候选，零删除。
    nvs_shim_reset_mutations();
    nvs_shim_add_read_key_fail("cfg_cmt", ESP_FAIL, 0U);
    reboot();
    nvs_shim_clear_read_key_fail();
    CHECK(nvs_shim_mutations() == 0U && mqttCandidatePresent());
    // 第二次重启读 net/cfg_new（第 0 次命中 cfg_new）遇瞬态读错：同样必须保留现场，零删除。
    nvs_shim_reset_mutations();
    nvs_shim_add_read_key_fail("cfg_new", ESP_FAIL, 0U);
    reboot();
    nvs_shim_clear_read_key_fail();
    CHECK(nvs_shim_mutations() == 0U && mqttCandidatePresent());
    // 第三次重启读 mqtt/cfg_new（第 1 次命中 cfg_new）遇瞬态读错：同样必须保留现场，零删除。
    nvs_shim_reset_mutations();
    nvs_shim_add_read_key_fail("cfg_new", ESP_FAIL, 1U);
    reboot();
    nvs_shim_clear_read_key_fail();
    CHECK(nvs_shim_mutations() == 0U && mqttCandidatePresent());
    // 再次正常重启：前滚成功，落盘完整新对且 cfg_rev 仅 +1。
    reboot();
    CHECK(!mqttCandidatePresent() && !mqtt::staged::anyBusy());
    CHECK(std::string_view{context.data.apnConfig.read().apn.data()} == "readerr.apn");
    CHECK(std::string_view{context.data.mqttConfig.read().host.data()} == "readerr.broker");
    CHECK(context.data.mqttConfig.read().port == 1890U);
    CHECK(context.storage.cfgRev() == committedRev + 1U);

    // 5. BootGuard 两键写切点遍历（boot/state 与 boot/fails）及瞬态读错保护。
    const auto seedBoot = [](uint8_t fails, uint8_t flags) {
        nvs_handle_t h = 0U;
        CHECK(nvs_open("boot", NVS_READWRITE, &h) == ESP_OK);
        CHECK(nvs_set_u8(h, "fails", fails) == ESP_OK);
        CHECK(nvs_set_u8(h, "state", flags) == ESP_OK);
        CHECK(nvs_commit(h) == ESP_OK);
        nvs_close(h);
    };
    const auto readBoot = [](uint8_t &fails, uint8_t &flags) {
        nvs_handle_t h = 0U;
        CHECK(nvs_open("boot", NVS_READONLY, &h) == ESP_OK);
        CHECK(nvs_get_u8(h, "fails", &fails) == ESP_OK);
        CHECK(nvs_get_u8(h, "state", &flags) == ESP_OK);
        nvs_close(h);
    };

    // 5a. 连续 2 次不稳定启动后再次冷启动：任意切点不得误置 stable 位或丢失失败计数。
    seedBoot(2U, 0U);
    const unsigned guardCuts = test_fuzzer::traversePowerLossCuts(
        ShimBackend{}, 32U, [&](unsigned) { loadEarlyConfig(context, ESP_OK); },
        [&](unsigned, bool tripped) {
            uint8_t fails = 0U;
            uint8_t flags = 0U;
            readBoot(fails, flags);
            CHECK((flags & 1U) == 0U);
            CHECK(fails == 2U || fails == 3U);
            if (!tripped) {
                CHECK(fails == 3U);
            }
        });
    CHECK(guardCuts >= 2U);

    // 5b. 上次已稳定启动（fails=1, stable=1）后再次冷启动：先清 stable 再写 fails，绝不出现“新计数+旧稳定”。
    seedBoot(1U, 1U);
    const unsigned clearStableCuts = test_fuzzer::traversePowerLossCuts(
        ShimBackend{}, 32U, [&](unsigned) { loadEarlyConfig(context, ESP_OK); },
        [&](unsigned, bool tripped) {
            uint8_t fails = 0U;
            uint8_t flags = 0U;
            readBoot(fails, flags);
            CHECK(fails == 1U);
            CHECK(flags == 0U || flags == 1U);
            if (!tripped) {
                CHECK(flags == 0U);
            }
        });
    CHECK(clearStableCuts >= 2U);

    // 5c. 稳定达标写回（pollBootStable）：任意切点保留计数，最终置 stable=1。
    seedBoot(2U, 0U);
    const unsigned markStableTotal = test_fuzzer::traversePowerLossCuts(
        ShimBackend{}, 32U,
        [&]() {
            loadEarlyConfig(context, ESP_OK);
            context.bootPhase.store(BootPhase::kRunning, std::memory_order_release);
            pollBootStable(1000U);
        },
        [&](unsigned) { pollBootStable(31000U); },
        [&](unsigned, bool tripped) {
            uint8_t fails = 0U;
            uint8_t flags = 0U;
            readBoot(fails, flags);
            CHECK(fails == 3U && (flags == 0U || flags == 1U));
            if (!tripped) {
                CHECK(flags == 1U);
            }
        });
    CHECK(markStableTotal >= 2U);

    // 5d. BootGuard 遇瞬态读错时安全回退，不误入恢复模式。
    nvs_shim_set_read_fail(ESP_FAIL);
    loadEarlyConfig(context, ESP_OK);
    nvs_shim_set_read_fail(ESP_OK);
    CHECK(!context.recoveryMode && !context.bootConfig.safeDefaults);
}

/** @brief 用生产启动代码验证覆盖试运行、故障回退和 NVS 写入中断。 */
void pinProvision()
{
    using namespace app;
    using namespace board::pins;
    auto &context = appContext();
    const auto *defaults = board::byId(board::BoardId::kP2V141);
    CHECK(defaults != nullptr && board::byRevision(defaults, "not-registered") == defaults);
    const auto boot = [&](bool firstConfig = false,
                          board::BootMode mode = board::BootMode::kNormal) {
        context.boardProfile = defaults;
        context.firstConfig = firstConfig;
        context.bootMode = mode;
        loadEarlyConfig(context, ESP_OK);
    };
    const auto seedBoot = [](uint8_t fails) {
        nvs_handle_t handle{};
        CHECK(nvs_store_open_cfg("boot", NVS_READWRITE, &handle) == ESP_OK);
        CHECK(nvs_set_u8(handle, "state", 0U) == ESP_OK);
        CHECK(nvs_set_u8(handle, "fails", fails) == ESP_OK);
        CHECK(nvs_commit(handle) == ESP_OK);
        nvs_close(handle);
    };
    Items first{};
    CHECK(parse("12=19", first).error == Error::kNone);
    Items second{};
    CHECK(parse("12=14", second).error == Error::kNone);
    const Record pending{.items = first, .state = State::kPending};
    const Record next{.items = second, .state = State::kPending};
    CHECK(load().state == State::kNone);
    // 从未写过覆盖的已出货 P2：任一存储区不可用时照常启动，不进入配置热点。
    for (const char *unavailable : {NVS_STORE_FACTORY_NAMESPACE, NVS_STORE_BACKUP_NAMESPACE}) {
        nvs_shim_set_open_fail(unavailable);
        boot();
        CHECK(!context.firstConfig && !context.pinsApplied);
        CHECK(context.pinBootState == State::kNone);
        CHECK(board::current().led.gpio == defaults->led.gpio);
        nvs_shim_set_open_fail(nullptr);
    }
    for (const auto old : {Record{}, pending}) {
        if (old.state != State::kNone) {
            CHECK(save(old));
        }
        nvs_shim_snapshot();
        bool completed = false;
        for (unsigned cut = 0U; cut < 16U; ++cut) {
            nvs_shim_restore();
            nvs_shim_power_loss_arm(cut);
            const bool success = save(next);
            const bool tripped = nvs_shim_power_loss_tripped();
            nvs_shim_power_loss_disarm();
            CHECK(load() == old || load() == next);
            if (!tripped) {
                CHECK(success && load() == next);
                completed = true;
                break;
            }
        }
        CHECK(completed);
    }
    CHECK(save(pending));
    const auto corrupt = [](const char *ns, bool backup) {
        nvs_handle_t handle{};
        CHECK((backup ? nvs_open(ns, NVS_READWRITE, &handle)
                      : nvs_store_open_cfg(ns, NVS_READWRITE, &handle)) == ESP_OK);
        const std::array<uint8_t, kRecordMax> bad{};
        CHECK(nvs_set_blob(handle, "pins", bad.data(), bad.size()) == ESP_OK);
        CHECK(nvs_commit(handle) == ESP_OK);
        nvs_close(handle);
    };
    // 写过覆盖时，主存储区不可用仍须从备份取回，不得按默认引脚启动。
    nvs_shim_set_open_fail(NVS_STORE_FACTORY_NAMESPACE);
    CHECK(load() == pending);
    nvs_shim_set_open_fail(nullptr);
    corrupt(NVS_STORE_FACTORY_NAMESPACE, false);
    CHECK(load() == pending);
    corrupt(NVS_STORE_BACKUP_NAMESPACE, true);
    CHECK(load().state == State::kInvalid);
    boot();
    CHECK(!context.pinsApplied && context.firstConfig && context.pinBootState == State::kInvalid);
    CHECK(board::current().led.gpio == -1 &&
          board::current().powerHold.kind == defaults->powerHold.kind);

    CHECK(save(pending));
    seedBoot(0U);
    boot(true);
    CHECK(!context.pinsApplied && load() == pending && board::current().led.gpio == -1);
    for (unsigned i = 0U; i < boot_guard::kRecoveryThreshold; ++i) {
        boot(true);
        CHECK(context.firstConfig && context.bootConfig.previousFailures == 0U);
        CHECK(!context.recoveryMode && load() == pending);
    }
    boot(false, board::BootMode::kChargeStandby);
    CHECK(!context.pinsApplied && load() == pending);
    seedBoot(0U);
    boot();
    CHECK(context.pinsApplied && board::current().led.gpio == 19 && load().attempts == 1U);
    CHECK(context.pinDefaults->led.gpio == 23);
    CHECK(set(defaults, next.items, false).error == Error::kNone);
    CHECK(board::current().led.gpio == 19 && load() == next);
    context.bootPhase.store(BootPhase::kRunning, std::memory_order_release);
    pollBootStable(1000U);
    pollBootStable(31000U);
    CHECK(load() == next); // 本次启动不能确认后来写入的记录。
    boot();
    pollBootStable(1000U);
    pollBootStable(31000U);
    CHECK(load().state == State::kActive && board::current().led.gpio == 14);

    seedBoot(boot_guard::kSwitchThreshold);
    boot();
    CHECK(load().state == State::kActive && !context.firstConfig && !context.pinsApplied);
    CHECK(context.bootConfig.previousFailures == boot_guard::kSwitchThreshold);
    CHECK(context.bootConfig.safeDefaults);

    CHECK(save(pending));
    seedBoot(0U);
    for (uint8_t i = 0U; i < boot_guard::kSafeThreshold; ++i) {
        boot();
        CHECK(context.pinsApplied && !context.firstConfig && load().state == State::kPending);
    }
    boot();
    CHECK(!context.pinsApplied && context.firstConfig && !context.recoveryMode);
    CHECK(context.bootConfig.previousFailures == boot_guard::kSafeThreshold);
    CHECK(load().state == State::kDisabled && load().items == first);
    boot();
    CHECK(context.firstConfig && context.bootConfig.previousFailures == 0U);
    CHECK(set(defaults, {}, false).error == Error::kNone);
    boot();
    CHECK(!context.firstConfig && !context.pinsApplied && load().state == State::kNone);
    CHECK(board::current().led.gpio == defaults->led.gpio);

    auto overdue = pending;
    overdue.attempts = boot_guard::kSafeThreshold;
    CHECK(save(overdue));
    seedBoot(0U);
    nvs_shim_set_write_fail(ESP_FAIL);
    boot();
    CHECK(context.firstConfig && !context.recoveryMode && !context.pinsApplied);
    CHECK(context.pinBootState == State::kInvalid && load() == overdue);
    boot();
    CHECK(context.firstConfig && context.pinBootState == State::kInvalid && !context.pinsApplied);
    nvs_shim_set_write_fail(ESP_OK);
    boot();
    CHECK(context.firstConfig && context.pinBootState == State::kDisabled && !context.pinsApplied);
    CHECK(load().items == first);
    CHECK(save(overdue));
    nvs_shim_snapshot();
    for (unsigned cut = 0U; cut < 8U; ++cut) {
        nvs_shim_restore();
        nvs_shim_power_loss_arm(cut);
        boot();
        nvs_shim_power_loss_disarm();
        boot();
        CHECK(context.firstConfig && context.pinBootState == State::kDisabled &&
              !context.pinsApplied);
        CHECK(load().items == first);
    }
    CHECK(save(overdue));
    seedBoot(boot_guard::kSwitchThreshold);
    boot();
    CHECK(context.firstConfig && !context.recoveryMode && !context.pinsApplied);
    CHECK(load().state == State::kDisabled);
    boot();
    CHECK(context.bootConfig.previousFailures == 0U);
}

/** @brief 验证断网告警完整记录、损坏回退及安全启动。 @note 主机 NVS 替身。 */
void netLostPersistence()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    context.bootConfig.userNvsReady = true;
    context.bootConfig.safeDefaults = false;
    const auto reboot = [&] {
        ModuleTestAccess::resetStorageForReboot();
        CHECK(fw::isOk(context.storage.init()));
        return context.data.netLostConfig.read();
    };
    const auto defaults = reboot();
    auto speakerCfg = context.data.speakerParams.read();
    CHECK(speakerCfg.volume == 80U && speakerCfg.mute_s == 300U && speakerCfg.delay_s == 10U);
    speakerCfg.delay_s = 61U;
    CHECK(!context.storage.saveSpeaker(speakerCfg));
    speakerCfg.delay_s = 23U;
    CHECK(context.storage.saveSpeaker(speakerCfg));
    static_cast<void>(reboot());
    CHECK(context.data.speakerParams.read().delay_s == 23U);
    std::array<uint8_t, sizeof(store::SpeakerRecord)> broken{};
    CHECK(store::writeBlob(store::kSpeakerKey, broken) == ESP_OK);
    static_cast<void>(reboot());
    CHECK(context.data.speakerParams.read().delay_s == 10U);
    CHECK(defaults.enable && defaults.thresholdS == 300U && !defaults.beep &&
          defaults.monitorMask == 7U);
    CHECK(!context.storage.saveNetLost({true, 9U, false, 1U}));
    CHECK(!context.storage.saveNetLost({true, 3601U, false, 1U}));
    CHECK(!context.storage.saveNetLost({true, 10U, false, 0U}));
    CHECK(!context.storage.saveNetLost({true, 10U, false, 8U}));
    CHECK(context.storage.saveNetLost({false, 3600U, true, 3U}));
    const auto saved = reboot();
    CHECK(!saved.enable && saved.thresholdS == 3600U && saved.beep && saved.monitorMask == 3U);
    context.bootConfig.safeDefaults = true;
    CHECK(reboot().thresholdS == 300U);
    CHECK(!context.storage.saveNetLost({}));
    context.bootConfig.safeDefaults = false;
    CHECK(reboot().thresholdS == 3600U);
    constexpr std::array<uint8_t, 9> kExpected{1, 0, 9, 0, 0, 16, 14, 1, 3};
    auto raw = std::bit_cast<std::array<uint8_t, 9>>(store::NetLostRecord::encode(saved));
    CHECK(raw == kExpected);
    for (size_t i = 0; i < raw.size(); ++i) {
        raw = kExpected;
        raw[i] = i == 5U ? 255U : 254U;
        CHECK(std::bit_cast<store::NetLostRecord>(raw).decode().thresholdS == 300U);
    }
    CHECK(store::writeBlob(store::kNetLostKey, std::span{raw}.first(8U)) == ESP_OK);
    CHECK(reboot().thresholdS == 300U);
}

/** @brief 验证 NTRIP 读取 v2 记录，短记录补默认值，非法记录回默认，写失败不发布快照。 */
void ntripRecordPersistence()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    context.bootConfig.safeDefaults = false;

    // 仅存在旧键 rtk/ntrip_cfg 时不再迁移，保持默认值。
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("rtk", NVS_READWRITE, &nvs) == ESP_OK);
    CHECK(nvs_erase_all(nvs) == ESP_OK);
    core::PhoneNtripConfig legacy{};
    legacy[1U] = 1U;
    std::memcpy(legacy.data() + 8U, "caster.example", 14U);
    std::memcpy(legacy.data() + 76U, "fake", 4U);
    legacy[56U] = 0x35U;
    legacy[57U] = 0x08U;
    CHECK(nvs_set_blob(nvs, "ntrip_cfg", legacy.data(), legacy.size()) == ESP_OK);
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    const cellular::NtripConfig defaults{};
    CHECK(context.data.ntripConfig.read() == defaults);

    nvs_close(nvs);
    CHECK(nvs_store_open_cfg("ntrip", NVS_READWRITE, &nvs) == ESP_OK);

    // 直接驱动执行器消费阶段，验证单次 writeBlob 与写失败不发布快照。
    NtripPatch patch{};
    patch.token = 7U;
    patch.mask = 0xFFU;
    patch.value.enable = true;
    std::memcpy(patch.value.host.data(), "caster.example", 14U);
    patch.value.port = 2201U;
    std::memcpy(patch.value.mount.data(), "RTCM3", 5U);
    std::memcpy(patch.value.user.data(), "u1", 2U);
    std::memcpy(patch.value.pass.data(), "p1", 2U);
    patch.value.ggaIntervalS = 10U;
    patch.value.source = cellular::RtcmSourceMode::kNtrip;
    // 写前对称校验：端口 0 / 间隔越界 / 非法来源 / 无 NUL 结尾一律回 kInvalidArg，不触发写盘。
    fw::CommandResult result{};
    {
        auto invalidPatch = patch;
        invalidPatch.token = 8U;
        invalidPatch.value.port = 0U;
        context.data.ntripPatch.write(invalidPatch);
        context.data.ntripToken.store(invalidPatch.token);
        fw::Command badCmd{.verb = verb(StorageVerb::kSetNtripGroup),
                           .argLen = sizeof(invalidPatch.token)};
        std::memcpy(badCmd.args.data(), &invalidPatch.token, sizeof(invalidPatch.token));
        const auto beforeBad = nvs_shim_blob_writes();
        context.storage.onCommand(badCmd, result);
        CHECK(result.status == fw::Result::kInvalidArg && nvs_shim_blob_writes() == beforeBad);
        CHECK(context.data.ntripConfig.read() == defaults);

        invalidPatch.value.port = 2101U;
        invalidPatch.value.ggaIntervalS = 61U;
        context.data.ntripPatch.write(invalidPatch);
        context.storage.onCommand(badCmd, result);
        CHECK(result.status == fw::Result::kInvalidArg && nvs_shim_blob_writes() == beforeBad);
        CHECK(context.data.ntripConfig.read() == defaults);

        invalidPatch.value.ggaIntervalS = 10U;
        invalidPatch.value.host.fill('a');
        context.data.ntripPatch.write(invalidPatch);
        context.storage.onCommand(badCmd, result);
        CHECK(result.status == fw::Result::kInvalidArg && nvs_shim_blob_writes() == beforeBad);
        CHECK(context.data.ntripConfig.read() == defaults);
    }

    context.data.ntripPatch.write(patch);
    context.data.ntripToken.store(patch.token);
    fw::Command cmd{.verb = verb(StorageVerb::kSetNtripGroup), .argLen = sizeof(patch.token)};
    std::memcpy(cmd.args.data(), &patch.token, sizeof(patch.token));
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    context.storage.onCommand(cmd, result);
    CHECK(result.status == fw::Result::kIoError && context.data.ntripConfig.read() == defaults);
    nvs_shim_clear_key_fail();
    const auto writes = nvs_shim_blob_writes();
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status) && nvs_shim_blob_writes() == writes + 1U);
    const auto cfg = context.data.ntripConfig.read();
    CHECK(cfg.enable && cfg.port == 2201U && std::string_view{cfg.host.data()} == "caster.example");
    CHECK(std::string_view{cfg.mount.data()} == "RTCM3" &&
          std::string_view{cfg.pass.data()} == "p1");

    // 往返重启恢复。
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == cfg);

    // 记录头长度必须与实际长度一致（4 字节头：ver/rsv/u16 len LE）。
    std::array<uint8_t, 236U> raw{};
    size_t rawLen = raw.size();
    CHECK(nvs_get_blob(nvs, "cfg", raw.data(), &rawLen) == ESP_OK && rawLen == raw.size());
    CHECK(nvs_set_blob(nvs, "cfg", raw.data(), raw.size() - 1U) == ESP_OK);
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == defaults);

    auto shortRecord = raw;
    shortRecord[2U] = static_cast<uint8_t>(shortRecord.size() - 1U);
    shortRecord[3U] = 0U;
    CHECK(nvs_set_blob(nvs, "cfg", shortRecord.data(), shortRecord.size() - 1U) == ESP_OK);
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == cfg);

    for (const auto [offset, badByte] : std::array<std::pair<size_t, uint8_t>, 4U>{
             {{230U, 2U}, {231U, 61U}, {232U, 3U}, {67U, 'x'}}}) {
        auto corrupt = raw;
        corrupt[offset] = badByte;
        CHECK(nvs_set_blob(nvs, "cfg", corrupt.data(), corrupt.size()) == ESP_OK);
        ModuleTestAccess::resetStorageForReboot();
        context.data.ntripConfig.write(defaults);
        CHECK(fw::isOk(context.storage.init()));
        CHECK(context.data.ntripConfig.read() == defaults);
    }
    auto zeroPort = raw;
    zeroPort[228U] = 0U;
    zeroPort[229U] = 0U;
    CHECK(nvs_set_blob(nvs, "cfg", zeroPort.data(), zeroPort.size()) == ESP_OK);
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == defaults);
    // TLS 单独修改时，整条记录提交一次，基础字段不变。
    CHECK(nvs_set_blob(nvs, "cfg", raw.data(), raw.size()) == ESP_OK);
    context.data.ntripConfig.write(cfg);
    NtripPatch tlsPatch{.token = patch.token, .mask = kNtripTlsPatch};
    tlsPatch.value.tls = true;
    context.data.ntripPatch.write(tlsPatch);
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    context.storage.onCommand(cmd, result);
    CHECK(result.status == fw::Result::kIoError && !context.data.ntripConfig.read().tls);
    nvs_shim_clear_key_fail();
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status) && context.data.ntripConfig.read().tls);
    std::array<uint8_t, 236U> actual{};
    size_t actualLen = actual.size();
    auto expectedTls = raw;
    expectedTls[233U] = 1U;
    CHECK(nvs_get_blob(nvs, "cfg", actual.data(), &actualLen) == ESP_OK && actual == expectedTls);

    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    auto tlsCfg = cfg;
    tlsCfg.tls = true;
    CHECK(context.data.ntripConfig.read() == tlsCfg);

    tlsPatch.value.tls = false;
    context.data.ntripPatch.write(tlsPatch);
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status) && context.data.ntripConfig.read() == cfg);
    actualLen = actual.size();
    CHECK(nvs_get_blob(nvs, "cfg", actual.data(), &actualLen) == ESP_OK && actual == raw);

    CHECK(raw.front() == 3U);
    std::array<uint8_t, 140U> old{2U, 0U, 140U};
    std::copy_n(raw.begin() + 4, 113, old.begin() + 4);
    std::copy_n(raw.begin() + 164, 17, old.begin() + 117);
    std::copy_n(raw.begin() + 228, 5, old.begin() + 134);
    old.back() = 1U;
    CHECK(nvs_set_blob(nvs, "cfg", old.data(), old.size()) == ESP_OK);
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == tlsCfg);
    patch.mask = kNtripRev2Patch;
    patch.value.rev2 = true;
    context.data.ntripPatch.write(patch);
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status));
    patch.mask = 16U | 32U;
    std::fill_n(patch.value.user.begin(), 63, 'u');
    std::fill_n(patch.value.pass.begin(), 63, 'p');
    context.data.ntripPatch.write(patch);
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status));
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    tlsCfg.rev2 = true;
    tlsCfg.user = patch.value.user;
    tlsCfg.pass = patch.value.pass;
    CHECK(context.data.ntripConfig.read() == tlsCfg);
    actual.back() = 2U;
    CHECK(nvs_set_blob(nvs, "cfg", actual.data(), actual.size()) == ESP_OK);
    ModuleTestAccess::resetStorageForReboot();
    context.data.ntripConfig.write(defaults);
    CHECK(fw::isOk(context.storage.init()));
    CHECK(context.data.ntripConfig.read() == defaults);
    CHECK(nvs_erase_all(nvs) == ESP_OK);
    nvs_close(nvs);
}

/** @brief 验证 MQTT 单记录持久化、写入失败、重新启动及秘密字段读回。 */
void mqttPersistence()
{
    using namespace app;
    auto &context = appContext();
    context.data.init();
    loadEarlyConfig(context, nvs_store_init());
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    context.bootConfig.safeDefaults = false;
    CHECK(fw::isOk(context.storage.init()));
    bindSettings(context);
    const auto defaults = context.data.mqttConfig.read();
    CHECK(!defaults.enable && defaults.tls && defaults.port == 8883U && defaults.interval == 5U);

    MqttPatch patch{};
    patch.token = 9U;
    patch.mask = 63U;
    patch.value.enable = true;
    patch.value.tls = false;
    patch.value.port = 1883U;
    patch.value.interval = 3600U;
    constexpr std::string_view kHost = "broker.example";
    constexpr std::string_view kPass = "synthetic-test-password";
    std::copy(kHost.begin(), kHost.end(), patch.value.host.begin());
    std::copy(kPass.begin(), kPass.end(), patch.value.pass.begin());
    context.data.mqttPatch.write(patch);
    context.data.ntripToken.store(patch.token);
    fw::Command cmd{.verb = verb(StorageVerb::kSetMqttGroup), .argLen = sizeof(patch.token)};
    std::memcpy(cmd.args.data(), &patch.token, sizeof(patch.token));
    fw::CommandResult result{};
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    context.storage.onCommand(cmd, result);
    CHECK(result.status == fw::Result::kIoError && !context.data.mqttConfig.read().enable);
    nvs_shim_clear_key_fail();
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status));

    context.data.mqttConfig.write({});
    ModuleTestAccess::resetStorageForReboot();
    CHECK(fw::isOk(context.storage.init()));
    const auto cfg = context.data.mqttConfig.read();
    CHECK(cfg.enable && !cfg.tls && cfg.port == patch.value.port && cfg.interval == 3600U);
    CHECK(cfg.host == patch.value.host && cfg.pass == patch.value.pass);
    settings::Value masked{};
    CHECK(!context.settings.get("mqtt.tb", masked));
    CHECK(context.settings.get("mqtt.pass", masked) && masked.secretSet &&
          masked.fullTextView().empty());

    constexpr fw::StoreKey kMqttKey{
        .ns = "mqtt", .key = "cfg", .type = fw::StoreType::kBlob, .maxSize = 262U, .help = "MQTT"};
    CHECK(cfg.clientId == mqtt::Identity{} && cfg.user == mqtt::Identity{});
    const auto rebootMqtt = [&context]() {
        context.data.mqttConfig.write({});
        ModuleTestAccess::resetStorageForReboot();
        CHECK(fw::isOk(context.storage.init()));
        return context.data.mqttConfig.read();
    };
    patch.mask = kMqttClientIdPatch | kMqttUserPatch;
    constexpr std::string_view kLongId =
        "tenant-01-rtk-device-550e8400-e29b-41d4-a716-446655440000";
    constexpr std::string_view kLongUser = "device-auth-user-0123456789abcdef";
    std::copy(kLongId.begin(), kLongId.end(), patch.value.clientId.begin());
    std::copy(kLongUser.begin(), kLongUser.end(), patch.value.user.begin());
    context.data.mqttPatch.write(patch);
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status)); // 仅修改身份也写入同一条 mqtt/cfg。
    const auto restored = rebootMqtt();
    CHECK(restored.clientId == patch.value.clientId && restored.user == patch.value.user);
    CHECK(restored.host == cfg.host && restored.pass == cfg.pass && restored.port == cfg.port);
    settings::Value value{};
    CHECK(context.settings.get("mqtt.client_id", value) && value.fullTextView() == kLongId);
    CHECK(context.settings.get("mqtt.user", value) && value.fullTextView() == kLongUser);

    std::array<uint8_t, 262U> record{};
    size_t used = 0U;
    CHECK(store::readBlob(kMqttKey, record, used) == ESP_OK && used == record.size());
    nvs_shim_add_key_fail("cfg", ESP_FAIL, 0U);
    context.storage.onCommand(cmd, result);
    CHECK(fw::isOk(result.status)); // 配置相同时无需写 NVS。
    patch.mask |= 4U;
    patch.value.port = 8883U;
    patch.value.user = {};
    context.data.mqttPatch.write(patch);
    uint32_t untouchedRev = 0U;
    static_cast<void>(context.data.mqttConfig.read(untouchedRev));
    context.storage.onCommand(cmd, result);
    uint32_t afterRev = 0U;
    CHECK(context.data.mqttConfig.read(afterRev) == restored);
    CHECK(result.status == fw::Result::kIoError && afterRev == untouchedRev);
    nvs_shim_clear_key_fail();
    std::array<uint8_t, 262U> afterFailure{};
    CHECK(store::readBlob(kMqttKey, afterFailure, used) == ESP_OK && used == afterFailure.size() &&
          afterFailure == record);
    CHECK(rebootMqtt() == restored);

    // 验证旧版 166 B 记录（含已废弃的 tb 标志 bit2）可平滑迁移且保留全部有效配置。
    std::array<uint8_t, 166U> legacy{};
    std::copy_n(record.begin(), 134U, legacy.begin());
    legacy[132U] |= 1U << 2U; // 旧版 kTbFlag，迁移时忽略。
    std::memcpy(legacy.data() + 134U, "legacy-id", 10U);
    std::memcpy(legacy.data() + 150U, "legacy-user", 12U);
    CHECK(store::writeBlob(kMqttKey, legacy) == ESP_OK);
    const auto migrated = rebootMqtt();
    CHECK(migrated.enable == restored.enable && migrated.tls == restored.tls &&
          migrated.port == restored.port && migrated.host == restored.host &&
          std::string_view{migrated.clientId.data()} == "legacy-id" &&
          std::string_view{migrated.user.data()} == "legacy-user");

    constexpr size_t kClientIdOffset = 134U;
    constexpr size_t kUserOffset = 198U;
    auto explicitSn = record;
    std::fill_n(explicitSn.begin() + kClientIdOffset, 64U, 0U);
    std::memcpy(explicitSn.data() + kClientIdOffset, "TEST", 4U);
    CHECK(store::writeBlob(kMqttKey, explicitSn) == ESP_OK);
    auto normalized = restored;
    normalized.clientId = {};
    CHECK(rebootMqtt() == normalized);

    CHECK(store::writeBlob(kMqttKey, std::span{record}.first(record.size() - 1U)) == ESP_OK);
    CHECK(rebootMqtt() == defaults);
    auto fallback = restored;
    fallback.clientId = {};
    fallback.user = {};
    for (unsigned corruption = 0U; corruption < 3U; ++corruption) {
        auto invalid = record;
        if (corruption == 0U) {
            invalid[kUserOffset] = ',';
        } else if (corruption == 1U) {
            std::fill_n(invalid.begin() + kClientIdOffset, 64U, 'X'); // Client ID 缺少 NUL。
        } else {
            invalid[kUserOffset + 50U] = 'X'; // Username 的 NUL 后有非零填充。
        }
        CHECK(store::writeBlob(kMqttKey, invalid) == ESP_OK);
        CHECK(rebootMqtt() == fallback);
    }
}

/**
 * @brief 验证 buildDeviceName 与 deriveSnFromMac 的 P2/无选配板/unknown、空值、换行与超长边界
 * @note 单线程主机测试，非 ISR。
 */
void checkDeviceNamePure()
{
    using namespace app;
    std::array<char, kDeviceNameBuf> name{};
    CHECK(buildDeviceName(board::productName(board::byId(board::BoardId::kP2V141)), "B5F2", name));
    CHECK(std::string_view{name.data()} == "P2-B5F2");
    CHECK(buildDeviceName(board::productName(&main_host_check::kBareBoard), "A1B2", name));
    CHECK(std::string_view{name.data()} == "BARE-A1B2");
    CHECK(buildDeviceName(board::productName(nullptr), "0000", name));
    CHECK(std::string_view{name.data()} == "RTK-0000");

    // 空 SN、空产品名、换行与 SN 超 16 B 均拒绝，且不改写既有输出。
    CHECK(!buildDeviceName("P2", "", name));
    CHECK(std::string_view{name.data()} == "RTK-0000");
    CHECK(!buildDeviceName("", "B5F2", name));
    CHECK(!buildDeviceName("P2\n", "B5F2", name));
    CHECK(!buildDeviceName("P2", "B5\rF2", name));
    CHECK(!buildDeviceName("P2", "12345678901234567", name));

    // 恰好 31 B 成功；32 B 及产品名本身超限返回 false 且首字节清零。
    CHECK(buildDeviceName("PRODUCT_14CHAR", "1234567890123456", name));
    CHECK(std::string_view{name.data()} == "PRODUCT_14CHAR-1234567890123456");
    CHECK(!buildDeviceName("PRODUCT_15CHARS", "1234567890123456", name));
    CHECK(name[0] == '\0');
    name[0] = 'X';
    CHECK(!buildDeviceName("1234567890123456789012345678901", "1", name));
    CHECK(name[0] == '\0');

    std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
    const std::array<uint8_t, core::kAddrLen> mac{0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xB5U, 0xF2U};
    CHECK(deriveSnFromMac(mac, sn));
    CHECK(std::string_view{sn.data()} == "B5F2");
}

/**
 * @brief 验证 SystemModule::prepare() 的 P2/无选配板/unknown 命名、MAC 派生、失败回退与超长拒绝
 * @note 单线程主机测试，非 ISR。
 */
void checkSystemPrepare()
{
    using namespace app;
    auto &ctx = appContext();
    ctx.data.init();

    // P2 + 无 NVS SN：取 BT MAC 尾两字节派生 B5F2 → P2-B5F2。
    s_spp_init_calls = 0U;
    s_spp_init_result = ESP_OK;
    s_bt_mac = {0x10U, 0x20U, 0x30U, 0x40U, 0xB5U, 0xF2U};
    s_bt_mac_result = ESP_OK;
    ctx.boardProfile = board::byId(board::BoardId::kP2V141);
    ctx.data.systemStatus.write(SystemStatus{});
    ctx.system.prepare();
    ctx.system.startBt(); // W1：BT 模式下由启动流程在 prepare() 之后调用。
    auto st = ctx.data.systemStatus.read();
    CHECK(st.btReady && s_spp_init_calls == 1U);
    CHECK(std::string_view{st.sn.data()} == "B5F2");
    CHECK(std::string_view{st.deviceName.data()} == "P2-B5F2");
    CHECK(std::string_view{s_spp_init_name.data()} == "P2-B5F2");

    // 无选配板 + 已有 NVS SN：直接使用 SN → BARE-9988。
    SystemStatus preset{};
    static_cast<void>(std::snprintf(preset.sn.data(), preset.sn.size(), "%s", "9988"));
    ctx.boardProfile = &main_host_check::kBareBoard;
    ctx.data.systemStatus.write(preset);
    ctx.system.prepare();
    ctx.system.startBt(); // W1：BT 模式下由启动流程在 prepare() 之后调用。
    st = ctx.data.systemStatus.read();
    CHECK(st.btReady && s_spp_init_calls == 2U);
    CHECK(std::string_view{st.deviceName.data()} == "BARE-9988");
    CHECK(std::string_view{s_spp_init_name.data()} == "BARE-9988");

    // unknown 板型 + MAC 读取失败：SN 回退 0000，产品回退 RTK → RTK-0000。
    s_bt_mac_result = ESP_FAIL;
    ctx.boardProfile = nullptr;
    ctx.data.systemStatus.write(SystemStatus{});
    ctx.system.prepare();
    ctx.system.startBt(); // W1：BT 模式下由启动流程在 prepare() 之后调用。
    st = ctx.data.systemStatus.read();
    CHECK(st.btReady && s_spp_init_calls == 3U);
    CHECK(std::string_view{st.sn.data()} == "0000");
    CHECK(std::string_view{st.deviceName.data()} == "RTK-0000");
    CHECK(std::string_view{s_spp_init_name.data()} == "RTK-0000");

    // 总长超过 kDeviceNameMax：拒绝启动 SPP 且 btReady 保持 false。
    constexpr board::Profile kLongProduct{
        .id = board::BoardId::kUnknown, .name = "long", .product = "PRODUCT_15CHARS"};
    SystemStatus longSn{};
    static_cast<void>(std::snprintf(longSn.sn.data(), longSn.sn.size(), "%s", "1234567890123456"));
    ctx.boardProfile = &kLongProduct;
    ctx.data.systemStatus.write(longSn);
    ctx.system.prepare();
    ctx.system.startBt(); // W1：BT 模式下由启动流程在 prepare() 之后调用。
    st = ctx.data.systemStatus.read();
    CHECK(!st.btReady && s_spp_init_calls == 3U);
    CHECK(st.deviceName[0] == '\0');
}

/**
 * @brief 通过蓝牙链路验证板型身份和电台配置应答
 * @param profile: 待注入的板型配置指针，nullptr 表示 unknown
 * @param expected: 期望在 0x0001 应答偏移 0 处读到的产品短名
 * @param hardwareVersion: 期望在偏移 24 处读到的硬件版本
 * @param radioModel: 期望的电台型号，"NONE" 表示不支持 0x14
 * @note 单线程主机测试，每进程调用一次，非 ISR。
 */
void checkDevInfoProduct(const app::board::Profile *profile, std::string_view expected,
                         std::string_view hardwareVersion, std::string_view radioModel)
{
    using namespace app;
    s_write_calls = 0U;
    s_input_size.fill(0U);
    s_input_offset.fill(0U);
    s_event_size = 0U;
    s_event_offset = 0U;
    s_tx_used.fill(0U);
    s_tx_reserved.fill(false);
    appContext().boardProfile = profile;
    setup();
    open(1U, kPhone);
    constexpr uint16_t kDevInfo = 0x0001U;
    constexpr uint16_t kRadio = 0x0014U;
    constexpr size_t kHardwareVersionOffset = 24U;
    constexpr size_t kBoardOffset = 56U;
    constexpr size_t kRadioTypeOffset = 96U;
    constexpr size_t kRadioFwOffset = 104U;
    uint32_t tick = s_clock;
    const auto request = [&](proto::FrameParser &parser, uint16_t msg, uint8_t type,
                             std::span<const uint8_t> payload = {}) -> std::span<const uint8_t> {
        const size_t index = s_write_calls;
        append(0U, msg, proto::sender::kApp, type, payload);
        dirty(0U);
        link_round(tick);
        CHECK(s_write_calls == index + 1U);
        if (s_write_calls != index + 1U) {
            return {};
        }
        proto::FrameView frame{};
        bool gotFrame = false;
        for (const auto byte : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            gotFrame |= parser.feed(byte, frame) == proto::ParseResult::kFrame;
        }
        CHECK(gotFrame && frame.msgId == msg && frame.type == proto::responseType(type));
        return frame.payload;
    };
    const auto field = [](std::span<const uint8_t> payload, size_t offset, std::string_view value) {
        std::array<uint8_t, 8> padded{};
        CHECK(value.size() <= padded.size());
        if (value.size() > padded.size()) {
            return;
        }
        std::ranges::copy(value, padded.begin());
        CHECK(std::ranges::equal(payload.subspan(offset, padded.size()), padded));
    };
    proto::FrameParser parser{};
    const auto identity = request(parser, kDevInfo, proto::msg_type::kQuery);
    CHECK(identity.size() == core::kDevInfoLen);
    if (identity.size() == core::kDevInfoLen) {
        field(identity, 0U, expected);
        field(identity, kHardwareVersionOffset, hardwareVersion);
        field(identity, kBoardOffset, {});
        field(identity, kRadioTypeOffset, radioModel);
        CHECK(std::ranges::equal(identity.subspan(kRadioFwOffset, 16U), std::array<uint8_t, 16>{}));
    }

    constexpr std::array<uint8_t, 2> kUnsupported{0x02U, 0x02U};
    constexpr std::array<uint8_t, 2> kOk{0x01U, 0x01U};
    std::array<uint8_t, core::kRadioLen> config{};
    config[core::kRadioModeOffset] = core::kRadioModeDefault;
    const bool hasRadio = radioModel != "NONE";
    const auto query = request(parser, kRadio, proto::msg_type::kQuery);
    CHECK(std::ranges::equal(query, hasRadio ? std::span<const uint8_t>{config}
                                             : std::span<const uint8_t>{kUnsupported}));
    config[0] = 0x7AU;
    const auto set = request(parser, kRadio, proto::msg_type::kSet,
                             std::span{config}.first(core::kRadioSetMinLen));
    CHECK(std::ranges::equal(set, hasRadio ? kOk : kUnsupported));
    const auto readback = request(parser, kRadio, proto::msg_type::kQuery);
    CHECK(std::ranges::equal(readback, hasRadio ? std::span<const uint8_t>{config}
                                                : std::span<const uint8_t>{kUnsupported}));
}

/**
 * @brief 汇总执行设备名与 P2 产品名注入相关主机测试
 * @note 单线程主机测试，非 ISR。
 */
void deviceName()
{
    checkDeviceNamePure();
    checkSystemPrepare();
    checkDevInfoProduct(app::board::byId(app::board::BoardId::kP2V141), "P2", "V1.41", "NONE");
}

/**
 * @brief 将 ASCII 文本拷贝为 16 B 定长 PN 字段，不足补 0
 * @param text: 原始文本视图
 * @retval 16 B 定长字段
 * @note 单线程主机测试，非 ISR。
 */
core::PhonePn makePhonePn(std::string_view text) noexcept
{
    core::PhonePn pn{};
    const size_t n = std::min(text.size(), pn.size());
    for (size_t i = 0U; i < n; ++i) {
        pn[i] = static_cast<uint8_t>(text[i]);
    }
    return pn;
}

/**
 * @brief 覆盖 cellularPresence() 全部 cellular::Phase 分支、readHardwareReport() 与共用文本格式化函数
 * @note 单线程主机测试，非 ISR。
 */
void checkHardwareStatusAndFormat()
{
    using namespace app;
    using app::board::ComponentState;
    using app::board::PnFlag;
    using app::board::Presence;
    using cellular::LinkSnapshot;
    using cellular::Phase;

    // 覆盖全部 10 个 cellular::Phase 分支及恢复/待机/通道故障组合。
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kOff}) == Presence::kUnknown);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kOff,
                                        .channelDead = true,
                                        .recoveryCount = 2U,
                                        .standbySampled = true}) == Presence::kUnknown);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kPowerCycle, .recoveryCount = 0U}) ==
          Presence::kUnknown);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kPowerCycle, .recoveryCount = 1U}) ==
          Presence::kAbsent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kPowerOn, .recoveryCount = 0U}) ==
          Presence::kUnknown);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kPowerOn, .recoveryCount = 1U}) ==
          Presence::kAbsent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kSync, .recoveryCount = 0U}) ==
          Presence::kUnknown);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kSync, .recoveryCount = 2U}) ==
          Presence::kAbsent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kSimCheck}) == Presence::kPresent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kRegister}) == Presence::kPresent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kPdpUp}) == Presence::kPresent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kReady}) == Presence::kPresent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kPowerFault, .recoveryCount = 0U}) ==
          Presence::kAbsent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kStandby,
                                        .channelDead = false,
                                        .standbySampled = true}) == Presence::kPresent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kStandby,
                                        .channelDead = true,
                                        .standbySampled = true}) == Presence::kPresent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kStandby,
                                        .channelDead = true,
                                        .standbySampled = false}) == Presence::kAbsent);
    CHECK(cellularPresence(LinkSnapshot{.phase = Phase::kStandby,
                                        .channelDead = false,
                                        .standbySampled = false}) == Presence::kUnknown);

    // 验证 readHardwareReport() 整合 DataCenter 快照与板型配置。
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.data.init();
    context.data.phonePn.write(core::PhonePn{});
    context.data.netStatus.write(LinkSnapshot{.phase = Phase::kReady});
    context.data.uiEvents.setOledActive(true);
    const auto emptyRep = readHardwareReport(context.data);
    CHECK(emptyRep.flags ==
          (static_cast<uint8_t>(PnFlag::kReported) | static_cast<uint8_t>(PnFlag::kEmpty)));

    context.data.phonePn.write(makePhonePn("1221160300112"));
    const auto okRep = readHardwareReport(context.data);
    CHECK(okRep.flags == static_cast<uint8_t>(PnFlag::kReported));
    CHECK(okRep.cellular == ComponentState::kRunning && okRep.oled == ComponentState::kRunning &&
          okRep.radio == ComponentState::kNotInstalled &&
          okRep.tilt == ComponentState::kNotInstalled);

    context.data.netStatus.write(LinkSnapshot{.phase = Phase::kPowerFault});
    context.data.uiEvents.setOledActive(false);
    const auto faultRep = readHardwareReport(context.data);
    CHECK(faultRep.cellular == ComponentState::kFault && faultRep.oled == ComponentState::kFault);

    // 验证 formatPnText()：空、首字节为 0、合法原文、不可打印与尾脏字符替换为 '?'、满 16 B。
    std::array<char, kPnTextBuf> pnBuf{};
    CHECK(formatPnText(core::PhonePn{}, pnBuf) == "--" && std::string_view{pnBuf.data()} == "--");
    core::PhonePn headZero{};
    headZero[1U] = static_cast<uint8_t>('1');
    CHECK(formatPnText(headZero, pnBuf) == "--");
    CHECK(formatPnText(makePhonePn("1221160300112"), pnBuf) == "1221160300112");
    core::PhonePn dirty = makePhonePn("1221160300112");
    dirty[15U] = 0x01U;
    CHECK(formatPnText(dirty, pnBuf) == "1221160300112???");
    core::PhonePn nonPrint = makePhonePn("AB");
    nonPrint[2U] = 0x01U;
    nonPrint[3U] = 0x7FU;
    nonPrint[4U] = 0xFFU;
    CHECK(formatPnText(nonPrint, pnBuf) == "AB???");
    CHECK(formatPnText(makePhonePn("0123456789ABCDEF"), pnBuf) == "0123456789ABCDEF");

    // 验证日志与控制台共用的 formatPnFlags() 全部结论位及缓冲截断保护。
    std::array<char, kPnFlagsTextBuf> flagsBuf{};
    CHECK(formatPnFlags(0U, flagsBuf) == "unreported");
    constexpr auto kRep = static_cast<uint8_t>(PnFlag::kReported);
    CHECK(formatPnFlags(kRep, flagsBuf) == "ok");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kEmpty), flagsBuf) == "empty");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kMalformed), flagsBuf) == "malformed");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kProductMismatch), flagsBuf) ==
          "product_mismatch");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kGnssMismatch), flagsBuf) ==
          "gnss_mismatch");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kCellularMismatch), flagsBuf) ==
          "cellular_mismatch");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kDisplayMismatch), flagsBuf) ==
          "display_mismatch");
    CHECK(formatPnFlags(kRep | static_cast<uint8_t>(PnFlag::kUnsupported), flagsBuf) ==
          "unsupported");
    const uint8_t allMismatch =
        static_cast<uint8_t>(kRep | static_cast<uint8_t>(PnFlag::kProductMismatch) |
                             static_cast<uint8_t>(PnFlag::kGnssMismatch) |
                             static_cast<uint8_t>(PnFlag::kCellularMismatch) |
                             static_cast<uint8_t>(PnFlag::kDisplayMismatch) |
                             static_cast<uint8_t>(PnFlag::kUnsupported));
    CHECK(formatPnFlags(allMismatch, flagsBuf) ==
          "product_mismatch,gnss_mismatch,cellular_mismatch,display_mismatch,unsupported");
    CHECK(formatPnFlags(allMismatch, std::span<char>{}).empty());
    std::array<char, 1U> tiny1{'X'};
    CHECK(formatPnFlags(allMismatch, tiny1).empty() && tiny1[0U] == '\0');
    std::array<char, 5U> tiny5{};
    CHECK(formatPnFlags(allMismatch, tiny5) == "prod" && tiny5[4U] == '\0');
}

/**
 * @brief 验证 0x08 查询 48 B（含第 32 字节 flags、33..47 全 0）、SET 忽略尾部与回调缺失回 0
 * @note 单线程主机测试，非 ISR。
 */
void phoneSnPnHwFlags()
{
    using namespace app;
    using app::board::PnFlag;

    // 1. PhoneCompatService 未注册 readPnFlags 时第 32..47 字节全 0，SET 忽略第 32..47 字节。
    {
        struct FakeOps {
            core::PhoneSnPn stored{};
            core::PhoneSnPn written{};
            bool started = false;
        } state{};
        std::memcpy(state.stored.data(), "SN-NULLCB", 9U);
        std::memcpy(state.stored.data() + core::kPhoneSnBytes, "1221160300112", 13U);

        core::services::PhoneCompatService svc{};
        svc.ops.ctx = &state;
        svc.ops.readSnPn = [](const void *ctx) noexcept {
            return static_cast<const FakeOps *>(ctx)->stored;
        };
        svc.ops.startSnPn = [](void *ctx, const core::PhoneSnPn &snPn) noexcept {
            auto &st = *static_cast<FakeOps *>(ctx);
            st.written = snPn;
            st.started = true;
            return true;
        };
        svc.ops.snPnResult = [](const void *) noexcept -> std::optional<bool> { return true; };
        // 显式保持 readPnFlags == nullptr，验证未注册时回 0。
        CHECK(svc.ops.readPnFlags == nullptr);

        core::CommandRouter router{};
        const std::array tables{svc.table()};
        CHECK(fw::isOk(router.init(tables)));
        core::Reply reply{};
        const proto::FrameView qFrame{
            .msgId = 0x08U, .sender = proto::sender::kApp, .type = proto::msg_type::kQuery};
        CHECK(router.handle(core::Role::kPhone, qFrame, 0U, reply) == core::DispatchResult::kReply);
        proto::FrameParser parser{};
        proto::FrameView out{};
        bool got = false;
        for (const uint8_t b : std::span{reply.buf}.first(reply.len)) {
            got |= parser.feed(b, out) == proto::ParseResult::kFrame;
        }
        CHECK(got && out.msgId == 0x08U && out.type == proto::msg_type::kQueryRes &&
              out.payload.size() == 48U);
        if (out.payload.size() == 48U) {
            CHECK(std::ranges::equal(out.payload.first(32U), state.stored));
            CHECK(std::ranges::all_of(out.payload.subspan(32U),
                                      [](uint8_t byte) { return byte == 0U; }));
        }

        std::array<uint8_t, 48U> setRaw{};
        std::memcpy(setRaw.data(), "SN-NEW01", 8U);
        std::memcpy(setRaw.data() + core::kPhoneSnBytes, "1221160300112", 13U);
        std::fill(setRaw.begin() + 32U, setRaw.end(), 0xEEU);
        core::Reply setReply{};
        const proto::FrameView sFrame{.msgId = 0x08U,
                                      .sender = proto::sender::kApp,
                                      .type = proto::msg_type::kSet,
                                      .payload = setRaw};
        CHECK(router.handle(core::Role::kPhone, sFrame, 0U, setReply) ==
              core::DispatchResult::kDeferred);
        CHECK(state.started && std::ranges::equal(state.written, std::span{setRaw}.first(32U)));
        CHECK(setReply.deferred.poll != nullptr &&
              setReply.deferred.poll(setReply.deferred.ctx, 1U, setReply));
    }

    // 2. 真实 BtLinkModule + StorageModule + HardwareStatus 端到端验证 0x08 完整 48 B 与 SET 尾部忽略。
    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.bootConfig.userNvsReady = true;
    setup();
    CHECK(fw::isOk(context.storage.init()));
    static constexpr auto kOps = fw::makeOps<StorageModule>();
    static const std::array kModules{fw::Module{"storage", id(ModuleKind::kStorage),
                                                id(ExecKind::kLink), 0U, &context.storage, &kOps}};
    static constinit rtos::Executor sExecutor{};
    static constinit rtos::ExecutorStorage<4096, 8> sStorage{};
    const rtos::ExecutorConfig cfg{.name = "snpn_test",
                                   .id = id(ExecKind::kLink),
                                   .yieldTicks = 0U,
                                   .wait = &waitExecutorRound,
                                   .waitCtx = &s_linkRound};
    CHECK(fw::isOk(sExecutor.init(cfg, kModules, viewOf(sStorage))));
    CHECK(fw::isOk(sExecutor.start()));
    s_linkRound.ready.acquire();
    context.linkExecutor = &sExecutor;
    bindSettings(context);

    context.data.netStatus.write(cellular::LinkSnapshot{.phase = cellular::Phase::kReady});
    context.data.uiEvents.setOledActive(true);
    open(1U, kPhone);
    uint32_t tick = s_clock;

    const auto send08 = [&](uint8_t type, std::span<const uint8_t> payload = {}) {
        append(0U, 0x08U, proto::sender::kApp, type, payload);
        dirty(0U);
        link_round(tick);
    };
    const auto decodeReply = [&](size_t index, uint8_t expectType) -> std::array<uint8_t, 48U> {
        std::array<uint8_t, 48U> out{};
        CHECK(s_write_calls == index + 1U);
        if (s_write_calls != index + 1U) {
            return out;
        }
        proto::FrameParser parser{};
        proto::FrameView frame{};
        bool complete = false;
        for (const uint8_t b : std::span{s_write_bytes[index]}.first(s_write_sizes[index])) {
            complete |= parser.feed(b, frame) == proto::ParseResult::kFrame;
        }
        CHECK(complete && frame.msgId == 0x08U && frame.type == expectType);
        if (expectType == proto::msg_type::kQueryRes) {
            CHECK(frame.payload.size() == 48U);
            if (frame.payload.size() == 48U) {
                std::ranges::copy(frame.payload, out.begin());
            }
        } else {
            CHECK(frame.payload.size() == 2U && frame.payload[0U] == 1U && frame.payload[1U] == 1U);
        }
        return out;
    };

    // 初始空 PN：byte 32 = kReported | kEmpty，bytes 33..47 全 0。
    send08(proto::msg_type::kQuery);
    const auto q0 = decodeReply(0U, proto::msg_type::kQueryRes);
    CHECK(std::ranges::all_of(std::span{q0}.subspan(16U, 16U), [](uint8_t b) { return b == 0U; }));
    CHECK(q0[32U] ==
          (static_cast<uint8_t>(PnFlag::kReported) | static_cast<uint8_t>(PnFlag::kEmpty)));
    CHECK(std::ranges::all_of(std::span{q0}.subspan(33U), [](uint8_t b) { return b == 0U; }));

    // 48 B SET 带非零尾部（32..47 = 0xAB）：尾部被忽略，回读 byte 32 为真实 kReported。
    std::array<uint8_t, 48U> setMatch{};
    std::memcpy(setMatch.data(), "1825L0001", 9U);
    std::memcpy(setMatch.data() + 16U, "1221160300112", 13U);
    std::fill(setMatch.begin() + 32U, setMatch.end(), 0xABU);
    send08(proto::msg_type::kSet, setMatch);
    CHECK(s_write_calls == 1U);
    runExecutorRound(s_linkRound);
    link_round(tick);
    static_cast<void>(decodeReply(1U, proto::msg_type::kSetRes));

    send08(proto::msg_type::kQuery);
    const auto q1 = decodeReply(2U, proto::msg_type::kQueryRes);
    CHECK(std::ranges::equal(std::span{q1}.first(32U), std::span{setMatch}.first(32U)));
    CHECK(q1[32U] == static_cast<uint8_t>(PnFlag::kReported));
    CHECK(std::ranges::all_of(std::span{q1}.subspan(33U), [](uint8_t b) { return b == 0U; }));

    // 48 B SET 写入与 P2 不符且含未支持选配的 PN，同时尾部塞 0x55。
    std::array<uint8_t, 48U> setMismatch{};
    std::memcpy(setMismatch.data(), "1825L0001", 9U);
    std::memcpy(setMismatch.data() + 16U, "1221160211131", 13U);
    std::fill(setMismatch.begin() + 32U, setMismatch.end(), 0x55U);
    send08(proto::msg_type::kSet, setMismatch);
    runExecutorRound(s_linkRound);
    link_round(tick);
    static_cast<void>(decodeReply(3U, proto::msg_type::kSetRes));

    send08(proto::msg_type::kQuery);
    const auto q2 = decodeReply(4U, proto::msg_type::kQueryRes);
    const uint8_t wantMismatch = static_cast<uint8_t>(
        static_cast<uint8_t>(PnFlag::kReported) | static_cast<uint8_t>(PnFlag::kProductMismatch) |
        static_cast<uint8_t>(PnFlag::kDisplayMismatch) |
        static_cast<uint8_t>(PnFlag::kUnsupported));
    CHECK(std::ranges::equal(std::span{q2}.first(32U), std::span{setMismatch}.first(32U)));
    CHECK(q2[32U] == wantMismatch);
    CHECK(std::ranges::all_of(std::span{q2}.subspan(33U), [](uint8_t b) { return b == 0U; }));
}

/**
 * @brief 验证 SystemModule::poll() 仅在硬件比对结论变化时按级别打印一次且间隔不小于 1 s
 * @note 单线程主机测试，非 ISR。
 */
void systemHwReportLog()
{
    using namespace app;

    struct LogEntry {
        fw::LogLevel level = fw::LogLevel::kInfo;
        std::array<char, 128U> text{};
        size_t len = 0U;
    };
    struct LogSink {
        std::array<LogEntry, 8U> entries{};
        size_t count = 0U;
    } sink{};

    const auto capture =
        +[](void *ctx, const fw::LogHeader &hdr, std::span<const uint8_t> payload) noexcept {
            if (hdr.cat != fw::TraceCat::kSys || payload.size() < 3U || payload[0U] != 'p' ||
                payload[1U] != 'n' || payload[2U] != '=') {
                return;
            }
            auto &st = *static_cast<LogSink *>(ctx);
            if (st.count >= st.entries.size()) {
                return;
            }
            auto &dst = st.entries[st.count++];
            dst.level = hdr.level;
            dst.len = std::min(payload.size(), dst.text.size() - 1U);
            std::memcpy(dst.text.data(), payload.data(), dst.len);
            dst.text[dst.len] = '\0';
        };

    auto &context = appContext();
    context.boardProfile = board::byId(board::BoardId::kP2V141);
    context.data.init();
    context.data.uiEvents.setOledActive(true);
    context.data.netStatus.write(cellular::LinkSnapshot{.phase = cellular::Phase::kReady});
    context.data.phonePn.write(core::PhonePn{});
    CHECK(fw::isOk(fw::logInstallDirect(capture, &sink, &rtos::nowMs)));

    const auto entryText = [&](size_t idx) noexcept -> std::string_view {
        return {sink.entries[idx].text.data(), sink.entries[idx].len};
    };

    // 1. 首次轮询：PN 为空 -> 打一次 I 级日志；后续同结论不再重复打印。
    static_cast<void>(context.system.poll(1000U));
    CHECK(sink.count == 1U);
    CHECK(sink.entries[0U].level == fw::LogLevel::kInfo);
    CHECK(entryText(0U) == "pn=-- hw=empty");
    static_cast<void>(context.system.poll(1500U));
    static_cast<void>(context.system.poll(2000U));
    static_cast<void>(context.system.poll(5000U));
    CHECK(sink.count == 1U);

    // 2. 格式错误（含不可打印字符）：间隔不足 1 s 不重判，满 1 s 后打一次 W 级日志。
    core::PhonePn badPn = makePhonePn("BAD");
    badPn[3U] = 0x01U;
    badPn[4U] = 0x7FU;
    badPn[5U] = 0xFFU;
    context.data.phonePn.write(badPn);
    static_cast<void>(context.system.poll(5500U));
    static_cast<void>(context.system.poll(5999U));
    CHECK(sink.count == 1U);
    static_cast<void>(context.system.poll(6000U));
    CHECK(sink.count == 2U);
    CHECK(sink.entries[1U].level == fw::LogLevel::kWarn);
    CHECK(entryText(1U) == "pn=BAD??? hw=malformed");
    static_cast<void>(context.system.poll(7000U));
    static_cast<void>(context.system.poll(8000U));
    CHECK(sink.count == 2U);

    // 3. 结论变为相符：不打日志，但更新已记录结论，之后再出现不符可再次告警。
    context.data.phonePn.write(makePhonePn("1221160300112"));
    static_cast<void>(context.system.poll(9000U));
    CHECK(sink.count == 2U);

    // 4. PN 标明无 4G 而实物在线：结论变化 -> 打一次 W 级日志。
    context.data.phonePn.write(makePhonePn("1221160300012"));
    static_cast<void>(context.system.poll(10000U));
    CHECK(sink.count == 3U);
    CHECK(sink.entries[2U].level == fw::LogLevel::kWarn);
    CHECK(entryText(2U) == "pn=1221160300012 hw=cellular_mismatch");
    static_cast<void>(context.system.poll(11000U));
    CHECK(sink.count == 3U);

    // 5. 多位同时置位：结论变化 -> 逗号拼接各可读名称并打一次 W 级日志。
    context.data.uiEvents.setOledActive(false);
    context.data.phonePn.write(makePhonePn("1221160211131"));
    static_cast<void>(context.system.poll(12000U));
    CHECK(sink.count == 4U);
    CHECK(sink.entries[3U].level == fw::LogLevel::kWarn);
    CHECK(entryText(3U) == "pn=1221160211131 hw=product_mismatch,unsupported");
}

} // namespace

/** @brief 联网用例没有真实 UART 事件队列。 @retval 队列已清空。 */
BaseType_t xQueueReset(QueueHandle_t)
{
    return pdPASS;
}

/** @brief 主机端串口无数据。 @retval 0。 */
int uart_read_bytes(uart_port_t, void *, size_t, TickType_t)
{
    return 0;
}

/** @brief 主机端接受串口参数。 @retval ESP_OK。 */
esp_err_t uart_param_config(uart_port_t, const uart_config_t *)
{
    return ESP_OK;
}

/** @brief 主机端接受波特率。 @retval ESP_OK。 */
esp_err_t uart_set_baudrate(uart_port_t, uint32_t)
{
    return ESP_OK;
}

/** @brief 主机端串口无残留。 @retval ESP_OK。 */
esp_err_t uart_flush_input(uart_port_t)
{
    return ESP_OK;
}

/** @brief 读取主机模拟的 GPIO。 @param gpio: 板表引脚。 @retval 采样电平。 */
int gpio_get_level(gpio_num_t gpio)
{
    return s_gpioLevels.at(static_cast<size_t>(gpio));
}

/** @brief 记录 GPIO4 模拟按压。 @param gpio: 板表引脚。 @param level: 目标电平。 @retval ESP_OK 成功。 */
esp_err_t gpio_set_level(gpio_num_t gpio, uint32_t level)
{
    s_gpioLevels.at(static_cast<size_t>(gpio)) = level != 0U ? 1 : 0;
    if (gpio == 4 && level != 0U) {
        ++s_gpio4Presses;
    }
    return ESP_OK;
}

/**
 * @brief 模拟输入配置，允许注入 GPIO27 不可用
 * @param config: 待配置的 GPIO 与模式
 * @retval ESP_OK 成功
 * @retval ESP_FAIL 注入 GPIO27 配置失败
 */
esp_err_t gpio_config(const gpio_config_t *config)
{
    s_gpioPullUps = config->pull_up_en == GPIO_PULLUP_ENABLE
                        ? s_gpioPullUps | config->pin_bit_mask
                        : s_gpioPullUps & ~config->pin_bit_mask;
    if (config->pin_bit_mask == (1ULL << 27U)) {
        CHECK(config->mode == GPIO_MODE_INPUT && config->pull_up_en == GPIO_PULLUP_DISABLE &&
              config->pull_down_en == GPIO_PULLDOWN_DISABLE);
        if (s_usbGpioConfigFails) {
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

namespace app::board {

/** @brief 模拟外设回到安全电平。 @retval kOk 成功。 */
fw::Status setSafeOutputLevels(const Profile &) noexcept
{
    s_gpioLevels[4] = 0;
    return s_safeOutputsStatus;
}

/** @brief 本用例可启用虚拟 ADC。 @param gpio: 板级 ADC 输入。 @retval kOk 已启用。 @retval kNotFound 无模拟传感器。 */
fw::Status initBatteryAdc(int gpio) noexcept
{
    CHECK(gpio == 34);
    return s_batteryMv == 0U ? fw::Status::kNotFound : fw::Status::kOk;
}

/** @brief 获取模拟电池电压。 @param[out] mv: 成功时写入电池毫伏。 @retval kOk 成功。 @retval kIoError 注入读失败。 */
fw::Status readBatteryAdcMv(uint32_t &mv) noexcept
{
    if (s_batteryReadFails) {
        return fw::Status::kIoError;
    }
    mv = s_batteryMv;
    return fw::Status::kOk;
}

namespace charger {

/** @brief 模拟充电芯片就绪状态。 @retval true 已就绪。 @retval false 注入离线。 */
bool isReady() noexcept
{
    return s_chargerReady;
}

/** @brief 提供 USB 在位的充电芯片样本。 @param[out] last: 成功样本。 */
fw::Status refreshInputStatus(ChargerInputStatus &last) noexcept
{
    ++s_chargerReads;
    if (s_chargerBusy) {
        return fw::Status::kBusy;
    }
    if (s_chargerReadFails) {
        last = {};
        return fw::Status::kIoError;
    }
    last = decodeSgmReg08(s_chargerReg);
    return fw::Status::kOk;
}

} // namespace charger
} // namespace app::board

int main(int argc, const char **raw_args)
{
    const std::span<const char *> argv{raw_args,
                                       static_cast<size_t>(argc)}; // argc>=0，转换不丢失。
    if (argc != 2) {
        return 2;
    }
    if (std::strcmp(argv[1], "policy_failure") == 0) {
        app::note_bt_failure();
        app::StatusSnapshot snap{};
        app::read_snapshot(snap);
#if defined(CONFIG_RTK_LINK_POLICY_PHONE_PREEMPT)
        CHECK(snap.policy == core::Policy::kPhonePreempt);
#else
        CHECK(snap.policy == core::Policy::kConcurrent);
#endif
        CHECK(!snap.btReady && !snap.linkRunning);
    } else if (std::strcmp(argv[1], "debug_cat_names") == 0) {
        // 控制台习惯输小写，表里是大写短名：两种写法都必须解析（上板发现小写被拒）。
        fw::TraceCat cat = fw::TraceCat::kLink;
        CHECK(app::debug::parseCat("gnss", cat) && cat == fw::TraceCat::kGnss);
        CHECK(app::debug::parseCat("GNSS", cat) && cat == fw::TraceCat::kGnss);
        CHECK(app::debug::parseCat("Spp", cat) && cat == fw::TraceCat::kSpp);
        CHECK(!app::debug::parseCat("gns", cat) && !app::debug::parseCat("gnssx", cat));
    } else if (std::strcmp(argv[1], "save_recovery") == 0) {
        saveRecovery();
    } else if (std::strcmp(argv[1], "storage_backoff") == 0) {
        storageBackoff();
    } else if (std::strcmp(argv[1], "power_save_backoff") == 0) {
        powerSaveBackoff();
    } else if (std::strcmp(argv[1], "power_standby") == 0) {
        powerStandby();
    } else if (std::strcmp(argv[1], "power_short_key_ui") == 0) {
        powerShortKeyUi();
    } else if (std::strcmp(argv[1], "power_long_key_no_oled") == 0) {
        powerLongKeyNoOled();
    } else if (std::strcmp(argv[1], "power_force_off_fallback") == 0) {
        powerForceOffFallback();
    } else if (std::strcmp(argv[1], "power_oled_offline_direct_shutdown") == 0) {
        powerOledOfflineDirectShutdown();
    } else if (std::strcmp(argv[1], "power_usb_change_wakes_ui") == 0) {
        powerUsbChangeWakesUi();
    } else if (std::strcmp(argv[1], "power_oled_usb_final_flush") == 0) {
        powerOledUsbFinalFlush();
    } else if (std::strcmp(argv[1], "power_oled_battery_final_flush") == 0) {
        powerBatteryDisplayShutdown(true);
    } else if (std::strcmp(argv[1], "power_oled_battery_final_timeout") == 0) {
        powerBatteryDisplayShutdown(false);
    } else if (std::strcmp(argv[1], "power_oled_usb_final_timeout") == 0) {
        powerOledUsbFinalTimeout();
    } else if (std::strcmp(argv[1], "power_oled_usb_absent_no_wait") == 0) {
        powerOledUsbAbsentNoWait();
    } else if (std::strcmp(argv[1], "power_oled_usb_already_flushed") == 0) {
        powerOledUsbAlreadyFlushed();
    } else if (std::strcmp(argv[1], "power_oled_usb_log_rebusy") == 0) {
        powerOledUsbLogRebusy();
    } else if (std::strcmp(argv[1], "power_oled_usb_wake_on_flush") == 0) {
        powerOledUsbNonalignedWake(true);
    } else if (std::strcmp(argv[1], "power_oled_usb_wake_on_deadline") == 0) {
        powerOledUsbNonalignedWake(false);
    } else if (std::strcmp(argv[1], "power_oled_usb_preempt_before_deadline") == 0) {
        powerOledUsbPreemptedWait(5U);
    } else if (std::strcmp(argv[1], "power_oled_usb_preempt_across_deadline") == 0) {
        powerOledUsbPreemptedWait(31U);
    } else if (std::strcmp(argv[1], "power_shutdown_degraded_masks") == 0) {
        powerShutdownDegradedMasks();
    } else if (std::strcmp(argv[1], "power_participant_blocks_and_timeout_names") == 0) {
        powerParticipantBlocksAndTimeoutNames();
    } else if (std::strcmp(argv[1], "power_oled_battery_to_usb_final_frame") == 0) {
        powerOledBatteryToUsbFinalFrame();
    } else if (std::strcmp(argv[1], "power_sim_battery_low_shutdown") == 0) {
        powerSimBatteryLowShutdown();
    } else if (std::strcmp(argv[1], "power_oled_usb_final_frame_stale_clock") == 0) {
        powerOledUsbFinalFrameStaleClock();
    } else if (std::strcmp(argv[1], "power_oled_battery_final_frame_stale_clock") == 0) {
        powerOledBatteryFinalFrameStaleClock();
    } else if (std::strcmp(argv[1], "power_participant_four_slot_names") == 0) {
        powerParticipantFourSlotNames();
    } else if (std::strcmp(argv[1], "power_sim_battery_boundary") == 0) {
        powerSimBatteryBoundary();
    } else if (std::strcmp(argv[1], "power_low_battery_real_zero_mv") == 0) {
        powerLowBatteryRealZeroMv();
    } else if (std::strcmp(argv[1], "power_sim_battery_reinject") == 0) {
        powerSimBatteryReinject();
    } else if (std::strcmp(argv[1], "power_oled_usb_late_u3_final_frame_hold") == 0) {
        powerOledUsbLateU3FinalFrameHold();
    } else if (std::strcmp(argv[1], "power_sim_battery_redundant_off") == 0) {
        powerSimBatteryRedundantOff();
    } else if (std::strcmp(argv[1], "power_log_drain") == 0) {
        powerLogDrain();
    } else if (std::strcmp(argv[1], "power_log_drain_after_long_net") == 0) {
        powerLogDrainAfterLongNetQuiesce();
    } else if (std::strcmp(argv[1], "power_low_battery") == 0) {
        powerLowBattery();
    } else if (std::strcmp(argv[1], "power_battery_charger_polling") == 0) {
        powerBatteryChargerPolling();
    } else if (std::strcmp(argv[1], "power_battery_usb_adc_safety") == 0) {
        powerBatteryUsbAdcSafety();
    } else if (std::strcmp(argv[1], "power_battery_stat_pin") == 0) {
        powerBatteryStatPin();
    } else if (std::strcmp(argv[1], "power_battery_read_failure") == 0) {
        powerBatteryReadFailure();
    } else if (std::strcmp(argv[1], "power_low_battery_unknown_usb") == 0) {
        powerLowBatteryInhibited(app::board::BootMode::kNormal);
    } else if (std::strcmp(argv[1], "power_low_battery_standby") == 0) {
        powerLowBatteryInhibited(app::board::BootMode::kChargeStandby);
    } else if (std::strcmp(argv[1], "power_battery_median") == 0) {
        powerBatteryMedian();
    } else if (std::strcmp(argv[1], "power_battery_freshness") == 0) {
        powerBatteryFreshness();
    } else if (std::strcmp(argv[1], "power_busy_at_cut") == 0) {
        powerBusyAtCut();
    } else if (std::strcmp(argv[1], "power_timeout_recovery") == 0) {
        powerTimeoutRecovery();
    } else if (std::strcmp(argv[1], "power_phone_whitelist_closed") == 0) {
        powerPhoneWhitelist(false);
    } else if (std::strcmp(argv[1], "power_phone_whitelist_admitted") == 0) {
        powerPhoneWhitelist(true);
    } else if (std::strcmp(argv[1], "power_bt_pause") == 0) {
        powerBtPause();
    } else if (std::strcmp(argv[1], "power_no_reopen") == 0) {
        powerNoReopen(false);
    } else if (std::strcmp(argv[1], "power_fence_timeout") == 0) {
        powerNoReopen(true);
    } else if (std::strcmp(argv[1], "storage_startup") == 0) {
        storageStartup();
    } else if (std::strcmp(argv[1], "phone_nvs_readback") == 0) {
        phoneNvsReadback();
    } else if (std::strcmp(argv[1], "phone_http_v0_readback") == 0) {
        phoneHttpV0Readback();
    } else if (std::strcmp(argv[1], "rtcm_concurrent_sources") == 0) {
        rtcmConcurrentSources();
    } else if (std::strcmp(argv[1], "mqtt_persistence") == 0) {
        mqttPersistence();
    } else if (std::strcmp(argv[1], "phone_pair_policy") == 0) {
        phonePairPolicy();
    } else if (std::strcmp(argv[1], "pair_policy_persistence") == 0) {
        pairPolicyPersistence();
    } else if (std::strcmp(argv[1], "net_lost_persistence") == 0) {
        netLostPersistence();
    } else if (std::strcmp(argv[1], "cfg_transactions") == 0) {
        cfgTransactions();
    } else if (std::strcmp(argv[1], "bearer_staged_config") == 0) {
        bearerStagedConfig();
    } else if (std::strcmp(argv[1], "pin_provision") == 0) {
        pinProvision();
    } else if (std::strcmp(argv[1], "nvs_power_loss_fuzzer") == 0) {
        nvsPowerLossFuzzer();
    } else if (std::strcmp(argv[1], "speaker_session") == 0) {
        speakerSession();
    } else if (std::strcmp(argv[1], "speaker_status_encode") == 0) {
        speakerStatusEncode();
    } else if (std::strcmp(argv[1], "ntrip_record_persistence") == 0) {
        ntripRecordPersistence();
    } else if (std::strcmp(argv[1], "wifi_net_enable") == 0) {
        wifiNetEnable();
    } else if (std::strcmp(argv[1], "wifi_mqtt_allowed") == 0) {
        wifiMqttAllowed();
    } else if (std::strcmp(argv[1], "mqtt_ca") == 0) {
        wifiMqttAllowed(true);
    } else if (std::strcmp(argv[1], "mqtt_ca_stream_tls") == 0) {
        wifiMqttAllowed(true, true);
    } else if (std::strcmp(argv[1], "mqtt_ca_stream_plain") == 0) {
        wifiMqttAllowed(false, true);
    } else if (std::strcmp(argv[1], "http_probe_net") == 0) {
        httpProbeThroughNet();
    } else if (std::strcmp(argv[1], "net_settings_persistence") == 0) {
        netSettingsPersistence();
    } else if (std::strcmp(argv[1], "net_wake") == 0) {
        netWake();
    } else if (std::strcmp(argv[1], "net_log_words") == 0) {
        netLogWords();
    } else if (std::strcmp(argv[1], "phone_ntrip_query_writeback") == 0) {
        phoneNtripQueryWriteback();
    } else if (std::strcmp(argv[1], "phone_mqtt_config") == 0) {
        phoneMqttConfig();
    } else if (std::strcmp(argv[1], "phone_http_server_v1") == 0) {
        phoneHttpServerV1();
    } else if (std::strcmp(argv[1], "phone_ca") == 0) {
        phoneCa();
    } else if (std::strcmp(argv[1], "phone_ntrip_table") == 0) {
        phoneNtripTable();
    } else if (std::strcmp(argv[1], "ntrip_table_reopen") == 0) {
        ntripTableReopen();
    } else if (std::strcmp(argv[1], "phone_gsm_config") == 0) {
        phoneGsmConfig();
    } else if (std::strcmp(argv[1], "nav_lte_prewarm") == 0) {
        navLteSessionPrewarm();
    } else if (std::strcmp(argv[1], "early_config_0") == 0) {
        earlyConfig(0U, true);
    } else if (std::strcmp(argv[1], "early_config_2") == 0) {
        earlyConfig(2U, true);
    } else if (std::strcmp(argv[1], "early_config_3") == 0) {
        earlyConfig(3U, true);
    } else if (std::strcmp(argv[1], "early_config_nvs_failure") == 0) {
        earlyConfig(0U, false);
    } else if (std::strcmp(argv[1], "factory_reset") == 0) {
        factoryReset();
    } else if (std::strcmp(argv[1], "pairing_window") == 0) {
        pairingWindow();
    } else if (std::strcmp(argv[1], "web_s2_storage_bt") == 0) {
        webS2StorageBt();
    } else if (std::strcmp(argv[1], "device_name") == 0) {
        deviceName();
    } else if (std::strcmp(argv[1], "device_name_bare") == 0) {
        checkDevInfoProduct(&main_host_check::kBareBoard, "BARE", "V1.1.0", "5002D");
    } else if (std::strcmp(argv[1], "device_name_unknown") == 0) {
        checkDevInfoProduct(nullptr, "RTK", "UNKNOWN", "NONE");
    } else if (std::strcmp(argv[1], "device_name_null_hw") == 0) {
        constexpr app::board::Profile kMissingHwVersion{.product = "TEST",
                                                        .hardwareVersion = nullptr};
        checkDevInfoProduct(&kMissingHwVersion, "TEST", "UNKNOWN", "NONE");
    } else if (std::strcmp(argv[1], "factory_pn_write") == 0) {
        factoryPnWrite();
    } else if (std::strcmp(argv[1], "hardware_status_cellular") == 0) {
        checkHardwareStatusAndFormat();
    } else if (std::strcmp(argv[1], "phone_snpn_hw_flags") == 0) {
        phoneSnPnHwFlags();
    } else if (std::strcmp(argv[1], "system_hw_report_log") == 0) {
        systemHwReportLog();
    } else if (std::strcmp(argv[1], "credit_window") == 0) {
        creditWindow();
    } else if (std::strcmp(argv[1], "rx_fairness") == 0) {
        rxFairness();
    } else if (std::strcmp(argv[1], "rx_fast_partial") == 0) {
        rxFastPartial();
    } else if (std::strcmp(argv[1], "rx_tick_budget") == 0) {
        rxTickBudget();
    } else if (std::strcmp(argv[1], "rx_wake_level_recheck") == 0) {
        rxWakeLevelRecheck();
    } else if (std::strcmp(argv[1], "rx_512_partial_and_pause_isolation") == 0) {
        rx512PartialAndPauseIsolation();
    } else if (std::strcmp(argv[1], "rtcm_pipe_direct_and_io_stats") == 0) {
        rtcmPipeDirectAndIoStats();
    } else if (std::strcmp(argv[1], "rtcm_mix") == 0) {
        rtcmMix();
    } else if (std::strcmp(argv[1], "rtcm_roles") == 0) {
        rtcmRoles();
    } else if (std::strcmp(argv[1], "rtcm_replay_budget") == 0) {
        rtcmReplayBudget();
    } else if (std::strcmp(argv[1], "rtcm_reset_lifecycle") == 0) {
        rtcmResetLifecycle();
    } else if (std::strcmp(argv[1], "rtcm_byte_budget") == 0) {
        rtcmByteBudget();
    } else if (std::strcmp(argv[1], "lifecycle_application") == 0) {
        lifecycleApplication();
    } else {
        return 2;
    }
    std::fputs(s_failures ? "FAIL " : "PASS ", stdout);
    std::puts(argv[1]);
    return s_failures ? 1 : 0;
}
