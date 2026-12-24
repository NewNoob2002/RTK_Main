// 链路模块独占会话、协议服务与 RX 调度状态。
// init 仅启动前；其余操作仅 kLink；均非 ISR。
#pragma once

#include "PairWindow.hpp"

#include <array>
#include <atomic>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

#include "AppConfig.hpp"
#include "def/RtcmDef.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if RTK_GNSS_ENABLED
#include "DevProtoNavGsv.h"
#include "core/services/GnssService.hpp"
#include "data/BaseRtcmRing.hpp"
#include "fw/FanoutRing.hpp"
#include "gnss/Types.hpp"
#endif
#include "demux/decoders/Rtcm3.hpp"
#include "demux/StaticDemux.hpp"
#include "spp/SppTransport.hpp"
#include "cli/Console.hpp"
#include "core/AlarmSource.hpp"
#include "core/CommandRouter.hpp"
#include "PhoneCompatService.hpp"
#include "core/LinkManager.hpp"
#include "core/LinkService.hpp"
#include "core/services/AlarmService.hpp"
#include "core/services/ConfigService.hpp"
#include "core/services/DeviceService.hpp"
#include "core/services/PairService.hpp"
#include "proto/DemuxFrame.hpp"
#include "settings/Types.hpp"
#include "SppServer.h"

namespace cellular {
struct NtripConfig;
} // namespace cellular

namespace app {
struct AppContext;
struct GnssStatus;
struct ModuleTestAccess;
struct NetConfigView;
/** 链路模块（kLink 执行器）：SPP 事件、分流器、路由与统计的唯一所有者；仅链路任务使用。 */
class BtLinkModule final {
public:
    /** @brief 写围栏报警状态并更新应用快照。 @param state: 0x40 状态。 @note 仅 kLink。 */
    void setFenceState(uint8_t state) noexcept;

    constexpr BtLinkModule() noexcept = default;
    /**
     * @brief 记录所属上下文，不初始化硬件或 RTOS
     * @param context: 所属应用上下文，生命周期须覆盖模块
     * @note 仅对象构造时调用，不分配、不阻塞；非 ISR。
     */
    constexpr explicit BtLinkModule(AppContext &context) noexcept : context_(&context) {}
    /**
     * @brief 绑定模块所属上下文
     * @param context: 所属应用上下文，生命周期须覆盖模块
     * @note 仅消费者启动前单线程调用；不分配、不阻塞，非 ISR。
     */
    void bindContext(AppContext &context) noexcept
    {
        context_ = &context;
    }
    ~BtLinkModule() = default;
    BtLinkModule(const BtLinkModule &) = delete;
    BtLinkModule &operator=(const BtLinkModule &) = delete;
    BtLinkModule(BtLinkModule &&) = delete;
    BtLinkModule &operator=(BtLinkModule &&) = delete;
    /**
     * @brief  原地构造链路服务并安装接收唤醒钩子
     * @retval fw::Result::kOk 成功；其他为失败原因（已记 E 级日志）
     * @note   启动前单线程，非 ISR，不分配堆。
     */
    [[nodiscard]] fw::Result init() noexcept;
    /**
     * @brief init 成功后仅 kLink 调用，非 ISR、非阻塞；发布快照，返回是否仍有 RX 积压。
     * @param nowMs: 当前单调时间（毫秒）
     * @retval true 尚有可处理积压
     * @retval false 无立即积压或模块未就绪
     */
    [[nodiscard]] bool poll(uint32_t nowMs) noexcept;
    /**
     * @brief init 成功后仅 kLink 调用，非 ISR；白名单清除可同步写 NVS，结果写入 result。
     * @param cmd: 待处理指令
     * @param[out] result: 执行结果输出
     * @note 仅所属模块执行器任务调用，非 ISR；涉及存储时可同步等待 NVS。
     */
    void onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept;

    /** @brief 安装 GAP 策略。 @note 启动任务在蓝牙初始化前调用。 */
    void installPairingPolicy() noexcept;

    /** @brief 查询配对窗口。 @param nowMs: 当前时间。 @retval 剩余时长及确认模式。 @note 可跨任务读取。 */
    [[nodiscard]] core::PairWindowStatus pairStatus(uint32_t nowMs) const noexcept
    {
        return pair_window_.snapshot(nowMs);
    }
    /**
     * @brief 仅 kLink，非 ISR；至多等待 maxMs，先处理生命周期事件。
     * @param maxMs: 最长等待时间（毫秒）
     * @note 仅 kLink 调用；可等待任务通知至 maxMs，非 ISR。
     */
    void wait(uint32_t maxMs) noexcept;
    /**
     * @brief 仅 kLink 或启动前，非 ISR；返回直推 RTCM 累计统计快照。
     * @retval 仅 kLink 写入的 RTCM 累计统计引用
     * @note 仅 kLink 或启动前读取，非 ISR，不阻塞。
     */
    [[nodiscard]] const RtcmLinkSnapshot &rtcmSnapshot() const noexcept
    {
        return rtcm_snapshot_;
    }

    /** @brief 读取当前对外上报的设备 SN（0x01/0x08 共用）。 @retval SN 视图。 @note 仅 kLink。 */
    [[nodiscard]] std::string_view deviceSn() const noexcept;

