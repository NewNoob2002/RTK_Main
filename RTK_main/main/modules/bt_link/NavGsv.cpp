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
constexpr char kHex[] = "0123456789ABCDEF";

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
    constexpr size_t kTailBytes = 5U;
    // 头至多 17 字节，卫星块至多 16 字节（3、4、5、4），尾 5 字节。
    std::array<char, 17U + kSatsPerSentence * 16U + kTailBytes> sentence{};
    char *next = sentence.data();
    char *const tailLimit = sentence.data() + sentence.size() - kTailBytes;
    const auto append = [&next, tailLimit](char value) {
        if (next == tailLimit) {
            return false;
        }
        *next++ = value;
        return true;
    };
    const auto numberField = [&next, tailLimit, &append](auto value) {
        if (!append(',')) {
            return false;
        }
        const auto field = std::to_chars(next, tailLimit, value);
        next = field.ptr;
        return field.ec == std::errc{};
    };
    *next++ = '$';
    *next++ = 'G';
    *next++ = talker;
    *next++ = 'G';
    *next++ = 'S';
    *next++ = 'V';
    if (!numberField(total) || !numberField(number)) {
        return 0U;
    }
    if (count < 10U) {
        // 0..9 对应一个 ASCII 数字。
        if (!append(',') || !append('0') || !append(static_cast<char>('0' + count))) {
            return 0U;
        }
    } else if (!numberField(count)) {
        return 0U;
    }
    for (const auto *sat : sats) {
        if (!numberField(sat->prn) || !numberField(sat->elevDeg) || !numberField(sat->azimDeg)) {
            return 0U;
        }
        // NMEA 的空 SNR 表示未跟踪。
        if (!(sat->snrDbhz == 0U ? append(',') : numberField(sat->snrDbhz))) {
            return 0U;
        }
    }
    uint8_t checksum = 0U;
    for (const char *c = sentence.data() + 1; c != next; ++c) {
        checksum ^= static_cast<uint8_t>(*c); // 仅包含 ASCII 字符。
    }
    *next++ = '*';
    *next++ = kHex[checksum >> 4U];
    *next++ = kHex[checksum & 0x0FU];
    *next++ = '\r';
    *next++ = '\n';
    const auto len = static_cast<size_t>(next - sentence.data()); // 指针差非负且不超过句缓冲。
    if (len > out.size()) {
        return 0U;
    }
    std::copy_n(sentence.data(), len, out.data());
    return len;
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
