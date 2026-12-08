// MQTT 线路值、终态缓存与围栏存储任务交接。
// 请求及编码由 kNet 独占；Exchange 通过 release/acquire 移交，无堆分配。
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "web_proto/JsonParser.hpp"
#include "modules/net/MqttCa.hpp"
#include "modules/net/MqttFence.hpp"

namespace web {
class JsonWriter;
}

namespace app::mqtt {

inline constexpr uint16_t kTlsPort = 8883U;
inline constexpr uint16_t kDefaultIntervalS = 5U;
inline constexpr uint16_t kMaxIntervalS = 3600U;
inline constexpr size_t kIdentityBytes = 16U;

using Identity = std::array<char, kIdentityBytes>;

struct Config {
    std::array<char, 64U> host{};
    std::array<char, 64U> pass{};
    Identity clientId{};
    Identity user{};
    uint16_t port = kTlsPort;
    uint16_t interval = kDefaultIntervalS;
    bool tls = true;
    bool enable = false;
    bool caCustom = false;
    bool tb = false;

    /** @brief 比较完整配置。 @param other: 待比较的配置。 @retval 所有字段均相等。 @note 纯函数，线程/ISR 安全。 */
    bool operator==(const Config &other) const noexcept = default;
};

/** @brief 解析 CONNECT 身份。 @param value: NUL 结尾的配置。 @param sn: NUL 结尾的设备 SN。 @retval 借用的有效身份。 @note 纯函数，线程/ISR 安全。 */
[[nodiscard]] constexpr const char *identityOrSn(const Identity &value, const char *sn) noexcept
{
    return value.front() == '\0' ? sn : value.data();
}

enum class State : uint8_t { kIdle, kConnecting, kOnline, kBackoff, kClosing };

enum class Action : uint8_t {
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
    kSsl,
    kPdp,
    kVersion,
    kSession,
    kRecvMode,
    kDataFormat,
    kEditTimeout,
    kWill,
    kOpen,
    kConnect,
    kSubscribe,
    kOnline,
    kBoot,
    kNet,
    kEvent,
    kRun,
    kReceive,
    kResponse,
    kTelemetry,
    kOffline,
    kDisconnect,
    kClose,
    kConfig,
    kLinkLost,
    kCount,
};

enum class ErrorSource : uint8_t { kLocal, kAt, kResult, kConnAck };

struct Status {
    State state = State::kIdle;
    Action lastStep = Action::kIdle;
    ErrorSource lastErrorSource = ErrorSource::kLocal;
    uint8_t fails = 0U; // 退避计数，饱和于现有退避档位上限。
    int32_t lastError = 0;
    uint32_t lastErrorAt = 0U;
    uint32_t backoffRemainingMs = 0U;
    uint32_t connects = 0U;
    uint32_t pubOk = 0U;
    uint32_t pubFail = 0U;
    uint32_t rxMsgs = 0U;
    uint32_t rxDropped = 0U;
    uint32_t lastPubMs = 0U;
};

/** @brief 获取失败步骤短名。 @param step: 操作。 @retval 静态文本。 @note 线程安全。 */
[[nodiscard]] const char *stepName(Action step) noexcept;

/** @brief 按步骤和来源解释原始错误码。 @param status: 诊断快照。 @retval 静态文本。 @note 线程安全。 */
[[nodiscard]] const char *errorText(const Status &status) noexcept;

inline constexpr int32_t kCaMismatch = -103;
inline constexpr int32_t kNoCa = -104;
inline constexpr int32_t kCaBusy = -105;
inline constexpr int32_t kCaStorage = -106;

/** Nav 0x33 v2 的状态与失败原因码（docs/protocol/phone_protocol.md），不透传模组原始码。 */
struct PhoneStatus {
    uint8_t state = 0U; // 0 关闭，1 等待 4G，2 连接中，3 在线，4 退避，5 断开中
    uint8_t error = 0U; // 0 无，1 4G 数据，2 建链/TLS，3 认证，4 拒绝，5 其他
};

/** @brief 把诊断快照折算为 Nav 状态码。 @param status: 诊断快照。 @param enabled: mqtt.enable。
 * @retval 状态与原因码；关闭或在线时原因为 0。 @note 纯函数，线程安全。 */
[[nodiscard]] inline constexpr PhoneStatus phoneStatus(const Status &status, bool enabled) noexcept
{
    constexpr uint8_t kStateOff = 0U;
    constexpr uint8_t kStateWaitNet = 1U;
    constexpr uint8_t kStateConnecting = 2U;
    constexpr uint8_t kStateOnline = 3U;
    constexpr uint8_t kStateBackoff = 4U;
    constexpr uint8_t kStateClosing = 5U;
    constexpr uint8_t kErrNone = 0U;
    constexpr uint8_t kErrNet = 1U;
    constexpr uint8_t kErrLinkOrTls = 2U;
    constexpr uint8_t kErrAuth = 3U;
    constexpr uint8_t kErrRejected = 4U;
    constexpr uint8_t kErrOther = 5U;
    constexpr int32_t kConnAckBadUser = 4;
    constexpr int32_t kConnAckNotAuth = 5;
    constexpr int32_t kOpenPdpFailed = 3;

    if (!enabled) {
        return {};
    }
    PhoneStatus out{};
    switch (status.state) {
    case State::kIdle:
        // 已开启但会话未启动：kNet 只在 4G 配置就绪后才驱动 MQTT。
        out.state = kStateWaitNet;
        break;
    case State::kConnecting:
        out.state = kStateConnecting;
        break;
    case State::kOnline:
        return {.state = kStateOnline, .error = kErrNone};
    case State::kBackoff:
        out.state = kStateBackoff;
        break;
    case State::kClosing:
        out.state = kStateClosing;
        break;
    default:
        out.state = kStateOff;
        break;
    }
    if (status.lastStep == Action::kIdle) {
        return out; // 上线时清零，与控制台 last_error=0 同义。
    }
    const auto step = status.lastStep;
    const auto code = status.lastError;
    const bool localCaError =
        status.lastErrorSource == ErrorSource::kLocal &&
        (code == kCaMismatch || code == kNoCa || code == kCaBusy || code == kCaStorage);
    if (status.lastErrorSource == ErrorSource::kConnAck) {
        out.error = (code == kConnAckBadUser || code == kConnAckNotAuth) ? kErrAuth : kErrRejected;
    } else if (step == Action::kOpen && status.lastErrorSource == ErrorSource::kResult &&
               code == kOpenPdpFailed) {
        out.error = kErrNet; // QMTOPEN 3：PDP 激活失败。
    } else if (localCaError || (step >= Action::kCaList && step <= Action::kOpen)) {
        out.error = kErrLinkOrTls; // CA 上传、SSL 配置与 QMTOPEN 阶段。
    } else {
        out.error = kErrOther;
    }
    return out;
}

struct Warning {
    uint32_t receivedMs = 0U;
    float precision = 0.0F;
    uint8_t value = 0U;
    bool present = false;
};

/** @brief 解码旧版 warning。 @param json: 线路 JSON。 @param now: 接收时刻。 @param out: 成功后更新的快照。 @retval 已解码。 @note 纯函数。 */
[[nodiscard]] bool decodeWarning(std::string_view json, uint32_t now, Warning &out) noexcept;

/** @brief 解码旧版 warning（调用方提供 token 暂存）。 @param json: 线路 JSON。 @param now: 接收时刻。 @param out: 成功后更新的快照。 @param tokens: 解析用 token 暂存，容量不足按失败处理。 @param tb: 接受顶层共享属性。 @retval 已解码。 @note 纯函数；不占调用栈上的 token 数组。 */
[[nodiscard]] bool decodeWarning(std::string_view json, uint32_t now, Warning &out,
                                 std::span<web::JsonToken> tokens, bool tb = false) noexcept;

/** @brief 解码 TB 规则链的 RPC genAlarm（{"method":"genAlarm","params":{"warning":"1"}}）。 @param json: RPC JSON。 @param now: 接收时刻。 @param out: 成功后更新的快照。 @param tokens: 解析用 token 暂存。 @retval 已解码；warning_precision 可选。 @note 纯函数。 */
[[nodiscard]] bool decodeGenAlarm(std::string_view json, uint32_t now, Warning &out,
                                  std::span<web::JsonToken> tokens) noexcept;

/** @brief 编码兼容遥测。 @param w: 编码暂存。 @param out: 输出。 @param sn: SN。 @param gga: 门控后 NMEA。 @param device: 状态及版本。 @retval 输出视图。 @note 纯函数。 */
[[nodiscard]] std::string_view telemetry(web::JsonWriter &w, std::span<char> out,
                                         std::string_view sn, std::string_view gga,
                                         DeviceState device) noexcept;

/** @brief 编码 S0 事件。 @param w: 编码暂存。 @param out: 输出。 @param value: 事件。 @param fw: 固件版本。 @retval 输出视图。 @note 单所有者。 */
[[nodiscard]] std::string_view event(web::JsonWriter &w, std::span<char> out, const Event &value,
                                     std::string_view fw) noexcept;

enum class Dispatch : uint8_t { kDrop, kPending, kReply };

class Requests final {
public:
    /** @brief 处理请求或重放终态。 @param json: 原始请求。 @param rx: 借出的 RX 工作区；TB 借出连续的 RX 与 TX，输入在其前缀。 @param port: kLink 交接。 @param device: 状态快照。 @param received: 接收毫秒。 @param oversized: 包超限。 @param caPort: 证书端口。 @param secure: 收包会话已完成 TLS 验证。 @param rid: ThingsBoard RPC 编号，缺省为旧版请求。 @return 调度结果。 @note 仅 kNet。 */
    [[nodiscard]] Dispatch handle(std::string_view json, std::span<char> rx, FencePort port,
                                  DeviceState device, uint32_t received, bool oversized,
                                  CaPort caPort = {}, bool secure = false,
                                  std::optional<uint32_t> rid = {}) noexcept;

