// ExternalSpeak DBG1 协议子集编解码与 UART 流式分帧。
// 无平台依赖；解析器实例由单个调用者独占。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Ident.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DBG1_VERSION_MAJOR 1U
#define DBG1_VERSION_MINOR 0U
#define DBG1_HEADER_SIZE   16U
#define DBG1_MAX_PAYLOAD   256U
#define DBG1_CRC_SIZE      4U
#define DBG1_MAX_FRAME     (DBG1_HEADER_SIZE + DBG1_MAX_PAYLOAD + DBG1_CRC_SIZE)

#define DBG1_FLAG_REQUEST        0x00U
#define DBG1_FLAG_RESPONSE       0x01U
#define DBG1_FLAG_ERROR_RESPONSE 0x03U
#define DBG1_FLAG_EVENT          0x04U

#define DBG1_CMD_HELLO              0x01U
#define DBG1_CMD_TELEMETRY_GET      0x02U
#define DBG1_CMD_STREAM_SET         0x03U
#define DBG1_CMD_CONFIG_LIST        0x10U
#define DBG1_CMD_CONFIG_GET         0x11U
#define DBG1_CMD_CONFIG_SET         0x12U
#define DBG1_CMD_CONFIG_RESET       0x13U
#define DBG1_CMD_UNLOCK             0x20U
#define DBG1_CMD_REG_READ           0x30U
#define DBG1_CMD_REBOOT             0x40U
#define DBG1_CMD_BT_SCAN_START      0x50U
#define DBG1_CMD_BT_SCAN_STOP       0x51U
#define DBG1_CMD_BT_SCAN_LIST       0x52U
#define DBG1_CMD_BT_PAIR            0x53U
#define DBG1_CMD_BT_UNPAIR          0x54U
#define DBG1_CMD_TEST_TONE          0x55U
#define DBG1_CMD_POWER_OFF          0x56U
#define DBG1_CMD_PRODUCT_CONFIG_GET 0x57U
#define DBG1_CMD_PRODUCT_CONFIG_SET 0x58U
#define DBG1_CMD_EVT_TELEMETRY      0x80U

#define DBG1_CAP_TELEMETRY      (1UL << 0)
#define DBG1_CAP_CONFIG         (1UL << 2)
#define DBG1_CAP_REG_READ       (1UL << 3)
#define DBG1_CAP_REBOOT         (1UL << 4)
#define DBG1_CAP_PRODUCT_CONFIG (1UL << 16)

#define DBG1_STATUS_OK              0U
#define DBG1_STATUS_BAD_FRAME       1U
#define DBG1_STATUS_UNKNOWN_COMMAND 2U
#define DBG1_STATUS_LOCKED          3U
#define DBG1_STATUS_UNKNOWN_KEY     4U
#define DBG1_STATUS_OUT_OF_RANGE    5U
#define DBG1_STATUS_STORAGE_ERROR   6U
#define DBG1_STATUS_DEVICE_ERROR    7U
#define DBG1_STATUS_BUSY            8U
#define DBG1_STATUS_INTERNAL_ERROR  9U

#define DBG1_TAG_UPTIME_MS        0x01U
#define DBG1_TAG_LAST_RESET_CAUSE 0x41U
#define DBG1_TAG_SPEAKER_STATE    0x70U
#define DBG1_TAG_POWER_STATUS     0x71U
#define DBG1_TAG_BT_IDENTITY      0x72U
#define DBG1_TAG_BT_LINK          0x73U
#define DBG1_TAG_FIRMWARE_VERSION 0x74U
#define DBG1_TAG_SCAN_STATE       0x75U
#define DBG1_TAG_PRODUCT_IDENTITY 0x76U

#define DBG1_CONFIG_KEY_VOLUME        1U
#define DBG1_CONFIG_KEY_PROMPT_ENABLE 2U
#define DBG1_CONFIG_KEY_PROMPT_VOLUME 3U

/** @brief CONFIG_LIST 编码所需的全部配置当前值与默认值 */
typedef struct {
    uint8_t volume;
    uint8_t default_volume;
    uint8_t prompt_enable;
    uint8_t default_prompt_enable;
    uint8_t prompt_volume;
    uint8_t default_prompt_volume;
} dbg1_config_values_t;

#define DBG1_SCAN_NAME_MAX 32U
#define DBG1_BT_NAME_MAX   24U

typedef struct {
    uint8_t command;
    uint8_t flags;
    uint32_t sequence;
    uint16_t length;
    uint8_t payload[DBG1_MAX_PAYLOAD];
} dbg1_frame_t;

