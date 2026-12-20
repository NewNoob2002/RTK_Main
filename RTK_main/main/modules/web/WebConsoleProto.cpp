#include "modules/web/WebConsoleProto.hpp"

#include <algorithm>
#include <cstring>

namespace app::web_console {
namespace {

constexpr uint8_t kProtoVersion = 1U;
constexpr uint8_t kAuthModeOffline = 1U;
constexpr uint8_t kMaxAuthStatus = 4U;
constexpr uint8_t kAllowedStreamFlags = 1U;
constexpr uint8_t kAllowedNonceFlags = 3U;
constexpr uint8_t kAllowedEndFlags = 1U;
constexpr size_t kCommandHeaderBytes = 3U;
constexpr size_t kMinCommandFrameBytes = 4U;
constexpr size_t kNonceTtlOffset = 3U;
constexpr size_t kNonceSnLenOffset = 5U;
constexpr size_t kNonceHeaderBytes = 6U;
constexpr size_t kAuthResultFailBytes = 4U;
constexpr size_t kAuthResultOkBytes = 13U;
constexpr size_t kAuthResultFpOffset = 5U;
constexpr size_t kMaxOutputPayloadBytes = 1023U;
constexpr size_t kCommandEndResultOffset = 3U;
constexpr size_t kCommandEndFlagsOffset = 7U;
constexpr size_t kCommandEndBytes = 8U;
constexpr size_t kDroppedLogOffset = 5U;
constexpr size_t kDroppedBytes = 9U;
constexpr size_t kBusyBytes = 4U;
constexpr size_t kU32Bytes = 4U;
constexpr unsigned kShiftByte1 = 8U;
constexpr unsigned kShiftByte2 = 16U;
constexpr unsigned kShiftByte3 = 24U;

/** @brief 读取小端 uint16。 @param bytes 两字节输入。 @retval 解码值。 */
uint16_t readU16(std::span<const uint8_t> bytes) noexcept
{
    // two-byte little-endian uint16 field.
    return static_cast<uint16_t>(bytes[0]) | static_cast<uint16_t>(bytes[1] << kShiftByte1);
}

/** @brief 读取小端 uint32。 @param bytes 四字节输入。 @retval 解码值。 */
uint32_t readU32(std::span<const uint8_t> bytes) noexcept
{
    constexpr size_t kByte3Index = 3U;
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << kShiftByte1) |
           (static_cast<uint32_t>(bytes[2]) << kShiftByte2) |
           (static_cast<uint32_t>(bytes[kByte3Index]) << kShiftByte3);
}

/** @brief 读取小端 int32。 @param bytes 四字节输入。 @retval 解码值。 */
int32_t readI32(std::span<const uint8_t> bytes) noexcept
{
    const uint32_t value = readU32(bytes);
    int32_t result = 0;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

/** @brief 写入小端 uint16。 @param value 数值。 @param out 输出缓冲。 */
void writeU16(uint16_t value, std::span<uint8_t> out) noexcept
{
    out[0] = static_cast<uint8_t>(value);                // low byte of uint16.
    out[1] = static_cast<uint8_t>(value >> kShiftByte1); // high byte of uint16.
}

/** @brief 写入小端 uint32。 @param value 数值。 @param out 输出缓冲。 */
void writeU32(uint32_t value, std::span<uint8_t> out) noexcept
{
    constexpr size_t kByte3Index = 3U;
    out[0] = static_cast<uint8_t>(value);                          // byte 0 of uint32.
    out[1] = static_cast<uint8_t>(value >> kShiftByte1);           // byte 1 of uint32.
    out[2] = static_cast<uint8_t>(value >> kShiftByte2);           // byte 2 of uint32.
    out[kByte3Index] = static_cast<uint8_t>(value >> kShiftByte3); // byte 3 of uint32.
}

/** @brief 写入小端 int32。 @param value 数值。 @param out 输出缓冲。 */
void writeI32(int32_t value, std::span<uint8_t> out) noexcept
{
    uint32_t raw = 0U;
    std::memcpy(&raw, &value, sizeof(raw));
    writeU32(raw, out);
}

/** @brief 检查帧标签。 @param frame 帧数据。 @param type 期望类型。 @retval 是否匹配。 */
bool hasType(std::span<const uint8_t> frame, FrameType type) noexcept
{
    // FrameType underlying type is uint8_t.
    return !frame.empty() && frame.front() == static_cast<uint8_t>(type);
}

} // namespace

/** @brief 解码认证响应帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeAuth(std::span<const uint8_t> frame, AuthFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kAuth) || frame.size() != 2U + kSignatureBytes ||
        frame[1] > kAuthModeOffline) {
        return false;
    }
    out.mode = frame[1];
    std::ranges::copy(frame.subspan(2U), out.signature.begin());
    return true;
}

/** @brief 解码离线挑战申请帧。 @param frame 输入帧。 @retval 是否合法。 */
bool decodeOfflineRequest(std::span<const uint8_t> frame) noexcept
{
    return hasType(frame, FrameType::kOfflineRequest) && frame.size() == 1U;
}

/** @brief 解码命令帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeCommand(std::span<const uint8_t> frame, CommandFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kCommand) || frame.size() < kMinCommandFrameBytes ||
        frame.size() > kCommandHeaderBytes + kMaxCommandBytes) {
        return false;
    }
    const auto command = frame.subspan(kCommandHeaderBytes);
    if (command.empty() || std::ranges::any_of(command, [](uint8_t value) {
            return value == 0U || value == '\r' || value == '\n';
        })) {
        return false;
    }
    out.sequence = readU16(frame.subspan(1U, 2U));
    out.commandLength = command.size();
    std::ranges::copy(command, out.command.begin());
    return true;
}

/** @brief 解码日志流控制帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeStream(std::span<const uint8_t> frame, StreamFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kStream) || frame.size() != 2U ||
        // bitmask narrows within uint8_t flags.
        (frame[1] & static_cast<uint8_t>(~kAllowedStreamFlags)) != 0U) {
        return false;
    }
    out.flags = frame[1];
    return true;
}

/** @brief 解码心跳帧。 @param frame 输入帧。 @retval 是否成功。 */
bool decodeHeartbeat(std::span<const uint8_t> frame) noexcept
{
    return hasType(frame, FrameType::kHeartbeat) && frame.size() == 1U;
}

/** @brief 编码挑战帧。 @param frame 挑战数据。 @param[out] out 输出缓冲。 @retval 字节数，失败为零。 */
size_t encodeNonce(const NonceFrame &frame, std::span<uint8_t> out) noexcept
{
    const size_t size = kNonceHeaderBytes + frame.serialLength + kChallengeBytes;
    if (frame.protocolVersion != kProtoVersion ||
        // bitmask narrows within uint8_t flags.
        (frame.flags & static_cast<uint8_t>(~kAllowedNonceFlags)) != 0U ||
        frame.serialLength > kMaxSerialBytes || out.size() < size) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kNonce); // FrameType is uint8_t.
    out[1] = frame.protocolVersion;
    out[2] = frame.flags;
    writeU16(frame.ttlSeconds, out.subspan(kNonceTtlOffset, 2U));
    // serialLength is checked <= kMaxSerialBytes (255).
    out[kNonceSnLenOffset] = static_cast<uint8_t>(frame.serialLength);
    std::ranges::copy(std::span{frame.serial}.first(frame.serialLength),
                      out.subspan(kNonceHeaderBytes).begin());
    std::ranges::copy(frame.challenge, out.subspan(kNonceHeaderBytes + frame.serialLength).begin());
    return size;
}

