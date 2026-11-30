// CM680 V1.2.8 §6.1.1、§6.2.8 与 NovAtel OEM 长二进制头。
// 分流和解析无堆且可重入；GST 文本格式化仅在任务中调用。
#include "BestPos.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

#include "AsciiCmd.hpp"
#include "demux/Crc.hpp"

namespace gnss::bestpos {
namespace {

constexpr std::array<uint8_t, 3> kSync{0xAAU, 0x44U, 0x12U};
constexpr size_t kMinHeaderBytes = 28U;
constexpr size_t kLengthFieldEnd = 10U;
constexpr size_t kCrcBytes = 4U;
constexpr size_t kMaxFrameBytes = 4096U;
constexpr size_t kBestPosPayloadBytes = 72U;
constexpr uint16_t kBestPosId = 42U;
constexpr size_t kMessageTypeOffset = 6U;
constexpr size_t kSolnSvsOffset = 65U;
constexpr float kMaxAxisMeters = 1000000.0F;
constexpr uint32_t kMmPerMeter = 1000U;

/**
 * @brief 读取 OEM 帧的小端整数。
 * @param bytes: 调用方已验证长度的小端字段。
 * @retval 最多四字节的无符号整数。
 */
uint32_t readLe(std::span<const uint8_t> bytes) noexcept
{
    uint32_t value = 0U;
    unsigned shift = 0U;
    for (const uint8_t byte : bytes) {
        value |= static_cast<uint32_t>(byte) << shift;
        shift += 8U;
    }
    return value;
}

/** @brief 筛选同步首字节。 @param byte: 字节。 @retval 是否可能是 OEM 二进制帧。 */
bool firstByte(uint8_t byte) noexcept
{
    return byte == kSync.front();
}

/**
 * @brief 按 OEM 长头的长度和 CRC32 判断候选帧。
 * @param frame: 从同步首字节开始的候选帧。
 * @param[out] need: 继续判定需要的字节数。
 * @retval kFrame 校验通过，kReject 同步、长度或 CRC 错误，kNeedMore 等待更多字节。
 */
demux::Step step(std::span<const uint8_t> frame, size_t &need) noexcept
{
    const auto sync = frame.first(std::min(frame.size(), kSync.size()));
    if (!std::equal(sync.begin(), sync.end(), kSync.begin())) {
        return demux::Step::kReject;
    }
    if (frame.size() <= kSync.size()) {
        need = 1U;
        return demux::Step::kNeedMore;
    }
    const size_t headerBytes = frame[3];
    if (headerBytes < kMinHeaderBytes) {
        return demux::Step::kReject;
    }
    if (frame.size() < kLengthFieldEnd) {
        need = kLengthFieldEnd - frame.size();
        return demux::Step::kNeedMore;
    }
    const size_t total = headerBytes + readLe(frame.subspan(8U, 2U)) + kCrcBytes;
    if (total > kMaxFrameBytes || frame.size() > total) {
        return demux::Step::kReject;
    }
    if (frame.size() < total) {
        need = total - frame.size();
        return demux::Step::kNeedMore;
    }
    const size_t crcOffset = total - kCrcBytes;
    return demux::crc::crc32Novatel(frame.first(crcOffset)) == readLe(frame.last(kCrcBytes))
               ? demux::Step::kFrame
               : demux::Step::kReject;
}

/**
 * @brief 按最近毫米量化标准差，保留亚毫米的非零水平标准差。
 * @param meters: 已检查的非负标准差（米）。
 * @retval 毫米。
 */
uint32_t toMm(double meters) noexcept
{
    // 上游三个标准差各至多一百万米，合成后仍远小于 uint32_t 毫米范围。
    return static_cast<uint32_t>(std::round(meters * kMmPerMeter));
}

} // namespace

constinit const demux::Decoder kDecoder{"NovatelBin", kMaxFrameBytes, &firstByte, &step};

std::optional<Sample> parse(std::span<const uint8_t> frame) noexcept
{
    if (frame.size() < kMinHeaderBytes + kBestPosPayloadBytes + kCrcBytes) {
        return std::nullopt;
    }
    const size_t headerBytes = frame[3];
    constexpr uint8_t kFormatAndResponseBits = 0xE0U;
    if (headerBytes < kMinHeaderBytes ||
        frame.size() != headerBytes + kBestPosPayloadBytes + kCrcBytes ||
        readLe(frame.subspan(4U, 2U)) != kBestPosId ||
        (frame[kMessageTypeOffset] & kFormatAndResponseBits) != 0U) {
        return std::nullopt;
    }
    const auto payload = frame.subspan(headerBytes, kBestPosPayloadBytes);
    Sample out{.solStatus = readLe(payload.first(4U)),
               .posType = readLe(payload.subspan(4U, 4U)),
               .satsUsed = payload[kSolnSvsOffset]};
    if (out.solStatus != 0U || out.posType == 0U) {
        return out;
    }
    double squared = 0.0;
    for (size_t axis = 0U; axis < out.axisMm.size(); ++axis) {
        const float meters = std::bit_cast<float>(readLe(payload.subspan(40U + 4U * axis, 4U)));
        if (!(meters >= 0.0F && meters <= kMaxAxisMeters)) {
            return out;
        }
        out.axisMm[axis] = toMm(meters);
        if (axis < 2U) {
            squared += static_cast<double>(meters) * meters;
        }
    }
    const uint32_t horizontalMm = toMm(std::sqrt(squared));
    out.hAccMm = squared > 0.0 ? std::max<uint32_t>(1U, horizontalMm) : 0U;
    return out;
}

uint32_t periodMs(uint8_t rateHz) noexcept
{
    return ascii::kMsPerSecond / std::max<uint8_t>(1U, rateHz);
}

fw::Status buildOutput(uint8_t rateHz, CmdBuf &out) noexcept
{
    out.clear();
    if (out.append("LOG COM1 BESTPOSB ONTIME ") && ascii::appendPeriod(out, periodMs(rateHz)) &&
        out.append("\r\n")) {
        return fw::Status::kOk;
    }
    out.clear();
    return fw::Status::kInvalidArg;
}

bool isFresh(uint32_t receivedMs, uint32_t nowMs, uint8_t rateHz) noexcept
{
    constexpr uint32_t kExpiryPeriods = 3U;
    return nowMs - receivedMs <= kExpiryPeriods * periodMs(rateHz);
}

} // namespace gnss::bestpos
