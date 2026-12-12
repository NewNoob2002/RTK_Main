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
 * @note 纯函数；调用方保证 text.size() <= width。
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

/** @brief 0x12 全零凭证表示保留当前值。
 * @param in: 手机报文。 @param offset: 字段偏移。 @param text: 已校验的字段。
 * @param current: 当前凭证。 @retval 合并后的凭证。 @note 纯函数。 */
auto phoneCredential(std::span<const uint8_t> in, size_t offset, std::string_view text,
                     const std::array<char, kNtripCredBytes> &current) noexcept
{
    if (std::ranges::all_of(in.subspan(offset, kNtripPhoneFieldBytes),
                            [](uint8_t b) { return b == 0U; })) {
        return current;
    }
    std::array<char, kNtripCredBytes> value{};
    std::ranges::copy(text, value.begin());
    return value;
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
    std::array<char, kNtripHostBytes> host{};
    const auto ipBytes = in.subspan(kPhoneIpOfs, 4U);
    const std::span<char, 16U> ipText{host.data(), 16U};
    if (validPhoneIp(ipBytes)) {
        const auto text = formatIp(ipBytes, ipText);
        std::copy(text.begin(), text.end(), host.begin());
    } else {
        std::copy(domain.begin(), domain.end(), host.begin());
    }
    if ((host[0] == '\0') && (in[kPhoneEnableOfs] != 0U)) {
        return NtripPhoneError::kValue;
    }
    NtripConfig cfg{};
    cfg.enable = in[kPhoneEnableOfs] != 0U;
    cfg.host = host;
    cfg.port = port;
    std::copy(mount.begin(), mount.end(), cfg.mount.begin());
    cfg.user = phoneCredential(in, kPhoneUserOfs, user, out.user);
    cfg.pass = phoneCredential(in, kPhonePassOfs, pass, out.pass);
    out = cfg;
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
