// 链路单一所有者；RX 调度保持 512 B 默认读缓冲、字节/20 ms 预算、每轮一个产品帧，RTCM 直推管道。
// 启动期由组合根初始化一次；poll 与命令只在 kLink 执行器任务；蓝牙 API 可阻塞，非 ISR 安全。
#include "board/PowerLogic.hpp"
#include "modules/bt_link/SpeakerV2.hpp"
#include "def/SpeakerStatus.hpp"
#include "modules/bt_link/BtLinkModule.hpp"
#include "modules/bt_link/BtLinkModulePrivate.hpp"
#include "ConfigServiceRoutes.hpp"
#include "modules/bt_link/NavGsv.hpp"
#include "NavGsvReply.hpp"
#include "SppServerReply.h"
#include "SppServerStorage.h"
#include "AppContext.hpp"
#include "app/ConsoleProfile.hpp"
#include "app/HardwareStatus.hpp"
#include "board/BoardProfile.hpp"
#include "app/PowerRequests.hpp"
#include "modules/ca/CaPhone.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cinttypes>
#include <cstring>
#include <limits>
#include <utility>
#include "fw/Atomic.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "core/LinkService.hpp"
#include "esp_system.h"
#include "SppServerPairing.h"
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#include "SppServerPeaks.h"
#endif
#include "proto/Frame.hpp"
#include "proto/Bytes.hpp"
#include "rtos/EspStatus.hpp"
#include "settings/MqttKeys.hpp"

// 回复信用按整帧预留；协议帧长一旦超过预留量，commit 会拒绝并永久占住该会话的预留，
// 使会话再也不能恢复。在此处绑定两者，避免只改一侧。
static_assert(proto::kShortFrame <= SPP_SERVER_REPLY_RESERVE,
              "reply reserve must cover a full protocol frame");
static_assert(fw::kAtomicUsable<TaskHandle_t>, "wake_task_ must be lock-free");
static_assert(core::kSatCapGps == settings::const_bit::kGps &&
                  core::kSatCapBds == settings::const_bit::kBds &&
                  core::kSatCapGlo == settings::const_bit::kGlo &&
                  core::kSatCapGal == settings::const_bit::kGal &&
                  core::kSatCapSbas == settings::const_bit::kSbas,
              "PhoneCompatService constellation cap bits must match settings::const_bit");

namespace app {
namespace {

constexpr uint32_t kPhoneResetDelayMs = 250U; // >= 200 ms，确保 0x1E 应答发出后再执行复位
constexpr uint32_t kPhoneResetPollMs = 50U;
constexpr size_t kSatTrackTextBuf = 24U;
constexpr uint8_t kHexNibbleMask = 0x0FU;
constexpr unsigned kHexHighShift = 4U;
constexpr size_t kJsonHostBytes = 32U;
constexpr size_t kJsonPortOffset = 32U;
constexpr size_t kJsonLegacyTailOffset = 36U;
constexpr size_t kJsonLegacyTailBytes = core::kPhoneJsonServerBytes - kJsonLegacyTailOffset;
constexpr size_t kJsonTlsEnableOffset = core::kPhoneJsonServerBytes + 1U;
constexpr size_t kJsonCaFlagsOffset = core::kPhoneJsonServerBytes + 3U;
constexpr size_t kJsonActionOffset = core::kPhoneJsonServerBytes + 9U;
static_assert(kJsonActionOffset + 1U == core::kPhoneJsonServerV1Bytes,
              "0x32 v1 动作偏移须位于 52 B 载荷末尾");

constexpr size_t kThingsboardClientIdOffset = 2U;
constexpr size_t kThingsboardUserOffset = 18U;
static_assert(mqtt::kIdentityBytes >= core::kPhoneSnBytes);
constexpr size_t kThingsboardPassOffset = 34U;
constexpr size_t kThingsboardPassBytes = 16U;
constexpr size_t kThingsboardHostOffset = 50U;
constexpr size_t kThingsboardHostBytes = 32U;
constexpr size_t kThingsboardPortOffset = 82U;
constexpr size_t kThingsboardCaFlagsOffset = core::kPhoneThingsboardBytes + 1U;
constexpr size_t kThingsboardTlsOffset = core::kPhoneThingsboardV2Bytes;
constexpr size_t kThingsboardIntervalOffset = kThingsboardTlsOffset + 1U;
constexpr size_t kThingsboardDecimalBufBytes = 5U; // 65535 / 3600 最多占 5 个十进制位。
constexpr size_t kThingsboardMaxFields = 8U;
constexpr uint8_t kThingsboardTlsKeep = 0xFFU;
constexpr uint16_t kThingsboardIntervalKeep = 0U;
constexpr uint16_t kThingsboardIntervalMax = 3600U;

/** @brief 读取 httpStatus 槽当前版本号。 @param data: 数据中心。 @retval 版本号。 @note 仅 kLink。 */
[[nodiscard]] uint32_t httpStatusVersion(const data::DataCenter &data) noexcept
{
    uint32_t version = 0U;
    static_cast<void>(data.httpStatus.read(version));
    return version;
}

/** @brief 校验 0x32 服务器主机文本（可见 ASCII，禁止首尾及中间空白、引号、反斜杠与分号）。
 * @param text: 待校验文本。
 * @retval true 合法主机文本。
 * @note 纯函数，线程/ISR 安全。 */
[[nodiscard]] bool validJsonHost(std::string_view text) noexcept
{
    return !text.empty() && std::ranges::all_of(text, [](char ch) {
        return ch >= '!' && ch <= '~' && ch != '"' && ch != '\\' && ch != ';';
    });
}

/** @brief 把 HttpProbe 拒绝原因映射为 0x32 v1 conn_error。
 * @param detail: kNet 返回的 http::Probe 错误码。
 * @retval 0x32 conn_error 码。
 * @note 纯函数，线程/ISR 安全。 */
[[nodiscard]] uint8_t mapHttpStartError(int32_t detail) noexcept
{
    if (detail == http::kBadUrl) {
        return http::kPhoneErrBadConfig;
    }
    if (detail == http::kNoCa || detail == http::kCaExpired) {
        return http::kPhoneErrNoCa;
    }
    if (detail == http::kNotReady || detail == http::kLinkLost) {
        return http::kPhoneErrNet;
    }
    if (detail == http::kBusy || detail == http::kAborted) {
        return http::kPhoneErrBusyOrAborted;
    }
    return http::kPhoneErrOther;
}

/**
 * @brief 解析 0x33 v3 尾部的 TLS 开关与上报间隔并追加到组写列表。
 * @param raw: 完整 v3 设置负载。
 * @param[out] interval: 十进制间隔文本缓冲（调用方保活至组写完成）。
 * @param[out] fields: 目标组写字段数组。
 * @param[in,out] count: 已填充字段数。
 * @retval 字段均合法时返回 true。
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool appendThingsboardV3(
    std::span<const uint8_t> raw, std::array<char, kThingsboardDecimalBufBytes> &interval,
    std::array<settings::FieldWrite, kThingsboardMaxFields> &fields, size_t &count) noexcept
{
    const uint8_t tls = raw[kThingsboardTlsOffset];
    proto::ByteReader tail{raw.subspan(kThingsboardIntervalOffset)};
    const uint16_t seconds = tail.u16();
    if ((tls > 1U && tls != kThingsboardTlsKeep) || seconds > kThingsboardIntervalMax) {
        return false;
    }
    if (tls != kThingsboardTlsKeep) {
        fields[count++] = {settings::KeyId::kMqttTls, tls != 0U ? "1" : "0"};
    }
    if (seconds != kThingsboardIntervalKeep) {
        const auto last = std::to_chars(interval.begin(), interval.end(), seconds);
        fields[count++] = {settings::KeyId::kMqttInterval, {interval.data(), last.ptr}};
    }
    return true;
}

/**
 * @brief 从板级配置、GNSS 探测快照与系统身份填充手机设备信息
 * @param context: 含启动时识别的板型及 GNSS 状态
 * @param sn: 当前系统序列号
 * @param[out] info: 写入产品、硬件、固件、序列号及模块型号
 * @retval true 板型有电台，可登记配置处理器。
 * @retval false 板型无电台，配置请求返回不支持。
 * @note 仅启动任务调用，不阻塞，非 ISR。
 */
[[nodiscard]] bool setDeviceIdentity(const AppContext &context, std::string_view sn,
                                     core::DeviceInfo &info) noexcept
{
    const auto *profile = context.boardProfile;
    info.product.assign(board::productName(profile));
    const char *hardwareVersion = (profile != nullptr && profile->hardwareVersion != nullptr)
                                      ? profile->hardwareVersion
                                      : board::Profile{}.hardwareVersion;
    const auto storedHw = context.data.hwRev.read(); // 首次配置写入的版本优先于产品默认值。
    info.hwVer.assign(storedHw[0] != '\0' ? storedHw.data() : hardwareVersion);
    info.sn.assign(sn);
    info.fwVer.assign(appVersion());
    const bool hasRadio =
        (profile != nullptr) && board::hasFeature(*profile, board::Feature::kRadio);
    if (hasRadio) {
        info.radioType.assign(profile->radioModel);
    } else {
        info.radioType.assign("NONE");
        info.radioFw.assign({});
    }
    info.board.assign({});
#if RTK_GNSS_ENABLED
    const auto model = context.data.gnssStatus.read().model;
    if (model != ::gnss::Model::kUnknown) {
        info.board.assign(::gnss::modelName(model));
    }
#endif
    return hasRadio;
}

/** @brief 解析单个十六进制字符。 @param ch: ASCII 字符。 @param[out] out: 0..15。 @retval true 合法。 */
bool parseHexNibble(char ch, uint8_t &out) noexcept
{
    constexpr uint8_t kHexAlphaBase = 10U;
    if ((ch >= '0') && (ch <= '9')) {
        out = static_cast<uint8_t>(ch - '0');
        return true;
    }
    if ((ch >= 'A') && (ch <= 'F')) {
        out = static_cast<uint8_t>(kHexAlphaBase + (ch - 'A'));
        return true;
    }
    if ((ch >= 'a') && (ch <= 'f')) {
        out = static_cast<uint8_t>(kHexAlphaBase + (ch - 'a'));
        return true;
    }
    return false;
}

/** @brief 将定长字节编码为大写十六进制文本。 @param bytes: 输入字节。 @param[out] out: 输出缓冲。 @retval 编码视图。 */
std::string_view encodeHexUpper(std::span<const uint8_t> bytes, std::span<char> out) noexcept
{
    constexpr std::string_view kHex = "0123456789ABCDEF";
    if (bytes.size() * 2U > out.size()) {
        return {};
    }
    size_t pos = 0U;
    for (const uint8_t byte : bytes) {
        out[pos++] = kHex[static_cast<size_t>((byte >> kHexHighShift) & kHexNibbleMask)];
        out[pos++] = kHex[static_cast<size_t>(byte & kHexNibbleMask)];
    }
    return std::string_view{out.data(), pos};
}

/** @brief 将定长十六进制文本解码到字节缓冲。 @param text: 十六进制串。 @param[out] out: 输出字节。 @retval true 长度匹配且字符合法。 */
bool decodeHexFixed(std::string_view text, std::span<uint8_t> out) noexcept
{
    if (text.size() != out.size() * 2U) {
        return false;
    }
    for (size_t i = 0U; i < out.size(); ++i) {
        uint8_t hi = 0U;
        uint8_t lo = 0U;
        if (!parseHexNibble(text[i * 2U], hi) || !parseHexNibble(text[(i * 2U) + 1U], lo)) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << kHexHighShift) | lo);
    }
    return true;
}

/** @brief 解析逗号分隔的 6 项卫星跟踪配置文本。 @param text: "<cutoff>,<gps>,<glo>,<bds>,<gal>,<sbas>"。 @param[out] out: 配置结果。 @retval true 解析成功。 */
bool parseSatTrackText(std::string_view text, core::SatTrackConfig &out) noexcept
{
    constexpr size_t kFieldCount = 6U;
    constexpr uint32_t kDecimalBase = 10U;
    std::array<uint8_t, kFieldCount> fields{};
    std::string_view rest = text;
    for (size_t idx = 0U; idx < kFieldCount; ++idx) {
        const size_t sep = rest.find(',');
        const bool isLast = (idx + 1U) == kFieldCount;
        if (isLast != (sep == std::string_view::npos)) {
            return false;
        }
        const std::string_view part = isLast ? rest : rest.substr(0U, sep);
        if (part.empty()) {
            return false;
        }
        uint32_t val = 0U;
        for (const char ch : part) {
            if ((ch < '0') || (ch > '9')) {
                return false;
            }
            val = (val * kDecimalBase) + static_cast<uint32_t>(ch - '0');
            if (val > UINT8_MAX) {
                return false;
            }
        }
        // 已检查 val <= UINT8_MAX，缩窄到 uint8_t 无损。
        fields[idx] = static_cast<uint8_t>(val);
        if (!isLast) {
            rest.remove_prefix(sep + 1U);
        }
    }
    const auto decoded = core::decodeSatTrackConfig(fields);
    if (!decoded.has_value()) {
        return false;
    }
    out = *decoded;
    return true;
}

