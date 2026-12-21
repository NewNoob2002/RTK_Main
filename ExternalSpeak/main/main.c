// 选择供电模式并调度喇叭链路、音频和控制台。
// 控制任务独占应用状态；音频命令和蓝牙事件经静态队列传递。
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Audio.h"
#include "Console.h"
#include "Dbg1Proto.h"
#include "IdentStore.h"
#include "Link.h"
#include "Power.h"
#include "PowerFilter.h"
#include "Store.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CONTROL_STACK              6144U
#define CONTROL_POLL_MS            10U
#define POWER_SAMPLE_MS            200U
#define POWER_OFF_CONFIRM          3U
#define CHARGE_REPORT_MS           2000U
#define SHUTDOWN_PROMPT_TIMEOUT_MS 800U
#define LOW_BATT_ENTER_PCT         15U
#define LOW_BATT_EXIT_PCT          20U

typedef enum { MODE_NORMAL, MODE_CHARGE, MODE_OFF } speaker_mode_t;

static const char *const s_tag = "extspk";
static StaticTask_t s_control_task;
static StackType_t s_control_stack[CONTROL_STACK / sizeof(StackType_t)];
static speaker_mode_t s_mode;
static power_status_t s_power;
static power_filter_t s_power_filter;
static alarm_tone_t s_test_tone;
static alarm_tone_t s_tone;
static uint32_t s_active_prompt_seq;
static bool s_audio_ready;
static uint8_t s_volume = STORE_DEFAULT_VOLUME;
static bool s_prompt_enable = STORE_DEFAULT_PROMPT_ENABLE != 0U;
static uint8_t s_prompt_volume = STORE_DEFAULT_PROMPT_VOLUME;
static prompt_state_t s_prompts;
static bool s_power_prev_valid;
static bool s_prev_charging;
static bool s_low_batt_active;
static bool s_stream_telemetry;
static uint16_t s_stream_period_ms;
static TickType_t s_stream_last_tick;
static uint32_t s_evt_sequence;

/**
 * @brief 获取单调时钟低 32 位
 * @retval 自启动经过的时间，单位 ms
 */
static uint32_t now_ms(void)
{
    return (uint32_t)((uint64_t)esp_timer_get_time() / 1000ULL);
}

/**
 * @brief 判断功放当前是否有报警音、试响或本地提示音正在播放
 * @retval true 正在发声
 * @retval false 静音
 */
static bool is_audio_output_active(void)
{
    const bool prompt_playing =
        s_active_prompt_seq != 0U && audio_prompt_done_seq() != s_active_prompt_seq;
    return s_tone != ALARM_TONE_SILENT || prompt_playing;
}

/**
 * @brief 采集电源状态并经发声冻结与停响冷却滤波器更新 s_power
 */
static void refresh_power_status(void)
{
    s_power =
        power_filter_update(&s_power_filter, now_ms(), is_audio_output_active(), power_read());
}

/**
 * @brief 计算当前生效的提示音音量（取提示音上限与当前报警输出音量较小值）
 * @retval 0～100
 * @note 报警输出音量取 link_volume()：v2 会话为 P2 经 0xB3 下发的音量，否则为本机音量；
 *       保证提示音不会比报警更响。
 */
static uint8_t effective_prompt_volume(void)
{
    const uint8_t alarm_volume = link_volume(s_volume);
    return s_prompt_volume < alarm_volume ? s_prompt_volume : alarm_volume;
}

/**
 * @brief 将开关与提示音音量同步到调度器（音量为 0 等同关闭）
 */
static void sync_prompt_enabled(void)
{
    prompt_set_enabled(&s_prompts, s_prompt_enable && s_prompt_volume > 0U);
}

/**
 * @brief 按新目标更新存储并保留相同目标的已配对标志
 * @param address: 新目标 MAC
 * @retval true 目标已提交
 */
