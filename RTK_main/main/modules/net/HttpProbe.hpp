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
    std::array<char, kHashPrefixChars + 1U> caHashPrefix{};
    std::array<char, kPreviewBytes + 1U> bodyPreview{};
};

class Probe final {
public:
    /** @brief 绑定 CA 来源。 @param source: 借用来源与元数据。
     * @note 仅 kNet；空闲时立即生效，探测在途时暂存并在下次 start() 生效。 */
    void bindCa(const CaSource &source) noexcept;

    /** @brief 启动一次探测。 @param url: 以 https:// 开头的地址，函数内复制。
     * @param nowMs: 单调毫秒。 @param ready: 蜂窝数据链路是否可用。 @param readBody: 成功后是否读取响应体摘要。
     * @retval 0 已启动；负数为 kBadUrl/kBusy/kNotReady/kNoCa/kCaExpired。
     * @note 仅 kNet；失败时除 kBusy 外会记录为 kFailed 终态，kBusy 不覆盖在途探测。 */
    [[nodiscard]] int32_t start(std::string_view url, uint32_t nowMs, bool ready,
                                bool readBody) noexcept;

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
    /** 紧凑的已绑定 CA，hex 为摘要前 16 位十六进制。 */
    struct Bound {
        CaSource::Acquire acquire{};
        CaSource::Release release{};
        uint32_t revision{};
        uint16_t size{};
        ca::State state{};
        std::array<char, kHashPrefixChars + 1U> hex{};
    };

    static void onLine(void *ctx, std::string_view line) noexcept;
    static void onDone(void *ctx, const cellular::AtResponse &rsp) noexcept;

    void handleDone(uint32_t nowMs) noexcept;
    void settle(cellular::AtEngine &at, uint32_t nowMs, bool ready) noexcept;
    void fail(Step step, int32_t error) noexcept;
    void finish(State state, uint32_t nowMs) noexcept;
    void releaseCa() noexcept;
    void advance(Step next) noexcept;
    void issue(cellular::AtEngine &at, uint32_t nowMs) noexcept;
    void submit(cellular::AtEngine &at, uint32_t nowMs, std::string_view text,
                std::span<const uint8_t> payload, uint32_t timeoutMs) noexcept;
    void issueUpload(cellular::AtEngine &at, uint32_t nowMs) noexcept;
    void pollWait(uint32_t nowMs) noexcept;
    void captureBody(std::string_view line) noexcept;

    Bound ca_{};
    Bound pending_{};
    std::array<char, kMaxUrlBytes + 1U> url_{};
    std::array<char, kPreviewBytes + 1U> preview_{};
    uint32_t startMs_{};
    uint32_t elapsedMs_{};
    uint32_t timerMs_{};
    uint32_t busySinceMs_{};
    uint32_t httpCode_{};
    uint32_t contentLen_{};
    int32_t error_{};
    int32_t atCode_{};
    int32_t urcErr_{};
    int32_t listSize_{};
    uint16_t checksum_{};
    uint8_t urlLen_{};
    uint8_t previewLen_{};
    State state_{};
    Step step_{};
    Step failStep_{};
    cellular::AtResult atResult_{};
    bool readBody_{};
    bool hasPending_{};
    bool atBusy_{};
    bool atDone_{};
    bool borrowed_{};
    bool failing_{};
    bool reachedHttp_{};
    bool waiting_{};
    bool urcSeen_{};
    bool busyWaiting_{};
    bool uploadOk_{};
    bool readStarted_{};
};

static_assert(sizeof(Probe) <= 416U, "HttpProbe 嵌入 NetBlock，静态 RAM 预算 416 B");

} // namespace app::http
