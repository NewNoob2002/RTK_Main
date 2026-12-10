// UART0 控制台，沿用 E0 的 CR/LF、回显和退格处理。
// 仅控制任务访问 UART 和行缓冲。
#include "Console.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "driver/uart.h"
#include "esp_log.h"

#define CONSOLE_UART UART_NUM_0
#define LINE_SIZE    64U

static bool s_ready;
static char s_line[LINE_SIZE];
static size_t s_length;
static bool s_overflow;

void console_init(void)
{
    const esp_err_t rate = uart_set_baudrate(CONSOLE_UART, 115200U);
    if (rate != ESP_OK) {
        ESP_LOGE("console", "UART baud: %s", esp_err_to_name(rate));
        return;
    }
    const esp_err_t driver = uart_driver_install(CONSOLE_UART, 1024, 0, 0, NULL, 0);
    if (driver != ESP_OK) {
        ESP_LOGE("console", "UART RX: %s", esp_err_to_name(driver));
        return;
    }
    s_ready = true;
}

void console_poll(console_command_fn command)
{
    if (!s_ready) {
        return;
    }
    uint8_t bytes[32];
    const int count = uart_read_bytes(CONSOLE_UART, bytes, sizeof(bytes), 0);
    if (count < 0) {
        ESP_LOGW("console", "UART read failed");
        return;
    }
    for (int i = 0; i < count; ++i) {
        const uint8_t byte = bytes[i];
        if (byte == '\r' || byte == '\n') {
            if (s_overflow) {
                printf("\nCommand too long\n");
            } else if (s_length != 0U) {
                printf("\n");
                s_line[s_length] = '\0';
                command(s_line);
            }
            s_length = 0;
            s_overflow = false;
        } else if (!s_overflow && (byte == '\b' || byte == 127U)) {
            if (s_length > 0U) {
                --s_length;
                printf("\b \b");
            }
        } else if (!s_overflow && byte >= 32U && byte <= 126U) {
            if (s_length + 1U == sizeof(s_line)) {
                s_overflow = true;
            } else {
                s_line[s_length++] = (char)byte;
                putchar((int)byte);
            }
        }
    }
    if (count > 0) {
        fflush(stdout);
    }
}
