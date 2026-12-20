#include "modules/web/WebConsoleAuth.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#if defined(ESP_PLATFORM)
#include "mbedtls/bignum.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"
#include "esp_random.h"
#else
#include <openssl/ecdsa.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/params.h>
#include <openssl/sha.h>
#include <openssl/types.h>
#endif

namespace app::web_console {
namespace {

constexpr std::string_view kDomain = "RTK-MAINT-WS-V1";
constexpr uint32_t kOnlineTtlMs = 15000U;
constexpr uint32_t kOfflineTtlMs = 300000U;
constexpr uint32_t kCooldownMs = 30000U;
constexpr uint8_t kMaxFailures = 5U;
constexpr std::array<uint8_t, 32U> kP256Order{
    0xffU, 0xffU, 0xffU, 0xffU, 0x00U, 0x00U, 0x00U, 0x00U, 0xbcU, 0xe6U, 0xfaU, 0xadU,
    0xa7U, 0x17U, 0x9eU, 0x84U, 0xf3U, 0xb9U, 0xcaU, 0xc2U, 0xfcU, 0x63U, 0x25U, 0x51U,
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};

/** @brief 转换十六进制字符。 @param value 字符。 @retval 半字节或 0xff。 */
constexpr uint8_t hexValue(char value) noexcept
{
    if (value >= '0' && value <= '9') {
        return static_cast<uint8_t>(value - '0'); // hex digit range is 0..9.
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<uint8_t>(value - 'a' + 10); // hex digit range is 10..15.
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<uint8_t>(value - 'A' + 10); // hex digit range is 10..15.
    }
    return 0xffU;
}

/** @brief 检查大端整数位于开区间。 @param value 数值。 @param upper 上界。 @retval 是否有效。 */
bool inRange(std::span<const uint8_t, 32U> value, std::span<const uint8_t, 32U> upper) noexcept
{
    if (std::ranges::all_of(value, [](uint8_t byte) { return byte == 0U; })) {
        return false;
    }
    for (size_t index = 0U; index < value.size(); ++index) {
        if (value[index] < upper[index]) {
            return true;
        }
        if (value[index] > upper[index]) {
            return false;
        }
    }
    return false;
}

/** @brief 检查 ECDSA s 是否为 low-S。 @param value s 数值。 @retval 是否规范。 */
bool lowS(std::span<const uint8_t, 32U> value) noexcept
{
    constexpr std::array<uint8_t, 32U> half{
        0x7fU, 0xffU, 0xffU, 0xffU, 0x80U, 0x00U, 0x00U, 0x00U, 0x7fU, 0xffU, 0xffU,
        0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xdeU, 0x73U, 0x7dU, 0x56U, 0xd3U, 0x8bU,
        0xcfU, 0x42U, 0x79U, 0xdcU, 0xe5U, 0x61U, 0x7eU, 0x31U, 0x92U, 0xa8U};
    for (size_t index = 0U; index < value.size(); ++index) {
        if (value[index] < half[index]) {
            return true;
        }
        if (value[index] > half[index]) {
            return false;
        }
    }
    return true;
}

/** @brief 提供平台默认随机源。 @param[out] out 随机字节。 */
void defaultRandom(std::span<uint8_t> out) noexcept
{
#if defined(ESP_PLATFORM)
    esp_fill_random(out.data(), out.size());
#else
    static uint8_t state = 0x5aU;
    for (auto &byte : out) {
        state = static_cast<uint8_t>(state * 33U + 17U); // intentional byte PRNG wrap.
        byte = state;
    }
#endif
}

/** @brief 检查无符号时间差是否到期。 @param now 当前时间。 @param start 起始时间。
 * @param duration 时长。 @retval 是否到期。 */
bool elapsed(uint32_t now, uint32_t start, uint32_t duration) noexcept
{
    return static_cast<uint32_t>(now - start) >= duration;
}

} // namespace

/** @brief 解析并校验未压缩 P-256 公钥。 @param hex 十六进制文本。 @param[out] out 公钥。
 * @retval 是否成功。 */
bool parsePublicKeyHex(std::string_view hex, std::array<uint8_t, 65U> &out) noexcept
{
    if (hex.size() != 130U || hex.substr(0U, 2U) != "04") {
        return false;
    }
    for (size_t index = 0U; index < out.size(); ++index) {
        const auto high = hexValue(hex[index * 2U]);
        const auto low = hexValue(hex[index * 2U + 1U]);
        if (high == 0xffU || low == 0xffU) {
            return false;
        }
        out[index] = static_cast<uint8_t>((high << 4U) | low); // two hex nibbles form one byte.
    }
    return publicKeyIsValid(out);
}

/** @brief 检查 P-256 曲线点。 @param key 未压缩公钥。 @retval 是否有效。 */
bool publicKeyIsValid(std::span<const uint8_t, 65U> key) noexcept
{
    if (key[0] != 0x04U) {
        return false;
    }
#if defined(ESP_PLATFORM)
    mbedtls_ecp_group group{};
    mbedtls_ecp_point point{};
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&point);
    const bool valid = mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
                       mbedtls_ecp_point_read_binary(&group, &point, key.data(), key.size()) == 0 &&
                       mbedtls_ecp_check_pubkey(&group, &point) == 0;
    mbedtls_ecp_point_free(&point);
    mbedtls_ecp_group_free(&group);
    return valid;
#else
    OSSL_PARAM_BLD *builder = OSSL_PARAM_BLD_new();
    if (builder == nullptr ||
        OSSL_PARAM_BLD_push_utf8_string(builder, "group", "prime256v1", 0U) != 1 ||
        OSSL_PARAM_BLD_push_octet_string(builder, "pub", key.data(), key.size()) != 1) {
        OSSL_PARAM_BLD_free(builder);
        return false;
    }
    OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(builder);
    EVP_PKEY_CTX *context = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY *pkey = nullptr;
    const bool valid = params != nullptr && context != nullptr && EVP_PKEY_fromdata_init(context) > 0 &&
                       EVP_PKEY_fromdata(context, &pkey, EVP_PKEY_PUBLIC_KEY, params) > 0;
    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(context);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(builder);
    return valid;
#endif
}

