// 实现 v1 报警状态和连续断链计时。
// 无平台依赖；每个状态实例由单个调用者独占。
#include "AlarmLogic.h"

#include "DevProtoAlarm.h"

#define STATUS_TIMEOUT_MS 3000U
#define LOST_ALARM_MS     10000U

void alarm_logic_open(alarm_logic_t *logic, uint32_t now_ms)
{
    logic->connected = true;
    logic->receive_since_ms = now_ms;
    logic->remote_tone = ALARM_TONE_SILENT;
}

void alarm_logic_close(alarm_logic_t *logic, uint32_t now_ms)
{
    logic->connected = false;
    logic->remote_tone = ALARM_TONE_SILENT;
    if (logic->seen_status && !logic->lost) {
        logic->lost = true;
        logic->lost_since_ms = now_ms;
    }
}

bool alarm_logic_decode(const dev_proto_frame_t *frame, uint8_t *level)
{
    dev_proto_alarm_status_t status = {0};
    if (frame->msg_id != DEV_PROTO_ALARM_MSG_STATUS || frame->sender != DEV_PROTO_SENDER_DEV ||
        frame->type != DEV_PROTO_TYPE_PUSH ||
        !dev_proto_alarm_decode_status(frame->payload, frame->payload_len, &status) ||
        status.level > DEV_PROTO_ALARM_LEVEL_MAX) {
        return false;
    }
    *level = status.level;
    return true;
}

void alarm_logic_receive(alarm_logic_t *logic, uint8_t level, uint32_t now_ms)
{
    static const alarm_tone_t tones[] = {ALARM_TONE_SILENT, ALARM_TONE_SLOW, ALARM_TONE_FAST,
                                         ALARM_TONE_SIREN};
    if (!logic->connected || level > DEV_PROTO_ALARM_LEVEL_MAX) {
        return;
    }
    logic->seen_status = true;
    logic->last_status_ms = now_ms;
    logic->receive_since_ms = now_ms;
    logic->remote_tone = tones[level];
    logic->lost = false;
    logic->lost_due = false;
}

alarm_output_t alarm_logic_poll(alarm_logic_t *logic, uint32_t now_ms, bool has_target, bool off)
{
    alarm_output_t output = {0};
    if (logic->connected && now_ms - logic->receive_since_ms >= STATUS_TIMEOUT_MS) {
        alarm_logic_close(logic, logic->receive_since_ms + STATUS_TIMEOUT_MS);
        output.disconnect = true;
    }
    if (!has_target || off) {
        return output;
    }
    if (logic->lost && now_ms - logic->lost_since_ms >= LOST_ALARM_MS) {
        logic->lost_due = true;
    }
    output.tone = logic->lost_due ? ALARM_TONE_LOST : logic->remote_tone;
    output.reconnect = !logic->connected;
    return output;
}
