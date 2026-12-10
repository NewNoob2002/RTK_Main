// EC600U 4G HTTPS 证书验证探测状态机（CA4，ADR-0021 AtEngine 之上）：纯 C++20，零堆分配，无 IDF 头。
// 仅 kNet 单线程调用（poll/onUrc/start/abort/status 均不可并发）；回调由 AtEngine 在同一线程触发。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "cellular/AtEngine.hpp"
#include "modules/ca/CaStore.hpp"

namespace app::http {

/** 探测的运行状态。 */
enum class State : uint8_t { kIdle, kRunning, kOk, kFailed };

/** 探测步骤，顺序即执行顺序；kStop 为失败后的清理步骤，kDone 为终态。 */
enum class Step : uint8_t {
    kIdle,
    kCaList,
    kCaDelete,
    kCaUpload,
    kTlsVersion,
    kTlsSecurity,
    kTlsCa,
    kTlsTime,
    kTlsCheck,
    kTlsSni,
    kTlsSessionCache,
    kHttpPdp,
    kHttpSsl,
    kHttpHeader,
    kUrl,
    kGet,
    kRead,
    kStop,
    kDone,
};

/** 本地错误码（负数，避免与模块返回的正数错误码混淆）；正数为 CME ERROR 或 QHTTP 结果码。 */
inline constexpr int32_t kOk = 0;
inline constexpr int32_t kBadUrl = -1;
inline constexpr int32_t kBusy = -2;
inline constexpr int32_t kNotReady = -3;
inline constexpr int32_t kNoCa = -4;
inline constexpr int32_t kCaExpired = -5;
inline constexpr int32_t kCaBusy = -6;
inline constexpr int32_t kCaMismatch = -7;
inline constexpr int32_t kAborted = -8;
inline constexpr int32_t kAtFailed = -9;
inline constexpr int32_t kAtTimeout = -10;
inline constexpr int32_t kResultTimeout = -11;
inline constexpr int32_t kCaStorage = -12;
inline constexpr int32_t kBadResponse = -13;
inline constexpr int32_t kLinkLost = -14;

inline constexpr size_t kMaxUrlBytes = 192U;
inline constexpr size_t kPreviewBytes = 64U;
inline constexpr size_t kHashPrefixChars = 16U;

/** CA 借用来源；acquire/release 配对，release 之前 PEM 视图有效。 */
struct CaSource {
    using Acquire = ca::Result (*)(uint32_t, std::span<const uint8_t> &) noexcept;
    using Release = void (*)() noexcept;
    Acquire acquire{};
    Release release{};
    uint32_t revision{};
    ca::Hash hash{};
    uint16_t size{};
    ca::State state{};
};

/** 对外状态快照。 */
struct Status {
    State state{};
    Step step{};
    int32_t error{};
    uint32_t httpCode{};
    uint32_t contentLen{};
    uint32_t elapsedMs{};
    ca::State caState{};
    bool tls{true};
    bool useCa{true};
    std::array<char, kHashPrefixChars + 1U> caHashPrefix{};
    std::array<char, kPreviewBytes + 1U> bodyPreview{};
};

inline constexpr uint8_t kPhoneTlsIdle = 0U;
inline constexpr uint8_t kPhoneTlsHandshaking = 1U;
inline constexpr uint8_t kPhoneTlsConnected = 2U;
inline constexpr uint8_t kPhoneTlsFailed = 3U;

inline constexpr uint8_t kPhoneConnIdle = 0U;
inline constexpr uint8_t kPhoneConnWaitNet = 1U;
inline constexpr uint8_t kPhoneConnRunning = 2U;
inline constexpr uint8_t kPhoneConnOk = 3U;
inline constexpr uint8_t kPhoneConnFailed = 4U;
inline constexpr uint8_t kPhoneConnClosing = 5U;

inline constexpr uint8_t kPhoneErrNone = 0U;
inline constexpr uint8_t kPhoneErrNet = 1U;
inline constexpr uint8_t kPhoneErrLinkOrTls = 2U;
inline constexpr uint8_t kPhoneErrAuth = 3U;
inline constexpr uint8_t kPhoneErrRejected = 4U;
inline constexpr uint8_t kPhoneErrOther = 5U;
inline constexpr uint8_t kPhoneErrBadConfig = 6U;
inline constexpr uint8_t kPhoneErrNoCa = 7U;
inline constexpr uint8_t kPhoneErrTimeout = 8U;
inline constexpr uint8_t kPhoneErrServer = 9U;
inline constexpr uint8_t kPhoneErrBusyOrAborted = 10U;

/** Nav 0x32 v1 的 TLS/连接状态与错误码（docs/protocol/phone_protocol.md），不透传模组原始码。 */
struct PhoneStatus {
    uint8_t tlsState = kPhoneTlsIdle;
    uint8_t connState = kPhoneConnIdle;
    uint8_t connError = kPhoneErrNone;
    uint16_t httpCode = 0U;
};

namespace phone_detail {
inline constexpr uint32_t kMaxHttpCode = 65535U;
inline constexpr uint16_t kHttpBadRequest = 400U;
inline constexpr uint16_t kHttpUnauthorized = 401U;
inline constexpr uint16_t kHttpForbidden = 403U;
inline constexpr uint16_t kHttpServerError = 500U;
// EC600U QHTTP 模组错误码（Quectel HTTP(S) AT 手册）。
inline constexpr int32_t kModTimeout = 702;
inline constexpr int32_t kModBusy = 703;
inline constexpr int32_t kModUrlError = 711;
inline constexpr int32_t kModDnsError = 714;
inline constexpr int32_t kModConnectError = 716;
inline constexpr int32_t kModSocketClosed = 719;
inline constexpr int32_t kModReadTimeout = 722;
inline constexpr int32_t kModRespTimeout = 728;

/** @brief 运行中探测的连接/TLS 状态。 @param status: 快照。 @param httpCode: 已夹紧的 HTTP 码。
 * @param[in,out] out: 输出。 @note 纯函数。 */
inline constexpr void runningStatus(const Status &status, uint16_t httpCode,
                                    PhoneStatus &out) noexcept
{
    out.connState = status.step == Step::kStop ? kPhoneConnClosing : kPhoneConnRunning;
    if (!status.tls) {
        return;
    }
    if (status.step == Step::kRead || httpCode != 0U) {
        out.tlsState = kPhoneTlsConnected;
    } else if (status.step != Step::kStop) {
        out.tlsState = kPhoneTlsHandshaking;
    }
}

/** @brief 已完成探测按 HTTP 码分类。 @param httpCode: 已夹紧的 HTTP 码。 @param[in,out] out: 输出。 @note 纯函数。 */
inline constexpr void okStatus(uint16_t httpCode, PhoneStatus &out) noexcept
{
    out.connState = kPhoneConnFailed;
    if (httpCode == kHttpUnauthorized || httpCode == kHttpForbidden) {
        out.connError = kPhoneErrAuth;
    } else if (httpCode >= kHttpBadRequest && httpCode < kHttpServerError) {
        out.connError = kPhoneErrRejected;
    } else if (httpCode >= kHttpServerError) {
        out.connError = kPhoneErrServer;
    } else {
        out.connState = kPhoneConnOk;
        out.connError = kPhoneErrNone;
    }
}

/** @brief 链路/TLS 类失败判定。 @param status: 快照。 @param err: 错误码。 @retval 属于链路或 TLS 失败。 @note 纯函数。 */
[[nodiscard]] inline constexpr bool linkOrTlsError(const Status &status, int32_t err) noexcept
{
    return err == kCaMismatch || err == kCaBusy || err == kCaStorage || err == kModDnsError ||
           err == kModConnectError || err == kModSocketClosed ||
           (status.step >= Step::kCaList && status.step <= Step::kTlsSessionCache) ||
           status.step == Step::kHttpSsl || (status.tls && status.step == Step::kGet && err > 0);
}

/** @brief 失败探测的 0x32 错误码。 @param status: 快照。 @retval 错误码。 @note 纯函数。 */
[[nodiscard]] inline constexpr uint8_t failedError(const Status &status) noexcept
{
    const int32_t err = status.error;
    if (err == kBadUrl) {
        return kPhoneErrBadConfig;
    }
    if (err == kNoCa || err == kCaExpired) {
        return kPhoneErrNoCa;
    }
    if (err == kNotReady || err == kLinkLost) {
        return kPhoneErrNet;
    }
    if (err == kBusy || err == kModBusy || err == kAborted) {
        return kPhoneErrBusyOrAborted;
    }
    if (err == kAtTimeout || err == kResultTimeout || err == kModTimeout ||
        err == kModReadTimeout || err == kModRespTimeout) {
        return kPhoneErrTimeout;
    }
    if (err == kModUrlError) {
        return kPhoneErrRejected;
    }
    return linkOrTlsError(status, err) ? kPhoneErrLinkOrTls : kPhoneErrOther;
}
} // namespace phone_detail

/** @brief 把 HTTP(S) 探测快照折算为 Nav 0x32 v1 状态与错误码。
 * @param status: 探测状态快照。
 * @param netEnabled: 4G 开关是否启用。
 * @param netReady: 4G PDP 数据会话是否就绪。
 * @retval TLS 状态、连接状态、错误码及 HTTP 状态码。
 * @note 纯函数，线程/ISR 安全。 */
[[nodiscard]] inline constexpr PhoneStatus phoneStatus(const Status &status, bool netEnabled,
                                                       bool netReady) noexcept
{
    using phone_detail::kMaxHttpCode;
    const auto clamped = status.httpCode <= kMaxHttpCode ? status.httpCode : kMaxHttpCode;
    // 已夹紧到 kMaxHttpCode（uint16_t 范围内），窄化安全。
    const auto httpCode = static_cast<uint16_t>(clamped);
    PhoneStatus out{};
    out.httpCode = httpCode;

    switch (status.state) {
    case State::kIdle:
        out.connState = (netEnabled && !netReady) ? kPhoneConnWaitNet : kPhoneConnIdle;
        return out;
    case State::kRunning:
        phone_detail::runningStatus(status, httpCode, out);
        return out;
    case State::kOk:
        out.tlsState = status.tls ? kPhoneTlsConnected : kPhoneTlsIdle;
        phone_detail::okStatus(httpCode, out);
        return out;
    case State::kFailed:
        break;
    default:
        return out;
    }

    out.connState = status.error == kNotReady ? kPhoneConnWaitNet : kPhoneConnFailed;
    out.connError = phone_detail::failedError(status);
    if (status.tls) {
        if (httpCode != 0U) {
            out.tlsState = kPhoneTlsConnected;
        } else if (out.connError == kPhoneErrNoCa || out.connError == kPhoneErrLinkOrTls) {
            out.tlsState = kPhoneTlsFailed;
        }
    }
    return out;
}

class Probe final {
public:
    /** 暂存区大小（B）：探测的瞬态状态与 URL/预览借用外部缓冲，不占 NetBlock 静态预算。 */
    static constexpr size_t kScratchBytes = 256U;

