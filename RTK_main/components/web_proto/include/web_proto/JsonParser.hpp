// 零分配 JSON 解析器：严格 RFC 8259 + RFC 3629，token 数组由调用方提供（docs/tasks/JSON1）。
// 纯 C++20、无 IDF/FreeRTOS 头、不分配堆、不抛异常、不递归；本头所有函数均可重入，
// 不持有全局状态，任意任务调用均可（不可在 ISR 中处理超长输入，耗时与输入长度成正比）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace web {

/** 单个 JsonToken 的字节数上限（卡片要求 <= 12 B）。 */
inline constexpr size_t kJsonTokenBytes = 12;
/** 解析器支持的最大输入字节数；token 偏移用 uint16_t 存放。 */
inline constexpr size_t kMaxJsonInputBytes = 65535;
/** 容器嵌套深度的绝对上限（根容器为第 1 层）；JsonOptions::maxDepth 超过时按此截断。 */
inline constexpr uint8_t kMaxJsonDepth = 16;
/** JsonDoc 查询接口返回的"无此 token"索引。 */
inline constexpr int32_t kJsonNoToken = -1;

/** JSON 值类型。 */
enum class JsonType : uint8_t { kObject, kArray, kString, kNumber, kBool, kNull };

/** 解析结果；kAborted 仅由 scanFlatObject 的回调拒绝时返回。 */
enum class JsonParseStatus : uint8_t {
    kOk,
    kSyntaxError,
    kDuplicateKey,
    kDepthExceeded,
    kTokenOverflow,
    kInvalidUtf8,
    kAborted,
};

/** 解析选项。 */
struct JsonOptions {
    bool allowUnicodeEscape = true;  ///< false 时 `\uXXXX` 视为语法错误（WS 请求保持旧规则）。
    bool rejectDuplicateKeys = true; ///< 同一对象内键重复（含转义后等价）即失败。
    uint8_t maxDepth = 8;            ///< 容器最大嵌套层数（根为第 1 层），上限 kMaxJsonDepth。
};

/**
 * 紧凑 token（12 B）：每个 JSON 值一个 token，对象成员不另设键 token，
 * 键的位置记在其值 token 上。解析后只读，字段语义仅通过 JsonDoc 访问。
 */
struct JsonToken {
    static constexpr uint8_t kFlagEscaped = 1U;    ///< 字符串值含转义。
    static constexpr uint8_t kFlagHasKey = 2U;     ///< 值属于对象成员，keyStart 有效。
    static constexpr uint8_t kFlagKeyEscaped = 4U; ///< 成员名含转义。

    uint16_t start = 0;    ///< 字符串为内部文本起点（不含引号），其余为原文起点。
    uint16_t end = 0;      ///< 对应的结束偏移（不含）。
    uint16_t keyStart = 0; ///< 成员名内部文本起点（不含引号），键终点由扫描闭合引号得到。
    uint16_t next = 0;     ///< 子树之后的第一个 token 索引；标量为自身索引 + 1。
    uint16_t size = 0;     ///< 容器的直接子项个数；标量为 0。
    JsonType type = JsonType::kNull;
    uint8_t flags = 0;
};
static_assert(sizeof(JsonToken) <= kJsonTokenBytes, "JsonToken 必须不大于 12 B");

/**
 * 解析后的只读文档视图：持有输入文本与 token 数组的引用，二者须在文档使用期间保持有效。
 * 所有索引参数均为 token 索引（根为 0）；非法索引一律按"不存在"处理，不越界。
 */
class JsonDoc final {
public:
    /** 构造空文档；任何查询都返回不存在。 */
    constexpr JsonDoc() noexcept = default;

    /**
     * @brief  根 token 索引。
     * @retval 0  文档有效
     * @retval kJsonNoToken 空文档
     * @note   纯函数，可重入。
     */
    [[nodiscard]] int32_t root() const noexcept;