/** @brief 计算公钥指纹。 @param key 公钥。 @param[out] out 指纹。 @retval 是否成功。 */
bool makeFingerprint(std::span<const uint8_t, 65U> key,
                     std::span<uint8_t, kFingerprintBytes> out) noexcept
{
#if defined(ESP_PLATFORM)
    std::array<uint8_t, 32U> digest{};
    if (mbedtls_sha256_ret(key.data(), key.size(), digest.data()) != 0) {
        return false;
    }
    std::ranges::copy(std::span{digest}.first(out.size()), out.begin());
    return true;
#else
    std::array<uint8_t, SHA256_DIGEST_LENGTH> digest{};
    if (SHA256(key.data(), key.size(), digest.data()) == nullptr) {
        return false;
    }
    std::ranges::copy(std::span{digest}.first(out.size()), out.begin());
    return true;
#endif
}

/** @brief 计算维护认证域分隔摘要。 @param serial 设备序列号。 @param challenge 挑战。
 * @param[out] out 摘要。 @retval 是否成功。 */
bool makeAuthDigest(std::string_view serial, std::span<const uint8_t, kChallengeBytes> challenge,
                    std::span<uint8_t, 32U> out) noexcept
{
    if (serial.size() > 255U) {
        return false;
    }
    std::array<uint8_t, kDomain.size() + 1U + kMaxSerialBytes + kChallengeBytes> message{};
    size_t used = 0U;
    std::ranges::copy(kDomain, message.begin());
    used += kDomain.size();
    message[used++] = static_cast<uint8_t>(serial.size()); // serial size is checked to <=255.
    std::ranges::copy(serial, message.begin() + used);
    used += serial.size();
    std::ranges::copy(challenge, message.begin() + used);
    used += challenge.size();
#if defined(ESP_PLATFORM)
    return mbedtls_sha256_ret(message.data(), used, out.data()) == 0;
#else
    return SHA256(message.data(), used, out.data()) != nullptr;
#endif
}

/** @brief 构造认证状态机。 @param production 是否为量产档。 @param random 随机源。 */
Authenticator::Authenticator(bool production, RandomSource random) noexcept
    : random_(random == nullptr ? &defaultRandom : random), production_(production)
{
}

/** @brief 设置并校验内置公钥。 @param hex 公钥文本。 @retval 是否可用。 */
bool Authenticator::setPublicKey(std::string_view hex) noexcept
{
    ready_ = parsePublicKeyHex(hex, publicKey_);
    if (!ready_) {
        publicKey_.fill(0U);
        fingerprint_.fill(0U);
        return false;
    }
    return makeFingerprint(publicKey_, fingerprint_);
}

