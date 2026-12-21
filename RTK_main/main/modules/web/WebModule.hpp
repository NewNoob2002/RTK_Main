// Wi-Fi 配置模式网页服务模块（ADR-0017 W2/W5/S2，登记为 kWifiOnly / kLink）。
// init()/stopBoot() 由启动任务调用；poll() 仅由 kLink 任务调用，不阻塞、不分配堆，非 ISR。
// httpd 回调通过 SPSC 邮箱和原子标志与 kLink 交互。
// 堆档位：禁止区；大帧槽位由 BootArena 仅在 kWifiConfig 模式下外供，成员全零初值落入 .bss。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "sdkconfig.h"

#include "app/RadioMode.hpp"
#include "cellular/NtripTypes.hpp"
#include "fw/Atomic.hpp"
#include "fw/Result.hpp"
#include "fw/Status.hpp"
#include "modules/fence/FenceStore.hpp"
#include "modules/web/WebAuthLogic.hpp"
#if defined(CONFIG_RTK_WS_CONSOLE) && CONFIG_RTK_WS_CONSOLE
#include "modules/web/WebConsole.hpp"
#endif
#include "modules/web/WebDns.hpp"
#include "modules/web/WebIdleTimer.hpp"
#include "modules/web/WebLogic.hpp"
#include "modules/web/WebMailbox.hpp"
#include "web_proto/Request.hpp"
#include "web_proto/Writer.hpp"

namespace app {
struct AppContext;

/** Wi-Fi 配置模式网页服务模块：拥有 SoftAP、HTTP/WS 服务器句柄、外供帧邮箱与协议状态机。 */
class WebModule final {
private:
    enum class SyncStage : uint8_t {
        kReady = 0,
        kSendHello,
        kSendGnssCaps,
        kSendCellularCaps,
        kSendConfig,
        kSendStatus,
    };

    struct HttpdSession {
        bool active = false;
        int fd = 0;
        uint32_t gen = 0U;
        web_auth::SessionId sessionId = 0U;
    };

    struct ClientSlot {
        bool active = false;
        int fd = 0;
        uint32_t gen = 0U;
        bool unlocked = false;
        bool teleOn = false;
        SyncStage syncStage = SyncStage::kReady;
        bool hasLastStatus = false;
        web_cfg::StatusSnapshot lastStatus{};
        uint32_t lastMqttSentMs = 0U;
        uint32_t lastSpkSentMs = 0U;
        bool pendingAck = false;
        uint16_t pendingAckId = 0U;
        web::ErrorCode pendingAckErr = web::ErrorCode::kNone;
        bool pendingConfig = false;
        uint32_t capsVersion = 0U;
        bool pendingBye = false;
    };

    enum class RequestKind : uint8_t { kSet, kSave, kFreset };

    struct ExitRequest {
        int fd = -1;
        uint32_t gen = 0U;
        uint16_t reqId = 0U;
        bool local = false;
    };

    struct InflightRequest {
        settings::Ticket ticket{};
        int fd = 0;
        uint32_t gen = 0U;
        uint16_t reqId = 0U;
        uint32_t startedMs = 0U;
        RequestKind kind = RequestKind::kSet;
    };

    struct TableRequest {
        uint32_t ticket = 0U;
        uint32_t startedMs = 0U;
        int fd = 0;
        uint32_t gen = 0U;
        uint16_t reqId = 0U;
    };

    enum class RebootKind : uint8_t {
        kNone = 0,
        kExit,
        kIdle,
        kFreset,
        kOta,
    };

public:
    static constexpr size_t kMaxWsClients = 3U;
    static constexpr size_t kRxMailboxCap = 2U;
    // 8 槽（2026-12-02 FLASH1 后由 4 扩容，+4,144 B，仅 Wi-Fi 配置模式 BootArena）：全 -Os 后 WS 发送
    // 排空变慢，4 槽时每秒一条命令的压力下 sats/pos 每分钟多丢约 4 帧。邮箱下标用掩码，容量须为 2 的幂。
    static constexpr size_t kTxMailboxCap = 8U;
    static_assert((kTxMailboxCap & (kTxMailboxCap - 1U)) == 0U,
                  "TX mailbox capacity must be a power of 2");
    static constexpr size_t kTxReservedCtrlSlots = 2U; // 为 ACK 与后续 config/bye 留槽。
    static constexpr size_t kScratchFrames = 4U;
    static constexpr size_t kTotalFrames = kRxMailboxCap + kTxMailboxCap + kScratchFrames;
    static constexpr size_t kCtrlMailboxCap = 16U;
    static constexpr uint32_t kStatusPeriodMs = 1000U;
    // 遥测相对状态推送错开半个周期：原 TX 邮箱 4 槽且预留 2 槽时，同节拍发送状态帧尚未排空，
    // 单客户端只剩 1 槽，sats/pos 被迫轮流发送（真机实测各 0.5 Hz）；扩容后仍保留错开以分散突发。
    static constexpr uint32_t kTelemetryOffsetMs = kStatusPeriodMs / 2U;

    /**
     * @brief 在线程归属正确的 httpd 上下文中恢复默认 Web 凭据。
     * @param timeoutMs 等待 httpd 工作项完成的最长毫秒数。
     * @retval ESP_OK 成功或幂等已清除；ESP_ERR_TIMEOUT 超时；其他值为 NVS/httpd 错误。
     * @note 可由控制台任务调用，httpd 存活时会同步投递到 httpd 线程。
     */
    [[nodiscard]] esp_err_t resetAuthBlocking(uint32_t timeoutMs) noexcept;

    /** Wi-Fi 配置运行态：仅 kWifiConfig 模式从 BootArena 分配，蓝牙模式不占用静态 DRAM。 */
    struct Runtime {
        struct FenceDraft {
            // page=0 重置记录头，后续页逐点覆盖旧坐标。
            std::array<uint8_t, fence::kRecordBytes> record{};
            int fd = 0;
            uint32_t gen = 0U;
            uint8_t pages = 0U; // 0 表示草稿无效。
            uint8_t nextPage = 0U;
            uint8_t slot = 0U;
        };

