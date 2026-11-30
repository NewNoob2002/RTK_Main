// 配置服务的板级路由选择，由固件组合根使用。
// 仅启动期调用，非 ISR，不分配、不阻塞。
#pragma once

#include <array>
#include <cstddef>

#include "core/CommandRouter.hpp"

namespace core::services {

inline constexpr size_t kConfigRouteCount = 3U;

/** @brief 为当前板型准备配置路由，路由器在 init 时复制表项。
 *  @param hasRadio: 板型具备电台能力时为 true。
 *  @return 供启动期登记的工作模式、电台、日志路由。
 *  @note 仅启动期调用，非 ISR，不分配、不阻塞。 */
[[nodiscard]] std::array<Route, kConfigRouteCount> configRoutes(bool hasRadio) noexcept;

} // namespace core::services
