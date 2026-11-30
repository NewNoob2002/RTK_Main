// 可选 CM680 Nav GST 转发改写，输入为已校验的原始 GST。
// 调用方独占缓冲，仅任务上下文调用。无堆。
#include "BestPos.hpp"

#include <algorithm>
#include <string_view>

#include "AsciiCmd.hpp"

namespace gnss::bestpos {
namespace {

constexpr uint32_t kMmPerMeter = 1000U;
constexpr size_t kTalkerEnd = 3U; // '$' 与两字节 talker 之后
constexpr std::array<uint8_t, 4> kGstTag{'G', 'S', 'T', ','};
constexpr size_t kGstPrefixLength = kTalkerEnd + kGstTag.size();
constexpr size_t kPrefixCommas = 6U; // '$..GST,utc,rms,major,minor,orient,'
constexpr size_t kGstCommas = kPrefixCommas + kAxisCount - 1U;

/**
 * @brief 追加一项米制标准差，固定三位小数。
 * @param[out] decimals: 三个标准差的临时输出。
 * @param mm: 轴标准差（毫米）。
 * @retval true 已写入，false 缓冲空间不足。
 */
bool appendSigma(CmdBuf &decimals, uint32_t mm) noexcept
{
    const uint32_t whole = mm / kMmPerMeter;
    if (whole == 0U ? !decimals.append("0") : !ascii::appendUint(decimals, whole)) {
        return false;
    }
    // [1000,1999] 始终占四位。首位写成小数点，保留三位前导零。
    const size_t decimalPoint = decimals.len;
    if (!ascii::appendUint(decimals, kMmPerMeter + mm % kMmPerMeter)) {
        return false;
    }
    decimals.data[decimalPoint] = '.';
    return true;
}

} // namespace

size_t rewriteGst(std::span<const uint8_t> frame, const std::array<uint32_t, kAxisCount> &axisMm,
                  std::span<uint8_t> out) noexcept
{
    if (frame.size() < kGstPrefixLength + ascii::kTailBytes || frame.front() != '$' ||
        !std::ranges::equal(frame.subspan(kTalkerEnd, kGstTag.size()), kGstTag) ||
        frame[frame.size() - ascii::kTailBytes] != '*') {
        return 0U;
    }
    const auto body = frame.first(frame.size() - ascii::kTailBytes);
    size_t prefixBytes = 0U;
    size_t commas = 0U;
    for (size_t i = 0U; i < body.size(); ++i) {
        if (body[i] == ',' && ++commas == kPrefixCommas) {
            prefixBytes = i + 1U;
        }
    }
    if (commas != kGstCommas || prefixBytes > out.size()) {
        return 0U;
    }

    CmdBuf decimals{};
    const auto [lat, lon, alt] = axisMm;
    if (!appendSigma(decimals, lat) || !decimals.append(",") || !appendSigma(decimals, lon) ||
        !decimals.append(",") || !appendSigma(decimals, alt) ||
        out.size() - prefixBytes < decimals.len + ascii::kTailBytes) {
        return 0U;
    }
    std::ranges::copy(frame.first(prefixBytes), out.begin());
    std::ranges::copy(decimals.view(), out.subspan(prefixBytes).begin());
    const size_t bodyBytes = prefixBytes + decimals.len;
    const uint32_t checksum = ascii::xorChecksum(out, 1U, bodyBytes);
    constexpr std::string_view kHex = "0123456789ABCDEF";
    constexpr uint32_t kNibbleMask = 0x0FU;
    const auto tail = out.subspan(bodyBytes, ascii::kTailBytes);
    tail.front() = '*';
    tail[1U] = static_cast<uint8_t>(kHex[checksum >> ascii::kHexShift]); // ASCII
    tail[2U] = static_cast<uint8_t>(kHex[checksum & kNibbleMask]);       // ASCII
    tail[tail.size() - 2U] = '\r';
    tail.back() = '\n';
    return bodyBytes + ascii::kTailBytes;
}

} // namespace gnss::bestpos
