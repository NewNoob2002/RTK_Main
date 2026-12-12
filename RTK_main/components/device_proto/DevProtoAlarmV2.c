// ADR-0027，显式小端读写，不依赖结构体对齐。
#include "DevProtoAlarmV2.h"
#include "DevProtoFrame.h"

#define SPK_PROTOCOL_OFS   18U
#define SPK_WORD_HI_OFS    3U
#define SPK_MUTE_HI_OFS    5U
#define SPK_LOST_TONE_OFS  6U
#define SPK_LOST_DELAY_OFS 7U
#define SPK_LED_OFS        9U
#define SPK_VIBRATE_OFS    10U
#define SPK_SLOT_OFS       17U
#define SPK_EVENT_LO_OFS   18U
#define SPK_EVENT_HI_OFS   19U
#define SPK_REMAIN_LO_OFS  20U
#define SPK_REMAIN_HI_OFS  21U
#define SPK_SOUND_OFS      22U

size_t spk_encode_status(const spk_status_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < SPK_STATUS_LEN) {
        return 0U;
    }
    for (size_t i = 0; i < SPK_STATUS_LEN; ++i) {
        b[i] = 0U;
    }
    if (dev_proto_alarm_encode_status(&v->base, b, n) == 0U) {
        return 0U;
    }
    b[16] = v->reason;
    b[SPK_SLOT_OFS] = v->fence_id;
    b[SPK_EVENT_LO_OFS] = (uint8_t)(v->event_id & 255U);
    b[SPK_EVENT_HI_OFS] = (uint8_t)(v->event_id >> 8U);
    b[SPK_REMAIN_LO_OFS] = (uint8_t)(v->mute_left_s & 255U);
    b[SPK_REMAIN_HI_OFS] = (uint8_t)(v->mute_left_s >> 8U);
    b[SPK_SOUND_OFS] = v->sound;
    return SPK_STATUS_LEN;
}

bool spk_decode_status(const uint8_t *b, size_t n, spk_status_t *v)
{
    if (!v || !b || n < SPK_STATUS_LEN) {
        return false;
    }
    spk_status_t tmp = {0};
    if (!dev_proto_alarm_decode_status(b, n, &tmp.base)) {
        return false;
    }
    tmp.reason = b[16];
    tmp.fence_id = b[SPK_SLOT_OFS];
    tmp.event_id = (uint16_t)(b[SPK_EVENT_LO_OFS] | ((uint32_t)b[SPK_EVENT_HI_OFS] << 8U));
    tmp.mute_left_s = (uint16_t)(b[SPK_REMAIN_LO_OFS] | ((uint32_t)b[SPK_REMAIN_HI_OFS] << 8U));
    tmp.sound = b[SPK_SOUND_OFS];
    *v = tmp;
    return true;
}

size_t spk_encode_heartbeat(const spk_heartbeat_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 8U) {
        return 0U;
    }
    for (size_t i = 0; i < 8U; ++i) {
        b[i] = 0U;
    }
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
    if (!v || !b || n < SPK_HELLO_LEN) {
        return 0U;
    }
    for (size_t i = 0; i < SPK_HELLO_LEN; ++i) {
        b[i] = 0U;
    }
    b[0] = v->version;
    b[1] = v->device;
    b[2] = (uint8_t)(v->caps & 255U);
    b[SPK_WORD_HI_OFS] = (uint8_t)(v->caps >> 8U);
    for (size_t i = 0; i < SPK_FW_LEN; ++i) {
        b[4U + i] = (uint8_t)v->fw[i];
    }
    for (size_t i = 0; i < 16U; ++i) {
        b[16U + i] = (uint8_t)v->serial[i];
    }
    b[32] = v->tone_count;
    return SPK_HELLO_LEN;
}

bool spk_decode_hello(const uint8_t *b, size_t n, spk_hello_t *v)
{
    if (!v || !b || n < SPK_HELLO_LEN) {
        return false;
    }
    spk_hello_t tmp = {0};
    tmp.version = b[0];
    tmp.device = b[1];
    tmp.caps = (uint16_t)(b[2] | ((uint32_t)b[SPK_WORD_HI_OFS] << 8U));
    for (size_t i = 0; i < SPK_FW_LEN; ++i) {
        tmp.fw[i] = (char)b[4U + i];
    }
    for (size_t i = 0; i < 16U; ++i) {
        tmp.serial[i] = (char)b[16U + i];
    }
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
    for (size_t i = 0; i < 32U; ++i) {
        b[i] = 0U;
    }
    b[0] = v->version;
    b[1] = v->accepted;
    b[2] = (uint8_t)(v->caps & 255U);
    b[SPK_WORD_HI_OFS] = (uint8_t)(v->caps >> 8U);
    for (size_t i = 0; i < SPK_FW_LEN; ++i) {
        b[4U + i] = (uint8_t)v->fw[i];
    }
    for (size_t i = 0; i < 16U; ++i) {
        b[16U + i] = (uint8_t)v->serial[i];
    }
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
    tmp.caps = (uint16_t)(b[2] | ((uint32_t)b[SPK_WORD_HI_OFS] << 8U));
    for (size_t i = 0; i < SPK_FW_LEN; ++i) {
        tmp.fw[i] = (char)b[4U + i];
    }
    for (size_t i = 0; i < 16U; ++i) {
        tmp.serial[i] = (char)b[16U + i];
    }
    if (!valid_accept(&tmp)) {
        return false;
    }
    *v = tmp;
    return true;
}
/** @brief 校验 params。 @param v: 输入。 @return 是否有效。 */
static bool valid_params(const spk_params_t *v)
{
    return v->volume <= SPK_MAX_VOLUME && v->delay_s <= SPK_MAX_SECONDS &&
           (v->lost_volume <= SPK_MAX_VOLUME || v->lost_volume == 255U) && v->led <= 1U &&
           v->vibrate <= 1U;
}