    /**
     * @brief  已使用的 token 数量。
     * @retval token 个数
     * @note   纯函数，可重入。
     */
    [[nodiscard]] size_t tokenCount() const noexcept;

    /**
     * @brief  取 token 类型。
     * @param  idx: token 索引。
     * @param[out] type: 输出类型。
     * @retval true  索引有效
     * @retval false 索引无效，type 不变
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool typeOf(int32_t idx, JsonType &type) const noexcept;

    /**
     * @brief  取原文：字符串为内部文本（不含引号、转义未展开），其余为完整原文。
     * @param  idx: token 索引。
     * @retval 指向输入文本的视图；索引无效返回空视图
     * @note   纯函数，可重入；不拷贝。
     */
    [[nodiscard]] std::string_view raw(int32_t idx) const noexcept;

    /**
     * @brief  取对象成员名的原文（不含引号、转义未展开）。
     * @param  idx: 对象成员值的 token 索引。
     * @retval 成员名视图；非对象成员或索引无效返回空视图
     * @note   纯函数，可重入。
     */
    [[nodiscard]] std::string_view keyRaw(int32_t idx) const noexcept;

    /**
     * @brief  容器的直接子项个数。
     * @param  idx: 容器 token 索引。
     * @retval 子项个数；非容器或索引无效返回 0
     * @note   纯函数，可重入。
     */
    [[nodiscard]] size_t childCount(int32_t idx) const noexcept;

    /**
     * @brief  容器的第一个子项。
     * @param  idx: 容器 token 索引。
     * @retval 子项索引；空容器、非容器或索引无效返回 kJsonNoToken
     * @note   纯函数，可重入。
     */
    [[nodiscard]] int32_t firstChild(int32_t idx) const noexcept;

    /**
     * @brief  同一容器内的下一个兄弟（O(1) 跳过子树）。
     * @param  idx: 当前子项索引。
     * @param  parent: 其所在容器索引。
     * @retval 兄弟索引；已是最后一个或参数无效返回 kJsonNoToken
     * @note   纯函数，可重入。
     */
    [[nodiscard]] int32_t nextSibling(int32_t idx, int32_t parent) const noexcept;

    /**
     * @brief  按键名查找对象的直接成员。
     * @param  objIdx: 对象 token 索引。
     * @param  key: 期望键名（UTF-8，原样比较）；文档里的键按转义解码后比较，`id` 等价于 `id`。
     * @retval 成员值的 token 索引；不存在或 objIdx 不是对象返回 kJsonNoToken
     * @note   纯函数，可重入；O(成员数)。
     */
    [[nodiscard]] int32_t findChild(int32_t objIdx, std::string_view key) const noexcept;

    /**
     * @brief  按点分路径查找，如 `args.slot`；每段都是对象键，不支持数组下标。
     * @param  path: 路径；空串返回根。
     * @retval 目标 token 索引；任一段不存在或途经非对象返回 kJsonNoToken
     * @note   纯函数，可重入。
     */
    [[nodiscard]] int32_t find(std::string_view path) const noexcept;

    /**
     * @brief  判断 token 是否为对象。
     * @param  idx: token 索引。
     * @retval true  类型为对象
     * @retval false 其他或索引无效
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool isObject(int32_t idx) const noexcept;

    /**
     * @brief  判断 token 是否为数组。
     * @param  idx: token 索引。
     * @retval true  类型为数组
     * @retval false 其他或索引无效
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool isArray(int32_t idx) const noexcept;

    /**
     * @brief  判断 token 是否为字符串。
     * @param  idx: token 索引。
     * @retval true  类型为字符串
     * @retval false 其他或索引无效
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool isString(int32_t idx) const noexcept;

    /**
     * @brief  判断 token 是否为 null。
     * @param  idx: token 索引。
     * @retval true  类型为 null
     * @retval false 其他或索引无效
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool isNull(int32_t idx) const noexcept;

    /**
     * @brief  取字符串值：无转义时零拷贝指向输入，有转义时解码进 scratch。
     * @param  idx: 字符串 token 索引。
     * @param  scratch: 解码缓冲（仅含转义时使用）。
     * @param[out] out: 成功时的视图；失败不变。
     * @retval true  成功
     * @retval false 非字符串、索引无效或 scratch 不足
     * @note   可重入；解码结果为 UTF-8，不追加结尾 NUL；`\u0000` 解码为 NUL 字节。
     */
    [[nodiscard]] bool decodeString(int32_t idx, std::span<char> scratch,
                                    std::string_view &out) const noexcept;

