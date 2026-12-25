#pragma once

#include "board/PinOverrideStore.hpp"
#include "modules/storage/StoreWriteGate.hpp"

namespace app::store {

/** @brief 共用的出厂引脚写入入口。 @param defaults: 本次启动的板型默认值。 @param items: 完整覆盖集合。 @param confirm: 已确认绑带脚。 @return 校验或提交结果。 @note 仅 kLink。 */
[[nodiscard]] inline board::pins::Status setPins(const board::Profile *defaults,
                                                 board::pins::Items items, bool confirm) noexcept
{
    const WriteGuard guard{};
    return guard.active() ? board::pins::set(defaults, items, confirm)
                          : board::pins::Status{board::pins::Error::kBusy};
}

/** @brief 打包控制台应答的三个字段。 @param status: 校验或提交结果。 @return 执行器应答值。 */
[[nodiscard]] constexpr int32_t packPinStatus(board::pins::Status status) noexcept
{
    return static_cast<int32_t>(status.error) | (int32_t{status.function} << 8U) |
           ((status.gpio + 1) << 16U);
}

/** @brief 解包控制台应答。 @param detail: 执行器应答值。 @return 校验或提交结果。 */
[[nodiscard]] constexpr board::pins::Status unpackPinStatus(int32_t detail) noexcept
{
    const auto function = static_cast<uint8_t>((detail >> 8U) & UINT8_MAX); // 掩码限制为一字节。
    return {static_cast<board::pins::Error>(detail & UINT8_MAX), function, (detail >> 16U) - 1};
}

} // namespace app::store