        std::atomic<bool> powerPauseRequested{false};
        std::atomic<bool> powerPaused{false};
        std::atomic<bool> powerModeQueued{false};
        uint32_t powerModeAttemptMs = 0U;
        bool powerModeAttempted = false;
        bool initialized = false;
        bool wifiStarted = false;
        bool wifiInited = false;
        bool eventRegistered = false;
        esp_netif_t *apNetif = nullptr;
        esp_event_handler_instance_t wifiEventHandle = nullptr;
        httpd_handle_t httpd = nullptr;
#if defined(CONFIG_RTK_WIFI_CAPTIVE_PORTAL) && CONFIG_RTK_WIFI_CAPTIVE_PORTAL
        static constexpr size_t kCaptivePortalUriBufBytes = 27U;        // 含 NUL。
        std::array<char, kCaptivePortalUriBufBytes> captivePortalUri{}; // DHCP 借用至 netif 销毁。
        bool dnsOpen = false;
        bool dnsRetryArmed = false;
        int dnsSock = 0;
        uint32_t lastDnsRetryMs = 0U;
#endif

        // 跨任务通信状态（帧槽位由 BootArena 仅在 kWifiConfig 模式下外供）。
        std::atomic<uint32_t> staState{0U}; // 低 4 位为终端数，高 28 位为活动序号（一致快照）。
        std::atomic<bool> txWorkQueued{false};
        std::atomic<uint32_t> txEnqueuedSeq{0U};
        std::atomic<uint32_t> txCompletedSeq{0U};
        web_cfg::WebFrameMailboxView rxMailbox{};
        web_cfg::WebFrameMailboxView txMailbox{};
        web_cfg::WebCtrlMailbox<kCtrlMailboxCap> ctrlMailbox{};
        bool storageBound = false;

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
        std::span<std::byte> otaBuffer{};            // httpd 独占，由启动任务绑定。
        std::atomic<bool> otaIdleReset{false};       // 一次完整上传可能发生在相邻两轮 kLink 之间。
        std::atomic<bool> otaRebootRequested{false}; // httpd 在发送应答之后发布。
#endif

        // httpd 线程独占会话表与外供收发帧指针。
        web_auth::Credential credential{};
        web_auth::SessionTable authSessions{};
        web_auth::PeerThrottle authThrottle{};
        bool defaultPassword = true;
        std::array<HttpdSession, kMaxWsClients> httpdSessions{};
        uint32_t nextSessionGen = 0U;
        web_cfg::WebFrame *httpdRxFrame = nullptr;
        web_cfg::WebFrame *httpdTxFrame = nullptr;

        // kLink 独占工作区指针与协议状态。
        web_cfg::WebFrame *klinkRxFrame = nullptr;
        web_cfg::WebFrame *klinkEncodeFrame = nullptr;
        std::array<ClientSlot, kMaxWsClients> clients{};
        web::Request parsedReq{};
        InflightRequest inflight{};
        TableRequest tableRequest{};
        uint32_t configVersion = 0U;
        uint32_t lastStatusMs = 0U;
        bool telemetryDue = false; ///< 本周期遥测尚未尝试；尝试后（含因槽位不足跳过）清除，不补发。
        size_t nextStatusClient = 0U;
        size_t nextSpkClient = 0U; // spk 分组轮转起点（每拍最多一帧）。
        size_t nextTelemetryDelivery = 0U;
        // 卫星表快照约 512 B、源表快照约 513 B、状态快照约 280 B、围栏应答编码器约 1,040 B 及日志暂存 192 B：
        // 均放在 Wi-Fi 专属运行态而非 kLink 栈上，保障 kLink 余栈安全。
        ::gnss::SatTable teleSats{};
        cellular::NtripMounts scratchMounts{};
        web_cfg::StatusSnapshot scratchStatus{};
        web::JsonWriter fenceWriter{};
        std::array<fence::LogEntry, 16> fenceLogEntries{};
        FenceDraft fenceDraft{};
        uint32_t lastGgaCount = 0U;
        uint32_t lastGgaSampleMs = 0U;
        bool ggaSampleValid = false;
        web_cfg::WebIdleTimer idleTimer{};
        RebootKind pendingReboot = RebootKind::kNone;
        ExitRequest pendingExit{}; // 留到下一轮与关机仲裁。
        std::string_view rebootByeReason{};
        uint32_t rebootRequestedMs = 0U;
        uint32_t rebootWaitTxSeq = 0U;
        uint32_t rebootDrainDoneMs = 0U;
        uint32_t idleRebootActSeq = 0U;
        bool rebootTxCommitted = false;
        bool rebootDrainDone = false;
        web_auth::AuthThrottle unlockThrottle{};
#if defined(CONFIG_RTK_WS_CONSOLE) && CONFIG_RTK_WS_CONSOLE
        WebConsoleRuntime console{};
#endif
    };

    constexpr WebModule() noexcept = default;
    ~WebModule() = default;
    WebModule(const WebModule &) = delete;
    WebModule &operator=(const WebModule &) = delete;
    WebModule(WebModule &&) = delete;
    WebModule &operator=(WebModule &&) = delete;

    /**
     * @brief 绑定所属应用上下文
     * @param context: 固件唯一应用上下文，生命周期覆盖模块
     * @note 仅启动前单线程调用，不阻塞，非 ISR。
     */
    void bindContext(AppContext &context) noexcept
    {
        context_ = &context;
    }

    /**
     * @brief 绑定启动期分配的 Web 运行态（仅 kWifiConfig 模式）
     * @param runtime: 外供运行态，生命周期覆盖模块运行期
     * @note 仅启动前单线程调用，不分配、不阻塞，非 ISR。
     */
    void bindRuntime(Runtime &runtime) noexcept
    {
        rt_ = &runtime;
    }

    /**
     * @brief 启动回滚阶段解除外供运行态并返回原指针供就地析构
     * @retval 先前绑定的运行态指针（未绑定时为 nullptr）
     * @note 仅启动回滚阶段（unbindStorage 之后）调用，非 ISR。
     */
    Runtime *unbindRuntime() noexcept
    {
        Runtime *prev = rt_;
        rt_ = nullptr;
        return prev;
    }

