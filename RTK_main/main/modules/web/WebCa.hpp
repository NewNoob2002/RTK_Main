// Wi-Fi 配置模式的 CA HTTP 路由。仅启动已初始化的 httpd 调用，非 ISR。
#pragma once

#include <span>

#include "esp_http_server.h"

namespace app {

inline constexpr size_t kCaHttpScratchBytes = 512U;

/** @brief 注册 CA 的三个 HTTP 路由与 408 超时应答。 @param server: HTTPD 句柄。
 * @param workspace: httpd 独占缓冲，生命周期覆盖已注册路由。
 * @retval ESP_OK 全部登记成功。 @retval 其他 HTTPD 错误。 */
[[nodiscard]] esp_err_t registerCaHandlers(httpd_handle_t server,
                                           std::span<char, kCaHttpScratchBytes> workspace) noexcept;

} // namespace app