/** @brief 轮询一条 settings::Service 异步凭据。 @param settings: 设置服务。 @param[in,out] ticket: 凭据（完成时清零）。 @retval 空表示进行中，布尔表示最终成败。 */
std::optional<bool> pollTicket(const settings::Service &settings, settings::Ticket &ticket) noexcept
{
    if (ticket.seq == 0U) {
        return false;
    }
    fw::CommandResult res{};
    const auto state = settings.poll(ticket, res);
    if (state == settings::PollState::kPending) {
        return std::nullopt;
    }
    ticket = {};
    return (state == settings::PollState::kDone) && fw::isOk(res.status);
}

/** @brief 取消一条在途 settings::Service 异步凭据。 @param settings: 设置服务。 @param[in,out] ticket: 凭据。 */
void cancelTicket(const settings::Service &settings, settings::Ticket &ticket) noexcept
{
    if (ticket.seq != 0U) {
        settings.cancel(ticket);
        ticket = {};
    }
}

#if RTK_GNSS_ENABLED || (defined(ESP_PLATFORM) && RTK_FENCE_ENABLED)
constexpr size_t kMinimumReplyCapacityPercent = 125U;
constexpr size_t kPercentScale = 100U;
static_assert(SPP_SERVER_BOOT_REPLY_CAPACITY * kPercentScale >=
                  proto::kMaxFrame * kMinimumReplyCapacityPercent,
              "启动应答环须为 0x0A 最大线路帧保留至少 25% 余量");
#if RTK_GNSS_ENABLED
static_assert(proto::kMaxFrame >= data::BaseRtcmRing::kMaxFrameBytes);
#endif

static_assert(cellular::kNtripMountReplyPrefix +
                  (cellular::kNtripMountCount * cellular::kNtripMountBytes) <=
              proto::kMaxPayload);

/**
 * @brief 预留 Nav 长应答的 SPP credit。
 * @param handle: SPP 会话句柄。
 * @param[out] credit: 成功时填入复用的 SPP 凭证。
 * @retval 预留结果，无空间时由 LinkService 保留原请求。
 * @note 仅链路任务调用，非 ISR。
 */
fw::Status reserveNavGsv(core::SessionHandle handle, core::ReplyCredit &credit) noexcept
{
    spp_server_tx_token_t token{};
    const auto status =
        rtos::fromEspErr(spp_server_reply_reserve_bytes(handle, proto::kMaxFrame, &token));
    if (fw::isOk(status)) {
        credit = {token.generation, token.serial, token.capacity, token.slot, token.channel};
    }
    return status;
}
#endif

} // namespace

#if RTK_GNSS_ENABLED
size_t BtLinkModule::onReadLatestGsv(const void *ctx, std::span<uint8_t> dst) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return 0U;
    }
    const auto table = self->context_->data.gnssSats.read();
    // 零值是启动或恢复出厂时的槽内容。空历元带已发布的时间戳。
    return (table.updateMs == 0U && table.count == 0U) ? 0U : encodeNavGsv(table, dst);
}
#endif

/** @brief 判断手机应报告的 SIM 状态。 @param cfg: 已保存配置。 @param snap: 链路快照。 @retval SIM 就绪。 */
bool phoneSimReady(const NetConfigView &cfg, const cellular::LinkSnapshot &snap) noexcept
{
    return cfg.available && (cfg.enable || snap.phase == cellular::Phase::kStandby) &&
           snap.sim == cellular::SimStatus::kReady;
}

/** @brief 查询手机 0x09 状态。 @param ctx: 蓝牙模块。 @param mode: 快照、请求检测或等待。 @retval 96 B 负载，等待首次检测时为空。 @note 仅 kLink。 */
std::optional<core::PhoneGsmInfo> BtLinkModule::onReadGsm(const void *ctx,
                                                          core::GsmReadMode mode) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    auto &context = *self->context_;
    const auto &data = context.data;
    const auto cfg = data.netConfig.read();
    const auto snap = data.netStatus.read();
    core::PhoneGsmInfo out{};
    constexpr uint8_t kMaxCsq = 31U;
    constexpr size_t kPdpOffset = 3U;
    if (self->navProbeGated(cfg)) {
#if RTK_CELLULAR_ENABLED
        if (mode == core::GsmReadMode::kProbe) {
            context.net.requestNavProbe();
        }
#endif
        if (mode != core::GsmReadMode::kSnapshot && !snap.standbySampled) {
            return std::nullopt;
        }
    }
    if (cfg.available && (cfg.enable || snap.phase == cellular::Phase::kStandby)) {
        out[1U] = snap.csq <= kMaxCsq ? snap.csq : 0U;
        out[2U] = phoneSimReady(cfg, snap) ? 1U : 0U;
        out[kPdpOffset] = cfg.enable && snap.pdpUp ? 1U : 0U;
    }
    const auto bytes = std::span{out};
    std::memcpy(bytes.subspan(core::kPhoneGsmApnOffset).data(), cfg.apn.data(),
                std::min(cfg.apn.size(), core::kPhoneGsmApnBytes));
    std::memcpy(bytes.subspan(core::kPhoneGsmUserOffset).data(), cfg.user.data(),
                core::kPhoneGsmCredentialBytes);
    out[core::kPhoneGsmAuthOffset] = cfg.auth;
    out[core::kPhoneGsmEnableOffset] = cfg.enable ? 1U : 0U;
    return out;
}

/** @brief 读取定长字段中的文本。 @param raw: 字段字节。 @retval 截止到首个 NUL 的视图。 */
std::string_view phoneFieldText(std::span<const uint8_t> raw) noexcept
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 以 char 只读访问字节字段。
    const auto *text = reinterpret_cast<const char *>(raw.data());
    const auto len = static_cast<size_t>(std::ranges::find(raw, 0U) - raw.begin());
    return {text, len};
}

/** @brief 记录已确认偏移的 LTE 开关和鉴权字段。 @param raw: 4G SET 原始字节。 @note 仅 kLink。 */
void logGsmSet(std::span<const uint8_t> raw) noexcept
{
    if constexpr (kConsoleProfile == ConsoleProfile::kDev) {
        FW_LOGD(fw::TraceCat::kLink, "phone 0x09 SET auth=%u enable=%u",
                static_cast<unsigned>(raw[core::kPhoneGsmAuthOffset]),
                static_cast<unsigned>(raw[core::kPhoneGsmEnableOffset]));
    }
}

/** @brief 递交手机 APN 组写。 @param ctx: 蓝牙模块。 @param raw: 0x09 已检查长度的负载。 @param nav: Nav 帧来源。 @retval 已排队。 @note 仅 kLink。 */
bool BtLinkModule::onSetGsm(void *ctx, std::span<const uint8_t> raw, bool nav) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    logGsmSet(raw);
    const uint8_t enable = raw[core::kPhoneGsmEnableOffset];
    if (enable > 1U) {
        return false;
    }
    const settings::FieldWrite toggle{settings::KeyId::kNetEnable, enable != 0U ? "1" : "0"};
    if (enable == 0U) {
        if (self->context_->settings.setNetGroup(std::span{&toggle, 1U}, settings::Caller::kPhone,
                                                 self->gsm_ticket_) != settings::Error::kOk) {
            return false;
        }
        // Storage 与此回调共用 kLink，命令开始处理前即可标记同一份事务。
        self->context_->data.navDisableToken = nav ? self->gsm_ticket_.payloadToken : 0U;
        return true;
    }
    constexpr std::array<std::string_view, 4U> kAuthValues{"0", "1", "2", "3"};
    const uint8_t auth = raw[core::kPhoneGsmAuthOffset];
    if (auth >= kAuthValues.size()) {
        return false;
    }
    const auto pass = raw.subspan(core::kPhoneGsmPassOffset, core::kPhoneGsmCredentialBytes);
    using settings::KeyId;
    const std::array fields{
        toggle,
        settings::FieldWrite{KeyId::kNetAuth, kAuthValues[auth]},
        settings::FieldWrite{KeyId::kNetApn, phoneFieldText(raw.subspan(core::kPhoneGsmApnOffset,
                                                                        core::kPhoneGsmApnBytes))},
        settings::FieldWrite{
            KeyId::kNetUser,
            phoneFieldText(raw.subspan(core::kPhoneGsmUserOffset, core::kPhoneGsmCredentialBytes))},
        settings::FieldWrite{KeyId::kNetPass, phoneFieldText(pass)},
    };
    const bool keepPass = std::ranges::all_of(pass, [](uint8_t byte) { return byte == 0U; });
    return self->context_->settings.setNetGroup(
               std::span{fields}.first(fields.size() - (keepPass ? 1U : 0U)),
               settings::Caller::kPhone, self->gsm_ticket_) == settings::Error::kOk;
}

/** @brief 查询 0x09 事务结果。 @param ctx: 蓝牙模块。 @retval 结果，待完成时为空。 @note 仅 kLink。 */
std::optional<bool> BtLinkModule::onGsmResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    return pollTicket(self->context_->settings, self->gsm_ticket_);
}

/** @brief 撤销 0x09 等待。 @param ctx: 蓝牙模块。 @note 仅 kLink。 */
void BtLinkModule::onCancelGsm(void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    cancelTicket(self->context_->settings, self->gsm_ticket_);
}

core::PhoneNtripConfig BtLinkModule::onReadNtrip(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    core::PhoneNtripConfig out{};
    if (self != nullptr && self->context_ != nullptr) {
        const auto &data = self->context_->data;
        cellular::encodeNtripPhoneConfig(data.ntripConfig.read(),
                                         cellular::ntripPhoneStatus(data.ntripStatus.read().state),
                                         out);
    }
    return out;
}

namespace {

/** @brief RtcmSourceMode 转设置文本。 @param mode: 来源。 @retval "auto"/"phone"/"ntrip"。 */
const char *rtcmSourceText(cellular::RtcmSourceMode mode) noexcept
{
    switch (mode) {
    case cellular::RtcmSourceMode::kPhone:
        return "phone";
    case cellular::RtcmSourceMode::kNtrip:
        return "ntrip";
    case cellular::RtcmSourceMode::kAuto:
        break;
    }
    return "auto";
}

/**
 * @brief 在组写令牌持有期间补入本地专用设置，独立栈帧避免与 settings 投递路径叠加。
 * @param data: 事务暂存槽所属数据中心。
 * @param cfg: 已校验的目标配置。
 * @note 仅 kLink，与 Storage 命令同任务，提交后、执行前调用。
 */
[[gnu::noinline]] void stagePhoneNtripExt(data::DataCenter &data,
                                          const cellular::NtripConfig &cfg) noexcept
{
    auto patch = data.ntripPatch.read();
    patch.mask |= kNtripPhoneExtPatch;
    patch.value.tls = cfg.tls;
    patch.value.rev2 = cfg.rev2;
    patch.value.caCustom = cfg.caCustom;
    data.ntripPatch.write(patch);
}

} // namespace

/**
 * @brief 以手机身份提交 0x12 组写；v1 额外写 GGA/来源，并在令牌持有期补入 tls/rev2/ca_custom。
 * @param self: 蓝牙模块。
 * @param cfg: 已解码的目标配置。
 * @param ext: 是否为 v1 报文。
 * @retval true 已提交，结果经 onNtripResult 轮询。
 * @note 仅 kLink；与 Storage 命令同任务，补丁写入发生在命令执行前。
 */
bool BtLinkModule::submitNtrip(BtLinkModule &self, const cellular::NtripConfig &cfg,
                               bool ext) noexcept
{
    constexpr size_t kPortDigits = 5U;
    std::array<char, kPortDigits> port{};
    const auto portEnd = std::to_chars(port.begin(), port.end(), cfg.port);
    constexpr size_t kGgaDigits = 3U; // 0..60 最多两位，留一位余量。
    std::array<char, kGgaDigits> gga{};
    const auto ggaEnd = std::to_chars(gga.begin(), gga.end(), cfg.ggaIntervalS);
    using settings::KeyId;
    const std::array fields{settings::FieldWrite{KeyId::kNtripEnable, cfg.enable ? "1" : "0"},
                            settings::FieldWrite{KeyId::kNtripHost, cfg.host.data()},
                            settings::FieldWrite{KeyId::kNtripPort, {port.data(), portEnd.ptr}},
                            settings::FieldWrite{KeyId::kNtripMount, cfg.mount.data()},
                            settings::FieldWrite{KeyId::kNtripUser, cfg.user.data()},
                            settings::FieldWrite{KeyId::kNtripPass, cfg.pass.data()},
                            settings::FieldWrite{KeyId::kNtripGga, {gga.data(), ggaEnd.ptr}},
                            settings::FieldWrite{KeyId::kRtcmSource, rtcmSourceText(cfg.source)}};
    // 旧 112 B 报文只写 6 个基础字段，GGA/来源保持现值。
    const auto selected = ext ? std::span{fields} : std::span{fields}.first(6U);
    auto &context = *self.context_;
    const auto err =
        context.settings.setNetGroup(selected, settings::Caller::kPhone, self.ntrip_ticket_);
    if (err != settings::Error::kOk) {
        namespace ce = cellular::ntrip_conn_error;
        onRecordNtripError(&self, err == settings::Error::kBadValue ? ce::kBadConfig
                                  : err == settings::Error::kBusy   ? ce::kBusy
                                                                    : ce::kOther);
        return false;
    }
    if (ext) {
        stagePhoneNtripExt(context.data, cfg);
    }
    self.ntrip_rejected_while_pending_ = false;
    return true;
}

