// GNSS 驱动报文目录、稳定 ID 与 App 路由元数据。
// 线程安全：只读静态表，纯函数，ISR 安全。
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "gnss/Types.hpp"

namespace gnss {

enum class MsgClass : uint8_t { kNmea, kAsciiLog, kBinary, kRtcm };
inline constexpr uint32_t kSinkApp = 1U;
inline constexpr uint32_t kSinkLog = 2U;
inline constexpr uint32_t kSinkInternal = 4U;

struct MsgDesc {
    uint16_t id;
    std::string_view name;
    MsgClass cls;
    uint16_t defaultPeriodMs;
    std::span<const uint16_t> periodsMs;
    uint16_t maxFrame;
    OutputMsg appType;
    uint8_t sinks;
};

// 已分配 ID 不重用。1..7 保留旧输出命令的选择器；RTCM 用其线上报文号。
inline constexpr uint16_t kBestPosId = 8U;
inline constexpr uint16_t kGllId = 9U;
inline constexpr uint16_t kVtgId = 10U;
inline constexpr uint16_t kZdaId = 11U;
inline constexpr size_t kCatalogNonRtcmCount = kZdaId;

/** @brief 取得旧输出命令对应的稳定 ID。 @param msg: 旧命令选择器。 @retval 报文 ID；无效为 0。 @note 线程/ISR 安全。 */
[[nodiscard]] constexpr uint16_t outputMsgId(OutputMsg msg) noexcept
{
    const auto index = static_cast<uint16_t>(msg);
    return index < kOutputMsgCount ? static_cast<uint16_t>(index + 1U) : 0U;
}

/** @brief 按稳定 ID 查目录。 @param catalog: 型号目录。 @param id: 报文 ID。 @retval 目录项或 nullptr。 @note 线程/ISR 安全。 */
[[nodiscard]] constexpr const MsgDesc *findMsg(std::span<const MsgDesc> catalog,
                                               uint16_t id) noexcept
{
    for (const auto &desc : catalog) {
        if (desc.id == id) {
            return &desc;
        }
    }
    return nullptr;
}

/** @brief 取得 LG290P 预留目录。 @retval 仅描述未来型号的默认值和报文，不绑定驱动。 @note 线程/ISR 安全。 */
[[nodiscard]] std::span<const MsgDesc> lg290pCatalog() noexcept;

} // namespace gnss
