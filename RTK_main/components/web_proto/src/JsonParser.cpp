// 零分配 JSON 解析器实现：词法扫描、token DOM、扁平对象流式扫描与容错 id 预提取共用同一套词法。
// 不分配堆、不抛异常、不递归；不使用 string_view::substr/compare，越界只会得到失败结果。
#include "web_proto/JsonParser.hpp"

#include <array>

namespace web {
namespace {

// UTF-8 编码边界（RFC 3629）。
constexpr unsigned kAsciiLimit = 0x80U;
constexpr unsigned kContinuationLow = 0x80U;
constexpr unsigned kContinuationHigh = 0xBFU;
constexpr unsigned kTwoByteLeadLow = 0xC2U; // 0xC0/0xC1 是过长编码
constexpr unsigned kTwoByteLeadHigh = 0xDFU;
constexpr unsigned kThreeByteLeadLow = 0xE0U;
constexpr unsigned kThreeByteLeadHigh = 0xEFU;
constexpr unsigned kFourByteLeadLow = 0xF0U;
constexpr unsigned kFourByteLeadHigh = 0xF4U; // 0xF5 起超过 U+10FFFF
constexpr unsigned kOverlongThreeSecondLow = 0xA0U;
constexpr unsigned kSurrogateLead = 0xEDU;
constexpr unsigned kSurrogateSecondHigh = 0x9FU;
constexpr unsigned kOverlongFourSecondLow = 0x90U;
constexpr unsigned kOutOfRangeLead = 0xF4U;
constexpr unsigned kOutOfRangeSecondHigh = 0x8FU;

// UTF-16 代理项与码点编码常量。
constexpr uint32_t kHighSurrogateLow = 0xD800U;
constexpr uint32_t kHighSurrogateHigh = 0xDBFFU;
constexpr uint32_t kLowSurrogateLow = 0xDC00U;
constexpr uint32_t kLowSurrogateHigh = 0xDFFFU;
constexpr uint32_t kSupplementaryBase = 0x10000U;
constexpr uint32_t kSurrogateBits = 10U;
constexpr uint32_t kSurrogateMask = 0x3FFU;
constexpr size_t kUnicodeEscapeBytes = 6; // `\uXXXX`
constexpr size_t kHexDigits = 4;
constexpr uint32_t kHexBase = 16U;
constexpr uint32_t kHexLetterOffset = 10U;

// UTF-8 编码器：各长度的首字节标记、续字节载荷位宽与掩码（RFC 3629）。
constexpr uint32_t kUtf8TwoByteMark = 0xC0U;
constexpr uint32_t kUtf8ThreeByteMark = 0xE0U;
constexpr uint32_t kUtf8FourByteMark = 0xF0U;
constexpr uint32_t kUtf8ContinuationBits = 6U;
constexpr uint32_t kUtf8ContinuationMask = 0x3FU;
constexpr size_t kUtf8ThreeBytes = 3U;
constexpr size_t kUtf8FourBytes = 4U;
constexpr unsigned kMaxControl = 0x20U; // 小于该值的裸字节在字符串内非法
constexpr uint64_t kDecimalBase = 10U;
constexpr uint64_t kInt32NegativeMagnitude = 2147483648ULL;

/**
 * @brief  判断字符是否为 JSON 空白。
 * @param  c: 待判断字符。
 * @retval true  空格、制表符、CR 或 LF
 * @retval false 其余字符
 * @note   纯函数。
 */
bool isJsonSpace(char c) noexcept
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/**
 * @brief  判断字符是否为十进制数字。
 * @param  c: 待判断字符。
 * @retval true  '0'..'9'
 * @retval false 其余字符
 * @note   纯函数。
 */
bool isDigit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

/**
 * @brief  取输入文本的一段视图。
 * @param  text: 输入文本。
 * @param  start: 起始偏移（调用方保证 start <= 文本长度）。
 * @param  end: 结束偏移（调用方保证 start <= end <= 文本长度）。
 * @retval 指向输入文本的视图
 * @note   用指针加长度构造，避免 substr 的越界异常路径。
 */
std::string_view slice(std::string_view text, size_t start, size_t end) noexcept
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): 调用方保证区间在文本内，见 @param。
    return std::string_view(text.data() + start, end - start);
}

/**
 * @brief  计算以首字节开头的 UTF-8 序列长度并校验（RFC 3629）。
 * @param  text: 输入文本。
 * @param  pos: 首字节偏移（首字节须 >= 0x80）。
 * @retval 1..4  合法序列长度
 * @retval 0     非法（孤立续字节、过长编码、代理项、超 U+10FFFF、截断）
 * @note   纯函数。
 */
size_t utf8Length(std::string_view text, size_t pos) noexcept
{
    const auto lead = static_cast<unsigned char>(text[pos]);
    size_t extra = 0;
    unsigned secondLow = kContinuationLow;
    unsigned secondHigh = kContinuationHigh;
    if (lead >= kTwoByteLeadLow && lead <= kTwoByteLeadHigh) {
        extra = 1;
    } else if (lead >= kThreeByteLeadLow && lead <= kThreeByteLeadHigh) {
        extra = 2;
        if (lead == kThreeByteLeadLow) {
            secondLow = kOverlongThreeSecondLow;
        } else if (lead == kSurrogateLead) {
            secondHigh = kSurrogateSecondHigh;
        } else {
            // 其余三字节首字节的第二字节范围就是通用续字节范围。
        }
    } else if (lead >= kFourByteLeadLow && lead <= kFourByteLeadHigh) {
        extra = kUtf8ThreeBytes;
        if (lead == kFourByteLeadLow) {
            secondLow = kOverlongFourSecondLow;
        } else if (lead == kOutOfRangeLead) {
            secondHigh = kOutOfRangeSecondHigh;
        } else {
            // 其余四字节首字节的第二字节范围就是通用续字节范围。
        }
    } else {
        return 0;
    }
    if (text.size() - pos <= extra) {
        return 0;
    }
    const auto second = static_cast<unsigned char>(text[pos + 1]);
    if (second < secondLow || second > secondHigh) {
        return 0;
    }
    for (size_t i = 2; i <= extra; ++i) {
        const auto cont = static_cast<unsigned char>(text[pos + i]);
        if (cont < kContinuationLow || cont > kContinuationHigh) {
            return 0;
        }
    }
    return extra + 1;
}

/**
 * @brief  解析 4 位十六进制。
 * @param  text: 输入文本。
 * @param  pos: 第一位十六进制的偏移。
 * @param[out] value: 解析结果。
 * @retval true  4 位都是十六进制且未越界
 * @retval false 越界或含非十六进制字符
 * @note   纯函数。
 */