bool BtLinkModule::onSetNtrip(void *ctx, const core::PhoneNtripConfig &raw, uint32_t) noexcept
{
    return applyPhoneNtrip(ctx, raw, false);
}

/** @brief 0x12 v1 设置（124 B）。 @param ctx: 蓝牙模块。 @param raw: 报文。 @retval true 已提交。 @note 仅 kLink。 */
bool BtLinkModule::onSetNtripV1(void *ctx, std::span<const uint8_t> raw, uint32_t) noexcept
{
    return applyPhoneNtrip(ctx, raw, true);
}

/**
 * @brief 合并旧版或 v1 写入，按最终生效的 TLS 设置检查 CA。
 * @param ctx: 蓝牙模块。
 * @param raw: 已补齐基础字段的报文。
 * @param ext: 是否有 v1 扩展。
 * @retval true 已提交异步设置。
 * @note 仅 kLink，配置副本只在本次调用内有效。
 */
bool BtLinkModule::applyPhoneNtrip(void *ctx, std::span<const uint8_t> raw, bool ext) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if (self == nullptr || self->context_ == nullptr) {
        return false;
    }
    if (self->ntrip_ticket_.seq != 0U) {
        onRecordNtripError(ctx, cellular::ntrip_conn_error::kBusy);
        return false;
    }
    auto cfg = self->context_->data.ntripConfig.read();
    if (raw.size() != (ext ? cellular::kNtripPhoneV1Bytes : cellular::kNtripPhoneBytes) ||
        cellular::decodeNtripPhoneConfig(raw.first(cellular::kNtripPhoneBytes), cfg) !=
            cellular::NtripPhoneError::kOk ||
        (ext && cellular::decodeNtripPhoneExt(raw, cfg) != cellular::NtripPhoneError::kOk)) {
        onRecordNtripError(ctx, cellular::ntrip_conn_error::kBadConfig);
        return false;
    }
    // 关闭 NTRIP 时不拦截，避免 CA 过期后无法停用。
    if (cfg.enable && cfg.tls && cfg.caCustom &&
        !ca::usable(ca::slotCa(ca::Target::kNtrip).state)) {
        onRecordNtripError(ctx, cellular::ntrip_conn_error::kNoCa);
        return false;
    }
    return submitNtrip(*self, cfg, ext);
}

/**
 * @brief 记录 0x12 v1 设置错误，查询时覆盖 conn_error，直到下一次保存成功
 * @param ctx: 蓝牙模块
 * @param code: conn_error 编号（与 0x32 对齐）
 * @note 仅 kLink。
 */
void BtLinkModule::onRecordNtripError(void *ctx, uint8_t code) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if (self != nullptr) {
        self->ntrip_set_err_ = code;
        self->ntrip_rejected_while_pending_ = self->ntrip_ticket_.seq != 0U;
    }
}

/**
 * @brief 组 0x12 v1 查询应答：112 B 旧布局 + 12 B TLS/CA/连接状态扩展
 * @param ctx: 蓝牙模块
 * @retval 124 B 应答
 * @note 仅 kLink；未提交成功的 SET 错误码会覆盖 conn_error。
 */
core::PhoneNtripReply BtLinkModule::onReadNtripV1(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    core::PhoneNtripReply out{};
    if (self == nullptr || self->context_ == nullptr) {
        return out;
    }
    const auto &data = self->context_->data;
    uint32_t revision = 0U;
    const auto cfg = data.ntripConfig.read(revision);
    auto ntrip = data.ntripStatus.read();
    if (ntrip.configRev != revision) {
        // kNet 尚未应用新配置，不把旧会话标为新配置已建立。
        ntrip = {};
    }
    const auto netCfg = data.netConfig.read();
    const auto netSnap = data.netStatus.read();
    const bool netEnabled = netCfg.available && netCfg.enable;
    auto status = cellular::ntripPhoneLinkStatus({
        .state = ntrip.state,
        .error = ntrip.error,
        .casterCode = ntrip.casterCode,
        .tls = cfg.tls,
        .netEnabled = netEnabled,
        .netReady = netEnabled && netSnap.pdpUp,
        .wanted = cfg.enable && cfg.mount[0] != '\0',
    });
    if (self->ntrip_set_err_ != 0U) {
        status.connError = self->ntrip_set_err_;
        if (self->ntrip_set_err_ == cellular::ntrip_conn_error::kNoCa) {
            status.tlsState = cellular::ntrip_tls_state::kFailed;
        }
    }
    const auto all = std::span{out};
    cellular::encodeNtripPhoneConfig(cfg, cellular::ntripPhoneStatus(ntrip.state),
                                     all.first<cellular::kNtripPhoneBytes>());
    // ca::State 底层类型为 uint8_t，转换无损。
    const auto caState = static_cast<uint8_t>(ca::slotCa(ca::Target::kNtrip).state);
    cellular::encodeNtripPhoneExt(cfg, caState, status, all.last<cellular::kNtripPhoneExtBytes>());
    return out;
}

/** @brief 查询 0x12 事务结果。 @param ctx: 蓝牙模块。 @retval 结果，待完成时为空。 @note 仅 kLink。 */
std::optional<bool> BtLinkModule::onNtripResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    const auto saved = pollTicket(self->context_->settings, self->ntrip_ticket_);
    if (saved.has_value()) {
        // 先受理的事务保存成功，不能清掉随后一次 SET 的忙错误。
        if (!*saved) {
            self->ntrip_set_err_ = cellular::ntrip_conn_error::kOther;
        } else if (!self->ntrip_rejected_while_pending_) {
            self->ntrip_set_err_ = cellular::ntrip_conn_error::kNone;
        }
    }
    return saved;
}

void BtLinkModule::onCancelNtrip(void *ctx) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    cancelTicket(self->context_->settings, self->ntrip_ticket_);
}

/** @brief 触发或加入当前拉表。 @param ctx: 蓝牙模块。 @param out: 应答。 @retval 0 表示等待。 @note 仅 kLink。 */
size_t BtLinkModule::onNtripMounts(void *ctx, std::span<uint8_t> out) noexcept
{
#if RTK_CELLULAR_ENABLED
    auto &self = *static_cast<BtLinkModule *>(ctx);
    if (!self.context_->net.present()) {
        return cellular::encodeNtripMounts({}, out);
    }
    if (self.table_waiters_ == 0U) {
        self.table_ticket_ = self.context_->net.requestTable();
    }
    ++self.table_waiters_;
    return 0U;
#else
    static_cast<void>(ctx);
    return cellular::encodeNtripMounts({}, out);
#endif
}

/** @brief 读取共享请求的结果。 @param ctx: 蓝牙模块。 @param out: 应答。 @retval 0 表示等待。 @note 仅 kLink。 */
size_t BtLinkModule::pollNtripMounts(void *ctx, std::span<uint8_t> out) noexcept
{
#if RTK_CELLULAR_ENABLED
    const auto &self = *static_cast<const BtLinkModule *>(ctx);
    if (self.context_->net.tablePending(self.table_ticket_)) {
        return 0U;
    }
    struct Payload {
        std::span<uint8_t> out;
        size_t length;
    } payload{out, 0U};
    // 取舍：在自旋锁内直接按定宽编码至多 516 B 字节拷贝（微秒级，无阻塞/无堆分配），
    // 以换取不在 kLink 小栈上再放 513 B 的 NtripMounts 副本。
    // 容量不足（如无 nav.reserve 构型下 out 仅 256 B）时 encodeNtripMounts 返回 0，
    // 由下方回退为 4 B 空表 [1, 0, 0, 0] 并完成延迟应答，避免永久挂起。
    const auto result = self.context_->net.readTable(
        self.table_ticket_, rtos::spinLockOps(app::data::DataCenter::sharedMux()), &payload,
        [](void *context, const cellular::NtripMounts &mounts) noexcept {
            auto &dst = *static_cast<Payload *>(context); // 回调上下文始终指向本次的 Payload。
            dst.length =
                cellular::encodeNtripMounts(std::span{mounts.names}.first(mounts.count), dst.out);
        });
    cancelNtripMounts(ctx);
    return result == cellular::NtripError::kNone && payload.length != 0U
               ? payload.length
               : cellular::encodeNtripMounts({}, out);
#else
    static_cast<void>(ctx);
    return cellular::encodeNtripMounts({}, out);
#endif
}

/** @brief 释放一次延迟应答引用，另有等待者时仍共用同一结果。 @param ctx: 蓝牙模块。 @note 仅 kLink。 */
void BtLinkModule::cancelNtripMounts(void *ctx) noexcept
{
    --static_cast<BtLinkModule *>(ctx)->table_waiters_;
}

core::PhoneJsonServerConfig BtLinkModule::onReadJsonServer(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    return ((self != nullptr) && (self->context_ != nullptr))
               ? self->context_->storage.phoneJsonServer()
               : core::PhoneJsonServerConfig{};
}

bool BtLinkModule::onSetJsonServer(
    void *ctx, // NOLINT(misc-const-correctness): PhoneCompatOps 固定为 void *ctx
    const core::PhoneJsonServerConfig &cfg, uint32_t nowMs) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    const power::SettingAdmission admission;
    return admission.admitted() && (self != nullptr) && (self->context_ != nullptr) &&
           self->context_->storage.setPhoneJsonServer(cfg, nowMs);
}

void BtLinkModule::onRecordJsonServerError(void *ctx, uint8_t code) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if (self == nullptr || self->context_ == nullptr) {
        return;
    }
    self->json_set_err_ = {
        .code = code,
        .httpVersion = httpStatusVersion(self->context_->data),
    };
}

core::PhoneJsonServerReply BtLinkModule::onReadJsonServerV1(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    core::PhoneJsonServerReply out{};
    if (self == nullptr || self->context_ == nullptr) {
        return out;
    }
    const auto &context = *self->context_;
    const auto base = context.storage.phoneJsonServer();
    const auto ext = context.storage.phoneJsonServerExt();
    const bool extValid = ext[0U] == core::kPhoneJsonServerExtVersion;
    const uint8_t tlsEnable = extValid && ext[1U] <= 1U ? ext[1U] : 0U;
    const uint8_t caFlags = extValid && ext[2U] <= core::kPhoneJsonServerCaCustom ? ext[2U] : 0U;
    const auto caState = ca::slotCa(ca::Target::kHttp).state;
    const auto netCfg = context.data.netConfig.read();
    const auto netSnap = context.data.netStatus.read();
    const bool netEnabled = netCfg.available && netCfg.enable;
    const bool netReady = netEnabled && netSnap.pdpUp;
    uint32_t httpVer = 0U;
    const auto httpSnap = context.data.httpStatus.read(httpVer);
    auto status = http::phoneStatus(httpSnap, netEnabled, netReady);
    if (self->json_set_err_.code != 0U) {
        if (httpVer != self->json_set_err_.httpVersion) {
            self->json_set_err_ = {};
        } else {
            status.connError = self->json_set_err_.code;
            if (self->json_set_err_.code == http::kPhoneErrNoCa && tlsEnable != 0U) {
                status.tlsState = http::kPhoneTlsFailed;
            }
        }
    }
    std::copy(base.begin(), base.end(), out.begin());
    proto::ByteWriter writer{std::span{out}.subspan(core::kPhoneJsonServerBytes)};
    writer.u8(core::kPhoneJsonServerExtVersion);
    writer.u8(tlsEnable);
    writer.u8(status.tlsState);
    writer.u8(caFlags);
    // ca::State 底层类型为 uint8_t，转换无损。
    writer.u8(static_cast<uint8_t>(caState));
    writer.u8(status.connState);
    writer.u8(status.connError);
    writer.u16(status.httpCode);
    writer.u8(0U);
    return out;
}

