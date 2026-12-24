// 设置服务到 DataCenter 与异步总线的适配层。
// 绑定仅启动任务调用。后端操作使用 Slot 和执行器同步机制，非 ISR。
#include "app/SettingsBackend.hpp"
#include "def/SpeakerStatus.hpp"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>

#include "core/services/GnssService.hpp"
#include "data/GnssOutput.hpp"
#include "def/GnssSubDef.hpp"
#include "def/NetDef.hpp"
#include "app/PowerRequests.hpp"

#include "AppContext.hpp"
#include "modules/net/StagedApply.hpp"
#include "settings/MqttKeys.hpp"
#include "settings/CfgKeys.hpp"

namespace app {
namespace {

using settings::Caller;
using settings::KeyId;
using settings::Owner;
using settings::Value;
using settings::ValueKind;

static_assert(settings::kVerbStorageSaveSn == verb(StorageVerb::kSaveSn));
static_assert(settings::kVerbStorageWhitelistAdd == verb(StorageVerb::kWhitelistAdd));
static_assert(settings::kVerbStorageWhitelistDel == verb(StorageVerb::kWhitelistDel));
static_assert(settings::kVerbStorageSetPairNext == verb(StorageVerb::kSetPairNext));
static_assert(settings::kVerbStorageSetHeight == verb(StorageVerb::kSetHeight));
static_assert(settings::kVerbStorageSetSnPn == verb(StorageVerb::kSetSnPn));
#if RTK_GNSS_ENABLED
static_assert(settings::kVerbGnssSetRate == static_cast<uint8_t>(GnssSubVerb::kApplyRate));
static_assert(settings::kVerbGnssSetOut == static_cast<uint8_t>(GnssSubVerb::kPatchOutput));
static_assert(settings::kVerbGnssSetGgaGate == static_cast<uint8_t>(GnssSubVerb::kApplyGgaGate));
static_assert(settings::kVerbGnssSetPpp == static_cast<uint8_t>(GnssSubVerb::kApplyPpp));
static_assert(settings::kVerbGnssSetSatTrack == static_cast<uint8_t>(GnssSubVerb::kApplySatTrack));
static_assert(settings::kGgaGateFlagEnabled == kGgaGateFlagEnabled);
static_assert(settings::kGgaGateFlagMinSats == kGgaGateFlagMinSats);
static_assert(settings::kGgaGateCmdArgLen == kGgaGateCmdArgLen);
#endif
static_assert(settings::kSetPn == verb(StorageVerb::kSetPn));
static_assert(settings::kSetHwRev == verb(StorageVerb::kSetHwRev));
static_assert(settings::kVerbStorageSetNetEnable == verb(StorageVerb::kSetNetEnable));
static_assert(settings::kVerbStorageSetNetApn == verb(StorageVerb::kSetNetApn));
static_assert(settings::kVerbStorageSetNetUser == verb(StorageVerb::kSetNetUser));
static_assert(settings::kVerbStorageSetNetPass == verb(StorageVerb::kSetNetPass));
static_assert(settings::kNetTextMaxBytes == kNetTextMaxChars);
static_assert(static_cast<uint8_t>(Caller::kConsole) ==
              static_cast<uint8_t>(rtos::Caller::kConsole));
static_assert(static_cast<uint8_t>(Caller::kWeb) == static_cast<uint8_t>(rtos::Caller::kWeb));
static_assert(static_cast<uint8_t>(Caller::kPhone) == static_cast<uint8_t>(rtos::Caller::kPhone));
static_assert(static_cast<uint8_t>(Caller::kInternal) ==
              static_cast<uint8_t>(rtos::Caller::kInternal));
static_assert(static_cast<uint8_t>(Caller::kMqtt) == static_cast<uint8_t>(rtos::Caller::kMqtt));

/** @brief 从后端指针恢复应用上下文。 @param ctx: 绑定时传入的 AppContext 指针。 @retval 应用上下文。 */
AppContext &context(void *ctx) noexcept
{
    return *static_cast<AppContext *>(ctx);
}

/** @brief 查找归属模块的执行器。 @param ctx: 应用上下文。 @param owner: 归属。 @retval 目标执行器或 nullptr。 */
rtos::Executor *executorFor(const AppContext &ctx, Owner owner) noexcept
{
    if (owner == Owner::kStorage || owner == Owner::kNet) {
        return ctx.linkExecutor;
    }
#if RTK_GNSS_ENABLED
    if (owner == Owner::kGnss) {
        return ctx.ioExecutor;
    }
#endif
    return nullptr;
}

/** @brief 释放组写暂存。 @param ctx: 应用上下文。 @param ticket: 完成或取消凭据。 */
void releasePayload(AppContext &ctx, const settings::Ticket &ticket) noexcept
{
    if (ticket.payloadToken != 0U) {
        uint32_t token = ticket.payloadToken;
        static_cast<void>(ctx.data.ntripToken.compare_exchange_strong(token, 0U));
    }
}

/** @brief 读设置操作结果。 @param ctx: 后端。 @param ticket: 请求凭据。 @param[out] out: 命令结果。 @retval 完成状态。 */
settings::PollState pollSetting(void *ctx, const settings::Ticket &ticket,
                                fw::CommandResult &out) noexcept
{
    auto *executor = executorFor(context(ctx), ticket.owner);
    if (executor == nullptr) {
        return settings::PollState::kInvalid;
    }
    switch (executor->poll({ticket.seq, ticket.slot}, out)) {
    case rtos::PollState::kPending:
        return settings::PollState::kPending;
    case rtos::PollState::kDone:
        releasePayload(context(ctx), ticket);
        return settings::PollState::kDone;
    case rtos::PollState::kCancelled:
        releasePayload(context(ctx), ticket);
        return settings::PollState::kCancelled;
    case rtos::PollState::kInvalid:
    default:
        return settings::PollState::kInvalid;
    }
}

/** @brief 取消设置操作。 @param ctx: 后端。 @param ticket: 请求凭据。 */
void cancelSetting(void *ctx, const settings::Ticket &ticket) noexcept
{
    if (auto *executor = executorFor(context(ctx), ticket.owner); executor != nullptr) {
        executor->cancel({ticket.seq, ticket.slot});
        releasePayload(context(ctx), ticket);
    }
}

/** @brief 读取配置的定位频率。 @param data: 共享主题。 @retval 非零定位频率。 */
uint32_t currentRate(const data::DataCenter &data) noexcept
{
#if RTK_GNSS_ENABLED
    const uint32_t published = data.gnssRateHz.load(std::memory_order_acquire);
    return published == 0U ? CONFIG_RTK_GNSS_RATE_HZ : published;
#else
    static_cast<void>(data);
    return 1U;
#endif
}

/** @brief 将字节数组编码为大写十六进制字符串。 @param bytes: 输入字节。 @param[out] out: 输出字符缓冲。 @retval 写入字符数。 */
uint8_t formatHexUpper(std::span<const uint8_t> bytes, std::span<char> out) noexcept
{
    constexpr std::string_view kHex = "0123456789ABCDEF";
    constexpr uint8_t kNibbleMask = 0x0FU;
    constexpr unsigned kNibbleShift = 4U;
    if (bytes.size() * 2U > out.size()) {
        return 0U;
    }
    size_t pos = 0U;
    for (const uint8_t byte : bytes) {
        out[pos++] = kHex[static_cast<size_t>((byte >> kNibbleShift) & kNibbleMask)];
        out[pos++] = kHex[static_cast<size_t>(byte & kNibbleMask)];
    }
    // 调用方固定传 8 B 天线高（pos == 16 <= UINT8_MAX），缩窄无损。
    return static_cast<uint8_t>(pos);
}

/**
 * @brief 读取单星座开关设置（gnss.const.gps/bds/glo/gal）当前值。
 * @param data: 共享主题。
 * @param key: 星座设置键编号。
 * @param[out] out: 成功时填充布尔值；失败时不保证内容。
 * @retval true 当前硬件支持该星座并已输出值。
 * @retval false 当前硬件不支持该星座或键号不匹配。
 */
bool getConstSetting(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    const auto caps = data.gnssCaps.read();
    if (!caps.enabled || !caps.valid) {
        return false;
    }
    const auto cfg = data.gnssSatTrack.read().value_or(core::SatTrackConfig::defaults());
    uint8_t bit = 0U;
    uint8_t flag = 0U;
    switch (key) {
    case KeyId::kGnssConstGps:
        bit = settings::const_bit::kGps;
        flag = cfg.gps;
        break;
    case KeyId::kGnssConstBds:
        bit = settings::const_bit::kBds;
        flag = cfg.bds;
        break;
    case KeyId::kGnssConstGlo:
        bit = settings::const_bit::kGlo;
        flag = cfg.glo;
        break;
    case KeyId::kGnssConstGal:
        bit = settings::const_bit::kGal;
        flag = cfg.gal;
        break;
    default:
        return false;
    }
    if ((caps.constMask & bit) == 0U) {
        return false;
    }
    out = {.kind = ValueKind::kBool, .boolVal = (flag != 0U)};
    return true;
}

/** @brief 读取手机/星座扩展键的当前快照（gnss.ppp/gnss.sat_track/gnss.cutoff/phone.height/phone.sn_pn）。 @param data: 共享主题。 @param key: 键编号。 @param[out] out: 输出值。 @retval 是否命中并成功填充。 */
bool getExtendedSetting(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    switch (key) {
    case KeyId::kGnssPpp: {
        const auto caps = data.gnssCaps.read();
        out = {.kind = ValueKind::kBool,
               .boolVal =
                   caps.enabled && caps.pppSupported && data.gnssPppEnabled.read().value_or(false)};
        return true;
    }
    case KeyId::kGnssSatTrack: {
        const auto cfg = data.gnssSatTrack.read().value_or(core::SatTrackConfig::defaults());
        out = {.kind = ValueKind::kString};
        const int written =
            std::snprintf(out.text.data(), out.text.size(), "%u,%u,%u,%u,%u,%u",
                          static_cast<unsigned>(cfg.cutoffDeg), static_cast<unsigned>(cfg.gps),
                          static_cast<unsigned>(cfg.glo), static_cast<unsigned>(cfg.bds),
                          static_cast<unsigned>(cfg.gal), static_cast<unsigned>(cfg.sbas));
        if (written <= 0 || static_cast<size_t>(written) >= out.text.size()) {
            return false;
        }
        // 最大输出为 "90,1,1,1,1,1"（12 字节），缩窄到 uint8_t 无损。
        out.textLen = static_cast<uint8_t>(written);
        return true;
    }
    case KeyId::kPhoneHeight: {
        const auto height = data.phoneHeight.read();
        out = {.kind = ValueKind::kString};
        out.textLen = formatHexUpper(height, out.text);
        return out.textLen == core::kAntennaHeightBytes * 2U;
    }
    case KeyId::kPhoneSnPn: {
        const auto sn = data.settingsSn.read();
        const auto pn = data.phonePn.read();
        out = {.kind = ValueKind::kBytes};
        const size_t snLen = strnlen(sn.data(), core::kPhoneSnBytes);
        if (snLen > 0U) {
            std::memcpy(out.text.data(), sn.data(), snLen);
        }
        std::memcpy(std::span{out.text}.subspan(core::kPhoneSnBytes).data(), pn.data(), pn.size());
        // kPhoneSnPnBytes 固定为 32，缩窄到 uint8_t 无损。
        out.textLen = static_cast<uint8_t>(core::kPhoneSnPnBytes);
        return true;
    }
    default:
        break;
    }
    const settings::KeySpec *const spec = settings::keyAt(key);
    if ((spec != nullptr) && (spec->name == "gnss.cutoff")) {
        const auto caps = data.gnssCaps.read();
        if (!caps.enabled || !caps.valid || (caps.constMask == 0U)) {
            return false;
        }
        const auto cfg = data.gnssSatTrack.read().value_or(core::SatTrackConfig::defaults());
        out = {.kind = ValueKind::kInt, .number = static_cast<int32_t>(cfg.cutoffDeg)};
        return true;
    }
    return false;
}

/** @brief 把 C 字符数组按 NUL 截断写入文本值。 @param src: 源。 @param[out] out: 值。 */
template <size_t N> void setText(const std::array<char, N> &src, Value &out) noexcept
{
    out = {.kind = ValueKind::kString};
    const std::string_view view{src.data(), strnlen(src.data(), src.size())};
    const size_t len = view.size();
    if (len > out.text.size()) {
        std::copy_n(view.begin(), len, out.longText.begin());
        out.longTextLen = static_cast<uint8_t>(len);
    } else {
        std::copy_n(view.begin(), len, out.text.begin());
        out.textLen = static_cast<uint8_t>(len);
    }
}

/**
 * @brief 读 net.* 当前已保存值：enable/apn/user 来自 NVS 已提交快照；密码只回掩码
 * @param data: 数据中心
 * @param key: net.* 键
 * @param[out] out: 值
 * @retval 恒 true（板型不含 4G 时读回为空/关）
 */
bool getNetSetting(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    const NetConfigView view = data.netConfig.read();
    switch (key) {
    case KeyId::kNetEnable:
        out = {.kind = ValueKind::kBool, .boolVal = view.enable};
        return true;
    case KeyId::kNetAuth:
        out = {.number = view.auth};
        return true;
    case KeyId::kNetApn:
        setText(view.apn, out);
        return true;
    case KeyId::kNetUser:
        setText(view.user, out);
        return true;
    default:
        out = {.kind = ValueKind::kString, .secretSet = view.passSet};
        return true;
    }
}

/** @brief 读取已提交设置，密码只返回设置状态。 @param data: 共享主题。 @param key: 键。 @param[out] out: 快照。 @retval 是否有该值。 */
bool getNtripSetting(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    const auto cfg = data.ntripConfig.read();
    if (key == settings::kNtripRev2) {
        out = {.kind = ValueKind::kBool, .boolVal = cfg.rev2};
        return true;
    }
    if (key == settings::kNtripTls) {
        out = {.kind = ValueKind::kBool, .boolVal = cfg.tls};
        return true;
    }
    switch (key) {
    case KeyId::kNtripEnable:
        out = {.kind = ValueKind::kBool, .boolVal = cfg.enable};
        break;
    case KeyId::kNtripHost:
        setText(cfg.host, out);
        break;
    case KeyId::kNtripPort:
        out = {.number = cfg.port};
        break;
    case KeyId::kNtripMount:
        setText(cfg.mount, out);
        break;
    case KeyId::kNtripUser:
        setText(cfg.user, out);
        break;
    case KeyId::kNtripPass:
        out = {.kind = ValueKind::kString, .secretSet = cfg.pass[0] != '\0'};
        break;
    case KeyId::kNtripGga:
        out = {.number = cfg.ggaIntervalS};
        break;
    case KeyId::kRtcmSource: {
        constexpr std::array kNames{"auto", "phone", "ntrip"};
        const std::string_view name = kNames[static_cast<size_t>(cfg.source)];
        out = {.kind = ValueKind::kString};
        std::copy(name.begin(), name.end(), out.text.begin());
        out.textLen = static_cast<uint8_t>(name.size());
        break;
    }
    default:
        return false;
    }
    return true;
}

/** @brief 读取 MQTT 配置，密码仅返回设置标志。 @param data: 快照。 @param key: 编号。 @param out: 设置值。 @retval 支持该键。 */
bool getMqttSetting(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    const auto cfg = data.mqttConfig.read();
    if (key == settings::kMqttClientId || key == settings::kMqttUser) {
        setText(key == settings::kMqttClientId ? cfg.clientId : cfg.user, out);
        return true;
    }
    switch (key) {
    case KeyId::kMqttEnable:
        out = {.kind = ValueKind::kBool, .boolVal = cfg.enable};
        break;
    case KeyId::kMqttHost:
        setText(cfg.host, out);
        break;
    case KeyId::kMqttPort:
        out = {.number = cfg.port};
        break;
    case KeyId::kMqttTls:
        out = {.kind = ValueKind::kBool, .boolVal = cfg.tls};
        break;
    case KeyId::kMqttPass:
        out = {.kind = ValueKind::kString, .secretSet = cfg.pass.front() != '\0'};
        break;
    case KeyId::kMqttInterval:
        out = {.number = cfg.interval};
        break;
    default:
        return false;
    }
    return true;
}

/** @brief 读取告警整记录中的单个值。 @param data: 共享主题。 @param key: 告警编号。 @param[out] out: 当前值。 @retval 已读取。 */
bool getAlarmSetting(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    int32_t value{};
    if (key <= settings::kNetLostMask) {
        const auto cfg = data.netLostConfig.read();
        const std::array<int32_t, 4U> values{cfg.enable, cfg.thresholdS, cfg.beep, cfg.monitorMask};
        value = values[static_cast<size_t>(key) - static_cast<size_t>(settings::kNetLostEnable)];
    } else {
        // 返回生效值：P2 未显式设置时为喇叭回读值（alarm_protocol.md §4.5）。
        const auto cfg = speaker_status::effectiveParams(
            data.speakerParamsExplicit.load(std::memory_order_acquire), data.speakerParams.read(),
            data.speakerStatus.read());
        const std::array<int32_t, settings::kSpeakerFields> values{
            cfg.volume,    cfg.mute_s, cfg.delay_s, cfg.lost_volume,
            cfg.lost_tone, cfg.led,    cfg.vibrate};
        value = values[static_cast<size_t>(key) - static_cast<size_t>(settings::kSpkVolume)];
    }
    out = settings::keyAt(key)->type == settings::KeyKind::kBool
              ? Value{.kind = ValueKind::kBool, .boolVal = value != 0}
              : Value{.number = value};
    return true;
}

/** @brief 读取 PN 或硬件版本文本。 @param data: 共享主题。 @param key: kFactoryPn 或 kFactoryHwRev。 @param[out] out: 文本，未写入时为空串。 @retval 总是 true。 */
bool getProductIdentity(const data::DataCenter &data, KeyId key, Value &out) noexcept
{
    if (key == settings::kFactoryHwRev) {
        setText(data.hwRev.read(), out);
        return true;
    }
    const auto pn = data.phonePn.read();
    std::array<char, core::kPhonePnBytes + 1U> text{};
    std::memcpy(text.data(), pn.data(), pn.size()); // 定长字段可能写满，末尾 NUL 由缓冲保证。
    setText(text, out);
    return true;
}

/** @brief 从已发布快照读取当前配置值。 @param ctx: 后端。 @param key: 键编号。 @param[out] out: 值。 @retval 是否提供该值。 */
bool getSetting(void *ctx, KeyId key, Value &out) noexcept
{
    const auto &data = context(ctx).data;
    if (key >= settings::kNetLostEnable && key <= settings::kSpkVibrate) {
        return getAlarmSetting(data, key, out);
    }
    if (key == settings::kFactoryPn || key == settings::kFactoryHwRev) {
        return getProductIdentity(data, key, out);
    }
    if (settings::cellularKey(key)) {
        if (!data.netConfig.read().available) {
            return false;
        }
        if (key >= KeyId::kMqttEnable && key < settings::kNtripTls) {
            return getMqttSetting(data, key, out);
        }
        return (key <= KeyId::kNetPass || key == KeyId::kNetAuth) ? getNetSetting(data, key, out)
                                                                  : getNtripSetting(data, key, out);
    }
    switch (key) {
    case KeyId::kGnssRate:
        // 配置定位频率最大为 20 Hz。
        out = {.number = static_cast<int32_t>(currentRate(data))};
        return true;
    case KeyId::kGnssGgaGateEnabled:
#if RTK_GNSS_ENABLED
        out = {.kind = ValueKind::kBool, .boolVal = data.ggaGateStatus.read().enabled};
#else
        out = {.kind = ValueKind::kBool};
#endif
        return true;
    case KeyId::kGnssGgaGateMinSats:
#if RTK_GNSS_ENABLED
        out = {.number = data.ggaGateStatus.read().minSats};
#else
        out = {};
#endif
        return true;
    case KeyId::kBtPairNext:
        out = {.kind = ValueKind::kBool, .boolVal = data.storeStatus.read().btPairNext};
        return true;
    case KeyId::kFactorySn:
        setText(data.settingsSn.read(), out);
        return true;
    case KeyId::kGnssPpp:
    case KeyId::kGnssSatTrack:
    case KeyId::kPhoneHeight:
    case KeyId::kPhoneSnPn:
        return getExtendedSetting(data, key, out);
    case KeyId::kGnssConstGps:
    case KeyId::kGnssConstBds:
    case KeyId::kGnssConstGlo:
    case KeyId::kGnssConstGal:
        return getConstSetting(data, key, out);
    default:
        break;
    }

    return getExtendedSetting(data, key, out);
}

/** @brief 校验秒周期并向 kIo 投递稳定 ID 补丁。 @param ctx: 后端。 @param name: 目录名称。 @param value: 秒或 default。 @param caller: 身份。 @param[out] out: 完成凭据。 @retval 提交结果。 */
settings::Error setGnssOutput(void *ctx, std::string_view name, std::string_view value,
                              Caller caller, settings::Ticket &out) noexcept
{
#if RTK_GNSS_ENABLED
    if (caller != Caller::kWeb && caller != Caller::kConsole && caller != Caller::kInternal) {
        return settings::Error::kLocked;
    }
    const auto st = context(ctx).data.gnssStatus.read();
    const auto *desc = data::findOutputName(data::outputCatalog(st.model), name);
    if (desc == nullptr) {
        return st.model == gnss::Model::kUnknown ? settings::Error::kUnsupported
                                                 : settings::Error::kUnknownKey;
    }
    uint32_t period = 0U;
    if (!data::parseOutputPeriod(value, period) ||
        (period != data::kUseOutputDefault &&
         !data::allowsOutputPeriod(*desc, st.model, st.navRateHz, period))) {
        return settings::Error::kBadValue;
    }
    fw::Command cmd{.verb = static_cast<uint8_t>(GnssSubVerb::kPatchOutput),
                    .argLen = kOutputPatchBytes};
    cmd.args[0] = static_cast<uint8_t>(desc->id); // 取低字节。
    cmd.args[1] = static_cast<uint8_t>(desc->id >> 8U);
    for (size_t i = 2U; i < kOutputPatchBytes; ++i) {
        cmd.args[i] = static_cast<uint8_t>(period >> (8U * (i - 2U))); // 取当前字节。
    }
    return settings::fromResult(postSettingCommand(ctx, Owner::kGnss, cmd, caller, out));
#else
    static_cast<void>(ctx);
    static_cast<void>(name);
    static_cast<void>(value);
    static_cast<void>(caller);
    static_cast<void>(out);
    return settings::Error::kUnsupported;
#endif
}

/** @brief 读取当前目录项的配置周期（秒）。 @param ctx: 后端。 @param name: 目录名称。 @param[out] out: 当前值。 @retval 能否读取。 */
bool getGnssOutput(void *ctx, std::string_view name, Value &out) noexcept
{
#if RTK_GNSS_ENABLED
    const auto &data = context(ctx).data;
    const auto st = data.gnssStatus.read();
    const auto *desc = data::findOutputName(data::outputCatalog(st.model), name);
    if (desc == nullptr) {
        return false;
    }
    const auto cfg = data.gnssOutCfg.read();
    const uint32_t period =
        cfg.period(desc->id).value_or(data::defaultOutputPeriod(*desc, st.model, st.navRateHz));
    // 毫秒周期同步写入 number（供 cfg.get 枚举整数路径），text 保持秒文本（供 CLI/Web）。
    out = {.kind = ValueKind::kString, .number = static_cast<int32_t>(period)};
    const auto seconds = data::formatOutputPeriod(period, out.text);
    out.textLen = static_cast<uint8_t>(seconds.size()); // 文本最多 7 字节。
    return !seconds.empty();
#else
    static_cast<void>(ctx);
    static_cast<void>(name);
    static_cast<void>(out);
    return false;
#endif
}

/** @brief 返回按型号过滤后的设置域。 @param ctx: 后端。 @param name: 目录名称。 @param[out] out: 取值域，内部以毫秒表示。 @retval 是否找到键。 */
bool domainGnssOutput(void *ctx, std::string_view name, settings::Domain &out) noexcept
{
    out = {};
#if RTK_GNSS_ENABLED
    const auto st = context(ctx).data.gnssStatus.read();
    const auto *desc = data::findOutputName(data::outputCatalog(st.model), name);
    if (desc == nullptr) {
        return false;
    }
    const auto options = data::outputPeriodOptions(*desc, st.model, st.navRateHz);
    static_assert(options.values.size() <= settings::kMaxDomainValues);
    std::ranges::copy(options.view(), out.enumValues.begin());
    out.enumCount = options.count;
    out.supported = true;
    return true;
#else
    static_cast<void>(ctx);
    static_cast<void>(name);
    return false;
#endif
}

/** @brief 读取 GNSS 能力快照。 @param ctx: 后端。 @retval 当前能力集合。 */
settings::GnssCaps readCaps(void *ctx) noexcept
{
    return context(ctx).data.gnssCaps.read();
}

/** @brief 查询 GNSS 模块是否可用。 @param ctx: 后端。 @retval GNSS UART 已启动。 */
bool gnssEnabled(void *ctx) noexcept
{
#if RTK_GNSS_ENABLED
    return context(ctx).data.gnssCaps.read().enabled;
#else
    static_cast<void>(ctx);
    return false;
#endif
}

} // namespace

fw::Result postSettingCommand(void *ctx, Owner owner, const fw::Command &cmd, Caller caller,
                              settings::Ticket &out) noexcept
{
    const power::SettingAdmission admission;
    if (!admission.admitted()) {
        return fw::Result::kBusy;
    }
    auto *executor = executorFor(context(ctx), owner);
    if (executor == nullptr) {
        return fw::Result::kNotSupported;
    }
    auto queued = cmd;
    // Executor 不向归属模块暴露 caller。只用载荷外的空闲字节，保留完整 32 B 手机记录。
    if (queued.argLen < queued.args.size()) {
        queued.args.back() = static_cast<uint8_t>(caller); // Caller 底层为 uint8_t。
    }
    queued.target = id(owner == Owner::kGnss ? ModuleKind::kGnss : ModuleKind::kStorage);
    rtos::Ticket ticket{};
    // 上面的静态断言保证调用方枚举的对应关系。
    const auto result = executor->post(queued, static_cast<rtos::Caller>(caller), ticket);
    if (fw::isOk(result)) {
        out = {ticket.seq, ticket.slot, owner};
    }
    return result;
}

namespace {

/** @brief 填充已由注册表校验的事务字段。 @param field: 规范文本。 @param[out] patch: 事务。 */
void stageField(const settings::FieldWrite &field, NtripPatch &patch) noexcept
{
    if (field.id == settings::kNtripRev2) {
        patch.mask |= kNtripRev2Patch;
        patch.value.rev2 = field.value == "1" || field.value == "true";
        return;
    }
    if (field.id == settings::kNtripTls) {
        patch.mask |= kNtripTlsPatch;
        patch.value.tls = field.value == "1" || field.value == "true";
        return;
    }
    const unsigned index =
        static_cast<unsigned>(field.id) - static_cast<unsigned>(KeyId::kNtripEnable);
    patch.mask |= static_cast<uint16_t>(1U << index); // 注册表保证索引 0..7。
    const auto text = field.value;
    auto &v = patch.value;
    switch (field.id) {
    case KeyId::kNtripEnable:
        v.enable = text == "1" || text == "true";
        break;
    case KeyId::kNtripHost:
        std::copy(text.begin(), text.end(), v.host.begin());
        break;
    case KeyId::kNtripMount:
        std::copy(text.begin(), text.end(), v.mount.begin());
        break;
    case KeyId::kNtripUser:
        std::copy(text.begin(), text.end(), v.user.begin());
        break;
    case KeyId::kNtripPass:
        std::copy(text.begin(), text.end(), v.pass.begin());
        break;
    case KeyId::kNtripPort:
        static_cast<void>(std::from_chars(text.begin(), text.end(), v.port));
        break;
    case KeyId::kNtripGga:
        static_cast<void>(std::from_chars(text.begin(), text.end(), v.ggaIntervalS));
        break;
    case KeyId::kRtcmSource:
        v.source = text == "ntrip"   ? cellular::RtcmSourceMode::kNtrip
                   : text == "phone" ? cellular::RtcmSourceMode::kPhone
                                     : cellular::RtcmSourceMode::kAuto;
        break;
    default:
        break;
    }
}

/** @brief 暂存已校验的 APN 字段。 @param data: 配置槽。 @param token: 凭据。 @param fields: 本次写入字段。 */
void stageApn(data::DataCenter &data, uint32_t token,
              std::span<const settings::FieldWrite> fields) noexcept
{
    ApnPatch patch{.token = token};
    for (const auto &field : fields) {
        if (field.id == KeyId::kNetEnable) {
            patch.hasEnable = true;
            patch.enable = field.value == "1";
            continue;
        }
        if (field.id == KeyId::kNetAuth) {
            // 通过取值域校验后仅可能为 0..3（含表示零的 -0）。
            patch.value.auth = static_cast<uint8_t>(field.value.back() - '0');
            patch.mask |= 8U;
            continue;
        }
        const size_t index = static_cast<size_t>(field.id) - static_cast<size_t>(KeyId::kNetApn);
        // Service 已校验 APN 字段的编号和长度。
        const std::array targets{&patch.value.apn, &patch.value.user, &patch.value.pass};
        std::copy(field.value.begin(), field.value.end(), targets[index]->begin());
        patch.mask |= static_cast<uint8_t>(1U << index);
    }
    data.apnPatch.write(patch);
}

/** @brief 写入 MQTT 配置事务暂存。 @param data: 配置槽。 @param token: 事务令牌。 @param fields: 已校验字段。 */
void stageMqtt(data::DataCenter &data, uint32_t token,
               std::span<const settings::FieldWrite> fields) noexcept
{
    static_assert(mqtt::kIdentityBytes == settings::kMqttIdentityMaxBytes + 1U);
    static_assert(kMqttClientIdPatch == 1U << (static_cast<unsigned>(settings::kMqttClientId) -
                                               static_cast<unsigned>(KeyId::kMqttEnable)));
    static_assert(kMqttUserPatch == 1U << (static_cast<unsigned>(settings::kMqttUser) -
                                           static_cast<unsigned>(KeyId::kMqttEnable)));
    MqttPatch patch{.token = token};
    auto &cfg = patch.value;
    for (const auto &field : fields) {
        const auto text = field.value;
        const auto index =
            static_cast<unsigned>(field.id) - static_cast<unsigned>(KeyId::kMqttEnable);
        patch.mask |= static_cast<uint16_t>(1U << index); // 组写校验已限制键编号。
        if (field.id == settings::kMqttClientId || field.id == settings::kMqttUser) {
            auto &identity = field.id == settings::kMqttClientId ? cfg.clientId : cfg.user;
            std::copy(text.begin(), text.end(), identity.begin());
            identity[text.size()] = '\0';
            continue;
        }
        switch (field.id) {
        case KeyId::kMqttEnable:
            cfg.enable = text == "1" || text == "true";
            break;
        case KeyId::kMqttHost:
            std::copy(text.begin(), text.end(), cfg.host.begin());
            cfg.host[text.size()] = '\0';
            break;
        case KeyId::kMqttPort:
            static_cast<void>(std::from_chars(text.begin(), text.end(), cfg.port));
            break;
        case KeyId::kMqttTls:
            cfg.tls = text == "1" || text == "true";
            break;
        case KeyId::kMqttPass:
            std::copy(text.begin(), text.end(), cfg.pass.begin());
            cfg.pass[text.size()] = '\0';
            break;
        case KeyId::kMqttInterval:
            static_cast<void>(std::from_chars(text.begin(), text.end(), cfg.interval));
            break;
        default:
            break;
        }
    }
    data.mqttPatch.write(patch);
}

/** @brief 检查组写字段是否被暂存事务阻塞。 @param fields: 待提交字段。 @retval true 需回 BUSY。 */
[[nodiscard]] bool hasBusyBearerField(std::span<const settings::FieldWrite> fields) noexcept
{
    if (!mqtt::staged::anyBusy()) {
        return false;
    }
    return std::any_of(fields.begin(), fields.end(), [](const settings::FieldWrite &field) {
        return settings::cfgMeta(field.id).group == settings::CfgGroup::kBearer;
    });
}

/** @brief 提交 GNSS 配置组命令。 @param ctx: 后端。 @param fields: 已校验字段。 @param caller: 调用方。 @param[out] out: 凭据。 @retval 底层提交结果。 */
fw::Result postGnssGroup(void *ctx, std::span<const settings::FieldWrite> fields, Caller caller,
                         settings::Ticket &out) noexcept
{
    // GnssSubVerb 底层为 uint8_t，保留完整命令字。
    fw::Command cmd{.verb = static_cast<uint8_t>(GnssSubVerb::kApplyCfgGroup),
                    .argLen = kApplyCfgGroupArgBytes};
    for (const auto &field : fields) {
        unsigned value = 0U;
        const auto [end, ec] = std::from_chars(field.value.begin(), field.value.end(), value);
        if (ec != std::errc{} || end != field.value.end() || value > UINT8_MAX) {
            return fw::Result::kInvalidArg;
        }
        // 已限制到 0..255，窄化安全。
        const auto byte = static_cast<uint8_t>(value);
        if (field.id == settings::KeyId::kGnssRate) {
            cmd.args[1] = byte;
            cmd.args[0] |= 1U;
        } else if (field.id == settings::KeyId::kGnssGgaGateMinSats) {
            cmd.args[2] = byte;
            cmd.args[0] |= 2U;
        } else {
            return fw::Result::kInvalidArg;
        }
    }
    uint32_t expectedRev = 0U;
    if (context(ctx).storage.cfgExpectedRev(caller, expectedRev)) {
        cmd.argLen = kApplyCfgGroupIfRevArgBytes;
        std::memcpy(&cmd.args[kApplyCfgGroupArgBytes], &expectedRev, sizeof(expectedRev));
    }
    return postSettingCommand(ctx, Owner::kGnss, cmd, caller, out);
}

/** @brief 暂存组写并经设置总线提交一条命令。 @param ctx: 后端。 @param fields: 已校验字段。 @param caller: 调用方。 @param[out] out: 凭据。 @retval 底层提交结果。 */
fw::Result postNetGroup(void *ctx, std::span<const settings::FieldWrite> fields, Caller caller,
                        settings::Ticket &out) noexcept
{
    auto &data = context(ctx).data;
    const auto key = fields.front().id;
    if (hasBusyBearerField(fields)) {
        return fw::Result::kBusy;
    }
    if (settings::cfgMeta(key).group == settings::CfgGroup::kGnss) {
        return postGnssGroup(ctx, fields, caller, out);
    }
    uint32_t token = data.ntripNextToken.fetch_add(1U);
    if (token == 0U) {
        token = data.ntripNextToken.fetch_add(1U);
    }
    uint32_t vacant = 0U;
    if (!data.ntripToken.compare_exchange_strong(vacant, token)) {
        return fw::Result::kBusy;
    }
    const bool apn = (key >= KeyId::kNetEnable && key <= KeyId::kNetPass) || key == KeyId::kNetAuth;
    auto operation = StorageVerb::kSetNtripGroup;
    if (apn) {
        operation = StorageVerb::kSetApnGroup;
        stageApn(data, token, fields);
    } else if (key >= KeyId::kMqttEnable && key < settings::kNtripTls) {
        operation = StorageVerb::kSetMqttGroup;
        stageMqtt(data, token, fields);
    } else {
        // 仅 NTRIP 分支需要此副本，避免它与 APN、MQTT 暂存及命令投递同时占栈。
        NtripPatch patch{.token = token};
        for (const auto &field : fields) {
            stageField(field, patch);
        }
        data.ntripPatch.write(patch);
    }
    fw::Command cmd{.verb = verb(operation), .argLen = sizeof(token)};
    std::memcpy(cmd.args.data(), &token, sizeof(token));
    const auto status = postSettingCommand(ctx, Owner::kNet, cmd, caller, out);
    if (fw::isOk(status)) {
        out.payloadToken = token;
    } else {
        data.ntripToken.store(0U);
    }
    return status;
}

/** @brief 查询板型是否有 4G。 @param ctx: 后端。 @retval 4G 能力。 */
bool hasCellular(void *ctx) noexcept
{
    return context(ctx).data.netConfig.read().available;
}

} // namespace

void bindSettings(AppContext &ctx) noexcept
{
    ctx.settings.bindBackend({.ctx = &ctx,
                              .post = &postSettingCommand,
                              .poll = &pollSetting,
                              .cancel = &cancelSetting,
                              .get = &getSetting,
                              .gnssCaps = &readCaps,
                              .gnssEnabled = &gnssEnabled,
                              .postNetGroup = &postNetGroup,
                              .hasCellular = &hasCellular,
                              .setGnssOutput = &setGnssOutput,
                              .getGnssOutput = &getGnssOutput,
                              .domainGnssOutput = &domainGnssOutput});
}

} // namespace app
