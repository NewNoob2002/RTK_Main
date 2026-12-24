// 13 位产品编码（PN）解析实现（ADR-0032 §2，依据《PN-SN编码规则》）。
// 纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#include "board/PartNumber.hpp"

#include <cstddef>
#include <cstdint>

namespace app::board::pn {
namespace {

constexpr size_t kCategoryOffset = 0U;
constexpr size_t kSeriesOffset = 2U;
constexpr size_t kGnssOffset = 4U;
constexpr size_t kMainModelOffset = 6U;
constexpr size_t kTiltOffset = 8U;
constexpr size_t kRadioOffset = 9U;
constexpr size_t kCellularOffset = 10U;
constexpr size_t kCommOffset = 11U;
constexpr size_t kDisplayOffset = 12U;
constexpr uint8_t kDecimalBase = 10U;

/**
 * @brief 判断字节是否为 ASCII 十进制数字
 * @param ch: 待检查字节
 * @retval true 位于 `'0'`–`'9'`
 * @retval false 非数字
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr bool isAsciiDigit(uint8_t ch) noexcept
{
    // ASCII '0'/'9' 均在 0–127 内，转换无损。
    return ch >= static_cast<uint8_t>('0') && ch <= static_cast<uint8_t>('9');
}

/**
 * @brief 将 ASCII 数字字节转换为数值
 * @param ch: 已确认处于 `'0'`–`'9'` 的字节
 * @retval 0–9 的数值
 * @note 纯函数，线程/ISR 安全；调用方须先校验数字范围。
 */
[[nodiscard]] constexpr uint8_t digitValue(uint8_t ch) noexcept
{
    // 调用方已校验 ch 在 '0'..'9'，差值 0–9 可无损存入 uint8_t。
    return static_cast<uint8_t>(ch - static_cast<uint8_t>('0'));
}

/**
 * @brief 解析连续两位十进制数字
 * @param field: 已校验格式的定长 PN 字段
 * @param offset: 起始下标
 * @retval 两位数字对应的数值（0–99）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t parsePair(std::span<const uint8_t, kFieldBytes> field,
                                          size_t offset) noexcept
{
    const auto high = static_cast<uint32_t>(digitValue(field[offset]));
    const auto low = static_cast<uint32_t>(digitValue(field[offset + 1U]));
    // high/low 均为 0–9，结果 0–99 可无损存入 uint8_t。
    return static_cast<uint8_t>(high * kDecimalBase + low);
}

/**
 * @brief 校验定长 PN 字段是否满足“13 位数字 + 末尾补 0”
 * @param field: 16 B 原始字段
 * @retval true 格式合法
 * @retval false 存在非数字或末尾非 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr bool isValidFormat(std::span<const uint8_t, kFieldBytes> field) noexcept
{
    for (size_t i = 0U; i < kDigits; ++i) {
        if (!isAsciiDigit(field[i])) {
            return false;
        }
    }
    for (size_t i = kDigits; i < kFieldBytes; ++i) {
        if (field[i] != 0U) {
            return false;
        }
    }
    return true;
}

} // namespace

PartNumber parse(std::span<const uint8_t, kFieldBytes> field) noexcept
{
    if (field[0U] == 0U) {
        return PartNumber{.state = ParseState::kEmpty};
    }
    if (!isValidFormat(field)) {
        return PartNumber{.state = ParseState::kMalformed};
    }
    return PartNumber{
        .state = ParseState::kValid,
        .category = parsePair(field, kCategoryOffset),
        .series = parsePair(field, kSeriesOffset),
        .gnssBoard = parsePair(field, kGnssOffset),
        .mainModel = parsePair(field, kMainModelOffset),
        .tilt = digitValue(field[kTiltOffset]),
        .radio = digitValue(field[kRadioOffset]),
        .cellular = digitValue(field[kCellularOffset]),
        .comm = digitValue(field[kCommOffset]),
        .display = digitValue(field[kDisplayOffset]),
    };
}

} // namespace app::board::pn
