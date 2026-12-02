// Nav 旧围栏格式与内部持久化记录之间的转换。
// 无共享状态，调用方独占缓冲，非 ISR。
#pragma once

#include "modules/fence/FenceStore.hpp"

namespace app::fence {

/** @brief 编码 Nav 列表。 @param slots: 槽快照。 @param out: 线载荷缓冲。 @retval 编码后的长度。 */
[[nodiscard]] size_t navList(std::span<const Slot> slots, std::span<uint8_t> out) noexcept;
/** @brief 编码详情，附上不计入点数的闭合点。 @param record: 已校验的持久化记录。 @param out: 可与源重叠的目标。 @retval 编码后的长度。 */
[[nodiscard]] size_t navDetail(std::span<const uint8_t> record, std::span<uint8_t> out) noexcept;
/** @brief 读取 Nav 查询或删除请求中的名称。 @param payload: 请求。 @param deleting: 是否为 0x62。 @param name: 规范化后的定宽名称。 @retval 格式正确时为真。 */
[[nodiscard]] bool navName(std::span<const uint8_t> payload, bool deleting,
                           std::array<char, kNameBytes> &name) noexcept;
/** @brief 裁去旧 App 的闭合点或填充字节。 @param payload: 导入帧。 @retval 用于持久化的载荷。 */
[[nodiscard]] std::span<const uint8_t> navImport(std::span<const uint8_t> payload) noexcept;
/** @brief 组装线格式中一个 double 坐标。 @param out: 8 字节。 @param value: 坐标。 */
void writeCoordinate(std::span<uint8_t, 8> out, double value) noexcept;

} // namespace app::fence
