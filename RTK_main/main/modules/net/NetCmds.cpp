// 4G 联网模块控制台命令组（ADR-0021 / ADR-0016）：net status（所有档位）；DEV 档 net power/reset/at。
// 仅在 console REPL 任务调用，非 ISR；不分配堆。
// 堆档位：禁止区；本文件不分配堆。
#include "modules/net/NetModule.hpp"

#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <span>
#include <string_view>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "AppContext.hpp"
#include "app/ConsoleProfile.hpp"
#include "board/BoardProfile.hpp"
#include "cellular/Policy.hpp"
#include "cli/Console.hpp"
#include "cli/Out.hpp"
#include "def/NetStatusText.hpp"
#include "def/TimeDef.hpp"
#include "modules/ca/CaStore.hpp"
#include "support/ConsoleSupport.hpp"
#include "rtos/EspStatus.hpp"

namespace app {
namespace {

constexpr uint32_t kAtPollMs = 20U; // ms，AT 响应轮询间隔
constexpr uint32_t kAtWaitMs =
    cellular::at_timeout::kDebugDefault + 1000U; // ms，含 kNet 取走与应答余量
/**
 * @brief 连接槽状态名
 * @param state: ConnSnapshot::state（LinkFsm::ConnState 数值）
 * @retval 状态名字符串（静态）
 * @note 纯函数，线程/ISR 安全。
 */
const char *connStateName(uint8_t state) noexcept
{
    // 与 cellular::LinkFsm::ConnState 数值顺序一致。
    static constexpr std::array<const char *, 6U> kNames{"idle", "want_open", "opening",
                                                         "open", "backoff",   "closing"};
    return (state < kNames.size()) ? kNames[state] : "?";
}

constexpr size_t kIsoUtcBytes = 24U; // "YYYY-MM-DDTHH:MM:SSZ\0" 含余量

/**
 * @brief 把 CA 可信时间格式化为 ISO-8601 UTC 文本
 * @param decision: kLink 仲裁后的 CA 时间快照
 * @param[out] out: 输出缓冲，成功时写入 YYYY-MM-DDTHH:MM:SSZ
 * @retval 指向 out 的 C 字符串；无有效时间或转换失败时为 "none"（静态）
 * @note 仅 console REPL 任务，零堆，非 ISR。
 */
const char *formatCaUtc(const CaTimeDecision &decision,
                        std::array<char, kIsoUtcBytes> &out) noexcept
{
    if (!decision.epochSec.has_value()) {
        return "none";
    }
    // epochSec 为 [2024, 2080) 内的 Unix 秒，time_t 在 IDF 工具链为 64 位，转换无损。
    const auto seconds = static_cast<std::time_t>(*decision.epochSec);
    std::tm parts{};
    if (gmtime_r(&seconds, &parts) == nullptr ||
        std::strftime(out.data(), out.size(), "%Y-%m-%dT%H:%M:%SZ", &parts) == 0U) {
        return "none";
    }
    return out.data();
}

/** @brief 打印 CA 校期时间与来源状态行。 @param caTime: kLink 仲裁后的 CA 时间快照。 @note 仅 console REPL 任务。 */
void printCaTimeStatus(const CaTimeDecision &caTime) noexcept
{
    std::array<char, kIsoUtcBytes> iso{};
    const char *source = "none";
    if (caTime.source == CaTimeSource::kGnss) {
        source = "gnss";
    } else if (caTime.source == CaTimeSource::kCell) {
        source = "cell";
    }
    std::array<char, 16U> age{};
    if (caTime.hasCell) {
        static_cast<void>(snprintf(age.data(), age.size(), "%" PRIu32 "s", caTime.cellAgeSec));
    } else {
        static_cast<void>(snprintf(age.data(), age.size(), "n/a"));
    }
    cli::printKv("ca_time", "%s src=%s cell_age=%s%s", formatCaUtc(caTime, iso), source, age.data(),
                 caTime.conflict ? " conflict=1" : "");
}

/** @brief 输出同一轮断线的恢复时间。 @param recovery: kNet 快照。 @note 仅控制台。 */
void printRecovery(const NetRecovery &recovery) noexcept
{
    cli::printKv("recovery_valid", "%u", recovery.valid ? 1U : 0U);
    cli::printKv("last_down_ms", "%" PRIu32, recovery.downMs);
    cli::printKv("pdp_recovery_ms", "%" PRIu32, recovery.pdpMs);
    cli::printKv("ntrip_recovery_ms", "%" PRIu32, recovery.streamMs);
    cli::printKv("mqtt_recovery_ms", "%" PRIu32, recovery.mqttMs);
}

/**
 * @brief 显示 4G 链路状态（所有档位）；ICCID 打码，APN 之外的凭据不输出
 * @param argc: 参数个数（含动词）
 * @retval 0 已输出状态
 * @retval 非零 参数错误
 * @note 仅 console REPL 任务，输出可阻塞，非 ISR。
 */
int cmdNetStatus(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: net status");
    }
    const auto &self = appContext();
    const NetConfigView cfg = self.data.netConfig.read();
    const cellular::LinkSnapshot snap = self.data.netStatus.read();
    cli::printSection("net");
    cli::printKv("config", "enable=%u apn=\"%s\" user=%s pass=%s auth=%u%s", cfg.enable ? 1U : 0U,
                 cfg.apn.data(), cfg.user[0] != '\0' ? "set" : "empty",
                 cfg.passSet ? "set" : "empty", static_cast<unsigned>(cfg.auth),
                 cfg.enableToken != 0U ? " (pending PDP)" : "");
    // CA 校期时间由 kLink 仲裁（GNSS 优先，其次 24 h 内 4G 网络时间），与 4G 是否在位无关，只读。
    printCaTimeStatus(self.data.caTime.read());
    if (!self.net.present()) {
        if (!board::hasFeature(board::current(), board::Feature::kCellular)) {
            cli::printKv("present", "no (board without cellular)");
        } else {
            cli::printKv("present", "no (radio mode or startup excludes 4G)");
        }
        return 0;
    }
    std::array<char, cellular::kIccidBytes> masked{};
    net_status::maskIccid(snap.iccid, masked);
    cli::printKv("phase", "%s", net_status::phaseName(snap.phase));
    cli::printKv("sim", "%s", net_status::simName(snap.sim));
    cli::printKv("imei", "%s", snap.imei[0] != '\0' ? snap.imei.data() : "n/a");
    cli::printKv("iccid", "%s", masked[0] != '\0' ? masked.data() : "n/a");
    if (snap.csq == cellular::kCsqUnknown) {
        cli::printKv("csq", "n/a");
    } else {
        cli::printKv("csq", "%u", static_cast<unsigned>(snap.csq));
    }
    cli::printKv("reg", "%s", net_status::regName(snap.reg));
    cli::printKv("pdp", "%s", snap.pdpUp ? "up" : "down");
    cli::printKv("ip", "%s", snap.ip[0] != '\0' ? snap.ip.data() : "n/a");
    cli::printKv("link", "baud=%" PRIu32 " channel=%s", snap.baud,
                 snap.channelDead ? "dead" : "ok");
    cli::printKv("recovery", "level=L%u count=%u backoff_ms=%" PRIu32,
                 static_cast<unsigned>(snap.level), static_cast<unsigned>(snap.recoveryCount),
                 snap.backoffRemainingMs);
    for (size_t i = 0U; i < snap.conn.size(); ++i) {
        std::array<char, 8U> key{};
        static_cast<void>(snprintf(key.data(), key.size(), "conn%u", static_cast<unsigned>(i)));
        const auto &slot = snap.conn[i];
        cli::printKv(key.data(),
                     "state=%s fails=%u remain_ms=%" PRIu32 " last_err=%s:%" PRId32
                     " qiopen_dropped=%u",
                     connStateName(slot.state), static_cast<unsigned>(slot.fails),
                     slot.backoffRemainingMs, cellular::connErrorName(slot.lastError),
                     slot.lastErrorCode, static_cast<unsigned>(slot.droppedOpenResults));
    }
    cli::printKv("recv_dropped", "%u", static_cast<unsigned>(snap.droppedRecv));
    printRecovery(self.data.netRecovery.read());
    return 0;
}

/**
 * @brief 向 kNet 投递一条无参命令并报告结果
 * @param verbId: NetVerb 命令号
 * @param what: 失败提示用的动作名
 * @retval 0 命令已执行
 * @retval 非零 档位不允许、执行器不可用或命令失败，已输出 ERR
 * @note 仅 console REPL 任务，最多等待 kCommandTimeoutMs，非 ISR。
 */
int postNet(NetVerb verbId, const char *what) noexcept
{
    if constexpr (kConsoleProfile != ConsoleProfile::kDev) {
        return cli::fail("%s: DEV console only", what);
    } else {
        auto *executor = appContext().netExecutor;
        if (executor == nullptr || !appContext().net.present()) {
            return cli::fail("%s: net module not running", what);
        }
        fw::Command command{};
        command.target = id(ModuleKind::kNet);
        command.verb = verb(verbId);
        fw::CommandResult result{};
        if (!submitRawTo(*executor, ModuleKind::kNet, "net not running", command, result)) {
            return cli::kCmdFail;
        }
        if (result.status != fw::Result::kOk) {
            return cli::fail("%s failed: status=%d", what, static_cast<int>(result.status));
        }
        return 0;
    }
}

/**
 * @brief net power on|off：DEV 强制上电或优雅关机并保持关闭
 * @param argc: 参数个数（含动词）
 * @param argv: 参数数组（<on|off>）
 * @retval 0 已投递
 * @retval 非零 参数错误或命令失败
 * @note 仅 console REPL 任务，非 ISR。
 */
int cmdNetPower(void * /*ctx*/, int argc, char **argv) noexcept
{
    if (argc != 2 || argv == nullptr) {
        return cli::fail("usage: net power <on|off>");
    }
    const std::span<char *> args(argv, static_cast<size_t>(argc));
    if (args[1] == nullptr) {
        return cli::fail("usage: net power <on|off>");
    }
    const std::string_view arg{args[1]};
    if (arg == "on") {
        return postNet(NetVerb::kPowerOn, "net power on");
    }
    if (arg == "off") {
        return postNet(NetVerb::kPowerOff, "net power off");
    }
    return cli::fail("usage: net power <on|off>");
}

/**
 * @brief net reset：手动触发 L3 模块级复位（断电保持后重新上电）
 * @param argc: 参数个数（含动词）
 * @retval 0 已投递
 * @retval 非零 参数错误或命令失败
 * @note 仅 console REPL 任务，非 ISR。
 */
int cmdNetReset(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: net reset");
    }
    return postNet(NetVerb::kReset, "net reset");
}

