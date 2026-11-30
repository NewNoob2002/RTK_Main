/* SPP 缓冲区诊断快照与产品角色镜像。任务上下文调用，非 ISR。 */
#pragma once

#include "SppServer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SPP_SERVER_PEAK_PROBE,
    SPP_SERVER_PEAK_PHONE,
    SPP_SERVER_PEAK_ALARM,
    SPP_SERVER_PEAK_ROLE_COUNT
} spp_server_peak_role_t;

typedef struct {
    uint32_t handle;
    spp_server_peak_role_t role;
} spp_server_role_sample_t;

typedef struct {
    uint16_t role_hwm[SPP_SERVER_PEAK_ROLE_COUNT];
    uint16_t max_indication;
    uint32_t drops;
    spp_server_peak_role_t role;
    bool connected;
} spp_server_rx_peak_t;

/** @brief 按当前角色记录一个 RX 使用量。调用方持原有驱动锁。
 * @param peak: 已绑定驱动槽的统计。 @param used: 当前缓冲占用。 */
static inline void spp_server_rx_peak_record(spp_server_rx_peak_t *peak, uint16_t used)
{
    if (used > peak->role_hwm[peak->role]) {
        peak->role_hwm[peak->role] = used;
    }
}

typedef struct {
    uint16_t hwm;
    uint16_t max_reserve;
    uint32_t no_space;
} spp_server_tx_peak_t;

typedef struct {
    spp_server_rx_peak_t rx[SPP_SERVER_MAX_SESSIONS];
    spp_server_tx_peak_t tx[SPP_SERVER_MAX_SESSIONS];
    uint32_t pull_calls;
    uint32_t pull_bytes;
    uint32_t pull_chunked;
    uint8_t inflight;
    uint8_t inflight_hwm;
    uint8_t slot_inflight_hwm[SPP_SERVER_MAX_SESSIONS];
    uint16_t merge_max;
} spp_server_buffer_peaks_t;

/** @brief 复用 RX 快照临界区，同步驱动槽到产品角色的映射。仅 kLink。
 * @param stats: 常规 RX 统计输出。
 * @param roles: 本轮角色与句柄，固定 SPP_SERVER_MAX_SESSIONS 个元素。 */
void spp_server_rx_stats_with_roles(spp_server_rx_stats_t *stats,
                                    const spp_server_role_sample_t *roles);

/** @brief 获取诊断快照或复位诊断窗口。任务安全。
 * @param out: 快照输出；NULL 表示复位。 */
void spp_server_buffer_peaks(spp_server_buffer_peaks_t *out);

#ifdef __cplusplus
}
#endif
