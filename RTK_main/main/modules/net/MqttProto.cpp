// MQTT S0 信封、紧凑重放及兼容 JSON。仅 kNet 使用，无堆分配。
#include "modules/net/MqttProto.hpp"

#if defined(ESP_PLATFORM)
#include "AppConfig.hpp"
#endif

#include <algorithm>
#include <charconv>
#include <cstring>
#include <cstdio>
#include <limits>
#include <new>

#include "cellular/AtParse.hpp"
#include "modules/net/StagedApply.hpp"
#include "settings/CfgKeys.hpp"
#include "settings/Registry.hpp"
#include "web_proto/JsonParser.hpp"
#include "web_proto/Writer.hpp"

namespace app::mqtt {
namespace {

constexpr uint8_t kBadRequest = 1U;
constexpr uint8_t kUnsupported = 2U;
constexpr uint8_t kRange = 3U;
constexpr uint8_t kBusy = 5U;
constexpr uint8_t kStorage = 6U;
constexpr uint8_t kConflict = 9U;
constexpr uint8_t kTooLarge = 10U;
constexpr uint8_t kUnauthorized = 7U;
constexpr uint8_t kTxnInvalid = 8U;
constexpr uint8_t kCaParseFail = 64U;
constexpr uint8_t kCaNotCa = 65U;
constexpr uint8_t kCaExpired = 66U;
constexpr uint8_t kCfgApplyFail = 67U;
constexpr uint8_t kStatusHasUptime = 1U << 0U;
constexpr uint8_t kStatusHasCharging = 1U << 1U;
constexpr uint8_t kStatusCharging = 1U << 2U;
constexpr uint8_t kStatusHasNetRtk = 1U << 3U;
constexpr uint8_t kStatusNetRtk = 1U << 4U;
constexpr uint8_t kStatusHasRemote = 1U << 5U;
constexpr uint8_t kStatusRemote = 1U << 6U;
constexpr uint8_t kUnknownByte = 0xFFU;
constexpr uint8_t kMaxSocPct = 100U;
constexpr uint8_t kMaxCsq = 31U;
#if defined(RTK_FENCE_ENABLED) && !RTK_FENCE_ENABLED
constexpr bool kFenceBuilt = false;
#else
constexpr bool kFenceBuilt = true;
#endif
constexpr size_t kBaseOpCount = 14U;
constexpr size_t kCfgKeysPerPage = 5U;
constexpr size_t kCfgKeyNameBytes = 40U;
constexpr std::array<std::string_view, 20U> kOps{
    "dev.caps",           "dev.status",       "fence.list",        "fence.get",
    "fence.put",          "fence.patch",      "fence.del",         "fence.sync.begin",
    "fence.sync.commit",  "fence.sync.abort", "alarm.profile.get", "alarm.profile.set",
    "alarm.profile.list", "alarm.remote",     "cfg.ca.get",        "cfg.ca.set",
    "cfg.ca.reset",       "cfg.keys",         "cfg.get",           "cfg.set"};
static_assert(kOps.size() == static_cast<size_t>(Op::kUnknown));
constexpr std::array<std::string_view, 5U> kFix{"none", "single", "dgps", "float", "fixed"};
constexpr std::string_view kBase64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// 容器嵌套上限（顶层对象为第 1 层），与旧版扫描器一致。
constexpr uint8_t kMaxJsonLevels = 6U;

/** @brief 去除 JsonWriter 为已校验数值添加的引号。 @param out: JSON。 @param size: 当前长度。 @param key: 固定字段名字。 @retval 更新后的长度。 */
size_t unquoteNumber(std::span<char> out, size_t size, std::string_view key) noexcept
{
    const std::string_view json{out.data(), size};
    const auto member = json.find(key);
    if (member == json.npos) {
        return 0U;
    }
    const size_t begin = member + key.size();
    const auto end = json.find('"', begin + 1U);
    if (end == json.npos) {
        return 0U;
    }
    std::ranges::copy(out.subspan(begin + 1U, end - begin - 1U), out.subspan(begin).begin());
    std::ranges::copy(out.subspan(end + 1U, size - end - 1U), out.subspan(end - 1U).begin());
    return size - 2U;
}

/** @brief 以十进制度写入 1e-7 度定点位置。 @param w: 编码器。 @param key: 字段。 @param units: 定点量。 @retval 写入成功。 */
bool coordinate(web::JsonWriter &w, std::string_view key, int32_t units) noexcept
{
    constexpr int64_t kCoordScale = 10'000'000LL;
    const int64_t magnitude = units < 0 ? -static_cast<int64_t>(units) : units;
    std::array<char, 16U> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "%s%lld.%07lld", units < 0 ? "-" : "",
                                static_cast<long long>(magnitude / kCoordScale),
                                static_cast<long long>(magnitude % kCoordScale));
    if (n <= 0 || static_cast<size_t>(n) >= buf.size()) {
        return false;
    }
    return w.writeString(key, {buf.data(), static_cast<size_t>(n)});
}

/** @brief 以米写入 1e-3 定点海拔高度。 @param w: 编码器。 @param key: 字段。 @param mm: 毫米值。 @retval 写入成功。 */
bool altitudeMeters(web::JsonWriter &w, std::string_view key, int32_t mm) noexcept
{
    constexpr int64_t kMmPerMeter = 1000LL;
    const int64_t magnitude = mm < 0 ? -static_cast<int64_t>(mm) : mm;
    std::array<char, 16U> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "%s%lld.%03lld", mm < 0 ? "-" : "",
                                static_cast<long long>(magnitude / kMmPerMeter),
                                static_cast<long long>(magnitude % kMmPerMeter));
    if (n <= 0 || static_cast<size_t>(n) >= buf.size()) {
        return false;
    }
    return w.writeString(key, {buf.data(), static_cast<size_t>(n)});
}

/** @brief 构造 dev.status 的可选运维字段快照。 @param device: 设备快照。 @retval 压缩扩展状态。 */
StatusExtra packStatusExtra(const DeviceState &device) noexcept
{
    StatusExtra extra{};
    if (device.soc && *device.soc <= kMaxSocPct) {
        extra.soc = *device.soc;
    }
    if (device.csq && *device.csq <= kMaxCsq) {
        extra.csq = *device.csq;
    }
    if (device.uptimeS) {
        extra.uptimeS = *device.uptimeS;
        extra.flags |= kStatusHasUptime;
    }
    if (device.charging) {
        extra.flags |=
            static_cast<uint8_t>(kStatusHasCharging | (*device.charging ? kStatusCharging : 0U));
    }
    if (device.netRtk) {
        extra.flags |=
            static_cast<uint8_t>(kStatusHasNetRtk | (*device.netRtk ? kStatusNetRtk : 0U));
    }
    if (device.remoteAlarm) {
        extra.flags |=
            static_cast<uint8_t>(kStatusHasRemote | (*device.remoteAlarm ? kStatusRemote : 0U));
    }
    return extra;
}

/** @brief 写入遥测报文的可选位置与运维字段。 @param w: 编码器。 @param device: 设备快照。 @param gga: 去掉换行后的 GGA。 @retval 写入成功。 */
bool writeTelemetryExtras(web::JsonWriter &w, const DeviceState &device,
                          std::string_view gga) noexcept
{
    bool ok = !device.netRtk || w.writeUInt("net_rtk", *device.netRtk ? 1U : 0U);
    if (ok && device.posValid) {
        ok = coordinate(w, "lat", device.latE7) && coordinate(w, "lon", device.lonE7) &&
             altitudeMeters(w, "alt_m", device.altMm) && w.writeUInt("sats", device.sats);
    }
    if (ok && device.soc && *device.soc <= kMaxSocPct) {
        ok = w.writeUInt("soc", *device.soc);
    }
    if (ok && device.charging) {
        ok = w.writeUInt("charging", *device.charging ? 1U : 0U);
    }
    if (ok && device.csq && *device.csq <= kMaxCsq) {
        ok = w.writeUInt("csq", *device.csq);
    }
    return ok && (gga.empty() || w.writeString("gga", gga));
}

} // namespace

std::string_view telemetry(web::JsonWriter &w, std::span<char> out, std::string_view gga,
                           DeviceState device) noexcept
{
    while (!gga.empty() && (gga.back() == '\r' || gga.back() == '\n')) {
        gga.remove_suffix(1U);
    }
    const auto fix = device.fix.empty() ? std::string_view{"none"} : device.fix;
    const uint32_t alarm = device.alarm <= 2U ? device.alarm : 0U;
    w.clear();
    const bool ok = w.beginObject() && w.writeUInt("v", 1U) && w.writeString("fix", fix) &&
                    w.writeUInt("alarm", alarm) && w.writeUInt("set_ver", device.setVer) &&
                    w.writeUInt("profile_rev", device.profileRev) &&
                    writeTelemetryExtras(w, device, gga) && w.endObject();
    size_t size = ok ? w.finish(out) : 0U;
    if (size != 0U && device.posValid) {
        size = unquoteNumber(out, size, "\"lat\":");
        if (size != 0U) {
            size = unquoteNumber(out, size, "\"lon\":");
        }
        if (size != 0U) {
            size = unquoteNumber(out, size, "\"alt_m\":");
        }
    }
    return {out.data(), size};
}

namespace {
constexpr unsigned kB64BitsPerChar = 6U;
constexpr size_t kB64RawGroup = 3U;
constexpr uint32_t kB64Mask = 63U;
constexpr unsigned kB64Shift0 = 18U;
constexpr unsigned kB64Shift1 = 12U;
constexpr uint32_t kByteMask = 0xFFU;
constexpr uint32_t kWordMask = 0xFFFFU;

/** @brief 解码规范 base64，允许原地向前写。 @param text: JSON 字符串的解码内容。 @param out: 原始字节缓冲。 @retval 解码字节数，0 表示失败。 */
size_t decodeBase64(std::string_view text, std::span<char> out) noexcept
{
    if (text.empty() || text.size() % 4U != 0U) {
        return 0U;
    }
    size_t written = 0U;
    for (size_t i = 0U; i < text.size(); i += 4U) {
        uint32_t bits = 0U;
        uint8_t padding = 0U;
        for (size_t j = 0U; j < 4U; ++j) {
            const char c = text[i + j];
            if (c == '=' && i + 4U == text.size() && j >= 2U) {
                ++padding;
                bits <<= kB64BitsPerChar;
            } else {
                const size_t value = kBase64.find(c);
                if (value == kBase64.npos || padding != 0U) {
                    return 0U;
                }
                bits = (bits << kB64BitsPerChar) |
                       static_cast<uint32_t>(value); // 字母表只有 64 字节。
            }
        }
        if ((padding == 1U && (bits & kByteMask) != 0U) ||
            (padding == 2U && (bits & kWordMask) != 0U) ||
            written + kB64RawGroup - padding > out.size()) {
            return 0U;
        }
        for (unsigned j = 0U; j < kB64RawGroup - padding; ++j) {
            // 按 8 位截取单字节，窄化保留原始位模式。
            out[written++] = static_cast<char>((bits >> (16U - 8U * j)) & kByteMask);
        }
    }
    return written;
}

/** @brief 编码单个原始页。 @param bytes: 页字节。 @param out: base64 缓冲。 @retval base64 视图。 */
std::string_view encodeBase64(std::span<const char> bytes, std::span<char> out) noexcept
{
    if (out.size() < 4U * ((bytes.size() + 2U) / kB64RawGroup)) {
        return {};
    }
    size_t written = 0U;
    for (size_t i = 0U; i < bytes.size(); i += kB64RawGroup) {
        const size_t remaining = bytes.size() - i;
        uint32_t bits = 0U;
        for (size_t j = 0U; j < kB64RawGroup; ++j) {
            bits <<= 8U;
            if (j < remaining) {
                bits |= static_cast<uint8_t>(bytes[i + j]); // 保留原始字节。
            }
        }
        out[written++] = kBase64[bits >> kB64Shift0];
        out[written++] = kBase64[(bits >> kB64Shift1) & kB64Mask];
        out[written++] = remaining >= 2U ? kBase64[(bits >> kB64BitsPerChar) & kB64Mask] : '=';
        out[written++] = remaining >= kB64RawGroup ? kBase64[bits & kB64Mask] : '=';
    }
    return {out.data(), written};
}

/** @brief 读严格十进制整数并区分类型与范围。 @param doc: 请求。 @param index: 字段 token。 @param min: 下限。 @param max: 上限。 @param[out] value: 仅成功时更新。 @retval S0 错误码或 0。 */
uint8_t number(const web::JsonDoc &doc, int32_t index, uint64_t min, uint64_t max,
               uint64_t &value) noexcept
{
    web::JsonType type{};
    if (!doc.typeOf(index, type) || type != web::JsonType::kNumber ||
        doc.raw(index).find_first_of(".eE") != std::string_view::npos) {
        return kBadRequest;
    }
    return doc.readUInt64(index, value, min, max) ? 0U : kRange;
}

/** 逐字段读取；记录第一个错误，便于一次列出整个操作的类型契约。 */
struct Args {
    const web::JsonDoc *doc{nullptr}; // 非空，指向本次请求的解析文档。
    int32_t object{web::kJsonNoToken};
    uint8_t code{};