/**
 * @brief 把 argv[1..] 以空格拼成 AT 命令文本
 * @param argc: 参数个数
 * @param argv: 参数数组
 * @param[out] out: 目标缓冲（含结尾 0）
 * @retval true 拼接成功
 * @retval false 文本超出缓冲
 * @note 纯函数，线程/ISR 安全。
 */
bool joinArgs(int argc, char *const *argv, std::array<char, kNetAtCmdBytes> &out) noexcept
{
    size_t len = 0U;
    const std::span<char *const> args(argv, static_cast<size_t>(argc));
    for (size_t i = 1U; i < args.size(); ++i) {
        const std::string_view part{args[i]};
        const size_t need = part.size() + (i > 1U ? 1U : 0U);
        if (len + need >= out.size()) {
            return false;
        }
        if (i > 1U) {
            out[len++] = ' ';
        }
        std::memcpy(std::span(out).subspan(len).data(), part.data(), part.size());
        len += part.size();
    }
    out[len] = '\0';
    return len > 0U;
}

/**
 * @brief AT 提交失败原因文本
 * @param status: submitAt 的失败状态
 * @retval 静态字符串
 */
const char *submitErrorText(fw::Status status) noexcept
{
    if (status == fw::Status::kBusy) {
        return "busy";
    }
    return (status == fw::Status::kInvalidArg) ? "command rejected" : "module not powered";
}