    /** @brief 更新内存中 DeviceInfo 的 SN（0x08 保存成功后同步）。 @param sn: 新 SN 视图。 @note 仅 kLink。 */
    void updateDeviceSn(std::string_view sn) noexcept;

    /** @brief 安排延迟 >=200 ms 的恢复出厂或重启（0x1E）。 @param factoryReset: 是否擦除用户 NVS。 @param reboot: 是否重启。 @param nowMs: 当前时钟。 @retval true 已安排。 @note 仅 kLink。 */
    [[nodiscard]] bool schedulePhoneReset(bool factoryReset, bool reboot, uint32_t nowMs) noexcept;

    /** @brief 暂停或恢复蓝牙接入并断开已存在的连接。 @param paused: 是否静默。 @note 仅 kLink，非 ISR。 */
    void setPowerPaused(bool paused) noexcept;

    /** @brief 查询已登记连接是否都已关闭。 @retval true 已无 SPP 会话。 @note 仅 kLink，非 ISR。 */
    [[nodiscard]] bool powerPauseDone() const noexcept;

    /**
     * @brief 查询是否仍有在途的手机设置异步凭据（供关机 kSave 阶段等待完成）
     * @retval true 有在途设置凭据
     * @retval false 无在途设置凭据
     * @note 仅 kLink 调用，不阻塞，非 ISR。
     */
    [[nodiscard]] bool hasPendingSettings() const noexcept
    {
        return hasPendingTicket(false);
    }

private:
    /** @brief 推进喇叭握手与状态变化。 @param now: 当前毫秒时钟。 @note 仅 kLink，不阻塞。 */
    void pollSpeaker(uint32_t now) noexcept;
    enum class PendingReset : uint8_t {
        kNone = 0,
        kReboot = 1,
        kFactory = 2,
        kWifiConfig = 3,
    };

