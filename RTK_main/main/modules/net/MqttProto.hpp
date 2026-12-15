// MQTT 线路值、终态缓存与围栏存储任务交接。
// 请求及编码由 kNet 独占；Exchange 通过 release/acquire 移交，无堆分配。
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "web_proto/JsonParser.hpp"
#include "modules/net/MqttCa.hpp"
#include "modules/net/MqttCfg.hpp"
#include "modules/net/MqttFence.hpp"

namespace web {
class JsonWriter;
}

namespace app::mqtt {

inline constexpr uint16_t kTlsPort = 8883U;
inline constexpr uint16_t kDefaultIntervalS = 5U;
inline constexpr uint16_t kMaxIntervalS = 3600U;
inline constexpr size_t kIdentityBytes = 64U;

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
    kKeepAlive,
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

inline constexpr int32_t kBadConfig = -102;
inline constexpr int32_t kCaMismatch = -103;
inline constexpr int32_t kNoCa = -104;
inline constexpr int32_t kCaBusy = -105;
inline constexpr int32_t kCaStorage = -106;

inline constexpr uint8_t kPhoneStateOff = 0U;
inline constexpr uint8_t kPhoneStateWaitNet = 1U;
inline constexpr uint8_t kPhoneStateConnecting = 2U;
inline constexpr uint8_t kPhoneStateOnline = 3U;
inline constexpr uint8_t kPhoneStateBackoff = 4U;
inline constexpr uint8_t kPhoneStateClosing = 5U;

inline constexpr uint8_t kPhoneErrNone = 0U;
inline constexpr uint8_t kPhoneErrNet = 1U;
inline constexpr uint8_t kPhoneErrLinkOrTls = 2U;
inline constexpr uint8_t kPhoneErrAuth = 3U;
inline constexpr uint8_t kPhoneErrRejected = 4U;
inline constexpr uint8_t kPhoneErrOther = 5U;
inline constexpr uint8_t kPhoneErrBadConfig = 6U;
inline constexpr uint8_t kPhoneErrNoCa = 7U;

/** Nav 0x33 v2 的状态与失败原因码（docs/protocol/phone_protocol.md），不透传模组原始码。 */
struct PhoneStatus {
    uint8_t state = 0U; // 0 关闭，1 等待 4G，2 连接中，3 在线，4 退避，5 断开中
    uint8_t error = 0U; // 0 无，1 4G，2 建链/TLS，3 认证，4 拒绝，5 其他，6 配置无效，7 无/过期 CA
};

/** @brief 把诊断快照折算为 Nav 状态码。 @param status: 诊断快照。 @param enabled: mqtt.enable。
 * @retval 状态与原因码；关闭或在线时原因为 0。 @note 纯函数，线程安全。 */
[[nodiscard]] inline constexpr PhoneStatus phoneStatus(const Status &status, bool enabled) noexcept
{
    constexpr int32_t kConnAckBadUser = 4;
    constexpr int32_t kConnAckNotAuth = 5;
    constexpr int32_t kOpenBadParam = 1;
    constexpr int32_t kOpenPdpFailed = 3;

    if (!enabled) {
        return {};
    }
    PhoneStatus out{};
    switch (status.state) {
    case State::kIdle:
        // 已开启但会话未启动：kNet 只在 4G 配置就绪后才驱动 MQTT。
        out.state = kPhoneStateWaitNet;
        break;
    case State::kConnecting:
        out.state = kPhoneStateConnecting;
        break;
    case State::kOnline:
        return {.state = kPhoneStateOnline, .error = kPhoneErrNone};
    case State::kBackoff:
        out.state = kPhoneStateBackoff;
        break;
    case State::kClosing:
        out.state = kPhoneStateClosing;
        break;
    default:
        out.state = kPhoneStateOff;
        break;
    }
    if (status.lastStep == Action::kIdle) {
        return out; // 上线时清零，与控制台 last_error=0 同义。
    }
    const auto step = status.lastStep;
    const auto code = status.lastError;
    const bool localCaIoError = status.lastErrorSource == ErrorSource::kLocal &&
                                (code == kCaMismatch || code == kCaBusy || code == kCaStorage);
    if (status.lastErrorSource == ErrorSource::kConnAck) {
        out.error = (code == kConnAckBadUser || code == kConnAckNotAuth) ? kPhoneErrAuth
                                                                         : kPhoneErrRejected;
    } else if ((status.lastErrorSource == ErrorSource::kLocal && code == kBadConfig) ||
               (step == Action::kOpen && status.lastErrorSource == ErrorSource::kResult &&
                code == kOpenBadParam)) {
        out.error = kPhoneErrBadConfig;
    } else if (status.lastErrorSource == ErrorSource::kLocal && code == kNoCa) {
        out.error = kPhoneErrNoCa;
    } else if (step == Action::kOpen && status.lastErrorSource == ErrorSource::kResult &&
               code == kOpenPdpFailed) {
        out.error = kPhoneErrNet; // QMTOPEN 3：PDP 激活失败。
    } else if (localCaIoError || (step >= Action::kCaList && step <= Action::kOpen)) {
        out.error = kPhoneErrLinkOrTls; // CA 上传、SSL 配置与 QMTOPEN 阶段。
    } else {
        out.error = kPhoneErrOther;
    }
    return out;
}

struct Warning {
    uint32_t receivedMs = 0U;
    float precision = 0.0F;
    uint8_t value = 0U;
    bool present = false;
};

/** @brief 编码标准 v1.1 遥测（p2/<SN>/telemetry）。 @param w: 编码暂存。 @param out: 输出。 @param gga: 门控后 NMEA（可选）。 @param device: 状态、位置与运维快照。 @retval 输出视图。 @note 纯函数。 */
[[nodiscard]] std::string_view telemetry(web::JsonWriter &w, std::span<char> out,
                                         std::string_view gga, DeviceState device) noexcept;

/** @brief 编码 S0 事件。 @param w: 编码暂存。 @param out: 输出。 @param value: 事件。 @param fw: 固件版本。 @retval 输出视图。 @note 单所有者。 */
[[nodiscard]] std::string_view event(web::JsonWriter &w, std::span<char> out, const Event &value,
                                     std::string_view fw) noexcept;

enum class Dispatch : uint8_t { kDrop, kPending, kReply };

class Requests final {
public:
    /** @brief 处理请求或重放终态。 @param json: 原始请求。 @param rx: 借出的 RX 工作区。 @param port: kLink 交接。 @param device: 状态快照。 @param received: 接收毫秒。 @param oversized: 包超限。 @param caPort: 证书端口。 @param secure: 收包会话已完成 TLS 验证。 @param cfgPort: 配置端口。 @return 调度结果。 @note 仅 kNet。 */
    [[nodiscard]] Dispatch handle(std::string_view json, std::span<char> rx, FencePort port,
                                  DeviceState device, uint32_t received, bool oversized,
                                  CaPort caPort = {}, bool secure = false,
                                  CfgPort cfgPort = {}) noexcept;