    /** @brief 查询并记录完成的存储请求。 @retval 已有新终态。 @note 仅 kNet；完成前保持 RX 不变。 */
    [[nodiscard]] bool complete() noexcept;
    /** @brief 查询新完成的 CA 请求。 @return 仅当本次 complete 完成 CA 写入时返回命令。 */
    [[nodiscard]] std::optional<CaCommand> caWrite() const noexcept;
    /** @brief 借用 CA 交换区提交或回滚。 @return 空闲的 CA 交换区。 @note 仅在试连结算期间调用，期间不会处理新请求。 */
    [[nodiscard]] CaWork &settlement() noexcept
    {
        return caWork_;
    }
    /** @brief 序列号切换时失效所有缓存。 @note 仅 kNet，交换区空闲时调用。 */
    void clear() noexcept;
    /** @brief 判断存储是否仍借用 RX。 @retval 请求在途。 @note 仅 kNet。 */
    [[nodiscard]] bool pending() const noexcept
    {
        return pending_;
    }
    /** @brief 借用解析用 token。 @retval token 缓冲。 @note 仅 kNet。 */
    [[nodiscard]] std::span<web::JsonToken> scratchTokens() noexcept
    {
        return std::span{tokens_}.first<kTokenCapacity>();
    }
    /** @brief 编码最近 handle 或 complete 选中的应答。 @param w: 编码暂存。 @param tx: 发送缓冲。 @param rx: 编码暂存。 @param fw: 不变的固件版本。 @retval 完整应答。 @note 仅 kNet。 */
    [[nodiscard]] std::string_view response(web::JsonWriter &w, std::span<char> tx,
                                            std::span<char> rx, std::string_view fw) noexcept;

private:
    struct Entry {
        union {
            Reply reply{};
            ca::Info ca;
        };
        uint32_t id{};
        bool valid{};
        Op caOp{Op::kUnknown};
        ca::Target caTarget{};
        bool caFinal{};
    };
    static constexpr size_t kTokenCapacity = 32U;
    static constexpr size_t kCacheEntries = 8U;
    static_assert(sizeof(std::array<Entry, kCacheEntries>) <= 960U);

    /** @brief 选择缓存应答或准备重读缓存页。 @param id: S0 请求编号。 @retval 已可直接应答。 @note 仅 kNet，交换区已初始化。 */
    [[nodiscard]] bool selectCached(uint32_t id) noexcept;

    /** @brief 将当前交换结果加入完成顺序缓存。 @note 仅 kNet，交换区已归还。 */
    void remember() noexcept;

    /** @brief 构造已完成的 CA 应答。 @note kNet，证书作业已交还。 */
    void finishCaReply() noexcept;

    // TB 外层对象和 method 共占两个额外 token。
    std::array<web::JsonToken, kTokenCapacity + 2U> tokens_{};
    uint32_t rpcErrorId_{};
    uint8_t rpcError_{};
    std::array<Entry, kCacheEntries> cache_{};
    std::array<char, kPageBytes> page_{};
    Exchange exchange_{};
    CaWork caWork_{};
    uint32_t pageId_{};
    uint8_t next_{};
    uint8_t selected_{};
    bool havePage_{};
    bool pending_{};
    bool caPending_{};
    bool caCompleted_{};
};

} // namespace app::mqtt
