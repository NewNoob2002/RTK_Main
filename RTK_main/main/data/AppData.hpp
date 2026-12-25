// 应用上下文拥有的共享主题与跨任务锁。
// init 仅启动前调用；绑定后各 Slot 支持跨任务读写，非 ISR。
#pragma once

#include "DevProtoAlarmV2.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>

#include "fw/Atomic.hpp"
#include "cellular/Types.hpp"
#include "settings/Types.hpp"
#include "fw/FanoutRing.hpp"
#include "fw/Command.hpp"
#include "fw/Slot.hpp"
#include "fw/Status.hpp"
#include "AppConfig.hpp"
#if RTK_GNSS_ENABLED
#include "data/BaseRtcmRing.hpp"
#include "data/GnssAppRing.hpp"
#include "data/GnssFix.hpp"
#include "data/GnssOutput.hpp"
#include "def/GnssDef.hpp"
#include "def/GnssSubDef.hpp"
#endif
#include "def/FenceAlarmSnapshot.hpp"
#include "def/LinkDef.hpp"
#include "def/NetDef.hpp"
#include "def/NetLostConfig.hpp"
#if RTK_N2K_ENABLED
#include "def/N2kDef.hpp"
#endif
#include "def/PairPolicy.hpp"
#include "def/SpeakerControl.hpp"
#include "cellular/RtcmArbiter.hpp"
#include "def/OledDef.hpp"
#include "def/OledAlarm.hpp"
#include "def/OtaDef.hpp"
#include "def/RtcmDef.hpp"
#include "def/StorageDef.hpp"
#include "def/SystemDef.hpp"
#include "def/TimeDef.hpp"
#include "modules/rtcm/RtcmForwarder.hpp"
#include "PhoneCompatService.hpp"

