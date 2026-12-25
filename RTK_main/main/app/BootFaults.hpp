// 启动期组件故障位：组件失败只记录并跳过，由控制台、日志与网页上报（ADR-0011 §7.2）。
// 纯常量与纯函数，无平台依赖，线程/ISR 安全。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace app {

/** 可跳过的启动组件；数值为 DataCenter::bootFaults 的位号，名称进入网页协议，只能追加。 */
enum class BootFault : uint8_t {
    kBoard,     // 板型未识别：按无外设板型运行
    kPowerHold, // 电源保持失败
    kConsole,
    kDebug,
    kStorage,
    kGnss,
    kCellular,
    kOled,
    kIndicator,
    kPower,
    kRtcm,
    kRadio, // 蓝牙与 Wi-Fi 都未能启动
    kN2k,
    kCount,
};

inline constexpr std::array<std::string_view, static_cast<size_t>(BootFault::kCount)>
    kBootFaultNames{"board", "power_hold", "console", "debug", "storage", "gnss", "cellular",
                    "oled",  "indicator",  "power",   "rtcm",  "radio",   "n2k"};

/**
 * @brief 取得故障对应的掩码位
 * @param fault: 故障项
 * @retval 单个置位的掩码
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint32_t faultBit(BootFault fault) noexcept
{
    return uint32_t{1U} << static_cast<unsigned>(fault); // 位号小于 32，移位合法。
}

/**
 * @brief 把失败的启动步骤映射为故障位
 * @param step: 步骤名
 * @retval 对应掩码；不对应单个组件的步骤返回 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint32_t faultForStep(std::string_view step) noexcept
{
    struct Entry {
        std::string_view step;
        BootFault fault;
    };
    constexpr std::array kEntries{
        Entry{"identify", BootFault::kBoard},  Entry{"power", BootFault::kPowerHold},
        Entry{"console", BootFault::kConsole}, Entry{"debug", BootFault::kDebug},
        Entry{"storage", BootFault::kStorage}, Entry{"io", BootFault::kGnss},
        Entry{"net", BootFault::kCellular},
    };
    for (const auto &entry : kEntries) {
        if (entry.step == step) {
            return faultBit(entry.fault);
        }
    }
    return 0U;
}

} // namespace app
