// 选择供电模式并调度喇叭链路、音频和控制台。
// 控制任务独占应用状态；音频命令和蓝牙事件经静态队列传递。
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Audio.h"
#include "Console.h"
#include "Dbg1Proto.h"
#include "Link.h"
#include "Power.h"
#include "Store.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CONTROL_STACK     6144U
#define CONTROL_POLL_MS   10U
#define POWER_SAMPLE_MS   200U
#define POWER_OFF_CONFIRM 3U
#define CHARGE_REPORT_MS  2000U

typedef enum { MODE_NORMAL, MODE_CHARGE, MODE_OFF } speaker_mode_t;

static const char *const s_tag = "extspk";
static StaticTask_t s_control_task;
static StackType_t s_control_stack[CONTROL_STACK / sizeof(StackType_t)];
static speaker_mode_t s_mode;
static power_status_t s_power;
static alarm_tone_t s_test_tone;
static alarm_tone_t s_tone;
static bool s_audio_ready;
static uint8_t s_volume = STORE_DEFAULT_VOLUME;
static bool s_stream_telemetry;
static uint16_t s_stream_period_ms;
static TickType_t s_stream_last_tick;
static uint32_t s_evt_sequence;

/**
 * @brief 检查固定形式的 MAC 字符串并转换成蓝牙地址
 * @param text: AA:BB:CC:DD:EE:FF 形式的字符串
 * @param addr: 6 字节地址输出
 * @retval true 合法的单个非零地址
 * @retval false 格式或地址非法
 */
static bool parse_address(const char *text, uint8_t addr[PEER_RC_ADDR_LEN])
{
    if (strlen(text) != 17U) {
        return false;
    }
    for (size_t i = 0; i < 17U; ++i) {
        if ((i % 3U == 2U) ? text[i] != ':' : !isxdigit((unsigned char)text[i])) {
            return false;
        }
    }
    if (sscanf(text, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx", &addr[0], &addr[1], &addr[2], &addr[3],
               &addr[4], &addr[5]) != (int)PEER_RC_ADDR_LEN) {
        return false;
    }
    static const uint8_t zero[PEER_RC_ADDR_LEN] = {0};
    static const uint8_t broadcast[PEER_RC_ADDR_LEN] = {255, 255, 255, 255, 255, 255};
    return memcmp(addr, zero, sizeof(zero)) != 0 && memcmp(addr, broadcast, sizeof(broadcast)) != 0;
}

/**
 * @brief 打印模式、当前音型、链路统计和电源读数
 */
static void print_status(void)
{
    static const char *const mode_names[] = {"normal", "charge-only", "shutdown"};
    static const char *const tone_names[] = {"silent", "slow", "fast", "siren", "lost"};
    printf("mode=%s tone=%s volume=%u audio=%s\n", mode_names[s_mode], tone_names[s_tone],
           (unsigned)s_volume, s_audio_ready ? "ready" : "inactive");
    link_print_status();
    power_print(power_read());
}

/**
 * @brief 校验并保存新的音量
 * @param text: 十进制百分比
 */
static void set_volume(const char *text)
{
    char *end = NULL;
    const unsigned long value = strtoul(text, &end, 10);
    if (!isdigit((unsigned char)text[0]) || *end != '\0' || value > 100U) {
        printf("Usage: vol <0-100>\n");
    } else if (store_save_volume((uint8_t)value)) {
        s_volume = (uint8_t)value;
        printf("Volume %u%%\n", (unsigned)s_volume);
    }
}

/**
 * @brief 设定本地试听，stop 时交还给链路决定
 * @param text: 试听音型或 stop
 */
static void set_test(const char *text)
{
    static const char *const names[] = {"stop", "1", "2", "3", "lost"};
    for (size_t i = 0U; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(text, names[i]) == 0) {
            s_test_tone = (alarm_tone_t)i;
            return;
        }
    }
    printf("Usage: test <1|2|3|lost|stop>\n");
}

