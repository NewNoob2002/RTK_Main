// P2 4G 联网模块（ADR-0021 / N1）：EC600U 的 UART1 驱动、GPIO26 PWREN、AtEngine/LinkFsm 胶水。
// 线程模型：init() 启动前单线程；start()/wait()/poll()/onCommand 仅 kNet 执行器任务；
// 关机参与者回调与控制台 AT 邮箱接口可跨任务调用，只经原子量与单写者缓冲交互，不阻塞。
// 资源（ADR-0021 §2.1 / N1 复审 #11）：在 kCellular 板型的正常启动阶段分配 NetBlock
// （执行器、AtEngine/LinkFsm 与邮箱），其余情况本类仅占数十字节静态 DRAM，不装 UART、不建任务。
// 堆档位：启动期一次性（UART 驱动在 init 安装；运行期无堆分配）。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "board/PowerLogic.hpp"
#include "cellular/AtEngine.hpp"
#include "cellular/LinkFsm.hpp"
#include "cellular/NtripClient.hpp"
#include "cli/Console.hpp"
#include "def/NetDef.hpp"
#include "fw/Command.hpp"
#include "fw/Lock.hpp"
#include "fw/Result.hpp"
#include "fw/Status.hpp"
#include "modules/net/CellTime.hpp"
#include "modules/net/HttpProbe.hpp"
#include "modules/net/MqttClient.hpp"
#include "modules/net/ServerWarning.hpp"
#include "modules/net/NetMailbox.hpp"
#include "modules/net/NetPolicy.hpp"
#include "modules/net/NetStore.hpp"
#include "modules/net/NtripRtcmPeak.hpp"
#include "modules/system/BufferMeasurements.hpp"
#include "rtos/Executor.hpp"

namespace app {
struct AppContext;
struct ModuleTestAccess;

/** 4G 联网模块：板型含 Feature::kCellular 且已分配运行块时驱动 EC600U 到 Ready 并维持恢复；否则不在位。 */
class NetModule final {
    friend struct ModuleTestAccess;

    static constexpr uint8_t kStreamSlot = 0U;
    static constexpr uint8_t kTableSlot = 1U;
    static constexpr uint8_t kNoNtripSlot = UINT8_MAX;

public:
    static constexpr uint32_t kUartRxBufBytes =
        1536U; // B，UART1 驱动 RX 环形缓冲（115200 bps 约 133 ms / 460800 bps 约 33 ms）
    // TX 环形缓冲为 0：uart_write_bytes 只阻塞到字节写进 128 B 硬件 FIFO（有界，随波特率），
    // 不再有 portMAX_DELAY 的环形缓冲等待，同时省 512 B DRAM。
    static constexpr uint32_t kUartTxBufBytes = 0U;
    static constexpr int kUartQueueLen = 16;           // UART 事件队列深度
    static constexpr uint32_t kPublishPeriodMs = 500U; // ms，DataCenter 快照发布周期
    static constexpr uint32_t kWriteBaseMs =
        5U; // ms，单次写 UART 的固定预算（叠加按波特率估算的线上时间）
    static constexpr size_t kRxChunkBytes = 128U; // B，单次读 UART 的块大小

    /** @brief 读取/清零 UART 统计用的原子字段。 @retval 模块内的计数。
     * @note 仅 kNet 更新，控制台读或清零。 */
    [[nodiscard]] UartRxMeasurement &uartMeasurement() noexcept
    {
        return uart_measurement_;
    }

    /** @brief 供控制台读或复位 NTRIP 帧长诊断。 @retval 诊断对象。 @note kNet 更新。 */
    [[nodiscard]] NtripRtcmPeak &ntripRtcmPeak() noexcept
    {
        return ntrip_rtcm_peak_;
    }

    using AtState = NetMailbox::State;

    static_assert(cellular::kNtripRequestBytes >= http::Probe::kScratchBytes,
                  "ntripTx 须容纳 httpProbe 暂存区");