    /** @brief 查找 args 的字段。 @param key: 键名。 @retval token 或 kJsonNoToken。 */
    [[nodiscard]] int32_t at(std::string_view key) const noexcept
    {
        return doc->findChild(object, key);
    }

    /** @brief 读取 u32 范围内的必需整数。 @param key: 键名。 @param max: 上限。 @param min: 下限。 @retval 数值，失败时为零并记录错误。 */
    uint32_t u32(std::string_view key, uint32_t max = UINT32_MAX, uint32_t min = 0U) noexcept
    {
        uint64_t value{};
        if (code == 0U) {
            code = number(*doc, at(key), min, max, value);
        }
        return static_cast<uint32_t>(value); // 上限为 u32。
    }
};

/** @brief 判断 CA3 操作。 @param op: 已识别的操作。 @return 属于 CA3 时为真。 */
bool isCa(Op op) noexcept
{
    return op >= Op::kCaGet && op <= Op::kCaReset;
}

/** @brief 判断 G6-2 配置操作。 @param op: 已识别的操作。 @return 属于 cfg.* 时为真。 */
bool isCfg(Op op) noexcept
{
    return op >= Op::kCfgKeys && op <= Op::kCfgSet;
}

/** @brief 判断 cfg.* 所需端口回调是否可用。 @param op: 操作。 @param cfgPort: 配置端口。 @retval 端口可用。 */
bool cfgPortReady(Op op, const CfgPort &cfgPort) noexcept
{
    switch (op) {
    case Op::kCfgKeys:
        return cfgPort.domain != nullptr && cfgPort.cfgRev != nullptr;
    case Op::kCfgGet:
        return cfgPort.get != nullptr && cfgPort.cfgRev != nullptr;
    case Op::kCfgSet:
        return cfgPort.post != nullptr && cfgPort.get != nullptr && cfgPort.domain != nullptr &&
               cfgPort.cfgRev != nullptr;
    default:
        return true;
    }
}

/** @brief 取得配置组名。 @param group: 配置组。 @retval 线格式名称。 */
std::string_view cfgGroupName(settings::CfgGroup group) noexcept
{
    constexpr std::array<std::string_view, 7U> kNames{"",        "ntrip", "gnss",  "report",
                                                      "netlost", "spk",   "bearer"};
    const auto index = static_cast<size_t>(group);
    return index < kNames.size() ? kNames[index] : std::string_view{};
}

/** @brief 取得配置来源名（协议只区分 console/web/phone/mqtt，内部来源归入 console）。 @param src: 调用方。 @retval 线格式名称。 */
std::string_view cfgSrcName(settings::Caller src) noexcept
{
    constexpr std::array<std::string_view, 5U> kNames{"console", "web", "phone", "console", "mqtt"};
    const auto index = static_cast<size_t>(src);
    return index < kNames.size() ? kNames[index] : std::string_view{};
}

/** @brief 取得 MQTT 权限模式名。 @param mode: 元数据模式。 @retval rw/staged/ro。 */
std::string_view mqttModeName(settings::MqttMode mode) noexcept
{
    switch (mode) {
    case settings::MqttMode::kRw:
        return "rw";
    case settings::MqttMode::kStaged:
        return "staged";
    case settings::MqttMode::kRo:
        return "ro";
    case settings::MqttMode::kNone:
    default:
        return "";
    }
}

/** @brief 取得键类型名。 @param kind: 键类型。 @retval 线格式类型名。 */
std::string_view keyKindName(settings::KeyKind kind) noexcept
{
    switch (kind) {
    case settings::KeyKind::kEnum:
        return "enum";
    case settings::KeyKind::kIntRange:
        return "int";
    case settings::KeyKind::kBool:
        return "bool";
    case settings::KeyKind::kText:
        return "text";
    case settings::KeyKind::kSource:
        return "source";
    case settings::KeyKind::kSatTrack:
        return "sat_track";
    case settings::KeyKind::kMac:
        return "mac";
    case settings::KeyKind::kSn:
        return "sn";
    case settings::KeyKind::kHeight:
        return "height";
    case settings::KeyKind::kSnPn:
        return "sn_pn";
    default:
        return "unknown";
    }
}

/** @brief 取得键归属模块名。 @param owner: 归属。 @retval 线格式名称。 */
std::string_view ownerName(settings::Owner owner) noexcept
{
    switch (owner) {
    case settings::Owner::kGnss:
        return "gnss";
    case settings::Owner::kStorage:
        return "storage";
    case settings::Owner::kNet:
        return "net";
    case settings::Owner::kNone:
    default:
        return "";
    }
}

/** @brief 解析虚拟只读配对键名。 @param name: 键名。 @retval 虚拟编号，非配对键为 0。 */
uint8_t pairKeyOf(std::string_view name) noexcept
{
    if (name == "pair.phone_confirm") {
        return kCfgPairPhone;
    }
    if (name == "pair.factory_bypass") {
        return kCfgPairFactory;
    }
    return 0U;
}

/** @brief 把缓存键编号转为线路键名。 @param raw: KeyId 或虚拟编号。 @retval 键名，失败为空。 */
std::string_view cfgKeyName(uint8_t raw) noexcept
{
    if (raw == kCfgPairPhone) {
        return "pair.phone_confirm";
    }
    if (raw == kCfgPairFactory) {
        return "pair.factory_bypass";
    }
    const auto *spec = settings::keyAt(static_cast<settings::KeyId>(raw));
    return spec != nullptr ? spec->name : std::string_view{};
}

struct CfgKeyRef {
    uint8_t raw{};
    bool pair{};
};

/** @brief 统计 cfg.keys 可见键总数（白名单注册键 + 2 个虚拟只读键）。 @retval 键数。 */
size_t visibleKeyCount() noexcept
{
    size_t count = 0U;
    for (const settings::KeySpec &spec : settings::keyTable()) {
        if (settings::cfgMeta(spec.id).mqtt != settings::MqttMode::kNone) {
            ++count;
        }
    }
    return count + 2U;
}

/** @brief 按固定顺序取得 cfg.keys 的第 index 个键。 @param index: 从零开始的序号。 @param[out] out: 键引用。 @retval 序号有效。 */
bool visibleKeyAt(size_t index, CfgKeyRef &out) noexcept
{
    size_t current = 0U;
    for (const settings::KeySpec &spec : settings::keyTable()) {
        if (settings::cfgMeta(spec.id).mqtt == settings::MqttMode::kNone) {
            continue;
        }
        if (current == index) {
            // KeyId 底层为 uint8_t，保留完整编号。
            out = {.raw = static_cast<uint8_t>(spec.id), .pair = false};
            return true;
        }
        ++current;
    }
    if (index == current) {
        out = {.raw = kCfgPairPhone, .pair = true};
        return true;
    }
    if (index == current + 1U) {
        out = {.raw = kCfgPairFactory, .pair = true};
        return true;
    }
    return false;
}

/** @brief 查询键当前取值域；动态域不可用时尝试静态域以便仍描述范围。 @param port: 配置端口。 @param id: 键。 @param[out] out: 域。 @retval 域可用。 */
bool cfgKeyDomain(const CfgPort &port, settings::KeyId id, settings::Domain &out) noexcept
{
    out = {};
    if (port.domain != nullptr && port.domain(port.ctx, id, out) && out.supported) {
        return true;
    }
    const auto *spec = settings::keyAt(id);
    if (spec != nullptr && spec->domain != nullptr) {
        spec->domain({}, false, out);
        return out.supported;
    }
    return false;
}

/** @brief 记录协议错误上下文。 @param reply: 应答。 @param code: 结果码。 @param kind: 0 无/1 key/2 group。 @param key: KeyId 或虚拟键编号。 @param group: 配置组。 @param owner: 归属。 @retval 原样返回 code。 */
uint8_t cfgError(Reply &reply, uint8_t code, uint8_t kind = 0U, uint8_t key = 0U,
                 uint8_t group = 0U, uint8_t owner = 0U) noexcept
{
    reply.errKind = kind;
    reply.errKey = key;
    reply.errGroup = group;
    reply.errOwner = owner;
    return code;
}

/** @brief 将小写十六进制字符转为半字节。 @param ch: 已校验为 [0-9a-f] 的字符。 @return 0..15。 */
uint8_t hexNibble(char ch) noexcept
{
    constexpr uint8_t kHexLetterBase = 10U;
    // 调用前已由 find_first_not_of 校验范围，差值必落在 0..15。
    return static_cast<uint8_t>(ch <= '9' ? ch - '0' : ch - 'a' + kHexLetterBase);
}

/** @brief 解析并原位解码 CA3 分片。 @param doc: JSON 文档。 @param object: 参数对象 token。 @param rx: 可覆盖的输入缓冲。 @param op: CA3 操作。 @param req: 请求输出。 @return 线路结果码。 */
uint8_t decodeCa(const web::JsonDoc &doc, int32_t object, std::span<char> rx, Op op,
                 CaRequest &req) noexcept
{
    Args args{&doc, object};
    std::array<char, ca::HexHash{}.size()> str{};
    std::string_view decoded;
    if (!doc.decodeString(args.at("target"), str, decoded)) {
        return kBadRequest;
    }
    req.target = ca::targetOf(decoded);
    if (req.target == ca::Target::kInvalid) {
        return kBadRequest;
    }
    req.command = op == Op::kCaGet   ? CaCommand::kGet
                  : op == Op::kCaSet ? CaCommand::kSet
                                     : CaCommand::kReset;
    if (op != Op::kCaSet) {
        return 0U;
    }

    constexpr size_t kMaxPages = (ca::kMaxPem + kCaPageBytes - 1U) / kCaPageBytes;
    req.size = static_cast<uint16_t>(args.u32("size", ca::kMaxPem, 1U));
    req.page = static_cast<uint8_t>(args.u32("page", kMaxPages - 1U));
    const auto pages = args.u32("pages", kMaxPages, 1U);
    if (args.code != 0U) {
        return args.code;
    }
    if (req.page >= pages || pages != (req.size + kCaPageBytes - 1U) / kCaPageBytes) {
        return kTxnInvalid;
    }
    if (!doc.decodeString(args.at("sha256"), str, decoded) ||
        decoded.size() != req.hash.size() * 2U ||
        decoded.find_first_not_of("0123456789abcdef") != decoded.npos) {
        return kBadRequest;
    }
    constexpr uint8_t kHexShift = 4U;
    for (size_t i = 0U; i < req.hash.size(); ++i) {
        // 半字节拼接结果为 0..255，窄化安全。
        req.hash[i] = static_cast<uint8_t>((hexNibble(decoded[i * 2U]) << kHexShift) |
                                           hexNibble(decoded[(i * 2U) + 1U]));
    }
    if (!doc.decodeString(args.at("pem_b64"), rx, decoded)) {
        return kBadRequest;
    }
    const auto size = decodeBase64(decoded, rx.first(kCaPageBytes));
    if (size != std::min(kCaPageBytes, req.size - req.page * kCaPageBytes)) {
        return kBadRequest;
    }
    // char 与 uint8_t 按字节表示等价，rx 缓冲由上层在本次处理期保持有效，零拷贝复用避免 768 B 栈帧。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    req.data = {reinterpret_cast<const uint8_t *>(rx.data()), size};
    return 0U;
}

/** @brief 映射 CA 存储结果。 @param result: CA 结果。 @return 线路错误码。 */
uint8_t caCode(ca::Result result) noexcept
{
    switch (result) {
    case ca::Result::kOk:
        return 0U;
    case ca::Result::kBusy:
        return kBusy;
    case ca::Result::kSize:
        return kRange;
    case ca::Result::kTransaction:
        return kTxnInvalid;
    case ca::Result::kDigest:
        return 4U;
    case ca::Result::kNotPem:
        return kCaParseFail;
    case ca::Result::kNotCa:
        return kCaNotCa;
    case ca::Result::kExpired:
        return kCaExpired;
    case ca::Result::kNotFound:
        return 32U;
    case ca::Result::kTarget:
        return kBadRequest;
    default:
        return kStorage;
    }
}

/** @brief 解析 patch 的可变成员，名称解码到交换区。 @param args: 参数读取器。 @param req: 交换区。 @retval 线路状态。 */
uint8_t patch(Args &args, Exchange &req) noexcept
{
    auto &op = req.edit;
    const auto name = args.at("name");
    if (name != web::kJsonNoToken) {
        std::string_view decoded;
        if (!args.doc->decodeString(name, req.name, decoded) || decoded.empty() ||
            decoded.size() > fence::kNameBytes || decoded.find('\0') != decoded.npos) {
            return kBadRequest;
        }
        std::memmove(req.name.data(), decoded.data(), decoded.size());
        // 名称是定长 UTF-8 字节，不包含结尾 NUL。
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char 与 uint8_t 同宽，只读字节视图。
        op.name = {reinterpret_cast<const uint8_t *>(req.name.data()), decoded.size()};
    }
    if (args.at("enable") != web::kJsonNoToken) {
        op.enabled = static_cast<uint8_t>(args.u32("enable", 1U)); // 上限 1 落 uint8_t。
    }
    if (args.at("warn_type") != web::kJsonNoToken) {
        op.warnType = static_cast<uint8_t>(args.u32("warn_type", 2U, 1U)); // 1..2 落 uint8_t。
    }
    if (args.at("type") != web::kJsonNoToken) {
        // kTypes - 1 在 uint8_t 范围内。
        op.fenceType = static_cast<uint8_t>(args.u32("type", fence::kTypes - 1U));
    }
    constexpr std::array<std::string_view, 3> kOutputs{"led_warn", "motor_warn", "beep_warn"};
    op.outputFields = 0U;
    for (size_t i = 0U; i < kOutputs.size(); ++i) {
        if (args.at(kOutputs[i]) != web::kJsonNoToken) {
            if (op.outputs == kUnknownByte) {
                op.outputs = 0U;
            }
            // 下标和 0/1 值限定至三位输出掩码。
            op.outputFields |= static_cast<uint8_t>(1U << i);
            op.outputs |= static_cast<uint8_t>(args.u32(kOutputs[i], 1U) << i);
        }
    }
    const bool changed = !op.name.empty() || op.enabled != kUnknownByte ||
                         op.warnType != kUnknownByte || op.fenceType != kUnknownByte ||
                         op.outputFields != 0U;
    return changed ? args.code : kBadRequest;
}

/** @brief 解析整份档案。 @param args: 参数读取器。 @param edit: 写入前提和档案输出。 */
void profile(Args &args, fence::FenceOp &edit) noexcept
{
    constexpr uint32_t kMaxProfileMode = 3U;
    constexpr uint32_t kMaxBlinkMs = 2000U;
    constexpr uint32_t kMinBlinkMs = 100U;
    edit.ifVer = args.u32("if_profile_rev");
    auto &entry = edit.profile.emplace();
    // 各字段范围由读取器检查，成功值均可窄化至相应字段。
    entry.mode = static_cast<uint8_t>(args.u32("mode", kMaxProfileMode));
    // kLimitsSounds - 1 在 uint8_t 范围内。
    entry.sound = static_cast<uint8_t>(args.u32("sound", fence::kLimitsSounds - 1U));
    if (!args.doc->isNull(args.at("blink_ms"))) {
        // kMaxBlinkMs 在 uint16_t 范围内。
        entry.blinkMs = static_cast<uint16_t>(args.u32("blink_ms", kMaxBlinkMs));
        if (args.code == 0U && entry.blinkMs != 0U && entry.blinkMs < kMinBlinkMs) {
            args.code = kRange;
        }
    }
    // motor 范围 0..1，窄化安全。
    entry.motor = static_cast<uint8_t>(args.u32("motor", 1U));
}

/** @brief 读取通用槽位、版本前提与事务号。 @param args: 参数读取器。 @param req: 共享交换区。 */
void decodeCommonFields(Args &args, Exchange &req) noexcept
{
    const auto kind = req.reply.op;
    auto &edit = req.edit;
    if (kind == Op::kGet || kind == Op::kPut || kind == Op::kPatch || kind == Op::kDel) {
        // kSlots - 1 在 uint8_t 范围内。
        edit.slot = static_cast<uint8_t>(args.u32("slot", fence::kSlots - 1U));
        if (kind != Op::kGet || args.at("if_ver") != web::kJsonNoToken) {
            edit.ifVer = args.u32("if_ver");
        }
    } else if (kind == Op::kProfileGet || kind == Op::kProfileSet) {
        // kTypes - 1 在 uint8_t 范围内。
        edit.slot = static_cast<uint8_t>(args.u32("type", fence::kTypes - 1U));
    }
    req.reply.slot = edit.slot;
    if (kind == Op::kBegin || kind == Op::kAbort || kind == Op::kCommit ||
        (kind == Op::kPut && args.at("txn") != web::kJsonNoToken)) {
        req.txn = args.u32("txn", UINT32_MAX, 1U);
    }
}

/** @brief 解码 fence.put 记录载荷到 rx 缓冲。 @param args: 参数读取器。 @param req: 共享交换区。 @param rx: 可覆盖解码工作区。 @retval S0 状态。 */
uint8_t decodePutArgs(Args &args, Exchange &req, std::span<char> rx) noexcept
{
    req.edit.kind = fence::Op::kPut;
    req.reply.slots.crcs[0] = args.u32("crc");
    if (args.code != 0U) {
        return args.code;
    }
    std::string_view text;
    if (!args.doc->decodeString(args.at("rec"), rx, text)) {
        return kBadRequest;
    }
    const auto size = decodeBase64(text, rx);
    if (size == 0U) {
        return kBadRequest;
    }
    // RX 中的 JSON 已消费，字节将借给 kLink 校验与写入。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char 与 uint8_t 同宽，只读字节视图。
    req.edit.record = {reinterpret_cast<const uint8_t *>(rx.data()), size};
    return 0U;
}

/** @brief 解码 fence.get 分页参数与前提校验。 @param args: 参数读取器。 @param req: 共享交换区。 @retval S0 状态。 */
uint8_t decodeGetArgs(Args &args, Exchange &req) noexcept
{
    if (args.at("page") != web::kJsonNoToken) {
        // kMaxPage 在 uint16_t 范围内。
        req.reply.page = static_cast<uint16_t>(args.u32("page", kMaxPage));
    }
    if (args.code == 0U && req.reply.page != 0U) {
        if (!req.edit.ifVer) {
            return kBadRequest;
        }
        if (*req.edit.ifVer == 0U) {
            return kRange;
        }
    }
    req.reply.hasIfVer = req.edit.ifVer.has_value();
    return args.code;
}

/** @brief 解析已识别操作的参数。 @param doc: JSON 文档。 @param object: 参数对象 token，缺省时视为空对象。 @param req: 共享交换区。 @param rx: 解码工作区，可覆盖消费完的输入。 @retval S0 状态。 */
uint8_t decodeArgs(const web::JsonDoc &doc, int32_t object, Exchange &req,
                   std::span<char> rx) noexcept
{
    auto &edit = req.edit;
    Args args{&doc, object};
    decodeCommonFields(args, req);
    if (args.code != 0U) {
        return args.code;
    }
    switch (req.reply.op) {
    case Op::kGet:
        return decodeGetArgs(args, req);
    case Op::kPut:
        return decodePutArgs(args, req, rx);
    case Op::kPatch:
        edit.kind = fence::Op::kPatch;
        return patch(args, req);
    case Op::kDel:
        edit.kind = fence::Op::kDel;
        break;
    case Op::kBegin:
        edit.ifVer = args.u32("if_set_ver");
        // kSlots 在 uint8_t 范围内。
        edit.slot = static_cast<uint8_t>(args.u32("count", fence::kSlots));
        break;
    case Op::kProfileSet:
        edit.kind = fence::Op::kProfile;
        profile(args, edit);
        break;
    case Op::kAlarmRemote:
        // active 范围 0..1，窄化安全。
        req.reply.alarm = static_cast<uint8_t>(args.u32("active", 1U));
        break;
    default:
        break;
    }
    return args.code;
}

/** @brief 解析 cfg.keys 分页参数。 @param doc: 文档。 @param argsObj: args 对象。 @param port: 配置端口。 @param[out] reply: 应答。 @retval S0 状态。 */
uint8_t decodeCfgKeys(const web::JsonDoc &doc, int32_t argsObj, const CfgPort &port,
                      Reply &reply) noexcept
{
    uint64_t page = 0U;
    const int32_t pageTok = doc.findChild(argsObj, "page");
    if (pageTok != web::kJsonNoToken) {
        web::JsonType type{};
        if (!doc.typeOf(pageTok, type) || type != web::JsonType::kNumber ||
            doc.raw(pageTok).find_first_of(".eE") != std::string_view::npos) {
            return kBadRequest;
        }
        if (!doc.readUInt64(pageTok, page, 0U, UINT32_MAX)) {
            return kRange;
        }
    }
    const size_t total = visibleKeyCount();
    const uint32_t pages = static_cast<uint32_t>((total + kCfgKeysPerPage - 1U) / kCfgKeysPerPage);
    if (page >= pages) {
        return kRange;
    }
    // 页数远小于 uint16_t 上限，窄化安全。
    reply.page = static_cast<uint16_t>(page);
    // 页数远小于 uint16_t 上限，窄化安全。
    reply.pages = static_cast<uint16_t>(pages);
    reply.cfgRev = port.cfgRev(port.ctx);
    return 0U;
}

/** @brief 解析 cfg.get 的单个键并预检可读性。 @param doc: 文档。 @param tok: 键 token。 @param port: 配置端口。 @param scratch: 键名暂存。 @param[out] reply: 应答。 @param[out] raw: 缓存键编号。 @retval S0 状态。 */
uint8_t resolveCfgGetKey(const web::JsonDoc &doc, int32_t tok, const CfgPort &port,
                         std::span<char> scratch, Reply &reply, uint8_t &raw) noexcept
{
    if (!doc.isString(tok)) {
        return kBadRequest;
    }
    std::string_view name;
    if (!doc.decodeString(tok, scratch, name)) {
        return kBadRequest;
    }
    const uint8_t pair = pairKeyOf(name);
    if (pair != 0U) {
        bool phone = false;
        bool factory = false;
        if (port.pairPolicy == nullptr || !port.pairPolicy(port.ctx, phone, factory)) {
            return kUnsupported;
        }
        raw = pair;
        return 0U;
    }
    const auto *spec = settings::findKey(name);
    if (spec == nullptr) {
        return cfgError(reply, kUnsupported);
    }
    // KeyId 底层为 uint8_t，保留完整编号。
    raw = static_cast<uint8_t>(spec->id);
    if (settings::cfgMeta(spec->id).mqtt == settings::MqttMode::kNone) {
        return cfgError(reply, kUnauthorized, 1U, raw);
    }
    settings::Value value{};
    if (port.get == nullptr || !port.get(port.ctx, spec->id, value)) {
        return kUnsupported;
    }
    return 0U;
}

/** @brief 解析 cfg.get 键列表并预检可读性。 @param doc: 文档。 @param argsObj: args 对象。 @param port: 配置端口。 @param[out] reply: 应答。 @param[out] outKeys: 缓存键列表。 @param[out] outCount: 键数。 @retval S0 状态。 */
uint8_t decodeCfgGet(const web::JsonDoc &doc, int32_t argsObj, const CfgPort &port, Reply &reply,
                     std::span<uint8_t> outKeys, uint8_t &outCount) noexcept
{
    const int32_t keysTok = doc.findChild(argsObj, "keys");
    if (!doc.isArray(keysTok)) {
        return kBadRequest;
    }
    const size_t count = doc.childCount(keysTok);
    if (count == 0U || count > kMaxCfgItems) {
        return kBadRequest;
    }
    outCount = 0U;
    std::array<char, kCfgKeyNameBytes> scratch{};
    for (int32_t tok = doc.firstChild(keysTok); tok != web::kJsonNoToken;
         tok = doc.nextSibling(tok, keysTok)) {
        uint8_t raw = 0U;
        const uint8_t code = resolveCfgGetKey(doc, tok, port, scratch, reply, raw);
        if (code != 0U) {
            return code;
        }
        const auto used = std::span{outKeys}.first(outCount);
        if (std::ranges::find(used, raw) != used.end()) {
            return kBadRequest;
        }
        outKeys[outCount] = raw;
        ++outCount;
    }
    reply.cfgRev = port.cfgRev(port.ctx);
    return 0U;
}

/** @brief 解析 cfg.set 可选 if_rev。 @param doc: 文档。 @param argsObj: args 对象。 @param[out] request: 交接请求。 @retval S0 状态。 */
uint8_t decodeCfgIfRev(const web::JsonDoc &doc, int32_t argsObj, CfgRequest &request) noexcept
{
    const int32_t ifRevTok = doc.findChild(argsObj, "if_rev");
    if (ifRevTok == web::kJsonNoToken) {
        return 0U;
    }
    web::JsonType type{};
    if (!doc.typeOf(ifRevTok, type) || type != web::JsonType::kNumber ||
        doc.raw(ifRevTok).find_first_of(".eE") != std::string_view::npos) {
        return kBadRequest;
    }
    uint64_t value = 0U;
    if (!doc.readUInt64(ifRevTok, value, 0U, UINT32_MAX)) {
        return kRange;
    }
    request.hasIfRev = true;
    // 已限制到 u32，窄化安全。
    request.ifRev = static_cast<uint32_t>(value);
    return 0U;
}

/** @brief 解析 cfg.set 单个键名并校验白名单/模式。 @param doc: 文档。 @param tok: 键值对 token。 @param scratch: 键名暂存。 @param[out] reply: 应答。 @param[out] id: 键编号。 @param[out] meta: 键元数据。 @retval S0 状态。 */
uint8_t resolveCfgWriteKey(const web::JsonDoc &doc, int32_t tok, std::span<char> scratch,
                           Reply &reply, settings::KeyId &id, settings::CfgMeta &meta) noexcept
{
    std::string_view name;
    if (!web::decodeJsonString(doc.keyRaw(tok), scratch, name)) {
        return kBadRequest;
    }
    const uint8_t pair = pairKeyOf(name);
    if (pair != 0U) {
        return cfgError(reply, kUnauthorized, 1U, pair);
    }
    const auto *spec = settings::findKey(name);
    if (spec == nullptr) {
        return cfgError(reply, kUnsupported);
    }
    meta = settings::cfgMeta(spec->id);
    if (meta.mqtt == settings::MqttMode::kNone || meta.mqtt == settings::MqttMode::kRo) {
        // KeyId 底层为 uint8_t，保留完整编号。
        return cfgError(reply, kUnauthorized, 1U, static_cast<uint8_t>(spec->id));
    }
    id = spec->id;
    return 0U;
}

/** @brief 收集同一组的 cfg.set 键列表。 @param doc: 文档。 @param itemsTok: items 对象。 @param[out] tokens: 值 token 列表。 @param[out] ids: 键编号列表。 @param[out] count: 键数。 @param[out] group: 组。 @param[out] reply: 应答。 @retval S0 状态。 */
uint8_t collectCfgWriteItems(const web::JsonDoc &doc, int32_t itemsTok,
                             std::array<int32_t, kMaxCfgItems> &tokens,
                             std::array<settings::KeyId, kMaxCfgItems> &ids, size_t &count,
                             settings::CfgGroup &group, Reply &reply) noexcept
{
    std::array<char, kCfgKeyNameBytes> scratch{};
    group = settings::CfgGroup::kNone;
    bool haveGroup = false;
    bool sameGroup = true;
    size_t index = 0U;
    for (int32_t tok = doc.firstChild(itemsTok); tok != web::kJsonNoToken;
         tok = doc.nextSibling(tok, itemsTok), ++index) {
        settings::KeyId id{};
        settings::CfgMeta meta{};
        const uint8_t code = resolveCfgWriteKey(doc, tok, scratch, reply, id, meta);
        if (code != 0U) {
            return code;
        }
        if (!haveGroup) {
            group = meta.group;
            haveGroup = true;
        } else if (meta.group != group) {
            sameGroup = false;
        }
        tokens[index] = tok;
        ids[index] = id;
    }
    count = index;
    if (!sameGroup) {
        return kBadRequest;
    }
    return 0U;
}

/** @brief 解码 cfg.set 布尔值。 @param doc: 文档。 @param tok: 值 token。 @param type: 已查类型。 @param outBuf: 输出缓冲。 @param[out] len: 写入长度。 @retval S0 状态。 */
uint8_t decodeCfgBoolValue(const web::JsonDoc &doc, int32_t tok, web::JsonType type,
                           std::span<char> outBuf, size_t &len) noexcept
{
    if (type != web::JsonType::kBool) {
        return kBadRequest;
    }
    const auto raw = doc.raw(tok);
    if ((raw != "true" && raw != "false") || outBuf.empty()) {
        return kBadRequest;
    }
    outBuf[0] = raw == "true" ? '1' : '0';
    len = 1U;
    return 0U;
}

/** @brief 解码 cfg.set 整数/枚举值。 @param doc: 文档。 @param tok: 值 token。 @param type: 已查类型。 @param spec: 键定义。 @param dom: 取值域。 @param rawId: 键编号。 @param outBuf: 输出缓冲。 @param[out] reply: 应答。 @param[out] len: 写入长度。 @retval S0 状态。 */
uint8_t decodeCfgNumberValue(const web::JsonDoc &doc, int32_t tok, web::JsonType type,
                             const settings::KeySpec &spec, const settings::Domain &dom,
                             uint8_t rawId, std::span<char> outBuf, Reply &reply,
                             size_t &len) noexcept
{
    if (type != web::JsonType::kNumber ||
        doc.raw(tok).find_first_of(".eE") != std::string_view::npos) {
        return kBadRequest;
    }
    int32_t number = 0;
    if (!doc.readInt32(tok, number, INT32_MIN, INT32_MAX)) {
        return cfgError(reply, kRange, 1U, rawId);
    }
    std::array<char, 16U> numberBuf{};
    const auto encoded = std::to_chars(numberBuf.begin(), numberBuf.end(), number);
    if (encoded.ec != std::errc{}) {
        return cfgError(reply, kBadRequest, 1U, rawId);
    }
    const auto digits = static_cast<size_t>(encoded.ptr - numberBuf.begin());
    const std::string_view text{numberBuf.data(), digits};
    settings::CanonicalValue canonical{};
    if (settings::validateValue(spec, dom, text, canonical) != settings::Error::kOk) {
        return cfgError(reply, kRange, 1U, rawId);
    }
    if (text.size() > outBuf.size()) {
        return kBadRequest;
    }
    std::copy(text.begin(), text.end(), outBuf.begin());
    len = text.size();
    return 0U;
}

/** @brief 解码 cfg.set 文本值。 @param doc: 文档。 @param tok: 值 token。 @param type: 已查类型。 @param spec: 键定义。 @param rawId: 键编号。 @param outBuf: 输出缓冲。 @param[out] reply: 应答。 @param[out] len: 写入长度。 @retval S0 状态。 */
uint8_t decodeCfgTextValue(const web::JsonDoc &doc, int32_t tok, web::JsonType type,
                           const settings::KeySpec &spec, uint8_t rawId, std::span<char> outBuf,
                           Reply &reply, size_t &len) noexcept
{
    if (type != web::JsonType::kString) {
        return kBadRequest;
    }
    std::string_view decoded;
    if (!doc.decodeString(tok, outBuf, decoded) || !settings::validRegisteredText(spec, decoded) ||
        decoded.size() > outBuf.size()) {
        return cfgError(reply, kRange, 1U, rawId);
    }
    if (decoded.data() != outBuf.data()) {
        std::copy(decoded.begin(), decoded.end(), outBuf.begin());
    }
    len = decoded.size();
    return 0U;
}

/** @brief 解码 cfg.set 来源值。 @param doc: 文档。 @param tok: 值 token。 @param type: 已查类型。 @param spec: 键定义。 @param dom: 取值域。 @param rawId: 键编号。 @param outBuf: 输出缓冲。 @param[out] reply: 应答。 @param[out] len: 写入长度。 @retval S0 状态。 */
uint8_t decodeCfgSourceValue(const web::JsonDoc &doc, int32_t tok, web::JsonType type,
                             const settings::KeySpec &spec, const settings::Domain &dom,
                             uint8_t rawId, std::span<char> outBuf, Reply &reply,
                             size_t &len) noexcept
{
    if (type != web::JsonType::kString) {
        return kBadRequest;
    }
    std::array<char, 8U> sourceBuf{};
    std::string_view decoded;
    settings::CanonicalValue canonical{};
    if (!doc.decodeString(tok, sourceBuf, decoded) ||
        settings::validateValue(spec, dom, decoded, canonical) != settings::Error::kOk) {
        return cfgError(reply, kRange, 1U, rawId);
    }
    if (decoded.size() > outBuf.size()) {
        return kBadRequest;
    }
    std::copy(decoded.begin(), decoded.end(), outBuf.begin());
    len = decoded.size();
    return 0U;
}

/** @brief 按键类型校验并解码 cfg.set 值。 @param doc: 文档。 @param tok: 值 token。 @param spec: 键定义。 @param dom: 取值域。 @param outBuf: 值输出缓冲。 @param[out] reply: 应答。 @param[out] len: 写入长度。 @retval S0 状态。 */
uint8_t decodeCfgValue(const web::JsonDoc &doc, int32_t tok, const settings::KeySpec &spec,
                       const settings::Domain &dom, std::span<char> outBuf, Reply &reply,
                       size_t &len) noexcept
{
    web::JsonType type{};
    if (!doc.typeOf(tok, type)) {
        return kBadRequest;
    }
    // KeyId 底层为 uint8_t，保留完整编号。
    const uint8_t rawId = static_cast<uint8_t>(spec.id);
    switch (spec.type) {
    case settings::KeyKind::kBool:
        return decodeCfgBoolValue(doc, tok, type, outBuf, len);
    case settings::KeyKind::kIntRange:
    case settings::KeyKind::kEnum:
        return decodeCfgNumberValue(doc, tok, type, spec, dom, rawId, outBuf, reply, len);
    case settings::KeyKind::kText:
        return decodeCfgTextValue(doc, tok, type, spec, rawId, outBuf, reply, len);
    case settings::KeyKind::kSource:
        return decodeCfgSourceValue(doc, tok, type, spec, dom, rawId, outBuf, reply, len);
    default:
        return kUnsupported;
    }
}

/** @brief 逐项校验并编码 cfg.set 值到交接请求。 @param doc: 文档。 @param tokens: 值 token 列表。 @param ids: 键编号列表。 @param count: 键数。 @param port: 配置端口。 @param[out] request: 交接请求。 @param[out] reply: 应答。 @retval S0 状态。 */
uint8_t decodeCfgWriteValues(const web::JsonDoc &doc,
                             const std::array<int32_t, kMaxCfgItems> &tokens,
                             const std::array<settings::KeyId, kMaxCfgItems> &ids, size_t count,
                             const CfgPort &port, CfgRequest &request, Reply &reply) noexcept
{
    for (size_t i = 0U; i < count; ++i) {
        const auto id = ids[i];
        const auto *spec = settings::keyAt(id);
        if (spec == nullptr) {
            return cfgError(reply, kUnsupported);
        }
        settings::Domain dom{};
        if (port.domain == nullptr || !port.domain(port.ctx, id, dom) || !dom.supported) {
            return kUnsupported;
        }
        const size_t offset = request.valueBytes;
        const auto outBuf = std::span{request.values}.subspan(offset);
        size_t len = 0U;
        const uint8_t code = decodeCfgValue(doc, tokens[i], *spec, dom, outBuf, reply, len);
        if (code != 0U) {
            return code;
        }
        if (len > UINT8_MAX) {
            return kBadRequest;
        }
        // 偏移已由 kMaxCfgValueBytes 缓冲限制，窄化安全。
        const auto offset16 = static_cast<uint16_t>(offset);
        // len 已限制在 UINT8_MAX 内，窄化安全。
        const auto len8 = static_cast<uint8_t>(len);
        request.items[i] = {.id = id, .offset = offset16, .len = len8};
        // 总长度不超过 kMaxCfgValueBytes，窄化安全。
        request.valueBytes = static_cast<uint16_t>(offset + len);
    }
    return 0U;
}

/** @brief 校验 TLS 切换是否同单携带 host 与 port。 @param request: 交接请求。 @param port: 配置端口。 @param tlsId: TLS 键。 @param hostId: host 键。 @param portId: port 键。 @retval 约束满足。 */
bool cfgTlsPeerPresent(const CfgRequest &request, const CfgPort &port, settings::KeyId tlsId,
                       settings::KeyId hostId, settings::KeyId portId) noexcept
{
    bool hasTls = false;
    bool hasHost = false;
    bool hasPort = false;
    uint16_t tlsOffset = 0U;
    for (size_t i = 0U; i < request.count; ++i) {
        const auto id = request.items[i].id;
        if (id == tlsId) {
            hasTls = true;
            tlsOffset = request.items[i].offset;
        } else if (id == hostId) {
            hasHost = true;
        } else if (id == portId) {
            hasPort = true;
        }
    }
    if (!hasTls) {
        return true;
    }
    const bool next = request.values[tlsOffset] == '1';
    settings::Value current{};
    bool currentTls = false;
    if (port.get != nullptr && port.get(port.ctx, tlsId, current)) {
        currentTls =
            current.kind == settings::ValueKind::kBool ? current.boolVal : current.number != 0;
    }
    return next == currentTls || (hasHost && hasPort);
}

/** @brief 校验 cfg.set 的 if_rev。 @param request: 交接请求。 @param port: 配置端口。 @param[out] reply: 应答。 @retval S0 状态或冲突。 */
uint8_t checkCfgIfRev(const CfgRequest &request, const CfgPort &port, Reply &reply) noexcept
{
    if (!request.hasIfRev) {
        return 0U;
    }
    const uint32_t current = port.cfgRev(port.ctx);
    if (request.ifRev != current) {
        reply.cfgRev = current;
        return kConflict;
    }
    return 0U;
}

/** @brief 解析并整单校验 cfg.set。 @param doc: 文档。 @param argsObj: args 对象。 @param port: 配置端口。 @param[out] work: 交接作业。 @param[out] reply: 应答。 @param[out] posted: 已成功投递给 kLink。 @retval S0 状态。 */
uint8_t decodeCfgSet(const web::JsonDoc &doc, int32_t argsObj, const CfgPort &port, CfgWork &work,
                     Reply &reply, bool &posted) noexcept
{
    posted = false;
    work.request = {};
    work.outcome = {};
    const int32_t itemsTok = doc.findChild(argsObj, "items");
    if (!doc.isObject(itemsTok)) {
        return kBadRequest;
    }
    const size_t count = doc.childCount(itemsTok);
    if (count == 0U || count > kMaxCfgItems) {
        return kBadRequest;
    }
    uint8_t code = decodeCfgIfRev(doc, argsObj, work.request);
    if (code != 0U) {
        return code;
    }
    std::array<int32_t, kMaxCfgItems> tokens{};
    std::array<settings::KeyId, kMaxCfgItems> ids{};
    settings::CfgGroup group = settings::CfgGroup::kNone;
    size_t itemCount = 0U;
    code = collectCfgWriteItems(doc, itemsTok, tokens, ids, itemCount, group, reply);
    if (code != 0U) {
        return code;
    }
    // itemCount <= kMaxCfgItems(16)，窄化安全。
    work.request.count = static_cast<uint8_t>(itemCount);
    code = decodeCfgWriteValues(doc, tokens, ids, itemCount, port, work.request, reply);
    if (code != 0U) {
        return code;
    }
    if (group == settings::CfgGroup::kNtrip &&
        !cfgTlsPeerPresent(work.request, port, settings::kNtripTls, settings::KeyId::kNtripHost,
                           settings::KeyId::kNtripPort)) {
        return kBadRequest;
    }
    if (group == settings::CfgGroup::kBearer &&
        !cfgTlsPeerPresent(work.request, port, settings::KeyId::kMqttTls,
                           settings::KeyId::kMqttHost, settings::KeyId::kMqttPort)) {
        return kBadRequest;
    }
    if (group == settings::CfgGroup::kBearer && staged::anyBusy()) {
        return cfgError(reply, kBusy);
    }
    code = checkCfgIfRev(work.request, port, reply);
    if (code != 0U) {
        return code;
    }
    if (port.post == nullptr) {
        return kUnsupported;
    }
    work.done.store(false, std::memory_order_relaxed);
    if (!port.post(port.ctx, work)) {
        return kBusy;
    }
    posted = true;
    return 0U;
}

/** @brief 构造协议错误文本。 @param code: 已映射到 S0 的状态。 @retval 固定消息。 */
std::string_view message(uint8_t code) noexcept
{
    constexpr std::array<std::string_view, 11> kCommon{"ok",
                                                       "BAD_REQUEST",
                                                       "UNSUPPORTED",
                                                       "OUT_OF_RANGE",
                                                       "CRC_MISMATCH",
                                                       "BUSY",
                                                       "STORAGE_FAIL",
                                                       "NOT_AUTHORIZED",
                                                       "TXN_INVALID",
                                                       "VERSION_CONFLICT",
                                                       "PAYLOAD_TOO_LARGE"};
    constexpr std::array<std::string_view, 4> kFence{"NOT_FOUND", "DUPLICATE_NAME",
                                                     "REVISION_EXHAUSTED", "TXN_COUNT_MISMATCH"};
    constexpr std::array<std::string_view, 3U> kCa{"CA_PARSE_FAIL", "CA_NOT_CA", "CA_EXPIRED"};
    if (code >= kCaParseFail && code <= kCaExpired) {
        return kCa[code - kCaParseFail];
    }
    if (code == kCfgApplyFail) {
        return "CFG_APPLY_FAIL";
    }
    if (code < kCommon.size()) {
        return kCommon[code];
    }
    return code >= 32U && code - 32U < kFence.size() ? kFence[code - 32U] : kCommon[kStorage];
}

/** @brief 用 JSON null 替换输出器生成的空字符串。 @param out: 输出。 @param size: 载荷长度。 @param field: 含引号与冒号的字段名。 @return 替换后的长度。 */
size_t nullField(std::span<char> out, size_t size, std::string_view field) noexcept
{
    constexpr std::string_view kNullLiteral = "null";
    auto position = std::string_view{out.data(), size}.find(field);
    if (position == std::string_view::npos || out.size() - size < 2U) {
        return 0U;
    }
    position += field.size();
    const size_t tailLen = size - position - 2U;
    std::ranges::copy_backward(out.subspan(position + 2U, tailLen),
                               out.subspan(position + kNullLiteral.size(), tailLen).end());
    std::ranges::copy(kNullLiteral, out.subspan(position).begin());
    return size + 2U;
}

/** @brief 编码应答列表中的单条对象。 @param w: 编码器。 @param value: 应答快照。 @param index: 条目下标。 @param[out] defaultBlink: 是否需将 blink_ms 替换为 null。 @retval 写入成功。 */
bool encodeListItem(web::JsonWriter &w, const Reply &value, size_t index,
                    bool &defaultBlink) noexcept
{
    w.clear();
    defaultBlink = false;
    if (value.op == Op::kProfileList) {
        const auto &entry = value.profiles[index];
        defaultBlink = entry.blinkMs == fence::kDefaultBlink;
        const uint32_t sound = static_cast<uint32_t>(entry.soundMotor & 0x7fU);
        const uint32_t motor = (entry.soundMotor & 0x80U) != 0U ? 1U : 0U;
        // 下标来自固定档案数范围，窄化安全。
        return w.beginObject() && w.writeUInt("type", static_cast<uint32_t>(index)) &&
               w.writeUInt("mode", entry.mode) && w.writeUInt("sound", sound) &&
               (defaultBlink ? w.writeString("blink_ms", "")
                             : w.writeUInt("blink_ms", entry.blinkMs)) &&
               w.writeUInt("motor", motor) && w.endObject();
    }
    if (value.op == Op::kCaps) {
        return w.beginObject() && w.writeString("op", kOps[index]) && w.writeUInt("ver", 1U) &&
               w.endObject();
    }
    // 槽号来自固定 10 项索引，窄化安全。
    return w.beginObject() && w.writeUInt("slot", static_cast<uint32_t>(index)) &&
           w.writeUInt("ver", value.slots.versions[index]) &&
           (value.op == Op::kCommit || (value.mask & (1U << index)) == 0U ||
            w.writeUInt("crc", value.slots.crcs[index])) &&
           w.endObject();
}

/** @brief 判断能力/提交列表的下标是否应输出。 @param value: 应答快照。 @param index: 条目下标。 @retval 需要输出。 */
bool includeListItem(const Reply &value, size_t index) noexcept
{
    if (value.op == Op::kCommit) {
        return (value.mask & (1U << index)) != 0U;
    }
    if (value.op != Op::kCaps) {
        return true;
    }
    if (!kFenceBuilt && index >= static_cast<size_t>(Op::kList) &&
        index <= static_cast<size_t>(Op::kProfileList)) {
        return false;
    }
    const size_t caEnd = kBaseOpCount + 3U;
    if (index >= kBaseOpCount && index < caEnd) {
        return (value.mask & 1U) != 0U;
    }
    if (index >= caEnd) {
        return (value.mask & 2U) != 0U;
    }
    return true;
}

/** @brief 序列化应答数组尾字段；每个对象仍由 JsonWriter 编码。 @param w: 编码器。 @param out: 已输出的含空字符串标记的信封。 @param size: 信封长度。 @param value: 对应应答。 @retval 更新后的长度。 */
size_t appendItems(web::JsonWriter &w, std::span<char> out, size_t size,
                   const Reply &value) noexcept
{
    constexpr std::string_view kItemsClose = "]}}";
    constexpr size_t kNullDelta = 2U;
    // items/ops 始终是最后一个 data 成员，空串和两个收尾括号共占四字节。
    if (size < 4U || out.size() - (size - 4U) < 4U) {
        return 0U;
    }
    size -= 4U;
    out[size++] = '[';
    bool first = true;
    const size_t count = value.op == Op::kCaps ? (value.mask != 0U ? kOps.size() : kBaseOpCount)
                         : value.op == Op::kProfileList ? fence::kTypes
                                                        : fence::kSlots;
    for (size_t i = 0U; i < count; ++i) {
        if (!includeListItem(value, i)) {
            continue;
        }
        if (out.size() - size <= 4U) {
            return 0U;
        }
        if (!first) {
            out[size++] = ',';
        }
        first = false;
        bool defaultBlink = false;
        const bool fields = encodeListItem(w, value, i, defaultBlink);
        const size_t reserve = kItemsClose.size() + (defaultBlink ? kNullDelta : 0U);
        if (!fields || out.size() - size <= reserve) {
            return 0U;
        }
        size_t item = w.finish(out.subspan(size, out.size() - size - reserve));
        if (item != 0U && defaultBlink) {
            item = nullField(out.subspan(size, out.size() - size - kItemsClose.size()), item,
                             "\"blink_ms\":");
        }
        if (item == 0U) {
            return 0U;
        }
        size += item;
    }
    std::ranges::copy(kItemsClose, out.subspan(size).begin());
    return size + kItemsClose.size();
}

/** @brief 写入完整能力字段。 @param w: 编码器。 @param fw: 固件版本。 @retval 字段写入成功。 */
bool caps(web::JsonWriter &w, std::string_view fw) noexcept
{
    constexpr std::array<int32_t, 1> kProto{1};
    return w.writeString("fw", fw) && w.writeIntArray("proto", kProto) && w.beginNested("limits") &&
           w.writeUInt("max_down_bytes", kRxBytes) && w.writeUInt("max_up_bytes", kTxBytes) &&
           w.writeUInt("slots", kFenceBuilt ? fence::kSlots : 0U) &&
           w.writeUInt("max_points", kFenceBuilt ? fence::kMaxPoints : 0U) &&
           w.writeUInt("types", kFenceBuilt ? fence::kTypes : 0U) &&
           (!kFenceBuilt || w.writeUInt("sounds", fence::kLimitsSounds)) &&
           w.writeUInt("max_inflight", 1U) && w.endNested() && w.writeString("ops", "");
}

/** @brief 写入 dev.status 应答数据字段。 @param w: 编码器。 @param r: 应答快照。 @retval 字段写入成功。 */
bool writeStatusData(web::JsonWriter &w, const Reply &r) noexcept
{
    const auto &s = r.status;
    return w.writeString("net", "online") && w.writeString("fix", kFix[r.fix]) &&
           w.writeUInt("set_ver", r.setVer) && w.writeUInt("alarm", r.alarm) &&
           w.writeUInt("profile_rev", r.ver) &&
           (s.soc == kUnknownByte || w.writeUInt("soc", s.soc)) &&
           ((s.flags & kStatusHasCharging) == 0U ||
            w.writeUInt("charging", (s.flags & kStatusCharging) != 0U ? 1U : 0U)) &&
           (s.csq == kUnknownByte || w.writeUInt("csq", s.csq)) &&
           ((s.flags & kStatusHasUptime) == 0U || w.writeUInt("uptime_s", s.uptimeS)) &&
           ((s.flags & kStatusHasNetRtk) == 0U ||
            w.writeUInt("net_rtk", (s.flags & kStatusNetRtk) != 0U ? 1U : 0U)) &&
           ((s.flags & kStatusHasRemote) == 0U ||
            w.writeUInt("remote_alarm", (s.flags & kStatusRemote) != 0U ? 1U : 0U));
}

/** @brief 写入错误或冲突应答 data。 @param w: 编码器。 @param r: 应答快照。 @retval 字段写入成功。 */
bool errorData(web::JsonWriter &w, const Reply &r) noexcept
{
    if (r.code == kConflict) {
        if (isCfg(r.op)) {
            return w.writeUInt("cfg_rev", r.cfgRev);
        }
        const bool profileOp = r.op == Op::kProfileGet || r.op == Op::kProfileSet;
        const bool setOp = r.op == Op::kBegin || r.op == Op::kCommit;
        return profileOp
                   ? w.writeUInt("profile_rev", r.ver)
                   : w.writeUInt("set_ver", r.setVer) &&
                         (setOp || (w.writeUInt("slot", r.slot) && w.writeUInt("ver", r.ver)));
    }
    if (r.errKind == 1U) {
        if (!w.writeString("key", cfgKeyName(r.errKey))) {
            return false;
        }
        return r.code != kCfgApplyFail ||
               w.writeString("owner", ownerName(static_cast<settings::Owner>(r.errOwner)));
    }
    if (r.errKind == 2U) {
        return w.writeString("group", cfgGroupName(static_cast<settings::CfgGroup>(r.errGroup)));
    }
    return true;
}

/** @brief 写入普通成功或冲突字段。 @param w: 编码器。 @param r: 应答快照。 @param fw: 固件版本。 @param rec: 已编码的记录页。 @retval 字段写入成功。 */
bool data(web::JsonWriter &w, const Reply &r, std::string_view fw, std::string_view rec) noexcept
{
    if (r.code != 0U) {
        return errorData(w, r);
    }
    switch (r.op) {
    case Op::kCaps:
        return caps(w, fw);
    case Op::kStatus:
        return writeStatusData(w, r);
    case Op::kList:
    case Op::kCommit:
        return w.writeUInt("set_ver", r.setVer) && w.writeString("items", "");
    case Op::kProfileList:
        return w.writeUInt("profile_rev", r.ver) && w.writeString("items", "");
    case Op::kAlarmRemote:
        return w.writeUInt("active", r.alarm != 0U ? 1U : 0U);
    case Op::kBegin:
    case Op::kAbort:
        return w.writeUInt("txn", r.ver);
    case Op::kProfileGet:
        return w.writeUInt("type", r.slot) && w.writeUInt("profile_rev", r.ver) &&
               w.writeUInt("mode", r.profile.mode) && w.writeUInt("sound", r.profile.sound) &&
               (r.profile.blinkMs == fence::kDefaultBlink
                    ? w.writeString("blink_ms", "")
                    : w.writeUInt("blink_ms", r.profile.blinkMs)) &&
               w.writeUInt("motor", r.profile.motor);
    case Op::kProfileSet:
        return w.writeUInt("type", r.slot) && w.writeUInt("profile_rev", r.ver);
    case Op::kPut:
        if (r.mask != 0U) {
            return w.writeUInt("txn", r.ver) && w.writeUInt("slot", r.slot);
        }
        [[fallthrough]];
    case Op::kPatch:
    case Op::kDel:
    case Op::kGet:
        return w.writeUInt("slot", r.slot) && w.writeUInt("ver", r.ver) &&
               w.writeUInt("set_ver", r.setVer) &&
               (r.op != Op::kGet ||
                (w.writeUInt("crc", r.slots.crcs[0]) && w.writeString("rec", rec) &&
                 w.writeUInt("page", r.page) && w.writeUInt("pages", r.pages)));
    case Op::kCaReset:
        return w.writeString("target", ca::nameOf(static_cast<ca::Target>(r.slot)));
    case Op::kCfgKeys:
        return w.writeUInt("page", r.page) && w.writeUInt("pages", r.pages) &&
               w.writeUInt("cfg_rev", r.cfgRev) && w.writeString("keys", "");
    case Op::kCfgSet:
        return (r.staged ? w.writeBool("staged", true) && w.writeBool("applied", false)
                         : w.writeBool("applied", true)) &&
               w.writeUInt("cfg_rev", r.cfgRev);
    default:
        return false;
    }
}

/** @brief 编码 CA3 查询或分片结果。 @param w: 编码器。 @param tx: 发送缓冲。 @param id: 请求 ID。 @param op: 查询或分片。 @param target: CA 目标。 @param meta: 缓存的元数据。 @param final: 是否末页。 @return 载荷长度。 */
size_t encodeCaReply(web::JsonWriter &w, std::span<char> tx, uint32_t id, Op op, ca::Target target,
                     const ca::Info &meta, bool final) noexcept
{
    w.clear();
    bool ok = w.beginObject() && w.writeUInt("v", 1U) && w.writeUInt("id", id) &&
              w.writeUInt("code", 0U) && w.writeString("msg", "ok") && w.beginNested("data") &&
              w.writeString("target", ca::nameOf(target));
    const bool mqtt = target == ca::Target::kMqtt;
    if (op == Op::kCaSet) {
        const auto hash = ca::hexOf(meta.hash);
        ok = ok && w.writeString("sha256", hash.data()) && w.writeBool("staged", final && mqtt) &&
             w.writeBool("applied", final && !mqtt);
    } else {
        ok = ok && w.writeString("state", ca::nameOf(meta.state));
        if (meta.state != ca::State::kNone) {
            const auto hash = ca::hexOf(meta.hash);
            const auto date = ca::dateOf(meta.notAfter);
            std::array<char, 16U> deadline{};
            std::snprintf(deadline.data(), deadline.size(), "%04u-%02u-%02u",
                          static_cast<unsigned>(date.year), static_cast<unsigned>(date.month),
                          static_cast<unsigned>(date.day));
            ok = ok && w.writeString("sha256", hash.data()) && w.writeUInt("size", meta.size) &&
                 w.writeString("not_after", deadline.data()) && w.writeString("cn", meta.cn.data());
        }
        if (mqtt) {
            // 候选存在时状态机独占收发，查询只可能发生在结算前或结算后。
            ok = ok && w.writeString("pending_sha256", "");
        }
    }
    const auto size = ok && w.endNested() && w.endObject() ? w.finish(tx) : 0U;
    return size != 0U && op == Op::kCaGet && mqtt ? nullField(tx, size, "\"pending_sha256\":")
                                                  : size;
}

/** @brief 写入枚举取值域字段。 @param w: 编码器。 @param dom: 取值域。 @retval 写入成功。 */
bool writeCfgEnumDomain(web::JsonWriter &w, const settings::Domain &dom) noexcept
{
    if (dom.enumCount == 0U) {
        return true;
    }
    const int32_t low = dom.enumValues[0];
    // enumCount 已限制在 kMaxDomainValues 内，减一索引安全。
    const int32_t high = dom.enumValues[dom.enumCount - 1U];
    return w.writeInt("min", low) && w.writeInt("max", high) &&
           w.writeIntArray("enum", dom.values());
}

/** @brief 写入 cfg.keys 键的取值域字段。 @param w: 编码器。 @param port: 配置端口。 @param spec: 键定义。 @retval 写入成功。 */
bool writeCfgKeyDomain(web::JsonWriter &w, const CfgPort &port,
                       const settings::KeySpec &spec) noexcept
{
    if (spec.type == settings::KeyKind::kBool) {
        return w.writeUInt("min", 0U) && w.writeUInt("max", 1U);
    }
    settings::Domain dom{};
    if (!cfgKeyDomain(port, spec.id, dom)) {
        return true;
    }
    if (spec.type == settings::KeyKind::kEnum) {
        return writeCfgEnumDomain(w, dom);
    }
    if (spec.type == settings::KeyKind::kSource) {
        constexpr std::array<std::string_view, 3U> kSources{"auto", "phone", "ntrip"};
        return w.writeUInt("min", 0U) && w.writeUInt("max", 2U) &&
               w.writeStringArray("enum", kSources);
    }
    return w.writeInt("min", dom.minValue) && w.writeInt("max", dom.maxValue);
}

/** @brief 编码 cfg.keys 的单条键描述。 @param w: 编码器。 @param port: 配置端口。 @param ref: 键引用。 @param out: 条目输出。 @retval 条目字节数，失败为零。 */
size_t encodeCfgKeyEntry(web::JsonWriter &w, const CfgPort &port, CfgKeyRef ref,
                         std::span<char> out) noexcept
{
    w.clear();
    if (!w.beginObject()) {
        return 0U;
    }
    bool ok = false;
    if (ref.pair) {
        ok = w.writeString("k", cfgKeyName(ref.raw)) && w.writeString("type", "bool") &&
             w.writeString("mode", "ro") && w.writeUInt("min", 0U) && w.writeUInt("max", 1U);
    } else {
        const auto *spec = settings::keyAt(static_cast<settings::KeyId>(ref.raw));
        if (spec == nullptr) {
            return 0U;
        }
        const auto mode = settings::cfgMeta(spec->id).mqtt;
        ok = w.writeString("k", spec->name) && w.writeString("type", keyKindName(spec->type)) &&
             w.writeString("mode", mqttModeName(mode)) && writeCfgKeyDomain(w, port, *spec);
    }
    return ok && w.endObject() ? w.finish(out) : 0U;
}

/** @brief 按固定页大小把 cfg.keys 的对象数组追加到已编码信封。 @param w: 编码器。 @param out: 输出缓冲。 @param size: 已有长度。 @param value: 应答。 @param port: 配置端口。 @retval 新长度，失败为零。 */
size_t appendCfgKeys(web::JsonWriter &w, std::span<char> out, size_t size, const Reply &value,
                     const CfgPort &port) noexcept
{
    constexpr std::string_view kClose = "]}}";
    if (size < 4U || out.size() < 4U) {
        return 0U;
    }
    size -= 4U;
    out[size++] = '[';
    const size_t total = visibleKeyCount();
    const size_t start = static_cast<size_t>(value.page) * kCfgKeysPerPage;
    const size_t end = std::min(start + kCfgKeysPerPage, total);
    bool first = true;
    for (size_t i = start; i < end; ++i) {
        CfgKeyRef ref{};
        if (!visibleKeyAt(i, ref)) {
            return 0U;
        }
        if (!first) {
            if (size >= out.size()) {
                return 0U;
            }
            out[size++] = ',';
        }
        first = false;
        if (out.size() - size <= kClose.size()) {
            return 0U;
        }
        const size_t item =
            encodeCfgKeyEntry(w, port, ref, out.subspan(size, out.size() - size - kClose.size()));
        if (item == 0U) {
            return 0U;
        }
        size += item;
    }
    if (out.size() - size < kClose.size()) {
        return 0U;
    }
    std::ranges::copy(kClose, out.subspan(size).begin());
    return size + kClose.size();
}

/** @brief 写入 cfg.get 的单个键值。 @param w: 编码器。 @param spec: 键定义。 @param value: 当前值。 @retval 写入成功。 */
bool writeCfgGetPair(web::JsonWriter &w, const settings::KeySpec &spec,
                     const settings::Value &value) noexcept
{
    if (spec.secret) {
        return w.writeString(spec.name, value.secretSet ? "***" : "");
    }
    if (spec.type == settings::KeyKind::kBool) {
        const bool flag =
            value.kind == settings::ValueKind::kBool ? value.boolVal : value.number != 0;
        return w.writeBool(spec.name, flag);
    }
    if (spec.type == settings::KeyKind::kIntRange || spec.type == settings::KeyKind::kEnum) {
        return w.writeInt(spec.name, value.number);
    }
    return w.writeString(spec.name, value.fullTextView());
}

/** @brief 编码 cfg.get 成功应答。 @param w: 编码器。 @param tx: 发送缓冲。 @param id: 请求 ID。 @param r: 缓存应答。 @param keys: 缓存的键列表。 @param port: 配置端口。 @retval 完整长度，失败为零。 */
size_t encodeCfgGetReply(web::JsonWriter &w, std::span<char> tx, uint32_t id, const Reply &r,
                         std::span<const uint8_t> keys, const CfgPort &port) noexcept
{
    w.clear();
    bool ok = w.beginObject() && w.writeUInt("v", 1U) && w.writeUInt("id", id) &&
              w.writeUInt("code", 0U) && w.writeString("msg", "ok") && w.beginNested("data") &&
              w.beginNested("values");
    bool phone = false;
    bool factory = false;
    const bool pairOk = port.pairPolicy == nullptr || port.pairPolicy(port.ctx, phone, factory);
    for (size_t i = 0U; ok && i < keys.size(); ++i) {
        const uint8_t raw = keys[i];
        if (raw == kCfgPairPhone || raw == kCfgPairFactory) {
            if (!pairOk) {
                return 0U;
            }
            ok = w.writeBool(cfgKeyName(raw), raw == kCfgPairPhone ? phone : factory);
            continue;
        }
        const auto *spec = settings::keyAt(static_cast<settings::KeyId>(raw));
        if (spec == nullptr || port.get == nullptr) {
            return 0U;
        }
        settings::Value value{};
        if (!port.get(port.ctx, spec->id, value)) {
            return 0U;
        }
        ok = writeCfgGetPair(w, *spec, value);
    }
    ok = ok && w.endNested() && w.writeUInt("cfg_rev", r.cfgRev) && w.endNested() && w.endObject();
    return ok ? w.finish(tx) : 0U;
}

/** @brief 生成终态 JSON。 @param w: 编码暂存。 @param tx: 发送缓冲。 @param id: 请求 ID。 @param r: 终态快照。 @param fw: 固件版本。 @param rec: 已编码的页。 @retval 完整长度，失败为零。 */
size_t encodeReply(web::JsonWriter &w, std::span<char> tx, uint32_t id, const Reply &r,
                   std::string_view fw, std::string_view rec) noexcept
{
    w.clear();
    if (!w.beginObject() || !w.writeUInt("v", 1U) || !w.writeUInt("id", id) ||
        !w.writeUInt("code", r.code) || !w.writeString("msg", message(r.code)) ||
        !w.beginNested("data") || !data(w, r, fw, rec) || !w.endNested() || !w.endObject()) {
        return 0U;
    }
    const size_t size = w.finish(tx);
    if (r.code != 0U || size == 0U) {
        return size;
    }
    switch (r.op) {
    case Op::kCaps:
    case Op::kList:
    case Op::kCommit:
    case Op::kProfileList:
        return appendItems(w, tx, size, r);
    case Op::kProfileGet:
        return r.profile.blinkMs == fence::kDefaultBlink ? nullField(tx, size, "\"blink_ms\":")
                                                         : size;
    default:
        return size;
    }
}

/** @brief 按当前配置快照重建并编码缓存的 cfg.keys/get 应答。 @param w: 编码器。 @param tx: 发送缓冲。 @param id: 请求 ID。 @param r: 应答快照。 @param keys: 缓存的键列表。 @param fw: 固件版本。 @param port: 配置端口。 @retval 完整长度，失败为零。 */
size_t encodeCachedCfg(web::JsonWriter &w, std::span<char> tx, uint32_t id, const Reply &r,
                       std::span<const uint8_t> keys, std::string_view fw,
                       const CfgPort &port) noexcept
{
    Reply rebuilt = r;
    if (port.cfgRev != nullptr) {
        rebuilt.cfgRev = port.cfgRev(port.ctx);
    }
    if (r.op == Op::kCfgKeys) {
        const size_t size = encodeReply(w, tx, id, rebuilt, fw, {});
        return size != 0U ? appendCfgKeys(w, tx, size, rebuilt, port) : 0U;
    }
    return encodeCfgGetReply(w, tx, id, rebuilt, keys, port);
}

/** @brief 解析标准 S0 请求。 @param json: 原始请求。 @param tokens: token 工作区。 @param oversized: 包超限。 @param doc: 解析结果。 @retval S0 状态。 @note 仅 kNet。 */
[[nodiscard]] uint8_t parseS0(std::string_view json, std::span<web::JsonToken> tokens,
                              bool oversized, web::JsonDoc &doc) noexcept
{
    if (oversized || json.size() > kRxBytes) {
        return kTooLarge;
    }
    return web::parseJson(json, tokens, {.maxDepth = kMaxJsonLevels}, doc) ==
                   web::JsonParseStatus::kOk
               ? 0U
               : kBadRequest;
}
/** @brief 编码 dev.cfg 事件的专用字段。 @param w: 写入器。 @param value: 事件数据。 @retval 写入成功。 */
[[nodiscard]] bool writeCfgEventFields(web::JsonWriter &w, const Event &value) noexcept
{
    bool ok = w.writeUInt("cfg_rev", value.cfgRev) &&
              w.writeString("group", cfgGroupName(value.cfgGroup)) &&
              w.writeString("src", cfgSrcName(value.cfgSrc));
    if (ok && value.cfgHasApplied) {
        ok = w.writeBool("applied", value.cfgApplied);
        if (ok && !value.cfgApplied) {
            ok = w.writeString("reason", cfgReasonName(value.cfgReason));
        }
    }
    return ok;
}
} // namespace

