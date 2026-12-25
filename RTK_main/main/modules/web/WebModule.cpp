// Wi-Fi 配置模式网页服务模块（kLink 侧）：会话管理、请求分派、GNSS 异步落地、1 Hz 状态推送与空闲回落。
// 仅 kLink 执行器任务调用（poll()），不阻塞、不分配堆，非 ISR 安全；实时路径仅用 fw::trace。
// 堆档位：禁止区；全部帧缓冲由 BootArena 仅在 kWifiConfig 模式下外供。
#include "modules/web/WebModule.hpp"

#include "modules/web/WebDiagnostics.hpp"
#include "modules/web/WebPins.hpp"
#include "modules/storage/StorePins.hpp"

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
#include "modules/ota/OtaRuntime.hpp"
#include "modules/web/WebOtaTransfer.hpp"
#endif

#include <algorithm>
#include <new>
#include <type_traits>
#include <cstring>
#include <limits>
#include <span>

#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "AppConfig.hpp"
#include "AppContext.hpp"
#include "cellular/NtripClient.hpp"
#include "app/PowerRequests.hpp"
#include "app/ConsoleProfile.hpp"
#include "app/HardwareStatus.hpp"
#include "app/SettingsBackend.hpp"
#include "def/GnssSubDef.hpp"
#include "board/BoardProfile.hpp"
#include "def/StorageDef.hpp"
#include "def/SystemDef.hpp"
#include "fw/Trace.hpp"
#include "modules/gnss/GnssCmdPack.hpp"
#include "modules/gnss/GnssMaintenance.hpp"
#include "modules/storage/StorageModule.hpp"
#include "rtos/EspStatus.hpp"
#include "support/ResetReason.hpp"
#include "web_proto/Error.hpp"

