// ADR-0027，报警器 v2 负载。无共享状态、无堆、无阻塞，ISR 可调用。短帧失败，忽略尾部扩展。
#pragma once
#include "DevProtoAlarm.h"
#ifdef __cplusplus
extern "C" {
#endif
#define SPK_FW_LEN      12U
#define SPK_LEVELS      3U
#define SPK_MAX_SECONDS 60U
#define SPK_MAX_VOLUME  100U
#define SPK_HELLO       0xB1U
#define SPK_BUTTON      0xB2U
#define SPK_PARAMS      0xB3U
#define SPK_TEST        0xB4U
#define SPK_CONTROL     0xB5U
#define SPK_INFO        0xB6U
#define SPK_DEFAULTS    {80U, {0U, 0U, 0U}, 300U, 0U, 10U, 255U, 1U, 1U}
#define SPK_STATUS_LEN  24U
typedef struct {
    dev_proto_alarm_status_t base;
    uint8_t reason;
    uint8_t fence_id;
    uint16_t event_id;
    uint16_t mute_left_s;
    uint8_t sound;
} spk_status_t;
/** @brief 编码 status。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_status(const spk_status_t *v, uint8_t *b, size_t n);
/** @brief 解码 status。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_status(const uint8_t *b, size_t n, spk_status_t *v);
#define SPK_HEARTBEAT_LEN 8U
typedef struct {
    dev_proto_alarm_heartbeat_t base;
    uint8_t power_flags;
} spk_heartbeat_t;
/** @brief 编码 heartbeat。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_heartbeat(const spk_heartbeat_t *v, uint8_t *b, size_t n);
/** @brief 解码 heartbeat。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_heartbeat(const uint8_t *b, size_t n, spk_heartbeat_t *v);
#define SPK_HELLO_LEN 36U
typedef struct {
    uint8_t version;
    uint8_t device;
    uint16_t caps;
    char fw[SPK_FW_LEN];
    char serial[16];
    uint8_t tone_count;
} spk_hello_t;
/** @brief 编码 hello。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_hello(const spk_hello_t *v, uint8_t *b, size_t n);
/** @brief 解码 hello。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_hello(const uint8_t *b, size_t n, spk_hello_t *v);
#define SPK_ACCEPT_LEN 32U
typedef struct {
    uint8_t version;
    uint8_t accepted;
    uint16_t caps;
    char fw[SPK_FW_LEN];
    char serial[16];
} spk_accept_t;
/** @brief 编码 accept。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_accept(const spk_accept_t *v, uint8_t *b, size_t n);
/** @brief 解码 accept。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_accept(const uint8_t *b, size_t n, spk_accept_t *v);
#define SPK_PARAMS_LEN 16U
typedef struct {
    uint8_t volume;
    uint8_t tones[SPK_LEVELS];
    uint16_t mute_s;
    uint8_t lost_tone;
    uint8_t delay_s;
    uint8_t lost_volume;
    uint8_t led;
    uint8_t vibrate;
} spk_params_t;
/** @brief 编码 params。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_params(const spk_params_t *v, uint8_t *b, size_t n);
/** @brief 解码 params。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_params(const uint8_t *b, size_t n, spk_params_t *v);
#define SPK_TEST_LEN 4U
typedef struct {
    uint8_t tone;
    uint8_t volume;
    uint16_t seconds;
} spk_test_t;
/** @brief 编码 test。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_test(const spk_test_t *v, uint8_t *b, size_t n);
/** @brief 解码 test。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_test(const uint8_t *b, size_t n, spk_test_t *v);
#define SPK_CONTROL_LEN 4U
typedef struct {
    uint8_t event;
    uint16_t seconds;
} spk_control_t;
/** @brief 编码 control。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 写入长度，失败为零，失败不改变输出。 */
size_t spk_encode_control(const spk_control_t *v, uint8_t *b, size_t n);
/** @brief 解码 control。 @param v: 字段。 @param b: 线路缓冲。 @param n: 缓冲字节数。 @return 成功时为真，失败不改变输出。 */
bool spk_decode_control(const uint8_t *b, size_t n, spk_control_t *v);
/** @brief 组 v2 帧并按版本字节重新计算 CRC。
 * @param b: 输出。 @param n: 容量。 @param id: 消息。 @param sender: 来源。
 * @param type: 类型。 @param data: 负载。 @param len: 长度。 @return 帧长度或零。
 */
size_t spk_frame(uint8_t *b, size_t n, uint16_t id, uint8_t sender, uint8_t type,
                 const uint8_t *data, size_t len);
#ifdef __cplusplus
}
#endif
