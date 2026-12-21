// ExternalSpeak DBG1 协议编解码与流式复用主机测试。
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Dbg1Proto.h"

typedef struct {
    dbg1_frame_t frames[4];
    size_t frame_count;
    uint8_t bypass[128];
    size_t bypass_len;
} capture_t;

static void on_frame(const dbg1_frame_t *frame, void *raw_ctx)
{
    capture_t *cap = (capture_t *)raw_ctx;
    assert(cap->frame_count < 4U);
    cap->frames[cap->frame_count++] = *frame;
}

static void on_bypass(uint8_t byte, void *raw_ctx)
{
    capture_t *cap = (capture_t *)raw_ctx;
    assert(cap->bypass_len < sizeof(cap->bypass));
    cap->bypass[cap->bypass_len++] = byte;
}

static void test_golden_hello_and_multiplex(void)
{
    // 与 DeviceTool core/protocol/dbg1/dbg1_test.go 完全一致的 HELLO 黄金向量。
    static const uint8_t golden_hello[] = {
        0x44, 0x42, 0x47, 0x31, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0x90, 0x75, 0xdf, 0x32,
    };
    const uint32_t crc = dbg1_crc32(golden_hello, 16U);
    assert(crc == 0x32DF7590UL);

    dbg1_parser_t parser;
    dbg1_parser_init(&parser);
    capture_t cap = {0};

    const char *prefix = "status\r\nDBGx";
    const char *suffix = "help\r\n";
    dbg1_parser_feed(&parser, (const uint8_t *)prefix, strlen(prefix), on_frame, on_bypass, &cap);
    dbg1_parser_feed(&parser, golden_hello, sizeof(golden_hello), on_frame, on_bypass, &cap);
    dbg1_parser_feed(&parser, (const uint8_t *)suffix, strlen(suffix), on_frame, on_bypass, &cap);

    assert(cap.frame_count == 1U);
    assert(cap.frames[0].command == DBG1_CMD_HELLO);
    assert(cap.frames[0].flags == DBG1_FLAG_REQUEST);
    assert(cap.frames[0].sequence == 1U);
    assert(cap.frames[0].length == 0U);

    const char *want_bypass = "status\r\nDBGxhelp\r\n";
    assert(cap.bypass_len == strlen(want_bypass));
    assert(memcmp(cap.bypass, want_bypass, cap.bypass_len) == 0);
}

static void test_hello_response_and_product_id(void)
{
    uint8_t body[64];
    const uint32_t caps =
        DBG1_CAP_TELEMETRY | DBG1_CAP_CONFIG | DBG1_CAP_REG_READ | DBG1_CAP_REBOOT;
    const size_t body_len = dbg1_encode_hello(body, sizeof(body), caps, "extspeaker");
    assert(body_len == 21U);
    assert(body[0] == 1U && body[1] == 0U);
    assert(body[2] == 0U && body[3] == 1U); // MaxPayload = 256
    assert(body[10] == 10U);
    assert(memcmp(body + 11, "extspeaker", 10U) == 0);

    uint8_t frame[DBG1_MAX_FRAME];
    const size_t frame_len = dbg1_encode_response(frame, sizeof(frame), DBG1_CMD_HELLO, 7U,
                                                  DBG1_STATUS_OK, body, body_len);
    assert(frame_len == DBG1_HEADER_SIZE + 2U + body_len + DBG1_CRC_SIZE);

    dbg1_parser_t parser;
    dbg1_parser_init(&parser);
    capture_t cap = {0};
    dbg1_parser_feed(&parser, frame, frame_len, on_frame, on_bypass, &cap);
    assert(cap.frame_count == 1U);
    assert(cap.bypass_len == 0U);
    assert(cap.frames[0].command == DBG1_CMD_HELLO);
    assert(cap.frames[0].flags == DBG1_FLAG_RESPONSE);
    assert(cap.frames[0].sequence == 7U);
    assert(cap.frames[0].length == 23U);
}