    /** @brief 查询并记录完成的存储请求。 @retval 已有新终态。 @note 仅 kNet；完成前保持 RX 不变。 */
    [[nodiscard]] bool complete() noexcept;
    /** @brief 查询新完成的 CA 请求。 @return 仅当本次 complete 完成 CA 写入时返回命令。 */
    [[nodiscard]] std::optional<CaCommand> caWrite() const noexcept;
    /** @brief 取出一次新执行的远程报警命令（重放缓存时不触发）。 @retval true 启动，false 停止，空表示无新命令。 @note 仅 kNet。 */
    [[nodiscard]] std::optional<bool> takeRemoteAlarm() noexcept
    {
        const auto value = remoteAlarmEvent_;
        remoteAlarmEvent_.reset();
        return value;
    }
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
    /** @brief 编码最近 handle 或 complete 选中的应答。 @param w: 编码暂存。 @param tx: 发送缓冲。 @param rx: 编码暂存。 @param fw: 不变的固件版本。 @retval 完整应答。 @note 仅 kNet。 */
    [[nodiscard]] std::string_view response(web::JsonWriter &w, std::span<char> tx,
                                            std::span<char> rx, std::string_view fw) noexcept;

private:
    struct Entry {
        union {
            Reply reply{};
            ca::Info ca;
        };
        std::array<uint8_t, kMaxCfgItems> cfgKeys{};
        uint32_t id{};
        bool valid{};
        Op caOp{Op::kUnknown};
        ca::Target caTarget{};
        bool caFinal{};
        uint8_t cfgKeyCount{};
    };
    static constexpr size_t kTokenCapacity = 32U;
    static constexpr size_t kCacheEntries = 8U;
    // cfg.get 需要随终态保存键列表以精确重放；8 项缓存上限相应扩至 1152 B。
    static constexpr size_t kCacheBudgetBytes = 1152U;
    static_assert(sizeof(std::array<Entry, kCacheEntries>) <= kCacheBudgetBytes);

