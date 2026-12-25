// 启动期外供缓冲的分配、绑定与回滚实现（ADR-0011 §7）：owner 顺序、对齐与容量按 ADR-0011 §7。
// 线程：仅启动任务调用一次，非 ISR；分配走 BootArena 的内部 8-bit 堆，失败路径必须释放已申请块。
#include "app/BootBuffers.hpp"
#include "app/BootReasons.hpp"
#if RTK_CELLULAR_ENABLED
#include "app/NetBlock.hpp"
#endif
#if RTK_N2K_ENABLED
#include "app/N2kBlock.hpp"
#include "modules/n2k/N2kModule.hpp"
#endif

#include <array>
#include <bit>
#include <cstdio>
#include <new>

#include "fw/Log.hpp"

#include "AppContext.hpp"
#include "board/BoardProfile.hpp"
#if RTK_OLED_ENABLED
#include "modules/oled/OledModule.hpp"
#endif
#if FW_TRACE_ENABLED
// debug 模块只在开启跟踪时编译，且 kLogRingBytes 依赖 RTK_LOG_RING_BYTES（随 RTK_TRACE_ENABLE 裁剪）。
#include "modules/debug/DebugModule.hpp"
#endif
#if RTK_GNSS_ENABLED
#include "modules/gnss/GnssModule.hpp"
#endif
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
#include "modules/web/WebModule.hpp"
#endif
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
#include "modules/web/WebOtaTransfer.hpp"
#endif
#include "SppServerStorage.h"

