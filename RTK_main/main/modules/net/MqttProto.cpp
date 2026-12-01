// MQTT N3a 线路 JSON；kNet 单线程，无分配。仅接收受限长度和嵌套深度的请求。
#include "modules/net/MqttProto.hpp"

#include <algorithm>
#include <charconv>

#include "cellular/AtParse.hpp"
#include "web_proto/Writer.hpp"

namespace app::mqtt {
namespace {

constexpr uint8_t kBadRequest = 1U;
constexpr uint8_t kUnsupported = 2U;
constexpr uint8_t kBusy = 5U;
constexpr unsigned kMaxJsonDepth = 6U;
constexpr size_t kUnicodeEscapeSize = 6U;
constexpr size_t kQuotedMinLength = 3U;
constexpr float kTenth = 0.1F;

// NOLINTBEGIN(readability-magic-numbers): RFC 3629 的 UTF-8 首字节及边界值。
/** @brief 在已取首字节后验证 UTF-8 延续字节。 @param input: 输入。 @param pos: 下一个字符位置。 @param lead: 首字节。 @retval 是有效标量。 @note 纯函数。 */
bool utf8Tail(std::string_view input, size_t &pos, unsigned lead) noexcept
{
    unsigned n = 0U;
    unsigned low = 0x80U;
    unsigned high = 0xbfU;
    if (lead >= 0xc2U && lead <= 0xdfU) {
        n = 1U;
    } else if (lead >= 0xe0U && lead <= 0xefU) {
        n = 2U;
        low = lead == 0xe0U ? 0xa0U : low;   // 排除过长编码。
        high = lead == 0xedU ? 0x9fU : high; // 排除代理项。
    } else if (lead >= 0xf0U && lead <= 0xf4U) {
        n = 3U;
        low = lead == 0xf0U ? 0x90U : low;
        high = lead == 0xf4U ? 0x8fU : high;
    }
    if (n == 0U || n > input.size() - pos) {
        return false;
    }
    const auto first = static_cast<unsigned char>(input[pos++]);
    if (first < low || first > high) {
        return false;
    }
    for (unsigned i = 1U; i < n; ++i) {
        const auto ch = static_cast<unsigned char>(input[pos++]);
        if (ch < 0x80U || ch > 0xbfU) {
            return false;
        }
    }
    return true;
}
// NOLINTEND(readability-magic-numbers)

class Json final {
public:
    std::string_view input{};
    size_t pos = 0U;

    /** @brief 跳过 JSON 空白。 @note 仅解析上下文。 */
    void spaces() noexcept
    {
        pos = input.find_first_not_of(" \r\n\t", pos);
        if (pos == std::string_view::npos) {
            pos = input.size();
        }
    }

    /** @brief 查看下一字符。 @retval 字符，结束时为零。 @note 仅解析上下文。 */
    char peek() noexcept
    {
        spaces();
        return pos < input.size() ? input[pos] : '\0';
    }

    /** @brief 消费指定符号。 @param ch: 期望符号。 @retval 已匹配。 @note 仅解析上下文。 */
    bool take(char ch) noexcept
    {
        if (peek() != ch || pos == input.size()) {
            return false;
        }
        ++pos;
        return true;
    }

    /** @brief 验证字符串语法并跳过。 @retval 已读完整字符串。 @note 仅解析上下文。 */
    bool string() noexcept
    {
        if (!take('"')) {
            return false;
        }
        while (pos < input.size()) {
            const char c = input[pos++];
            if (c == '"') {
                return true;
            }
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 0x20U || (byte >= 0x80U && !utf8Tail(input, pos, byte))) {
                return false;
            }
            if (c == '\\' && !escape()) {
                return false;
            }
        }
        return false;
    }

    /** @brief 验证 JSON 字符串转义。 @retval 转义完整且有效。 @note 仅解析上下文。 */
    bool escape() noexcept
    {
        if (pos == input.size()) {
            return false;
        }
        const char ch = input[pos++];
        if (ch != 'u') {
            return std::string_view{"\"\\/bfnrt"}.find(ch) != input.npos;
        }
        constexpr std::string_view kHex = "0123456789abcdefABCDEF";
        for (size_t i = 0U; i < kUnicodeEscapeSize - 2U; ++i) {
            if (pos == input.size() || kHex.find(input[pos]) == kHex.npos) {
                return false;
            }
            ++pos;
        }
        return true;
    }

