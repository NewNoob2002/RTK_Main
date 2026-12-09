/*
 * ExternalSpeak E0 板级验证固件（P2_BUZZER V1.0，ESP32-WROOM-32E）
 *
 * 引脚（ADR-0027 硬件事实）：
 *   I2S  BCLK=26 LRCLK=27 DIN=22 → MAX98357A；SD_MODE=21（低 = 关断）
 *   HFP6291_EN=23 升压使能（R253 下拉）；INN_DAC=25 本版不用，保持高阻
 *   I2C  SDA=32 SCL=33（外部 4.7k 上拉）→ SGM41513 0x1A
 *   ADC  ON_OFF_ADC=36（U3 OUT，50k/100k 分压）、BAT_V_ADC=39（R217/R218 100k/100k）
 *   USB_Detec=34（nPG，低 = 输入电源正常）、PWR_CHG=35（STAT，低 = 充电中），R236/R237 10k 上拉
 *   TELL_MCU_KEY=16 → Q16 拉低 U3 KEY，只能“模拟按键”，读不到 S2
 *
 * 串口 115200（CH340E），回车结束，输入 help 查看命令。
 * 出声时序：升压使能 → 等待稳定 → SD_MODE 拉高；停止时反序。上电默认全部关断。
 * Assisted-by: Claude Code (claude-opus-5-5)
 */
#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/uart.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#define PIN_I2S_BCLK  GPIO_NUM_26
#define PIN_I2S_WS    GPIO_NUM_27
#define PIN_I2S_DOUT  GPIO_NUM_22
#define PIN_AMP_SD    GPIO_NUM_21
#define PIN_BOOST_EN  GPIO_NUM_23
#define PIN_I2C_SDA   GPIO_NUM_32
#define PIN_I2C_SCL   GPIO_NUM_33
#define PIN_USB_NPG   GPIO_NUM_34
#define PIN_CHG_STAT  GPIO_NUM_35
#define PIN_KEY_EMU   GPIO_NUM_16

#define ADC_CH_ONOFF  ADC_CHANNEL_0 /* GPIO36 */
#define ADC_CH_BAT    ADC_CHANNEL_3 /* GPIO39 */
/* 分压还原系数（×1000）：BAT 100k/100k → ×2；ON_OFF 50k 上 / 100k 下 → ×1.5 */
#define BAT_SCALE_X1000   2000
#define ONOFF_SCALE_X1000 1500
/* U3 OUT 判高阈值（分压前的 OUT 电压，mV） */
#define ONOFF_HIGH_MV 1500

#define CHG_ADDR       0x1AU
#define CHG_REG_COUNT  0x0CU /* REG00..REG0B */
#define I2C_TIMEOUT_MS 20

#define SAMPLE_RATE   44100U
#define FRAME_SAMPLES 256U
#define CONSOLE_UART  UART_NUM_0
/* 升压使能到开功放的等待：HFP6291 软启动，实测前取保守值 */
#define BOOST_SETTLE_MS 10U
#define WATCH_POLL_MS   20U
#define KEY_MAX_MS      10000L

typedef enum { MODE_TONE, MODE_SWEEP, MODE_BEEP, MODE_SIREN, MODE_DUAL } play_mode_t;

static const char *TAG = "e0";

static i2s_chan_handle_t s_tx;
static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_chg;
static bool s_chg_ok;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;

/* 控制任务写、音频任务读；32 位对齐写在 ESP32 上原子，测试固件可接受 */
static volatile float s_freq_hz = 1000.0f;
static volatile float s_volume = 0.3f; /* 首次出声默认 30%，避免过响 */
static volatile play_mode_t s_mode = MODE_TONE;
static volatile bool s_square;
static volatile bool s_playing;
static volatile uint32_t s_mon_ms; /* 0 = 不周期打印 */

static bool s_amp_on;
static bool s_boost_on;

/* ---------- 功放电源 ---------- */

