// EC600U 4G HTTPS 证书验证探测状态机实现：UFS 证书上传 + SSL context 3 + QHTTP GET。
// 仅 kNet 单线程调用；AT 回调在 AtEngine 同线程触发，回调内只记录结果，命令在 poll() 中发出。
#include "modules/net/HttpProbe.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdio>

#include "cellular/SslContextConfig.hpp"
#include <cstring>
#include <new>

#include "cellular/AtParse.hpp"

namespace app::http {
namespace {

// QSSLCFG 使用独立的 SSL context 3（NTRIP 用 1，MQTT 用 2）；QHTTP 复用 PDP context 1。
constexpr uint32_t kListAtMs = 600U;
constexpr uint32_t kConfigAtMs = 600U;
constexpr uint32_t kUploadAtMs = 3500U;
constexpr uint32_t kUrlAtMs = 2000U;
constexpr uint32_t kGetAtMs = 1000U;
// AT+QHTTPREAD=10 需在返回 OK 前通过串口排空全部正文，命令超时必须覆盖读取预算。
constexpr uint32_t kReadAtMs = 12000U;
constexpr uint32_t kStopAtMs = 1000U;
constexpr uint32_t kGetResultMs = 35000U;
constexpr uint32_t kReadResultMs = 12000U;
constexpr uint32_t kCaBusyBudgetMs = 3000U;
constexpr uint32_t kCaBusyRetryMs = 200U;
constexpr std::string_view kHttpPrefix = "http://";
constexpr std::string_view kHttpsPrefix = "https://";
constexpr std::string_view kGetPrefix = "+QHTTPGET:";
constexpr std::string_view kReadPrefix = "+QHTTPREAD:";
constexpr std::string_view kListPrefix = "+QFLST:";
constexpr std::string_view kUploadPrefix = "+QFUPL:";
constexpr std::array<std::string_view, 2> kUrcPrefixes{kGetPrefix, kReadPrefix};
constexpr size_t kUfsPathBytes = 40U;

struct StepName {
    Step step;
    const char *name;
};

constexpr auto kStepNames = std::to_array<StepName>({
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
});

struct ErrorText {
    int32_t code;
    const char *text;
};

// 本地码见 HttpProbe.hpp；7xx 为 EC600U HTTP(S) 手册 <err> 结果码，其余数值直接回报原码。
constexpr auto kErrorTexts = std::to_array<ErrorText>({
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
});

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

/** @brief 校验 URL 是否可安全放入 AT 数据阶段。 @param url: 候选 URL。 @param tls: true 要求 https://，false 要求 http://。 @retval 合法。 @note 纯函数。 */
bool validUrl(std::string_view url, bool tls) noexcept
{
    const std::string_view prefix = tls ? kHttpsPrefix : kHttpPrefix;
    if (!url.starts_with(prefix) || url.size() <= prefix.size() || url.size() > kMaxUrlBytes) {
        return false;
    }
    return std::ranges::all_of(
        url, [](char c) { return c >= '!' && c <= '~' && c != '"' && c != '\\' && c != ';'; });
}

using HexText = std::array<char, kHashPrefixChars + 1U>;
using HashBytes = std::array<uint8_t, kHashPrefixChars / 2U>;

/** @brief 展开摘要前缀为十六进制文本。 @param hash: 摘要前 8 字节。 @retval 16 位小写十六进制加结尾 NUL。 @note 纯函数。 */
HexText hexPrefix(const HashBytes &hash) noexcept
{
    constexpr std::string_view kDigits = "0123456789abcdef";
    constexpr uint8_t kLowNibbleMask = 0x0FU;
    HexText out{};
    for (size_t i = 0U; i < hash.size(); ++i) {
        out[i * 2U] = kDigits[hash[i] >> 4U];
        out[i * 2U + 1U] = kDigits[hash[i] & kLowNibbleMask];
    }
    return out;
}

/** @brief 格式化 UFS 证书路径。 @param out: 输出缓冲。 @param hex: 摘要前缀十六进制。 @note 纯函数。 */
void formatPath(std::span<char> out, const char *hex) noexcept
{
    std::snprintf(out.data(), out.size(), "UFS:http_%s.pem", hex);
}

} // namespace

bool Probe::bindScratch(std::span<uint8_t> mem) noexcept
{
    if (active() || mem.size() < kScratchBytes ||
        (std::bit_cast<std::uintptr_t>(mem.data()) % alignof(Work)) != 0U) {
        return false;
    }
    // Work 可平凡析构，原位构造后由 held_ 约束其生命周期。
    work_ = ::new (static_cast<void *>(mem.data())) Work{};
    // 按位取反清除 uint8_t 标志位，截断至低 8 位。
    flags_ &= static_cast<uint8_t>(~kFlagHeld);
    return true;
}

void Probe::releaseScratch() noexcept
{
    if (!active()) {
        // 按位取反清除 uint8_t 标志位，截断至低 8 位。
        flags_ &= static_cast<uint8_t>(~kFlagHeld);
    }
}

bool Probe::bindCa(const CaSource &source) noexcept
{
    if (active()) {
        return false;
    }
    ca_ = Bound{.acquire = source.acquire,
                .release = source.release,
                .revision = source.revision,
                .size = source.size,
                .state = source.state};
    std::copy_n(source.hash.begin(), ca_.hash.size(), ca_.hash.begin());
    return true;
}

int32_t Probe::start(std::string_view url, uint32_t nowMs, bool ready, bool readBody, bool tls,
                     bool useCa) noexcept
{
    if (active()) {
        return kBusy;
    }
    const bool effectiveCa = tls && useCa;
    elapsedMs_ = 0U;
    httpCode_ = 0U;
    contentLen_ = 0U;
    error_ = kOk;
    step_ = Step::kIdle;
    failStep_ = Step::kIdle;
    // kFlagTls / kFlagUseCa 均为 uint8_t 标志位，按位或无溢出。
    flags_ = static_cast<uint8_t>((tls ? kFlagTls : 0U) | (effectiveCa ? kFlagUseCa : 0U));
    if (work_ != nullptr) {
        *work_ = Work{};
        work_->startMs = nowMs;
        work_->timerMs = nowMs;
        work_->listSize = -1;
        work_->atResult = cellular::AtResult::kOk;
        work_->readBody = readBody;
        work_->tls = tls;
        work_->useCa = effectiveCa;
    }
    int32_t code = kOk;
    if (!validUrl(url, tls)) {
        code = kBadUrl;
    } else if (work_ == nullptr || !ready) {
        code = kNotReady;
    } else if (effectiveCa && (ca_.state == ca::State::kNone || ca_.size == 0U)) {
        code = kNoCa;
    } else if (effectiveCa && !ca::usable(ca_.state)) {
        code = kCaExpired;
    }
    if (code != kOk) {
        error_ = code;
        state_ = State::kFailed;
        return code;
    }
    // validUrl 已保证长度 <= 192，可放入 uint8_t 与 buf。
    work_->urlLen = static_cast<uint8_t>(url.size());
    std::copy(url.begin(), url.end(), work_->buf.begin());
    work_->buf[url.size()] = '\0';
    flags_ |= kFlagHeld;
    state_ = State::kRunning;
    if (!tls) {
        step_ = Step::kHttpPdp;
    } else if (!effectiveCa) {
        step_ = Step::kTlsVersion;
    } else {
        step_ = Step::kCaList;
    }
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
    if (work_->atDone) {
        handleDone(nowMs);
    }
    if (!work_->failing) {
        if (!ready) {
            fail(step_, kLinkLost);
        } else if (!work_->atBusy) {
            if (work_->waiting) {
                pollWait(nowMs);
            }
            // URC 到达后同一拍直接推进到下一步（如 kGet -> kRead），避免多等一个 poll 周期。
            if (active() && !work_->failing && !work_->waiting && reached(nowMs, work_->timerMs) &&
                !at.busy()) {
                issue(at, nowMs);
            }
        }
    }
    if (work_->failing) {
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
    const bool cmdOk =
        work_->waiting || (work_->atDone && work_->atResult == cellular::AtResult::kOk);
    if (!active() || work_->failing || !cmdOk || work_->urcSeen || !expected) {
        return true;
    }
    auto args = cellular::argsOf(line);
    int32_t err = 0;
    if (!integer(args, err)) {
        work_->urcErr = kBadResponse;
        work_->urcSeen = true;
        return true;
    }
    work_->urcErr = err;
    work_->urcSeen = true;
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
    out.elapsedMs = state_ == State::kRunning ? nowMs - work_->startMs : elapsedMs_;
    out.caState = ca_.state;
    out.tls = (flags_ & kFlagTls) != 0U;
    out.useCa = (flags_ & kFlagUseCa) != 0U;
    out.caHashPrefix = hexPrefix(ca_.hash);
    if ((flags_ & kFlagHeld) != 0U && work_->previewOn) {
        std::copy_n(work_->buf.begin(), out.bodyPreview.size(), out.bodyPreview.begin());
    }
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
    const auto &self = *static_cast<const Probe *>(ctx);
    if (self.step_ == Step::kCaList && line.starts_with(kListPrefix)) {
        auto rest = cellular::argsOf(line);
        const auto start = rest.find_first_not_of(' ');
        if (start == rest.npos) {
            return;
        }
        rest.remove_prefix(start);
        std::array<char, kUfsPathBytes> path{};
        const auto hex = hexPrefix(self.ca_.hash);
        formatPath(path, hex.data());
        int32_t size = 0;
        if (quoted(rest) == path.data() && integer(rest, size) && size >= 0) {
            self.work_->listSize = size;
        }
    } else if (self.step_ == Step::kCaUpload && line.starts_with(kUploadPrefix)) {
        auto rest = cellular::argsOf(line);
        int32_t size = 0;
        if (integer(rest, size) && size >= 0) {
            unsigned checksum = 0U;
            const auto trimmed = rest.find_first_not_of(' ');
            // 不用 substr：其越界分支会引入 std::__throw_out_of_range_fmt（g7b 异常符号白名单禁止）。
            auto hex = std::string_view{};
            if (trimmed != rest.npos) {
                hex = rest;
                hex.remove_prefix(trimmed);
            }
            const auto [end, ec] = std::from_chars(hex.begin(), hex.end(), checksum, 16);
            self.work_->uploadOk = ec == std::errc{} && end == hex.end() && !hex.empty() &&
                                   static_cast<uint32_t>(size) == self.ca_.size &&
                                   checksum == self.work_->checksum;
        }
    }
}

void Probe::onRaw(void *ctx, std::span<const uint8_t> chunk) noexcept
{
    auto &self = *static_cast<Probe *>(ctx);
    if (self.step_ == Step::kRead) {
        self.captureRaw(chunk);
    }
}

void Probe::onDone(void *ctx, const cellular::AtResponse &rsp) noexcept
{
    auto &self = *static_cast<Probe *>(ctx);
    self.work_->atBusy = false;
    self.work_->atDone = true;
    self.work_->atResult = rsp.result;
    self.work_->atCode = rsp.errorCode;
    // PEM 仅在 QFUPL 在途期间被借用，AT 一结束（无论成败）立即归还。
    self.releaseCa();
}

/** @brief 追加原始响应体字节到预览缓冲，超过 64 B 截断。 @param chunk: 原始字节分片。 @retval 无。 @note 过滤 '\r'，保留 '\n'，非可见字符替换为 '.'，绝不越界。 */
void Probe::captureRaw(std::span<const uint8_t> chunk) noexcept
{
    if (work_->previewLen >= kPreviewBytes) {
        return;
    }
    for (const uint8_t byte : chunk) {
        if (work_->previewLen >= kPreviewBytes) {
            break;
        }
        if (byte == '\r') {
            continue;
        }
        const char c = static_cast<char>(byte);
        work_->buf[work_->previewLen++] = (c == '\n' || (c >= ' ' && c <= '~')) ? c : '.';
    }
    work_->buf[work_->previewLen] = '\0';
}

/** @brief 检查 AT 终态错误并触发失败。 @retval true 已因失败结束。 @note 仅 handleDone() 调用。 */
bool Probe::handleAtError() noexcept
{
    const bool tolerant = step_ == Step::kCaList || step_ == Step::kCaDelete;
    if (work_->atResult != cellular::AtResult::kOk && !tolerant) {
        if (work_->atResult == cellular::AtResult::kTimeout) {
            fail(step_, kAtTimeout);
        } else if (work_->atResult == cellular::AtResult::kCmeError && work_->atCode > 0) {
            fail(step_, work_->atCode);
        } else {
            fail(step_, kAtFailed);
        }
        return true;
    }
    if (tolerant && (work_->atResult == cellular::AtResult::kTimeout ||
                     work_->atResult == cellular::AtResult::kAborted)) {
        fail(step_, work_->atResult == cellular::AtResult::kTimeout ? kAtTimeout : kAtFailed);
        return true;
    }
    return false;
}

/** @brief 处理已完成的 AT 命令并推进状态机。 @param nowMs: 当前毫秒。 @retval 无。 @note 仅在 poll() 中调用。 */
void Probe::handleDone(uint32_t nowMs) noexcept
{
    work_->atDone = false;
    if (work_->failing || handleAtError()) {
        return;
    }
    switch (step_) {
    case Step::kCaList:
        // 查询失败（ERROR/405）与未命中都按文件不存在处理，随后上传会暴露真实故障。
        if (work_->atResult == cellular::AtResult::kOk && work_->listSize >= 0) {
            advance(static_cast<uint32_t>(work_->listSize) == ca_.size ? Step::kTlsVersion
                                                                       : Step::kCaDelete);
        } else {
            advance(Step::kCaUpload);
        }
        break;
    case Step::kCaDelete:
        advance(Step::kCaUpload);
        break;
    case Step::kCaUpload:
        if (work_->uploadOk) {
            advance(Step::kTlsVersion);
        } else {
            fail(step_, kCaMismatch);
        }
        break;
    case Step::kGet:
    case Step::kRead:
        work_->waiting = true;
        work_->timerMs = nowMs + (step_ == Step::kGet ? kGetResultMs : kReadResultMs);
        break;
    case Step::kUrl:
        advance(Step::kGet);
        break;
    case Step::kTlsSecurity:
        advance(work_->useCa ? Step::kTlsCa : Step::kTlsSni);
        break;
    case Step::kHttpPdp:
        advance(work_->tls ? Step::kHttpSsl : Step::kHttpHeader);
        break;
    case Step::kTlsVersion:
    case Step::kTlsCa:
    case Step::kTlsTime:
    case Step::kTlsCheck:
    case Step::kTlsSni:
    case Step::kTlsSessionCache:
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
    if (work_->urcSeen) {
        work_->urcSeen = false;
        work_->waiting = false;
        if (work_->urcErr != 0) {
            fail(step_, work_->urcErr);
        } else if (step_ == Step::kGet && work_->readBody && contentLen_ != 0U) {
            advance(Step::kRead);
        } else {
            finish(State::kOk, nowMs);
        }
    } else if (reached(nowMs, work_->timerMs)) {
        work_->waiting = false;
        fail(step_, kResultTimeout);
    }
}

/** @brief 失败收尾：归还 CA、按需发送 AT+QHTTPSTOP 后终态。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @param ready: 链路是否就绪。 @retval 无。 @note 不覆盖已记录的错误。 */
void Probe::settle(cellular::AtEngine &at, uint32_t nowMs, bool ready) noexcept
{
    if (work_->atBusy) {
        return;
    }
    releaseCa();
    if (step_ != Step::kStop && work_->reachedHttp && ready) {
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
    if (work_->failing) {
        return;
    }
    work_->failing = true;
    error_ = error;
    failStep_ = step;
    work_->waiting = false;
    if (!work_->atBusy) {
        releaseCa();
    }
}

/** @brief 进入终态并释放借用。 @param state: 终态。 @param nowMs: 当前毫秒。 @retval 无。 @note 记录耗时。 */
void Probe::finish(State state, uint32_t nowMs) noexcept
{
    releaseCa();
    state_ = state;
    elapsedMs_ = nowMs - work_->startMs;
    work_->waiting = false;
    if (state == State::kOk) {
        step_ = Step::kDone;
    }
}

void Probe::releaseCa() noexcept
{
    if (work_->borrowed) {
        work_->borrowed = false;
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
        work_->reachedHttp = true;
    }
    // 新步骤立即可发：work_->startMs 不晚于任何后续 now，回绕比较恒已到期。
    work_->timerMs = work_->startMs;
}

/** @brief 向 AT 引擎提交一条命令。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @param text: 命令文本。 @param payload: CONNECT 后载荷，可为空。 @param timeoutMs: 命令超时毫秒。 @param rawBytes: 非零时在 CONNECT 后按定长原始模式消费。 @retval 无。 @note 提交失败直接记失败。 */
void Probe::submit(cellular::AtEngine &at, uint32_t nowMs, std::string_view text,
                   std::span<const uint8_t> payload, uint32_t timeoutMs, size_t rawBytes) noexcept
{
    const cellular::AtCommand cmd{.text = text,
                                  .timeoutMs = timeoutMs,
                                  .onLine = &Probe::onLine,
                                  .onRaw = rawBytes > 0U ? &Probe::onRaw : nullptr,
                                  .onDone = &Probe::onDone,
                                  .ctx = this,
                                  .payload = payload,
                                  .rawPrefix = rawBytes > 0U ? std::string_view{"CONNECT"}
                                                             : std::string_view{},
                                  .rawMax = rawBytes};
    work_->atBusy = true;
    work_->atDone = false;
    // 提交同步复制命令文本；写失败时 onDone 可能在 submit 内同步触发。
    if (!at.submit(cmd, nowMs)) {
        work_->atBusy = false;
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
        if (!work_->busyWaiting) {
            work_->busyWaiting = true;
            work_->busySinceMs = nowMs;
        }
        if (reached(nowMs, work_->busySinceMs + kCaBusyBudgetMs)) {
            fail(step_, kCaBusy);
        } else {
            work_->timerMs = nowMs + kCaBusyRetryMs;
        }
        return;
    }
    if (result != ca::Result::kOk) {
        fail(step_, kCaStorage);
        return;
    }
    work_->borrowed = true;
    work_->busyWaiting = false;
    if (pem.size() != ca_.size) {
        fail(step_, kCaStorage);
        return;
    }
    work_->checksum = fileChecksum(pem);
    work_->uploadOk = false;
    std::array<char, cellular::AtEngine::kCmdBytes> cmd{};
    std::array<char, kUfsPathBytes> path{};
    const auto hex = hexPrefix(ca_.hash);
    formatPath(path, hex.data());
    std::snprintf(cmd.data(), cmd.size(), "AT+QFUPL=\"%s\",%zu,3,0", path.data(), pem.size());
    submit(at, nowMs, cmd.data(), pem, kUploadAtMs);
}

namespace {

constexpr uint8_t kHttpSslCtx = 3U;

/** @brief 返回固定配置步骤对应的 AT 命令文本。 @param step: 当前步骤。 @param useCa: 是否校验自定义 CA。 @param cmd: 格式化缓冲。 @retval 命令视图，非固定步骤返回空。 */
std::string_view staticConfigCommand(Step step, bool useCa, std::span<char> cmd) noexcept
{
    switch (step) {
    case Step::kTlsVersion:
        return cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kVersion);
    case Step::kTlsSecurity:
        return cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kSecLevel, useCa);
    case Step::kTlsTime:
        return cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kIgnoreLocalTime);
    case Step::kTlsCheck:
        return cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kIgnoreCertItem);
    case Step::kTlsSni:
        return cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kSni);
    case Step::kTlsSessionCache:
        // EC600U 默认开启 SSL 会话缓存，复用旧会话会跳过服务端证书链校验；统一由 SslContextConfig 强制禁用。
        return cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kSessionCache);
    case Step::kHttpPdp:
        return "AT+QHTTPCFG=\"contextid\",1";
    case Step::kHttpSsl:
        return "AT+QHTTPCFG=\"sslctxid\",3";
    case Step::kHttpHeader:
        return "AT+QHTTPCFG=\"responseheader\",0";
    default:
        return {};
    }
}

} // namespace