bool parseHex4(std::string_view text, size_t pos, uint32_t &value) noexcept
{
    if (text.size() < kHexDigits || pos > text.size() - kHexDigits) {
        return false;
    }
    uint32_t result = 0;
    for (size_t i = 0; i < kHexDigits; ++i) {
        const char c = text[pos + i];
        uint32_t digit = 0;
        if (isDigit(c)) {
            digit = static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint32_t>(c - 'a') + kHexLetterOffset;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint32_t>(c - 'A') + kHexLetterOffset;
        } else {
            return false;
        }
        result = result * kHexBase + digit;
    }
    value = result;
    return true;
}

/** 词法扫描得到的一个值或成员名的位置。 */
struct Span {
    size_t start = 0;
    size_t end = 0;
    bool escaped = false;
    JsonType type = JsonType::kNull;
};

/** 单遍词法扫描器：持有输入与游标，不分配、不递归。 */
class Lexer final {
public:
    /**
     * @brief  构造扫描器。
     * @param  text: 输入文本。
     * @param  allowUnicodeEscape: 是否允许 `\uXXXX`。
     * @note   不拷贝输入。
     */
    Lexer(std::string_view text, bool allowUnicodeEscape) noexcept
        : text_(text), allowUnicodeEscape_(allowUnicodeEscape)
    {}

    /**
     * @brief  当前游标。
     * @retval 距输入起点的偏移
     * @note   纯函数。
     */
    [[nodiscard]] size_t pos() const noexcept
    {
        return pos_;
    }

    /**
     * @brief  是否已到输入末尾。
     * @retval true  无剩余字节
     * @retval false 仍有字节
     * @note   纯函数。
     */
    [[nodiscard]] bool atEnd() const noexcept
    {
        return pos_ >= text_.size();
    }

    /**
     * @brief  查看当前字符。
     * @retval 当前字符；到末尾返回 '\0'
     * @note   纯函数；输入内的真实 NUL 字节不会匹配任何结构字符。
     */
    [[nodiscard]] char peek() const noexcept
    {
        return pos_ < text_.size() ? text_[pos_] : '\0';
    }

    /**
     * @brief  前进一个字节。
     * @note   调用方保证未到末尾。
     */
    void advance() noexcept
    {
        ++pos_;
    }

    /**
     * @brief  跳过 JSON 空白。
     * @note   不越界。
     */
    void skipSpace() noexcept
    {
        while (pos_ < text_.size() && isJsonSpace(text_[pos_])) {
            ++pos_;
        }
    }

    /**
     * @brief  判断游标处是否为值的合法结束位置（空白、`,`、`}`、`]` 或输入末尾）。
     * @retval true  合法
     * @retval false 数字或字面量后紧跟其他字符
     * @note   纯函数。
     */
    [[nodiscard]] bool atValueEnd() const noexcept
    {
        if (pos_ >= text_.size()) {
            return true;
        }
        const char c = text_[pos_];
        return isJsonSpace(c) || c == ',' || c == '}' || c == ']';
    }

    /**
     * @brief  扫描一个字符串（游标须在起始引号上），校验转义、控制字符与 UTF-8。
     * @param[out] span: 内部文本范围（不含引号）与转义标志。
     * @retval kOk           成功，游标在闭合引号之后
     * @retval kSyntaxError  未闭合、裸控制字符、非法转义或孤立代理项
     * @retval kInvalidUtf8  字符串内含非法 UTF-8
     * @note   不分配。
     */
    [[nodiscard]] JsonParseStatus scanString(Span &span) noexcept
    {
        ++pos_;
        span.start = pos_;
        span.escaped = false;
        span.type = JsonType::kString;
        while (pos_ < text_.size()) {
            const auto byte = static_cast<unsigned char>(text_[pos_]);
            if (byte == '"') {
                span.end = pos_;
                ++pos_;
                return JsonParseStatus::kOk;
            }
            if (byte < kMaxControl) {
                return JsonParseStatus::kSyntaxError;
            }
            if (byte == '\\') {
                span.escaped = true;
                if (!scanEscape()) {
                    return JsonParseStatus::kSyntaxError;
                }
            } else if (byte >= kAsciiLimit) {
                const size_t length = utf8Length(text_, pos_);
                if (length == 0) {
                    return JsonParseStatus::kInvalidUtf8;
                }
                pos_ += length;
            } else {
                ++pos_;
            }
        }
        return JsonParseStatus::kSyntaxError;
    }

    /**
     * @brief  扫描一个标量值（字符串、数字、true/false/null），不检查其后的分隔符。
     * @param[out] span: 值的范围、类型与转义标志。
     * @retval kOk           成功
     * @retval kSyntaxError  不是合法标量
     * @retval kInvalidUtf8  字符串内含非法 UTF-8
     * @note   游标处为 `{`/`[` 时返回 kSyntaxError。
     */
    [[nodiscard]] JsonParseStatus scanScalar(Span &span) noexcept
    {
        const char c = peek();
        if (c == '"') {
            return scanString(span);
        }
        span.start = pos_;
        span.escaped = false;
        bool ok = false;
        if (c == '-' || isDigit(c)) {
            span.type = JsonType::kNumber;
            ok = scanNumber();
        } else if (c == 't') {
            span.type = JsonType::kBool;
            ok = scanLiteral("true");
        } else if (c == 'f') {
            span.type = JsonType::kBool;
            ok = scanLiteral("false");
        } else if (c == 'n') {
            span.type = JsonType::kNull;
            ok = scanLiteral("null");
        } else {
            ok = false;
        }
        span.end = pos_;
        return ok ? JsonParseStatus::kOk : JsonParseStatus::kSyntaxError;
    }

    /**
     * @brief  扫描成员名与其后的冒号（游标可在空白前），用于跳过与流式扫描。
     * @param[out] key: 成员名范围。
     * @retval kOk           成功，游标在冒号之后并已跳过空白
     * @retval kSyntaxError  缺少引号或冒号
     * @retval kInvalidUtf8  成员名含非法 UTF-8
     * @note   不做重复检查。
     */
    [[nodiscard]] JsonParseStatus scanKey(Span &key) noexcept
    {
        skipSpace();
        if (peek() != '"') {
            return JsonParseStatus::kSyntaxError;
        }
        const JsonParseStatus status = scanString(key);
        if (status != JsonParseStatus::kOk) {
            return status;
        }
        skipSpace();
        if (peek() != ':') {
            return JsonParseStatus::kSyntaxError;
        }
        ++pos_;
        skipSpace();
        return JsonParseStatus::kOk;
    }