static void boost_set(bool on)
{
    gpio_set_level(PIN_BOOST_EN, on ? 1 : 0);
    s_boost_on = on;
}

static void amp_sd_set(bool on)
{
    gpio_set_level(PIN_AMP_SD, on ? 1 : 0);
    s_amp_on = on;
}

/* 出声上电：先升压再开功放，减少开启瞬间欠压与爆音 */
static void audio_power_on(void)
{
    if (!s_boost_on) {
        boost_set(true);
        vTaskDelay(pdMS_TO_TICKS(BOOST_SETTLE_MS));
    }
    amp_sd_set(true);
}

/* 静音：升压关断后电池仍经电感/二极管到 VCC_5V，必须同时拉低 SD_MODE 才真正关功放 */
static void audio_power_off(void)
{
    s_playing = false;
    amp_sd_set(false);
    boost_set(false);
}

static void i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true; /* 欠载时输出 0，避免爆音 */
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &s_tx, NULL));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCLK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {0},
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(s_tx));
}

/* ---------- 音频 ---------- */

static void audio_task(void *arg)
{
    (void)arg;
    static int16_t buf[FRAME_SAMPLES * 2U];
    const float two_pi = 6.28318530718f;
    const float sweep_pts[] = {200, 300, 500, 800, 1000, 1500, 2000, 2700, 3000, 4000, 5000, 6000, 8000};
    const size_t n_pts = sizeof(sweep_pts) / sizeof(sweep_pts[0]);
    float phase = 0.0f;
    uint32_t samples = 0U;
    size_t sweep_idx = 0U;
    play_mode_t last_mode = MODE_TONE;

    for (;;) {
        if (!s_playing) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        const play_mode_t mode = s_mode;
        if (mode != last_mode) {
            samples = 0U;
            sweep_idx = 0U;
            last_mode = mode;
            if (mode == MODE_SWEEP) {
                ESP_LOGI(TAG, "sweep %.0f Hz", sweep_pts[0]);
            }
        }

        float freq = s_freq_hz;
        bool gate = true;
        if (mode == MODE_SWEEP) {
            if (samples >= (SAMPLE_RATE * 3U / 2U)) {
                samples = 0U;
                sweep_idx = (sweep_idx + 1U) % n_pts;
                ESP_LOGI(TAG, "sweep %.0f Hz", sweep_pts[sweep_idx]);
            }
            freq = sweep_pts[sweep_idx];
        } else if (mode == MODE_BEEP) {
            freq = 2700.0f;
            gate = (samples % SAMPLE_RATE) < (SAMPLE_RATE / 2U);
        } else if (mode == MODE_SIREN) {
            freq = 1200.0f + 2000.0f * (float)(samples % SAMPLE_RATE) / (float)SAMPLE_RATE;
        } else if (mode == MODE_DUAL) {
            freq = ((samples / (SAMPLE_RATE / 4U)) % 2U == 0U) ? 2700.0f : 1800.0f;
        }

        const bool square = s_square;
        const float amp = gate ? (s_volume * 32767.0f) : 0.0f;
        const float step = two_pi * freq / (float)SAMPLE_RATE;
        for (size_t i = 0; i < FRAME_SAMPLES; i++) {
            float sv = sinf(phase);
            if (square) {
                sv = (sv >= 0.0f) ? 1.0f : -1.0f;
            }
            const int16_t v = (int16_t)(amp * sv);
            buf[2U * i] = v;      /* L */
            buf[2U * i + 1U] = v; /* R：MAX98357A SD_MODE 中间电平时输出 (L+R)/2，两路相同 */
            phase += step;
            if (phase >= two_pi) {
                phase -= two_pi;
            }
        }
        samples += FRAME_SAMPLES;

        size_t written = 0;
        const esp_err_t err = i2s_channel_write(s_tx, buf, sizeof(buf), &written, pdMS_TO_TICKS(100));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "i2s write: %s", esp_err_to_name(err));
        }
    }
}