    /** NTRIP CA 模组文件准备步骤。 */
    enum class NtripCaStep : uint8_t { kDelete, kUpload, kReady };

    /** kNet 运行态：启动期为蜂窝板的正常启动预留（NetBlock）。 */
    struct Runtime {
        // 布局：大对象在前，随后 4 字节字段，最后是短字段与标志，避免散落的 bool 产生对齐空洞。
        cellular::AtEngine engine{};
        cellular::LinkFsm fsm{};
        cellular::NtripClient ntrip{};
        mqtt::Client mqtt{};
        http::Probe httpProbe{};      ///< CA4：HTTPS 证书探测，仅 kNet 访问；URL/预览借用 ntripTx
        net::CellTimeSync cellTime{}; ///< EC600U UTC 采样调度（8 字节对齐），仅 kNet 访问
        NetMailbox mailbox{};
        NetPowerGate gate{};
        alignas(uint32_t) std::array<
            uint8_t,
            cellular::
                kNtripRequestBytes> ntripTx{}; ///< NTRIP 发送缓冲；空闲时借给 httpProbe 作暂存
        std::array<uint8_t, kRxChunkBytes> rxChunk{};
        uint32_t apnRev = 0U;
        uint32_t bearerApnGeneration = 0U; // 0=正式 APN；非 0=当前试连候选代次
        uint32_t enableRevision = 0U;
        uint32_t standbyUntilMs = 0U;
        uint32_t lastNavProbeMs = 0U;
        uint32_t mqttRev = 0U;
        uint32_t mqttCaRev = 0U;
        uint32_t mqttChangedAt = 0U;
        uint32_t mqttQuiesceAt = 0U;
        uint32_t httpPublishMs = 0U;             ///< 最近一次发布 httpStatus 的时刻
        net::ServerWarningState serverWarning{}; ///< 远程报警 → 指示报警跟踪
        std::atomic<uint32_t> tableSeq{0U};      // 奇数为在途请求，偶数为已结束。
        // data.mux 保护完成序号和结果。下一轮解析前先清序号，读者才可在锁内取唯一缓存。
        uint32_t tableResultTicket = 0U;
        uint32_t tableSinceMs = 0U;
        uint32_t ntripConfigSince = 0U;
        uint32_t configRev = 0U;
        uint32_t ntripCaRevision = 0U;
        uint32_t ntripCaRetryAt = 0U;
        uint32_t lastRtcm = 0U;
        uint32_t lastGga = 0U;
        void *uartQueue = nullptr; // QueueHandle_t，头文件不引入 FreeRTOS
        uint32_t uartOverflows = 0U;
        uint32_t shutdownDeadlineMs = 0U; // kNet 记录的 PW1 绝对截止时刻
        uint32_t lastPublishMs = 0U;
        // 跨任务原子量：kLink（PW1）写 shutdownReq/StartMs，kNet 写 shutdownDone/phaseMirror。
        std::atomic<uint32_t> shutdownDeadline{0U}; // PW1 传入的绝对截止时刻（0=未指定）
        std::atomic<bool> shutdownReq{false};
        std::atomic<bool> shutdownDone{false};
        std::atomic<bool> pwrenFault{false}; // 最近一次拉低 PWREN 的 GPIO 调用失败
        std::atomic<bool> cutCleanupPending{
            false}; // PW1 硬切已成功：kNet 须在消费任何 RX 前先做断电清理（r5 F2）
        std::atomic<bool> forceCutReq{false}; // PW1 硬切请求（onTimeout 由 PowerModule 任务置位）
        std::atomic<uint8_t> phaseMirror{static_cast<uint8_t>(cellular::Phase::kOff)};
        const char *loggedWait = "none";
        cellular::NtripState loggedNtripState = cellular::NtripState::kIdle;
        cellular::NtripError loggedNtripError = cellular::NtripError::kNone;
        cellular::NtripError tableResultError = cellular::NtripError::kNone;
        cellular::Phase lastPhase = cellular::Phase::kOff;
        http::State httpState = http::State::kIdle; ///< 上次发布的探测状态，用于识别终态切换
        uint8_t ntripSlot = kNoNtripSlot;           // 当前解析器所属的槽位
        // 优先关闭窗口截止，单位 64 ms 的低 16 位 tick，按有符号差回绕安全比较；0 表示无窗口。
        uint16_t mqttCaCloseDeadline = 0U;
        uint16_t ntripCaSize = 0U;
        uint16_t ntripCaChecksum = 0U;
        NtripCaStep ntripCaStep = NtripCaStep::kDelete;
        bool uartInstalled = false;
        uint16_t requestOffset{};
        uint8_t txSlot = kNoNtripSlot; // 仍持有共享 ntripTx 的槽位
        // 仅 kNet 写入的标志共享存储，跨任务原子量保持独立。
        bool ntripCaRetry : 1 = false;
        bool ntripCaFailed : 1 = false;
        bool ntripCaVerified : 1 = false;
        bool ntripSlotTls : 1 = false;
        bool ntripSlotVerify : 1 = false; // 当前槽位 TLS 是否按 ca/ntrip 校验证书。
        bool enabled : 1 = false;
        bool standby : 1 = false;
        bool navProbeSeen : 1 = false;
        bool mqttConfigPending : 1 = false;
        bool mqttManualStop : 1 = false;
        bool mqttCaBound : 1 = false;
        bool mqttCaUsable : 1 = false;
        bool mqttCaActual : 1 = false; ///< 已绑定的 TLS 实际具备可用 CA（含内嵌回退）
        bool httpCaBound : 1 = false;
        bool shutdownFsmStarted : 1 = false;
        bool configPending : 1 = false;
        bool tableActive : 1 = false;
        bool manualStop : 1 = false;
        bool requestSent : 1 = false;
        bool ggaSent : 1 = false;
        bool forcedOn : 1 = false; // DEV net power on
        bool devOff : 1 = false;   // DEV net power off
        bool shutdownStarted : 1 = false;
        bool published : 1 = false;
    };

