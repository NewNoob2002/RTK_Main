// 13 位产品编码（PN）解析（ADR-0032 §2，依据《PN-SN编码规则》）。
// 纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace app::board::pn {

inline constexpr size_t kDigits = 13U;     // 有效位数
inline constexpr size_t kFieldBytes = 16U; // 存储与协议中的定长字段，不足补 0

enum class ParseState : uint8_t {
    kEmpty,     // 首字节为 0：未写入
    kMalformed, // 不是“13 位数字 + 补 0”
    kValid,     // 格式合法；各代码是否有驱动由 HardwareReport 判定
};

/** 主型号代码（PN[6..7]）；只列固件会比对的取值。 */
namespace main_model {
inline constexpr uint8_t kTestBoard = 0U; // 无外设研发测试板，仅 DEV 档接受
inline constexpr uint8_t kP2 = 3U;
inline constexpr uint8_t kE1 = 7U;
inline constexpr uint8_t kE1Esp32 = 8U; // 临时代码
inline constexpr uint8_t kS20 = 9U;
} // namespace main_model

/** 通讯代码（PN[11]）；S20 CAN 版与 RS232 版由该位区分（ADR-0032 §2）。 */
namespace comm {
inline constexpr uint8_t kWifiBt = 3U;
inline constexpr uint8_t kWifiBtN2k = 5U;
} // namespace comm

/** 解析结果；state 不是 kValid 时其余字段恒为 0，不得使用。 */
struct PartNumber {
    ParseState state = ParseState::kEmpty;
    uint8_t category = 0U;  // [0..1] 产品类别
    uint8_t series = 0U;    // [2..3] 产品系列
    uint8_t gnssBoard = 0U; // [4..5] GNSS 板卡
    uint8_t mainModel = 0U; // [6..7] 主型号
    uint8_t tilt = 0U;      // [8] 倾斜
    uint8_t radio = 0U;     // [9] 电台
    uint8_t cellular = 0U;  // [10] 4G
    uint8_t comm = 0U;      // [11] 通讯，只上报
    uint8_t display = 0U;   // [12] 显示

    friend constexpr bool operator==(const PartNumber &, const PartNumber &) = default;
};

/**
 * @brief 解析定长 PN 字段
 * @param field: 16 B 原文，不足补 0
 * @retval 解析结果；空或格式错误时只有 state 有意义
 * @note 纯函数，线程/ISR 安全；不改写原文。
 */
[[nodiscard]] PartNumber parse(std::span<const uint8_t, kFieldBytes> field) noexcept;

} // namespace app::board::pn
