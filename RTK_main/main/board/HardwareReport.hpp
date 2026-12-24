// PN 与实际硬件的比对结果和统一组件状态（ADR-0032 §2、§5；ADR-0022 §2.7）。
// 只用于上报，不参与组件启停。纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <cstdint>

#include "board/BoardProfile.hpp"
#include "board/PartNumber.hpp"
#include "gnss/Types.hpp"

namespace app::board {

/** 组件统一状态；数值进入网页协议映射，只能追加。 */
enum class ComponentState : uint8_t {
    kNotBuilt,     // 未编入：固件没有对应驱动
    kNotInstalled, // 未安装
    kFault,        // 故障：应有但无应答
    kRunning,      // 正常；含用户主动关闭而未观测的情况
};

/** 实物观测；未上电或被用户关闭时为 kUnknown，不得据此报故障。 */
enum class Presence : uint8_t { kUnknown, kPresent, kAbsent };

/** PN 比对结论位；数值即手机 0x08 应答第 32 字节，不得改值。 */
enum class PnFlag : uint8_t {
    kEmpty = 1U << 0U,
    kMalformed = 1U << 1U,
    kProductMismatch = 1U << 2U,
    kGnssMismatch = 1U << 3U,
    kCellularMismatch = 1U << 4U,
    kDisplayMismatch = 1U << 5U,
    kUnsupported = 1U << 6U, // PN 含固件没有驱动或未定义的选配代码
    kReported = 1U << 7U,    // 恒为 1，供 App 区分不支持本字段的旧固件（旧固件恒回 0）
};

struct Observed {
    gnss::Model gnssModel = gnss::Model::kUnknown;
    Presence cellular = Presence::kUnknown;
    Presence oled = Presence::kUnknown;
};

/** 编译期组件编入开关，由调用方显式传入以保持 evaluate() 纯函数可测性（ADR-0032 §5）。 */
struct BuildOptions {
    bool cellular = true;
    bool oled = true;
};

struct HardwareReport {
    uint8_t flags = 0U; // PnFlag 按位或，恒含 kReported
    ComponentState cellular = ComponentState::kNotInstalled;
    ComponentState oled = ComponentState::kNotInstalled;
    ComponentState radio = ComponentState::kNotInstalled;
    ComponentState tilt = ComponentState::kNotInstalled;

    friend constexpr bool operator==(const HardwareReport &, const HardwareReport &) = default;
};

/**
 * @brief 判断比对结论是否包含指定位
 * @param report: 比对结果
 * @param flag: 结论位
 * @retval true 已置位
 * @retval false 未置位
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr bool hasFlag(const HardwareReport &report, PnFlag flag) noexcept
{
    // PnFlag 底层类型为 uint8_t，转换无损。
    return (report.flags & static_cast<uint8_t>(flag)) != 0U;
}

/**
 * @brief 判断 PN 是否需要告警（格式错误、与硬件不符或含无驱动选配）
 * @param report: 比对结果
 * @retval true 需要告警
 * @retval false PN 相符或为空（已出货 P2 可能未写 PN，不告警）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr bool needsWarning(const HardwareReport &report) noexcept
{
    constexpr auto kQuiet = static_cast<unsigned>(PnFlag::kEmpty) |   // 底层 uint8_t，提升无损
                            static_cast<unsigned>(PnFlag::kReported); // 同上
    return (report.flags & ~kQuiet) != 0U;
}

/**
 * @brief 取得组件状态的英文短名（控制台与网页协议共用）
 * @param state: 组件状态
 * @retval `not_built`、`not_installed`、`fault`、`running` 之一；越界值返回 `unknown`
 * @note 返回静态字符串，线程/ISR 安全。
 */
[[nodiscard]] const char *componentStateName(ComponentState state) noexcept;

/**
 * @brief 比对 PN 与板型、实物观测并得出组件状态
 * @param part: PN 解析结果
 * @param profile: 已识别的板级配置
 * @param observed: 实物观测
 * @param built: 编译期组件编入标志（缺省全编入）
 * @retval 比对结论与组件状态
 * @note 纯函数，线程/ISR 安全；结果只供上报。
 */
[[nodiscard]] HardwareReport evaluate(const pn::PartNumber &part, const Profile &profile,
                                      const Observed &observed, BuildOptions built = {}) noexcept;

} // namespace app::board