/**
 * @brief 进入静默、关闭两条音频电源并模拟关机按键
 */
static void switch_off(void)
{
    s_mode = MODE_OFF;
    s_tone = ALARM_TONE_SILENT;
    link_stop();
    if (!audio_shutdown()) {
        ESP_LOGE(s_tag, "audio power-down failed; retry off");
        return;
    }
    s_audio_ready = false;
    if (!power_press_off()) {
        ESP_LOGE(s_tag, "KEY_EMU power-down failed; retry off");
        return;
    }
    const int on_mv = power_on_mv();
    if (on_mv < 0 || on_mv >= POWER_ON_THRESHOLD_MV) {
        ESP_LOGW(s_tag, "U3 off not confirmed: ON_OFF=%d mV", on_mv);
    }
}

/**
 * @brief 分派一个完整的控制台命令
 * @param line: 已终止的控制台输入
 */
static void handle_command(const char *line)
{
    if (strcmp(line, "help") == 0) {
        printf("help | status | pair <AA:BB:CC:DD:EE:FF> | unpair | vol <0-100> | "
               "test <1|2|3|lost|stop> | chg | pw | off\n");
    } else if (strcmp(line, "status") == 0) {
        print_status();
    } else if (strcmp(line, "chg") == 0) {
        power_dump_charger();
    } else if (strcmp(line, "pw") == 0) {
        power_print(power_read());
    } else if (strcmp(line, "off") == 0 && s_mode != MODE_CHARGE) {
        switch_off();
    } else if (s_mode != MODE_NORMAL) {
        printf("Command requires normal mode\n");
    } else if (strncmp(line, "pair ", 5) == 0) {
        uint8_t address[PEER_RC_ADDR_LEN];
        if (!parse_address(line + 5, address)) {
            printf("Usage: pair <AA:BB:CC:DD:EE:FF>\n");
        } else if (store_save_target(address)) {
            link_set_target(address);
            printf("Target saved\n");
        }
    } else if (strcmp(line, "unpair") == 0) {
        if (store_save_target(NULL)) {
            link_set_target(NULL);
            printf("Target cleared\n");
        }
    } else if (strncmp(line, "vol ", 4) == 0) {
        set_volume(line + 4);
    } else if (strncmp(line, "test ", 5) == 0) {
        set_test(line + 5);
    } else {
        printf("Unknown command. Use help.\n");
    }
}

static void fill_telemetry_snapshot(dbg1_telemetry_snapshot_t *snap)
{
    memset(snap, 0, sizeof(*snap));
    snap->uptime_ms = (uint32_t)((uint64_t)esp_timer_get_time() / 1000ULL);
    snap->reset_cause = (uint32_t)esp_reset_reason();
    snap->mode = (uint8_t)s_mode;
    snap->tone = (uint8_t)s_tone;
    snap->test_tone = (uint8_t)s_test_tone;
    snap->volume = s_volume;
    snap->audio_ready = s_audio_ready;
    snap->on_mv = s_power.on_mv;
    snap->battery_mv = s_power.battery_mv;
    snap->battery_pct = s_power.battery_pct;
    snap->usb_present = s_power.usb_present;
    snap->charging = s_power.charging;

    link_status_snapshot_t link = {0};
    link_get_status(&link);
    snap->has_bt_identity = link.has_local_mac;
    if (link.has_local_mac) {
        memcpy(snap->local_mac, link.local_mac, sizeof(snap->local_mac));
        snprintf(snap->local_name, sizeof(snap->local_name), "%s", link.local_name);
    }
    snap->spp_connected = link.spp_connected;
    snap->rc_state = link.rc_state;
    snap->has_target = link.has_target;
    snap->seen_status = link.seen_status;
    memcpy(snap->target_mac, link.target_mac, sizeof(snap->target_mac));
    snap->attempts = link.attempts;
    snap->sdp_queries = link.sdp_queries;
    snap->failures = link.failures;
    snap->connects = link.connects;
    snap->disconnects = link.disconnects;
    snap->next_attempt_ms = link.next_attempt_ms;
    snap->last_status_age_ms = link.last_status_age_ms;
    snap->control_drops = link.control_drops;
    snap->scanning = link.scanning;
    snap->scan_count = link.scan_count;
    const esp_app_desc_t *desc = esp_app_get_description();
    snap->firmware_version = (desc != NULL) ? desc->version : "";
}