std::string_view event(web::JsonWriter &w, std::span<char> out, const Event &value,
                       std::string_view fw) noexcept
{
    constexpr std::array<std::string_view, 6U> kEvents{"",         "fence.changed", "fence.alarm",
                                                       "dev.boot", "net",           "dev.cfg"};
    constexpr std::array<std::string_view, 5U> kSources{"", "bt", "mqtt", "web", "console"};
    constexpr std::array<std::string_view, 5U> kTimes{"", "", "browser", "server", "gnss"};
    const auto timeSource = kTimes[static_cast<uint8_t>(value.stamp.source)];
    const bool timed = !timeSource.empty() && value.stamp.ms <= kMaxEpoch;
    w.clear();
    bool ok = w.beginObject() && w.writeUInt("v", 1U) &&
              w.writeString("evt", kEvents[static_cast<uint8_t>(value.kind)]);
    if (timed) {
        std::array<char, 16U> epoch{};
        const auto end = std::to_chars(epoch.begin(), epoch.end(), value.stamp.ms).ptr;
        ok = ok && w.writeString("ts", {epoch.data(), end}) && w.writeString("ts_src", timeSource);
    }
    switch (value.kind) {
    case EventKind::kChanged: {
        const bool slot = value.slot != fence::kNoSlot;
        ok = ok && w.writeString("scope", slot ? "slot" : "set") &&
             w.writeUInt("set_ver", value.setVer) &&
             w.writeString("src", kSources[static_cast<uint8_t>(value.source)]) &&
             (!slot || (w.writeUInt("slot", value.slot) && w.writeUInt("ver", value.ver)));
        break;
    }
    case EventKind::kAlarm:
        ok = ok && w.writeUInt("slot", value.slot) && w.writeUInt("ver", value.ver) &&
             w.writeUInt("type", value.type) &&
             w.writeString("state", value.enter ? "enter" : "exit") &&
             w.writeUInt("alarm", value.alarm ? 1U : 0U) && w.beginNested("position") &&
             coordinate(w, "lat", value.position.lat) && coordinate(w, "lon", value.position.lon) &&
             w.endNested();
        break;
    case EventKind::kBoot:
        ok = ok && w.writeString("fw", fw) && w.writeUInt("set_ver", value.setVer) &&
             w.writeUInt("profile_rev", value.ver);
        break;
    case EventKind::kNet:
        ok = ok && w.writeUInt("since_ms", value.ver);
        break;
    case EventKind::kCfg:
        ok = ok && writeCfgEventFields(w, value);
        break;
    default:
        return {};
    }
    size_t size = ok && w.endObject() ? w.finish(out) : 0U;
    if (size != 0U && timed) {
        size = unquoteNumber(out, size, "\"ts\":");
    }
    if (size != 0U && value.kind == EventKind::kAlarm) {
        size = unquoteNumber(out, size, "\"lat\":");
        size = unquoteNumber(out, size, "\"lon\":");
    }
    return {out.data(), size};
}

