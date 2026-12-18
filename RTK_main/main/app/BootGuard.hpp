// 启动失败分级与持久化记录编解码，不依赖平台。
#pragma once

#include <cstdint>
#include <optional>

namespace app::boot_guard {

enum class ResetKind : uint8_t { kPowerOn, kSoftware, kFault };
enum class Tier : uint8_t { kNormal, kSafeDefaults, kSwitchSlot, kRecovery };

struct State {
    uint8_t count = 0U;
    bool stable = false;
    bool recovery = false;
};

inline constexpr uint8_t kSafeThreshold = 3U;
inline constexpr uint8_t kSwitchThreshold = 5U;
inline constexpr uint8_t kRecoveryThreshold = 7U;
// 切槽后的软件复位撤销一次计数，进入安全默认档；新槽再失败则进入恢复档。
inline constexpr uint8_t kSwitchMark = kRecoveryThreshold;

/**
 * @brief 合并两份持久化状态。同计数时，两份均稳定才算稳定，任一份处于恢复档即保留恢复标志。
 * @param nvs: NVS 状态，无效或不可用时为空。
 * @param rtc: RTC 状态，无效或不可用时为空。
 * @retval 计数较大的状态、合并结果或全零缺省。
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] State merge(std::optional<State> nvs, std::optional<State> rtc) noexcept;

/**
 * @brief 用复位原因结算上一次启动的连续失败计数。
 * @param reset: 本次复位类型。
 * @param merged: 合并后的持久化状态。
 * @retval 计入本次启动前的连续失败次数。
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] uint8_t previousFailures(ResetKind reset, State merged) noexcept;

/**
 * @brief 按连续失败次数选择启动档位。
 * @param previous: 计入本次启动前的连续失败次数。
 * @param recoveryAvailable: 当前构建是否包含 Wi-Fi 配置功能。
 * @retval 本次启动档位。
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] Tier tierFor(uint8_t previous, bool recoveryAvailable) noexcept;

/** @brief 饱和递增启动计数。 @param previous: 上一次计数。 @retval 本次计数。 @note 纯计算。 */
[[nodiscard]] uint8_t nextCount(uint8_t previous) noexcept;

/**
 * @brief 计算本次启动开始时写入的记录。
 * @param previous: 计入本次启动前的连续失败次数。
 * @param recovery: 本次是否进入恢复档。
 * @param chargeStandby: 本次是否为充电待机启动。
 * @retval 普通启动先计入一次未完成；充电待机不计入，原样保留已结算计数且不带恢复标志。
 * @note 纯计算。充电待机只亮屏显示电量，插拔充电器不足稳定时长就断电是正常使用，
 *       计入会让快速插拔 3 次后的正常开机进入安全默认档（REQ-007 C9）。
 */
[[nodiscard]] State attemptState(uint8_t previous, bool recovery, bool chargeStandby) noexcept;

/**
 * @brief 计算充电待机按键唤醒（软件复位）前写入的记录。
 * @param previous: 充电待机启动时结算的连续失败次数。
 * @retval 补记一次计数且不带恢复标志，软件复位撤销一次后仍得到 previous，不借唤醒退出恢复档。
 * @note 纯计算。
 */
[[nodiscard]] State standbyWakeState(uint8_t previous) noexcept;

struct RtcRecord {
    uint32_t value;
    uint32_t check;
};

/** @brief 编码 RTC 双字记录。 @param state: 启动计数和标志。 @retval 带校验字的记录。 @note 纯计算。 */
[[nodiscard]] RtcRecord encodeRtc(State state) noexcept;

/**
 * @brief 校验并解码 RTC 双字记录。
 * @param value: 数据字。
 * @param check: 校验字。
 * @retval 合法状态，校验不符或保留位非零时为空。
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] std::optional<State> decodeRtc(uint32_t value, uint32_t check) noexcept;

/** @brief 编码 NVS 标志。 @param state: 启动状态。 @retval bit0 为 stable，bit1 为 recovery。 @note 纯计算。 */
[[nodiscard]] uint8_t encodeFlags(State state) noexcept;

/**
 * @brief 根据计数和标志还原启动状态。
 * @param count: 连续失败计数。
 * @param flags: bit0 为 stable，bit1 为 recovery。
 * @retval 解码后的启动状态。
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] State decodeState(uint8_t count, uint8_t flags) noexcept;

} // namespace app::boot_guard
