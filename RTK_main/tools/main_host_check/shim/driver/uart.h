// GNSS 主机测试使用的 UART 子集，替身实现在 GnssResetCheck.cpp。
#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

using uart_port_t = int;
inline constexpr int UART_DATA_8_BITS = 8;
inline constexpr int UART_PARITY_DISABLE = 0;
inline constexpr int UART_STOP_BITS_1 = 1;
inline constexpr int UART_HW_FLOWCTRL_DISABLE = 0;
inline constexpr int UART_SCLK_DEFAULT = 0;
inline constexpr int UART_PIN_NO_CHANGE = -1;

enum uart_event_type_t { UART_FIFO_OVF, UART_BUFFER_FULL, UART_EVENT_MAX };

struct uart_event_t {
    uart_event_type_t type;
    size_t size;
    bool timeout_flag;
};

struct uart_config_t {
    int baud_rate;
    int data_bits;
    int parity;
    int stop_bits;
    int flow_ctrl;
    unsigned rx_flow_ctrl_thresh;
    unsigned rx_glitch_filt_thresh;
    int source_clk;
    unsigned flags;
};

inline esp_err_t uart_driver_install(uart_port_t, int, int, int, void *, int)
{
    return ESP_OK;
}
inline esp_err_t uart_driver_delete(uart_port_t)
{
    return ESP_OK;
}
inline esp_err_t uart_set_pin(uart_port_t, int, int, int, int)
{
    return ESP_OK;
}
inline esp_err_t uart_wait_tx_done(uart_port_t, TickType_t)
{
    return ESP_OK;
}

esp_err_t uart_param_config(uart_port_t, const uart_config_t *);
esp_err_t uart_set_baudrate(uart_port_t, uint32_t);
esp_err_t uart_flush_input(uart_port_t);
int uart_write_bytes(uart_port_t, const void *, size_t);
int uart_read_bytes(uart_port_t, void *, size_t, TickType_t);

/** @brief 模拟 RX 缓冲占用。 @param size: 占用输出。 @retval ESP_OK 查询成功。 */
inline esp_err_t uart_get_buffered_data_len(uart_port_t, size_t *size)
{
    *size = 0U;
    return ESP_OK;
}

/** @brief 模拟联网模块使用的发送波特率。 @param baud: 波特率。 @retval ESP_OK。 */
inline esp_err_t uart_get_baudrate(uart_port_t, uint32_t *baud)
{
    *baud = 460800U;
    return ESP_OK;
}

/** @brief 模拟发送完整数据块。 @param size: 数据长度。 @retval 发送长度。 */
inline int uart_tx_chars(uart_port_t, const char *, uint32_t size)
{
    return static_cast<int>(size);
}
