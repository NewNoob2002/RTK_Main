// extspk 命名空间的目标 MAC 与音量设置。
// 仅由正常模式控制任务调用；NVS 写入可能阻塞。
#pragma once

#include "ReconnectBridge.h"

#define STORE_DEFAULT_VOLUME 60U

/** @brief 打开设置存储 @note 控制任务启动时调用一次 */
void store_init(void);

/**
 * @brief 读出已保存的目标
 * @param addr: 6 字节地址输出
 * @retval true 已读取完整地址
 * @note 仅控制任务
 */
bool store_load_target(uint8_t addr[PEER_RC_ADDR_LEN]);

/**
 * @brief 保存或清除目标
 * @param addr: 6 字节地址；NULL 清除
 * @retval true 修改已提交
 * @note 仅控制任务
 */
bool store_save_target(const uint8_t addr[PEER_RC_ADDR_LEN]);

/** @brief 读取音量 @retval 0～100，缺失或无效时为 60 @note 仅控制任务 */
uint8_t store_load_volume(void);

/**
 * @brief 保存音量
 * @param volume: 0～100 的百分比
 * @retval true 修改已提交
 * @note 仅控制任务
 */
bool store_save_volume(uint8_t volume);