    /**
     * @brief  验证并跳过一个任意 JSON 值（含嵌套容器），不记录内容。
     * @param  levelsLeft: 还允许打开的容器层数；0 表示只能是标量。
     * @param[out] type: 该值的类型。
     * @retval true  值完整且合法，游标在其末尾
     * @retval false 语法错误、超出深度或非法 UTF-8
     * @note   显式位栈（至多 kMaxJsonDepth 层），无递归；不检查重复键。
     */
    [[nodiscard]] bool skipValue(uint8_t levelsLeft, JsonType &type) noexcept
    {
        SkipState st{levelsLeft};
        for (;;) {
            skipSpace();
            const char c = peek();
            if (c == '{' || c == '[') {
                const Step step = openContainer(c == '{', st, type);
                if (step == Step::kFail) {
                    return false;
                }
                if (step == Step::kDescend) {
                    continue;
                }
            } else {
                Span span;
                if (scanScalar(span) != JsonParseStatus::kOk) {
                    return false;
                }
                if (st.first) {
                    type = span.type;
                    st.first = false;
                }
            }
            if (!finishValue(st.objectBits, st.depth)) {
                return false;
            }
            if (st.depth == 0) {
                return true;
            }
        }
    }

    /** skipValue 的显式栈状态。 */
    struct SkipState {
        uint8_t levelsLeft = 0;
        uint32_t objectBits = 0;
        uint8_t depth = 0;
        bool first = true;
    };
    enum class Step : uint8_t { kFail, kDescend, kValueDone };

    /**
     * @brief  打开一个容器：空容器即为完整值，否则压栈并（对象）读出首个键。
     * @param  isObject: '{' 为 true，'[' 为 false；游标在开括号上。
     * @param[in,out] st: 显式栈状态。
     * @param[out] type: 首个值的类型。
     * @retval kFail 超深或键非法；kDescend 已进入容器；kValueDone 空容器已完整。
     */
    [[nodiscard]] Step openContainer(bool isObject, SkipState &st, JsonType &type) noexcept
    {
        if (st.depth >= st.levelsLeft || st.depth >= kMaxJsonDepth) {
            return Step::kFail;
        }
        if (st.first) {
            type = isObject ? JsonType::kObject : JsonType::kArray;
            st.first = false;
        }
        ++pos_;
        skipSpace();
        if (peek() == (isObject ? '}' : ']')) {
            ++pos_; // 空容器本身就是完整值
            return Step::kValueDone;
        }
        st.objectBits = (st.objectBits << 1U) | (isObject ? 1U : 0U);
        ++st.depth;
        Span key;
        if (isObject && scanKey(key) != JsonParseStatus::kOk) {
            return Step::kFail;
        }
        return Step::kDescend;
    }

    /** @brief 扫描标量对象参数，允许完整 JSON 字符串转义。 @param[out] span: 对象的原文范围。 @retval 词法结果。 */
    [[nodiscard]] JsonParseStatus scanObjectArgument(Span &span) noexcept
    {
        Lexer child(text_, true);
        child.pos_ = pos_;
        span.start = pos_;
        if (!child.skipValue(1U, span.type)) {
            return JsonParseStatus::kSyntaxError;
        }
        pos_ = child.pos_;
        span.end = pos_;
        return JsonParseStatus::kOk;
    }

private:
    /**
     * @brief  扫描数字（RFC 8259 文法）。
     * @retval true  数字完整，游标在其末尾
     * @retval false 文法错误
     * @note   不检查其后的分隔符。
     */
    [[nodiscard]] bool scanNumber() noexcept
    {
        if (peek() == '-') {
            ++pos_;
        }
        if (peek() == '0') {
            ++pos_;
        } else if (isDigit(peek())) {
            skipDigits();
        } else {
            return false;
        }
        if (peek() == '.') {
            ++pos_;
            if (!isDigit(peek())) {
                return false;
            }
            skipDigits();
        }
        if (peek() == 'e' || peek() == 'E') {
            ++pos_;
            if (peek() == '+' || peek() == '-') {
                ++pos_;
            }
            if (!isDigit(peek())) {
                return false;
            }
            skipDigits();
        }
        return true;
    }

    /**
     * @brief  跳过连续十进制数字。
     * @note   不越界。
     */
    void skipDigits() noexcept
    {
        while (pos_ < text_.size() && isDigit(text_[pos_])) {
            ++pos_;
        }
    }

    /**
     * @brief  扫描固定字面量。
     * @param  literal: `true`、`false` 或 `null`。
     * @retval true  匹配，游标在其末尾
     * @retval false 不匹配或剩余不足
     * @note   逐字符比较，不用 compare/substr。
     */
    [[nodiscard]] bool scanLiteral(std::string_view literal) noexcept
    {
        if (text_.size() - pos_ < literal.size()) {
            return false;
        }
        for (size_t i = 0; i < literal.size(); ++i) {
            if (text_[pos_ + i] != literal[i]) {
                return false;
            }
        }
        pos_ += literal.size();
        return true;
    }

    /**
     * @brief  扫描一个转义序列（游标在反斜杠上）。
     * @retval true  合法，游标在序列之后
     * @retval false 非法转义、被禁用的 `\u`、不完整或孤立代理项
     * @note   `\uXXXX` 的高代理项必须紧跟 `\uXXXX` 低代理项。
     */
    [[nodiscard]] bool scanEscape() noexcept
    {
        if (pos_ + 1 >= text_.size()) {
            return false;
        }
        const char e = text_[pos_ + 1];
        if (e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' || e == 'n' || e == 'r' ||
            e == 't') {
            pos_ += 2;
            return true;
        }
        uint32_t unit = 0;
        if (e != 'u' || !allowUnicodeEscape_ || !parseHex4(text_, pos_ + 2, unit)) {
            return false;
        }
        pos_ += kUnicodeEscapeBytes;
        if (unit >= kLowSurrogateLow && unit <= kLowSurrogateHigh) {
            return false;
        }
        if (unit >= kHighSurrogateLow && unit <= kHighSurrogateHigh) {
            uint32_t low = 0;
            if (pos_ + 1 >= text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u' ||
                !parseHex4(text_, pos_ + 2, low) || low < kLowSurrogateLow ||
                low > kLowSurrogateHigh) {
                return false;
            }
            pos_ += kUnicodeEscapeBytes;
        }
        return true;
    }

