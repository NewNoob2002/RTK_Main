// I2S 音型和功放电源控制接口。
// 控制任务通过静态队列向音频任务传递配置。
#pragma once

#include "AlarmLogic.h"
#include "Prompt.h"

/**
 * @brief 在判定供电模式前关闭升压和功放
 * @note 启动时调用一次；音频任务启动后由它独占功放 GPIO
 */
void audio_prepare(void);

/**
 * @brief 初始化 I2S 并启动音频任务
 * @retval true 音频任务就绪
 * @retval false 外设或任务初始化失败
 * @note 控制任务只在正常模式调用一次
 */
bool audio_start(void);

/**
 * @brief 提交最新的音型与音量（不播放提示音）
 * @param tone: 要生成的音型
 * @param volume: 线性音量百分比 0～100
 * @note 控制任务调用；非阻塞
 */
void audio_set(alarm_tone_t tone, uint8_t volume);

/**
 * @brief 提交最新的音型、音量及可选的本地提示音
 * @param tone: 高优先级音型（报警、试响或断链报警）
 * @param volume: 音型线性音量百分比 0～100
 * @param prompt_id: 提示音编号，PROMPT_NONE 表示无提示
 * @param prompt_seq: 非零提示序号，变化时音频任务开始播放
 * @param prompt_volume: 提示音生效音量百分比 0～100
 * @note 控制任务调用；单槽覆盖队列，非阻塞
 */
void audio_set_prompt(alarm_tone_t tone, uint8_t volume, prompt_id_t prompt_id, uint32_t prompt_seq,
                      uint8_t prompt_volume);

/**
 * @brief 读取音频任务已完成或已中止的最新提示音序号
 * @retval 序号，0 表示尚无已完成的提示音
 * @note 原子读取，可由控制任务安全调用
 */
uint32_t audio_prompt_done_seq(void);

/**
 * @brief 关闭功放与升压并等待音频任务确认
 * @retval true 输出已安全关断
 * @retval false GPIO 操作失败或任务未确认
 * @note 控制任务调用；音频任务收到关断请求后保持静音直至复位
 */
bool audio_shutdown(void);