static void play_mode(play_mode_t mode)
{
    s_mode = mode;
    audio_power_on();
    s_playing = true;
}

/* 阻塞式提示音：拔掉 USB 后看不到串口，靠声音判断事件发生；结束后回到关断态 */
static void beep(int count, uint32_t on_ms)
{
    const float saved_freq = s_freq_hz;
    const float saved_vol = s_volume;
    s_freq_hz = 2000.0f;
    s_volume = 0.3f;
    for (int i = 0; i < count; i++) {
        play_mode(MODE_TONE);
        vTaskDelay(pdMS_TO_TICKS(on_ms));
        s_playing = false;
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    audio_power_off();
    s_freq_hz = saved_freq;
    s_volume = saved_vol;
}

/* ---------- ADC ---------- */

static void adc_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit_cfg = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc));
    const adc_oneshot_chan_cfg_t ch_cfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CH_ONOFF, &ch_cfg));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CH_BAT, &ch_cfg));

    const adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    const esp_err_t err = adc_cali_create_scheme_line_fitting(&cali_cfg, &s_cali);
    if (err != ESP_OK) {
        /* eFuse 无校准值时退化为粗略换算，读数仅供参考 */
        s_cali = NULL;
        ESP_LOGW(TAG, "adc cali unavailable: %s", esp_err_to_name(err));
    }
}

/* 多次采样平均后换算引脚电压 mV；失败返回 -1 */
static int adc_pin_mv(adc_channel_t ch)
{
    int sum = 0;
    const int n = 8;
    for (int i = 0; i < n; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, ch, &raw) != ESP_OK) {
            return -1;
        }
        sum += raw;
    }
    const int raw = sum / n;
    if (s_cali != NULL) {
        int mv = 0;
        if (adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
            return mv;
        }
    }
    return raw * 3100 / 4095; /* 12 dB 衰减满量程约 3.1 V */
}

static int scaled_mv(int pin_mv, int scale_x1000)
{
    return (pin_mv < 0) ? -1 : (pin_mv * scale_x1000 / 1000);
}

/* ---------- SGM41513 ---------- */

static esp_err_t chg_read(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_chg, &reg, 1, val, 1, I2C_TIMEOUT_MS);
}

static esp_err_t chg_write(uint8_t reg, uint8_t val)
{
    const uint8_t tx[2] = {reg, val};
    return i2c_master_transmit(s_chg, tx, sizeof(tx), I2C_TIMEOUT_MS);
}

static void i2c_init(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false, /* 板上 R266/R267 4.7k */
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &s_i2c_bus));

    const esp_err_t probe = i2c_master_probe(s_i2c_bus, CHG_ADDR, I2C_TIMEOUT_MS);
    if (probe != ESP_OK) {
        ESP_LOGE(TAG, "SGM41513 @0x%02X probe failed: %s", CHG_ADDR, esp_err_to_name(probe));
        return;
    }
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CHG_ADDR,
        .scl_speed_hz = 100000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_chg));
    s_chg_ok = true;
}

static void i2c_scan(void)
{
    int found = 0;
    for (uint8_t a = 0x08U; a < 0x78U; a++) {
        if (i2c_master_probe(s_i2c_bus, a, I2C_TIMEOUT_MS) == ESP_OK) {
            printf("  found 0x%02X\n", a);
            found++;
        }
    }
    printf("  %d device(s)\n", found);
}

/* REG08/REG09 解码按 BQ25601 兼容位定义（SGM41513 规格书同构），实板读数核对 */
static void chg_decode(uint8_t r08, uint8_t r09, uint8_t r0b)
{
    static const char *const vbus[] = {"none", "SDP", "CDP", "DCP", "rsv", "unknown", "nonstd", "OTG"};
    static const char *const chrg[] = {"not charging", "pre-charge", "fast charging", "done"};
    printf("  REG08: VBUS=%s CHRG=%s PG=%u THERM=%u VSYS=%u\n", vbus[(r08 >> 5) & 7U], chrg[(r08 >> 3) & 3U],
           (r08 >> 2) & 1U, (r08 >> 1) & 1U, r08 & 1U);
    printf("  REG09: WD=%u BOOST=%u CHRG_FAULT=%u BAT=%u NTC=%u\n", (r09 >> 7) & 1U, (r09 >> 6) & 1U,
           (r09 >> 4) & 3U, (r09 >> 3) & 1U, r09 & 7U);
    printf("  REG0B: PN=%u DEV_REV=%u\n", (r0b >> 3) & 0xFU, r0b & 3U);
}

