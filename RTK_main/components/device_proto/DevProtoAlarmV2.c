// ADR-0027，显式小端读写，不依赖结构体对齐。
#include "DevProtoAlarmV2.h"
#include "DevProtoFrame.h"
#include <string.h>
size_t spk_encode_status(const spk_status_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 24U) {
        return 0U;
    }
    memset(b, 0, 24U);
    if (dev_proto_alarm_encode_status(&v->base, b, n) == 0U) {
        return 0U;
    }
    b[16] = v->reason;
    b[17] = v->fence_id;
    b[18] = (uint8_t)(v->event_id & 255U);
    b[19] = (uint8_t)(v->event_id >> 8U);
    b[20] = (uint8_t)(v->mute_left_s & 255U);
    b[21] = (uint8_t)(v->mute_left_s >> 8U);
    b[22] = v->sound;
    return 24U;
}
bool spk_decode_status(const uint8_t *b, size_t n, spk_status_t *v)
{
    if (!v || !b || n < 24U) {
        return false;
    }
    spk_status_t tmp = {0};
    if (!dev_proto_alarm_decode_status(b, n, &tmp.base)) {
        return false;
    }
    tmp.reason = b[16];
    tmp.fence_id = b[17];
    tmp.event_id = (uint16_t)(b[18] | ((uint16_t)b[19] << 8U));
    tmp.mute_left_s = (uint16_t)(b[20] | ((uint16_t)b[21] << 8U));
    tmp.sound = b[22];
    *v = tmp;
    return true;
}
size_t spk_encode_heartbeat(const spk_heartbeat_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 8U) {
        return 0U;
    }
    memset(b, 0, 8U);
    if (dev_proto_alarm_encode_heartbeat(&v->base, b, n) == 0U) {
        return 0U;
    }
    b[4] = v->power_flags;
    return 8U;
}
bool spk_decode_heartbeat(const uint8_t *b, size_t n, spk_heartbeat_t *v)
{
    if (!v || !b || n < 8U) {
        return false;
    }
    spk_heartbeat_t tmp = {0};
    if (!dev_proto_alarm_decode_heartbeat(b, n, &tmp.base)) {
        return false;
    }
    tmp.power_flags = b[4];
    *v = tmp;
    return true;
}
size_t spk_encode_hello(const spk_hello_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 36U) {
        return 0U;
    }
    memset(b, 0, 36U);
    b[0] = v->version;
    b[1] = v->device;
    b[2] = (uint8_t)(v->caps & 255U);
    b[3] = (uint8_t)(v->caps >> 8U);
    memcpy(b + 4, v->fw, 12U);
    memcpy(b + 16, v->serial, 16U);
    b[32] = v->tone_count;
    return 36U;
}
bool spk_decode_hello(const uint8_t *b, size_t n, spk_hello_t *v)
{
    if (!v || !b || n < 36U) {
        return false;
    }
    spk_hello_t tmp = {0};
    tmp.version = b[0];
    tmp.device = b[1];
    tmp.caps = (uint16_t)(b[2] | ((uint16_t)b[3] << 8U));
    memcpy(tmp.fw, b + 4, 12U);
    memcpy(tmp.serial, b + 16, 16U);
    tmp.tone_count = b[32];
    *v = tmp;
    return true;
}
/** @brief 校验 accept。 @param v: 输入。 @return 是否有效。 */
static bool valid_accept(const spk_accept_t *v)
{
    return v->accepted <= 1U;
}
size_t spk_encode_accept(const spk_accept_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 32U || !valid_accept(v)) {
        return 0U;
    }
    memset(b, 0, 32U);
    b[0] = v->version;
    b[1] = v->accepted;
    b[2] = (uint8_t)(v->caps & 255U);
    b[3] = (uint8_t)(v->caps >> 8U);
    memcpy(b + 4, v->fw, 12U);
    memcpy(b + 16, v->serial, 16U);
    return 32U;
}
bool spk_decode_accept(const uint8_t *b, size_t n, spk_accept_t *v)
{
    if (!v || !b || n < 32U) {
        return false;
    }
    spk_accept_t tmp = {0};
    tmp.version = b[0];
    tmp.accepted = b[1];
    tmp.caps = (uint16_t)(b[2] | ((uint16_t)b[3] << 8U));
    memcpy(tmp.fw, b + 4, 12U);
    memcpy(tmp.serial, b + 16, 16U);
    if (!valid_accept(&tmp)) {
        return false;
    }
    *v = tmp;
    return true;
}
/** @brief 校验 params。 @param v: 输入。 @return 是否有效。 */
static bool valid_params(const spk_params_t *v)
{
    return v->volume <= 100U && v->delay_s <= 60U &&
           (v->lost_volume <= 100U || v->lost_volume == 255U) && v->led <= 1U && v->vibrate <= 1U;
}
size_t spk_encode_params(const spk_params_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 16U || !valid_params(v)) {
        return 0U;
    }
    memset(b, 0, 16U);
    b[0] = v->volume;
    memcpy(b + 1, v->tones, 3U);
    b[4] = (uint8_t)(v->mute_s & 255U);
    b[5] = (uint8_t)(v->mute_s >> 8U);
    b[6] = v->lost_tone;
    b[7] = v->delay_s;
    b[8] = v->lost_volume;
    b[9] = v->led;
    b[10] = v->vibrate;
    return 16U;
}
bool spk_decode_params(const uint8_t *b, size_t n, spk_params_t *v)
{
    if (!v || !b || n < 16U) {
        return false;
    }
    spk_params_t tmp = {0};
    tmp.volume = b[0];
    memcpy(tmp.tones, b + 1, 3U);
    tmp.mute_s = (uint16_t)(b[4] | ((uint16_t)b[5] << 8U));
    tmp.lost_tone = b[6];
    tmp.delay_s = b[7];
    tmp.lost_volume = b[8];
    tmp.led = b[9];
    tmp.vibrate = b[10];
    if (!valid_params(&tmp)) {
        return false;
    }
    *v = tmp;
    return true;
}
/** @brief 校验 test。 @param v: 输入。 @return 是否有效。 */
static bool valid_test(const spk_test_t *v)
{
    return v->seconds <= 60U && (v->volume <= 100U || v->volume == 255U);
}
size_t spk_encode_test(const spk_test_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 4U || !valid_test(v)) {
        return 0U;
    }
    memset(b, 0, 4U);
    b[0] = v->tone;
    b[1] = v->volume;
    b[2] = (uint8_t)(v->seconds & 255U);
    b[3] = (uint8_t)(v->seconds >> 8U);
    return 4U;
}
bool spk_decode_test(const uint8_t *b, size_t n, spk_test_t *v)
{
    if (!v || !b || n < 4U) {
        return false;
    }
    spk_test_t tmp = {0};
    tmp.tone = b[0];
    tmp.volume = b[1];
    tmp.seconds = (uint16_t)(b[2] | ((uint16_t)b[3] << 8U));
    if (!valid_test(&tmp)) {
        return false;
    }
    *v = tmp;
    return true;
}
/** @brief 校验 control。 @param v: 输入。 @return 是否有效。 */
static bool valid_control(const spk_control_t *v)
{
    return v->event >= 1U && v->event <= 4U;
}
size_t spk_encode_control(const spk_control_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 4U || !valid_control(v)) {
        return 0U;
    }
    memset(b, 0, 4U);
    b[0] = v->event;
    b[2] = (uint8_t)(v->seconds & 255U);
    b[3] = (uint8_t)(v->seconds >> 8U);
    return 4U;
}
bool spk_decode_control(const uint8_t *b, size_t n, spk_control_t *v)
{
    if (!v || !b || n < 4U) {
        return false;
    }
    spk_control_t tmp = {0};
    tmp.event = b[0];
    tmp.seconds = (uint16_t)(b[2] | ((uint16_t)b[3] << 8U));
    if (!valid_control(&tmp)) {
        return false;
    }
    *v = tmp;
    return true;
}
size_t spk_frame(uint8_t *b, size_t n, uint16_t id, uint8_t sender, uint8_t type,
                 const uint8_t *data, size_t len)
{
    size_t used = 0;
    if (dev_proto_frame_build(b, n, id, sender, type, data, len, &used) != DEV_PROTO_OK) {
        return 0U;
    }
    b[18] = 2U;
    const size_t end = used - DEV_PROTO_CRC_LEN;
    const uint32_t crc = dev_proto_crc32(0, b, end);
    for (size_t i = 0; i < 4U; ++i) {
        b[end + i] = (uint8_t)((crc >> (8U * i)) & 255U);
    }
    return used;
}
