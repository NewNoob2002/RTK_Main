// 解析浏览器请求帧：固定字段与可选的 cmd.args 标量对象，无堆（ws-protocol.md §3、§10）。
// parseRequest 由网页模块任务调用；不阻塞，非 ISR 安全；本文件不分配堆。
// 词法、UTF-8 与重复键检查复用 web_proto/JsonParser.hpp 的流式扫描，本文件只做字段语义。
// 按需诊断复用 cmd 的 name 字段（diag / diag.tasks），由业务层分派。
#include "web_proto/Request.hpp"

#include "web_proto/JsonParser.hpp"

namespace web {
namespace {

constexpr uint32_t kMinRequestId = 1;
constexpr uint32_t kMaxRequestId = 65535;
constexpr uint32_t kDecimalBase = 10U;
constexpr uint32_t kPositiveInt32Limit = 2147483647U;
constexpr uint32_t kNegativeInt32Limit = 2147483648U;
// 最短成员为 `"a":0,`（6 字节），故 1024 B 帧的成员数有上界；用它给重复检查定界，
// 保证未知扩展字段不会因数量被拒绝（协议 §1：未知键忽略）。
constexpr size_t kMinMemberBytes = 6;
constexpr size_t kMaxMembers = kMaxFrameBytes / kMinMemberBytes + 1;

/**
 * @brief  判断字符是否属于协议 §1 的成员名字符集。
 * @param  c: 待判断字符。
 * @retval true  小写字母、数字、`.` 或 `_`
 * @retval false 其余字符（大写、空白、转义符、非 ASCII）
 */
bool isNameChar(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_';
}

/**
 * @brief  判断整数原文是否在 int32 范围内（协议 §1：整数限 int32）。
 * @param  token: 数字原文（已含可选负号，已通过词法校验，无前导零）。
 * @retval true  可表示为 int32
 * @retval false 两侧越界
 * @note   不写输出；"-0" 视为 0（JSON 合法，未知字段无需特殊对待）。
 */
bool isInt32Text(std::string_view token) noexcept
{
    size_t pos = 0;
    bool negative = false;
    if (token.front() == '-') {
        negative = true;
        pos = 1;
    }
    const uint32_t limit = negative ? kNegativeInt32Limit : kPositiveInt32Limit;
    uint32_t magnitude = 0;
    for (; pos < token.size(); ++pos) {
        // 调用方已排除小数与指数，此处只剩数字，digit 范围 0..9。
        const auto digit = static_cast<uint32_t>(token[pos] - '0');
        if (magnitude > (limit - digit) / kDecimalBase) {
            return false;
        }
        magnitude = magnitude * kDecimalBase + digit;
    }
    return true;
}

/**
 * @brief  判断数字原文是否带小数或指数（本协议只接受整数）。
 * @param  token: 数字原文。
 * @retval true  含 `.`、`e` 或 `E`
 * @retval false 纯整数
 */
bool hasFractionOrExponent(std::string_view token) noexcept
{
    for (const char c : token) {
        if (c == '.' || c == 'e' || c == 'E') {
            return true;
        }
    }
    return false;
}

} // namespace

/**
 * @brief  单帧解析器：流式扫描回调驱动，字段视图指向输入帧或 Request 的解码缓冲。
 * @note   只由 parseRequest 在网页模块任务内创建；不保存跨调用状态。
 */
class Parser final {
public:
    /**
     * @brief  绑定输入帧与输出请求。
     * @param  frame: 待解析文本；调用期间必须保持有效且不变。
     * @param[out] out: 输出请求；解析期间由本对象独占写入。
     */
    Parser(std::span<const char> frame, Request &out) noexcept
        : text_(frame.data(), frame.size()), out_(&out)
    {}

