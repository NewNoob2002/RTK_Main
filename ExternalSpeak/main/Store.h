// extspk 命名空间的目标 MAC 与音量设置。
// 仅由正常模式控制任务调用；NVS 写入可能阻塞。
#pragma once

#include "DevProtoAlarmV2.h"
#include "ReconnectBridge.h"

#define STORE_DEFAULT_VOLUME        60U
#define STORE_DEFAULT_PROMPT_ENABLE 1U
#define STORE_DEFAULT_PROMPT_VOLUME 40U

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

/** @brief 读取已校验的提示参数。 @retval 失败使用协议默认值。 */
spk_params_t store_load_params(void);
/** @brief 提交提示参数。 @param cfg: 参数。 @retval true 成功。 */
bool store_save_params(const spk_params_t *cfg);

/**
 * @brief 读取当前目标是否已完成首次配对（收到 HELLO accepted=1）
 * @retval true 已配对过；缺失或无效时返回 false
 * @note 仅控制任务
 */
bool store_load_target_paired(void);

/**
 * @brief 保存当前目标是否已完成首次配对
 * @param paired: true 已配对；false 清除标志
 * @retval true 修改已提交
 * @note 仅控制任务
 */
bool store_save_target_paired(bool paired);

/**
 * @brief 读取本地提示音开关
 * @retval true 开启；缺失或无效时返回默认开启
 * @note 仅控制任务
 */
bool store_load_prompt_enable(void);

/**
 * @brief 保存本地提示音开关
 * @param enabled: 开关状态
 * @retval true 修改已提交
 * @note 仅控制任务
 */
bool store_save_prompt_enable(bool enabled);

/**
 * @brief 读取本地提示音音量上限
 * @retval 0～100，缺失或无效时为 STORE_DEFAULT_PROMPT_VOLUME（40）
 * @note 仅控制任务
 */
uint8_t store_load_prompt_volume(void);

/**
 * @brief 保存本地提示音音量上限
 * @param volume: 0～100 的百分比
 * @retval true 修改已提交
 * @note 仅控制任务
 */
bool store_save_prompt_volume(uint8_t volume);
