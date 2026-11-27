// 按已发布的卫星表重建 Nav GSV 语句。
// 纯函数，无分配、不阻塞。调用者独占输出缓冲。
#include "modules/bt_link/NavGsv.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <string_view>

namespace app {
namespace {

constexpr size_t kSatsPerSentence = 4U;
constexpr std::string_view kTalkerSuffixes = "PLABQI";
constexpr std::string_view kHex = "0123456789ABCDEF";
constexpr unsigned kHexBase = 16U;
constexpr size_t kMaxHeaderBytes = 17U;
constexpr size_t kMaxSatBytes = 16U;

/**
 * @brief 把逗号和一个十进制字段追加到 GSV 句体。
 * @param[in,out] body: 句体缓冲。
 * @param[in,out] len: 已写字节数。
 * @param value: 要写入的有符号整数。
 * @param pad: 单数字段补前导零，用于 inview。
 * @retval 是否追加成功。
 */
bool appendDecimal(std::span<char> body, size_t &len, int32_t value, bool pad = false) noexcept
{
    std::array<char, sizeof("-2147483648") - 1U> digits{};
    const auto field = std::to_chars(digits.begin(), digits.end(), value);
    if (field.ec != std::errc{}) {
        return false;
    }
    const auto count = static_cast<size_t>(field.ptr - digits.begin()); // 差值在缓冲内且非负。
    const bool addZero = pad && (count == 1U);
    if (1U + count + addZero > body.size() - len) {
        return false;
    }
    body[len++] = ',';
    if (addZero) {
        body[len++] = '0';
    }
    std::copy_n(digits.begin(), count, body.subspan(len).begin());
    len += count;
    return true;
}

/**
 * @brief 把一条完整 GSV 语句写入输出。
 * @param talker: G 开头的 talker 的第二个字符。
 * @param total: 本组句数。
 * @param number: 本句序号，从 1 起。
 * @param count: 本组卫星数。
 * @param sats: 本句卫星，至多四颗。
 * @param[out] out: 输出缓冲。
 * @retval 句长，容量不足返回 0。
 */
size_t writeSentence(char talker, size_t total, size_t number, size_t count,
                     std::span<const gnss::SatInfo *const> sats, std::span<uint8_t> out) noexcept
{
    std::array<char, kMaxHeaderBytes + kSatsPerSentence * kMaxSatBytes> body{'$', 'G', talker,
                                                                             'G', 'S', 'V'};
    size_t len = sizeof("$GxGSV") - 1U;
    // 句数、序号和卫星数都不超过 gnss::kMaxSats，转成 int32_t 无损。
    if (!appendDecimal(body, len, static_cast<int32_t>(total)) ||
        !appendDecimal(body, len, static_cast<int32_t>(number)) ||
        !appendDecimal(body, len, static_cast<int32_t>(count), true)) {
        return 0U;
    }
    for (const auto *sat : sats) {
        if (!appendDecimal(body, len, sat->prn) || !appendDecimal(body, len, sat->elevDeg) ||
            !appendDecimal(body, len, sat->azimDeg)) {
            return 0U;
        }
        if (sat->snrDbhz == 0U) {
            if (len == body.size()) {
                return 0U;
            }
            body[len++] = ','; // NMEA 的空 SNR 表示未跟踪。
        } else if (!appendDecimal(body, len, sat->snrDbhz)) {
            return 0U;
        }
    }
    const auto written = std::span{body}.first(len);
    uint8_t checksum = 0U;
    for (const char ch : written.subspan(1U)) {
        checksum ^= static_cast<uint8_t>(ch); // 仅包含 ASCII 字符。
    }
    const std::array tail{'*', kHex[checksum / kHexBase], kHex[checksum % kHexBase], '\r', '\n'};
    if (len + tail.size() > out.size()) {
        return 0U;
    }
    std::ranges::copy(written, out.begin());
    std::ranges::copy(tail, out.subspan(len).begin());
    return len + tail.size();
}

/**
 * @brief 尝试编码整组，容量不足时重试可装下的前缀并重算组头、校验和。
 * @param talker: G 开头的 talker 的第二个字符。
 * @param sats: 该星座全部卫星，按快照顺序。
 * @param[out] out: 输出缓冲。
 * @param[out] truncated: 是否缩短了本组。
 * @retval 整组有效字节数。
 */
size_t writeGroup(char talker, std::span<const gnss::SatInfo *const> sats, std::span<uint8_t> out,
                  bool &truncated) noexcept
{
    size_t count = sats.size();
    while (count > 0U) {
        const size_t total = (count + kSatsPerSentence - 1U) / kSatsPerSentence;
        size_t emitted = 0U;
        size_t length = 0U;
        for (size_t number = 1U; number <= total; ++number) {
            const size_t blocks = std::min(kSatsPerSentence, count - emitted);
            const size_t written = writeSentence(
                talker, total, number, count, sats.subspan(emitted, blocks), out.subspan(length));
            if (written == 0U) {
                break;
            }
            emitted += blocks;
            length += written;
        }
        if (emitted == count) {
            return length;
        }
        truncated = true;
        // 总句数变短时，每句头部也可能变短。重试可用前缀，直到每句都装得下。
        const size_t maxPrevious = (total > 1U) ? (total - 1U) * kSatsPerSentence : 0U;
        count = std::min(count - 1U, std::max(emitted + kSatsPerSentence - 1U, maxPrevious));
    }
    return 0U;
}

} // namespace

size_t encodeNavGsv(const gnss::SatTable &table, std::span<uint8_t> out) noexcept
{
    const auto sats = std::span{table.sats}.first(std::min<size_t>(table.count, table.sats.size()));
    std::array<const gnss::SatInfo *, gnss::kMaxSats> group{};
    size_t length = 0U;
    bool hasSupported = false;
    for (size_t system = 0U; system < kTalkerSuffixes.size(); ++system) {
        size_t count = 0U;
        for (const auto &sat : sats) {
            if (static_cast<size_t>(sat.system) == system) {
                group[count++] = &sat;
            }
        }
        if (count > 0U) {
            hasSupported = true;
            bool truncated = false;
            length += writeGroup(kTalkerSuffixes[system], std::span{group}.first(count),
                                 out.subspan(length), truncated);
            if (truncated) {
                break;
            }
        }
    }
    return hasSupported ? length : writeSentence('P', 1U, 1U, 0U, {}, out);
}

} // namespace app
