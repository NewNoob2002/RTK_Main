#include "app/ConsolePrivilege.hpp"
#include "modules/web/WebConsoleAuth.hpp"
#include "modules/web/WebConsoleProto.hpp"
#include "modules/web/WebConsoleRing.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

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
constexpr std::array<uint8_t, 32U> kP256Order{
    0xffU, 0xffU, 0xffU, 0xffU, 0x00U, 0x00U, 0x00U, 0x00U, 0xffU, 0xffU, 0xffU,
    0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xbcU, 0xe6U, 0xfaU, 0xadU, 0xa7U, 0x17U,
    0x9eU, 0x84U, 0xf3U, 0xb9U, 0xcaU, 0xc2U, 0xfcU, 0x63U, 0x25U, 0x51U};

void testProtocol()
{
    std::array<uint8_t, 512U> encoded{};

    // Auth & OfflineRequest & Heartbeat & Stream
    std::array<uint8_t, 2U + kSignatureBytes> authRaw{};
    authRaw[0] = static_cast<uint8_t>(FrameType::kAuth);
    authRaw[1] = 1U;
    authRaw[2] = 0xAAU;
    AuthFrame auth{};
    assert(decodeAuth(authRaw, auth));
    assert(auth.mode == 1U && auth.signature[0] == 0xAAU);
    authRaw[1] = 2U;
    assert(!decodeAuth(authRaw, auth));

    const std::array<uint8_t, 1U> offlineReq{static_cast<uint8_t>(FrameType::kOfflineRequest)};
    assert(decodeOfflineRequest(offlineReq));
    const std::array<uint8_t, 2U> badOffline{static_cast<uint8_t>(FrameType::kOfflineRequest), 0U};
    assert(!decodeOfflineRequest(badOffline));

    // Command boundary: max 255 B allowed, 256 B rejected (no buffer overflow)
    CommandFrame command{};
    std::array<uint8_t, 4U + kMaxCommandBytes> input{};
    input[0] = static_cast<uint8_t>(FrameType::kCommand);
    input[1] = 0x34U;
    input[2] = 0x12U;
    std::ranges::fill(std::span{input}.subspan(3U), static_cast<uint8_t>('a'));
    assert(decodeCommand(std::span{input}.first(3U + kMaxCommandBytes), command));
    assert(command.sequence == 0x1234U && command.commandLength == kMaxCommandBytes);
    assert(!decodeCommand(input, command)); // 256 B command must fail
    input[6] = '\n';
    assert(!decodeCommand(std::span{input}.first(7U), command));
    input[6] = '\r';
    assert(!decodeCommand(std::span{input}.first(7U), command));
    input[6] = '\0';
    assert(!decodeCommand(std::span{input}.first(7U), command));

    StreamFrame stream{};
    const std::array<uint8_t, 2U> okStream{static_cast<uint8_t>('S'), 1U};
    const std::array<uint8_t, 2U> badStream{static_cast<uint8_t>('S'), 2U};
    const std::array<uint8_t, 1U> heartbeat{static_cast<uint8_t>('H')};
    assert(decodeStream(okStream, stream) && stream.flags == 1U);
    assert(!decodeStream(badStream, stream));
    assert(decodeHeartbeat(heartbeat));

    // Downlink roundtrips: N, K, O, L, E, D, B
    NonceFrame nonce{};
    nonce.flags = 3U;
    nonce.ttlSeconds = 300U;
    nonce.serialLength = 2U;
    nonce.serial[0] = 'S';
    nonce.serial[1] = 'N';
    nonce.challenge[0] = 0x5AU;
    const size_t nonceLen = encodeNonce(nonce, encoded);
    assert(nonceLen == 6U + 2U + kChallengeBytes);
    NonceFrame decodedNonce{};
    assert(decodeNonce(std::span{encoded}.first(nonceLen), decodedNonce));
    assert(decodedNonce.ttlSeconds == 300U && decodedNonce.challenge[0] == 0x5AU);

    AuthResultFrame okResult{};
    okResult.status = 0U;
    okResult.profile = 1U;
    okResult.fingerprint[0] = 0x77U;
    assert(encodeAuthResult(okResult, encoded) == 13U);
    AuthResultFrame decodedResult{};
    assert(decodeAuthResult(std::span{encoded}.first(13U), decodedResult));
    assert(decodedResult.status == 0U && decodedResult.profile == 1U &&
           decodedResult.fingerprint[0] == 0x77U);

    AuthResultFrame failResult{};
    failResult.status = 3U;
    failResult.retryAfterSeconds = 30U;
    assert(encodeAuthResult(failResult, encoded) == 4U);
    assert(decodeAuthResult(std::span{encoded}.first(4U), decodedResult));
    assert(decodedResult.status == 3U && decodedResult.retryAfterSeconds == 30U);

    const std::array<uint8_t, 1U> output{'x'};
    assert(encodeOutput(FrameType::kOutput, output, encoded) == 2U);
    assert(encodeOutput(FrameType::kLog, output, encoded) == 2U);
    assert(encodeOutput(FrameType::kOutput, {}, encoded) == 0U);

    assert(encodeCommandEnd({1U, -2, 1U}, encoded) == 8U);
    CommandEndFrame decodedEnd{};
    assert(decodeCommandEnd(std::span{encoded}.first(8U), decodedEnd));
    assert(decodedEnd.sequence == 1U && decodedEnd.result == -2 && decodedEnd.flags == 1U);

    assert(encodeDropped({3U, 4U}, encoded) == 9U);
    DroppedFrame decodedDrop{};
    assert(decodeDropped(std::span{encoded}.first(9U), decodedDrop));
    assert(decodedDrop.outputDropped == 3U && decodedDrop.logDropped == 4U);

    assert(encodeBusy({2U, 7U}, encoded) == 4U);
    BusyFrame decodedBusy{};
    assert(decodeBusy(std::span{encoded}.first(4U), decodedBusy));
    assert(decodedBusy.reason == 2U && decodedBusy.sequence == 7U);
}

