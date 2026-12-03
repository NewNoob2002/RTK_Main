// EC600U QMT 状态机与 AT 适配。仅 kNet 调用；AT 阶段与网络异步结果分别计时。
#include "modules/net/MqttClient.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>

#include "cellular/AtParse.hpp"
#include "cellular/LinkFsm.hpp"

namespace app::mqtt {
namespace {

// QMT 使用手册定义的 client_idx 与 SSL context，编号 2 与 NTRIP 的 QIOPEN 0/1 错开。
constexpr int32_t kClient = 2;
constexpr std::string_view kTelemetryTopic = "v1/devices/me/telemetry";
constexpr std::string_view kWillPayload = R"({"online":false})";
constexpr std::string_view kOnlinePayload = R"({"online":true})";
constexpr int32_t kAtFailure = -100;
constexpr int32_t kResultTimeout = -101;
constexpr int32_t kBadConfig = -102;
constexpr int32_t kCaMismatch = -103;
constexpr int32_t kUfsNotFound = 405;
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
constexpr uint32_t kPayloadAtMs = 1300U; // 等过模块 1 s 编辑超时，再允许通道重新同步。
constexpr std::string_view kRxPrefix = "+QMTRECV:";
constexpr std::string_view kUploadPrefix = "+QFUPL:";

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

/** @brief 取得单个 HEX 字符的四位值。 @param digit: 字符。 @retval 0..15，非法为 0xff。 */
uint8_t hexValue(char digit) noexcept
{
    if (digit >= '0' && digit <= '9') {
        return static_cast<uint8_t>(digit - '0'); // 区间已检查。
    }
    if (digit >= 'a' && digit <= 'f') {
        return static_cast<uint8_t>(digit - 'a' + 10);
    }
    if (digit >= 'A' && digit <= 'F') {
        return static_cast<uint8_t>(digit - 'A' + 10);
    }
    return 0xffU;
}

} // namespace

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
    ca_ = ca;
}

bool Client::telemetryDue(uint32_t now) const noexcept
{
    return step_ == Action::kRun && !requests_.pending() && reached(now, telemetryAt_);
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
    closeFence();
    if (isPublish(step_) && (atPending_ || atDone_)) {
        ++status_.pubFail;
    }
    if (connected_ && !down_) {
        downAt_ = now;
        down_ = true;
    }
    connected_ = false;
    opened_ = false;
    slots_ = 0U;
    out_ = {};
    atDone_ = false;
    resultSeen_ = false;
}

