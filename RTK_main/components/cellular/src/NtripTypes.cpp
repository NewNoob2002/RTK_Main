// NTRIP 配置与手机报文布局实现（ADR-0021 §2.6，N2）。
#include "cellular/NtripTypes.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace cellular {
namespace {

constexpr uint32_t kDecimal = 10U;
constexpr uint32_t kHundred = 100U;
constexpr uint32_t kOctetMax = std::numeric_limits<uint8_t>::max();
constexpr size_t kOctetDigits = 3U;
constexpr size_t kLastV4Octet = 3U;
constexpr size_t kMaxV4Text = 15U;
constexpr size_t kLastPortByte = 3U;
constexpr size_t kBitsPerByte = 8U;

constexpr size_t kPhoneEnableOfs = 1U;
constexpr size_t kPhoneDomainOfs = 8U;
constexpr size_t kPhoneDomainLen = 32U;
constexpr size_t kPhoneIpOfs = 40U;
constexpr size_t kPhonePortOfs = 56U;
constexpr size_t kPhoneUserOfs = 60U;
constexpr size_t kPhonePassOfs = 76U;
constexpr size_t kPhoneMountOfs = 92U;
constexpr size_t kPhoneStatusOfs = 108U;
constexpr size_t kPhoneMinSetLen = 109U;

// 0x12 v1 扩展内偏移（相对 112）。
constexpr size_t kExtVerOfs = 0U;
constexpr size_t kExtTlsOfs = 1U;
constexpr size_t kExtTlsStateOfs = 2U;
constexpr size_t kExtCaFlagsOfs = 3U;
constexpr size_t kExtCaStateOfs = 4U;
constexpr size_t kExtConnStateOfs = 5U;
constexpr size_t kExtConnErrorOfs = 6U;
constexpr size_t kExtCodeOfs = 7U;
constexpr size_t kExtRev2Ofs = 9U;
constexpr size_t kExtGgaOfs = 10U;
constexpr size_t kExtSourceOfs = 11U;
constexpr uint8_t kCaCustomBit = 1U;
constexpr uint8_t kCaReservedBits = 0xFEU; // ca_flags 除 bit0 外须为 0。
constexpr uint16_t kHttpClientError = 400U;
constexpr uint16_t kHttpServerError = 500U;
constexpr uint16_t kHttpMaxCode = 599U;

/**
 * @brief 读取 0/1/0xFF 开关
 * @param raw: 报文字节
 * @param keep: 0xFF 时保持的原值
 * @param[out] out: 结果
 * @retval false 取值非法
 */
bool keepFlag(uint8_t raw, bool keep, bool &out) noexcept
{
    if (raw == kNtripPhoneKeep) {
        out = keep;
        return true;
    }
    if (raw > 1U) {
        return false;
    }
    out = raw != 0U;
    return true;
}

/**
 * @brief 把 NtripError 映射为 0x12 v1 conn_error
 * @param in: 会话快照
 * @retval conn_error 编号
 */
uint8_t phoneConnError(const NtripPhoneLinkInput &in) noexcept
{
    namespace err = ntrip_conn_error;
    switch (in.error) {
    case NtripError::kNone:
        return err::kNone;
    case NtripError::kLink:
        return in.netReady ? err::kLinkOrTls : err::kNet;
    case NtripError::kTimeout:
        return err::kTimeout;
    case NtripError::kAuth:
        return err::kAuth;
    case NtripError::kNotFound:
        return err::kRejected;
    case NtripError::kResponse:
        if (ntripAuthRejected(in.casterCode)) {
            return err::kAuth;
        }
        if (in.casterCode >= kHttpServerError && in.casterCode <= kHttpMaxCode) {
            return err::kServer;
        }
        return (in.casterCode >= kHttpClientError && in.casterCode < kHttpServerError)
                   ? err::kRejected
                   : err::kOther;
    case NtripError::kTlsCa:
        return err::kNoCa;
    case NtripError::kTlsSetup:
    case NtripError::kTlsHandshake:
        return err::kLinkOrTls;
    default:
        return err::kOther;
    }
}

/**
 * @brief 读取固定宽度文本字段（到首个 0 或字段尾）
 * @param bytes: 报文
 * @param ofs: 字段起始
 * @param width: 字段宽度
 * @retval 去尾部 0 的文本视图
 * @note 纯函数。
 */
std::string_view fieldText(std::span<const uint8_t> bytes, size_t ofs, size_t width) noexcept
{
    const auto view = bytes.subspan(ofs, width);
    const auto end = std::find(view.begin(), view.end(), 0U);
    // uint8_t 与 char 的对象表示相同，文本按只读字节视图解释。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return {reinterpret_cast<const char *>(view.data()), static_cast<size_t>(end - view.begin())};
}

/**
 * @brief 把文本写入固定宽度字段（剩余补 0）
 * @param text: 文本
 * @param[out] bytes: 报文
 * @param ofs: 字段起始
 * @param width: 字段宽度
 * @note 超过字段宽度时仅回传前缀。
 */
void putField(std::string_view text, std::span<uint8_t> bytes, size_t ofs, size_t width) noexcept
{
    std::copy_n(text.begin(), std::min(width, text.size()),
                bytes.begin() + static_cast<std::ptrdiff_t>(ofs));
}

/**
 * @brief 判断 0x12 的 IP 字段是否有效（排除 0.0.0.x 与 255.255.255.x）
 * @param bytes: 4 字节 IPv4
 * @retval true 可作为主机地址
 * @note 纯函数。
 */
bool validPhoneIp(std::span<const uint8_t> bytes) noexcept
{
    const bool zeroPrefix = (bytes[0U] == 0U) && (bytes[1U] == 0U) && (bytes[2U] == 0U);
    const bool bcastPrefix = (bytes[0U] == 255U) && (bytes[1U] == 255U) && (bytes[2U] == 255U);
    return !zeroPrefix && !bcastPrefix;
}

/**
 * @brief 把 4 字节 IPv4 格式化为点分十进制
 * @param bytes: 4 字节
 * @param[out] out: 至少 16 B
 * @retval 文本视图
 * @note 纯函数。
 */
std::string_view formatIp(std::span<const uint8_t> bytes, std::span<char, 16U> out) noexcept
{
    size_t pos = 0U;
    for (size_t i = 0U; i < 4U; ++i) {
        const uint8_t value = bytes[i];
        if (value >= kHundred) {
            out[pos++] = static_cast<char>('0' + (value / kHundred));
        }
        if (value >= kDecimal) {
            out[pos++] = static_cast<char>('0' + ((value / kDecimal) % kDecimal));
        }
        out[pos++] = static_cast<char>('0' + (value % kDecimal));
        if (i != kLastV4Octet) {
            out[pos++] = '.';
        }
    }
    out[pos] = '\0';
    return {out.data(), pos};
}

/**
 * @brief 合并手机定宽文本，原样回写截断前缀时保留完整配置。
 * @param text: 已校验的字段。
 * @param width: 线路宽度，小于目标缓冲容量。
 * @param[in,out] current: 当前配置文本。
 * @note 仅解码本地副本，不分配堆。
 */
void mergePhoneText(std::string_view text, size_t width, std::span<char> current) noexcept
{
    if (text.size() == width && current[width] != '\0' &&
        std::ranges::equal(text, current.first(width))) {
        return;
    }
    std::ranges::fill(current, '\0');
    std::ranges::copy(text, current.begin());
}

} // namespace