    /** @brief 消费一个十进制数字序列。 @retval 至少有一个数字。 @note 仅解析上下文。 */
    bool digits() noexcept
    {
        const auto start = pos;
        while (pos < input.size() && input[pos] >= '0' && input[pos] <= '9') {
            ++pos;
        }
        return pos != start;
    }

    /** @brief 消费符合 JSON 文法的数字。 @retval 数字有效。 @note 仅解析上下文。 */
    bool number() noexcept
    {
        if (pos < input.size() && input[pos] == '-') {
            ++pos;
        }
        if (pos < input.size() && input[pos] == '0') {
            ++pos;
        } else if (!digits()) {
            return false;
        }
        if (pos < input.size() && input[pos] == '.') {
            ++pos;
            if (!digits()) {
                return false;
            }
        }
        if (pos < input.size() && (input[pos] == 'e' || input[pos] == 'E')) {
            ++pos;
            if (pos < input.size() && (input[pos] == '+' || input[pos] == '-')) {
                ++pos;
            }
            return digits();
        }
        return true;
    }

    /** @brief 验证并跳过一个值。 @param depth: 容器深度。 @retval 已读完整值。 @note 仅解析上下文。 */
    bool value(unsigned depth) noexcept
    {
        const char ch = peek();
        if (ch == '"') {
            return string();
        }
        if (ch == '{' || ch == '[') {
            const char end = ch == '{' ? '}' : ']';
            ++pos;
            if (depth == kMaxJsonDepth) {
                return false;
            }
            if (take(end)) {
                return true;
            }
            do {
                if ((ch == '{' && (!string() || !take(':'))) || !value(depth + 1U)) {
                    return false;
                }
            } while (take(','));
            return take(end);
        }
        for (const std::string_view literal : {"true", "false", "null"}) {
            if (cellular::subview(input, pos).starts_with(literal)) {
                pos += literal.size();
                return true;
            }
        }
        return number();
    }

    /** @brief 枚举已完成验证的顶层成员并保留损坏前已知的字段。 @param member: 字段观察函数。 @retval 整体 JSON 完整。 @note 仅解析上下文。 */
    template <typename Fn> bool object(Fn member) noexcept
    {
        if (!take('{')) {
            return false;
        }
        if (!take('}')) {
            do {
                static_cast<void>(peek());
                const auto start = pos;
                if (!string()) {
                    return false;
                }
                const auto key = cellular::subview(input, start, pos - start);
                if (!take(':')) {
                    return false;
                }
                static_cast<void>(peek());
                const auto from = pos;
                if (!value(1U)) {
                    return false;
                }
                const auto field = cellular::subview(input, from, pos - from);
                const char next = peek();
                if (next != ',' && next != '}' && pos != input.size()) {
                    return false; // 禁止从无效标记提取数字前缀。
                }
                member(key, field);
            } while (take(','));
            if (!take('}')) {
                return false;
            }
        }
        spaces();
        return pos == input.size();
    }
};

/** @brief 识别 ASCII 协议字段，支持 Unicode 转义。 @param token: 已校验 JSON 字符串。 @param expected: ASCII 字面量。 @retval 字符串相等。 @note 纯函数。 */
bool equals(std::string_view token, std::string_view expected) noexcept
{
    if (!token.starts_with('"') || token.size() < 2U) {
        return false;
    }
    auto raw = cellular::subview(token, 1U, token.size() - 2U);
    for (const char ch : expected) {
        if (raw.empty()) {
            return false;
        }
        if (raw.starts_with("\\u")) {
            unsigned decoded = 0U;
            const auto digits = cellular::subview(raw, 2U, kUnicodeEscapeSize - 2U);
            const auto [end, ec] = std::from_chars(digits.begin(), digits.end(), decoded, 16);
            if (ec != std::errc{} || end != digits.end() ||
                decoded != static_cast<unsigned char>(ch)) {
                return false;
            }
            raw.remove_prefix(kUnicodeEscapeSize);
        } else {
            if (raw.front() != ch) {
                return false;
            }
            raw.remove_prefix(1U);
        }
    }
    return raw.empty();
}

/** @brief 解析完整无符号整数。 @param text: 数字字面量。 @param out: 整数。 @retval 数字可表示。 @note 纯函数。 */
bool readUInt(std::string_view text, uint32_t &out) noexcept
{
    if (text.empty()) {
        return false;
    }
    const auto [end, ec] = std::from_chars(text.begin(), text.end(), out);
    return ec == std::errc{} && end == text.end();
}

/** @brief 读取旧版 warning 的非负十进制精度字符串。 @param token: 已校验 JSON 字符串。 @param out: 精度值。 @retval 值合法且可表示。 @note 纯函数。 */
bool readPrecision(std::string_view token, float &out) noexcept
{
    if (!token.starts_with('"') || token.size() < kQuotedMinLength) {
        return false;
    }
    const auto text = cellular::subview(token, 1U, token.size() - 2U);
    const auto point = text.find('.');
    uint32_t whole = 0U;
    if (!readUInt(cellular::subview(text, 0U, point), whole)) {
        return false;
    }
    float fractional = 0.0F;
    if (point != text.npos) {
        const auto tail = cellular::subview(text, point + 1U);
        if (tail.empty()) {
            return false;
        }
        for (auto it = tail.rbegin(); it != tail.rend(); ++it) {
            const char digit = *it;
            if (digit < '0' || digit > '9') {
                return false;
            }
            fractional = (fractional + static_cast<float>(digit - '0')) * kTenth;
        }
    }
    out = static_cast<float>(whole) + fractional;
    return true;
}

} // namespace

