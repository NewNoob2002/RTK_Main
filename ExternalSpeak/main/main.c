// 选择供电模式并调度喇叭链路、音频和控制台。
// 控制任务独占应用状态；音频命令和蓝牙事件经静态队列传递。
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Audio.h"
#include "Console.h"
#include "Link.h"
#include "Power.h"
#include "Store.h"
#include "esp_log.h"
#include "esp_system.h"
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
        console_poll(handle_command);
        if (s_mode == MODE_NORMAL) {
            const alarm_tone_t tone =
                link_poll(s_power, s_test_tone, s_audio_ready && s_volume > 0);
            s_tone = s_audio_ready && s_volume > 0 ? tone : ALARM_TONE_SILENT;
            audio_set(s_tone, s_volume);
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