bool validNtripText(std::string_view text, size_t maxChars) noexcept
{
    if (text.size() > maxChars) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](char ch) {
        const auto byte = static_cast<uint8_t>(ch);
        return (byte >= '!') && (byte <= '~');
    });
}

bool parseIpv4Text(std::string_view text) noexcept
{
    if (text.empty() || (text.size() > kMaxV4Text)) {
        return false;
    }
    size_t octets = 0U;
    size_t pos = 0U;
    while (pos < text.size()) {
        const size_t dot = text.find('.', pos);
        const size_t end = (dot == std::string_view::npos) ? text.size() : dot;
        auto part = text;
        part.remove_prefix(pos);
        part.remove_suffix(text.size() - end);
        if (part.empty() || (part.size() > kOctetDigits) ||
            ((part.size() > 1U) && (part.front() == '0'))) {
            return false;
        }
        uint32_t value = 0U;
        for (const char ch : part) {
            if ((ch < '0') || (ch > '9')) {
                return false;
            }
            value = (value * kDecimal) + static_cast<uint32_t>(ch - '0');
        }
        if (value > kOctetMax) {
            return false;
        }
        ++octets;
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1U;
        if (pos >= text.size()) {
            return false;
        }
    }
    return octets == 4U;
}

bool writeIpv4Text(std::string_view text, std::span<uint8_t, 4U> out) noexcept
{
    if (!parseIpv4Text(text)) {
        return false;
    }
    size_t octet = 0U;
    size_t pos = 0U;
    while ((pos < text.size()) && (octet < 4U)) {
        const size_t dot = text.find('.', pos);
        const size_t end = (dot == std::string_view::npos) ? text.size() : dot;
        uint32_t value = 0U;
        for (size_t i = pos; i < end; ++i) {
            value = (value * kDecimal) + static_cast<uint32_t>(text[i] - '0');
        }
        out[octet++] = static_cast<uint8_t>(value);
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1U;
    }
    return octet == 4U;
}

