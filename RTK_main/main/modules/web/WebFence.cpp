// WebSocket 围栏命令的参数校验、存储访问和有界应答（ws-protocol.md §10）。
// 仅 kLink 调用；NVS 访问可阻塞，非 ISR 安全，不分配堆。
#include "modules/web/WebModule.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>

#include "AppContext.hpp"
#include "modules/fence/FenceWire.hpp"
#include "web_proto/JsonParser.hpp"
#include "web_proto/Writer.hpp"

namespace app {
namespace {
using namespace fence;
using web::ErrorCode;

constexpr uint32_t kSlotsPerPage = 5U;
constexpr uint32_t kPointsPerPage = 16U;
constexpr uint32_t kPutPages = (kMaxPoints + kPointsPerPage - 1U) / kPointsPerPage;
constexpr uint32_t kListPages = (kSlots + kSlotsPerPage - 1U) / kSlotsPerPage;
constexpr uint64_t kMinEpochMs = 1704067200000ULL;
constexpr uint64_t kEndEpochMs = 3471292800000ULL;

constexpr std::array<std::string_view, 5> kSources{"boot", "bt", "mqtt", "web", "console"};
constexpr std::array<std::string_view, 5> kTimes{"uptime", "cell", "browser", "server", "gnss"};
constexpr std::array<std::string_view, 5> kOperations{"put", "patch", "del", "profile", "reject"};

enum class Arg : uint8_t {
    kSlot,
    kPage,
    kEpoch,
    kName,
    kEn,
    kLed,
    kBeep,
    kMotor,
    kWarn,
    kType,
    kMode,
    kSound,
    kBlink,
    kPages,
    kPoints
};

/** @brief 判断名称是否为空或全为空白字符。 @param name: 已校验 UTF-8 的名称。 @retval 全为空白。 */
bool blankName(std::string_view name) noexcept
{
    constexpr std::array<std::string_view, 20> kUnicodeSpaces{
        "\u0085", "\u00a0", "\u1680", "\u2000", "\u2001", "\u2002", "\u2003",
        "\u2004", "\u2005", "\u2006", "\u2007", "\u2008", "\u2009", "\u200a",
        "\u2028", "\u2029", "\u202f", "\u205f", "\u3000", "\ufeff"};
    while (!name.empty()) {
        if (std::string_view{" \t\r\n\f\v"}.find(name.front()) != std::string_view::npos) {
            name.remove_prefix(1U);
            continue;
        }
        const auto space = std::ranges::find_if(
            kUnicodeSpaces, [name](std::string_view prefix) { return name.starts_with(prefix); });
        if (space == kUnicodeSpaces.end()) {
            return false;
        }
        name.remove_prefix(space->size());
    }
    return true;
}

class Args final {
public:
    /** @brief 借用已校验参数对象，记录已知字段。 @param text: 原帧中的对象或空视图。 @retval 是否成功。 */
    [[nodiscard]] bool scan(std::string_view text) noexcept
    {
        return text.empty() || web::scanFlatObject(text, {.rejectDuplicateKeys = false}, {},
                                                   &collect, this) == web::JsonParseStatus::kOk;
    }

    /** @brief 判断可选参数是否给出。 @param arg: 字段。 @retval 是否存在。 */
    [[nodiscard]] bool has(Arg arg) const noexcept
    {
        return fields_[static_cast<size_t>(arg)].type != web::JsonType::kNull;
    }

    /** @brief 读取指定整数参数。 @param arg: 字段。 @param[out] out: 已校验的数值。 @retval 类型与目标宽度均匹配。 */
    template <typename Integer> [[nodiscard]] bool read(Arg arg, Integer &out) const noexcept
    {
        const auto &field = fields_[static_cast<size_t>(arg)];
        if (field.type != web::JsonType::kNumber) {
            return false;
        }
        const char *begin = field.value.data();
        const char *end = std::next(begin, static_cast<std::ptrdiff_t>(field.value.size()));
        const auto result = std::from_chars(begin, end, out);
        return result.ec == std::errc{} && result.ptr == end;
    }