EVP_PKEY *loadPrivateKey() noexcept
{
    BIO *bio = BIO_new_mem_buf(kPrivateKey.data(), static_cast<int>(kPrivateKey.size()));
    EVP_PKEY *key =
        bio == nullptr ? nullptr : PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    return key;
}

bool signDigest(EVP_PKEY *key, std::span<const uint8_t, 32U> digest,
                std::span<uint8_t, kSignatureBytes> raw, bool normalizeLowS = true) noexcept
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
    const bool signedOk =
        EVP_PKEY_sign(context, der.data(), &length, digest.data(), digest.size()) > 0;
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
    BIGNUM *order = BN_bin2bn(kP256Order.data(), 32, nullptr);
    BIGNUM *half = BN_dup(order);
    BIGNUM *sNorm = BN_dup(s);
    bool ok =
        order != nullptr && half != nullptr && sNorm != nullptr && BN_rshift1(half, order) == 1;
    if (ok && normalizeLowS && BN_cmp(sNorm, half) > 0) {
        ok = BN_sub(sNorm, order, sNorm) == 1;
    }
    if (ok && !normalizeLowS && BN_cmp(sNorm, half) <= 0) {
        ok = BN_sub(sNorm, order, sNorm) == 1; // force high-S for negative test
    }
    const bool converted = ok && BN_bn2binpad(r, raw.data(), 32) == 32 &&
                           BN_bn2binpad(sNorm, raw.data() + 32, 32) == 32;
    BN_free(sNorm);
    BN_free(half);
    BN_free(order);
    ECDSA_SIG_free(signature);
    return converted;
}

void testAuthentication()
{
    Authenticator auth(true);
    std::array<uint8_t, kChallengeBytes> challenge{};
    std::array<uint8_t, kSignatureBytes> signature{};
    assert(!auth.setPublicKey(""));
    constexpr std::string_view kBadPoint =
        "0400000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000";
    assert(!auth.setPublicKey(kBadPoint)); // invalid curve point
    assert(auth.authenticate(0U, "SN-1", signature, 100U).status == AuthStatus::kDisabled);

    assert(auth.setPublicKey(kPublicKey));
    EVP_PKEY *key = loadPrivateKey();
    assert(key != nullptr);

    // Online low-S happy path + replay rejection
    assert(auth.issueOnline("SN-1", 100U, challenge));
    std::array<uint8_t, 32U> digest{};
    assert(makeAuthDigest("SN-1", challenge, digest));
    assert(signDigest(key, digest, signature, true));
    const auto ok = auth.authenticate(0U, "SN-1", signature, 100U);
    assert(ok.status == AuthStatus::kOk && ok.profile == 1U);
    assert(auth.authenticate(0U, "SN-1", signature, 101U).status == AuthStatus::kExpired);

    // High-S must be rejected even if cryptographically valid
    assert(auth.issueOnline("SN-1", 200U, challenge));
    assert(makeAuthDigest("SN-1", challenge, digest));
    assert(signDigest(key, digest, signature, false));
    assert(auth.authenticate(0U, "SN-1", signature, 200U).status == AuthStatus::kBadSignature);

    // Online 15 s TTL expiry
    assert(auth.issueOnline("SN-1", 300U, challenge));
    assert(makeAuthDigest("SN-1", challenge, digest));
    assert(signDigest(key, digest, signature, true));
    assert(auth.authenticate(0U, "SN-1", signature, 15300U).status == AuthStatus::kExpired);

    // Offline 300 s TTL + SN binding + happy path
    assert(auth.issueOffline("SN-1", 20000U, challenge));
    assert(auth.authenticate(1U, "SN-2", signature, 20001U).status == AuthStatus::kExpired);
    assert(auth.issueOffline("SN-1", 21000U, challenge));
    assert(makeAuthDigest("SN-1", challenge, digest));
    assert(signDigest(key, digest, signature, true));
    assert(auth.authenticate(1U, "SN-1", signature, 21000U + 299000U).status == AuthStatus::kOk);

    // 5 failures -> 30 s cooldown -> recovery after 30 s
    std::array<uint8_t, kSignatureBytes> zeroSig{};
    for (uint32_t i = 0U; i < 4U; ++i) {
        assert(auth.issueOnline("SN-1", 400000U + i, challenge));
        assert(auth.authenticate(0U, "SN-1", zeroSig, 400000U + i).status ==
               AuthStatus::kBadSignature);
    }
    assert(auth.issueOnline("SN-1", 400010U, challenge));
    const auto throttled = auth.authenticate(0U, "SN-1", zeroSig, 400010U);
    assert(throttled.status == AuthStatus::kThrottled && throttled.retryAfterSeconds == 30U);
    assert(auth.retryAfter(400010U) == 30U);
    assert(auth.retryAfter(415010U) == 15U);
    assert(auth.retryAfter(430010U) == 0U);
    assert(auth.authenticate(0U, "SN-1", zeroSig, 415010U).status == AuthStatus::kThrottled);

    // After cooldown expires, valid auth succeeds and resets failures
    assert(auth.issueOnline("SN-1", 430010U, challenge));
    assert(makeAuthDigest("SN-1", challenge, digest));
    assert(signDigest(key, digest, signature, true));
    assert(auth.authenticate(0U, "SN-1", signature, 430010U).status == AuthStatus::kOk);

    EVP_PKEY_free(key);
}