bool Requests::selectCached(uint32_t id) noexcept
{
    for (size_t i = 0U; i < cache_.size(); ++i) {
        const auto &cached = cache_[i];
        if (!cached.valid || cached.id != id) {
            continue;
        }
        selected_ = static_cast<uint8_t>(i); // 缓存只有 kCacheEntries 项。
        if (cached.caOp != Op::kUnknown) {
            return true;
        }
        if (cached.reply.code != 0U || cached.reply.op != Op::kGet ||
            (havePage_ && pageId_ == id)) {
            return true;
        }
        // 只有最近的 get 保留原始页；按缓存中的原请求参数重读。
        exchange_.reply = cached.reply;
        exchange_.edit.slot = cached.reply.slot;
        if (cached.reply.hasIfVer) {
            exchange_.edit.ifVer = cached.reply.ver;
        }
        exchange_.replay = true;
        return false;
    }
    return false;
}

namespace {

/** @brief 按操作名查找协议操作枚举。 @param doc: JSON 文档。 @param opToken: op 字段 token。 @retval 匹配到的操作，否则 Op::kUnknown。 */
Op resolveOp(const web::JsonDoc &doc, int32_t opToken) noexcept
{
    for (size_t i = 0U; i < kOps.size(); ++i) {
        if (doc.equalsString(opToken, kOps[i])) {
            return static_cast<Op>(i); // 与注册表顺序一致，kOps 长度不超过 Op 枚举上限。
        }
    }
    return Op::kUnknown;
}

} // namespace

