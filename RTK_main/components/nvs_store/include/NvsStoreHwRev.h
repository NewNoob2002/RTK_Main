// 硬件版本 hw_rev 的读写接口；冻结 C API 仍定义于 NvsStore.h。
#pragma once

#include <stddef.h>

#include "esp_err.h"

#define NVS_STORE_HW_REV_MAX (12U) /* 不含结尾 0 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 优先读取 cfg 硬件版本，缺失或不可读时尝试系统副本。
 * @param[out] out: 以 NUL 结尾的字符缓冲，失败时清空。
 * @param out_size: 缓冲容量，至少 NVS_STORE_HW_REV_MAX + 1 字节。
 * @retval ESP_OK 已读取；ESP_ERR_NVS_NOT_FOUND 未写入，使用板型默认版本；其他为参数或 NVS 错误。
 * @note 任务上下文，可阻塞，非 ISR。
 */
esp_err_t nvs_store_get_hw_rev(char *out, size_t out_size);

/**
 * @brief 写入并提交两份硬件版本，cfg 为权威副本。
 * @param hw_rev: 最长 NVS_STORE_HW_REV_MAX 的 NUL 结尾字符串；空字符串删除两份副本。
 * @retval ESP_OK 两份均已提交；其他为参数或 NVS 错误。
 * @note 由存储任务串行调用，可阻塞，非 ISR。
 */
esp_err_t nvs_store_set_hw_rev(const char *hw_rev);

#ifdef __cplusplus
}
#endif