    /**
     * @brief 绑定启动期由 BootArena 外供的帧缓冲数组（仅 kWifiConfig 模式分配）
     * @param frames: 外供帧数组，长度须 >= kTotalFrames，生命周期覆盖整个运行期
     * @retval fw::Status::kOk 绑定成功
     * @retval fw::Status::kInvalidState 模块已初始化或 httpd 句柄仍存活
     * @retval fw::Status::kInvalidArg 缓冲为空或长度不足
     * @note 仅启动前单线程调用，不阻塞、不分配堆，非 ISR。
     */
    [[nodiscard]] fw::Status bindStorage(std::span<web_cfg::WebFrame> frames) noexcept;

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    /** @brief 绑定 OTA 接收及槽查询工作区。 @param buffer: BootArena 外供 2 KiB，至少按 esp_app_desc_t 对齐。 @retval kOk 成功。 @retval kInvalidArg 容量或对齐错误。 @retval kInvalidState 服务已启动。 @note 仅启动任务，非 ISR。 */
    [[nodiscard]] fw::Status bindOtaStorage(std::span<std::byte> buffer) noexcept;
#endif

    /**
     * @brief 启动绑定回滚时解除外供帧缓冲引用（仅消费者尚未启动且 httpd 未存活时调用）
     * @note 仅启动任务回滚阶段调用，不阻塞，非 ISR。
     */
    void unbindStorage() noexcept;

    /**
     * @brief 启动 SoftAP（192.168.10.12/24 + DHCP）与 HTTP/WS 服务器（core 0，最多 3 套接字）
     * @retval fw::Result::kOk SoftAP 与 HTTP/WS 就绪
     * @retval fw::Result::kInvalidState 上下文/存储未绑定、模式不符或 SSID 为空
     * @retval fw::Result::kIoError Wi-Fi/netif/httpd 启动失败（已回滚）
     * @note 仅启动任务调用一次（仅 kWifiConfig 模式）；可阻塞于 IDF 初始化，非 ISR。
     */
    [[nodiscard]] fw::Result init() noexcept;

    /**
     * @brief 启动失败降级时停止 httpd、Wi-Fi 与 netif
     * @note 仅启动任务在消费者停稳后调用；可阻塞于 IDF 停机，非 ISR。
     */
    void stopBoot() noexcept;

    /** @brief 更新关机期 Web 暂停请求。 @param paused: 是否静默。 @note 仅 kLink，非阻塞。 */
    void setPowerPaused(bool paused) noexcept;

    /** @brief 查询 Web 是否已静默。 @retval true OTA 已停止且 SoftAP 已关闭。 @retval false 仍在暂停。 @note 仅 kLink，非阻塞。 */
    [[nodiscard]] bool powerPauseDone() const noexcept;

    /** @brief 读取 SoftAP 关联终端数。 @retval 0..15。 @note 任意任务，无锁。 */
    [[nodiscard]] uint8_t wifiStationCount() const noexcept
    {
        // staStateCount 只取低 4 位。
        return (rt_ != nullptr) ? static_cast<uint8_t>(web_cfg::staStateCount(
                                      rt_->staState.load(std::memory_order_acquire)))
                                : 0U;
    }

    /**
     * @brief 从实体 UI 请求退出配置模式，进入网页退出共用的冲刷及重启队列。
     * @param nowMs: 当前单调时间。
     * @retval 是否接收请求。
     * @note 仅 kLink，非阻塞。
     */
    [[nodiscard]] bool requestOledExit(uint32_t nowMs) noexcept;

    /**
     * @brief kLink 非阻塞轮询：消费控制/请求邮箱、推进 GNSS 异步命令、1 Hz 状态推送与空闲回落
     * @param nowMs: 当前单调时间（ms）
     * @retval true 仍有待处理请求、必达响应或同步帧需要尽快续轮
     * @retval false 本轮已空闲
     * @note 仅 kLink 任务调用，不阻塞、不分配堆，非 ISR；实时路径仅用 fw::trace。
     */
    [[nodiscard]] bool poll(uint32_t nowMs) noexcept;

    /**
     * @brief 查询是否仍有在途的网页设置异步请求（供关机 kSave 阶段等待完成）
     * @retval true 有在途设置凭据
     * @retval false 无在途设置凭据
     * @note 仅 kLink 任务调用，不阻塞，非 ISR。
     */
    [[nodiscard]] bool hasPendingSettings() const noexcept
    {
        return (rt_ != nullptr) && (rt_->inflight.ticket.seq != 0U);
    }

    /** @brief 检查 HTTP 鉴权并在拒绝时立即发送响应。
     * @param req: 已注册服务的 HTTP 请求。
     * @retval 无值表示已认证；否则返回已处理响应的状态，未读正文时要求关闭连接。
     * @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    [[nodiscard]] static std::optional<esp_err_t> requireAuth(httpd_req_t *req) noexcept;

private:
    static_assert(fw::kAtomicUsable<uint32_t>, "Wi-Fi station and TX counters must be lock-free");
    static_assert(fw::kAtomicUsable<bool>, "HTTPD TX work flag must be lock-free");

    /**
     * @brief 取得已绑定的应用上下文引用
     * @retval 上下文引用
     * @note 仅 init/poll 路径在已绑定后调用，非 ISR。
     */
    [[nodiscard]] AppContext &ctx() noexcept
    {
        return *context_;
    }

    // ---- WebAuth.cpp（本地账号、NVS 与 HTTP 鉴权）----

    /** @brief 加载凭据并清空会话。 @retval NVS I/O 错误或 ESP_OK。
     * @note 仅启动任务，可能阻塞于 NVS，非 ISR。 */
    [[nodiscard]] esp_err_t initAuth() noexcept;

    /** @brief 返回会话空闲时限。 @retval 毫秒数。 @note 任意任务，无阻塞，非 ISR。 */
    [[nodiscard]] static uint32_t authIdleMs() noexcept;

    /** @brief 注册五条登录与账号路由。 @retval 首个 IDF 错误或 ESP_OK。
     * @note 仅启动任务，非 ISR。 */
    [[nodiscard]] esp_err_t registerAuthHandlers() noexcept;

    /** @brief 读取 Cookie 并刷新有效会话。 @param req: HTTP 请求。
     * @retval 会话 ID 或 0。 @note 仅 httpd 线程，无阻塞，非 ISR。 */
    [[nodiscard]] web_auth::SessionId requestSession(httpd_req_t *req) noexcept;

