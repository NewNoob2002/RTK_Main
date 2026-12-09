// EC600U QMT 状态机与 AT 适配。仅 kNet 调用；AT 阶段与网络异步结果分别计时。
#include "modules/net/MqttClient.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>

#include "cellular/AtParse.hpp"
#include "cellular/LinkFsm.hpp"
#include "modules/ca/CaStore.hpp"

namespace app::mqtt {
namespace {

// QMT 使用手册定义的 client_idx 与 SSL context，编号 2 与 NTRIP 的 QIOPEN 0/1 错开。
constexpr int32_t kClient = 2;
constexpr std::string_view kTelemetryTopic = "v1/devices/me/telemetry";
constexpr std::string_view kRpcRequestPrefix = "v1/devices/me/rpc/request/";
constexpr std::string_view kRpcSubscription = "v1/devices/me/rpc/request/+";
constexpr std::string_view kAttributesTopic = "v1/devices/me/attributes";
constexpr std::string_view kEventWrapper = R"({"evt":)";
// 为外层 method 和 params 预留空间，尾部仍能解码较短的 method/op 原文。
constexpr size_t kRpcRxBytes = kRxBytes + 160U;
static_assert((kRxBytes + kTxBytes - kRpcRxBytes) * 2U >= kRpcRxBytes);
constexpr std::string_view kWillPayload = R"({"online":false})";
constexpr std::string_view kOnlinePayload = R"({"online":true})";
constexpr char kConnectFormat[] = "AT+QMTCONN=2,\"%s\",\"%s\",\"%s\"";
// 3 个 %s 各占 2 字节。最长时两项均回落 16 B SN，另计 AT 引擎追加的 CR。
static_assert(kIdentityBytes - 1U <= kMaxSnBytes);
static_assert(sizeof(kConnectFormat) - 6U + 2U * kMaxSnBytes + Config{}.pass.size() - 1U <=
              cellular::AtEngine::kCmdBytes);
constexpr int32_t kAtFailure = -100;
constexpr int32_t kResultTimeout = -101;
constexpr int32_t kBadConfig = -102;
constexpr int32_t kUfsNotFound = 405;
constexpr int32_t kSubRejected = 128;
constexpr int32_t kReceiveSlots = 5;
constexpr unsigned kBackoffMaxShift = 6U;
constexpr uint32_t kSecondMs = 1000U;
constexpr uint32_t kMaxRetryMs = 60000U;
constexpr uint32_t kOpenResultMs = 120000U;
constexpr uint32_t kCloseResultMs = 30000U;
constexpr uint32_t kOfflineResultMs = 110U;
constexpr uint32_t kTelemetryResultMs = 1500U;
constexpr uint32_t kPacketResultMs = 25000U;
constexpr uint32_t kUploadAtMs = 3500U;
constexpr uint32_t kOfflineAtMs = 120U;
constexpr uint32_t kCloseAtMs = 220U;
constexpr uint32_t kCommandAtMs = 600U;
constexpr uint32_t kReceiveAtMs = 1500U;
constexpr uint32_t kPayloadAtMs = 1300U; // 等过模块 1 s 编辑超时，再允许通道重新同步。
constexpr uint32_t kMaxRawRx = 16384U;   // 超长下行定长排空上限，防止异常长度长时间阻塞。
constexpr std::string_view kRxPrefix = "+QMTRECV:";
constexpr std::string_view kUploadPrefix = "+QFUPL:";
// 模组试连文件可覆盖复用，与正式 CA 的 UFS 文件隔离。
constexpr const char *kTrialCaPath = "UFS:n3a_trial.pem";

// 按枚举显式绑定短名，共用短名的操作仍各占一个表项。
constexpr auto kStepNames = [] {
    std::array<const char *, static_cast<size_t>(Action::kCount)> names{};
    const auto set = [&names](Action action, const char *name) {
        // Action 的底层类型为 uint8_t，常量求值会拒绝越界写入。
        names[static_cast<size_t>(action)] = name;
    };
    set(Action::kIdle, "none");
    set(Action::kCaList, "ca_list");
    set(Action::kCaDelete, "ca_delete");
    set(Action::kCaUpload, "ca_upload");
    set(Action::kTlsVersion, "ssl_cfg");
    set(Action::kTlsSecurity, "ssl_cfg");
    set(Action::kTlsCa, "ssl_cfg");
    set(Action::kTlsTime, "ssl_cfg");
    set(Action::kTlsCheck, "ssl_cfg");
    set(Action::kTlsSni, "ssl_cfg");
    set(Action::kTlsSessionCache, "ssl_cfg");
    set(Action::kSsl, "ssl_cfg");
    set(Action::kPdp, "mqtt_cfg");
    set(Action::kVersion, "mqtt_cfg");
    set(Action::kSession, "mqtt_cfg");
    set(Action::kRecvMode, "mqtt_cfg");
    set(Action::kDataFormat, "mqtt_cfg");
    set(Action::kEditTimeout, "mqtt_cfg");
    set(Action::kWill, "will");
    set(Action::kOpen, "open");
    set(Action::kConnect, "conn");
    set(Action::kSubscribe, "sub");
    set(Action::kOnline, "pub");
    set(Action::kBoot, "pub");
    set(Action::kNet, "pub");
    set(Action::kEvent, "pub");
    set(Action::kRun, "run");
    set(Action::kReceive, "recv");
    set(Action::kResponse, "pub");
    set(Action::kTelemetry, "pub");
    set(Action::kOffline, "pub");
    set(Action::kDisconnect, "disc");
    set(Action::kClose, "close");
    set(Action::kConfig, "config");
    set(Action::kLinkLost, "link");
    return names;
}();
static_assert(std::all_of(kStepNames.begin(), kStepNames.end(),
                          [](const char *name) { return name != nullptr && *name != '\0'; }));

struct ErrorText {
    Action step;
    ErrorSource source;
    int32_t code;
    const char *text;
};

// ECx00U&EGx00U MQTT Application Note v1.0 §3.3、表 4。QMT 结果与 CONNACK 使用各自的码表。
constexpr ErrorText kErrorTexts[]{
    {Action::kIdle, ErrorSource::kLocal, kAtFailure, "AT failed"},
    {Action::kIdle, ErrorSource::kLocal, kResultTimeout, "result timeout"},
    {Action::kIdle, ErrorSource::kLocal, kBadConfig, "invalid configuration"},
    {Action::kIdle, ErrorSource::kLocal, kCaMismatch, "CA length/checksum mismatch"},
    {Action::kIdle, ErrorSource::kLocal, kNoCa, "no CA imported"},
    {Action::kIdle, ErrorSource::kLocal, kCaBusy, "CA storage busy"},
    {Action::kIdle, ErrorSource::kLocal, kCaStorage, "CA read failed"},
    {Action::kOpen, ErrorSource::kResult, -1, "open failed"},
    {Action::kOpen, ErrorSource::kResult, 1, "invalid parameter"},
    {Action::kOpen, ErrorSource::kResult, 2, "client occupied"},
    {Action::kOpen, ErrorSource::kResult, 3, "PDP activation failed"},
    {Action::kOpen, ErrorSource::kResult, 4, "DNS failed"},
    {Action::kOpen, ErrorSource::kResult, 5, "network/TLS"},
    {Action::kConnect, ErrorSource::kResult, 1, "CONNECT retransmission"},
    {Action::kConnect, ErrorSource::kResult, 2, "CONNECT send failed"},
    {Action::kConnect, ErrorSource::kConnAck, 1, "protocol version rejected"},
    {Action::kConnect, ErrorSource::kConnAck, 2, "client ID rejected"},
    {Action::kConnect, ErrorSource::kConnAck, 3, "server unavailable"},
    {Action::kConnect, ErrorSource::kConnAck, 4, "bad username/password"},
    {Action::kConnect, ErrorSource::kConnAck, 5, "not authorized"},
    {Action::kSubscribe, ErrorSource::kResult, 2, "SUBSCRIBE send failed"},
    {Action::kSubscribe, ErrorSource::kResult, kSubRejected, "subscription QoS rejected"},
    {Action::kOnline, ErrorSource::kResult, 2, "PUBLISH send failed"},
    {Action::kDisconnect, ErrorSource::kResult, -1, "disconnect failed"},
    {Action::kClose, ErrorSource::kResult, -1, "close failed"},
    {Action::kLinkLost, ErrorSource::kResult, 1, "peer closed/reset"},
    {Action::kLinkLost, ErrorSource::kResult, 2, "PINGREQ failed"},
    {Action::kLinkLost, ErrorSource::kResult, 3, "CONNECT failed"},
    {Action::kLinkLost, ErrorSource::kResult, 4, "CONNACK failed"},
    {Action::kLinkLost, ErrorSource::kResult, 5, "server closed after disconnect"},
    {Action::kLinkLost, ErrorSource::kResult, 6, "repeated send failure"},
    {Action::kLinkLost, ErrorSource::kResult, 7, "link/server unavailable"},
    {Action::kLinkLost, ErrorSource::kResult, 8, "client closed"},
};

/** @brief 检查回绕安全的截止时刻。 @param now: 当前毫秒。 @param at: 截止毫秒。 @retval 到期。 @note 纯函数。 */
bool reached(uint32_t now, uint32_t at) noexcept
{
    // 单次等待远小于半个 uint32 时钟周期。
    return static_cast<int32_t>(now - at) >= 0;
}

/** @brief 获得连续 AT 参数中的下一个整数。 @param text: 游标。 @param value: 值。 @retval 合法整数。 @note 纯函数。 */
bool integer(std::string_view &text, int32_t &value) noexcept
{
    const auto comma = text.find(',');
    const auto field = cellular::subview(text, 0U, comma);
    text = comma == text.npos ? std::string_view{} : cellular::subview(text, comma + 1U);
    return cellular::parseInt(field, value);
}

/** @brief 解析 AT 引号字段。 @param text: 游标。 @retval 内容，失败返回空。 @note 纯函数。 */
std::string_view quoted(std::string_view &text) noexcept
{
    if (!text.starts_with('"')) {
        return {};
    }
    const auto end = text.find('"', 1U);
    if (end == text.npos || !cellular::subview(text, end + 1U).starts_with(',')) {
        return {};
    }
    const auto value = cellular::subview(text, 1U, end - 1U);
    text.remove_prefix(end + 2U);
    return value;
}

/** @brief 检查是否是 QMTRECV 数据应答而不是缓存通知。 @param line: AT 行。 @retval 有主题字段。 @note 纯函数。 */
bool receiveLine(std::string_view line) noexcept
{
    return line.find('"') != line.npos;
}

/** @brief 返回异步结果前缀。 @param action: 当前操作。 @retval 前缀，无异步结果返回空。 @note 纯函数。 */
std::string_view completionPrefix(Action action) noexcept
{
    switch (action) {
    case Action::kOpen:
        return "+QMTOPEN:";
    case Action::kConnect:
        return "+QMTCONN:";
    case Action::kSubscribe:
        return "+QMTSUB:";
    case Action::kOnline:
    case Action::kBoot:
    case Action::kNet:
    case Action::kEvent:
    case Action::kResponse:
    case Action::kTelemetry:
    case Action::kOffline:
        return "+QMTPUBEX:";
    case Action::kDisconnect:
        return "+QMTDISC:";
    case Action::kClose:
        return "+QMTCLOSE:";
    default:
        return {};
    }
}

/** @brief 获取异步等待上限。 @param action: 当前操作。 @retval 毫秒。 @note 纯函数。 */
uint32_t resultTimeout(Action action) noexcept
{
    switch (action) {
    case Action::kOpen:
        return kOpenResultMs;
    case Action::kClose:
        return kCloseResultMs;
    case Action::kOffline:
        return kOfflineResultMs;
    case Action::kTelemetry:
        return kTelemetryResultMs;
    case Action::kDisconnect:
        return kDisconnectBudgetMs;
    default:
        return kPacketResultMs; // MQTT 默认 5 s 超时 + 三次重试，再留 UART 调度余量。
    }
}

/** @brief 判断是否为 PUBLISH 操作。 @param action: 当前操作。 @retval 是 PUBLISH。 @note 纯函数。 */
bool isPublish(Action action) noexcept
{
    return completionPrefix(action) == "+QMTPUBEX:";
}

/** @brief 判断字符串是否能作为无转义的 AT 参数。 @param text: 参数内容。 @retval 可安全引用。 @note 纯函数。 */
bool atText(std::string_view text) noexcept
{
    return std::all_of(text.begin(), text.end(), [](char c) {
        return c >= '!' && c <= '~' && c != '"' && c != '\\' && c != ';';
    });
}

/** @brief 取带 NUL 的定长字段。 @param text: 字段。 @retval 文本视图。 @note 纯函数。 */
std::string_view field(std::span<const char> text) noexcept
{
    const auto end = std::find(text.begin(), text.end(), '\0');
    return {text.begin(), end};
}

/** @brief 校验直接传入客户端的身份字段。 @param value: 固定宽度字段。 @retval 能安全放入 CONNECT。 @note 纯函数。 */
[[nodiscard]] bool validIdentity(const Identity &value) noexcept
{
    const auto text = field(value);
    return value.back() == '\0' && atText(text) && text.find(',') == text.npos;
}

/** @brief 转为 UART 字节视图。 @param text: 输入。 @retval 同一块数据的只读视图。 @note 纯函数。 */
std::span<const uint8_t> bytes(std::string_view text) noexcept
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 只读字节别名。
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

/** @brief 计算 Quectel FILE 协议的 16 位 XOR。 @param data: 完整文件。 @retval 文件校验值。 @note 纯函数。 */
unsigned caChecksum(std::span<const uint8_t> data) noexcept
{
    unsigned sum = 0U;
    for (size_t i = 0U; i < data.size(); ++i) {
        sum ^= static_cast<unsigned>(data[i]) << (i % 2U == 0U ? 8U : 0U);
    }
    return sum;
}

/** @brief 服务器地址与端口摘要。 @param config: MQTT 配置。 @retval FNV-1a 32 位值。 */
[[nodiscard]] uint32_t serverDigest(const Config &config) noexcept
{
    constexpr uint32_t kFnvOffset = 2166136261U; // FNV-1a 32 位标准参数
    constexpr uint32_t kFnvPrime = 16777619U;
    uint32_t hash = kFnvOffset;
    const auto mix = [&hash](uint8_t byte) {
        hash ^= byte;
        hash *= kFnvPrime;
    };
    for (const char c : config.host) {
        if (c == '\0') {
            break;
        }
        mix(static_cast<uint8_t>(c));
    }
    mix(static_cast<uint8_t>(config.port));
    mix(static_cast<uint8_t>(config.port >> 8U));
    return hash;
}

} // namespace

const char *stepName(Action step) noexcept
{
    // Action 的底层类型为 uint8_t，转成索引后检查范围。
    const auto index = static_cast<size_t>(step);
    return index < kStepNames.size() ? kStepNames[index] : "unknown";
}

const char *errorText(const Status &status) noexcept
{
    if (status.lastErrorSource == ErrorSource::kAt) {
        return "AT error";
    }
    const auto step = status.lastErrorSource == ErrorSource::kLocal ? Action::kIdle
                      : isPublish(status.lastStep)                  ? Action::kOnline
                                                                    : status.lastStep;
    for (const auto &item : kErrorTexts) {
        if (item.step == step && item.source == status.lastErrorSource &&
            item.code == status.lastError) {
            return item.text;
        }
    }
    return "unknown error";
}

std::span<const std::string_view> Client::prefixes() noexcept
{
    static constexpr auto kPrefixes = [] {
        std::array<std::string_view, cellular::kUrcPrefixes.size() + 5U> out{};
        constexpr std::array<std::string_view, 5U> kExtra{
            "+QMTCONN:", "+QMTSUB:", "+QMTPUBEX:", "+QMTDISC:", "+QMTCLOSE:"};
        const auto suffix =
            std::copy(cellular::kUrcPrefixes.begin(), cellular::kUrcPrefixes.end(), out.begin());
        std::copy(kExtra.begin(), kExtra.end(), suffix);
        return out;
    }();
    return kPrefixes;
}

void Client::bindCa(const char *name, std::span<const uint8_t> ca) noexcept
{
    caName_ = name;
    embeddedCa_ = ca;
    caSource_ = {};
}

void Client::bindCa(const char *name, CaSource source) noexcept
{
    caName_ = name;
    embeddedCa_ = {};
    caSource_ = source;
}

bool Client::blocksCaRefresh() const noexcept
{
    return caPhase_ != CaPhase::kIdle || requests_.pending();
}

bool Client::adoptCa(const ca::Hash &hash) noexcept
{
    const bool adopted = adoptedCa_ && connected_ && enabled_ && trialHash_ == hash;
    adoptedCa_ = false;
    return adopted;
}

void Client::caResetStarted(uint32_t now) noexcept
{
    clearSession(now);
    status_.state = State::kIdle;
    step_ = Action::kIdle;
    enabled_ = false;
    caResetRequired_ = false;
}

const char *Client::caPath() const noexcept
{
    return trialBound_ ? kTrialCaPath : caName_;
}

void Client::caReply(CaCommand command, bool replyAllowed) noexcept
{
    if (command == CaCommand::kReset) {
        if (replyAllowed) {
            caPhase_ = CaPhase::kResetReply;
        } else {
            reconnect();
        }
        return;
    }
    if (const auto pending = caPort_.candidate()) {
        trialHash_ = pending->hash;
        trialSize_ = pending->size;
        caPhase_ = CaPhase::kReply;
        if (!replyAllowed || !ca::usable(pending->state)) {
            abortCa("aborted");
        }
    }
}

void Client::caReplyPublished(bool success, uint32_t now) noexcept
{
    if (caPhase_ == CaPhase::kResetReply) {
        caPhase_ = CaPhase::kIdle;
        reconnect();
    } else if (caPhase_ == CaPhase::kReply) {
        if (!success) {
            abortCa("mqtt");
            return;
        }
        caDeadline_ = now + kCaTimeoutMs;
        caPhase_ = CaPhase::kTrial;
        stop(now);
    }
}

void Client::abortCa(const char *reason, bool reset) noexcept
{
    caReason_ = reason;
    caResetRequired_ = reset;
    caPhase_ = CaPhase::kAbort;
}

void Client::settleCa(bool apply) noexcept
{
    caPhase_ = apply ? CaPhase::kApply : CaPhase::kDiscard;
    auto &work = requests_.settlement();
    work.request = {.command = apply ? CaCommand::kApply : CaCommand::kDiscard};
    if (!caPort_.request(work)) {
        work.done.store(true, std::memory_order_release);
    }
}

bool Client::pollCaAbort(uint32_t now, bool ready) noexcept
{
    if (atPending_) {
        return true;
    }
    if (ready && (trialBound_ || status_.state == State::kClosing) && opened_) {
        if (step_ != Action::kClose) {
            atDone_ = false;
            resultSeen_ = false;
            step_ = Action::kClose;
            status_.state = State::kClosing;
        }
        return false;
    }
    const bool hadTrial = trialBound_;
    trialBound_ = false;
    if (hadTrial && step_ != Action::kIdle) {
        clearSession(now);
        step_ = Action::kIdle;
        status_.state = State::kIdle;
    }
    if (caPort_.candidate()) {
        settleCa(false);
    } else {
        caPhase_ = CaPhase::kIdle;
        caEventPending_ = true;
    }
    return true;
}

void Client::enterOnline(uint32_t now) noexcept
{
    status_.state = State::kOnline;
    status_.lastStep = Action::kIdle;
    status_.lastError = 0;
    status_.lastErrorSource = ErrorSource::kLocal;
    status_.lastErrorAt = 0U;
    attempts_ = 0U;
    downMs_ = down_ && now - downAt_ >= kRecoveryEventMs ? now - downAt_ : 0U;
    down_ = false;
    telemetryAt_ = now;
    step_ = !bootSent_ ? Action::kBoot : downMs_ != 0U ? Action::kNet : Action::kRun;
}

bool Client::pollCaSettlement(uint32_t now, bool sessionAllowed, bool ready) noexcept
{
    const auto &work = requests_.settlement();
    if (!work.done.load(std::memory_order_acquire)) {
        return true;
    }
    if (caPhase_ == CaPhase::kDiscard) {
        caPhase_ = CaPhase::kIdle;
        caEventPending_ = true;
        return false;
    }
    if (work.result != ca::Result::kOk) {
        abortCa("storage");
        return true;
    }
    caPhase_ = CaPhase::kIdle;
    trialBound_ = false;
    caReason_ = nullptr;
    caEventPending_ = true;
    adoptedCa_ = ready && sessionAllowed && connected_;
    if (adoptedCa_) {
        fenceSession_ = true;
        if (fence_.connected != nullptr) {
            fence_.connected(fence_.ctx);
        }
        // TB 不发布 p2/<SN>/online；试连转正后直接进入在线态。
        if (sessionTb_) {
            enterOnline(now);
        } else {
            step_ = Action::kOnline;
        }
    } else {
        reconnect();
    }
    return true;
}

bool Client::pollCa(uint32_t now, bool sessionAllowed, bool ready) noexcept
{
    const bool live = ready && sessionAllowed && connected_;
    if (caPort_.expire != nullptr) {
        caPort_.expire(now, !live);
    }
    if (caPhase_ == CaPhase::kResetReply && !live) {
        caPhase_ = CaPhase::kIdle;
        reconnect();
    } else if (caPhase_ == CaPhase::kReply && !live) {
        abortCa("aborted");
    } else if (caPhase_ == CaPhase::kTrial) {
        const bool expired = reached(now, caDeadline_);
        if (expired || !ready || !sessionAllowed) {
            // 同一个 client_idx 上没有可区分试连的 OPEN/CONN 序号。
            const bool uncorrelated = step_ == Action::kOpen || step_ == Action::kConnect ||
                                      step_ == Action::kClose || step_ == Action::kDisconnect;
            abortCa(expired ? "timeout" : "aborted",
                    ready && uncorrelated && (atPending_ || atDone_));
        }
    }
    if (caResetRequired_) {
        return true;
    }
    if (caPhase_ == CaPhase::kAbort) {
        return pollCaAbort(now, ready);
    }
    if (caPhase_ == CaPhase::kApply || caPhase_ == CaPhase::kDiscard) {
        return pollCaSettlement(now, sessionAllowed, ready);
    }
    return false;
}

std::string_view Client::caEvent() noexcept
{
    const auto hex = ca::hexOf(trialHash_);
    const auto out = tx();
    writer_.clear();
    const bool ok = writer_.beginObject() && writer_.writeUInt("v", 1U) &&
                    writer_.writeString("evt", "dev.ca") && writer_.writeString("target", "mqtt") &&
                    writer_.writeString("sha256", hex.data()) &&
                    writer_.writeBool("applied", caReason_ == nullptr) &&
                    (caReason_ == nullptr || writer_.writeString("reason", caReason_)) &&
                    writer_.endObject();
    return {out.data(), ok ? writer_.finish(out) : 0U};
}

void Client::releaseCa() noexcept
{
    if (caBorrowed_) {
        caBorrowed_ = false;
        caSource_.release();
    }
}

bool Client::telemetryDue(uint32_t now) const noexcept
{
    return step_ == Action::kRun && !requests_.pending() && reached(now, telemetryAt_);
}

Status Client::status(uint32_t now) const noexcept
{
    auto snapshot = status_;
    // 关闭清理期间，当前失败已发生，退避计数将在清理后正式递增。
    const auto fails = std::min(attempts_ + (closingForError_ ? 1U : 0U), kBackoffMaxShift);
    snapshot.fails = static_cast<uint8_t>(fails); // 最大为 6。
    if (snapshot.state == State::kBackoff && !reached(now, retryAt_)) {
        snapshot.backoffRemainingMs = retryAt_ - now;
    }
    return snapshot;
}

DeviceState Client::snapshot(DeviceState device, fence::Stamp &stamp, Event *evt) const noexcept
{
    if (fence_.snapshot != nullptr) {
        fence_.snapshot(fence_.ctx, device, stamp, evt);
    }
    return device;
}

void Client::closeFence() noexcept
{
    if (fenceSession_ && fence_.disconnect != nullptr) {
        fence_.disconnect(fence_.ctx);
    }
    fenceSession_ = false;
}

void Client::clearSession(uint32_t now) noexcept
{
    if (!atPending_) {
        releaseCa();
    }
    closeFence();
    if (isPublish(step_) && (atPending_ || atDone_)) {
        ++status_.pubFail;
    }
    if (connected_ && !down_) {
        downAt_ = now;
        down_ = true;
    }
    connected_ = false;
    sessionTls_ = false;
    opened_ = false;
    slots_ = 0U;
    out_ = {};
    atDone_ = false;
    resultSeen_ = false;
}

void Client::recordFailure(Action step, int32_t error, ErrorSource source, uint32_t now) noexcept
{
    status_.lastStep = step;
    status_.lastError = error;
    status_.lastErrorSource = source;
    status_.lastErrorAt = now;
}

void Client::backoff(uint32_t now) noexcept
{
    status_.state = State::kBackoff;
    const uint32_t delay =
        std::min(kSecondMs << std::min(attempts_, kBackoffMaxShift), kMaxRetryMs);
    attempts_ = std::min(attempts_ + 1U, kBackoffMaxShift);
    retryAt_ = now + delay;
    step_ = Action::kIdle;
}

/** @brief 准备连接配置。 @param now: 单调毫秒。 @param in: 配置快照。 @retval 已准备。 @note 仅 kNet。 */
bool Client::start(uint32_t now, const Inputs &in) noexcept
{
    if (requests_.pending() || (status_.state == State::kBackoff && !reached(now, retryAt_))) {
        return false;
    }
    if (in.sn.empty() || in.sn.size() > kMaxSnBytes || !atText(in.sn) ||
        in.sn.find_first_of("/+#") != in.sn.npos || in.config.host.back() != '\0' ||
        in.config.pass.back() != '\0' || !atText(field(in.config.host)) ||
        !atText(field(in.config.pass)) || !validIdentity(in.config.clientId) ||
        !validIdentity(in.config.user)) {
        recordFailure(Action::kConfig, kBadConfig, ErrorSource::kLocal, now);
        backoff(now);
        return false;
    }
    trialBound_ = caPhase_ == CaPhase::kTrial;
    if (in.config.tls &&
        (caPath() == nullptr || (!trialBound_ && embeddedCa_.empty() && caSource_.size == 0U))) {
        recordFailure(Action::kConfig, kNoCa, ErrorSource::kLocal, now);
        backoff(now);
        return false;
    }
    if (in.sn != field(clientSn_)) {
        requests_.clear();
        caEventPending_ = false;
        std::copy(in.sn.begin(), in.sn.end(), clientSn_.begin());
        clientSn_[in.sn.size()] = '\0';
    }
    if (sessionTb_ != wantTb(in.config)) {
        // 两种传输的请求编号来源不同，切换后清除跨模式重放。
        requests_.clear();
        sessionTb_ = wantTb(in.config);
    }
    clientId_ = in.config.clientId;
    user_ = in.config.user;
    std::snprintf(requestTopic_.data(), requestTopic_.size(), "p2/%s/req", clientSn_.data());
    std::snprintf(warningTopic_.data(), warningTopic_.size(), "v1/devices/%s", clientSn_.data());
    status_.state = State::kConnecting;
    startTls_ = in.config.tls;
    enabled_ = true;
    step_ = in.config.tls ? Action::kCaList : Action::kSsl;
    return true;
}

/** @brief 判断本次会话是否用 ThingsBoard 主题。 @param config: 配置快照。 @retval 显式 mqtt.tb，或同一服务器已自动识别为 ThingsBoard。 */
bool Client::wantTb(const Config &config) const noexcept
{
    return config.tb || (autoTb_ && serverDigest(config) == autoTbServer_);
}

void Client::stop(uint32_t now) noexcept
{
    closeFence();
    if (status_.state == State::kClosing) {
        if (closingForError_) {
            // 用户停用或修改配置后，不能沿用故障恢复的 30 s 等待。
            closingForError_ = false;
            closeAt_ = now + kDisconnectBudgetMs;
        }
        return;
    }
    if (needsClose()) {
        step_ = !connected_ ? Action::kClose : sessionTb_ ? Action::kDisconnect : Action::kOffline;
        atDone_ = false;
        resultSeen_ = false;
        status_.state = State::kClosing;
        closingForError_ = false;
        closeAt_ = now + kDisconnectBudgetMs;
    } else if (step_ != Action::kIdle) {
        clearSession(now);
        step_ = Action::kIdle;
    }
}

/** @brief 推进 MQTT 状态机。 @param at: 共享引擎。 @param now: 单调毫秒。 @param in: 配置与快照。 @note 仅 kNet。 */
void Client::poll(cellular::AtEngine &at, uint32_t now, const Inputs &in) noexcept
{
    const bool want = in.enabled && in.config.enable && in.config.host.front() != '\0';
    const bool sameSession = want && enabled_ && in.configStable && in.sn == field(clientSn_) &&
                             in.config.clientId == clientId_ && in.config.user == user_ &&
                             wantTb(in.config) == sessionTb_;
    if (requests_.complete()) {
        const bool reply = in.ready && sameSession && connected_ && step_ == Action::kRun;
        if (const auto command = requests_.caWrite()) {
            caReply(*command, reply && sessionTls_);
        }
        if (reply && caPhase_ != CaPhase::kAbort) {
            out_ = requests_.response(writer_, tx(), rx(), in.fw);
            step_ = Action::kResponse;
        }
    }
    if (!in.ready) {
        clearSession(now);
        step_ = Action::kIdle;
        status_.state = State::kIdle;
        enabled_ = false;
        closingForError_ = false;
        static_cast<void>(pollCa(now, false, false));
        return;
    }
    if (pollCa(now, sameSession && in.config.tls, true)) {
        return;
    }
    if (atPending_) {
        return;
    }
    if (!want && status_.state == State::kClosing && !closingForError_ &&
        caPhase_ == CaPhase::kIdle && reached(now, closeAt_)) {
        clearSession(now);
        step_ = Action::kIdle;
        status_.state = State::kIdle;
    }
    const bool wasRunning = step_ == Action::kRun;
    advance(now, in);
    if (caResetRequired_ || caPhase_ == CaPhase::kApply ||
        (caPhase_ == CaPhase::kAbort && step_ != Action::kClose)) {
        return;
    }
    // 设置去抖只阻止新会话和业务，旧会话仍须完成关闭。
    if (want && !in.configStable && status_.state != State::kClosing) {
        return;
    }
    if (enabled_ && (in.sn != field(clientSn_) || in.config.clientId != clientId_ ||
                     in.config.user != user_ || wantTb(in.config) != sessionTb_)) {
        reconnect();
    }
    if (!want || (!enabled_ && status_.state != State::kClosing)) {
        stop(now);
    }
    if (!want && status_.state != State::kClosing) {
        status_.state = State::kIdle;
        attempts_ = 0U;
        enabled_ = false;
        return;
    }
    if (atDone_ || at.busy() || at.dead()) {
        return;
    }
    if (step_ == Action::kIdle && !start(now, in)) {
        return;
    }
    if (step_ == Action::kCaUpload) {
        // CA 读取及 AT 提交不需要普通命令分派器的格式化工作区。
        uploadCa(at, now);
        return;
    }
    if (step_ != Action::kRun) {
        issue(at, now, in);
        return;
    }
    if (!wasRunning || requests_.pending()) {
        return; // 下一轮由调用方在到期时采样 GGA。
    }
    if (caEventPending_ && sessionTls_) {
        caEventPending_ = false;
        changedVersion_ = 0U;
        out_ = caEvent();
        step_ = Action::kEvent;
    } else if (telemetryDue(now) && (slots_ == 0U || servedRx_)) {
        step_ = Action::kTelemetry;
        servedRx_ = false;
        telemetryAt_ = now + static_cast<uint32_t>(in.config.interval) * kSecondMs;
    } else if (slots_ != 0U) {
        step_ = Action::kReceive;
        servedRx_ = true;
    } else {
        Event evt;
        fence::Stamp stamp;
        const auto device = snapshot(in.device, stamp, &evt);
        static_cast<void>(device);
        if (evt.kind == EventKind::kNone) {
            return;
        }
        changedVersion_ = evt.kind == EventKind::kChanged ? evt.setVer : 0U;
        out_ = event(writer_, tx(), evt, in.fw);
        step_ = Action::kEvent;
    }
    issue(at, now, in);
}

void Client::advance(uint32_t now, const Inputs &in) noexcept
{
    if (!atDone_) {
        return;
    }
    const bool async = !completionPrefix(step_).empty();
    const bool atOk = response_.result == cellular::AtResult::kOk;
    if (atOk && async && !resultSeen_ && !reached(now, resultAt_)) {
        return;
    }
    atDone_ = false;
    const bool success = atOk && (!async || (resultSeen_ && result_ == 0));
    const int32_t error = !atOk ? (response_.errorCode == 0 ? kAtFailure : response_.errorCode)
                          : resultSeen_ ? result_
                                        : kResultTimeout;
    const auto source = !atOk && response_.errorCode != 0 ? ErrorSource::kAt
                        : atOk && resultSeen_             ? resultSource_
                                                          : ErrorSource::kLocal;
    complete(success, error, source, now, in);
    resultSeen_ = false;
}

// NOLINTNEXTLINE(readability-function-size,readability-function-cognitive-complexity): 转录测试逐状态验证此表；保持各 AT 结果的转移规则集中。
void Client::complete(bool success, int32_t error, ErrorSource source, uint32_t now,
                      const Inputs &in) noexcept
{
    if (isPublish(step_)) {
        if (success) {
            ++status_.pubOk;
            status_.lastPubMs = now;
        } else {
            ++status_.pubFail;
            recordFailure(step_, error, source, now);
        }
    }
    if (!success && (caPhase_ == CaPhase::kTrial || caPhase_ == CaPhase::kAbort)) {
        const bool ambiguous = step_ == Action::kClose ||
                               ((step_ == Action::kOpen || step_ == Action::kConnect) &&
                                !resultSeen_ && response_.result != cellular::AtResult::kError);
        if (ambiguous) {
            recordFailure(step_, error, source, now);
            const char *reason = caPhase_ == CaPhase::kAbort ? caReason_
                                 : error == kResultTimeout   ? "timeout"
                                                             : "mqtt";
            abortCa(reason, true);
            return;
        }
        if (step_ == Action::kDisconnect && !resultSeen_) {
            step_ = Action::kClose;
            return;
        }
    }
    const auto expectedCaSize = trialBound_           ? trialSize_
                                : embeddedCa_.empty() ? caSource_.size
                                                      : embeddedCa_.size();
    switch (step_) {
    case Action::kCaList:
        if (success || response_.result == cellular::AtResult::kError || error == kUfsNotFound) {
            step_ = !caSeen_                                               ? Action::kCaUpload
                    : caSize_ == expectedCaSize && !caBad_ && !trialBound_ ? Action::kTlsVersion
                                                                           : Action::kCaDelete;
            return;
        }
        break;
    case Action::kCaUpload:
        if (success && (!caSeen_ || caSize_ != expectedCaSize)) {
            success = false;
            error = kCaMismatch;
            source = ErrorSource::kLocal;
        }
        caBad_ = !success;
        break;
    case Action::kOpen:
        // 打开超时或占用：关闭同一 client_idx 后再重试。
        opened_ = success || !resultSeen_ || result_ == 2;
        break;
    case Action::kConnect:
        if (success) {
            connected_ = true;
            sessionTls_ = startTls_;
            ++status_.connects;
        }
        break;
    case Action::kSubscribe:
        if (!success && !sessionTb_ && error == kSubRejected && caPhase_ == CaPhase::kIdle) {
            // 新版 ThingsBoard 拒绝旧主题（SUBACK 0x80）：本服务器改走 TB，退避后重连生效。
            autoTb_ = true;
            tbLearned_ = !in.config.tb;
            autoTbServer_ = serverDigest(in.config);
        }
        if (success) {
            if (caPhase_ == CaPhase::kTrial) {
                settleCa(true);
                return;
            }
            fenceSession_ = true;
            if (fence_.connected != nullptr) {
                fence_.connected(fence_.ctx);
            }
            if (!sessionTb_) {
                step_ = Action::kOnline;
                return;
            }
        } else {
            break;
        }
        // TB 订阅成功即上线。
        [[fallthrough]];
    case Action::kOnline:
        if (success) {
            enterOnline(now);
            return;
        }
        break;
    case Action::kBoot:
        bootSent_ = true;
        step_ = downMs_ != 0U ? Action::kNet : Action::kRun;
        return;
    case Action::kEvent:
        if (success && changedVersion_ != 0U && fence_.ackChanged != nullptr) {
            fence_.ackChanged(fence_.ctx, changedVersion_);
        }
        [[fallthrough]];
    case Action::kNet:
    case Action::kTelemetry:
        step_ = Action::kRun;
        return;
    case Action::kResponse:
        step_ = Action::kRun;
        caReplyPublished(success, now);
        return;
    case Action::kReceive:
        if (success && rxSize_ != 0U) {
            receive(now, in);
        } else {
            ++status_.rxDropped;
            if (!success) {
                recordFailure(step_, error, source, now);
            }
            step_ = Action::kRun;
        }
        return;
    case Action::kOffline:
        // 留出后半段预算给 DISC；离线发布失败时关闭 TCP，让 broker 发遗嘱。
        step_ = success ? Action::kDisconnect : Action::kClose;
        return;
    case Action::kDisconnect:
        // 清理故障只在没有已记录的原因时写入。
        if (!success && status_.lastStep == Action::kIdle) {
            recordFailure(step_, error, source, now);
        }
        if (!success && connected_) {
            step_ = Action::kClose;
            return;
        }
        [[fallthrough]];
    case Action::kClose:
        if (step_ == Action::kClose && !success && status_.lastStep == Action::kIdle) {
            recordFailure(step_, error, source, now);
        }
        clearSession(now);
        if (closingForError_) {
            closingForError_ = false;
            backoff(now);
        } else {
            status_.state = State::kIdle;
            step_ = Action::kIdle;
            attempts_ = 0U;
        }
        return;
    default:
        break;
    }
    if (success) {
        // 配置和打开阶段按 Action 声明顺序推进。
        const auto next = static_cast<Action>(static_cast<unsigned>(step_) + 1U);
        step_ = step_ == Action::kCaDelete ? Action::kCaUpload : next;
    } else {
        recordFailure(step_, error, source, now);
        if (caPhase_ == CaPhase::kTrial) {
            const bool tlsFailure = step_ >= Action::kTlsVersion && step_ <= Action::kOpen;
            const bool storageFailure = step_ <= Action::kCaUpload;
            abortCa(tlsFailure ? "tls" : storageFailure ? "storage" : "mqtt");
        }
        // QMTCFG 失败也可能是模组仍持有旧槽，先尝试关闭再退避。
        if (opened_ || (step_ >= Action::kSsl && step_ <= Action::kWill)) {
            closeFence();
            status_.state = State::kClosing;
            closingForError_ = true;
            step_ = Action::kClose;
        } else {
            backoff(now);
        }
    }
}

void Client::receive(uint32_t now, const Inputs &in) noexcept
{
    ++status_.rxMsgs;
    const std::string_view json{wire_.data(), rxSize_};
    step_ = Action::kRun;
    if (rxRequest_ && sessionTb_ && !requests_.pending() &&
        decodeGenAlarm(json, now, warning_, requests_.scratchTokens())) {
        // TB 规则链的告警 RPC 不属于 S0 op；更新 warning 快照，由 NetModule 驱动指示报警。
        const auto out = tx();
        const int size =
            std::snprintf(out.data(), out.size(),
                          R"({"v":1,"id":%s,"code":0,"msg":"ok","data":{}})", rpcRidText_.data());
        if (size > 0 && static_cast<size_t>(size) < out.size()) {
            out_ = {out.data(), static_cast<size_t>(size)};
            step_ = Action::kResponse;
        }
        return;
    }
    if (rxRequest_) {
        fence::Stamp stamp;
        const auto device = snapshot(in.device, stamp);
        const bool oversized = rxExpected_ > (sessionTb_ ? kRpcRxBytes : kRxBytes);
        if (!sessionTb_ && oversized && !rxTailWhitespace_) {
            // 缓冲外若含非空白字节，无法证明没有另一顶层 ID。
            ++status_.rxDropped;
            return;
        }
        const bool secure = sessionTls_ && enabled_ && in.enabled && in.config.enable &&
                            in.config.tls && in.configStable && in.sn == field(clientSn_) &&
                            in.config.clientId == clientId_ && in.config.user == user_ &&
                            wantTb(in.config) == sessionTb_;
        const auto workspace = sessionTb_ ? std::span<char>{wire_} : rx();
        const auto rid = sessionTb_ ? std::optional{rpcRid_} : std::nullopt;
        const auto dispatch = requests_.handle(json, workspace, fence_, device, response_.nowMs,
                                               oversized, caPort_, secure, rid);
        if (dispatch == Dispatch::kReply) {
            out_ = requests_.response(writer_, tx(), rx(), in.fw);
            step_ = Action::kResponse;
        }
        if (dispatch != Dispatch::kDrop) {
            return;
        }
    } else if (decodeWarning(json, now, warning_, requests_.scratchTokens(), sessionTb_) ||
               sessionTb_) {
        return;
    }
    ++status_.rxDropped;
}

void Client::onLinkLost(uint32_t now, int32_t code) noexcept
{
    if (!needsClose() && !connected_) {
        return;
    }
    const bool graceful = status_.state == State::kClosing && !closingForError_;
    if (!graceful && !closingForError_) {
        // 同批 URC 可能先报告命令失败，再报告链路关闭。
        if (resultSeen_ && result_ != 0 &&
            (atPending_ || (atDone_ && response_.result == cellular::AtResult::kOk))) {
            recordFailure(step_, result_, resultSource_, now);
        } else {
            recordFailure(Action::kLinkLost, code, ErrorSource::kResult, now);
        }
    }
    if (caPhase_ == CaPhase::kTrial && !graceful) {
        const bool ambiguous = (step_ == Action::kOpen || step_ == Action::kConnect) &&
                               !resultSeen_ && (atPending_ || atDone_);
        abortCa("mqtt", ambiguous);
    }
    clearSession(now);
    if (graceful) {
        status_.state = State::kIdle;
        step_ = Action::kIdle;
    } else {
        backoff(now);
    }
    closingForError_ = false;
}

void Client::onUrc(std::string_view line, uint32_t now) noexcept
{
    int32_t client = 0;
    auto fields = cellular::argsOf(line);
    int32_t code = 0;
    if (!integer(fields, client) || client != kClient || !integer(fields, code)) {
        return;
    }
    if (line.starts_with("+QMTSTAT:")) {
        onLinkLost(now, code);
        return;
    }
    if (line.starts_with(kRxPrefix)) {
        if (connected_ && code >= 0 && code < kReceiveSlots && fields.empty()) {
            slots_ |= 1U << static_cast<unsigned>(code); // 上面已验证 0..4。
        }
        return;
    }
    const auto prefix = completionPrefix(step_);
    if (prefix.empty() || !line.starts_with(prefix) || (!atPending_ && !atDone_)) {
        return;
    }
    if (isPublish(step_) || step_ == Action::kSubscribe) {
        if (code != static_cast<int32_t>(msgId_) || !integer(fields, code)) {
            return;
        }
    }
    const bool connAck = code == 0 && step_ == Action::kConnect;
    if (connAck && !integer(fields, code)) {
        return;
    }
    if (code == 0 && step_ == Action::kSubscribe) {
        // 两个订阅必须都获 QoS 1。
        int32_t first = 0;
        int32_t other = 0;
        code = integer(fields, first) && integer(fields, other) && first == 1 && other == 1
                   ? 0
                   : kSubRejected;
    }
    if ((isPublish(step_) || step_ == Action::kSubscribe) && code == 1) {
        return; // 重传通知，继续等待最终结果。
    }
    result_ = code;
    resultSource_ = connAck ? ErrorSource::kConnAck : ErrorSource::kResult;
    resultSeen_ = true;
}

void Client::onLine(void *ctx, std::string_view line) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Client *>(ctx);
    if (self.step_ == Action::kReceive && self.rxStarted_) {
        if (!self.rxInvalid_ && !self.rxClosed_ && line == "\"" &&
            self.rxCount_ == self.rxExpected_) {
            self.rxClosed_ = true;
            self.rxSize_ = std::min(self.rxCount_, static_cast<uint32_t>(self.wire_.size()));
        } else {
            self.rxSize_ = 0U;
            self.rxInvalid_ = true;
        }
        return;
    }
    if (self.step_ == Action::kCaList && line.starts_with("+QFLST:")) {
        auto rest = cellular::argsOf(line);
        const auto start = rest.find_first_not_of(' ');
        if (start == rest.npos) {
            return;
        }
        rest.remove_prefix(start);
        int32_t size = 0;
        if (quoted(rest) == self.caPath() && integer(rest, size) && size >= 0) {
            self.caSeen_ = true;
            self.caSize_ = static_cast<unsigned>(size); // 已排除负值。
        }
    } else if (self.step_ == Action::kCaUpload && line.starts_with(kUploadPrefix)) {
        auto rest = cellular::argsOf(line);
        int32_t size = 0;
        if (integer(rest, size) && size >= 0 && !rest.empty()) {
            unsigned checksum = 0U;
            const auto [end, ec] = std::from_chars(rest.begin(), rest.end(), checksum, 16);
            self.caSeen_ = ec == std::errc{} && end == rest.end() && checksum == self.caChecksum_;
            self.caSize_ = static_cast<unsigned>(size); // 已排除负值。
        }
    }
}