bool decodeWarning(std::string_view json, uint32_t now, Warning &out) noexcept
{
    if (json.size() > kRxBytes) {
        return false;
    }
    std::string_view params;
    bool duplicate = false;
    if (!Json{json}.object([&](auto key, auto value) {
            if (equals(key, "params")) {
                duplicate = !params.empty();
                params = value;
            }
        }) ||
        duplicate || params.empty()) {
        return false;
    }
    Warning next{.receivedMs = now, .present = true};
    bool warningSeen = false;
    bool precisionSeen = false;
    bool precision = false;
    const bool valid = Json{params}.object([&](auto key, auto value) {
        if (equals(key, "warning")) {
            duplicate |= warningSeen;
            warningSeen = true;
            next.value = equals(value, "1") ? 1U : equals(value, "2") ? 2U : 0U;
        } else if (equals(key, "warning_precision")) {
            duplicate |= precisionSeen;
            precisionSeen = true;
            precision = readPrecision(value, next.precision);
        }
    });
    if (!valid || duplicate || next.value == 0U || !precision) {
        return false;
    }
    out = next;
    return true;
}

std::string_view telemetry(web::JsonWriter &w, std::span<char> out, std::string_view sn,
                           std::string_view gga, uint8_t alarm) noexcept
{
    while (!gga.empty() && (gga.back() == '\r' || gga.back() == '\n')) {
        gga.remove_suffix(1U);
    }
    w.clear();
    constexpr std::array<std::string_view, 3U> kAlarm{"0", "1", "2"};
    if (w.beginObject() && (gga.empty() || w.writeString("gga", gga)) &&
        w.writeString("warn_status", kAlarm[alarm < kAlarm.size() ? alarm : 0U]) &&
        w.writeString("client_id", sn) && w.endObject()) {
        return {out.data(), w.finish(out)};
    }
    return {};
}

std::string_view event(web::JsonWriter &w, std::span<char> out, std::string_view version,
                       uint32_t downSeconds) noexcept
{
    w.clear();
    if (w.beginObject() && w.writeUInt("v", 1U) &&
        (version.empty() ? w.writeString("ev", "net") && w.writeUInt("since_s", downSeconds)
                         : w.writeString("ev", "boot") && w.writeUInt("set_ver", 0U) &&
                               w.writeString("fw", version)) &&
        w.endObject()) {
        return {out.data(), w.finish(out)};
    }
    return {};
}

