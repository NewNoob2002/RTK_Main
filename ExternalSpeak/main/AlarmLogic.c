// 实现 v1/v2 报警状态和连续断链计时。
// 无平台依赖；每个状态实例由单个调用者独占。
#include "AlarmLogic.h"

#include "DevProtoAlarm.h"

#define STATUS_TIMEOUT_MS 3000U
/** @brief 查找硬件音型。 @param index: 协议编号。 @retval 越界回退默认。 */
static alarm_tone_t tone_for(uint8_t index)
{
    static const alarm_tone_t table[] = {ALARM_TONE_FAST, ALARM_TONE_SLOW, ALARM_TONE_SIREN,
                                         ALARM_TONE_LOST};
    return table[index < 4U ? index : 0U];
}
void alarm_logic_status(alarm_logic_t *logic, const dev_proto_frame_t *frame, uint32_t now)
{
    uint8_t level = 0;
    if (!logic->connected || !alarm_logic_decode(frame, &level)) {
        return;
    }
    alarm_logic_receive(logic, level, now);
    spk_status_t status = {0};
    if (spk_decode_status(frame->payload, frame->payload_len, &status)) {
        logic->extended = true;
        logic->sound = status.sound;
    }
}
bool alarm_logic_test(alarm_logic_t *logic, spk_test_t test, uint32_t now)
{
    if (!logic->connected || test.tone >= 4U || test.seconds > 60U ||
        (test.volume > 100U && test.volume != 255U)) {
        return false;
    }
    if (logic->level == 0U) {
        logic->test = test;
        logic->test_ms = now;
    }
    return true;
}

void alarm_logic_open(alarm_logic_t *logic, uint32_t now_ms)
{
    logic->connected = true;
    logic->receive_since_ms = now_ms;
    logic->remote_tone = ALARM_TONE_SILENT;
}

void alarm_logic_close(alarm_logic_t *logic, uint32_t now_ms)
{
    logic->connected = false;
    logic->test.seconds = 0;
    logic->level = 0;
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
    if (logic->lost) {
        logic->control = (spk_control_t){0};
    }
    logic->extended = false;
    logic->level = level;
    if (level != 0U) {
        logic->test.seconds = 0;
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
    const spk_params_t defaults = SPK_DEFAULTS;
    const spk_params_t *cfg = logic->configured ? &logic->params : &defaults;
    output.volume = cfg->volume;
    const uint32_t delay = logic->control.event == 2U
                               ? ((uint32_t)logic->control.seconds + 30U) * 1000U
                               : (uint32_t)cfg->delay_s * 1000U;
    if (logic->lost && logic->control.event != 1U && now_ms - logic->lost_since_ms >= delay) {
        logic->lost_due = true;
    }
    output.tone = logic->remote_tone;
    if (logic->lost_due) {
        output.tone = cfg->lost_tone == 255U ? ALARM_TONE_SILENT : tone_for(cfg->lost_tone);
        if (cfg->lost_volume != 255U) {
            output.volume = cfg->lost_volume;
        }
    } else if (logic->extended && logic->level != 0U) {
        output.tone = tone_for(logic->sound < 4U ? logic->sound : cfg->tones[logic->level - 1U]);
    } else if (logic->test.seconds != 0U) {
        if (now_ms - logic->test_ms >= (uint32_t)logic->test.seconds * 1000U) {
            logic->test.seconds = 0U;
        } else {
            output.testing = true;
            output.tone = tone_for(logic->test.tone);
            if (logic->test.volume != 255U) {
                output.volume = logic->test.volume;
            }
        }
    }
    output.reconnect = !logic->connected;
    return output;
}
