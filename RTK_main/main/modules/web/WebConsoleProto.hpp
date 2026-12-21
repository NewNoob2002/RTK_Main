#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace app::web_console {

inline constexpr size_t kSignatureBytes = 64U;
inline constexpr size_t kChallengeBytes = 32U;
inline constexpr size_t kFingerprintBytes = 8U;
inline constexpr size_t kMaxCommandBytes = 255U;
inline constexpr size_t kMaxSerialBytes = 255U;

enum class FrameType : uint8_t {
    kAuth = 'A',
    kOfflineRequest = 'R',
    kCommand = 'C',
    kStream = 'S',
    kHeartbeat = 'H',
    kNonce = 'N',
    kAuthResult = 'K',
    kOutput = 'O',
    kLog = 'L',
    kCommandEnd = 'E',
    kDropped = 'D',
    kBusy = 'B',
};

struct AuthFrame {
    uint8_t mode = 0U;
    std::array<uint8_t, kSignatureBytes> signature{};
};

struct CommandFrame {
    uint16_t sequence = 0U;
    std::array<char, kMaxCommandBytes> command{};
    size_t commandLength = 0U;
};

struct StreamFrame {
    uint8_t flags = 0U;
};

struct NonceFrame {
    uint8_t protocolVersion = 1U;
    uint8_t flags = 0U;
    uint16_t ttlSeconds = 0U;
    std::array<char, kMaxSerialBytes> serial{};
    size_t serialLength = 0U;
    std::array<uint8_t, kChallengeBytes> challenge{};
};

struct AuthResultFrame {
    uint8_t status = 0U;
    uint16_t retryAfterSeconds = 0U;
    uint8_t profile = 0U;
    std::array<uint8_t, kFingerprintBytes> fingerprint{};
};

struct CommandEndFrame {
    uint16_t sequence = 0U;
    int32_t result = 0;
    uint8_t flags = 0U;
};

struct DroppedFrame {
    uint32_t outputDropped = 0U;
    uint32_t logDropped = 0U;
};

struct BusyFrame {
    uint8_t reason = 0U;
    uint16_t sequence = 0U;
};

[[nodiscard]] bool decodeAuth(std::span<const uint8_t> frame, AuthFrame &out) noexcept;
[[nodiscard]] bool decodeOfflineRequest(std::span<const uint8_t> frame) noexcept;
[[nodiscard]] bool decodeCommand(std::span<const uint8_t> frame, CommandFrame &out) noexcept;
[[nodiscard]] bool decodeStream(std::span<const uint8_t> frame, StreamFrame &out) noexcept;
[[nodiscard]] bool decodeHeartbeat(std::span<const uint8_t> frame) noexcept;

[[nodiscard]] size_t encodeNonce(const NonceFrame &frame, std::span<uint8_t> out) noexcept;
[[nodiscard]] size_t encodeAuthResult(const AuthResultFrame &frame,
                                      std::span<uint8_t> out) noexcept;
[[nodiscard]] size_t encodeOutput(FrameType type, std::span<const uint8_t> payload,
                                  std::span<uint8_t> out) noexcept;
[[nodiscard]] size_t encodeCommandEnd(const CommandEndFrame &frame,
                                      std::span<uint8_t> out) noexcept;
[[nodiscard]] size_t encodeDropped(const DroppedFrame &frame, std::span<uint8_t> out) noexcept;
[[nodiscard]] size_t encodeBusy(const BusyFrame &frame, std::span<uint8_t> out) noexcept;
[[nodiscard]] bool decodeNonce(std::span<const uint8_t> frame, NonceFrame &out) noexcept;
[[nodiscard]] bool decodeAuthResult(std::span<const uint8_t> frame, AuthResultFrame &out) noexcept;
[[nodiscard]] bool decodeCommandEnd(std::span<const uint8_t> frame, CommandEndFrame &out) noexcept;
[[nodiscard]] bool decodeDropped(std::span<const uint8_t> frame, DroppedFrame &out) noexcept;
[[nodiscard]] bool decodeBusy(std::span<const uint8_t> frame, BusyFrame &out) noexcept;

} // namespace app::web_console