    /**
     * @brief  一个值结束后，按父容器处理分隔符与闭合符，直到需要读取下一个值或栈空。
     * @param[in,out] objectBits: 容器类型位栈（1 为对象）。
     * @param[in,out] depth: 当前打开的容器层数。
     * @retval true  已就绪：depth 为 0（整体完成）或游标已在下一个值之前
     * @retval false 语法错误
     * @note   对象的下一成员名与冒号在此一并消费。
     */
    [[nodiscard]] bool finishValue(uint32_t &objectBits, uint8_t &depth) noexcept
    {
        while (depth != 0) {
            skipSpace();
            const char c = peek();
            const bool inObject = (objectBits & 1U) != 0U;
            if (c == ',') {
                ++pos_;
                Span key;
                return !inObject || scanKey(key) == JsonParseStatus::kOk;
            }
            if (c != (inObject ? '}' : ']')) {
                return false;
            }
            ++pos_;
            objectBits >>= 1U;
            --depth;
        }
        return true;
    }

    std::string_view text_;
    size_t pos_ = 0;
    bool allowUnicodeEscape_;
};

/** 按需解码字符串字节流：把转义展开为 UTF-8，用于比较与解码，不分配。 */
class RawReader final {
public:
    /**
     * @brief  构造读取器。
     * @param  raw: 字符串内部文本（已通过词法校验）。
     * @param  escaped: 是否含转义；为 false 时按原样逐字节读取。
     * @note   不拷贝。
     */
    RawReader(std::string_view raw, bool escaped) noexcept : raw_(raw), escaped_(escaped) {}

    /**
     * @brief  读取下一个解码后的字节。
     * @param[out] byte: 下一个字节。
     * @retval true  读到
     * @retval false 已到末尾
     * @note   输入已在解析时校验，遇到异常转义时按结束处理。
     */
    [[nodiscard]] bool next(unsigned char &byte) noexcept
    {
        if (pendingPos_ < pendingLen_) {
            byte = pending_[pendingPos_];
            ++pendingPos_;
            return true;
        }
        if (pos_ >= raw_.size()) {
            return false;
        }
        const auto c = static_cast<unsigned char>(raw_[pos_]);
        if (!escaped_ || c != '\\') {
            ++pos_;
            byte = c;
            return true;
        }
        return decodeEscape(byte);
    }

private:
    /**
     * @brief  展开游标处的转义序列。
     * @param[out] byte: 展开结果的首字节，其余字节排入暂存。
     * @retval true  成功
     * @retval false 序列不完整
     * @note   `\uXXXX` 与代理对编码为 1..4 字节的 UTF-8。
     */
    [[nodiscard]] bool decodeEscape(unsigned char &byte) noexcept
    {
        if (pos_ + 1 >= raw_.size()) {
            return false;
        }
        const char e = raw_[pos_ + 1];
        pos_ += 2;
        switch (e) {
        case 'b':
            byte = '\b';
            return true;
        case 'f':
            byte = '\f';
            return true;
        case 'n':
            byte = '\n';
            return true;
        case 'r':
            byte = '\r';
            return true;
        case 't':
            byte = '\t';
            return true;
        case 'u':
            return decodeUnicode(byte);
        default:
            byte = static_cast<unsigned char>(e); // `"` `\` `/` 原样输出
            return true;
        }
    }

    /**
     * @brief  展开 `\u` 之后的 4 位十六进制（含可能的低代理项）。
     * @param[out] byte: UTF-8 首字节。
     * @retval true  成功
     * @retval false 十六进制不完整
     * @note   游标已越过 `\u`。
     */
    [[nodiscard]] bool decodeUnicode(unsigned char &byte) noexcept
    {
        uint32_t cp = 0;
        if (!parseHex4(raw_, pos_, cp)) {
            return false;
        }
        pos_ += kHexDigits;
        if (cp >= kHighSurrogateLow && cp <= kHighSurrogateHigh) {
            uint32_t low = 0;
            if (pos_ + 1 >= raw_.size() || !parseHex4(raw_, pos_ + 2, low)) {
                return false;
            }
            pos_ += kUnicodeEscapeBytes;
            cp = kSupplementaryBase + ((cp - kHighSurrogateLow) << kSurrogateBits) +
                 (low & kSurrogateMask);
        }
        encode(cp);
        byte = pending_[0];
        pendingPos_ = 1;
        return true;
    }

    /**
     * @brief  把码点编码为 UTF-8 并放入暂存。
     * @param  cp: 已校验的 Unicode 标量值。
     * @note   结果长度写入 pendingLen_。
     */
    void encode(uint32_t cp) noexcept
    {
        // 以下 static_cast 均为 UTF-8 位域拆分，值已被掩码或范围分支限定在 0..255。
        const auto cont = [cp](uint32_t shift) noexcept {
            return static_cast<unsigned char>(kContinuationLow |
                                              ((cp >> shift) & kUtf8ContinuationMask));
        };
        constexpr uint32_t kBits = kUtf8ContinuationBits;
        if (cp < kContinuationLow) {
            pending_[0] = static_cast<unsigned char>(cp);
            pendingLen_ = 1;
        } else if (cp < 0x800U) {
            pending_[0] = static_cast<unsigned char>(kUtf8TwoByteMark | (cp >> kBits));
            pending_[1] = cont(0U);
            pendingLen_ = 2;
        } else if (cp < kSupplementaryBase) {
            pending_[0] = static_cast<unsigned char>(kUtf8ThreeByteMark | (cp >> (2U * kBits)));
            pending_[1] = cont(kBits);
            pending_[2] = cont(0U);
            pendingLen_ = kUtf8ThreeBytes;
        } else {
            pending_[0] =
                static_cast<unsigned char>(kUtf8FourByteMark | (cp >> (kUtf8ThreeBytes * kBits)));
            pending_[1] = cont(2U * kBits);
            pending_[2] = cont(kBits);
            pending_[kUtf8FourBytes - 1U] = cont(0U);
            pendingLen_ = kUtf8FourBytes;
        }
    }

    std::string_view raw_;
    bool escaped_;
    size_t pos_ = 0;
    std::array<unsigned char, 4> pending_{};
    size_t pendingLen_ = 0;
    size_t pendingPos_ = 0;
};

/**
 * @brief  比较两个字符串解码后的字节序列是否相等（转义等价）。
 * @param  a: 左侧内部文本。
 * @param  aEscaped: 左侧是否含转义。
 * @param  b: 右侧内部文本。
 * @param  bEscaped: 右侧是否含转义。
 * @retval true  解码后相等
 * @retval false 不等
 * @note   无转义时退化为逐字节比较，不分配。
 */
