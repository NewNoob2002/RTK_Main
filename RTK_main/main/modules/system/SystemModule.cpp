// 系统模块实现：prepare() 解析 SN 并生成设备名，startBt() 初始化蓝牙，poll() 发布系统与执行器状态。
// prepare()/startBt() 由启动任务调用；poll() 在 kLink 任务；蓝牙/NVS/日志调用可阻塞，非 ISR 安全。
#include "modules/system/SystemModule.hpp"
#include "app/HardwareStatus.hpp"
#include "modules/ca/CaStore.hpp"
#include "modules/ca/CaTime.hpp"
#include "modules/system/SystemMemory.hpp"
#include "rtos/EspStatus.hpp"
#include "support/UtcTime.hpp"
#include "AppContext.hpp"
#include "board/BoardProfile.hpp"
#include <algorithm>
#include <cstdio>
#include "fw/Log.hpp"
#include "esp_mac.h"
#include "esp_system.h"
#include "SppServer.h"
#if defined(ESP_PLATFORM)
#include "app/BootConfig.hpp"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "modules/ota/OtaRuntime.hpp"
#endif

namespace app {
namespace {
constexpr std::string_view kHexDigits = "0123456789ABCDEF";
constexpr size_t kMacSnHighByte = 4;
constexpr size_t kMacSnLowByte = 5;
constexpr uint8_t kNibbleMask = 0x0F;
constexpr unsigned kNibbleShift = 4;
constexpr size_t kDeviceNameMax = kDeviceNameBuf - 1U;
constexpr uint64_t kUsPerMs = 1000U;
constexpr uint8_t kAsciiPrintableMin = 0x20U;
constexpr uint8_t kAsciiPrintableMax = 0x7EU;
constexpr uint32_t kHwReportIntervalMs = 1000U;
#if RTK_GNSS_ENABLED
constexpr uint16_t kMsPerMinute = 60000U; // fix.utc.ms 为分内毫秒（含秒），超出即无效。
constexpr uint32_t kFixExpiryMs = 2000U;  ///< 与围栏一致：定位超过 2 s 不再作为授时锚点
#endif
static_assert(kPnTextBuf == board::pn::kFieldBytes + 1U, "PN text buffer must fit 16 B + NUL");

/**
 * @brief 向定长字符缓冲追加文本，超限时截断并保持 NUL 结尾
 * @param out: 目标缓冲（调用方保证非空）
 * @param[in,out] pos: 当前写入长度
 * @param text: 待追加文本
 * @note 纯函数，线程/ISR 安全，不分配堆。
 */
void appendText(std::span<char> out, size_t &pos, std::string_view text) noexcept
{
    const size_t cap = out.size() - 1U;
    if (pos >= cap) {
        return;
    }
    const size_t n = std::min(text.size(), cap - pos);
    std::copy_n(text.begin(), n, out.subspan(pos).begin());
    pos += n;
    out[pos] = '\0';
}

/**
 * @brief 在独立栈帧中格式化并输出一次 PN 比对日志（避免放大 kLink 主循环栈帧）
 * @param pn: 16 B 原始 PN 字段
 * @param report: 本次硬件比对结论
 * @note 仅 kLink，非 ISR；needsWarning 打 W，kEmpty 打 I，相符不打。
 */
[[gnu::noinline]] void emitHardwareReportLog(const core::PhonePn &pn,
                                             const board::HardwareReport &report) noexcept
{
    const bool warn = board::needsWarning(report);
    const bool empty = board::hasFlag(report, board::PnFlag::kEmpty);
    if (!warn && !empty) {
        return;
    }
    std::array<char, kPnTextBuf> pnBuf{};
    std::array<char, kPnFlagsTextBuf> flagsBuf{};
    static_cast<void>(formatPnText(pn, pnBuf));
    static_cast<void>(formatPnFlags(report.flags, flagsBuf));
    if (warn) {
        FW_LOGW(fw::TraceCat::kSys, "pn=%s hw=%s", pnBuf.data(), flagsBuf.data());
    } else {
        FW_LOGI(fw::TraceCat::kSys, "pn=%s hw=%s", pnBuf.data(), flagsBuf.data());
    }
}

/** @brief 取 64 位单调开机毫秒。 @retval 开机毫秒，不回绕。 @note 线程安全，非 ISR。 */
uint64_t uptimeMs64() noexcept
{
#if defined(ESP_PLATFORM)
    // esp_timer_get_time 返回非负开机微秒。
    return static_cast<uint64_t>(esp_timer_get_time()) / kUsPerMs;
#else
    // 主机检查没有 esp_timer；32 位毫秒足够覆盖单次测试。
    return rtos::nowMs();
#endif
}
} // namespace
std::string_view formatPnText(std::span<const uint8_t, core::kPhonePnBytes> pn,
                              std::span<char, kPnTextBuf> out) noexcept
{
    if (pn[0U] == 0U) {
        out[0U] = '-';
        out[1U] = '-';
        out[2U] = '\0';
        return {out.data(), 2U};
    }
    size_t len = pn.size();
    while (len > 0U && pn[len - 1U] == 0U) {
        --len;
    }
    for (size_t i = 0U; i < len; ++i) {
        const uint8_t byte = pn[i];
        // 仅可打印 ASCII（0x20..0x7E）直接转为 char，控制字符与非 ASCII 替换为 '?'。
        out[i] = (byte >= kAsciiPrintableMin && byte <= kAsciiPrintableMax)
                     ? static_cast<char>(byte)
                     : '?';
    }
    out[len] = '\0';
    return {out.data(), len};
}

std::string_view formatPnFlags(uint8_t flags, std::span<char> out) noexcept
{
    if (out.empty()) {
        return {};
    }
    out[0U] = '\0';
    if (out.size() == 1U) {
        return {out.data(), 0U};
    }
    size_t pos = 0U;
    if (flags == 0U) {
        appendText(out, pos, "unreported");
        return {out.data(), pos};
    }
    const board::HardwareReport report{.flags = flags};
    struct FlagName {
        board::PnFlag flag;
        std::string_view name;
    };
    constexpr std::array kNames{
        FlagName{board::PnFlag::kEmpty, "empty"},
        FlagName{board::PnFlag::kMalformed, "malformed"},
        FlagName{board::PnFlag::kProductMismatch, "product_mismatch"},
        FlagName{board::PnFlag::kGnssMismatch, "gnss_mismatch"},
        FlagName{board::PnFlag::kCellularMismatch, "cellular_mismatch"},
        FlagName{board::PnFlag::kDisplayMismatch, "display_mismatch"},
        FlagName{board::PnFlag::kUnsupported, "unsupported"},
    };
    for (const FlagName &entry : kNames) {
        if (!board::hasFlag(report, entry.flag)) {
            continue;
        }
        if (pos != 0U) {
            appendText(out, pos, ",");
        }
        appendText(out, pos, entry.name);
    }
    if (pos == 0U) {
        appendText(out, pos, "ok");
    }
    return {out.data(), pos};
}

bool deriveSnFromMac(std::span<const uint8_t, core::kAddrLen> mac,
                     std::span<char, NVS_STORE_SN_MAX + 1U> out) noexcept
{
    const std::array nibbles{mac[kMacSnHighByte] >> kNibbleShift, mac[kMacSnHighByte] & kNibbleMask,
                             mac[kMacSnLowByte] >> kNibbleShift, mac[kMacSnLowByte] & kNibbleMask};
    for (size_t i = 0; i < nibbles.size(); ++i) {
        // 掩码/右移后的半字节位于 0..15，转换为 size_t 无损。
        out[i] = kHexDigits[static_cast<size_t>(nibbles[i])];
    }
    out[nibbles.size()] = '\0';
    return true;
}
bool buildDeviceName(std::string_view product, std::string_view sn,
                     std::span<char, kDeviceNameBuf> out) noexcept
{
    if (product.empty() || product.find_first_of("\r\n") != std::string_view::npos || sn.empty() ||
        sn.size() > NVS_STORE_SN_MAX || sn.find_first_of("\r\n") != std::string_view::npos) {
        return false;
    }
    // 总长含连字符 '-'，超限先截断判错，避免 product.size() 转 int 溢出。
    if (product.size() >= kDeviceNameMax || sn.size() > kDeviceNameMax - 1U - product.size()) {
        out[0] = '\0';
        return false;
    }
    // product 与 sn 均小于 kDeviceNameMax（31 B），精度转换到 int 无损。
    const int written =
        snprintf(out.data(), out.size(), "%.*s-%.*s", static_cast<int>(product.size()),
                 product.data(), static_cast<int>(sn.size()), sn.data());
    // written >= 0 时转换为 size_t 无损，之后按固定输出上限检查。
    if (written < 0 || static_cast<size_t>(written) > kDeviceNameMax) {
        out[0] = '\0';
        return false;
    }
    return true;
}

void SystemModule::fillIdentity() noexcept
{
    /* 读取持久化 SN 和启动期堆状态。 */
    status_ = ctx().data.systemStatus.read();
    status_.freeHeap = esp_get_free_heap_size();
    status_.minFreeHeap = esp_get_minimum_free_heap_size();
    if (status_.sn[0] != '\0') {
        return;
    }
    std::array<uint8_t, core::kAddrLen> mac{};
    const esp_err_t error = esp_read_mac(mac.data(), ESP_MAC_BT);
    if (error == ESP_OK && deriveSnFromMac(mac, status_.sn)) {
        return;
    }
    const int written = snprintf(status_.sn.data(), status_.sn.size(), "%s", "0000");
    if (written < 0) {
        FW_LOGE(fw::TraceCat::kSys, "fallback SN formatting failed");
    }
}

void SystemModule::startBt() noexcept
{
    if (ctx().radioMode != RadioMode::kBluetooth || status_.deviceName.front() == '\0') {
        return;
    }
    FW_LOGI(fw::TraceCat::kSys, "sn=%s bt_name=%s policy=%s", status_.sn.data(),
            status_.deviceName.data(), policyName(policyFromConfig()));
    ctx().bt_link.installPairingPolicy();
    const esp_err_t error = spp_server_init(status_.deviceName.data());
    status_.btReady = error == ESP_OK;
    if (error != ESP_OK) {
        FW_LOGE(fw::TraceCat::kSys, "bt_spp init failed: %s; console only", esp_err_to_name(error));
    }
    ctx().data.systemStatus.write(status_);
}

void SystemModule::prepare() noexcept
{
    fillIdentity();
    // 设备名供蓝牙广播与 Wi-Fi 热点 SSID 共用，在 prepare() 生成。
    if (!buildDeviceName(board::productName(ctx().boardProfile), status_.sn.data(),
                         status_.deviceName)) {
        status_.deviceName.front() = '\0';
        status_.btReady = false;
        FW_LOGE(fw::TraceCat::kSys, "invalid product or SN for device name");
    }
    ctx().data.systemStatus.write(status_);
}

void SystemModule::updateGnssAnchor() noexcept
{
#if RTK_GNSS_ENABLED
    const auto fix = ctx().data.gnssFix.read().fix;
    const uint32_t age = rtos::nowMs() - fix.updateMs;
    if (fix.updateMs == 0U || fix.updateMs == gnssFixMs_ || age > kFixExpiryMs ||
        fix.utc.ms >= kMsPerMinute) {
        return;
    }
    const uint64_t epoch = utcToEpochMs(fix.utc.year, fix.utc.month, fix.utc.day, fix.utc.hour,
                                        fix.utc.minute, static_cast<uint8_t>(fix.utc.ms / 1000U),
                                        static_cast<uint16_t>(fix.utc.ms % 1000U));
    const uint64_t current = uptimeMs64();
    if (epoch != 0U && current >= age) {
        gnssFixMs_ = fix.updateMs;
        gnssEpochMs_ = epoch;
        gnssAnchorUptimeMs_ = current - age;
        gnssAnchored_ = true;
    }
#endif
}

void SystemModule::publishCaTime() noexcept
{
    updateGnssAnchor();
    // 先读 cell 再取开机毫秒：kNet 并发写入的新锚点不会晚于本轮采样时刻。
    const auto cell = ctx().data.cellTime.read();
    const uint64_t nowUptime = uptimeMs64();
    std::optional<uint64_t> gnssNow{};
    if (gnssAnchored_ && nowUptime >= gnssAnchorUptimeMs_) {
        gnssNow = gnssEpochMs_ + (nowUptime - gnssAnchorUptimeMs_);
    }
    const auto decision = ca::arbitrateCaTime(gnssNow, cell, nowUptime);
    ca::setTime(decision.epochSec);
    ctx().data.caTime.write(decision);
    if (decision.conflict && cell.seq != warnedCellSeq_) {
        warnedCellSeq_ = cell.seq;
        FW_LOGW(fw::TraceCat::kSys, "time: gnss/cell conflict >300s, using gnss");
    }
}

void SystemModule::pollHardwareReport(uint32_t nowMs) noexcept
{
    if (hwReportChecked_ && ((nowMs - hwReportCheckMs_) < kHwReportIntervalMs)) {
        return;
    }
    hwReportChecked_ = true;
    hwReportCheckMs_ = nowMs;
    const auto &data = ctx().data;
    const auto report = readHardwareReport(data);
    if (report.flags == lastHwFlags_) {
        return;
    }
    lastHwFlags_ = report.flags;
    emitHardwareReportLog(data.phonePn.read(), report);
}

bool SystemModule::poll(uint32_t nowMs) noexcept
{
#if defined(ESP_PLATFORM)
    if (ota::confirmationArmed()) {
        const auto sampleExec = [](const rtos::Executor *exec) noexcept -> ota::ExecutorSample {
            if (exec == nullptr || !exec->running()) {
                return {};
            }
            return {.active = true, .rounds = exec->stats().rounds};
        };
        const ota::ExecutorSnapshot execSnap{
            sampleExec(ctx().linkExecutor),
#if RTK_GNSS_ENABLED
            sampleExec(ctx().ioExecutor),
#else
            ota::ExecutorSample{},
#endif
            sampleExec(ctx().netExecutor),
        };
        ota::pollConfirmation(execSnap);
    }
    app::pollBootStable(nowMs);
#endif
    /* 先更新系统状态，再发布执行器统计，保持原主题写入顺序。 */
    status_.linkRunning = (ctx().linkExecutor != nullptr) && ctx().linkExecutor->running() &&
                          ctx().linkExecutor->moduleOk(id(ModuleKind::kBtLink));
    status_.freeHeap = esp_get_free_heap_size();
    status_.minFreeHeap = esp_get_minimum_free_heap_size();
#if defined(ESP_PLATFORM)
    const size_t internalMin =
        heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    const size_t internalMin = status_.minFreeHeap;
#endif
    if (!lowHeapWarned_ && isInternalHeapLowWater(internalMin)) {
        lowHeapWarned_ = true;
        FW_LOGW(fw::TraceCat::kSys, "internal 8-bit heap low water: min=%lu B (< %zu B)",
                static_cast<unsigned long>(internalMin), kInternalLowWaterWarnBytes);
    }
    ctx().data.systemStatus.write(status_);
    if (ctx().linkExecutor != nullptr) {
        ctx().data.execStats.write(ctx().linkExecutor->stats());
    }
#if RTK_GNSS_ENABLED
    if (ctx().ioExecutor != nullptr) {
        ctx().data.ioExecStats.write(ctx().ioExecutor->stats());
    }
#endif
    publishCaTime();
    pollHardwareReport(nowMs);
    return false;
}
} // namespace app
