// 启动任务读取早期配置并记录启动尝试；放行后由 kLink 标记稳定。
// NVS 访问可阻塞，非 ISR。
#include "app/BootConfig.hpp"

#include <cinttypes>
#include <algorithm>
#include <array>
#include <limits>
#include <optional>

#include "AppContext.hpp"
#include "NvsStore.h"
#include "NvsStoreHwRev.h"
#include "board/PinOverrideStore.hpp"
#include "app/BootGuard.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "modules/storage/StoreWriteGate.hpp"

extern "C" {
#include "nvs.h"
}

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#include "esp_system.h"
#include "modules/ota/OtaRuntime.hpp"
#include "sdkconfig.h"
#endif

#include "modules/debug/DebugKeys.hpp"
#if RTK_GNSS_ENABLED
#include "modules/gnss/GnssKeys.hpp"
#endif
#if RTK_CELLULAR_ENABLED
#include "modules/net/NetStore.hpp"
#endif

namespace app {
namespace {

constexpr fw::StoreKey kFailsKey{.ns = "boot",
                                 .key = "fails",
                                 .type = fw::StoreType::kU8,
                                 .maxSize = sizeof(uint8_t),
                                 .max = std::numeric_limits<uint8_t>::max(),
                                 .help = "consecutive incomplete boots"};
constexpr fw::StoreKey kStateKey{.ns = "boot",
                                 .key = "state",
                                 .type = fw::StoreType::kU8,
                                 .maxSize = sizeof(uint8_t),
                                 .max = 3U,
                                 .help = "boot guard flags: bit0 stable, bit1 recovery"};
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
constexpr bool kRecoveryAvailable = true;
#else
constexpr bool kRecoveryAvailable = false;
#endif
#if defined(CONFIG_RTK_BOOT_STABLE_S)
constexpr uint32_t kStableSeconds = CONFIG_RTK_BOOT_STABLE_S;
#else
constexpr uint32_t kStableSeconds = 30U;
#endif
constexpr uint32_t kStableMs = kStableSeconds * 1000U;

#if defined(ESP_PLATFORM)
// volatile 读写必须实际到达跨复位保留区；上电及校验不符时忽略旧值。
RTC_NOINIT_ATTR constinit volatile uint32_t s_guard_value{};
RTC_NOINIT_ATTR constinit volatile uint32_t s_guard_check{};
#endif
// 启动任务先写入状态；kLink 在 kRunning 的 acquire 之后独占访问并只标记一次。
constinit boot_guard::State s_guard_state{};
constinit std::optional<uint32_t> s_running_since{};
constinit std::optional<board::Profile> s_effective_profile{};
constinit board::pins::Record s_trial{};

/** @brief 映射本次复位原因。 @retval 启动保底使用的类型。 @note 启动任务，非 ISR。 */
boot_guard::ResetKind bootResetKind() noexcept
{
#if defined(ESP_PLATFORM)
    const auto reason = esp_reset_reason();
    if (reason == ESP_RST_SW) {
        return boot_guard::ResetKind::kSoftware;
    }
    if (reason != ESP_RST_POWERON) {
        return boot_guard::ResetKind::kFault;
    }
#endif
    return boot_guard::ResetKind::kPowerOn;
}

/**
 * @brief 读取 boot 命名空间中的 u8 键并记录存储错误。
 * @param key: 配置键。
 * @param value: 读取结果；键未配置时写入零。
 * @retval ESP_OK 或读取错误，含 ESP_ERR_NVS_NOT_FOUND。
 * @note 启动任务，可阻塞，非 ISR。
 */
esp_err_t readBootValue(const fw::StoreKey &key, uint8_t &value) noexcept
{
    uint32_t saved = 0U;
    const auto err = store::readValue(key, saved);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        FW_LOGW(fw::TraceCat::kStore, "Could not load boot/%.*s: %s",
                static_cast<int>(key.key.size()), key.key.data(), esp_err_to_name(err));
    }
    // 按目录中的 u8 类型读取，转换无损。
    value = static_cast<uint8_t>(saved);
    return err;
}

/** @brief 读取启动状态。 @retval NVS 状态，缺少有效计数时为空。 @note 启动任务，可阻塞，非 ISR。 */
std::optional<boot_guard::State> readBootState() noexcept
{
    uint8_t count = 0U;
    if (readBootValue(kFailsKey, count) != ESP_OK) {
        return std::nullopt;
    }
    uint8_t flags = 0U;
    const auto err = readBootValue(kStateKey, flags);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        return std::nullopt;
    }
    // 旧固件只有 boot/fails；缺少标志键时按从未标记稳定处理。
    return boot_guard::decodeState(count, flags);
}