namespace {

struct JsonServerV1Parsed {
    core::PhoneJsonServerConfig base{};
    uint8_t action{0U};
    uint8_t tlsEnable{0U};
    uint8_t caFlags{0U};
    uint8_t errCode{0U};
};

/** @brief 校验并解析 0x32 v1 扩展写入载荷。 @param context: 应用上下文。 @param raw: 手机写入载荷。 @retval 解析结果，errCode 非零表示失败码。 */
JsonServerV1Parsed parseJsonServerV1(const AppContext &context,
                                     std::span<const uint8_t> raw) noexcept
{
    JsonServerV1Parsed out{};
    out.base = context.storage.phoneJsonServer();
    const auto savedExt = context.storage.phoneJsonServerExt();
    const bool extValid = savedExt[0U] == core::kPhoneJsonServerExtVersion;
    out.tlsEnable = extValid && savedExt[1U] <= 1U ? savedExt[1U] : 0U;
    out.caFlags = extValid && savedExt[2U] <= core::kPhoneJsonServerCaCustom ? savedExt[2U] : 0U;

    out.action = raw.size() == core::kPhoneJsonServerV1Bytes ? raw[kJsonActionOffset]
                                                             : core::kPhoneJsonServerActionSave;
    const uint8_t tlsRaw = raw[kJsonTlsEnableOffset];
    const uint8_t caRaw = raw[kJsonCaFlagsOffset];
    if (out.action > core::kPhoneJsonServerActionAbort ||
        (tlsRaw > 1U && tlsRaw != core::kPhoneJsonServerKeep) ||
        (caRaw > core::kPhoneJsonServerCaCustom && caRaw != core::kPhoneJsonServerKeep)) {
        out.errCode = http::kPhoneErrBadConfig;
        return out;
    }
    if (tlsRaw <= 1U) {
        out.tlsEnable = tlsRaw;
    }
    if (caRaw <= core::kPhoneJsonServerCaCustom) {
        out.caFlags = caRaw;
    }

    const auto hostRaw = raw.subspan(0U, kJsonHostBytes);
    if (!std::ranges::all_of(hostRaw, [](uint8_t byte) { return byte == 0U; })) {
        const auto hostText = phoneFieldText(hostRaw);
        if (hostText.size() == kJsonHostBytes || !validJsonHost(hostText)) {
            out.errCode = http::kPhoneErrBadConfig;
            return out;
        }
        std::fill_n(out.base.begin(), kJsonHostBytes, 0U);
        std::memcpy(out.base.data(), hostText.data(), hostText.size());
    }
    const uint32_t portRaw = proto::ByteReader{raw.subspan(kJsonPortOffset)}.u32();
    if (portRaw > std::numeric_limits<uint16_t>::max()) {
        out.errCode = http::kPhoneErrBadConfig;
        return out;
    }
    if (portRaw != 0U) {
        proto::ByteWriter portWriter{
            std::span{out.base}.subspan(kJsonPortOffset, sizeof(uint32_t))};
        portWriter.u32(portRaw);
    }
    std::copy_n(raw.subspan(kJsonLegacyTailOffset, kJsonLegacyTailBytes).begin(),
                kJsonLegacyTailBytes, std::span{out.base}.subspan(kJsonLegacyTailOffset).begin());
    const bool caCustom = (out.caFlags & core::kPhoneJsonServerCaCustom) != 0U;
    if (out.action != core::kPhoneJsonServerActionAbort && caCustom &&
        !ca::usable(ca::slotCa(ca::Target::kHttp).state)) {
        out.errCode = http::kPhoneErrNoCa;
    }
    return out;
}

/** @brief 校验 0x32 动作前提条件（探活主机/端口、4G 承载及在途令牌）。 @param context: 应用上下文。 @param parsed: 已解析参数。 @param busy: 已有在途请求。 @retval 0 表示通过，否则为手机错误码。 */
uint8_t checkJsonServerAction(const AppContext &context, const JsonServerV1Parsed &parsed,
                              bool busy) noexcept
{
    if (parsed.action == core::kPhoneJsonServerActionProbe) {
        const auto host = phoneFieldText(std::span{parsed.base}.first(kJsonHostBytes));
        const uint32_t port =
            proto::ByteReader{std::span{parsed.base}.subspan(kJsonPortOffset)}.u32();
        if (!validJsonHost(host) || port == 0U || port > std::numeric_limits<uint16_t>::max()) {
            return http::kPhoneErrBadConfig;
        }
        if (context.netExecutor == nullptr
#if RTK_CELLULAR_ENABLED
            || !context.net.present()
#endif
        ) {
            return http::kPhoneErrNet;
        }
        return busy ? http::kPhoneErrBusyOrAborted : 0U;
    }
    if (parsed.action == core::kPhoneJsonServerActionAbort && busy) {
        return http::kPhoneErrBusyOrAborted;
    }
    return 0U;
}

/** @brief 派发 0x32 探活或中止命令到 kNet。 @param context: 应用上下文。 @param parsed: 已解析参数。 @param ticket: 输出异步令牌。 @param[out] errCode: 失败错误码。 @param[out] deferred: 是否转延迟应答。 @retval 派发成功。 */
bool dispatchJsonServerNetAction(AppContext &context, const JsonServerV1Parsed &parsed,
                                 rtos::Ticket &ticket, uint8_t &errCode, bool &deferred) noexcept
{
#if RTK_CELLULAR_ENABLED
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kNet);
    if (parsed.action == core::kPhoneJsonServerActionAbort) {
        if (context.netExecutor == nullptr || !context.net.present()) {
            return true;
        }
        cmd.verb = verb(NetVerb::kHttpAbort);
    } else {
        uint32_t token =
            context.data.httpRequestToken.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        if (token == 0U) {
            token = context.data.httpRequestToken.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        }
        const auto host = phoneFieldText(std::span{parsed.base}.first(kJsonHostBytes));
        const uint32_t port =
            proto::ByteReader{std::span{parsed.base}.subspan(kJsonPortOffset)}.u32();
        HttpProbeRequest req{};
        // host 长度上限为 kJsonHostBytes，转 int 安全。
        const int n = std::snprintf(req.url.data(), req.url.size(), "%s://%.*s:%" PRIu32 "/",
                                    parsed.tlsEnable != 0U ? "https" : "http",
                                    static_cast<int>(host.size()), host.data(), port);
        if (n <= 0 || static_cast<size_t>(n) >= req.url.size()) {
            errCode = http::kPhoneErrBadConfig;
            return false;
        }
        req.token = token;
        req.readBody = false;
        req.tls = parsed.tlsEnable != 0U;
        req.useCa = (parsed.caFlags & core::kPhoneJsonServerCaCustom) != 0U;
        context.data.httpRequest.write(req);
        cmd.verb = verb(NetVerb::kHttpProbe);
        cmd.argLen = sizeof(uint32_t);
        for (size_t i = 0U; i < sizeof(uint32_t); ++i) {
            cmd.args[i] = static_cast<uint8_t>(token >> (8U * i)); // 小端，逐字节截取
        }
    }
    const auto postRes = context.netExecutor->post(cmd, rtos::Caller::kPhone, ticket);
    if (postRes != fw::Result::kOk) {
        errCode = postRes == fw::Result::kBusy ? http::kPhoneErrBusyOrAborted : http::kPhoneErrNet;
        return false;
    }
    context.net.wake();
    deferred = true;
    return true;
#else
    static_cast<void>(context);
    static_cast<void>(ticket);
    static_cast<void>(deferred);
    if (parsed.action == core::kPhoneJsonServerActionAbort) {
        return true;
    }
    errCode = http::kPhoneErrNet;
    return false;
#endif
}

} // namespace

bool BtLinkModule::onSetJsonServerV1(void *ctx, std::span<const uint8_t> raw, uint32_t nowMs,
                                     bool &deferred) noexcept
{
    deferred = false;
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    const power::SettingAdmission admission;
    if (self == nullptr || self->context_ == nullptr || !admission.admitted()) {
        onRecordJsonServerError(ctx, http::kPhoneErrOther);
        return false;
    }
    auto &context = *self->context_;
    if (raw.size() <= core::kPhoneJsonServerBytes) {
        core::PhoneJsonServerConfig cfg{};
        std::copy_n(raw.begin(), raw.size(), cfg.begin());
        if (!context.storage.setPhoneJsonServer(cfg, nowMs)) {
            onRecordJsonServerError(ctx, http::kPhoneErrOther);
            return false;
        }
        self->json_set_err_ = {};
        return true;
    }

    const auto parsed = parseJsonServerV1(context, raw);
    if (parsed.errCode != 0U) {
        onRecordJsonServerError(ctx, parsed.errCode);
        return false;
    }
    if (const uint8_t err =
            checkJsonServerAction(context, parsed, self->json_http_ticket_.seq != 0U);
        err != 0U) {
        onRecordJsonServerError(ctx, err);
        return false;
    }
    const core::PhoneJsonServerExt nextExt{core::kPhoneJsonServerExtVersion, parsed.tlsEnable,
                                           parsed.caFlags, 0U};
    if (!context.storage.setPhoneJsonServer(parsed.base, nowMs) ||
        !context.storage.setPhoneJsonServerExt(nextExt, nowMs)) {
        onRecordJsonServerError(ctx, http::kPhoneErrOther);
        return false;
    }
    self->json_set_err_ = {};
    if (parsed.action == core::kPhoneJsonServerActionSave) {
        return true;
    }
    uint8_t errCode = 0U;
    if (!dispatchJsonServerNetAction(context, parsed, self->json_http_ticket_, errCode, deferred)) {
        onRecordJsonServerError(ctx, errCode);
        return false;
    }
    return true;
}

std::optional<bool> BtLinkModule::onJsonServerResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if (self == nullptr || self->context_ == nullptr || self->context_->netExecutor == nullptr ||
        self->json_http_ticket_.seq == 0U) {
        return false;
    }
    fw::CommandResult res{};
    const auto state = self->context_->netExecutor->poll(self->json_http_ticket_, res);
    if (state == rtos::PollState::kPending) {
        return std::nullopt;
    }
    self->json_http_ticket_ = {};
    const bool ok = (state == rtos::PollState::kDone) && fw::isOk(res.status);
    if (!ok) {
        const uint8_t code = res.detail != 0
                                 ? mapHttpStartError(res.detail)
                                 : (res.status == fw::Result::kBusy ? http::kPhoneErrBusyOrAborted
                                                                    : http::kPhoneErrOther);
        self->json_set_err_ = {
            .code = code,
            .httpVersion = httpStatusVersion(self->context_->data),
        };
    }
    return ok;
}

void BtLinkModule::onCancelJsonServer(void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if (self != nullptr && self->context_ != nullptr && self->context_->netExecutor != nullptr &&
        self->json_http_ticket_.seq != 0U) {
        self->context_->netExecutor->cancel(self->json_http_ticket_);
        self->json_http_ticket_ = {};
    }
}

void BtLinkModule::onRecordThingsboardError(void *ctx, uint8_t code) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if (self == nullptr || self->context_ == nullptr) {
        return;
    }
    const auto mqttStatus = self->context_->data.mqttStatus.read();
    const auto cfg = self->context_->data.mqttConfig.read();
    self->thingsboard_set_err_ = {
        .code = code,
        // mqtt::Action 底层类型为 uint8_t，转换无损。
        .step = static_cast<uint8_t>(mqttStatus.lastStep),
        .wasOnline = cfg.enable && mqttStatus.state == mqtt::State::kOnline,
        .errorAt = mqttStatus.lastErrorAt,
        .connects = mqttStatus.connects,
        .error = mqttStatus.lastError,
    };
}

core::PhoneThingsboardReply BtLinkModule::onReadThingsboard(const void *ctx) noexcept
{
    const auto &self = *static_cast<const BtLinkModule *>(ctx);
    const auto &context = *self.context_;
    const auto &data = context.data;
    const auto cfg = data.mqttConfig.read();
    const auto mqttStatus = data.mqttStatus.read();
    const auto sn = data.settingsSn.read();
    const std::string_view host{cfg.host.data()};
    core::PhoneThingsboardReply out{};
    // 各字段固定宽度，按 v3 填满 94 B；PhoneCompat 按查询版本截断并改写 ext_ver。
    proto::ByteWriter writer{out};
    writer.u8(cfg.enable ? 1U : 0U);
    writer.u8(mqttStatus.state == mqtt::State::kOnline ? 1U : 0U);
    const std::string_view clientId{mqtt::identityOrSn(cfg.clientId, sn.data())};
    const std::string_view user{mqtt::identityOrSn(cfg.user, sn.data())};
    writer.fixedStr(clientId.size() <= core::kPhoneSnBytes ? clientId : std::string_view{},
                    core::kPhoneSnBytes);
    writer.fixedStr(user.size() <= core::kPhoneSnBytes ? user : std::string_view{},
                    core::kPhoneSnBytes);
    writer.zeros(kThingsboardPassBytes);
    writer.fixedStr(host.size() < kThingsboardHostBytes ? host : std::string_view{},
                    kThingsboardHostBytes);
    writer.u32(cfg.port);
    writer.u8(core::kPhoneThingsboardExtVersion);
    const auto caState = ca::mqttState();
    writer.u8(ca::usable(caState) ? core::kPhoneThingsboardCaCustom : 0U);
    // ca::State 底层类型为 uint8_t，转换无损。
    writer.u8(static_cast<uint8_t>(caState));
    auto status = mqtt::phoneStatus(mqttStatus, cfg.enable);
    if (self.thingsboard_set_err_.code != 0U) {
        const bool becameOnline = cfg.enable && mqttStatus.state == mqtt::State::kOnline &&
                                  (!self.thingsboard_set_err_.wasOnline ||
                                   mqttStatus.connects != self.thingsboard_set_err_.connects);
        const bool runtimeUpdated =
            mqttStatus.lastStep != mqtt::Action::kIdle &&
            (mqttStatus.lastErrorAt != self.thingsboard_set_err_.errorAt ||
             // mqtt::Action 底层类型为 uint8_t，转换无损。
             static_cast<uint8_t>(mqttStatus.lastStep) != self.thingsboard_set_err_.step ||
             mqttStatus.lastError != self.thingsboard_set_err_.error);
        if (becameOnline || runtimeUpdated) {
            self.thingsboard_set_err_ = {};
        } else {
            status.error = self.thingsboard_set_err_.code;
        }
    }
    writer.u8(status.state);
    writer.u8(status.error);
    writer.u8(cfg.tls ? 1U : 0U);
    writer.u16(cfg.interval);
    return out;
}

