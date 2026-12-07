// CA 证书验证。解析器的临时内存由 SDK 管理，仅非实时任务调用。
#include "modules/ca/CaVerify.hpp"

#include <algorithm>
#include <ctime>
#include <cstring>
#include <limits>

#if defined(ESP_PLATFORM)
#include "mbedtls/oid.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"
#else
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#endif

#include "modules/ca/CaDiag.hpp"
#include "proto/Frame.hpp"
#include "web_proto/JsonParser.hpp"

namespace app::ca {
namespace {
constexpr std::string_view kBegin = "-----BEGIN CERTIFICATE-----";
constexpr std::string_view kEnd = "-----END CERTIFICATE-----";
constexpr std::string_view kWhitespace = " \t\r\n";
constexpr std::string_view kBase64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/= \t\r\n";
constexpr size_t kMaxCertificates = 4;
constexpr unsigned char kFirstPrintable = 0x20U;
constexpr unsigned char kDelete = 0x7FU;

struct Part {
    int64_t from{};
    int64_t through{};
    bool ca{};
};

constexpr int kTmYearOffset = 1900;
static_assert(std::numeric_limits<std::time_t>::max() >= std::numeric_limits<uint32_t>::max());

/** @brief 复制可显示的 UTF-8 前缀。 @param name: 证书 CN。 @param[out] cn: 输出缓冲。 */
void copyName(std::string_view name, std::span<char> cn) noexcept
{
    const auto nul = name.find('\0');
    if (nul != std::string_view::npos) {
        name.remove_suffix(name.size() - nul);
    }
    name.remove_suffix(name.size() - std::min(name.size(), cn.size() - 1U));
    while (!name.empty() && !web::isValidUtf8(name)) {
        name.remove_suffix(1U);
    }
    if (!name.empty()) {
        std::memcpy(cn.data(), name.data(), name.size());
    }
    cn[name.size()] = '\0';
    // 控制字符在 JSON 中展开为 6 字节 \u00XX，64 B CN 可撑破 512 B 应答缓冲而变成 500，
    // 且对展示无意义，统一替换为空格。
    for (char &ch : cn.first(name.size())) {
        if (static_cast<unsigned char>(ch) < kFirstPrintable ||
            static_cast<unsigned char>(ch) == kDelete) {
            ch = ' ';
        }
    }
}

#if defined(ESP_PLATFORM)
/** @brief 计算 SHA-256。 @param pem: PEM 原始字节。 @param[out] hash: 摘要。 @retval 成功状态。 */
bool digest(std::span<const uint8_t> pem, Hash &hash) noexcept
{
    size_t written{};
    return psa_hash_compute(PSA_ALG_SHA_256, pem.data(), pem.size(), hash.data(), hash.size(),
                            &written) == PSA_SUCCESS &&
           written == hash.size();
}

/** @brief 读取 mbedTLS 解析的日期。 @param date: UTC 日期。 @retval Unix 秒。 */
int64_t secondsOf(const mbedtls_x509_time &date) noexcept
{
    // mbedTLS 已校验日期字段。timegm 按 UTC 转换，不读取本地时区。
    std::tm tm{};
    tm.tm_year = date.year - kTmYearOffset;
    tm.tm_mon = date.mon - 1;
    tm.tm_mday = date.day;
    tm.tm_hour = date.hour;
    tm.tm_min = date.min;
    tm.tm_sec = date.sec;
    return timegm(&tm);
}

/** @brief 解析单一 PEM 证书。 @param block: 含结尾 NUL 的 PEM。
 * @param[out] part: 日期与 CA 属性。 @param[out] cn: 可选首张 CN。 @retval 解析成功状态。 */
bool parse(std::span<const uint8_t> block, Part &part, std::span<char> cn) noexcept
{
    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    const bool ok =
        mbedtls_x509_crt_parse(&crt, block.data(), block.size()) == 0 && crt.next == nullptr;
    if (ok) {
        part = {secondsOf(crt.valid_from), secondsOf(crt.valid_to),
                mbedtls_x509_crt_has_ext_type(&crt, MBEDTLS_X509_EXT_BASIC_CONSTRAINTS) != 0 &&
                    mbedtls_x509_crt_get_ca_istrue(&crt) != 0};
        if (!cn.empty()) {
            constexpr std::string_view kCnOid = MBEDTLS_OID_AT_CN;
            for (const auto *name = &crt.subject; name != nullptr; name = name->next) {
                if (name->oid.len == kCnOid.size() &&
                    std::memcmp(name->oid.p, kCnOid.data(), kCnOid.size()) == 0) {
                    // ASN.1 的 UTF8String、PrintableString 和 IA5String 可直接当成字符视图。
                    const void *value = name->val.p;
                    copyName({static_cast<const char *>(value), name->val.len}, cn);
                    break;
                }
            }
        }
    }
    mbedtls_x509_crt_free(&crt);
    return ok;
}
#else
/** @brief 计算主机 SHA-256。 @param pem: PEM 原始字节。 @param[out] hash: 摘要。 @retval 成功状态。 */
bool digest(std::span<const uint8_t> pem, Hash &hash) noexcept
{
    unsigned written{};
    return EVP_Digest(pem.data(), pem.size(), hash.data(), &written, EVP_sha256(), nullptr) == 1 &&
           written == hash.size();
}

/** @brief 读取 ASN.1 日期。 @param date: UTC 日期。 @param[out] out: Unix 秒。 @retval 合法日期时为真。 */
bool decodeTime(const ASN1_TIME *date, int64_t &out) noexcept
{
    std::tm tm{};
    if (ASN1_TIME_to_tm(date, &tm) != 1) {
        return false;
    }
    out = timegm(&tm);
    return true;
}

/** @brief 用 OpenSSL 解析主机证书。 @param block: 含结尾 NUL 的 PEM。
 * @param[out] part: 日期与 CA 属性。 @param[out] cn: 可选首张 CN。 @retval 解析成功状态。 */
bool parse(std::span<const uint8_t> block, Part &part, std::span<char> cn) noexcept
{
    // 单张证书不会超过 kMaxPem，其长度可转换为 int。
    BIO *bio = BIO_new_mem_buf(block.data(), static_cast<int>(block.size() - 1U));
    if (bio == nullptr) {
        return false;
    }
    X509 *crt = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (crt == nullptr) {
        return false;
    }
    auto *constraints = static_cast<BASIC_CONSTRAINTS *>(
        X509_get_ext_d2i(crt, NID_basic_constraints, nullptr, nullptr));
    part.ca = constraints != nullptr && constraints->ca != 0;
    BASIC_CONSTRAINTS_free(constraints);
    const bool ok = decodeTime(X509_get0_notBefore(crt), part.from) &&
                    decodeTime(X509_get0_notAfter(crt), part.through);
    if (ok && !cn.empty()) {
        const auto *subject = X509_get_subject_name(crt);
        const int index = X509_NAME_get_index_by_NID(subject, NID_commonName, -1);
        if (index >= 0) {
            unsigned char *utf8 = nullptr;
            const int len = ASN1_STRING_to_UTF8(
                &utf8, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(subject, index)));
            if (len > 0) {
                // 长度为正，OpenSSL 返回 UTF-8 的字节表示。
                const void *value = utf8;
                copyName({static_cast<const char *>(value), static_cast<size_t>(len)}, cn);
            }
            OPENSSL_free(utf8);
        }
    }
    X509_free(crt);
    return ok;
}
#endif

/** @brief 校验证书块的 PEM 标记与正文边界。 @param text: 从块开头剩余的文本。
 * @retval 首块字节数；格式错误时为 npos。 */
size_t pemBlockSize(std::string_view text) noexcept
{
    if (!text.starts_with(kBegin)) {
        return std::string_view::npos;
    }
    text.remove_prefix(kBegin.size());
    if (!text.starts_with('\n') && !text.starts_with("\r\n")) {
        return std::string_view::npos;
    }
    const auto end = text.find(kEnd);
    if (end == std::string_view::npos || end == 0U || text[end - 1U] != '\n') {
        return std::string_view::npos;
    }
    const auto after = end + kEnd.size();
    if (after < text.size() && kWhitespace.find(text[after]) == std::string_view::npos) {
        return std::string_view::npos;
    }
    text.remove_suffix(text.size() - end);
    return text.find_first_not_of(kBase64) == std::string_view::npos ? kBegin.size() + after
                                                                     : std::string_view::npos;
}

/** @brief 依次提取和校验所有 PEM 证书块。 @param bytes: PEM 及哨兵缓冲。
 * @param[out] cert: 解析结果。 @retval PEM 或 CA 属性的校验结果。 */
Result parseChain(std::span<uint8_t> bytes, Certificate &cert) noexcept
{
    // 字节视图用于寻找 PEM 标记，最后一字节只用于原地补 NUL。
    bytes.back() = 0U;
    const void *input = bytes.data();
    const std::string_view text{static_cast<const char *>(input), bytes.size() - 1U};
    size_t pos = text.find_first_not_of(kWhitespace);
    size_t count = 0;
    bool allCa = true;
    while (pos != std::string_view::npos) {
        auto block = text;
        block.remove_prefix(pos);
        const auto size = pemBlockSize(block);
        if (++count > kMaxCertificates || size == std::string_view::npos) {
            return Result::kNotPem;
        }
        const auto after = pos + size;
        Part part{};
        const auto cn = count == 1U ? std::span<char>{cert.info.cn} : std::span<char>{};
        const auto previous = bytes[after];
        bytes[after] = 0;
        const bool ok = parse(bytes.subspan(pos, size + 1U), part, cn);
        bytes[after] = previous;
        if (!ok) {
            return Result::kNotPem;
        }
        if (count == 1U) {
            cert.from = part.from;
            cert.through = part.through;
        } else {
            cert.from = std::max(cert.from, part.from);
            cert.through = std::min(cert.through, part.through);
        }
        allCa = allCa && part.ca;
        pos = text.find_first_not_of(kWhitespace, after);
    }
    if (count == 0U) {
        return Result::kNotPem;
    }
    // 持久化的到期字段仅能表示无符号 32 位 Unix 秒（至 2106-02-07）。更晚的合法到期日（如
    // 9999-12-31 的长期根证书）饱和到上限，仅影响展示；有效期判断使用 64 位 through。
    cert.info.notAfter = static_cast<uint32_t>(
        std::clamp<int64_t>(cert.through, 0, std::numeric_limits<uint32_t>::max()));
    return allCa ? Result::kOk : Result::kNotCa;
}
} // namespace