    /** @brief 绑定暂存区。 @param mem: 至少 kScratchBytes、按 4 字节对齐的可写内存。
     * @retval 绑定成功。 @note 仅 kNet 启动期调用一次；探测持有期间（holdsScratch()）调用方不得使用该内存。 */
    [[nodiscard]] bool bindScratch(std::span<uint8_t> mem) noexcept;

    /** @brief 暂存区是否被探测占用。 @retval 占用中。
     * @note start() 成功后保持占用（含终态，便于读取预览），直到 releaseScratch()。 */
    [[nodiscard]] bool holdsScratch() const noexcept
    {
        return (flags_ & kFlagHeld) != 0U;
    }

    /** @brief 归还暂存区。 @note 仅 kNet；探测在途时忽略。归还后快照不再带响应体预览。 */
    void releaseScratch() noexcept;

    /** @brief 绑定 CA 来源。 @param source: 借用来源与元数据。
     * @retval 已绑定。 @note 仅 kNet；探测在途时拒绝（返回 false），由调用方空闲后重试。 */
    [[nodiscard]] bool bindCa(const CaSource &source) noexcept;

    /** @brief 已绑定 CA 的版本。 @retval 版本号，未绑定为 0。 */
    [[nodiscard]] uint32_t caRevision() const noexcept
    {
        return ca_.revision;
    }