/**
 * @brief 写入 boot 命名空间中的 u8 键并记录存储错误。
 * @param key: 配置键。
 * @param value: 待写的计数或标志。
 * @note 启动任务或 kLink，可阻塞，非 ISR。
 */
void writeBootValue(const fw::StoreKey &key, uint8_t value) noexcept
{
    const auto err = store::writeValue(key, value);
    if (err != ESP_OK) {
        FW_LOGW(fw::TraceCat::kStore, "Could not write boot/%.*s=%u: %s",
                static_cast<int>(key.key.size()), key.key.data(), static_cast<unsigned>(value),
                esp_err_to_name(err));
    }
}

/**
 * @brief 更新本次启动状态及可用的持久化副本。
 * @param config: 启动配置，提供 NVS 可用性。
 * @param state: 新计数和标志。
 * @note 放行前由启动任务调用，放行后仅 kLink 调用；可阻塞，非 ISR。
 */
void persistBootState(const BootConfig &config, boot_guard::State state) noexcept
{
    s_guard_state = state;
#if defined(ESP_PLATFORM)
    const auto record = boot_guard::encodeRtc(state);
    s_guard_value = record.value;
    s_guard_check = record.check;
#endif
    if (!config.userNvsReady) {
        return;
    }
    const auto flags = boot_guard::encodeFlags(state);
    // 启动时先撤销旧稳定标志，避免在两键写入间复位时误把新计数当作稳定。
    if (!state.stable) {
        writeBootValue(kStateKey, flags);
    }
    writeBootValue(kFailsKey, state.count);
    if (state.stable) {
        writeBootValue(kStateKey, flags);
    }
}

#if defined(ESP_PLATFORM)
/**
 * @brief 尝试切换 OTA 槽，成功时持久化切槽标志并重启。
 * @param config: 启动配置，提供 NVS 可用性。
 * @note 仅启动任务调用，可访问 Flash，非 ISR。切槽失败时调用方继续使用安全默认。
 */
void trySwitchBootSlot(const BootConfig &config) noexcept
{
    esp_app_desc_t desc{};
    const auto result = ota::switchToOther(desc);
    if (result == ota::SwitchResult::kOk) {
        persistBootState(config, {.count = boot_guard::kSwitchMark});
        const auto version = ota::imageText(desc.version);
        // 版本字段为镜像描述符内的定长数组，长度可无损转为 int。
        FW_LOGW(fw::TraceCat::kStore, "Boot guard switching OTA slot to version %.*s",
                static_cast<int>(version.size()), version.data());
        esp_restart();
    }
    FW_LOGW(fw::TraceCat::kStore, "Boot guard could not switch OTA slot (%u)",
            static_cast<unsigned>(result));
}
#endif

/** 覆盖处理结果。停用写入失败时保留试运行失败数，下一次启动重试停用。 */
enum class PinBootResult : uint8_t { kContinue, kSetup, kRetryDisable };

/** @brief 持久化试运行或停用决定。 @param[in,out] record: 覆盖记录。 @param action: 本次决定。 @param failures: 已结算的试运行失败数。 @return 停用写入失败时需要在下次启动重试。 */
PinBootResult persistPinTrial(board::pins::Record &record, board::pins::BootAction action,
                              uint8_t failures) noexcept
{
    using namespace board::pins;
    if (action == BootAction::kDisable) {
        record.state = State::kDisabled;
        record.attempts = 0U;
        if (!save(record)) {
            record.state = State::kInvalid;
        }
        FW_LOGW(fw::TraceCat::kStore, "pins trial failed; state=%s", stateName(record.state));
        return record.state == State::kInvalid ? PinBootResult::kRetryDisable
                                               : PinBootResult::kSetup;
    }
    // 在套用前提交试运行次数，BootGuard 写入失败或此后掉电也不会丢失次数。
    record.attempts = boot_guard::nextCount(failures);
    if (!save(record)) {
        record.state = State::kInvalid;
        return PinBootResult::kSetup;
    }
    s_trial = record;
    FW_LOGI(fw::TraceCat::kStore, "pins pending trial %u/%u",
            static_cast<unsigned>(record.attempts),
            static_cast<unsigned>(boot_guard::kSafeThreshold));
    return PinBootResult::kContinue;
}

