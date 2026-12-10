// SPP 重连策略的 C 接口，移植自 rtk_spp_peer。
// 仅由控制任务调用。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PEER_RC_ADDR_LEN 6U

typedef enum {
    PEER_RC_STATE_IDLE = 0,
    PEER_RC_STATE_DISCOVERING = 1,
    PEER_RC_STATE_CONNECTING = 2,
    PEER_RC_STATE_CONNECTED = 3,
    PEER_RC_STATE_BACKOFF = 4,
    PEER_RC_STATE_STOPPED = 5,
} peer_rc_state_t;

typedef enum {
    PEER_RC_ACT_NONE = 0,
    PEER_RC_ACT_START_SDP = 1,
    PEER_RC_ACT_CONNECT = 2,
} peer_rc_action_type_t;

typedef struct {
    peer_rc_action_type_t type;
    uint8_t scn;
} peer_rc_action_t;

typedef struct {
    peer_rc_state_t state;
    uint32_t next_attempt_in_ms;
    uint32_t attempts;
    uint32_t sdp_queries;
    uint32_t failures;
    uint32_t connects;
    uint32_t disconnects;
    uint32_t last_delay_ms;
    bool has_target;
    uint8_t target[PEER_RC_ADDR_LEN];
} peer_rc_status_t;

/** @brief 初始化重连策略 @param seed: 抖动种子 @retval true 配置有效 @note 仅控制任务 */
bool peer_rc_init(uint32_t seed);
/** @brief 设置目标 @param addr: 6 字节蓝牙地址 @note 仅控制任务 */
void peer_rc_set_target(const uint8_t addr[PEER_RC_ADDR_LEN]);
/** @brief 清除目标和连接参数 @note 仅控制任务 */
void peer_rc_clear_target(void);
/** @brief 查询目标是否存在 @retval true 已设置 @note 仅控制任务 */
bool peer_rc_has_target(void);
/** @brief 复制目标 @param out_addr: 6 字节输出 @retval true 已复制 @note 仅控制任务 */
bool peer_rc_get_target(uint8_t out_addr[PEER_RC_ADDR_LEN]);
/** @brief 开始重连 @param now_ms: 时刻 @param out: 动作输出 @retval true 已启动 @note 仅控制任务 */
bool peer_rc_start(uint32_t now_ms, peer_rc_action_t *out);
/** @brief 停止重连 @note 仅控制任务 */
void peer_rc_stop(void);
/** @brief 推进重连策略 @param now_ms: 时刻 @retval 待执行动作 @note 仅控制任务 */
peer_rc_action_t peer_rc_poll(uint32_t now_ms);
/**
 * @brief 处理 SDP 结果
 * @param ok: SDP 是否成功
 * @param scn: 远端 RFCOMM 服务频道
 * @param now_ms: 时刻
 * @retval 待执行动作
 * @note 仅控制任务
 */
peer_rc_action_t peer_rc_on_sdp_result(bool ok, uint8_t scn, uint32_t now_ms);
/** @brief 标记 SPP 已连接 @param now_ms: 时刻 @retval 待执行动作 @note 仅控制任务 */
peer_rc_action_t peer_rc_on_open(uint32_t now_ms);
/** @brief 处理连接失败 @param now_ms: 时刻 @retval 待执行动作 @note 仅控制任务 */
peer_rc_action_t peer_rc_on_connect_failed(uint32_t now_ms);
/** @brief 处理连接关闭 @param now_ms: 时刻 @retval 待执行动作 @note 仅控制任务 */
peer_rc_action_t peer_rc_on_close(uint32_t now_ms);
/** @brief 获取重连状态 @param now_ms: 时刻 @param out: 状态输出 @note 仅控制任务 */
void peer_rc_get_status(uint32_t now_ms, peer_rc_status_t *out);
/** @brief 转换状态名称 @param state: 状态 @retval 静态字符串 @note 无副作用 */
const char *peer_rc_state_name(peer_rc_state_t state);

#ifdef __cplusplus
}
#endif