    /** @brief 已绑定 CA 的状态。 @retval 状态，未绑定为 kNone。 */
    [[nodiscard]] ca::State caState() const noexcept
    {
        return ca_.state;
    }

    /** @brief 启动一次探测。 @param url: 以 https://（tls=true）或 http://（tls=false）开头的地址，函数内复制。
     * @param nowMs: 单调毫秒。 @param ready: 蜂窝数据链路是否可用。 @param readBody: 成功后是否读取响应体摘要。
     * @param tls: true 启用 TLS 1.2（HTTPS），false 使用明文 HTTP。
     * @param useCa: tls=true 时是否校验 ca/http 自定义 CA（false 时以 seclevel=0 建链）。
     * @retval 0 已启动；负数为 kBadUrl/kBusy/kNotReady/kNoCa/kCaExpired。
     * @note 仅 kNet；未绑定暂存区返回 kNotReady；失败时除 kBusy 外会记录为 kFailed 终态，kBusy 不覆盖在途探测。 */
    [[nodiscard]] int32_t start(std::string_view url, uint32_t nowMs, bool ready, bool readBody,
                                bool tls = true, bool useCa = true) noexcept;

    /** @brief 中止在途探测。 @param nowMs: 单调毫秒。
     * @note 仅 kNet；立即归还已借用的 CA（若无在途 AT），清理步骤由后续 poll 完成。 */
    void abort(uint32_t nowMs) noexcept;

    /** @brief 推进状态机。 @param at: AT 引擎。 @param nowMs: 单调毫秒。 @param ready: 链路是否可用。
     * @note 仅 kNet，非阻塞；AT 忙时只等待，不排队。 */
    void poll(cellular::AtEngine &at, uint32_t nowMs, bool ready) noexcept;

