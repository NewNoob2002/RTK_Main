// 产品装配用的变长应答 credit 接口，复用 SPP 应答环。
// 仅链路任务调用，非 ISR，不阻塞、不分配。
#pragma once

#include "SppServer.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 按指定字节数预留同一会话的应答环空间。
 * @param handle: SPP 会话句柄。
 * @param len: 整帧容量，1..SPP_SERVER_REPLY_CAPACITY。
 * @param[out] token: 成功时返回凭证，由 spp_server_tx_commit/cancel 消费。
 * @retval ESP_OK 预留成功。
 * @retval ESP_ERR_TIMEOUT 暂无足够空间。
 * @retval ESP_ERR_NOT_FOUND 会话已不存在。
 * @retval ESP_ERR_INVALID_ARG 参数无效。
 * @retval ESP_ERR_INVALID_STATE 驱动未启动。
 */
esp_err_t spp_server_reply_reserve_bytes(uint32_t handle, size_t len, spp_server_tx_token_t *token);

#ifdef __cplusplus
}
#endif