void Requests::parseIncoming(std::string_view json, std::span<char> rx, uint32_t received,
                             bool oversized, const CaPort &caPort, bool secure,
                             const CfgPort &cfgPort) noexcept
{
    auto &reply = exchange_.reply;
    web::JsonDoc doc;
    reply.code = parseS0(json, tokens_, oversized, doc);
    const auto opToken = doc.find("op");
    const auto argsToken = doc.find("args");
    if (reply.code != 0U) {
        return;
    }
    if (!doc.isObject(argsToken) || !doc.isString(opToken)) {
        reply.code = kBadRequest;
        return;
    }
    uint64_t version = 1U;
    reply.code = number(doc, doc.find("v"), 0U, UINT32_MAX, version);
    if (reply.code == kRange || (reply.code == 0U && version != 1U)) {
        reply.code = kUnsupported;
    }
    if (reply.code != 0U) {
        return;
    }
    reply.op = resolveOp(doc, opToken);
    if (reply.op == Op::kUnknown || (isCa(reply.op) && caPort.request == nullptr) ||
        !cfgPortReady(reply.op, cfgPort)) {
        reply.code = kUnsupported;
        return;
    }
    const auto time = doc.find("ts");
    if (time != web::kJsonNoToken) {
        reply.code = number(doc, time, 0U, kMaxEpoch, exchange_.epoch);
        exchange_.timePresent = reply.code == 0U;
        if (reply.code != 0U) {
            return;
        }
    }
    if (isCfg(reply.op)) {
        parseCfgIncoming(doc, argsToken, cfgPort, secure);
        return;
    }
    if (!isCa(reply.op)) {
        reply.code = decodeArgs(doc, argsToken, exchange_, rx);
        return;
    }
    if (reply.op != Op::kCaGet && !secure) {
        reply.code = kUnauthorized;
        return;
    }
    auto &caWork = *::new (static_cast<void *>(&work_.ca)) CaWork{};
    caWork.request = {.received = received};
    reply.code = decodeCa(doc, argsToken, rx, reply.op, caWork.request);
    if (reply.code == 0U && (reply.op == Op::kCaSet || reply.op == Op::kCaReset) &&
        caWork.request.target == ca::Target::kMqtt && staged::anyBusy()) {
        reply.code = kBusy;
        caWork.request = {};
        return;
    }
    if (reply.code == kTxnInvalid && caPort.expire != nullptr) {
        caPort.expire(received, true);
    }
}