static bool apply_new_target(const uint8_t address[PEER_RC_ADDR_LEN])
{
    uint8_t prev[PEER_RC_ADDR_LEN];
    const bool same = store_load_target(prev) && memcmp(prev, address, sizeof(prev)) == 0;
    if (!store_save_target(address)) {
        return false;
    }
    if (!same && !store_save_target_paired(false)) {
        ESP_LOGW(s_tag, "paired flag clear failed");
    }
    link_set_target(address);
    return true;
}

/**
 * @brief 清除当前目标及已配对标志并触发解绑提示
 * @retval true 存储清除成功
 */
static bool apply_unpair(void)
{
    if (!store_save_target(NULL)) {
        return false;
    }
    if (!store_save_target_paired(false)) {
        ESP_LOGW(s_tag, "paired flag clear failed");
    }
    link_set_target(NULL);
    (void)prompt_post(&s_prompts, PROMPT_UNPAIRED, now_ms());
    return true;
}

/**
 * @brief 在关断功放前播放关机提示音并限时等待完成
 * @note 仅正常模式且音频就绪时生效；超时直接继续关机
 */
static void play_shutdown_prompt(void)
{
    if (!s_audio_ready) {
        return;
    }
    const uint8_t eff_vol = effective_prompt_volume();
    if (eff_vol == 0U) {
        return;
    }
    const uint32_t start = now_ms();
    (void)prompt_post(&s_prompts, PROMPT_SHUTDOWN, start);
    const prompt_output_t out =
        prompt_poll(&s_prompts, ALARM_TONE_SILENT, start, audio_prompt_done_seq());
    if (out.id != PROMPT_SHUTDOWN || out.seq == 0U) {
        return;
    }
    audio_set_prompt(ALARM_TONE_SILENT, 0U, out.id, out.seq, eff_vol);
    while (audio_prompt_done_seq() != out.seq &&
           (uint32_t)(now_ms() - start) < SHUTDOWN_PROMPT_TIMEOUT_MS) {
        vTaskDelay(pdMS_TO_TICKS(CONTROL_POLL_MS));
    }
}

/**
 * @brief 根据电源采样更新充电与低电提示
 * @param now: 当前毫秒时刻
 */
static void handle_power_prompts(uint32_t now)
{
    if (s_power_prev_valid) {
        if (!s_prev_charging && s_power.charging) {
            (void)prompt_post(&s_prompts, PROMPT_CHARGE_IN, now);
        } else if (s_prev_charging && !s_power.charging && s_power.usb_present) {
            (void)prompt_post(&s_prompts, PROMPT_CHARGE_FULL, now);
        }
    } else {
        s_power_prev_valid = true;
    }
    s_prev_charging = s_power.charging;

    if (s_power.charging) {
        s_low_batt_active = false;
    } else if (s_power.battery_pct != POWER_BATTERY_UNKNOWN) {
        if (s_power.battery_pct <= LOW_BATT_ENTER_PCT) {
            s_low_batt_active = true;
        } else if (s_power.battery_pct >= LOW_BATT_EXIT_PCT) {
            s_low_batt_active = false;
        }
    }
    prompt_set_state(&s_prompts, PROMPT_STATE_LOW_BATT, s_low_batt_active, now);
}

/**
 * @brief 将链路层产生的一次性事件转发到提示音队列
 * @param now: 当前毫秒时刻
 */
static void dispatch_link_prompt_events(uint32_t now)
{
    const uint32_t events = link_take_prompt_events();
    if ((events & LINK_PROMPT_PAIR_OK) != 0U) {
        (void)prompt_post(&s_prompts, PROMPT_PAIR_OK, now);
    }
    if ((events & LINK_PROMPT_PAIR_FAIL) != 0U) {
        (void)prompt_post(&s_prompts, PROMPT_PAIR_FAIL, now);
    }
    if ((events & LINK_PROMPT_CONNECTED) != 0U) {
        (void)prompt_post(&s_prompts, PROMPT_CONNECTED, now);
    }
    if ((events & LINK_PROMPT_DISCONNECTED) != 0U) {
        (void)prompt_post(&s_prompts, PROMPT_DISCONNECTED, now);
    }
    if ((events & LINK_PROMPT_UNPAIRED) != 0U) {
        (void)prompt_post(&s_prompts, PROMPT_UNPAIRED, now);
    }
    if ((events & LINK_PROMPT_RTK_PAIR_WIN) != 0U) {
        (void)prompt_post(&s_prompts, PROMPT_RTK_PAIR_WIN, now);
    }
}

