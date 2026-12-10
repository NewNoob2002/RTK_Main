// OLED 蜂窝状态值、信号迟滞与状态栏图标判定（OL9）。
// 纯逻辑，由 OLED 任务或主机测试串行调用，不分配堆，非 ISR。
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "cellular/NtripTypes.hpp"
#include "cellular/Types.hpp"

namespace app::oled {

struct NtripView {
    static constexpr size_t kCasterTextBytes = cellular::kNtripHostBytes + 6U; // ':' + 五位端口
    std::array<char, kCasterTextBytes> caster{};
    std::array<char, cellular::kNtripNameBytes> mount{};
    std::array<char, 16U> bytes{};
    std::array<char, 16U> age{};
    cellular::NtripState ntripState = cellular::NtripState::kIdle;
    cellular::NtripError ntripError = cellular::NtripError::kNone;
};

// MQTT 收发时刻文本与围栏版本文本的缓冲字节数（含 NUL）。
inline constexpr size_t kMqttTimeTextBytes = 24U;
inline constexpr size_t kMqttVerTextBytes = 12U;

struct MqttView {
    static constexpr size_t kServerTextBytes = 71U; // 64 B 主机名 + ':' + 五位端口 + NUL
    const char *state = nullptr;
    std::array<char, kServerTextBytes> server{};
    std::array<char, kMqttTimeTextBytes> lastTx{};
    std::array<char, kMqttTimeTextBytes> lastRx{};
    std::array<char, kMqttVerTextBytes> fenceVer{};
};

struct NetView {
    cellular::Phase phase = cellular::Phase::kOff;
    cellular::SimStatus sim = cellular::SimStatus::kUnknown;
    cellular::RegStatus reg = cellular::RegStatus::kUnknown;
    cellular::RecoveryLevel recoveryLevel = cellular::RecoveryLevel::kNone;
    uint16_t recoveryCount = 0U;
    uint8_t csq = cellular::kCsqUnknown;
    bool supported = false;
    bool enabled = false;
    bool pdpUp = false;
    bool ntripConnected = false;
    bool mqttConnected = false;
    std::array<char, cellular::kImeiBytes> imei{};
    std::array<char, cellular::kIccidBytes> maskedIccid{};
    // 复用指针对齐前的空隙，使新增 mqtt 指针不扩大 ViewModel。
    bool ntripRx = false;
    bool ntripTx = false;
    const std::array<char, cellular::kIpBytes> *ip = nullptr;
    const NtripView *ntrip = nullptr;
    const MqttView *mqtt = nullptr;
    uint32_t arrowWaitMs = 0U;
};

inline constexpr uint8_t kSignalBarCount = 4U;
inline constexpr uint32_t kSignalRiseMs = 10000U;
inline constexpr uint32_t kSignalSearchFrameMs = 250U;

/**
 * @brief 将有效 CSQ 量化为 1–4 格。
 * @param csq: 模组信号值，未知值为 99。
 * @retval 信号格数，未知为 0。
 * @note 纯函数，可跨任务调用。
 */
[[nodiscard]] constexpr uint8_t csqBars(uint8_t csq) noexcept
{
    constexpr uint8_t kTwoBars = 10U;
    constexpr uint8_t kThreeBars = 15U;
    constexpr uint8_t kFourBars = 20U;
    constexpr uint8_t kMaxCsq = 31U;
    if (csq > kMaxCsq) {
        return 0U;
    }
    // 首个未达到的门槛决定格数，合法结果为 1–4。
    const std::array thresholds{kTwoBars, kThreeBars, kFourBars};
    return static_cast<uint8_t>(1 +
                                (std::ranges::upper_bound(thresholds, csq) - thresholds.begin()));
}

struct SignalBars {
    uint32_t sinceMs = 0U;
    uint8_t shown = 0U;
    uint8_t candidate = 0U; // 升格窗口内的最小值；等于 shown 时无窗口。
};

/**
 * @brief 首次有效信号与降格即时生效，后续升格使用连续十秒内的最小格数。
 * @param previous: 上一次迟滞状态。
 * @param target: 本次映射候选格数。
 * @param nowMs: 单调毫秒，允许回绕。
 * @retval 更新后的迟滞状态。
 * @note 纯函数，可跨任务调用。
 */
[[nodiscard]] constexpr SignalBars updateSignalBars(SignalBars previous, uint8_t target,
                                                    uint32_t nowMs) noexcept
{
    if (previous.shown == 0U || target <= previous.shown) {
        return {.shown = target, .candidate = target};
    }
    if (previous.candidate == previous.shown) {
        return {.sinceMs = nowMs, .shown = previous.shown, .candidate = target};
    }
    previous.candidate = std::min(previous.candidate, target);
    if ((nowMs - previous.sinceMs) >= kSignalRiseMs) {
        // 当前采样若仍高于新显示值，从此刻开始下一轮升格窗口。
        return {.sinceMs = nowMs, .shown = previous.candidate, .candidate = target};
    }
    return previous;
}

enum class CellularIcon : uint8_t { kHidden, kSearching, kSimError, kFault, kSignal, kPdp };

/**
 * @brief 选择信号图标样式，SIM 故障优先于上次保留的注册或承载信息。
 * @param net: 蜂窝视图。
 * @retval 本帧图标样式。
 * @note 纯函数，可跨任务调用。
 */
[[nodiscard]] constexpr CellularIcon cellularIcon(const NetView &net) noexcept
{
    using enum cellular::SimStatus;
    if (!net.supported || !net.enabled || net.phase == cellular::Phase::kOff) {
        return CellularIcon::kHidden;
    }
    if (net.sim == kAbsent || net.sim == kPinRequired || net.sim == kError) {
        return CellularIcon::kSimError;
    }
    if (net.phase == cellular::Phase::kPowerFault) {
        return CellularIcon::kFault;
    }
    if (net.pdpUp) {
        return CellularIcon::kPdp;
    }
    const bool registered =
        net.reg == cellular::RegStatus::kHome || net.reg == cellular::RegStatus::kRoaming;
    return registered ? CellularIcon::kSignal : CellularIcon::kSearching;
}

} // namespace app::oled
