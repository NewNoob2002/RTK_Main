// ADR-0022 旧配置的一次性启动迁移。
// 仅启动任务调用，可阻塞，非 ISR。
#pragma once

#include "NvsStore.h"

namespace app::store {

/**
 * @brief 在两个 NVS 实例就绪后迁移第一阶段字段。
 * @param withScratch: 已确认源长度后借用启动缓冲的提供者。
 * @note 在读取用户配置和启动运行期任务前调用；失败仅记录日志，下次启动重试。
 */
void migrateLegacyEeprom(nvs_store_boot_scratch_fn withScratch) noexcept;

/** cfg 布局版本检查结果，供后续消费者在降级场景避免破坏性擦除。 */
enum class LayoutStatus : uint8_t { kCompatible, kNewer };

/** @brief 迁移 cfg 布局并处理不可解析的 v2 记录。
 * @param withScratch: 可空的启动临时缓冲提供者，用于在 3.5 KiB main 栈外承载迁移缓冲。
 * @retval kCompatible 布局不高于当前版本；kNewer 检测到未来版本，启动过程禁止改写未知记录。
 * @note 在 EEPROM 迁移之后及读取模块配置之前调用，可阻塞，非 ISR。 */
LayoutStatus migrateCfgLayout(nvs_store_boot_scratch_fn withScratch = nullptr) noexcept;

} // namespace app::store
