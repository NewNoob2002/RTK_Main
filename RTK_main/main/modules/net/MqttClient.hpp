// EC600U MQTT/TLS 会话。kNet 单线程；纯 C++20，无堆、不直接访问硬件。
#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include "cellular/AtEngine.hpp"
#include "modules/net/MqttProto.hpp"
#include "modules/net/StagedApply.hpp"
#include "web_proto/Writer.hpp"

namespace app::ca {
enum class Result : uint8_t;
}

namespace app::mqtt {

inline constexpr uint32_t kRecoveryEventMs = 60000U;
inline constexpr uint32_t kDisconnectBudgetMs = 400U;
/** 事件 QoS 1 发布失败（未断链）后的重试间隔，避免紧循环重发。 */
inline constexpr uint32_t kEventRetryMs = 2000U;
/** 远程报警安全超时：与指示引擎 kServerWarning 的 kMaxDurationMs（10 min）一致，NetModule.cpp 有 static_assert。 */
inline constexpr uint32_t kRemoteAlarmTimeoutMs = 600000U;
inline constexpr size_t kMaxSnBytes = 16U;
inline constexpr size_t kTopicBytes = 48U;

/** MQTT 的调度输入，字符串在 poll() 返回前有效。 */
struct Inputs {
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): 仅为一次 poll 借用快照。
    const Config &config;
    std::string_view sn;
    std::string_view fw;
    std::string_view gga;
    DeviceState device;
    bool ready;
    bool enabled;
    bool configStable;
};

struct CaSource {
    using Acquire = ca::Result (*)(uint32_t, std::span<const uint8_t> &) noexcept;
    using Release = void (*)() noexcept;
    Acquire acquire{};
    Release release{};
    uint32_t revision{};
    uint16_t size{};
};

class Client final {
public:
    /** @brief 绑定 Flash 中的 CA。 @param name: UFS 文件路径。 @param ca: 只读证书字节。
     * @note 启动或 kNet；AT 空闲时改绑，路径和证书保持到下一次改绑。 */
    void bindCa(const char *name, std::span<const uint8_t> ca) noexcept;
    /** @brief 绑定按需读取的 CA。 @param name: UFS 文件路径。 @param source: 按版本借用的来源。
     * @note 启动或 kNet；AT 空闲时改绑，路径保持到下一次改绑。 */
    void bindCa(const char *name, CaSource source) noexcept;

    /** @brief 绑定围栏执行器端口。 @param port: 跨任务端口。 @note 启动期单线程。 */
    void bindFence(FencePort port) noexcept
    {
        fence_ = port;
    }

    /** @brief 绑定 CA3 存储端口。 @param port: 证书操作。 @note 启动期。 */
    void bindCaPort(CaPort port) noexcept
    {
        caPort_ = port;
    }
    /** @brief 绑定 G6-2 配置及事件端口。 @param port: 配置读写与交接。 @note 启动期。 */
    void bindCfgPort(CfgPort port) noexcept
    {
        cfgPort_ = port;
    }
    /** @brief 当前是否应推迟正式槽改绑。 @return 在途操作仍需要原绑定。 */
    [[nodiscard]] bool blocksCaRefresh() const noexcept;
    /** @brief 检查已验证会话能否沿用。 @param hash: 新正式槽的完整摘要。 @return 本次改绑无需重连。 */
    [[nodiscard]] bool adoptCa(const ca::Hash &hash) noexcept;
    /** @brief 检查是否需要物理复位以隔离未结算的 QMT 通知。 @return 需要复位。 */
    [[nodiscard]] bool caResetRequired() const noexcept
    {
        return staged_.resetRequired();
    }
    /** @brief 通用暂存事务是否需要物理复位。 @return 需要复位。 @note 仅 kNet。 */
    [[nodiscard]] bool stagedResetRequired() const noexcept
    {
        return staged_.resetRequired();
    }
    /** @brief 通知已启动物理复位。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void caResetStarted(uint32_t now) noexcept;
    /** @brief 通知通用暂存事务已启动物理复位。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void stagedResetStarted(uint32_t now) noexcept
    {
        caResetStarted(now);
    }
    /** @brief 承载组是否处于试连或提交等待窗口。 @retval 试连活动。 @note 仅 kNet。 */
    [[nodiscard]] bool bearerTrialActive() const noexcept
    {
        return staged_.kind() == StagedKind::kBearer && staged_.trialActive();
    }
    /** @brief 承载组试连是否需要重做 PDP。 @retval net.* 有变化且试连活动。 @note 仅 kNet。 */
    [[nodiscard]] bool bearerTrialNeedsNet() const noexcept
    {
        return bearerTrialActive() && trialNetChanged_;
    }
    /** @brief 是否有任一 bearer 暂存事务（含应答/回滚）。 @retval 活动。 @note 仅 kNet。 */
    [[nodiscard]] bool bearerStagedActive() const noexcept
    {
        return staged_.kind() == StagedKind::kBearer && staged_.active();
    }
    /** @brief 当前暂存事务代次。 @retval 代次，无事务为 0。 @note 仅 kNet。 */
    [[nodiscard]] uint32_t stagedGeneration() const noexcept
    {
        return staged_.generation();
    }
    /** @brief 取走一次成功的 bearer 正式提交标记。 @retval 本周期刚提交成功。 @note 仅 kNet。 */
    [[nodiscard]] bool takeBearerCommitAdopted() noexcept;

