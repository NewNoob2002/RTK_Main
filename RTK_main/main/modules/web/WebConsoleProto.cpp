#include "modules/web/WebConsoleProto.hpp"

#include <algorithm>
#include <cstring>

namespace app::web_console {
namespace {

constexpr uint8_t kAuthModeOffline = 1U;
constexpr uint8_t kAllowedStreamFlags = 1U;
constexpr uint8_t kAllowedNonceFlags = 3U;
constexpr uint8_t kAllowedEndFlags = 1U;

/** @brief 读取小端 uint16。 @param bytes 两字节输入。 @retval 解码值。 */
uint16_t readU16(std::span<const uint8_t> bytes) noexcept
{
    return static_cast<uint16_t>(bytes[0]) /* bounded to two-byte field */ |
           static_cast<uint16_t>(bytes[1] << 8U) /* bounded to two-byte field */;
}

/** @brief 读取小端 int32。 @param bytes 四字节输入。 @retval 解码值。 */
int32_t readI32(std::span<const uint8_t> bytes) noexcept
{
    const uint32_t value = static_cast<uint32_t>(bytes[0]) |
                           (static_cast<uint32_t>(bytes[1]) << 8U) |
                           (static_cast<uint32_t>(bytes[2]) << 16U) |
                           (static_cast<uint32_t>(bytes[3]) << 24U);
    int32_t result = 0;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

/** @brief 写入小端 uint16。 @param value 数值。 @param out 输出缓冲。 */
void writeU16(uint16_t value, std::span<uint8_t> out) noexcept
{
    out[0] = static_cast<uint8_t>(value); // value is encoded as a uint16_t field.
    out[1] = static_cast<uint8_t>(value >> 8U); // value is encoded as a uint16_t field.
}

/** @brief 写入小端 uint32。 @param value 数值。 @param out 输出缓冲。 */
void writeU32(uint32_t value, std::span<uint8_t> out) noexcept
{
    out[0] = static_cast<uint8_t>(value); // value is split into four bytes.
    out[1] = static_cast<uint8_t>(value >> 8U); // value is split into four bytes.
    out[2] = static_cast<uint8_t>(value >> 16U); // value is split into four bytes.
    out[3] = static_cast<uint8_t>(value >> 24U); // value is split into four bytes.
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
    return !frame.empty() && frame.front() == static_cast<uint8_t>(type); // FrameType is one byte.
}

} // namespace

/** @brief 解码认证响应帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeAuth(std::span<const uint8_t> frame, AuthFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kAuth) || frame.size() != 1U + 1U + kSignatureBytes ||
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
    if (!hasType(frame, FrameType::kCommand) || frame.size() < 4U ||
        frame.size() > 4U + kMaxCommandBytes) {
        return false;
    }
    const auto command = frame.subspan(3U);
    if (command.empty() ||
        std::ranges::any_of(command, [](uint8_t value) { return value == 0U || value == '\r' || value == '\n'; })) {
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
        (frame[1] & static_cast<uint8_t>(~kAllowedStreamFlags)) != 0U) { // flags are one byte.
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
    const size_t size = 1U + 1U + 1U + 2U + 1U + frame.serialLength + kChallengeBytes;
    if (frame.protocolVersion != 1U ||
        (frame.flags & static_cast<uint8_t>(~kAllowedNonceFlags)) != 0U || // flags are one byte.
        frame.serialLength > kMaxSerialBytes || out.size() < size) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kNonce); // frame tag is one byte.
    out[1] = frame.protocolVersion;
    out[2] = frame.flags;
    writeU16(frame.ttlSeconds, out.subspan(3U, 2U));
    out[5] = static_cast<uint8_t>(frame.serialLength); // serialLength is bounded above by 255.
    std::ranges::copy(std::span{frame.serial}.first(frame.serialLength), out.begin() + 6);
    const auto challengeOffset =
        static_cast<std::span<uint8_t>::difference_type>(6U + frame.serialLength);
    std::ranges::copy(frame.challenge, out.begin() + challengeOffset);
    return size;
}

/** @brief 编码认证结果帧。 @param frame 结果数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeAuthResult(const AuthResultFrame &frame, std::span<uint8_t> out) noexcept
{
    const size_t size = frame.status == 0U ? 13U : 4U;
    if (out.size() < size) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kAuthResult); // frame tag is one byte.
    out[1] = frame.status;
    writeU16(frame.retryAfterSeconds, out.subspan(2U, 2U));
    if (frame.status == 0U) {
        out[4] = frame.profile;
        std::ranges::copy(frame.fingerprint, out.begin() + 5);
    }
    return size;
}

/** @brief 编码输出或日志帧。 @param type 帧类型。 @param payload 载荷。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeOutput(FrameType type, std::span<const uint8_t> payload, std::span<uint8_t> out) noexcept
{
    if ((type != FrameType::kOutput && type != FrameType::kLog) || payload.empty() ||
        payload.size() > 1023U || out.size() < payload.size() + 1U) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(type); // output frame tags are ASCII bytes.
    std::ranges::copy(payload, out.begin() + 1);
    return payload.size() + 1U;
}

/** @brief 编码命令结束帧。 @param frame 结束数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeCommandEnd(const CommandEndFrame &frame, std::span<uint8_t> out) noexcept
{
    if ((frame.flags & static_cast<uint8_t>(~kAllowedEndFlags)) != 0U || // flags are one byte.
        out.size() < 8U) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kCommandEnd); // frame tag is one byte.
    writeU16(frame.sequence, out.subspan(1U, 2U));
    writeI32(frame.result, out.subspan(3U, 4U));
    out[7] = frame.flags;
    return 8U;
}

/** @brief 编码丢弃统计帧。 @param frame 统计数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeDropped(const DroppedFrame &frame, std::span<uint8_t> out) noexcept
{
    if (out.size() < 9U) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kDropped); // frame tag is one byte.
    writeU32(frame.outputDropped, out.subspan(1U, 4U));
    writeU32(frame.logDropped, out.subspan(5U, 4U));
    return 9U;
}

/** @brief 编码忙或拒绝帧。 @param frame 拒绝数据。 @param[out] out 输出缓冲。 @retval 字节数。 */
size_t encodeBusy(const BusyFrame &frame, std::span<uint8_t> out) noexcept
{
    if (out.size() < 4U) {
        return 0U;
    }
    out[0] = static_cast<uint8_t>(FrameType::kBusy); // frame tag is one byte.
    out[1] = frame.reason;
    writeU16(frame.sequence, out.subspan(2U, 2U));
    return 4U;
}

/** @brief 解码挑战帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeNonce(std::span<const uint8_t> frame, NonceFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kNonce) || frame.size() < 6U + kChallengeBytes ||
        frame[1] != 1U ||
        (frame[2] & static_cast<uint8_t>(~kAllowedNonceFlags)) != 0U || // flags are one byte.
        frame[5] > kMaxSerialBytes || frame.size() != 6U + frame[5] + kChallengeBytes) {
        return false;
    }
    out.protocolVersion = frame[1];
    out.flags = frame[2];
    out.ttlSeconds = readU16(frame.subspan(3U, 2U));
    out.serialLength = frame[5];
    std::ranges::copy(frame.subspan(6U, out.serialLength), out.serial.begin());
    std::ranges::copy(frame.subspan(6U + out.serialLength), out.challenge.begin());
    return true;
}

/** @brief 解码认证结果帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeAuthResult(std::span<const uint8_t> frame, AuthResultFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kAuthResult) ||
        (frame.size() != 4U && frame.size() != 13U) ||
        (frame.size() == 13U && frame[1] != 0U) || (frame.size() == 4U && frame[1] == 0U)) {
        return false;
    }
    out.status = frame[1];
    out.retryAfterSeconds = readU16(frame.subspan(2U, 2U));
    if (frame.size() == 13U) {
        out.profile = frame[4];
        std::ranges::copy(frame.subspan(5U), out.fingerprint.begin());
    }
    return true;
}

/** @brief 解码命令结束帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeCommandEnd(std::span<const uint8_t> frame, CommandEndFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kCommandEnd) || frame.size() != 8U ||
        (frame[7] & static_cast<uint8_t>(~kAllowedEndFlags)) != 0U) { // flags are one byte.
        return false;
    }
    out.sequence = readU16(frame.subspan(1U, 2U));
    out.result = readI32(frame.subspan(3U, 4U));
    out.flags = frame[7];
    return true;
}

/** @brief 解码丢弃统计帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeDropped(std::span<const uint8_t> frame, DroppedFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kDropped) || frame.size() != 9U) {
        return false;
    }
    out.outputDropped = static_cast<uint32_t>(frame[1]) |
                        (static_cast<uint32_t>(frame[2]) << 8U) |
                        (static_cast<uint32_t>(frame[3]) << 16U) |
                        (static_cast<uint32_t>(frame[4]) << 24U);
    out.logDropped = static_cast<uint32_t>(frame[5]) |
                     (static_cast<uint32_t>(frame[6]) << 8U) |
                     (static_cast<uint32_t>(frame[7]) << 16U) |
                     (static_cast<uint32_t>(frame[8]) << 24U);
    return true;
}

/** @brief 解码忙或拒绝帧。 @param frame 输入帧。 @param[out] out 解码结果。 @retval 是否成功。 */
bool decodeBusy(std::span<const uint8_t> frame, BusyFrame &out) noexcept
{
    if (!hasType(frame, FrameType::kBusy) || frame.size() != 4U) {
        return false;
    }
    out.reason = frame[1];
    out.sequence = readU16(frame.subspan(2U, 2U));
    return true;
}

} // namespace app::web_console