size_t Client::onHeaderRaw(void *ctx, std::string_view head) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Client *>(ctx);
    if (self.step_ != Action::kReceive || self.rxStarted_ || self.rxInvalid_ ||
        !head.ends_with('"')) {
        return 0U;
    }
    auto rest = cellular::argsOf(head);
    int32_t client{};
    int32_t id{};
    int32_t size{};
    if (!integer(rest, client) || client != kClient || !integer(rest, id) || id < 0 ||
        id > UINT16_MAX) {
        return 0U;
    }
    const auto topic = quoted(rest);
    if (topic.empty() || !integer(rest, size) || rest != "\"") {
        return 0U;
    }
    self.rxStarted_ = true;
    auto attributes = field(self.warningTopic_);
    if (self.sessionTb_) {
        auto suffix = topic;
        self.rxRequest_ = false;
        if (suffix.starts_with(kRpcRequestPrefix)) {
            suffix.remove_prefix(kRpcRequestPrefix.size());
            if (!suffix.empty() && suffix.size() < self.rpcRidText_.size()) {
                const auto [end, error] =
                    std::from_chars(suffix.begin(), suffix.end(), self.rpcRid_);
                self.rxRequest_ = error == std::errc{} && end == suffix.end();
                if (self.rxRequest_) {
                    std::ranges::copy(suffix, self.rpcRidText_.begin());
                    self.rpcRidText_[suffix.size()] = '\0';
                }
            }
        }
        attributes = kAttributesTopic;
    } else {
        self.rxRequest_ = topic == field(self.requestTopic_);
    }
    if (size <= 0 || static_cast<uint32_t>(size) > kMaxRawRx) {
        self.rxInvalid_ = true;
        return 0U;
    }
    self.rxExpected_ = static_cast<uint32_t>(size); // 已验证正值且不超上限。
    if (!self.rxRequest_ && topic != attributes) {
        self.rxInvalid_ = true; // 仍返回定长以排空非目标主题载荷，保持 AT 帧同步。
    }
    return self.rxExpected_;
}