static void send_dbg1_reply(uint8_t cmd, uint32_t seq, uint16_t status, const uint8_t *body,
                            size_t body_len)
{
    uint8_t frame[DBG1_MAX_FRAME];
    const size_t n = dbg1_encode_response(frame, sizeof(frame), cmd, seq, status, body, body_len);
    if (n > 0U) {
        console_write_raw(frame, n);
    }
}

static uint16_t read_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void write_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void handle_dbg1(const dbg1_frame_t *frame)
{
    if (frame == NULL || frame->flags != DBG1_FLAG_REQUEST) {
        return;
    }
    uint8_t body[DBG1_MAX_PAYLOAD - 2U];
    switch (frame->command) {
    case DBG1_CMD_HELLO: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        const uint32_t caps =
            DBG1_CAP_TELEMETRY | DBG1_CAP_CONFIG | DBG1_CAP_REG_READ | DBG1_CAP_REBOOT;
        const size_t n = dbg1_encode_hello(body, sizeof(body), caps, "extspeaker");
        send_dbg1_reply(frame->command, frame->sequence,
                        n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
        return;
    }
    case DBG1_CMD_TELEMETRY_GET: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        s_power = power_read();
        dbg1_telemetry_snapshot_t snap;
        fill_telemetry_snapshot(&snap);
        const size_t n = dbg1_encode_telemetry(body, sizeof(body), &snap);
        send_dbg1_reply(frame->command, frame->sequence,
                        n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
        return;
    }
    case DBG1_CMD_STREAM_SET: {
        if (frame->length != 6U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        const uint16_t period = read_u16_le(frame->payload);
        const uint32_t mask = read_u32_le(frame->payload + 2);
        if ((period != 0U && (period < 100U || period > 5000U)) || (mask & ~3UL) != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OUT_OF_RANGE, NULL, 0U);
            return;
        }
        s_stream_telemetry = (mask & DBG1_CAP_TELEMETRY) != 0U && period != 0U;
        s_stream_period_ms = period;
        s_stream_last_tick = xTaskGetTickCount();
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        return;
    }
    case DBG1_CMD_CONFIG_LIST: {
        if (frame->length != 1U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        const size_t n = dbg1_encode_config_list(body, sizeof(body), frame->payload[0], s_volume,
                                                 STORE_DEFAULT_VOLUME);
        send_dbg1_reply(frame->command, frame->sequence,
                        n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
        return;
    }
    case DBG1_CMD_CONFIG_GET: {
        if (frame->length != 2U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (read_u16_le(frame->payload) != DBG1_CONFIG_KEY_VOLUME) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_UNKNOWN_KEY, NULL, 0U);
            return;
        }
        write_u32_le(body, (uint32_t)s_volume);
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, body, 4U);
        return;
    }
    case DBG1_CMD_CONFIG_SET: {
        if (frame->length != 6U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        if (read_u16_le(frame->payload) != DBG1_CONFIG_KEY_VOLUME) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_UNKNOWN_KEY, NULL, 0U);
            return;
        }
        const int32_t val = (int32_t)read_u32_le(frame->payload + 2);
        if (val < 0 || val > 100) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OUT_OF_RANGE, NULL, 0U);
            return;
        }
        if (!store_save_volume((uint8_t)val)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
        s_volume = (uint8_t)val;
        write_u32_le(body, (uint32_t)s_volume);
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, body, 4U);
        return;
    }
    case DBG1_CMD_CONFIG_RESET: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        if (!store_save_volume(STORE_DEFAULT_VOLUME)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
        s_volume = STORE_DEFAULT_VOLUME;
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        return;
    }
    case DBG1_CMD_UNLOCK: {
        if (frame->length == 0U || frame->payload[0] == 0U ||
            frame->length != (uint16_t)(1U + frame->payload[0])) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        write_u16_le(body, 60U);
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, body, 2U);
        return;
    }
    case DBG1_CMD_REG_READ: {
        if (frame->length != 3U || frame->payload[0] != 0U || frame->payload[2] < 1U ||
            frame->payload[2] > 12U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OUT_OF_RANGE, NULL, 0U);
            return;
        }
        if (!power_read_charger_regs(frame->payload[1], frame->payload[2], body)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, body, frame->payload[2]);
        return;
    }
    case DBG1_CMD_REBOOT: {
        if (frame->length != 1U || frame->payload[0] != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        console_flush_tx(100U);
        vTaskDelay(pdMS_TO_TICKS(30U));
        esp_restart();
        return;
    }
    case DBG1_CMD_BT_SCAN_START: {
        if (frame->length > 1U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        const uint8_t dur = (frame->length == 1U) ? frame->payload[0] : 8U;
        const uint16_t st = link_scan_start(dur) ? DBG1_STATUS_OK : DBG1_STATUS_DEVICE_ERROR;
        send_dbg1_reply(frame->command, frame->sequence, st, NULL, 0U);
        return;
    }
    case DBG1_CMD_BT_SCAN_STOP: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        link_scan_stop();
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        return;
    }
    case DBG1_CMD_BT_SCAN_LIST: {
        if (frame->length > 1U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        const uint8_t start = (frame->length == 1U) ? frame->payload[0] : 0U;
        bool scanning = false;
        dbg1_scan_entry_t entries[LINK_SCAN_MAX_DEVICES];
        const uint8_t total = link_scan_results(&scanning, entries, LINK_SCAN_MAX_DEVICES);
        const size_t n =
            dbg1_encode_scan_results(body, sizeof(body), scanning, entries, total, start);
        send_dbg1_reply(frame->command, frame->sequence,
                        n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
        return;
    }
    case DBG1_CMD_BT_PAIR: {
        if (frame->length != PEER_RC_ADDR_LEN || !dbg1_valid_mac(frame->payload)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OUT_OF_RANGE, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        if (!store_save_target(frame->payload)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
        link_set_target(frame->payload);
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        return;
    }
    case DBG1_CMD_BT_UNPAIR: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        if (!store_save_target(NULL)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
        link_set_target(NULL);
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        return;
    }
    case DBG1_CMD_TEST_TONE: {
        if (frame->length != 1U || frame->payload[0] > (uint8_t)ALARM_TONE_LOST) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OUT_OF_RANGE, NULL, 0U);
            return;
        }
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        s_test_tone = (alarm_tone_t)frame->payload[0];
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        return;
    }
    case DBG1_CMD_POWER_OFF: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        if (s_mode == MODE_CHARGE) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_OK, NULL, 0U);
        console_flush_tx(100U);
        switch_off();
        return;
    }
    default:
        send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_UNKNOWN_COMMAND, NULL, 0U);
        return;
    }
}