/**
 * @brief 轮询等待 AT 邮箱完成，超时则释放邮箱
 * @param net: NetModule
 * @retval true 已完成；false 超时（已 releaseAt）
 * @note 仅 console REPL 任务，最长阻塞 kAtWaitMs，非 ISR。
 */
bool waitAtDone(NetModule &net) noexcept
{
    uint32_t waited = 0U;
    while (net.atState() != NetModule::AtState::kDone) {
        if (waited >= kAtWaitMs) {
            net.releaseAt();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(kAtPollMs));
        waited += kAtPollMs;
    }
    return true;
}

/**
 * @brief net at <cmd>：DEV AT 透传（拒绝 ATE1/AT+IPR/AT+QISWTMD），打印模块应答
 * @param argc: 参数个数（含动词）
 * @param argv: 参数数组（<AT 命令...>，含引号的命令用 \" 转义）
 * @retval 0 模块返回 OK
 * @retval 非零 档位不允许、禁止命令、忙、超时或模块返回错误
 * @note 仅 console REPL 任务，最长阻塞 kAtWaitMs，非 ISR。
 */
int cmdNetAt(void * /*ctx*/, int argc, char **argv) noexcept
{
    if constexpr (kConsoleProfile != ConsoleProfile::kDev) {
        return cli::fail("net at: DEV console only");
    } else {
        if (argc < 2 || argv == nullptr) {
            return cli::fail("usage: net at <AT command>");
        }
        auto &net = appContext().net;
        if (!net.present()) {
            return cli::fail("net at: net module not running");
        }
        std::array<char, kNetAtCmdBytes> text{};
        const std::span<char *> args(argv, static_cast<size_t>(argc));
        if (!joinArgs(argc, args.data(), text)) {
            return cli::fail("net at: command too long (max %u)",
                             static_cast<unsigned>(kNetAtCmdBytes - 1U));
        }
        const fw::Status submitted = net.submitAt(text.data());
        if (!fw::isOk(submitted)) {
            return cli::fail("net at: %s", submitErrorText(submitted));
        }
        if (!waitAtDone(net)) {
            return cli::fail("net at: timeout");
        }
        bool ok = false;
        const std::string_view rsp = net.atResponse(ok);
        if (!rsp.empty()) {
            cli::outPrintf("%.*s", static_cast<int>(rsp.size()), rsp.data());
        }
        net.releaseAt();
        return ok ? 0 : cli::fail("net at: module returned error");
    }
}

