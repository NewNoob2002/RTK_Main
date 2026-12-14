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

/** @brief 检查 cfg 布局，首次启动写入当前版本，过旧版本清理用户域但保留围栏。
 * @retval kCompatible 可继续启动，读写失败时记录告警并留待下次重试。
 * @retval kNewer 检测到未来版本，启动过程禁止改写未知记录。
 * @note 在 EEPROM 迁移之后及读取模块配置之前调用，可阻塞，非 ISR。 */
LayoutStatus migrateCfgLayout() noexcept;

} // namespace app::store
