// ADR-0029 布局版本与命名空间；冻结 C API 仍定义于 NvsStore.h。
#pragma once

#include "esp_err.h"

#define NVS_STORE_LAYOUT_KEY     "layout"
#define NVS_STORE_LAYOUT_MIN     1U
#define NVS_STORE_LAYOUT_CURRENT 2U

#define NVS_STORE_LEGACY_NAMESPACE "rtk"
#define NVS_STORE_GNSS_NAMESPACE   "gnss"
#define NVS_STORE_LINK_NAMESPACE   "link"
#define NVS_STORE_HTTP_NAMESPACE   "http"
#define NVS_STORE_MQTT_NAMESPACE   "mqtt"
#define NVS_STORE_DEBUG_NAMESPACE  "dbg"
#define NVS_STORE_BOOT_NAMESPACE   "boot"
#define NVS_STORE_ALARM_KEY        "alarm_wl"

/* ADR-0029 §3 预留的用户配置命名空间（均随 erase_user 清除）。 */
#define NVS_STORE_MARKS_NAMESPACE "marks"
#define NVS_STORE_IMU_NAMESPACE   "imu"
#define NVS_STORE_ALARM_NAMESPACE "alarm"
#define NVS_STORE_PP_NAMESPACE    "pp"
#define NVS_STORE_WIFI_NAMESPACE  "wifi"
#define NVS_STORE_RADIO_NAMESPACE "radio"
#define NVS_STORE_LOG_NAMESPACE   "log"
#define NVS_STORE_UI_NAMESPACE    "ui"
#define NVS_STORE_POWER_NAMESPACE "power"
#define NVS_STORE_OTA_NAMESPACE   "ota"
#define NVS_STORE_PROF_NAMESPACE  "prof"
#define NVS_STORE_SYS_NAMESPACE   "sys"
#define NVS_STORE_AUTH_NAMESPACE  "auth"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 清空已有 cfg 命名空间并提交。 @param ns: 目标命名空间。
 * @retval ESP_OK 已清空或不存在；其他为 NVS 错误。 @note 可阻塞，调用方须串行化。 */
esp_err_t nvs_store_clear_cfg_namespace(const char *ns);

/** @brief 清除 cfg 分区下除围栏外的全部用户命名空间（ADR-0029 §4.4 低版本恢复）。
 * @retval ESP_OK 已清除；其他为 NVS 错误。 @note 可阻塞，调用方须串行化。 */
esp_err_t nvs_store_clear_user_except_fence(void);

/** @brief 仅删除 cfg 分区指定命名空间内的单个键，不影响同命名空间其他键。
 * @param ns: 目标命名空间。 @param key: 键名。
 * @retval ESP_OK 已删除或本就不存在；其他为 NVS 错误。 @note 可阻塞，调用方须串行化。 */
esp_err_t nvs_store_erase_cfg_key(const char *ns, const char *key);

/** @brief 写入并提交当前布局版本。 @retval ESP_OK 已提交；其他为 NVS 错误。
 * @note 可阻塞，调用方须串行化。 */
esp_err_t nvs_store_write_current_layout(void);

#ifdef __cplusplus
}
#endif
