// DataCenter 主题槽的锁绑定：全部 Slot 共用上下文持有的同一把 spin lock。
// 启动前单线程调用一次（init()），之后只被读写者经注入的锁访问。
#include "data/AppData.hpp"

#include <new>

namespace app::data {
namespace {
// 数据中心共享自旋锁：空闲值非零，放文件级 constinit 避免把整个 s_app 挤出 .bss，且上电即有效。
constinit portMUX_TYPE s_data_mux = portMUX_INITIALIZER_UNLOCKED;
#if RTK_GNSS_ENABLED
constinit portMUX_TYPE s_gnss_ring_mux = portMUX_INITIALIZER_UNLOCKED;
#endif
} // namespace

portMUX_TYPE &DataCenter::sharedMux() noexcept
{
    return s_data_mux;
}

void DataCenter::bindNetSlots(const fw::LockOps &lock) noexcept
{
    cellTime.bindLock(lock);
    caTime.bindLock(lock);
    netStatus.bindLock(lock);
    netConfig.bindLock(lock);
    ntripConfig.bindLock(lock);
    ntripPatch.bindLock(lock);
    apnConfig.bindLock(lock);
    apnPatch.bindLock(lock);
    bearerApnCandidate.bindLock(lock);
    netRecovery.bindLock(lock);
    ntripStatus.bindLock(lock);
    mqttConfig.bindLock(lock);
    mqttPatch.bindLock(lock);
    bearerCandidate.bindLock(lock);
    mqttStatus.bindLock(lock);
    mqttWarning.bindLock(lock);
    httpStatus.bindLock(lock);
    httpRequest.bindLock(lock);
}

void DataCenter::init() noexcept
{
    /* 将所有主题绑定到数据中心共享自旋锁（锁本身已常量初始化，上电即有效）。 */
    ntripNextToken.store(1U, std::memory_order_release);
    const auto lock = rtos::spinLockOps(s_data_mux);
    linkStatus.bindLock(lock);
    linkStatus.write(LinkStatus{});
    sessions.bindLock(lock);
    alarmState.bindLock(lock);
    heartbeat.bindLock(lock);
    heartbeat.write(Heartbeat{});
    linkStats.bindLock(lock);
    rtcmStats.bindLock(lock);
    rtcmSources.bindLock(lock);
    demuxStats.bindLock(lock);
    storeStatus.bindLock(lock);
    gnssCaps.bindLock(lock);
    settingsSn.bindLock(lock);
    execStats.bindLock(lock);
    systemStatus.bindLock(lock);
    systemMode.bindLock(lock);
    powerStatus.bindLock(lock);
    oledStatus.bindLock(lock);
#if RTK_N2K_ENABLED
    n2kStatus.bindLock(lock);
#endif
    bindNetSlots(lock);
    otaProgress.bindLock(lock);
    pairPolicy.bindLock(lock);
    netLostConfig.bindLock(lock);
    fenceAlarm.bindLock(lock);
    speakerParams.bindLock(lock);
    oledTestAlarm.bindLock(lock);
    oledAlarm.bindLock(lock);
    oledPairing.bindLock(lock);
    wifiAp.bindLock(lock);
    rtcmReset.bindLock(lock);
    gnssPppEnabled.bindLock(lock);
    gnssSatTrack.bindLock(lock);
    phoneHeight.bindLock(lock);
    phonePn.bindLock(lock);
    hwRev.bindLock(lock);
#if RTK_GNSS_ENABLED
    ioExecStats.bindLock(lock);
    gnssStatus.bindLock(lock);
    gnssBoardSn.bindLock(lock);
    gnssFix.bindLock(lock);
    gnssAccuracy.bindLock(lock);
    gnssSats.bindLock(lock);
    gnssOutCfg.bindLock(lock);
    gnssReadback.bindLock(lock);
    gnssLatest.bindLock(lock);
    gnssAppSub.bindLock(lock);
    gnssWorkMode.bindLock(lock);
    baseRtcmRing.bindLock(lock);
    ggaGateStatus.bindLock(lock);
    ggaGateStatus.write(GgaGateStatus{.enabled = false, .blocked = false, .minSats = 8U});
    ggaAllowedFlag.store(true, std::memory_order_release);
#endif
}

#if RTK_GNSS_ENABLED
fw::Status DataCenter::initGnssBuffers(std::span<uint8_t> appRingBuf,
                                       std::span<uint8_t> latestBuf) noexcept
{
    if ((appRingBuf.data() == nullptr) || (appRingBuf.size() < kGnssAppRingBytes) ||
        (latestBuf.data() == nullptr) || (latestBuf.size() < kGnssLatestTotalBytes)) {
        return fw::Status::kInvalidArg;
    }
    const auto lock = rtos::spinLockOps(s_gnss_ring_mux);
    // App typed FanoutRing 最大载荷 = 容量 - 3 B 记录头（ADR-0011 §5.3）。
    if (gnssAppRing.initTyped(appRingBuf.first(kGnssAppRingBytes),
                              kGnssAppRingBytes - fw::kFanoutTypedHeaderBytes,
                              lock) != fw::Result::kOk) {
        return fw::Status::kInvalidArg;
    }
    return gnssLatest.init(latestBuf);
}

void DataCenter::unbindGnssBuffers() noexcept
{
    // 未启动消费者时重建不可拷贝控制对象；不保留即将 abort 的地址，也不裸清对象内存。
    // placement new 仅在原存储重建控制对象，不申请堆；外供块由 arena 随后统一释放。
    gnssAppRing.~GnssAppRing();
    ::new (static_cast<void *>(&gnssAppRing)) GnssAppRing{};
    gnssLatest.~GnssLatestCache();
    ::new (static_cast<void *>(&gnssLatest)) GnssLatestCache{};
    gnssLatest.bindLock(rtos::spinLockOps(s_data_mux));
}
#endif
} // namespace app::data
