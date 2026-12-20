#include "app/ConsolePrivilege.hpp"
#include "modules/web/WebConsoleAuth.hpp"
#include "modules/web/WebConsoleProto.hpp"

#include <array>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <span>
#include <string_view>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

namespace {

using namespace app::web_console;

constexpr std::string_view kPublicKey =
    "040328c9e54acb26b8358d05b809bd7798c63120e82a24cf3b57ccfbc739f518"
    "58d73a62dfd36424986c6c02858d5133efda133503441451803c77093e2ad91425";
constexpr std::string_view kPrivateKey =
    "-----BEGIN EC PRIVATE KEY-----\n"
    "MHcCAQEEIFCrRUhZ8hhI6GtHxbsZjYEc8ON2Q55mEM8zmNvQ/fP/oAoGCCqGSM49\n"
    "AwEHoUQDQgAEAyjJ5UrLJrg1jQW4Cb13mMYxIOgqJM87V8z7xzn1GFjXOmLf02Qk\n"
    "mGxsAoWNUTPv2hM1A0QUUYA8dwk+KtkUJQ==\n"
    "-----END EC PRIVATE KEY-----\n";

void testProtocol()
{
    std::array<uint8_t, 512U> encoded{};
    CommandFrame command{};
    command.sequence = 0x1234U;
    command.commandLength = 4U;
    std::ranges::copy(std::string_view{"help"}, command.command.begin());
    std::array<uint8_t, 4U + kMaxCommandBytes> input{};
    input[0] = static_cast<uint8_t>(FrameType::kCommand);
    input[1] = 0x34U;
    input[2] = 0x12U;
    std::ranges::copy(std::string_view{"help"}, input.begin() + 3);
    assert(decodeCommand(std::span{input}.first(7U), command));
    input[6] = '\n';
    assert(!decodeCommand(std::span{input}.first(7U), command));

    StreamFrame stream{};
    const std::array<uint8_t, 2U> badStream{static_cast<uint8_t>('S'), 2U};
    const std::array<uint8_t, 1U> heartbeat{static_cast<uint8_t>('H')};
    assert(!decodeStream(badStream, stream));
    assert(decodeHeartbeat(heartbeat));
    NonceFrame nonce{};
    nonce.flags = 3U;
    nonce.ttlSeconds = 15U;
    nonce.serialLength = 2U;
    nonce.serial[0] = 'S';
    nonce.serial[1] = 'N';
    assert(encodeNonce(nonce, encoded) == 1U + 1U + 1U + 2U + 1U + 2U + 32U);
    AuthResultFrame result{};
    assert(encodeAuthResult(result, encoded) == 13U);
    const std::array<uint8_t, 1U> output{'x'};
    assert(encodeOutput(FrameType::kOutput, output, encoded) == 2U);
    assert(encodeOutput(FrameType::kOutput, {}, encoded) == 0U);
    assert(encodeCommandEnd({1U, -2, 1U}, encoded) == 8U);
    assert(encodeDropped({3U, 4U}, encoded) == 9U);
    assert(encodeBusy({2U, 7U}, encoded) == 4U);
}

EVP_PKEY *loadPrivateKey() noexcept
{
    BIO *bio = BIO_new_mem_buf(kPrivateKey.data(), static_cast<int>(kPrivateKey.size()));
    EVP_PKEY *key = bio == nullptr ? nullptr : PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    return key;
}

bool signDigest(EVP_PKEY *key, std::span<const uint8_t, 32U> digest,
                std::span<uint8_t, kSignatureBytes> raw) noexcept
{
    EVP_PKEY_CTX *context = EVP_PKEY_CTX_new(key, nullptr);
    if (context == nullptr || EVP_PKEY_sign_init(context) <= 0) {
        EVP_PKEY_CTX_free(context);
        return false;
    }
    size_t length = 0U;
    if (EVP_PKEY_sign(context, nullptr, &length, digest.data(), digest.size()) <= 0 ||
        length > 80U) {
        EVP_PKEY_CTX_free(context);
        return false;
    }
    std::array<uint8_t, 80U> der{};
    const bool signedOk = EVP_PKEY_sign(context, der.data(), &length, digest.data(), digest.size()) > 0;
    EVP_PKEY_CTX_free(context);
    if (!signedOk) {
        return false;
    }
    const unsigned char *cursor = der.data();
    ECDSA_SIG *signature = d2i_ECDSA_SIG(nullptr, &cursor, static_cast<long>(length));
    if (signature == nullptr) {
        return false;
    }
    const BIGNUM *r = nullptr;
    const BIGNUM *s = nullptr;
    ECDSA_SIG_get0(signature, &r, &s);
    const bool converted = BN_bn2binpad(r, raw.data(), 32) == 32 &&
                           BN_bn2binpad(s, raw.data() + 32, 32) == 32;
    ECDSA_SIG_free(signature);
    return converted;
}

void testAuthentication()
{
    Authenticator auth(false);
    assert(!auth.setPublicKey(""));
    assert(auth.setPublicKey(kPublicKey));
    std::array<uint8_t, kChallengeBytes> challenge{};
    assert(auth.issueOnline("SN-1", 100U, challenge));
    std::array<uint8_t, 32U> digest{};
    assert(makeAuthDigest("SN-1", challenge, digest));
    EVP_PKEY *key = loadPrivateKey();
    assert(key != nullptr);
    std::array<uint8_t, kSignatureBytes> signature{};
    bool accepted = false;
    for (uint32_t now = 100U; now < 120U && !accepted; ++now) {
        if (now != 100U) {
            assert(auth.issueOnline("SN-1", now, challenge));
            assert(makeAuthDigest("SN-1", challenge, digest));
        }
        assert(signDigest(key, digest, signature));
        const auto result = auth.authenticate(0U, "SN-1", signature, now);
        accepted = result.status == AuthStatus::kOk;
    }
    assert(accepted);
    assert(auth.authenticate(0U, "SN-1", signature, 101U).status == AuthStatus::kExpired);
    assert(auth.issueOffline("SN-1", 200U, challenge));
    assert(auth.authenticate(1U, "other", signature, 201U).status == AuthStatus::kExpired);
    EVP_PKEY_free(key);
}

void testPrivilege()
{
    assert(app::consoleHasAdminPrivilege());
    assert(!app::consoleIsMaintSession());
    {
        app::ScopedExecPrivilege scope(app::ExecPrivilege::kRestricted);
        assert(!app::consoleHasAdminPrivilege());
        assert(!app::consoleIsMaintSession());
    }
    assert(app::consoleHasAdminPrivilege());
}

} // namespace

int main()
{
    testProtocol();
    testAuthentication();
    testPrivilege();
    return 0;
}
