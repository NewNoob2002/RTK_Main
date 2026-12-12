// 验证 v1 报警状态、回绕计时及 v2 状态帧兼容性。
// 每个用例串行驱动独立的状态实例。
#include "AlarmLogic.h"

#include <assert.h>

#include "DevProtoAlarm.h"

/** @brief 覆盖四档音型、发送端关闭及静默超时边界 */
static void test_levels_and_timeout(void)
{
    alarm_logic_t logic = {0};
    const alarm_tone_t tones[] = {ALARM_TONE_SILENT, ALARM_TONE_SLOW, ALARM_TONE_FAST,
                                  ALARM_TONE_SIREN};
    alarm_logic_open(&logic, 100U);
    for (uint8_t level = 0; level < 4U; ++level) {
        alarm_logic_receive(&logic, level, 200U);
        const alarm_output_t output = alarm_logic_poll(&logic, 200U, true, false);
        assert(output.tone == tones[level]);
        assert(!output.disconnect && !output.reconnect);
    }
    assert(alarm_logic_poll(&logic, 200U, true, true).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 3199U, true, false).tone == ALARM_TONE_SIREN);
    const alarm_output_t timeout = alarm_logic_poll(&logic, 3200U, true, false);
    assert(timeout.tone == ALARM_TONE_SILENT && timeout.disconnect && timeout.reconnect);
    assert(alarm_logic_poll(&logic, 13199U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 13200U, true, false).tone == ALARM_TONE_FAST);
}

/** @brief 覆盖断链报警延迟、重连首帧清除和关机抑制 */
static void test_recovery(void)
{
    alarm_logic_t logic = {0};
    alarm_logic_open(&logic, 10U);
    alarm_logic_receive(&logic, 2U, 11U);
    alarm_logic_close(&logic, 20U);
    assert(alarm_logic_poll(&logic, 20U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 10019U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 10020U, true, false).tone == ALARM_TONE_FAST);
    const alarm_output_t off = alarm_logic_poll(&logic, 10020U, true, true);
    assert(off.tone == ALARM_TONE_SILENT && !off.reconnect);
    const alarm_output_t unpaired = alarm_logic_poll(&logic, 10020U, false, false);
    assert(unpaired.tone == ALARM_TONE_SILENT && !unpaired.reconnect);
    alarm_logic_open(&logic, 10021U);
    assert(alarm_logic_poll(&logic, 10021U, true, false).tone == ALARM_TONE_FAST);
    const alarm_output_t retry = alarm_logic_poll(&logic, 13021U, true, false);
    assert(retry.disconnect && retry.tone == ALARM_TONE_FAST);
    alarm_logic_open(&logic, 14000U);
    alarm_logic_receive(&logic, 0U, 14001U);
    assert(alarm_logic_poll(&logic, 14001U, true, false).tone == ALARM_TONE_SILENT);
    alarm_logic_close(&logic, 14002U);
    assert(alarm_logic_poll(&logic, 24001U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 24002U, true, false).tone == ALARM_TONE_FAST);
}

/** @brief 首次有效状态之前仍尝试重连，不触发本地断链报警 */
static void test_never_received(void)
{
    alarm_logic_t logic = {0};
    alarm_logic_open(&logic, 10U);
    alarm_logic_receive(&logic, 4U, 2000U);
    assert(alarm_logic_poll(&logic, 3009U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 3010U, true, false).disconnect);
    const alarm_output_t output = alarm_logic_poll(&logic, 30000U, true, false);
    assert(output.tone == ALARM_TONE_SILENT && output.reconnect);
}

/** @brief 有效状态以及断链计时跨越 uint32_t 回绕 */
static void test_wrap(void)
{
    alarm_logic_t logic = {0};
    const uint32_t start = UINT32_MAX - 3999U;
    alarm_logic_open(&logic, start);
    alarm_logic_receive(&logic, 1U, start);
    assert(alarm_logic_poll(&logic, start + 2999U, true, false).tone == ALARM_TONE_SLOW);
    assert(alarm_logic_poll(&logic, start + 3000U, true, false).disconnect);
    assert(alarm_logic_poll(&logic, 8999U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 9000U, true, false).tone == ALARM_TONE_FAST);

    alarm_logic_open(&logic, UINT32_MAX - 499U);
    alarm_logic_receive(&logic, 1U, UINT32_MAX - 499U);
    assert(alarm_logic_poll(&logic, 2499U, true, false).tone == ALARM_TONE_SLOW);
    assert(alarm_logic_poll(&logic, 2500U, true, false).disconnect);
}

/** @brief 使用 CRC 正确的线路帧验证 24 B 扩展状态只取 level */
static void test_v2_status(void)
{
    uint8_t payload[24] = {[3] = 3U, [16] = 0xFFU, [23] = 0xAAU};
    uint8_t bytes[DEV_PROTO_HEADER_LEN + sizeof(payload) + DEV_PROTO_CRC_LEN];
    size_t len = 0;
    assert(dev_proto_frame_build(bytes, sizeof(bytes), DEV_PROTO_ALARM_MSG_STATUS,
                                 DEV_PROTO_SENDER_DEV, DEV_PROTO_TYPE_PUSH, payload,
                                 sizeof(payload), &len) == DEV_PROTO_OK);
    dev_proto_parser_t parser = {0};
    dev_proto_frame_t frame = {0};
    for (size_t i = 0U; i + 1U < len; ++i) {
        assert(dev_proto_parser_feed(&parser, bytes[i], &frame) == DEV_PROTO_PARSE_NONE);
    }
    assert(dev_proto_parser_feed(&parser, bytes[len - 1U], &frame) == DEV_PROTO_PARSE_FRAME);
    uint8_t level = 0;
    assert(alarm_logic_decode(&frame, &level) && level == 3U);
    frame.payload_len = 16U;
    assert(alarm_logic_decode(&frame, &level) && level == 3U);
    frame.payload_len = 15U;
    assert(!alarm_logic_decode(&frame, &level));
    frame.payload_len = sizeof(payload);
    frame.sender = DEV_PROTO_SENDER_ALARM;
    assert(!alarm_logic_decode(&frame, &level));
}