    /** @brief 查询配置分区是否允许凭据持久化。 @retval 是否强制使用默认凭据。
     * @note 仅启动任务或 httpd 线程，无阻塞，非 ISR。 */
    [[nodiscard]] bool authSafeDefaults() noexcept;

    /** @brief 核对已登记 WS 当前仍有有效会话并刷新活跃时间。
     * @param req: WS 请求。 @param fd: 套接字描述符。 @retval 有效 WS 槽指针或 nullptr。
     * @note 仅 httpd 线程，可能阻塞于发送关闭帧，非 ISR。 */
    [[nodiscard]] const HttpdSession *validateWsSession(httpd_req_t *req, int fd) noexcept;

    /** @brief 关闭指定会话关联的全部 WS。 @param revoked: 已吊销的 ID。
     * @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    void closeRevokedSockets(const web_auth::Revoked &revoked) noexcept;

    /** @brief 在 httpd 线程执行凭据重置。 @param arg: ResetWork 指针。 */
    static void resetAuthWork(void *arg) noexcept;

    /** @brief 发送鉴权关闭码并请求关闭套接字。 @param session: 当前 WS 槽。
     * @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    void closeAuthSocket(HttpdSession &session) noexcept;

    /** @brief 返回当前账号状态。 @param req: HTTP 请求。
     * @retval 发送结果。 @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    [[nodiscard]] esp_err_t sendAuthMe(httpd_req_t *req) noexcept;

    /** @brief 显示登录页或跳转首页。 @param req: HTTP 请求。
     * @retval 发送结果。 @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    static esp_err_t handleLoginGet(httpd_req_t *req) noexcept;

    /** @brief 验证凭据并创建会话。 @param req: HTTP 请求。
     * @retval 发送结果或要求关闭连接。 @note 仅 httpd 线程，可能阻塞，非 ISR。 */
    static esp_err_t handleLoginPost(httpd_req_t *req) noexcept;

    /** @brief 幂等注销会话。 @param req: HTTP 请求。
     * @retval 发送结果。 @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    static esp_err_t handleLogout(httpd_req_t *req) noexcept;

    /** @brief 查询当前账号状态。 @param req: HTTP 请求。
     * @retval 发送结果。 @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    static esp_err_t handleAuthMe(httpd_req_t *req) noexcept;

    /** @brief 更换当前账号密码并更新会话。 @param req: HTTP 请求。
     * @retval 发送结果或要求关闭连接。 @note 仅 httpd 线程，可能阻塞于 NVS 或发送，非 ISR。 */
    static esp_err_t handlePassword(httpd_req_t *req) noexcept;

    /** @brief 发送门户或本地页面跳转。 @param req: HTTP 请求。 @param location: NUL 结尾的目标 URL。
     * @retval 发送结果。 @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    static esp_err_t sendRedirect(httpd_req_t *req, const char *location) noexcept;

    /** @brief 门户开启时将非规范 Host 重定向到登录页。 @param req: HTTP 请求。
     * @retval 已发送重定向的结果，或无值表示可继续。 @note 仅 httpd 线程，可能阻塞，非 ISR。 */
    [[nodiscard]] static std::optional<esp_err_t> redirectForeignHost(httpd_req_t *req) noexcept;

    /** @brief 发送嵌入的 gzip 页面。 @param req: HTTP 请求。 @param page: 完整 gzip 数据。
     * @retval 发送结果。 @note 仅 httpd 线程，可能阻塞于发送，非 ISR。 */
    static esp_err_t sendPage(httpd_req_t *req, std::span<const char> page) noexcept;

    // ---- WebServer.cpp（SoftAP + httpd 适配层）----

    /**
     * @brief 在 httpd 线程独占会话表中按套接字查找活跃 WebSocket 会话
     * @param fd: 套接字描述符
     * @retval 活跃会话槽位指针；未找到返回 nullptr
     * @note 仅 httpd 线程调用，不阻塞。
     */
    [[nodiscard]] HttpdSession *findHttpdSession(int fd) noexcept;

    /**
     * @brief 统计 httpd 线程当前活跃 WebSocket 会话数
     * @retval 活跃会话数（0..kMaxWsClients）
     * @note 仅 httpd 线程调用，不阻塞。
     */
    [[nodiscard]] size_t countHttpdSessions() const noexcept;

    /**
     * @brief 初始化 netif、静态 IP 192.168.10.12/24 与 DHCP 服务
     * @retval fw::Result::kOk SoftAP 网络接口与 DHCP 已就绪
     * @retval 其他 IDF 错误映射结果
     * @note 仅启动任务调用，可阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result initSoftApNetif() noexcept;

    /**
     * @brief 初始化 Wi-Fi 驱动、注册站点事件、配置 WPA2-PSK SoftAP 并启动发射
     * @param ssid: SoftAP SSID（来自 systemStatus.deviceName）
     * @retval fw::Result::kOk SoftAP 已启动
     * @retval 其他 IDF 错误映射结果
     * @note 仅启动任务调用，须先调用 initSoftApNetif()，可阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result startSoftApWifi(std::string_view ssid) noexcept;

    /**
     * @brief 启动 esp_http_server（core 0，max_open_sockets=3）并注册 HTTP 路由
     * @retval fw::Result::kOk httpd 已启动
     * @retval 其他 IDF 错误映射结果
     * @note 仅启动任务调用，可阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result startHttpd() noexcept;

    /** @brief 注册 CA 及启用的 OTA、门户路由。
     * @retval ESP_OK 全部注册成功。
     * @retval 其他 首个 IDF 注册错误。
     * @note 仅启动任务调用，非 ISR。 */
    [[nodiscard]] esp_err_t registerHttpAddons() noexcept;

#if defined(CONFIG_RTK_WIFI_CAPTIVE_PORTAL) && CONFIG_RTK_WIFI_CAPTIVE_PORTAL
    /**
     * @brief 创建并绑定非阻塞 UDP 53 强制门户 DNS 套接字（不输出格式化日志，可用于启动与运行期重试）
     * @param[out] errNo: 失败时写入对应 errno；成功时写 0
     * @retval fw::Result::kOk DNS 套接字就绪
     * @retval fw::Result::kIoError 套接字创建、非阻塞设置或绑定失败
     * @note 启动任务或 kLink 任务均可调用，不阻塞、不分配堆，非 ISR。
     */
    [[nodiscard]] fw::Result startDns(int &errNo) noexcept;

