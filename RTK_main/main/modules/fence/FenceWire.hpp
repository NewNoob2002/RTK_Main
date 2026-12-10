// Nav 旧围栏格式与内部持久化记录之间的转换。
// 无共享状态，调用方独占缓冲，非 ISR。
#pragma once

#include "modules/fence/FenceStore.hpp"

namespace app::fence {

enum class NavSetCode : uint8_t {
    kInvalid = 0,
    kStart = 1,
    kPoint = 2,
    kFinish = 3,
    kPatch = 4,
    kDelete = 5
};
inline constexpr size_t kNavSetCodeOffset = 17U;
// 0x62 SET 载荷（48 B）的设置字段偏移，与持久化记录头不同。
namespace navset {
inline constexpr size_t kBytes = 48U;
inline constexpr size_t kEnabled = 16U;
inline constexpr size_t kWarn = 18U;
inline constexpr size_t kLed = 19U;
inline constexpr size_t kBeep = 20U;
inline constexpr size_t kMotor = 21U;
} // namespace navset

/** @brief 编码 Nav 列表。 @param slots: 槽快照。 @param out: 线载荷缓冲。 @retval 编码后的长度。 */
[[nodiscard]] size_t navList(std::span<const Slot> slots, std::span<uint8_t> out) noexcept;
/** @brief 编码详情，附上不计入点数的闭合点。 @param record: 已校验的持久化记录。 @param out: 可与源重叠的目标。 @retval 编码后的长度。 */
[[nodiscard]] size_t navDetail(std::span<const uint8_t> record, std::span<uint8_t> out) noexcept;
/** @brief 读取 Nav 请求中的名称。 @param payload: 请求。 @param name: 规范化后的定宽名称。 @retval 格式正确时为真。 */
[[nodiscard]] bool navName(std::span<const uint8_t> payload,
                           std::array<char, kNameBytes> &name) noexcept;
/** @brief 检查 0x62 载荷长度、操作码和设置字段。 @param payload: 请求。 @retval 有效操作码或 kInvalid。 */
[[nodiscard]] NavSetCode navSetCode(std::span<const uint8_t> payload) noexcept;
/** @brief 读取已校验的 0x62 设置开关。 @param payload: 码 1 或 4 请求。 @retval LED、振动、蜂鸣位掩码。 */
[[nodiscard]] uint8_t navOutputs(std::span<const uint8_t> payload) noexcept;
/** @brief 裁去旧 App 的闭合点或填充字节。 @param payload: 导入帧。 @retval 用于持久化的载荷。 */
[[nodiscard]] std::span<const uint8_t> navImport(std::span<const uint8_t> payload) noexcept;
/** @brief 按整条记录探测度分并原地转为十进制度。 @param record: 已裁切的独占导入记录，失败时丢弃。 @retval 记录的坐标有效时为真。 */
[[nodiscard]] bool normalizeNavCoordinates(std::span<uint8_t> record) noexcept;
/** @brief 组装线格式中一个 double 坐标。 @param out: 8 字节。 @param value: 坐标。 */
void writeCoordinate(std::span<uint8_t, 8> out, double value) noexcept;

} // namespace app::fence