static void poll_dbg1_stream(TickType_t now)
{
    if (!s_stream_telemetry || s_stream_period_ms < 100U) {
        return;
    }
    if (now - s_stream_last_tick < pdMS_TO_TICKS(s_stream_period_ms)) {
        return;
    }
    s_stream_last_tick = now;
    uint8_t body[DBG1_MAX_PAYLOAD];
    uint8_t frame[DBG1_MAX_FRAME];
    dbg1_telemetry_snapshot_t snap;
    fill_telemetry_snapshot(&snap);
    const size_t body_len = dbg1_encode_telemetry(body, sizeof(body), &snap);
    if (body_len == 0U) {
        return;
    }
    const size_t frame_len = dbg1_encode_event(frame, sizeof(frame), DBG1_CMD_EVT_TELEMETRY,
                                               ++s_evt_sequence, body, body_len);
    if (frame_len > 0U) {
        console_write_raw(frame, frame_len);
    }
}

/**
 * @brief 启动模式对应的外设并周期处理链路和电源事件
 * @param unused: 未使用
 */
static void control_task(void *unused)
{
    (void)unused;
    power_init();
    console_init();
    s_power = power_read();
    // ADC 读失败（-1）按正常模式处理：宁可多耗电，也不能让报警器静默。
    s_mode =
        (s_power.on_mv < 0 || s_power.on_mv >= POWER_ON_THRESHOLD_MV) ? MODE_NORMAL : MODE_CHARGE;
    if (s_mode == MODE_NORMAL) {
        store_init();
        s_volume = store_load_volume();
        s_audio_ready = audio_start();
        uint8_t target[PEER_RC_ADDR_LEN];
        const bool has_target = store_load_target(target);
        link_init(has_target ? target : NULL);
        ESP_LOGI(s_tag, "normal mode. Use help.");
    } else {
        ESP_LOGI(s_tag, "charge-only mode. Use help.");
        power_print(s_power);
    }
    TickType_t last_sample = xTaskGetTickCount();
    TickType_t last_report = last_sample;
    uint32_t low_count = 0;
    for (;;) {
        const TickType_t now = xTaskGetTickCount();
        if (now - last_sample >= pdMS_TO_TICKS(POWER_SAMPLE_MS)) {
            last_sample = now;
            s_power = power_read();
            if (s_mode == MODE_CHARGE) {
                if (s_power.on_mv >= POWER_ON_THRESHOLD_MV) {
                    esp_restart();
                }
                if (now - last_report >= pdMS_TO_TICKS(CHARGE_REPORT_MS)) {
                    last_report = now;
                    power_print(s_power);
                }
            } else if (s_power.on_mv >= 0 && s_power.on_mv < POWER_ON_THRESHOLD_MV) {
                // 连续多次采样确认 U3 已关，避免单次 ADC 抖动触发重启。
                if (++low_count >= POWER_OFF_CONFIRM) {
                    link_stop();
                    if (audio_shutdown()) {
                        esp_restart(); // USB 仍在供电，复位后按 U3 OUT 选择仅充电模式。
                    }
                }
            } else {
                low_count = 0;
            }
        }
        console_poll(handle_command, handle_dbg1);
        poll_dbg1_stream(now);
        if (s_mode == MODE_NORMAL) {
            const alarm_tone_t tone = link_poll(s_power, s_test_tone, s_audio_ready);
            const uint8_t volume = link_volume(s_volume);
            s_tone = s_audio_ready && volume > 0 ? tone : ALARM_TONE_SILENT;
            audio_set(s_tone, volume);
        } else if (s_mode == MODE_OFF) {
            // U3 未切断时继续收尾已提交的 SPP 操作。
            (void)link_poll(s_power, ALARM_TONE_SILENT, false);
        }
        vTaskDelay(pdMS_TO_TICKS(CONTROL_POLL_MS));
    }
}

/**
 * @brief 置音频电源于安全状态并启动静态控制任务
 * @note 仅 ESP-IDF 启动任务调用一次
 */
void app_main(void)
{
    audio_prepare();
    // 核 1 与核 0 的 BTC 分开；音频可抢占控制任务中较慢的 UART 和 I2C 调用。
    if (xTaskCreateStaticPinnedToCore(control_task, "spk_control", CONTROL_STACK, NULL, 5,
                                      s_control_stack, &s_control_task, 1) == NULL) {
        ESP_LOGE(s_tag, "control task failed");
    }
}