    /** @brief 检查到期的 0x1E 恢复出厂或重启请求并执行。 @param nowMs: 当前时钟。 @note 仅 kLink。 */
    void pollPhoneReset(uint32_t nowMs) noexcept;
    /** @brief 0x28 到期：写入 kWifiConfig 单次启动记录并重启（不支持 Wi-Fi 的构建只记日志后返回，由调用方 esp_restart）。 @note 仅 kLink。 */
    static void restartIntoWifiConfig() noexcept;
    /** @brief 检测配置版本号变化并从 settings 同步 DeviceInfo.sn（0x01/0x02）。 @note 仅 kLink。 */
    void syncDeviceSn() noexcept;
    /** @brief 查询是否有手机兼容异步设置凭据在途。 @param localOnly: true 仅查同执行器凭据（height/snpn）。 @retval true 有在途凭据。 @note 仅 kLink。 */
    [[nodiscard]] bool hasPendingTicket(bool localOnly = false) const noexcept;
    /** @brief 构造 PhoneCompatService 回调表，将配置类操作接入 settings::Service。 @retval 手机兼容回调表。 @note 仅 init 调用。 */
    [[nodiscard]] core::services::PhoneCompatOps makePhoneCompatOps() noexcept;
    /** @brief 手机 0x45 读取外置报警器快照并按 97 B 布局编码。 @param ctx: BtLinkModule 指针。 @retval 97 B 应答载荷。 @note 仅 kLink。 */
    [[nodiscard]] static core::PhoneSpeakerStatus onReadSpeakerStatus(const void *ctx) noexcept;
    /** @brief 手机 0x24 读取天线高。 @param ctx: BtLinkModule 指针。 @retval 8 B 小端双精度。 */
    [[nodiscard]] static core::AntennaHeight onReadHeight(const void *ctx) noexcept;
    /** @brief 手机 0x24 异步投递天线高设置。 @param ctx: BtLinkModule 指针。 @param height: 8 B 小端字节。 @retval true 已投递。 */
    [[nodiscard]] static bool onStartHeight(void *ctx, const core::AntennaHeight &height) noexcept;
    /** @brief 手机 0x24 轮询天线高设置结果。 @param ctx: BtLinkModule 指针。 @retval 完成时返回成败。 */
    [[nodiscard]] static std::optional<bool> onHeightResult(const void *ctx) noexcept;
    /** @brief 手机 0x24 取消天线高在途凭据。 @param ctx: BtLinkModule 指针。 */
    static void onCancelHeight(void *ctx) noexcept;
    /** @brief 手机 0x33 查询接收机是否支持 PPP。 @param ctx: BtLinkModule 指针。 @retval true 支持。 */
    [[nodiscard]] static bool onPppSupported(const void *ctx) noexcept;
    /** @brief 手机 0x33 读取当前 PPP 开关。 @param ctx: BtLinkModule 指针。 @retval PPP 状态。 */
    [[nodiscard]] static bool onReadPpp(const void *ctx) noexcept;
    /** @brief 手机 0x33 异步投递 PPP 设置。 @param ctx: BtLinkModule 指针。 @param enabled: 开关值。 @retval true 已投递。 */
    [[nodiscard]] static bool onStartPpp(void *ctx, bool enabled) noexcept;
    /** @brief 手机 0x33 轮询 PPP 设置结果。 @param ctx: BtLinkModule 指针。 @retval 完成时返回成败。 */
    [[nodiscard]] static std::optional<bool> onPppResult(const void *ctx) noexcept;
    /** @brief 手机 0x33 取消 PPP 在途凭据。 @param ctx: BtLinkModule 指针。 */
    static void onCancelPpp(void *ctx) noexcept;
    /** @brief 手机 0x06 读取支持的星座能力掩码。 @param ctx: BtLinkModule 指针。 @retval 能力位图。 */
    [[nodiscard]] static uint8_t onSatCapsMask(const void *ctx) noexcept;
    /** @brief 手机 0x06 读取当前截止角与星座配置。 @param ctx: BtLinkModule 指针。 @retval 卫星配置。 */
    [[nodiscard]] static core::SatTrackConfig onReadSatConfig(const void *ctx) noexcept;
    /** @brief 手机 0x06 异步投递卫星配置。 @param ctx: BtLinkModule 指针。 @param cfg: 合法配置。 @retval true 已投递。 */
    [[nodiscard]] static bool onStartSatConfig(void *ctx, const core::SatTrackConfig &cfg) noexcept;
    /** @brief 手机 0x06 轮询卫星配置结果。 @param ctx: BtLinkModule 指针。 @retval 完成时返回成败。 */
    [[nodiscard]] static std::optional<bool> onSatConfigResult(const void *ctx) noexcept;
    /** @brief 手机 0x06 取消卫星配置在途凭据。 @param ctx: BtLinkModule 指针。 */
    static void onCancelSatConfig(void *ctx) noexcept;
    /** @brief 手机 0x08 读取当前 SN/PN。 @param ctx: BtLinkModule 指针。 @retval 32 B 组合字段。 */
    [[nodiscard]] static core::PhoneSnPn onReadSnPn(const void *ctx) noexcept;
    /** @brief 手机 0x08 异步投递 SN/PN 设置。 @param ctx: BtLinkModule 指针。 @param snPn: 32 B 组合字段。 @retval true 已投递。 */
    [[nodiscard]] static bool onStartSnPn(void *ctx, const core::PhoneSnPn &snPn) noexcept;
    /** @brief 手机 0x08 轮询 SN/PN 设置结果并同步内存 SN。 @param ctx: BtLinkModule 指针。 @retval 完成时返回成败。 */
    [[nodiscard]] static std::optional<bool> onSnPnResult(const void *ctx) noexcept;
    /** @brief 手机 0x08 取消 SN/PN 在途凭据。 @param ctx: BtLinkModule 指针。 */
    static void onCancelSnPn(void *ctx) noexcept;
    /** @brief 手机 0x08 读取 PN 与硬件比对结论位。 @param ctx: BtLinkModule 指针。 @retval HardwareReport::flags，未绑定上下文时回 0。 @note 仅 kLink。 */
    [[nodiscard]] static uint8_t onReadPnFlags(const void *ctx) noexcept;
#if RTK_GNSS_ENABLED
    /** @brief 手机 0x0A Nav 将最近的卫星表快照编码为 GSV。 @param ctx: BtLinkModule 指针。 @param[out] dst: 输出缓冲。 @retval 有效字节数，缺快照时为 0。 @note 仅链路任务，非 ISR。 */
    [[nodiscard]] static size_t onReadLatestGsv(const void *ctx, std::span<uint8_t> dst) noexcept;
#endif
    /** @brief 轮询组写。 @param ctx: 模块。 @retval 保存结果，尚未完成时为空。 */
    [[nodiscard]] static std::optional<core::PhoneGsmInfo>
    onReadGsm(const void *ctx, core::GsmReadMode mode) noexcept;
    [[nodiscard]] static bool onSetGsm(void *ctx, std::span<const uint8_t> raw, bool nav) noexcept;
    [[nodiscard]] static std::optional<bool> onGsmResult(const void *ctx) noexcept;
    static void onCancelGsm(void *ctx) noexcept;
    static std::optional<bool> onNtripResult(const void *ctx) noexcept;
    /** @brief 取消组写等待。 @param ctx: 模块。 */
    static void onCancelNtrip(void *ctx) noexcept;
    /** @brief 请求刷新并返回当前表缓存。 @param ctx: 模块。 @param[out] out: 应答。 @retval 长度。 */
    static size_t onNtripMounts(void *ctx, std::span<uint8_t> out) noexcept;
    static size_t pollNtripMounts(void *ctx, std::span<uint8_t> out) noexcept;
    static void cancelNtripMounts(void *ctx) noexcept;
    /** @brief 手机 0x12 读取 NTRIP 配置。 @param ctx: BtLinkModule 指针。 @retval 112 B 配置块。 */
    [[nodiscard]] static core::PhoneNtripConfig onReadNtrip(const void *ctx) noexcept;
    /** @brief 手机 0x12 投递配置组。 @param ctx: BtLinkModule 指针。 @param raw: 112 B 配置块。 @param nowMs: 单调毫秒。 @retval true 已登记。 */
    [[nodiscard]] static bool onSetNtrip(void *ctx, const core::PhoneNtripConfig &raw,
                                         uint32_t nowMs) noexcept;
    [[nodiscard]] static core::PhoneNtripReply onReadNtripV1(const void *ctx) noexcept;
    [[nodiscard]] static bool onSetNtripV1(void *ctx, std::span<const uint8_t> raw,
                                           uint32_t nowMs) noexcept;
    static void onRecordNtripError(void *ctx, uint8_t code) noexcept;
    [[nodiscard]] static bool applyPhoneNtrip(void *ctx, std::span<const uint8_t> raw,
                                              bool ext) noexcept;
    [[nodiscard]] static bool submitNtrip(BtLinkModule &self, const cellular::NtripConfig &cfg,
                                          bool ext) noexcept;
    /** @brief 手机 0x32 Nav 读取 JSON 服务器配置。 @param ctx: BtLinkModule 指针。 @retval 42 B 配置块。 */
    [[nodiscard]] static core::PhoneJsonServerConfig onReadJsonServer(const void *ctx) noexcept;
    /** @brief 手机 0x32 Nav 保存 JSON 服务器配置。 @param ctx: BtLinkModule 指针。 @param cfg: 42 B 配置块。 @param nowMs: 去抖起点。 @retval true 已登记。 */
    [[nodiscard]] static bool onSetJsonServer(void *ctx, const core::PhoneJsonServerConfig &cfg,
                                              uint32_t nowMs) noexcept;
    /** @brief 手机 0x32 v1 读取配置与 HTTP(S)/TLS/CA 状态。 @param ctx: BtLinkModule 指针。 @retval 52 B 应答负载。 @note 仅 kLink。 */
    [[nodiscard]] static core::PhoneJsonServerReply onReadJsonServerV1(const void *ctx) noexcept;
    /** @brief 手机 0x32 v0/v1 保存配置并按需触发 HTTP(S) 连接测试或中止。 @param ctx: BtLinkModule 指针。 @param raw: 校验后负载。 @param nowMs: 去抖起点。 @param[out] deferred: true 表示需等待 kNet 异步结果。 @retval true 已受理。 @note 仅 kLink。 */
    [[nodiscard]] static bool onSetJsonServerV1(void *ctx, std::span<const uint8_t> raw,
                                                uint32_t nowMs, bool &deferred) noexcept;
    /** @brief 查询 0x32 v1 异步动作结果。 @param ctx: BtLinkModule 指针。 @retval 完成时返回成败。 @note 仅 kLink。 */
    [[nodiscard]] static std::optional<bool> onJsonServerResult(const void *ctx) noexcept;
    /** @brief 撤销 0x32 v1 异步等待。 @param ctx: BtLinkModule 指针。 @note 仅 kLink。 */
    static void onCancelJsonServer(void *ctx) noexcept;
    /** @brief 记录 0x32 帧级拒绝错误码。 @param ctx: BtLinkModule 指针。 @param code: 0x32 conn_error 码。 @note 仅 kLink。 */
    static void onRecordJsonServerError(void *ctx, uint8_t code) noexcept;
    /** @brief 编码 0x33 Nav 查询应答。 @param ctx: 蓝牙模块。 @retval 含 CA/状态/TLS 扩展的 94 B 负载。 @note 仅 kLink。 */
    [[nodiscard]] static core::PhoneThingsboardReply onReadThingsboard(const void *ctx) noexcept;
    /** @brief 投递 0x33 Nav 组写。 @param ctx: 蓝牙模块。 @param raw: 已校验长度和版本的设置负载。 @retval true 已排队。 @note 仅 kLink。 */
    [[nodiscard]] static bool onSetThingsboard(void *ctx, std::span<const uint8_t> raw) noexcept;
    /** @brief 查询 0x33 Nav 组写结果。 @param ctx: 蓝牙模块。 @retval 提交结果，待完成时为空。 @note 仅 kLink。 */
    [[nodiscard]] static std::optional<bool> onThingsboardResult(const void *ctx) noexcept;
    /** @brief 撤销 0x33 Nav 组写等待。 @param ctx: 蓝牙模块。 @note 仅 kLink。 */
    static void onCancelThingsboard(void *ctx) noexcept;
    /** @brief 记录 0x33 帧级拒绝错误码。 @param ctx: 蓝牙模块。 @param code: 0x33 mqtt_error 码。 @note 仅 kLink。 */
    static void onRecordThingsboardError(void *ctx, uint8_t code) noexcept;
    /** @brief 手机 0x1E 登记延迟恢复出厂或重启。 @param ctx: BtLinkModule 指针。 @param factoryReset: 是否擦除用户 NVS。 @param reboot: 是否重启。 @param nowMs: 当前时钟。 @retval true 已受理。 */
    [[nodiscard]] static bool onScheduleReset(void *ctx, bool factoryReset, bool reboot,
                                              uint32_t nowMs) noexcept;
    /** @brief 手机 0x28 查询本构建是否带 Wi-Fi 网页配置。 @param ctx: 未用。 @retval true 支持。 */
    [[nodiscard]] static bool onWifiConfigSupported(const void *ctx) noexcept;
    /** @brief 手机 0x28 登记延迟重启进入 Wi-Fi 网页配置。 @param ctx: BtLinkModule 指针。 @param nowMs: 当前时钟。 @retval true 已受理。 */
    [[nodiscard]] static bool onScheduleWifiConfig(void *ctx, uint32_t nowMs) noexcept;
    friend struct ModuleTestAccess;
    using SessionDemux = demux::StaticDemux<proto::demux_frame::kDecoder, demux::rtcm3::kDecoder>;
    static constexpr uint8_t kProductIndex = SessionDemux::indexOf<proto::demux_frame::kDecoder>();
    static constexpr uint8_t kRtcmIndex = SessionDemux::indexOf<demux::rtcm3::kDecoder>();
    static constexpr size_t kRxChunkBytes = kLinkRxBufBytes;
    static constexpr size_t kRxBudgetBytes = kLinkRxBufBytes;
    class SessionSink final : public demux::Sink {
    public:
        constexpr SessionSink() noexcept = default;
        /**
         * @brief 把本 sink 绑定到模块实例
         * @param owner: owner 见调用点
         * @param handle: 会话句柄
         * @retval 无返回值（嵌套类方法的返回类型解析限制，此处显式标注 void）
         * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
         */
        void bind(BtLinkModule &owner, core::SessionHandle handle) noexcept;
        void onFrame(const demux::Decoder &decoder, uint8_t index,
                     std::span<const uint8_t> wire) noexcept override;
        /**
         * @brief 查询本会话分流 sink 是否仍可用
         * @retval true 尚未标记异常
         * @retval false 已标记异常
         * @note 仅 kLink，非 ISR，不阻塞。
         */
        [[nodiscard]] bool healthy() const noexcept
        {
            return !unhealthy_;
        }

