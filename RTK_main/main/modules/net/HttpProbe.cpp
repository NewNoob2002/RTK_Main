// EC600U 4G HTTPS 证书验证探测状态机实现：UFS 证书上传 + SSL context 3 + QHTTP GET。
// 仅 kNet 单线程调用；AT 回调在 AtEngine 同线程触发，回调内只记录结果，命令在 poll() 中发出。
#include "modules/net/HttpProbe.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>

#include "cellular/AtParse.hpp"

namespace app::http {
namespace {

// QSSLCFG 使用独立的 SSL context 3（NTRIP 用 1，MQTT 用 2）；QHTTP 复用 PDP context 1。
constexpr uint32_t kListAtMs = 600U;
constexpr uint32_t kConfigAtMs = 600U;
constexpr uint32_t kUploadAtMs = 3500U;
constexpr uint32_t kUrlAtMs = 2000U;
constexpr uint32_t kGetAtMs = 1000U;
constexpr uint32_t kReadAtMs = 2000U;
constexpr uint32_t kStopAtMs = 1000U;
constexpr uint32_t kGetResultMs = 35000U;
constexpr uint32_t kReadResultMs = 12000U;
constexpr uint32_t kCaBusyBudgetMs = 3000U;
constexpr uint32_t kCaBusyRetryMs = 200U;
constexpr std::string_view kHttpsPrefix = "https://";
constexpr std::string_view kGetPrefix = "+QHTTPGET:";
constexpr std::string_view kReadPrefix = "+QHTTPREAD:";
constexpr std::string_view kListPrefix = "+QFLST:";
constexpr std::string_view kUploadPrefix = "+QFUPL:";
constexpr std::array<std::string_view, 2> kUrcPrefixes{kGetPrefix, kReadPrefix};

struct StepName {
    Step step;
    const char *name;
};

constexpr StepName kStepNames[]{
    {Step::kIdle, "idle"},
    {Step::kCaList, "ca_list"},
    {Step::kCaDelete, "ca_delete"},
    {Step::kCaUpload, "ca_upload"},
    {Step::kTlsVersion, "tls_version"},
    {Step::kTlsSecurity, "tls_security"},
    {Step::kTlsCa, "tls_ca"},
    {Step::kTlsTime, "tls_time"},
    {Step::kTlsCheck, "tls_check"},
    {Step::kTlsSni, "tls_sni"},
    {Step::kTlsSessionCache, "tls_session_cache"},
    {Step::kHttpPdp, "http_pdp"},
    {Step::kHttpSsl, "http_ssl"},
    {Step::kHttpHeader, "http_header"},
    {Step::kUrl, "url"},
    {Step::kGet, "get"},
    {Step::kRead, "read"},
    {Step::kStop, "stop"},
    {Step::kDone, "done"},
};

struct ErrorText {
    int32_t code;
    const char *text;
};

// 本地码见 HttpProbe.hpp；7xx 为 EC600U HTTP(S) 手册 <err> 结果码，其余数值直接回报原码。
constexpr ErrorText kErrorTexts[]{
    {kOk, "ok"},
    {kBadUrl, "bad_url"},
    {kBusy, "busy"},
    {kNotReady, "not_ready"},
    {kNoCa, "no_ca"},
    {kCaExpired, "ca_expired"},
    {kCaBusy, "ca_busy"},
    {kCaMismatch, "ca_mismatch"},
    {kAborted, "aborted"},
    {kAtFailed, "at_failed"},
    {kAtTimeout, "at_timeout"},
    {kResultTimeout, "result_timeout"},
    {kCaStorage, "ca_storage"},
    {kBadResponse, "bad_response"},
    {kLinkLost, "link_lost"},
    {701, "http_unknown"},
    {702, "http_timeout"},
    {703, "http_busy"},
    {711, "http_url_error"},
    {714, "http_dns_error"},
    {716, "http_connect_error"},
    {719, "http_socket_closed"},
    {722, "http_read_timeout"},
    {728, "http_response_timeout"},
};

/** @brief 检查回绕安全的截止时刻。 @param now: 当前毫秒。 @param at: 截止毫秒。 @retval 已到期。 @note 纯函数。 */
bool reached(uint32_t now, uint32_t at) noexcept
{
    // 单次等待远小于半个 uint32 时钟周期，差值转有符号即可处理回绕。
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
    if (end == text.npos) {
        return {};
    }
    const auto value = cellular::subview(text, 1U, end - 1U);
    text.remove_prefix(end + 1U);
    if (text.starts_with(',')) {
        text.remove_prefix(1U);
    }
    return value;
}

/** @brief 转为 UART 字节视图。 @param text: 输入。 @retval 同一块数据的只读视图。 @note 纯函数。 */
std::span<const uint8_t> bytes(std::string_view text) noexcept
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 只读字节别名。
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

/** @brief 计算 Quectel FILE 协议的 16 位 XOR。 @param data: 完整文件。 @retval 文件校验值。 @note 纯函数。 */
uint16_t fileChecksum(std::span<const uint8_t> data) noexcept
{
    unsigned sum = 0U;
    for (size_t i = 0U; i < data.size(); ++i) {
        sum ^= static_cast<unsigned>(data[i]) << (i % 2U == 0U ? 8U : 0U);
    }
    // 两个字节分别落在高低 8 位，结果不超过 0xFFFF。
    return static_cast<uint16_t>(sum);
}

/** @brief 校验 URL 是否可安全放入 AT 数据阶段。 @param url: 候选 URL。 @retval 合法。 @note 纯函数。 */
bool validUrl(std::string_view url) noexcept
{
    if (!url.starts_with(kHttpsPrefix) || url.size() <= kHttpsPrefix.size() ||
        url.size() > kMaxUrlBytes) {
        return false;
    }
    return std::ranges::all_of(
        url, [](char c) { return c >= '!' && c <= '~' && c != '"' && c != '\\' && c != ';'; });
}

/** @brief 格式化 UFS 证书路径。 @param out: 输出缓冲。 @param hex: 摘要前缀十六进制。 @note 纯函数。 */
void formatPath(std::span<char> out, const char *hex) noexcept
{
    std::snprintf(out.data(), out.size(), "UFS:http_%s.pem", hex);
}

} // namespace

void Probe::bindCa(const CaSource &source) noexcept
{
    Bound bound{.acquire = source.acquire,
                .release = source.release,
                .revision = source.revision,
                .size = source.size,
                .state = source.state};
    const auto hex = ca::hexOf(source.hash);
    std::copy_n(hex.begin(), kHashPrefixChars, bound.hex.begin());
    if (active()) {
        pending_ = bound;
        hasPending_ = true;
        return;
    }
    ca_ = bound;
    hasPending_ = false;
}

int32_t Probe::start(std::string_view url, uint32_t nowMs, bool ready, bool readBody) noexcept
{
    if (active()) {
        return kBusy;
    }
    if (hasPending_) {
        ca_ = pending_;
        hasPending_ = false;
    }
    startMs_ = nowMs;
    elapsedMs_ = 0U;
    timerMs_ = nowMs;
    busySinceMs_ = 0U;
    httpCode_ = 0U;
    contentLen_ = 0U;
    error_ = kOk;
    atCode_ = 0;
    urcErr_ = 0;
    listSize_ = -1;
    checksum_ = 0U;
    previewLen_ = 0U;
    preview_ = {};
    step_ = Step::kIdle;
    failStep_ = Step::kIdle;
    atResult_ = cellular::AtResult::kOk;
    readBody_ = readBody;
    atBusy_ = false;
    atDone_ = false;
    borrowed_ = false;
    failing_ = false;
    reachedHttp_ = false;
    waiting_ = false;
    urcSeen_ = false;
    busyWaiting_ = false;
    uploadOk_ = false;
    readStarted_ = false;
    int32_t code = kOk;
    if (!validUrl(url)) {
        code = kBadUrl;
    } else if (!ready) {
        code = kNotReady;
    } else if (ca_.state == ca::State::kNone || ca_.size == 0U) {
        code = kNoCa;
    } else if (!ca::usable(ca_.state)) {
        code = kCaExpired;
    }
    if (code != kOk) {
        error_ = code;
        state_ = State::kFailed;
        return code;
    }
    // validUrl 已保证长度 <= 192，可放入 uint8_t 与 url_。
    urlLen_ = static_cast<uint8_t>(url.size());
    std::copy(url.begin(), url.end(), url_.begin());
    url_[url.size()] = '\0';
    state_ = State::kRunning;
    step_ = Step::kCaList;
    return kOk;
}

void Probe::abort(uint32_t nowMs) noexcept
{
    (void)nowMs;
    if (!active()) {
        return;
    }
    fail(step_, kAborted);
}

void Probe::poll(cellular::AtEngine &at, uint32_t nowMs, bool ready) noexcept
{
    if (!active()) {
        return;
    }
    if (atDone_) {
        handleDone(nowMs);
    }
    if (!failing_) {
        if (!ready) {
            fail(step_, kLinkLost);
        } else if (!atBusy_) {
            if (waiting_) {
                pollWait(nowMs);
            }
            // URC 到达后同一拍直接推进到下一步（如 kGet -> kRead），避免多等一个 poll 周期。
            if (active() && !failing_ && !waiting_ && reached(nowMs, timerMs_) && !at.busy()) {
                issue(at, nowMs);
            }
        }
    }
    if (failing_) {
        settle(at, nowMs, ready);
    }
}

bool Probe::onUrc(std::string_view line, uint32_t nowMs) noexcept
{
    (void)nowMs;
    const bool isGet = line.starts_with(kGetPrefix);
    const bool isRead = line.starts_with(kReadPrefix);
    if (!isGet && !isRead) {
        return false;
    }
    const bool expected = (isGet && step_ == Step::kGet) || (isRead && step_ == Step::kRead);
    if (!active() || failing_ || urcSeen_ || !expected) {
        return true;
    }
    auto args = cellular::argsOf(line);
    int32_t err = 0;
    if (!integer(args, err)) {
        urcErr_ = kBadResponse;
        urcSeen_ = true;
        return true;
    }
    urcErr_ = err;
    urcSeen_ = true;
    int32_t code = 0;
    int32_t length = 0;
    if (isGet && err == 0 && integer(args, code) && code >= 0) {
        httpCode_ = static_cast<uint32_t>(code); // 已排除负值。
        if (integer(args, length) && length >= 0) {
            contentLen_ = static_cast<uint32_t>(length); // 已排除负值。
        }
    }
    return true;
}

Status Probe::status(uint32_t nowMs) const noexcept
{
    Status out;
    out.state = state_;
    out.step = state_ == State::kFailed ? failStep_ : step_;
    out.error = error_;
    out.httpCode = httpCode_;
    out.contentLen = contentLen_;
    out.elapsedMs = state_ == State::kRunning ? nowMs - startMs_ : elapsedMs_;
    out.caState = ca_.state;
    out.caHashPrefix = ca_.hex;
    out.bodyPreview = preview_;
    return out;
}

std::span<const std::string_view> Probe::prefixes() noexcept
{
    return kUrcPrefixes;
}

const char *Probe::stepName(Step step) noexcept
{
    for (const auto &entry : kStepNames) {
        if (entry.step == step) {
            return entry.name;
        }
    }
    return "unknown";
}

const char *Probe::errorName(int32_t code) noexcept
{
    for (const auto &entry : kErrorTexts) {
        if (entry.code == code) {
            return entry.text;
        }
    }
    return code > 0 ? "module_error" : "unknown";
}

void Probe::onLine(void *ctx, std::string_view line) noexcept
{
    // submit 注册的上下文始终为本实例。
    auto &self = *static_cast<Probe *>(ctx);
    if (self.step_ == Step::kCaList && line.starts_with(kListPrefix)) {
        auto rest = cellular::argsOf(line);
        const auto start = rest.find_first_not_of(' ');
        if (start == rest.npos) {
            return;
        }
        rest.remove_prefix(start);
        std::array<char, 40> path{};
        formatPath(path, self.ca_.hex.data());
        int32_t size = 0;
        if (quoted(rest) == path.data() && integer(rest, size) && size >= 0) {
            self.listSize_ = size;
        }
    } else if (self.step_ == Step::kCaUpload && line.starts_with(kUploadPrefix)) {
        auto rest = cellular::argsOf(line);
        int32_t size = 0;
        if (integer(rest, size) && size >= 0) {
            unsigned checksum = 0U;
            const auto trimmed = rest.find_first_not_of(' ');
            const auto hex = trimmed == rest.npos ? std::string_view{} : rest.substr(trimmed);
            const auto [end, ec] =
                std::from_chars(hex.data(), hex.data() + hex.size(), checksum, 16);
            self.uploadOk_ = ec == std::errc{} && end == hex.data() + hex.size() && !hex.empty() &&
                             static_cast<uint32_t>(size) == self.ca_.size &&
                             checksum == self.checksum_;
        }
    } else if (self.step_ == Step::kRead) {
        if (!self.readStarted_) {
            self.readStarted_ = line == "CONNECT";
        } else {
            self.captureBody(line);
        }
    }
}

void Probe::onDone(void *ctx, const cellular::AtResponse &rsp) noexcept
{
    auto &self = *static_cast<Probe *>(ctx);
    self.atBusy_ = false;
    self.atDone_ = true;
    self.atResult_ = rsp.result;
    self.atCode_ = rsp.errorCode;
    // PEM 仅在 QFUPL 在途期间被借用，AT 一结束（无论成败）立即归还。
    self.releaseCa();
}

/** @brief 追加响应体行到预览缓冲，超过 64 B 截断。 @param line: 一行 AT 响应文本。 @retval 无。 @note 非可见字符替换为 '.'，绝不越界。 */
void Probe::captureBody(std::string_view line) noexcept
{
    // 预览按行以 '\n' 拼接，截断到 64 B，不可见字节替换为 '.' 保持日志安全。
    if (previewLen_ >= kPreviewBytes) {
        return;
    }
    if (previewLen_ > 0U) {
        preview_[previewLen_++] = '\n';
    }
    for (const char c : line) {
        if (previewLen_ >= kPreviewBytes) {
            break;
        }
        preview_[previewLen_++] = (c >= ' ' && c <= '~') ? c : '.';
    }
    preview_[previewLen_] = '\0';
}

/** @brief 处理已完成的 AT 命令并推进状态机。 @param nowMs: 当前毫秒。 @retval 无。 @note 仅在 poll() 中调用。 */
void Probe::handleDone(uint32_t nowMs) noexcept
{
    atDone_ = false;
    if (failing_) {
        return;
    }
    const bool tolerant = step_ == Step::kCaList || step_ == Step::kCaDelete;
    if (atResult_ != cellular::AtResult::kOk && !tolerant) {
        if (atResult_ == cellular::AtResult::kTimeout) {
            fail(step_, kAtTimeout);
        } else if (atResult_ == cellular::AtResult::kCmeError && atCode_ > 0) {
            fail(step_, atCode_);
        } else {
            fail(step_, kAtFailed);
        }
        return;
    }
    if (tolerant &&
        (atResult_ == cellular::AtResult::kTimeout || atResult_ == cellular::AtResult::kAborted)) {
        fail(step_, atResult_ == cellular::AtResult::kTimeout ? kAtTimeout : kAtFailed);
        return;
    }
    switch (step_) {
    case Step::kCaList:
        // 查询失败（ERROR/405）与未命中都按文件不存在处理，随后上传会暴露真实故障。
        if (atResult_ == cellular::AtResult::kOk && listSize_ >= 0) {
            advance(static_cast<uint32_t>(listSize_) == ca_.size ? Step::kTlsVersion
                                                                 : Step::kCaDelete);
        } else {
            advance(Step::kCaUpload);
        }
        break;
    case Step::kCaDelete:
        advance(Step::kCaUpload);
        break;
    case Step::kCaUpload:
        if (uploadOk_) {
            advance(Step::kTlsVersion);
        } else {
            fail(step_, kCaMismatch);
        }
        break;
    case Step::kGet:
        waiting_ = true;
        timerMs_ = nowMs + kGetResultMs;
        break;
    case Step::kRead:
        waiting_ = true;
        timerMs_ = nowMs + kReadResultMs;
        break;
    case Step::kUrl:
        advance(Step::kGet);
        break;
    case Step::kTlsVersion:
    case Step::kTlsSecurity:
    case Step::kTlsCa:
    case Step::kTlsTime:
    case Step::kTlsCheck:
    case Step::kTlsSni:
    case Step::kTlsSessionCache:
    case Step::kHttpPdp:
    case Step::kHttpSsl:
    case Step::kHttpHeader:
        // 枚举按执行顺序排列，下一步即值加一。
        advance(static_cast<Step>(static_cast<uint8_t>(step_) + 1U));
        break;
    case Step::kIdle:
    case Step::kStop:
    case Step::kDone:
    default:
        fail(step_, kBadResponse);
        break;
    }
}

/** @brief 等待异步结果 URC 或超时。 @param nowMs: 当前毫秒。 @retval 无。 @note URC 先于超时处理。 */
void Probe::pollWait(uint32_t nowMs) noexcept
{
    if (urcSeen_) {
        urcSeen_ = false;
        waiting_ = false;
        if (urcErr_ != 0) {
            fail(step_, urcErr_);
        } else if (step_ == Step::kGet && readBody_ && contentLen_ != 0U) {
            advance(Step::kRead);
        } else {
            finish(State::kOk, nowMs);
        }
    } else if (reached(nowMs, timerMs_)) {
        waiting_ = false;
        fail(step_, kResultTimeout);
    }
}

/** @brief 失败收尾：归还 CA、按需发送 AT+QHTTPSTOP 后终态。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @param ready: 链路是否就绪。 @retval 无。 @note 不覆盖已记录的错误。 */
void Probe::settle(cellular::AtEngine &at, uint32_t nowMs, bool ready) noexcept
{
    if (atBusy_) {
        return;
    }
    releaseCa();
    if (step_ != Step::kStop && reachedHttp_ && ready) {
        if (at.busy()) {
            return;
        }
        // 清理 EC600U 的 HTTP 会话状态；结果不影响已记录的失败原因。
        step_ = Step::kStop;
        submit(at, nowMs, "AT+QHTTPSTOP", {}, kStopAtMs);
        return;
    }
    finish(State::kFailed, nowMs);
}

/** @brief 记录首个失败原因并进入清理阶段。 @param step: 失败步骤。 @param error: 错误码。 @retval 无。 @note 已在失败中则忽略，AT 在途时延后归还 CA。 */
void Probe::fail(Step step, int32_t error) noexcept
{
    if (failing_) {
        return;
    }
    failing_ = true;
    error_ = error;
    failStep_ = step;
    waiting_ = false;
    if (!atBusy_) {
        releaseCa();
    }
}

/** @brief 进入终态并释放借用。 @param state: 终态。 @param nowMs: 当前毫秒。 @retval 无。 @note 记录耗时。 */
void Probe::finish(State state, uint32_t nowMs) noexcept
{
    releaseCa();
    state_ = state;
    elapsedMs_ = nowMs - startMs_;
    waiting_ = false;
    if (state == State::kOk) {
        step_ = Step::kDone;
    }
}

void Probe::releaseCa() noexcept
{
    if (borrowed_) {
        borrowed_ = false;
        if (ca_.release != nullptr) {
            ca_.release();
        }
    }
}

/** @brief 切换到下一步并使其立即可发。 @param next: 下一步。 @retval 无。 @note 进入 kUrl 及之后标记已触及 HTTP。 */
void Probe::advance(Step next) noexcept
{
    step_ = next;
    if (next >= Step::kUrl) {
        reachedHttp_ = true;
    }
    // 新步骤立即可发：startMs_ 不晚于任何后续 now，回绕比较恒已到期。
    timerMs_ = startMs_;
}

/** @brief 向 AT 引擎提交一条命令。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @param text: 命令文本。 @param payload: CONNECT 后载荷，可为空。 @param timeoutMs: 命令超时毫秒。 @retval 无。 @note 提交失败直接记失败。 */
void Probe::submit(cellular::AtEngine &at, uint32_t nowMs, std::string_view text,
                   std::span<const uint8_t> payload, uint32_t timeoutMs) noexcept
{
    cellular::AtCommand cmd{.text = text,
                            .timeoutMs = timeoutMs,
                            .onLine = &Probe::onLine,
                            .onDone = &Probe::onDone,
                            .ctx = this,
                            .payload = payload};
    atBusy_ = true;
    atDone_ = false;
    // 提交同步复制命令文本；写失败时 onDone 可能在 submit 内同步触发。
    if (!at.submit(cmd, nowMs)) {
        atBusy_ = false;
        fail(step_, kAtFailed);
    }
}

/** @brief 借用 CA 并发起 AT+QFUPL。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @retval 无。 @note kBusy 按 200 ms 退避，超预算失败。 */
void Probe::issueUpload(cellular::AtEngine &at, uint32_t nowMs) noexcept
{
    std::span<const uint8_t> pem{};
    if (ca_.acquire == nullptr) {
        fail(step_, kCaStorage);
        return;
    }
    const auto result = ca_.acquire(ca_.revision, pem);
    if (result == ca::Result::kBusy) {
        if (!busyWaiting_) {
            busyWaiting_ = true;
            busySinceMs_ = nowMs;
        }
        if (reached(nowMs, busySinceMs_ + kCaBusyBudgetMs)) {
            fail(step_, kCaBusy);
        } else {
            timerMs_ = nowMs + kCaBusyRetryMs;
        }
        return;
    }
    if (result != ca::Result::kOk) {
        fail(step_, kCaStorage);
        return;
    }
    borrowed_ = true;
    busyWaiting_ = false;
    if (pem.size() != ca_.size) {
        fail(step_, kCaStorage);
        return;
    }
    checksum_ = fileChecksum(pem);
    uploadOk_ = false;
    std::array<char, cellular::AtEngine::kCmdBytes> cmd{};
    std::array<char, 40> path{};
    formatPath(path, ca_.hex.data());
    std::snprintf(cmd.data(), cmd.size(), "AT+QFUPL=\"%s\",%zu,3,0", path.data(), pem.size());
    submit(at, nowMs, cmd.data(), pem, kUploadAtMs);
}

/** @brief 按当前步骤发出对应 AT 命令。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @retval 无。 @note 命令在栈上格式化。 */
void Probe::issue(cellular::AtEngine &at, uint32_t nowMs) noexcept
{
    std::array<char, cellular::AtEngine::kCmdBytes> cmd{};
    std::array<char, 40> path{};
    formatPath(path, ca_.hex.data());
    std::string_view text;
    std::span<const uint8_t> payload{};
    uint32_t timeoutMs = kConfigAtMs;
    switch (step_) {
    case Step::kCaList:
        listSize_ = -1;
        std::snprintf(cmd.data(), cmd.size(), "AT+QFLST=\"%s\"", path.data());
        timeoutMs = kListAtMs;
        break;
    case Step::kCaDelete:
        std::snprintf(cmd.data(), cmd.size(), "AT+QFDEL=\"%s\"", path.data());
        timeoutMs = kListAtMs;
        break;
    case Step::kCaUpload:
        issueUpload(at, nowMs);
        return;
    case Step::kTlsVersion:
        text = "AT+QSSLCFG=\"sslversion\",3,3";
        break;
    case Step::kTlsSecurity:
        text = "AT+QSSLCFG=\"seclevel\",3,1";
        break;
    case Step::kTlsCa:
        std::snprintf(cmd.data(), cmd.size(), "AT+QSSLCFG=\"cacert\",3,\"%s\"", path.data());
        break;
    case Step::kTlsTime:
        text = "AT+QSSLCFG=\"ignorelocaltime\",3,0";
        break;
    case Step::kTlsCheck:
        text = "AT+QSSLCFG=\"ignorecertitem\",3,0";
        break;
    case Step::kTlsSni:
        text = "AT+QSSLCFG=\"sni\",3,1";
        break;
    case Step::kTlsSessionCache:
        // EC600U 默认开启 SSL 会话缓存，复用旧会话会跳过服务端证书链校验；每次都显式禁用。
        text = "AT+QSSLCFG=\"session_cache\",3,0";
        break;
    case Step::kHttpPdp:
        text = "AT+QHTTPCFG=\"contextid\",1";
        break;
    case Step::kHttpSsl:
        text = "AT+QHTTPCFG=\"sslctxid\",3";
        break;
    case Step::kHttpHeader:
        text = "AT+QHTTPCFG=\"responseheader\",0";
        break;
    case Step::kUrl:
        std::snprintf(cmd.data(), cmd.size(), "AT+QHTTPURL=%u,10", static_cast<unsigned>(urlLen_));
        payload = bytes({url_.data(), urlLen_});
        timeoutMs = kUrlAtMs;
        break;
    case Step::kGet:
        text = "AT+QHTTPGET=30";
        timeoutMs = kGetAtMs;
        break;
    case Step::kRead:
        text = "AT+QHTTPREAD=10";
        previewLen_ = 0U;
        preview_ = {};
        readStarted_ = false;
        timeoutMs = kReadAtMs;
        break;
    case Step::kIdle:
    case Step::kStop:
    case Step::kDone:
    default:
        fail(step_, kBadResponse);
        return;
    }
    if (text.empty()) {
        text = cmd.data();
    }
    submit(at, nowMs, text, payload, timeoutMs);
}

} // namespace app::http