    constexpr NetModule() noexcept = default;
    ~NetModule() = default;
    NetModule(const NetModule &) = delete;
    NetModule &operator=(const NetModule &) = delete;
    NetModule(NetModule &&) = delete;
    NetModule &operator=(NetModule &&) = delete;

    /**
     * @brief 绑定所属应用上下文
     * @param context: 固件唯一应用上下文，生命周期覆盖模块
     * @note 仅启动前单线程调用，不分配、不阻塞，非 ISR。
     */
    void bindContext(AppContext &context) noexcept
    {
        context_ = &context;
    }

    /**
     * @brief 绑定启动期分配的运行态；未绑定（无蜂窝运行资源）时 init 为空操作且 present() 恒为 false
     * @param runtime: 已构造的运行态，须活到重启
     * @note 仅启动前单线程调用，不分配、不阻塞，非 ISR。
     */
    void bindRuntime(Runtime &runtime) noexcept
    {
        rt_ = &runtime;
    }

    /**
     * @brief 启动前单线程：读取 net.* 持久化配置、安装 UART1、配置 PWREN 输出并绑定 AT 引擎与状态机
     * @retval fw::Result::kOk 初始化完成，或未分配运行态/板型不含 Feature::kCellular（空操作）
     * @retval fw::Result::kInvalidState 重复初始化
     * @retval 其他 UART/GPIO 驱动错误映射
     * @note 仅启动任务调用，阻塞于 NVS 与驱动安装，非 ISR；失败时 initFailed 已回滚。
     */
    [[nodiscard]] fw::Result init() noexcept;

    /**
     * @brief 执行器启动阶段回调（无额外资源）
     * @retval fw::Result::kOk 总是成功
     * @note 仅 kNet 任务，非 ISR。
     */
    [[nodiscard]] fw::Result start() noexcept
    {
        return fw::Result::kOk;
    }