namespace app {

namespace {

/**
 * @brief 取得启动期使用的组合根
 * @retval 固件唯一上下文引用
 * @note 仅启动任务调用，不阻塞，非 ISR。
 * @note 组合根单例；本文件只在启动期访问，避免把 s_app 暴露到其他翻译单元。
 */
AppContext &self() noexcept
{
    return appContext();
}

#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
/**
 * @brief 仅在 Wi-Fi 配置模式下从 BootArena 申请网页模块外供帧数组
 * @param[out] out: 写入申请到的 webFrames 视图
 * @retval true 无需申请（非 Wi-Fi 模式）或申请成功
 * @retval false 申请失败
 * @note 仅启动任务调用，不阻塞，非 ISR。
 */
[[nodiscard]] bool allocWebBootFrames(BootBuffers &out) noexcept
{
    if ((self().bootMode != board::BootMode::kNormal) ||
        (self().radioMode != RadioMode::kWifiConfig)) {
        return true;
    }
    return fw::isOk(self().bootArena.allocArray<web_cfg::WebFrame>(
        "web.frames", WebModule::kTotalFrames, out.webFrames, alignof(web_cfg::WebFrame)));
}
#endif

/**
 * @brief 绑定可选外设（OLED 与 NMEA 2000）的启动期外供缓冲
 * @param normal: 是否正常启动模式
 * @param bufs: 启动缓冲视图
 * @retval nullptr 无需绑定或绑定成功
 * @retval 非空 绑定失败诊断原因
 * @note 仅启动任务单线程调用，非 ISR。
 */
[[nodiscard]] const char *bindPeripheralBootBuffers(bool normal, const BootBuffers &bufs) noexcept
{
    static_cast<void>(normal);
    static_cast<void>(bufs);
#if RTK_OLED_ENABLED
    if (board::hasFeature(board::current(), board::Feature::kOled) &&
        (board::current().oled.i2cPort >= 0) &&
        !fw::isOk(self().oled.bindStorage({bufs.oledStack, bufs.oledFb}))) {
        return boot_reason::kBindOled;
    }
#endif
#if RTK_N2K_ENABLED
    if (N2kModule::shouldActivate(normal, self().recoveryMode, self().firstConfig, board::current(),
                                  self().bootPn)) {
        N2kBlock *n2kBlock = constructN2kBlock(bufs.n2kBlock);
        if (n2kBlock == nullptr) {
            return boot_reason::kBindN2k;
        }
        self().n2k.bindRuntime(*n2kBlock);
    }
#endif
    return nullptr;
}

} // namespace

// NOLINTBEGIN(readability-function-size, readability-function-cognitive-complexity): ADR-0013 §2.4，按固定 owner 顺序线性分配。
bool allocateBootBuffers(BootBuffers &out, const rtos::BootAllocatorOps *ops) noexcept
{
    if (!fw::isOk(self().bootArena.open(ops))) {
        (void)self().bootArena.abort(boot_reason::kAllocOpen);
        return false;
    }
    const auto failAlloc = [&out](const char *name) noexcept -> bool {
        out = {};
        std::array<char, rtos::BootArena::kMaxReasonBytes> reason{};
        (void)std::snprintf(reason.data(), reason.size(), "boot_alloc:%s", name);
        (void)self().bootArena.abort(reason.data());
        FW_LOGE(fw::TraceCat::kSys, "boot_alloc failed (%s); entering console-only mode", name);
        return false;
    };

    constexpr size_t kStackAlign = 16U;
    constexpr size_t kBufAlign = 4U;
    const bool normal = self().bootMode == board::BootMode::kNormal;
#if RTK_GNSS_ENABLED
    const bool runGnss = normal && !self().recoveryMode && board::current().gnss.uart >= 0;
#endif
    const bool bluetooth = normal && (self().radioMode == RadioMode::kBluetooth);
#if RTK_OLED_ENABLED
    const bool hasOled = board::hasFeature(board::current(), board::Feature::kOled) &&
                         (board::current().oled.i2cPort >= 0);
#endif
#if RTK_CELLULAR_ENABLED
    // 蜂窝板在正常启动时预留 kNet 栈、运行块和驱动缓冲，供运行期开关使用。
    const bool hasNet = normal && !self().recoveryMode &&
                        board::hasFeature(board::current(), board::Feature::kCellular) &&
                        (board::current().cellular.uart >= 0);
#endif
    const auto allocSpp = [bluetooth](const char *tag, size_t size, std::span<uint8_t> &buf) {
        return !bluetooth ||
               fw::isOk(self().bootArena.allocArray<uint8_t>(tag, size, buf, kBufAlign));
    };

    const size_t linkStackBytes = (normal && (self().radioMode == RadioMode::kWifiConfig))
                                      ? AppContext::kWifiLinkStackBytes
                                      : AppContext::kLinkStackBytes;
    if (!fw::isOk(self().bootArena.allocArray<StackType_t>(
            "task.link", linkStackBytes / sizeof(StackType_t), out.linkStack, kStackAlign))) {
        return failAlloc("task.link");
    }
#if RTK_GNSS_ENABLED
    if (runGnss && !fw::isOk(self().bootArena.allocArray<StackType_t>(
                       "task.io", AppContext::kIoStackBytes / sizeof(StackType_t), out.ioStack,
                       kStackAlign))) {
        return failAlloc("task.io");
    }
#endif
#if RTK_CELLULAR_ENABLED
    if (hasNet && !fw::isOk(self().bootArena.allocArray<StackType_t>(
                      "task.net", AppContext::kNetStackBytes / sizeof(StackType_t), out.netStack,
                      kStackAlign))) {
        return failAlloc("task.net");
    }
    if (hasNet && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                      "net.block", sizeof(NetBlock), out.netBlock, alignof(NetBlock)))) {
        return failAlloc("net.block");
    }
#endif
    if (bluetooth && !fw::isOk(self().bootArena.allocArray<StackType_t>(
                         "task.spp_worker", SPP_SERVER_WORKER_STACK_BYTES / sizeof(StackType_t),
                         out.sppWorkerStack, kStackAlign))) {
        return failAlloc("task.spp_worker");
    }
#if FW_TRACE_ENABLED
    if (!fw::isOk(self().bootArena.allocArray<StackType_t>(
            "task.trace_out", DebugModule::kTaskStackBytes / sizeof(StackType_t),
            out.traceTaskStack, kStackAlign))) {
        return failAlloc("task.trace_out");
    }
#endif
    if (!allocSpp("spp.rx.0", SPP_SERVER_RX_BUF_SIZE, out.sppRx0)) {
        return failAlloc("spp.rx.0");
    }
    if (!allocSpp("spp.rx.1", SPP_SERVER_RX_BUF_SIZE, out.sppRx1)) {
        return failAlloc("spp.rx.1");
    }