constexpr cli::Verb kNetStatusVerb{
    "status", nullptr, "show 4G link phase, SIM, signal, registration and recovery", &cmdNetStatus};

// DEV 档才含调试动词；PRODUCTION 档 help/usage 只暴露 status，避免公布不可用命令。
constexpr std::array<cli::Verb, 4U> kNetVerbsDev{{
    kNetStatusVerb,
    {"power", "<on|off>", "DEV: force 4G module power on, or graceful off and stay off",
     &cmdNetPower},
    {"reset", nullptr, "DEV: manual L3 module power-cycle", &cmdNetReset},
    {"at", "<AT cmd>",
     "DEV: send AT command (echo/baud/mode/APN-profile/data commands rejected; escape quotes as \\\")",
     &cmdNetAt},
}};
constexpr std::array<cli::Verb, 1U> kNetVerbsProd{{kNetStatusVerb}};

/**
 * @brief 分派 net 子命令，缺省显示 net status
 * @param ctx: 控制台上下文
 * @param argc: 参数个数
 * @param argv: 参数数组
 * @retval 0 子命令成功
 * @retval 非零 参数或执行错误
 * @note 仅 console REPL 任务，非 ISR。
 */
int cmdNet(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(netVerbs(), ctx, argc, argv, "status");
}

/** @brief 打印只读 NTRIP 状态。 @param argc: 参数数量。 @retval 命令状态。 */
int cmdNtripStatus(void *, int argc, char **) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: ntrip status");
    }
    const auto &data = appContext().data;
    const auto cfg = data.ntripConfig.read();
    const auto status = data.ntripStatus.read();
    cli::printKv("state", "%s", cellular::ntripStateName(status.state));
    cli::printKv("error", "%s", cellular::ntripErrorName(status.error));
    cli::printKv("server", "%s:%u", cfg.host.data(), static_cast<unsigned>(cfg.port));
    cli::printKv("wait", "%s", status.waitReason != nullptr ? status.waitReason : "none");
    cli::printKv("remaining_ms", "%" PRIu32, status.remainingMs);
    cli::printKv("silent_count", "%" PRIu32, status.silentCount);
    cli::printKv("mount", "%s", cfg.mount.data());
    cli::printKv("password", "%s", cfg.pass[0] != '\0' ? "***" : "--");
    cli::printKv("table_mounts", "%" PRIu32, status.tableMounts);
    cli::printKv("table_skipped_long", "%" PRIu32, status.tableSkippedLong);
    cli::printKv("table_skipped_invalid", "%" PRIu32, status.tableSkippedInvalid);
    cli::printKv("rtcm", "%" PRIu32 " B / %" PRIu32 " blocks", status.bytes, status.blocks);
    if (status.blocks != 0U) {
        cli::printKv("age_ms", "%" PRIu32, rtos::nowMs() - status.lastDataMs);
    }
    return 0;
}