    /**
     * @brief 关闭强制门户 DNS 套接字并按 lwip_close 结果维护句柄状态
     * @note 启动任务或 kLink 任务调用，不阻塞、不分配堆，非 ISR；失败仅走 fw::trace。
     */
    void closeDnsSocket() noexcept;

    /**
     * @brief 非阻塞轮询 UDP 53 强制门户 DNS 套接字（每轮最多处理 4 包，错误后按 >=1 s 间隔重试）
     * @param nowMs: 当前单调时间（ms）
     * @retval true 本轮打满 4 包预算，可能仍有待处理查询
     * @retval false 当前无更多可读查询或发生错误
     * @note 仅 kLink 任务调用，不阻塞、不分配堆，非 ISR；异常仅走 fw::trace。
     */
    [[nodiscard]] bool pollDns(uint32_t nowMs) noexcept;
#endif

    /**
     * @brief 复位邮箱、会话、原子计数器与协议状态，为 init 启动网络服务准备干净初态
     * @note 仅启动任务在 init() 阶段调用，不阻塞、不分配堆，非 ISR。
     */
    void resetRuntimeState() noexcept;

    /**
     * @brief 按顺序启动 SoftAP netif、httpd、可选门户 DNS（失败降级）与 SoftAP 发射
     * @param ssid: SoftAP SSID
     * @retval fw::Result::kOk 网络栈就绪
     * @retval 其他 启动失败（已调用 teardownServer 回滚）
     * @note 仅启动任务在 init() 阶段调用，可阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result startNetworkStack(std::string_view ssid) noexcept;

    /**
     * @brief 停止并回收 httpd、DNS 套接字、Wi-Fi 事件与 SoftAP 资源（httpd 停机失败时保留句柄与资源）
     * @note 仅启动失败回滚或 stopBoot 调用，可阻塞，非 ISR。
     */
    void teardownServer() noexcept;

    /**
     * @brief 将一帧已编码 JSON 推入外供 TX 邮箱并唤醒 httpd 异步发送任务
     * @param fd: 目标 WebSocket 套接字
     * @param gen: 目标会话代号
     * @param frame: 已编码 UTF-8 JSON 视图
     * @retval true 已入队并递增 txEnqueuedSeq
     * @retval false 邮箱满或长度超限
     * @note 仅 kLink 任务调用，不阻塞，非 ISR。
     */
    [[nodiscard]] bool enqueueTx(int fd, uint32_t gen, std::span<const char> frame) noexcept;

    /**
     * @brief 通过 httpd_queue_work 调度一次 TX 邮箱排空
     * @note 仅 kLink 或 httpd 线程在原子去重后调用，不阻塞；失败走 fw::trace。
     */
    void scheduleTxDrain() noexcept;

    /**
     * @brief httpd 工作队列回调：弹出 TX 邮箱、核对 WS 代号和登录会话后发送
     * @param arg: WebModule 实例指针
     * @note 仅 httpd 线程调用，可能阻塞于发送，非 ISR；发送/丢弃后推进 txCompletedSeq。
     */
    static void onTxDrainWork(void *arg) noexcept;

    /**
     * @brief `GET /` 处理器：鉴权后返回嵌入的 gzip 页面
     * @param req: HTTP 请求对象
     * @retval ESP_OK 响应已发送
     * @retval 其他 发送错误
     * @note 仅 httpd 线程调用，可能阻塞于发送，非 ISR。
     */
    static esp_err_t handleRootGet(httpd_req_t *req) noexcept;

    /**
     * @brief `GET /favicon.ico` 处理器：返回 204 No Content，避免浏览器每次请求触发 404 日志
     * @param req: HTTP 请求对象
     * @retval ESP_OK 响应已发送
     * @retval 其他 发送错误
     * @note 仅 httpd 线程调用，不访问模块可变业务状态。
     */
    static esp_err_t handleFaviconGet(httpd_req_t *req) noexcept;

#if defined(CONFIG_RTK_WIFI_CAPTIVE_PORTAL) && CONFIG_RTK_WIFI_CAPTIVE_PORTAL
    /**
     * @brief 强制门户系统探测路径处理器：返回 302 Found 重定向至 http://192.168.10.12/login
     * @param req: HTTP 请求对象
     * @retval ESP_OK 重定向响应已发送
     * @retval 其他 发送错误
     * @note 仅 httpd 线程调用，不访问模块可变业务状态。
     */
    static esp_err_t handleCaptiveRedirect(httpd_req_t *req) noexcept;

    /**
     * @brief 404 错误处理器：未匹配 GET 请求 302 重定向至登录页，非 GET 返回 404
     * @param req: HTTP 请求对象
     * @param err: httpd 错误码（HTTPD_404_NOT_FOUND）
     * @retval ESP_OK 响应已发送
     * @retval 其他 发送错误或关闭连接
     * @note 仅 httpd 线程调用，不访问模块可变业务状态。
     */
    static esp_err_t handleNotFound(httpd_req_t *req, httpd_err_code_t err) noexcept;
#endif

    /**
     * @brief `/ws` 握手完成回调（IDF v6.1 唯一连接通知）：分配会话代号并投递 kConnect
     * @param req: 已完成 101 升级的请求对象
     * @retval ESP_OK 已登记会话并投递 kConnect
     * @retval ESP_FAIL 会话满或控制队列无法为断开预留空间（httpd 将关闭连接）
     * @note 仅 httpd 线程调用，不访问模块业务状态。
     */
    static esp_err_t handleWsPostHandshake(httpd_req_t *req) noexcept;

    /**
     * @brief `/ws` 数据帧处理器：校验活跃会话、拒收分片/二进制/超长帧并入队 RX 邮箱
     * @param req: WebSocket 帧请求对象（IDF v6.1 握手不调用本函数）
     * @retval ESP_OK 已处理
     * @retval 其他 连接错误、未登记会话或协议违规关闭
     * @note 仅 httpd 线程调用，不直接读写模块业务状态。
     */
    static esp_err_t handleWs(httpd_req_t *req) noexcept;