/**
 * @brief 处理控制台 prompt 命令
 * @param args: 子命令及参数字符串，NULL 表示仅查询
 */
static void handle_prompt_command(const char *args)
{
    if (args == NULL || args[0] == '\0') {
        printf("prompt=%s vol=%u effective=%u\n", s_prompt_enable ? "on" : "off",
               (unsigned)s_prompt_volume, (unsigned)effective_prompt_volume());
        return;
    }
    if (strcmp(args, "on") == 0) {
        if (store_save_prompt_enable(true)) {
            s_prompt_enable = true;
            sync_prompt_enabled();
            printf("Prompt on\n");
        }
        return;
    }
    if (strcmp(args, "off") == 0) {
        if (store_save_prompt_enable(false)) {
            s_prompt_enable = false;
            sync_prompt_enabled();
            printf("Prompt off\n");
        }
        return;
    }
    if (strncmp(args, "vol ", 4) == 0) {
        const char *text = args + 4;
        char *end = NULL;
        const unsigned long value = strtoul(text, &end, 10);
        if (!isdigit((unsigned char)text[0]) || *end != '\0' || value > 100U) {
            printf("Usage: prompt vol <0-100>\n");
        } else if (store_save_prompt_volume((uint8_t)value)) {
            s_prompt_volume = (uint8_t)value;
            sync_prompt_enabled();
            printf("Prompt volume %u%% (effective %u%%)\n", (unsigned)s_prompt_volume,
                   (unsigned)effective_prompt_volume());
        }
        return;
    }
    if (strncmp(args, "play ", 5) == 0) {
        const prompt_id_t id = prompt_from_name(args + 5);
        if (id == PROMPT_NONE) {
            printf("Unknown prompt id\n");
        } else if (!prompt_post(&s_prompts, id, now_ms())) {
            printf("Prompt skipped (disabled/busy/rate-limited/full)\n");
        } else {
            printf("Queued prompt %s\n", prompt_name(id));
        }
        return;
    }
    printf("Usage: prompt [on|off|vol <0-100>|play <id>]\n");
}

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
    const bool was_normal = (s_mode == MODE_NORMAL);
    s_mode = MODE_OFF;
    s_tone = ALARM_TONE_SILENT;
    s_active_prompt_seq = 0U;
    link_stop();
    if (was_normal) {
        play_shutdown_prompt();
    }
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
               "prompt [on|off|vol <0-100>|play <id>] | test <1|2|3|lost|stop> | chg | pw | off\n");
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
        } else if (apply_new_target(address)) {
            printf("Target saved\n");
        }
    } else if (strcmp(line, "unpair") == 0) {
        if (apply_unpair()) {
            printf("Target cleared\n");
        }
    } else if (strncmp(line, "vol ", 4) == 0) {
        set_volume(line + 4);
    } else if (strcmp(line, "prompt") == 0) {
        handle_prompt_command(NULL);
    } else if (strncmp(line, "prompt ", 7) == 0) {
        handle_prompt_command(line + 7);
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
    snap->has_product_identity = true;
    snap->ident = *ident_store_get();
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
        const uint32_t caps = DBG1_CAP_TELEMETRY | DBG1_CAP_CONFIG | DBG1_CAP_REG_READ |
                              DBG1_CAP_REBOOT | DBG1_CAP_PRODUCT_CONFIG;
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
        refresh_power_status();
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
        const dbg1_config_values_t values = {
            .volume = s_volume,
            .default_volume = STORE_DEFAULT_VOLUME,
            .prompt_enable = s_prompt_enable ? 1U : 0U,
            .default_prompt_enable = STORE_DEFAULT_PROMPT_ENABLE,
            .prompt_volume = s_prompt_volume,
            .default_prompt_volume = STORE_DEFAULT_PROMPT_VOLUME,
        };
        const size_t n = dbg1_encode_config_list(body, sizeof(body), frame->payload[0], &values);
        send_dbg1_reply(frame->command, frame->sequence,
                        n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
        return;
    }
    case DBG1_CMD_CONFIG_GET: {
        if (frame->length != 2U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        const uint16_t key = read_u16_le(frame->payload);
        uint32_t out_val = 0U;
        if (key == DBG1_CONFIG_KEY_VOLUME) {
            out_val = (uint32_t)s_volume;
        } else if (key == DBG1_CONFIG_KEY_PROMPT_ENABLE) {
            out_val = s_prompt_enable ? 1U : 0U;
        } else if (key == DBG1_CONFIG_KEY_PROMPT_VOLUME) {
            out_val = (uint32_t)s_prompt_volume;
        } else {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_UNKNOWN_KEY, NULL, 0U);
            return;
        }
        write_u32_le(body, out_val);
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
        const uint16_t key = read_u16_le(frame->payload);
        const int32_t val = (int32_t)read_u32_le(frame->payload + 2);
        uint16_t st = DBG1_STATUS_OK;
        if (!dbg1_config_validate(key, val, &st)) {
            send_dbg1_reply(frame->command, frame->sequence, st, NULL, 0U);
            return;
        }
        if (key == DBG1_CONFIG_KEY_VOLUME) {
            if (!store_save_volume((uint8_t)val)) {
                send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL,
                                0U);
                return;
            }
            s_volume = (uint8_t)val;
        } else if (key == DBG1_CONFIG_KEY_PROMPT_ENABLE) {
            const bool en = val != 0;
            if (!store_save_prompt_enable(en)) {
                send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL,
                                0U);
                return;
            }
            s_prompt_enable = en;
            sync_prompt_enabled();
        } else if (key == DBG1_CONFIG_KEY_PROMPT_VOLUME) {
            if (!store_save_prompt_volume((uint8_t)val)) {
                send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL,
                                0U);
                return;
            }
            s_prompt_volume = (uint8_t)val;
            sync_prompt_enabled();
        }
        write_u32_le(body, (uint32_t)val);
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
        if (!store_save_volume(STORE_DEFAULT_VOLUME) ||
            !store_save_prompt_enable(STORE_DEFAULT_PROMPT_ENABLE != 0U) ||
            !store_save_prompt_volume(STORE_DEFAULT_PROMPT_VOLUME)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
        s_volume = STORE_DEFAULT_VOLUME;
        s_prompt_enable = STORE_DEFAULT_PROMPT_ENABLE != 0U;
        s_prompt_volume = STORE_DEFAULT_PROMPT_VOLUME;
        sync_prompt_enabled();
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
        if (!apply_new_target(frame->payload)) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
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
        if (!apply_unpair()) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_STORAGE_ERROR, NULL, 0U);
            return;
        }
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
    case DBG1_CMD_PRODUCT_CONFIG_GET: {
        if (frame->length != 0U) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_BAD_FRAME, NULL, 0U);
            return;
        }
        const size_t n = ident_encode_payload(ident_store_get(), body, sizeof(body));
        send_dbg1_reply(frame->command, frame->sequence,
                        n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
        return;
    }
    case DBG1_CMD_PRODUCT_CONFIG_SET: {
        if (s_mode != MODE_NORMAL) {
            send_dbg1_reply(frame->command, frame->sequence, DBG1_STATUS_DEVICE_ERROR, NULL, 0U);
            return;
        }
        ident_data_t req = {0};
        bool is_format_err = true;
        if (!ident_decode_request(frame->payload, frame->length, &req, &is_format_err)) {
            send_dbg1_reply(frame->command, frame->sequence,
                            is_format_err ? DBG1_STATUS_BAD_FRAME : DBG1_STATUS_OUT_OF_RANGE, NULL,
                            0U);
            return;
        }
        const ident_apply_result_t res = ident_store_write(&req);
        if (res == IDENT_APPLY_WRITTEN || res == IDENT_APPLY_MATCH) {
            const size_t n = ident_encode_payload(ident_store_get(), body, sizeof(body));
            send_dbg1_reply(frame->command, frame->sequence,
                            n > 0U ? DBG1_STATUS_OK : DBG1_STATUS_INTERNAL_ERROR, body, n);
            return;
        }
        uint16_t status = DBG1_STATUS_DEVICE_ERROR;
        if (res == IDENT_APPLY_INVALID) {
            status = DBG1_STATUS_OUT_OF_RANGE;
        } else if (res == IDENT_APPLY_STORAGE_ERROR) {
            status = DBG1_STATUS_STORAGE_ERROR;
        }
        send_dbg1_reply(frame->command, frame->sequence, status, NULL, 0U);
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
    ident_store_init();
    power_filter_init(&s_power_filter, power_read());
    s_power = s_power_filter.status;
    // ADC 读失败（-1）按正常模式处理：宁可多耗电，也不能让报警器静默。
    s_mode =
        (s_power.on_mv < 0 || s_power.on_mv >= POWER_ON_THRESHOLD_MV) ? MODE_NORMAL : MODE_CHARGE;
    if (s_mode == MODE_NORMAL) {
        store_init();
        s_volume = store_load_volume();
        s_prompt_enable = store_load_prompt_enable();
        s_prompt_volume = store_load_prompt_volume();
        sync_prompt_enabled();
        s_audio_ready = audio_start();
        uint8_t target[PEER_RC_ADDR_LEN];
        const bool has_target = store_load_target(target);
        link_init(has_target ? target : NULL);
        if (s_audio_ready) {
            (void)prompt_post(&s_prompts, PROMPT_BOOT, now_ms());
        }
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
            refresh_power_status();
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
                    if (s_mode == MODE_NORMAL) {
                        s_mode = MODE_OFF;
                        s_tone = ALARM_TONE_SILENT;
                        s_active_prompt_seq = 0U;
                        link_stop();
                        play_shutdown_prompt();
                    }
                    if (audio_shutdown()) {
                        esp_restart(); // USB 仍在供电，复位后按 U3 OUT 选择仅充电模式。
                    }
                }
            } else {
                low_count = 0;
                if (s_mode == MODE_NORMAL) {
                    handle_power_prompts(now_ms());
                }
            }
        }
        console_poll(handle_command, handle_dbg1);
        poll_dbg1_stream(now);
        if (s_mode == MODE_NORMAL) {
            const alarm_tone_t tone = link_poll(s_power, s_test_tone, s_audio_ready);
            const uint8_t volume = link_volume(s_volume);
            s_tone = s_audio_ready && volume > 0U ? tone : ALARM_TONE_SILENT;
            const uint32_t now_t = now_ms();
            link_status_snapshot_t link_snap = {0};
            link_get_status(&link_snap);
            prompt_set_state(&s_prompts, PROMPT_STATE_NO_TARGET, !link_snap.has_target, now_t);
            prompt_set_state(&s_prompts, PROMPT_STATE_PAIRING, link_is_pairing(), now_t);
            dispatch_link_prompt_events(now_t);
            const prompt_output_t p_out =
                prompt_poll(&s_prompts, tone, now_t, audio_prompt_done_seq());
            const bool busy = tone != ALARM_TONE_SILENT;
            const uint8_t prompt_vol = effective_prompt_volume();
            s_active_prompt_seq =
                (!busy && s_audio_ready && p_out.id != PROMPT_NONE && prompt_vol > 0U) ? p_out.seq
                                                                                       : 0U;
            audio_set_prompt(s_tone, volume, (!busy && s_audio_ready) ? p_out.id : PROMPT_NONE,
                             (!busy && s_audio_ready) ? p_out.seq : 0U, prompt_vol);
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