    /**
     * @brief kNet 执行器 idle 等待：阻塞在 UART 事件队列上，直至有数据、下一个定时点或 maxMs
     * @param maxMs: 执行器允许的最长等待毫秒
     * @note 仅 kNet 任务；FIFO 溢出/缓冲满时清输入、计数并通知 AtEngine 丢失字节，非 ISR。
     */
    void wait(uint32_t maxMs) noexcept;

    /** @brief 唤醒等待 UART 事件的 kNet。 @note 运行期从 kLink 调用，不阻塞，非 ISR。 */
    void wake() noexcept;

    /**
     * @brief 非阻塞驱动：电源策略、关机序列、AT 邮箱、UART 收发、状态机与快照发布
     * @param nowMs: 当前单调时钟毫秒
     * @retval true 仍有积压（UART 还有字节待读），执行器应尽快再次调用
     * @retval false 本轮无积压
     * @note 仅 kNet 任务，单轮不超过 roundBudget，非 ISR。
     */
    [[nodiscard]] bool poll(uint32_t nowMs) noexcept;

    /**
     * @brief 处理 DEV 电源命令（net power on/off、net reset）；net.* 设置由 StorageModule 持久化
     * @param cmd: 命令（verb 见 NetVerb）
     * @param[out] res: 结果（status 与 detail）
     * @note 仅 kNet 任务，不阻塞，非 ISR。
     */
    void onCommand(const fw::Command &cmd, fw::CommandResult &res) noexcept;

    /**
     * @brief 释放 UART1 驱动并把 PWREN 拉低（启动回滚/测试复位用）
     * @retval fw::Status::kOk 已释放或本就未安装
     * @note 仅启动任务在所有执行器停止后调用，非 ISR。
     */
    [[nodiscard]] fw::Status stopBoot() noexcept;

    /**
     * @brief 向电源模块登记 PW1 kQuiesce 关机参与者（仅板型在位且 init 成功时登记）
     * @retval fw::Status::kOk 已登记，或模块不在位无需登记
     * @retval 其他 registerShutdownParticipant 返回的错误
     * @note 仅启动前单线程调用，非 ISR。
     */
    [[nodiscard]] fw::Status registerShutdown() noexcept;

    /**
     * @brief 模块在位（运行态已分配、板型含 kCellular 且 init 成功）
     * @retval true 在位
     * @note 任意任务，原子读。
     */
    [[nodiscard]] bool present() const noexcept
    {
        return present_.load(std::memory_order_acquire);
    }

    /**
     * @brief 提交一条控制台 AT 透传命令（DEV）；一次只允许一条在途
     * @param text: AT 命令文本（不含 CR，长度 < kNetAtCmdBytes）
     * @retval fw::Status::kOk 已提交
     * @retval fw::Status::kInvalidArg 文本为空、过长或被 NetMailbox::forbidden 拒绝
     * @retval fw::Status::kBusy 上一条尚未释放（含旧请求仍在执行）
     * @retval fw::Status::kInvalidState 模块不在位、UART 未上电或关机已开始
     * @note 仅 console 任务调用，不阻塞，非 ISR；只读原子镜像，不碰 FSM 非原子状态。
     */
    [[nodiscard]] fw::Status submitAt(std::string_view text) noexcept;

    /** @brief 请求上电读取 SIM 和信号。 @note kLink 调用，非阻塞，非 ISR。 */
    void requestNavProbe() noexcept
    {
        if (present()) {
            rt_->mailbox.postNavProbe();
        }
    }

    /**
     * @brief 读取 AT 邮箱状态
     * @retval 当前状态；kDone 时可用 atResponse() 读取；未在位恒为 kIdle
     * @note 任意任务，原子读。
     */
    [[nodiscard]] AtState atState() const noexcept
    {
        return (rt_ != nullptr) ? rt_->mailbox.state() : AtState::kIdle;
    }