#if FW_TRACE_ENABLED
    if (!fw::isOk(self().bootArena.allocArray<fw::TraceEvent>(
            "trace.ring", DebugModule::kRingEvents, out.traceRing, alignof(fw::TraceEvent)))) {
        return failAlloc("trace.ring");
    }
    if (!fw::isOk(self().bootArena.allocArray<uint8_t>("log.ring", DebugModule::kLogRingBytes,
                                                       out.logRing, alignof(fw::LogHeader)))) {
        return failAlloc("log.ring");
    }
#endif
#if RTK_GNSS_ENABLED
    if (runGnss && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                       "gnss.demux", GnssModule::kDemuxBufBytes, out.gnssDemux, kBufAlign))) {
        return failAlloc("gnss.demux");
    }
    if (runGnss && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                       "rtcm.pipe", RtcmPipe::kStorageBytes, out.rtcmPipe, kBufAlign))) {
        return failAlloc("rtcm.pipe");
    }
#endif
    if (!allocSpp("spp.tx.reply.0", SPP_SERVER_BOOT_REPLY_CAPACITY, out.sppReply0)) {
        return failAlloc("spp.tx.reply.0");
    }
    if (!allocSpp("spp.tx.reply.1", SPP_SERVER_BOOT_REPLY_CAPACITY, out.sppReply1)) {
        return failAlloc("spp.tx.reply.1");
    }
    if (!allocSpp("spp.tx.merge", SPP_SERVER_MERGE_CAPACITY, out.sppMerge)) {
        return failAlloc("spp.tx.merge");
    }
#if RTK_GNSS_ENABLED
    if (runGnss && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                       "gnss.app_ring", kGnssAppRingBytes, out.gnssAppRing, kBufAlign))) {
        return failAlloc("gnss.app_ring");
    }
    if (runGnss && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                       "gnss.latest", data::kGnssLatestTotalBytes, out.gnssLatest, kBufAlign))) {
        return failAlloc("gnss.latest");
    }
#endif
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
    if (!allocWebBootFrames(out)) {
        return failAlloc("web.frames");
    }
    if (!out.webFrames.empty() &&
        !fw::isOk(self().bootArena.allocArray<uint8_t>(
            "web.rt", sizeof(WebModule::Runtime), out.webBlock, alignof(WebModule::Runtime)))) {
        return failAlloc("web.rt");
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    if (!out.webFrames.empty() && !fw::isOk(self().bootArena.allocArray<std::byte>(
                                      "web.ota", web_ota::kBufferBytes, out.webOta, kBufAlign))) {
        return failAlloc("web.ota");
    }
#endif
#endif
#if RTK_OLED_ENABLED
    if (hasOled && !fw::isOk(self().bootArena.allocArray<StackType_t>(
                       "task.oled", OledModule::kTaskStackBytes / sizeof(StackType_t),
                       out.oledStack, kStackAlign))) {
        return failAlloc("task.oled");
    }
    if (hasOled && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                       "oled.fb", OledModule::kFrameBufferBytes, out.oledFb, kBufAlign))) {
        return failAlloc("oled.fb");
    }
#endif
#if RTK_N2K_ENABLED
    const bool hasN2k = N2kModule::shouldActivate(normal, self().recoveryMode, self().firstConfig,
                                                  board::current(), self().bootPn);
    if (hasN2k && !fw::isOk(self().bootArena.allocArray<uint8_t>(
                      "n2k.block", sizeof(N2kBlock), out.n2kBlock, alignof(N2kBlock)))) {
        return failAlloc("n2k.block");
    }
#endif
    return true;
}
// NOLINTEND(readability-function-size, readability-function-cognitive-complexity)