/** @brief 发送 DEV NTRIP 命令。 @param argc: 参数数量。 @param argv: 动词。 @retval 命令结果。 */
template <NetVerb Verb> int cmdConnectionControl(void *, int argc, char **argv) noexcept
{
    if (argc != 1) {
        return cli::fail("unexpected arguments");
    }
    return postNet(Verb, *argv);
}

/** @brief 分派 NTRIP 状态与 DEV 动词。 @param ctx: 控制台上下文。 @param argc: 参数数量。 @param argv: 参数。 @retval 命令结果。 */
int cmdNtrip(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(ntripVerbs(), ctx, argc, argv, "status");
}

/** @brief 打印 MQTT 设置摘要及链路统计。 @param argc: 参数数量。 @retval 命令状态。 @note 仅控制台。 */
int cmdMqttStatus(void *, int argc, char **) noexcept
{
    if (argc != 1) {
        return cli::fail("用法: mqtt status");
    }
    const auto &data = appContext().data;
    const auto cfg = data.mqttConfig.read();
    const auto sn = data.settingsSn.read();
    const auto state = data.mqttStatus.read();
    constexpr std::array<const char *, 5U> kStates{"idle", "connecting", "online", "backoff",
                                                   "closing"};
    cli::printKv("state", "%s", kStates[static_cast<size_t>(state.state)]);
    const char *step = mqtt::stepName(state.lastStep);
    cli::printKv("last_step", "%s", step);
    if (state.lastStep == mqtt::Action::kIdle) {
        cli::printKv("last_error", "0");
    } else {
        cli::printKv("last_error", "%s:%" PRId32 " %s", step, state.lastError,
                     mqtt::errorText(state));
    }
    cli::printKv("last_error_ms", "%" PRIu32, state.lastErrorAt);
    cli::printKv("fails", "%u", static_cast<unsigned>(state.fails));
    cli::printKv("backoff_ms", "%" PRIu32, state.backoffRemainingMs);
    // EC600U 的 QMT 接口未确认可查询握手错误，保持独立的不可用值。
    cli::printKv("tls_error", "n/a");
    cli::printKv("server", "%s:%u", cfg.host.data(), static_cast<unsigned>(cfg.port));
    cli::printKv("client_id", "%s%s", mqtt::identityOrSn(cfg.clientId, sn.data()),
                 cfg.clientId.front() == '\0' ? " (sn)" : "");
    cli::printKv("user", "%s%s", mqtt::identityOrSn(cfg.user, sn.data()),
                 cfg.user.front() == '\0' ? " (sn)" : "");
    cli::printKv("transport", "%s", cfg.tls ? "TLS 1.2" : "明文，仅供联调（常用端口 1883）");
    if (cfg.tls) {
        const auto caState = ca::mqttState();
#if defined(RTK_MQTT_CA_EMBEDDED) && RTK_MQTT_CA_EMBEDDED
        const char *emptyCa = "embedded";
#else
        const char *emptyCa = "no CA imported";
#endif
        cli::printKv("ca", "%s", caState == ca::State::kNone ? emptyCa : ca::nameOf(caState));
    }
    cli::printKv("interval_s", "%u", static_cast<unsigned>(cfg.interval));
    cli::printKv("connects", "%" PRIu32, state.connects);
    cli::printKv("pub_ok", "%" PRIu32, state.pubOk);
    cli::printKv("pub_fail", "%" PRIu32, state.pubFail);
    cli::printKv("rx_msgs", "%" PRIu32, state.rxMsgs);
    cli::printKv("rx_dropped", "%" PRIu32, state.rxDropped);
    cli::printKv("last_pub_ms", "%" PRIu32, state.lastPubMs);
    const auto warning = data.mqttWarning.read();
    if (warning.present) {
        cli::printKv("remote_alarm", "%u received_ms=%" PRIu32, warning.value == 1U ? 1U : 0U,
                     warning.receivedMs);
    }
    printRecovery(data.netRecovery.read());
    return 0;
}