    /**
     * @brief httpd 会话关闭回调：从 httpd 会话表移除并无损投递 kDisconnect，随后关闭套接字
     * @param hd: httpd 句柄
     * @param sockfd: 被关闭的套接字描述符
     * @note 仅 httpd 线程调用，不访问模块可变业务状态。
     */
    static void onHttpdClose(httpd_handle_t hd, int sockfd) noexcept;

    /**
     * @brief ESP 默认事件循环回调：以单个 32 位原子 CAS 更新 SoftAP 终端数与活动序号一致快照
     * @param arg: WebModule 实例指针
     * @param base: 事件基类（WIFI_EVENT）
     * @param eventId: 事件 ID
     * @param data: 事件载荷（未使用）
     * @note 在 sys_evt 任务调用，仅操作无锁原子变量。
     */
    static void onWifiEvent(void *arg, esp_event_base_t base, int32_t eventId, void *data) noexcept;

    // ---- WebModule.cpp（kLink 协议处理与状态机）----

    /**
     * @brief 消费 httpd 投递的连接/断开控制事件
     * @note 仅 kLink 任务调用，不阻塞。
     */
    void drainCtrlEvents() noexcept;

    /**
     * @brief 按套接字与会话代号精确查找已激活客户端槽位
     * @param fd: 套接字描述符
     * @param gen: 会话代号
     * @retval 槽位指针；未找到或代号不匹配返回 nullptr
     * @note 仅 kLink 任务调用。
     */
    [[nodiscard]] ClientSlot *findClient(int fd, uint32_t gen) noexcept;

    /**
     * @brief 为新连接的 WebSocket 客户端分配槽位（清理同 fd 旧槽位，初始化同步阶段）
     * @param fd: 新连接套接字描述符
     * @param gen: 新会话代号
     * @note 仅 kLink 任务调用。
     */
    void registerClient(int fd, uint32_t gen) noexcept;

    /**
     * @brief 注销已断开的 WebSocket 客户端并清空其工厂解锁状态与待发状态
     * @param fd: 已关闭套接字描述符
     * @param gen: 已关闭会话代号
     * @note 仅 kLink 任务调用。
     */
    void unregisterClient(int fd, uint32_t gen) noexcept;

    /**
     * @brief 优先冲刷全部客户端因发送背压暂存的必达帧（bye / ack / config）
     * @retval true 仍有必达帧等待发送
     * @retval false 所有必达帧均已入队
     * @note 仅 kLink 任务调用，不阻塞。
     */
    [[nodiscard]] bool pollPendingDeliveries() noexcept;

    /**
     * @brief 判断是否仍有任意客户端尚未完成初始 hello/config 排入或尚有未发出 ack
     * @retval true 应延后消费 RX 请求帧，保证 config 先于请求 ack 且不覆盖待发 ack
     * @retval false 可正常消费 RX 请求帧
     * @note 仅 kLink 任务调用。
     */
    [[nodiscard]] bool hasPendingCtrlBeforeRx() const noexcept;

    /**
     * @brief 判断是否仍有任意活跃客户端存在未入队的 ack 或 bye
     * @retval true 仍有待入队响应
     * @retval false 全部已入队
     * @note 仅 kLink 任务调用。
     */
    [[nodiscard]] bool hasPendingAckOrBye() const noexcept;

    /**
     * @brief 推进新连接客户端的 hello -> config -> 首次全量 status 推送
     * @param nowMs: 当前单调时间（ms）
     * @retval true 仍有客户端处于待同步阶段
     * @retval false 所有活跃客户端均已完成初始同步
     * @note 仅 kLink 任务调用，不阻塞。
     */
    [[nodiscard]] bool pollInitialSync(uint32_t nowMs) noexcept;
    /** @brief 依次同步 hello 与 4G 能力帧。 @param slot: 客户端。 @param[out] out: 帧缓冲。 @retval 是否已通过能力阶段。 */
    [[nodiscard]] bool syncCapabilities(ClientSlot &slot, std::span<char> out) noexcept;

    /**
     * @brief 从 RX 邮箱取出一条帧并按 ws-protocol.md 解析分派
     * @param nowMs: 当前单调时间（ms）
     * @retval true 本轮消费了一条帧（可能仍有积压）
     * @retval false RX 邮箱为空或因同步/背压暂缓消费
     * @note 仅 kLink 任务调用，不阻塞。
     */
    [[nodiscard]] bool pollRxFrame(uint32_t nowMs) noexcept;

    /**
     * @brief 处理已解析的 `unlock` 请求（常量时间比较 + 失败节流）
     * @param client: 请求来源客户端槽位
     * @param req: 解析后的请求
     * @param nowMs: 当前单调时间（ms）
     * @note 仅 kLink 任务调用。
     */
    void handleUnlockReq(ClientSlot &client, const web::Request &req, uint32_t nowMs) noexcept;

    /**
     * @brief 处理已解析的 `cmd` 请求
     * @param client: 请求来源客户端槽位
     * @param req: 解析后的请求
     * @param nowMs: 当前单调时间（ms）
     * @note 仅 kLink 任务调用。
     */
    void handleCmdReq(ClientSlot &client, const web::Request &req, uint32_t nowMs) noexcept;

    /** @brief 分派围栏、报警档案和浏览器校时。 @param client: 请求会话。 @param req: 已解析请求。 @retval true 命令已处理。 @note 仅 kLink，NVS 可能阻塞。 */
    [[nodiscard]] bool handleFenceCmd(ClientSlot &client, const web::Request &req) noexcept;

    /** @brief 请求退出配置模式，必要时先持久化 GGA 门控。 @param client: 请求会话。 @param id: 请求 ID。 @param nowMs: 开机毫秒。 @note 仅 kLink。 */
    void handleExitReq(ClientSlot &client, uint16_t id, uint32_t nowMs) noexcept;

    /** @brief 启动或加入 kNet 拉表。 @param client: 请求会话。 @param id: 请求 ID。 @param nowMs: 单调时钟。 @note 仅 kLink。 */
    void startTableRequest(ClientSlot &client, uint16_t id, uint32_t nowMs) noexcept;

    /** @brief 向原请求会话交付拉表结果。 @param nowMs: 单调时钟。 @note 仅 kLink。 */
    void pollTableRequest(uint32_t nowMs) noexcept;

