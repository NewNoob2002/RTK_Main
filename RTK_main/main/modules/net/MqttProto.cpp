// MQTT N3a 线路 JSON；kNet 单线程，无分配。仅接收受限长度和嵌套深度的请求。
#include "modules/net/MqttProto.hpp"

#include <charconv>

#include "cellular/AtParse.hpp"
#include "web_proto/JsonParser.hpp"
#include "web_proto/Writer.hpp"

namespace app::mqtt {
namespace {

constexpr uint8_t kBadRequest = 1U;
constexpr uint8_t kUnsupported = 2U;
constexpr uint8_t kBusy = 5U;
// 容器嵌套上限（顶层对象为第 1 层），与旧版扫描器一致。
constexpr uint8_t kMaxJsonLevels = 6U;
// 三参数 decodeWarning 的栈上 token 数（16 × 12 B = 192 B）；warning 报文通常不足 8 个值。
// 生产路径使用四参数重载并复用 Requests 的 token 成员，不占 kNet 栈。
constexpr size_t kWarningTokens = 16U;
constexpr float kTenth = 0.1F;

/**
 * @brief  解析完整无符号整数。
 * @param  text: 数字字面量。
 * @param[out] out: 整数。
 * @retval true  数字可表示
 * @retval false 空串、含非数字字符或溢出
 * @note   纯函数。
 */
bool readUInt(std::string_view text, uint32_t &out) noexcept
{
    if (text.empty()) {
        return false;
    }
    const auto [end, ec] = std::from_chars(text.begin(), text.end(), out);
    return ec == std::errc{} && end == text.end();
}

/**
 * @brief  读取旧版 warning 的非负十进制精度字符串。
 * @param  text: JSON 字符串的内部文本（不含引号、转义未展开）。
 * @param[out] out: 精度值。
 * @retval true  值合法且可表示
 * @retval false 格式错误
 * @note   纯函数；含转义的文本按非法处理（与旧版一致）。
 */
bool readPrecision(std::string_view text, float &out) noexcept
{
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

/**
 * @brief  解码旧版 warning（调用方提供 token 暂存）。
 * @param  json: 线路 JSON。
 * @param  now: 接收时刻。
 * @param  out: 成功后更新的快照，失败不改动。
 * @param  tokens: 解析用 token 暂存，容量不足按失败处理。
 * @retval 已解码。
 * @note   纯函数；token 数组由调用方提供，不占本函数栈。
 */
bool decodeWarning(std::string_view json, uint32_t now, Warning &out,
                   std::span<web::JsonToken> tokens) noexcept
{
    if (json.size() > kRxBytes) {
        return false;
    }
    web::JsonDoc doc;
    const web::JsonOptions options{.maxDepth = kMaxJsonLevels};
    if (web::parseJson(json, tokens, options, doc) != web::JsonParseStatus::kOk) {
        return false;
    }
    const int32_t params = doc.findChild(doc.root(), "params");
    const int32_t warning = doc.findChild(params, "warning");
    const int32_t precision = doc.findChild(params, "warning_precision");
    Warning next{.receivedMs = now, .present = true};
    next.value = doc.equalsString(warning, "1") ? 1U : doc.equalsString(warning, "2") ? 2U : 0U;
    if (!doc.isObject(params) || next.value == 0U || !doc.isString(precision) ||
        !readPrecision(doc.raw(precision), next.precision)) {
        return false;
    }
    out = next;
    return true;
}

bool decodeWarning(std::string_view json, uint32_t now, Warning &out) noexcept
{
    std::array<web::JsonToken, kWarningTokens> tokens{};
    return decodeWarning(json, now, out, tokens);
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
    // S0 §3：只要损坏点之前有唯一且合法的 u32 id 就能回 BAD_REQUEST，否则丢弃。
    uint32_t id = 0U;
    if (web::scanTopLevelId(json, kMaxJsonLevels, id) != web::JsonIdScan::kFound) {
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
    // 严格解析：含重复键（含转义等价）、非法 UTF-8、孤立代理项、token 溢出一律按坏请求处理。
    web::JsonDoc doc;
    const web::JsonOptions options{.maxDepth = kMaxJsonLevels};
    uint32_t version = 0U;
    if (web::parseJson(json, tokens_, options, doc) != web::JsonParseStatus::kOk ||
        !doc.isObject(doc.root()) || !doc.getUInt32("v", version) ||
        !doc.isObject(doc.find("args")) || !doc.isString(doc.find("op"))) {
        return cache(w, id, kBadRequest, Op::kOther, device);
    }
    if (version != 1U) {
        return cache(w, id, kUnsupported, Op::kOther, device);
    }
    const int32_t op = doc.find("op");
    if (doc.equalsString(op, "dev.caps")) {
        return cache(w, id, 0U, Op::kCaps, device);
    }
    if (doc.equalsString(op, "dev.status")) {
        return cache(w, id, 0U, Op::kStatus, device);
    }
    // 分类函数收到的是转义未展开的内部文本，与旧版一致。
    if (isWrite == nullptr || !isWrite(doc.raw(op))) {
        return cache(w, id, kUnsupported, Op::kOther, device);
    }
    if (writing_) {
        return cache(w, id, kBusy, Op::kOther, device);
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
    return cache(w, writeId_, code, Op::kOther, {});
}

std::string_view Requests::cache(web::JsonWriter &w, uint32_t id, uint8_t code, Op op,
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
    const bool data = op == Op::kCaps ? w.writeUInt("slots", 0U) && w.writeUInt("max_points", 0U) &&
                                            w.writeUInt("types", 0U) && w.writeUInt("sounds", 0U) &&
                                            w.writeIntArray("proto", kVersion)
                      : op == Op::kStatus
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