namespace app::data {

/** 零初值延迟槽包装：静态存储落 .bss，在 DataCenter::init() 时原地构造并绑定锁（ADR-0011 §7）。 */
template <typename T> class ZeroInitSlot {
public:
    static_assert(std::is_trivially_copyable_v<T>, "ZeroInitSlot<T> 需要可平凡拷贝的 T");
    static_assert(sizeof(T) <= fw::kMaxSlotBytes, "ZeroInitSlot<T> 过大会拉长临界区");

    constexpr ZeroInitSlot() noexcept = default;
    /**
     * @brief 构造延迟槽并绑定跨任务锁
     * @param lock: 跨任务同步操作表
     * @note 仅启动前单线程调用，不阻塞，非 ISR。
     */
    void bindLock(fw::LockOps lock) noexcept
    {
        lock_ = lock;
        if (!value_.has_value()) {
            value_.emplace();
        }
    }
    /**
     * @brief 更新槽内容；未绑定锁前自动原地构造（与 fw::Slot 单测行为一致）
     * @param value: 待转换或写入的值
     * @note 绑定后支持跨任务调用，内部加锁，非 ISR。
     */
    void write(const T &value) noexcept
    {
        const fw::LockGuard guard(lock_);
        value_.emplace(value);
        ++version_;
    }
    /**
     * @brief 读取槽快照，未构造时返回零初值
     * @retval 槽快照；未绑定时为 T{}
     * @note 绑定后支持跨任务调用，内部加锁，非 ISR。
     */
    [[nodiscard]] T read() const noexcept
    {
        const fw::LockGuard guard(lock_);
        return value_.has_value() ? *value_ : T{};
    }
    /**
     * @brief 读取槽快照，未构造时返回零初值
     * @param[out] versionOut: 版本输出；未构造时置 0
     * @retval 槽快照；未绑定时为 T{}
     * @note 绑定后支持跨任务调用，内部加锁，非 ISR。
     */
    [[nodiscard]] T read(uint32_t &versionOut) const noexcept
    {
        const fw::LockGuard guard(lock_);
        if (!value_.has_value()) {
            versionOut = 0U;
            return T{};
        }
        versionOut = version_;
        return *value_;
    }
    /**
     * @brief 将槽内容直接拷贝到调用方缓冲，避免在调用栈上为大对象产生额外临时副本
     * @param[out] out: 接收快照的目标对象；仅返回 true 时写入
     * @retval true 槽已构造并完成拷贝
     * @retval false 槽尚未构造，out 保持不变
     * @note 绑定后支持跨任务调用，内部加锁，非 ISR。
     */
    [[nodiscard]] bool readInto(T &out) const noexcept
    {
        const fw::LockGuard guard(lock_);
        if (!value_.has_value()) {
            return false;
        }
        out = *value_;
        return true;
    }
    /**
     * @brief 读取槽版本号
     * @retval 当前版本；未构造时为 0
     * @note 绑定后支持跨任务调用，内部加锁，非 ISR。
     */
    [[nodiscard]] uint32_t version() const noexcept
    {
        const fw::LockGuard guard(lock_);
        return value_.has_value() ? version_ : 0U;
    }

private:
    fw::LockOps lock_{};
    std::optional<T> value_{};
    uint32_t version_ = 0U;
};

/** 裁剪模块使用的零开销占位槽：保持读者无需条件编译，不占 .bss。 */
template <typename T, int Tag = 0> struct EmptySlot {
    constexpr EmptySlot() noexcept = default;
    /** @brief 空实现：裁剪模块不绑定锁。 @param lock: 忽略的锁操作表。 */
    constexpr void bindLock([[maybe_unused]] fw::LockOps lock) noexcept {}
    /** @brief 空实现：裁剪模块忽略写入。 @param value: 忽略的待写入值。 */
    constexpr void write([[maybe_unused]] const T &value) noexcept {}
    /** @brief 读取零初值快照。 @retval 默认值 T{}。 */
    [[nodiscard]] constexpr T read() const noexcept
    {
        return T{};
    }
    /** @brief 读取零初值快照并清零版本。 @param[out] versionOut: 写 0。 @retval 默认值 T{}。 */
    [[nodiscard]] constexpr T read(uint32_t &versionOut) const noexcept
    {
        versionOut = 0U;
        return T{};
    }
    /** @brief 恒返回 0 版本号。 @retval 0。 */
    [[nodiscard]] constexpr uint32_t version() const noexcept
    {
        return 0U;
    }
};

inline constexpr size_t kHwRevBytes =
    13U; // 硬件版本缓冲，含结尾 0；与 NVS_STORE_HW_REV_MAX 不符时编译失败

/** Web 完成 SoftAP 启动后发布的只读标识，用于 OLED COMM 页。 */
struct WifiApSnapshot {
    std::array<char, kDeviceNameBuf> ssid{};
    std::array<uint8_t, 4U> ipv4{};
};

/** 跨任务共享的主题集合；init() 绑定同一把锁后各 Slot 支持跨任务读写，非 ISR。 */
struct DataCenter {
    /** @brief 绑定蜂窝和 CA 时间主题。 @param lock: DataCenter 共用锁。 @note 启动任务单线程。 */
    void bindNetSlots(const fw::LockOps &lock) noexcept;

    /**
     * @brief  初始化共享自旋锁并把全部主题槽绑定到它；启动前单线程调用一次
     */
    void init() noexcept;
#if RTK_GNSS_ENABLED
    /**
     * @brief 启动前绑定外供 GNSS App 环形区与最新帧缓存（须在 init() 之后调用）。
     * @param appRingBuf: GNSS App 多读环形存储，容量须匹配配置
     * @param latestBuf: 最新帧缓存，至少 kGnssLatestTotalBytes 字节
     * @retval kOk 两个数据缓冲均初始化成功
     * @retval kInvalidArg 环或缓存存储不满足容量要求
     * @note 仅 DataCenter::init 后、消费者启动前单线程调用，非 ISR。
     */
    [[nodiscard]] fw::Status initGnssBuffers(std::span<uint8_t> appRingBuf,
                                             std::span<uint8_t> latestBuf) noexcept;
    /**
     * @brief 仅启动绑定回滚、消费者尚未启动时调用；清除全部 GNSS 外供引用，非 ISR。
     * @note 仅启动绑定回滚、消费者尚未启动时调用；原地重建不分配堆，非 ISR。
     */
    void unbindGnssBuffers() noexcept;
#endif