    /** @brief 解析标准 S0 下行 JSON 信封与参数。 @param json: 原始 JSON。 @param rx: 可覆盖解码工作区。 @param received: 收到时刻。 @param oversized: 包超限。 @param caPort: CA 端口。 @param secure: TLS 会话。 @param cfgPort: 配置端口。 */
    void parseIncoming(std::string_view json, std::span<char> rx, uint32_t received, bool oversized,
                       const CaPort &caPort, bool secure, const CfgPort &cfgPort) noexcept;

    /** @brief 解析并派发 cfg.* 请求。 @param doc: JSON 文档。 @param argsToken: args 字段 token。 @param cfgPort: 配置端口。 @param secure: TLS 已校验证书。 @note 仅 kNet。 */
    void parseCfgIncoming(const web::JsonDoc &doc, int32_t argsToken, const CfgPort &cfgPort,
                          bool secure) noexcept;

    /** @brief 派发已解码的 CA3 请求。 @param caPort: CA 端口。 @retval 派发结果。 */
    [[nodiscard]] Dispatch dispatchCaRequest(const CaPort &caPort) noexcept;

    /** @brief 尝试直接在 kNet 侧完成本地即时应答（caps/status/无时间戳 remote）。 @param device: 设备状态。 @param caPort: CA 端口。 @param cfgPort: 配置端口。 @retval true 已记入缓存可直接应答。 */
    [[nodiscard]] bool tryLocalReply(const DeviceState &device, const CaPort &caPort,
                                     const CfgPort &cfgPort) noexcept;

    /** @brief 选择缓存应答或准备重读缓存页。 @param id: S0 请求编号。 @retval 已可直接应答。 @note 仅 kNet，交换区已初始化。 */
    [[nodiscard]] bool selectCached(uint32_t id) noexcept;

    /** @brief 将当前交换结果加入完成顺序缓存。 @note 仅 kNet，交换区已归还。 */
    void remember() noexcept;

    /** @brief 构造已完成的 CA 应答。 @note kNet，证书作业已交还。 */
    void finishCaReply() noexcept;

    std::array<web::JsonToken, kTokenCapacity> tokens_{};
    std::array<Entry, kCacheEntries> cache_{};
    std::array<char, kPageBytes> page_{};
    std::array<char, kTxBytes> cfgReply_{};
    Exchange exchange_{};
    CaWork caWork_{};
    CfgWork cfgWork_{};
    CfgPort activeCfgPort_{};
    std::array<uint8_t, kMaxCfgItems> cfgKeys_{};
    std::optional<bool> remoteAlarmEvent_{};
    uint32_t pageId_{};
    uint32_t cfgReplyId_{};
    uint8_t next_{};
    uint8_t selected_{};
    uint8_t cfgKeyCount_{};
    uint16_t cfgReplySize_{};
    bool havePage_{};
    bool pending_{};
    bool caPending_{};
    bool caCompleted_{};
    bool cfgPending_{};
};

} // namespace app::mqtt