namespace {

/** @brief 校验并追加 ThingsBoard 文本字段（主机、密码、身份）。 @param raw: 手机写入载荷。 @param snText: 设备 SN。 @param[in,out] fields: 待写字段表。 @param[in,out] count: 已写入条数。 @retval 格式合法。 */
bool appendThingsboardTextFields(std::span<const uint8_t> raw, std::string_view snText,
                                 std::span<settings::FieldWrite> fields, size_t &count) noexcept
{
    using settings::KeyId;
    const auto clientId = raw.subspan(kThingsboardClientIdOffset, core::kPhoneSnBytes);
    const auto user = raw.subspan(kThingsboardUserOffset, core::kPhoneSnBytes);
    const auto host = raw.subspan(kThingsboardHostOffset, kThingsboardHostBytes);
    const auto pass = raw.subspan(kThingsboardPassOffset, kThingsboardPassBytes);
    for (const auto &[key, bytes] : std::array{
             std::pair{KeyId::kMqttHost, host}, std::pair{KeyId::kMqttPass, pass},
             std::pair{settings::kMqttClientId, clientId}, std::pair{settings::kMqttUser, user}}) {
        if (std::ranges::all_of(bytes, [](uint8_t byte) { return byte == 0U; })) {
            continue;
        }
        const auto value = phoneFieldText(bytes);
        if (value.empty()) {
            return false;
        }
        if (value.size() == bytes.size()) {
            if ((key != settings::kMqttClientId && key != settings::kMqttUser) || value != snText) {
                return false;
            }
            // 查询可用整个身份字段回传 SN，原样回写应恢复 SN 回落。
            fields[count++] = {key, {}};
        } else {
            fields[count++] = {key, value};
        }
    }
    return true;
}

} // namespace

bool BtLinkModule::onSetThingsboard(void *ctx, std::span<const uint8_t> raw) noexcept
{
    const auto &self = *static_cast<const BtLinkModule *>(ctx);
    auto &context = *self.context_;
    if (self.thingsboard_ticket_.seq != 0U) {
        return false;
    }
    const bool extended = raw.size() >= core::kPhoneThingsboardSetBytes;
    const bool v3 = raw.size() == core::kPhoneThingsboardV3Bytes;
    const uint8_t flags = extended ? raw[kThingsboardCaFlagsOffset] : 0U;
    const bool caCustom = (flags & core::kPhoneThingsboardCaCustom) != 0U;
    if (raw.front() > 1U || flags > core::kPhoneThingsboardCaCustom) {
        onRecordThingsboardError(ctx, mqtt::kPhoneErrBadConfig);
        return false;
    }
    if (caCustom && !ca::usable(ca::mqttState())) {
        onRecordThingsboardError(ctx, mqtt::kPhoneErrNoCa);
        return false;
    }

    const uint32_t portNumber = proto::ByteReader{raw.subspan(kThingsboardPortOffset)}.u32();
    if (portNumber == 0U || portNumber > std::numeric_limits<uint16_t>::max()) {
        onRecordThingsboardError(ctx, mqtt::kPhoneErrBadConfig);
        return false;
    }
    std::array<char, kThingsboardDecimalBufBytes> port{};
    const auto end = std::to_chars(port.begin(), port.end(), portNumber);

    using settings::KeyId;
    std::array<settings::FieldWrite, kThingsboardMaxFields> fields{{
        {KeyId::kMqttEnable, raw.front() != 0U ? "1" : "0"},
        {KeyId::kMqttPort, {port.data(), end.ptr}},
    }};
    size_t count = 2U;
    // v3：tls 0xFF、interval 0 表示保持；与其他字段同组提交，避免端口与 TLS 分两次生效。
    std::array<char, kThingsboardDecimalBufBytes> interval{};
    const auto sn = context.data.settingsSn.read();
    const std::string_view snText{sn.data(), strnlen(sn.data(), sn.size())};
    if ((v3 && !appendThingsboardV3(raw, interval, fields, count)) ||
        !appendThingsboardTextFields(raw, snText, fields, count)) {
        onRecordThingsboardError(ctx, mqtt::kPhoneErrBadConfig);
        return false;
    }

    const auto err = context.settings.setNetGroup(
        std::span{fields}.first(count), settings::Caller::kPhone, self.thingsboard_ticket_);
    if (err != settings::Error::kOk) {
        const uint8_t code =
            err == settings::Error::kBadValue ? mqtt::kPhoneErrBadConfig : mqtt::kPhoneErrOther;
        onRecordThingsboardError(ctx, code);
        return false;
    }
    if (extended) {
        // 此回调与 Storage 命令同属 kLink。组写令牌保留到完成或取消，执行前可补入 CA 字段。
        auto patch = context.data.mqttPatch.read();
        patch.mask |= kMqttCaCustomPatch;
        patch.value.caCustom = caCustom;
        context.data.mqttPatch.write(patch);
    }
    return true;
}

std::optional<bool> BtLinkModule::onThingsboardResult(const void *ctx) noexcept
{
    const auto &self = *static_cast<const BtLinkModule *>(ctx);
    if (self.thingsboard_ticket_.seq == 0U) {
        return false;
    }
    fw::CommandResult res{};
    const auto state = self.context_->settings.poll(self.thingsboard_ticket_, res);
    if (state == settings::PollState::kPending) {
        return std::nullopt;
    }
    self.thingsboard_ticket_ = {};
    const bool ok = (state == settings::PollState::kDone) && fw::isOk(res.status);
    if (ok) {
        self.thingsboard_set_err_ = {};
    } else {
        const auto mqttStatus = self.context_->data.mqttStatus.read();
        const auto cfg = self.context_->data.mqttConfig.read();
        self.thingsboard_set_err_ = {
            .code = res.status == fw::Result::kInvalidArg ? mqtt::kPhoneErrBadConfig
                                                          : mqtt::kPhoneErrOther,
            // mqtt::Action 底层类型为 uint8_t，转换无损。
            .step = static_cast<uint8_t>(mqttStatus.lastStep),
            .wasOnline = cfg.enable && mqttStatus.state == mqtt::State::kOnline,
            .errorAt = mqttStatus.lastErrorAt,
            .connects = mqttStatus.connects,
            .error = mqttStatus.lastError,
        };
    }
    return ok;
}

void BtLinkModule::onCancelThingsboard(void *ctx) noexcept
{
    const auto &self = *static_cast<const BtLinkModule *>(ctx);
    cancelTicket(self.context_->settings, self.thingsboard_ticket_);
}

bool BtLinkModule::onScheduleReset(void *ctx, bool factoryReset, bool reboot,
                                   uint32_t nowMs) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    return (self != nullptr) && self->schedulePhoneReset(factoryReset, reboot, nowMs);
}

bool BtLinkModule::onWifiConfigSupported([[maybe_unused]] const void *ctx) noexcept
{
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE)
    return true;
#else
    return false;
#endif
}

bool BtLinkModule::onScheduleWifiConfig(void *ctx, uint32_t nowMs) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self == nullptr) || !onWifiConfigSupported(ctx) ||
        (self->pending_reset_ != PendingReset::kNone) ||
        !power::s_power_requests.canScheduleRestart()) {
        return false;
    }
    // 与 0x1E 共用延迟，先让 01 01 应答经 SPP 发出再重启（ADR-0017 §2.2）。
    self->pending_reset_ = PendingReset::kWifiConfig;
    self->pending_reset_at_ms_ = nowMs + kPhoneResetDelayMs;
    return true;
}

core::AntennaHeight BtLinkModule::onReadHeight(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    core::AntennaHeight height{};
    settings::Value value{};
    if ((self != nullptr) && (self->context_ != nullptr) &&
        self->context_->settings.get("phone.height", value)) {
        static_cast<void>(decodeHexFixed(value.textView(), height));
    }
    return height;
}

bool BtLinkModule::onStartHeight(void *ctx, const core::AntennaHeight &height) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr) || (self->height_ticket_.seq != 0U)) {
        return false;
    }
    std::array<char, core::kAntennaHeightBytes * 2U> hex{};
    const auto text = encodeHexUpper(height, hex);
    const auto err = self->context_->settings.set("phone.height", text, settings::Caller::kPhone,
                                                  self->height_ticket_);
    return err == settings::Error::kOk;
}

std::optional<bool> BtLinkModule::onHeightResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return false;
    }
    return pollTicket(self->context_->settings, self->height_ticket_);
}

void BtLinkModule::onCancelHeight(void *ctx) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self != nullptr) && (self->context_ != nullptr)) {
        cancelTicket(self->context_->settings, self->height_ticket_);
    }
}

bool BtLinkModule::onPppSupported(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    settings::Domain dom{};
    return (self != nullptr) && (self->context_ != nullptr) &&
           self->context_->settings.domain("gnss.ppp", dom) && dom.supported;
}

bool BtLinkModule::onReadPpp(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    settings::Value value{};
    return (self != nullptr) && (self->context_ != nullptr) &&
           self->context_->settings.get("gnss.ppp", value) && value.boolVal;
}

bool BtLinkModule::onStartPpp(void *ctx, bool enabled) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr) || (self->ppp_ticket_.seq != 0U)) {
        return false;
    }
    const auto err = self->context_->settings.set("gnss.ppp", enabled ? "1" : "0",
                                                  settings::Caller::kPhone, self->ppp_ticket_);
    return err == settings::Error::kOk;
}

std::optional<bool> BtLinkModule::onPppResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return false;
    }
    return pollTicket(self->context_->settings, self->ppp_ticket_);
}

void BtLinkModule::onCancelPpp(void *ctx) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self != nullptr) && (self->context_ != nullptr)) {
        cancelTicket(self->context_->settings, self->ppp_ticket_);
    }
}

uint8_t BtLinkModule::onSatCapsMask(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    settings::Domain dom{};
    if ((self == nullptr) || (self->context_ == nullptr) ||
        !self->context_->settings.domain("gnss.sat_track", dom) || !dom.supported) {
        return 0U;
    }
    return dom.mask;
}

core::SatTrackConfig BtLinkModule::onReadSatConfig(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    settings::Value value{};
    core::SatTrackConfig cfg = core::SatTrackConfig::defaults();
    if ((self != nullptr) && (self->context_ != nullptr) &&
        self->context_->settings.get("gnss.sat_track", value)) {
        static_cast<void>(parseSatTrackText(value.textView(), cfg));
    }
    return cfg;
}

bool BtLinkModule::onStartSatConfig(void *ctx, const core::SatTrackConfig &cfg) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr) || (self->sat_ticket_.seq != 0U)) {
        return false;
    }
    std::array<char, kSatTrackTextBuf> buf{};
    const int written =
        std::snprintf(buf.data(), buf.size(), "%u,%u,%u,%u,%u,%u",
                      static_cast<unsigned>(cfg.cutoffDeg), static_cast<unsigned>(cfg.gps),
                      static_cast<unsigned>(cfg.glo), static_cast<unsigned>(cfg.bds),
                      static_cast<unsigned>(cfg.gal), static_cast<unsigned>(cfg.sbas));
    if (written <= 0 || static_cast<size_t>(written) >= buf.size()) {
        return false;
    }
    const std::string_view text{buf.data(), static_cast<size_t>(written)};
    const auto err = self->context_->settings.set("gnss.sat_track", text, settings::Caller::kPhone,
                                                  self->sat_ticket_);
    return err == settings::Error::kOk;
}

std::optional<bool> BtLinkModule::onSatConfigResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return false;
    }
    return pollTicket(self->context_->settings, self->sat_ticket_);
}

void BtLinkModule::onCancelSatConfig(void *ctx) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self != nullptr) && (self->context_ != nullptr)) {
        cancelTicket(self->context_->settings, self->sat_ticket_);
    }
}

core::PhoneSnPn BtLinkModule::onReadSnPn(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    core::PhoneSnPn out{};
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return out;
    }
    settings::Value value{};
    if (self->context_->settings.get("phone.sn_pn", value) &&
        (value.kind == settings::ValueKind::kBytes) && (value.textLen == core::kPhoneSnPnBytes)) {
        std::memcpy(out.data(), value.text.data(), core::kPhoneSnPnBytes);
    }
    if (out[0U] == 0U) {
        const auto sn = self->deviceSn();
        const size_t copyLen = std::min(sn.size(), core::kPhoneSnBytes);
        std::memcpy(out.data(), sn.data(), copyLen);
    }
    return out;
}