void Client::onRaw(void *ctx, std::span<const uint8_t> chunk) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Client *>(ctx);
    if (self.step_ != Action::kReceive || !self.rxStarted_ || self.rxInvalid_) {
        return;
    }
    for (uint8_t rawByte : chunk) {
        // 原始 MQTT UTF-8 字节直接按字节存入缓冲。
        const char byte = static_cast<char>(rawByte);
        if (self.rxCount_ < self.wire_.size()) {
            self.wire_[self.rxCount_] = byte;
        } else if (byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n') {
            self.rxTailWhitespace_ = false;
        }
        ++self.rxCount_;
    }
}

/** @brief 记录 AT 命令终态。 @param ctx: Client 实例。 @param response: AT 结果。 @note 仅 kNet。 */
void Client::onDone(void *ctx, const cellular::AtResponse &response) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Client *>(ctx);
    self.releaseCa();
    self.atPending_ = false;
    if (self.step_ == Action::kIdle) {
        return; // PDP 或 QMTSTAT 已撤销此操作。
    }
    self.response_ = response;
    self.atDone_ = true;
    self.resultAt_ = response.nowMs + resultTimeout(self.step_);
}

/** @brief 提交 AT 命令给共享引擎。 @param at: 引擎。 @param now: 单调毫秒。 @param text: 完整命令。 @param payload: 提示符数据。 @note 仅 kNet。 */
void Client::submit(cellular::AtEngine &at, uint32_t now, std::string_view text,
                    std::span<const uint8_t> payload) noexcept
{
    cellular::AtCommand cmd{.text = text,
                            .timeoutMs = step_ == Action::kCaUpload  ? kUploadAtMs
                                         : step_ == Action::kOffline ? kOfflineAtMs
                                         : step_ == Action::kDisconnect || step_ == Action::kClose
                                             ? kCloseAtMs
                                         : step_ == Action::kReceive ? kReceiveAtMs
                                         : !payload.empty()          ? kPayloadAtMs
                                                                     : kCommandAtMs,
                            .onLine = &Client::onLine,
                            .onDone = &Client::onDone,
                            .ctx = this,
                            .payload = payload};
    if (step_ == Action::kReceive) {
        cmd.match = &receiveLine;
        cmd.matchPrefix = kRxPrefix;
        cmd.onHeaderRaw = &Client::onHeaderRaw;
        cmd.onRaw = &Client::onRaw;
        rxSize_ = 0U;
        rxExpected_ = 0U;
        rxCount_ = 0U;
        rxStarted_ = false;
        rxClosed_ = false;
        rxInvalid_ = false;
        rxTailWhitespace_ = true;
    }
    if (step_ == Action::kCaList || step_ == Action::kCaUpload) {
        caSeen_ = false;
        caSize_ = 0U;
    }
    // 写命令失败时，submit 可在返回前同步调用 onDone。
    atPending_ = true;
    if (!at.submit(cmd, now)) {
        atPending_ = false;
        releaseCa();
        response_ = {.result = cellular::AtResult::kError, .nowMs = now};
        atDone_ = true;
    }
}