/** @brief 查询公钥是否可用。 @retval 是否已配置合法公钥。 */
bool Authenticator::publicKeyReady() const noexcept
{
    return ready_;
}

/** @brief 返回公钥指纹。 @retval 固定八字节指纹。 */
std::span<const uint8_t, kFingerprintBytes> Authenticator::fingerprint() const noexcept
{
    return fingerprint_;
}

/** @brief 写入一个挑战槽。 @param slot 目标槽。 @param serial 序列号。 @param nowMs 当前时间。
 * @param ttlMs 有效期。 @param[out] out 挑战输出。 @retval 是否成功。 */
bool Authenticator::issue(Challenge &slot, std::string_view serial, uint32_t nowMs, uint32_t ttlMs,
                          std::span<uint8_t, kChallengeBytes> out) noexcept
{
    if (!ready_ || serial.empty() || serial.size() > kMaxSerialBytes) {
        return false;
    }
    slot = {};
    slot.valid = true;
    slot.issuedMs = nowMs;
    slot.ttlMs = ttlMs;
    slot.serialLength = serial.size();
    std::ranges::copy(serial, slot.serial.begin());
    random_(slot.bytes);
    std::ranges::copy(slot.bytes, out.begin());
    return true;
}

/** @brief 申请在线挑战。 @param serial 序列号。 @param nowMs 当前时间。 @param[out] out 挑战。
 * @retval 是否成功。 */
bool Authenticator::issueOnline(std::string_view serial, uint32_t nowMs,
                                std::span<uint8_t, kChallengeBytes> out) noexcept
{
    return issue(online_, serial, nowMs, kOnlineTtlMs, out);
}

/** @brief 申请离线挑战。 @param serial 序列号。 @param nowMs 当前时间。 @param[out] out 挑战。
 * @retval 是否成功。 */
bool Authenticator::issueOffline(std::string_view serial, uint32_t nowMs,
                                 std::span<uint8_t, kChallengeBytes> out) noexcept
{
    return issue(offline_, serial, nowMs, kOfflineTtlMs, out);
}

/** @brief 计算剩余冷却秒数。 @param nowMs 当前时间。 @retval 剩余秒数。 */
uint16_t Authenticator::retryAfter(uint32_t nowMs) const noexcept
{
    if (static_cast<uint32_t>(cooldownUntilMs_ - nowMs) > kCooldownMs) {
        return 0U;
    }
    const uint32_t remaining = cooldownUntilMs_ - nowMs;
    return static_cast<uint16_t>((remaining + 999U) / 1000U); // cooldown is bounded to 30 seconds.
}

/** @brief 记录一次验签失败并更新冷却。 @param nowMs 当前时间。 */
void Authenticator::recordFailure(uint32_t nowMs) noexcept
{
    failures_ = static_cast<uint8_t>(std::min<uint8_t>(kMaxFailures, failures_ + 1U)); // max is five.
    if (failures_ == kMaxFailures) {
        cooldownUntilMs_ = nowMs + kCooldownMs;
    }
}

/** @brief 使用平台密码库验签。 @param key 公钥。 @param digest 摘要。 @param signature 原始签名。
 * @retval 是否有效。 */
bool Authenticator::verify(std::span<const uint8_t, 65U> key, std::span<const uint8_t, 32U> digest,
                           std::span<const uint8_t, kSignatureBytes> signature) const noexcept
{
    if (!inRange(signature.first<32U>(), kP256Order) ||
        !inRange(signature.last<32U>(), kP256Order) || !lowS(signature.last<32U>())) {
        return false;
    }
#if defined(ESP_PLATFORM)
    mbedtls_ecp_group group{};
    mbedtls_ecp_point point{};
    mbedtls_mpi r{};
    mbedtls_mpi s{};
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&point);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    const bool loaded = mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
                        mbedtls_ecp_point_read_binary(&group, &point, key.data(), key.size()) == 0 &&
                        mbedtls_mpi_read_binary(&r, signature.data(), 32U) == 0 &&
                        mbedtls_mpi_read_binary(&s, signature.data() + 32U, 32U) == 0;
    const bool valid = loaded && mbedtls_ecdsa_verify(&group, digest.data(), digest.size(), &point, &r, &s) == 0;
    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&point);
    mbedtls_ecp_group_free(&group);
    return valid;
