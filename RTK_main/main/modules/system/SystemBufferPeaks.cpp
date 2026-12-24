// 系统缓冲峰值与内部 8 位堆低水位诊断。
// 堆相位由 FreeRTOS Idle hook 采样，命令由控制台任务执行，均非 ISR。
#include "modules/system/BufferMeasurements.hpp"

#include <cinttypes>
#include <cstring>
#include <span>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_freertos_hooks.h"
#include "esp_heap_caps.h"

#include "AppContext.hpp"
#include "SppServerPeaks.h"
#include "SppServerStorage.h"
#include "SystemCmdsPrivate.hpp"
#include "app/App.hpp"
#include "app/ConsoleProfile.hpp"
#include "app/ConsolePrivilege.hpp"
#include "cli/Out.hpp"
#include "rtos/EspStatus.hpp"
#if FW_TRACE_ENABLED
#include "../../../components/app_fw/src/RingPeakReset.hpp"
#endif

namespace app {
namespace {
constexpr uint32_t kHeapCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kSampleMs = 50U;
constinit std::atomic<uint32_t> s_last_tick{0U};
constinit portMUX_TYPE s_phase_mux = portMUX_INITIALIZER_UNLOCKED;
constinit HeapPhaseHistory s_phases{};
#if FW_TRACE_ENABLED
constinit uint32_t s_trace_drop_baseline = 0U;
constinit uint32_t s_log_drop_baseline = 0U;
#endif

constexpr std::array kRoleNames{"-", "PROBE", "PHONE", "ALARM"};
constexpr uint8_t kRoleBits = 2U;
constexpr unsigned kRoleMask = (1U << kRoleBits) - 1U;

/**
 * @brief 采样当前空闲堆并保存窗口内的创新低相位。
 * @note 启动任务或 Idle hook 调用；非阻塞，非 ISR；锁内只读写相位环。
 */
void sampleHeapPhase() noexcept
{
    const auto lock = rtos::spinLockOps(s_phase_mux);
    uint32_t epoch = 0U;
    {
        const fw::LockGuard guard(lock);
        epoch = s_phases.epoch();
    }
    const uint32_t freeBytes = heap_caps_get_free_size(kHeapCaps);
    {
        const fw::LockGuard guard(lock);
        if (!s_phases.isNewLow(epoch, freeBytes)) {
            return;
        }
    }

    HeapPhase phase{};
    phase.uptimeMs = rtos::nowMs();
    phase.bootMin = heap_caps_get_minimum_free_size(kHeapCaps);
    phase.free = freeBytes;
    phase.largest = heap_caps_get_largest_free_block(kHeapCaps);
    spp_server_buffer_peaks_t spp{};
    spp_server_buffer_peaks(&spp);
    for (size_t i = 0U; i < kMaxSessions; ++i) {
        if (spp.rx[i].connected) {
            // 每槽角色编码为 1..3，两个槽占用低四位。
            const auto encoded = (static_cast<unsigned>(spp.rx[i].role) + 1U) << (i * kRoleBits);
            phase.sppRoles |= static_cast<uint8_t>(encoded);
        }
    }
    phase.inflight = spp.inflight;
    const auto &dc = appContext().data;
    phase.net = static_cast<uint8_t>(dc.netStatus.read().phase);
    phase.ntrip = static_cast<uint8_t>(dc.ntripStatus.read().state);
#if RTK_GNSS_ENABLED
    const auto gnss = dc.gnssStatus.read();
    phase.gnss = static_cast<uint8_t>(gnss.state);
    // 输出频率上限为 20 Hz，当前 App 报文掩码只用七位。
    phase.gnssRateHz = static_cast<uint8_t>(dc.gnssRateHz.load(std::memory_order_relaxed));
    phase.gnssApplied = static_cast<uint8_t>(gnss.appliedMask);
#endif
    const fw::LockGuard guard(lock);
    s_phases.record(epoch, phase);
}

/**
 * @brief 双核空闲时按 50 ms 共享节拍采样，不增加任务或定时器队列。
 * @retval true 本轮可继续进入 IDF 的空闲等待。
 * @note Idle hook 调用，非 ISR，禁止阻塞。
 */
bool sampleOnIdle() noexcept
{
    const uint32_t now = xTaskGetTickCount();
    uint32_t last = s_last_tick.load(std::memory_order_relaxed);
    if ((now - last >= pdMS_TO_TICKS(kSampleMs)) &&
        s_last_tick.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
        sampleHeapPhase();
    }
    return true;
}

/** @brief 逐行输出 SPP 槽、各发送环与 SDK 在途峰值。 @note 仅控制台任务。 */
void printSpp() noexcept
{
    spp_server_buffer_peaks_t spp{};
    spp_server_buffer_peaks(&spp);
    for (size_t i = 0U; i < kMaxSessions; ++i) {
        const auto &rx = spp.rx[i];
        const unsigned role = rx.connected ? static_cast<unsigned>(rx.role) + 1U : 0U;
        const auto hwm =
            std::max({rx.role_hwm[SPP_SERVER_PEAK_PROBE], rx.role_hwm[SPP_SERVER_PEAK_PHONE],
                      rx.role_hwm[SPP_SERVER_PEAK_ALARM]});
        cli::outPrintf("spp.rx.%zu cap=%zu hwm=%u max_ind=%u drops=%" PRIu32
                       " role=%s probe=%u phone=%u alarm=%u\n",
                       i, static_cast<size_t>(SPP_SERVER_RX_BUF_SIZE), hwm, rx.max_indication,
                       rx.drops, kRoleNames[role], rx.role_hwm[SPP_SERVER_PEAK_PROBE],
                       rx.role_hwm[SPP_SERVER_PEAK_PHONE], rx.role_hwm[SPP_SERVER_PEAK_ALARM]);
        const auto &tx = spp.tx[i];
        cli::outPrintf("spp.tx.reply.%zu cap=%u hwm=%u max_reserve=%u no_space=%" PRIu32 "\n", i,
                       SPP_SERVER_BOOT_REPLY_CAPACITY, tx.hwm, tx.max_reserve, tx.no_space);
    }
    cli::outPrintf("spp.tx.pull calls=%" PRIu32 " bytes=%" PRIu32 " chunked=%" PRIu32 "\n",
                   spp.pull_calls, spp.pull_bytes, spp.pull_chunked);
    cli::outPrintf("spp.tx.merge cap=%u max_submit=%u inflight_cap=%u inflight=%u peak=%u "
                   "slot0=%u slot1=%u\n",
                   SPP_SERVER_MERGE_CAPACITY, spp.merge_max, SPP_SERVER_INFLIGHT_MAX, spp.inflight,
                   spp.inflight_hwm, spp.slot_inflight_hwm[0], spp.slot_inflight_hwm[1]);
}

/** @brief 输出一个 UART 的 RX 峰值与驱动溢出事件。 @param name: 行标签。
 * @param capacity: RX 缓冲容量。 @param measurement: 原子统计。 @note 仅控制台任务。 */
void printUart(const char *name, size_t capacity, const UartRxMeasurement &measurement) noexcept
{
    cli::outPrintf("%s cap=%zu hwm=%" PRIu32 " fifo_ovf=%" PRIu32 " buffer_full=%" PRIu32 "\n",
                   name, capacity, measurement.hwm.load(std::memory_order_relaxed),
                   measurement.fifoOverflows.load(std::memory_order_relaxed),
                   measurement.bufferFull.load(std::memory_order_relaxed));
}

#if RTK_GNSS_ENABLED
/** @brief 输出 GNSS 分流、App 环、缓存、UART 和 RTCM 管道峰值。
 * @param app: 组合根。 @note 仅控制台任务读取快照。 */
void printGnss(AppContext &app) noexcept
{
    const auto ring = app.data.gnssAppRing.peaks();
    const auto latest = app.data.gnssLatest.snapshot();
    const auto lengths = app.data.gnssLatest.maxLengths();
    const auto &demux = app.gnss.demuxMeasurement();
    constexpr std::array kOutputNames{"GGA", "SATSINFOA", "HEADINGA",  "GST",    "RMC",
                                      "GSA", "GSV",       "BASEINFOA", "NAV-SAT"};
    constexpr std::array kDecoderNames{"NMEA", "UnicoreHash", "UnicoreBin",
                                       "UBX",  "RTCM3",       "BESTPOSB"};
    static_assert(kOutputNames.size() == ring.maxRecord.size());
    static_assert(kDecoderNames.size() == GnssDemuxMeasurement::kDecoderCount);
    cli::outPrintf("gnss.app_ring cap=%zu hwm=%zu full=%" PRIu32 " overwritten=%" PRIu32 "\n",
                   app::kGnssAppRingBytes, ring.hwm, ring.full, ring.overwritten);
    for (size_t i = 0; i < ring.readers.size(); ++i) {
        const auto &reader = ring.readers[i];
        cli::outPrintf("gnss.app_ring.reader.%zu active=%u lag=%zu hwm=%zu overwritten=%" PRIu32
                       " skipped=%" PRIu32 "\n",
                       i, reader.attached ? 1U : 0U, reader.lag, reader.hwm, reader.overwritten,
                       reader.skipped);
    }
    cli::outPrintf("gnss.latest cap=%zu slot=%zu\n", data::kGnssLatestTotalBytes,
                   data::kGnssMaxQueryBytes);
    for (size_t i = 0U; i < kOutputNames.size(); ++i) {
        cli::outPrintf("  %s app_max=%u app_oversize=%" PRIu32 "\n", kOutputNames[i],
                       ring.maxRecord[i], ring.oversize[i]);
        if (i < latest.size() && latest[i].cap != 0U) {
            cli::outPrintf(
                "  %s latest_max=%u latest_oversize=%" PRIu32 " query_oversize=%" PRIu32 "\n",
                kOutputNames[i], lengths[i], latest[i].oversizeDrops, latest[i].queryOversize);
        }
    }
    cli::outPrintf("gnss.demux cap=%zu hwm=%" PRIu32 " oversize=%" PRIu32 " resync=%" PRIu32 "\n",
                   GnssModule::kDemuxBufBytes, demux.hwm.load(std::memory_order_relaxed),
                   demux.tooLong.load(std::memory_order_relaxed),
                   demux.resyncs.load(std::memory_order_relaxed));
    for (size_t i = 0U; i < kDecoderNames.size(); ++i) {
        cli::outPrintf("  %s max_frame=%" PRIu32 "\n", kDecoderNames[i],
                       demux.maxFrame[i].load(std::memory_order_relaxed));
    }
    const auto pipe = app.rtcmPipe.peaks();
    constexpr std::array kSources{"phone", "ntrip"};
    for (size_t i = 0U; i < pipe.size(); ++i) {
#if RTK_CELLULAR_ENABLED
        const uint32_t frame = i == 0U ? pipe[i].maxBlock : app.net.ntripRtcmPeak().maxFrame();
#else
        const uint32_t frame = i == 0U ? pipe[i].maxBlock : 0U;
#endif
        cli::outPrintf("rtcm.pipe.%s cap=%zu shared_hwm=%u max_write=%u max_frame=%" PRIu32
                       " capacity_drops=%" PRIu32 "\n",
                       kSources[i], RtcmPipe::kStorageBytes, pipe[i].hwm, pipe[i].maxBlock, frame,
                       pipe[i].capacityDrops);
    }
    const auto base = app.data.baseRtcmRing.peaks();
    cli::outPrintf("BaseRtcmRing cap=%zu hwm=%u max_frame=%u drops=%" PRIu32 "\n",
                   data::BaseRtcmRing::kCap, base.hwm, base.maxFrame, base.drops);
    printUart("uart.gnss", GnssModule::kUartRxBufBytes, app.gnss.uartMeasurement());
}
#endif

/** @brief 复制相位历史后逐行输出。 @note 仅控制台任务，不持锁写控制台。 */
void printHeapPhases() noexcept
{
    HeapPhaseHistory history{};
    {
        const auto lock = rtos::spinLockOps(s_phase_mux);
        const fw::LockGuard guard(lock);
        history = s_phases;
    }
    cli::outPrintf("heap.phases count=%zu sample_ms=%" PRIu32
                   " trigger=sampled_free boot_min=heap_caps_get_minimum_free_size\n",
                   history.size(), kSampleMs);
    for (size_t i = 0U; i < history.size(); ++i) {
        const auto &phase = history.at(i);
        const unsigned role0 = phase.sppRoles & kRoleMask;
        const unsigned role1 = phase.sppRoles >> kRoleBits;
        const unsigned count = (role0 != 0U ? 1U : 0U) + (role1 != 0U ? 1U : 0U);
        cli::outPrintf(
            "  ms=%" PRIu32 " boot_min=%" PRIu32 " sampled_free=%" PRIu32 " largest=%" PRIu32
            " spp=%u roles=%s,%s inflight=%u 4g=%u ntrip=%u gnss=%u hz=%u applied=%02x\n",
            phase.uptimeMs, phase.bootMin, phase.free, phase.largest, count, kRoleNames[role0],
            kRoleNames[role1], phase.inflight, phase.net, phase.ntrip, phase.gnss, phase.gnssRateHz,
            phase.gnssApplied);
    }
}

/** @brief 清除诊断窗口。 @param app: 组合根。 @note 仅 DEV 控制台任务。 */
void resetPeaks(AppContext &app) noexcept
{
    spp_server_buffer_peaks(nullptr);
#if RTK_GNSS_ENABLED
    app.data.gnssAppRing.resetPeaks();
    app.data.gnssLatest.resetPeaks();
    app.data.baseRtcmRing.resetPeaks();
    app.rtcmPipe.resetPeaks();
    app.gnss.uartMeasurement().reset();
    app.gnss.demuxMeasurement().reset();
#endif
#if RTK_CELLULAR_ENABLED
    app.net.uartMeasurement().reset();
    app.net.ntripRtcmPeak().resetPeak();
#endif
#if FW_TRACE_ENABLED
    s_trace_drop_baseline = app.debug.ringStats().dropped;
    s_log_drop_baseline = app.debug.logRingStats().dropped;
    fw::detail::resetTracePeak();
    fw::detail::resetLogPeak();
#endif
    const uint32_t freeBytes = heap_caps_get_free_size(kHeapCaps);
    const auto lock = rtos::spinLockOps(s_phase_mux);
    const fw::LockGuard guard(lock);
    s_phases.reset(freeBytes);
}

} // namespace

bool startHeapPhaseSampling() noexcept
{
    s_last_tick.store(xTaskGetTickCount(), std::memory_order_relaxed);
    sampleHeapPhase();
    bool installed = false;
    for (UBaseType_t core = 0U; core < CONFIG_FREERTOS_NUMBER_OF_CORES; ++core) {
        if (esp_register_freertos_idle_hook_for_cpu(sampleOnIdle, core) == ESP_OK) {
            installed = true;
        }
    }
    return installed;
}

int detail::cmdSysBufs(void * /*ctx*/, int argc, char **argv) noexcept
{
    auto &app = appContext();
    if (argc == 2 && std::strcmp(std::span<char *const>{argv, 2U}[1], "reset") == 0) {
        if (consoleHasAdminPrivilege()) {
            resetPeaks(app);
            return 0;
        }
        return cli::fail("sys bufs reset requires DEV");
    }
    if (argc != 1) {
        return cli::fail("usage: sys bufs");
    }
    printSpp();
#if RTK_GNSS_ENABLED
    printGnss(app);
#endif
#if RTK_CELLULAR_ENABLED
    printUart("uart.4g", NetModule::kUartRxBufBytes, app.net.uartMeasurement());
#endif
#if FW_TRACE_ENABLED
    const auto trace = app.debug.ringStats();
    const auto log = app.debug.logRingStats();
    cli::outPrintf("trace.ring cap_events=%zu hwm_events=%" PRIu32
                   " record_bytes=%zu full_drops=%" PRIu32 " overwritten=0\n",
                   DebugModule::kRingEvents, trace.maxDepth, sizeof(fw::TraceEvent),
                   trace.dropped - s_trace_drop_baseline);
    cli::outPrintf("log.ring cap=%zu hwm=%" PRIu32 " max_record=%" PRIu32 " full_drops=%" PRIu32
                   "\n",
                   DebugModule::kLogRingBytes, log.maxUsed, fw::detail::logMaxRecord(),
                   log.dropped - s_log_drop_baseline);
#else
    cli::outPrintf("trace.ring disabled\nlog.ring disabled\n");
#endif
    printHeapPhases();
    return 0;
}

} // namespace app
