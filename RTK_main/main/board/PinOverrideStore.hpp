#pragma once

#include "board/PinOverride.hpp"

namespace app::board::pins {

/** @brief 读取并校验两个 NVS 副本，优先采用已提交的主副本。 @return 已保存状态。 @note 仅启动任务或 kLink。 */
[[nodiscard]] Record load() noexcept;
/** @brief 读取记录并按当前目标板型重新校验。 @param defaults: 板型默认配置，未知为 nullptr。 @param[out] effective: 可选的合成配置输出。 @return 显示及启动共用的状态。 @note 非 ISR，可阻塞。 */
[[nodiscard]] Record validated(const Profile *defaults, Profile *effective = nullptr) noexcept;
/** @brief 校验当前板型并提交一组新覆盖。 @param defaults: 板型默认配置。 @param items: 完整覆盖集合。 @param confirm: 已确认绑带脚。 @return 校验或存储结果。 @note 仅 kLink，调用方持有存储写入许可。 */
[[nodiscard]] Status set(const Profile *defaults, Items items, bool confirm) noexcept;
/** @brief 备份和主副本均写后回读，保证复位时仍有可读取的完整记录。 @param record: 要保存的记录。 @return 两份均已验证时为 true。 @note 仅启动任务或 kLink。 */
[[nodiscard]] bool save(const Record &record) noexcept;
/** @brief 读取运行期芯片资源约束。 @return 封装、PSRAM 与控制台引脚。 @note 非 ISR。 */
[[nodiscard]] resource::Limits runtimeLimits() noexcept;

} // namespace app::board::pins
