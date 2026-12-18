// NTRIP Rev1/Rev2 请求生成与增量解析（ADR-0021 §2.6，N2）。
#include "cellular/NtripClient.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>

namespace cellular {
namespace {

constexpr std::string_view kBase64Chars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr size_t kPortTextBytes = 6U;

/**
 * @brief 判断文本能否直接写入 HTTP 请求（可见 ASCII，无空白）
 * @param text: 字段内容
 * @retval true 全部为 0x21..0x7E
 * @note 纯函数。
 */
bool visible(std::string_view text) noexcept
{
    return std::all_of(text.begin(), text.end(),
                       [](char ch) { return (ch >= '!') && (ch <= '~'); });
}

/**
 * @brief 解析状态行的三位状态码
 * @param line: 状态行
 * @retval 状态码；无法识别返回 0
 * @note 纯函数。
 */
int statusCode(std::string_view line) noexcept
{
    if (!line.starts_with("ICY ") && !line.starts_with("HTTP/1.") &&
        !line.starts_with("SOURCETABLE ")) {
        return 0;
    }
    const auto sep = line.find(' ');
    if ((sep == std::string_view::npos) || ((sep + 4U) > line.size())) {
        return 0;
    }
    if ((line.size() > (sep + 4U)) && (line[sep + 4U] != ' ')) {
        return 0; // 状态码后必须是空格或行尾
    }
    constexpr size_t kStatusCodeDigits = 3U;
    constexpr int kDecimal = 10;
    int code = 0;
    line.remove_prefix(sep + 1U);
    for (size_t i = 0U; i < kStatusCodeDigits; ++i) {
        const char ch = line[i];
        if (ch < '0' || ch > '9') {
            return 0;
        }
        code = code * kDecimal + (ch - '0');
    }
    return code;
}

/**
 * @brief 追加一段文本到输出
 * @param out: 输出
 * @param used: 已用字节
 * @param text: 文本
 * @retval true 已写入
 * @note 纯函数。
 */
bool append(std::span<char> out, size_t &used, std::string_view text) noexcept
{
    if (text.size() > (out.size() - used)) {
        return false;
    }
    std::copy(text.begin(), text.end(), out.begin() + static_cast<std::ptrdiff_t>(used));
    used += text.size();
    return true;
}

} // namespace

size_t encodeBasicCredentials(std::string_view user, std::string_view pass,
                              std::span<char> out) noexcept
{
    const size_t size = user.size() + 1U + pass.size();
    constexpr size_t kInputBytes = 3U;
    constexpr size_t kOutputBytes = 4U;
    constexpr unsigned kHighSextet = 18U;
    constexpr unsigned kMiddleSextet = 12U;
    constexpr unsigned kLowSextet = 6U;
    constexpr uint32_t kSextetMask = 0x3FU;
    const size_t encoded = ((size + kInputBytes - 1U) / kInputBytes) * kOutputBytes;
    if ((size == 0U) || (encoded > out.size())) {
        return 0U;
    }
    size_t used = 0U;
    const auto credentialAt = [user, pass](size_t idx) noexcept -> uint8_t {
        if (idx < user.size()) {
            return static_cast<uint8_t>(user[idx]);
        }
        if (idx == user.size()) {
            return static_cast<uint8_t>(':');
        }
        return static_cast<uint8_t>(pass[idx - user.size() - 1U]);
    };
    for (size_t i = 0U; i < size; i += kInputBytes) {
        const size_t remain = size - i;
        const uint8_t b0 = credentialAt(i);
        const uint8_t b1 = (remain > 1U) ? credentialAt(i + 1U) : 0U;
        const uint8_t b2 = (remain > 2U) ? credentialAt(i + 2U) : 0U;
        const uint32_t triple = (static_cast<uint32_t>(b0) << 16U) |
                                (static_cast<uint32_t>(b1) << 8U) | static_cast<uint32_t>(b2);
        out[used++] = kBase64Chars[(triple >> kHighSextet) & kSextetMask];
        out[used++] = kBase64Chars[(triple >> kMiddleSextet) & kSextetMask];
        out[used++] = (remain > 1U) ? kBase64Chars[(triple >> kLowSextet) & kSextetMask] : '=';
        out[used++] = (remain > 2U) ? kBase64Chars[triple & kSextetMask] : '=';
    }
    return used;
}

size_t makeNtripRequest(const NtripRequest &req, std::span<char> out) noexcept
{
    if (req.host.empty() || (req.host.size() > (kNtripHostBytes - 1U)) ||
        (req.mount.size() > (kNtripNameBytes - 1U)) || (req.user.size() >= kNtripCredBytes) ||
        (req.pass.size() >= kNtripCredBytes) || (req.port == 0U) ||
        (!req.table && req.mount.empty()) || !visible(req.host) || !visible(req.mount) ||
        !visible(req.user) || !visible(req.pass) || !visible(req.version) ||
        (req.user.find(':') != std::string_view::npos)) {
        return 0U;
    }
    std::array<char, kPortTextBytes> portText{};
    const auto portEnd = std::to_chars(portText.begin(), portText.end(), req.port);
    if (portEnd.ec != std::errc{}) {
        return 0U;
    }
    constexpr size_t kMaxBasicText = 172U; // Base64(63 + 1 + 63 字节)
    std::array<char, kMaxBasicText> auth{};
    const size_t authLen = req.user.empty() ? 0U : encodeBasicCredentials(req.user, req.pass, auth);
    if (!req.user.empty() && (authLen == 0U)) {
        return 0U;
    }
    size_t used = 0U;
    const bool ok =
        append(out, used, "GET /") &&
        append(out, used, req.table ? std::string_view{} : req.mount) &&
        append(out, used, " HTTP/1.1\r\nUser-Agent: NTRIP RTKMain/") &&
        append(out, used, req.version) && append(out, used, "\r\nHost: ") &&
        append(out, used, req.host) && append(out, used, ":") &&
        append(out, used,
               std::string_view{portText.data(),
                                static_cast<size_t>(portEnd.ptr - portText.data())}) &&
        append(out, used, "\r\n") &&
        (!req.rev2 || append(out, used, "Ntrip-Version: Ntrip/2.0\r\n")) &&
        (!req.user.empty() ? (append(out, used, "Authorization: Basic ") &&
                              append(out, used, std::string_view{auth.data(), authLen}) &&
                              append(out, used, "\r\n"))
                           : true) &&
        append(out, used, "Connection: close\r\n\r\n");
    return ok ? used : 0U;
}

void NtripClient::connect(bool table, bool changed, uint32_t nowMs) noexcept
{
    stop();
    if (changed) {
        resetRetryWait();
        authFailures_ = 0U;
    }
    table_ = table;
    tableDone_ = false;
    tableMountCount_ = 0U;
    tableSkippedLong_ = 0U;
    tableSkippedInvalid_ = 0U;
    lastDataMs_ = nowMs;
    if (!table && !retry()) {
        fail(NtripError::kAuth);
        return;
    }
    state_ = NtripState::kConnecting;
}

void NtripClient::stop() noexcept
{
    hadFix_ = false;
    hadPayload_ = false;
    state_ = NtripState::kIdle;
    error_ = NtripError::kNone;
    responseCode_ = 0U;
    lineLen_ = 0U;
    lineOverflow_ = false;
    headers_ = false;
    icy_ = false;
    chunked_ = false;
    transfer_ = false;
    chunk_ = Chunk::kFirst;
    remaining_ = 0U;
}

void NtripClient::opened(uint32_t nowMs) noexcept
{
    stop();
    state_ = NtripState::kRequesting;
    tableDone_ = false;
    lastDataMs_ = nowMs;
}

void NtripClient::closed() noexcept
{
    if ((state_ == NtripState::kIdle) || (state_ == NtripState::kError)) {
        return;
    }
    if (table_ && tableDone_) {
        state_ = NtripState::kIdle;
        error_ = NtripError::kNone;
        return;
    }
    fail(NtripError::kLink);
}

void NtripClient::fail(NtripError error) noexcept
{
    state_ = NtripState::kError;
    error_ = error;
}

void NtripClient::lineDone(uint32_t nowMs) noexcept
{
    const bool overflow = lineOverflow_;
    lineOverflow_ = false;
    if (overflow && !headers_ && state_ != NtripState::kFetchingTable) {
        lineLen_ = 0U;
        if ((state_ != NtripState::kStreaming) && (state_ != NtripState::kIdle)) {
            fail(NtripError::kResponse);
        }
        return;
    }
    auto line = std::string_view{line_.data(), lineLen_};
    if (!line.empty() && (line.back() == '\r')) {
        line.remove_suffix(1U);
    }
    lineLen_ = 0U;

    if (state_ == NtripState::kFetchingTable) {
        tableLine(line, overflow);
        return;
    }

    if (headers_) {
        if (transfer_) {
            transfer_ = false;
            return;
        }

        if (!overflow && line.empty()) {
            if (table_) {
                mounts_.count = 0U;
                state_ = NtripState::kFetchingTable;
            } else {
                state_ = NtripState::kStreaming;
                authFailures_ = 0U;
                lastGgaMs_ = nowMs;
            }
        }
        return;
    }

    responseLine(line);
}

void NtripClient::tableLine(std::string_view line, bool overflow) noexcept
{
    if (!overflow && line == "ENDSOURCETABLE") {
        tableDone_ = true;
        state_ = NtripState::kIdle;
        return;
    }
    if (!line.starts_with("STR;")) {
        return;
    }
    line.remove_prefix(4U);
    line = line.substr(0U, line.find(';'));
    if (line.empty()) {
        return;
    }
    ++tableMountCount_;
    if (line.size() > kNtripMountBytes) {
        ++tableSkippedLong_;
        return;
    }
    if (!visible(line)) {
        // 含空白或控制字符的挂载点名无法安全拼入 HTTP 请求行，跳过并单独计数。
        ++tableSkippedInvalid_;
        return;
    }
    if (mounts_.count < kNtripMountCount) {
        auto &dst = mounts_.names[mounts_.count++];
        dst.fill('\0');
        std::copy(line.begin(), line.end(), dst.begin());
    }
}

void NtripClient::responseLine(std::string_view line) noexcept
{
    constexpr int kHttpOk = 200;
    constexpr int kHttpNotFound = 404;
    const int code = statusCode(line);
    if (code != 0) {
        responseCode_ = static_cast<uint16_t>(code); // statusCode 只返回三位十进制数。
    }
    if (code == kHttpOk) {
        if (line.starts_with("HTTP/1.")) {
            headers_ = true;
            return;
        }
        if (table_ && line.starts_with("SOURCETABLE ")) {
            mounts_.count = 0U;
            state_ = NtripState::kFetchingTable;
            return;
        }
        if (!table_ && line.starts_with("ICY ")) {
            headers_ = true; // NTRIP caster 在 ICY 200 后仍可能带头部
            icy_ = true;
            return;
        }
        fail(NtripError::kResponse);
        return;
    }
    if (ntripAuthRejected(code)) {
        if (!table_ && retry()) {
            ++authFailures_;
        }
        fail(NtripError::kAuth);
        return;
    }
    if (code == kHttpNotFound) {
        fail(NtripError::kNotFound);
        return;
    }
    fail(NtripError::kResponse);
}

void NtripClient::lineByte(char ch, uint32_t nowMs) noexcept
{
    if (headers_ && state_ == NtripState::kRequesting) {
        // 逐个 token 比较，长列表不受行缓冲上限影响。
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a'); // ASCII 小写范围。
        }
        const std::string_view token{line_.data(), lineLen_};
        if (!transfer_ && ch == ':' && token == "transfer-encoding") {
            transfer_ = true;
            lineLen_ = 0U;
            return;
        }
        if (transfer_ && (ch == ',' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')) {
            chunked_ |= !lineOverflow_ && token == "chunked";
            lineLen_ = 0U;
            lineOverflow_ = false;
            if (ch != '\n') {
                return;
            }
        }
    }
    if (ch == '\n') {
        lineDone(nowMs);
    } else if (lineLen_ < line_.size()) {
        line_[lineLen_++] = ch;
    } else {
        lineOverflow_ = true;
    }
}

bool NtripClient::sizeByte(char ch) noexcept
{
    if (chunk_ != Chunk::kFirst && ch == '\r') {
        chunk_ = Chunk::kSizeLf;
        return true;
    }
    if (chunk_ == Chunk::kExt) {
        return ch != '\n';
    }
    if (chunk_ == Chunk::kSize && (ch == ';' || ch == ' ' || ch == '\t')) {
        chunk_ = Chunk::kExt;
        return true;
    }
    constexpr int kHex = 16;
    uint32_t digit{};
    const std::array input{ch};
    const auto parsed = std::from_chars(input.begin(), input.end(), digit, kHex);
    if (parsed.ec != std::errc{} || remaining_ > UINT32_MAX / kHex) {
        return false;
    }
    remaining_ = remaining_ * kHex + digit;
    chunk_ = Chunk::kSize;
    return true;
}

bool NtripClient::chunkByte(char ch) noexcept
{
    switch (chunk_) {
    case Chunk::kSizeLf:
        chunk_ = remaining_ == 0U ? Chunk::kEndCr : Chunk::kData;
        return ch == '\n';
    case Chunk::kEndCr:
        chunk_ = Chunk::kEndLf;
        return ch == '\r';
    case Chunk::kEndLf:
        if (ch != '\n') {
            return false;
        }
        // 串流的正常终块由 kNet 回收连接；源表仍须有 ENDSOURCETABLE。
        if (table_) {
            fail(NtripError::kResponse);
        } else {
            stop();
        }
        return true;
    case Chunk::kCr:
        chunk_ = Chunk::kLf;
        return ch == '\r';
    case Chunk::kLf:
        if (ch != '\n') {
            return false;
        }
        chunk_ = Chunk::kFirst;
        return true;
    default:
        return sizeByte(ch);
    }
}

std::span<const uint8_t> NtripClient::nextBody(std::span<const uint8_t> &bytes,
                                               uint32_t nowMs) noexcept
{
    constexpr uint8_t kRtcmPreamble = 0xD3U;
    while (!bytes.empty() &&
           (state_ == NtripState::kRequesting || state_ == NtripState::kFetchingTable ||
            state_ == NtripState::kStreaming)) {
        lastDataMs_ = nowMs;
        if (state_ == NtripState::kRequesting) {
            if (icy_ && !transfer_ && lineLen_ == 0U && !lineOverflow_ &&
                bytes.front() == kRtcmPreamble) {
                state_ = NtripState::kStreaming;
                authFailures_ = 0U;
                lastGgaMs_ = nowMs;
            } else {
                lineByte(static_cast<char>(bytes.front()), nowMs);
                bytes = bytes.subspan(1U);
                continue;
            }
        }
        if (chunked_ && chunk_ != Chunk::kData) {
            if (!chunkByte(static_cast<char>(bytes.front()))) {
                fail(NtripError::kResponse);
            }
            bytes = bytes.subspan(1U);
            continue;
        }
        const auto body =
            bytes.first(chunked_ ? std::min<size_t>(remaining_, bytes.size()) : bytes.size());
        bytes = bytes.subspan(body.size());
        if (chunked_) {
            remaining_ -= static_cast<uint32_t>(body.size()); // 长度已限定为 remaining_ 以内。
            if (remaining_ == 0U) {
                chunk_ = Chunk::kCr;
            }
        }
        return body;
    }
    return {};
}

void NtripClient::receive(std::span<const uint8_t> bytes, uint32_t nowMs,
                          void (*onPayload)(void *, std::span<const uint8_t>) noexcept,
                          void *ctx) noexcept
{
    while (!bytes.empty()) {
        const auto body = nextBody(bytes, nowMs);
        if (body.empty()) {
            return;
        }
        if (state_ == NtripState::kFetchingTable) {
            for (const auto byte : body) {
                lineByte(static_cast<char>(byte), nowMs);
                if (tableDone_) {
                    return;
                }
            }
        } else {
            hadPayload_ = true;
            resetRetryWait();
            streamBytes_ += static_cast<uint32_t>(body.size()); // 网络接收块远小于 UINT32_MAX。
            ++streamBlocks_;
            if (onPayload != nullptr) {
                onPayload(ctx, body);
            }
        }
    }
}

std::span<const uint8_t> NtripClient::receive(std::span<const uint8_t> bytes,
                                              uint32_t nowMs) noexcept
{
    std::span<const uint8_t> payload{};
    receive(
        bytes, nowMs,
        [](void *ctx, std::span<const uint8_t> body) noexcept {
            *static_cast<std::span<const uint8_t> *>(ctx) = body;
        },
        &payload);
    return !chunked_ && state_ == NtripState::kStreaming ? payload : std::span<const uint8_t>{};
}

namespace {
constexpr int32_t kGgaMaxAgeMs = 5000;
}

void NtripClient::pollRetry(uint32_t nowMs, bool valid) noexcept
{
    if (remainingMs(nowMs) == 0U) {
        backingOff_ = false;
    }
    if (valid && ggaAvailable_ &&
        static_cast<int32_t>(nowMs - lastGgaAvailableMs_) <= kGgaMaxAgeMs) {
        waitingFix_ = false;
        if (!table_ && (state_ == NtripState::kRequesting || state_ == NtripState::kStreaming)) {
            hadFix_ = true;
        }
    }
}

bool NtripClient::expire(uint32_t nowMs) noexcept
{
    if (((state_ == NtripState::kRequesting) || (state_ == NtripState::kStreaming) ||
         (state_ == NtripState::kFetchingTable)) &&
        // lastDataMs_ 可能来自回调里较新的 rtos::nowMs()，比本轮 tick 的 nowMs 晚几 ms；无符号相减会
        // 回绕成巨大值而立即超时（HIL 2026-11-28：requesting/streaming 1 s 内反复 timeout）。按有符号差比较。
        (static_cast<int32_t>(nowMs - lastDataMs_) >= static_cast<int32_t>(kNtripSilenceMs))) {
        if (state_ == NtripState::kStreaming && !hadPayload_) {
            if (!hadFix_) {
                waitingFix_ = true;
            } else {
                constexpr uint32_t kMaxDelayMs = 300000U;
                constexpr uint32_t kMaxShift = 4U;
                const auto shift = silentCount_ < kMaxShift ? silentCount_ : kMaxShift;
                const auto delay = 30000U << shift;
                retryAt_ = nowMs + (delay < kMaxDelayMs ? delay : kMaxDelayMs);
                backingOff_ = true;
                if (silentCount_ != UINT32_MAX) {
                    ++silentCount_;
                }
            }
        }
        fail(NtripError::kTimeout);
        return true;
    }
    return false;
}

bool NtripClient::ggaDue(uint32_t nowMs, uint8_t intervalS, bool allowed) const noexcept
{

    constexpr uint32_t kMsPerSecond = 1000U;
    if ((state_ != NtripState::kStreaming) || !allowed || (intervalS == 0U) || !ggaAvailable_) {
        return false;
    }
    if (static_cast<int32_t>(nowMs - lastGgaAvailableMs_) > kGgaMaxAgeMs) {
        return false;
    }
    return (nowMs - lastGgaMs_) >= (static_cast<uint32_t>(intervalS) * kMsPerSecond);
}

const char *ntripStateName(NtripState state) noexcept
{
    switch (state) {
    case NtripState::kIdle:
        return "idle";
    case NtripState::kConnecting:
        return "connecting";
    case NtripState::kRequesting:
        return "requesting";
    case NtripState::kStreaming:
        return "streaming";
    case NtripState::kFetchingTable:
        return "table";
    case NtripState::kError:
    default:
        return "error";
    }
}

const char *ntripErrorName(NtripError error) noexcept
{
    switch (error) {
    case NtripError::kNone:
        return "--";
    case NtripError::kLink:
        return "link";
    case NtripError::kTimeout:
        return "timeout";
    case NtripError::kAuth:
        return "auth";
    case NtripError::kNotFound:
        return "not found";
    case NtripError::kTlsCa:
        return "tls_ca_unavailable";
    case NtripError::kTlsSetup:
        return "tls_setup";
    case NtripError::kTlsHandshake:
        return "tls_handshake";
    case NtripError::kResponse:
    default:
        return "response";
    }
}

} // namespace cellular
