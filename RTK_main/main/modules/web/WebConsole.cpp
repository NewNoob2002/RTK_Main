// Wi-Fi 维护终端 `/ws/console` 运行时与协议状态机（ADR-0031）。
// 线程：HTTP/WS 回调、排空与超时清理在 httpd 线程（core 0）执行；CLI 命令在静态 ws_cli 任务
//       （core 0、prio 2、4096 B 栈）串行执行；Tap 回调运行在调用方任务上下文且严禁阻塞。
// 堆：零自有堆分配；全部运行态、环形缓冲与 ws_cli 任务栈随 WebModule::Runtime 位于 BootArena。
#include "modules/web/WebConsole.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>

#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#include "app/ConsolePrivilege.hpp"
#include "cli/Console.hpp"
#include "cli/Exec.hpp"
#include "cli/Out.hpp"
#include "fw/Log.hpp"
#include "fw/Trace.hpp"
#include "modules/web/WebModule.hpp"
#include "rtos/EspStatus.hpp"
#include "rtos/SpinLock.hpp"

namespace app {
namespace {

constexpr uint32_t kWsCliTaskPrio = 2U;
constexpr BaseType_t kWsCliTaskCore = 0;
constexpr uint32_t kStopPollDelayMs = 10U;
constexpr uint32_t kStopMaxPolls = 50U;
constexpr uint16_t kOnlineTtlSeconds = 15U;
constexpr uint16_t kOfflineTtlSeconds = 300U;
constexpr uint8_t kNonceFlagPubkeyReady = 1U;
constexpr uint8_t kNonceFlagOffline = 2U;
constexpr uint8_t kBusyReasonSession = 1U;
constexpr uint8_t kBusyReasonInflight = 2U;
constexpr uint8_t kBusyReasonBadFrame = 3U;
constexpr uint8_t kBusyReasonUnauth = 4U;
constexpr uint8_t kBusyReasonOtaPaused = 5U;
constexpr uint8_t kAuthStatusOk = 0U;
constexpr uint8_t kAuthStatusBadSig = 1U;
constexpr uint8_t kAuthStatusExpired = 2U;
constexpr uint8_t kAuthStatusThrottled = 3U;
constexpr uint8_t kAuthStatusDisabled = 4U;
constexpr uint8_t kEndFlagTruncated = 1U;

// RFC 6455 / ADR-0031 关闭码（大端 2 字节）。
constexpr std::array<uint8_t, 2U> kCloseNormal{0x03U, 0xE8U};      // 1000
constexpr std::array<uint8_t, 2U> kCloseGoingAway{0x03U, 0xE9U};   // 1001
constexpr std::array<uint8_t, 2U> kCloseUnsupported{0x03U, 0xEBU}; // 1003
constexpr std::array<uint8_t, 2U> kCloseTooBig{0x03U, 0xF1U};      // 1009
constexpr std::array<uint8_t, 2U> kCloseAuthFail{0x11U, 0x31U};    // 4401
constexpr std::array<uint8_t, 2U> kCloseDisabled{0x11U, 0x33U};    // 4403
constexpr std::array<uint8_t, 2U> kCloseBusy{0x11U, 0x39U};        // 4409
constexpr std::array<uint8_t, 2U> kCloseThrottled{0x11U, 0x4DU};   // 4429

/** 作用域内屏蔽当前任务的 Tap 回调，防止 httpd 发送期日志回环。 */
class ScopedTapMute final {
public:
    /** @brief 构造时屏蔽当前任务的 Tap 回调。 */
    ScopedTapMute() noexcept
    {
        cli::setOutTapMutedTask(xTaskGetCurrentTaskHandle());
    }
    /** @brief 析构时解除当前任务的 Tap 屏蔽。 */
    ~ScopedTapMute() noexcept
    {
        cli::setOutTapMutedTask(nullptr);
    }
    ScopedTapMute(const ScopedTapMute &) = delete;
    ScopedTapMute &operator=(const ScopedTapMute &) = delete;
};

/** @brief 在 cli::execLine 的命令互斥锁内提升单次维护权限。 @param ctx: std::optional<ScopedExecPrivilege> 指针。 */
void enterMaintPrivilege(void *ctx) noexcept
{
    auto *scope = static_cast<std::optional<ScopedExecPrivilege> *>(ctx);
    if (scope != nullptr) {
        scope->emplace(ExecPrivilege::kAdmin, true);
    }
}

/** @brief 在释放 cli::execLine 命令互斥锁前恢复默认权限。 @param ctx: std::optional<ScopedExecPrivilege> 指针。 */
void leaveMaintPrivilege(void *ctx) noexcept
{
    auto *scope = static_cast<std::optional<ScopedExecPrivilege> *>(ctx);
    if (scope != nullptr) {
        scope->reset();
    }
}

/** @brief 将协议帧类型枚举转为单字节标签。 @param type: 协议帧类型。 @retval 单字节 ASCII 标签。 */
constexpr uint8_t frameTag(web_console::FrameType type) noexcept
{
    // FrameType 底层类型为 uint8_t。
    return static_cast<uint8_t>(type);
}

/** @brief 将认证状态枚举映射为线路协议状态字节。 @param status: 内部认证状态。 @retval 线路状态码。 */
uint8_t toWireAuthStatus(web_console::AuthStatus status) noexcept
{
    switch (status) {
    case web_console::AuthStatus::kOk:
        return kAuthStatusOk;
    case web_console::AuthStatus::kBadSignature:
        return kAuthStatusBadSig;
    case web_console::AuthStatus::kExpired:
        return kAuthStatusExpired;
    case web_console::AuthStatus::kThrottled:
        return kAuthStatusThrottled;
    case web_console::AuthStatus::kDisabled:
    default:
        return kAuthStatusDisabled;
    }
}

/** @brief 在同步 httpd 回调中发送一帧 Binary 数据。 @param req: HTTP 请求。 @param payload: 载荷视图。 @retval 发送结果。 */
esp_err_t sendBinarySync(httpd_req_t *req, std::span<uint8_t> payload) noexcept
{
    const ScopedTapMute mute;
    httpd_ws_frame_t frame{};
    frame.final = true;
    frame.type = HTTPD_WS_TYPE_BINARY;
    frame.payload = payload.data();
    frame.len = payload.size();
    return httpd_ws_send_frame(req, &frame);
}

/** @brief 在同步 httpd 回调中发送 RFC 6455 Close 帧。 @param req: HTTP 请求。 @param code: 大端两字节关闭码。 */
void sendCloseSync(httpd_req_t *req, std::array<uint8_t, 2U> code) noexcept
{
    const ScopedTapMute mute;
    httpd_ws_frame_t frame{};
    frame.final = true;
    frame.type = HTTPD_WS_TYPE_CLOSE;
    frame.payload = code.data();
    frame.len = code.size();
    static_cast<void>(httpd_ws_send_frame(req, &frame));
}

/** @brief 在 httpd 线程异步发送一帧 Binary 数据并刷新 LRU。 @param httpd: 服务器句柄。 @param fd: 套接字。 @param payload: 载荷视图。 @retval 发送结果。 */
esp_err_t sendBinaryAsync(httpd_handle_t httpd, int fd, std::span<uint8_t> payload) noexcept
{
    const ScopedTapMute mute;
    httpd_ws_frame_t frame{};
    frame.final = true;
    frame.type = HTTPD_WS_TYPE_BINARY;
    frame.payload = payload.data();
    frame.len = payload.size();
    const esp_err_t err = httpd_ws_send_frame_async(httpd, fd, &frame);
    if (err == ESP_OK) {
        static_cast<void>(httpd_sess_update_lru_counter(httpd, fd));
    }
    return err;
}

/** @brief 在 httpd 线程异步发送 Close 帧并触发关闭套接字。 @param httpd: 服务器句柄。 @param fd: 套接字。 @param code: 大端两字节关闭码。 */
void closeSocketAsync(httpd_handle_t httpd, int fd, std::array<uint8_t, 2U> code) noexcept
{
    const ScopedTapMute mute;
    if ((httpd == nullptr) || (fd < 0)) {
        return;
    }
    if (httpd_ws_get_fd_info(httpd, fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        httpd_ws_frame_t frame{};
        frame.final = true;
        frame.type = HTTPD_WS_TYPE_CLOSE;
        frame.payload = code.data();
        frame.len = code.size();
        static_cast<void>(httpd_ws_send_frame_async(httpd, fd, &frame));
    }
    if (httpd_sess_trigger_close(httpd, fd) != ESP_OK) {
        static_cast<void>(shutdown(fd, SHUT_RDWR));
    }
}

/** @brief 向当前同步请求发送 B 帧（忙/拒绝）。 @param req: HTTP 请求。 @param rt: 维护运行态。 @param reason: 拒绝原因码。 @param sequence: 关联命令序号。 */
void sendBusySync(httpd_req_t *req, WebConsoleRuntime &rt, uint8_t reason,
                  uint16_t sequence) noexcept
{
    const size_t len = web_console::encodeBusy({reason, sequence}, rt.txScratch);
    if (len != 0U) {
        static_cast<void>(sendBinarySync(req, std::span{rt.txScratch}.first(len)));
    }
}

/** @brief 构造并同步发送 N 帧（在线或离线挑战）。 @param req: HTTP 请求。 @param rt: 维护运行态。 @param flags: 标志位。 @param ttlSeconds: 有效秒数。 @retval 发送结果。 */
esp_err_t sendNonceSync(httpd_req_t *req, WebConsoleRuntime &rt, uint8_t flags,
                        uint16_t ttlSeconds) noexcept
{
    rt.nonceScratch.protocolVersion = 1U;
    rt.nonceScratch.flags = flags;
    rt.nonceScratch.ttlSeconds = ttlSeconds;
    rt.nonceScratch.serialLength = rt.serialLen;
    if (rt.serialLen > 0U) {
        std::memcpy(rt.nonceScratch.serial.data(), rt.serial.data(), rt.serialLen);
    }
    const size_t len = web_console::encodeNonce(rt.nonceScratch, rt.txScratch);
    if (len == 0U) {
        return ESP_FAIL;
    }
    return sendBinarySync(req, std::span{rt.txScratch}.first(len));
}

/** @brief 新维护连接接入时复位会话态并记录套接字。 @param con: 维护运行态。 @param newFd: 新连接套接字。 @param now: 当前单调时间。 */
void bindNewConsoleSession(WebConsoleRuntime &con, int newFd, uint32_t now) noexcept
{
    taskENTER_CRITICAL(&con.stateLock);
    ++con.sessionGen;
    con.authenticated = false;
    con.logEnabled = false;
    con.otaPauseNoticePending = false;
    con.endPending = false;
    con.drainQueued = false;
    if (!con.commandRunning) {
        con.commandInflight = false;
        con.output.resetAll();
    }
    con.log.resetAll();
    taskEXIT_CRITICAL(&con.stateLock);

    con.fd = newFd;
    con.connectedMs = now;
    con.lastActivityMs = now;
    con.lastDropReportMs = now;
    con.lastReportedOutputDrop = 0U;
    con.lastReportedLogDrop = 0U;
    con.connected.store(true, std::memory_order_release);
}

/** @brief 校验维护通道单槽、限速与公钥准入条件。 @param req: HTTP 请求。 @param con: 维护运行态。 @param newFd: 新套接字。 @param now: 当前时间。 @retval true 放行；false 已回复拒绝帧。 */
bool admitConsoleHandshake(httpd_req_t *req, WebConsoleRuntime &con, int newFd,
                           uint32_t now) noexcept
{
    if ((con.fd >= 0) && (con.fd != newFd)) {
        sendBusySync(req, con, kBusyReasonSession, 0U);
        sendCloseSync(req, kCloseBusy);
        return false;
    }
    if (const uint16_t retryAfter = con.auth.retryAfter(now); retryAfter != 0U) {
        const size_t len = web_console::encodeAuthResult(
            {.status = kAuthStatusThrottled, .retryAfterSeconds = retryAfter}, con.txScratch);
        if (len != 0U) {
            static_cast<void>(sendBinarySync(req, std::span{con.txScratch}.first(len)));
        }
        sendCloseSync(req, kCloseThrottled);
        return false;
    }
    if (!con.auth.publicKeyReady()) {
        con.nonceScratch.challenge.fill(0U);
        static_cast<void>(sendNonceSync(req, con, 0U, kOnlineTtlSeconds));
        sendCloseSync(req, kCloseDisabled);
        return false;
    }
    return true;
}

/** @brief 处理未认证阶段的离线挑战申请帧 R。 @param req: HTTP 请求。 @param con: 维护运行态。 @param payload: 原始帧。 @param now: 当前时间。 @retval 处理状态。 */
esp_err_t handleConsoleOfflineFrame(httpd_req_t *req, WebConsoleRuntime &con,
                                    std::span<const uint8_t> payload, uint32_t now) noexcept
{
    if (con.authenticated || !web_console::decodeOfflineRequest(payload)) {
        sendBusySync(req, con, kBusyReasonBadFrame, 0U);
        return ESP_OK;
    }
    const std::string_view sn{con.serial.data(), con.serialLen};
    if (!con.auth.issueOffline(sn, now, con.nonceScratch.challenge)) {
        sendCloseSync(req, kCloseDisabled);
        return ESP_FAIL;
    }
    static_cast<void>(
        sendNonceSync(req, con, kNonceFlagPubkeyReady | kNonceFlagOffline, kOfflineTtlSeconds));
    sendCloseSync(req, kCloseNormal);
    return ESP_FAIL; // 下发离线挑战后立即断开，释放唯一维护槽位。
}

/** @brief 处理认证应答帧 A 并下发 K 结果。 @param req: HTTP 请求。 @param con: 维护运行态。 @param payload: 原始帧。 @param now: 当前时间。 @retval ESP_OK 通过；ESP_FAIL 关闭连接。 */
esp_err_t handleConsoleAuthFrame(httpd_req_t *req, WebConsoleRuntime &con,
                                 std::span<const uint8_t> payload, uint32_t now) noexcept
{
    web_console::AuthFrame authFrame{};
    if (con.authenticated || !web_console::decodeAuth(payload, authFrame)) {
        sendBusySync(req, con, kBusyReasonBadFrame, 0U);
        return ESP_OK;
    }
    const std::string_view sn{con.serial.data(), con.serialLen};
    const auto res = con.auth.authenticate(authFrame.mode, sn, authFrame.signature, now);
    web_console::AuthResultFrame wire{};
    wire.status = toWireAuthStatus(res.status);
    wire.retryAfterSeconds = res.retryAfterSeconds;
    wire.profile = res.profile;
    wire.fingerprint = res.fingerprint;
    const size_t kLen = web_console::encodeAuthResult(wire, con.txScratch);
    if (kLen != 0U) {
        static_cast<void>(sendBinarySync(req, std::span{con.txScratch}.first(kLen)));
    }
    if (res.status != web_console::AuthStatus::kOk) {
        const auto closeCode =
            (res.status == web_console::AuthStatus::kThrottled)
                ? kCloseThrottled
                : ((res.status == web_console::AuthStatus::kDisabled) ? kCloseDisabled
                                                                      : kCloseAuthFail);
        sendCloseSync(req, closeCode);
        return ESP_FAIL;
    }
    taskENTER_CRITICAL(&con.stateLock);
    con.authenticated = true;
    con.lastDropReportMs = now;
    con.lastReportedOutputDrop = con.output.dropped();
    con.lastReportedLogDrop = con.log.dropped();
    const bool paused = con.otaPaused;
    taskEXIT_CRITICAL(&con.stateLock);
    if (paused) {
        sendBusySync(req, con, kBusyReasonOtaPaused, 0U);
    }
    return ESP_OK;
}

/** @brief 分派已认证后的流控帧 S 与命令帧 C。 @param req: HTTP 请求。 @param con: 维护运行态。 @param payload: 原始帧。 @retval 处理状态。 */
esp_err_t handleConsoleAuthedFrame(httpd_req_t *req, WebConsoleRuntime &con,
                                   std::span<const uint8_t> payload) noexcept
{
    const uint8_t tag = payload[0];
    if (tag == frameTag(web_console::FrameType::kStream)) {
        web_console::StreamFrame stream{};
        if (!web_console::decodeStream(payload, stream)) {
            sendBusySync(req, con, kBusyReasonBadFrame, 0U);
            return ESP_OK;
        }
        const bool enableLog = (stream.flags & 1U) != 0U;
        taskENTER_CRITICAL(&con.stateLock);
        con.logEnabled = enableLog;
        const bool paused = con.otaPaused;
        taskEXIT_CRITICAL(&con.stateLock);
        if (enableLog && paused) {
            sendBusySync(req, con, kBusyReasonOtaPaused, 0U);
        }
        return ESP_OK;
    }
    if (tag == frameTag(web_console::FrameType::kCommand)) {
        if (!web_console::decodeCommand(payload, con.cmdScratch)) {
            sendBusySync(req, con, kBusyReasonBadFrame, 0U);
            return ESP_OK;
        }
        const std::string_view cmdLine{con.cmdScratch.command.data(), con.cmdScratch.commandLength};
        if (!con.submitCommand(con.cmdScratch.sequence, cmdLine)) {
            sendBusySync(req, con, kBusyReasonInflight, con.cmdScratch.sequence);
        }
        return ESP_OK;
    }
    sendBusySync(req, con, kBusyReasonBadFrame, 0U);
    return ESP_OK;
}

/** @brief 排空发送上下文：在单次工作项预算内顺序发出 Binary 帧。 */
struct DrainCtx {
    httpd_handle_t httpd = nullptr;
    WebConsoleRuntime *con = nullptr;
    size_t sent = 0U;
    bool failed = false;

    /** @brief 发送 txScratch 前 frameLen 字节并在失败时触发关断。 @param frameLen: 帧字节数。 */
    void send(size_t frameLen) noexcept
    {
        if (sendBinaryAsync(httpd, con->fd, std::span{con->txScratch}.first(frameLen)) != ESP_OK) {
            failed = true;
            closeSocketAsync(httpd, con->fd, kCloseGoingAway);
            return;
        }
        ++sent;
    }

    /** @brief 是否尚余帧预算且未出错。 @retval true 可继续发送。 */
    [[nodiscard]] bool canSend() const noexcept
    {
        return !failed && (sent < WebConsoleRuntime::kMaxFramesPerDrain);
    }
};

/** @brief 取 txScratch 跳过首字节标签后的 char 写入视图。 @param con: 维护运行态。 @retval 1023 B 载荷视图。 */
std::span<char> streamPayloadDest(WebConsoleRuntime &con) noexcept
{
    const auto body = std::span{con.txScratch}.subspan(1U);
    // uint8_t 与 char 在 ESP32 上可安全互转用于原始字节流传输。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return {reinterpret_cast<char *>(body.data()), body.size()};
}

/** @brief 严格优先排空 O 通道，并在 O 读空后下发 E 帧与释放单在途锁。 @param drain: 排空上下文。 */
void drainOutputAndEnd(DrainCtx &drain) noexcept
{
    auto &con = *drain.con;
    while (drain.canSend()) {
        const size_t n = con.output.read(streamPayloadDest(con));
        if (n == 0U) {
            break;
        }
        con.txScratch[0] = frameTag(web_console::FrameType::kOutput);
        drain.send(1U + n);
    }
    if (!drain.canSend() || (con.output.size() != 0U)) {
        return;
    }
    bool emitEnd = false;
    web_console::CommandEndFrame endFrame{};
    taskENTER_CRITICAL(&con.stateLock);
    if (con.endPending && (con.commandGen == con.sessionGen) && (con.output.size() == 0U)) {
        endFrame.sequence = con.endSequence;
        endFrame.result = con.endResult;
        endFrame.flags = con.endTruncated ? kEndFlagTruncated : 0U;
        con.endPending = false;
        con.commandInflight = false;
        emitEnd = true;
    }
    taskEXIT_CRITICAL(&con.stateLock);
    if (emitEnd) {
        const size_t len = web_console::encodeCommandEnd(endFrame, con.txScratch);
        if (len != 0U) {
            drain.send(len);
        }
    }
}

/** @brief 排空 L 异步日志流并按 1 Hz 上报 D 丢弃统计。 @param drain: 排空上下文。 */
void drainLogAndDropped(DrainCtx &drain) noexcept
{
    auto &con = *drain.con;
    while (drain.canSend()) {
        taskENTER_CRITICAL(&con.stateLock);
        const bool canSendLog = con.authenticated && con.logEnabled && !con.otaPaused;
        taskEXIT_CRITICAL(&con.stateLock);
        if (!canSendLog) {
            break;
        }
        const size_t n = con.log.read(streamPayloadDest(con));
        if (n == 0U) {
            break;
        }
        con.txScratch[0] = frameTag(web_console::FrameType::kLog);
        drain.send(1U + n);
    }
    if (!drain.canSend()) {
        return;
    }
    const uint32_t now = rtos::nowMs();
    const uint32_t oDrop = con.output.dropped();
    const uint32_t lDrop = con.log.dropped();
    if (((oDrop != con.lastReportedOutputDrop) || (lDrop != con.lastReportedLogDrop)) &&
        ((now - con.lastDropReportMs) >= WebConsoleRuntime::kDropReportPeriodMs)) {
        const size_t len = web_console::encodeDropped({oDrop, lDrop}, con.txScratch);
        if (len != 0U) {
            drain.send(len);
            if (!drain.failed) {
                con.lastReportedOutputDrop = oDrop;
                con.lastReportedLogDrop = lDrop;
                con.lastDropReportMs = now;
            }
        }
    }
}

} // namespace

fw::Status WebConsoleRuntime::start(ScheduleFn scheduleFn, void *ctx) noexcept
{
    if (started || (scheduleFn == nullptr)) {
        return fw::Status::kInvalidState;
    }
    output.bindLock(rtos::spinLockOps(outputLock));
    log.bindLock(rtos::spinLockOps(logLock));
    output.resetAll();
    log.resetAll();
    commandSignal = xSemaphoreCreateBinaryStatic(&commandSignalStorage);
    if (commandSignal == nullptr) {
        return fw::Status::kNoSpace;
    }
    schedule = scheduleFn;
    scheduleCtx = ctx;
    stopRequested = false;
    taskStopped.store(false, std::memory_order_release);
    // 绑核 core 0、优先级 2、4096 B 静态栈（与 UART0 REPL 同级，隔离 core 1 实时链路）。
    const fw::Status status = task.start(taskStack, "ws_cli", kWsCliTaskPrio, kWsCliTaskCore,
                                         &WebConsoleRuntime::taskEntry, this);
    if (!fw::isOk(status)) {
        commandSignal = nullptr;
        schedule = nullptr;
        scheduleCtx = nullptr;
        return status;
    }
    started = true;
    return fw::Status::kOk;
}

void WebConsoleRuntime::detachTap() noexcept
{
    cli::setOutTap(nullptr, nullptr);
    taskENTER_CRITICAL(&stateLock);
    schedule = nullptr;
    scheduleCtx = nullptr;
    authenticated = false;
    logEnabled = false;
    drainQueued = false;
    taskEXIT_CRITICAL(&stateLock);
}

void WebConsoleRuntime::stopTask() noexcept
{
    detachTap();
    if (!started) {
        return;
    }
    taskENTER_CRITICAL(&stateLock);
    stopRequested = true;
    taskEXIT_CRITICAL(&stateLock);
    if (commandSignal != nullptr) {
        static_cast<void>(xSemaphoreGive(commandSignal));
    }
    for (uint32_t i = 0U; (i < kStopMaxPolls) && !taskStopped.load(std::memory_order_acquire);
         ++i) {
        vTaskDelay(pdMS_TO_TICKS(kStopPollDelayMs));
    }
    started = false;
}

bool WebConsoleRuntime::submitCommand(uint16_t sequence, std::string_view line) noexcept
{
    if ((commandSignal == nullptr) || line.empty() ||
        (line.size() > web_console::kMaxCommandBytes)) {
        return false;
    }
    taskENTER_CRITICAL(&stateLock);
    if (commandInflight || stopRequested || !authenticated) {
        taskEXIT_CRITICAL(&stateLock);
        return false;
    }
    pendingCommand.sequence = sequence;
    pendingCommand.length = line.size();
    std::memcpy(pendingCommand.line.data(), line.data(), line.size());
    pendingCommand.line[line.size()] = '\0';
    commandGen = sessionGen;
    commandRunning = true;
    commandInflight = true;
    endPending = false;
    endTruncated = false;
    cmdStartOutputDrop = output.dropped();
    output.clearData();
    taskEXIT_CRITICAL(&stateLock);
    static_cast<void>(xSemaphoreGive(commandSignal));
    return true;
}

void WebConsoleRuntime::scheduleDrain() noexcept
{
    ScheduleFn fn = nullptr;
    void *ctx = nullptr;
    taskENTER_CRITICAL(&stateLock);
    if (drainQueued || (schedule == nullptr)) {
        taskEXIT_CRITICAL(&stateLock);
        return;
    }
    drainQueued = true;
    fn = schedule;
    ctx = scheduleCtx;
    taskEXIT_CRITICAL(&stateLock);
    fn(ctx);
}

void WebConsoleRuntime::outTap(void *ctx, const char *text, size_t len) noexcept
{
    auto *self = static_cast<WebConsoleRuntime *>(ctx);
    if ((self == nullptr) || (text == nullptr) || (len == 0U)) {
        return;
    }
    const TaskHandle_t current = xTaskGetCurrentTaskHandle();
    taskENTER_CRITICAL(&self->stateLock);
    const bool isCommandOutput =
        (self->taskHandle != nullptr) && (current == self->taskHandle) && self->commandRunning;
    const bool isLogOutput =
        !isCommandOutput && self->authenticated && self->logEnabled && !self->otaPaused;
    taskEXIT_CRITICAL(&self->stateLock);

    if (isCommandOutput) {
        static_cast<void>(self->output.write({text, len}));
    } else if (isLogOutput) {
        static_cast<void>(self->log.write({text, len}));
    } else {
        return;
    }
    self->scheduleDrain();
}

void WebConsoleRuntime::taskEntry(void *arg) noexcept
{
    auto *self = static_cast<WebConsoleRuntime *>(arg);
    if (self != nullptr) {
        self->runTask();
    }
    vTaskDelete(nullptr);
}

void WebConsoleRuntime::runTask() noexcept
{
    taskENTER_CRITICAL(&stateLock);
    taskHandle = xTaskGetCurrentTaskHandle();
    taskEXIT_CRITICAL(&stateLock);
    cli::setOutTap(&WebConsoleRuntime::outTap, this);

    for (;;) {
        if (xSemaphoreTake(commandSignal, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        taskENTER_CRITICAL(&stateLock);
        const bool stop = stopRequested;
        const bool hasCmd = commandRunning;
        const uint32_t gen = commandGen;
        if (!stop && hasCmd) {
            activeCommand = pendingCommand;
        }
        taskEXIT_CRITICAL(&stateLock);

        if (stop) {
            taskStopped.store(true, std::memory_order_release);
            return;
        }
        if (!hasCmd) {
            continue;
        }

        int result = cli::kCmdFail;
        std::optional<ScopedExecPrivilege> privScope{};
        const std::string_view line{activeCommand.line.data(), activeCommand.length};
        if (!cli::execLine(line, result, &enterMaintPrivilege, &leaveMaintPrivilege, &privScope)) {
            cli::outPrintf("ERR bad command\n");
            result = cli::kCmdFail;
        }

        bool notifyDrain = false;
        taskENTER_CRITICAL(&stateLock);
        commandRunning = false;
        if ((gen == sessionGen) && authenticated) {
            endSequence = activeCommand.sequence;
            endResult = result;
            endTruncated = (output.dropped() != cmdStartOutputDrop);
            endPending = true;
            notifyDrain = true;
        } else {
            // 会话在命令执行期间已断开：丢弃残余 O 字节并释放单在途锁。
            output.clearData();
            endPending = false;
            commandInflight = false;
        }
        taskEXIT_CRITICAL(&stateLock);
        if (notifyDrain) {
            scheduleDrain();
        }
    }
}

// ---- WebModule 维护终端集成方法 ----

esp_err_t WebModule::registerConsoleHandler() noexcept
{
    httpd_uri_t uri{};
    uri.uri = "/ws/console";
    uri.method = HTTP_GET;
    uri.handler = &WebModule::handleWsConsole;
    uri.user_ctx = this;
    uri.is_websocket = true;
    uri.ws_post_handshake_cb = &WebModule::handleWsConsolePostHandshake;
    return httpd_register_uri_handler(rt_->httpd, &uri);
}

fw::Result WebModule::initConsole(std::string_view serial) noexcept
{
    auto &con = rt_->console;
    con.serialLen = std::min(serial.size(), con.serial.size() - 1U);
    if (con.serialLen > 0U) {
        std::memcpy(con.serial.data(), serial.data(), con.serialLen);
    }
    con.serial[con.serialLen] = '\0';
#if defined(CONFIG_RTK_MAINT_PUBKEY_HEX)
    static_cast<void>(con.auth.setPublicKey(CONFIG_RTK_MAINT_PUBKEY_HEX));
#endif
    con.fd = -1;
    con.connected.store(false, std::memory_order_release);
    con.tickQueued.store(false, std::memory_order_release);
    con.lastTickMs = rtos::nowMs();
    const fw::Status status = con.start(&WebModule::scheduleConsoleDrainFromTap, this);
    if (!fw::isOk(status)) {
        FW_LOGE(fw::TraceCat::kSys, "<web> ws_cli task start failed");
        return fw::Result::kNoSpace;
    }
    return fw::Result::kOk;
}

void WebModule::scheduleConsoleDrainFromTap(void *arg) noexcept
{
    auto *self = static_cast<WebModule *>(arg);
    if ((self == nullptr) || (self->rt_ == nullptr) || (self->rt_->httpd == nullptr)) {
        return;
    }
    if (httpd_queue_work(self->rt_->httpd, &WebModule::onConsoleDrainWork, self) != ESP_OK) {
        taskENTER_CRITICAL(&self->rt_->console.stateLock);
        self->rt_->console.drainQueued = false;
        taskEXIT_CRITICAL(&self->rt_->console.stateLock);
    }
}

esp_err_t WebModule::handleWsConsolePostHandshake(httpd_req_t *req) noexcept
{
    auto *self = static_cast<WebModule *>(req->user_ctx);
    if ((self == nullptr) || (self->rt_ == nullptr) ||
        self->rt_->powerPauseRequested.load(std::memory_order_acquire) ||
        !self->isCanonicalHost(req)) {
        return ESP_FAIL;
    }
    auto &con = self->rt_->console;
    const int newFd = httpd_req_to_sockfd(req);
    const uint32_t now = rtos::nowMs();
    if (!admitConsoleHandshake(req, con, newFd, now)) {
        return ESP_FAIL;
    }
    const std::string_view sn{con.serial.data(), con.serialLen};
    if (!con.auth.issueOnline(sn, now, con.nonceScratch.challenge)) {
        sendCloseSync(req, kCloseDisabled);
        return ESP_FAIL;
    }
    bindNewConsoleSession(con, newFd, now);
    if (sendNonceSync(req, con, kNonceFlagPubkeyReady, kOnlineTtlSeconds) != ESP_OK) {
        self->onConsoleClose(newFd);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t WebModule::handleWsConsole(httpd_req_t *req) noexcept
{
    const auto *self = static_cast<const WebModule *>(req->user_ctx);
    if ((self == nullptr) || (self->rt_ == nullptr) ||
        self->rt_->powerPauseRequested.load(std::memory_order_acquire)) {
        return ESP_FAIL;
    }
    auto &con = self->rt_->console;
    const int fd = httpd_req_to_sockfd(req);
    if (fd != con.fd) {
        return ESP_FAIL;
    }
    httpd_ws_frame_t pkt{};
    esp_err_t err = httpd_ws_recv_frame(req, &pkt, 0U);
    if ((err != ESP_OK) || (pkt.type == HTTPD_WS_TYPE_CLOSE)) {
        return err;
    }
    if ((pkt.type == HTTPD_WS_TYPE_CONTINUE) || !pkt.final || (pkt.type != HTTPD_WS_TYPE_BINARY)) {
        sendCloseSync(req, kCloseUnsupported);
        return ESP_FAIL;
    }
    if (pkt.len > WebConsoleRuntime::kMaxRxFrameBytes) {
        sendCloseSync(req, kCloseTooBig);
        return ESP_FAIL;
    }
    if (pkt.len == 0U) {
        sendBusySync(req, con, kBusyReasonBadFrame, 0U);
        return ESP_OK;
    }
    pkt.payload = con.rxScratch.data();
    err = httpd_ws_recv_frame(req, &pkt, pkt.len);
    if (err != ESP_OK) {
        return err;
    }
    const uint32_t now = rtos::nowMs();
    con.lastActivityMs = now;
    static_cast<void>(httpd_sess_update_lru_counter(self->rt_->httpd, fd));

    const auto payload = std::span<const uint8_t>{con.rxScratch}.first(pkt.len);
    const uint8_t tag = payload[0];
    if (tag == frameTag(web_console::FrameType::kHeartbeat)) {
        if (!web_console::decodeHeartbeat(payload)) {
            sendBusySync(req, con, kBusyReasonBadFrame, 0U);
        }
        return ESP_OK;
    }
    if (tag == frameTag(web_console::FrameType::kOfflineRequest)) {
        return handleConsoleOfflineFrame(req, con, payload, now);
    }
    if (tag == frameTag(web_console::FrameType::kAuth)) {
        return handleConsoleAuthFrame(req, con, payload, now);
    }
    if (!con.authenticated) {
        sendBusySync(req, con, kBusyReasonUnauth, 0U);
        return ESP_OK;
    }
    return handleConsoleAuthedFrame(req, con, payload);
}

void WebModule::onConsoleClose(int sockfd) noexcept
{
    auto &con = rt_->console;
    if (sockfd != con.fd) {
        return;
    }
    con.fd = -1;
    con.connected.store(false, std::memory_order_release);
    taskENTER_CRITICAL(&con.stateLock);
    ++con.sessionGen;
    con.authenticated = false;
    con.logEnabled = false;
    con.otaPauseNoticePending = false;
    con.drainQueued = false;
    if (!con.commandRunning) {
        con.endPending = false;
        con.commandInflight = false;
        con.output.clearData();
    }
    con.log.clearData();
    taskEXIT_CRITICAL(&con.stateLock);
}

void WebModule::onConsoleDrainWork(void *arg) noexcept
{
    const auto *self = static_cast<const WebModule *>(arg);
    if ((self == nullptr) || (self->rt_ == nullptr) || (self->rt_->httpd == nullptr)) {
        return;
    }
    const ScopedTapMute mute;
    auto &con = self->rt_->console;

    taskENTER_CRITICAL(&con.stateLock);
    con.drainQueued = false;
    const bool authOk = con.authenticated;
    const bool otaNotice = con.otaPauseNoticePending;
    con.otaPauseNoticePending = false;
    taskEXIT_CRITICAL(&con.stateLock);

    if ((con.fd < 0) || !authOk ||
        (httpd_ws_get_fd_info(self->rt_->httpd, con.fd) != HTTPD_WS_CLIENT_WEBSOCKET)) {
        return;
    }

    DrainCtx drain{.httpd = self->rt_->httpd, .con = &con};
    if (otaNotice && drain.canSend()) {
        const size_t len = web_console::encodeBusy({kBusyReasonOtaPaused, 0U}, con.txScratch);
        if (len != 0U) {
            drain.send(len);
        }
    }
    drainOutputAndEnd(drain);
    drainLogAndDropped(drain);
    if (drain.failed) {
        return;
    }
    taskENTER_CRITICAL(&con.stateLock);
    const bool moreWork = (con.output.size() != 0U) || con.endPending ||
                          con.otaPauseNoticePending ||
                          (con.logEnabled && !con.otaPaused && (con.log.size() != 0U));
    taskEXIT_CRITICAL(&con.stateLock);
    if (moreWork) {
        con.scheduleDrain();
    }
}

void WebModule::pollConsoleTimeout(uint32_t nowMs) noexcept
{
    auto &con = rt_->console;
    if (!con.connected.load(std::memory_order_acquire) || (rt_->httpd == nullptr)) {
        return;
    }
    if ((nowMs - con.lastTickMs) < WebConsoleRuntime::kDropReportPeriodMs) {
        return;
    }
    if (con.tickQueued.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    con.lastTickMs = nowMs;
    if (httpd_queue_work(rt_->httpd, &WebModule::onConsoleTickWork, this) != ESP_OK) {
        con.tickQueued.store(false, std::memory_order_release);
    }
}

void WebModule::onConsoleTickWork(void *arg) noexcept
{
    const auto *self = static_cast<const WebModule *>(arg);
    if ((self == nullptr) || (self->rt_ == nullptr)) {
        return;
    }
    auto &con = self->rt_->console;
    con.tickQueued.store(false, std::memory_order_release);
    if ((self->rt_->httpd == nullptr) || (con.fd < 0)) {
        return;
    }
    const uint32_t now = rtos::nowMs();
    if (!con.authenticated) {
        if ((now - con.connectedMs) >= WebConsoleRuntime::kAuthTimeoutMs) {
            const size_t len =
                web_console::encodeAuthResult({.status = kAuthStatusExpired}, con.txScratch);
            if (len != 0U) {
                static_cast<void>(
                    sendBinaryAsync(self->rt_->httpd, con.fd, std::span{con.txScratch}.first(len)));
            }
            closeSocketAsync(self->rt_->httpd, con.fd, kCloseAuthFail);
        }
        return;
    }
    taskENTER_CRITICAL(&con.stateLock);
    const bool inflight = con.commandInflight;
    taskEXIT_CRITICAL(&con.stateLock);
    if (!inflight && ((now - con.lastActivityMs) >= WebConsoleRuntime::kIdleTimeoutMs)) {
        closeSocketAsync(self->rt_->httpd, con.fd, kCloseNormal);
        return;
    }
    // 若存在新增丢弃计数且已满 1 Hz 周期，主动唤醒排空以发送 D 帧。
    if (((con.output.dropped() != con.lastReportedOutputDrop) ||
         (con.log.dropped() != con.lastReportedLogDrop)) &&
        ((now - con.lastDropReportMs) >= WebConsoleRuntime::kDropReportPeriodMs)) {
        con.scheduleDrain();
    }
}

void WebModule::setConsoleOtaPaused(bool paused) noexcept
{
    if (rt_ == nullptr) {
        return;
    }
    auto &con = rt_->console;
    taskENTER_CRITICAL(&con.stateLock);
    con.otaPaused = paused;
    const bool authOk = con.authenticated;
    if (paused && authOk) {
        con.otaPauseNoticePending = false;
    }
    taskEXIT_CRITICAL(&con.stateLock);

    // 本函数由 WebOta 在 httpd 线程调用，暂停时立即下发 B(5 OTA_PAUSED) 告知客户端。
    if (paused && authOk && (rt_->httpd != nullptr) && (con.fd >= 0)) {
        const size_t len = web_console::encodeBusy({kBusyReasonOtaPaused, 0U}, con.txScratch);
        if (len != 0U) {
            static_cast<void>(
                sendBinaryAsync(rt_->httpd, con.fd, std::span{con.txScratch}.first(len)));
        }
    } else if (!paused && authOk && (con.log.size() != 0U)) {
        con.scheduleDrain();
    }
}

void WebModule::closeConsoleGoingAway() noexcept
{
    if ((rt_ == nullptr) || (rt_->httpd == nullptr)) {
        return;
    }
    const auto &con = rt_->console;
    if (con.fd >= 0) {
        closeSocketAsync(rt_->httpd, con.fd, kCloseGoingAway);
    }
}

void WebModule::scheduleConsoleGoingAway() noexcept
{
    if ((rt_ == nullptr) || (rt_->httpd == nullptr) ||
        !rt_->console.connected.load(std::memory_order_acquire)) {
        return;
    }
    static_cast<void>(httpd_queue_work(rt_->httpd, &WebModule::onConsoleGoingAwayWork, this));
}

void WebModule::onConsoleGoingAwayWork(void *arg) noexcept
{
    auto *self = static_cast<WebModule *>(arg);
    if (self != nullptr) {
        self->closeConsoleGoingAway();
    }
}

} // namespace app
