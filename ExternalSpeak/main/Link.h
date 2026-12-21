// 外置喇叭经典 SPP 客户端接口。
// 控制任务独占链路状态；蓝牙回调只复制事件入队。
#pragma once

#include "AlarmLogic.h"
#include "Dbg1Proto.h"
#include "Power.h"
#include "ReconnectBridge.h"

#define LINK_SCAN_MAX_DEVICES 16U

typedef struct {
    bool has_local_mac;
    uint8_t local_mac[PEER_RC_ADDR_LEN];
    char local_name[DBG1_BT_NAME_MAX + 1U];
    bool spp_connected;
    uint8_t rc_state;
    bool has_target;
    uint8_t target_mac[PEER_RC_ADDR_LEN];
    bool seen_status;
    uint32_t last_status_age_ms;
    uint32_t attempts;
    uint32_t sdp_queries;
    uint32_t failures;
    uint32_t connects;
    uint32_t disconnects;
    uint32_t next_attempt_ms;
    uint32_t control_drops;
    bool scanning;
    uint8_t scan_count;
} link_status_snapshot_t;

/**
 * @brief 初始化经典蓝牙与重连策略
 * @param target: 已保存的 6 字节目标；NULL 表示等待控制台设置
 * @note 仅控制任务在正常模式调用一次
 */
void link_init(const uint8_t target[PEER_RC_ADDR_LEN]);

/**
 * @brief 切换或清除目标，关闭旧会话
 * @param target: 6 字节目标；NULL 表示清除
 * @note 仅控制任务；调用者先提交 NVS
 */
void link_set_target(const uint8_t target[PEER_RC_ADDR_LEN]);

/**
 * @brief 处理蓝牙事件、超时、重连和周期心跳
 * @param power: 最近的电源快照
 * @param test_tone: 非静音时为控制台试听音型
 * @param audio_enabled: 音频就绪且音量大于 0
 * @retval 控制任务应提交给音频任务的音型
 * @note 仅控制任务周期调用；无等待队列操作
 */
alarm_tone_t link_poll(power_status_t power, alarm_tone_t test_tone, bool audio_enabled);

/** @brief 读取本轮音量。 @param local: v1 控制台音量。 @retval 生效百分比。 */
uint8_t link_volume(uint8_t local);

/** @brief 停止链路并清除关机前的报警 @note 仅控制任务 */
void link_stop(void);

/** @brief 打印链路、目标、统计与最近 0x40 @note 仅控制任务 */
void link_print_status(void);

/** @brief 读取结构化蓝牙身份、SPP 链路与扫描状态快照 @note 仅控制任务 */
void link_get_status(link_status_snapshot_t *out);

/** @brief 启动经典蓝牙 GAP 扫描（2..15 秒） @retval true 已提交启动 @note 仅控制任务 */
bool link_scan_start(uint8_t duration_s);

/** @brief 停止经典蓝牙 GAP 扫描 @note 仅控制任务 */
void link_scan_stop(void);

/** @brief 复制当前蓝牙扫描结果，返回总条数 @note 仅控制任务 */
uint8_t link_scan_results(bool *scanning, dbg1_scan_entry_t *out, uint8_t max_count);

/** @brief 链路层产生的一次性本地提示音事件位掩码 */
typedef enum {
    LINK_PROMPT_NONE = 0U,
    LINK_PROMPT_PAIR_OK = 1U << 0,
    LINK_PROMPT_PAIR_FAIL = 1U << 1,
    LINK_PROMPT_CONNECTED = 1U << 2,
    LINK_PROMPT_DISCONNECTED = 1U << 3,
    LINK_PROMPT_UNPAIRED = 1U << 4,
    LINK_PROMPT_RTK_PAIR_WIN = 1U << 5,
} link_prompt_event_t;

/**
 * @brief 读取并清零链路层产生的一次性提示音事件位掩码
 * @retval link_prompt_event_t 组合掩码
 * @note 仅控制任务调用
 */
uint32_t link_take_prompt_events(void);

/**
 * @brief 查询当前是否处于等待新目标配对完成的状态
 * @retval true 正在等待首次 accepted 或失败
 * @note 仅控制任务调用
 */
bool link_is_pairing(void);