    private:
        BtLinkModule *owner_ = nullptr;
        core::SessionHandle handle_ = 0;
        bool unhealthy_ = false;
    };
    struct SessionEntry {
        bool used = false;
        core::SessionHandle handle = 0;
        core::BtAddr addr{};
        bool drainPending = false;
        std::array<uint8_t, kRxChunkBytes> rx{};
        size_t rxOffset = 0;
        size_t rxSize = 0;
        std::optional<SessionSink> sink{};
        std::optional<SessionDemux> demux{};
        bool demuxReady = false;
        bool navPrewarmed = false;
        // 分流器累计统计的上报基线，仅 kLink 读写；会话复用时归零。
        uint32_t seenResyncs = 0;
        uint32_t seenUnknown = 0;
    };
    static_assert(std::is_trivially_destructible_v<SessionSink>,
                  "SessionSink must be trivially destructible");
    static_assert(std::is_trivially_destructible_v<SessionDemux>,
                  "SessionDemux must be trivially destructible");
    static_assert(std::is_trivially_destructible_v<spp::SppTransport>,
                  "SppTransport must be trivially destructible");

    /**
     * @brief 按句柄查找会话槽
     * @param handle: 会话句柄
     * @retval 返回对象指针，可能为空
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    [[nodiscard]] SessionEntry *sessionFind(core::SessionHandle handle) noexcept;
    /**
     * @brief  会话关闭：中止该会话的分流器并清除记录
     * @param  handle: 会话句柄；未记录时只忽略
     * @note   仅 kLink 调用。
     */
    void sessionForget(core::SessionHandle handle) noexcept;
    /**
     * @brief  会话打开：分配表项、记录对端地址并初始化分流器
     * @param  handle: 会话句柄
     * @param  addr: 对端蓝牙地址
     * @note   仅 kLink 调用；表满或分流器初始化失败记 W 级日志，该会话不解析。
     */
    void sessionRecord(core::SessionHandle handle, const core::BtAddr &addr) noexcept;
    /**
     * @brief 取得已原地构造的链路服务
     * @retval 当前链路服务引用
     * @note 仅 kLink；须 init 成功，不阻塞，非 ISR。
     */
    [[nodiscard]] core::LinkService &linkService() noexcept;
    /**
     * @brief 把白名单变更标记落库
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void collectWhitelistDirty() noexcept;

    /** @brief 恢复链路策略和白名单，绑定配对与写入准入。 @note 仅启动，非 ISR。 */
    void initLinkManager() noexcept;