    /** @brief 推进一次会话，仅在 AT 空闲时提交。 @param at: 共享引擎。 @param now: 单调毫秒。 @param in: 当前输入。 @note 仅 kNet，NTRIP 调度之后。 */
    void poll(cellular::AtEngine &at, uint32_t now, const Inputs &in) noexcept;

    /** @brief 派发 MQTT URC。 @param line: 完整行。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void onUrc(std::string_view line, uint32_t now) noexcept;

    /** @brief 返回是否需保留 PDP 以完成关闭。 @retval 可能已打开模块连接。 @note 仅 kNet。 */
    [[nodiscard]] bool needsClose() const noexcept
    {
        return opened_ || step_ == Action::kOpen || step_ == Action::kClose;
    }

    /**
     * @brief 当前是否存在依赖 CA 的 TLS 会话（含建链、在线与关闭中）。
     * @retval true 配置为 TLS 且状态机不在空闲态；明文 MQTT 与未启动会话返回 false。
     * @note 仅 kNet；用于区分“实际 TLS 绑定失效”与明文会话的 CA 变化。
     */
    [[nodiscard]] bool tlsActive() const noexcept
    {
        return startTls_ && status_.state != State::kIdle;
    }

    /** @brief 请求断开旧配置并重新建链。 @note 仅 kNet。 */
    void reconnect() noexcept
    {
        enabled_ = false;
        attempts_ = 0U;
        if (status_.state == State::kBackoff) {
            status_.state = State::kIdle;
        }
    }

    /** @brief 串流槽打开时只唤醒退避中的连接，保留在途和在线会话。 @note 仅 kNet。 */
    void streamOpened() noexcept
    {
        if (status_.state == State::kBackoff) {
            reconnect();
        }
    }

    /** @brief 是否到了遥测采样点。 @param now: 单调毫秒。 @retval 需要读取最新 GGA。 @note 仅 kNet。 */
    [[nodiscard]] bool telemetryDue(uint32_t now) const noexcept;

    /** @brief 借用空闲接收区采样 GGA。 @retval 当前轮临时字节缓冲。 @note 仅 kNet；telemetryDue 为真且 AT 空闲时借用，poll 返回后失效。 */
    [[nodiscard]] std::span<uint8_t> telemetryScratch() noexcept
    {
        // UART 层和 GNSS 查询都按原始字节访问。
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char 缓冲的字节视图，别名规则允许。
        return {reinterpret_cast<uint8_t *>(wire_.data()), kRxBytes};
    }

    /** @brief 读取会话诊断。 @param now: 单调毫秒。 @retval 无凭据状态。 @note 仅 kNet。 */
    [[nodiscard]] Status status(uint32_t now) const noexcept;

    /** @brief 读取旧版报警下行。 @retval 最后一次有效值。 @note 仅 kNet。 */
    [[nodiscard]] const Warning &warning() const noexcept
    {
        return warning_;
    }

