#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "modules/web/WebConsoleProto.hpp"

namespace app::web_console {

inline constexpr size_t kPublicKeyBytes = 65U;
inline constexpr size_t kPublicKeyHexLen = kPublicKeyBytes * 2U;
inline constexpr size_t kDigestBytes = 32U;

enum class AuthStatus : uint8_t { kOk, kBadSignature, kExpired, kThrottled, kDisabled };

struct AuthResult {
    AuthStatus status = AuthStatus::kDisabled;
    uint16_t retryAfterSeconds = 0U;
    uint8_t profile = 0U;
    std::array<uint8_t, kFingerprintBytes> fingerprint{};
};

using RandomSource = void (*)(std::span<uint8_t>) noexcept;

[[nodiscard]] bool parsePublicKeyHex(std::string_view hex,
                                     std::array<uint8_t, kPublicKeyBytes> &out) noexcept;
[[nodiscard]] bool publicKeyIsValid(std::span<const uint8_t, kPublicKeyBytes> key) noexcept;
[[nodiscard]] bool makeFingerprint(std::span<const uint8_t, kPublicKeyBytes> key,
                                   std::span<uint8_t, kFingerprintBytes> out) noexcept;
[[nodiscard]] bool makeAuthDigest(std::string_view serial,
                                  std::span<const uint8_t, kChallengeBytes> challenge,
                                  std::span<uint8_t, kDigestBytes> out) noexcept;

class Authenticator final {
public:
    explicit Authenticator(bool production, RandomSource random = nullptr) noexcept;

    [[nodiscard]] bool setPublicKey(std::string_view hex) noexcept;
    [[nodiscard]] bool publicKeyReady() const noexcept;
    [[nodiscard]] std::span<const uint8_t, kFingerprintBytes> fingerprint() const noexcept;
    [[nodiscard]] bool issueOnline(std::string_view serial, uint32_t nowMs,
                                   std::span<uint8_t, kChallengeBytes> out) noexcept;
    [[nodiscard]] bool issueOffline(std::string_view serial, uint32_t nowMs,
                                    std::span<uint8_t, kChallengeBytes> out) noexcept;
    [[nodiscard]] AuthResult authenticate(uint8_t mode, std::string_view serial,
                                          std::span<const uint8_t, kSignatureBytes> signature,
                                          uint32_t nowMs) noexcept;

private:
    struct Challenge {
        bool valid = false;
        uint32_t issuedMs = 0U;
        uint32_t ttlMs = 0U;
        std::array<char, kMaxSerialBytes> serial{};
        size_t serialLength = 0U;
        std::array<uint8_t, kChallengeBytes> bytes{};
    };

    [[nodiscard]] bool issue(Challenge &slot, std::string_view serial, uint32_t nowMs,
                             uint32_t ttlMs, std::span<uint8_t, kChallengeBytes> out) noexcept;
    [[nodiscard]] bool verify(std::span<const uint8_t, kPublicKeyBytes> key,
                              std::span<const uint8_t, kDigestBytes> digest,
                              std::span<const uint8_t, kSignatureBytes> signature) const noexcept;
    [[nodiscard]] uint16_t retryAfter(uint32_t nowMs) const noexcept;
    void recordFailure(uint32_t nowMs) noexcept;

    std::array<uint8_t, kPublicKeyBytes> publicKey_{};
    std::array<uint8_t, kFingerprintBytes> fingerprint_{};
    Challenge online_{};
    Challenge offline_{};
    RandomSource random_;
    uint32_t cooldownStartMs_ = 0U;
    uint8_t failures_ = 0U;
    bool cooldownActive_ = false;
    bool production_ = false;
    bool ready_ = false;
};

} // namespace app::web_console