    /**
     * @brief  解析整帧并校验字段组合。
     * @retval kNone     成功；out 的字段有效
     * @retval kTooLong  帧超过 kMaxFrameBytes
     * @retval kBadJson  非法 UTF-8、语法/结构/字段类型/缺字段/未知 t/重复键/非法成员名
     * @retval kBadValue id 不在 1..65535
     * @note   任何失败都清空 out（含 kTooLong），避免调用方误用上一条请求的视图；不阻塞、不分配堆。
     */
    [[nodiscard]] ErrorCode parse() noexcept
    {
        resetOut();
        if (text_.size() > kMaxFrameBytes) {
            return ErrorCode::kTooLong;
        }
        // 先校验整体编码，保持"非法 UTF-8 一律 kBadJson"的旧优先级。
        if (!isValidUtf8(text_)) {
            return ErrorCode::kBadJson;
        }
        const ErrorCode err = parseFrame();
        if (err != ErrorCode::kNone) {
            resetOut();
        }
        return err;
    }

private:
    /**
     * @brief  扫描整帧并在成功后确认请求完整。
     * @retval kNone    结构与字段完整
     * @retval kBadJson 词法、结构、重复键或字段错误
     * @retval kBadValue id 越界（回调中途报告，先于后续文法错误）
     * @note   `\uXXXX` 保持被拒绝（allowUnicodeEscape=false），与旧协议一致。
     */
    [[nodiscard]] ErrorCode parseFrame() noexcept
    {
        const JsonOptions options{
            .allowUnicodeEscape = false, .rejectDuplicateKeys = true, .maxDepth = 1};
        const JsonParseStatus status =
            scanFlatObject(text_, options, nameStart_, &Parser::onMember, this, "args");
        if (status == JsonParseStatus::kAborted) {
            return abortCode_;
        }
        if (status != JsonParseStatus::kOk) {
            return ErrorCode::kBadJson;
        }
        const auto result = finishRequest();
        if (result != ErrorCode::kNone || out_->args.empty()) {
            return result;
        }
        // 外层已扫完，复用同一组键偏移来检查 args 内部。
        const auto argsStatus = scanFlatObject(out_->args, JsonOptions{}, nameStart_, &onArg, this);
        return argsStatus == JsonParseStatus::kOk ? ErrorCode::kNone : ErrorCode::kBadJson;
    }

    /**
     * @brief  scanFlatObject 的成员回调：校验成员名并分派到字段解析。
     * @param  context: Parser 指针。
     * @param  member: 已通过词法与重复检查的成员。
     * @retval true  继续扫描
     * @retval false 中止，错误码已记录在 abortCode_
     */
    static bool onMember(void *context, const JsonMember &member) noexcept
    {
        // context 由 parseFrame 传入，必为 Parser 指针。
        auto *self = static_cast<Parser *>(context);
        self->abortCode_ = self->handleMember(member);
        return self->abortCode_ == ErrorCode::kNone;
    }

    /** @brief 校验 args 成员的名称和标量语法。 @param context: 当前解析器。 @param member: 已扫描的成员。 @retval 可接受时为真。 */
    static bool onArg(void *context, const JsonMember &member) noexcept
    {
        // context 由 parseFrame 传入，必为 Parser 指针。
        const auto *self = static_cast<Parser *>(context);
        return self->isProtocolName(member.key) &&
               (member.type == JsonType::kString || member.type == JsonType::kBool ||
                (member.type == JsonType::kNumber && !hasFractionOrExponent(member.value)));
    }