static void chg_dump(void)
{
    if (!s_chg_ok) {
        ESP_LOGW(TAG, "charger not present");
        return;
    }
    uint8_t r[CHG_REG_COUNT];
    for (uint8_t i = 0; i < CHG_REG_COUNT; i++) {
        const esp_err_t err = chg_read(i, &r[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "read REG%02X: %s", i, esp_err_to_name(err));
            return;
        }
    }
    printf("  ");
    for (uint8_t i = 0; i < CHG_REG_COUNT; i++) {
        printf("%02X:%02X ", i, r[i]);
    }
    printf("\n");
    /* REG09 故障位读清，上面已读一次；再读一次得到当前状态 */
    uint8_t r09_now = r[9];
    (void)chg_read(9, &r09_now);
    chg_decode(r[8], r09_now, r[0x0B]);
}

/* ---------- 掉电保留事件日志（NVS 环形缓冲） ----------
 * 测 U3 按键时 USB 必须拔掉，串口不可用；事件写入 NVS，重新插上后用 log 命令读出。
 * 每条事件写一次 flash，仅用于 E0 测试。 */

typedef enum { EV_BOOT = 1, EV_U3OUT, EV_NPG, EV_STAT, EV_KEY } ev_type_t;

typedef struct {
    uint32_t boot;  /* 第几次启动 */
    uint32_t t_ms;  /* 本次启动后的毫秒数 */
    uint16_t vbat;  /* mV */
    uint8_t type;   /* ev_type_t */
    uint8_t val;    /* 电平 / 复位原因 / 按键长度(100 ms 单位) */
} ev_t;

#define EV_CAP 64U

static nvs_handle_t s_nvs;
static bool s_nvs_ok;
static uint32_t s_boot_no;
static struct {
    uint32_t head; /* 下一个写入位置的累计序号 */
    ev_t ev[EV_CAP];
} s_evlog;

static void evlog_save(void)
{
    if (!s_nvs_ok) {
        return;
    }
    esp_err_t err = nvs_set_blob(s_nvs, "evlog", &s_evlog, sizeof(s_evlog));
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "evlog save: %s", esp_err_to_name(err));
    }
}

static void evlog_add(ev_type_t type, uint8_t val)
{
    const int vbat = scaled_mv(adc_pin_mv(ADC_CH_BAT), BAT_SCALE_X1000);
    ev_t *e = &s_evlog.ev[s_evlog.head % EV_CAP];
    e->boot = s_boot_no;
    e->t_ms = (uint32_t)(esp_timer_get_time() / 1000);
    e->vbat = (vbat < 0) ? 0U : (uint16_t)vbat;
    e->type = (uint8_t)type;
    e->val = val;
    s_evlog.head++;
    evlog_save();
}

static void evlog_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err == ESP_OK) {
        err = nvs_open("e0", NVS_READWRITE, &s_nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs unavailable: %s", esp_err_to_name(err));
        return;
    }
    s_nvs_ok = true;
    size_t len = sizeof(s_evlog);
    if (nvs_get_blob(s_nvs, "evlog", &s_evlog, &len) != ESP_OK || len != sizeof(s_evlog)) {
        memset(&s_evlog, 0, sizeof(s_evlog));
    }
    uint32_t boot = 0;
    (void)nvs_get_u32(s_nvs, "boot", &boot);
    s_boot_no = boot + 1U;
    if (nvs_set_u32(s_nvs, "boot", s_boot_no) != ESP_OK) {
        ESP_LOGW(TAG, "boot counter not saved");
    }
}

