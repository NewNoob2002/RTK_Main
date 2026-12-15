// 指示输出的跨模块请求接口与诊断快照。
// 运行期接口可由任意任务调用，不阻塞，非 ISR 安全。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "fw/Status.hpp"

namespace app::indicator {

enum class PatternId : uint8_t {
    kFenceEnter,
    kFenceExit,
    kPrecisionLost,
    kLowBattery,
    kBoot,
    kShutdown,
    kLocate,
    kServerWarning, // 服务器旧版 warning="1"（N3b），三路 500/500 ms，10 min 安全超时
    kNetLost,
    kCustom, // 仅用于状态标识
    kTest,   // 仅用于状态标识
};

// 同一来源可更新原请求；围栏生产者从 kFenceFirst 起分配独立来源 ID。
enum class Source : uint16_t {
    kBoot,
    kShutdown,
    kConsole,
    kPrecision,
    kBattery,
    kServerWarning,
    kNetLost,
    kFenceFirst = 0x100U,
};

enum class Output : uint8_t { kLed = 1U, kMotor = 2U, kBeep = 4U };
using Mask = uint32_t;

/**
 * @brief 获取单路指示输出的掩码
 * @param output: 输出枚举
 * @retval 对应的掩码位
 * @note 纯函数，线程和 ISR 安全。
 */
[[nodiscard]] constexpr Mask bit(Output output) noexcept
{
    // Output 的底层值可无损拓宽到 Mask。
    return static_cast<Mask>(output);
}

inline constexpr Mask kAll = bit(Output::kLed) | bit(Output::kMotor) | bit(Output::kBeep);
inline constexpr size_t kMaxRequests = 6U;

inline constexpr uint16_t kMinPulseMs = 50U;
inline constexpr uint16_t kMaxPulseMs = 5000U;
inline constexpr uint16_t kMaxGapMs = 60000U;
inline constexpr uint32_t kMaxDurationMs = 600000U;
inline constexpr uint8_t kMaxBurst = 8U;

struct TrackSpec {
    uint16_t onMs = 0U;
    uint16_t offMs = 0U;
    uint16_t gapMs = 0U; // 每组最后一个 offMs 之后的额外静默
    uint8_t burst = 1U;
    bool enabled = false;
};

struct PatternSpec {
    TrackSpec led{};
    TrackSpec motor{};
    TrackSpec beep{};
    uint32_t durationMs = 0U; // 0 表示持续到停止
    uint8_t priority = 0U;    // 越大优先级越高
};

enum class PatternError : uint8_t { kOk, kOnMs, kOffMs, kBurst, kGapMs, kDurationMs, kSteadyLimit };

/**
 * @brief 校验整份节奏和各轨道，马达或蜂鸣器的常亮轨道必须有安全的有限时长
 * @param spec: 待校验的节奏描述符
 * @retval kOk 校验通过
 * @retval kOnMs 导通时间越界
 * @retval kOffMs 关断时间越界
 * @retval kBurst 每组次数越界
 * @retval kGapMs 组间附加静默越界
 * @retval kDurationMs 总时长越界
 * @retval kSteadyLimit 限时输出的常亮轨道没有时限或时长超上限
 * @note 纯函数，可跨任务或在 ISR 调用。
 */
[[nodiscard]] PatternError validate(const PatternSpec &spec) noexcept;

/**
 * @brief 获取预置节奏的数据描述符
 * @param id: 预置编号
 * @retval 静态描述符地址，非法编号或诊断专用编号返回 nullptr
 * @note 纯函数，可跨任务或在 ISR 调用。
 */
[[nodiscard]] const PatternSpec *defaultPattern(PatternId id) noexcept;

/**
 * @brief 同记录的输出开关取与
 * @param spec: 原节奏描述符
 * @param led: 允许 LED
 * @param beep: 允许蜂鸣器
 * @param motor: 允许马达
 * @retval 只可能关闭轨道的描述符副本
 * @note 纯函数，可跨任务或在 ISR 调用。
 */
[[nodiscard]] constexpr PatternSpec applyMask(const PatternSpec &spec, bool led, bool beep,
                                              bool motor) noexcept
{
    auto masked = spec;
    masked.led.enabled = masked.led.enabled && led;
    masked.beep.enabled = masked.beep.enabled && beep;
    masked.motor.enabled = masked.motor.enabled && motor;
    return masked;
}

struct ActiveRequest {
    Source source{};
    PatternId pattern{};
    uint8_t priority = 0U;
    Mask mask = 0U;
};

struct Snapshot {
    std::array<ActiveRequest, kMaxRequests> requests{};
    size_t count = 0U;
    Mask available = 0U;
    Mask on = 0U;
    uint32_t capHits = 0U;
    uint32_t rejected = 0U;
    uint32_t maxTimerLateUs = 0U;
    bool fault = false;
};

/**
 * @brief 播放预置节奏，新请求替换该来源的旧请求
 * @param source: 独立的请求来源 ID
 * @param pattern: 预置节奏编号
 * @param mask: 允许打开的输出，同预置掩码及可用引脚取交集
 * @retval kOk 已接受，无可用输出时为空操作并清除同来源的旧请求
 * @retval kInvalidArg 节奏编号或掩码无效
 * @retval kNoSpace 已达并发请求上限
 * @retval kInvalidState 尚未初始化或正在关机
 * @retval kIoError 输出或定时器失效
 * @note 任意任务可调用，不阻塞，非 ISR。
 */
[[nodiscard]] fw::Status play(Source source, PatternId pattern, Mask mask = kAll) noexcept;

/**
 * @brief 校验并播放自定义节奏，用副本替换此来源的旧请求
 * @param source: 独立的请求来源 ID
 * @param pattern: 自定义节奏描述符
 * @retval kOk 已接受，无可用输出时为空操作并清除同来源的旧请求
 * @retval kInvalidArg 描述符校验失败
 * @retval kNoSpace 已达并发请求上限
 * @retval kInvalidState 尚未初始化或正在关机
 * @retval kIoError 输出或定时器失效
 * @note 任意任务可调用，不阻塞，非 ISR。
 */
[[nodiscard]] fw::Status play(Source source, const PatternSpec &pattern) noexcept;

/**
 * @brief 立即停止指定来源并恢复其余请求的输出
 * @param source: 要移除的请求来源 ID
 * @note 任意任务可调用，不阻塞，非 ISR。
 */
void stop(Source source) noexcept;

/**
 * @brief 清除所有活动请求并立即关闭输出
 * @note 任意任务可调用，不阻塞，非 ISR。
 */
void stopAll() noexcept;

/**
 * @brief 读取已应用输出和活动请求的快照
 * @retval 诊断快照，活动请求按提交顺序排列
 * @note 任意任务可调用，不阻塞，非 ISR。
 */
[[nodiscard]] Snapshot snapshot() noexcept;

} // namespace app::indicator