    /** @brief 应答只读内存诊断。 @param client: 请求会话。 @param req: 已解析请求。 @note 仅 kLink，非 ISR。 */
    void sendDiag(ClientSlot &client, const web::Request &req) noexcept;

    /**
     * @brief 处理已解析的 `set` 请求
     * @param client: 请求来源客户端槽位
     * @param req: 解析后的请求
     * @param nowMs: 当前单调时间（ms）
     * @note 仅 kLink 任务调用。
     */
    void handleSetReq(ClientSlot &client, const web::Request &req, uint32_t nowMs) noexcept;

    /** @brief 记录本会话在途命令。 @param client: 会话。 @param reqId: 请求号。 @param ticket: 凭据。 @param kind: 请求类型。 @param nowMs: 时钟。 @note 仅 kLink。 */
    void trackRequest(const ClientSlot &client, uint16_t reqId, settings::Ticket ticket,
                      RequestKind kind, uint32_t nowMs) noexcept;

    /** @brief 投递维护命令并跟踪结果。 @param client: 会话。 @param reqId: 请求号。 @param owner: 目标模块。 @param verb: 命令字。 @param kind: 请求类型。 @param nowMs: 时钟。 @note 仅 kLink。 */
    void postMaintenance(ClientSlot &client, uint16_t reqId, settings::Owner owner, uint8_t verb,
                         RequestKind kind, uint32_t nowMs) noexcept;

    /** @brief 收取异步结果或取消超时请求。 @param nowMs: 时钟。 @note 仅 kLink。 */
    void pollInflight(uint32_t nowMs) noexcept;

    /**
     * @brief 采样状态并向已完成初始同步的客户端推送变化分组（为控制帧预留 TX 槽位）
     * @param nowMs: 当前单调时间（ms）
     * @note 仅 kLink 任务调用。
     */
    void pollStatusPush(uint32_t nowMs) noexcept;

    /** @brief 按轮询预算挑选本轮遥测发送目标。 @param budget: 可用发送槽位配额。 @param[out] targets: 按帧类型与客户端标记的发送矩阵。 @note 仅 kLink。 */
    void selectTelemetryTargets(size_t budget,
                                std::array<std::array<bool, kMaxWsClients>, 2U> &targets) noexcept;

    /** @brief 在状态推送后按可用 TX 槽位向订阅客户端发送遥测。 @note 仅 kLink。 */
    void pollTelemetryPush() noexcept;

    /** @brief 向已同步会话推送能力变化。 @retval 邮箱尚有待发能力帧。 @note 仅 kLink。 */
    [[nodiscard]] bool pollCapsPush() noexcept;

    /**
     * @brief 按需向一个客户端发送单独成帧的 spk 分组，并维护该客户端的 spk 基线与节流时刻
     * @param slot: 客户端槽
     * @param cur: 本轮状态快照
     * @param nowMs: 单调毫秒
     * @param encodeBuf: 编码缓冲
     * @retval true 本次已入队一帧
     * @note 仅 kLink，不阻塞；无变化或发送失败时保留旧基线，下轮重试。
     */
    [[nodiscard]] bool sendSpeakerStatus(ClientSlot &slot, const web_cfg::StatusSnapshot &cur,
                                         uint32_t nowMs, std::span<char> encodeBuf) noexcept;
    /**
     * @brief 状态节拍后的 spk 单独成帧推送：每拍最多一帧、客户端轮转、不占控制预留
     * @param cur: 本轮状态快照
     * @param nowMs: 单调毫秒
     * @param encodeBuf: 编码缓冲
     * @note 仅 kLink，不阻塞。
     */
    void pollSpeakerPush(const web_cfg::StatusSnapshot &cur, uint32_t nowMs,
                         std::span<char> encodeBuf) noexcept;
    /**
     * @brief 采样当前 `status` 快照到外供缓冲（含 1 Hz GGA 实际频率估算），避免大快照落 kLink 栈
     * @param nowMs: 当前单调时间（ms）
     * @param[out] snap: 待填充的状态快照（由调用方提供，位于 Wi-Fi 运行态）
     * @note 仅 kLink 任务调用。
     */
    void sampleStatus(uint32_t nowMs, web_cfg::StatusSnapshot &snap) noexcept;
    /** @brief 采样外置报警器快照到 `status.spk`。 @param nowMs: 单调毫秒。 @param[out] snap: 状态快照。 @note 仅 kLink。 */
    void sampleSpeakerStatus(uint32_t nowMs, web_cfg::StatusSnapshot &snap) noexcept;

    /** @brief 采样 GNSS 与差分来源状态。 @param nowMs: 开机毫秒。 @param[out] snap: 状态快照。 @note 仅 kLink。 */
    void sampleGnssStatus(uint32_t nowMs, web_cfg::StatusSnapshot &snap) noexcept;

    /**
     * @brief 发送单条 `ack` 帧到指定客户端；邮箱满时保留在槽位 pendingAck 中重试，绝不丢弃
     * @param client: 目标客户端槽位
     * @param reqId: 回显的请求 ID
     * @param error: 协议错误码
     * @note 仅 kLink 任务调用。
     */
    void sendAck(ClientSlot &client, uint16_t reqId, web::ErrorCode error) noexcept;

    /**
     * @brief 向全部已完成初始同步的客户端广播最新 `config` 帧；邮箱满时保留 pendingConfig 重试
     * @note 仅 kLink 任务调用。
     */
    void broadcastConfig() noexcept;

    /**
     * @brief 向全部活跃客户端安排 `bye` 帧并启动有界重启等待
     * @param kind: 重启类型（exit / idle / freset / ota，OTA 使用独立 HTTP 回执）
     * @param reasonText: 协议 `bye.reason` 文本
     * @param nowMs: 当前单调时间（ms）
     * @param idleActSeq: kind==kIdle 时记录排定时刻的站点活动序号，供提交前复核
     * @note 仅 kLink 任务调用。
     */
    void scheduleReboot(RebootKind kind, std::string_view reasonText, uint32_t nowMs,
                        uint32_t idleActSeq = 0U) noexcept;

    /** @brief 仲裁排定的主动退出，先取得重启权再确认。 @param nowMs: 单调时钟。 @note 仅 kLink。 */
    void commitPendingExit(uint32_t nowMs) noexcept;