static void evlog_dump(void)
{
    static const char *const names[] = {"?", "BOOT", "U3OUT", "nPG", "STAT", "KEY"};
    const uint32_t n = (s_evlog.head < EV_CAP) ? s_evlog.head : EV_CAP;
    printf("  %" PRIu32 " event(s), current boot #%" PRIu32 "\n", n, s_boot_no);
    for (uint32_t i = s_evlog.head - n; i != s_evlog.head; i++) {
        const ev_t *e = &s_evlog.ev[i % EV_CAP];
        const char *name = (e->type < sizeof(names) / sizeof(names[0])) ? names[e->type] : "?";
        printf("  boot#%-3" PRIu32 " %8" PRIu32 " ms  %-5s val=%-3u VBAT=%u mV\n", e->boot, e->t_ms, name, e->val,
               e->vbat);
    }
}

/* ---------- 状态 ---------- */

static void print_power(void)
{
    const int bat_pin = adc_pin_mv(ADC_CH_BAT);
    const int onoff_pin = adc_pin_mv(ADC_CH_ONOFF);
    const int onoff = scaled_mv(onoff_pin, ONOFF_SCALE_X1000);
    printf("  VBAT %d mV (pin %d) | U3 OUT %d mV (pin %d) %s | nPG=%d(%s) STAT=%d(%s) | boost %s amp %s\n",
           scaled_mv(bat_pin, BAT_SCALE_X1000), bat_pin, onoff, onoff_pin, onoff >= ONOFF_HIGH_MV ? "HIGH" : "LOW",
           gpio_get_level(PIN_USB_NPG), gpio_get_level(PIN_USB_NPG) == 0 ? "power good" : "no input",
           gpio_get_level(PIN_CHG_STAT), gpio_get_level(PIN_CHG_STAT) == 0 ? "charging" : "idle/done",
           s_boost_on ? "ON" : "OFF", s_amp_on ? "ON" : "OFF");
}

/* 20 ms 轮询 U3 OUT / nPG / STAT，边沿带时间戳打印，用于实测 U3 短按、长按与插拔行为；
 * s_mon_ms 非 0 时另外周期打印一次完整电源状态 */
static void watch_task(void *arg)
{
    (void)arg;
    int last_onoff = -1;
    int last_npg = -1;
    int last_stat = -1;
    int64_t last_mon_us = 0;
    for (;;) {
        const int onoff_mv = scaled_mv(adc_pin_mv(ADC_CH_ONOFF), ONOFF_SCALE_X1000);
        const int onoff = (onoff_mv >= ONOFF_HIGH_MV) ? 1 : 0;
        const int npg = gpio_get_level(PIN_USB_NPG);
        const int stat = gpio_get_level(PIN_CHG_STAT);
        const int64_t now_us = esp_timer_get_time();
        const uint32_t t_ms = (uint32_t)(now_us / 1000);
        if (onoff != last_onoff) {
            if (last_onoff >= 0) {
                ESP_LOGI(TAG, "[%" PRIu32 " ms] U3 OUT -> %s (%d mV)", t_ms, onoff ? "HIGH" : "LOW", onoff_mv);
                evlog_add(EV_U3OUT, (uint8_t)onoff);
                /* 变低：一长声；变高：三短声 */
                if (onoff) {
                    beep(3, 100);
                } else {
                    beep(1, 600);
                }
            }
            last_onoff = onoff;
        }
        if (npg != last_npg) {
            if (last_npg >= 0) {
                ESP_LOGI(TAG, "[%" PRIu32 " ms] nPG -> %d (%s)", t_ms, npg, npg == 0 ? "USB in" : "USB out");
                evlog_add(EV_NPG, (uint8_t)npg);
            }
            last_npg = npg;
        }
        if (stat != last_stat) {
            if (last_stat >= 0) {
                ESP_LOGI(TAG, "[%" PRIu32 " ms] STAT -> %d (%s)", t_ms, stat, stat == 0 ? "charging" : "not charging");
                evlog_add(EV_STAT, (uint8_t)stat);
            }
            last_stat = stat;
        }
        const uint32_t mon = s_mon_ms;
        if (mon != 0U && (now_us - last_mon_us) >= (int64_t)mon * 1000) {
            last_mon_us = now_us;
            print_power();
        }
        vTaskDelay(pdMS_TO_TICKS(WATCH_POLL_MS));
    }
}