NtripPhoneError decodeNtripPhoneConfig(std::span<const uint8_t> in, NtripConfig &out) noexcept
{
    if ((in.size() < kPhoneMinSetLen) || (in.size() > kNtripPhoneBytes)) {
        return NtripPhoneError::kLength;
    }
    if (in[kPhoneEnableOfs] > 1U) {
        return NtripPhoneError::kValue;
    }
    const std::string_view domain = fieldText(in, kPhoneDomainOfs, kPhoneDomainLen);
    const std::string_view user = fieldText(in, kPhoneUserOfs, kNtripPhoneFieldBytes);
    const std::string_view pass = fieldText(in, kPhonePassOfs, kNtripPhoneFieldBytes);
    const std::string_view mount = fieldText(in, kPhoneMountOfs, kNtripPhoneFieldBytes);
    if (!validNtripText(domain, kNtripHostBytes - 1U) ||
        !validNtripText(user, kNtripNameBytes - 1U) ||
        !validNtripText(pass, kNtripNameBytes - 1U) ||
        !validNtripText(mount, kNtripNameBytes - 1U)) {
        return NtripPhoneError::kValue;
    }
    // 旧固件用 memcpy 读写 int32，端口按小端解释。
    const uint32_t rawPort = static_cast<uint32_t>(in[kPhonePortOfs]) |
                             (static_cast<uint32_t>(in[kPhonePortOfs + 1U]) << 8U) |
                             (static_cast<uint32_t>(in[kPhonePortOfs + 2U]) << 16U) |
                             (static_cast<uint32_t>(in[kPhonePortOfs + kLastPortByte]) << 24U);
    uint16_t port = kNtripDefaultPort;
    if (rawPort != 0U) {
        if (rawPort > std::numeric_limits<uint16_t>::max()) {
            return NtripPhoneError::kValue;
        }
        port = static_cast<uint16_t>(rawPort);
    }
    const auto ipBytes = in.subspan(kPhoneIpOfs, 4U);
    std::array<char, 16U> ipText{};
    const auto host = validPhoneIp(ipBytes) ? formatIp(ipBytes, ipText) : domain;
    if (host.empty() && in[kPhoneEnableOfs] != 0U) {
        return NtripPhoneError::kValue;
    }
    // 全部校验完成后原地合并，旧布局未携带的扩展位继续沿用当前值。
    out.enable = in[kPhoneEnableOfs] != 0U;
    out.port = port;
    mergePhoneText(host, kPhoneDomainLen, out.host);
    mergePhoneText(mount, kNtripPhoneFieldBytes, out.mount);
    const auto keepCredential = [in](size_t offset) noexcept {
        return std::ranges::all_of(in.subspan(offset, kNtripPhoneFieldBytes),
                                   [](uint8_t b) { return b == 0U; });
    };
    if (!keepCredential(kPhoneUserOfs)) {
        mergePhoneText(user, kNtripPhoneFieldBytes, out.user);
    }
    if (!keepCredential(kPhonePassOfs)) {
        mergePhoneText(pass, kNtripPhoneFieldBytes, out.pass);
    }
    return NtripPhoneError::kOk;
}