static void test_telemetry_config_and_scan_pagination(void)
{
    dbg1_telemetry_snapshot_t snap = {
        .uptime_ms = 12345U,
        .reset_cause = 3U,
        .mode = 0U,
        .tone = 2U,
        .test_tone = 1U,
        .volume = 75U,
        .audio_ready = true,
        .on_mv = 3300,
        .battery_mv = 4120,
        .battery_pct = 96U,
        .usb_present = true,
        .charging = true,
        .has_bt_identity = true,
        .local_mac = {0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33},
        .local_name = "P2SPK-112233",
        .spp_connected = true,
        .rc_state = 3U,
        .has_target = true,
        .seen_status = true,
        .target_mac = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
        .attempts = 4U,
        .sdp_queries = 2U,
        .failures = 1U,
        .connects = 2U,
        .disconnects = 1U,
        .next_attempt_ms = 0U,
        .last_status_age_ms = 250U,
        .control_drops = 0U,
        .firmware_version = "1.0.0",
        .scanning = true,
        .scan_count = 2U,
        .has_product_identity = true,
        .ident = {.available = true,
                  .provisioned = true,
                  .sn = "SPK0001",
                  .pn = "P2-BUZ.1",
                  .hw = "V1.0"},
    };
    uint8_t tel[DBG1_MAX_PAYLOAD];
    const size_t tel_len = dbg1_encode_telemetry(tel, sizeof(tel), &snap);
    assert(tel_len > 0U && tel_len <= DBG1_MAX_PAYLOAD - 2U);

    // 校验 TLV 结构完整闭合。
    size_t pos = 0U;
    unsigned tag_count = 0U;
    while (pos < tel_len) {
        assert(pos + 2U <= tel_len);
        const uint8_t tag = tel[pos];
        const uint8_t vlen = tel[pos + 1U];
        assert(pos + 2U + vlen <= tel_len);
        if (tag == DBG1_TAG_SPEAKER_STATE) {
            assert(vlen == 5U);
        } else if (tag == DBG1_TAG_POWER_STATUS) {
            assert(vlen == 10U);
        } else if (tag == DBG1_TAG_BT_LINK) {
            assert(vlen == 44U);
        } else if (tag == DBG1_TAG_SCAN_STATE) {
            assert(vlen == 2U);
        } else if (tag == DBG1_TAG_PRODUCT_IDENTITY) {
            assert(vlen == IDENT_HEADER_LEN + 7U + 4U + 1U + 8U);
            assert(tel[pos + 2U] == IDENT_FORMAT_VERSION);
            assert(tel[pos + 3U] == IDENT_FLAG_PROVISIONED);
        }
        pos += 2U + vlen;
        ++tag_count;
    }
    assert(tag_count == 9U);

    uint8_t cfg[128];
    const dbg1_config_values_t cfg_vals = {
        .volume = 75U,
        .default_volume = 60U,
        .prompt_enable = 1U,
        .default_prompt_enable = 1U,
        .prompt_volume = 35U,
        .default_prompt_volume = 40U,
    };
    const size_t cfg_len = dbg1_encode_config_list(cfg, sizeof(cfg), 0U, &cfg_vals);
    assert(cfg_len == 2U + (22U + 12U) + (22U + 13U) + (22U + 13U));
    assert(cfg[0] == 3U && cfg[1] == 3U);

    // 验证配置键分页与越界/RESET 默认值。
    uint8_t small_cfg[40];
    const size_t sp1 = dbg1_encode_config_list(small_cfg, sizeof(small_cfg), 0U, &cfg_vals);
    assert(sp1 == 2U + 22U + 12U && small_cfg[0] == 3U && small_cfg[1] == 1U);
    const size_t sp2 = dbg1_encode_config_list(small_cfg, sizeof(small_cfg), 1U, &cfg_vals);
    assert(sp2 == 2U + 22U + 13U && small_cfg[0] == 3U && small_cfg[1] == 1U);
    const size_t sp3 = dbg1_encode_config_list(small_cfg, sizeof(small_cfg), 3U, &cfg_vals);
    assert(sp3 == 2U && small_cfg[0] == 3U && small_cfg[1] == 0U);

    uint16_t st = DBG1_STATUS_OK;
    assert(dbg1_config_validate(DBG1_CONFIG_KEY_VOLUME, 0, &st) && st == DBG1_STATUS_OK);
    assert(dbg1_config_validate(DBG1_CONFIG_KEY_VOLUME, 100, &st) && st == DBG1_STATUS_OK);
    assert(!dbg1_config_validate(DBG1_CONFIG_KEY_VOLUME, -1, &st) &&
           st == DBG1_STATUS_OUT_OF_RANGE);
    assert(!dbg1_config_validate(DBG1_CONFIG_KEY_VOLUME, 101, &st) &&
           st == DBG1_STATUS_OUT_OF_RANGE);
    assert(dbg1_config_validate(DBG1_CONFIG_KEY_PROMPT_ENABLE, 0, &st) && st == DBG1_STATUS_OK);
    assert(dbg1_config_validate(DBG1_CONFIG_KEY_PROMPT_ENABLE, 1, &st) && st == DBG1_STATUS_OK);
    assert(!dbg1_config_validate(DBG1_CONFIG_KEY_PROMPT_ENABLE, 2, &st) &&
           st == DBG1_STATUS_OUT_OF_RANGE);
    assert(dbg1_config_validate(DBG1_CONFIG_KEY_PROMPT_VOLUME, 0, &st) && st == DBG1_STATUS_OK);
    assert(dbg1_config_validate(DBG1_CONFIG_KEY_PROMPT_VOLUME, 100, &st) && st == DBG1_STATUS_OK);
    assert(!dbg1_config_validate(DBG1_CONFIG_KEY_PROMPT_VOLUME, 101, &st) &&
           st == DBG1_STATUS_OUT_OF_RANGE);
    assert(!dbg1_config_validate(99U, 0, &st) && st == DBG1_STATUS_UNKNOWN_KEY);

    // 验证逐项字段编码（key 2 prompt.enable 与 key 3 prompt.volume）。
    const uint8_t *e2 = cfg + 2U + 22U + 12U;
    assert(e2[0] == DBG1_CONFIG_KEY_PROMPT_ENABLE && e2[1] == 0U);
    assert(e2[8] == 1U && e2[12] == 1U && e2[16] == 1U); // max=1, def=1, cur=1
    assert(e2[21] == 13U && memcmp(e2 + 22, "prompt.enable", 13U) == 0);
    const uint8_t *e3 = e2 + 22U + 13U;
    assert(e3[0] == DBG1_CONFIG_KEY_PROMPT_VOLUME && e3[1] == 0U);
    assert(e3[8] == 100U && e3[12] == 40U && e3[16] == 35U); // max=100, def=40, cur=35
    assert(e3[21] == 13U && memcmp(e3 + 22, "prompt.volume", 13U) == 0);

    // 验证 RESET 默认值编码。
    const dbg1_config_values_t reset_vals = {
        .volume = 60U,
        .default_volume = 60U,
        .prompt_enable = 1U,
        .default_prompt_enable = 1U,
        .prompt_volume = 40U,
        .default_prompt_volume = 40U,
    };
    assert(dbg1_encode_config_list(cfg, sizeof(cfg), 0U, &reset_vals) == cfg_len);
    assert(cfg[2U + 16U] == 60U);
    assert(e2[16] == 1U);
    assert(e3[16] == 40U);

    dbg1_scan_entry_t entries[2] = {
        {.mac = {1, 2, 3, 4, 5, 6}, .rssi = -55, .name = "RTK-BASE-01"},
        {.mac = {6, 5, 4, 3, 2, 1}, .rssi = -70, .name = "RTK-ROVER-02"},
    };
    uint8_t page[32];
    const size_t p1 = dbg1_encode_scan_results(page, sizeof(page), true, entries, 2U, 0U);
    assert(p1 > 3U);
    assert(page[0] == 1U && page[1] == 2U && page[2] == 1U);
    const size_t p2 = dbg1_encode_scan_results(page, sizeof(page), true, entries, 2U, 1U);
    assert(p2 > 3U);
    assert(page[2] == 1U);

    const uint8_t zero[6] = {0};
    const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    assert(!dbg1_valid_mac(zero));
    assert(!dbg1_valid_mac(bcast));
    assert(dbg1_valid_mac(entries[0].mac));
}