void Requests::parseCfgIncoming(const web::JsonDoc &doc, int32_t argsToken, const CfgPort &cfgPort,
                                bool secure) noexcept
{
    auto &reply = exchange_.reply;
    if (reply.op == Op::kCfgSet && !secure) {
        reply.code = kUnauthorized;
        return;
    }
    if (reply.op == Op::kCfgKeys) {
        reply.code = decodeCfgKeys(doc, argsToken, cfgPort, reply);
        return;
    }
    if (reply.op == Op::kCfgGet) {
        reply.code = decodeCfgGet(doc, argsToken, cfgPort, reply, cfgKeys_, cfgKeyCount_);
        return;
    }
    bool posted = false;
    auto &cfgWork = *::new (static_cast<void *>(&work_.cfg)) CfgWork{};
    reply.code = decodeCfgSet(doc, argsToken, cfgPort, cfgWork, reply, posted);
    if (reply.code == 0U && posted) {
        cfgPending_ = true;
        pending_ = true;
    }
}

Dispatch Requests::dispatchCaRequest(const CaPort &caPort) noexcept
{
    if (exchange_.reply.op == Op::kCaGet) {
        work_.ca.query = ::new (static_cast<void *>(&cache_[next_].ca)) ca::Info{};
    }
    caPending_ = caPort.request(work_.ca);
    pending_ = caPending_;
    if (pending_) {
        return Dispatch::kPending;
    }
    finishCaReply();
    remember();
    return Dispatch::kReply;
}