void encodeNtripPhoneConfig(const NtripConfig &cfg, uint8_t status,
                            std::span<uint8_t, kNtripPhoneBytes> out) noexcept
{
    std::fill(out.begin(), out.end(), 0U);
    out[kPhoneEnableOfs] = cfg.enable ? 1U : 0U;
    const std::string_view host{cfg.host.data(), strnlen(cfg.host.data(), cfg.host.size())};
    std::array<uint8_t, 4U> ip{};
    const bool hostIsIp = writeIpv4Text(host, ip) && validPhoneIp(ip);
    if (hostIsIp) {
        std::copy(ip.begin(), ip.end(), out.begin() + kPhoneIpOfs);
    }
    putField(host, out, kPhoneDomainOfs, kPhoneDomainLen);
    out[kPhonePortOfs] = static_cast<uint8_t>(static_cast<uint32_t>(cfg.port) & kOctetMax);
    out[kPhonePortOfs + 1U] = static_cast<uint8_t>(static_cast<uint32_t>(cfg.port) >> kBitsPerByte);
    out[kPhonePortOfs + 2U] = 0U;
    out[kPhonePortOfs + kLastPortByte] = 0U;
    const auto textOf = [](const auto &field) noexcept {
        return std::string_view{field.data(), strnlen(field.data(), field.size())};
    };
    if (const auto text = textOf(cfg.user); text.size() <= kNtripPhoneFieldBytes) {
        putField(text, out, kPhoneUserOfs, kNtripPhoneFieldBytes);
    }
    // 回填旧固件的密码字段，避免 Nav 原样保存查询结果时清空密码。
    if (const auto text = textOf(cfg.pass); text.size() <= kNtripPhoneFieldBytes) {
        putField(text, out, kPhonePassOfs, kNtripPhoneFieldBytes);
    }
    putField(textOf(cfg.mount), out, kPhoneMountOfs, kNtripPhoneFieldBytes);
    out[kPhoneStatusOfs] = status;
}

uint8_t ntripPhoneStatus(NtripState state) noexcept
{
    // Nav 0x12 查询只使用 0（opening）和 1（open）。
    return (state == NtripState::kStreaming) ? 1U : 0U;
}

NtripPhoneLinkStatus ntripPhoneLinkStatus(const NtripPhoneLinkInput &in) noexcept
{
    NtripPhoneLinkStatus out{.casterCode = in.casterCode};
    const bool tlsError = in.error == NtripError::kTlsCa || in.error == NtripError::kTlsSetup ||
                          in.error == NtripError::kTlsHandshake;
    switch (in.state) {
    case NtripState::kIdle:
        out.connState = (in.wanted && in.netEnabled && !in.netReady) ? ntrip_conn_state::kWaitNet
                                                                     : ntrip_conn_state::kIdle;
        break;
    case NtripState::kConnecting:
        out.connState = in.netReady ? ntrip_conn_state::kConnecting : ntrip_conn_state::kWaitNet;
        if (in.tls && in.netReady) {
            out.tlsState = ntrip_tls_state::kHandshake;
        }
        break;
    case NtripState::kRequesting:
    case NtripState::kFetchingTable:
        out.connState = ntrip_conn_state::kRequesting;
        break;
    case NtripState::kStreaming:
        out.connState = ntrip_conn_state::kStreaming;
        break;
    case NtripState::kError:
        out.connState = ntrip_conn_state::kFailed;
        out.connError = phoneConnError(in);
        break;
    default:
        break;
    }
    if (in.tls && (in.state == NtripState::kRequesting || in.state == NtripState::kStreaming ||
                   in.state == NtripState::kFetchingTable ||
                   (in.state == NtripState::kError && !tlsError && in.casterCode != 0U))) {
        out.tlsState = ntrip_tls_state::kEstablished; // 收到过 caster 应答即说明握手已完成。
    }
    if (in.tls && in.state == NtripState::kError && tlsError) {
        out.tlsState = ntrip_tls_state::kFailed;
    }
    return out;
}

