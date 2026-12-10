// ExternalSpeak 板级电源和 SGM41513 配置。
// 启动后由控制任务独占；ADC/I2C/GPIO 调用只在任务上下文执行。
#include "Power.h"

#include <stdio.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PIN_I2C_SDA  GPIO_NUM_32
#define PIN_I2C_SCL  GPIO_NUM_33
#define PIN_USB_NPG  GPIO_NUM_34
#define PIN_CHG_STAT GPIO_NUM_35
#define PIN_KEY_EMU  GPIO_NUM_16
#define ADC_CH_ONOFF ADC_CHANNEL_0
#define ADC_CH_BAT   ADC_CHANNEL_3

#define CHARGER_ADDR   0x1AU
#define I2C_TIMEOUT_MS 20
#define KEY_HOLD_MS    4000U

static const char *const s_tag = "power";
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_calibration;
static bool s_on_adc_ready;
static bool s_battery_adc_ready;
static bool s_status_pins_ready;
static bool s_key_ready;
static i2c_master_dev_handle_t s_charger;

/**
 * @brief 检查 SDK 返回值并输出失败原因
 * @param err: SDK 返回值
 * @param operation: 失败操作名称
 * @retval true 操作成功
 * @retval false 操作失败
 */
static bool checked(esp_err_t err, const char *operation)
{
    if (err != ESP_OK) {
        ESP_LOGW(s_tag, "%s: %s", operation, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/**
 * @brief 创建 ADC1 采样单元并独立配置两个通道
 */
static void init_adc(void)
{
    const adc_oneshot_unit_init_cfg_t unit_cfg = {.unit_id = ADC_UNIT_1};
    if (!checked(adc_oneshot_new_unit(&unit_cfg, &s_adc), "ADC1 init")) {
        return;
    }
    const adc_oneshot_chan_cfg_t channel_cfg = {.atten = ADC_ATTEN_DB_12,
                                                .bitwidth = ADC_BITWIDTH_12};
    s_on_adc_ready =
        checked(adc_oneshot_config_channel(s_adc, ADC_CH_ONOFF, &channel_cfg), "ON_OFF ADC");
    s_battery_adc_ready =
        checked(adc_oneshot_config_channel(s_adc, ADC_CH_BAT, &channel_cfg), "BAT ADC");
    const adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    if (!checked(adc_cali_create_scheme_line_fitting(&cali_cfg, &s_calibration),
                 "ADC calibration")) {
        s_calibration = NULL;
    }
}

/**
 * @brief 平均 8 次 ADC 采样并还原分压前电压
 * @param channel: 已配置的 ADC1 通道
 * @param scale_x1000: 分压倍率乘以 1000
 * @retval 电压 mV，-1 表示读取失败
 */
static int read_mv(adc_channel_t channel, int scale_x1000)
{
    int sum = 0;
    for (int i = 0; i < 8; ++i) {
        int raw = 0;
        if (!checked(adc_oneshot_read(s_adc, channel, &raw), "ADC read")) {
            return -1;
        }
        sum += raw;
    }
    const int raw = sum / 8;
    // 保留 E0 的近似换算供无 eFuse 校准的板使用。
    int mv = raw * 3100 / 4095;
    if (s_calibration != NULL &&
        !checked(adc_cali_raw_to_voltage(s_calibration, raw, &mv), "ADC raw to voltage")) {
        return -1;
    }
    return mv * scale_x1000 / 1000;
}

/**
 * @brief 由单节锂电池带载电压估算电量
 * @param mv: 分压前电池电压，单位 mV
 * @retval 0～100 的估算百分比，0xFF 表示无有效读数
 */
static uint8_t battery_pct(int mv)
{
    // 沿用 P2 PowerLogic 的电压点；充电电压会抬高估算值。
    static const int voltage_mv[] = {3340, 3440, 3540, 3600, 3630, 3670,
                                     3750, 3860, 3940, 4050, 4150};
    if (mv <= 0 || mv > 4500) {
        return POWER_BATTERY_UNKNOWN;
    }
    if (mv <= voltage_mv[0]) {
        return 0U;
    }
    for (size_t i = 1; i < sizeof(voltage_mv) / sizeof(voltage_mv[0]); ++i) {
        if (mv < voltage_mv[i]) {
            const int low = voltage_mv[i - 1U];
            return (uint8_t)((i - 1U) * 10U + (mv - low) * 10 / (voltage_mv[i] - low));
        }
    }
    return 100U;
}

/**
 * @brief 读取一个充电器寄存器
 * @param reg: SGM41513 寄存器地址
 * @param value: 读数输出
 * @retval true 读成功
 * @retval false I2C 失败
 */
static bool read_reg(uint8_t reg, uint8_t *value)
{
    return checked(i2c_master_transmit_receive(s_charger, &reg, 1, value, 1, I2C_TIMEOUT_MS),
                   "charger read");
}

/**
 * @brief 只改写指定寄存器字段并回读核对
 * @param reg: SGM41513 寄存器地址
 * @param mask: 已确认可修改的位
 * @param value: 目标字段在寄存器中的编码
 */
static void configure_reg(uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t original = 0;
    if (!read_reg(reg, &original)) {
        ESP_LOGW(s_tag, "REG%02X configuration unavailable", (unsigned)reg);
        return;
    }
    const uint8_t bytes[] = {reg, (uint8_t)((original & ~mask) | (value & mask))};
    if (bytes[1] != original &&
        !checked(i2c_master_transmit(s_charger, bytes, sizeof(bytes), I2C_TIMEOUT_MS),
                 "charger write")) {
        ESP_LOGW(s_tag, "REG%02X configuration failed", (unsigned)reg);
        return;
    }
    uint8_t readback = 0;
    if (!read_reg(reg, &readback) || (readback & mask) != (value & mask)) {
        ESP_LOGW(s_tag, "REG%02X verification failed", (unsigned)reg);
        return;
    }
    ESP_LOGI(s_tag, "REG%02X=0x%02X", (unsigned)reg, (unsigned)readback);
}

/**
 * @brief 探测充电器并应用已确认的字段
 */
static void init_charger(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false, // R266/R267 外部 4.7 kΩ 上拉
    };
    i2c_master_bus_handle_t bus = NULL;
    if (!checked(i2c_new_master_bus(&bus_cfg, &bus), "charger bus")) {
        return;
    }
    const i2c_device_config_t device_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CHARGER_ADDR,
        .scl_speed_hz = 100000,
    };
    if (!checked(i2c_master_probe(bus, CHARGER_ADDR, I2C_TIMEOUT_MS), "SGM41513 probe") ||
        !checked(i2c_master_bus_add_device(bus, &device_cfg, &s_charger), "charger device")) {
        checked(i2c_del_master_bus(bus), "delete charger bus");
        return;
    }
    // SGM41513 数据手册表 15：REG05[5:4] = 00 关闭 I2C 看门狗。
    configure_reg(0x05U, 0x30U, 0U);
    // P2 Charger.cpp 仅写 ICHG 和 IPRECHG/ITERM；保留其余板级字段（未选型：UNKNOWN）。
    configure_reg(0x02U, 0x3FU, 0x34U);
    configure_reg(0x03U, 0xFFU, 0xAAU);
}

void power_init(void)
{
    const gpio_config_t inputs = {.pin_bit_mask = (1ULL << PIN_USB_NPG) | (1ULL << PIN_CHG_STAT),
                                  .mode = GPIO_MODE_INPUT};
    s_status_pins_ready = checked(gpio_config(&inputs), "nPG/STAT GPIO");
    const gpio_config_t key = {.pin_bit_mask = 1ULL << PIN_KEY_EMU, .mode = GPIO_MODE_OUTPUT};
    s_key_ready = checked(gpio_set_level(PIN_KEY_EMU, 0), "KEY_EMU low") &&
                  checked(gpio_config(&key), "KEY_EMU GPIO");
    init_adc();
    init_charger();
}

int power_on_mv(void)
{
    return s_on_adc_ready ? read_mv(ADC_CH_ONOFF, 1500) : -1;
}

power_status_t power_read(void)
{
    const int battery_mv = s_battery_adc_ready ? read_mv(ADC_CH_BAT, 2000) : -1;
    const power_status_t status = {
        .on_mv = power_on_mv(),
        .battery_mv = battery_mv,
        .battery_pct = battery_pct(battery_mv),
        .usb_present = s_status_pins_ready && gpio_get_level(PIN_USB_NPG) == 0,
        .charging = s_status_pins_ready && gpio_get_level(PIN_CHG_STAT) == 0,
    };
    return status;
}

void power_print(power_status_t status)
{
    printf("ON_OFF=%d mV BAT=%d mV pct=%u USB=%u charging=%u\n", status.on_mv, status.battery_mv,
           (unsigned)status.battery_pct, (unsigned)status.usb_present, (unsigned)status.charging);
}

void power_dump_charger(void)
{
    if (s_charger == NULL) {
        ESP_LOGW(s_tag, "charger unavailable");
        return;
    }
    for (uint8_t reg = 0; reg <= 0x0BU; ++reg) {
        uint8_t value = 0;
        if (!read_reg(reg, &value)) {
            ESP_LOGW(s_tag, "REG%02X unavailable", (unsigned)reg);
            return;
        }
        printf("REG%02X=0x%02X\n", (unsigned)reg, (unsigned)value);
    }
}

bool power_read_charger_regs(uint8_t start_reg, uint8_t length, uint8_t *out)
{
    if (s_charger == NULL || out == NULL || length == 0U ||
        (unsigned)start_reg + (unsigned)length > 0x0CU) {
        return false;
    }
    for (uint8_t i = 0U; i < length; ++i) {
        if (!read_reg((uint8_t)(start_reg + i), &out[i])) {
            return false;
        }
    }
    return true;
}

bool power_press_off(void)
{
    if (!s_key_ready || !checked(gpio_set_level(PIN_KEY_EMU, 1), "KEY_EMU high")) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(KEY_HOLD_MS) + 1U);
    return checked(gpio_set_level(PIN_KEY_EMU, 0), "KEY_EMU release");
}