bool sameString(std::string_view a, bool aEscaped, std::string_view b, bool bEscaped) noexcept
{
    if (!aEscaped && !bEscaped) {
        return a == b;
    }
    RawReader left(a, aEscaped);
    RawReader right(b, bEscaped);
    for (;;) {
        unsigned char x = 0;
        unsigned char y = 0;
        const bool hasX = left.next(x);
        const bool hasY = right.next(y);
        if (hasX != hasY || (hasX && x != y)) {
            return false;
        }
        if (!hasX) {
            return true;
        }
    }
}

/**
 * @brief  由成员名内部文本起点找到闭合引号。
 * @param  text: 输入文本（成员名已通过词法校验）。
 * @param  start: 内部文本起点。
 * @retval 闭合引号偏移；异常输入返回文本长度
 * @note   纯函数。
 */
size_t findStringEnd(std::string_view text, size_t start) noexcept
{
    size_t pos = start;
    while (pos < text.size() && text[pos] != '"') {
        pos += text[pos] == '\\' ? 2U : 1U;
    }
    return pos < text.size() ? pos : text.size();
}

/**
 * @brief  严格解析纯十进制数字串为 uint64。
 * @param  digits: 仅含 '0'..'9' 的非空文本。
 * @param[out] value: 解析结果。
 * @retval true  成功
 * @retval false 空串、含非数字字符或 uint64 溢出
 * @note   纯函数。
 */
bool parseDecimal(std::string_view digits, uint64_t &value) noexcept
{
    if (digits.empty()) {
        return false;
    }
    uint64_t result = 0;
    for (const char c : digits) {
        if (!isDigit(c)) {
            return false;
        }
        const auto digit = static_cast<uint64_t>(c - '0');
        if (result > (UINT64_MAX - digit) / kDecimalBase) {
            return false;
        }
        result = result * kDecimalBase + digit;
    }
    value = result;
    return true;
}

/** token DOM 构建器：显式容器栈，单遍，无递归。 */
class DomBuilder final {
public:
    /**
     * @brief  构造构建器。
     * @param  text: 输入文本。
     * @param  tokens: token 数组。
     * @param  options: 解析选项。
     * @note   不分配。
     */
    DomBuilder(std::string_view text, std::span<JsonToken> tokens,
               const JsonOptions &options) noexcept
        : lexer_(text, options.allowUnicodeEscape), text_(text), tokens_(tokens),
          rejectDuplicates_(options.rejectDuplicateKeys),
          maxDepth_(options.maxDepth < kMaxJsonDepth
                        ? (options.maxDepth == 0 ? uint8_t{1} : options.maxDepth)
                        : kMaxJsonDepth)
    {}

    /**
     * @brief  执行解析。
     * @retval 解析状态，kOk 时 count() 为已用 token 数
     * @note   单次调用；栈占用为固定大小的容器栈。
     */
    [[nodiscard]] JsonParseStatus run() noexcept
    {
        lexer_.skipSpace();
        for (;;) {
            const char c = lexer_.peek();
            if (c == '{' || c == '[') {
                const JsonParseStatus status = openContainer(c == '{');
                if (status != JsonParseStatus::kOk) {
                    return status;
                }
                if (!justClosed_) {
                    continue; // 容器内第一个值（对象已读完成员名）
                }
            } else {
                const JsonParseStatus status = addScalar();
                if (status != JsonParseStatus::kOk) {
                    return status;
                }
            }
            const JsonParseStatus status = afterValue();
            if (status != JsonParseStatus::kOk || depth_ == 0) {
                return status;
            }
        }
    }

    /**
     * @brief  已使用的 token 数量。
     * @retval token 个数
     * @note   纯函数。
     */
    [[nodiscard]] size_t count() const noexcept
    {
        return count_;
    }

private:
    /**
     * @brief  分配一个 token 并写入公共字段。
     * @param  type: 值类型。
     * @param  start: 起点偏移。
     * @param  end: 终点偏移。
     * @param  escaped: 字符串值是否含转义。
     * @retval kOk             成功
     * @retval kTokenOverflow  数组已满
     * @note   待用的成员名信息在此消费。
     */
    [[nodiscard]] JsonParseStatus allocate(JsonType type, size_t start, size_t end,
                                           bool escaped) noexcept
    {
        if (count_ >= tokens_.size()) {
            return JsonParseStatus::kTokenOverflow;
        }
        JsonToken &token = tokens_[count_];
        // 输入长度已限制在 kMaxJsonInputBytes(65535) 内，偏移与索引都能放进 uint16_t。
        token.start = static_cast<uint16_t>(start);
        token.end = static_cast<uint16_t>(end);
        token.next = static_cast<uint16_t>(count_ + 1);
        token.size = 0;
        token.type = type;
        token.flags = escaped ? JsonToken::kFlagEscaped : uint8_t{0};
        token.keyStart = 0;
        if (hasKey_) {
            token.keyStart = static_cast<uint16_t>(key_.start); // 同上，偏移 <= 65535
            token.flags = static_cast<uint8_t>(token.flags | JsonToken::kFlagHasKey);
            if (key_.escaped) {
                token.flags = static_cast<uint8_t>(token.flags | JsonToken::kFlagKeyEscaped);
            }
            hasKey_ = false;
        }
        ++count_;
        return JsonParseStatus::kOk;
    }

    /**
     * @brief  处理游标处的 `{` 或 `[`：分配 token、入栈，对象则继续读第一个成员名。
     * @param  isObject: 是否为对象。
     * @retval kOk             成功；justClosed_ 表示空容器已就地闭合
     * @retval kDepthExceeded  超过最大深度
     * @retval 其他            分配或成员名错误
     * @note   修改 depth_ 与容器栈。
     */
    [[nodiscard]] JsonParseStatus openContainer(bool isObject) noexcept
    {
        if (depth_ >= maxDepth_) {
            return JsonParseStatus::kDepthExceeded;
        }
        const size_t start = lexer_.pos();
        JsonParseStatus status =
            allocate(isObject ? JsonType::kObject : JsonType::kArray, start, 0, false);
        if (status != JsonParseStatus::kOk) {
            return status;
        }
        const size_t index = count_ - 1;
        lexer_.advance();
        lexer_.skipSpace();
        justClosed_ = false;
        if (lexer_.peek() == (isObject ? '}' : ']')) {
            lexer_.advance();
            tokens_[index].end = static_cast<uint16_t>(lexer_.pos()); // 偏移 <= 65535
            justClosed_ = true;
            return JsonParseStatus::kOk;
        }
        stack_[depth_] = static_cast<uint16_t>(index); // index < 65535
        ++depth_;
        if (isObject) {
            status = readKey();
        }
        return status;
    }