void Client::publish(cellular::AtEngine &at, uint32_t now, std::string_view topic,
                     std::string_view data, unsigned qos, bool retain) noexcept
{
    if (data.empty() || data.size() > kTxBytes) {
        response_ = {.result = cellular::AtResult::kError, .nowMs = now};
        atDone_ = true;
        return;
    }
    msgId_ = qos == 0U ? 0U : nextId_;
    if (qos != 0U) {
        nextId_ = nextId_ == UINT16_MAX ? 1U : nextId_ + 1U;
    }
    std::array<char, cellular::AtEngine::kCmdBytes> cmd{};
    // 主题来自固定字面量或已截到 48 字节的设备主题。
    std::snprintf(cmd.data(), cmd.size(), "AT+QMTPUBEX=2,%u,%u,%u,\"%.*s\",%zu", msgId_, qos,
                  retain ? 1U : 0U, static_cast<int>(topic.size()), topic.data(), data.size());
    submit(at, now, cmd.data(), bytes(data));
}

void Client::uploadCa(cellular::AtEngine &at, uint32_t now) noexcept
{
    auto pem = trialBound_ ? caPort_.pem() : embeddedCa_;
    if (!trialBound_ && caSource_.acquire != nullptr) {
        const auto result = caSource_.acquire(caSource_.revision, pem);
        if (result != ca::Result::kOk) {
            recordFailure(Action::kCaUpload, result == ca::Result::kBusy ? kCaBusy : kCaStorage,
                          ErrorSource::kLocal, now);
            backoff(now);
            return;
        }
        caBorrowed_ = true;
    }
    if (pem.empty() && trialBound_) {
        abortCa("storage");
        return;
    }
    caChecksum_ = caChecksum(pem);
    // AT 提交同步复制命令，本阶段没有在途 MQTT JSON 正文。
    const auto cmd = tx().first(cellular::AtEngine::kCmdBytes);
    std::snprintf(cmd.data(), cmd.size(), "AT+QFUPL=\"%s\",%zu,3,0", caPath(), pem.size());
    submit(at, now, cmd.data(), pem);
}