/** @brief 分派 MQTT 控制台动词。 @param ctx: 控制台。 @param argc: 参数数量。 @param argv: 参数。 @retval 命令状态。 @note 仅控制台。 */
int cmdMqtt(void *ctx, int argc, char **argv) noexcept
{
    static constexpr std::array<cli::Verb, 3U> kVerbs{{
        {"status", nullptr, "显示 MQTT 链路和远程报警状态", &cmdMqttStatus},
        {"connect", nullptr, "恢复 MQTT 自动连接", &cmdConnectionControl<NetVerb::kMqttConnect>},
        {"disconnect", nullptr, "断开 MQTT 并暂停自动连接",
         &cmdConnectionControl<NetVerb::kMqttDisconnect>},
    }};
    const auto verbs = std::span{kVerbs}.first(kConsoleProfile == ConsoleProfile::kDev ? 3U : 1U);
    return cli::dispatch(verbs, ctx, argc, argv, "status");
}

/** @brief 打印 HTTPS 证书探测状态（所有档位）；不输出 URL、查询串或凭据。 @param argc: 参数数量。 @retval 0 已输出。 @note 仅控制台。 */
int cmdHttpStatus(void *, int argc, char **) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: http status");
    }
    const auto &self = appContext();
    if (!self.net.present()) {
        cli::printKv("state", "4G 未启用（板型不含 4G，或启动/无线模式排除 4G）");
        return 0;
    }
    const auto status = self.data.httpStatus.read();
    constexpr std::array<const char *, 4U> kStates{"idle", "running", "ok", "failed"};
    const auto state = static_cast<size_t>(status.state);
    cli::printKv("state", "%s", state < kStates.size() ? kStates[state] : "?");
    cli::printKv("step", "%s", http::Probe::stepName(status.step));
    cli::printKv("err", "%s(%" PRId32 ")", http::Probe::errorName(status.error), status.error);
    cli::printKv("http_code", "%" PRIu32, status.httpCode);
    cli::printKv("content_len", "%" PRIu32, status.contentLen);
    cli::printKv("elapsed_ms", "%" PRIu32, status.elapsedMs);
    cli::printKv("ca_state", "%s", ca::nameOf(status.caState));
    cli::printKv("ca_sha256", "%s",
                 status.caHashPrefix[0] != '\0' ? status.caHashPrefix.data() : "--");
    if (status.bodyPreview[0] != '\0') {
        cli::printKv("body", "%s", status.bodyPreview.data());
    }
    return 0;
}

/**
 * @brief http probe <https://url> [--read]：DEV 发起一次 HTTPS 证书探测
 * @param argc: 参数个数（含动词）
 * @param argv: 参数数组（<url> [--read]）
 * @retval 0 探测已启动（结果见 http status）
 * @retval 非零 参数错误，或被 kNet 立即拒绝（已输出 ERR http <reason>）
 * @note 仅 console REPL 任务，非 ISR；不回显 URL，避免泄露查询串中的凭据。
 */
int cmdHttpProbe(void * /*ctx*/, int argc, char **argv) noexcept
{
    if constexpr (kConsoleProfile != ConsoleProfile::kDev) {
        return cli::fail("http probe: DEV console only");
    } else {
        constexpr int kHttpProbeMaxArgs = 3;
        if (argc < 2 || argc > kHttpProbeMaxArgs || argv == nullptr) {
            return cli::fail("usage: http probe <https://url> [--read]");
        }
        const std::span<char *> args(argv, static_cast<size_t>(argc));
        const std::string_view url{args[1]};
        const bool readBody = argc == kHttpProbeMaxArgs;
        if (readBody && std::string_view{args[2]} != "--read") {
            return cli::fail("usage: http probe <https://url> [--read]");
        }
        auto &context = appContext();
        auto *executor = context.netExecutor;
        if (executor == nullptr || !context.net.present()) {
            return cli::fail("http probe: net module not running");
        }
        if (url.size() > http::kMaxUrlBytes) {
            return cli::fail("http probe: bad_url");
        }
        uint32_t token =
            context.data.httpRequestToken.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        if (token == 0U) {
            token = context.data.httpRequestToken.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        }
        HttpProbeRequest request{};
        std::memcpy(request.url.data(), url.data(), url.size());
        request.token = token;
        request.readBody = readBody;
        request.tls = true;
        request.useCa = true;
        context.data.httpRequest.write(request);
        fw::Command command{};
        command.target = id(ModuleKind::kNet);
        command.verb = verb(NetVerb::kHttpProbe);
        command.argLen = sizeof(uint32_t);
        for (size_t i = 0U; i < sizeof(uint32_t); ++i) {
            command.args[i] = static_cast<uint8_t>(token >> (8U * i)); // 小端，逐字节截取
        }
        fw::CommandResult result{};
        if (!submitRawTo(*executor, ModuleKind::kNet, "net not running", command, result)) {
            return cli::kCmdFail;
        }
        if (result.status != fw::Result::kOk) {
            // detail 带 Probe 的拒绝原因（bad_url/no_ca/not_ready/busy 等）。
            if (result.detail != 0) {
                return cli::fail("http %s", http::Probe::errorName(result.detail));
            }
            return cli::fail("http probe failed: status=%d", static_cast<int>(result.status));
        }
        return 0;
    }
}