/* ---------- 控制台 ---------- */

static void print_help(void)
{
    printf("\n"
           "audio:\n"
           "  f <hz>             tone 50..16000 Hz (boost on -> amp on)\n"
           "  v <0-100>          volume %% (100 = 0 dBFS)\n"
           "  s|b|a|d|t          sweep | beep 2.7k | siren | dual 2.7k/1.8k | tone\n"
           "  w                  toggle sine/square\n"
           "  x                  stop: amp SD low, boost off\n"
           "  amp on|off         SD_MODE (GPIO21) only\n"
           "  boost on|off       HFP6291_EN (GPIO23) only\n"
           "  mute               stop samples, keep amp/boost state (idle current)\n"
           "power:\n"
           "  pw                 VBAT / U3 OUT / nPG / STAT\n"
           "  mon <ms>|off       periodic pw print (edges always logged)\n"
           "  chg                SGM41513 REG00..0B dump + decode\n"
           "  chg w <reg> <val>  write register (hex)\n"
           "  scan               I2C bus scan\n"
           "  key <ms>           hold GPIO16 high <ms> (emulate S2 press on U3 KEY)\n"
           "  pwroff             key 4000 (soft power-off; U3 threshold ~3 s)\n"
           "  autokey <s> <ms>   after <s> seconds (unplug USB meanwhile) beep 2x then key <ms>\n"
           "  log | log clr      power-loss-safe event log (NVS)\n"
           "  help | ?\n\n");
}