/** @brief 选择配置模式的板型，保留产品身份和 P2 电源路径。 @param defaults: 产品默认配置。 @return 配置模式使用的板型。 */
const board::Profile *setupPinProfile(const board::Profile *defaults) noexcept
{
    if (defaults == nullptr) {
        return nullptr;
    }
    auto &setup = s_effective_profile.emplace();
    setup.id = defaults->id;
    setup.name = defaults->name;
    setup.product = defaults->product;
    setup.hardwareVersion = defaults->hardwareVersion;
    setup.batteryAdcGpio = defaults->batteryAdcGpio;
    setup.powerHold = defaults->powerHold;
    setup.powerKey = defaults->powerKey;
    setup.charger = defaults->charger;
    setup.safeOutputs = defaults->safeOutputs;
    return &setup;
}

/** @brief 加载默认值与覆盖。 @param app: 启动上下文。 @param[in,out] previous: 已结算的失败数。 @param tier: 原 BootGuard 档位。 @param cancelTrial: 软件重启是否可撤销一次试运行。 @return 本次启动处理结果。 */
PinBootResult preparePinProfile(AppContext &app, uint8_t &previous, boot_guard::Tier tier,
                                bool cancelTrial) noexcept
{
    using namespace board::pins;
    app.pinDefaults = app.boardProfile;
    s_trial = {};
    auto &candidate = s_effective_profile.emplace();
    if (app.pinDefaults != nullptr) {
        std::array<char, NVS_STORE_HW_REV_MAX + 1U> revision{};
        if (nvs_store_get_hw_rev(revision.data(), revision.size()) == ESP_OK) {
            app.pinDefaults = board::byRevision(app.pinDefaults, revision.data());
        }
    }
    // cfg 不可用时也读取系统 NVS 的备份，避免直接用默认引脚启动改线板。
    auto record = validated(app.pinDefaults, &candidate);
    const bool blocked = app.firstConfig || tier == boot_guard::Tier::kRecovery ||
                         tier == boot_guard::Tier::kSwitchSlot ||
                         app.bootMode == board::BootMode::kChargeStandby;
    const auto failures = cancelTrial ? std::min(previous, record.attempts) : record.attempts;
    const auto action = bootAction(record, failures, blocked);
    auto result = PinBootResult::kContinue;
    if (action == BootAction::kDisable || action == BootAction::kTrial) {
        previous = failures;
        result = persistPinTrial(record, action, failures);
    }
    if (record.state == State::kInvalid) {
        FW_LOGW(fw::TraceCat::kStore, "pins invalid; entering first config");
    }
    app.pinBootState = record.state;
    app.firstConfig = app.firstConfig || requiresSetup(record.state);
    app.pinsApplied =
        !app.firstConfig && (action == BootAction::kTrial || action == BootAction::kApply);
    app.boardProfile = app.firstConfig ? setupPinProfile(app.pinDefaults)
                                       : (app.pinsApplied ? &candidate : app.pinDefaults);
    return app.firstConfig && result == PinBootResult::kContinue ? PinBootResult::kSetup : result;
}

/**
 * @brief 结算上一次启动，记录本次尝试并应用保底档位。
 * @param app: 接收计数、安全默认与恢复模式的启动上下文。
 * @note 仅启动任务调用，可阻塞；切槽成功时立即重启。
 */
