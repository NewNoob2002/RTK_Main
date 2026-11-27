// DataCenter 主题槽的锁绑定：全部 Slot 共用上下文持有的同一把 spin lock。
// 启动前单线程调用一次（init()），之后只被读写者经注入的锁访问。
#include "data/AppData.hpp"

#include <new>

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#include "esp_system.h"
#endif

namespace app {
namespace {

struct RetainedNetResult {
    uint32_t magic;
    std::array<char, cellular::kIpBytes> ip;
    uint32_t bytes;
    uint8_t phase;
    uint8_t ntrip;
};
constexpr uint32_t kNetResultMagic = 0x4E325254U;
#if defined(ESP_PLATFORM)
RTC_NOINIT_ATTR RetainedNetResult s_retained_net;
#else
constinit RetainedNetResult s_retained_net{};
#endif

} // namespace

void retainNetResult(const LastNetResult &result) noexcept
{
    s_retained_net = {kNetResultMagic, result.ip, result.bytes, static_cast<uint8_t>(result.phase),
                      static_cast<uint8_t>(result.ntrip)};
}

LastNetResult lastNetResult() noexcept
{
    if (s_retained_net.magic != kNetResultMagic || s_retained_net.ip.back() != '\0') {
        return {};
    }
    return {s_retained_net.ip, s_retained_net.bytes,
            static_cast<cellular::Phase>(s_retained_net.phase),
            static_cast<cellular::NtripState>(s_retained_net.ntrip), true};
}

} // namespace app

namespace app::data {
/** @brief 绑定蜂窝相关主题。 @param lock: DataCenter 共用锁。 @note 启动任务单线程。 */
void DataCenter::bindNetSlots(const fw::LockOps &lock) noexcept
{
    netStatus.bindLock(lock);
    netConfig.bindLock(lock);
    ntripConfig.bindLock(lock);
    ntripPatch.bindLock(lock);
    apnConfig.bindLock(lock);
    apnPatch.bindLock(lock);
    ntripStatus.bindLock(lock);
    ntripMounts.bindLock(lock);
}

void DataCenter::init() noexcept
{
    /* 启动前初始化自旋锁，并将所有主题绑定到上下文持有的同一把锁。 */
#if defined(ESP_PLATFORM)
    if (esp_reset_reason() != ESP_RST_SW) {
        s_retained_net.magic = 0U;
    }
#endif
    portMUX_INITIALIZE(&mux);
    const auto lock = rtos::spinLockOps(mux);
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
    bindNetSlots(lock);
    otaProgress.bindLock(lock);
    oledAlarm.bindLock(lock);
    oledPairing.bindLock(lock);
    wifiAp.bindLock(lock);
    rtcmReset.bindLock(lock);
    gnssPppEnabled.bindLock(lock);
    gnssSatTrack.bindLock(lock);
    phoneHeight.bindLock(lock);
    phonePn.bindLock(lock);
#if RTK_GNSS_ENABLED
    gnssLatestGsv.bindLock(lock);
    ioExecStats.bindLock(lock);
    gnssStatus.bindLock(lock);
    gnssBoardSn.bindLock(lock);
    gnssFix.bindLock(lock);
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
    const auto lock = rtos::spinLockOps(mux);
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
    gnssLatest.bindLock(rtos::spinLockOps(mux));
}
#endif
} // namespace app::data