    /** @brief 配置 Nav GSV 与围栏应答钩子。 @note 仅启动，非 ISR。 */
    void configureNavGsvReply() noexcept;

    /** @brief 登记协议白名单写入至交给 Storage。 @param context: 当前模块实例。 @retval true 已获准。 @note 仅 kLink。 */
    [[nodiscard]] static bool admitWhitelistChange(void *context) noexcept;
    /**
     * @brief 处理一条 SPP 事件（按类型分发）
     * @param evt: SPP 事件
     * @param nowMs: 单调毫秒时间戳
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void handleEvent(const spp_server_evt_t &evt, uint32_t nowMs) noexcept;
    /**
     * @brief 处理 SPP 会话打开事件
     * @param evt: SPP 事件
     * @param nowMs: 单调毫秒时间戳
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void handleOpen(const spp_server_evt_t &evt, uint32_t nowMs) noexcept;
    /**
     * @brief 处理 SPP 会话关闭事件
     * @param handle: 会话句柄
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void handleClose(core::SessionHandle handle) noexcept;
    /**
     * @brief 处理 SPP 收到的数据事件
     * @param handle: 会话句柄
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void handleData(core::SessionHandle handle) noexcept;
    /**
     * @brief 处理一帧 RTCM（转发给会话与统计）
     * @param handle: 会话句柄
     * @param wire: wire 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void handleRtcmFrame(core::SessionHandle handle, std::span<const uint8_t> wire) noexcept;
    /**
     * @brief 处理生命周期事件并检查会话是否可继续读取
     * @param nowMs: 当前时间（毫秒）
     * @retval true 至少一个会话有可处理的 RX 或待发送应答
     * @retval false 没有就绪会话
     * @note 仅 kLink，非 ISR，不阻塞。
     */
    [[nodiscard]] bool pollAndCheckReady(uint32_t nowMs) noexcept;
    /**
     * @brief 把 SPP 接收通知转发给链路任务
     * @param ctx: 指向 BtLinkModule 的回调上下文
     * @note SPP 任务回调，非 ISR；只发任务通知，不解析、不阻塞。
     */
    static void onRxWake(void *ctx) noexcept;
    /**
     * @brief 按每轮预算轮询会话并消费 SPP 接收数据
     * @param roundStartMs: roundStartMs 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void drainRx(uint32_t roundStartMs) noexcept;
    /**
     * @brief 按本轮预算消费一个会话
     * @param entry: 当前会话状态
     * @param index: 会话槽下标
     * @param budget: 本轮剩余字节预算，按消费扣减
     * @param roundStartMs: 本轮开始时间（毫秒）
     * @retval true 仍有待消费数据
     * @retval false 本会话读空、异常或暂停
     * @note 仅 kLink，非 ISR，不阻塞。
     */
    [[nodiscard]] bool drainSession(SessionEntry &entry, size_t index, size_t &budget,
                                    uint32_t roundStartMs) noexcept;
    /**
     * @brief  从会话 RX 取一块字节喂给分流器
     * @param  entry: 会话表项
     * @param[in,out] budget: 本轮剩余字节预算，按实际消费扣减
     * @param  roundStartMs: 本轮开始时间（ms），用于超时判断
     * @retval true 还有积压可继续读
     * @retval false 已读空或分流器已停止
     */
    [[nodiscard]] bool feedOne(SessionEntry &entry, size_t &budget, uint32_t roundStartMs) noexcept;
    /**
     * @brief 把会话与 RTCM 流通道对齐
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void syncStream() noexcept;
#if RTK_GNSS_ENABLED
    [[nodiscard]] bool streamNeedsSync() const noexcept;
#endif
    /**
     * @brief 发布链路、会话、报警与统计快照（每轮一次，顺序固定）
     * @param nowMs: 本次快照时间
     * @note 仅 kLink 任务；非阻塞、非 ISR。
     */
    void publishLink(uint32_t nowMs) noexcept;
    /**
     * @brief 发布链路策略/配对/白名单快照
     * @param nowMs: 本次快照时间
     * @note 仅 kLink 任务；非阻塞、不分配堆。
     */
    void publishLinkStatus(uint32_t nowMs) noexcept;
    /**
     * @brief 发布当前会话表（句柄、角色、对端地址）
     * @note 仅 kLink 任务；只读会话表，非阻塞。
     */
    void publishSessions() noexcept;
    /**
     * @brief 发布报警状态；无报警时写空快照
     * @note 仅 kLink 任务；非阻塞。
     */
    void publishAlarmState() noexcept;
    /**
     * @brief 发布发送、心跳与分流统计（顺序与基线一致）
     * @note 仅 kLink 任务；spp_server_*_stats 只读快照，非阻塞。
     */
    void publishStats() noexcept;
    /**
     * @brief 汇总各会话分流器统计并在增量变化时上报重同步/未知字节
     * @note 仅 kLink 任务；每轮取一次增量，避免在逐字节 feed 路径上读统计。
     */
    void publishDemuxStats() noexcept;
    /**
     * @brief 处理 RTCM 复位请求（版本号变化时清空转发器与解复用器）
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void applyRtcmReset() noexcept;
    /**
     * @brief 判断当前是否满足 Nav 4G 待机探测门控（0x09 与首帧预热共用）
     * @param cfg: 当前 4G 配置视图
     * @retval true 蜂窝可用、4G 未启用、允许 Nav 探测且 NetModule 已在位
     * @retval false 任一门控条件不满足
     * @note 仅 kLink，非 ISR，不阻塞，不分配堆。
     */
    [[nodiscard]] bool navProbeGated(const NetConfigView &cfg) const noexcept;
    /**
     * @brief PHONE 会话收到 Nav 帧时在门控通过后非阻塞触发 4G 待机预热（每会话仅一次）
     * @param handle: 来源会话句柄
     * @param wire: 已通过分流校验的完整产品帧
     * @note 仅 kLink，非 ISR，不阻塞，不分配堆；门控不满足时不置位，后续帧配置变化后仍可触发；
     *       门控通过并投递后即置位，NetModule 冷却期（QPOWD 后）拒绝的请求不重试，属已知限制。
     */
    void maybePrewarmNavLte(core::SessionHandle handle, std::span<const uint8_t> wire) noexcept;
    /**
     * @brief ALARM 会话的 0x41 心跳旁路记录（含冻结解码器不解析的 v2 power_flags）
     * @param handle: 来源会话句柄
     * @param wire: 已通过分流校验的完整产品帧
     * @note 仅 kLink，非 ISR，不阻塞，不分配堆；只读帧，不改变路由与应答。
     */
    void observeSpeakerFrame(core::SessionHandle handle, std::span<const uint8_t> wire) noexcept;
    /**
     * @brief 由会话、HELLO、心跳与参数状态合成外置报警器快照，变化时写数据中心
     * @param now: 单调毫秒
     * @note 仅 kLink，不阻塞，不分配堆。
     */
    void publishSpeakerStatus(uint32_t now) noexcept;
#if RTK_GNSS_ENABLED
    /**
     * @brief 把 GNSS 定位状态同步到 DataCenter（供对端查询）
     * @param nowMs: 单调毫秒时间戳
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void syncGnssInfo(uint32_t nowMs) noexcept;
    void syncGnssOutput(const GnssStatus &status) noexcept;
    /**
     * @brief 把 GNSS 流绑定会话标记为待重绑并清零默认直传与显式订阅
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void resetGnssStreamSession() noexcept;
    /**
     * @brief 返回当前生效的接收机支持语句位图（未探测前按默认能力集回退）
     * @retval bit 0..6 对应 gnss::OutputMsg；不修改状态。
     * @note 仅 kLink，非 ISR，不阻塞。
     */
    [[nodiscard]] uint32_t effectiveSupportedMask() const noexcept;
    /**
     * @brief 汇总默认直传与显式订阅位图并同步到 App 环与跨任务订阅状态
     * @note 仅 kLink，非 ISR，不阻塞；更新读者周期与掩码。
     */
    void applyGnssStreamMask() noexcept;
    /**
     * @brief 新 PHONE 会话建立时立即开启默认 NMEA 直传（无需等待首帧）
     * @param handle: 新建立的 PHONE 会话句柄
     * @note 仅 kLink，非 ISR，不阻塞。
     */
    void onPhoneSessionOpen(core::SessionHandle handle) noexcept;
    /**
     * @brief PHONE 会话收到产品帧时检查 Nav 首帧（sender==0x00），若未显式订阅则关闭默认直传
     * @param handle: 来源会话句柄
     * @param wire: 已通过分流校验的完整产品帧
     * @note 仅 kLink，非 ISR，不阻塞。
     */
    void onPhoneProductFrame(core::SessionHandle handle, std::span<const uint8_t> wire) noexcept;
    /**
     * @brief 帧派发后复核当前 PHONE 会话角色；若已转为 ALARM（HELLO 配对）则关闭直传
     * @param handle: 来源会话句柄
     * @note 仅 kLink，非 ISR，不阻塞。
     */
    void recheckPhoneSessionRole(core::SessionHandle handle) noexcept;
    static constexpr size_t kGnssRouteTables = 3U;
    [[nodiscard]] std::array<core::RouteTable, kGnssRouteTables>
    gnssRoutes(core::services::GnssService &service) noexcept;
    static core::DispatchResult onSatsRequest(void *context, const proto::FrameView &frame,
                                              uint32_t nowMs, core::Reply &reply) noexcept;
    static void onGnssReady(void *context) noexcept;
    static void copyGnssChunk(const fw::FanoutView &view, std::span<uint8_t> dst,
                              size_t offset) noexcept;
    static size_t onPhonePull(void *context, uint8_t *dst, size_t cap) noexcept;
    /**
     * @brief 读取一次 GNSS 最新语句查询
     * @param ctx: BtLinkModule 实例
     * @param msgId: 协议消息号
     * @param[out] dst: 字节输出；失败不变
     * @retval 空结果 上下文为空、消息未知或没有缓存
     * @retval ok=true 已复制最新帧
     * @retval oversize=true 帧超过查询或目标容量
     * @note 仅 kLink，缓存内部加锁，非 ISR，不阻塞。
     */
    static core::services::GnssQueryResult onGnssQuery(void *ctx, uint16_t msgId,
                                                       std::span<uint8_t> dst) noexcept;
    /**
     * @brief 处理对端的 GNSS 输出掩码设置
     * @param ctx: cli 上下文（未用）
     * @param mask: mask 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    static void onGnssMask(void *ctx, uint32_t mask) noexcept;
#endif
    /**
     * @brief 执行 alarm set 命令
     * @param cmd: cmd 见调用点
     * @param[out] result: result 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void setAlarm(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief 执行 whitelist clear 命令
     * @param[out] result: result 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void clearWhitelist(fw::CommandResult &result) noexcept;
    /**
     * @brief 执行白名单增删命令
     * @param cmd: cmd 见调用点
     * @param add: add 见调用点
     * @param[out] result: result 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void editWhitelist(const fw::Command &cmd, bool add, fw::CommandResult &result) noexcept;
    /**
     * @brief 把白名单写入 NVS
     * @param[out] result: result 见调用点
     * @note 仅启动期或 kLink 串行路径，非 ISR；不分配堆。
     */
    void persistWhitelist(fw::CommandResult &result) noexcept;

