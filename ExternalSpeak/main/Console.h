// UART0 调试控制台与 DBG1 二进制协议复用通道。
// 仅控制任务访问 UART 和缓冲。
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "Dbg1Proto.h"

typedef void (*console_command_fn)(const char *line);
typedef void (*console_dbg1_fn)(const dbg1_frame_t *frame);

/** @brief 初始化 UART0 控制台与 DBG1 分帧器 */
void console_init(void);

/**
 * @brief 非阻塞轮询 UART0，分发文本命令与 DBG1 二进制请求帧
 * @param command: 完整文本命令行回调
 * @param on_dbg1: 完整合法 DBG1 帧回调（可为 NULL）
 */
void console_poll(console_command_fn command, console_dbg1_fn on_dbg1);

/** @brief 原子写入原始二进制帧到 UART0（用于 DBG1 响应与事件） */
void console_write_raw(const uint8_t *data, size_t len);

/** @brief 等待 UART0 TX 队列刷新完成 */
void console_flush_tx(uint32_t timeout_ms);