    /** @brief 读取新名称。 @param scratch: 有转义时的解码缓冲。 @param[out] name: 名称视图。 @retval 名称有效。 */
    [[nodiscard]] bool readName(std::span<char> scratch, std::string_view &name) const noexcept
    {
        return readString(Arg::kName, scratch, name) && name.size() <= kNameBytes &&
               name.find('\0') == std::string_view::npos && !blankName(name);
    }

    /** @brief 借用或解码字符串参数。 @param arg: 字段。 @param scratch: 解码缓冲。 @param[out] out: 字符串视图。 @retval 读取成功。 */
    [[nodiscard]] bool readString(Arg arg, std::span<char> scratch,
                                  std::string_view &out) const noexcept
    {
        const auto &field = fields_[static_cast<size_t>(arg)];
        if (field.type != web::JsonType::kString) {
            return false;
        }
        out = field.value;
        return !field.escaped || web::decodeJsonString(field.value, scratch, out);
    }

private:
    struct Field {
        std::string_view value{};
        web::JsonType type = web::JsonType::kNull;
        bool escaped{};
    };
    static constexpr std::array<std::string_view, static_cast<size_t>(Arg::kPoints) + 1U> kKeys{
        "slot", "page", "epoch_ms", "name",  "en",       "led",   "beep", "motor",
        "warn", "type", "mode",     "sound", "blink_ms", "pages", "pts"};
    std::array<Field, kKeys.size()> fields_{};