typedef struct {
    uint8_t mac[6];
    int8_t rssi;
    char name[DBG1_SCAN_NAME_MAX + 1U];
} dbg1_scan_entry_t;

typedef struct {
    uint32_t uptime_ms;
    uint32_t reset_cause;
    uint8_t mode;
    uint8_t tone;
    uint8_t test_tone;
    uint8_t volume;
    bool audio_ready;
    int32_t on_mv;
    int32_t battery_mv;
    uint8_t battery_pct;
    bool usb_present;
    bool charging;
    bool has_bt_identity;
    uint8_t local_mac[6];
    char local_name[DBG1_BT_NAME_MAX + 1U];
    bool spp_connected;
    uint8_t rc_state;
    bool has_target;
    bool seen_status;
    uint8_t target_mac[6];
    uint32_t attempts;
    uint32_t sdp_queries;
    uint32_t failures;
    uint32_t connects;
    uint32_t disconnects;
    uint32_t next_attempt_ms;
    uint32_t last_status_age_ms;
    uint32_t control_drops;
    const char *firmware_version;
    bool scanning;
    uint8_t scan_count;
    bool has_product_identity;
    ident_data_t ident;
} dbg1_telemetry_snapshot_t;

typedef void (*dbg1_frame_cb_t)(const dbg1_frame_t *frame, void *ctx);
typedef void (*dbg1_bypass_cb_t)(uint8_t byte, void *ctx);

typedef struct {
    uint8_t buf[DBG1_MAX_FRAME];
    size_t len;
    size_t expected;
} dbg1_parser_t;

/** @brief 计算标准 IEEE CRC-32（多项式 0xEDB88320） */
uint32_t dbg1_crc32(const uint8_t *data, size_t len);

/** @brief 重置流式分帧解析器 */
void dbg1_parser_init(dbg1_parser_t *parser);

/**
 * @brief 喂入字节流，拆分 DBG1 请求帧与文本控制台旁路字节
 * @param parser: 解析器实例
 * @param data: 输入字节
 * @param len: 输入长度
 * @param on_frame: 收到完整合法 DBG1 帧时回调
 * @param on_bypass: 非 DBG1 字节透传回调
 * @param ctx: 回调上下文
 */
void dbg1_parser_feed(dbg1_parser_t *parser, const uint8_t *data, size_t len,
                      dbg1_frame_cb_t on_frame, dbg1_bypass_cb_t on_bypass, void *ctx);

/** @brief 编码 DBG1 响应帧，返回总帧长，失败返回 0 */
size_t dbg1_encode_response(uint8_t *out, size_t cap, uint8_t cmd, uint32_t seq, uint16_t status,
                            const uint8_t *body, size_t body_len);

/** @brief 编码 DBG1 主动事件帧，返回总帧长，失败返回 0 */
size_t dbg1_encode_event(uint8_t *out, size_t cap, uint8_t cmd, uint32_t seq, const uint8_t *body,
                         size_t body_len);

/** @brief 编码带产品 ID 的 DBG1 HELLO 响应体 */
size_t dbg1_encode_hello(uint8_t *out, size_t cap, uint32_t capabilities, const char *product_id);

/** @brief 编码 ExternalSpeak 遥测 TLV 序列 */
size_t dbg1_encode_telemetry(uint8_t *out, size_t cap, const dbg1_telemetry_snapshot_t *snap);

/**
 * @brief 编码 CONFIG_LIST 分页响应（audio.volume / prompt.enable / prompt.volume）
 * @param out: 输出缓冲
 * @param cap: 输出缓冲容量
 * @param start: 起始条目索引
 * @param values: 当前值与默认值快照
 * @retval 写入字节数，失败返回 0
 */
size_t dbg1_encode_config_list(uint8_t *out, size_t cap, uint8_t start,
                               const dbg1_config_values_t *values);

/**
 * @brief 校验 DBG1 配置键与取值范围
 * @param key: 配置键编号
 * @param value: 待写入有符号 32 位值
 * @param out_status: 输出 DBG1 状态码
 * @retval true 合法
 * @retval false 未知键或越界
 */
bool dbg1_config_validate(uint16_t key, int32_t value, uint16_t *out_status);

/** @brief 编码蓝牙扫描结果分页响应体 */
size_t dbg1_encode_scan_results(uint8_t *out, size_t cap, bool scanning,
                                const dbg1_scan_entry_t *entries, uint8_t total, uint8_t start);

/** @brief 校验 6 字节蓝牙 MAC 非全 0 且非广播地址 */
bool dbg1_valid_mac(const uint8_t mac[6]);

#ifdef __cplusplus
}
#endif