    /**
     * @brief  判断字符串值解码后是否等于给定字面量（转义等价）。
     * @param  idx: 字符串 token 索引。
     * @param  literal: 期望文本（UTF-8，原样）。
     * @retval true  相等
     * @retval false 不等、非字符串或索引无效
     * @note   纯函数，可重入；不需要解码缓冲。
     */
    [[nodiscard]] bool equalsString(int32_t idx, std::string_view literal) const noexcept;

    /**
     * @brief  严格读无符号 32 位十进制整数（拒绝引号、符号、小数、指数与溢出）。
     * @param  idx: 数字 token 索引。
     * @param[out] out: 成功时的值；失败不变。
     * @param  minValue: 允许的最小值（含）。
     * @param  maxValue: 允许的最大值（含）。
     * @retval true  成功且在 [minValue, maxValue] 内
     * @retval false 其余情况
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool readUInt32(int32_t idx, uint32_t &out, uint32_t minValue = 0,
                                  uint32_t maxValue = UINT32_MAX) const noexcept;

    /**
     * @brief  严格读有符号 32 位十进制整数；`-0` 视为 0。
     * @param  idx: 数字 token 索引。
     * @param[out] out: 成功时的值；失败不变。
     * @param  minValue: 允许的最小值（含）。
     * @param  maxValue: 允许的最大值（含）。
     * @retval true  成功且在范围内
     * @retval false 其余情况（小数、指数、溢出、非数字等）
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool readInt32(int32_t idx, int32_t &out, int32_t minValue = INT32_MIN,
                                 int32_t maxValue = INT32_MAX) const noexcept;

    /**
     * @brief  严格读无符号 64 位十进制整数（S0 的 utc_ms 为 0..2^53-1）。
     * @param  idx: 数字 token 索引。
     * @param[out] out: 成功时的值；失败不变。
     * @param  minValue: 允许的最小值（含）。
     * @param  maxValue: 允许的最大值（含）。
     * @retval true  成功且在范围内
     * @retval false 其余情况
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool readUInt64(int32_t idx, uint64_t &out, uint64_t minValue = 0,
                                  uint64_t maxValue = UINT64_MAX) const noexcept;

    /**
     * @brief  读布尔值。
     * @param  idx: token 索引。
     * @param[out] out: 成功时的值；失败不变。
     * @retval true  类型为 true/false
     * @retval false 其他或索引无效
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool readBool(int32_t idx, bool &out) const noexcept;

    /**
     * @brief  按路径取字符串，等价于 find + decodeString。
     * @param  path: 点分路径。
     * @param  scratch: 解码缓冲。
     * @param[out] out: 成功时的视图。
     * @retval true  成功
     * @retval false 路径不存在、类型不符或缓冲不足
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool getString(std::string_view path, std::span<char> scratch,
                                 std::string_view &out) const noexcept;

    /**
     * @brief  按路径取无符号 32 位整数，等价于 find + readUInt32。
     * @param  path: 点分路径。
     * @param[out] out: 成功时的值。
     * @param  minValue: 最小值（含）。
     * @param  maxValue: 最大值（含）。
     * @retval true  成功
     * @retval false 路径不存在、类型不符或越界
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool getUInt32(std::string_view path, uint32_t &out, uint32_t minValue = 0,
                                 uint32_t maxValue = UINT32_MAX) const noexcept;

    /**
     * @brief  按路径取有符号 32 位整数，等价于 find + readInt32。
     * @param  path: 点分路径。
     * @param[out] out: 成功时的值。
     * @param  minValue: 最小值（含）。
     * @param  maxValue: 最大值（含）。
     * @retval true  成功
     * @retval false 路径不存在、类型不符或越界
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool getInt32(std::string_view path, int32_t &out, int32_t minValue = INT32_MIN,
                                int32_t maxValue = INT32_MAX) const noexcept;

    /**
     * @brief  按路径取无符号 64 位整数，等价于 find + readUInt64。
     * @param  path: 点分路径。
     * @param[out] out: 成功时的值。
     * @param  minValue: 最小值（含）。
     * @param  maxValue: 最大值（含）。
     * @retval true  成功
     * @retval false 路径不存在、类型不符或越界
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool getUInt64(std::string_view path, uint64_t &out, uint64_t minValue = 0,
                                 uint64_t maxValue = UINT64_MAX) const noexcept;

    /**
     * @brief  按路径取布尔值，等价于 find + readBool。
     * @param  path: 点分路径。
     * @param[out] out: 成功时的值。
     * @retval true  成功
     * @retval false 路径不存在或类型不符
     * @note   纯函数，可重入。
     */
    [[nodiscard]] bool getBool(std::string_view path, bool &out) const noexcept;

private:
    friend JsonParseStatus parseJson(std::string_view text, std::span<JsonToken> tokens,
                                     const JsonOptions &options, JsonDoc &doc) noexcept;

