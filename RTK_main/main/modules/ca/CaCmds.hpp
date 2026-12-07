// CA 诊断命令表。仅控制台任务执行，非 ISR。
#pragma once

#include "cli/Console.hpp"

namespace app::ca {

/** @brief 获得 CA 顶层命令表。 @retval 静态命令表。 */
[[nodiscard]] std::span<const cli::Cmd> commands() noexcept;
/** @brief 获得当前控制台档位支持的动词。 @retval 静态动词表。 */
[[nodiscard]] std::span<const cli::Verb> verbs() noexcept;

} // namespace app::ca