    /**
     * @brief 读取 AT 响应（仅 atState()==kDone 时有效）
     * @param[out] ok: 命令是否以 OK 结束
     * @retval 响应文本视图（行以 '\n' 分隔，超长截断，凭据行已脱敏）
     * @note 仅 console 任务；读完须调用 releaseAt()。
     */
    [[nodiscard]] std::string_view atResponse(bool &ok) const noexcept
    {
        ok = false;
        return (rt_ != nullptr) ? rt_->mailbox.response(ok) : std::string_view{};
    }

    /**
     * @brief 释放 AT 邮箱，允许下一次提交；执行中的请求只标记放弃，终结后才复用缓冲
     * @note 仅 console 任务，任意状态可调用（取消等待时也用）。
     */
    void releaseAt() noexcept
    {
        if (rt_ != nullptr) {
            rt_->mailbox.release();
        }
    }

    /**
     * @brief 判断 AT 命令是否被禁止（会改变通道约定、串联命令或进入数据模式的命令）
     * @param text: AT 命令文本
     * @retval true 禁止；规则见 NetMailbox::forbidden
     * @note 纯函数，大小写不敏感，线程/ISR 安全。
     */
    [[nodiscard]] static bool atForbidden(std::string_view text) noexcept
    {
        return NetMailbox::forbidden(text);
    }

    /** @brief 触发或加入拉表。 @retval 共享的请求序号。 @note 可跨任务调用，非 ISR。 */
    [[nodiscard]] uint32_t requestTable() noexcept
    {
        return rt_ != nullptr ? (rt_->tableSeq.fetch_or(1U, std::memory_order_acq_rel) | 1U) : 0U;
    }

    /** @brief 查询请求是否进行中。 @param ticket: 请求序号。 @retval 仍在等待。 @note 可跨任务调用，非 ISR。 */
    [[nodiscard]] bool tablePending(uint32_t ticket) const noexcept
    {
        return ticket != 0U && rt_ != nullptr &&
               rt_->tableSeq.load(std::memory_order_acquire) == ticket;
    }

    using TableCopy = void (*)(void *, const cellular::NtripMounts &) noexcept;