static bool parse_long(const char *s, int base, long lo, long hi, long *out)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *end = NULL;
    const long v = strtol(s, &end, base);
    if (*end != '\0' || v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

static void key_press(long ms)
{
    ESP_LOGI(TAG, "GPIO16 high for %ld ms (U3 KEY pulled low)", ms);
    evlog_add(EV_KEY, (uint8_t)((ms / 100) > 255 ? 255 : (ms / 100)));
    gpio_set_level(PIN_KEY_EMU, 1);
    vTaskDelay(pdMS_TO_TICKS((uint32_t)ms));
    gpio_set_level(PIN_KEY_EMU, 0);
    ESP_LOGI(TAG, "GPIO16 released");
}

static bool parse_onoff(int argc, char **argv, bool *on)
{
    if (argc < 2) {
        return false;
    }
    if (strcmp(argv[1], "on") == 0) {
        *on = true;
        return true;
    }
    if (strcmp(argv[1], "off") == 0) {
        *on = false;
        return true;
    }
    return false;
}

static void handle_cmd(char *line)
{
    char *argv[4];
    int argc = 0;
    for (char *tok = strtok(line, " \t"); tok != NULL && argc < 4; tok = strtok(NULL, " \t")) {
        for (char *c = tok; *c != '\0'; c++) {
            *c = (char)tolower((unsigned char)*c);
        }
        argv[argc++] = tok;
    }
    if (argc == 0) {
        return;
    }
    const char *cmd = argv[0];
    long val;
    bool on;

    if (strcmp(cmd, "f") == 0) {
        if (argc < 2 || !parse_long(argv[1], 10, 50, 16000, &val)) {
            ESP_LOGW(TAG, "usage: f <50..16000>");
            return;
        }
        s_freq_hz = (float)val;
        play_mode(MODE_TONE);
        ESP_LOGI(TAG, "tone %ld Hz", val);
    } else if (strcmp(cmd, "v") == 0) {
        if (argc < 2 || !parse_long(argv[1], 10, 0, 100, &val)) {
            ESP_LOGW(TAG, "usage: v <0..100>");
            return;
        }
        s_volume = (float)val / 100.0f;
        ESP_LOGI(TAG, "volume %ld%%", val);
    } else if (strcmp(cmd, "s") == 0) {
        play_mode(MODE_SWEEP);
    } else if (strcmp(cmd, "b") == 0) {
        play_mode(MODE_BEEP);
        ESP_LOGI(TAG, "beep 2700 Hz");
    } else if (strcmp(cmd, "a") == 0) {
        play_mode(MODE_SIREN);
        ESP_LOGI(TAG, "siren 1200->3200 Hz");
    } else if (strcmp(cmd, "d") == 0) {
        play_mode(MODE_DUAL);
        ESP_LOGI(TAG, "dual 2700/1800 Hz");
    } else if (strcmp(cmd, "t") == 0) {
        play_mode(MODE_TONE);
        ESP_LOGI(TAG, "tone %.0f Hz", s_freq_hz);
    } else if (strcmp(cmd, "w") == 0) {
        s_square = !s_square;
        ESP_LOGI(TAG, "wave %s", s_square ? "square" : "sine");
    } else if (strcmp(cmd, "x") == 0) {
        audio_power_off();
        ESP_LOGI(TAG, "stopped: amp OFF, boost OFF");
    } else if (strcmp(cmd, "mute") == 0) {
        s_playing = false;
        ESP_LOGI(TAG, "samples stopped (amp %s, boost %s)", s_amp_on ? "ON" : "OFF", s_boost_on ? "ON" : "OFF");
    } else if (strcmp(cmd, "amp") == 0) {
        if (!parse_onoff(argc, argv, &on)) {
            ESP_LOGW(TAG, "usage: amp on|off");
            return;
        }
        amp_sd_set(on);
        ESP_LOGI(TAG, "SD_MODE %s", on ? "HIGH" : "LOW");
    } else if (strcmp(cmd, "boost") == 0) {
        if (!parse_onoff(argc, argv, &on)) {
            ESP_LOGW(TAG, "usage: boost on|off");
            return;
        }
        boost_set(on);
        ESP_LOGI(TAG, "HFP6291_EN %s", on ? "HIGH" : "LOW");
    } else if (strcmp(cmd, "pw") == 0) {
        print_power();
    } else if (strcmp(cmd, "mon") == 0) {
        if (argc >= 2 && strcmp(argv[1], "off") == 0) {
            s_mon_ms = 0U;
        } else if (argc >= 2 && parse_long(argv[1], 10, 100, 60000, &val)) {
            s_mon_ms = (uint32_t)val;
        } else {
            ESP_LOGW(TAG, "usage: mon <100..60000>|off");
            return;
        }
        ESP_LOGI(TAG, "monitor %s", s_mon_ms != 0U ? "on" : "off");
    } else if (strcmp(cmd, "chg") == 0) {
        if (argc == 1) {
            chg_dump();
            return;
        }
        long reg;
        if (argc == 4 && strcmp(argv[1], "w") == 0 && parse_long(argv[2], 16, 0, CHG_REG_COUNT - 1, &reg) &&
            parse_long(argv[3], 16, 0, 0xFF, &val)) {
            if (!s_chg_ok) {
                ESP_LOGW(TAG, "charger not present");
                return;
            }
            const esp_err_t err = chg_write((uint8_t)reg, (uint8_t)val);
            uint8_t rb = 0;
            const esp_err_t rerr = chg_read((uint8_t)reg, &rb);
            ESP_LOGI(TAG, "REG%02lX <- %02lX: %s, readback %02X (%s)", reg, val, esp_err_to_name(err), rb,
                     esp_err_to_name(rerr));
            return;
        }
        ESP_LOGW(TAG, "usage: chg | chg w <reg hex> <val hex>");
    } else if (strcmp(cmd, "scan") == 0) {
        i2c_scan();
    } else if (strcmp(cmd, "key") == 0) {
        if (argc < 2 || !parse_long(argv[1], 10, 10, KEY_MAX_MS, &val)) {
            ESP_LOGW(TAG, "usage: key <10..%ld ms>", KEY_MAX_MS);
            return;
        }
        key_press(val);
    } else if (strcmp(cmd, "autokey") == 0) {
        long delay_s;
        if (argc < 3 || !parse_long(argv[1], 10, 1, 120, &delay_s) || !parse_long(argv[2], 10, 10, KEY_MAX_MS, &val)) {
            ESP_LOGW(TAG, "usage: autokey <1..120 s> <10..%ld ms>", KEY_MAX_MS);
            return;
        }
        ESP_LOGI(TAG, "key %ld ms in %ld s", val, delay_s);
        vTaskDelay(pdMS_TO_TICKS((uint32_t)delay_s * 1000U));
        beep(2, 100);
        key_press(val);
    } else if (strcmp(cmd, "log") == 0) {
        if (argc >= 2 && strcmp(argv[1], "clr") == 0) {
            memset(&s_evlog, 0, sizeof(s_evlog));
            evlog_save();
            ESP_LOGI(TAG, "event log cleared");
        } else {
            evlog_dump();
        }
    } else if (strcmp(cmd, "pwroff") == 0) {
        key_press(4000);
    } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0 || strcmp(cmd, "h") == 0) {
        print_help();
    } else {
        ESP_LOGW(TAG, "unknown '%s', type help", cmd);
    }
}