    /** @brief 获取 MQTT 所需 AT URC 表。 @retval 包含 LTE 现有前缀的静态表。 @note 线程安全。 */
    [[nodiscard]] static std::span<const std::string_view> prefixes() noexcept;

private:
    enum class ReplyKind : uint8_t { kNone, kCa, kCaReset, kCfg };

    /** @brief 读取当前试连代次对应的承载组候选配置。 @param generation: 期望代次。 @param[out] out: 候选配置。 @retval 匹配且有效。 @note 仅 kNet。 */
    [[nodiscard]] bool readBearerCandidate(uint32_t generation, Config &out) const noexcept;
    /** @brief 推进通用暂存事务。 @param now: 单调毫秒。 @param sessionAllowed: 连接配置仍允许当前操作。 @param ready: 模组已就绪。 @param formal: 已提交的正式配置。 @return 暂停 MQTT 常规调度。 */
    [[nodiscard]] bool pollStaged(uint32_t now, bool sessionAllowed, bool ready,
                                  const Config &formal) noexcept;
    /** @brief 推进候选回滚前的关闭与清理阶段。 @param now: 单调毫秒。 @param ready: 模组已就绪。 @return 暂停 MQTT 常规调度。 */
    [[nodiscard]] bool pollStagedAbort(uint32_t now, bool ready) noexcept;
    /** @brief 轮询承载组提交或丢弃工作任务结果。 @param ready: 模组已就绪。 @param formal: 已提交的正式配置。 @return 暂停 MQTT 常规调度。 */
    [[nodiscard]] bool pollBearerSettlement(bool ready, const Config &formal) noexcept;
    /** @brief 轮询候选提交或丢弃工作任务结果。 @param sessionAllowed: 连接配置仍允许当前操作。 @param ready: 模组已就绪。 @param formal: 已提交的正式配置。 @return 暂停 MQTT 常规调度。 */
    [[nodiscard]] bool pollStagedSettlement(bool sessionAllowed, bool ready,
                                            const Config &formal) noexcept;
    /** @brief 进入在线态并安排 boot/net/run 后续步骤。 @param now: 单调毫秒。 */
    void enterOnline(uint32_t now) noexcept;
    /** @brief 记录候选失败。 @param reason: 线路原因。 @param reset: 需隔离未完成通知。 */
    void abortStaged(const char *reason, bool reset = false) noexcept;
    /** @brief 发送工作任务结算请求。 @param apply: 是否提升。 */
    void settleCa(bool apply) noexcept;
    /** @brief 发送承载组提交或回滚请求。 @param apply: 是否提交。 @param reason: 失败原因。 @retval 已投递。 */
    [[nodiscard]] bool settleBearer(bool apply, CfgApplyReason reason) noexcept;
    /** @brief 新完成的 CA 写请求处理。 @param command: 末页或删除。 @param replyAllowed: 当前会话可发应答。 */
    void caReply(CaCommand command, bool replyAllowed) noexcept;
    /** @brief 结算旧会话的应答。 @param success: 匹配的 QoS 1 发布成功。 @param now: 单调毫秒。 */
    void stagedReplyPublished(bool success, uint32_t now) noexcept;
    /** @brief 试连失败的线路原因映射。 @param step: 失败步骤。 @param error: 原始错误。 @retval 静态原因文本。 */
    [[nodiscard]] const char *stagedFailureReason(Action step, int32_t error) const noexcept;
    /** @brief 生成新的暂存代次。 @retval 非零代次。 */
    [[nodiscard]] uint32_t nextStageGeneration() noexcept;
    /** @brief 旧的发布成功结果到达后进入承载组试连。 @param generation: 候选代次。 @param now: 单调毫秒。 @retval 已读入候选。 */
    [[nodiscard]] bool beginBearerTrial(uint32_t generation, uint32_t now) noexcept;
    /** @brief 获取本次连接要使用的信任文件。 @return 借用文件名。 */
    [[nodiscard]] const char *caPath() const noexcept;
    /** @brief 编码候选结算通知。 @return TX 缓冲中的通知。 */
    [[nodiscard]] std::string_view caEvent() noexcept;

