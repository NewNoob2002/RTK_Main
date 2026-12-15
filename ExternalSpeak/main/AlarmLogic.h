// v1/v2 报警音型、报文校验和断链计时。
// 无平台依赖；每个状态实例由单个调用者独占。
#pragma once

#include "DevProtoAlarmV2.h"
#include <stdbool.h>
#include <stdint.h>

#include "DevProtoFrame.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ALARM_TONE_SILENT,
    ALARM_TONE_SLOW,
    ALARM_TONE_FAST,
    ALARM_TONE_SIREN,
    ALARM_TONE_LOST,
} alarm_tone_t;

typedef struct {
    uint32_t last_status_ms;
    uint32_t receive_since_ms;
    uint32_t lost_since_ms;
    alarm_tone_t remote_tone;
    bool connected;
    bool seen_status;
    bool lost;
    bool lost_due;
    bool configured;
    bool extended;
    spk_params_t params;
    uint8_t level;
    uint8_t sound;
    spk_test_t test;
    uint32_t test_ms;
    spk_control_t control;
} alarm_logic_t;

typedef struct {
    alarm_tone_t tone;
    bool disconnect;
    bool reconnect;
    uint8_t volume;
    bool testing;
} alarm_output_t;

/** @brief 接收状态并选取档案音型。 @param logic: 独占状态。 @param frame: 完整帧。 @param now: 毫秒时钟。 */
void alarm_logic_status(alarm_logic_t *logic, const dev_proto_frame_t *frame, uint32_t now);
/** @brief 开始或停止试响。 @param logic: 独占状态。 @param test: 参数。 @param now: 毫秒时钟。 @retval true 参数合法。 */
bool alarm_logic_test(alarm_logic_t *logic, spk_test_t test, uint32_t now);
/**
 * @brief 记下新 SPP 会话，保留此前的断链计时
 * @param logic: 状态实例
 * @param now_ms: 当前毫秒时刻
 * @note 调用者独占实例；首次使用前将实例清零
 */
void alarm_logic_open(alarm_logic_t *logic, uint32_t now_ms);

/**
 * @brief 结束会话并从首次掉线开始计时
 * @param logic: 状态实例
 * @param now_ms: 首次断链时刻，单位 ms
 * @note 调用者独占实例；重复关闭不重置断链计时
 */
void alarm_logic_close(alarm_logic_t *logic, uint32_t now_ms);

/**
 * @brief 从通过帧校验的报文提取 v1/v2 报警级别
 * @param frame: 已通过解析器校验的帧
 * @param level: 成功时写入 0～3
 * @retval true 合法 RTK 0x40 PUSH
 * @retval false 忽略帧，输出不变
 * @note 无共享状态；忽略 v2 尾部字段
 */
bool alarm_logic_decode(const dev_proto_frame_t *frame, uint8_t *level);

/**
 * @brief 接收报警级别并结束已有断链计时
 * @param logic: 状态实例
 * @param level: 已验证的报警等级 0～3
 * @param now_ms: 接收时刻，单位 ms
 * @note 调用者独占实例；仅连接期间接收
 */
void alarm_logic_receive(alarm_logic_t *logic, uint8_t level, uint32_t now_ms);

/**
 * @brief 检查接收超时并输出当前音型和链路动作
 * @param logic: 状态实例
 * @param now_ms: 当前毫秒时刻
 * @param has_target: 已设置连接目标
 * @param off: 已请求软件关机
 * @retval 当前音型、一次性断开请求、是否需要 SPP 重连
 * @note 调用者独占实例并周期调用；时钟允许 uint32_t 回绕
 */
alarm_output_t alarm_logic_poll(alarm_logic_t *logic, uint32_t now_ms, bool has_target, bool off);

#ifdef __cplusplus
}
#endif
