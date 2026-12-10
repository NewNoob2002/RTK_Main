// UART0 控制台，沿用 E0 的 CR/LF、回显和退格处理，同时复用 DBG1 帧解析。
// 仅控制任务访问 UART、行缓冲与分帧器。
#include "Console.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define CONSOLE_UART UART_NUM_0
#define LINE_SIZE    64U

static bool s_ready;
static char s_line[LINE_SIZE];
static size_t s_length;
static bool s_overflow;
static dbg1_parser_t s_dbg1_parser;

typedef struct {
    console_command_fn command;
    console_dbg1_fn on_dbg1;
    bool echoed;
} poll_ctx_t;

static void handle_console_byte(uint8_t byte, void *raw_ctx)
{
    poll_ctx_t *ctx = (poll_ctx_t *)raw_ctx;
    if (byte == '\r' || byte == '\n') {
        if (s_overflow) {
            printf("\nCommand too long\n");
            ctx->echoed = true;
        } else if (s_length != 0U) {
            printf("\n");
            s_line[s_length] = '\0';
            if (ctx->command != NULL) {
                ctx->command(s_line);
            }
            ctx->echoed = true;
        }
        s_length = 0U;
        s_overflow = false;
    } else if (!s_overflow && (byte == '\b' || byte == 127U)) {
        if (s_length > 0U) {
            --s_length;
            printf("\b \b");
            ctx->echoed = true;
        }
    } else if (!s_overflow && byte >= 32U && byte <= 126U) {
        if (s_length + 1U == sizeof(s_line)) {
            s_overflow = true;
        } else {
            s_line[s_length++] = (char)byte;
            putchar((int)byte);
            ctx->echoed = true;
        }
    }
}

static void handle_dbg1_frame(const dbg1_frame_t *frame, void *raw_ctx)
{
    poll_ctx_t *ctx = (poll_ctx_t *)raw_ctx;
    if (ctx->on_dbg1 != NULL) {
        ctx->on_dbg1(frame);
    }
}

void console_init(void)
{
    dbg1_parser_init(&s_dbg1_parser);
    const esp_err_t rate = uart_set_baudrate(CONSOLE_UART, 115200U);
    if (rate != ESP_OK) {
        ESP_LOGE("console", "UART baud: %s", esp_err_to_name(rate));
        return;
    }
    const esp_err_t driver = uart_driver_install(CONSOLE_UART, 1024, 512, 0, NULL, 0);
    if (driver != ESP_OK) {
        ESP_LOGE("console", "UART RX: %s", esp_err_to_name(driver));
        return;
    }
    s_ready = true;
}

void console_poll(console_command_fn command, console_dbg1_fn on_dbg1)
{
    if (!s_ready) {
        return;
    }
    uint8_t bytes[64];
    poll_ctx_t ctx = {.command = command, .on_dbg1 = on_dbg1, .echoed = false};
    for (unsigned rounds = 0U; rounds < 8U; ++rounds) {
        const int count = uart_read_bytes(CONSOLE_UART, bytes, sizeof(bytes), 0);
        if (count < 0) {
            ESP_LOGW("console", "UART read failed");
            return;
        }
        if (count == 0) {
            break;
        }
        dbg1_parser_feed(&s_dbg1_parser, bytes, (size_t)count, handle_dbg1_frame,
                         handle_console_byte, &ctx);
        if ((size_t)count < sizeof(bytes)) {
            break;
        }
    }
    if (ctx.echoed) {
        fflush(stdout);
    }
}

void console_write_raw(const uint8_t *data, size_t len)
{
    if (!s_ready || data == NULL || len == 0U) {
        return;
    }
    fflush(stdout);
    (void)uart_write_bytes(CONSOLE_UART, (const char *)data, len);
}

void console_flush_tx(uint32_t timeout_ms)
{
    if (!s_ready) {
        return;
    }
    fflush(stdout);
    (void)uart_wait_tx_done(CONSOLE_UART, pdMS_TO_TICKS(timeout_ms));
}