    /**
     * @brief  读取下一个成员名与冒号，并对同一对象内已有成员做重复检查。
     * @retval kOk            成功，待用成员名已记录
     * @retval kDuplicateKey  成员名重复（含转义后等价）
     * @retval 其他           词法错误
     * @note   在栈顶对象的子项上线性比较，O(成员数)。
     */
    [[nodiscard]] JsonParseStatus readKey() noexcept
    {
        Span key;
        const JsonParseStatus status = lexer_.scanKey(key);
        if (status != JsonParseStatus::kOk) {
            return status;
        }
        if (rejectDuplicates_) {
            const size_t object = stack_[depth_ - 1];
            const std::string_view fresh = slice(text_, key.start, key.end);
            for (size_t child = object + 1; child < count_; child = tokens_[child].next) {
                const JsonToken &sibling = tokens_[child];
                const bool siblingEscaped = (sibling.flags & JsonToken::kFlagKeyEscaped) != 0U;
                const std::string_view existing =
                    slice(text_, sibling.keyStart, findStringEnd(text_, sibling.keyStart));
                if (sameString(existing, siblingEscaped, fresh, key.escaped)) {
                    return JsonParseStatus::kDuplicateKey;
                }
            }
        }
        key_ = key;
        hasKey_ = true;
        return JsonParseStatus::kOk;
    }

    /**
     * @brief  扫描并登记一个标量 token。
     * @retval kOk 成功；其他为词法错误、UTF-8 错误或 token 溢出
     * @note   数字与字面量之后必须紧跟合法分隔符。
     */
    [[nodiscard]] JsonParseStatus addScalar() noexcept
    {
        Span span;
        const JsonParseStatus status = lexer_.scanScalar(span);
        if (status != JsonParseStatus::kOk) {
            return status;
        }
        if (span.type != JsonType::kString && !lexer_.atValueEnd()) {
            return JsonParseStatus::kSyntaxError;
        }
        justClosed_ = false;
        return allocate(span.type, span.start, span.end, span.escaped);
    }

    /**
     * @brief  一个值完成之后的分隔与闭合处理。
     * @retval kOk           根值完成（depth_ 为 0 且无尾随字符）或已读取到下一个值之前
     * @retval kSyntaxError  缺少分隔符、尾随非空白字符等
     * @retval 其他          下一个成员名的错误
     * @note   在这里累加父容器子项计数并回填闭合容器的结束偏移。
     */
    [[nodiscard]] JsonParseStatus afterValue() noexcept
    {
        for (;;) {
            if (depth_ == 0) {
                lexer_.skipSpace();
                return lexer_.atEnd() ? JsonParseStatus::kOk : JsonParseStatus::kSyntaxError;
            }
            JsonToken &parent = tokens_[stack_[depth_ - 1]];
            ++parent.size; // 子项数不会超过 token 数（<= 65535）
            lexer_.skipSpace();
            const char c = lexer_.peek();
            const bool inObject = parent.type == JsonType::kObject;
            if (c == ',') {
                lexer_.advance();
                lexer_.skipSpace();
                return inObject ? readKey() : JsonParseStatus::kOk;
            }
            if (c != (inObject ? '}' : ']')) {
                return JsonParseStatus::kSyntaxError;
            }
            lexer_.advance();
            parent.end = static_cast<uint16_t>(lexer_.pos()); // 偏移 <= 65535
            parent.next = static_cast<uint16_t>(count_);      // 索引 <= 65535
            --depth_;
        }
    }

    Lexer lexer_;
    std::string_view text_;
    std::span<JsonToken> tokens_;
    bool rejectDuplicates_;
    uint8_t maxDepth_;
    std::array<uint16_t, kMaxJsonDepth> stack_{};
    size_t count_ = 0;
    size_t depth_ = 0;
    bool hasKey_ = false;
    bool justClosed_ = false;
    Span key_{};
};

} // namespace

bool isValidUtf8(std::string_view text) noexcept
{
    size_t pos = 0;
    while (pos < text.size()) {
        if (static_cast<unsigned char>(text[pos]) < kAsciiLimit) {
            ++pos;
            continue;
        }
        const size_t length = utf8Length(text, pos);
        if (length == 0) {
            return false;
        }
        pos += length;
    }
    return true;
}

bool decodeJsonString(std::string_view rawInner, std::span<char> scratch,
                      std::string_view &out) noexcept
{
    RawReader reader(rawInner, true);
    size_t used = 0;
    unsigned char byte = 0;
    while (reader.next(byte)) {
        if (used >= scratch.size()) {
            return false;
        }
        scratch[used] = static_cast<char>(byte); // 字节值原样搬运，无符号到 char 的位模式转换
        ++used;
    }
    out = std::string_view(scratch.data(), used);
    return true;
}

JsonParseStatus parseJson(std::string_view text, std::span<JsonToken> tokens,
                          const JsonOptions &options, JsonDoc &doc) noexcept
{
    doc = JsonDoc{};
    if (text.size() > kMaxJsonInputBytes) {
        return JsonParseStatus::kSyntaxError;
    }
    DomBuilder builder(text, tokens, options);
    const JsonParseStatus status = builder.run();
    if (status != JsonParseStatus::kOk) {
        return status;
    }
    doc.text_ = text;
    doc.tokens_ = std::span<const JsonToken>(tokens.data(), builder.count());
    return JsonParseStatus::kOk;
}