void Client::publishEvent(cellular::AtEngine &at, uint32_t now, std::string_view data) noexcept
{
    if (sessionTb_) {
        const auto out = tx();
        if (!data.empty() && data.size() < out.size() - kEventWrapper.size()) {
            // 原事件已经编码在 TX 起点，右移后可原地添加外层对象。
            const auto end = kEventWrapper.size() + data.size();
            std::ranges::copy_backward(data, out.first(end).end());
            std::ranges::copy(kEventWrapper, out.begin());
            out[end] = '}';
            data = {out.data(), end + 1U};
        } else {
            data = {};
        }
        publish(at, now, kTelemetryTopic, data, 1U);
        return;
    }
    std::array<char, kTopicBytes> topic{};
    std::snprintf(topic.data(), topic.size(), "p2/%s/evt", clientSn_.data());
    publish(at, now, topic.data(), data, 1U);
}

// NOLINTNEXTLINE(readability-function-size): AT 命令表平铺，与手册及转录逐条对应。
void Client::issue(cellular::AtEngine &at, uint32_t now, const Inputs &in) noexcept
{
    const auto *sn = clientSn_.data();
    std::array<char, cellular::AtEngine::kCmdBytes> cmd{};
    std::array<char, kTopicBytes> topic{};
    std::string_view text;
    std::span<const uint8_t> payload{};
    switch (step_) {
    case Action::kCaList:
    case Action::kCaDelete:
        std::snprintf(cmd.data(), cmd.size(), "%s=\"%s\"",
                      step_ == Action::kCaList ? "AT+QFLST" : "AT+QFDEL", caPath());
        break;
    case Action::kTlsCa:
        std::snprintf(cmd.data(), cmd.size(), "AT+QSSLCFG=\"cacert\",2,\"%s\"", caPath());
        break;
    case Action::kTlsVersion:
        text = "AT+QSSLCFG=\"sslversion\",2,3";
        break;
    case Action::kTlsSecurity:
        text = "AT+QSSLCFG=\"seclevel\",2,1";
        break;
    case Action::kTlsTime:
        text = "AT+QSSLCFG=\"ignorelocaltime\",2,0";
        break;
    case Action::kTlsCheck:
        text = "AT+QSSLCFG=\"ignorecertitem\",2,0";
        break;
    case Action::kTlsSni:
        text = "AT+QSSLCFG=\"sni\",2,1";
        break;
    case Action::kTlsSessionCache:
        // EC600U 默认开启 SSL 会话缓存，复用旧 TLS 会话会跳过服务端证书链校验，
        // 每次 TLS 打开前（含常规连接与候选试连）均显式禁用，强制完整握手。
        text = "AT+QSSLCFG=\"session_cache\",2,0";
        break;
    case Action::kSsl:
        text = in.config.tls ? "AT+QMTCFG=\"ssl\",2,1,2" : "AT+QMTCFG=\"ssl\",2,0";
        break;
    case Action::kPdp:
        text = "AT+QMTCFG=\"pdpcid\",2,1";
        break;
    case Action::kVersion:
        text = "AT+QMTCFG=\"version\",2,4";
        break;
    case Action::kSession:
        text = "AT+QMTCFG=\"session\",2,1";
        break;
    case Action::kRecvMode:
        text = "AT+QMTCFG=\"recv/mode\",2,1,1";
        break;
    case Action::kDataFormat:
        // 使用原始文本模式配合 recv/mode 显式长度定长读取，避免 EC600U HEX 模式 ~1000 B 单行上限。
        text = "AT+QMTCFG=\"dataformat\",2,0,0";
        break;
    case Action::kEditTimeout:
        text = "AT+QMTCFG=\"edit/timeout\",2,1,1";
        break;
    case Action::kWill:
        if (sessionTb_) {
            // 同一模组槽可能留有 P2 遗嘱；将 Will 标志清零且不传正文。
            text = "AT+QMTCFG=\"will\",2,0";
            break;
        }
        std::snprintf(cmd.data(), cmd.size(), "AT+QMTCFG=\"willex\",2,1,1,1,\"p2/%s/online\",%zu",
                      sn, kWillPayload.size());
        payload = bytes(kWillPayload);
        break;
    case Action::kOpen:
        // host 最多 63 ASCII 字节，端口为 uint16。
        std::snprintf(cmd.data(), cmd.size(), "AT+QMTOPEN=2,\"%s\",%u", in.config.host.data(),
                      static_cast<unsigned>(in.config.port));
        break;
    case Action::kConnect:
        std::snprintf(cmd.data(), cmd.size(), kConnectFormat, identityOrSn(clientId_, sn),
                      identityOrSn(user_, sn), in.config.pass.data());
        break;
    case Action::kSubscribe:
        msgId_ = nextId_;
        nextId_ = nextId_ == UINT16_MAX ? 1U : nextId_ + 1U;
        std::snprintf(cmd.data(), cmd.size(), "AT+QMTSUB=2,%u,\"%s\",1,\"%s\",1", msgId_,
                      sessionTb_ ? kRpcSubscription.data() : warningTopic_.data(),
                      sessionTb_ ? kAttributesTopic.data() : requestTopic_.data());
        break;
    case Action::kOnline:
    case Action::kOffline:
        std::snprintf(topic.data(), topic.size(), "p2/%s/online", sn);
        publish(at, now, topic.data(), step_ == Action::kOnline ? kOnlinePayload : kWillPayload, 1U,
                true);
        return;
    case Action::kBoot:
    case Action::kNet: {
        Event evt;
        const auto device = snapshot(in.device, evt.stamp);
        evt.kind = step_ == Action::kBoot ? EventKind::kBoot : EventKind::kNet;
        evt.setVer = device.setVer;
        evt.ver = step_ == Action::kBoot ? device.profileRev : downMs_;
        publishEvent(at, now, event(writer_, tx(), evt, in.fw));
        return;
    }
    case Action::kEvent:
        publishEvent(at, now, out_);
        return;
    case Action::kTelemetry: {
        fence::Stamp stamp;
        const auto device = snapshot(in.device, stamp);
        publish(at, now, kTelemetryTopic, telemetry(writer_, tx(), sn, in.gga, device), 0U);
        return;
    }
    case Action::kReceive: {
        const auto slot = static_cast<unsigned>(std::countr_zero(slots_));
        slots_ &= ~(1U << slot);
        std::snprintf(cmd.data(), cmd.size(), "AT+QMTRECV=2,%u", slot);
        break;
    }
    case Action::kResponse:
        if (sessionTb_) {
            std::snprintf(topic.data(), topic.size(), "v1/devices/me/rpc/response/%s",
                          rpcRidText_.data());
        } else {
            std::snprintf(topic.data(), topic.size(), "p2/%s/resp", sn);
        }
        publish(at, now, topic.data(), out_, 1U);
        return;
    case Action::kDisconnect:
        text = "AT+QMTDISC=2";
        break;
    case Action::kClose:
        text = "AT+QMTCLOSE=2";
        break;
    default:
        return;
    }
    submit(at, now, text.empty() ? std::string_view{cmd.data()} : text, payload);
}

} // namespace app::mqtt