const char *bindBootBuffers(const BootBuffers &bufs) noexcept
{
#if FW_TRACE_ENABLED
    if (!fw::isOk(self().debug.bindStorage({bufs.traceRing, bufs.logRing, bufs.traceTaskStack}))) {
        return boot_reason::kBindDebug;
    }
#endif
    const spp_server_storage_t storage{
        .rx_buf = {bufs.sppRx0.data(), bufs.sppRx1.data()},
        .rx_buf_bytes = {bufs.sppRx0.size(), bufs.sppRx1.size()},
        .reply_buf = {bufs.sppReply0.data(), bufs.sppReply1.data()},
        .reply_buf_bytes = {bufs.sppReply0.size(), bufs.sppReply1.size()},
        .merge_buf = bufs.sppMerge.data(),
        .merge_buf_bytes = bufs.sppMerge.size(),
        .worker_stack = bufs.sppWorkerStack.data(),
        .worker_stack_bytes = bufs.sppWorkerStack.size_bytes(),
    };
    const bool normal = self().bootMode == board::BootMode::kNormal;
    if (normal && (self().radioMode == RadioMode::kBluetooth) &&
        (spp_server_bind_storage(&storage) != ESP_OK)) {
        return boot_reason::kBindSpp;
    }
#if RTK_GNSS_ENABLED
    if (normal && !self().recoveryMode && board::current().gnss.uart >= 0 &&
        (!fw::isOk(self().data.initGnssBuffers(bufs.gnssAppRing, bufs.gnssLatest)) ||
         !fw::isOk(self().rtcmPipe.bindStorage(bufs.rtcmPipe)) ||
         !fw::isOk(self().gnss.bindStorage(bufs.gnssDemux)))) {
        return boot_reason::kBindGnss;
    }
#endif
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
    if (normal && self().radioMode == RadioMode::kWifiConfig) {
        if ((bufs.webBlock.size() < sizeof(WebModule::Runtime)) ||
            ((std::bit_cast<uintptr_t>(bufs.webBlock.data()) % alignof(WebModule::Runtime)) !=
             0U)) {
            return boot_reason::kBindWeb;
        }
        auto *webRt = ::new (static_cast<void *>(bufs.webBlock.data())) WebModule::Runtime{};
        self().web.bindRuntime(*webRt);
        if (!fw::isOk(self().web.bindStorage(bufs.webFrames))) {
            return boot_reason::kBindWeb;
        }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
        if (!fw::isOk(self().web.bindOtaStorage(bufs.webOta))) {
            return boot_reason::kBindWebOta;
        }
#endif
    }
#endif
    return bindPeripheralBootBuffers(normal, bufs);
}

void rollbackBootBindings(BootBuffers &bufs, const char *reason) noexcept
{
    const bool normal = self().bootMode == board::BootMode::kNormal;
#if RTK_N2K_ENABLED
    if (auto *n2kBlock = self().n2k.unbindRuntime(); n2kBlock != nullptr) {
        n2kBlock->~N2kBlock();
    }
#endif
#if RTK_OLED_ENABLED
    self().oled.unbindStorage();
#endif
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE) && CONFIG_RTK_WIFI_CONFIG_ENABLE
    if (normal && (self().radioMode == RadioMode::kWifiConfig)) {
        self().web.unbindStorage();
        if (auto *webRt = self().web.unbindRuntime(); webRt != nullptr) {
            webRt->~Runtime();
        }
    }
#endif
#if FW_TRACE_ENABLED
    self().debug.unbindStorage();
#endif
#if RTK_GNSS_ENABLED
    if (normal && !self().recoveryMode) {
        self().gnss.unbindStorage();
        self().rtcmPipe.unbindStorage();
        self().data.unbindGnssBuffers();
    }
#endif
    const esp_err_t unbound = (normal && (self().radioMode == RadioMode::kBluetooth))
                                  ? spp_server_unbind_storage()
                                  : ESP_OK;
    bufs = {};
    if (unbound != ESP_OK) {
        // 若约束被破坏、C worker 已存在，保留全部块，绝不释放它可能使用的栈/缓冲。
        self().bootArena.setDegradedReason(boot_reason::kRollbackSppInUse);
        return;
    }
    if (!fw::isOk(self().bootArena.abort(reason))) {
        self().bootArena.setDegradedReason(reason);
    }
}

} // namespace app