/** @brief 验证音型优先级、试响取消和计划断链。 */
static void test_playback(void)
{
    alarm_logic_t logic = {.configured = true, .params = SPK_DEFAULTS};
    alarm_logic_open(&logic, 0);
    logic.params.tones[1] = 1U;
    uint8_t payload[24] = {[3] = 2U, [22] = 255U};
    dev_proto_frame_t f = {.sender = DEV_PROTO_SENDER_DEV,
                           .type = DEV_PROTO_TYPE_PUSH,
                           .msg_id = DEV_PROTO_ALARM_MSG_STATUS,
                           .payload = payload,
                           .payload_len = 24};
    const spk_test_t test = {3, 45, 2};
    assert(alarm_logic_test(&logic, test, 1));
    alarm_output_t out = alarm_logic_poll(&logic, 2, true, false);
    assert(out.testing && out.volume == 45 && out.tone == ALARM_TONE_LOST);
    alarm_logic_status(&logic, &f, 3);
    assert(alarm_logic_poll(&logic, 4, true, false).tone == ALARM_TONE_SLOW);
    payload[22] = 2;
    alarm_logic_status(&logic, &f, 5);
    assert(alarm_logic_poll(&logic, 6, true, false).tone == ALARM_TONE_SIREN);
    payload[3] = 0;
    alarm_logic_status(&logic, &f, 7);
    assert(alarm_logic_poll(&logic, 8, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_test(&logic, test, 9));
    logic.control = (spk_control_t){2, 5};
    alarm_logic_close(&logic, 10);
    assert(alarm_logic_poll(&logic, 35009, true, false).tone == ALARM_TONE_SILENT);
    logic.params.lost_tone = 3;
    logic.params.lost_volume = 19;
    out = alarm_logic_poll(&logic, 35010, true, false);
    assert(out.tone == ALARM_TONE_LOST && out.volume == 19);
    alarm_logic_open(&logic, 40000);
    alarm_logic_receive(&logic, 0, 40001);
    logic.control.event = 1;
    alarm_logic_close(&logic, 40002);
    assert(alarm_logic_poll(&logic, 140002, true, false).tone == ALARM_TONE_SILENT);
}
/** @brief 验证 v2 CRC、档案越界兜底、试响结束与断链禁用。 */
static void test_wire_and_limits(void)
{
    uint8_t payload[SPK_STATUS_LEN] = {[3] = 1, [22] = 4};
    uint8_t bytes[48];
    const size_t n = spk_frame(bytes, sizeof(bytes), DEV_PROTO_ALARM_MSG_STATUS,
                               DEV_PROTO_SENDER_DEV, DEV_PROTO_TYPE_PUSH, payload, sizeof(payload));
    assert(n == sizeof(bytes));
    dev_proto_parser_t parser = {0};
    dev_proto_frame_t frame = {0};
    for (size_t i = 0; i < n; ++i) {
        const dev_proto_parse_result_t result = dev_proto_parser_feed(&parser, bytes[i], &frame);
        assert(result == (i + 1U == n ? DEV_PROTO_PARSE_FRAME : DEV_PROTO_PARSE_NONE));
    }
    assert(frame.protocol == 2U);
    alarm_logic_t logic = {.configured = true, .params = SPK_DEFAULTS};
    logic.params.tones[0] = 99;
    alarm_logic_open(&logic, 100);
    alarm_logic_status(&logic, &frame, 100);
    const spk_test_t test = {1, 255, 1};
    assert(alarm_logic_test(&logic, test, 110));
    alarm_output_t out = alarm_logic_poll(&logic, 111, true, false);
    assert(!out.testing && out.tone == ALARM_TONE_FAST && out.volume == 80);
    alarm_logic_receive(&logic, 0, 200);
    assert(alarm_logic_test(&logic, test, 201));
    assert(alarm_logic_poll(&logic, 1200, true, false).testing);
    assert(!alarm_logic_poll(&logic, 1201, true, false).testing);
    assert(alarm_logic_test(&logic, test, 1210));
    assert(alarm_logic_test(&logic, (spk_test_t){1, 255, 0}, 1211));
    assert(!alarm_logic_poll(&logic, 1211, true, false).testing);
    logic.params.lost_tone = 255;
    logic.params.delay_s = 0;
    alarm_logic_close(&logic, 1212);
    assert(alarm_logic_poll(&logic, 1212, true, false).tone == ALARM_TONE_SILENT);
}

/** @brief 执行所有主机用例 @retval 0 全部通过 */
int main(void)
{
    test_wire_and_limits();
    test_playback();
    test_levels_and_timeout();
    test_recovery();
    test_never_received();
    test_wrap();
    test_v2_status();
    return 0;
}