    static_assert(std::is_trivially_destructible_v<core::AlarmSource>,
                  "AlarmSource must be trivially destructible");

    /**
     * @brief 取得已绑定的应用上下文
     * @retval 模块所属上下文引用
     * @note 仅模块所属任务调用；须已 bindContext，非 ISR，不阻塞。
     */
    [[nodiscard]] AppContext &ctx() noexcept
    {
        return *context_;
    }

    AppContext *context_ = nullptr;
    uint32_t last_tick_ms_ = 0;
    uint32_t reset_version_ = 0;
    uint32_t round_start_ms_ = 0;
    DemuxStats retired_demux_{};
    core::LinkManager link_manager_{};
    core::PairWindow pair_window_{};
    unsigned whitelistAdmissions_ = 0U;

    /** @brief 处理控制台开窗请求。 @param cmd: 窗口参数。 @param result: 操作结果。 @note 仅 kLink。 */
    void openPairing(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    std::optional<core::AlarmSource> alarm_{};
    std::optional<spp::SppTransport> transport_{};
    core::SessionHandle stream_handle_ = 0;
    // optional 在 init 按依赖次序原地构造，生命周期覆盖整个运行期，不分配堆。
    std::optional<core::services::DeviceService> device_service_{};
    std::optional<core::services::ConfigService> config_service_{};
    std::optional<core::services::AlarmService> alarm_service_{};
    std::optional<core::services::PairService> pair_service_{};
#if RTK_GNSS_ENABLED
    std::optional<core::services::GnssService> gnss_service_{};
    uint8_t gnss_reader_id_ = 0U;
    bool gnss_reader_attached_ = false;
    core::SessionHandle phone_session_handle_ = 0U;
    uint32_t phone_session_epoch_ = 0U;
    uint32_t stream_session_epoch_ = 0U;
    bool stream_lifecycle_changed_ = false;
    bool gnss_default_push_ = false;
    bool gnss_explicit_sub_ = false;
    bool gnss_supported_known_ = false;
    uint32_t gnss_supported_mask_ = 0U;
    uint32_t gnss_applied_mask_ = 0U;
    std::array<uint32_t, ::gnss::kOutputMsgCount> gnss_module_periods_{};
    fw::FanoutView pull_view_{}; // 仅 spp_worker 在已登记的发送轮内访问。
    size_t pull_offset_ = 0U;
    size_t pull_size_ = 0U;
#endif
    core::services::PhoneCompatService phone_compat_{};
    struct ThingsboardSetErr {
        uint8_t code = 0U;
        uint8_t step = 0U;
        bool wasOnline = false;
        uint32_t errorAt = 0U;
        uint32_t connects = 0U;
        int32_t error = 0;
    };
    struct JsonServerSetErr {
        uint8_t code = 0U;
        uint32_t httpVersion = 0U;
    };
    // PhoneCompatOps 异步设置凭据，仅 kLink 读写；poll 回调仅读 const void*，此处按逻辑状态管理。
    // seq == 0 即无效凭据，显式全零初值避免拖累 AppContext 落入 .data。
    mutable settings::Ticket height_ticket_{.seq = 0U, .slot = 0U};
    mutable settings::Ticket ntrip_ticket_{.seq = 0U, .slot = 0U};
    mutable settings::Ticket thingsboard_ticket_{.seq = 0U, .slot = 0U};
    mutable rtos::Ticket json_http_ticket_{.seq = 0U, .slot = 0U};
    mutable ThingsboardSetErr thingsboard_set_err_{};
    mutable JsonServerSetErr json_set_err_{};
    mutable uint8_t ntrip_set_err_ = 0U; // 仅 kLink，后续 SET 保存成功才清零。
    bool ntrip_rejected_while_pending_ = false;
    mutable settings::Ticket gsm_ticket_{.seq = 0U, .slot = 0U};
    uint32_t table_ticket_ = 0U;
    uint8_t table_waiters_ = 0U;
    mutable settings::Ticket ppp_ticket_{.seq = 0U, .slot = 0U};
    mutable settings::Ticket sat_ticket_{.seq = 0U, .slot = 0U};
    mutable settings::Ticket snpn_ticket_{.seq = 0U, .slot = 0U};
    bool powerPaused_ = false;
    /** @brief 按请求投递或轮询扫描模式，失败时限频重试。 @param nowMs: 单调时钟。 @note 仅 kLink。 */
    void applyPowerScanMode(uint32_t nowMs) noexcept;

    bool scanSubmittedPaused_ = false;
    bool scanPending_ = false;
    bool scanFailed_ = false;
    uint32_t scanFailedMs_ = 0U;
    PendingReset pending_reset_ = PendingReset::kNone;
    uint32_t pending_reset_at_ms_ = 0U;
    uint32_t last_config_rev_ = 0U;
    core::CommandRouter router_{};
    std::optional<core::LinkService> service_{};
    std::array<SessionEntry, kMaxSessions> sessions_{};
    size_t rx_cursor_ = 0;
    RtcmLinkSnapshot rtcm_snapshot_{};
    std::atomic<TaskHandle_t> wake_task_{nullptr};
#if RTK_GNSS_ENABLED
    static_assert(std::is_trivially_destructible_v<::gnss::Fix>,
                  "gnss::Fix must be trivially destructible");
    uint32_t gnss_fix_version_ = 0;
    uint32_t gnss_status_version_ = 0;
    uint32_t gnss_sn_version_ = 0U;
    std::optional<::gnss::Fix> cached_gnss_fix_{};
    std::atomic<uint32_t> base_rtcm_frames_{0U};
    std::atomic<uint32_t> base_rtcm_bytes_{0U};
    uint32_t base_rtcm_frames_base_ = 0U;
    uint32_t base_rtcm_bytes_base_ = 0U;
    uint32_t base_rtcm_ring_drop_base_ = 0U;
#if !defined(ESP_PLATFORM) || !RTK_FENCE_ENABLED
    std::array<uint8_t, DEV_PROTO_NAV_GSV_MAX_FRAME> tx_frame_scratch_{};
#endif
#endif
};
/**
 * @brief 取得链路命令表
 * @retval 固件生命周期有效的静态只读表视图
 * @note 启动任务登记时读取；不分配、不阻塞，非 ISR。
 * @note 链路模块的只读控制台命令表（bt/alarm）；静态存储，进程期有效。
 */
[[nodiscard]] std::span<const cli::Cmd> linkCmds() noexcept;
} // namespace app