    /**
     * @brief  取有效 token。
     * @param  idx: token 索引。
     * @retval token 指针；索引无效返回 nullptr
     * @note   纯函数，可重入。
     */
    [[nodiscard]] const JsonToken *at(int32_t idx) const noexcept;

    /**
     * @brief  取成员名内部文本的结束偏移。
     * @param  token: 带键的值 token。
     * @retval 闭合引号所在偏移
     * @note   纯函数；文本已在解析时校验过。
     */
    [[nodiscard]] size_t keyEnd(const JsonToken &token) const noexcept;

    std::string_view text_{};
    std::span<const JsonToken> tokens_{};
};

/**
 * @brief  解析 JSON 文本，写入调用方提供的 token 数组。
 * @param  text: 输入文本，至多 kMaxJsonInputBytes；须在 doc 使用期间保持有效。
 * @param  tokens: token 数组；至少需要"值的个数"项（容器与标量各占一项）。
 * @param  options: 解析选项。
 * @param[out] doc: 成功时指向 text 与 tokens；失败时置空。
 * @retval kOk             成功
 * @retval kSyntaxError    文法错误、空输入、超长输入或尾随非空白字符
 * @retval kDuplicateKey   同一对象内键重复（含转义后等价）
 * @retval kDepthExceeded  嵌套超过 options.maxDepth
 * @retval kTokenOverflow  token 数组不足
 * @retval kInvalidUtf8    字符串内含非法 UTF-8（过长编码、代理项、超 U+10FFFF、截断）
 * @note   可重入；单遍、无递归，栈占用约 100 B（显式容器栈 + 局部变量）；根必须是任意 JSON 值。
 */
[[nodiscard]] JsonParseStatus parseJson(std::string_view text, std::span<JsonToken> tokens,
                                        const JsonOptions &options, JsonDoc &doc) noexcept;

/**
 * @brief  校验整段文本是否为合法 UTF-8（RFC 3629）。
 * @param  text: 待校验文本。
 * @retval true  合法
 * @retval false 含过长编码、代理项、超 U+10FFFF 或截断序列
 * @note   纯函数，可重入。
 */
[[nodiscard]] bool isValidUtf8(std::string_view text) noexcept;