bool BtLinkModule::onStartSnPn(void *ctx, const core::PhoneSnPn &snPn) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr) || (self->snpn_ticket_.seq != 0U)) {
        return false;
    }
    std::array<char, core::kPhoneSnPnBytes * 2U> hex{};
    const auto text = encodeHexUpper(snPn, hex);
    const auto err = self->context_->settings.set("phone.sn_pn", text, settings::Caller::kPhone,
                                                  self->snpn_ticket_);
    return err == settings::Error::kOk;
}

std::optional<bool> BtLinkModule::onSnPnResult(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return false;
    }
    const auto res = pollTicket(self->context_->settings, self->snpn_ticket_);
    if (res.has_value() && *res) {
        settings::Value snVal{};
        if (self->context_->settings.get("factory.sn", snVal)) {
            self->context_->bt_link.updateDeviceSn(snVal.textView());
        }
    }
    return res;
}

void BtLinkModule::onCancelSnPn(void *ctx) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if ((self != nullptr) && (self->context_ != nullptr)) {
        cancelTicket(self->context_->settings, self->snpn_ticket_);
    }
}

uint8_t BtLinkModule::onReadPnFlags(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return 0U;
    }
    return readHardwareReport(self->context_->data).flags;
}

core::services::PhoneCompatOps BtLinkModule::makePhoneCompatOps() noexcept
{
    return {
        .ctx = this,
        .readHeight = &BtLinkModule::onReadHeight,
        .startHeight = &BtLinkModule::onStartHeight,
        .heightResult = &BtLinkModule::onHeightResult,
        .cancelHeight = &BtLinkModule::onCancelHeight,
        .pppSupported = &BtLinkModule::onPppSupported,
        .readPpp = &BtLinkModule::onReadPpp,
        .startPpp = &BtLinkModule::onStartPpp,
        .pppResult = &BtLinkModule::onPppResult,
        .cancelPpp = &BtLinkModule::onCancelPpp,
        .satCapsMask = &BtLinkModule::onSatCapsMask,
        .readSatConfig = &BtLinkModule::onReadSatConfig,
        .startSatConfig = &BtLinkModule::onStartSatConfig,
        .satConfigResult = &BtLinkModule::onSatConfigResult,
        .cancelSatConfig = &BtLinkModule::onCancelSatConfig,
        .readSnPn = &BtLinkModule::onReadSnPn,
        .startSnPn = &BtLinkModule::onStartSnPn,
        .snPnResult = &BtLinkModule::onSnPnResult,
        .cancelSnPn = &BtLinkModule::onCancelSnPn,
        .readPnFlags = &BtLinkModule::onReadPnFlags,
#if RTK_GNSS_ENABLED
        .readLatestGsv = &BtLinkModule::onReadLatestGsv,
#endif
        .readNtrip = &BtLinkModule::onReadNtrip,
        .setNtrip = &BtLinkModule::onSetNtrip,
        .readNtripV1 = &BtLinkModule::onReadNtripV1,
        .setNtripV1 = &BtLinkModule::onSetNtripV1,
        .recordNtripError = &BtLinkModule::onRecordNtripError,
        .readJsonServer = &BtLinkModule::onReadJsonServer,
        .setJsonServer = &BtLinkModule::onSetJsonServer,
        .readJsonServerV1 = &BtLinkModule::onReadJsonServerV1,
        .setJsonServerV1 = &BtLinkModule::onSetJsonServerV1,
        .jsonServerResult = &BtLinkModule::onJsonServerResult,
        .cancelJsonServer = &BtLinkModule::onCancelJsonServer,
        .recordJsonServerError = &BtLinkModule::onRecordJsonServerError,
        .readThingsboard = &BtLinkModule::onReadThingsboard,
        .setThingsboard = &BtLinkModule::onSetThingsboard,
        .thingsboardResult = &BtLinkModule::onThingsboardResult,
        .cancelThingsboard = &BtLinkModule::onCancelThingsboard,
        .recordThingsboardError = &BtLinkModule::onRecordThingsboardError,
        .ca = &ca::phone,
        .scheduleReset = &BtLinkModule::onScheduleReset,
        .wifiConfigSupported = &BtLinkModule::onWifiConfigSupported,
        .scheduleWifiConfig = &BtLinkModule::onScheduleWifiConfig,
        .readNtripMounts = &BtLinkModule::onNtripMounts,
        .pollNtripMounts = &BtLinkModule::pollNtripMounts,
        .cancelNtripMounts = &BtLinkModule::cancelNtripMounts,
        .ntripResult = &BtLinkModule::onNtripResult,
        .cancelNtrip = &BtLinkModule::onCancelNtrip,
        .readGsm = &BtLinkModule::onReadGsm,
        .setGsm = &BtLinkModule::onSetGsm,
        .gsmResult = &BtLinkModule::onGsmResult,
        .cancelGsm = &BtLinkModule::onCancelGsm,
        .readSpeakerStatus = &BtLinkModule::onReadSpeakerStatus,
    };
}

core::PhoneSpeakerStatus BtLinkModule::onReadSpeakerStatus(const void *ctx) noexcept
{
    const auto *self = static_cast<const BtLinkModule *>(ctx);
    if ((self == nullptr) || (self->context_ == nullptr)) {
        return speaker_status::encodePhone(SpeakerSnapshot{}, 0U);
    }
    return speaker_status::encodePhone(self->context_->data.speakerStatus.read(), rtos::nowMs());
}

std::string_view BtLinkModule::deviceSn() const noexcept
{
    return device_service_.has_value() ? device_service_->info().sn.view() : std::string_view{};
}

void BtLinkModule::updateDeviceSn(std::string_view sn) noexcept
{
    if (device_service_.has_value()) {
        device_service_->info().sn.assign(sn);
    }
}

void BtLinkModule::syncDeviceSn() noexcept
{
    if (context_ == nullptr) {
        return;
    }
    const uint32_t rev = ctx().data.configRev.load(std::memory_order_acquire);
    if (rev == last_config_rev_) {
        return;
    }
    last_config_rev_ = rev;
    settings::Value snVal{};
    if (ctx().settings.get("factory.sn", snVal)) {
        const auto sn = snVal.textView();
        if (!sn.empty() && (sn != deviceSn())) {
            updateDeviceSn(sn);
        }
    }
}

bool BtLinkModule::hasPendingTicket(bool localOnly) const noexcept
{
    if ((height_ticket_.seq != 0U) || (snpn_ticket_.seq != 0U) || (ntrip_ticket_.seq != 0U) ||
        (gsm_ticket_.seq != 0U) || (thingsboard_ticket_.seq != 0U)) {
        return true;
    }
    return !localOnly && ((ppp_ticket_.seq != 0U) || (sat_ticket_.seq != 0U));
}

void BtLinkModule::setPowerPaused(bool paused) noexcept
{
    powerPaused_ = paused;
    applyPowerScanMode(rtos::nowMs());
    if (!paused) {
        return;
    }
    for (const SessionEntry &entry : sessions_) {
        if (!entry.used) {
            continue;
        }
        const esp_err_t err = spp_server_disconnect(entry.handle);
        if ((err != ESP_OK) && (err != ESP_ERR_NOT_FOUND)) {
            FW_LOGW(fw::TraceCat::kLink, "shutdown disconnect 0x%08" PRIx32 " failed: %s",
                    entry.handle, esp_err_to_name(err));
        }
    }
}

void BtLinkModule::applyPowerScanMode(uint32_t nowMs) noexcept
{
    constexpr uint32_t kScanRetryMs = 100U;
    if ((!scanPending_ && scanSubmittedPaused_ == powerPaused_) ||
        (scanFailed_ && nowMs - scanFailedMs_ < kScanRetryMs)) {
        return;
    }
    const esp_err_t err = spp_server_scan_pause(powerPaused_);
    scanPending_ = err == ESP_ERR_NOT_FINISHED;
    scanFailed_ = !scanPending_ && err != ESP_OK;
    if (err == ESP_OK) {
        // GAP API 仅确认入队；应用层 OPEN 拒绝与会话 CLOSE 另行生效。
        scanSubmittedPaused_ = powerPaused_;
    } else if (scanFailed_) {
        scanFailedMs_ = nowMs;
        fw::trace(fw::TraceCat::kSys, static_cast<uint8_t>(PowerTrace::kBtScanSubmitError), 0U,
                  static_cast<uint32_t>(err), 0U); // esp_err_t 错误码保留底层位模式。
    }
}

bool BtLinkModule::powerPauseDone() const noexcept
{
    if (!powerPaused_ || !scanSubmittedPaused_ || scanPending_) {
        return false;
    }
    return std::ranges::none_of(sessions_, [](const SessionEntry &entry) { return entry.used; });
}

bool BtLinkModule::schedulePhoneReset(bool factoryReset, bool reboot, uint32_t nowMs) noexcept
{
    if (pending_reset_ != PendingReset::kNone || !power::s_power_requests.canScheduleRestart()) {
        return false;
    }
    if (factoryReset) {
        pending_reset_ = PendingReset::kFactory;
    } else if (reboot) {
        pending_reset_ = PendingReset::kReboot;
    } else {
        return true;
    }
    pending_reset_at_ms_ = nowMs + kPhoneResetDelayMs;
    return true;
}

void BtLinkModule::restartIntoWifiConfig() noexcept
{
    FW_LOGI(fw::TraceCat::kSys, "Phone requested Wi-Fi config, restarting");
#if defined(ESP_PLATFORM) && defined(CONFIG_RTK_WIFI_CONFIG_ENABLE)
    app::requestRadioMode(app::RadioMode::kWifiConfig, app::RadioReason::kPhone);
#endif
}

void BtLinkModule::pollPhoneReset(uint32_t nowMs) noexcept
{
    if (pending_reset_ == PendingReset::kNone) {
        return;
    }
    if (!power::s_power_requests.canScheduleRestart()) {
        pending_reset_ = PendingReset::kNone;
        return;
    }
    // 有符号差值判断到期，容忍 32 位毫秒回绕。
    if (static_cast<int32_t>(nowMs - pending_reset_at_ms_) < 0) {
        return;
    }
    const PendingReset action = pending_reset_;
    pending_reset_ = PendingReset::kNone;
    if (!power::s_power_requests.claimRestart()) {
        return;
    }
    uint8_t speakerEvent =
        speaker_ctrl::kEventRestart; // 默认通知预计重启，成功清除白名单时改为解绑。
    switch (action) {
    case PendingReset::kFactory: {
        fw::Command cmd{};
        cmd.target = id(ModuleKind::kStorage);
        cmd.verb = StorageModule::kEraseUser;
        fw::CommandResult result{};
        ctx().storage.onCommand(cmd, result);
        if (!fw::isOk(result.status)) {
            power::s_power_requests.releaseAction();
            FW_LOGW(fw::TraceCat::kStore, "Phone factory reset failed (%s)",
                    fw::toString(result.status));
            return;
        }
        speakerEvent = speaker_ctrl::kEventRemoved;
        FW_LOGI(fw::TraceCat::kStore, "Factory reset done, restarting");
        break;
    }
    case PendingReset::kWifiConfig:
        restartIntoWifiConfig();
        break;
    case PendingReset::kReboot:
    case PendingReset::kNone:
    default:
        FW_LOGI(fw::TraceCat::kSys, "Phone reboot requested, restarting");
        break;
    }
    if (transport_) {
        speaker::control(*transport_, speakerEvent);
    }
#if defined(ESP_PLATFORM)
    app::restartWithOledQuiesce(app::RebootBanner::kRebooting);
#else
    esp_restart();
#endif
}

void BtLinkModule::publishLinkStatus(uint32_t nowMs) noexcept
{

    /* 按基线顺序发布链路、会话与报警状态。 */
    LinkStatus link{};
    link.policy = policyFromConfig();
    link.pairing = pairStatus(nowMs).remainingMs != 0U;
    link.snapshotMs = nowMs;
    const auto list = link_manager_.whitelist();
    link.whitelistCount = std::min(list.size(), kMaxAlarms);
    std::copy_n(list.begin(), link.whitelistCount, link.whitelist.begin());
    ctx().data.linkStatus.write(link);
}

void BtLinkModule::publishSessions() noexcept
{
    Sessions sessions{};
    for (const auto &entry : sessions_) {
        const auto role = link_manager_.role(entry.handle);
        if (entry.used && role != core::Role::kNone && sessions.count < kMaxSessions) {
            sessions.entries[sessions.count++] = {true, entry.handle, role, entry.addr};
        }
    }
    ctx().data.sessions.write(sessions);
}

void BtLinkModule::setFenceState(uint8_t state) noexcept
{
    if (alarm_) {
        alarm_->setFence(state);
        publishAlarmState();
    }
}

