// 电源感测、SGM41513 和 U3 关机控制。
// 启动后由控制任务独占；调用会访问板级外设。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define POWER_ON_THRESHOLD_MV 1500
#define POWER_BATTERY_UNKNOWN 0xFFU

typedef struct {
    int on_mv;
    int battery_mv;
    uint8_t battery_pct;
    bool usb_present;
    bool charging;
} power_status_t;

/**
 * @brief 初始化 KEY_EMU、ADC、充电状态引脚与充电器
 * @note 启动时调用一次；外设错误记录日志，ADC 失败按电压未知处理
 */
void power_init(void);

/**
 * @brief 采样 U3 OUT 电压
 * @retval 电压 mV，-1 表示采集失败
 * @note 控制任务调用
 */
int power_on_mv(void);

/**
 * @brief 读取电池、开机和充电状态
 * @retval 本次读数，电压失败为 -1，未知电量为 0xFF
 * @note 控制任务调用
 */
power_status_t power_read(void);

/**
 * @brief 打印电源测量值
 * @param status: 待读出的快照
 * @note 控制任务调用
 */
void power_print(power_status_t status);

/**
 * @brief 打印充电器 REG00～REG0B
 * @note 控制任务调用；I2C 失败时停止读取并记录日志
 */
void power_dump_charger(void);

/**
 * @brief 读取充电器连续寄存器（0x00～0x0B）
 * @param start_reg: 起始寄存器地址
 * @param length: 读取字节数（1..12）
 * @param out: 输出缓冲
 * @retval true 全部读取成功
 * @retval false 参数越界或 I2C 失败
 */
bool power_read_charger_regs(uint8_t start_reg, uint8_t length, uint8_t *out);

/**
 * @brief 拉高 KEY_EMU 至少 4 s，随后释放
 * @retval true KEY_EMU 已拉高并释放
 * @retval false GPIO 操作失败
 * @note 控制任务在功放和升压关断后调用
 */
bool power_press_off(void);