/** @brief 校验请求并生成或重发缓存应答。 @param w: 编码暂存。 @param json: 线路 JSON。 @param device: 状态快照。 @param isWrite: 写操作分类。 @retval 应答，空表示丢弃或异步处理。 @note 仅 kNet。 */
std::string_view Requests::handle(web::JsonWriter &w, std::string_view json, DeviceState device,
                                  bool (*isWrite)(std::string_view) noexcept) noexcept
{
    if (json.size() > kRxBytes) {
        return {};
    }
    // 收集字段后再执行，避免字段顺序或重复键改变操作语义。
    constexpr std::array<std::string_view, 4U> kFields{"id", "v", "op", "args"};
    std::array<std::string_view, kFields.size()> fields{};
    bool duplicate = false;
    bool idDuplicate = false;
    const bool valid = Json{json}.object([&](auto key, auto value) {
        const auto match = std::find_if(kFields.begin(), kFields.end(),
                                        [&](auto name) { return equals(key, name); });
        if (match != kFields.end()) {
            // match 来源于 kFields，且已排除 end()，差值在 0..3 内。
            const auto index = static_cast<size_t>(match - kFields.begin());
            duplicate |= !fields[index].empty();
            idDuplicate |= index == 0U && !fields[0].empty();
            fields[index] = value;
        }
    });
    const auto &[idField, vField, op, args] = fields;
    uint32_t id = 0U;
    if (idDuplicate || !readUInt(idField, id)) {
        return {};
    }
    for (const auto &entry : cache_) {
        if (entry.size != 0U && entry.id == id) {
            return {entry.json.data(), entry.size};
        }
    }
    if (writing_ && id == writeId_) {
        return {};
    }
    uint32_t version = 0U;
    if (!valid || duplicate || !readUInt(vField, version) || !args.starts_with('{') ||
        !op.starts_with('"')) {
        return cache(w, id, kBadRequest, {}, device);
    }
    if (version != 1U) {
        return cache(w, id, kUnsupported, {}, device);
    }
    if (equals(op, "dev.caps") || equals(op, "dev.status")) {
        return cache(w, id, 0U, op, device);
    }
    if (isWrite == nullptr || !isWrite(cellular::subview(op, 1U, op.size() - 2U))) {
        return cache(w, id, kUnsupported, {}, device);
    }
    if (writing_) {
        return cache(w, id, kBusy, {}, device);
    }
    writeId_ = id;
    writing_ = true;
    return {};
}

void Requests::clear() noexcept
{
    for (auto &entry : cache_) {
        entry.size = 0U;
    }
    next_ = 0U;
    writing_ = false;
}

bool Requests::activeWrite(uint32_t &id) const noexcept
{
    id = writeId_;
    return writing_;
}

std::string_view Requests::completeWrite(web::JsonWriter &w, uint8_t code) noexcept
{
    if (!writing_) {
        return {};
    }
    writing_ = false;
    return cache(w, writeId_, code, {}, {});
}

std::string_view Requests::cache(web::JsonWriter &w, uint32_t id, uint8_t code, std::string_view op,
                                 DeviceState device) noexcept
{
    auto &entry = cache_[next_];
    w.clear();
    constexpr std::array<std::string_view, 10U> kMessages{
        "ok",   "BAD_REQUEST",  "UNSUPPORTED",    "OUT_OF_RANGE", "CRC_MISMATCH",
        "BUSY", "STORAGE_FAIL", "NOT_AUTHORIZED", "TXN_INVALID",  "VERSION_CONFLICT"};
    constexpr std::array<int32_t, 1U> kVersion{1};
    const bool header = code < kMessages.size() && w.beginObject() && w.writeUInt("v", 1U) &&
                        w.writeUInt("id", id) && w.writeUInt("code", code) &&
                        w.writeString("msg", kMessages[code]) && w.beginNested("data");
    const bool data = equals(op, "dev.caps")
                          ? w.writeUInt("slots", 0U) && w.writeUInt("max_points", 0U) &&
                                w.writeUInt("types", 0U) && w.writeUInt("sounds", 0U) &&
                                w.writeIntArray("proto", kVersion)
                      : equals(op, "dev.status")
                          ? w.writeString("net", "online") && w.writeString("fix", device.fix) &&
                                w.writeUInt("set_ver", 0U) && w.writeUInt("alarm", device.alarm)
                          : true;
    entry.size = 0U;
    if (!header || !data || !w.endNested() || !w.endObject()) {
        return {};
    }
    entry.id = id;
    entry.size = w.finish(entry.json);
    next_ = (next_ + 1U) % cache_.size();
    return {entry.json.data(), entry.size};
}

} // namespace app::mqtt