namespace {
/**
 * @brief  检查成员名是否与已出现的成员重复。
 * @param  text: 输入文本。 @param seen: 已出现成员名的起始偏移。 @param key: 当前成员名范围。
 * @param  keyText: 当前成员名原文。
 * @retval kOk 未重复；kDuplicateKey 重复。
 */
JsonParseStatus recordFlatKey(std::string_view text, std::span<const uint16_t> seen,
                              const Span &key, std::string_view keyText) noexcept
{
    for (const uint16_t start : seen) {
        const size_t end = findStringEnd(text, start);
        // 成员名是否含转义需重新判断：扫描反斜杠即可。
        const std::string_view other = slice(text, start, end);
        const bool otherEscaped = other.find('\\') != std::string_view::npos;
        if (sameString(other, otherEscaped, keyText, key.escaped)) {
            return JsonParseStatus::kDuplicateKey;
        }
    }
    return JsonParseStatus::kOk;
}

/**
 * @brief  扫描成员值并回调。
 * @param  lexer: 游标在值开头。 @param text: 输入文本。 @param key: 成员名范围。 @param keyText: 成员名原文。
 * @param  asObject: 按对象参数扫描。 @param onMember: 回调。 @param context: 回调上下文。
 * @retval 词法结果；回调拒绝时为 kAborted。
 */
JsonParseStatus scanFlatMember(Lexer &lexer, std::string_view text, const Span &key,
                               std::string_view keyText, bool asObject, JsonMemberFn onMember,
                               void *context) noexcept
{
    Span value;
    const JsonParseStatus status =
        asObject ? lexer.scanObjectArgument(value) : lexer.scanScalar(value);
    if (status != JsonParseStatus::kOk) {
        return status;
    }
    if (value.type != JsonType::kString && !lexer.atValueEnd()) {
        return JsonParseStatus::kSyntaxError;
    }
    const JsonMember member{.key = keyText,
                            .value = slice(text, value.start, value.end),
                            .type = value.type,
                            .keyEscaped = key.escaped,
                            .valueEscaped = value.escaped};
    return onMember(context, member) ? JsonParseStatus::kOk : JsonParseStatus::kAborted;
}
} // namespace

JsonParseStatus scanFlatObject(std::string_view text, const JsonOptions &options,
                               std::span<uint16_t> keyScratch, JsonMemberFn onMember, void *context,
                               std::string_view objectKey) noexcept
{
    if (text.size() > kMaxJsonInputBytes) {
        return JsonParseStatus::kSyntaxError;
    }
    Lexer lexer(text, options.allowUnicodeEscape);
    lexer.skipSpace();
    if (lexer.peek() != '{') {
        return JsonParseStatus::kSyntaxError;
    }
    lexer.advance();
    lexer.skipSpace();
    size_t members = 0;
    if (lexer.peek() == '}') {
        lexer.advance();
        lexer.skipSpace();
        return lexer.atEnd() ? JsonParseStatus::kOk : JsonParseStatus::kSyntaxError;
    }
    for (;;) {
        Span key;
        JsonParseStatus status = lexer.scanKey(key);
        if (status != JsonParseStatus::kOk) {
            return status;
        }
        const std::string_view keyText = slice(text, key.start, key.end);
        if (options.rejectDuplicateKeys) {
            status = recordFlatKey(text, keyScratch.first(members), key, keyText);
            if (status != JsonParseStatus::kOk) {
                return status;
            }
            if (members >= keyScratch.size()) {
                return JsonParseStatus::kTokenOverflow;
            }
            keyScratch[members] = static_cast<uint16_t>(key.start); // 偏移 <= 65535
            ++members;
        }
        const bool asObject = lexer.peek() == '{' && !objectKey.empty() && keyText == objectKey;
        status = scanFlatMember(lexer, text, key, keyText, asObject, onMember, context);
        if (status != JsonParseStatus::kOk) {
            return status;
        }
        lexer.skipSpace();
        const char c = lexer.peek();
        lexer.advance();
        if (c == '}') {
            break;
        }
        if (c != ',') {
            return JsonParseStatus::kSyntaxError;
        }
        lexer.skipSpace();
    }
    lexer.skipSpace();
    return lexer.atEnd() ? JsonParseStatus::kOk : JsonParseStatus::kSyntaxError;
}

JsonIdScan scanTopLevelId(std::string_view text, uint8_t maxDepth, uint32_t &id) noexcept
{
    if (text.size() > kMaxJsonInputBytes) {
        return JsonIdScan::kAbsent;
    }
    Lexer lexer(text, true);
    lexer.skipSpace();
    if (lexer.peek() != '{') {
        return JsonIdScan::kAbsent;
    }
    lexer.advance();
    // 顶层对象占第 1 层，成员值里的容器从第 2 层起算。
    const uint8_t levelsLeft = maxDepth > 1U ? static_cast<uint8_t>(maxDepth - 1U) : uint8_t{0};
    bool seen = false;
    bool valid = false;
    uint32_t value = 0;
    for (;;) {
        Span key;
        if (lexer.scanKey(key) != JsonParseStatus::kOk) {
            break;
        }
        const bool isId = sameString(slice(text, key.start, key.end), key.escaped, "id", false);
        if (isId && seen) {
            return JsonIdScan::kDuplicate; // 第二个 id 键一出现即不可靠，无需其值完好
        }
        const size_t valueStart = lexer.pos();
        JsonType type = JsonType::kNull;
        if (!lexer.skipValue(levelsLeft, type)) {
            break;
        }
        const size_t valueEnd = lexer.pos();
        lexer.skipSpace();
        const char next = lexer.peek();
        if (next != ',' && next != '}' && !lexer.atEnd()) {
            break; // 禁止从无效标记提取数字前缀
        }
        if (isId) {
            seen = true;
            uint64_t number = 0;
            valid = type == JsonType::kNumber &&
                    parseDecimal(slice(text, valueStart, valueEnd), number) && number <= UINT32_MAX;
            // 上行已限定 number <= UINT32_MAX，收窄不会丢失数据。
            value = valid ? static_cast<uint32_t>(number) : 0U;
        }
        if (next != ',') {
            break;
        }
        lexer.advance();
    }
    if (!seen) {
        return JsonIdScan::kAbsent;
    }
    if (!valid) {
        return JsonIdScan::kInvalid;
    }
    id = value;
    return JsonIdScan::kFound;
}

// ---------------------------------------------------------------- JsonDoc

const JsonToken *JsonDoc::at(int32_t idx) const noexcept
{
    if (idx < 0 || static_cast<size_t>(idx) >= tokens_.size()) { // idx 非负，转换无损
        return nullptr;
    }
    return &tokens_[static_cast<size_t>(idx)];
}

size_t JsonDoc::keyEnd(const JsonToken &token) const noexcept
{
    return findStringEnd(text_, token.keyStart);
}

int32_t JsonDoc::root() const noexcept
{
    return tokens_.empty() ? kJsonNoToken : 0;
}

size_t JsonDoc::tokenCount() const noexcept
{
    return tokens_.size();
}

bool JsonDoc::typeOf(int32_t idx, JsonType &type) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr) {
        return false;
    }
    type = token->type;
    return true;
}

std::string_view JsonDoc::raw(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    return token == nullptr ? std::string_view{} : slice(text_, token->start, token->end);
}

std::string_view JsonDoc::keyRaw(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr || (token->flags & JsonToken::kFlagHasKey) == 0U) {
        return {};
    }
    return slice(text_, token->keyStart, keyEnd(*token));
}

