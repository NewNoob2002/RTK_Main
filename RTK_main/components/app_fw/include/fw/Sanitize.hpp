// 显示与日志文本净化原语：无堆、noexcept，统一处理控制字符与非可打印字节。
#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

namespace fw {

constexpr unsigned char kAsciiPrintableMin = 0x20U;
constexpr unsigned char kAsciiPrintableMax = 0x7EU;
constexpr unsigned char kAsciiDelete = 0x7FU;

/**
 * @brief 复制并净化为可打印 ASCII 文本（0x20..0x7E），其余字节替换为 replacement，始终补 NUL。
 * @param src: 源文本。
 * @param dst: 目标缓冲（含结尾 NUL）。
 * @param replacement: 非可打印字节替换字符（默认 '?'）。
 * @retval 写入的可打印字符数（不含结尾 NUL）；dst 为空时返回 0。
 * @note 任意任务或测试，无堆、无阻塞。
 */
constexpr size_t sanitizeDisplayAscii(std::string_view src, std::span<char> dst,
                                      char replacement = '?') noexcept
{
    if (dst.empty()) {
        return 0U;
    }
    const size_t count = std::min(src.size(), dst.size() - 1U);
    for (size_t i = 0U; i < count; ++i) {
        const auto byte = static_cast<unsigned char>(src[i]);
        dst[i] = (byte >= kAsciiPrintableMin && byte <= kAsciiPrintableMax) ? src[i] : replacement;
    }
    dst[count] = '\0';
    return count;
}

/**
 * @brief 原地替换 UTF-8 文本中的 ASCII 控制字符（< 0x20 或 0x7F），保留多字节 UTF-8 序列。
 * @param text: 待净化的字符视图（不含结尾 NUL）。
 * @param replacement: 控制字符替换字节（默认空格）。
 * @note 用于 JSON/证书 CN 展示净化，避免控制字符触发 6 倍 \u00XX 转义膨胀。
 */
constexpr void sanitizeUtf8ControlChars(std::span<char> text, char replacement = ' ') noexcept
{
    for (char &ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < kAsciiPrintableMin || byte == kAsciiDelete) {
            ch = replacement;
        }
    }
}

} // namespace fw