/**
 * @brief  把字符串内部文本（含转义）解码为 UTF-8 字节，写入调用方缓冲。
 * @param  rawInner: 已通过词法校验的字符串内部文本（不含引号）。
 * @param  scratch: 解码缓冲。
 * @param[out] out: 成功时指向 scratch 前缀的视图；失败不变。
 * @retval true  成功
 * @retval false 缓冲不足或转义不完整
 * @note   可重入；不追加结尾 NUL；`\u0000` 解码为 NUL 字节；不校验文法，输入须来自本解析器的扫描结果。
 */
[[nodiscard]] bool decodeJsonString(std::string_view rawInner, std::span<char> scratch,
                                    std::string_view &out) noexcept;

/** scanFlatObject 回调收到的一个成员。 */
struct JsonMember {
    std::string_view key;            ///< 成员名内部文本（不含引号、转义未展开）。
    std::string_view value;          ///< 字符串为内部文本（转义未展开），其余为原文。
    JsonType type = JsonType::kNull; ///< 值类型；指定的例外字段可以是标量对象。
    bool keyEscaped = false;         ///< 成员名含转义。
    bool valueEscaped = false;       ///< 字符串值含转义。
};

/** scanFlatObject 的成员回调；返回 false 中止扫描并以 kAborted 返回。 */
using JsonMemberFn = bool (*)(void *context, const JsonMember &member) noexcept;

/**
 * @brief  流式扫描"单层标量对象"，不建 token 数组，供低栈场景（WS 请求）使用。
 * @param  text: 输入文本，至多 kMaxJsonInputBytes。
 * @param  options: 仅 allowUnicodeEscape 与 rejectDuplicateKeys 生效。
 * @param  keyScratch: 检查重复键时暂存成员名偏移，每个成员占一项，不足返回 kTokenOverflow。
 * @param  onMember: 每个成员（键与值均已通过词法校验、重复检查之后）调用一次。
 * @param  context: 透传给回调的不透明指针。
 * @param  objectKey: 非空时仅该原文键允许标量对象；其内部支持 Unicode 转义，
 *                    内部重复键和字段语义由调用方检查。
 * @retval kOk            成功
 * @retval kAborted       回调返回 false（回调自行记录原因）
 * @retval 其他           同 parseJson；未允许的对象或数组返回 kSyntaxError
 * @note   可重入；回调按成员出现顺序同步触发，因此回调可先于后续文法错误报告自己的错误。
 */
[[nodiscard]] JsonParseStatus scanFlatObject(std::string_view text, const JsonOptions &options,
                                             std::span<uint16_t> keyScratch, JsonMemberFn onMember,
                                             void *context,
                                             std::string_view objectKey = {}) noexcept;

/** scanTopLevelId 的结果。 */
enum class JsonIdScan : uint8_t {
    kFound,     ///< 损坏点之前出现唯一一个合法 u32 `id`。
    kAbsent,    ///< 损坏点之前没有完整的 `id` 成员。
    kInvalid,   ///< 首个 `id` 的值不是合法 u32 十进制整数。
    kDuplicate, ///< 损坏点之前 `id` 出现多次。
};

/**
 * @brief  容错提取顶层对象的 `id`（S0 §3：坏请求只要 id 可靠唯一仍可回 BAD_REQUEST）。
 * @param  text: 输入文本。
 * @param  maxDepth: 容器嵌套上限（根为第 1 层），超出视为该成员已损坏。
 * @param[out] id: kFound 时的 id。
 * @retval kFound/kAbsent/kInvalid/kDuplicate 见 JsonIdScan
 * @note   可重入；按顺序逐成员词法校验，遇到第一处损坏即停止，只信任损坏之前已完整的顶层成员；
 *         嵌套对象里的同名 `id` 不会被误认；键比较转义等价（`id` 也是 `id`）。
 */
[[nodiscard]] JsonIdScan scanTopLevelId(std::string_view text, uint8_t maxDepth,
                                        uint32_t &id) noexcept;

} // namespace web
