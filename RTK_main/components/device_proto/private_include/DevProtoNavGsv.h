// 0x0A Nav GSV 长应答的内部编码接口。
// 无共享状态、无分配、不阻塞，ISR 安全。
#pragma once

#include "DevProtoFrame.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEV_PROTO_NAV_GSV_ID          (0x0AU)
#define DEV_PROTO_NAV_GSV_MAX_PAYLOAD (1024U)
#define DEV_PROTO_NAV_GSV_MAX_FRAME                                                                \
    (DEV_PROTO_HEADER_LEN + DEV_PROTO_NAV_GSV_MAX_PAYLOAD + DEV_PROTO_CRC_LEN)

/**
 * @brief 在已有 GSV 负载的缓冲中补齐 0x0A 应答头和 CRC32。
 * @param[in,out] out: 完整帧缓冲，负载已位于偏移 DEV_PROTO_HEADER_LEN。
 * @param out_size: 整个缓冲区容量。
 * @param payload_len: 1..1024 的有效负载字节数。
 * @retval DEV_PROTO_OK 帧已就绪。
 * @retval DEV_PROTO_ERR_ARG 参数无效。
 * @retval DEV_PROTO_ERR_SPACE 缓冲不足。
 */
dev_proto_err_t dev_proto_build_nav_gsv(uint8_t *out, size_t out_size, uint16_t payload_len);

#ifdef __cplusplus
}
#endif