void recordBootAttempt(AppContext &app) noexcept
{
    using boot_guard::Tier;
    auto &config = app.bootConfig;
    const auto reset = bootResetKind();
#if defined(ESP_PLATFORM)
    const auto rtc = (reset == boot_guard::ResetKind::kPowerOn)
                         ? std::nullopt
                         : boot_guard::decodeRtc(s_guard_value, s_guard_check);
#else
    constexpr std::optional<boot_guard::State> rtc{};
#endif
    const auto nvs = config.userNvsReady ? readBootState() : std::nullopt;
    const auto last = boot_guard::merge(nvs, rtc);
    uint8_t previous = boot_guard::previousFailures(reset, last);
    const auto originalTier = boot_guard::tierFor(previous, kRecoveryAvailable);
    // 普通恢复不会标记稳定。此组合让配置模式中的软件重启保留停用决定。
    const auto isRetryDisable = [](const std::optional<boot_guard::State> &state) noexcept {
        return state.has_value() && state->stable && state->recovery;
    };
    const auto pins = preparePinProfile(app, previous, originalTier,
                                        reset == boot_guard::ResetKind::kSoftware &&
                                            !isRetryDisable(rtc) && !isRetryDisable(nvs));
    if (pins != PinBootResult::kContinue) {
        // 首次配置不累加计数，覆盖故障也不进入 OTA 切槽或恢复档。
        config.previousFailures = previous;
        config.safeDefaults = previous >= boot_guard::kSafeThreshold;
        app.recoveryMode = false;
        persistBootState(config,
                         {.stable = true, .recovery = pins == PinBootResult::kRetryDisable});
        return;
    }
    const auto tier = boot_guard::tierFor(previous, kRecoveryAvailable);
    config.previousFailures = previous;
    config.safeDefaults = tier != Tier::kNormal;
    app.recoveryMode = tier == Tier::kRecovery;
    persistBootState(config,
                     boot_guard::attemptState(previous, app.recoveryMode,
                                              app.bootMode == board::BootMode::kChargeStandby));

#if defined(ESP_PLATFORM)
    if (tier == Tier::kSwitchSlot) {
        trySwitchBootSlot(config);
    }
#endif
    if (previous != 0U) {
        FW_LOGI(fw::TraceCat::kStore, "Previous boot did not complete (%u)",
                static_cast<unsigned>(previous));
    }
    if (app.recoveryMode) {
        FW_LOGE(fw::TraceCat::kStore,
                "boot failed %u times, entering recovery mode (Wi-Fi OTA only)",
                static_cast<unsigned>(previous));
    } else if (config.safeDefaults) {
        FW_LOGW(fw::TraceCat::kStore, "Boot failed %u times, using default settings",
                static_cast<unsigned>(previous));
    }
}

/**
 * @brief 读取并校验一个早期标量，记录 C1 摘要使用的加载计数。
 * @param key: NVS 目录键，范围为非负数。
 * @param value: 缺省值，读取成功时覆盖。
 * @param counts: 该组的加载计数。
 * @param valid: 可空的附加离散值检查。
 * @note 启动任务，可阻塞，非 ISR。
 */
void readEarlyValue(const fw::StoreKey &key, uint32_t &value, StoreLoadCounts &counts,
                    bool (*valid)(uint32_t) noexcept = nullptr) noexcept
{
    uint32_t saved = 0U;
    const auto err = store::readValue(key, saved);
    // 此处只处理静态目录中范围非负的无符号键。
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ++counts.defaults;
    } else if (err != ESP_OK) {
        ++counts.failed;
        FW_LOGW(fw::TraceCat::kStore, "Could not load %.*s/%.*s: %s",
                static_cast<int>(key.ns.size()), key.ns.data(), static_cast<int>(key.key.size()),
                key.key.data(), esp_err_to_name(err));
    } else if (saved < static_cast<uint32_t>(key.min) || saved > static_cast<uint32_t>(key.max) ||
               (valid != nullptr && !valid(saved))) {
        ++counts.failed;
        FW_LOGW(fw::TraceCat::kStore, "Could not load %.*s/%.*s: invalid value %" PRIu32,
                static_cast<int>(key.ns.size()), key.ns.data(), static_cast<int>(key.key.size()),
                key.key.data(), saved);
    } else {
        value = saved;
        ++counts.saved;
    }
}

