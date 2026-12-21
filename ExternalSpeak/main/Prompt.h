// ExternalSpeak 本地提示音队列、状态型提示与纯函数频率合成。
// 无平台依赖、无堆分配；每个状态实例由单个调用者独占。
#pragma once

#include "AlarmLogic.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 提示音队列容量（固定长度环形缓冲） */
#define PROMPT_QUEUE_CAP 4U

/** @brief 提示音事件编号 */
typedef enum {
    PROMPT_NONE = 0,
    PROMPT_BOOT,
    PROMPT_SHUTDOWN,
    PROMPT_NO_TARGET,
    PROMPT_PAIRING,
    PROMPT_PAIR_OK,
    PROMPT_PAIR_FAIL,
    PROMPT_CONNECTED,
    PROMPT_DISCONNECTED,
    PROMPT_UNPAIRED,
    PROMPT_RTK_PAIR_WIN,
    PROMPT_LOW_BATT,
    PROMPT_CHARGE_IN,
    PROMPT_CHARGE_FULL,
    PROMPT_COUNT
} prompt_id_t;

/** @brief 状态型提示种类 */
typedef enum {
    PROMPT_STATE_NO_TARGET = 0,
    PROMPT_STATE_PAIRING,
    PROMPT_STATE_LOW_BATT,
    PROMPT_STATE_COUNT
} prompt_state_kind_t;

/** @brief 提示音单段参数：hz=0 表示停顿段 */
typedef struct {
    uint16_t hz;
    uint16_t ms;
} prompt_segment_t;

/** @brief 一条提示音的只读段序列描述 */
typedef struct {
    const prompt_segment_t *segments;
    uint8_t count;
} prompt_clip_t;

/** @brief 单条状态型提示的运行时跟踪字段 */
typedef struct {
    bool active;
    bool expired;
    uint32_t start_ms;
    uint32_t last_emit_ms;
} prompt_repeat_t;

/** @brief 提示音调度状态，零初始化后默认启用 */
typedef struct {
    bool disabled;
    bool busy;
    prompt_id_t queue[PROMPT_QUEUE_CAP];
    uint8_t head;
    uint8_t count;
    prompt_id_t active_id;
    uint32_t active_seq;
    uint32_t next_seq;
    uint32_t last_post_ms[PROMPT_COUNT];
    bool has_posted[PROMPT_COUNT];
    prompt_repeat_t states[PROMPT_STATE_COUNT];
} prompt_state_t;

/** @brief 调度器输出给音频任务的提示音请求 */
typedef struct {
    prompt_id_t id;
    uint32_t seq;
} prompt_output_t;

/**
 * @brief 设置提示音全局开关
 * @param state: 独占调度状态
 * @param enabled: true 允许普通提示音；false 仅放行 SHUTDOWN
 * @note 关闭时立即丢弃队列与当前在播的非关机项
 */
void prompt_set_enabled(prompt_state_t *state, bool enabled);

/**
 * @brief 提交一次性提示音事件（带去重、限频、队满策略）
 * @param state: 独占调度状态
 * @param id: 提示音编号
 * @param now_ms: 当前单调毫秒时刻（允许 uint32_t 回绕）
 * @retval true 已入队
 * @retval false 被忽略（非法 id、关闭、高优先级占用、限频或全为 SHUTDOWN）
 * @note SHUTDOWN 不受开关和高优先级限制，会抢占其他非关机提示
 */
bool prompt_post(prompt_state_t *state, prompt_id_t id, uint32_t now_ms);

/**
 * @brief 更新状态型提示是否激活
 * @param state: 独占调度状态
 * @param kind: 状态型提示种类
 * @param active: true 激活并按周期重复（有总时长上限）；false 立即停止并移除待播项
 * @param now_ms: 当前单调毫秒时刻（允许 uint32_t 回绕）
 */
void prompt_set_state(prompt_state_t *state, prompt_state_kind_t kind, bool active,
                      uint32_t now_ms);

/**
 * @brief 推进提示音队列、状态型重复计时与高优先级打断
 * @param state: 独占调度状态
 * @param busy_tone: 当前高优先级音型；非 ALARM_TONE_SILENT 时立即中止并清空队列
 * @param now_ms: 当前单调毫秒时刻（允许 uint32_t 回绕）
 * @param done_seq: 音频任务回报的已完成/已中止提示序号
 * @retval 当前应播放的提示音编号与序号（无提示时 id=PROMPT_NONE, seq=0）
 */
prompt_output_t prompt_poll(prompt_state_t *state, alarm_tone_t busy_tone, uint32_t now_ms,
                            uint32_t done_seq);

/**
 * @brief 获取提示音名称（用于控制台与日志）
 * @param id: 提示音编号
 * @retval 静态字符串，非法 id 返回 NULL
 */
const char *prompt_name(prompt_id_t id);

/**
 * @brief 按名称解析提示音编号
 * @param name: 小写名称字符串
 * @retval 对应的 prompt_id_t，未匹配返回 PROMPT_NONE
 */
prompt_id_t prompt_from_name(const char *name);

/**
 * @brief 获取提示音只读段序列
 * @param id: 提示音编号
 * @retval 指向 .rodata 的片段描述，非法或 PROMPT_NONE 返回 NULL
 */
const prompt_clip_t *prompt_get_clip(prompt_id_t id);

/**
 * @brief 获取提示音总时长
 * @param id: 提示音编号
 * @retval 总时长 ms，非法或 PROMPT_NONE 返回 0
 */
uint32_t prompt_clip_duration_ms(prompt_id_t id);

/**
 * @brief 计算提示音在某采样时刻的频率
 * @param id: 提示音编号
 * @param sample: 提示音开始后的采样计数
 * @param sample_rate: 采样率 Hz（如 44100）
 * @param out_hz: 输出频率 Hz（停顿段为 0）
 * @retval true 仍在播放范围内
 * @retval false 已播完、采样率为 0 或 id 非法（*out_hz 置 0）
 */
bool prompt_clip_frequency(prompt_id_t id, uint32_t sample, uint32_t sample_rate, float *out_hz);

/**
 * @brief 计算报警/试响/断链音型在某采样时刻的频率（纯函数）
 * @param tone: 当前音型
 * @param sample: 音型开始后的采样计数
 * @param sample_rate: 采样率 Hz（如 44100）
 * @retval 频率 Hz，0 表示停顿段或静音
 */
float prompt_tone_frequency(alarm_tone_t tone, uint32_t sample, uint32_t sample_rate);

#ifdef __cplusplus
}
#endif