    /** @brief 处理异步 URC。 @param line: 整行。 @param nowMs: 单调毫秒。
     * @retval 该行属于探测。 @note 仅 kNet，由 AtEngine URC 回调转发。 */
    bool onUrc(std::string_view line, uint32_t nowMs) noexcept;

    /** @brief 是否在途。 @retval 运行中（含失败清理阶段）。 */
    [[nodiscard]] bool active() const noexcept
    {
        return state_ == State::kRunning;
    }

    /** @brief 读取状态快照。 @param nowMs: 单调毫秒，运行中用于计算耗时。 @retval 快照。 */
    [[nodiscard]] Status status(uint32_t nowMs) const noexcept;

    /** @brief 需合并进 AtEngine URC 前缀表的前缀。 @retval 两个前缀。 */
    [[nodiscard]] static std::span<const std::string_view> prefixes() noexcept;
    /** @brief 步骤名。 @param step: 步骤。 @retval 静态短名。 */
    [[nodiscard]] static const char *stepName(Step step) noexcept;
    /** @brief 错误名。 @param code: 本地或模块错误码。 @retval 静态短名。 */
    [[nodiscard]] static const char *errorName(int32_t code) noexcept;

private:
    /** 紧凑的已绑定 CA，hash 为摘要前 8 字节（十六进制 16 位由 hexPrefix() 展开）。 */
    struct Bound {
        CaSource::Acquire acquire{};
        CaSource::Release release{};
        uint32_t revision{};
        uint16_t size{};
        ca::State state{};
        std::array<uint8_t, kHashPrefixChars / 2U> hash{};
    };

    /** 在途探测的瞬态状态，放在借用的暂存区；buf 先存 URL，URL 发出后复用为响应体预览。 */
    struct Work {
        uint32_t startMs{};
        uint32_t timerMs{};
        uint32_t busySinceMs{};
        int32_t atCode{};
        int32_t urcErr{};
        int32_t listSize{};
        uint16_t checksum{};
        uint8_t urlLen{};
        uint8_t previewLen{};
        cellular::AtResult atResult{};
        bool readBody{};
        bool tls{};
        bool useCa{};
        bool atBusy{};
        bool atDone{};
        bool borrowed{};
        bool failing{};
        bool reachedHttp{};
        bool waiting{};
        bool urcSeen{};
        bool busyWaiting{};
        bool uploadOk{};
        bool previewOn{}; ///< buf 已转作响应体预览
        std::array<char, kMaxUrlBytes + 1U> buf{};
    };
    static_assert(sizeof(Work) <= kScratchBytes, "Work 须放进暂存区");

    static void onLine(void *ctx, std::string_view line) noexcept;
    static void onRaw(void *ctx, std::span<const uint8_t> chunk) noexcept;
    static void onDone(void *ctx, const cellular::AtResponse &rsp) noexcept;

    /** @brief 处理 AT 失败或容错超时。 @retval true 已因失败结束。 @note 仅 poll()。 */
    [[nodiscard]] bool handleAtError() noexcept;
    void handleDone(uint32_t nowMs) noexcept;
    void settle(cellular::AtEngine &at, uint32_t nowMs, bool ready) noexcept;
    void fail(Step step, int32_t error) noexcept;
    void finish(State state, uint32_t nowMs) noexcept;
    void releaseCa() noexcept;
    void advance(Step next) noexcept;
    void issue(cellular::AtEngine &at, uint32_t nowMs) noexcept;
    void submit(cellular::AtEngine &at, uint32_t nowMs, std::string_view text,
                std::span<const uint8_t> payload, uint32_t timeoutMs,
                size_t rawBytes = 0U) noexcept;
    void issueUpload(cellular::AtEngine &at, uint32_t nowMs) noexcept;
    void pollWait(uint32_t nowMs) noexcept;
    void captureRaw(std::span<const uint8_t> chunk) noexcept;

    static constexpr uint8_t kFlagHeld = 1U << 0U;
    static constexpr uint8_t kFlagTls = 1U << 1U;
    static constexpr uint8_t kFlagUseCa = 1U << 2U;

    Bound ca_{};
    Work *work_{}; ///< 指向借用的暂存区；仅 held 标志为真时内容有效
    uint32_t elapsedMs_{};
    uint32_t httpCode_{};
    uint32_t contentLen_{};
    int32_t error_{};
    State state_{};
    Step step_{};
    Step failStep_{};
    uint8_t flags_{kFlagTls | kFlagUseCa};
};

static_assert(sizeof(Probe) <= 64U,
              "HttpProbe 嵌入 NetBlock，常驻状态预算 64 B（瞬态借用 NetModule 暂存区）");

} // namespace app::http