    /**
     * @brief  处理一个成员：成员名字符集、已知字段与未知字段的标量规则。
     * @param  member: 当前成员。
     * @retval kNone     接受
     * @retval kBadJson  非法成员名、类型不符、重复字段或未知字段不是 int32/字符串/布尔
     * @retval kBadValue id 越界
     */
    [[nodiscard]] ErrorCode handleMember(const JsonMember &member) noexcept
    {
        if (!isProtocolName(member.key)) {
            return ErrorCode::kBadJson;
        }
        if (member.key == "t") {
            return parseType(member);
        }
        if (member.key == "id") {
            return parseId(member);
        }
        if (member.key == "key") {
            return parseTextField(member, hasKey_, out_->key);
        }
        if (member.key == "value") {
            return parseTextField(member, hasValue_, out_->value);
        }
        if (member.key == "name") {
            return parseTextField(member, hasName_, out_->name);
        }
        if (member.key == "token") {
            return parseTextField(member, hasToken_, out_->token);
        }
        if (member.key == "args") {
            if (member.type == JsonType::kObject) {
                out_->args = member.value;
                return ErrorCode::kNone;
            }
            hasScalarArgs_ = true;
        }
        return skipUnknown(member) ? ErrorCode::kNone : ErrorCode::kBadJson;
    }

    /**
     * @brief  解析 `t` 字段并识别请求类型。
     * @param  member: `t` 成员。
     * @retval kNone    已知类型
     * @retval kBadJson 非字符串、未知类型或重复字段
     */
    [[nodiscard]] ErrorCode parseType(const JsonMember &member) noexcept
    {
        if (hasT_) {
            return ErrorCode::kBadJson;
        }
        std::string_view text{};
        if (!decodeText(member, text)) {
            return ErrorCode::kBadJson;
        }
        if (text == "set") {
            out_->type = RequestType::kSet;
        } else if (text == "cmd") {
            out_->type = RequestType::kCmd;
        } else if (text == "unlock") {
            out_->type = RequestType::kUnlock;
        } else {
            return ErrorCode::kBadJson;
        }
        hasT_ = true;
        return ErrorCode::kNone;
    }

    /**
     * @brief  解析 `id` 字段（1..65535 的 JSON 整数）。
     * @param  member: `id` 成员。
     * @retval kNone     范围内
     * @retval kBadJson  不是整数、带小数/指数或重复字段（前导零由词法层先行拒绝）
     * @retval kBadValue 负值、0 或超过 65535
     */
    [[nodiscard]] ErrorCode parseId(const JsonMember &member) noexcept
    {
        if (hasId_ || member.type != JsonType::kNumber || hasFractionOrExponent(member.value)) {
            return ErrorCode::kBadJson;
        }
        if (member.value.front() == '-') {
            return ErrorCode::kBadValue;
        }
        uint32_t value = 0;
        for (const char c : member.value) {
            // 词法层已保证只含 '0'..'9'；digit 范围 0..9。
            const uint32_t digit = static_cast<uint32_t>(c - '0');
            if (value > (kMaxRequestId - digit) / kDecimalBase) {
                return ErrorCode::kBadValue;
            }
            value = value * kDecimalBase + digit;
        }
        if (value < kMinRequestId) {
            return ErrorCode::kBadValue;
        }
        // 上面已保证 1..65535，窄化到 uint16_t 安全。
        out_->id = static_cast<uint16_t>(value);
        hasId_ = true;
        return ErrorCode::kNone;
    }

    /**
     * @brief  解析一个字符串字段并记录已出现。
     * @param  member: 成员。
     * @param  seen: 该字段是否已出现的标志；成功后置 true。
     * @param[out] field: 输出视图；成功时指向输入帧或解码缓冲。
     * @retval kNone    成功
     * @retval kBadJson 非字符串、重复字段或解码缓冲不足
     */
    [[nodiscard]] ErrorCode parseTextField(const JsonMember &member, bool &seen,
                                           std::string_view &field) noexcept
    {
        if (seen) {
            return ErrorCode::kBadJson;
        }
        std::string_view text{};
        if (!decodeText(member, text)) {
            return ErrorCode::kBadJson;
        }
        field = text;
        seen = true;
        return ErrorCode::kNone;
    }

