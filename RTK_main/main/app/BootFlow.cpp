// 启动流程（ADR-0009）：有序步骤表、降级/回滚/停机处理、横幅与单行摘要、步骤记录查询。
// 线程：仅 app_main 的启动任务调用（boot()、各步骤函数）；非 ISR，可阻塞，启动期一次性完成。
// 启动完成后 s_boot_records 只读，供 `sys boot` 与 RTK_BOOT_VERBOSE 查询。
#include "app/App.hpp"
#include "modules/system/BufferMeasurements.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "esp_bt_device.h"
#include "esp_bt.h"
#include "esp_core_dump.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "fw/Log.hpp"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if defined(CONFIG_SPIRAM)
#include "esp_psram.h"
#endif

#include "app/BootBuffers.hpp"
#include "NvsStore.h"
#include "NvsStoreBoot.h"
#include "app/BootFaults.hpp"
#include "app/BootReport.hpp"
#include "app/BootReasons.hpp"
#include "app/ConsoleProfile.hpp"
#include "board/BoardProfile.hpp"
#include "board/BoardStartup.hpp"
#include "core/Types.hpp"
#include "modules/ca/CaStore.hpp"
#include "modules/ota/OtaPolicy.hpp"
#include "modules/ota/OtaRuntime.hpp"
#include "modules/storage/LegacyMigration.hpp"
#include "support/ConsoleSupport.hpp"
#include "support/ResetReason.hpp"

