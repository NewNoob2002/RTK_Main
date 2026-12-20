// 控制台非冻结命令执行入口（ADR-0031）：供 Wi-Fi 维护终端等二级执行任务复用命令表与串行互斥锁。
#pragma once

#include <string_view>

namespace cli {

/** 在命令互斥锁内、handler 前后执行的轻量钩子（用于绑定与复位单次执行权限上下文）。 */
using ExecHook = void (*)(void *ctx) noexcept;

/**
 * @brief 在控制台静态命令互斥锁内执行一行命令
 * @param line: 命令行文本，不要求 NUL 结尾
 * @param[out] cmdRet: 命令 handler 返回码；空白行写 0，未知命令写 kCmdFail
 * @param beforeHandler: 可选前置钩子，在获取命令互斥锁之后、调用 handler 之前执行
 * @param afterHandler: 可选后置钩子，在 handler 及回执完成之后、释放命令互斥锁之前执行
 * @param hookCtx: 传给前置/后置钩子的上下文指针
 * @retval true 命令已分发（含空白行与未知命令）
 * @retval false 命令行超长或参数分词失败
 * @note 绕过非并发安全的 esp_console_run，不分配堆；与 UART0 REPL 共享命令互斥锁严格串行。
 */
[[nodiscard]] bool execLine(std::string_view line, int &cmdRet, ExecHook beforeHandler = nullptr,
                            ExecHook afterHandler = nullptr, void *hookCtx = nullptr) noexcept;

} // namespace cli
