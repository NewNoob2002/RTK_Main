// 网页配置协议层：配置、能力和状态快照的 JSON 编码。
// 仅 kLink 任务或主机测试单线程调用，不阻塞、不分配堆，非 ISR。
#include "modules/web/WebLogic.hpp"
#include "def/SpeakerStatus.hpp"
#include "settings/CfgKeys.hpp"

#include "modules/fence/FenceStore.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>

#include "core/services/GnssService.hpp"
#include "def/GnssDef.hpp"
#include "def/StorageDef.hpp"
#include "def/NetStatusText.hpp"
#include "cellular/NtripClient.hpp"
#include "modules/gnss/GnssCmdPack.hpp"
#include "web_proto/Writer.hpp"

namespace app::web_cfg {
namespace {

constexpr int32_t kProtoVersion = 1;
constexpr size_t kMacTextBytes = 18U; // "AA:BB:CC:DD:EE:FF\0"
constexpr size_t kMacChars = 17U;

/**
 * @brief 将 6 字节蓝牙地址格式化为大写 `AA:BB:CC:DD:EE:FF`
 * @param addr: 6 字节地址
 * @param[out] out: 18 字节输出缓冲
 * @retval 指向 out 前 17 字符的视图
 * @note 纯函数，不阻塞、不分配堆。
 */
std::string_view formatMacUpper(const core::BtAddr &addr,
                                std::array<char, kMacTextBytes> &out) noexcept
{
    constexpr std::string_view kHex = "0123456789ABCDEF";
    constexpr uint8_t kNibbleMask = 0x0FU;
    constexpr unsigned kHighShift = 4U;
    size_t pos = 0U;
    for (size_t i = 0U; i < core::kAddrLen; ++i) {
        if (i > 0U) {
            out[pos++] = ':';
        }
        out[pos++] = kHex[static_cast<size_t>((addr.bytes[i] >> kHighShift) & kNibbleMask)];
        out[pos++] = kHex[static_cast<size_t>(addr.bytes[i] & kNibbleMask)];
    }
    out[pos] = '\0';
    return std::string_view{out.data(), kMacChars};
}

/**
 * @brief 取定长字符数组中的安全 C 字符串视图（防止缺 NUL 越界）
 * @param buf: 字符数组视图
 * @retval 截至首个 '\0' 的视图
 * @note 纯函数，不阻塞。
 */
std::string_view boundedView(std::span<const char> buf) noexcept
{
    size_t len = 0U;
    while ((len < buf.size()) && (buf[len] != '\0')) {
        ++len;
    }
    return std::string_view{buf.data(), len};
}

/**
 * @brief 写入 `status.dev` 嵌套对象
 * @param writer: 已打开根对象的 JsonWriter
 * @param dev: 设备状态分组
 * @retval true 写入成功
 * @retval false 缓冲不足或状态错误
 */
bool writeDevGroup(web::JsonWriter &writer, const DevWebStatus &dev) noexcept
{
    return writer.beginNested("dev") && writer.writeInt("uptime_s", dev.uptimeS) &&
           writer.writeInt("heap_free", dev.heapFree) && writer.writeInt("heap_min", dev.heapMin) &&
           writer.writeInt("heap_largest", dev.heapLargest) &&
           writer.writeInt("heap_int_free", dev.heapIntFree) &&
           writer.writeInt("heap_int_min", dev.heapIntMin) &&
           writer.writeString("reset", dev.reset) && writer.endNested();
}

/**
 * @brief 写入 `status.gnss` 嵌套对象（数值不可得时省略对应字段）
 * @param writer: 已打开根对象的 JsonWriter
 * @param gnss: GNSS 状态分组
 * @retval true 写入成功
 * @retval false 缓冲不足或状态错误
 */
bool writeGnssGroup(web::JsonWriter &writer, const GnssWebStatus &gnss) noexcept
{
    bool ok = writer.beginNested("gnss") && writer.writeString("state", gnss.state);
    if (ok && gnss.hasModel) {
        ok = writer.writeString("model", boundedView(gnss.model));
    }
    if (ok && gnss.hasFw) {
        ok = writer.writeString("fw", boundedView(gnss.fw));
    }
    if (ok) {
        ok = writer.writeString("fix", gnss.fix);
    }
    if (ok && gnss.hasSats) {
        ok = writer.writeInt("sats", gnss.sats);
    }
    if (ok && gnss.hasHacc) {
        ok = writer.writeInt("hacc_mm", gnss.haccMm);
    }
    if (ok && gnss.hasHz) {
        ok = writer.writeInt("hz", gnss.hz);
    }
    return ok && writer.endNested();
}

/**
 * @brief 写入 `status.bt` 嵌套对象
 * @param writer: 已打开根对象的 JsonWriter
 * @param bt: 蓝牙状态分组
 * @retval true 写入成功
 * @retval false 缓冲不足或状态错误
 */
bool writeBtGroup(web::JsonWriter &writer, const BtWebStatus &bt) noexcept
{
    std::array<std::array<char, kMacTextBytes>, kMaxAlarms> formatted{};
    std::array<std::string_view, kMaxAlarms> views{};
    const size_t count = std::min(bt.whitelistCount, kMaxAlarms);
    for (size_t i = 0U; i < count; ++i) {
        views[i] = formatMacUpper(bt.whitelist[i], formatted[i]);
    }
    return writer.beginNested("bt") &&
           writer.writeStringArray("whitelist",
                                   std::span<const std::string_view>{views}.first(count)) &&
           writer.endNested();
}

} // namespace

const char *gnssStateName(::gnss::State state) noexcept
{
    switch (state) {
    case ::gnss::State::kOff:
        return "off";
    case ::gnss::State::kPowerUp:
    case ::gnss::State::kProbing:
        return "probing";
    case ::gnss::State::kConfiguring:
    case ::gnss::State::kOutput:
        return "configuring";
    case ::gnss::State::kRunning:
    case ::gnss::State::kReadback:
        return "running";
    case ::gnss::State::kMaintenance:
        return "maintenance";
    case ::gnss::State::kFailed:
    default:
        return "failed";
    }
}

const char *gnssFixName(const ::gnss::Fix &fix) noexcept
{
    if (!fix.valid) {
        return "none";
    }
    switch (fix.quality) {
    case ::gnss::FixQuality::kRtkFixed:
        return "fixed";
    case ::gnss::FixQuality::kRtkFloat:
        return "float";
    case ::gnss::FixQuality::kDgps:
        return "dgps";
    case ::gnss::FixQuality::kSingle:
    case ::gnss::FixQuality::kPps:
    case ::gnss::FixQuality::kDeadReckoning:
    case ::gnss::FixQuality::kManual:
    case ::gnss::FixQuality::kSimulator:
        return "single";
    case ::gnss::FixQuality::kInvalid:
    case ::gnss::FixQuality::kUnknown:
    default:
        return "none";
    }
}

namespace {

/** @brief 写单个设置值。 @param writer: JSON 编码器。 @param key: JSON 字段名。 @param value: 设置快照。 @retval 是否成功。 */
bool writeSetting(web::JsonWriter &writer, std::string_view key,
                  const settings::Value &value) noexcept
{
    switch (value.kind) {
    case settings::ValueKind::kInt:
        return writer.writeInt(key, value.number);
    case settings::ValueKind::kBool:
        return writer.writeBool(key, value.boolVal);
    case settings::ValueKind::kString:
        return writer.writeString(key, value.fullTextView());
    case settings::ValueKind::kBytes:
    default:
        // kBytes 仅用于手机专用键（如 phone.sn_pn），由 buildConfigFrame 的 access::kWeb 过滤排除；
        // 显式归入拒绝分支防止将来放宽权限时误输出二进制字段。
        return false;
    }
}

/** @brief 写取值域。 @param writer: JSON 编码器。 @param spec: 键定义。 @param domain: 当前取值域。 @retval 是否成功。 */
bool writeDomain(web::JsonWriter &writer, const settings::KeySpec &spec,
                 const settings::Domain &domain) noexcept
{
    constexpr std::array<int32_t, 2U> kBoolean{0, 1};
    switch (domain.kind) {
    case settings::KeyKind::kEnum:
        return writer.writeIntArray(spec.name, domain.values());
    case settings::KeyKind::kBool:
        return writer.writeIntArray(spec.name, kBoolean);
    case settings::KeyKind::kText:
        return writer.beginNested(spec.name) && writer.writeInt("maxLen", domain.maxValue) &&
               writer.endNested();
    case settings::KeyKind::kSource: {
        constexpr std::array<std::string_view, 3U> kSources{"auto", "phone", "ntrip"};
        return writer.writeStringArray(spec.name, kSources);
    }
    case settings::KeyKind::kMac:
    case settings::KeyKind::kSn:
    case settings::KeyKind::kIntRange:
        return writer.beginNested(spec.name) && writer.writeInt("min", domain.minValue) &&
               writer.writeInt("max", domain.maxValue) && writer.endNested();
    default:
        return false;
    }
}

enum class CapsGroup : uint8_t { kMain, kCellular, kInitial };

/** @brief 编码单个设置项的能力描述。 @param writer: JSON 编码器。 @param service: 设置服务。 @param spec: 键规格。 @param caps: 已发布快照。 @param gnssEnabled: GNSS 是否可用。 @param cellularOnly: 仅输出蜂窝分组。 @retval 是否成功。 */
bool writeSettingCap(web::JsonWriter &writer, const settings::Service &service,
                     const settings::KeySpec &spec, const settings::GnssCaps &caps,
                     bool gnssEnabled, bool cellularOnly) noexcept
{
    if ((spec.access & settings::access::kWeb) == 0U ||
        (spec.encode == nullptr && spec.owner != settings::Owner::kNet)) {
        return true;
    }
    const bool isCellular = settings::cellularKey(spec.id);
    if (isCellular != cellularOnly) {
        return true;
    }
    settings::Domain domain{};
    if (isCellular || spec.id >= settings::kNetLostEnable) {
        // 旧后端没有告警快照，不能宣告这些能力或占用其 GNSS 周期表的帧预算。
        settings::Value value{};
        if (!service.domain(spec.id, domain) || !domain.supported || !service.get(spec.id, value)) {
            return true;
        }
        if (!isCellular &&
            value.kind != (spec.type == settings::KeyKind::kBool ? settings::ValueKind::kBool
                                                                 : settings::ValueKind::kInt)) {
            return true;
        }
    } else {
        spec.domain(caps, gnssEnabled, domain);
    }
    return !domain.supported || writeDomain(writer, spec, domain);
}

/** @brief 写 caps 对象。 @param writer: JSON 编码器。 @param service: 设置服务。 @param caps: 已发布快照。 @param gnssEnabled: GNSS 是否可用。 @param cellularSupported: 板型是否有 4G 承载。 @param group: 本帧发布的能力组。 @retval 是否成功。 */
bool writeCaps(web::JsonWriter &writer, const settings::Service &service,
               const settings::GnssCaps &caps, bool gnssEnabled, bool cellularSupported,
               CapsGroup group = CapsGroup::kMain) noexcept
{
    const bool cellularOnly = group == CapsGroup::kCellular;
    bool ok = writer.beginNested("caps") && writer.beginNested("fence") &&
              writer.writeUInt("slots", fence::kSlots) &&
              writer.writeUInt("max_points", fence::kMaxPoints) &&
              writer.writeUInt("types", fence::kTypes) &&
              writer.writeUInt("sounds", fence::kLimitsSounds) && writer.endNested();
    if (ok && !cellularOnly) {
        constexpr std::array<std::string_view, 2U> kTelemetry{"sats", "pos"};
        ok = writer.writeStringArray("tele", kTelemetry);
        if (ok && gnssEnabled) {
            constexpr std::array<std::string_view, 2U> kLinks{"bt", "cell"};
            ok = writer.writeStringArray("corr.links",
                                         std::span{kLinks}.first(cellularSupported ? 2U : 1U));
        }
    }
    if (group == CapsGroup::kInitial) {
        return ok && writer.endNested();
    }
    service.forEach([&](const settings::KeySpec &spec) noexcept {
        if (ok) {
            ok = writeSettingCap(writer, service, spec, caps, gnssEnabled, cellularOnly);
        }
    });
    return ok && writer.endNested();
}

/** @brief 编码差分来源状态组。 @param writer: JSON 编码器。 @param corr: 当前快照。 @retval 是否成功。 @note 仅 kLink 或单线程主机测试。 */
bool writeCorrectionGroup(web::JsonWriter &writer, const CorrectionWebStatus &corr) noexcept
{
    const auto source = corr.active ? cellular::rtcmSourceName(*corr.active) : "none";
    const auto link = !corr.active                                   ? "none"
                      : *corr.active == cellular::RtcmSource::kNtrip ? "cell"
                                                                     : "bt";
    return writer.beginNested("corr") &&
           writer.writeString("mode", cellular::rtcmSourceModeName(corr.mode)) &&
           writer.writeString("active", source) && writer.writeString("link", link) &&
           (!corr.active || writer.writeUInt("age_ms", corr.ageMs)) && writer.beginNested("rx") &&
           writer.writeUInt("ntrip", corr.ntripBytes) &&
           writer.writeUInt("phone", corr.phoneBytes) && writer.endNested() &&
           writer.writeUInt("drop", corr.drops) && writer.endNested();
}

/** @brief 编码 MQTT 状态组。 @param writer: JSON 编码器。 @param mqtt: 当前快照。 @retval 是否成功。 @note 仅 kLink 或单线程主机测试。 */
bool writeMqttGroup(web::JsonWriter &writer, const MqttWebStatus &mqtt) noexcept
{
    return writer.beginNested("mqtt") && writer.writeString("state", mqttStateName(mqtt.state)) &&
           writer.writeInt("err", mqtt.err) && writer.writeUInt("pub_ok", mqtt.pubOk) &&
           writer.writeUInt("pub_fail", mqtt.pubFail) && writer.writeUInt("rx", mqtt.rx) &&
           writer.writeUInt("warn", mqtt.warn) && writer.endNested();
}

/** @brief 编码围栏状态组。 @param writer: JSON 编码器。 @param fence: 围栏快照。 @retval 是否成功。 @note 仅 kLink 或单线程主机测试。 */
bool writeFenceGroup(web::JsonWriter &writer, const FenceWebStatus &fence) noexcept
{
    return writer.beginNested("fence") && writer.writeUInt("set_ver", fence.setVer) &&
           writer.writeUInt("profile_rev", fence.profileRev) &&
           writer.writeUInt("alarm", fence.alarm) && writer.writeInt("slot", fence.slot) &&
           writer.endNested();
}

/** @brief 喇叭链路名。 @param link: 链路状态。 @retval ws-protocol.md §11 取值。 */
const char *speakerLinkText(SpeakerLink link) noexcept
{
    switch (link) {
    case SpeakerLink::kOffline:
        return "offline";
    case SpeakerLink::kOnlineV1:
        return "v1";
    case SpeakerLink::kOnlineV2:
        return "v2";
    case SpeakerLink::kNone:
    default:
        return "none";
    }
}

/** @brief 参数来源名。 @param src: 来源。 @retval ws-protocol.md §11 取值。 */
const char *speakerSrcText(SpeakerParamsSrc src) noexcept
{
    switch (src) {
    case SpeakerParamsSrc::kSpeaker:
        return "speaker";
    case SpeakerParamsSrc::kP2Pending:
        return "p2_pending";
    case SpeakerParamsSrc::kP2Acked:
        return "p2_acked";
    case SpeakerParamsSrc::kUnknown:
    default:
        return "unknown";
    }
}

/** @brief 喇叭本地状态名。 @param state: 心跳 [3]。 @retval 已知值的名称，未知为 nullptr（字段省略）。 */
const char *speakerStateText(uint8_t state) noexcept
{
    constexpr std::array<const char *, 4U> kNames{"idle", "ringing", "muted", "testing"};
    return state < kNames.size() ? kNames[state] : nullptr;
}

/** @brief 定长、不保证 NUL 结尾的字符数组转视图（截到首个 NUL）。 @param text: 字符数组。 @retval 视图。 */
template <size_t N> std::string_view fixedText(const std::array<char, N> &text) noexcept
{
    const auto *end = std::find(text.begin(), text.end(), '\0');
    return {text.data(), static_cast<size_t>(end - text.begin())};
}

/** @brief 编码外置报警器分组（只读）。 @param writer: JSON 编码器。 @param spk: 快照。 @retval 是否成功。 @note 未知值字段省略。 */
bool writeSpeakerGroup(web::JsonWriter &writer, const SpeakerWebStatus &spk) noexcept
{
    const auto &s = spk.snap;
    std::array<char, kMacTextBytes> mac{};
    const auto *state = speakerStateText(s.localState);
    const bool flags = s.powerFlags != kSpeakerUnknown;
    const auto &p = s.params;
    bool ok = writer.beginNested("spk") && writer.writeString("link", speakerLinkText(s.link)) &&
              writer.writeString("mac", formatMacUpper(s.mac, mac)) &&
              writer.writeUInt("proto", s.proto) && writer.writeUInt("caps", s.caps) &&
              writer.writeUInt("tones", s.tones) && writer.writeString("fw", fixedText(s.fw)) &&
              writer.writeString("sn", fixedText(s.serial));
    const auto pn = fixedText(s.pn);
    const auto hw = fixedText(s.hw);
    ok = ok && (pn.empty() || writer.writeString("pn", pn));
    ok = ok && (hw.empty() || writer.writeString("hw", hw));
    ok = ok && (!s.identValid || writer.writeBool("provisioned", s.provisioned));
    ok = ok && (s.battery == kSpeakerUnknown || writer.writeUInt("batt", s.battery));
    ok = ok && (state == nullptr || writer.writeString("state", state));
    ok = ok && (!flags || (writer.writeBool("chg", (s.powerFlags & 0x01U) != 0U) &&
                           writer.writeBool("usb", (s.powerFlags & 0x02U) != 0U) &&
                           writer.writeBool("amp_fault", (s.powerFlags & 0x04U) != 0U) &&
                           writer.writeBool("low", (s.powerFlags & 0x08U) != 0U)));
    ok = ok && writer.writeUInt("level", s.level);
    ok = ok && (s.sound == kSpeakerUnknown || writer.writeUInt("sound", s.sound));
    ok = ok && (spk.heartbeatAgeS == speaker_status::kAgeUnknown ||
                writer.writeUInt("hb_age_s", spk.heartbeatAgeS));
    ok = ok && writer.writeString("params_src", speakerSrcText(s.paramsSrc)) &&
         writer.beginNested("params") && writer.writeUInt("volume", p.volume) &&
         writer.writeUInt("level1", p.tones[0]) && writer.writeUInt("level2", p.tones[1]) &&
         writer.writeUInt("level3", p.tones[2]) && writer.writeUInt("mute_s", p.mute_s) &&
         writer.writeUInt("lost_tone", p.lost_tone) && writer.writeUInt("delay_s", p.delay_s) &&
         writer.writeUInt("lost_volume", p.lost_volume) && writer.writeUInt("led", p.led) &&
         writer.writeUInt("vibrate", p.vibrate) && writer.endNested();
    return ok && writer.endNested();
}

/** @brief 在调用方的编码器上编码单独成帧的 spk 分组（按需）。
 * @param writer: 调用方的 JSON 编码器（不在本函数栈上另建）。 @param cur: 当前快照。
 * @param prev: 上次快照，空表示首次。 @param elapsedMs: 距上次发送 spk 的毫秒数。
 * @retval true 已编码完整帧对象；false 本轮不发或编码失败。 */
bool encodeSpeakerPart(web::JsonWriter &writer, const StatusSnapshot &cur,
                       const StatusSnapshot *prev, uint32_t elapsedMs) noexcept
{
    const auto *prevSpk = prev != nullptr ? &prev->spk : nullptr;
    if (!cur.spk.has_value() || !shouldSendSpeakerGroup(cur.spk, prevSpk, elapsedMs)) {
        return false;
    }
    return writer.beginObject() && writer.writeString("t", "status") &&
           writeSpeakerGroup(writer, *cur.spk) && writer.endObject();
}

} // namespace

bool shouldSendSpeakerGroup(const std::optional<SpeakerWebStatus> &cur,
                            const std::optional<SpeakerWebStatus> *prev,
                            uint32_t elapsedMs) noexcept
{
    if (!cur.has_value()) {
        return false;
    }
    if (prev == nullptr || !prev->has_value()) {
        return true;
    }
    const auto &a = cur->snap;
    const auto &b = (*prev)->snap;
    // 心跳时间戳每秒变化，不参与“关键变化”判断；电量与心跳间隔按 5 s 节流。
    auto keyA = a;
    auto keyB = b;
    keyA.battery = keyB.battery = 0U;
    keyA.heartbeatMs = keyB.heartbeatMs = 0U;
    if (!speaker_status::sameSnapshot(keyA, keyB)) {
        return true;
    }
    const bool valuesChanged =
        a.battery != b.battery || cur->heartbeatAgeS != (*prev)->heartbeatAgeS;
    return valuesChanged && elapsedMs >= kSpeakerThrottleMs;
}

MqttWebState mqttWebState(mqtt::State state, bool enabled) noexcept
{
    switch (state) {
    case mqtt::State::kIdle:
        return enabled ? MqttWebState::kIdle : MqttWebState::kOff;
    case mqtt::State::kConnecting:
        return MqttWebState::kConnecting;
    case mqtt::State::kOnline:
        return MqttWebState::kOnline;
    case mqtt::State::kBackoff:
        return MqttWebState::kBackoff;
    case mqtt::State::kClosing:
        return MqttWebState::kClosing;
    default:
        return MqttWebState::kOff;
    }
}

const char *mqttStateName(MqttWebState state) noexcept
{
    switch (state) {
    case MqttWebState::kOff:
        return "off";
    case MqttWebState::kIdle:
        return "idle";
    case MqttWebState::kConnecting:
        return "connecting";
    case MqttWebState::kOnline:
        return "online";
    case MqttWebState::kBackoff:
        return "backoff";
    case MqttWebState::kClosing:
        return "closing";
    default:
        return "off";
    }
}

bool shouldSendMqttGroup(const std::optional<MqttWebStatus> &cur,
                         const std::optional<MqttWebStatus> *prev, uint32_t elapsedMs) noexcept
{
    if (!cur.has_value()) {
        return false;
    }
    if (prev == nullptr || !prev->has_value()) {
        return true;
    }
    const auto &now = *cur;
    const auto &last = **prev;
    if (now == last) {
        return false;
    }
    if (now.state != last.state || now.err != last.err || now.warn != last.warn) {
        return true;
    }
    return elapsedMs >= kMqttCounterThrottleMs;
}

web::ErrorCode fromSettingsError(settings::Error error) noexcept
{
    switch (error) {
    case settings::Error::kOk:
        return web::ErrorCode::kNone;
    case settings::Error::kUnknownKey:
        return web::ErrorCode::kUnknownKey;
    case settings::Error::kBadValue:
        return web::ErrorCode::kBadValue;
    case settings::Error::kLocked:
        return web::ErrorCode::kLocked;
    case settings::Error::kBusy:
        return web::ErrorCode::kBusy;
    case settings::Error::kUnsupported:
        return web::ErrorCode::kUnsupported;
    case settings::Error::kTimeout:
        return web::ErrorCode::kTimeout;
    case settings::Error::kFailed:
    default:
        return web::ErrorCode::kFailed;
    }
}

size_t buildHelloFrame(const HelloSnapshot &snap, const settings::Service &service,
                       const settings::GnssCaps &caps, bool gnssEnabled, std::span<char> out,
                       bool cellularSupported, bool *capsDeferred) noexcept
{
    web::JsonWriter writer{};
    const auto write = [&](CapsGroup group) noexcept {
        return writer.beginObject() && writer.writeString("t", "hello") &&
               writer.writeInt("proto", kProtoVersion) && writer.writeString("board", snap.board) &&
               writer.writeString("fw", snap.fw) && writer.writeString("bt_name", snap.btName) &&
               writer.writeString("console", snap.console) &&
               writer.writeBool("factory", snap.factoryUnlocked) &&
               writeCaps(writer, service, caps, gnssEnabled, cellularSupported, group) &&
               writer.endObject();
    };
    const bool full = write(CapsGroup::kMain);
    if (capsDeferred != nullptr) {
        *capsDeferred = !full;
    }
    if (!full) {
        // 最大 GNSS 取值域连同设备信息可超出一帧，随后用完整 caps 补齐。
        writer.clear();
        if (!write(CapsGroup::kInitial)) {
            return 0U;
        }
    }
    return writer.finish(out);
}

size_t buildGnssCatalogFrame(uint16_t id, const GnssStatus &st, const data::GnssOutConfig &config,
                             std::span<char> out) noexcept
{
    web::JsonWriter writer{};
    const auto catalog = data::outputCatalog(st.model);
    if (!writer.beginObject() || !writer.writeString("t", "ack") || !writer.writeInt("id", id) ||
        !writer.writeBool("ok", true) || !writer.writeString("model", gnss::modelName(st.model)) ||
        !writer.writeInt("ignored", config.ignored(catalog)) || !writer.beginNested("rows")) {
        return 0U;
    }
    // 共用周期字典，完整目录可装入现有 1 KiB WebSocket 帧。每行的末项是字典选项位图。
    constexpr size_t kMaxCatalogPeriods = 24U;
    std::array<int32_t, kMaxCatalogPeriods> periods{};
    size_t used = 0U;
    for (const auto &desc : catalog) {
        uint32_t mask = 0U;
        const auto options = data::outputPeriodOptions(desc, st.model, st.navRateHz);
        for (const auto period : options.view()) {
            const auto span = std::span{periods}.first(used);
            const auto found = std::ranges::find(span, period);
            const auto index = static_cast<size_t>(found - span.begin()); // 差值在字典内。
            if (index == used) {
                if (used == periods.size()) {
                    return 0U;
                }
                periods[used++] = period;
            }
            mask |= 1U << index;
        }
        const auto desired = config.period(desc.id);
        const auto def = data::defaultOutputPeriod(desc, st.model, st.navRateHz);
        const size_t slot = gnss::catalogSlot(desc.id);
        const uint32_t applied = slot < st.catalogPeriodMs.size() ? st.catalogPeriodMs[slot] : 0U;
        // 配置与应用周期 <= 128000，选项位图至多 24 位，均能无损表示。
        const std::array<int32_t, 4U> row{desired ? static_cast<int32_t>(*desired) : -1,
                                          static_cast<int32_t>(def), static_cast<int32_t>(applied),
                                          static_cast<int32_t>(mask)};
        if (!writer.writeIntArray(desc.name, row)) {
            return 0U;
        }
    }
    const bool ok = writer.endNested() &&
                    writer.writeIntArray("periods", std::span{periods}.first(used)) &&
                    writer.endObject();
    return ok ? writer.finish(out) : 0U;
}

size_t buildCapsFrame(const settings::Service &service, const settings::GnssCaps &caps,
                      bool gnssEnabled, std::span<char> out, bool cellularSupported) noexcept
{
    web::JsonWriter writer{};
    const bool ok = writer.beginObject() && writer.writeString("t", "caps") &&
                    writeCaps(writer, service, caps, gnssEnabled, cellularSupported) &&
                    writer.endObject();
    return ok ? writer.finish(out) : 0U;
}

size_t buildCellularCapsFrame(const settings::Service &service, std::span<char> out) noexcept
{
    web::JsonWriter writer{};
    const bool ok = writer.beginObject() && writer.writeString("t", "caps") &&
                    writer.writeBool("cellular", true) &&
                    writeCaps(writer, service, {}, false, false, CapsGroup::kCellular) &&
                    writer.endObject();
    return ok ? writer.finish(out) : 0U;
}

/** @brief 写非门控键配置值。 @param writer: JSON 编码器。 @param spec: 注册表项。 @param value: 快照值。 @retval 是否成功。 */
static bool writeConfigValue(web::JsonWriter &writer, const settings::KeySpec &spec,
                             const settings::Value &value) noexcept
{
    if (spec.secret) {
        return writer.beginNested(spec.name) && writer.writeString("value", "") &&
               writer.writeBool("set", value.secretSet) && writer.endNested();
    }
    // v1 将配对与星座开关编码为 0/1。
    const bool boolAsInt =
        spec.id == settings::KeyId::kBtPairNext ||
        (spec.id >= settings::KeyId::kGnssConstGps && spec.id <= settings::KeyId::kGnssConstGal);
    return boolAsInt ? writer.writeInt(spec.name, value.boolVal ? 1 : 0)
                     : writeSetting(writer, spec.name, value);
}

size_t buildConfigFrame(const settings::Service &service, std::span<char> out) noexcept
{
    web::JsonWriter writer{};
    // v1 只接收单帧全量快照。长蜂窝字段挤占预算时按整组回退，不能让握手一直等待空帧。
    const auto encode = [&](settings::KeyId last) noexcept {
        writer.clear();
        bool ok = writer.beginObject() && writer.writeString("t", "config");
        bool gateOpen = false;
        constexpr std::string_view kGatePrefix = "gnss.gga_gate.";
        service.forEach([&](const settings::KeySpec &spec) noexcept {
            settings::Value value{};
            if (!ok || spec.id > last || (spec.access & settings::access::kWeb) == 0U ||
                !service.get(spec.id, value)) {
                return;
            }
            if (spec.name.starts_with(kGatePrefix)) {
                auto member = spec.name;
                member.remove_prefix(kGatePrefix.size());
                ok = (gateOpen || writer.beginNested("gga_gate")) &&
                     writeSetting(writer, member, value);
                gateOpen = true;
                return;
            }
            ok = (!gateOpen || writer.endNested()) && writeConfigValue(writer, spec, value);
            gateOpen = false;
        });
        ok = ok && (!gateOpen || writer.endNested()) && writer.endObject();
        return ok;
    };
    if (encode(settings::kSpkVibrate) || encode(settings::kNetLostMask) ||
        encode(settings::kNtripRev2)) {
        return writer.finish(out);
    }
    return 0U;
}

namespace {

/** @brief 编码蜂窝网络状态组。 @param writer: JSON 编码器。 @param net: 蜂窝状态快照。 @retval 是否成功。 */
bool writeCellularGroup(web::JsonWriter &writer, const CellularWebStatus &net) noexcept
{
    return writer.beginNested("cellular") &&
           writer.writeString("phase", net_status::phaseName(net.phase)) &&
           writer.writeString("sim", net_status::simName(net.sim)) &&
           writer.writeInt("csq", net.csq) &&
           writer.writeBool("enable_pending", net.enablePending) &&
           writer.writeString("ntrip", cellular::ntripStateName(net.ntrip)) &&
           writer.writeString("ip", net.ip[0] != '\0' ? boundedView(net.ip) : "--") &&
           writer.endNested();
}

struct StatusDiff {
    bool dev{};
    bool gnss{};
    bool bt{};
    bool net{};
    bool corr{};
    bool mqtt{};
    bool fence{};
    /** @brief 是否存在任一需要下发的分组。 @retval 至少一个分组需要下发。 */
    [[nodiscard]] bool any() const noexcept
    {
        return dev || gnss || bt || net || corr || mqtt || fence;
    }
};

/** @brief 计算当前与上一次状态快照之间需要下发的分组集合。 @param cur: 当前快照。 @param prev: 上次快照，空表示首帧全量。 @param mqttElapsedMs: 距上次 MQTT 推送耗时。 @retval 各分组下发标志。 */
StatusDiff diffStatus(const StatusSnapshot &cur, const StatusSnapshot *prev,
                      uint32_t mqttElapsedMs) noexcept
{
    return {
        .dev = (prev == nullptr) || (cur.dev != prev->dev),
        .gnss = (prev == nullptr) || (cur.gnss != prev->gnss),
        .bt = (prev == nullptr) || (cur.bt != prev->bt),
        .net = cur.cellularSupported && (prev == nullptr || cur.net != prev->net),
        .corr = cur.corr.has_value() && (prev == nullptr || cur.corr != prev->corr),
        .mqtt =
            cur.mqtt.has_value() &&
            shouldSendMqttGroup(cur.mqtt, prev != nullptr ? &prev->mqtt : nullptr, mqttElapsedMs),
        .fence = (prev == nullptr) || (cur.fence != prev->fence),
    };
}

} // namespace

size_t buildStatusFrame(const StatusSnapshot &cur, const StatusSnapshot *prev, std::span<char> out,
                        uint32_t mqttElapsedMs, bool *mqttSent, StatusPart part,
                        uint32_t spkElapsedMs) noexcept
{
    if (mqttSent != nullptr) {
        *mqttSent = false;
    }
    web::JsonWriter writer{};
    if (part == StatusPart::kSpeaker) {
        // spk 分组单独成帧：与主分组合并时首帧可能超过 1 KiB（ws-protocol.md §11）。
        return encodeSpeakerPart(writer, cur, prev, spkElapsedMs) ? writer.finish(out) : 0U;
    }
    const StatusDiff send = diffStatus(cur, prev, mqttElapsedMs);
    if (!send.any()) {
        return 0U;
    }
    bool ok = writer.beginObject() && writer.writeString("t", "status");
    ok = ok && (!send.dev || writeDevGroup(writer, cur.dev));
    ok = ok && (!send.gnss || writeGnssGroup(writer, cur.gnss));
    ok = ok && (!send.bt || writeBtGroup(writer, cur.bt));
    ok = ok && (!send.net || writeCellularGroup(writer, cur.net));
    ok = ok && (!send.fence || writeFenceGroup(writer, cur.fence));
    ok = ok && (!send.corr || !cur.corr.has_value() || writeCorrectionGroup(writer, *cur.corr));
    ok = ok && (!send.mqtt || !cur.mqtt.has_value() || writeMqttGroup(writer, *cur.mqtt));
    const size_t len = (ok && writer.endObject()) ? writer.finish(out) : 0U;
    if ((len > 0U) && (mqttSent != nullptr)) {
        *mqttSent = send.mqtt;
    }
    return len;
}

size_t buildSatsFrame(const ::gnss::SatTable &table, uint32_t nowMs, std::span<char> out) noexcept
{
    constexpr uint32_t kMaxAgeMs = INT32_MAX;
    constexpr size_t kHexCharsPerSat = 12U;
    constexpr std::string_view kHex = "0123456789abcdef";
    const bool published = table.updateMs != 0U;
    const size_t count = published ? table.count : 0U;
    if (count > table.sats.size()) {
        return 0U;
    }
    web::JsonWriter writer{};
    if (!(writer.beginObject() && writer.writeString("t", "sats") &&
          (!published || writer.writeUInt("age_ms", std::min(nowMs - table.updateMs, kMaxAgeMs))) &&
          writer.writeUInt("n", static_cast<uint32_t>(count)) && writer.writeString("d", "") &&
          writer.endObject())) {
        return 0U;
    }

    // 只暂存空 d 的帧头，确认长度后直接写十六进制，避免额外的 756 B 栈缓冲。
    std::array<char, sizeof(R"({"t":"sats","age_ms":2147483647,"n":63,"d":""})") - 1U> header{};
    const size_t headerLen = writer.finish(header);
    const size_t frameLen = headerLen + count * kHexCharsPerSat;
    if (headerLen == 0U || frameLen > out.size() || frameLen > web::kMaxJsonBytes) {
        return 0U;
    }
    constexpr std::string_view kSuffix = "\"}";
    size_t pos = headerLen - kSuffix.size();
    std::memcpy(out.data(), header.data(), pos);
    constexpr uint8_t kLowNibbleMask = 0x0FU;
    for (const auto &sat : std::span{table.sats}.first(count)) {
        // 星座限于低 4 位，与使用位组合成单字节。
        const uint8_t sys = static_cast<uint8_t>(sat.system) & kLowNibbleMask;
        // sys 与使用位均在 uint8_t 范围内。
        const auto sysFlags = static_cast<uint8_t>(sys | (sat.used ? 0x80U : 0U));
        const std::array<uint8_t, 6U> bytes{
            sysFlags,
            sat.prn,
            static_cast<uint8_t>(sat.elevDeg),       // 按模 256 保留线上补码位模式
            static_cast<uint8_t>(sat.azimDeg >> 8U), // 方位角高字节，已右移 8 位
            static_cast<uint8_t>(sat.azimDeg),       // 方位角低字节，按模 256 截取
            sat.snrDbhz};
        for (const uint8_t byte : bytes) {
            out[pos++] = kHex[byte >> 4U];
            out[pos++] = kHex[byte & kLowNibbleMask];
        }
    }
    std::ranges::copy(kSuffix, out.subspan(pos).begin());
    return frameLen;
}

namespace {

/** @brief 将数值写入固定宽度的十进制字段，左侧补零。 @param value: 能以该宽度表示的非负数。 @param[out] out: 数字缓冲。 */
void writePaddedDecimal(uint32_t value, std::span<char> out) noexcept
{
    constexpr uint32_t kDecimalBase = 10U;
    for (auto digit = out.rbegin(); digit != out.rend(); ++digit) {
        *digit = static_cast<char>('0' + value % kDecimalBase); // 单个 ASCII 数字可无损转换。
        value /= kDecimalBase;
    }
}

/** @brief 写十进制度，保留符号与 9 位小数。 @param writer: JSON 编码器。 @param key: 字段名。 @param degreesE9: 定点经纬度。 @retval 是否成功。 */
bool writeCoordinate(web::JsonWriter &writer, std::string_view key, int64_t degreesE9) noexcept
{
    constexpr uint64_t kScale = 1'000'000'000ULL;
    std::array<char, sizeof("-9223372036.854775808")> text{};
    // 用无符号模运算取幅值，INT64_MIN 也不会发生有符号溢出。
    const auto bits = static_cast<uint64_t>(degreesE9);
    const auto magnitude = degreesE9 < 0 ? 0U - bits : bits;
    const int written =
        std::snprintf(text.data(), text.size(), "%s%llu.%09llu", degreesE9 < 0 ? "-" : "",
                      static_cast<unsigned long long>(magnitude / kScale),
                      static_cast<unsigned long long>(magnitude % kScale));
    if (written <= 0 || static_cast<size_t>(written) >= text.size()) {
        return false;
    }
    return writer.writeString(key, {text.data(), static_cast<size_t>(written)});
}

/** @brief 仅写出有值的 16 位遥测字段。 @param writer: JSON 编码器。 @param key: 字段名。 @param value: 快照值或未知标记。 @retval 是否成功。 */
bool writeKnownU16(web::JsonWriter &writer, std::string_view key, uint16_t value) noexcept
{
    return value == ::gnss::kU16Unknown || writer.writeUInt(key, value);
}

} // namespace

size_t buildPosFrame(const data::GnssFix &position, uint32_t nowMs, std::span<char> out) noexcept
{
    const auto &fix = position.fix;
    web::JsonWriter writer{};
    const bool published = fix.updateMs != 0U;
    bool ok = writer.beginObject() && writer.writeString("t", "pos") &&
              writer.writeString("fix", published ? gnssFixName(fix) : "none");
    if (ok && published) {
        ok = writer.writeUInt("age_ms", nowMs - fix.updateMs);
        if (ok && fix.valid) {
            ok = writeCoordinate(writer, "lat", fix.latE9) &&
                 writeCoordinate(writer, "lon", fix.lonE9) &&
                 writer.writeInt("alt_mm", fix.altMm) && writer.writeInt("geoid_mm", fix.geoidMm) &&
                 (position.hAccMm == data::kUnknownHAccMm ||
                  writer.writeUInt("hacc_mm", position.hAccMm)) &&
                 writer.writeUInt("speed_mmps", fix.speedMmps) &&
                 writer.writeUInt("course_cdeg", fix.courseCdeg);
        }
        constexpr size_t kUtcLen = 12U;
        constexpr size_t kMinuteOffset = 3U;
        constexpr size_t kSecondOffset = 6U;
        constexpr size_t kMsOffset = 9U;
        constexpr size_t kMsDigits = 3U;
        std::array<char, kUtcLen> utc{'0', '0', ':', '0', '0', ':', '0', '0', '.', '0', '0', '0'};
        constexpr uint32_t kMsPerSec = 1000U;
        const std::span<char> utcSpan{utc};
        writePaddedDecimal(fix.utc.hour, utcSpan.first(2U));
        writePaddedDecimal(fix.utc.minute, utcSpan.subspan(kMinuteOffset, 2U));
        writePaddedDecimal(fix.utc.ms / kMsPerSec, utcSpan.subspan(kSecondOffset, 2U));
        writePaddedDecimal(fix.utc.ms % kMsPerSec, utcSpan.subspan(kMsOffset, kMsDigits));
        ok = ok && writer.writeUInt("sats", fix.satsUsed) &&
             writeKnownU16(writer, "hdop", fix.hdopX100) &&
             writeKnownU16(writer, "pdop", fix.pdopX100) &&
             writeKnownU16(writer, "vdop", fix.vdopX100) &&
             writeKnownU16(writer, "diff_age_ds", fix.diffAgeDs) &&
             writeKnownU16(writer, "station", fix.diffStation) &&
             writer.writeString("utc", {utc.data(), utc.size()});
    }
    return ok && writer.endObject() ? writer.finish(out) : 0U;
}

size_t buildAckFrame(uint16_t id, web::ErrorCode error, std::span<char> out) noexcept
{
    web::JsonWriter writer{};
    bool ok = writer.beginObject() && writer.writeString("t", "ack") &&
              writer.writeInt("id", static_cast<int32_t>(id)) &&
              writer.writeBool("ok", error == web::ErrorCode::kNone);
    if (ok && (error != web::ErrorCode::kNone)) {
        ok = writer.writeString("err", web::toString(error));
    }
    return (ok && writer.endObject()) ? writer.finish(out) : 0U;
}

/**
 * @brief 把定宽挂载点字段编码成标准 Base64，供转义后超限的 Web 应答使用。
 * @param names: 有效字段的只读字节，包含短名称的补零。
 * @param[out] out: Base64 暂存。
 * @retval 暂存内容视图，空间不足时为空。
 * @note 仅 kLink。
 */
static std::string_view packMountNames(std::span<const std::byte> names,
                                       std::span<char> out) noexcept
{
    constexpr std::string_view kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    constexpr size_t kGroupInBytes = 3U;
    constexpr size_t kGroupOutChars = 4U;
    constexpr unsigned kByteShiftHigh = 16U;
    constexpr unsigned kByteShiftMid = 8U;
    constexpr unsigned kShift0 = 18U;
    constexpr unsigned kShift1 = 12U;
    constexpr unsigned kShift2 = 6U;
    constexpr uint32_t kMask = 63U;
    if (out.size() < ((names.size() + 2U) / kGroupInBytes) * kGroupOutChars) {
        return {};
    }
    size_t used = 0U;
    while (!names.empty()) {
        const size_t count = std::min(names.size(), kGroupInBytes);
        uint32_t value = std::to_integer<uint32_t>(names[0U]) << kByteShiftHigh;
        if (count > 1U) {
            value |= std::to_integer<uint32_t>(names[1U]) << kByteShiftMid;
        }
        if (count > 2U) {
            value |= std::to_integer<uint32_t>(names[2U]);
        }
        out[used++] = kAlphabet[value >> kShift0];
        out[used++] = kAlphabet[(value >> kShift1) & kMask];
        out[used++] = count > 1U ? kAlphabet[(value >> kShift2) & kMask] : '=';
        out[used++] = count > 2U ? kAlphabet[value & kMask] : '=';
        names = names.subspan(count);
    }
    return {out.data(), used};
}

size_t buildMountsAckFrame(uint16_t id, const cellular::NtripMounts &mounts,
                           std::span<char> out) noexcept
{
    const auto entries =
        std::span{mounts.names}.first(std::min<size_t>(mounts.count, mounts.names.size()));
    web::JsonWriter writer{};
    const auto begin = [&] {
        return writer.beginObject() && writer.writeString("t", "ack") &&
               writer.writeInt("id", id) && writer.writeBool("ok", true);
    };
    bool ok = begin() && writer.beginArray("mounts");
    for (const auto &entry : entries) {
        if (!ok) {
            break;
        }
        const auto name = boundedView(entry);
        if (!name.empty() && cellular::validNtripText(name, entry.size())) {
            ok = writer.writeString("", name);
        }
    }
    if (ok && writer.endArray() && writer.endObject()) {
        return writer.finish(out);
    }

    // 32 个含大量引号或反斜线的名称可能在 JSON 转义后超过 1024 B。定宽字段转为 Base64 最多 684 B。
    const auto packed = packMountNames(std::as_bytes(entries), out);
    writer.clear();
    ok = !packed.empty() && begin() && writer.writeString("mounts_b64", packed) &&
         writer.endObject();
    return ok ? writer.finish(out) : 0U;
}

size_t buildByeFrame(std::string_view reason, std::span<char> out) noexcept
{
    web::JsonWriter writer{};
    const bool ok = writer.beginObject() && writer.writeString("t", "bye") &&
                    writer.writeString("reason", reason) && writer.endObject();
    return ok ? writer.finish(out) : 0U;
}

} // namespace app::web_cfg