    /** @brief 验证配置并准备连接。 @param now: 单调毫秒。 @param in: 准入输入。 @retval 可以发第一条命令。 @note 仅 kNet。 */
    [[nodiscard]] bool start(uint32_t now, const Inputs &in) noexcept;

    /** @brief 进入有界关闭或撤销未打开的连接。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void stop(uint32_t now) noexcept;

    /** @brief 处理模块报告的 MQTT 断开。 @param now: 单调毫秒。 @param code: 模块状态码。 @note 仅 kNet。 */
    void onLinkLost(uint32_t now, int32_t code) noexcept;

    /** @brief 等待或结算异步结果。 @param now: 单调毫秒。 @param in: 当前输入。 @note 仅 kNet。 */
    void advance(uint32_t now, const Inputs &in) noexcept;

    /** @brief 提交当前状态对应的命令。 @param at: 共享引擎。 @param now: 单调毫秒。 @param in: 当前输入。 @note 仅 kNet。 */
    void issue(cellular::AtEngine &at, uint32_t now, const Inputs &in) noexcept;

    /** @brief 提交非发布类 AT 控制命令（noinline 避免与 publish 栈帧叠加）。
     * @param at: 共享引擎。 @param now: 单调毫秒。 @param in: 当前输入。 @note 仅 kNet。 */
    [[gnu::noinline]] void issueControl(cellular::AtEngine &at, uint32_t now,
                                        const Inputs &in) noexcept;

    /** @brief 处理已完成的下行请求并准备响应发布。 @param now: 单调毫秒。 @param ready: 承载就绪。 @param sameSession: 属于当前会话。 @param fw: 固件版本。 */
    void handleCompletedRequest(uint32_t now, bool ready, bool sameSession,
                                std::string_view fw) noexcept;

    /** @brief 推进会话启停、重连与关闭状态检查。 @param now: 单调毫秒。 @param in: 当前输入。 @param want: 目标启用态。 @param idMatch: 身份未变。 @retval true 本轮可继续下发 AT。 */
    [[nodiscard]] bool reconcileSession(uint32_t now, const Inputs &in, bool want,
                                        bool idMatch) noexcept;

    /** @brief 在在线运行态挑选下一条待发业务动作。 @param now: 单调毫秒。 @param in: 当前输入。 @retval true 已设置 step_ 需立即发送。 */
    [[nodiscard]] bool selectRunningAction(uint32_t now, const Inputs &in) noexcept;

    /** @brief 解析完成类 URC 的结果码与 CONNACK 标记。 @param[in,out] fields: 剩余参数视图。 @param[in,out] code: 输入首个字段，输出最终码。 @param[out] connAck: 是否为 CONNACK 码。 @retval true 结果有效可写入终态。 */
    [[nodiscard]] bool parseCompletionUrc(std::string_view &fields, int32_t &code,
                                          bool &connAck) const noexcept;

    /** @brief 拉取并编码待发事件（noinline 避免 Event/DeviceState 跨 issue 常驻栈）。
     * @param in: 当前输入。 @retval true 已有待发事件写入 TX 缓冲。 @note 仅 kNet。 */
    [[gnu::noinline]] bool preparePendingEvent(const Inputs &in) noexcept;

    /** @brief 编码 dev.boot / net 事件到 TX 缓冲（noinline 压缩发布栈深）。
     * @param in: 当前输入。 @retval 编码后的事件载荷视图。 @note 仅 kNet。 */
    [[gnu::noinline]] std::string_view formatBootOrNetEvent(const Inputs &in) noexcept;

    /** @brief 编码周期遥测到 TX 缓冲（noinline 压缩发布栈深）。
     * @param in: 当前输入。 @retval 编码后的遥测载荷视图。 @note 仅 kNet。 */
    [[gnu::noinline]] std::string_view formatTelemetry(const Inputs &in) noexcept;

    /** @brief 在 UFS 缓存未命中后借用并上传证书。 @param at: AT 引擎。 @param now: 单调毫秒。
     * @note 仅 kNet。 */
    void uploadCa(cellular::AtEngine &at, uint32_t now) noexcept;
    /** @brief 归还上传缓冲。 @note 仅 kNet，AT 不再访问载荷后调用。 */
    void releaseCa() noexcept;