size_t JsonDoc::childCount(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    return token == nullptr ? 0U : token->size;
}

int32_t JsonDoc::firstChild(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr || token->size == 0U) {
        return kJsonNoToken;
    }
    return idx + 1; // 非空容器的第一个子项紧随其后
}

int32_t JsonDoc::nextSibling(int32_t idx, int32_t parent) const noexcept
{
    const JsonToken *token = at(idx);
    const JsonToken *owner = at(parent);
    if (token == nullptr || owner == nullptr || idx <= parent || token->next >= owner->next) {
        return kJsonNoToken;
    }
    return static_cast<int32_t>(token->next); // next < 65535，放得进 int32_t
}

int32_t JsonDoc::findChild(int32_t objIdx, std::string_view key) const noexcept
{
    const JsonToken *object = at(objIdx);
    if (object == nullptr || object->type != JsonType::kObject) {
        return kJsonNoToken;
    }
    size_t child = static_cast<size_t>(objIdx) + 1; // objIdx 非负
    while (child < object->next) {
        const JsonToken &token = tokens_[child];
        const bool escaped = (token.flags & JsonToken::kFlagKeyEscaped) != 0U;
        if (sameString(slice(text_, token.keyStart, keyEnd(token)), escaped, key, false)) {
            return static_cast<int32_t>(child); // child < 65535，放得进 int32_t
        }
        child = token.next;
    }
    return kJsonNoToken;
}

int32_t JsonDoc::find(std::string_view path) const noexcept
{
    int32_t current = root();
    if (current == kJsonNoToken) {
        return kJsonNoToken;
    }
    size_t pos = 0;
    bool more = !path.empty();
    while (more && current != kJsonNoToken) {
        size_t end = pos;
        while (end < path.size() && path[end] != '.') {
            ++end;
        }
        current = findChild(current, slice(path, pos, end));
        more = end < path.size(); // 末尾的 '.' 之后仍有一个（空）段，按空键查找
        pos = end + 1U;
    }
    return current;
}

bool JsonDoc::isObject(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    return token != nullptr && token->type == JsonType::kObject;
}

bool JsonDoc::isArray(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    return token != nullptr && token->type == JsonType::kArray;
}

bool JsonDoc::isString(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    return token != nullptr && token->type == JsonType::kString;
}

bool JsonDoc::isNull(int32_t idx) const noexcept
{
    const JsonToken *token = at(idx);
    return token != nullptr && token->type == JsonType::kNull;
}

bool JsonDoc::decodeString(int32_t idx, std::span<char> scratch,
                           std::string_view &out) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr || token->type != JsonType::kString) {
        return false;
    }
    const std::string_view text = slice(text_, token->start, token->end);
    if ((token->flags & JsonToken::kFlagEscaped) == 0U) {
        out = text;
        return true;
    }
    return decodeJsonString(text, scratch, out);
}

bool JsonDoc::equalsString(int32_t idx, std::string_view literal) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr || token->type != JsonType::kString) {
        return false;
    }
    return sameString(slice(text_, token->start, token->end),
                      (token->flags & JsonToken::kFlagEscaped) != 0U, literal, false);
}

bool JsonDoc::readUInt32(int32_t idx, uint32_t &out, uint32_t minValue,
                         uint32_t maxValue) const noexcept
{
    const JsonToken *token = at(idx);
    uint64_t value = 0;
    if (token == nullptr || token->type != JsonType::kNumber ||
        !parseDecimal(slice(text_, token->start, token->end), value) || value > UINT32_MAX) {
        return false;
    }
    // value <= UINT32_MAX 已在上面判断，收窄无损。
    const auto narrowed = static_cast<uint32_t>(value);
    if (narrowed < minValue || narrowed > maxValue) {
        return false;
    }
    out = narrowed;
    return true;
}

bool JsonDoc::readInt32(int32_t idx, int32_t &out, int32_t minValue,
                        int32_t maxValue) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr || token->type != JsonType::kNumber) {
        return false;
    }
    std::string_view digits = slice(text_, token->start, token->end);
    const bool negative = !digits.empty() && digits.front() == '-';
    if (negative) {
        digits = slice(digits, 1, digits.size());
    }
    uint64_t magnitude = 0;
    if (!parseDecimal(digits, magnitude) || magnitude > kInt32NegativeMagnitude ||
        (!negative && magnitude >= kInt32NegativeMagnitude)) {
        return false;
    }
    // magnitude <= 2^31，放入 int64_t 无损；取反后落在 int32_t 范围内（上面已排除 +2^31）。
    const int64_t signedValue =
        negative ? -static_cast<int64_t>(magnitude) : static_cast<int64_t>(magnitude);
    if (signedValue < minValue || signedValue > maxValue) {
        return false;
    }
    out = static_cast<int32_t>(signedValue); // 范围已校验在 int32_t 内
    return true;
}

bool JsonDoc::readUInt64(int32_t idx, uint64_t &out, uint64_t minValue,
                         uint64_t maxValue) const noexcept
{
    const JsonToken *token = at(idx);
    uint64_t value = 0;
    if (token == nullptr || token->type != JsonType::kNumber ||
        !parseDecimal(slice(text_, token->start, token->end), value) || value < minValue ||
        value > maxValue) {
        return false;
    }
    out = value;
    return true;
}

bool JsonDoc::readBool(int32_t idx, bool &out) const noexcept
{
    const JsonToken *token = at(idx);
    if (token == nullptr || token->type != JsonType::kBool) {
        return false;
    }
    out = text_[token->start] == 't';
    return true;
}

bool JsonDoc::getString(std::string_view path, std::span<char> scratch,
                        std::string_view &out) const noexcept
{
    return decodeString(find(path), scratch, out);
}

bool JsonDoc::getUInt32(std::string_view path, uint32_t &out, uint32_t minValue,
                        uint32_t maxValue) const noexcept
{
    return readUInt32(find(path), out, minValue, maxValue);
}

bool JsonDoc::getInt32(std::string_view path, int32_t &out, int32_t minValue,
                       int32_t maxValue) const noexcept
{
    return readInt32(find(path), out, minValue, maxValue);
}

bool JsonDoc::getUInt64(std::string_view path, uint64_t &out, uint64_t minValue,
                        uint64_t maxValue) const noexcept
{
    return readUInt64(find(path), out, minValue, maxValue);
}

bool JsonDoc::getBool(std::string_view path, bool &out) const noexcept
{
    return readBool(find(path), out);
}

} // namespace web
