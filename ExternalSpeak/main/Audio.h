// I2S 音型和功放电源控制接口。
// 控制任务通过静态队列向音频任务传递配置。
#pragma once

#include "AlarmLogic.h"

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
 * @brief 提交最新的音型与音量
 * @param tone: 要生成的音型
 * @param volume: 线性音量百分比 0～100
 * @note 控制任务调用；非阻塞
 */
void audio_set(alarm_tone_t tone, uint8_t volume);

/**
 * @brief 关闭功放与升压并等待音频任务确认
 * @retval true 输出已安全关断
 * @retval false GPIO 操作失败或任务未确认
 * @note 控制任务调用；音频任务收到关断请求后保持静音直至复位
 */
bool audio_shutdown(void);