    /** @brief 提交一条 AT。 @param at: 共享引擎。 @param now: 单调毫秒。 @param text: 命令。 @param payload: 提示符数据。 @param borrowedText: 命令文本位于外部持久缓冲且可超 kCmdBytes。 @note 仅 kNet。 */
    void submit(cellular::AtEngine &at, uint32_t now, std::string_view text,
                std::span<const uint8_t> payload = {}, bool borrowedText = false) noexcept;

    /** @brief 生成并提交定长 PUBLISH。 @param at: 共享引擎。 @param now: 单调毫秒。 @param suffix: 主题后缀（p2/<sn>/<suffix>）。 @param data: 静态载荷。 @param qos: QoS。 @param retain: 保留消息。 @note 仅 kNet。 */
    void publish(cellular::AtEngine &at, uint32_t now, std::string_view suffix,
                 std::string_view data, unsigned qos, bool retain = false) noexcept;

    /** @brief 结算一条命令。 @param success: AT 和异步结果成功。 @param error: 数字诊断。 @param source: 诊断来源。 @param now: 单调毫秒。 @param in: 当前输入。 @note 仅 kNet。 */
    void complete(bool success, int32_t error, ErrorSource source, uint32_t now,
                  const Inputs &in) noexcept;

    /** @brief 记录失败上下文。 @param step: 失败步骤。 @param error: 原始错误码。 @param source: 错误来源。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void recordFailure(Action step, int32_t error, ErrorSource source, uint32_t now) noexcept;

    /** @brief 进入 MQTT 退避。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void backoff(uint32_t now) noexcept;

    /** @brief 记录断线并清除模块会话状态。 @param now: 单调毫秒。 @note 仅 kNet。 */
    void clearSession(uint32_t now) noexcept;

    /** @brief 发布 S0 事件，按会话模式包装。 @param at: 共享引擎。 @param now: 单调毫秒。 @param data: TX 中的事件。 @note 仅 kNet。 */
    void publishEvent(cellular::AtEngine &at, uint32_t now, std::string_view data) noexcept;

    /** @brief 记录一条 alarm.remote 下行。 @param now: 单调毫秒。 @param active: 是否开启。 @note 仅 kNet；receivedMs 与上一条严格不同，避免 stepServerWarning 漏判同毫秒连发。 */
    void setWarning(uint32_t now, bool active) noexcept;

    /** @brief 安全超时或 MQTT 停用时撤销远程报警标志。 @param now: 单调毫秒。 @param enabled: MQTT 是否允许运行。 @note 仅 kNet；保持 receivedMs 不变，故不会被判为新消息。 */
    void expireWarning(uint32_t now, bool enabled) noexcept;

    /** @brief 消费有效 QMTRECV 响应。 @param now: 单调毫秒。 @param in: 当前输入。 @note 仅 kNet。 */
    void receive(uint32_t now, const Inputs &in) noexcept;

    /** @brief 中间响应回调。 @param ctx: Client 实例。 @param line: 响应行。 @note 仅 kNet。 */
    static void onLine(void *ctx, std::string_view line) noexcept;

    /** @brief 解析 QMTRECV 原始载荷头部并返回定长字节数。 @param ctx: Client 实例。 @param head: 当前行头。 @retval 原始载荷字节数，0 表示尚未就绪。 @note 仅 kNet。 */
    static size_t onHeaderRaw(void *ctx, std::string_view head) noexcept;

    /** @brief 接收 QMTRECV 定长原始载荷分片。 @param ctx: Client 实例。 @param chunk: 原始字节分片。 @note 仅 kNet。 */
    static void onRaw(void *ctx, std::span<const uint8_t> chunk) noexcept;

    /** @brief 刷新设备版本并可选借出事件。 @param device: 当前状态。 @param stamp: 时钟输出。 @param evt: 可选事件输出。 @retval 更新的状态。 @note 仅 kNet。 */
    [[nodiscard]] DeviceState snapshot(DeviceState device, fence::Stamp &stamp,
                                       Event *evt = nullptr) const noexcept;