bool Requests::tryLocalReply(const DeviceState &device, const CaPort &caPort,
                             const CfgPort &cfgPort) noexcept
{
    auto &reply = exchange_.reply;
    // ts 仅用于围栏时钟校准。裁剪围栏后，设备查询与远程告警仍在 kNet 处理。
    const bool calibrateFenceTime = kFenceBuilt && exchange_.timePresent;
    if (reply.op == Op::kCaps || reply.op == Op::kStatus) {
        const auto fix = std::ranges::find(kFix, device.fix);
        // kFix 仅 5 项，下标窄化安全。
        reply.fix = fix == kFix.end() ? 0U : static_cast<uint8_t>(fix - kFix.begin());
        reply.alarm = device.alarm <= 2U ? device.alarm : 0U;
        reply.ver = device.profileRev;
        reply.setVer = device.setVer;
        reply.mask = (caPort.request != nullptr ? 1U : 0U) | (cfgPort.cfgRev != nullptr ? 2U : 0U);
        if (reply.op == Op::kStatus) {
            reply.status = packStatusExtra(device);
        }
        if (!calibrateFenceTime) {
            remember();
            return true;
        }
    } else if (reply.op == Op::kAlarmRemote && !calibrateFenceTime) {
        remoteAlarmEvent_ = reply.alarm != 0U;
        remember();
        return true;
    }
    return false;
}