/** @brief 分派 HTTPS 探测控制台动词。 @param ctx: 控制台。 @param argc: 参数数量。 @param argv: 参数。 @retval 命令状态。 @note 仅控制台。 */
int cmdHttp(void *ctx, int argc, char **argv) noexcept
{
    static constexpr std::array<cli::Verb, 3U> kVerbs{{
        {"status", nullptr, "显示 HTTPS 证书探测状态", &cmdHttpStatus},
        {"probe", "<https://url> [--read]", "DEV: 用 ca/http 证书探测一次 HTTPS 请求",
         &cmdHttpProbe},
        {"abort", nullptr, "DEV: 中止进行中的 HTTPS 探测",
         &cmdConnectionControl<NetVerb::kHttpAbort>},
    }};
    const auto verbs = std::span{kVerbs}.first(kConsoleProfile == ConsoleProfile::kDev ? 3U : 1U);
    return cli::dispatch(verbs, ctx, argc, argv, "status");
}

constexpr std::array<cli::Cmd, 4U> kNetCmds{{
    {"net",
     kConsoleProfile == ConsoleProfile::kDev
         ? "net [status|power <on|off>|reset|at <AT cmd>]: 4G link status and DEV tools"
         : "net [status]: 4G link status",
     kConsoleProfile == ConsoleProfile::kDev ? "[status|power <on|off>|reset|at <AT cmd>]"
                                             : "[status]",
     &cmdNet, nullptr},
    {"ntrip", "NTRIP connection status",
     kConsoleProfile == ConsoleProfile::kDev ? "[status|connect|disconnect|table]" : "[status]",
     &cmdNtrip, nullptr},
    {"mqtt", "显示 MQTT 链路和远程报警状态（mqtt.tls=false 仅用于 1883 明文联调）",
     kConsoleProfile == ConsoleProfile::kDev ? "[status|connect|disconnect]" : "[status]", &cmdMqtt,
     nullptr},
    {"http", "显示 HTTPS 证书探测状态（DEV 可发起探测）",
     kConsoleProfile == ConsoleProfile::kDev ? "[status|probe <https://url> [--read]|abort]"
                                             : "[status]",
     &cmdHttp, nullptr},
}};

} // namespace

/** @brief 返回当前档位的 NTRIP 动词。 @retval 静态命令表。 @note 线程安全。 */
std::span<const cli::Verb> ntripVerbs() noexcept
{
    static constexpr std::array<cli::Verb, 4U> kVerbs{{
        {"status", nullptr, "show NTRIP status", &cmdNtripStatus},
        {"connect", nullptr, "resume configured stream",
         &cmdConnectionControl<NetVerb::kNtripConnect>},
        {"disconnect", nullptr, "stop stream", &cmdConnectionControl<NetVerb::kNtripDisconnect>},
        {"table", nullptr, "refresh sourcetable", &cmdConnectionControl<NetVerb::kNtripTable>},
    }};
    return std::span<const cli::Verb>{kVerbs}.first(kConsoleProfile == ConsoleProfile::kDev ? 4U
                                                                                            : 1U);
}

std::span<const cli::Cmd> netCmds() noexcept
{
    return kNetCmds;
}

std::span<const cli::Verb> netVerbs() noexcept
{
    if constexpr (kConsoleProfile == ConsoleProfile::kDev) {
        return kNetVerbsDev;
    } else {
        return kNetVerbsProd;
    }
}

} // namespace app
