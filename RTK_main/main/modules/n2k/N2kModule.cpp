// NMEA 2000 业务模块实现（ADR-0032）。
// 仅在启用 RTK_N2K_ENABLED 时编译；init 打开协议栈，poll 从 DataCenter 读取定位快照并发布 PGN。
#include "modules/n2k/N2kModule.hpp"

#include <array>
#include <cstdint>
#include <string_view>

#include "AppConfig.hpp"
#include "AppContext.hpp"
#include "app/N2kBlock.hpp"
#include "board/BoardProfile.hpp"
#include "def/N2kDef.hpp"
#include "fw/Log.hpp"
#include "n2k/Identity.hpp"
#include "n2k/Types.hpp"

#if defined(ESP_PLATFORM)
#include "esp_mac.h"
#include "esp_timer.h"
#endif

namespace app {
namespace {

constexpr uint32_t kStatusPublishPeriodMs = 500U;
constexpr uint32_t kSatRefreshPeriodMs = 250U;
constexpr int64_t kUsPerMs = 1000LL;

/**
 * @brief 读取当前单调毫秒时间戳
 * @retval 毫秒计数
 * @note 线程安全，非阻塞。
 */
[[nodiscard]] uint32_t monotonicMs() noexcept
{
#if defined(ESP_PLATFORM)
    return static_cast<uint32_t>(esp_timer_get_time() / kUsPerMs);
#else
    return 0U;
#endif
}

/**
 * @brief 读取设备 6 字节基础 MAC（主机返回固定占位 MAC）
 * @retval 6 字节 MAC
 * @note 仅启动期调用一次。
 */
[[nodiscard]] std::array<uint8_t, n2k::kMacBytes> readBaseMac() noexcept
{
    std::array<uint8_t, n2k::kMacBytes> mac{};
#if defined(ESP_PLATFORM)
    if (esp_read_mac(mac.data(), ESP_MAC_BT) != ESP_OK) {
        mac = {0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U};
    }
#else
    mac = {0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U};
#endif
    return mac;
}

} // namespace

fw::Result N2kModule::init() noexcept
{
    if (context_ == nullptr) {
        return fw::Result::kInvalidState;
    }
    if (runtime_ == nullptr) {
        active_ = false;
        publishStatus();
        return fw::Result::kOk;
    }
    const board::Profile &profile = board::current();
    runtime_->bus.configure(profile.can.txGpio, profile.can.rxGpio);

    const auto snBuf = context_->data.settingsSn.read();
    const std::string_view snView{snBuf.data()};
    const auto mac = readBaseMac();
    uniqueNumber_ = n2k::deriveUniqueNumber(snView, mac);

    const auto hwRevBuf = context_->data.hwRev.read();
    const char *hwRev = hwRevBuf[0] != '\0' ? hwRevBuf.data() : profile.hardwareVersion;
    const std::string_view version = appVersion();

    n2k::DeviceIdentity identity{};
    identity.uniqueNumber = uniqueNumber_;
    identity.sourceAddress = n2k::kDefaultSourceAddress;
    identity.deviceClass = n2k::kDeviceClassNavigation;
    identity.deviceFunction = n2k::kDeviceFunctionGnss;
    identity.manufacturerCode = n2k::kUnregisteredManufacturerCode;
    identity.industryGroup = n2k::kIndustryGroupMarine;
    identity.productCode = n2k::kDefaultProductCode;
    identity.modelId = profile.product;
    identity.swCode = version.empty() ? "0.0.0" : version.data();
    identity.modelVersion = hwRev;
    identity.serialCode = snView.empty() ? "000000" : snBuf.data();

    const uint32_t nowMs = monotonicMs();
    const n2k::PgnConfig defaultCfg{};
    if (!runtime_->stack.init(identity, runtime_->bus.ops(), defaultCfg, nowMs)) {
        FW_LOGE(fw::TraceCat::kSys, "n2k init failed (tx=%d rx=%d)", profile.can.txGpio,
                profile.can.rxGpio);
        runtime_->bus.close();
        active_ = false;
        publishStatus();
        return fw::Result::kIoError;
    }
    active_ = true;
    lastStatusMs_ = nowMs;
    publishStatus();
    FW_LOGI(fw::TraceCat::kSys, "n2k online tx=%d rx=%d addr=%u uid=%lu", profile.can.txGpio,
            profile.can.rxGpio, static_cast<unsigned>(runtime_->stack.stats().sourceAddress),
            static_cast<unsigned long>(uniqueNumber_));
    return fw::Result::kOk;
}

bool N2kModule::poll(uint32_t nowMs) noexcept
{
    if (!active_ || runtime_ == nullptr || context_ == nullptr) {
        return false;
    }
    runtime_->bus.pollRecovery(nowMs);

    const board::Profile &profile = board::current();
    const bool dualAnt = board::hasFeature(profile, board::Feature::kDualAntenna);
    const bool hasImu = board::hasFeature(profile, board::Feature::kImu);

    n2k::InputSnapshot in{};
#if RTK_GNSS_ENABLED
    static_cast<void>(context_->data.gnssStatus.readInto(runtime_->statusScratch));
    static_cast<void>(context_->data.gnssFix.readInto(runtime_->fixScratch));
    if ((nowMs - runtime_->lastSatReadMs) >= kSatRefreshPeriodMs) {
        runtime_->lastSatReadMs = nowMs;
        static_cast<void>(context_->data.gnssSats.readInto(runtime_->satScratch));
    }
    in.fix = &runtime_->fixScratch.fix;
    in.sats = &runtime_->satScratch;
    in.availableMask = n2k::availablePgnMask(runtime_->statusScratch.caps, dualAnt, hasImu);
#else
    in.availableMask = n2k::availablePgnMask(0U, dualAnt, hasImu);
#endif

    runtime_->stack.poll(nowMs, in);

    if ((nowMs - lastStatusMs_) >= kStatusPublishPeriodMs) {
        lastStatusMs_ = nowMs;
        publishStatus();
    }
    return false;
}

void N2kModule::onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (!active_ || runtime_ == nullptr) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    if (cmd.verb == verb(N2kVerb::kSetPeriod)) {
        if (cmd.argLen != kN2kSetPeriodArgLen || cmd.args[0] >= n2k::kPgnCount) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
        // 已校验 args[0] < kPgnCount，转换安全。
        const auto pgn = static_cast<n2k::Pgn>(cmd.args[0]);
        // 两字节小端拼装 16 位周期，无符号运算无损。
        const uint16_t lo = cmd.args[1];
        const uint16_t hi = static_cast<uint16_t>(cmd.args[2]) << 8U; // uint8_t 扩至 uint16_t 无损
        const auto period = static_cast<uint16_t>(lo | hi);           // 两 16 位值按位或无损
        n2k::PgnConfig cfg = runtime_->stack.config();
        if (!cfg.setPeriod(pgn, period)) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
        runtime_->stack.setConfig(cfg, monotonicMs());
        publishStatus();
        result.status = fw::Result::kOk;
        return;
    }
    result.status = fw::Result::kInvalidArg;
}

void N2kModule::stopBoot() noexcept
{
    if (runtime_ != nullptr) {
        runtime_->bus.close();
    }
    active_ = false;
}

void N2kModule::publishStatus() noexcept
{
    if (context_ == nullptr) {
        return;
    }
    N2kStatus status{};
    status.active = active_;
    const board::Profile &profile = board::current();
    // ESP32 GPIO 号在 -1..39 之间，转 int8_t 安全。
    status.txGpio = static_cast<int8_t>(profile.can.txGpio);
    // ESP32 GPIO 号在 -1..39 之间，转 int8_t 安全。
    status.rxGpio = static_cast<int8_t>(profile.can.rxGpio);
    status.uniqueNumber = uniqueNumber_;
    if (runtime_ != nullptr) {
        status.stack = runtime_->stack.stats();
        status.config = runtime_->stack.config();
        status.bus = runtime_->bus.stats();
    }
    context_->data.n2kStatus.write(status);
}

} // namespace app
