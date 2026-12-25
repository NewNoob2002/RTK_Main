// ADR-0016 的命令及 help 动词组清单，供固件登记与主机断言共用。
// 纯 constexpr 查询，无外部依赖，可在任意任务或 ISR 调用。
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include "app/ConsoleProfile.hpp"

namespace app {

namespace console_registration {

using namespace std::string_view_literals;

/** @brief 判断命令能否在 kConsoleOnly 阶段执行
 * @param name: 顶层命令名
 * @retval true 允许诊断
 * @retval false 仅在正常运行阶段可用
 */
[[nodiscard]] constexpr bool isSafe(std::string_view name) noexcept
{
    constexpr std::array kSafeNames{"status"sv, "log"sv, "sys"sv, "config"sv, "radio"sv};
    return std::ranges::find(kSafeNames, name) != kSafeNames.end();
}

/** @brief 条件选取命令名。 @param enabled 是否启用。 @param name 命令名。 @retval 启用返回 name，否则空串。 */
[[nodiscard]] constexpr std::string_view pickName(bool enabled, std::string_view name) noexcept
{
    return enabled ? name : std::string_view{};
}

/**
 * @brief 取得档位的顶层命令名字表，顺序与登记一致
 * @param profile: 构建档位
 * @param gnssEnabled: 是否编译 GNSS 模块
 * @param traceEnabled: 是否编译追踪模块
 * @param wifiConfigEnabled: 是否允许切换到 Wi-Fi 配置模式
 * @param wsConsoleEnabled: 是否启用维护 WebSocket
 * @param cellularEnabled: 是否编译 4G 模块（net/ntrip/mqtt/http）
 * @param oledEnabled: 是否编译 OLED 模块
 * @param fenceEnabled: 是否编译围栏模块
 * @param n2k: 是否编译 NMEA 2000 模块
 * @retval 定长名字表，空项表示该命令关闭
 */
[[nodiscard]] constexpr auto commandNames(ConsoleProfile profile, bool gnssEnabled,
                                          bool traceEnabled, bool wifiConfigEnabled,
                                          bool wsConsoleEnabled = false,
                                          bool cellularEnabled = true, bool oledEnabled = true,
                                          bool fenceEnabled = true, bool n2k = false) noexcept
{
    const bool repl = profile != ConsoleProfile::kNone;
    const bool full = profile == ConsoleProfile::kDev ||
                      (profile == ConsoleProfile::kProduction && wsConsoleEnabled);
    const bool dev = profile == ConsoleProfile::kDev;
    return std::array{
        pickName(repl, "status"sv),
        pickName(repl, "log"sv),
        pickName(repl, "sys"sv),
        pickName(repl, "bt"sv),
        pickName(dev, "alarm"sv),
        pickName(repl, "config"sv),
        pickName(dev, "rtcm"sv),
        pickName(full && gnssEnabled, "gnss"sv),
        pickName(full && traceEnabled, "debug"sv),
        pickName(repl, "factory"sv),
        pickName(repl, "freset"sv),
        pickName(full, "power"sv),
        pickName(full && oledEnabled, "oled"sv),
        pickName(full && wifiConfigEnabled, "radio"sv),
        pickName(full, "ota"sv),
        pickName(repl && cellularEnabled, "net"sv),
        pickName(repl && cellularEnabled, "ntrip"sv),
        pickName(repl && cellularEnabled, "mqtt"sv),
        pickName(dev && cellularEnabled, "http"sv),
        pickName(repl, "ind"sv),
        pickName(repl && fenceEnabled, "fence"sv),
        pickName(repl, "ca"sv),
        pickName(full && n2k, "n2k"sv),
    };
}

/**
 * @brief 取得供 help 查询的动词组名字表，保留原展示顺序
 * @param profile: 构建档位
 * @param gnssEnabled: 是否编译 GNSS 模块
 * @param traceEnabled: 是否编译追踪模块
 * @param wifiConfigEnabled: 是否允许切换到 Wi-Fi 配置模式
 * @param wsConsoleEnabled: 是否启用维护 WebSocket
 * @param cellularEnabled: 是否编译 4G 模块（net/ntrip）
 * @param oledEnabled: 是否编译 OLED 模块
 * @param fenceEnabled: 是否编译围栏模块
 * @param n2k: 是否编译 NMEA 2000 模块
 * @retval 定长名字表，空项表示该动词组关闭
 */
[[nodiscard]] constexpr auto verbGroupNames(ConsoleProfile profile, bool gnssEnabled,
                                            bool traceEnabled, bool wifiConfigEnabled,
                                            bool wsConsoleEnabled = false,
                                            bool cellularEnabled = true, bool oledEnabled = true,
                                            bool fenceEnabled = true, bool n2k = false) noexcept
{
    const bool repl = profile != ConsoleProfile::kNone;
    const bool full = profile == ConsoleProfile::kDev ||
                      (profile == ConsoleProfile::kProduction && wsConsoleEnabled);
    const bool dev = profile == ConsoleProfile::kDev;
    return std::array{
        pickName(repl, "status"sv),
        pickName(repl, "log"sv),
        pickName(repl, "sys"sv),
        pickName(dev, "rtcm"sv),
        pickName(full && gnssEnabled, "gnss"sv),
        pickName(full && traceEnabled, "debug"sv),
        pickName(repl, "bt"sv),
        pickName(repl, "factory"sv),
        pickName(full, "power"sv),
        pickName(full && oledEnabled, "oled"sv),
        pickName(full && wifiConfigEnabled, "radio"sv),
        pickName(full, "ota"sv),
        pickName(repl && cellularEnabled, "net"sv),
        pickName(repl && cellularEnabled, "ntrip"sv),
        pickName(repl, "ind"sv),
        pickName(repl && fenceEnabled, "fence"sv),
        pickName(repl, "ca"sv),
        pickName(full && n2k, "n2k"sv),
    };
}

} // namespace console_registration
} // namespace app