static void console_task(void *arg)
{
    (void)arg;
    char line[48];
    size_t len = 0U;
    uint8_t ch;
    for (;;) {
        if (uart_read_bytes(CONSOLE_UART, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (ch == '\n' && len == 0U) {
                continue; /* CRLF 的 LF 部分 */
            }
            uart_write_bytes(CONSOLE_UART, "\r\n", 2);
            line[len] = '\0';
            handle_cmd(line);
            len = 0U;
        } else if (ch == 0x08U || ch == 0x7FU) {
            if (len > 0U) {
                len--;
                uart_write_bytes(CONSOLE_UART, "\b \b", 3);
            }
        } else if (ch >= 0x20U && ch < 0x7FU) {
            if (len < sizeof(line) - 1U) {
                line[len++] = (char)ch;
                uart_write_bytes(CONSOLE_UART, &ch, 1); /* 回显 */
            }
        }
    }
}

void app_main(void)
{
    /* 先把功放、升压、按键模拟置为安全态，再初始化其他外设 */
    const gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << PIN_AMP_SD) | (1ULL << PIN_BOOST_EN) | (1ULL << PIN_KEY_EMU),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&out_cfg));
    amp_sd_set(false);
    boost_set(false);
    gpio_set_level(PIN_KEY_EMU, 0);

    /* GPIO34/35 仅输入且无内部上拉，板上 10k 上拉 */
    const gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << PIN_USB_NPG) | (1ULL << PIN_CHG_STAT),
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&in_cfg));

    ESP_ERROR_CHECK(uart_driver_install(CONSOLE_UART, 256, 0, 0, NULL, 0));
    adc_init();
    evlog_init();
    i2c_init();
    i2s_init();

    xTaskCreate(audio_task, "audio", 4096, NULL, 10, NULL);
    xTaskCreate(watch_task, "watch", 3072, NULL, 4, NULL);
    xTaskCreate(console_task, "console", 4096, NULL, 5, NULL);

    evlog_add(EV_BOOT, (uint8_t)esp_reset_reason());
    ESP_LOGI(TAG, "E0 ready boot #%" PRIu32 " (amp OFF, boost OFF). type help", s_boot_no);
    print_power();
    chg_dump();
    beep(2, 100); /* 开机提示：两短声 */
}
