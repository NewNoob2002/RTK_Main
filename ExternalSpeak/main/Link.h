// 外置喇叭经典 SPP 客户端接口。
// 控制任务独占链路状态；蓝牙回调只复制事件入队。
#pragma once

#include "AlarmLogic.h"
#include "Power.h"
#include "ReconnectBridge.h"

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

/** @brief 停止链路并清除关机前的报警 @note 仅控制任务 */
void link_stop(void);

/** @brief 打印链路、目标、统计与最近 0x40 @note 仅控制任务 */
void link_print_status(void);