void testPrivilege()
{
    // In DEV host build: admin privilege is true, maint session is false (UART still needs factory unlock)
    assert(app::consoleHasAdminPrivilege());
    assert(!app::consoleIsMaintSession());
    assert(!app::factoryAuthorizedForCurrentExec());
    {
        app::ScopedExecPrivilege restricted(app::ExecPrivilege::kRestricted, false);
        assert(!app::consoleHasAdminPrivilege());
        assert(!app::consoleIsMaintSession());
        assert(!app::factoryAuthorizedForCurrentExec());
        {
            app::ScopedExecPrivilege maint(app::ExecPrivilege::kAdmin, true);
            assert(app::consoleHasAdminPrivilege());
            assert(app::consoleIsMaintSession());
            assert(app::factoryAuthorizedForCurrentExec());
        }
        assert(!app::consoleHasAdminPrivilege());
        assert(!app::consoleIsMaintSession());
    }
    assert(app::consoleHasAdminPrivilege());
    assert(!app::consoleIsMaintSession());
}

void testByteRing()
{
    ByteRing<16U> ring{};
    std::mutex mutex{};
    const fw::LockOps lockOps{
        [](void *ctx) noexcept { static_cast<std::mutex *>(ctx)->lock(); },
        [](void *ctx) noexcept { static_cast<std::mutex *>(ctx)->unlock(); },
        &mutex,
    };
    ring.bindLock(lockOps);

    // 写入与回绕读取
    assert(ring.write(std::span<const char>{"0123456789", 10U}) == 10U);
    assert(ring.size() == 10U && ring.dropped() == 0U);
    std::array<char, 16U> out{};
    assert(ring.read(std::span{out}.first(6U)) == 6U);
    assert((std::string_view{out.data(), 6U} == "012345"));
    assert(ring.size() == 4U);

    // 跨尾部回绕写入 + 溢出丢弃计数
    assert(ring.write(std::span<const char>{"ABCDEFGHIJKLMNO", 15U}) == 12U);
    assert(ring.size() == 16U && ring.dropped() == 3U);
    assert(ring.read(out) == 16U);
    assert((std::string_view{out.data(), 16U} == "6789ABCDEFGHIJKL"));

    // clearData 保留累计 dropped，resetAll 全部清零
    assert(ring.write(std::span<const char>{"xyz", 3U}) == 3U);
    ring.clearData();
    assert(ring.size() == 0U && ring.dropped() == 3U);
    ring.resetAll();
    assert(ring.size() == 0U && ring.dropped() == 0U);

    // 并发读写压力（ASan 检验无数据竞争与越界）
    ByteRing<64U> concurrentRing{};
    std::mutex concurrentMutex{};
    concurrentRing.bindLock(fw::LockOps{
        [](void *ctx) noexcept { static_cast<std::mutex *>(ctx)->lock(); },
        [](void *ctx) noexcept { static_cast<std::mutex *>(ctx)->unlock(); },
        &concurrentMutex,
    });
    std::atomic<bool> done{false};
    size_t writtenTotal = 0U;
    size_t readTotal = 0U;
    std::thread reader([&]() {
        std::array<char, 19U> chunk{};
        while (!done.load(std::memory_order_acquire) || concurrentRing.size() > 0U) {
            readTotal += concurrentRing.read(chunk);
        }
    });
    const std::string payload(13U, 'k');
    for (int i = 0; i < 200; ++i) {
        writtenTotal += concurrentRing.write(std::span<const char>{payload.data(), payload.size()});
    }
    done.store(true, std::memory_order_release);
    reader.join();
    assert(readTotal == writtenTotal);
    assert(writtenTotal + concurrentRing.dropped() == 200U * 13U);
}

} // namespace

int main()
{
    testProtocol();
    testAuthentication();
    testPrivilege();
    testByteRing();
    return 0;
}