    /**
     * @brief 按完成序号访问一次共享源表。
     * @param ticket: 请求序号。
     * @param lock: 与 DataCenter 相同的自旋锁操作（按值传递）。
     * @param ctx: 传给 copy 的上下文。
     * @param copy: 成功时在锁内读取或有界编码源表（BT 0x11 路径直接拷贝 ≤516 B 字节，微秒级，
     *              以此避免在 kLink 栈上再放 513 B 快照副本），不得阻塞、分配堆或保留引用。
     * @retval 请求结果，序号失效时返回 kLink。
     * @note 可跨任务调用，非 ISR。
     */
    [[nodiscard]] cellular::NtripError readTable(uint32_t ticket, fw::LockOps lock, void *ctx,
                                                 TableCopy copy) noexcept
    {
        if (rt_ == nullptr || ticket == 0U) {
            return cellular::NtripError::kLink;
        }
        const fw::LockGuard guard(lock);
        if (rt_->tableResultTicket != ticket) {
            return cellular::NtripError::kLink;
        }
        if (rt_->tableResultError == cellular::NtripError::kNone) {
            copy(ctx, rt_->ntrip.mountCache());
        }
        return rt_->tableResultError;
    }

private:
    /** @brief 推进 NTRIP 会话。 @param nowMs: 单调毫秒。 @note 仅 kNet。 */
    void pollNtrip(uint32_t nowMs) noexcept;
    void handleStreamError(uint32_t nowMs) noexcept;
    void pollStreamWait(uint32_t nowMs, bool wantStream) noexcept;
    [[nodiscard]] bool publishStreamStatus(uint32_t nowMs) noexcept;
    /** @brief 检查已登记槽的 TLS 开关与 CA，失效时在 FSM 轮询前撤销。 @note 仅 kNet。 */
    [[gnu::noinline]] void guardNtripTransport() noexcept;
    /** @brief 准备本次连接使用的模组 CA 文件。 @param nowMs: 单调毫秒。
     * @retval CA 已上传且可用于打开 TLS 槽。 @note 仅 kNet。 */
    [[nodiscard, gnu::noinline]] bool prepareNtripCa(uint32_t nowMs) noexcept;
    /** @brief 借用并上传 CA。 @param nowMs: 单调毫秒。 @param revision: CA 版本。
     * @param size: 该版本的 PEM 大小，单位字节。 @note 仅 kNet，模组 AT 空闲时调用。 */
    void uploadNtripCa(uint32_t nowMs, uint32_t revision, uint16_t size) noexcept;
    /** @brief 校验上传响应长度与校验和。 @param ctx: NetModule。 @param line: AT 响应行。 @note 仅 kNet。 */
    static void ntripCaLine(void *ctx, std::string_view line) noexcept;
    /** @brief 结算文件命令并释放 PEM 借用。 @param ctx: NetModule。 @param rsp: AT 结果。 @note 仅 kNet。 */
    static void ntripCaDone(void *ctx, const cellular::AtResponse &rsp) noexcept;
    void pollMqtt(uint32_t nowMs) noexcept;
    void refreshMqttCa() noexcept;
    /**
     * @brief 观察 TLS 绑定失效并在 AT 空闲窗口抢先推进 MQTT 关闭。
     * @param nowMs: 单调毫秒。
     * @retval true 本轮已提前执行 pollMqtt，调用方不得重复推进。
     * @note 仅 kNet；须在 LinkFsm 轮询之前调用，使持续 QIRD 不会占满 AT 通道；
     *       优先窗口有 5 s 上限，明文 MQTT 不受影响；noinline 以免增大 poll/pollMqtt 栈帧。
     */
    [[gnu::noinline]] bool serviceMqttCaClose(uint32_t nowMs) noexcept;
    /** @brief 推进 4G 网络 UTC 采样并发布新样本，安排在 MQTT 之后、HTTPS 探测之前。 @param nowMs: 单调毫秒。 @note 仅 kNet；noinline 使其栈帧独立于外层 NetModule::poll()，避免内联进 poll 增大其栈帧（kNet 3 KB 栈预算）。 */
    [[gnu::noinline]] void pollCellTime(uint32_t nowMs) noexcept;
    /** @brief 按 ca/http 版本与状态刷新探测器的 CA 绑定。 @note 仅 kNet 或启动，在途探测只暂存。 */
    void refreshHttpCa() noexcept;
    /** @brief 蜂窝链路是否允许 HTTPS 探测。 @retval 可发起或继续。 @note 仅 kNet。 */
    [[nodiscard]] bool httpReady() const noexcept;
    /** @brief 推进 HTTPS 探测并发布状态，安排在 MQTT 之后。 @param nowMs: 单调毫秒。 @note 仅 kNet。 */
    void pollHttpProbe(uint32_t nowMs) noexcept;
    /** @brief 发布探测状态；终态切换时记一条日志。 @param nowMs: 单调毫秒。 @param force: 忽略周期立即发布。 @note 仅 kNet。 */
    void publishHttp(uint32_t nowMs, bool force) noexcept;
    /** @brief 处理 kHttpProbe 命令。 @param nowMs: 单调毫秒。 @param token: 命令携带的请求令牌。 @param[out] res: 命令结果。 @note 仅 kNet。 */
    void startHttpProbe(uint32_t nowMs, uint32_t token, fw::CommandResult &res) noexcept;
    /** @brief 执行服务器报警指示动作。 @param action: stepServerWarning 结果。 @note 仅 kNet，不阻塞。 */
    void applyServerWarning(net::ServerWarningAction action) noexcept;
    void pollTable(uint32_t nowMs, bool available, bool configChanged) noexcept;
    void finishTable(uint32_t ticket, cellular::NtripError error) noexcept;
    /** @brief 合并设置变更并重启会话。 @param nowMs: 单调毫秒。 @param revision: 快照版本。 @retval 是否可使用新的快照。 @note 仅 kNet。 */
    [[nodiscard]] bool updateNtripConfig(uint32_t nowMs, uint32_t revision) noexcept;
    /** @brief 停止槽位和当前会话。 @note 仅 kNet。 */
    void stopNtrip() noexcept;
    /** @brief 发送请求或门控后的 GGA。 @param nowMs: 单调毫秒。 @param cfg: 当前设置。 @note 仅 kNet。 */
    void sendNtrip(uint32_t nowMs, const cellular::NtripConfig &cfg) noexcept;
    [[nodiscard]] static bool powerHook(void *ctx, bool on) noexcept;
    static bool baudHook(void *ctx, uint32_t baud) noexcept;
    static bool writeHook(void *ctx, std::span<const uint8_t> bytes) noexcept;
    static void urcHook(void *ctx, std::string_view line) noexcept;
    /** @brief 合并 LTE/NTRIP/MQTT/HTTP 的 URC 前缀表。 @retval 静态表视图。 @note 仅启动期 kNet。 */
    [[nodiscard]] static std::span<const std::string_view> urcPrefixes() noexcept;
    static void connOpened(void *ctx, uint8_t id, bool ok) noexcept;
    static void connClosed(void *ctx, uint8_t id) noexcept;
    static void connData(void *ctx, uint8_t id, std::span<const uint8_t> data) noexcept;
    static void connSendDone(void *ctx, uint8_t id, bool ok) noexcept;
    static void connIssue(void *ctx, uint8_t id, const char *op,
                          const cellular::ConnSnapshot &issue) noexcept;
    static void atLineThunk(void *ctx, std::string_view line) noexcept;
    static void atDoneThunk(void *ctx, const cellular::AtResponse &rsp) noexcept;
    static void shutdownBegin(board::ShutdownStage stage, uint32_t deadlineMs, void *ctx) noexcept;
    static bool shutdownIsDone(void *ctx) noexcept;
    static void shutdownTimeout(void *ctx) noexcept;