State stateOf(const Certificate &cert, Epoch now) noexcept
{
    if (cert.info.size == 0U) {
        return State::kNone;
    }
    if (!now.has_value()) {
        return State::kTimeUnknown;
    }
    return *now >= cert.from && *now <= cert.through ? State::kValid : State::kExpired;
}

Result verify(std::span<uint8_t> pem, Epoch now, std::optional<uint32_t> crc, const Hash *expected,
              Certificate &cert) noexcept
{
    if (pem.size() <= 1U || pem.size() > kMaxPem + 1U) {
        return Result::kSize;
    }
    cert = {};
    const auto content = pem.first(pem.size() - 1U);
    if (crc.has_value() && proto::crc32(content) != *crc) {
        return Result::kDigest;
    }
    if (!digest(content, cert.info.hash)) {
        return Result::kStorage;
    }
    if (expected != nullptr && cert.info.hash != *expected) {
        return Result::kDigest;
    }
#if defined(RTK_CA_DIAG)
    const diag::HeapProbe probe; // 采样 parseChain 前后内部堆，供 HIL 核对 mbedTLS 峰值
#endif
    const auto result = parseChain(pem, cert);
    if (result != Result::kOk) {
        return result;
    }
    // 长度已限制在 kMaxPem。
    cert.info.size = static_cast<uint16_t>(content.size());
    cert.info.state = stateOf(cert, now);
    return cert.info.state == State::kExpired ? Result::kExpired : Result::kOk;
}

Date dateOf(uint32_t seconds) noexcept
{
    const std::time_t timestamp = seconds;
    std::tm date{};
    if (gmtime_r(&timestamp, &date) == nullptr) {
        return {};
    }
    // uint32_t Unix 秒对应 1970–2106，年月日均可无损窄化。
    return {static_cast<uint16_t>(date.tm_year + kTmYearOffset),
            static_cast<uint8_t>(date.tm_mon + 1), static_cast<uint8_t>(date.tm_mday)};
}

} // namespace app::ca