static void test_bad_long_frame_with_nested_short_frame(void)
{
    // 构造一个长度较长（payload=24）但 CRC 错误的外层帧，其 payload 内直接嵌套一个合法短帧（HELLO）。
    uint8_t nested[DBG1_MAX_FRAME];
    const size_t nested_len =
        dbg1_encode_response(nested, sizeof(nested), DBG1_CMD_HELLO, 42U, DBG1_STATUS_OK, NULL, 0U);
    assert(nested_len == DBG1_HEADER_SIZE + 2U + DBG1_CRC_SIZE);

    uint8_t bad_outer[DBG1_MAX_FRAME] = {0};
    bad_outer[0] = 0x44;
    bad_outer[1] = 0x42;
    bad_outer[2] = 0x47;
    bad_outer[3] = 0x31;
    bad_outer[4] = DBG1_VERSION_MAJOR;
    bad_outer[5] = DBG1_VERSION_MINOR;
    bad_outer[6] = DBG1_CMD_HELLO;
    bad_outer[7] = DBG1_FLAG_REQUEST;
    bad_outer[8] = 99U;
    bad_outer[12] = 24U; // > nested_len，迫使 resync 后出现 parser->len > parser->expected
    memcpy(bad_outer + DBG1_HEADER_SIZE, nested, nested_len);
    const size_t outer_len = DBG1_HEADER_SIZE + 24U + DBG1_CRC_SIZE;
    // 故意写入错误 CRC（全 0xFF 几乎不可能撞上，或取反正确 CRC）。
    const uint32_t bad_crc = dbg1_crc32(bad_outer, outer_len - DBG1_CRC_SIZE) ^ 0xFFFFFFFFUL;
    bad_outer[outer_len - 4U] = (uint8_t)(bad_crc & 0xFFU);
    bad_outer[outer_len - 3U] = (uint8_t)((bad_crc >> 8) & 0xFFU);
    bad_outer[outer_len - 2U] = (uint8_t)((bad_crc >> 16) & 0xFFU);
    bad_outer[outer_len - 1U] = (uint8_t)((bad_crc >> 24) & 0xFFU);

    dbg1_parser_t parser;
    dbg1_parser_init(&parser);
    capture_t cap = {0};
    dbg1_parser_feed(&parser, bad_outer, outer_len, on_frame, on_bypass, &cap);

    assert(cap.frame_count == 1U);
    assert(cap.frames[0].command == DBG1_CMD_HELLO);
    assert(cap.frames[0].flags == DBG1_FLAG_RESPONSE);
    assert(cap.frames[0].sequence == 42U);
    assert(cap.frames[0].length == 2U);
}

int main(void)
{
    test_golden_hello_and_multiplex();
    test_hello_response_and_product_id();
    test_telemetry_config_and_scan_pagination();
    test_bad_long_frame_with_nested_short_frame();
    printf("Dbg1ProtoTest PASS\n");
    return 0;
}