    /**
     * @brief 复核空闲重启条件；若期间终端重连或活动序号前进则中止本次空闲重启
     * @param nowMs: 当前单调时间（ms）
     * @retval true 已中止空闲重启
     * @retval false 非空闲重启或仍满足空闲条件
     * @note 仅 kLink 任务调用。
     */
    [[nodiscard]] bool tryAbortIdleReboot(uint32_t nowMs) noexcept;

    /**
     * @brief 推进延迟重启：空闲回落前复核站点快照、等待 httpd 完成发送后切回蓝牙或重启
     * @param nowMs: 当前单调时间（ms）
     * @retval true 正在等待重启，调用方应跳过普通业务
     * @retval false 无待执行重启（或空闲重启因新连接被取消）
     * @note 仅 kLink 任务调用。
     */
    [[nodiscard]] bool pollPendingReboot(uint32_t nowMs) noexcept;

    /**
     * @brief 推进空闲计时，上传期间暂停，结束后重新计时
     * @param nowMs: 当前单调时间（ms）
     * @retval true 到期且已排定空闲重启
     * @retval false 本轮未排定空闲重启
     * @note 仅 kLink 调用，不阻塞。
     */
    [[nodiscard]] bool pollIdleExit(uint32_t nowMs) noexcept;

    AppContext *context_ = nullptr;
    Runtime *rt_ = nullptr;
    /**
     * @brief 在 httpd 任务切换 SoftAP，保留服务器供关机失败恢复
     * @param arg: WebModule 实例
     * @note 仅 httpd 线程，可在 Wi-Fi SDK 中阻塞。
     */
    static void onPowerModeWork(void *arg) noexcept;

    /** @brief 按需投递 SoftAP 切换请求。 @note 仅 kLink，非阻塞。 */
    void schedulePowerMode() noexcept;

    /** @brief 检查请求 Host 是否满足强制门户规范。 @param req: HTTP 请求。 @retval true 允许。 */
    [[nodiscard]] bool isCanonicalHost(httpd_req_t *req) const noexcept;

#if defined(CONFIG_RTK_WS_CONSOLE) && CONFIG_RTK_WS_CONSOLE
    /** @brief 注册 `/ws/console` 维护终端路由。 @retval ESP_OK 成功。 @note 仅启动任务。 */
    [[nodiscard]] esp_err_t registerConsoleHandler() noexcept;

    /** @brief 初始化维护公钥、序列号并启动 ws_cli 静态任务与输出 Tap。 @param serial: 设备名/SN。 @retval 初始化结果。 */
    [[nodiscard]] fw::Result initConsole(std::string_view serial) noexcept;

    /** @brief 从输出 Tap 调度 httpd 排空回调。 @param arg: WebModule 实例。 */
    static void scheduleConsoleDrainFromTap(void *arg) noexcept;

    /** @brief `/ws/console` 握手完成回调：校验单槽/限速/公钥并发送在线挑战 N 帧。
     * @param req: 已完成 101 升级的 HTTP 请求。 @retval ESP_OK 受理；ESP_FAIL 拒绝并关闭。 */
    static esp_err_t handleWsConsolePostHandshake(httpd_req_t *req) noexcept;

    /** @brief `/ws/console` Binary 帧入口：处理 A/R/C/S/H 帧。
     * @param req: WebSocket 帧请求。 @retval ESP_OK 已处理；其他值关闭连接。 */
    static esp_err_t handleWsConsole(httpd_req_t *req) noexcept;

    /** @brief httpd 关闭套接字时清理维护终端会话。 @param sockfd: 关闭的套接字。 */
    void onConsoleClose(int sockfd) noexcept;

    /** @brief httpd 工作项：按 O → E → L → D 优先级限帧排空维护终端输出。 */
    static void onConsoleDrainWork(void *arg) noexcept;

    /** @brief kLink 1 Hz 节拍调度 httpd 超时/丢弃检查。 @param nowMs: 当前单调时间。 */
    void pollConsoleTimeout(uint32_t nowMs) noexcept;

    /** @brief httpd 工作项：检查 15 s 认证超时与 45 s 空闲超时。 */
    static void onConsoleTickWork(void *arg) noexcept;

    /** @brief OTA 开始/结束时暂停或恢复维护终端 L 异步日志流。 @param paused: 是否暂停。 */
    void setConsoleOtaPaused(bool paused) noexcept;

    /** @brief 在 httpd 线程以 Close 1001 优雅关闭维护终端连接。 */
    void closeConsoleGoingAway() noexcept;

    /** @brief 从 kLink 投递 Close 1001 维护终端关断工作项。 */
    void scheduleConsoleGoingAway() noexcept;

    /** @brief httpd 工作项：执行 Close 1001 维护终端关断。 */
    static void onConsoleGoingAwayWork(void *arg) noexcept;
#endif

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    /** @brief 注册两条精确 OTA 路由。 @retval ESP_OK 注册成功。 @retval 其他 IDF 错误。 @note 仅启动任务，SoftAP 发射前。 */
    [[nodiscard]] esp_err_t registerOtaHandlers() noexcept;

    /** @brief 发送运行及另一槽的 OTA 信息。 @param req: HTTP 请求。 @retval ESP_OK 已应答。 @retval 其他 HTTPD 错误。 @note 仅 httpd。 */
    [[nodiscard]] static esp_err_t handleOtaInfo(httpd_req_t *req) noexcept;

    /** @brief 同步接收并写入镜像。 @param req: HTTP 请求。 @retval ESP_OK 已成功应答。 @retval 其他 HTTPD 关闭连接。 @note 仅 httpd，可阻塞。 */
    [[nodiscard]] static esp_err_t handleOtaPost(httpd_req_t *req) noexcept;

    /** @brief 验证并提交另一启动槽，回执后请求重启。 @param req: HTTP 请求。 @retval HTTPD 发送结果。 @note 仅 httpd，可阻塞。 */
    [[nodiscard]] static esp_err_t handleOtaRollback(httpd_req_t *req) noexcept;
#endif
};

/** @brief 擦除 auth/web 凭据记录。 @retval NVS 结果，缺失记录按成功处理。 */
[[nodiscard]] esp_err_t eraseWebAuthNvs() noexcept;

} // namespace app