    /** @brief 结束 MQTT 事务会话。 @note 仅 kNet，不等待 kLink。 */
    void closeFence() noexcept;

    /** @brief AT 终结回调。 @param ctx: Client 实例。 @param response: 命令结果。 @note 仅 kNet。 */
    static void onDone(void *ctx, const cellular::AtResponse &response) noexcept;

    /** @brief 借用正常下行接收区。 @retval 1500 B RX。 @note 仅 kNet，存储请求在途时由 kLink 借用。 */
    [[nodiscard]] std::span<char> rx() noexcept
    {
        return std::span{wire_}.first<kRxBytes>();
    }
    /** @brief 借用应答发送区。 @retval 1024 B TX。 @note 仅 kNet，超包接收时可作为 RX 尾部。 */
    [[nodiscard]] std::span<char> tx() noexcept
    {
        return std::span{wire_}.last<kTxBytes>();
    }

    /** @brief 接收和发送由会话状态机串行执行。超包借用空闲 TX 确认完整、唯一的 ID。 */
    std::array<char, kRxBytes + kTxBytes> wire_{};
    std::array<char, kTopicBytes> requestTopic_{};
    std::array<char, kMaxSnBytes + 1U> clientSn_{};
    uint64_t identityHash_{};
    Requests requests_{};
    FencePort fence_{};
    CaPort caPort_{};
    CfgPort cfgPort_{};
    ca::Hash trialHash_{};
    uint64_t trialConfigHash_{};
    uint64_t trialIdentityHash_{};
    StagedApply staged_{};
    BearerWork bearerWork_{};
    uint32_t nextStageGeneration_{1U};
    uint32_t replyGeneration_{};
    uint32_t connectionGeneration_{};
    uint32_t publishGeneration_{};
    uint32_t commandGeneration_{};
    uint16_t trialSize_{};
    ReplyKind replyKind_{ReplyKind::kNone};
    bool trialBound_{};
    bool trialSession_{};
    bool trialNetChanged_{};
    bool trialWant_{};
    bool bearerSettlementRequested_{};
    bool candidateSettled_{};
    bool bearerCommitAdopted_{};
    bool adoptedCa_{};
    bool caEventPending_{};
    bool eventBackoff_{}; ///< eventRetryAt_ 有效：事件发布失败后等待重试。
    bool sessionTls_{};
    web::JsonWriter writer_{};
    Warning warning_{};
    Status status_{};
    const char *caName_ = nullptr;
    std::span<const uint8_t> embeddedCa_{};
    CaSource caSource_{};
    std::string_view out_{};
    uint32_t retryAt_ = 0U;
    uint32_t eventRetryAt_ = 0U;
    uint32_t resultAt_ = 0U;
    uint32_t telemetryAt_ = 0U;
    uint32_t downAt_ = 0U;
    uint32_t downMs_ = 0U;
    EventKind eventKind_{EventKind::kNone};
    uint32_t eventKey_{};
    uint32_t closeAt_ = 0U;
    cellular::AtResponse response_{};
    uint32_t rxExpected_{};
    uint32_t rxCount_{};
    uint32_t rxSize_{};
    bool rxStarted_{};
    bool rxClosed_{};
    bool rxInvalid_{};
    bool rxTailWhitespace_{};
    int32_t result_ = 0;
    unsigned msgId_ = 0U;
    unsigned nextId_ = 1U;
    unsigned attempts_ = 0U;
    unsigned slots_ = 0U;
    unsigned caSize_ = 0U;
    unsigned caChecksum_{};
    Action step_ = Action::kIdle;
    ErrorSource resultSource_ = ErrorSource::kResult;
    bool atPending_ = false;
    bool atDone_ = false;
    bool resultSeen_ = false;
    bool opened_ = false;
    bool connected_ = false;
    bool fenceSession_ = false;
    bool bootSent_ = false;
    bool down_ = false;
    bool enabled_ = false;
    bool startTls_{};
    bool caSeen_ = false;
    bool caBad_ = false;
    bool caBorrowed_{};
    bool servedRx_ = false;
    bool closingForError_ = false;
};

} // namespace app::mqtt
