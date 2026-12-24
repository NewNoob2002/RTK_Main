// 应用全局配置常量、模块/执行器编号与策略查询（合并原 app_version.hpp 与 app_ids.hpp 全局部分）。
// 常量与策略供各模块和组合根使用。固件版本读取只读镜像描述符，见 appVersion()。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif

#include "app/ModuleKind.hpp"
#include "core/Types.hpp"
#include "rtos/Executor.hpp" // IWYU pragma: keep（冻结头中的 app 名称须在产品命名空间出现前解析）
#include "rtos/SpinLock.hpp" // IWYU pragma: keep

namespace app {

#if defined(ESP_PLATFORM)
/** @brief 读取运行镜像的固件版本。 @retval 静态描述符中的版本视图。 @note 任意任务调用，非 ISR。 */
[[nodiscard]] std::string_view appVersion() noexcept;
/** @brief 读取构建时的 git 短哈希（工程目录有未提交改动时带 -dirty）。 @retval 静态字符串视图；无 git 时为 unknown。 @note 任意任务调用。 */
[[nodiscard]] std::string_view appGitRev() noexcept;
#else
/** @brief 提供无 IDF 描述符的主机版本替身。 @retval 固定的测试版本。 @note 纯函数。 */
[[nodiscard]] constexpr std::string_view appVersion() noexcept
{
    return "host-test";
}
/** @brief 主机构建的 git 短哈希替身。 @retval 固定的测试值。 @note 纯函数。 */
[[nodiscard]] constexpr std::string_view appGitRev() noexcept
{
    return "host-test";
}
#endif

inline constexpr uint32_t kCommandTimeoutMs = 1000;
inline constexpr uint32_t kTickPeriodMs = 100;
inline constexpr size_t kMaxSessions = core::kMaxSessions;
inline constexpr size_t kMaxAlarms = core::kMaxAlarms;
inline constexpr size_t kDeviceNameBuf = 32;
#if defined(CONFIG_RTK_LINK_RX_BUF_BYTES)
inline constexpr size_t kLinkRxBufBytes = static_cast<size_t>(CONFIG_RTK_LINK_RX_BUF_BYTES);
#else
inline constexpr size_t kLinkRxBufBytes = 512U;
#endif

// 统一宏（host 与 CONFIG_RTK_GNSS_ENABLE=n 下均为 0），避免各处重复判断 defined。
#if defined(CONFIG_RTK_GNSS_ENABLE) && CONFIG_RTK_GNSS_ENABLE
#define RTK_GNSS_ENABLED 1
#else
#define RTK_GNSS_ENABLED 0
#endif

// 组件编译开关（ADR-0032 §5）。主机构建没有 sdkconfig，默认编入；测试用 -DRTK_*_ENABLED=0 覆盖。
#ifndef RTK_CELLULAR_ENABLED
#if !defined(ESP_PLATFORM) || (defined(CONFIG_RTK_CELLULAR_ENABLE) && CONFIG_RTK_CELLULAR_ENABLE)
#define RTK_CELLULAR_ENABLED 1
#else
#define RTK_CELLULAR_ENABLED 0
#endif
#endif
#ifndef RTK_OLED_ENABLED
#if !defined(ESP_PLATFORM) || (defined(CONFIG_RTK_OLED_ENABLE) && CONFIG_RTK_OLED_ENABLE)
#define RTK_OLED_ENABLED 1
#else
#define RTK_OLED_ENABLED 0
#endif
#endif
#ifndef RTK_FENCE_ENABLED
#if !defined(ESP_PLATFORM) || (defined(CONFIG_RTK_FENCE_ENABLE) && CONFIG_RTK_FENCE_ENABLE)
#define RTK_FENCE_ENABLED 1
#else
#define RTK_FENCE_ENABLED 0
#endif
#endif

#if defined(CONFIG_RTK_GNSS_APP_RING_BYTES)
inline constexpr size_t kGnssAppRingBytes = static_cast<size_t>(CONFIG_RTK_GNSS_APP_RING_BYTES);
#else
inline constexpr size_t kGnssAppRingBytes = 4096U;
#endif

#if defined(CONFIG_RTK_GNSS_TARGET_BAUD)
inline constexpr uint32_t kGnssTargetBaud = static_cast<uint32_t>(CONFIG_RTK_GNSS_TARGET_BAUD);
#else
inline constexpr uint32_t kGnssTargetBaud = 460800U;
#endif

#if defined(CONFIG_RTK_GNSS_STATIC_OBS_ENABLE) && CONFIG_RTK_GNSS_STATIC_OBS_ENABLE
inline constexpr bool kGnssStaticObsEnabled = true;
#else
inline constexpr bool kGnssStaticObsEnabled = false;
#endif
inline constexpr size_t kGnssObsReservedBytes = 16384U;

#if defined(CONFIG_RTK_POWER_OFF_PRESS_MS)
inline constexpr uint32_t kPowerOffPressMs = static_cast<uint32_t>(CONFIG_RTK_POWER_OFF_PRESS_MS);
#else
inline constexpr uint32_t kPowerOffPressMs = 2500U;
#endif

/** 执行器编号；链路与 GNSS IO 分别绑核运行。 */
enum class ExecKind : uint8_t { kLink, kIo, kNet };

/**
 * @brief 读取模块或执行器的数值编号
 * @param value: 待转换或写入的值
 * @retval 与枚举底层值相同的 uint8_t 编号
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t id(ModuleKind value) noexcept
{
    return static_cast<uint8_t>(value);
}
/**
 * @brief 读取模块或执行器的数值编号
 * @param value: 待转换或写入的值
 * @retval 与枚举底层值相同的 uint8_t 编号
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t id(ExecKind value) noexcept
{
    return static_cast<uint8_t>(value);
}

/**
 * @brief 读取构建配置选定的蓝牙会话策略
 * @retval kPhonePreempt 手机抢占配置
 * @retval kConcurrent 其他配置
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr core::Policy policyFromConfig() noexcept
{
#if defined(CONFIG_RTK_LINK_POLICY_PHONE_PREEMPT)
    return core::Policy::kPhonePreempt;
#else
    return core::Policy::kConcurrent;
#endif
}
/**
 * @brief 取得会话策略的显示名
 * @param policy: 待显示的策略
 * @retval PHONE_PREEMPT 手机抢占策略
 * @retval CONCURRENT 其余值
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] inline const char *policyName(core::Policy policy) noexcept
{
    return policy == core::Policy::kPhonePreempt ? "PHONE_PREEMPT" : "CONCURRENT";
}

} // namespace app