    /** @brief 保留协议字段；未知字段无需存储。 @param ctx: 参数对象。 @param member: 已校验成员。 @retval true 继续扫描。 */
    static bool collect(void *ctx, const web::JsonMember &member) noexcept
    {
        const auto key = std::ranges::find(kKeys, member.key);
        if (key != kKeys.end()) {
            // ctx 与 scan() 中的 Args 实例绑定，偏移在 fields_ 范围内。
            auto &self = *static_cast<Args *>(ctx);
            self.fields_[key - kKeys.begin()] = {member.value, member.type, member.valueEscaped};
        }
        return true;
    }
};

/** 围栏应答上下文：复用运行态编码器与日志暂存，避免在 kLink 栈上分配大缓冲。 */
struct ReplyCtx {
    web::JsonWriter *w; // 非空，指向运行态编码器。
    std::span<LogEntry> logBuf;
    std::span<char> out;
};

/** @brief 写入应答公共头。 @param w: 编码器。 @param type: 帧名。 @param id: 请求 ID。 @retval 是否成功。 */
bool beginReply(web::JsonWriter &w, std::string_view type, uint16_t id) noexcept
{
    w.clear();
    return w.beginObject() && w.writeString("t", type) && w.writeUInt("id", id);
}

/** @brief 校准时间基并回显生效来源。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t timeSync(FenceModule &module, uint16_t id, const Args &args, const ReplyCtx &reply) noexcept
{
    uint64_t epoch{};
    if (!args.read(Arg::kEpoch, epoch) || epoch < kMinEpochMs || epoch >= kEndEpochMs) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    const auto stamp = module.setHostTime(epoch);
    auto &w = *reply.w;
    const bool ok = beginReply(w, "ack", id) && w.writeBool("ok", true) &&
                    w.writeString("ts_src", kTimes[static_cast<size_t>(stamp.source)]) &&
                    w.endObject();
    return ok ? w.finish(reply.out) : 0U;
}

/** @brief 写入槽元数据，空槽保留墓碑版本与来源。 @param w: 编码器。 @param index: 槽号。 @param slot: 槽索引。 @retval 是否成功。 */
bool writeSlot(web::JsonWriter &w, uint32_t index, const Slot &slot) noexcept
{
    bool ok = w.beginNested({}) && w.writeUInt("slot", index) && w.writeUInt("ver", slot.ver);
    if (ok && slot.count != 0U) {
        const std::string_view name{slot.name.data(), std::ranges::find(slot.name, '\0')};
        ok = w.writeString("name", name) &&
             w.writeUInt("en", (slot.flags >> kFlagEnabledBit) & 1U) &&
             w.writeUInt("led", (slot.flags >> kFlagLedBit) & 1U) &&
             w.writeUInt("beep", (slot.flags >> kFlagBeepBit) & 1U) &&
             w.writeUInt("motor", (slot.flags >> kFlagMotorBit) & 1U) &&
             w.writeUInt("warn", slot.type >> kNibbleBits) &&
             w.writeUInt("type", slot.type & kLowNibble);
    }
    return ok && w.writeUInt("n", slot.count) &&
           w.writeString("src", kSources[static_cast<size_t>(slot.src)]) && w.endNested();
}

/** @brief 读取一页槽索引。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t listFences(
    FenceModule &module, // NOLINT(misc-const-correctness): 分发表统一签名，写命令需非 const。
    uint16_t id, const Args &args, const ReplyCtx &reply) noexcept
{
    uint32_t page{};
    if (args.has(Arg::kPage) && (!args.read(Arg::kPage, page) || page >= kListPages)) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    const auto &store = module.store();
    if (!store.slotsReadable()) {
        return web_cfg::buildAckFrame(id, ErrorCode::kFailed, reply.out);
    }
    auto &w = *reply.w;
    bool ok = beginReply(w, "fence.list", id) && w.writeUInt("set_ver", store.setVer()) &&
              w.writeUInt("page", page) && w.writeUInt("pages", kListPages) &&
              w.beginArray("items");
    const auto first = page * kSlotsPerPage;
    for (auto i = first; ok && i < first + kSlotsPerPage && i < kSlots; ++i) {
        ok = writeSlot(w, i, store.list()[i]);
    }
    return ok && w.endArray() && w.endObject() ? w.finish(reply.out) : 0U;
}

/** @brief 编码一页量化顶点。 @param id: 请求 ID。 @param index: 槽号。 @param slot: 槽索引。 @param page: 页号。 @param pages: 总页数。 @param record: 完整槽记录。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t writePoints(uint16_t id, uint8_t index, const Slot &slot, uint32_t page, uint32_t pages,
                   std::span<const uint8_t> record, const ReplyCtx &reply) noexcept
{
    if (record.size() != kHeadBytes + kPointBytes * slot.count) {
        return 0U;
    }
    auto &w = *reply.w;
    bool ok = beginReply(w, "fence.get", id) && w.writeUInt("slot", index) &&
              w.writeUInt("ver", slot.ver) && w.writeUInt("page", page) &&
              w.writeUInt("pages", pages) && w.beginArray("pts");
    const auto first = page * kPointsPerPage;
    for (auto i = first; ok && i < first + kPointsPerPage && i < slot.count; ++i) {
        Point point{};
        ok = readPoint(record.subspan(kHeadBytes), i, point) &&
             w.writeIntArray({}, std::array{point.lat, point.lon});
    }
    return ok && w.endArray() && w.endObject() ? w.finish(reply.out) : 0U;
}

/** @brief 读取围栏顶点页，NVS 返回前不使用编码器。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t getFence(FenceModule &module, uint16_t id, const Args &args, const ReplyCtx &reply) noexcept
{
    uint8_t index{};
    uint32_t page{};
    if (!args.read(Arg::kSlot, index) || index >= kSlots ||
        (args.has(Arg::kPage) && !args.read(Arg::kPage, page))) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    const auto &store = module.store();
    if (!store.slotsReadable(index)) {
        return web_cfg::buildAckFrame(id, ErrorCode::kFailed, reply.out);
    }
    const auto &slot = store.list()[index];
    if (slot.count == 0U) {
        return web_cfg::buildAckFrame(id, ErrorCode::kNotFound, reply.out);
    }
    const uint32_t pages = (slot.count + kPointsPerPage - 1U) / kPointsPerPage;
    if (page >= pages) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    std::span<uint8_t> record{};
    if (!fw::isOk(module.get(index, record))) {
        return web_cfg::buildAckFrame(id, ErrorCode::kFailed, reply.out);
    }
    return writePoints(id, index, slot, page, pages, record, reply);
}

/** @brief 映射围栏业务错误。 @param code: 存储结果。 @retval 网页错误码。 */
ErrorCode editError(Code code) noexcept
{
    switch (code) {
    case Code::kOk:
        return ErrorCode::kNone;
    case Code::kBusy:
        return ErrorCode::kBusy;
    case Code::kNotFound:
        return ErrorCode::kNotFound;
    case Code::kDuplicateName:
        return ErrorCode::kDupName;
    case Code::kInvalid:
    case Code::kOutOfRange:
        return ErrorCode::kBadValue;
    default:
        return ErrorCode::kFailed;
    }
}

/** @brief 编码写入成功后的版本。 @param id: 请求 ID。 @param kind: 操作。 @param result: 已提交结果。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t writeEditAck(uint16_t id, Op kind, const FenceResult &result, const ReplyCtx &reply) noexcept
{
    auto &w = *reply.w;
    const bool ok = beginReply(w, "ack", id) && w.writeBool("ok", true) &&
                    (kind == Op::kProfile ? w.writeUInt("rev", result.ver)
                                          : w.writeUInt("ver", result.ver) &&
                                                w.writeUInt("set_ver", result.setVer)) &&
                    w.endObject();
    return ok ? w.finish(reply.out) : 0U;
}

/** @brief 走围栏提交入口持久化并应答，kLink 同步消费写队列。 @param module: 围栏所有者。 @param id: 请求 ID。 @param op: 网页写操作。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t submitEdit(FenceModule &module, uint16_t id, const FenceOp &op,
                  const ReplyCtx &reply) noexcept
{
    FenceResult result{};
    const auto status = module.submit(op, result);
    const auto error = fw::isOk(status)              ? editError(result.code)
                       : status == fw::Status::kBusy ? ErrorCode::kBusy
                                                     : ErrorCode::kFailed;
    if (error != ErrorCode::kNone) {
        return web_cfg::buildAckFrame(id, error, reply.out);
    }
    return writeEditAck(id, op.kind, result, reply);
}

/** @brief 写入首页必填元数据。 @param args: 参数。 @param record: 定长围栏记录。 @param scratch: 字符串解码缓冲。 @retval 元数据有效。 */
[[nodiscard]] bool readPutHeader(const Args &args, std::span<uint8_t> record,
                                 std::span<char> scratch) noexcept
{
    std::string_view name{};
    if (!args.readName(scratch.first(kNameBytes), name)) {
        return false;
    }
    std::ranges::fill(record.first(kHeadBytes), 0U);
    std::memcpy(record.data(), name.data(), name.size());
    return args.read(Arg::kEn, record[rec::kEnabled]) && record[rec::kEnabled] <= 1U &&
           args.read(Arg::kLed, record[rec::kLed]) && record[rec::kLed] <= 1U &&
           args.read(Arg::kBeep, record[rec::kBeep]) && record[rec::kBeep] <= 1U &&
           args.read(Arg::kMotor, record[rec::kMotor]) && record[rec::kMotor] <= 1U &&
           args.read(Arg::kWarn, record[rec::kWarn]) &&
           (record[rec::kWarn] == 1U || record[rec::kWarn] == 2U) &&
           args.read(Arg::kType, record[rec::kType]) && record[rec::kType] < kTypes;
}

/** @brief 解析一页定点顶点并追加到记录。 @param text: 解码后的紧凑顶点串。 @param record: 定长围栏记录，含已接收点数。 @retval 本页有效。 */
[[nodiscard]] bool appendPutPoints(std::string_view text, std::span<uint8_t> record) noexcept
{
    constexpr int32_t kLatLimit = 900000000;
    constexpr int32_t kLonLimit = 1800000000;
    constexpr double kScale = 1e7;
    auto &count = record[rec::kCount];
    const char *cur = text.data();
    const char *end = std::next(cur, static_cast<std::ptrdiff_t>(text.size()));
    for (uint32_t pageCount = 0U; pageCount < kPointsPerPage && count < kMaxPoints; ++pageCount) {
        Point p{};
        const auto lat = std::from_chars(cur, end, p.lat);
        if (lat.ec != std::errc{} || lat.ptr == end || *lat.ptr != ',' || p.lat < -kLatLimit ||
            p.lat > kLatLimit) {
            return false;
        }
        const auto lon = std::from_chars(std::next(lat.ptr), end, p.lon);
        if (lon.ec != std::errc{} || (lon.ptr != end && *lon.ptr != ';') || p.lon < -kLonLimit ||
            p.lon > kLonLimit) {
            return false;
        }
        const auto dst = record.subspan(kHeadBytes + count * kPointBytes);
        writeCoordinate(dst.first<kCoordBytes>(), p.lat / kScale);
        writeCoordinate(dst.subspan<kCoordBytes, kCoordBytes>(), p.lon / kScale);
        ++count;
        if (lon.ptr == end) {
            return true;
        }
        cur = std::next(lon.ptr);
    }
    return false;
}

/** @brief 校验页序和参数，末页提交后清理草稿。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @param draft: Wi-Fi 草稿。 @param fd: 连接描述符。 @param gen: 会话代际。 @retval 应答长度。 */
[[gnu::noinline]] size_t putFence(FenceModule &module, uint16_t id, const Args &args,
                                  const ReplyCtx &reply, WebModule::Runtime::FenceDraft &draft,
                                  int fd, uint32_t gen) noexcept
{
    const uint8_t previousPages = draft.pages;
    draft.pages = 0U; // 仅成功接收非末页才保留草稿。
    uint8_t slot{};
    uint8_t page{};
    uint8_t pages{};
    if (!args.read(Arg::kSlot, slot) || slot >= kSlots || !args.read(Arg::kPages, pages) ||
        pages == 0U || pages > kPutPages || !args.read(Arg::kPage, page) || page >= pages) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    if (page == 0U) {
        if (!readPutHeader(args, draft.record, reply.out)) {
            return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
        }
    } else if (fd != draft.fd || gen != draft.gen || slot != draft.slot || pages != previousPages ||
               page != draft.nextPage || args.has(Arg::kName) || args.has(Arg::kEn) ||
               args.has(Arg::kLed) || args.has(Arg::kBeep) || args.has(Arg::kMotor) ||
               args.has(Arg::kWarn) || args.has(Arg::kType)) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    std::string_view pts{};
    if (!args.readString(Arg::kPoints, reply.out, pts) || pts.empty() ||
        !appendPutPoints(pts, draft.record)) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    if (page + 1U < pages) {
        draft.fd = fd;
        draft.gen = gen;
        draft.slot = slot;
        draft.pages = pages;
        draft.nextPage = page + 1U; // 页号已校验，下一页最多为 2。
        return web_cfg::buildAckFrame(id, ErrorCode::kNone, reply.out);
    }
    const auto count = draft.record[rec::kCount];
    const auto record = std::span{draft.record}.first(kHeadBytes + count * kPointBytes);
    const auto points = record.subspan(kHeadBytes);
    // 内部旧格式允许去掉重复闭合点，WS 协议要求显式拒绝。
    if (count < kMinPoints ||
        std::ranges::equal(points.first(kPointBytes), points.last(kPointBytes))) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    return submitEdit(module, id,
                      {.kind = Op::kPut, .src = Src::kWeb, .slot = slot, .record = record}, reply);
}

/** @brief 读取可选启用、报警方向和类型；缺省字段保留原值。 @param args: 参数。 @param[out] op: 写操作。 @retval 各字段有效。 */
bool readPatchProperties(const Args &args, FenceOp &op) noexcept
{
    return (!args.has(Arg::kEn) || (args.read(Arg::kEn, op.enabled) && op.enabled <= 1U)) &&
           (!args.has(Arg::kWarn) ||
            (args.read(Arg::kWarn, op.warnType) && (op.warnType == 1U || op.warnType == 2U))) &&
           (!args.has(Arg::kType) ||
            (args.read(Arg::kType, op.fenceType) && op.fenceType < kTypes));
}

/** @brief 读取可选 LED、振动、蜂鸣位及对应覆盖掩码。 @param args: 参数。 @param[out] op: 写操作。 @retval 各字段有效。 */
bool readPatchOutputs(const Args &args, FenceOp &op) noexcept
{
    constexpr std::array kChannelArgs{Arg::kLed, Arg::kMotor, Arg::kBeep};
    uint8_t outputs{};
    op.outputFields = 0U;
    for (size_t i = 0; i < kChannelArgs.size(); ++i) {
        const auto arg = kChannelArgs[i];
        if (args.has(arg)) {
            uint8_t value{};
            if (!args.read(arg, value) || value > 1U) {
                return false;
            }
            // i < 3，输出只占低 3 位。
            outputs |= static_cast<uint8_t>(value << i);
            op.outputFields |= static_cast<uint8_t>(1U << i);
        }
    }
    if (op.outputFields != 0U) {
        op.outputs = outputs;
    }
    return true;
}

/** @brief 修改已有槽的属性。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t patchFence(FenceModule &module, uint16_t id, const Args &args,
                  const ReplyCtx &reply) noexcept
{
    FenceOp op{.kind = Op::kPatch, .src = Src::kWeb};
    if (!args.read(Arg::kSlot, op.slot) || op.slot >= kSlots || !readPatchProperties(args, op) ||
        !readPatchOutputs(args, op)) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    std::array<char, kNameBytes> nameBuffer{};
    if (args.has(Arg::kName)) {
        std::string_view name{};
        if (!args.readName(nameBuffer, name)) {
            return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
        }
        // 存储按字节读取 UTF-8，submit 同步消费借用的视图。
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char 与 uint8_t 同宽，只读字节视图。
        op.name = {reinterpret_cast<const uint8_t *>(name.data()), name.size()};
    }
    if (op.name.empty() && op.enabled == kKeepField && op.outputs == kKeepField &&
        op.warnType == kKeepField && op.fenceType == kKeepField) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    return submitEdit(module, id, op, reply);
}

/** @brief 删除已有槽，保留其墓碑版本。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t deleteFence(FenceModule &module, uint16_t id, const Args &args,
                   const ReplyCtx &reply) noexcept
{
    FenceOp op{.kind = Op::kDel, .src = Src::kWeb};
    if (!args.read(Arg::kSlot, op.slot) || op.slot >= kSlots) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    return submitEdit(module, id, op, reply);
}

/** @brief 写入一条改动日志，将紧凑编码还原为 S0 结果码。 @param w: 编码器。 @param entry: 日志。 @retval 是否成功。 */
bool writeLogEntry(web::JsonWriter &w, const LogEntry &entry) noexcept
{
    const auto code = logCode(entry.result);
    return w.beginArray({}) && w.writeUInt({}, entry.t) &&
           w.writeString({}, kTimes[entry.result >> kNibbleBits]) &&
           w.writeString({}, kSources[static_cast<size_t>(entry.src)]) &&
           w.writeString({}, kOperations[static_cast<size_t>(entry.op)]) &&
           w.writeUInt({}, entry.slot) && w.writeUInt({}, entry.ver) && w.writeUInt({}, code) &&
           w.endArray();
}

/** @brief 读取最近 16 条改动日志。 @param module: 围栏所有者。 @param id: 请求 ID。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t fenceLog(FenceModule &module, // NOLINT(misc-const-correctness): kCommands 分发表统一签名
                uint16_t id, const Args &, const ReplyCtx &reply) noexcept
{
    const auto count = module.store().log(reply.logBuf);
    auto &w = *reply.w;
    bool ok = beginReply(w, "fence.log", id) && w.beginArray("items");
    for (const auto &entry : reply.logBuf.first(count)) {
        ok = ok && writeLogEntry(w, entry);
    }
    return ok && w.endArray() && w.endObject() ? w.finish(reply.out) : 0U;
}

/** @brief 读取报警档案全表。 @param module: 围栏所有者。 @param id: 请求 ID。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t getProfile(
    FenceModule &module, // NOLINT(misc-const-correctness): 分发表统一签名，写命令需非 const。
    uint16_t id, const Args &, const ReplyCtx &reply) noexcept
{
    if (!module.store().profileReadable()) {
        return web_cfg::buildAckFrame(id, ErrorCode::kFailed, reply.out);
    }
    const auto &profile = module.store().getProfile();
    auto &w = *reply.w;
    bool ok = beginReply(w, "alarm.profile", id) && w.writeUInt("rev", profile.rev) &&
              w.beginArray("items");
    for (const auto &entry : profile.entries) {
        const int32_t blink = entry.blinkMs == kDefaultBlink ? -1 : entry.blinkMs;
        const std::array<int32_t, 4> row{entry.mode, entry.sound, blink, entry.motor};
        ok = ok && w.writeIntArray({}, row);
    }
    return ok && w.endArray() && w.endObject() ? w.finish(reply.out) : 0U;
}

/** @brief 更新一个报警档案。 @param module: 围栏所有者。 @param id: 请求 ID。 @param args: 参数。 @param reply: 应答上下文。 @retval 帧长，失败时为零。 */
size_t setProfile(FenceModule &module, uint16_t id, const Args &args,
                  const ReplyCtx &reply) noexcept
{
    FenceOp op{.kind = Op::kProfile, .src = Src::kWeb};
    auto &entry = op.profile.emplace();
    int32_t blink{};
    if (!args.read(Arg::kType, op.slot) || op.slot >= kTypes ||
        !args.read(Arg::kMode, entry.mode) || entry.mode > kMaxMode ||
        !args.read(Arg::kSound, entry.sound) || entry.sound >= kLimitsSounds ||
        !args.read(Arg::kMotor, entry.motor) || entry.motor > 1U ||
        !args.read(Arg::kBlink, blink) ||
        (blink != -1 && blink != 0 && (blink < kBlinkMinMs || blink > kBlinkMaxMs))) {
        return web_cfg::buildAckFrame(id, ErrorCode::kBadValue, reply.out);
    }
    // -1 映射为设备默认，0..2000 均可无损窄化。
    entry.blinkMs = blink == -1 ? kDefaultBlink : static_cast<uint16_t>(blink);
    return submitEdit(module, id, op, reply);
}

struct Command {
    std::string_view name;
    size_t (*handler)(FenceModule &, uint16_t, const Args &, const ReplyCtx &) noexcept;
};

constexpr std::array kCommands{
    Command{"time.sync", &timeSync},           Command{"fence.list", &listFences},
    Command{"fence.get", &getFence},           Command{"fence.patch", &patchFence},
    Command{"fence.del", &deleteFence},        Command{"fence.log", &fenceLog},
    Command{"alarm.profile.get", &getProfile}, Command{"alarm.profile.set", &setProfile},
};
} // namespace

bool WebModule::handleFenceCmd(ClientSlot &client, const web::Request &req) noexcept
{
    const bool put = req.name == "fence.put";
    const auto command = std::ranges::find(kCommands, req.name, &Command::name);
    if (!put && command == kCommands.end()) {
        return false;
    }
    // kLink 独占 TX 生产端，确认有应答空间后才允许持久化。
    if (rt_->txMailbox.freeSlots() == 0U) {
        sendAck(client, req.id, ErrorCode::kBusy);
        return true;
    }
    Args args{};
    if (!args.scan(req.args)) {
        if (put) {
            rt_->fenceDraft.pages = 0U;
        }
        sendAck(client, req.id, ErrorCode::kBadJson);
        return true;
    }
    auto &buf = rt_->klinkEncodeFrame->data;
    const ReplyCtx reply{&rt_->fenceWriter, rt_->fenceLogEntries, buf};
    const size_t len =
        put ? putFence(ctx().fence, req.id, args, reply, rt_->fenceDraft, client.fd, client.gen)
            : command->handler(ctx().fence, req.id, args, reply);
    if (len == 0U) {
        sendAck(client, req.id, ErrorCode::kFailed);
    } else if (!enqueueTx(client.fd, client.gen, std::span<const char>{buf}.first(len))) {
        sendAck(client, req.id, ErrorCode::kBusy);
    }
    return true;
}
} // namespace app
