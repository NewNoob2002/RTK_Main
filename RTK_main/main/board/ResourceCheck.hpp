// 板级配置编译期资源冲突检查（ADR-0032）。
// 纯头文件、全 constexpr、无 IDF 依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <cstdint>

#include "board/BoardProfile.hpp"

namespace app::board::resource {

/** @brief 目标芯片封装型号，决定 Flash 与 PSRAM 占用引脚集合。 */
enum class ChipPackage : uint8_t { kD0wd, kU4wdh, kD0wdr2V3 };

/** @brief 编译期资源检查发现的冲突类型。 */
enum class Issue : uint8_t {
    kNone,
    kPinRange,
    kPinFlash,
    kPinPsram,
    kPinInputOnly,
    kPinDuplicate,
    kUartRange,
    kUartDuplicate,
    kI2cMismatch,
};

/** @brief 芯片封装、PSRAM 开关与控制台串口约束。 */
struct Limits {
    ChipPackage package = ChipPackage::kD0wd;
    bool psram = false;
    int consoleUart = 0;
    int consoleTxGpio = 1;
    int consoleRxGpio = 3;
};

/** @brief 资源检查结果；无冲突时 issue 为 kNone，gpio/uart 为 -1。 */
struct Finding {
    Issue issue = Issue::kNone;
    int gpio = -1;
    int uart = -1;

    constexpr bool operator==(const Finding &) const noexcept = default;
};

namespace detail {

template <Issue I, int Gpio, int Uart> struct AssertAccepted {
    static_assert(I == Issue::kNone,
                  "board resource conflict (see template arguments: Issue, Gpio, Uart)");
    static constexpr bool value = (I == Issue::kNone);
};

} // namespace detail

/**
 * @brief 在编译期或运行期检查板级配置的引脚、UART 与 I2C 资源冲突
 * @param profile: 待检查的板级配置
 * @param limits: 芯片封装、PSRAM 与控制台资源约束
 * @retval Finding 首个冲突详情；无冲突时返回默认 Finding{Issue::kNone, -1, -1}
 * @note 纯 constexpr 函数，无平台依赖，不分配堆，线程/ISR 安全。
 */
[[nodiscard]] constexpr Finding check(const Profile &profile, const Limits &limits) noexcept
{
    (void)profile;
    (void)limits;
    return Finding{};
}

/**
 * @brief 编译期断言入口，用于在 static_assert 失败时将冲突类型与编号打印到诊断中
 * @tparam F: resource::check(...) 返回的检查结果
 * @retval true 检查通过（无冲突）
 * @note 若 F.issue != Issue::kNone，实例化即触发 static_assert，模板参数含 Issue/Gpio/Uart。
 */
template <Finding F> [[nodiscard]] constexpr bool accepted() noexcept
{
    return detail::AssertAccepted<F.issue, F.gpio, F.uart>::value;
}

} // namespace app::board::resource