NtripPhoneError decodeNtripPhoneExt(std::span<const uint8_t> in, NtripConfig &cfg) noexcept
{
    if (in.size() != kNtripPhoneV1Bytes ||
        in[kNtripPhoneBytes + kExtVerOfs] != kNtripPhoneExtVersion) {
        return NtripPhoneError::kLength;
    }
    const auto ext = in.subspan(kNtripPhoneBytes);
    bool tls = false;
    bool rev2 = false;
    const uint8_t caFlags = ext[kExtCaFlagsOfs];
    if (!keepFlag(ext[kExtTlsOfs], cfg.tls, tls) || !keepFlag(ext[kExtRev2Ofs], cfg.rev2, rev2) ||
        (caFlags != kNtripPhoneKeep && (caFlags & kCaReservedBits) != 0U)) {
        return NtripPhoneError::kValue;
    }
    const uint8_t gga = ext[kExtGgaOfs];
    const uint8_t source = ext[kExtSourceOfs];
    // RtcmSourceMode 底层类型为 uint8_t，转换无损。
    constexpr auto kLastSource = static_cast<uint8_t>(RtcmSourceMode::kNtrip);
    if ((gga != kNtripPhoneKeep && gga > kNtripMaxGgaSeconds) ||
        (source != kNtripPhoneKeep && source > kLastSource)) {
        return NtripPhoneError::kValue;
    }
    cfg.tls = tls;
    cfg.rev2 = rev2;
    if (caFlags != kNtripPhoneKeep) {
        cfg.caCustom = (caFlags & kCaCustomBit) != 0U;
    }
    if (gga != kNtripPhoneKeep) {
        cfg.ggaIntervalS = gga;
    }
    if (source != kNtripPhoneKeep) {
        cfg.source = static_cast<RtcmSourceMode>(source); // 已校验 0..2。
    }
    return NtripPhoneError::kOk;
}

void encodeNtripPhoneExt(const NtripConfig &cfg, uint8_t caState,
                         const NtripPhoneLinkStatus &status,
                         std::span<uint8_t, kNtripPhoneExtBytes> out) noexcept
{
    std::fill(out.begin(), out.end(), 0U);
    out[kExtVerOfs] = kNtripPhoneExtVersion;
    out[kExtTlsOfs] = cfg.tls ? 1U : 0U;
    out[kExtTlsStateOfs] = (cfg.tls || status.connError == ntrip_conn_error::kNoCa)
                               ? status.tlsState
                               : ntrip_tls_state::kIdle;
    out[kExtCaFlagsOfs] = cfg.caCustom ? kCaCustomBit : 0U;
    out[kExtCaStateOfs] = caState;
    out[kExtConnStateOfs] = status.connState;
    out[kExtConnErrorOfs] = status.connError;
    // u16 LE 拆字节：低字节已按 0xFF 掩码，高字节为 u16 右移 8 位，均在 0..255。
    out[kExtCodeOfs] = static_cast<uint8_t>(status.casterCode & kOctetMax);
    // 同上，u16 >> 8 不超过 255。
    out[kExtCodeOfs + 1U] = static_cast<uint8_t>(status.casterCode >> kBitsPerByte);
    out[kExtRev2Ofs] = cfg.rev2 ? 1U : 0U;
    out[kExtGgaOfs] = cfg.ggaIntervalS;
    // RtcmSourceMode 底层类型为 uint8_t。
    out[kExtSourceOfs] = static_cast<uint8_t>(cfg.source);
}

size_t encodeNtripMounts(std::span<const NtripMountName> mounts, std::span<uint8_t> out) noexcept
{
    const size_t count = std::min(mounts.size(), kNtripMountCount);
    const size_t need = kNtripMountReplyPrefix + (count * kNtripMountBytes);
    if (out.size() < need) {
        return 0U;
    }
    std::fill_n(out.begin(), kNtripMountReplyPrefix, 0U);
    out[0U] = 1U;
    out[1U] = static_cast<uint8_t>(count); // count 已限制为最多 32。
    auto dst = out.subspan(kNtripMountReplyPrefix);
    for (const auto &name : mounts.first(count)) {
        std::copy(name.begin(), name.end(), dst.begin());
        dst = dst.subspan(name.size());
    }
    return need;
}

} // namespace cellular