void Client::backoff(uint32_t now, int32_t error) noexcept
{
    status_.lastError = error;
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
        !atText(field(in.config.pass)) || (in.config.tls && (ca_.empty() || caName_ == nullptr))) {
        backoff(now, kBadConfig);
        return false;
    }
    if (in.sn != field(clientSn_)) {
        requests_.clear();
        std::copy(in.sn.begin(), in.sn.end(), clientSn_.begin());
        clientSn_[in.sn.size()] = '\0';
    }
    std::snprintf(requestTopic_.data(), requestTopic_.size(), "p2/%s/req", clientSn_.data());
    std::snprintf(warningTopic_.data(), warningTopic_.size(), "v1/devices/%s", clientSn_.data());
    status_.state = State::kConnecting;
    enabled_ = true;
    step_ = in.config.tls ? Action::kCaList : Action::kSsl;
    return true;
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
        step_ = connected_ ? Action::kOffline : Action::kClose;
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
    if (requests_.complete() && step_ == Action::kRun && connected_ && in.sn == field(clientSn_)) {
        out_ = requests_.response(writer_, tx(), rx(), in.fw);
        step_ = Action::kResponse;
    }
    const bool want = in.enabled && in.config.enable && in.config.host.front() != '\0';
    if (!in.ready) {
        clearSession(now);
        step_ = Action::kIdle;
        status_.state = State::kIdle;
        enabled_ = false;
        closingForError_ = false;
        return;
    }
    if (atPending_) {
        return;
    }
    if (status_.state == State::kClosing && !closingForError_ && reached(now, closeAt_)) {
        clearSession(now);
        step_ = Action::kIdle;
        status_.state = State::kIdle;
    }
    const bool wasRunning = step_ == Action::kRun;
    advance(now, in);
    // 去抖期间让在途操作结算，剩余旧配置先保持静默。
    if (want && !in.configStable) {
        return;
    }
    if (enabled_ && in.sn != field(clientSn_)) {
        reconnect();
    }
    if (!want || !enabled_) {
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
    if (step_ != Action::kRun) {
        issue(at, now, in);
        return;
    }
    if (!wasRunning || requests_.pending()) {
        return; // 下一轮由调用方在到期时采样 GGA。
    }
    if (telemetryDue(now) && (slots_ == 0U || servedRx_)) {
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
    complete(success, error, now, in);
    resultSeen_ = false;
}

// NOLINTNEXTLINE(readability-function-size,readability-function-cognitive-complexity): 转录测试逐状态验证此表；保持各 AT 结果的转移规则集中。
void Client::complete(bool success, int32_t error, uint32_t now, const Inputs &in) noexcept
{
    if (isPublish(step_)) {
        if (success) {
            ++status_.pubOk;
            status_.lastPubMs = now;
        } else {
            ++status_.pubFail;
            status_.lastError = error;
        }
    }
    switch (step_) {
    case Action::kCaList:
        if (success || response_.result == cellular::AtResult::kError || error == kUfsNotFound) {
            step_ = !caSeen_                           ? Action::kCaUpload
                    : caSize_ == ca_.size() && !caBad_ ? Action::kTlsVersion
                                                       : Action::kCaDelete;
            return;
        }
        break;
    case Action::kCaUpload:
        success = success && caSeen_ && caSize_ == ca_.size();
        caBad_ = !success;
        if (!success && error == 0) {
            error = kCaMismatch;
        }
        break;
    case Action::kOpen:
        // 打开超时或占用：关闭同一 client_idx 后再重试。
        opened_ = success || !resultSeen_ || result_ == 2;
        break;
    case Action::kConnect:
        if (success) {
            connected_ = true;
            ++status_.connects;
        }
        break;
    case Action::kSubscribe:
        if (success) {
            fenceSession_ = true;
            if (fence_.connected != nullptr) {
                fence_.connected(fence_.ctx);
            }
            step_ = Action::kOnline;
            return;
        }
        break;
    case Action::kOnline:
        if (success) {
            status_.state = State::kOnline;
            status_.lastError = 0;
            attempts_ = 0U;
            downMs_ = down_ && now - downAt_ >= kRecoveryEventMs ? now - downAt_ : 0U;
            down_ = false;
            telemetryAt_ = now;
            step_ = !bootSent_ ? Action::kBoot : downMs_ != 0U ? Action::kNet : Action::kRun;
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
    case Action::kResponse:
    case Action::kTelemetry:
        step_ = Action::kRun;
        return;
    case Action::kReceive:
        if (success && rxSize_ != 0U) {
            receive(now, in);
        } else {
            ++status_.rxDropped;
            step_ = Action::kRun;
        }
        return;
    case Action::kOffline:
        // 留出后半段预算给 DISC；离线发布失败时关闭 TCP，让 broker 发遗嘱。
        step_ = success ? Action::kDisconnect : Action::kClose;
        return;
    case Action::kDisconnect:
        if (!success && connected_) {
            step_ = Action::kClose;
            return;
        }
        [[fallthrough]];
    case Action::kClose:
        clearSession(now);
        if (closingForError_) {
            closingForError_ = false;
            backoff(now, status_.lastError);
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
    } else if (opened_) {
        closeFence();
        status_.lastError = error;
        status_.state = State::kClosing;
        closingForError_ = true;
        step_ = Action::kClose;
    } else {
        backoff(now, error);
    }
}

void Client::receive(uint32_t now, const Inputs &in) noexcept
{
    ++status_.rxMsgs;
    const std::string_view json{wire_.data(), rxSize_};
    step_ = Action::kRun;
    if (rxRequest_) {
        fence::Stamp stamp;
        const auto device = snapshot(in.device, stamp);
        const bool oversized = rxExpected_ > kRxBytes;
        if (oversized && !rxTailWhitespace_) {
            // 缓冲外若含非空白字节，无法证明没有另一顶层 ID。
            ++status_.rxDropped;
            return;
        }
        const auto dispatch =
            requests_.handle(json, rx(), fence_, device, response_.nowMs, oversized);
        if (dispatch == Dispatch::kReply) {
            out_ = requests_.response(writer_, tx(), rx(), in.fw);
            step_ = Action::kResponse;
        }
        if (dispatch != Dispatch::kDrop) {
            return;
        }
    } else if (decodeWarning(json, now, warning_, requests_.scratchTokens())) {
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
    const auto error = closingForError_ ? status_.lastError : code;
    clearSession(now);
    closingForError_ = false;
    if (graceful) {
        status_.state = State::kIdle;
        step_ = Action::kIdle;
    } else {
        backoff(now, error);
    }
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
    if (code == 0 && step_ == Action::kConnect && !integer(fields, code)) {
        return;
    }
    if (code == 0 && step_ == Action::kSubscribe) {
        // 两个订阅必须都获 QoS 1。
        constexpr int32_t kSubRejected = 128;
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
    resultSeen_ = true;
}

void Client::onLine(void *ctx, std::string_view line) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Client *>(ctx);
    if (self.step_ == Action::kCaList && line.starts_with("+QFLST:")) {
        auto rest = cellular::argsOf(line);
        const auto start = rest.find_first_not_of(' ');
        if (start == rest.npos) {
            return;
        }
        rest.remove_prefix(start);
        int32_t size = 0;
        if (quoted(rest) == self.caName_ && integer(rest, size) && size >= 0) {
            self.caSeen_ = true;
            self.caSize_ = static_cast<unsigned>(size); // 已排除负值。
        }
    } else if (self.step_ == Action::kCaUpload && line.starts_with(kUploadPrefix)) {
        auto rest = cellular::argsOf(line);
        int32_t size = 0;
        if (integer(rest, size) && size >= 0 && !rest.empty()) {
            unsigned checksum = 0U;
            const auto [end, ec] = std::from_chars(rest.begin(), rest.end(), checksum, 16);
            self.caSeen_ =
                ec == std::errc{} && end == rest.end() && checksum == caChecksum(self.ca_);
            self.caSize_ = static_cast<unsigned>(size); // 已排除负值。
        }
    }
}

void Client::onChunk(void *ctx, std::string_view chunk, bool end) noexcept
{
    // 仅匹配 QMTRECV 数据行才注册分片回调，首片足够容纳有界 AT 头部。
    auto &self = *static_cast<Client *>(ctx);
    if (self.step_ != Action::kReceive || self.rxInvalid_) {
        return;
    }
    if (self.rxSize_ != 0U) {
        // 一个缓存槽只允许一条数据行。
        self.rxSize_ = 0U;
        self.rxInvalid_ = true;
        return;
    }
    if (!self.rxStarted_) {
        auto rest = cellular::argsOf(chunk);
        int32_t client{};
        int32_t id{};
        int32_t size{};
        const bool header = integer(rest, client) && client == kClient && integer(rest, id) &&
                            id >= 0 && id <= UINT16_MAX;
        const auto topic = header ? quoted(rest) : std::string_view{};
        self.rxRequest_ = topic == field(self.requestTopic_);
        if ((!self.rxRequest_ && topic != field(self.warningTopic_)) || !integer(rest, size) ||
            size <= 0) {
            self.rxInvalid_ = true;
            return;
        }
        self.rxExpected_ = static_cast<uint32_t>(size); // 已验证为正值。
        self.rxStarted_ = true;
        self.rxQuoted_ = rest.starts_with('"');
        if (self.rxQuoted_) {
            rest.remove_prefix(1U);
        }
        chunk = rest;
    }
    for (char ch : chunk) {
        if (self.rxCount_ == self.rxExpected_ && self.rxQuoted_ && !self.rxClosed_ && ch == '"') {
            self.rxClosed_ = true;
            continue;
        }
        const uint8_t nibble = hexValue(ch);
        if (self.rxCount_ >= self.rxExpected_ || nibble == 0xffU) {
            self.rxInvalid_ = true;
            return;
        }
        if (self.rxNibble_ == 0xffU) {
            self.rxNibble_ = nibble;
            continue;
        }
        // 两个已校验半字节组成原始字节。
        const char byte = static_cast<char>((self.rxNibble_ << 4U) | nibble);
        self.rxNibble_ = 0xffU;
        if (self.rxCount_ < self.wire_.size()) {
            self.wire_[self.rxCount_] = byte;
        } else if (byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n') {
            self.rxTailWhitespace_ = false;
        }
        ++self.rxCount_;
    }
    if (end) {
        self.rxInvalid_ = self.rxCount_ != self.rxExpected_ || self.rxNibble_ != 0xffU ||
                          (self.rxQuoted_ && !self.rxClosed_);
        if (!self.rxInvalid_) {
            self.rxSize_ = std::min(self.rxCount_, static_cast<uint32_t>(self.wire_.size()));
        }
    }
}

/** @brief 记录 AT 命令终态。 @param ctx: Client 实例。 @param response: AT 结果。 @note 仅 kNet。 */
void Client::onDone(void *ctx, const cellular::AtResponse &response) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Client *>(ctx);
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
                                         : !payload.empty() ? kPayloadAtMs
                                                            : kCommandAtMs,
                            .onLine = &Client::onLine,
                            .onDone = &Client::onDone,
                            .ctx = this,
                            .payload = payload};
    if (step_ == Action::kReceive) {
        cmd.match = &receiveLine;
        cmd.matchPrefix = kRxPrefix;
        cmd.onLineChunk = &Client::onChunk;
        rxSize_ = 0U;
        rxExpected_ = 0U;
        rxCount_ = 0U;
        rxNibble_ = 0xffU;
        rxStarted_ = false;
        rxClosed_ = false;
        rxInvalid_ = false;
        rxTailWhitespace_ = true;
    }
    if (step_ == Action::kCaList || step_ == Action::kCaUpload) {
        caSeen_ = false;
        caSize_ = 0U;
    }
    atPending_ = at.submit(cmd, now);
    if (!atPending_) {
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
    case Action::kCaUpload:
    case Action::kTlsCa: {
        if (step_ == Action::kCaList || step_ == Action::kCaDelete) {
            std::snprintf(cmd.data(), cmd.size(), "%s=\"%s\"",
                          step_ == Action::kCaList ? "AT+QFLST" : "AT+QFDEL", caName_);
        } else if (step_ == Action::kCaUpload) {
            std::snprintf(cmd.data(), cmd.size(), "AT+QFUPL=\"%s\",%zu,3,0", caName_, ca_.size());
            payload = ca_;
        } else {
            std::snprintf(cmd.data(), cmd.size(), "AT+QSSLCFG=\"cacert\",2,\"%s\"", caName_);
        }
        break;
    }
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
        text = "AT+QMTCFG=\"dataformat\",2,0,1";
        break;
    case Action::kEditTimeout:
        text = "AT+QMTCFG=\"edit/timeout\",2,1,1";
        break;
    case Action::kWill:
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
        // SN 最多 16 字节，密码最多 63 字节，完整命令短于 AtEngine::kCmdBytes。
        std::snprintf(cmd.data(), cmd.size(), "AT+QMTCONN=2,\"%s\",\"%s\",\"%s\"", sn, sn,
                      in.config.pass.data());
        break;
    case Action::kSubscribe:
        msgId_ = nextId_;
        nextId_ = nextId_ == UINT16_MAX ? 1U : nextId_ + 1U;
        std::snprintf(cmd.data(), cmd.size(), "AT+QMTSUB=2,%u,\"%s\",1,\"%s\",1", msgId_,
                      warningTopic_.data(), requestTopic_.data());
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
        std::snprintf(topic.data(), topic.size(), "p2/%s/evt", sn);
        publish(at, now, topic.data(), event(writer_, tx(), evt, in.fw), 1U);
        return;
    }
    case Action::kEvent:
        std::snprintf(topic.data(), topic.size(), "p2/%s/evt", sn);
        publish(at, now, topic.data(), out_, 1U);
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
        std::snprintf(topic.data(), topic.size(), "p2/%s/resp", sn);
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