    /**
     * @brief  判断未知字段的值是否可忽略（字符串、int32 整数、true/false）。
     * @param  member: 未知成员。
     * @retval true  可忽略
     * @retval false 对象、数组、null、浮点、越界整数
     */
    [[nodiscard]] bool skipUnknown(const JsonMember &member) const noexcept
    {
        switch (member.type) {
        case JsonType::kString:
        case JsonType::kBool:
            return true;
        case JsonType::kNumber:
            return !hasFractionOrExponent(member.value) && isInt32Text(member.value);
        case JsonType::kNull:
        case JsonType::kObject:
        case JsonType::kArray:
        default:
            return false;
        }
    }

    /**
     * @brief  校验组合字段并确认请求完整。
     * @retval kNone    类型与必需字段齐全
     * @retval kBadJson 缺 t/id 或缺少类型对应的字段
     */
    [[nodiscard]] ErrorCode finishRequest() noexcept
    {
        if (!hasT_ || !hasId_ || (!out_->args.empty() && out_->type != RequestType::kCmd)) {
            return ErrorCode::kBadJson;
        }
        switch (out_->type) {
        case RequestType::kSet:
            return hasKey_ && hasValue_ ? ErrorCode::kNone : ErrorCode::kBadJson;
        case RequestType::kCmd:
            return hasName_ && !hasScalarArgs_ ? ErrorCode::kNone : ErrorCode::kBadJson;
        case RequestType::kUnlock:
            return hasToken_ ? ErrorCode::kNone : ErrorCode::kBadJson;
        default:
            return ErrorCode::kBadJson;
        }
    }

    /**
     * @brief  判断成员名是否属于协议 §1 的字符集（小写 ASCII、数字、`.`、`_`，非空）。
     * @param  name: 成员名原文（不含引号）。
     * @retval true  合法
     * @retval false 空名、大写、转义符、空白或非 ASCII
     * @note   成员名不允许转义，因此其原文即解码结果。
     */
    [[nodiscard]] bool isProtocolName(std::string_view name) const noexcept
    {
        if (name.empty()) {
            return false;
        }
        for (const char c : name) {
            if (!isNameChar(c)) {
                return false;
            }
        }
        return true;
    }

    /**
     * @brief  取字符串成员的解码值；有转义时解码到 Request 的解码缓冲。
     * @param  member: 成员（类型须为字符串）。
     * @param[out] text: 输出视图；无转义时直接指向输入帧。
     * @retval true  成功
     * @retval false 非字符串或解码缓冲不足
     */
    [[nodiscard]] bool decodeText(const JsonMember &member, std::string_view &text) noexcept
    {
        if (member.type != JsonType::kString) {
            return false;
        }
        if (!member.valueEscaped) {
            text = member.value;
            return true;
        }
        const std::span<char> rest(out_->decoded_.data() + out_->decodedSize_,
                                   Request::kDecodedCapacity - out_->decodedSize_);
        if (!decodeJsonString(member.value, rest, text)) {
            return false;
        }
        out_->decodedSize_ += text.size();
        return true;
    }

    /**
     * @brief  清空输出请求的字段与解码缓冲。
     * @note   不释放资源；使失败时调用方看不到半成品视图。
     */
    void resetOut() noexcept
    {
        out_->type = RequestType::kSet;
        out_->id = 0;
        out_->key = {};
        out_->value = {};
        out_->name = {};
        out_->token = {};
        out_->args = {};
        out_->decodedSize_ = 0;
    }

    std::string_view text_;
    Request *out_;
    // 重复键检查的成员名偏移暂存；容量由帧长上界给出，正常帧不会因成员过多失败。
    std::array<uint16_t, kMaxMembers> nameStart_{};
    ErrorCode abortCode_ = ErrorCode::kNone;
    bool hasT_ = false;
    bool hasId_ = false;
    bool hasKey_ = false;
    bool hasValue_ = false;
    bool hasName_ = false;
    bool hasToken_ = false;
    bool hasScalarArgs_ = false;
};

ErrorCode parseRequest(std::span<const char> frame, Request &out) noexcept
{
    Parser parser(frame, out);
    return parser.parse();
}

} // namespace web