    [[nodiscard]] fw::Result initUart() noexcept;
    [[nodiscard]] fw::Result initFailed(fw::Result cause) noexcept;
    /** 拉低 PWREN（受控硬切）；返回 gpio_set_level 是否成功。任意任务可调用。 */
    [[nodiscard]] bool cutPower() const noexcept;
    void applyConfig() noexcept;
    void logNtripStatus() noexcept;
    void updatePolicy(const NetConfigView &requested, uint32_t nowMs) noexcept;
    void serviceCutCleanup(uint32_t nowMs) noexcept;
    void serviceShutdown(uint32_t nowMs) noexcept;
    void serviceAtMailbox(uint32_t nowMs) noexcept;
    [[nodiscard]] bool drainUart(uint32_t nowMs) noexcept;
    void publishStatus(uint32_t nowMs) noexcept;

    UartRxMeasurement uart_measurement_{};
    NtripRtcmPeak ntrip_rtcm_peak_{};
    AppContext *context_ = nullptr;
    Runtime *rt_ = nullptr;
    std::atomic<bool> present_{false};
    bool initialized_ = false;
    bool shutdownRegistered_ = false;
    bool pinsConfigured_ = false; // init() 写入有效引脚后置 true，全零初值保 s_app 落 .bss。
    int uartPort_ = 0;
    int pwrenGpio_ = 0;
};

/**
 * @brief 取得 net 控制台命令表（status 所有档位；power/reset/at 仅 DEV 档可执行）
 * @retval 固件生命周期有效的静态只读表视图
 * @note 启动任务登记时读取，不分配、不阻塞，非 ISR。
 */
[[nodiscard]] std::span<const cli::Cmd> netCmds() noexcept;

/**
 * @brief 取得 net 子命令动词表
 * @retval 固件生命周期有效的静态只读表视图
 * @note 启动任务登记时读取，不分配、不阻塞，非 ISR。
 */
[[nodiscard]] std::span<const cli::Verb> netVerbs() noexcept;
/** @brief 取得当前档位的 NTRIP 动词。 @retval 静态命令表。 @note 线程安全。 */
[[nodiscard]] std::span<const cli::Verb> ntripVerbs() noexcept;

} // namespace app