size_t spk_encode_params(const spk_params_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 16U || !valid_params(v)) {
        return 0U;
    }
    for (size_t i = 0; i < 16U; ++i) {
        b[i] = 0U;
    }
    b[0] = v->volume;
    for (size_t i = 0; i < SPK_LEVELS; ++i) {
        b[1U + i] = (uint8_t)v->tones[i];
    }
    b[4] = (uint8_t)(v->mute_s & 255U);
    b[SPK_MUTE_HI_OFS] = (uint8_t)(v->mute_s >> 8U);
    b[SPK_LOST_TONE_OFS] = v->lost_tone;
    b[SPK_LOST_DELAY_OFS] = v->delay_s;
    b[8] = v->lost_volume;
    b[SPK_LED_OFS] = v->led;
    b[SPK_VIBRATE_OFS] = v->vibrate;
    return 16U;
}

bool spk_decode_params(const uint8_t *b, size_t n, spk_params_t *v)
{
    if (!v || !b || n < 16U) {
        return false;
    }
    spk_params_t tmp = {0};
    tmp.volume = b[0];
    for (size_t i = 0; i < SPK_LEVELS; ++i) {
        tmp.tones[i] = b[1U + i];
    }
    tmp.mute_s = (uint16_t)(b[4] | ((uint32_t)b[SPK_MUTE_HI_OFS] << 8U));
    tmp.lost_tone = b[SPK_LOST_TONE_OFS];
    tmp.delay_s = b[SPK_LOST_DELAY_OFS];
    tmp.lost_volume = b[8];
    tmp.led = b[SPK_LED_OFS];
    tmp.vibrate = b[SPK_VIBRATE_OFS];
    if (!valid_params(&tmp)) {
        return false;
    }
    *v = tmp;
    return true;
}
/** @brief 校验 test。 @param v: 输入。 @return 是否有效。 */
static bool valid_test(const spk_test_t *v)
{
    return v->seconds <= SPK_MAX_SECONDS && (v->volume <= SPK_MAX_VOLUME || v->volume == 255U);
}

size_t spk_encode_test(const spk_test_t *v, uint8_t *b, size_t n)
{
    if (!v || !b || n < 4U || !valid_test(v)) {
        return 0U;
    }
    for (size_t i = 0; i < 4U; ++i) {
        b[i] = 0U;
    }
    b[0] = v->tone;
    b[1] = v->volume;
    b[2] = (uint8_t)(v->seconds & 255U);
    b[SPK_WORD_HI_OFS] = (uint8_t)(v->seconds >> 8U);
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
    tmp.seconds = (uint16_t)(b[2] | ((uint32_t)b[SPK_WORD_HI_OFS] << 8U));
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
    for (size_t i = 0; i < 4U; ++i) {
        b[i] = 0U;
    }
    b[0] = v->event;
    b[2] = (uint8_t)(v->seconds & 255U);
    b[SPK_WORD_HI_OFS] = (uint8_t)(v->seconds >> 8U);
    return 4U;
}

bool spk_decode_control(const uint8_t *b, size_t n, spk_control_t *v)
{
    if (!v || !b || n < 4U) {
        return false;
    }
    spk_control_t tmp = {0};
    tmp.event = b[0];
    tmp.seconds = (uint16_t)(b[2] | ((uint32_t)b[SPK_WORD_HI_OFS] << 8U));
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
    if (len > UINT16_MAX) {
        return 0U;
    }
    // 已检查长度不超过 uint16_t 上限。
    if (dev_proto_frame_build(b, n, id, sender, type, data, (uint16_t)len, &used) != DEV_PROTO_OK) {
        return 0U;
    }
    b[SPK_PROTOCOL_OFS] = 2U;
    const size_t end = used - DEV_PROTO_CRC_LEN;
    const uint32_t crc = dev_proto_crc32(0, b, end);
    for (size_t i = 0; i < 4U; ++i) {
        b[end + i] = (uint8_t)((crc >> (8U * i)) & 255U);
    }
    return used;
}