    fw::Slot<settings::GnssCaps> gnssCaps{};
    fw::Slot<std::array<char, NVS_STORE_SN_MAX + 1U>> settingsSn{};
    std::atomic<uint32_t> configRev{0U};
    ZeroInitSlot<LinkStatus> linkStatus{};
    fw::Slot<Sessions> sessions{};
    fw::Slot<AlarmState> alarmState{};
    ZeroInitSlot<Heartbeat> heartbeat{};
    fw::Slot<LinkStats> linkStats{};
    fw::Slot<RtcmStats> rtcmStats{};
    fw::Slot<cellular::RtcmArbiterSnapshot> rtcmSources{}; // kIo 发布，其他任务只读
    fw::Slot<DemuxStats> demuxStats{};
    fw::Slot<StoreStatus> storeStatus{};
    fw::Slot<rtos::ExecStats> execStats{};
    fw::Slot<SystemStatus> systemStatus{};
    fw::Slot<SystemMode> systemMode{};
    ZeroInitSlot<PowerSnapshot> powerStatus{};
#if RTK_OLED_ENABLED
    fw::Slot<OledStatus> oledStatus{};
#else
    [[no_unique_address]] EmptySlot<OledStatus> oledStatus{};
#endif
#if RTK_N2K_ENABLED
    ZeroInitSlot<N2kStatus> n2kStatus{};
#endif
    fw::Slot<CaTimeDecision> caTime{}; // kLink 单写，控制台只读。
#if RTK_CELLULAR_ENABLED
    fw::Slot<CellTimeSample> cellTime{};               // kNet 单写，kLink 和控制台只读。
    ZeroInitSlot<cellular::LinkSnapshot> netStatus{};  // 4G 链路快照（kNet 单写）
    ZeroInitSlot<cellular::NtripConfig> ntripConfig{}; // 仅 kStorage 写，kNet 取连接凭据
    ZeroInitSlot<NtripPatch> ntripPatch{};
    ZeroInitSlot<ApnConfig> apnConfig{};
    ZeroInitSlot<ApnPatch> apnPatch{};
    ZeroInitSlot<ApnConfig> bearerApnCandidate{}; // 承载组试连期间的 APN 候选，正式记录不变
    std::atomic<uint32_t> netReadyToken{0U};      // kNet 发布 Ready 对应的启用请求。
    uint32_t navDisableToken = 0U;                // 同一 kLink 任务内，标记来自 Nav 的 APN 事务。
    std::atomic<uint32_t> ntripToken{0U};
    std::atomic<uint32_t> ntripNextToken{0U}; // init() 置 1，全零初值保 s_app 落 .bss。
    ZeroInitSlot<NetRecovery> netRecovery{};
    fw::Slot<NtripStatus> ntripStatus{};
    ZeroInitSlot<mqtt::Config> mqttConfig{}; // 含密码，状态显示只取启用标志与服务器地址。
    ZeroInitSlot<MqttPatch> mqttPatch{};
    ZeroInitSlot<mqtt::BearerCandidate> bearerCandidate{}; // 承载组试连候选（MQTT 配置与代次）
    fw::Slot<mqtt::Status> mqttStatus{};
    fw::Slot<mqtt::Warning> mqttWarning{};
    ZeroInitSlot<http::Status> httpStatus{};      // HTTP(S) 探测状态（kNet 单写）
    ZeroInitSlot<HttpProbeRequest> httpRequest{}; // 探测请求（控制台或蓝牙 0x32 写，kNet 读）
    std::atomic<uint32_t> httpRequestToken{0U};   // 跨通道单调递增的 HTTP 探测请求令牌（跳过 0）
    ZeroInitSlot<NetConfigView> netConfig{}; // net.* 设置只读视图（kStorage 单写，密码不入视图）
#else
    [[no_unique_address]] EmptySlot<CellTimeSample> cellTime{};
    [[no_unique_address]] EmptySlot<cellular::LinkSnapshot> netStatus{};
    [[no_unique_address]] EmptySlot<cellular::NtripConfig> ntripConfig{};
    [[no_unique_address]] EmptySlot<NtripPatch> ntripPatch{};
    [[no_unique_address]] EmptySlot<ApnConfig, 0> apnConfig{};
    [[no_unique_address]] EmptySlot<ApnPatch> apnPatch{};
    [[no_unique_address]] EmptySlot<ApnConfig, 1> bearerApnCandidate{};
    std::atomic<uint32_t> netReadyToken{0U};
    uint32_t navDisableToken = 0U;
    std::atomic<uint32_t> ntripToken{0U};
    std::atomic<uint32_t> ntripNextToken{0U};
    [[no_unique_address]] EmptySlot<NetRecovery> netRecovery{};
    [[no_unique_address]] EmptySlot<NtripStatus> ntripStatus{};
    [[no_unique_address]] EmptySlot<mqtt::Config> mqttConfig{};
    [[no_unique_address]] EmptySlot<MqttPatch> mqttPatch{};
    [[no_unique_address]] EmptySlot<mqtt::BearerCandidate> bearerCandidate{};
    [[no_unique_address]] EmptySlot<mqtt::Status> mqttStatus{};
    [[no_unique_address]] EmptySlot<mqtt::Warning> mqttWarning{};
    [[no_unique_address]] EmptySlot<http::Status> httpStatus{};
    [[no_unique_address]] EmptySlot<HttpProbeRequest> httpRequest{};
    std::atomic<uint32_t> httpRequestToken{0U};
    [[no_unique_address]] EmptySlot<NetConfigView> netConfig{};
#endif
    ZeroInitSlot<store::PairPolicy> pairPolicy{};
    ZeroInitSlot<store::NetLostConfig> netLostConfig{};
#if RTK_FENCE_ENABLED
    ZeroInitSlot<FenceAlarmSnapshot> fenceAlarm{}; // FenceModule 单写，Indicator/BtLink 只读
#else
    [[no_unique_address]] EmptySlot<FenceAlarmSnapshot> fenceAlarm{};
#endif
    ZeroInitSlot<spk_params_t> speakerParams{};
    std::atomic<bool> speakerParamsExplicit{false};
    ZeroInitSlot<SpeakerSnapshot> speakerStatus{};
    std::atomic<bool> remoteSpeaker{};
    std::atomic<uint8_t> speakerEventMask{};
#if RTK_OLED_ENABLED
    fw::Slot<oled::AlarmSnapshot> oledTestAlarm{}; // DEV 单写，kLink 合并。
    fw::Slot<oled::AlarmSnapshot> oledAlarm{};     // 告警源单写，OLED 只读。
#else
    [[no_unique_address]] EmptySlot<oled::AlarmSnapshot, 0> oledTestAlarm{};
    [[no_unique_address]] EmptySlot<oled::AlarmSnapshot, 1> oledAlarm{};
#endif
    fw::Slot<ota::Progress> otaProgress{}; // 当前 OTA 入口单写，OLED 只读。
    std::atomic<uint32_t> bootFaults{
        0U}; // app::BootFault 位；启动任务在启动完成时写一次，之后只读。
    UiEventBus uiEvents{};
#if RTK_OLED_ENABLED
    fw::Slot<OledPairingStatus> oledPairing{};
#else
    [[no_unique_address]] EmptySlot<OledPairingStatus> oledPairing{};
#endif
    fw::Slot<WifiApSnapshot> wifiAp{};
    std::atomic<bool> wifiReady{false}; // Wi-Fi SoftAP 就绪只读标志（WebModule 写，OLED 自检读）
    static_assert(fw::kAtomicUsable<bool>, "Wi-Fi 就绪标志原子须无锁");
    fw::Slot<uint32_t> rtcmReset{};
    fw::Slot<std::optional<bool>> gnssPppEnabled{};               // 启动恢复或设置成功后写入。
    fw::Slot<std::optional<core::SatTrackConfig>> gnssSatTrack{}; // 启动恢复或设置成功后写入。
    fw::Slot<core::AntennaHeight> phoneHeight{};                  // 天线高 8 B 小端双精度。
    fw::Slot<core::PhonePn> phonePn{};                            // 设备 PN 16 B 定长字段。
    fw::Slot<std::array<char, kHwRevBytes>> hwRev{}; // 已写入的硬件版本，空串表示使用板型默认。
#if RTK_GNSS_ENABLED
    fw::Slot<rtos::ExecStats> ioExecStats{};
    ZeroInitSlot<GnssStatus> gnssStatus{};
    fw::Slot<std::array<char, 16U>>
        gnssBoardSn{}; // GNSS 板卡序列号（UBX-SEC-UNIQID，kIo 写，kLink 读）
    ZeroInitSlot<GnssFix> gnssFix{};
    ZeroInitSlot<GnssAccuracy> gnssAccuracy{};
    ZeroInitSlot<gnss::SatTable> gnssSats{};
    fw::Slot<GnssOutConfig> gnssOutCfg{};
    fw::Slot<GnssReadback> gnssReadback{};
    // 读回文本交接缓冲（ADR-0012 §2.7）：只有 kIo 在读回进行中写，写完后才 write(gnssReadback) 发布；
    // 控制台在看到 gnssReadback.seq 变化后按 len 读取。下一次读回只能由控制台在读完后发起，故读写不重叠、无需加锁。
    std::array<char, kGnssReadbackBytes> gnssReadbackText{};
    GnssAppRing gnssAppRing{};
    GnssLatestCache gnssLatest{};
    GnssAppSubState gnssAppSub{};
    ZeroInitSlot<GnssWorkModeStatus> gnssWorkMode{};
    BaseRtcmRing baseRtcmRing{};
    fw::Slot<GgaGateStatus> ggaGateStatus{};
    std::atomic<bool> ggaAllowedFlag{false}; // init() 置 true，全零初值保 s_app 落 .bss。
    std::atomic<uint32_t> gatedGgaMs{0U};    // kIo 写，kNet 读；发布顺序晚于缓存。
    static_assert(fw::kAtomicUsable<bool>, "GGA 质量门控放行标志原子须无锁");
    std::atomic<bool> phoneStreamReady{false};
    std::atomic<uint32_t> gnssBaudFailCount{0U}; // 启动切速失败计数（kIo 写，console 读）
    std::atomic<uint32_t> gnssRateHz{
        0U}; // 当前 GNSS 定位频率（Hz，kIo 写，kLink 读；0 表示未初始化）
    std::atomic<bool> gnssPendingNvs{false}; // GNSS 待落盘状态（kIo 写，kLink 关机等待读）
    static_assert(fw::kAtomicUsable<uint32_t>, "GNSS 切速失败计数原子须无锁");
    static_assert(fw::kAtomicUsable<bool>, "GNSS 待落盘标志原子须无锁");

    /**
     * @brief  查询当前 GGA 质量门控是否允许输出 GGA（蓝牙直传、0x04 query 与将来 4G NTRIP 共用）
     * @retval true 门控关闭或当前处于放行态
     * @retval false 门控开启且当前处于阻断态
     * @note   无锁原子读取，任意任务或 ISR 安全，不阻塞。
     */
    [[nodiscard]] bool ggaAllowed() const noexcept
    {
        return ggaAllowedFlag.load(std::memory_order_acquire);
    }
#endif

    /**
     * @brief 取得数据中心共享自旋锁（常量初始化，上电即有效，保持 s_app 留在 .bss）
     * @retval 全局共享 portMUX_TYPE 引用
     * @note 任意任务或启动期可调用，非 ISR，不阻塞。
     */
    [[nodiscard]] static portMUX_TYPE &sharedMux() noexcept;
};
} // namespace app::data