namespace app {
namespace {

constexpr uint32_t kSetTimeoutMs = 2000U;
constexpr uint32_t kSaveTimeoutMs = 6000U;
constexpr uint32_t kRebootSocketGraceMs = 100U;
constexpr uint32_t kRebootMaxWaitMs = 500U;
constexpr int64_t kUsPerSecond = 1000000;
constexpr uint32_t kMsPerSecond = 1000U;

/**
 * @brief 发出一条网页模块 kSys 实时追踪事件
 * @param code: WebTrace 事件码
 * @param a: 参数 a
 * @param b: 参数 b
 * @note 实时路径安全，不格式化、不分配堆，非 ISR。
 */
void traceWeb(WebTrace code, uint32_t a, uint32_t b) noexcept
{
    fw::trace(fw::TraceCat::kSys, static_cast<uint8_t>(code), 0U, a, b);
}

/**
 * @brief 触发软件重启（ESP 平台先通知 OLED 刷过渡页并静默 I2C）
 * @note 仅 WebModule 重启提交路径调用（ESP 平台不返回，主机测试桩可返回），非 ISR。
 */
void commitRebootNow() noexcept
{
#if defined(ESP_PLATFORM)
    restartWithOledQuiesce(RebootBanner::kRebooting);
#else
    esp_restart();
#endif
}

/**
 * @brief 将 uint32_t 字节数安全钳制到 int32_t 范围供 JSON 输出
 * @param value: 无符号 32 位数值
 * @retval 钳制后的 int32_t 数值
 * @note 纯函数，线程/ISR 安全。
 */
int32_t clampToI32(uint32_t value) noexcept
{
    constexpr uint32_t kMaxI32 = static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    // 钳制在 [0, INT32_MAX] 后转有符号无损。
    return static_cast<int32_t>(std::min(value, kMaxI32));
}

/**
 * @brief 采样设备运行时间、堆及复位原因。
 * @param sys: 已发布的系统状态。
 * @retval 设备状态分组。
 * @note 仅 kLink，不分配堆，非 ISR。
 */
web_cfg::DevWebStatus sampleDevStatus(const SystemStatus &sys) noexcept
{
    const int64_t upSec = esp_timer_get_time() / kUsPerSecond;
    // 单次运行秒数远小于 INT32_MAX（约 68 年），转换安全。
    web_cfg::DevWebStatus dev{
        .uptimeS = (upSec > 0) ? static_cast<int32_t>(upSec) : 0,
        .heapFree = clampToI32(sys.freeHeap),
        .heapMin = clampToI32(sys.minFreeHeap),
        .reset = resetReasonName(esp_reset_reason()),
    };
    web_cfg::sampleHeapStatus(dev);
    return dev;
}

/** @brief 取网页公开的实时蜂窝字段。 @param data: 发布快照的数据中心。 @param enableToken: 待确认启用凭据。 @retval 4G 状态组。 @note 仅 kLink。 */
web_cfg::CellularWebStatus sampleCellularStatus(const data::DataCenter &data,
                                                uint32_t enableToken) noexcept
{
    const auto link = data.netStatus.read();
    return {.ip = link.ip,
            .phase = link.phase,
            .sim = link.sim,
            .ntrip = data.ntripStatus.read().state,
            .csq = link.csq,
            .enablePending = enableToken != 0U};
}

/** @brief 采样网页公开的 MQTT 状态与服务器报警。 @param data: 数据中心。 @retval MQTT 状态组。 @note 仅 kLink。 */
web_cfg::MqttWebStatus sampleMqttStatus(const data::DataCenter &data) noexcept
{
    const auto cfg = data.mqttConfig.read();
    const auto st = data.mqttStatus.read();
    const auto warn = data.mqttWarning.read();
    const uint8_t warnVal =
        (warn.present && (warn.value == 1U || warn.value == 2U)) ? warn.value : 0U;
    return {.state = web_cfg::mqttWebState(st.state, cfg.enable),
            .err = st.lastError,
            .pubOk = st.pubOk,
            .pubFail = st.pubFail,
            .rx = st.rxMsgs,
            .warn = warnVal};
}

/**
 * @brief 取定长 C 字符串数组的有效视图
 * @param buf: 含终止符或定长字符数组
 * @retval 截至首个 '\0' 的视图
 * @note 纯函数，线程/ISR 安全。
 */
std::string_view cstrView(std::span<const char> buf) noexcept
{
    size_t len = 0U;
    while ((len < buf.size()) && (buf[len] != '\0')) {
        ++len;
    }
    return std::string_view{buf.data(), len};
}

#if RTK_GNSS_ENABLED
/**
 * @brief 复制短字符串到定长 char 数组并保证 NUL 结尾
 * @param src: 源文本视图
 * @param[out] dst: 目标定长数组
 * @note 纯内存复制，不阻塞。
 */
void copyBounded(std::string_view src, std::span<char> dst) noexcept
{
    if (dst.empty()) {
        return;
    }
    const size_t n = std::min(src.size(), dst.size() - 1U);
    if (n > 0U) {
        std::memcpy(dst.data(), src.data(), n);
    }
    dst[n] = '\0';
}

/**
 * @brief 采样网页所需的定位质量、卫星数和毫米精度。
 * @param position: GNSS 定位和精度快照。
 * @param[out] gnss: 网页状态。
 * @note 仅任务上下文使用调用方独占的状态对象。
 */
void fillGnssFixStatus(const data::GnssFix &position, web_cfg::GnssWebStatus &gnss) noexcept
{
    const auto &fix = position.fix;
    gnss.fix = web_cfg::gnssFixName(fix);
    if (fix.valid || (fix.updateMs != 0U)) {
        gnss.sats = static_cast<int32_t>(fix.satsUsed);
        gnss.hasSats = true;
    }
    // 无定位时接收机仍可能输出标准差，仅有效定位时才上报精度。
    if (fix.valid && (position.hAccMm != data::kUnknownHAccMm)) {
        // BESTPOS 标准差已限幅，合成值小于 INT32_MAX。
        gnss.haccMm = static_cast<int32_t>(position.hAccMm);
        gnss.hasHacc = true;
    }
}
#endif

/** @brief 在独立栈帧采样硬件与 PN 比对状态（避免放大 sampleStatus 栈帧）。 @param data: 数据中心。 @param[out] snap: 状态快照。 @note 仅 kLink，非 ISR。 */
[[gnu::noinline]] void sampleHwStatus(const data::DataCenter &data,
                                      web_cfg::StatusSnapshot &snap) noexcept
{
    snap.hw = web_cfg::makeHwStatus(data.phonePn.read(), readHardwareReport(data),
                                    data.bootFaults.load(std::memory_order_acquire));
}

/** @brief 根据首帧是否包含 hw 更新状态基线（超长顺延时清空 hw 供下一拍补发）。 @param[out] baseline: 槽位保存的上次快照。 @param status: 本拍快照。 @param hwSent: 本帧是否含 hw。 */
void saveInitialBaseline(web_cfg::StatusSnapshot &baseline, const web_cfg::StatusSnapshot &status,
                         bool hwSent) noexcept
{
    baseline = status;
    if (!hwSent) {
        baseline.hw.reset();
    }
}

} // namespace

WebModule::ClientSlot *WebModule::findClient(int fd, uint32_t gen) noexcept
{
    for (auto &slot : rt_->clients) {
        if (slot.active && (slot.fd == fd) && (slot.gen == gen)) {
            return &slot;
        }
    }
    return nullptr;
}

void WebModule::registerClient(int fd, uint32_t gen) noexcept
{
    // 清理同 fd 的历史残余槽位，避免 fd 复用后旧解锁/同步态串联。
    for (const auto &slot : rt_->clients) {
        if (slot.active && (slot.fd == fd)) {
            unregisterClient(slot.fd, slot.gen);
        }
    }
    for (auto &slot : rt_->clients) {
        if (!slot.active) {
            slot = ClientSlot{};
            slot.active = true;
            slot.fd = fd;
            slot.gen = gen;
            slot.syncStage = SyncStage::kSendHello;
            traceWeb(WebTrace::kWsConnect, static_cast<uint32_t>(fd), gen);
            return;
        }
    }
}

void WebModule::unregisterClient(int fd, uint32_t gen) noexcept
{
    auto *slot = findClient(fd, gen);
    if (slot == nullptr) {
        return;
    }
    traceWeb(WebTrace::kWsDisconnect, static_cast<uint32_t>(fd), gen);
#if RTK_FENCE_ENABLED
    auto &draft = rt_->fenceDraft;
    if (draft.fd == fd && draft.gen == gen) {
        draft.pages = 0U;
    }
#endif
    *slot = ClientSlot{};
}

void WebModule::drainCtrlEvents() noexcept
{
    web_cfg::WebCtrlEvent evt{};
    while (rt_->ctrlMailbox.tryPop(evt)) {
        if (evt.kind == web_cfg::WebCtrlEvent::Kind::kConnect) {
            registerClient(evt.fd, evt.gen);
        } else if (evt.kind == web_cfg::WebCtrlEvent::Kind::kDisconnect) {
            unregisterClient(evt.fd, evt.gen);
        }
    }
}

void WebModule::sampleStatus(uint32_t nowMs, web_cfg::StatusSnapshot &snap) noexcept
{
    snap = {};
    snap.dev = sampleDevStatus(ctx().data.systemStatus.read());
    const auto netConfig = ctx().data.netConfig.read();
    snap.cellularSupported = netConfig.available;
    if (snap.cellularSupported) {
        snap.net = sampleCellularStatus(ctx().data, netConfig.enableToken);
        snap.mqtt = sampleMqttStatus(ctx().data);
    }

    const auto link = ctx().data.linkStatus.read();
    snap.bt.whitelistCount = std::min(link.whitelistCount, kMaxAlarms);
    std::copy_n(link.whitelist.begin(), snap.bt.whitelistCount, snap.bt.whitelist.begin());

#if RTK_FENCE_ENABLED
    const auto &module = ctx().fence;
    const auto status = module.status();
    // 除 kNoSlot 外，槽号仅为 0..9，可以窄化为 int8_t。
    snap.fence = {.setVer = module.store().setVer(),
                  .profileRev = module.store().getProfile().rev,
                  .alarm = status.alarmState,
                  .slot = status.alarmSlot == fence::kNoSlot
                              ? int8_t{-1}
                              : static_cast<int8_t>(status.alarmSlot)};
#endif
    sampleHwStatus(ctx().data, snap);
    sampleGnssStatus(nowMs, snap);
}

void WebModule::sampleGnssStatus(uint32_t nowMs, web_cfg::StatusSnapshot &snap) noexcept
{
#if RTK_GNSS_ENABLED
    const auto gnss = ctx().data.gnssStatus.read();
    if (gnss.enabled) {
        const auto sources = ctx().data.rtcmSources.read();
        const auto recent = sources.recentCorrection(nowMs);
        const auto &counts = sources.counters;
        snap.corr = web_cfg::CorrectionWebStatus{
            .mode = sources.mode,
            .active = recent ? std::optional{recent->source} : std::nullopt,
            .ageMs = recent ? recent->ageMs : 0U,
            .ntripBytes = counts.ntripBytes,
            .phoneBytes = counts.phoneBytes,
            .drops = counts.ntripDrops + counts.phoneDrops + counts.modeDrops,
        };
    }
    snap.gnss.state = web_cfg::gnssStateName(gnss.state);
    if (gnss.model != ::gnss::Model::kUnknown) {
        copyBounded(::gnss::modelName(gnss.model), snap.gnss.model);
        snap.gnss.hasModel = true;
    }
    const auto fwView = cstrView(gnss.fwVersion);
    if (!fwView.empty()) {
        copyBounded(fwView, snap.gnss.fw);
        snap.gnss.hasFw = true;
    }
    fillGnssFixStatus(ctx().data.gnssFix.read(), snap.gnss);
    if (gnss.state == ::gnss::State::kRunning) {
        const uint32_t elapsedMs = nowMs - rt_->lastGgaSampleMs;
        if (rt_->ggaSampleValid && (elapsedMs >= (kStatusPeriodMs / 2U))) {
            const uint32_t deltaGga = gnss.nmea.gga - rt_->lastGgaCount;
            const uint32_t hz = ((deltaGga * kMsPerSecond) + (elapsedMs / 2U)) / elapsedMs;
            snap.gnss.hz = clampToI32(hz);
            snap.gnss.hasHz = true;
            rt_->lastGgaCount = gnss.nmea.gga;
            rt_->lastGgaSampleMs = nowMs;
        } else if (!rt_->ggaSampleValid) {
            rt_->lastGgaCount = gnss.nmea.gga;
            rt_->lastGgaSampleMs = nowMs;
            rt_->ggaSampleValid = true;
        }
    } else {
        rt_->ggaSampleValid = false;
    }
#else
    static_cast<void>(nowMs);
    snap.gnss.state = "off";
    snap.gnss.fix = "none";
#endif
}

bool WebModule::pollPendingDeliveries() noexcept
{
    bool stillPending = false;
    auto &encodeBuf = rt_->klinkEncodeFrame->data;
    for (auto &slot : rt_->clients) {
        if (!slot.active) {
            continue;
        }
        if (slot.pendingAck) {
            const size_t len =
                web_cfg::buildAckFrame(slot.pendingAckId, slot.pendingAckErr, encodeBuf);
            if ((len > 0U) &&
                enqueueTx(slot.fd, slot.gen, std::span<const char>{encodeBuf}.first(len))) {
                slot.pendingAck = false;
            } else {
                stillPending = true;
                continue;
            }
        }
        if (slot.pendingConfig) {
            const size_t len = web_cfg::buildConfigFrame(ctx().settings, encodeBuf);
            if ((len > 0U) &&
                enqueueTx(slot.fd, slot.gen, std::span<const char>{encodeBuf}.first(len))) {
                slot.pendingConfig = false;
            } else {
                stillPending = true;
                continue;
            }
        }
        if (slot.pendingBye) {
            const size_t len = web_cfg::buildByeFrame(rt_->rebootByeReason, encodeBuf);
            if ((len > 0U) &&
                enqueueTx(slot.fd, slot.gen, std::span<const char>{encodeBuf}.first(len))) {
                slot.pendingBye = false;
            } else {
                stillPending = true;
            }
        }
    }
    return stillPending;
}

bool WebModule::hasPendingCtrlBeforeRx() const noexcept
{
    for (const auto &slot : rt_->clients) {
        if (!slot.active) {
            continue;
        }
        if ((slot.syncStage == SyncStage::kSendHello) ||
            (slot.syncStage == SyncStage::kSendGnssCaps) ||
            (slot.syncStage == SyncStage::kSendConfig) || slot.pendingAck) {
            return true;
        }
    }
    return false;
}

bool WebModule::hasPendingAckOrBye() const noexcept
{
    for (const auto &slot : rt_->clients) {
        if (slot.active && (slot.pendingAck || slot.pendingBye)) {
            return true;
        }
    }
    return false;
}

/** @brief 返回首次配置原因，PN 问题优先。 @param app: 应用上下文。 @return 协议原因或空值。 */
static std::string_view setupReason(const AppContext &app) noexcept
{
    if (!app.firstConfig) {
        return {};
    }
    if (app.pnCheck != board::PnCheck::kMatched) {
        return board::pnCheckName(app.pnCheck);
    }
    return app.pinBootState == board::pins::State::kDisabled ? "pins_disabled" : "pins_invalid";
}

bool WebModule::syncCapabilities(ClientSlot &slot, std::span<char> out) noexcept
{
    const bool cellular = ctx().data.netConfig.read().available;
    const auto next = cellular ? SyncStage::kSendCellularCaps : SyncStage::kSendConfig;
    if (slot.syncStage == SyncStage::kSendHello) {
        const auto sys = ctx().data.systemStatus.read();
        const web_cfg::HelloSnapshot hello{
            .board = board::current().name,
            .fw = appVersion(),
            .btName = cstrView(sys.deviceName),
            .console = kConsoleProfileName,
            .factoryUnlocked = slot.unlocked,
            .setup = setupReason(ctx()),
        };
        uint32_t version = 0U;
        const auto caps = ctx().data.gnssCaps.read(version);
        bool capsDeferred = false;
        const size_t len = web_cfg::buildHelloFrame(hello, ctx().settings, caps, caps.enabled, out,
                                                    cellular, &capsDeferred);
        if (len == 0U || !enqueueTx(slot.fd, slot.gen, out.first(len))) {
            return false;
        }
        slot.syncStage = capsDeferred ? SyncStage::kSendGnssCaps : next;
        slot.capsVersion = version;
    }
    if (slot.syncStage == SyncStage::kSendGnssCaps) {
        uint32_t version = 0U;
        const auto caps = ctx().data.gnssCaps.read(version);
        const size_t len =
            web_cfg::buildCapsFrame(ctx().settings, caps, caps.enabled, out, cellular);
        if (len == 0U || !enqueueTx(slot.fd, slot.gen, out.first(len))) {
            return false;
        }
        slot.capsVersion = version;
        slot.syncStage = next;
    }
    if (slot.syncStage == SyncStage::kSendCellularCaps) {
        const size_t len = web_cfg::buildCellularCapsFrame(ctx().settings, out);
        if (len == 0U || !enqueueTx(slot.fd, slot.gen, out.first(len))) {
            return false;
        }
        slot.syncStage = SyncStage::kSendConfig;
    }
    return true;
}

bool WebModule::pollInitialSync(uint32_t nowMs) noexcept
{
    bool morePending = false;
    auto &encodeBuf = rt_->klinkEncodeFrame->data;
    for (auto &slot : rt_->clients) {
        if (!slot.active || (slot.syncStage == SyncStage::kReady)) {
            continue;
        }
        if (!syncCapabilities(slot, encodeBuf)) {
            morePending = true;
            continue;
        }
        if (slot.syncStage == SyncStage::kSendConfig) {
            const size_t len = web_cfg::buildConfigFrame(ctx().settings, encodeBuf);
            if ((len > 0U) &&
                enqueueTx(slot.fd, slot.gen, std::span<const char>{encodeBuf}.first(len))) {
                slot.syncStage = SyncStage::kSendStatus;
            } else {
                morePending = true;
                continue;
            }
        }
        if (slot.syncStage == SyncStage::kSendStatus) {
            auto &status = rt_->scratchStatus;
            sampleStatus(nowMs, status);
            bool mqttSent = false;
            bool hwSent = false;
            const size_t len = web_cfg::buildStatusFrame(
                status, nullptr, encodeBuf, web_cfg::kMqttCounterThrottleMs, &mqttSent, &hwSent);
            if ((len > 0U) &&
                enqueueTx(slot.fd, slot.gen, std::span<const char>{encodeBuf}.first(len))) {
                saveInitialBaseline(slot.lastStatus, status, hwSent);
                slot.hasLastStatus = true;
                if (mqttSent) {
                    slot.lastMqttSentMs = nowMs;
                }
                slot.syncStage = SyncStage::kReady;
            } else {
                morePending = true;
            }
        }
    }
    return morePending;
}

void WebModule::sendAck(ClientSlot &client, uint16_t reqId, web::ErrorCode error) noexcept
{
    auto &encodeBuf = rt_->klinkEncodeFrame->data;
    const size_t len = web_cfg::buildAckFrame(reqId, error, encodeBuf);
    if ((len > 0U) && !client.pendingAck &&
        enqueueTx(client.fd, client.gen, std::span<const char>{encodeBuf}.first(len))) {
        return;
    }
    client.pendingAck = true;
    client.pendingAckId = reqId;
    client.pendingAckErr = error;
}

void WebModule::broadcastConfig() noexcept
{
    auto &encodeBuf = rt_->klinkEncodeFrame->data;
    const size_t len = web_cfg::buildConfigFrame(ctx().settings, encodeBuf);
    if (len == 0U) {
        return;
    }
    const auto frame = std::span<const char>{encodeBuf}.first(len);
    for (auto &slot : rt_->clients) {
        if (!slot.active || (slot.syncStage == SyncStage::kSendHello) ||
            (slot.syncStage == SyncStage::kSendConfig)) {
            continue;
        }
        if (slot.pendingAck || !enqueueTx(slot.fd, slot.gen, frame)) {
            slot.pendingConfig = true;
        }
    }
}

void WebModule::scheduleReboot(RebootKind kind, std::string_view reasonText, uint32_t nowMs,
                               uint32_t idleActSeq) noexcept
{
    if (rt_->pendingReboot != RebootKind::kNone ||
        (kind == RebootKind::kIdle && !power::s_power_requests.canScheduleRestart())) {
        return;
    }
    rt_->pendingReboot = kind;
    rt_->rebootByeReason = reasonText;
    rt_->rebootRequestedMs = nowMs;
#if defined(CONFIG_RTK_WS_CONSOLE) && CONFIG_RTK_WS_CONSOLE
    scheduleConsoleGoingAway();
#endif
    if (kind == RebootKind::kOta) {
        return; // HTTP 已发回升级结果，无需改动 WebSocket bye 协议。
    }
    rt_->rebootDrainDoneMs = 0U;
    rt_->idleRebootActSeq = idleActSeq;
    rt_->rebootTxCommitted = false;
    rt_->rebootDrainDone = false;
    for (auto &slot : rt_->clients) {
        if (slot.active) {
            slot.pendingBye = true;
        }
    }
    static_cast<void>(pollPendingDeliveries());
    if (!hasPendingAckOrBye()) {
        rt_->rebootWaitTxSeq = rt_->txEnqueuedSeq.load(std::memory_order_acquire);
        rt_->rebootTxCommitted = true;
    }
}

bool WebModule::requestOledExit([[maybe_unused]] uint32_t nowMs) noexcept
{
    if ((rt_ == nullptr) || !rt_->initialized || rt_->pendingExit.fd >= 0 ||
        rt_->pendingExit.local || rt_->pendingReboot != RebootKind::kNone ||
        rt_->inflight.ticket.seq != 0U || !power::s_power_requests.canScheduleRestart()) {
        return false;
    }
    rt_->pendingExit.local = true;
    return true;
}

void WebModule::commitPendingExit(uint32_t nowMs) noexcept
{
    const auto request = rt_->pendingExit;
    if (request.fd < 0 && !request.local) {
        return;
    }
    rt_->pendingExit = {};
    auto *client = findClient(request.fd, request.gen);
    if (rt_->pendingReboot != RebootKind::kNone ||
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
        ota::transferBusy() ||
#endif
        !power::s_power_requests.claimRestart()) {
        if (client != nullptr) {
            sendAck(*client, request.reqId, web::ErrorCode::kBusy);
        }
        return;
    }
    if (client != nullptr) {
        sendAck(*client, request.reqId, web::ErrorCode::kNone);
    }
    scheduleReboot(RebootKind::kExit, "exit", nowMs);
}

bool WebModule::tryAbortIdleReboot(uint32_t nowMs) noexcept
{
    if (rt_->pendingReboot != RebootKind::kIdle) {
        return false;
    }
    const uint32_t staSnap = rt_->staState.load(std::memory_order_acquire);
    if (web_cfg::canCommitIdleExit(staSnap, rt_->idleRebootActSeq)
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
        && !ota::transferBusy()
#endif
    ) {
        return false;
    }
    traceWeb(WebTrace::kIdleAbort, web_cfg::staStateCount(staSnap), web_cfg::staStateSeq(staSnap));
    rt_->pendingReboot = RebootKind::kNone;
    rt_->rebootTxCommitted = false;
    rt_->rebootDrainDone = false;
    for (auto &slot : rt_->clients) {
        slot.pendingBye = false;
    }
    static_cast<void>(
        rt_->idleTimer.tick(web_cfg::staStateCount(staSnap), web_cfg::staStateSeq(staSnap), nowMs));
    return true;
}

bool WebModule::pollPendingReboot(uint32_t nowMs) noexcept
{
    if (rt_->pendingReboot == RebootKind::kNone) {
        return false;
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    if (rt_->pendingReboot == RebootKind::kOta) {
        if (nowMs - rt_->rebootRequestedMs >= web_ota::kRebootMs) {
            traceWeb(WebTrace::kRebootCommit, static_cast<uint32_t>(rt_->pendingReboot), 0U);
            commitRebootNow();
        }
        static_cast<void>(pollPendingDeliveries());
        static_cast<void>(pollRxFrame(nowMs));
        return true;
    }
#endif
    if (rt_->pendingReboot == RebootKind::kIdle && !power::s_power_requests.canScheduleRestart()) {
        rt_->pendingReboot = RebootKind::kNone;
        for (auto &slot : rt_->clients) {
            slot.pendingBye = false;
        }
        return false;
    }
    if (tryAbortIdleReboot(nowMs)) {
        return false;
    }
    static_cast<void>(pollPendingDeliveries());
    if (!rt_->txMailbox.empty() && !rt_->txWorkQueued.load(std::memory_order_acquire)) {
        scheduleTxDrain();
    }
    if (!rt_->rebootTxCommitted && !hasPendingAckOrBye()) {
        rt_->rebootWaitTxSeq = rt_->txEnqueuedSeq.load(std::memory_order_acquire);
        rt_->rebootTxCommitted = true;
    }
    const uint32_t elapsed = nowMs - rt_->rebootRequestedMs;
    const bool txDone = rt_->rebootTxCommitted &&
                        (static_cast<int32_t>(rt_->txCompletedSeq.load(std::memory_order_acquire) -
                                              rt_->rebootWaitTxSeq) >= 0);
    if (txDone && !rt_->rebootDrainDone) {
        rt_->rebootDrainDone = true;
        rt_->rebootDrainDoneMs = nowMs;
    }
    const bool graceDone =
        rt_->rebootDrainDone && ((nowMs - rt_->rebootDrainDoneMs) >= kRebootSocketGraceMs);
    if (!graceDone && (elapsed < kRebootMaxWaitMs)) {
        return true;
    }
    if (tryAbortIdleReboot(nowMs) ||
        (rt_->pendingReboot == RebootKind::kIdle && !power::s_power_requests.claimRestart())) {
        return false;
    }
    if (rt_->pendingReboot == RebootKind::kFreset) {
        traceWeb(WebTrace::kRebootCommit, static_cast<uint32_t>(rt_->pendingReboot), 0U);
        commitRebootNow();
    }
    const RadioReason reason =
        (rt_->pendingReboot == RebootKind::kIdle) ? RadioReason::kIdle : RadioReason::kWebExit;
    traceWeb(WebTrace::kRebootCommit, static_cast<uint32_t>(rt_->pendingReboot),
             static_cast<uint32_t>(reason));
    requestRadioMode(RadioMode::kBluetooth, reason);
}

void WebModule::handleUnlockReq(ClientSlot &client, const web::Request &req,
                                uint32_t nowMs) noexcept
{
    if (rt_->unlockThrottle.retryAfterSeconds(nowMs) > 0U) {
        client.unlocked = false;
        sendAck(client, req.id, web::ErrorCode::kBusy);
        return;
    }
    constexpr std::string_view kFactoryKey{CONFIG_RTK_FACTORY_KEY};
    if (web_auth::constantTimeEqual(std::as_bytes(std::span{req.token}),
                                    std::as_bytes(std::span{kFactoryKey}))) {
        rt_->unlockThrottle.clear();
        client.unlocked = true;
        sendAck(client, req.id, web::ErrorCode::kNone);
        return;
    }
    static_cast<void>(rt_->unlockThrottle.failure(nowMs));
    client.unlocked = false;
    sendAck(client, req.id, web::ErrorCode::kBadValue);
}

void WebModule::handlePinsCmd(ClientSlot &client, const web::Request &req) noexcept
{
    // 此命令仅通过配置 SoftAP 的已认证 WebSocket 到达 kLink。
    if (!client.unlocked) {
        sendAck(client, req.id, web::ErrorCode::kLocked);
        return;
    }
    if (rt_->txMailbox.freeSlots() == 0U || client.pendingAck) {
        sendAck(client, req.id, web::ErrorCode::kBusy);
        return;
    }
    auto &out = rt_->klinkEncodeFrame->data;
    size_t length = 0U;
    if (req.name == "factory.pins.get") {
        const auto *defaults = ctx().pinDefaults;
        length = web_cfg::buildPinsFrame(
            req.id, {defaults, board::pins::validated(defaults), ctx().pinsApplied}, out);
    } else {
        board::pins::Items items{};
        bool confirm = false;
        auto result = web_cfg::parsePinArgs(req.args, items, confirm);
        if (result.error == board::pins::Error::kNone) {
            result = store::setPins(ctx().pinDefaults, items, confirm);
        }
        length = web_cfg::buildPinsAck(req.id, result, out);
    }
    if (length == 0U ||
        !enqueueTx(client.fd, client.gen, std::span<const char>{out}.first(length))) {
        sendAck(client, req.id, web::ErrorCode::kFailed);
    }
}

void WebModule::handleCmdReq(ClientSlot &client, const web::Request &req, uint32_t nowMs) noexcept
{
    if (req.name == "factory.pins.get" || req.name == "factory.pins.set") {
        handlePinsCmd(client, req);
        return;
    }
    if (req.name == "tele.on" || req.name == "tele.off") {
        client.teleOn = req.name == "tele.on";
        sendAck(client, req.id, web::ErrorCode::kNone);
        return;
    }
    if (req.name == "gnss.catalog") {
#if RTK_GNSS_ENABLED
        auto &buf = rt_->klinkEncodeFrame->data;
        const size_t len = web_cfg::buildGnssCatalogFrame(req.id, ctx().data.gnssStatus.read(),
                                                          ctx().data.gnssOutCfg.read(), buf);
        if (len == 0U) {
            sendAck(client, req.id, web::ErrorCode::kFailed);
        } else if (!enqueueTx(client.fd, client.gen, std::span<const char>{buf}.first(len))) {
            sendAck(client, req.id, web::ErrorCode::kBusy);
        }
#else
        sendAck(client, req.id, web::ErrorCode::kUnsupported);
#endif
        return;
    }
    if (req.name == "diag" || req.name == "diag.tasks") {
        sendDiag(client, req);
        return;
    }
    if (req.name == "ntrip.table") {
        startTableRequest(client, req.id, nowMs);
        return;
    }
    if (req.name == "save") {
        postMaintenance(client, req.id, settings::Owner::kGnss,
                        static_cast<uint8_t>(GnssSubVerb::kSaveReceiver), RequestKind::kSave,
                        nowMs);
        return;
    }
    if (req.name == "exit") {
        handleExitReq(client, req.id, nowMs);
        return;
    }
    if (req.name == "freset") {
        if (!client.unlocked) {
            sendAck(client, req.id, web::ErrorCode::kLocked);
            return;
        }
        postMaintenance(client, req.id, settings::Owner::kStorage, StorageModule::kEraseUserForWeb,
                        RequestKind::kFreset, nowMs);
        return;
    }
#if RTK_FENCE_ENABLED
    if (handleFenceCmd(client, req)) {
        return;
    }
#endif
    sendAck(client, req.id, web::ErrorCode::kUnsupported);
}

void WebModule::handleExitReq(ClientSlot &client, uint16_t id, uint32_t nowMs) noexcept
{
    static_cast<void>(nowMs);
    if (rt_->pendingExit.fd >= 0 || rt_->pendingExit.local ||
        !power::s_power_requests.canScheduleRestart()) {
        sendAck(client, id, web::ErrorCode::kBusy);
        return;
    }
    rt_->pendingExit = {.fd = client.fd, .gen = client.gen, .reqId = id};
}

void WebModule::startTableRequest(ClientSlot &client, uint16_t id, uint32_t nowMs) noexcept
{
#if RTK_CELLULAR_ENABLED
    if (rt_->tableRequest.ticket != 0U) {
        sendAck(client, id, web::ErrorCode::kBusy);
        return;
    }
    const auto cfg = ctx().data.netConfig.read();
    if (!cfg.available) {
        sendAck(client, id, web::ErrorCode::kUnsupported);
        return;
    }
    const auto link = ctx().data.netStatus.read();
    if (!cfg.enable || link.phase != cellular::Phase::kReady || !link.pdpUp ||
        ctx().data.ntripConfig.read().host[0] == '\0') {
        sendAck(client, id, web::ErrorCode::kFailed);
        return;
    }
    const uint32_t ticket = ctx().net.requestTable();
    if (ticket == 0U) {
        sendAck(client, id, web::ErrorCode::kFailed);
        return;
    }
    rt_->tableRequest = {
        .ticket = ticket, .startedMs = nowMs, .fd = client.fd, .gen = client.gen, .reqId = id};
#else
    static_cast<void>(nowMs);
    sendAck(client, id, web::ErrorCode::kUnsupported);
#endif
}

void WebModule::pollTableRequest(uint32_t nowMs) noexcept
{
#if RTK_CELLULAR_ENABLED
    const auto request = rt_->tableRequest;
    if (request.ticket == 0U) {
        return;
    }
    auto *client = findClient(request.fd, request.gen);
    if (client == nullptr) {
        rt_->tableRequest = {};
        return;
    }
    if (client->pendingAck) {
        return;
    }
    constexpr uint32_t kTableReplyMs = cellular::kNtripSilenceMs + kMsPerSecond;
    if (nowMs - request.startedMs >= kTableReplyMs) {
        sendAck(*client, request.reqId, web::ErrorCode::kTimeout);
        rt_->tableRequest = {};
        return;
    }
    if (ctx().net.tablePending(request.ticket)) {
        return;
    }

    rt_->scratchMounts = {};
    const auto result = ctx().net.readTable(
        request.ticket, rtos::spinLockOps(app::data::DataCenter::sharedMux()), &rt_->scratchMounts,
        [](void *context, const cellular::NtripMounts &cache) noexcept {
            *static_cast<cellular::NtripMounts *>(context) =
                cache; // 上下文指向 Wi-Fi 运行态快照，避免占 kLink 栈。
        });
    if (result != cellular::NtripError::kNone) {
        sendAck(*client, request.reqId,
                result == cellular::NtripError::kTimeout ? web::ErrorCode::kTimeout
                                                         : web::ErrorCode::kFailed);
    } else {
        auto &out = rt_->klinkEncodeFrame->data;
        const size_t len = web_cfg::buildMountsAckFrame(request.reqId, rt_->scratchMounts, out);
        if (len == 0U) {
            sendAck(*client, request.reqId, web::ErrorCode::kFailed);
        } else if (!enqueueTx(client->fd, client->gen, std::span<const char>{out}.first(len))) {
            return;
        }
    }
    rt_->tableRequest = {};
#else
    static_cast<void>(nowMs);
#endif
}

void WebModule::sendDiag(ClientSlot &client, const web::Request &req) noexcept
{
    if (rt_->txMailbox.freeSlots() <= kTxReservedCtrlSlots) {
        sendAck(client, req.id, web::ErrorCode::kBusy);
        return;
    }
    auto &encodeBuf = rt_->klinkEncodeFrame->data;
    const auto &arena = ctx().bootArena;
    const size_t len = web_cfg::buildDiagFrame(
        req.id, req.name, {arena.entries(), arena.totalBytes(), arena.totalActualBytes()},
        encodeBuf);
    if (len == 0U) {
        sendAck(client, req.id, web::ErrorCode::kFailed);
    } else if (!enqueueTx(client.fd, client.gen, std::span<const char>{encodeBuf}.first(len))) {
        sendAck(client, req.id, web::ErrorCode::kBusy);
    }
}

void WebModule::handleSetReq(ClientSlot &client, const web::Request &req, uint32_t nowMs) noexcept
{
    settings::Ticket ticket{};
    const auto error =
        ctx().settings.set(req.key, req.value, settings::Caller::kWeb, ticket, client.unlocked);
    if (error != settings::Error::kOk) {
        sendAck(client, req.id, web_cfg::fromSettingsError(error));
        return;
    }
    trackRequest(client, req.id, ticket, RequestKind::kSet, nowMs);
}

void WebModule::trackRequest(const ClientSlot &client, uint16_t reqId, settings::Ticket ticket,
                             RequestKind kind, uint32_t nowMs) noexcept
{
    rt_->inflight = {.ticket = ticket,
                     .fd = client.fd,
                     .gen = client.gen,
                     .reqId = reqId,
                     .startedMs = nowMs,
                     .kind = kind};
}

void WebModule::postMaintenance(ClientSlot &client, uint16_t reqId, settings::Owner owner,
                                uint8_t verb, RequestKind kind, uint32_t nowMs) noexcept
{
    const fw::Command cmd{.verb = verb};
    settings::Ticket ticket{};
    const auto posted = postSettingCommand(&ctx(), owner, cmd, settings::Caller::kWeb, ticket);
    if (!fw::isOk(posted)) {
        sendAck(client, reqId, web::fromResult(posted));
        return;
    }
    trackRequest(client, reqId, ticket, kind, nowMs);
}

void WebModule::pollInflight(uint32_t nowMs) noexcept
{
    const auto request = rt_->inflight;
    if (request.ticket.seq == 0U) {
        return;
    }
    fw::CommandResult result{};
    const auto state = ctx().settings.poll(request.ticket, result);
    auto error = web::fromResult(result.status);
    if (state == settings::PollState::kPending) {
        const uint32_t timeout =
            (request.kind == RequestKind::kSave) ? kSaveTimeoutMs : kSetTimeoutMs;
        if ((nowMs - request.startedMs) < timeout) {
            return;
        }
        ctx().settings.cancel(request.ticket);
        error = web::ErrorCode::kTimeout;
    } else if (state != settings::PollState::kDone) {
        error = web::ErrorCode::kFailed;
    }
    rt_->inflight = {};
    if (auto *client = findClient(request.fd, request.gen); client != nullptr) {
        sendAck(*client, request.reqId, error);
    }
    if (error != web::ErrorCode::kNone) {
        return;
    }
    if (request.kind == RequestKind::kFreset) {
        scheduleReboot(RebootKind::kFreset, "freset", nowMs);
    } else if (request.kind == RequestKind::kSet &&
               (request.ticket.owner == settings::Owner::kStorage ||
                request.ticket.owner == settings::Owner::kNet)) {
        pollStatusPush(nowMs);
    }
}

bool WebModule::pollCapsPush() noexcept
{
    uint32_t version = 0U;
    const auto caps = ctx().data.gnssCaps.read(version);
    bool more = false;
    size_t len = 0U;
    auto &buf = rt_->klinkEncodeFrame->data;
    for (auto &slot : rt_->clients) {
        if (!slot.active || slot.syncStage != SyncStage::kReady || slot.capsVersion == version) {
            continue;
        }
        if (len == 0U) {
            len = web_cfg::buildCapsFrame(ctx().settings, caps, caps.enabled, buf,
                                          ctx().data.netConfig.read().available);
        }
        if (len == 0U) {
            // 编码失败属于该版本的固定结果，只在能力更新后重试。
            slot.capsVersion = version;
            continue;
        }
        if (!slot.pendingAck &&
            enqueueTx(slot.fd, slot.gen, std::span<const char>{buf}.first(len))) {
            slot.capsVersion = version;
        } else {
            more = true;
        }
    }
    return more;
}

bool WebModule::pollRxFrame(uint32_t nowMs) noexcept
{
    if (hasPendingCtrlBeforeRx()) {
        return !rt_->rxMailbox.empty();
    }
    auto &rxFrame = *rt_->klinkRxFrame;
    if (!rt_->rxMailbox.tryPop(rxFrame)) {
        return false;
    }
    auto *client = findClient(rxFrame.fd, rxFrame.gen);
    if (client == nullptr) {
        return true;
    }
    const auto raw = std::span<const char>{rxFrame.data}.first(rxFrame.len);
    const web::ErrorCode parseErr = web::parseRequest(raw, rt_->parsedReq);
    if (parseErr != web::ErrorCode::kNone) {
        sendAck(*client, rt_->parsedReq.id, parseErr);
        return true;
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    if ((rt_->parsedReq.type == web::RequestType::kSet ||
         rt_->parsedReq.type == web::RequestType::kCmd) &&
        ota::transferBusy()) {
        sendAck(*client, rt_->parsedReq.id, web::ErrorCode::kBusy);
        return true;
    }
#endif
    if (rt_->inflight.ticket.seq != 0U) {
        sendAck(*client, rt_->parsedReq.id, web::ErrorCode::kBusy);
        return true;
    }
    switch (rt_->parsedReq.type) {
    case web::RequestType::kUnlock:
        handleUnlockReq(*client, rt_->parsedReq, nowMs);
        break;
    case web::RequestType::kCmd:
        handleCmdReq(*client, rt_->parsedReq, nowMs);
        break;
    case web::RequestType::kSet:
        handleSetReq(*client, rt_->parsedReq, nowMs);
        break;
    default:
        sendAck(*client, rt_->parsedReq.id, web::ErrorCode::kBadJson);
        break;
    }
    return true;
}

void WebModule::pollStatusPush(uint32_t nowMs) noexcept
{
    bool anyReady = false;
    for (const auto &slot : rt_->clients) {
        if (slot.active && (slot.syncStage == SyncStage::kReady)) {
            anyReady = true;
            break;
        }
    }
    if (!anyReady) {
        return;
    }
    auto &cur = rt_->scratchStatus;
    sampleStatus(nowMs, cur);
    auto &encodeBuf = rt_->klinkEncodeFrame->data;
    const size_t first = rt_->nextStatusClient;
    for (size_t offset = 0U; offset < rt_->clients.size(); ++offset) {
        const size_t index = (first + offset) % rt_->clients.size();
        auto &slot = rt_->clients[index];
        if (!slot.active || (slot.syncStage != SyncStage::kReady)) {
            continue;
        }
        // 为 ack/config/bye 预留发送槽位，防止 1 Hz 状态推送挤占必达响应。
        if (rt_->txMailbox.freeSlots() <= kTxReservedCtrlSlots) {
            rt_->nextStatusClient = index; // 下次从本轮未能推送的客户端开始。
            break;
        }
        const web_cfg::StatusSnapshot *prev = slot.hasLastStatus ? &slot.lastStatus : nullptr;
        const uint32_t mqttElapsedMs = nowMs - slot.lastMqttSentMs;
        bool mqttSent = false;
        bool hwSent = false;
        const size_t len =
            web_cfg::buildStatusFrame(cur, prev, encodeBuf, mqttElapsedMs, &mqttSent, &hwSent);
        if (len == 0U) {
            continue;
        }
        if (enqueueTx(slot.fd, slot.gen, std::span<const char>{encodeBuf}.first(len))) {
            const auto prevMqtt = slot.lastStatus.mqtt;
            const auto prevHw = slot.lastStatus.hw;
            slot.lastStatus = cur;
            if (mqttSent) {
                slot.lastMqttSentMs = nowMs;
            } else if (cur.mqtt.has_value()) {
                // 本轮仅因计数器节流省略了 mqtt 分组，保留上次实际发送基线供到期补发。
                slot.lastStatus.mqtt = prevMqtt;
            }
            if (!hwSent && cur.hw.has_value()) {
                // 本轮因帧长上限顺延了 hw 分组，保留上次实际发送基线供下一拍补发。
                slot.lastStatus.hw = prevHw;
            }
            slot.hasLastStatus = true;
        }
    }
}

void WebModule::selectTelemetryTargets(
    size_t budget, std::array<std::array<bool, kMaxWsClients>, 2U> &targets) noexcept
{
#if RTK_GNSS_ENABLED
    constexpr size_t kFrameKinds = 2U;
    constexpr size_t kDeliveries = kMaxWsClients * kFrameKinds;
    const size_t first = rt_->nextTelemetryDelivery;
    for (size_t offset = 0U; offset < kDeliveries && budget > 0U; ++offset) {
        const size_t delivery = (first + offset) % kDeliveries;
        const size_t client = delivery / kFrameKinds;
        const auto &slot = rt_->clients[client];
        if (!slot.active || !slot.teleOn || slot.syncStage != SyncStage::kReady) {
            continue;
        }
        targets[delivery % kFrameKinds][client] = true;
        rt_->nextTelemetryDelivery = (delivery + 1U) % kDeliveries;
        --budget;
    }
#else
    static_cast<void>(budget);
    static_cast<void>(targets);
#endif
}

void WebModule::pollTelemetryPush() noexcept
{
#if RTK_GNSS_ENABLED
    const size_t free = rt_->txMailbox.freeSlots();
    if (free <= kTxReservedCtrlSlots) {
        return;
    }

    constexpr size_t kSats = 0U;
    constexpr size_t kPos = 1U;
    constexpr size_t kFrameKinds = 2U;
    std::array<std::array<bool, kMaxWsClients>, kFrameKinds> targets{};
    selectTelemetryTargets(free - kTxReservedCtrlSlots, targets);

    // 卫星表经 prvalue 直接构造进运行态（保证复制消除），不在 kLink 栈上落 512 B 临时对象。
    data::GnssFix posSnapshot{};
    const auto readSnapshot = [&](const auto &slot) noexcept -> const auto & {
        using T = std::remove_cvref_t<decltype(slot.read())>;
        if constexpr (std::is_same_v<T, ::gnss::SatTable>) {
            // new 表达式以同类型 prvalue 初始化时 C++17 保证复制消除；construct_at 会物化栈上临时量。
            static_assert(std::is_trivially_destructible_v<::gnss::SatTable>);
            const auto *table =
                ::new (static_cast<void *>(&rt_->teleSats))::gnss::SatTable(slot.read());
            return *table;
        } else {
            posSnapshot = slot.read();
            return posSnapshot;
        }
    };
    const auto sendFrame = [&](size_t kind, const auto &snapshotSlot, auto encode) noexcept {
        if (std::ranges::find(targets[kind], true) == targets[kind].end()) {
            return;
        }
        auto &out = rt_->klinkEncodeFrame->data;
        // 先取快照，再取时钟，避免跨核刚发布的数据被当成回绕后的旧数据。
        const auto &snapshot = readSnapshot(snapshotSlot);
        const size_t len = encode(snapshot, rtos::nowMs(), std::span<char>{out});
        if (len == 0U) {
            return;
        }
        const auto frame = std::span<const char>{out}.first(len);
        for (size_t client = 0U; client < kMaxWsClients; ++client) {
            const auto &slot = rt_->clients[client];
            if (targets[kind][client] && !enqueueTx(slot.fd, slot.gen, frame)) {
                return;
            }
        }
    };
    sendFrame(kSats, ctx().data.gnssSats, web_cfg::buildSatsFrame);
    sendFrame(kPos, ctx().data.gnssFix, web_cfg::buildPosFrame);
#endif
}

bool WebModule::pollIdleExit(uint32_t nowMs) noexcept
{
    // 恢复热点保留到用户可连接并处理固件；空闲重启会清除恢复计数。
    // 首次配置重启后仍会回到热点，空闲退出没有意义。
    if (ctx().recoveryMode || ctx().firstConfig) {
        return false;
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    if (ota::transferBusy()) {
        return false;
    }
    if (rt_->otaIdleReset.exchange(false, std::memory_order_acq_rel)) {
        nowMs = rtos::nowMs();
        rt_->idleTimer.start(nowMs,
                             static_cast<uint32_t>(CONFIG_RTK_WIFI_IDLE_EXIT_S) * kMsPerSecond);
    }
#endif
    if (rt_->pendingReboot != RebootKind::kNone || rt_->pendingExit.fd >= 0) {
        return false;
    }
    const uint32_t staSnap = rt_->staState.load(std::memory_order_acquire);
    const uint32_t actSeq = web_cfg::staStateSeq(staSnap);
    if (!rt_->idleTimer.tick(web_cfg::staStateCount(staSnap), actSeq, nowMs)) {
        return false;
    }
    traceWeb(WebTrace::kIdleTrigger, static_cast<uint32_t>(CONFIG_RTK_WIFI_IDLE_EXIT_S), actSeq);
    scheduleReboot(RebootKind::kIdle, "idle", nowMs, actSeq);
    return true;
}

bool WebModule::poll(uint32_t nowMs) noexcept
{
    if ((rt_ == nullptr) || !rt_->initialized) {
        return false;
    }
    commitPendingExit(nowMs);
    schedulePowerMode();
    if (rt_->powerPauseRequested.load(std::memory_order_acquire) ||
        rt_->powerPaused.load(std::memory_order_acquire)) {
        return false;
    }
#if defined(CONFIG_RTK_WIFI_CAPTIVE_PORTAL) && CONFIG_RTK_WIFI_CAPTIVE_PORTAL
    const bool dnsMore = pollDns(nowMs);
#else
    constexpr bool dnsMore = false;
#endif
    drainCtrlEvents();
#if defined(CONFIG_RTK_WS_CONSOLE) && CONFIG_RTK_WS_CONSOLE
    pollConsoleTimeout(nowMs);
#endif
    if (!rt_->txMailbox.empty() && !rt_->txWorkQueued.load(std::memory_order_acquire)) {
        scheduleTxDrain();
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    if (rt_->pendingReboot == RebootKind::kNone &&
        rt_->otaRebootRequested.exchange(false, std::memory_order_acq_rel)) {
        // 从观察到应答完成后开始计时，同一轮检查也使用这个时刻。
        nowMs = rtos::nowMs();
        scheduleReboot(RebootKind::kOta, {}, nowMs);
    }
#endif
    if (pollPendingReboot(nowMs)) {
        return false;
    }
    const bool deliveryPending = pollPendingDeliveries();
    pollInflight(nowMs);
    pollTableRequest(nowMs);
    const uint32_t configRev = ctx().data.configRev.load(std::memory_order_acquire);
    if (rt_->configVersion != configRev) {
        rt_->configVersion = configRev;
        broadcastConfig();
    }
    const bool syncMore = pollInitialSync(nowMs);
    const bool capsPending = pollCapsPush();
    const bool rxConsumed = pollRxFrame(nowMs);
    if ((nowMs - rt_->lastStatusMs) >= kStatusPeriodMs) {
        rt_->lastStatusMs = nowMs;
        pollStatusPush(nowMs);
        rt_->telemetryDue = true;
    } else if (rt_->telemetryDue && ((nowMs - rt_->lastStatusMs) >= kTelemetryOffsetMs)) {
        rt_->telemetryDue = false;
        pollTelemetryPush();
    }

    if (pollIdleExit(nowMs)) {
        return false;
    }
    return dnsMore || deliveryPending || syncMore || capsPending ||
           (rxConsumed && !rt_->rxMailbox.empty());
}

} // namespace app
