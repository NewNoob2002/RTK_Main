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
    assert(alarm_logic_poll(&logic, 13200U, true, false).tone == ALARM_TONE_LOST);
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
    assert(alarm_logic_poll(&logic, 10020U, true, false).tone == ALARM_TONE_LOST);
    const alarm_output_t off = alarm_logic_poll(&logic, 10020U, true, true);
    assert(off.tone == ALARM_TONE_SILENT && !off.reconnect);
    const alarm_output_t unpaired = alarm_logic_poll(&logic, 10020U, false, false);
    assert(unpaired.tone == ALARM_TONE_SILENT && !unpaired.reconnect);
    alarm_logic_open(&logic, 10021U);
    assert(alarm_logic_poll(&logic, 10021U, true, false).tone == ALARM_TONE_LOST);
    const alarm_output_t retry = alarm_logic_poll(&logic, 13021U, true, false);
    assert(retry.disconnect && retry.tone == ALARM_TONE_LOST);
    alarm_logic_open(&logic, 14000U);
    alarm_logic_receive(&logic, 0U, 14001U);
    assert(alarm_logic_poll(&logic, 14001U, true, false).tone == ALARM_TONE_SILENT);
    alarm_logic_close(&logic, 14002U);
    assert(alarm_logic_poll(&logic, 24001U, true, false).tone == ALARM_TONE_SILENT);
    assert(alarm_logic_poll(&logic, 24002U, true, false).tone == ALARM_TONE_LOST);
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
    assert(alarm_logic_poll(&logic, 9000U, true, false).tone == ALARM_TONE_LOST);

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

/** @brief 执行所有主机用例 @retval 0 全部通过 */
int main(void)
{
    test_levels_and_timeout();
    test_recovery();
    test_never_received();
    test_wrap();
    test_v2_status();
    return 0;
}