/** @brief 编码认证结果帧。 @param frame 结果数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeAuthResult(const AuthResultFrame &frame, std::span<uint8_t> out) noexcept
{
    const size_t size = frame.status == 0U ? kAuthResultOkBytes : kAuthResultFailBytes;
    if (frame.status > kMaxAuthStatus || (frame.status == 0U && frame.profile > 1U) ||
        out.size() < size) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kAuthResult); // FrameType is uint8_t.
    out[1] = frame.status;
    writeU16(frame.retryAfterSeconds, out.subspan(2U, 2U));
    if (frame.status == 0U) {
        out[kAuthResultFailBytes] = frame.profile;
        std::ranges::copy(frame.fingerprint, out.subspan(kAuthResultFpOffset).begin());
    }
    return size;
}

/** @brief 编码输出或日志帧。 @param type 帧类型。 @param payload 载荷。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeOutput(FrameType type, std::span<const uint8_t> payload,
                    std::span<uint8_t> out) noexcept
{
    if ((type != FrameType::kOutput && type != FrameType::kLog) || payload.empty() ||
        payload.size() > kMaxOutputPayloadBytes || out.size() < payload.size() + 1U) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(type); // FrameType is uint8_t.
    std::ranges::copy(payload, out.subspan(1U).begin());
    return payload.size() + 1U;
}

/** @brief 编码命令结束帧。 @param frame 结束数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeCommandEnd(const CommandEndFrame &frame, std::span<uint8_t> out) noexcept
{
    // bitmask narrows within uint8_t flags.
    if ((frame.flags & static_cast<uint8_t>(~kAllowedEndFlags)) != 0U ||
        out.size() < kCommandEndBytes) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kCommandEnd); // FrameType is uint8_t.
    writeU16(frame.sequence, out.subspan(1U, 2U));
    writeI32(frame.result, out.subspan(kCommandEndResultOffset, kU32Bytes));
    out[kCommandEndFlagsOffset] = frame.flags;
    return kCommandEndBytes;
}

/** @brief 编码丢弃统计帧。 @param frame 统计数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeDropped(const DroppedFrame &frame, std::span<uint8_t> out) noexcept
{
    if (out.size() < kDroppedBytes) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kDropped); // FrameType is uint8_t.
    writeU32(frame.outputDropped, out.subspan(1U, kU32Bytes));
    writeU32(frame.logDropped, out.subspan(kDroppedLogOffset, kU32Bytes));
    return kDroppedBytes;
}

/** @brief 编码忙或拒绝帧。 @param frame 拒绝数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeBusy(const BusyFrame &frame, std::span<uint8_t> out) noexcept
{
    if (out.size() < kBusyBytes) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kBusy); // FrameType is uint8_t.
    out[1] = frame.reason;
    writeU16(frame.sequence, out.subspan(2U, 2U));
    return kBusyBytes;
}

/** @brief 解码挑战帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeNonce(std::span<const uint8_t> frame, NonceFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kNonce) || frame.size() < kNonceHeaderBytes + kChallengeBytes ||
        // bitmask narrows within uint8_t flags.
        frame[1] != kProtoVersion || (frame[2] & static_cast<uint8_t>(~kAllowedNonceFlags)) != 0U ||
        frame[kNonceSnLenOffset] > kMaxSerialBytes ||
        frame.size() != kNonceHeaderBytes + frame[kNonceSnLenOffset] + kChallengeBytes) {
        return false;
    }
    out.protocolVersion = frame[1];
    out.flags = frame[2];
    out.ttlSeconds = readU16(frame.subspan(kNonceTtlOffset, 2U));
    out.serialLength = frame[kNonceSnLenOffset];
    std::ranges::copy(frame.subspan(kNonceHeaderBytes, out.serialLength), out.serial.begin());
    std::ranges::copy(frame.subspan(kNonceHeaderBytes + out.serialLength), out.challenge.begin());
    return true;
}

/** @brief 解码认证结果帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeAuthResult(std::span<const uint8_t> frame, AuthResultFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kAuthResult) ||
        (frame.size() != kAuthResultFailBytes && frame.size() != kAuthResultOkBytes) ||
        (frame.size() == kAuthResultOkBytes &&
         (frame[1] != 0U || frame[kAuthResultFailBytes] > 1U)) ||
        (frame.size() == kAuthResultFailBytes && (frame[1] == 0U || frame[1] > kMaxAuthStatus))) {
        return false;
    }
    out.status = frame[1];
    out.retryAfterSeconds = readU16(frame.subspan(2U, 2U));
    if (frame.size() == kAuthResultOkBytes) {
        out.profile = frame[kAuthResultFailBytes];
        std::ranges::copy(frame.subspan(kAuthResultFpOffset), out.fingerprint.begin());
    }
    return true;
}

/** @brief 解码命令结束帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeCommandEnd(std::span<const uint8_t> frame, CommandEndFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kCommandEnd) || frame.size() != kCommandEndBytes ||
        // bitmask narrows within uint8_t flags.
        (frame[kCommandEndFlagsOffset] & static_cast<uint8_t>(~kAllowedEndFlags)) != 0U) {
        return false;
    }
    out.sequence = readU16(frame.subspan(1U, 2U));
    out.result = readI32(frame.subspan(kCommandEndResultOffset, kU32Bytes));
    out.flags = frame[kCommandEndFlagsOffset];
    return true;
}

/** @brief 解码丢弃统计帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeDropped(std::span<const uint8_t> frame, DroppedFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kDropped) || frame.size() != kDroppedBytes) {
        return false;
    }
    out.outputDropped = readU32(frame.subspan(1U, kU32Bytes));
    out.logDropped = readU32(frame.subspan(kDroppedLogOffset, kU32Bytes));
    return true;
}

/** @brief 解码忙或拒绝帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeBusy(std::span<const uint8_t> frame, BusyFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kBusy) || frame.size() != kBusyBytes) {
        return false;
    }
    out.reason = frame[1];
    out.sequence = readU16(frame.subspan(2U, 2U));
    return true;
}

} // namespace app::web_console
