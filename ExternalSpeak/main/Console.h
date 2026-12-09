// UART0 调试控制台的行读取与回显。
// 仅控制任务调用；命令回调在控制任务内执行。
#pragma once

/**
 * @brief 命令分派函数类型
 * @param line: 以 NUL 结尾的命令，供本次调用读取
 */
typedef void (*console_command_fn)(const char *line);

/** @brief 安装 UART0 接收驱动并设为 115200 @note 控制任务调用一次 */
void console_init(void);

/**
 * @brief 读取有限数量的待处理字节并分派完整命令
 * @param command: 命令分派函数
 * @note 控制任务调用；UART RX 读取不等待
 */
void console_poll(console_command_fn command);