void BtLinkModule::publishAlarmState() noexcept
{
    if (alarm_.has_value()) {
        const AlarmState snapshot{alarm_->state(), alarm_->level(), alarm_->isOverride()};
        ctx().data.alarmState.write(snapshot);
    } else {
        ctx().data.alarmState.write({});
    }
}

void BtLinkModule::publishStats() noexcept
{
    /* 继续发布发送、心跳与分流统计，顺序不变。 */
    LinkStats stats{};
    static_cast<core::LinkStats &>(stats) = linkService().stats(); // 派生结构的基类赋值，无窄化。
    stats.parserCrcErrors = linkService().parserCrcErrors();
    stats.parserLengthErrors = linkService().parserLengthErrors();
    spp_server_tx_stats_t tx{};
    spp_server_tx_stats(&tx);
    stats.txAccepted = tx.accepted;
    stats.txCompleted = tx.completed;
    stats.txCancelled = tx.cancelled;
    stats.txErrors = tx.errors;
    stats.txCong = tx.cong;
    stats.txHighWater = tx.high_water;
    stats.txPaused = tx.paused;
    stats.txAnonWriteFail = tx.anon_write_fail;
    stats.txStrayWrite = tx.stray_write;
    stats.txInflight = tx.inflight;
    spp_server_rx_stats_t rx{};
#if defined(ESP_PLATFORM)
    std::array<spp_server_role_sample_t, kMaxSessions> roles{};
    for (size_t i = 0U; i < roles.size(); ++i) {
        const auto &entry = sessions_[i];
        if (entry.used) {
            const auto role = link_manager_.role(entry.handle);
            const auto driverRole = role == core::Role::kPhone   ? SPP_SERVER_PEAK_PHONE
                                    : role == core::Role::kAlarm ? SPP_SERVER_PEAK_ALARM
                                                                 : SPP_SERVER_PEAK_PROBE;
            roles[i] = {entry.handle, driverRole};
        }
    }
    spp_server_rx_stats_with_roles(&rx, roles.data());
#else
    spp_server_rx_stats(&rx);
#endif
    stats.evtDropped = rx.evt_dropped;
    stats.rxWakeCalls = rx.wake_calls;
    for (size_t idx = 0U; idx < kMaxSessions; ++idx) {
        stats.rxUsed[idx] = rx.sessions[idx].used;
        stats.rxHighWater[idx] = rx.sessions[idx].high_water;
        stats.rxDroppedBytes[idx] = rx.sessions[idx].dropped_bytes;
        stats.rxEvents[idx] = rx.sessions[idx].rx_events;
        stats.rxDropEvents[idx] = rx.sessions[idx].drop_events;
    }
    ctx().data.linkStats.write(stats);
    const auto heartbeat = linkService().lastHeartbeat();
    ctx().data.heartbeat.write(
        {heartbeat.has_value(), heartbeat.value_or(proto::alarm::Heartbeat{})});
}

void BtLinkModule::publishDemuxStats() noexcept
{
    DemuxStats demux = retired_demux_;
    for (auto &entry : sessions_) {
        if (!entry.used || !entry.demux.has_value()) {
            continue;
        }
        const auto &counts = entry.demux->stats();
        demux.unknownBytes += counts.unknownBytes;
        demux.productRejects += counts.decoder[kProductIndex].rejects;
        demux.rtcmRejects += counts.decoder[kRtcmIndex].rejects;
        if (counts.resyncs > entry.seenResyncs) {
            traceRtcm(RtcmTrace::kResync, entry.handle, counts.resyncs - entry.seenResyncs);
            entry.seenResyncs = counts.resyncs;
        }
        if (counts.unknownBytes > entry.seenUnknown) {
            traceRtcm(RtcmTrace::kUnknown, entry.handle, counts.unknownBytes - entry.seenUnknown);
            entry.seenUnknown = counts.unknownBytes;
        }
    }
    ctx().data.demuxStats.write(demux);
}

void BtLinkModule::publishLink(uint32_t nowMs) noexcept
{
    /* 按基线顺序发布链路、会话与报警状态。 */
    publishLinkStatus(nowMs);
    publishSessions();
    publishAlarmState();
    /* 继续发布发送、心跳与分流统计，顺序不变。 */
    publishStats();
    publishDemuxStats();
}

#if RTK_GNSS_ENABLED

#endif

core::LinkService &BtLinkModule::linkService() noexcept
{
    // 执行器只在 init 成功后调用业务回调；SessionSink 同样仅在该生命周期内分发。
    if (!service_.has_value()) {
        std::abort();
    }
    return *service_;
}

void BtLinkModule::configureNavGsvReply() noexcept
{
#if defined(ESP_PLATFORM) && RTK_FENCE_ENABLED
    core::navGsvReply() = {ctx().fence.navBuffer(), &reserveNavGsv};
    core::navGsvReply().fenceContext = &ctx().fence;
    core::navGsvReply().fence = [](void *context, const proto::FrameView &frame,
                                   std::span<uint8_t> out, core::DeferredHook &deferred) noexcept {
        // 上下文和回调同时由 kLink 启动配对。
        return static_cast<FenceModule *>(context)->nav(frame, out, deferred);
    };
#elif RTK_GNSS_ENABLED
    core::navGsvReply() = {tx_frame_scratch_, &reserveNavGsv};
#else
    core::navGsvReply() = {};
#endif
}

/**
 * @brief  原地构造手机与报警器链路服务并安装接收唤醒钩子
 * @retval fw::Result::kOk 成功；其他为失败原因（已记 E 级日志）
 * @note   启动前单线程，非 ISR，不分配堆。
 */
fw::Result BtLinkModule::init() noexcept
{
    if (context_ == nullptr || !ctx().data.systemStatus.read().btReady) {
        return fw::Result::kInvalidState;
    }
    const auto system = ctx().data.systemStatus.read();
    /* 从持久化快照恢复策略，再按依赖顺序原地构造服务。 */
    pair_window_.setDefaultConfirm(ctx().data.pairPolicy.read().phone0x44Confirm);
    initLinkManager();
    core::s_speaker = {};
    core::s_speaker.encode = speaker::encode;
    speaker::s_state = {};
    auto &alarm = alarm_.emplace();
    auto &deviceService = device_service_.emplace();
    const bool hasRadio = setDeviceIdentity(ctx(), system.sn.data(), deviceService.info());
    last_config_rev_ = ctx().data.configRev.load(std::memory_order_acquire);
    deviceService.setSatTrackSurveyHook(&core::services::PhoneCompatService::handleSurveySatTrack,
                                        &phone_compat_);
    auto &configService = config_service_.emplace();
    const auto configRoutes = core::services::configRoutes(hasRadio);
    phone_compat_.ops = makePhoneCompatOps();
    auto &alarmService = alarm_service_.emplace(alarm, link_manager_, deviceService.info());
    auto &pairService = pair_service_.emplace(link_manager_);
#if RTK_GNSS_ENABLED
    cached_gnss_fix_.emplace();
    auto &gnssService = gnss_service_.emplace();
    gnssService.setQueryHook(&BtLinkModule::onGnssQuery, this);
    gnssService.setMaskHook(&BtLinkModule::onGnssMask, this);
    gnssService.setSupportedMask(0U);
    /* 路由表校验成功后才构造 LinkService，失败由执行器隔离。 */
    const auto gnssTables = gnssRoutes(gnssService);
#endif
    const std::array tables{deviceService.table(),
                            core::RouteTable{&configService, configRoutes},
                            alarmService.table(),
                            pairService.table(),
                            core::RouteTable{&deviceService.info(), speaker::kRoutes},
#if RTK_GNSS_ENABLED
                            gnssTables[0],
                            gnssTables[1],
                            gnssTables[2],
#endif
                            phone_compat_.table()};
    const fw::Status routeStatus = router_.init(tables);
    if (!isOk(routeStatus)) {
        FW_LOGE(fw::TraceCat::kLink, "command router init failed: %s", toString(routeStatus));
        return fw::Result::kInvalidState;
    }
    auto &transport = transport_.emplace();
    if (!transport.supportsCredit()) {
        return fw::Result::kInvalidState;
    }
    configureNavGsvReply();
    service_.emplace(transport, link_manager_, router_, alarmService);
    spp_server_set_rx_wake_hook(&BtLinkModule::onRxWake, this);
    if (ctx().storage.consumeBtPairNext()) {
        core::openPairWindow(pair_window_, rtos::nowMs(), core::kPairWindowMs, true);
        FW_LOGI(fw::TraceCat::kLink, "bt.pair_next consumed, pairing window opened");
    }
    return fw::Result::kOk;
}

void BtLinkModule::onRxWake(void *ctx) noexcept
{
    const auto *self = static_cast<BtLinkModule *>(ctx);
    if (self == nullptr) {
        return;
    }
    const TaskHandle_t task = self->wake_task_.load(std::memory_order_acquire);
    if (task != nullptr) {
        static_cast<void>(xTaskNotifyGive(task));
    }
}

bool BtLinkModule::pollAndCheckReady(uint32_t nowMs) noexcept
{
    spp_server_evt_t evt{};
    for (size_t i = 0; i < SPP_SERVER_EVENT_QUEUE_LEN; ++i) {
        if (!spp_server_poll_event(&evt, 0)) {
            break;
        }
        handleEvent(evt, nowMs);
    }
    bool ready = false;
#if RTK_GNSS_ENABLED
    ready = stream_lifecycle_changed_;
#endif
    for (auto &entry : sessions_) {
        if (!entry.used) {
            continue;
        }
        if (linkService().paused(entry.handle)) {
            // 试完整帧的 credit，避免仅有普通应答的空间时为 0x0A 空转。
            linkService().resume(entry.handle, nowMs);
            if (linkService().paused(entry.handle)) {
                continue;
            }
        }
        if (entry.demuxReady) {
            if (spp_server_rx_ready(entry.handle)) {
                entry.drainPending = true;
            }
            if (entry.drainPending || (entry.rxOffset < entry.rxSize)) {
                ready = true;
            }
        }
    }
    return ready;
}

void BtLinkModule::wait(uint32_t maxMs) noexcept
{
    round_start_ms_ = rtos::nowMs();
    if (!service_.has_value()) {
        return;
    }
    wake_task_.store(xTaskGetCurrentTaskHandle(), std::memory_order_release);
    // 保留进入等待前的 MQTT 唤醒，同时检查 SPP 队列与水平状态。
    const bool notified = ulTaskNotifyTake(pdTRUE, 0U) != 0U;
    if (!pollAndCheckReady(rtos::nowMs()) && !notified && (maxMs > 0U)) {
        if (!pollAndCheckReady(rtos::nowMs())) {
            // 防御性收窄等待上限至 50 ms（独立于当前 kLink idleWaitMs=20 配置，避免未来调大空闲等待时拖慢轮询）。
            const bool fastPoll = (pending_reset_ != PendingReset::kNone) || hasPendingTicket();
            const uint32_t boundedMs = fastPoll ? std::min(maxMs, kPhoneResetPollMs) : maxMs;
            const TickType_t ticks = pdMS_TO_TICKS(boundedMs);
            const TickType_t waitTicks = (ticks == 0U) ? 1U : ticks;
            static_cast<void>(ulTaskNotifyTake(pdTRUE, waitTicks));
            static_cast<void>(pollAndCheckReady(rtos::nowMs()));
        }
    }
    round_start_ms_ = rtos::nowMs();
}

