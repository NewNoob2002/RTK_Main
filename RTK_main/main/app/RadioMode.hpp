// 启动射频模式、一次性请求和模块启用条件（ADR-0017）。
// 纯查询可在任意任务或 ISR 调用，RTC 请求接口的线程约束见各函数。
#pragma once

#include <cstdint>
#include <optional>

#include "app/ModuleKind.hpp"
#include "board/PowerLogic.hpp"
#include "def/OledDef.hpp"

namespace app {

/** kWifiConfig 中释放 BTDM 内存后，本次启动禁止调用蓝牙栈 API（含控制器、Bluedroid、SPP）。 */
enum class RadioMode : uint8_t { kBluetooth, kWifiConfig };
/**
 * 切换原因；数值写入 RTC 记录，只能追加。
 * kBootFault 表示另一种射频启动失败后的自动回落；kFirstConfig 由每次启动重新判定，不写入 RTC。
 */
enum class RadioReason : uint8_t {
    kConsole,
    kPhone,
    kWebExit,
    kIdle,
    kUi,
    kBootFault,
    kFirstConfig
};
enum class ModuleEnable : uint8_t { kAlways, kNormalOnly, kBtOnly, kWifiOnly };

struct RadioSelection {
    RadioMode mode = RadioMode::kBluetooth;
    std::optional<RadioReason> reason{};
};

/**
 * @brief 启动失败时选择另一种射频，使蓝牙或网页 OTA 至少有一个可用
 * @param current: 本次启动的射频与切换原因
 * @retval 需要重启进入的射频；本次已是回落结果时为空，避免两种射频都故障时来回重启
 * @note 纯函数，线程和 ISR 安全。充电待机、恢复模式与未编入 Wi-Fi 由调用方排除。
 */
[[nodiscard]] constexpr auto fallbackRadio(const RadioSelection &current) noexcept
    -> std::optional<RadioMode>
{
    if (current.reason == RadioReason::kBootFault) {
        return std::nullopt;
    }
    return current.mode == RadioMode::kBluetooth ? RadioMode::kWifiConfig : RadioMode::kBluetooth;
}

/**
 * @brief 判断启动运行档与射频模式是否启用该模块
 * @param bootMode: 本次启动运行档（正常或充电待机）
 * @param mode: 启动选定的射频模式
 * @param enable: 模块登记的启用条件
 * @retval true 模块应装配并运行
 * @retval false 跳过此模块
 * @note 纯查询，线程和 ISR 安全。
 */
[[nodiscard]] constexpr bool moduleEnabled(board::BootMode bootMode, RadioMode mode,
                                           ModuleEnable enable) noexcept
{
    if (enable == ModuleEnable::kAlways) {
        return true;
    }
    if (bootMode != board::BootMode::kNormal) {
        return false;
    }
    return enable == ModuleEnable::kNormalOnly ||
           (mode == RadioMode::kBluetooth && enable == ModuleEnable::kBtOnly) ||
           (mode == RadioMode::kWifiConfig && enable == ModuleEnable::kWifiOnly);
}

/**
 * @brief 判断正常启动下射频模式是否启用该模块
 * @param mode: 启动选定的射频模式
 * @param enable: 模块登记的启用条件
 * @retval true 模块应装配并运行
 * @retval false 跳过此模块
 * @note 纯查询，线程和 ISR 安全。
 */
[[nodiscard]] constexpr bool moduleEnabled(RadioMode mode, ModuleEnable enable) noexcept
{
    return moduleEnabled(board::BootMode::kNormal, mode, enable);
}

/**
 * @brief 检查模块是否属于恢复模式最小集合。
 * @param kind: 注册清单中的模块类型。
 * @retval true 恢复模式允许装配；false 跳过可能触发启动循环的外设与链路模块。
 * @note 纯查询，线程和 ISR 安全。
 */
[[nodiscard]] constexpr bool recoveryModule(ModuleKind kind) noexcept
{
    return kind == ModuleKind::kStorage || kind == ModuleKind::kSystem ||
           kind == ModuleKind::kPower || kind == ModuleKind::kWeb || kind == ModuleKind::kDebug;
}

/**
 * @brief 用启动档、射频模式和恢复模式判断是否启用模块。
 * @param bootMode: 本次启动运行档。
 * @param mode: 本次启动选定的射频模式。
 * @param enable: 模块登记的启用条件。
 * @param recovery: 是否只装配恢复模式模块。
 * @param kind: 注册清单中的模块类型。
 * @retval true 模块应装配并运行；false 跳过模块。
 * @note 纯查询，线程和 ISR 安全。
 */
[[nodiscard]] constexpr bool moduleEnabled(board::BootMode bootMode, RadioMode mode,
                                           ModuleEnable enable, bool recovery,
                                           ModuleKind kind) noexcept
{
    return moduleEnabled(bootMode, mode, enable) && (!recovery || recoveryModule(kind));
}

/**
 * @brief 取得用于启动和控制台输出的模式名
 * @param mode: 射频模式
 * @retval 静态短名 bt 或 wifi
 * @note 纯查询，线程和 ISR 安全。
 */
[[nodiscard]] constexpr const char *radioModeName(RadioMode mode) noexcept
{
    return mode == RadioMode::kWifiConfig ? "wifi" : "bt";
}

/**
 * @brief 取得用于启动和控制台输出的请求原因名
 * @param reason: 上一次被接受的请求原因
 * @retval 静态原因短名，无请求时返回 default
 * @note 纯查询，线程和 ISR 安全。
 */
[[nodiscard]] const char *radioReasonName(std::optional<RadioReason> reason) noexcept;

/**
 * @brief 编码为包含 magic、mode、reason 和 CRC-8 的单字 RTC 记录
 * @param mode: 待请求的射频模式
 * @param reason: 切换原因
 * @retval 编码后的记录
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] uint32_t encodeRadioRecord(RadioMode mode, RadioReason reason) noexcept;

/**
 * @brief 校验并解码 RTC 请求记录
 * @param record: 待读取的单字记录
 * @retval 有效请求或默认蓝牙选择
 * @note 纯计算，线程和 ISR 安全。
 */
[[nodiscard]] RadioSelection decodeRadioRecord(uint32_t record) noexcept;

/**
 * @brief 读取并立即清除请求记录，只接受软件重启传来的请求
 * @param record: 需清除的单字记录
 * @param softwareReset: 本次复位是否来自 esp_restart
 * @retval 有效请求或默认蓝牙选择
 * @note 启动期单线程，非 ISR，不阻塞。volatile 确保读写跨复位保留区。
 */
[[nodiscard]] RadioSelection consumeRadioRecord(volatile uint32_t &record,
                                                bool softwareReset) noexcept;

/**
 * @brief 保存一次性请求并通过 esp_restart 切换模式
 * @param mode: 下次启动的射频模式
 * @param reason: 切换原因
 * @note 仅任务调用，非 ISR，调用者须串行化重启请求。构建关闭本功能时重启采用蓝牙。
 */
[[noreturn]] void requestRadioMode(RadioMode mode, RadioReason reason) noexcept;

#if defined(ESP_PLATFORM)
/**
 * @brief 通知 OLED 显示重启/切换提示并等待刷帧与 I2C 静默（<= 300 ms），持 I2C 锁执行 esp_restart
 * @param banner: 重启前 OLED 过渡提示类型；kKeepFrame 表示保留当前终帧仅静默 I2C
 * @note 仅任务调用，非 ISR，调用者须串行化重启请求。
 */
[[noreturn]] void restartWithOledQuiesce(RebootBanner banner) noexcept;
#endif

/**
 * @brief 消费 RTC 内存中的一次性请求。功能关闭时也清除记录，并返回默认蓝牙选择。
 * @retval 本次启动选择的模式与原因
 * @note 仅启动任务调用一次，非 ISR，不阻塞。
 */
[[nodiscard]] RadioSelection consumeRadioRequest() noexcept;

} // namespace app
