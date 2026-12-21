// ExternalSpeak 鸣响/提示音发声期间电池采样冻结与停响冷却滤波。
// 无平台依赖；每个状态实例由单个调用者独占。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "Power.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 停响后等待功放升压关断（Audio IDLE_MS=3000 ms）与电芯端电压回弹的冷却时长（ms）。 */
#define POWER_FILTER_COOLDOWN_MS 3500U

typedef struct {
    power_status_t status;
    uint32_t last_active_ms;
    bool initialized;
    bool cooldown_active;
} power_filter_t;

/**
 * @brief 初始化电池采样滤波状态
 * @param filter: 独占状态实例
 * @param initial: 上电首次电源读数
 * @note 启动时调用一次，不阻塞
 */
void power_filter_init(power_filter_t *filter, power_status_t initial);

/**
 * @brief 按当前发声态与停响冷却窗合并电源采样，抑制功放大电流引起的瞬时 VBAT 压降
 * @param filter: 独占状态实例
 * @param now: 单调毫秒时钟（允许 uint32_t 回绕）
 * @param audio_active: 当前是否有报警音、试响或本地提示音正在播放
 * @param sample: 本次原始电源读数
 * @retval 滤波后的电源状态（冻结期间仅保持 battery_mv/battery_pct，仍刷新 on_mv/usb_present/charging）
 * @note 由调用者串行调用，不阻塞；首次未拿到有效电量前不冻结
 */
power_status_t power_filter_update(power_filter_t *filter, uint32_t now, bool audio_active,
                                   power_status_t sample);

#ifdef __cplusplus
}
#endif