/**
 * @brief 只在允许加载用户配置时读取早期目录键。
 * @param config: 保存已校验的早期数值与摘要计数。
 * @note 启动任务，可阻塞，非 ISR。
 */
void readEarlyKeys(BootConfig &config) noexcept
{
    auto &counts = config.debugCounts;
    uint32_t seconds = 0U;
    readEarlyValue(debug::kKeys[debug::kIdxMask], config.traceMask, counts);
    readEarlyValue(debug::kKeys[debug::kIdxReport], seconds, counts);
    readEarlyValue(debug::kKeys[debug::kIdxHex], config.hexMask, counts);
    readEarlyValue(debug::kKeys[debug::kIdxLogLevel], config.logLevels, counts);
    // dbg/report 的上限为 3600 秒，转换无损。
    config.reportSeconds = static_cast<uint16_t>(seconds);
#if RTK_CELLULAR_ENABLED
    config.netEnable = net_store::loadEnable();
#endif
#if RTK_GNSS_ENABLED
    readEarlyValue(gnss_store::kConfigKeys.back(), config.gnssBaud, config.baudCounts,
                   [](uint32_t baud) noexcept {
                       return gnss_store::validUserBaud(baud) ||
                              baud == CONFIG_RTK_GNSS_DEFAULT_BAUD;
                   });
#endif
}

} // namespace

void loadEarlyConfig(AppContext &app, esp_err_t nvsStatus) noexcept
{
    s_running_since.reset();
    auto &config = app.bootConfig;
    config = BootConfig{.logLevels = fw::kLogLevelsDefault, .newerLayout = config.newerLayout};
    config.userNvsReady = nvsStatus == ESP_OK;
    if (!config.userNvsReady) {
        FW_LOGE(fw::TraceCat::kStore, "store init failed: %s, using defaults",
                esp_err_to_name(nvsStatus));
    }
    recordBootAttempt(app);
    if (config.userNvsReady && !config.safeDefaults) {
        readEarlyKeys(config);
    }

    fw::traceSetMask(config.traceMask);
    fw::logSetHexMask(config.hexMask);
    fw::logSetLevels(config.logLevels);
#if FW_TRACE_ENABLED
    app.debug.applyBootReport(config.reportSeconds);
#endif
}

/** @brief 确认本次实际运行的待生效记录。 @param app: 本次启动上下文。 @return 写门禁忙时返回 false，交给下一轮重试。 */
static bool confirmPinTrial(const AppContext &app) noexcept
{
    if (!app.pinsApplied || s_trial.state != board::pins::State::kPending ||
        board::pins::load() != s_trial) {
        return true;
    }
    const store::WriteGuard guard{};
    if (!guard.active()) {
        return false;
    }
    if (!board::pins::save({.items = s_trial.items, .state = board::pins::State::kActive})) {
        FW_LOGW(fw::TraceCat::kStore, "stable boot could not confirm pins trial");
    }
    return true;
}

void pollBootStable(uint32_t nowMs) noexcept
{
    const auto &app = appContext();
    // 充电待机不计入也不清除计数：启动时未递增，在此标记稳定会抹掉此前普通启动的失败记录。
    if (app.bootPhase.load(std::memory_order_acquire) != BootPhase::kRunning || app.recoveryMode ||
        app.bootMode == board::BootMode::kChargeStandby || s_guard_state.stable) {
        return;
    }
    if (!s_running_since.has_value()) {
        s_running_since = nowMs;
        return;
    }
    if ((nowMs - *s_running_since < kStableMs) || !confirmPinTrial(app)) {
        return;
    }
    auto stable = s_guard_state;
    stable.stable = true;
    persistBootState(app.bootConfig, stable);
    FW_LOGI(fw::TraceCat::kStore, "boot stable, failure count cleared");
}

void prepareBootGuardStandbyWake() noexcept
{
    // 按键唤醒走软件重启，结算时会撤销一次计数；充电待机启动未递增，此处补记，
    // 使唤醒后的正常启动仍得到待机前的失败次数，恢复档也不会因唤醒退出。
    persistBootState(appContext().bootConfig, boot_guard::standbyWakeState(s_guard_state.count));
}

} // namespace app
