// OLED 定长文本拼接。堆档位：禁止区；不分配堆。
#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

namespace app::oled {
/** 逐段写入，空间不足时保留前缀和结尾 NUL。 */
class OledFmt final {
public:
    /** @brief 绑定调用方缓冲区。
     * @param out: 含结束符的目标缓冲区。
     */
    explicit OledFmt(std::span<char> out) noexcept : rest_(out)
    {
        if (!rest_.empty()) {
            rest_.front() = '\0';
        }
    }

    /** @brief 追加文本。
     * @param value: 待写入文本。
     * @retval 当前写入器。
     */
    [[gnu::noinline]] OledFmt &text(std::string_view value) noexcept
    {
        for (const char ch : value) {
            if (rest_.size() <= 1U || ch == '\0') {
                break;
            }
            rest_.front() = ch;
            rest_ = rest_.subspan(1);
        }
        if (!rest_.empty()) {
            rest_.front() = '\0';
        }
        return *this;
    }

    /** @brief 逆序生成十进制数字，按需向左补零。
     * @param value: 非负整数。
     * @param width: 最小位数。
     * @retval 当前写入器。
     */
    [[gnu::noinline]] OledFmt &number(uint32_t value, size_t width = 0U) noexcept
    {
        constexpr size_t kCapacity = std::numeric_limits<uint32_t>::digits10 + 1U;
        constexpr uint32_t kBase = 10U;
        std::array<char, kCapacity> digits{};
        size_t first = digits.size();
        do {
            digits[--first] = static_cast<char>('0' + value % kBase);
            value /= kBase;
        } while (value != 0U);
        const size_t length = digits.size() - first;
        while (width > length && rest_.size() > 1U) {
            text("0");
            --width;
        }
        return text({&digits[first], length});
    }

    /** @brief 有符号错误码，按无符号取反兼容 INT32_MIN。
     * @param value: 有符号整数。
     * @retval 当前写入器。
     */
    OledFmt &signedNumber(int32_t value) noexcept
    {
        const auto bits = static_cast<uint32_t>(value);
        return value < 0 ? text("-").number(0U - bits) : number(bits);
    }

    /** @brief 追加大写十六进制字节。
     * @param value: 取低八位。
     * @retval 当前写入器。
     */
    OledFmt &hex(unsigned value) noexcept
    {
        constexpr std::string_view kDigits = "0123456789ABCDEF";
        constexpr unsigned kRadix = 16U;
        return character(kDigits[(value / kRadix) % kRadix]).character(kDigits[value % kRadix]);
    }

    /** @brief 追加单个字符。
     * @param value: 待写入字符。
     * @retval 当前写入器。
     */
    OledFmt &character(char value) noexcept
    {
        return text({&value, 1U});
    }

private:
    std::span<char> rest_;
};
} // namespace app::oled