namespace {
/** @brief P2 未显式设置时回读喇叭 0xB3 参数（只 QUERY，不 SET），无应答时有界重试。
 * @param tx: 蓝牙传输层。 @param now: 单调毫秒。 @note 仅 kLink。 */
void querySpeakerParams(core::Transport &tx, uint32_t now) noexcept
{
    auto &sp = speaker::s_state;
    if (sp.queried) {
        return;
    }
    const bool due = !sp.queryPending || (sp.retries < speaker::kMaxParamRetries &&
                                          now - sp.sentAtMs >= speaker::kParamRetryMs);
    if (!due || !speaker::send(tx, SPK_PARAMS, proto::msg_type::kQuery, {})) {
        return;
    }
    if (sp.queryPending) {
        ++sp.retries;
    }
    sp.queryPending = true;
    sp.sentAtMs = now;
    // 参数步骤已开始：之后 0x40 状态变化可立即补发（与 SET 路径一致）。
    if (!sp.configured) {
        core::s_speaker.force = true;
        sp.configured = true;
    }
}

/** @brief 同步外置喇叭 0xB3 提示参数；P2 显式设置时下发 SET 并在未获 ACK 时有界重试，
 * 否则改为回读喇叭参数（alarm_protocol.md §4.5）。两条路径都不阻断 0x40 推送。
 * @param tx: 蓝牙传输层。 @param data: 数据中心。 @param now: 单调毫秒。 @note 仅 kLink。 */
void syncSpeakerParams(core::Transport &tx, const data::DataCenter &data, uint32_t now) noexcept
{
    if (!data.speakerParamsExplicit.load(std::memory_order_acquire)) {
        querySpeakerParams(tx, now);
        return;
    }
    auto &sp = speaker::s_state;
    uint32_t revision{};
    const auto cfg = data.speakerParams.read(revision);
    const bool newRevision = !sp.configured || sp.sentRevision == 0U || revision != sp.sentRevision;
    const bool dueRetry = !newRevision && !sp.acked && sp.retries < speaker::kMaxParamRetries &&
                          now - sp.sentAtMs >= speaker::kParamRetryMs;
    if (!newRevision && !dueRetry) {
        return;
    }
    std::array<uint8_t, SPK_PARAMS_LEN> bytes{};
    if (spk_encode_params(&cfg, bytes.data(), bytes.size()) != 0U &&
        speaker::send(tx, SPK_PARAMS, proto::msg_type::kSet, bytes)) {
        if (newRevision) {
            sp.acked = false;
            sp.retries = 0U;
        } else {
            ++sp.retries;
        }
        core::s_speaker.force = true;
        sp.configured = true;
        sp.sentRevision = revision;
        sp.sentAtMs = now;
    }
}

/** @brief 喇叭会话断开后清零参数同步状态（回读值与 HELLO 身份保留供离线显示）。 @note 仅 kLink。 */
void resetSpeakerSession() noexcept
{
    auto &sp = speaker::s_state;
    sp.configured = false;
    sp.acked = false;
    sp.retries = 0U;
    sp.queried = false;
    sp.queryPending = false;
    sp.sentRevision = 0U;
}

/** @brief 填入心跳实时字段；无在线会话或尚无心跳时填未知值。
 * @param[out] snap: 快照。 @param online: 是否有在线 ALARM 会话。 @note 仅 kLink。 */
void fillSpeakerLive(SpeakerSnapshot &snap, bool online) noexcept
{
    const auto &sp = speaker::s_state;
    if (!online || !sp.heartbeatValid) {
        snap.battery = kSpeakerUnknown;
        snap.localState = kSpeakerUnknown;
        snap.powerFlags = kSpeakerUnknown;
        snap.heartbeatValid = false;
        snap.heartbeatMs = 0U;
        return;
    }
    snap.battery = sp.heartbeat.base.battery_pct;
    snap.localState = sp.heartbeat.base.local_state;
    // v1 报警器 [4] 为保留 0，只有 v2 会话才解释为供电标志。
    snap.powerFlags =
        snap.link == SpeakerLink::kOnlineV2 ? sp.heartbeat.power_flags : kSpeakerUnknown;
    snap.heartbeatValid = true;
    snap.heartbeatMs = sp.heartbeatMs;
}

/** @brief 填入 HELLO 身份（保留最近一次）与生效参数及来源（alarm_protocol.md §4.5）。
 * @param[out] snap: 快照。 @param data: 数据中心。 @note 仅 kLink。 */
void fillSpeakerConfig(SpeakerSnapshot &snap, const data::DataCenter &data) noexcept
{
    const auto &sp = speaker::s_state;
    if (sp.helloValid) {
        snap.proto = sp.hello.version;
        snap.caps = sp.hello.caps;
        snap.tones = sp.hello.tone_count;
        std::ranges::copy(sp.hello.fw, snap.fw.begin());
        std::ranges::copy(sp.hello.serial, snap.serial.begin());
        snap.identValid = sp.helloExtValid;
        if (sp.helloExtValid) {
            snap.provisioned = sp.helloExt.provisioned;
            std::ranges::copy(sp.helloExt.pn, snap.pn.begin());
            std::ranges::copy(sp.helloExt.hw, snap.hw.begin());
        } else {
            snap.provisioned = false;
            snap.pn = {};
            snap.hw = {};
        }
    }
    if (data.speakerParamsExplicit.load(std::memory_order_acquire)) {
        snap.params = data.speakerParams.read();
        const bool acked = snap.link == SpeakerLink::kOnlineV2 && sp.configured && sp.acked &&
                           sp.ackedRevision == sp.sentRevision;
        snap.paramsSrc = acked ? SpeakerParamsSrc::kP2Acked : SpeakerParamsSrc::kP2Pending;
    } else if (sp.readbackValid) {
        snap.params = sp.readback;
        snap.paramsSrc = SpeakerParamsSrc::kSpeaker;
    } else {
        snap.params = data.speakerParams.read();
        snap.paramsSrc = SpeakerParamsSrc::kUnknown;
    }
}
} // namespace

void BtLinkModule::pollSpeaker(uint32_t now) noexcept
{
    if (!alarm_ || !transport_) {
        return;
    }
    const auto &alarm = *alarm_;
    auto &tx = *transport_;
    auto &ext = core::s_speaker;
    auto &sp = speaker::s_state;
    const auto fenceSnap = ctx().data.fenceAlarm.read();
    sp.slot = fenceSnap.hasAlarm ? fenceSnap.slot : UINT8_MAX;
    sp.sound = fenceSnap.hasAlarm ? fenceSnap.sound : UINT8_MAX;
    sp.audible = fenceSnap.audible;
    ext.silentFence = fenceSnap.hasAlarm && !fenceSnap.audible;
    sp.remote = ctx().data.remoteSpeaker.load(std::memory_order_relaxed);
    ext.remote = sp.remote;
    const bool overrideOn = alarm.isOverride();
    const bool remote = sp.remote && !overrideOn;
    const bool fenceOn = !overrideOn && alarm.level() != 0U && sp.audible;
    const bool ringing = remote || (overrideOn && alarm.level() != 0U) || fenceOn;
    if (ringing && !sp.ringing) {
        ++sp.event;
    }
    sp.ringing = ringing;
    uint8_t events = ctx().data.speakerEventMask.exchange(0U, std::memory_order_acq_rel);
    const bool pairing = pairStatus(now).remainingMs != 0U;
    if (!ext.peer) {
        resetSpeakerSession();
        sp.pairing = pairing;
        publishSpeakerStatus(now);
        return;
    }
    if (pairing && !sp.pairing) {
        events |= speaker_ctrl::kBitPairing;
    }
    while (const uint8_t event = speaker_ctrl::popNext(events)) {
        speaker::control(tx, event);
    }
    for (const auto &entry : sessions_) {
        if (entry.used && entry.handle == *ext.peer && !sp.removed &&
            std::ranges::find(link_manager_.whitelist(), entry.addr) ==
                link_manager_.whitelist().end()) {
            speaker::control(tx, speaker_ctrl::kEventRemoved);
            sp.removed = true;
        }
    }
    syncSpeakerParams(tx, ctx().data, now);
    const std::array<uint8_t, speaker::kSnapshotBytes> snapshot{
        alarm.state(),
        alarm.level(),
        static_cast<uint8_t>(overrideOn), // 布尔值范围 0..1。
        static_cast<uint8_t>(remote),     // 布尔值范围 0..1。
        static_cast<uint8_t>(sp.audible), // 布尔值范围 0..1。
        sp.sound};
    if (sp.configured && snapshot != sp.previous) {
        ext.force = true;
        sp.previous = snapshot;
    }
    publishSpeakerStatus(now);
    sp.pairing = pairing;
}

void BtLinkModule::publishSpeakerStatus(uint32_t now) noexcept
{
    static_cast<void>(now);
    const auto &sp = speaker::s_state;
    const auto &ext = core::s_speaker;
    auto snap = ctx().data.speakerStatus.read();
    const auto previous = snap;
    // 同一时刻只有一台报警器在线（alarm_protocol.md §1）：取第一个 ALARM 角色会话。
    const auto online = std::ranges::find_if(sessions_, [this](const SessionEntry &entry) {
        return entry.used && link_manager_.role(entry.handle) == core::Role::kAlarm;
    });
    const bool isOnline = online != sessions_.end();
    if (isOnline) {
        snap.mac = online->addr;
        // 不能用 ext.active()：它检查的是最近一次路由帧的会话 current，手机发帧后会覆写 current。
        const bool v2 = ext.encode != nullptr && ext.peer == online->handle;
        snap.link = v2 ? SpeakerLink::kOnlineV2 : SpeakerLink::kOnlineV1;
    } else {
        const bool paired = !link_manager_.whitelist().empty() || snap.mac != core::BtAddr{};
        snap.link = paired ? SpeakerLink::kOffline : SpeakerLink::kNone;
        speaker::s_state.heartbeatValid = false;
    }
    fillSpeakerLive(snap, isOnline);
    fillSpeakerConfig(snap, ctx().data);
    const bool v2Online = snap.link == SpeakerLink::kOnlineV2;
    snap.level = v2Online ? sp.txLevel : 0U;
    snap.sound = v2Online ? sp.txSound : kSpeakerUnknown;
    if (!speaker_status::sameSnapshot(snap, previous)) {
        ctx().data.speakerStatus.write(snap);
    }
}

bool BtLinkModule::poll(uint32_t /*nowMs*/) noexcept
{
    pair_window_.setDefaultConfirm(ctx().data.pairPolicy.read().phone0x44Confirm);
    /* 先消费复位、SN 变更和白名单变化，再按真实时钟推进 tick。 */
    applyRtcmReset();
    syncDeviceSn();
    if (device_service_.has_value()) {
        auto &device = device_service_->info();
        const auto power = ctx().data.powerStatus.read();
        device.batteryPct = power.batteryPct;
        speaker::s_state.low = power.batteryLow;
        device.onBattery = !power.usbPresent;
        device.simReady = phoneSimReady(ctx().data.netConfig.read(), ctx().data.netStatus.read());
    }
    collectWhitelistDirty();
    const uint32_t now = rtos::nowMs();
    ca::expire(now);
    applyPowerScanMode(now);
#if RTK_GNSS_ENABLED
    syncGnssInfo(now);
#endif
    pollSpeaker(now);
    if (core::s_speaker.force || now - last_tick_ms_ >= kTickPeriodMs) {
        last_tick_ms_ = now;
        linkService().tick(now);
    } else {
        linkService().pollDeferred(now);
    }
    for (const auto &entry : sessions_) {
        if (entry.used) {
            linkService().resume(entry.handle, now);
        }
    }
    /* 按预算接收并直推 RTCM，再同步 PHONE 拉取源，最后发布链路统计。 */
    drainRx(round_start_ms_);
    collectWhitelistDirty();
    syncStream();
#if RTK_GNSS_ENABLED
    rtcm_snapshot_.baseTxFrames =
        base_rtcm_frames_.load(std::memory_order_relaxed) - base_rtcm_frames_base_;
    rtcm_snapshot_.baseTxBytes =
        base_rtcm_bytes_.load(std::memory_order_relaxed) - base_rtcm_bytes_base_;
    rtcm_snapshot_.baseTxDrop = ctx().data.baseRtcmRing.dropFrames() - base_rtcm_ring_drop_base_;
#endif
    publishLink(rtos::nowMs());
    pollPhoneReset(rtos::nowMs());
    // 自投递给同执行器 StorageModule 的设置凭据在途时立即返回 true，促使其在下一轮即刻出队；
    // 跨执行器 kIo 凭据（PPP/星座）不在本队列，避免 kLink 空转。
    bool pending = hasPendingTicket(true);
    for (const auto &entry : sessions_) {
        pending =
            pending || (entry.used && entry.demuxReady && !linkService().paused(entry.handle) &&
                        (entry.drainPending || entry.rxOffset < entry.rxSize));
    }
    return pending;
}

void BtLinkModule::onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    result.status = fw::Result::kOk;
    if (cmd.argLen > cmd.args.size()) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    /* 校验长度后按动词调用具名处理函数。 */
    // verb 来源为 uint8_t，LinkVerb 底层类型相同；未知值由 default 拒绝。
    switch (static_cast<LinkVerb>(cmd.verb)) {
    case LinkVerb::kSpeakerTest: {
        spk_test_t test{};
        if (!spk_decode_test(cmd.args.data(), cmd.argLen, &test) || test.tone >= 4U) {
            result.status = fw::Result::kInvalidArg;
        } else if (!transport_ || !speaker::send(*transport_, SPK_TEST, proto::msg_type::kSet,
                                                 std::span{cmd.args}.first(SPK_TEST_LEN))) {
            result.status = fw::Result::kInvalidState;
        }
        break;
    }
    case LinkVerb::kAlarmSet:
        setAlarm(cmd, result);
        break;
    case LinkVerb::kAlarmClear:
        if (!alarm_.has_value()) {
            alarm_.emplace();
        }
        alarm_->clearOverride();
        break;
    case LinkVerb::kPair:
        openPairing(cmd, result);
        break;
    case LinkVerb::kPairClose:
        core::closePairWindow(pair_window_, rtos::nowMs());
        break;
    case LinkVerb::kWhitelistClear:
        clearWhitelist(result);
        break;
    case LinkVerb::kWhitelistAdd:
        editWhitelist(cmd, true, result);
        break;
    case LinkVerb::kWhitelistDel:
        editWhitelist(cmd, false, result);
        break;
    default:
        result.status = fw::Result::kInvalidArg;
        break;
    }
}
} // namespace app