namespace {

#if defined(CONFIG_RTK_BOOT_VERBOSE) && CONFIG_RTK_BOOT_VERBOSE
constexpr bool kBootVerbose = true;
#else
constexpr bool kBootVerbose = false;
#endif
#ifdef CONFIG_RTK_BOOT_FAULT_STEP
constexpr const char *kFaultStep = CONFIG_RTK_BOOT_FAULT_STEP;
#else
constexpr const char *kFaultStep = "";
#endif

/** 每步采样堆水位用的能力掩码：只看内部 8 位可分配堆，与 DRAM 口径一致。 */
constexpr uint32_t kHeapCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
/** 微秒到毫秒的换算基数（esp_timer 分辨率为微秒）。 */
constexpr int64_t kUsPerMs = 1000;
/** 每 KB 的十位小数个数，用于打印 x.y KB。 */
constexpr uint32_t kTenthsPerKb = 10U;
constexpr uint32_t kBytesPerKb = 1024U;

/**
 * @brief 采样启动步骤使用的单调时钟
 * @retval 当前单调时间（毫秒）
 * @note 仅启动任务，非 ISR，不阻塞。
 */
uint32_t nowMsHook() noexcept
{
    // 启动至今的毫秒数远小于 uint32 上限（约 49 天），截断安全。
    return static_cast<uint32_t>(esp_timer_get_time() / kUsPerMs);
}

/**
 * @brief 采样内部 8-bit 堆容量
 * @retval 空闲、历史最小空闲与最大可分配块（字节）
 * @note 仅启动任务，非 ISR。
 */
app::BootHeap heapHook() noexcept
{
    app::BootHeap heap{};
    heap.freeBytes = heap_caps_get_free_size(kHeapCaps);
    heap.minBytes = heap_caps_get_minimum_free_size(kHeapCaps);
    heap.largestBytes = heap_caps_get_largest_free_block(kHeapCaps);
    return heap;
}

// NOLINTBEGIN(misc-const-correctness): step* 的 BootCtx & 形参由 BootStep::fn 签名固定
/**
 * @brief 安装日志直写通道、识别板型并设置安全输出
 * @param ctx: 启动上下文，本步不修改
 * @retval kOk 识别完成
 * @retval kAbsent 尚未写入 PN，由 radio 步骤进入首次配置
 * @retval kFail 识别或初始化失败
 * @note 仅启动任务，非 ISR。
 */
app::BootResult stepIdentify(app::BootCtx &ctx) noexcept
{
    static_cast<void>(ctx);
    static_cast<void>(app::installDirectLog()); // 重复安装时原通道仍可用。
    const auto result = app::board::identify(app::appContext().boardProfile);
    if (result == fw::Status::kNotFound) {
        return app::BootResult::kAbsent;
    }
    return fw::isOk(result) ? app::BootResult::kOk : app::BootResult::kFail;
}

/**
 * @brief 按已识别板型执行电源保持
 * @param ctx: 启动上下文，本步不修改
 * @retval kOk 电源保持成功或无需保持
 * @retval kFail 电源保持失败
 * @note 仅启动任务，可阻塞，非 ISR。
 */
app::BootResult stepPower(app::BootCtx &ctx) noexcept
{
    static_cast<void>(ctx);
    auto &self = app::appContext();
    const auto &profile = app::board::current();
    return fw::isOk(app::board::startupPower(profile.powerHold, profile.powerKey, profile.charger,
                                             self.bootMode, self.powerOnReason))
               ? app::BootResult::kOk
               : app::BootResult::kFail;
}

/**
 * @brief  启动步骤：横幅、复位原因与 flash 崩溃转储提示
 * @param  ctx: 启动上下文（未用）
 * @retval kOk 总是
 */
app::BootResult stepBanner(app::BootCtx &ctx) noexcept
{
    (void)ctx;
    const esp_reset_reason_t reason = esp_reset_reason();
    const char *name = app::resetReasonName(reason);
    const auto version = app::appVersion();
    const auto git = app::appGitRev();
    app::ota::ElfIdText elfBuf{};
    const auto elf = app::ota::elfIdText(esp_app_get_description()->app_elf_sha256, elfBuf);
    // 版本字段最多 32 B、git 短哈希与 ELF 前缀更短，精度转换无损。
    FW_LOGI(fw::TraceCat::kSys, "RTK_main %.*s git=%.*s elf=%.*s", static_cast<int>(version.size()),
            version.data(), static_cast<int>(git.size()), git.data(), static_cast<int>(elf.size()),
            elf.data());
    FW_LOGI(fw::TraceCat::kSys, "board %s, console profile %s", app::board::current().name,
            app::kConsoleProfileName);
    if ((reason == ESP_RST_PANIC) || (reason == ESP_RST_INT_WDT) || (reason == ESP_RST_TASK_WDT) ||
        (reason == ESP_RST_BROWNOUT)) {
        FW_LOGW(fw::TraceCat::kSys, "reset reason %s", name);
    } else {
        FW_LOGI(fw::TraceCat::kSys, "reset reason %s", name);
    }
#if defined(CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH)
    size_t address = 0U;
    size_t size = 0U;
    const esp_err_t dumpErr = esp_core_dump_image_get(&address, &size);
    if (dumpErr == ESP_OK) {
        // 转储大小受 64 KiB 分区限制，转换到 unsigned 安全。
        FW_LOGW(fw::TraceCat::kSys, "Core dump found, %u bytes", static_cast<unsigned>(size));
    }
#endif
    return app::BootResult::kOk;
}

/**
 * @brief 为启动期 NVS 恢复与布局迁移临时借用内部 8-bit 堆，返回前立即归还。
 * @param recover: 负责只读备份、擦除、恢复或迁移的回调。
 * @retval 回调执行结果；无法分配时回调按空缓冲走降级路径。
 * @note 仅启动任务（seal 之前），避免在 IDF 3584 B main 栈上放置大缓冲或 BootArena 台账。
 */
esp_err_t withNvsBootScratch(nvs_store_recover_fn recover) noexcept
{
    auto *const bytes = static_cast<uint8_t *>(
        heap_caps_calloc(1U, NVS_STORE_EEPROM_MAX, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    const esp_err_t result =
        bytes != nullptr ? recover(bytes, NVS_STORE_EEPROM_MAX) : recover(nullptr, 0U);
    if (bytes != nullptr) {
        heap_caps_free(bytes);
    }
    return result;
}

/**
 * @brief 在分配前应用早期 NVS 配置并记录启动尝试。
 * @param ctx: 启动步骤上下文，本步不修改。
 * @retval kOk 总是，存储不可用时继续使用缺省。
 */
app::BootResult stepEarlyConfig(app::BootCtx &ctx) noexcept
{
    (void)ctx;
    static_cast<void>(app::installDirectLog()); // 新产品族 earlyConfig 先于 identify，幂等安装。
    nvs_store_set_boot_scratch(&withNvsBootScratch);
    nvs_store_set_boot_migration(&app::store::migrateLegacyEeprom);
    const auto nvsStatus = nvs_store_init();
    bool newerLayout = false;
    if (nvsStatus == ESP_OK) {
        newerLayout = app::store::migrateCfgLayout() == app::store::LayoutStatus::kNewer;
    }
    app::appContext().bootConfig.nvsStatus = nvsStatus;
    app::appContext().bootConfig.newerLayout = newerLayout;
    return app::BootResult::kOk;
}

/**
 * @brief 检查 PN 并决定本次是否进入首次配置模式（ADR-0032 §6）。
 * @param self: 启动上下文，写入 pnCheck 与 firstConfig。
 * @note 仅启动任务在 earlyConfig 之后调用，非 ISR。
 */
void checkProvision(app::AppContext &self) noexcept
{
    const app::board::Profile *matched = nullptr;
    self.pnCheck = app::board::checkStoredPn(matched);
    std::array<uint8_t, app::board::pn::kFieldBytes> pnRaw{};
    if (nvs_store_get_pn(pnRaw.data()) == ESP_OK) {
        self.bootPn = app::board::pn::parse(pnRaw);
    } else {
        self.bootPn = {};
    }
    std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
    const bool hasSn = nvs_store_get_sn(sn.data(), sn.size()) == ESP_OK;
    const auto provision =
        app::board::decideProvision(app::board::kProductFamily, self.pnCheck, hasSn);
    self.firstConfig = provision == app::board::Provision::kFirstConfig;
    if (provision == app::board::Provision::kWarnOnly) {
        FW_LOGW(fw::TraceCat::kSys, "pn %s: booting as shipped unit, please write the pn",
                app::board::pnCheckName(self.pnCheck));
    }
}

/**
 * @brief 消费射频请求并应用首次配置与恢复模式的 Wi-Fi 选择。
 * @param self: 本次启动档、首次配置与恢复标志。
 * @retval 选定的射频模式和请求原因。
 * @note 仅启动任务调用，非 ISR。
 */
app::RadioSelection selectBootRadio([[maybe_unused]] const app::AppContext &self) noexcept
{
    auto selection = app::consumeRadioRequest();
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
    if (self.recoveryMode && self.bootMode == app::board::BootMode::kNormal) {
        selection.mode = app::RadioMode::kWifiConfig;
        FW_LOGW(fw::TraceCat::kSys, "recovery mode: forcing Wi-Fi config");
    } else if (self.firstConfig && self.bootMode == app::board::BootMode::kNormal &&
               (selection.reason != app::RadioReason::kBootFault ||
                app::board::pins::requiresSetup(self.pinBootState))) {
        // PN 触发的首次配置沿用射频回落；改线板必须留在首次配置。
        selection = {app::RadioMode::kWifiConfig, app::RadioReason::kFirstConfig};
        FW_LOGW(fw::TraceCat::kSys, "pn %s: entering first config",
                app::board::pnCheckName(self.pnCheck));
    }
#endif
    return selection;
}

/**
 * @brief 消费一次性射频请求，选择启动模式并归还 Wi-Fi 配置模式的 BTDM 内存
 * @param ctx: 启动上下文，释放失败时写入诊断原因
 * @retval kOk 已选择启动模式
 * @retval kFail BTDM 内存释放失败，进入降级路径
 * @note 仅启动任务，非 ISR，在绑定和初始化蓝牙之前调用。
 * @note kWifiConfig 释放控制器和 Bluedroid 后，本次启动禁止调用蓝牙栈 API。
 */
app::BootResult stepRadio(app::BootCtx &ctx) noexcept
{
    auto &self = app::appContext();
    checkProvision(self);
    app::loadEarlyConfig(self, self.bootConfig.nvsStatus);
    if constexpr (app::board::kProductFamily != app::board::ProductFamily::kP24m) {
        if (!self.firstConfig && !self.recoveryMode) {
            static_cast<void>(app::board::applySafeOutputs(app::board::current()));
        }
    }
    if (self.bootMode == app::board::BootMode::kChargeStandby) {
        static_cast<void>(ctx);
        FW_LOGI(fw::TraceCat::kSys, "radio skipped (charge standby)");
        return app::BootResult::kSkipped;
    }
    if (self.pinsApplied && self.pinDefaults != nullptr) {
        static_cast<void>(
            app::board::initMovedIndicators(*self.pinDefaults, app::board::current()));
    }
    const auto selection = selectBootRadio(self);
    self.radioMode = selection.mode;
    self.radioReason = selection.reason;
    FW_LOGI(fw::TraceCat::kSys, "radio=%s reason=%s", app::radioModeName(selection.mode),
            app::radioReasonName(selection.reason));
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
    if (selection.mode == app::RadioMode::kWifiConfig) {
        const esp_err_t error = esp_bt_mem_release(ESP_BT_MODE_BTDM);
        if (error != ESP_OK) {
            FW_LOGE(fw::TraceCat::kSys, "release BTDM memory failed: %s", esp_err_to_name(error));
            ctx.reason = app::boot_reason::kReleaseBtMemory;
            return app::BootResult::kFail;
        }
    }
#else
    static_cast<void>(ctx);
#endif
    return app::BootResult::kOk;
}

/**
 * @brief  启动步骤：绑定数据主题共享锁与执行器指针（启动顺序：contexts 先于 console）
 * @param  ctx: 启动上下文（未用）
 * @retval kOk 总是
 */
app::BootResult stepContexts(app::BootCtx &ctx) noexcept
{
    (void)ctx;
    app::AppContext &self = app::appContext();
    self.bindContexts();
    app::bindExecutors();
    self.data.init();
    if (!app::startHeapPhaseSampling()) {
        FW_LOGW(fw::TraceCat::kSys, "heap phase idle hook unavailable");
    }
    return app::BootResult::kOk;
}

/**
 * @brief 按构建档位准备控制台，保留 NONE 档位的步骤记录
 * @param  ctx: 启动上下文（未用）
 * @retval kOk 成功；kFail 控制台初始化失败
 * @note   REPL 到 boot() 末尾才 run：此前提示符/IDF 提示语若先出现，会与后续各步骤日志交错。
 *         UART 驱动重装必须在业务任务启动前完成，所以 init 留在这里而不是挪到末尾。
 */
app::BootResult stepConsole(app::BootCtx &ctx) noexcept
{
    (void)ctx;
    if constexpr (app::kConsoleProfile == app::ConsoleProfile::kNone) {
        FW_LOGI(fw::TraceCat::kSys, "console disabled (profile none)");
        return app::BootResult::kOk;
    } else {
        return app::initConsole() ? app::BootResult::kOk : app::BootResult::kFail;
    }
}

/**
 * @brief  启动步骤：按固定 owner 顺序一次性分配数据通路与栈缓冲
 * @param  ctx: 启动上下文（读写 user/reason）
 * @retval kOk 成功；kFail 分配失败（原因已写 ctx.reason，未封存可回滚）
 */
app::BootResult stepAlloc(app::BootCtx &ctx) noexcept
{
    auto &bufs =
        *static_cast<app::BootBuffers *>(ctx.user); // user 只指向启动任务的栈上 BootBuffers。
    if (app::allocateBootBuffers(bufs)) {
        return app::BootResult::kOk;
    }
    // 分配器 abort 时已记下 boot_alloc:<owner>，步骤记录引用同一原因供日志与 sys boot 显示。
    ctx.reason = app::appContext().bootArena.reason();
    return app::BootResult::kFail;
}

/**
 * @brief  启动步骤：把缓冲交给各 C 驱动；失败时按 ADR-0011 §7 语义回滚已绑定部分
 * @param  ctx: 启动上下文（读写 user/reason）
 * @retval kOk 成功；kFail 绑定失败
 */
app::BootResult stepBind(app::BootCtx &ctx) noexcept
{
    auto &bufs = *static_cast<app::BootBuffers *>(ctx.user);
    const char *error = app::bindBootBuffers(bufs);
    if (error == nullptr) {
        return app::BootResult::kOk;
    }
    app::rollbackBootBindings(bufs, error);
    ctx.reason = error;
    return app::BootResult::kFail;
}

/**
 * @brief  启动步骤：封存分配器；失败时回滚绑定（SEALED 后无法释放块）
 * @param  ctx: 启动上下文（读 user，写 reason）
 * @retval kOk 成功；kFail 封存失败
 */
app::BootResult stepSeal(app::BootCtx &ctx) noexcept
{
    auto &bufs = *static_cast<app::BootBuffers *>(ctx.user);
    if (fw::isOk(app::appContext().bootArena.seal())) {
        return app::BootResult::kOk;
    }
    app::rollbackBootBindings(bufs, app::boot_reason::kAllocSeal);
    ctx.reason = app::boot_reason::kAllocSeal;
    return app::BootResult::kFail;
}

/**
 * @brief  启动步骤：安装 trace 全局 sink（编译关闭时记 kSkipped，不从表里删除）
 * @param  ctx: 启动上下文（未用）
 * @retval kOk 成功；kSkipped 未编译 trace；kFail sink 安装失败
 */
app::BootResult stepDebug(app::BootCtx &ctx) noexcept
{
    (void)ctx;
#if FW_TRACE_ENABLED
    // 所有绑定成功、封存后才安装全局 sink，回滚时不会留下悬空的日志引用。
    if (fw::isOk(app::appContext().debug.init())) {
        return app::BootResult::kOk;
    }
    ctx.reason = app::boot_reason::kDebugInit;
    return app::BootResult::kFail;
#else
    return app::BootResult::kSkipped;
#endif
}

/** 证书加载完成标志；静态存储，等待超时后迟到的任务仍可安全写入。 */
constinit std::atomic<bool> s_ca_loaded{false};

/** @brief 在临时任务栈校验启动证书，完成后置 s_ca_loaded。 */
void loadCaTask(void * /*arg*/) noexcept
{
    app::ca::load();
#if defined(CONFIG_RTK_CONSOLE_PROFILE_DEV)
    FW_LOGI(fw::TraceCat::kSys, "ca_load stack_hwm=%u B",
            static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
#endif
    s_ca_loaded.store(true, std::memory_order_release);
    vTaskDelete(nullptr);
}

/**
 * @brief 在临时任务中加载启动证书，并在有限时间内等待完成
 * @note 仅启动任务，至多阻塞 3 s，非 ISR。
 */
void loadCaBounded() noexcept
{
    // 与蓝牙证书作业同用 4 KiB 栈并显式绑核 core 0（同 main 任务），避免 mbedTLS 共用 main 栈。
    // 等待有上限：证书异常不得挡住启动，未完成时 CaStore 按“无证书”拒绝 TLS。
    constexpr uint32_t kCaStackBytes = 4096U;
    constexpr uint32_t kCaWaitMs = 3000U;
    if (xTaskCreatePinnedToCore(&loadCaTask, "ca_load", kCaStackBytes, nullptr,
                                tskIDLE_PRIORITY + 1U, nullptr, 0) == pdPASS) {
        const TickType_t begin = xTaskGetTickCount();
        while (!s_ca_loaded.load(std::memory_order_acquire)) {
            if ((xTaskGetTickCount() - begin) >= pdMS_TO_TICKS(kCaWaitMs)) {
                FW_LOGW(fw::TraceCat::kSys, "CA startup load: still running, boot continues");
                break;
            }
            vTaskDelay(1U);
        }
    } else {
        FW_LOGW(fw::TraceCat::kSys, "CA startup load: task allocation failed");
    }
}

/**
 * @brief  启动步骤：加载 NVS/SN；必须先于 BT 初始化，执行器再次 init 时为幂等
 * @param  ctx: 启动上下文（写 reason）
 * @retval kOk 成功；kFail 存储初始化失败
 */
app::BootResult stepStorage(app::BootCtx &ctx) noexcept
{
    if (fw::isOk(app::appContext().storage.init())) {
        loadCaBounded();
        return app::BootResult::kOk;
    }
    ctx.reason = app::boot_reason::kStorageInit;
    return app::BootResult::kFail;
}

/**
 * @brief  启动步骤：系统模块准备（SN/蓝牙名/策略，写 systemStatus）
 * @param  ctx: 启动上下文（未用）
 * @retval kOk 总是；失败不可恢复，交由后续步骤暴露
 */
app::BootResult stepSystem(app::BootCtx &ctx) noexcept
{
    (void)ctx;
    auto &self = app::appContext();
    self.system.prepare();
    if ((self.bootMode == app::board::BootMode::kNormal) &&
        (self.radioMode == app::RadioMode::kBluetooth)) {
        self.system.startBt();
    }
    return app::BootResult::kOk;
}

/**
 * @brief 在输出任务已创建时登记启动掩码
 * @param ctx: 启动上下文，launched 可追加 trace 位
 * @note 仅启动任务，非 ISR，不阻塞。
 * @note trace_out 任务在 debug 步骤已启动；进入任务启动阶段前计入 launched，失败停机时一并等待它停稳。
 */
void markTraceLaunched(app::BootCtx &ctx) noexcept
{
#if FW_TRACE_ENABLED
    if (app::appContext().debug.taskRunning()) {
        ctx.launched |= app::taskBit(app::BootTask::kTrace);
    }
#else
    (void)ctx;
#endif
}

/**
 * @brief 在 OLED 低优先级刷新任务已创建时登记启动掩码
 * @param ctx: 启动上下文，launched 可追加 oled 位
 * @note 仅启动任务，非 ISR，不阻塞。
 */
void markOledLaunched(app::BootCtx &ctx) noexcept
{
#if RTK_OLED_ENABLED
    if (app::appContext().oled.taskRunning()) {
        ctx.launched |= app::taskBit(app::BootTask::kOled);
    }
#else
    (void)ctx;
#endif
}

/**
 * @brief  启动步骤：链路执行器初始化、启动并等待首批模块就绪
 * @param  ctx: 启动上下文（读写 launched/reason/stopRequired）
 * @retval kOk 成功；kFail 启动失败（需停机回滚）
 */
app::BootResult stepLink(app::BootCtx &ctx) noexcept
{
    // 按启动回滚约束：从这里起任何失败（含 launched==0）都走 stopBootTasks，撤销 GNSS/SPP 启动状态。
    ctx.stopRequired = true;
    markTraceLaunched(ctx);
    const auto &bufs = *static_cast<app::BootBuffers *>(ctx.user);
    const char *error = app::startLink(bufs.linkStack, ctx.launched);
    markOledLaunched(ctx);
    if (error == nullptr) {
        return app::BootResult::kOk;
    }
    ctx.reason = error;
    return app::BootResult::kFail;
}

/**
 * @brief  启动步骤：IO 执行器（GNSS）；编译关闭时记 kSkipped
 * @param  ctx: 启动上下文（读写 launched/reason）
 * @retval kOk 成功；kFail 启动失败；kSkipped 跳过 GNSS（未编译、充电待机或恢复）
 */
app::BootResult stepIo(app::BootCtx &ctx) noexcept
{
#if RTK_GNSS_ENABLED
    const auto &self = app::appContext();
    if (self.bootMode == app::board::BootMode::kChargeStandby || self.recoveryMode ||
        app::board::current().gnss.uart < 0) {
        return app::BootResult::kSkipped;
    }
    const auto &bufs = *static_cast<app::BootBuffers *>(ctx.user);
    const char *error = app::startIo(bufs.ioStack, ctx.launched);
    if (error == nullptr) {
        return app::BootResult::kOk;
    }
    ctx.reason = error;
    return app::BootResult::kFail;
#else
    (void)ctx;
    return app::BootResult::kSkipped;
#endif
}

/**
 * @brief  启动步骤：4G 执行器（kNet）；仅 Feature::kCellular 板型的正常启动创建，其余记 kSkipped
 * @param  ctx: 启动上下文（读写 launched/reason）
 * @retval kOk 成功；kFail 启动失败；kSkipped 板型无 4G、非正常启动或恢复模式
 */
app::BootResult stepNet(app::BootCtx &ctx) noexcept
{
#if RTK_CELLULAR_ENABLED
    const auto &self = app::appContext();
    if ((self.bootMode != app::board::BootMode::kNormal) || self.recoveryMode ||
        !app::board::hasFeature(app::board::current(), app::board::Feature::kCellular) ||
        (app::board::current().cellular.uart < 0)) {
        return app::BootResult::kSkipped;
    }
    const auto &bufs = *static_cast<app::BootBuffers *>(ctx.user);
    if (bufs.netStack.empty() || bufs.netBlock.empty()) {
        ctx.reason = app::boot_reason::kNetInit;
        return app::BootResult::kFail;
    }
    const char *error = app::startNet(bufs.netStack, bufs.netBlock, ctx.launched);
    if (error == nullptr) {
        return app::BootResult::kOk;
    }
    ctx.reason = error;
    return app::BootResult::kFail;
#else
    (void)ctx;
    return app::BootResult::kSkipped;
#endif
}

/**
 * @brief  启动步骤：等待全部消费者到达启动屏障并放行
 * @param  ctx: 启动上下文（读写 reason/stopRequired）
 * @retval kOk 成功；kFail 屏障等待失败
 */
app::BootResult stepStarted(app::BootCtx &ctx) noexcept
{
    app::AppContext &self = app::appContext();
    ctx.stopRequired = true;
    markTraceLaunched(ctx);
    markOledLaunched(ctx);
    if (!app::waitStarted(app::taskBit(app::BootTask::kLink), app::kCoreStartWaitMs)) {
        ctx.reason = app::boot_reason::kTaskStartTimeout;
        return app::BootResult::kFail;
    }
    if (!app::waitStarted(ctx.launched, app::kOptionalStartWaitMs)) {
        // 各组件的失败已在对应步骤记录；此处不等迟到的任务，放行后它们自行进入轮询。
        FW_LOGW(fw::TraceCat::kSys, "optional tasks not ready, boot continues");
    }
    if (self.bootPhase.load(std::memory_order_acquire) != app::BootPhase::kStarting) {
        // 消费者在看门狗路径放弃了放行等待；不再进入 kRunning，按停机处理。
        ctx.stopRequired = true;
        return app::BootResult::kFail;
    }
    self.bootPhase.store(app::BootPhase::kRunning, std::memory_order_release);
    return app::BootResult::kOk;
}
// NOLINTEND(misc-const-correctness)

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): 与 BootStepsCheck 共用生产步骤表。
#define BOOT_STEP(name, fn, policy) app::BootStep{#name, &(fn), app::OnFail::policy},
constexpr std::array kBootSteps{
#include "app/BootStepList.inc"
};
#undef BOOT_STEP
static_assert(kBootSteps.size() <= app::kMaxBootSteps);
// 每个可跳过的步骤都要能上报，否则失败只留在启动日志里；例外项没有对应组件或由模块结果覆盖。
static_assert([] {
    for (const auto &step : kBootSteps) {
        const std::string_view name{step.name};
        const bool exempt = name == "banner" || name == "radio" || name == "system";
        if (step.onFail == app::OnFail::kContinue && !exempt && app::faultForStep(name) == 0U) {
            return false;
        }
    }
    return true;
}());

constinit std::array<app::BootRecord, std::size(kBootSteps)> s_boot_records{};
size_t s_boot_executed{};

/**
 * @brief 按已启动的消费者决定停机或回滚
 * @param ctx: 启动上下文，携带任务掩码与外供缓冲
 * @param reason: 诊断原因，须活过使用方
 * @note 仅启动任务，可等待任务停稳，非 ISR。
 */
void handleDegrade(
    app::BootCtx &ctx, // NOLINT(misc-const-correctness): 由 BootStep::onDegrade 签名固定
    const char *reason) noexcept
{
    app::ota::bootFailed();
    app::AppContext &self = app::appContext();
    if (reason != nullptr) {
        // SEALED 后仍保留首个原因；未封存的分配器同样留住原因供 sys info 显示。
        self.bootArena.setDegradedReason(reason);
    }
    if (ctx.stopRequired || (ctx.launched != 0U)) {
        app::stopBootTasks(ctx.launched);
        return;
    }
    if ((self.bootArena.state() == rtos::ArenaState::kOpen) && (ctx.user != nullptr)) {
        // 故障注入跳过 bind/seal 步骤体时分配器仍为 OPEN：按启动回滚约束先解绑再 abort，不留下半绑定的块。
        app::rollbackBootBindings(*static_cast<app::BootBuffers *>(ctx.user),
                                  (reason != nullptr) ? reason : app::boot_reason::kAllocAbort);
    }
    app::setConsoleOnly();
}

constexpr app::BootHooks kBootHooks{&nowMsHook, &heapHook, &handleDegrade};

/**
 * @brief  启动日志之后把组件日志切到文本环（由 trace_out 与 trace 事件按时间合并输出）
 * @note   放在 REPL 放行前：此后的日志异步输出，不阻塞调用任务；debug 未就绪时继续直写。
 */
void attachDebugLog() noexcept
{
#if FW_TRACE_ENABLED
    app::DebugModule &debug = app::appContext().debug;
    if (debug.taskRunning()) {
        (void)debug.attachLog(); // 失败只意味着继续走直写通道
    }
#endif
}

/**
 * @brief 输出已启动的蓝牙名称、地址、会话和白名单
 * @param self: 已启动的应用上下文
 * @param system: 系统状态快照
 * @note 仅启动任务，仅在 BT 模式调用，非 ISR。
 */
void printBluetoothSummary(const app::AppContext &self, const app::SystemStatus &system) noexcept
{
    if (!system.btReady) {
        FW_LOGW(fw::TraceCat::kSys, "bluetooth unavailable, running without radio");
        return;
    }
    const auto sessions = self.data.sessions.read();
    const auto link = self.data.linkStatus.read();
    FW_LOGI(fw::TraceCat::kSys, "storage online, SN %s, whitelist %u", system.sn.data(),
            static_cast<unsigned>(link.whitelistCount));
    core::BtAddr address{};
    // 蓝牙已在系统步骤中启用；SDK 未返回地址时保持全零。
    if (const uint8_t *raw = esp_bt_dev_get_address(); raw != nullptr) {
        static_assert(sizeof(address.bytes) == ESP_BD_ADDR_LEN,
                      "controller address length must match BtAddr");
        std::memcpy(address.bytes.data(), raw, sizeof(address.bytes));
    }
    std::array<char, app::kMacStrBuf> mac{};
    app::formatMac(address, mac);
    FW_LOGI(fw::TraceCat::kSys, "bluetooth online, %s %s, %u/%u sessions", system.deviceName.data(),
            mac.data(), static_cast<unsigned>(sessions.count),
            static_cast<unsigned>(app::kMaxSessions));
}

#if RTK_GNSS_ENABLED
/**
 * @brief 打印已启动的 GNSS UART 与波特率。
 * @param self: 本次启动配置和 GNSS 状态。
 * @note 仅启动任务调用，非 ISR。
 */
void printGnssSummary(const app::AppContext &self) noexcept
{
    if (self.ioExecutor != nullptr && self.ioExecutor->running()) {
        const auto gnss = self.data.gnssStatus.read();
        // 状态槽尚未被 GNSS 模块 poll 刷新时回落到 Kconfig 默认波特率。
        const uint32_t baud = gnss.hostBaud != 0U
                                  ? gnss.hostBaud
                                  : static_cast<uint32_t>(CONFIG_RTK_GNSS_DEFAULT_BAUD);
        FW_LOGI(fw::TraceCat::kSys, "<gnss> UART%d started, %u baud", CONFIG_RTK_GNSS_UART_NUM,
                static_cast<unsigned>(baud));
    }
}
#endif

/**
 * @brief 输出成功启动的外设和内存摘要
 * @param records: 已执行的启动步骤记录（用于总耗时）
 * @note 仅启动任务，非 ISR。
 */
void printBootSummary(std::span<const app::BootRecord> records) noexcept
{
    const app::AppContext &self = app::appContext();
    const auto system = self.data.systemStatus.read();
    if (self.bootMode == app::board::BootMode::kChargeStandby) {
        FW_LOGI(fw::TraceCat::kSys, "charge standby online, SN %s", system.sn.data());
    } else if (self.radioMode == app::RadioMode::kBluetooth) {
        printBluetoothSummary(self, system);
    } else {
        FW_LOGI(fw::TraceCat::kSys, "storage online, SN %s", system.sn.data());
    }
#if RTK_GNSS_ENABLED
    printGnssSummary(self);
#endif
    if (self.recoveryMode) {
        FW_LOGW(fw::TraceCat::kSys,
                "recovery mode active: connect to SoftAP and upload firmware at /ota");
    }
    const uint32_t totalMs =
        (records.back().startMs + records.back().tookMs) - records.front().startMs;
    const uint32_t freeHeap = esp_get_free_heap_size();
    // 千位字节转 KB 十位小数；上限远小于 uint32。
    FW_LOGI(fw::TraceCat::kSys, "boot done in %u ms, heap %u.%u KB free",
            static_cast<unsigned>(totalMs), static_cast<unsigned>(freeHeap / kBytesPerKb),
            static_cast<unsigned>((freeHeap % kBytesPerKb) * kTenthsPerKb / kBytesPerKb));
}

/**
 * @brief 逐条记录失败的启动步骤
 * @param records: 已执行的启动步骤记录
 * @retval 失败步骤对应的 BootFault 掩码
 * @note 仅启动任务，非 ISR。
 */
uint32_t reportBootFailures(std::span<const app::BootRecord> records) noexcept
{
    uint32_t faults = 0U;
    for (const app::BootRecord &record : records) {
        if (record.result != app::BootResult::kFail) {
            continue;
        }
        faults |= app::faultForStep(record.name);
        FW_LOGE(fw::TraceCat::kSys, "boot step %s failed: %s", record.name,
                record.reason != nullptr ? record.reason : "see log above");
    }
    return faults;
}

} // namespace

namespace app {

std::span<const BootRecord> bootRecords() noexcept
{
    return std::span{s_boot_records}.first(s_boot_executed);
}

void AppContext::boot() noexcept
{
#if defined(CONFIG_SPIRAM)
    psramInitialized = esp_psram_is_initialized();
#endif
    BootBuffers bufs{};
    // 静态存储：BootRecord::reason 可能指向 ctx.faultReason，`sys boot` 在启动任务返回后仍会读取它。
    static constinit BootCtx ctx{};
    ctx = BootCtx{};
    ctx.hooks = &kBootHooks;
    ctx.user = &bufs;
    ctx.faultStep = kFaultStep;
    s_boot_executed = runBootSteps(kBootSteps, ctx, s_boot_records);
    const auto executed = std::span{s_boot_records}.first(s_boot_executed);
    const uint32_t faults = reportBootFailures(executed);
    // 只有 kDegrade 步骤失败才会停止步骤表，因此失败的末项即不可跳过的故障。
    if (executed.back().result == BootResult::kFail &&
        kBootSteps[s_boot_executed - 1U].onFail == OnFail::kDegrade) {
        if (const auto radio = bootFallbackRadio(); radio.has_value()) {
            FW_LOGE(fw::TraceCat::kSys, "restarting in %s mode to keep OTA reachable",
                    radioModeName(*radio));
            requestRadioMode(*radio, RadioReason::kBootFault);
        }
        FW_LOGE(fw::TraceCat::kSys, "boot degraded, console-only");
        const bool consoleReached =
            std::ranges::any_of(executed, [](const BootRecord &record) noexcept {
                return std::string_view{record.name} == "console";
            });
        finishDegradedConsole<kConsoleProfile, &initConsole, &attachDebugLog, &runConsole>(
            consoleReached);
        return;
    }
    data.bootFaults.store(faults | moduleFaults(), std::memory_order_release);
    printBootSummary(executed);
    if (kBootVerbose) {
        printBootTable(executed);
    }
    attachDebugLog();
    ota::bootReady();
    if constexpr (kConsoleProfile != ConsoleProfile::kNone) {
        runConsole(); // 摘要之后才出现提示符。
    }
    if (!recoveryMode) {
        indicator::playBootCue();
    }
}

} // namespace app