#else
    OSSL_PARAM_BLD *builder = OSSL_PARAM_BLD_new();
    if (builder == nullptr ||
        OSSL_PARAM_BLD_push_utf8_string(builder, "group", "prime256v1", 0U) != 1 ||
        OSSL_PARAM_BLD_push_octet_string(builder, "pub", key.data(), key.size()) != 1) {
        OSSL_PARAM_BLD_free(builder);
        return false;
    }
    OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(builder);
    EVP_PKEY_CTX *keyContext = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY *pkey = nullptr;
    bool valid = params != nullptr && keyContext != nullptr && EVP_PKEY_fromdata_init(keyContext) > 0 &&
                 EVP_PKEY_fromdata(keyContext, &pkey, EVP_PKEY_PUBLIC_KEY, params) > 0;
    EVP_PKEY_CTX_free(keyContext);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(builder);
    if (!valid) {
        EVP_PKEY_free(pkey);
        return false;
    }
    ECDSA_SIG *ecdsaSignature = ECDSA_SIG_new();
    BIGNUM *r = BN_bin2bn(signature.data(), 32U, nullptr);
    BIGNUM *s = BN_bin2bn(signature.data() + 32U, 32U, nullptr);
    if (ecdsaSignature == nullptr || r == nullptr || s == nullptr ||
        ECDSA_SIG_set0(ecdsaSignature, r, s) != 1) {
        BN_free(r);
        BN_free(s);
        ECDSA_SIG_free(ecdsaSignature);
        EVP_PKEY_free(pkey);
        return false;
    }
    std::array<uint8_t, 80U> der{};
    unsigned char *derPtr = der.data();
    const int derLength = i2d_ECDSA_SIG(ecdsaSignature, &derPtr);
    ECDSA_SIG_free(ecdsaSignature);
    EVP_PKEY_CTX *verifyContext = EVP_PKEY_CTX_new(pkey, nullptr);
    valid = derLength > 0 && verifyContext != nullptr && EVP_PKEY_verify_init(verifyContext) > 0;
    if (valid) {
        valid = EVP_PKEY_verify(verifyContext, der.data(), static_cast<size_t>(derLength), digest.data(),
                                digest.size()) > 0;
    }
    EVP_PKEY_CTX_free(verifyContext);
    EVP_PKEY_free(pkey);
    return valid;
#endif
}

/** @brief 消费一次挑战并执行认证。 @param mode 认证模式。 @param serial 序列号。
 * @param signature 原始签名。 @param nowMs 当前时间。 @retval 认证结果。 */
AuthResult Authenticator::authenticate(uint8_t mode, std::string_view serial,
                                       std::span<const uint8_t, kSignatureBytes> signature,
                                       uint32_t nowMs) noexcept
{
    AuthResult result{};
    result.profile = production_ ? 1U : 0U;
    result.fingerprint = fingerprint_;
    if (!ready_) {
        result.status = AuthStatus::kDisabled;
        return result;
    }
    if (const auto retry = retryAfter(nowMs); retry != 0U) {
        result.status = AuthStatus::kThrottled;
        result.retryAfterSeconds = retry;
        return result;
    }
    if (mode > 1U) {
        result.status = AuthStatus::kBadSignature;
        return result;
    }
    Challenge &slot = mode == 1U ? offline_ : online_;
    const bool validChallenge = slot.valid && slot.serialLength == serial.size() &&
                                std::ranges::equal(std::span{slot.serial}.first(slot.serialLength), serial) &&
                                !elapsed(nowMs, slot.issuedMs, slot.ttlMs);
    slot.valid = false;
    if (!validChallenge) {
        result.status = AuthStatus::kExpired;
        return result;
    }
    std::array<uint8_t, 32U> digest{};
    const bool digestOk = makeAuthDigest(serial, slot.bytes, digest);
    if (!digestOk || !verify(publicKey_, digest, signature)) {
        recordFailure(nowMs);
        result.status = retryAfter(nowMs) != 0U ? AuthStatus::kThrottled : AuthStatus::kBadSignature;
        result.retryAfterSeconds = retryAfter(nowMs);
        return result;
    }
    failures_ = 0U;
    cooldownUntilMs_ = 0U;
    result.status = AuthStatus::kOk;
    return result;
}

} // namespace app::web_console