/** @brief 按当前步骤发出对应 AT 命令。 @param at: AT 引擎。 @param nowMs: 当前毫秒。 @retval 无。 @note 命令在栈上格式化。 */
void Probe::issue(cellular::AtEngine &at, uint32_t nowMs) noexcept
{
    std::array<char, cellular::AtEngine::kCmdBytes> cmd{};
    if (const auto fixed = staticConfigCommand(step_, work_->useCa, cmd); !fixed.empty()) {
        submit(at, nowMs, fixed, {}, kConfigAtMs);
        return;
    }
    std::array<char, kUfsPathBytes> path{};
    const auto hex = hexPrefix(ca_.hash);
    formatPath(path, hex.data());
    std::string_view text;
    std::span<const uint8_t> payload{};
    uint32_t timeoutMs = kConfigAtMs;
    switch (step_) {
    case Step::kCaList:
        work_->listSize = -1;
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
    case Step::kTlsCa:
        text = cellular::formatSslConfigCmd(cmd, kHttpSslCtx, cellular::SslParam::kCaCert, true,
                                            path.data());
        break;
    case Step::kUrl:
        std::snprintf(cmd.data(), cmd.size(), "AT+QHTTPURL=%u,10",
                      static_cast<unsigned>(work_->urlLen));
        payload = bytes({work_->buf.data(), work_->urlLen});
        timeoutMs = kUrlAtMs;
        break;
    case Step::kGet:
        text = "AT+QHTTPGET=30";
        timeoutMs = kGetAtMs;
        break;
    case Step::kRead:
        work_->previewLen = 0U;
        work_->buf[0] = '\0';
        work_->previewOn = true;
        submit(at, nowMs, "AT+QHTTPREAD=10", {}, kReadAtMs, contentLen_);
        return;
    case Step::kIdle:
    case Step::kStop:
    case Step::kDone:
    default:
        fail(step_, kBadResponse);
        return;
    }
    submit(at, nowMs, text.empty() ? std::string_view{cmd.data()} : text, payload, timeoutMs);
}

} // namespace app::http