Dispatch Requests::handle(std::string_view json, std::span<char> rx, FencePort port,
                          DeviceState device, uint32_t received, bool oversized, CaPort caPort,
                          bool secure, CfgPort cfgPort) noexcept
{
    if (pending_) {
        return Dispatch::kDrop;
    }
    activeCfgPort_ = cfgPort;
    uint32_t id{};
    if (web::scanTopLevelId(json, kMaxJsonLevels, id) != web::JsonIdScan::kFound) {
        return Dispatch::kDrop;
    }
    exchange_.id = id;
    exchange_.edit = {};
    exchange_.edit.src = fence::Src::kMqtt;
    exchange_.reply = {};
    exchange_.txn = 0U;
    exchange_.timePresent = false;
    exchange_.replay = false;
    exchange_.receivedMs = received;
    exchange_.pageData = rx;
    if (selectCached(id)) {
        return Dispatch::kReply;
    }
    if (!exchange_.replay) {
        parseIncoming(json, rx, received, oversized, caPort, secure, cfgPort);
        if (exchange_.reply.code != 0U) {
            remember();
            return Dispatch::kReply;
        }
        if (isCa(exchange_.reply.op)) {
            return dispatchCaRequest(caPort);
        }
        if (isCfg(exchange_.reply.op)) {
            if (cfgPending_) {
                return Dispatch::kPending;
            }
            remember();
            return Dispatch::kReply;
        }
        if (tryLocalReply(device, caPort, cfgPort)) {
            return Dispatch::kReply;
        }
    }
    exchange_.done.store(false, std::memory_order_relaxed);
    if (port.post != nullptr && port.post(port.ctx, exchange_)) {
        pending_ = true;
        return Dispatch::kPending;
    }
    exchange_.reply.code = port.post != nullptr ? kBusy : (kFenceBuilt ? kStorage : kUnsupported);
    remember();
    return Dispatch::kReply;
}

bool Requests::complete() noexcept
{
    caCompleted_ = false;
    if (cfgPending_) {
        if (!work_.cfg.done.load(std::memory_order_acquire)) {
            return false;
        }
        pending_ = false;
        cfgPending_ = false;
        auto &reply = exchange_.reply;
        reply.code = work_.cfg.outcome.code;
        reply.cfgRev = work_.cfg.outcome.cfgRev;
        reply.errKey = work_.cfg.outcome.errKey;
        reply.errKind = work_.cfg.outcome.errKind;
        reply.errGroup = work_.cfg.outcome.errGroup;
        reply.errOwner = work_.cfg.outcome.errOwner;
        reply.staged = work_.cfg.outcome.staged;
        cfgStagedGeneration_ = work_.cfg.outcome.staged ? work_.cfg.outcome.generation : 0U;
        remember();
        return true;
    }
    if (!pending_ ||
        !(caPending_ ? work_.ca.done : exchange_.done).load(std::memory_order_acquire)) {
        return false;
    }
    pending_ = false;
    if (caPending_) {
        caPending_ = false;
        caCompleted_ = true;
        finishCaReply();
    } else if (exchange_.reply.op == Op::kAlarmRemote && exchange_.reply.code == 0U) {
        remoteAlarmEvent_ = exchange_.reply.alarm != 0U;
    }
    remember();
    return true;
}

std::optional<CaCommand> Requests::caWrite() const noexcept
{
    if (caCompleted_ && work_.ca.result == ca::Result::kOk &&
        work_.ca.request.target == ca::Target::kMqtt) {
        return work_.ca.request.command;
    }
    return {};
}

std::optional<uint32_t> Requests::takeCfgStaged() noexcept
{
    if (cfgStagedGeneration_ == 0U) {
        return {};
    }
    const uint32_t generation = cfgStagedGeneration_;
    cfgStagedGeneration_ = 0U;
    return generation;
}

void Requests::finishCaReply() noexcept
{
    auto &reply = exchange_.reply;
    reply.code = caCode(work_.ca.result);
    if (reply.op == Op::kCaGet && work_.ca.result == ca::Result::kNotFound) {
        reply.code = 0U;
    }
    // ca::Target 底层为 uint8_t，窄化安全。
    reply.slot = static_cast<uint8_t>(work_.ca.request.target);
}

void Requests::remember() noexcept
{
    const auto &r = exchange_.reply;
    if (!exchange_.replay && r.op == Op::kGet && r.code == 0U) {
        std::copy_n(exchange_.pageData.begin(), r.size, page_.begin());
        havePage_ = true;
        pageId_ = exchange_.id;
    }
    if (!exchange_.replay) {
        selected_ = next_;
        // 缓存槽数在 uint8_t 范围内，取模结果安全。
        next_ = static_cast<uint8_t>((next_ + 1U) % cache_.size());
        if (cache_[selected_].valid && cache_[selected_].id == cfgReplyId_) {
            cfgReplyId_ = 0U;
            cfgReplySize_ = 0U;
        }
    }
    auto &entry = cache_[selected_];
    entry.id = exchange_.id;
    entry.valid = true;
    entry.caOp = Op::kUnknown;
    entry.cfgKeyCount = 0U;
    if (r.code == 0U && (r.op == Op::kCaGet || r.op == Op::kCaSet)) {
        entry.caOp = r.op;
        const auto &req = work_.ca.request;
        entry.caTarget = req.target;
        if (r.op == Op::kCaSet) {
            entry.caFinal = req.page * kCaPageBytes + req.data.size() == req.size;
            (::new (static_cast<void *>(&entry.ca)) ca::Info{})->hash = req.hash;
        }
    } else {
        ::new (static_cast<void *>(&entry.reply)) Reply(r);
        if (r.code == 0U && r.op == Op::kCfgGet) {
            entry.cfgKeyCount = cfgKeyCount_;
            ::new (static_cast<void *>(&entry.reply.cfgKeys)) std::array<uint8_t, kMaxCfgItems>{};
            std::copy_n(cfgKeys_.begin(), cfgKeyCount_, entry.reply.cfgKeys.begin());
        }
    }
}

void Requests::clear() noexcept
{
    for (auto &entry : cache_) {
        entry.valid = false;
    }
    next_ = 0U;
    havePage_ = false;
    cfgKeyCount_ = 0U;
    cfgReplyId_ = 0U;
    cfgReplySize_ = 0U;
    cfgStagedGeneration_ = 0U;
    remoteAlarmEvent_.reset();
}

std::string_view Requests::response(web::JsonWriter &w, std::span<char> tx, std::span<char> rx,
                                    std::string_view fw) noexcept
{
    auto &entry = cache_[selected_];
    if (entry.caOp != Op::kUnknown) {
        const auto size =
            encodeCaReply(w, tx, entry.id, entry.caOp, entry.caTarget, entry.ca, entry.caFinal);
        if (size != 0U) {
            return {tx.data(), size};
        }
        entry.caOp = Op::kUnknown;
        Reply tooLarge{};
        tooLarge.code = kTooLarge;
        ::new (static_cast<void *>(&entry.reply)) Reply(tooLarge);
    }
    auto &r = entry.reply;
    if ((r.op == Op::kCfgKeys || r.op == Op::kCfgGet) && r.code == 0U) {
        if (cfgReplyId_ == entry.id && cfgReplySize_ != 0U) {
            std::copy_n(cfgReply_.begin(), cfgReplySize_, tx.begin());
            return {tx.data(), cfgReplySize_};
        }
        const auto keys = r.op == Op::kCfgGet
                              ? std::span<const uint8_t>{r.cfgKeys}.first(entry.cfgKeyCount)
                              : std::span<const uint8_t>{};
        size_t size = encodeCachedCfg(w, tx, entry.id, r, keys, fw, activeCfgPort_);
        if (size != 0U && size <= cfgReply_.size()) {
            std::copy_n(tx.begin(), size, cfgReply_.begin());
            cfgReplyId_ = entry.id;
            // size 已限制在 cfgReply_（kTxBytes）内，窄化安全。
            cfgReplySize_ = static_cast<uint16_t>(size);
        } else if (size == 0U) {
            r.code = kTooLarge;
            r.errKind = 0U;
            size = encodeReply(w, tx, entry.id, r, fw, {});
        }
        return {tx.data(), size};
    }
    std::string_view rec;
    if (r.op == Op::kGet && r.code == 0U) {
        rec = havePage_ && pageId_ == entry.id ? encodeBase64(std::span{page_}.first(r.size), rx)
                                               : encodeBase64(rx.first(r.size), tx);
    }
    size_t size = encodeReply(w, tx, entry.id, r, fw, rec);
    if (size == 0U || (r.op == Op::kGet && r.code == 0U && rec.empty())) {
        r.code = kTooLarge;
        r.errKind = 0U;
        size = encodeReply(w, tx, entry.id, r, fw, {});
    }
    return {tx.data(), size};
}

} // namespace app::mqtt
