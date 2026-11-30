// net.* NVS 读写实现，见 NetStore.hpp。
#include "modules/net/NetStore.hpp"

#include <algorithm>
#include <cstring>
#include <span>

#include "fw/StoreKey.hpp"
#include "modules/storage/StoreKeys.hpp"

namespace app::net_store {
namespace {

constexpr size_t kFieldMax = cellular::LinkConfig::kFieldBytes - 1U;

inline constexpr fw::StoreKey kEnableKey{
    .ns = "net",
    .key = "en",
    .type = fw::StoreType::kU8,
    .maxSize = 1U,
    .min = 0,
    .max = 1,
    .help = "4G enable (0/1)",
};
inline constexpr fw::StoreKey kApnKey{
    .ns = "net", .key = "apn", .type = fw::StoreType::kBlob, .maxSize = 32U, .help = "4G APN"};
inline constexpr fw::StoreKey kUserKey{
    .ns = "net", .key = "usr", .type = fw::StoreType::kBlob, .maxSize = 32U, .help = "4G user"};
inline constexpr fw::StoreKey kPassKey{
    .ns = "net", .key = "pwd", .type = fw::StoreType::kBlob, .maxSize = 32U, .help = "4G password"};
static_assert(fw::valid(kEnableKey) && fw::valid(kApnKey) && fw::valid(kUserKey) &&
              fw::valid(kPassKey));

/**
 * @brief 读取 [len][chars] 文本 blob
 * @param key: 持久化键
 * @param[out] dst: 目标字段（失败时清零）
 * @retval true 读到有效值
 * @note 仅启动期单线程；可阻塞于 NVS，非 ISR。
 */
bool readText(const fw::StoreKey &key, Field &dst) noexcept
{
    std::array<uint8_t, cellular::LinkConfig::kFieldBytes> raw{};
    size_t len = 0U;
    dst.fill('\0');
    if (store::readBlob(key, raw, len) != ESP_OK || len == 0U || raw[0] > kFieldMax ||
        static_cast<size_t>(raw[0]) + 1U > len) {
        return false;
    }
    const size_t n = raw[0];
    const std::span<const uint8_t> body = std::span<const uint8_t>(raw).subspan(1U, n);
    std::transform(body.begin(), body.end(), dst.begin(),
                   [](uint8_t b) noexcept { return static_cast<char>(b); });
    if (!validText(std::string_view(dst.data(), n))) {
        dst.fill('\0');
        return false;
    }
    return true;
}

// 版本由键名区分，固定三段 NUL 结尾文本，不序列化结构体填充。
constexpr size_t kApnTextBytes = 3U * cellular::LinkConfig::kFieldBytes;
constexpr uint8_t kMaxApnAuth = 3U;
constexpr size_t kApnRecordBytes = kApnTextBytes + 1U;
inline constexpr fw::StoreKey kApnRecord{.ns = "net",
                                         .key = "apn_v2",
                                         .type = fw::StoreType::kBlob,
                                         .maxSize = kApnRecordBytes,
                                         .help = "4G APN group"};
constexpr fw::StoreKey kLegacyApnRecord{.ns = "net",
                                        .key = "apn_v1",
                                        .type = fw::StoreType::kBlob,
                                        .maxSize = kApnTextBytes,
                                        .help = "legacy 4G APN group"};
static_assert(fw::valid(kApnRecord) && fw::valid(kLegacyApnRecord));

} // namespace

bool validText(std::string_view text) noexcept
{
    constexpr char kMinVisible = 0x21;
    constexpr char kMaxVisible = 0x7E;
    if (text.size() > kFieldMax) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](char ch) {
        return ch >= kMinVisible && ch <= kMaxVisible && ch != '"' && ch != '\\';
    });
}

bool loadEnable() noexcept
{
    uint32_t enable = 0U;
    return store::readValue(kEnableKey, enable) == ESP_OK && enable == 1U;
}

void loadApn(ApnConfig &out) noexcept
{
    out = {};
    std::array<uint8_t, kApnRecordBytes> raw{};
    size_t len = 0U;
    const bool stored = store::readBlob(kApnRecord, raw, len) == ESP_OK && len == kApnRecordBytes &&
                        (raw.back() <= kMaxApnAuth || raw.back() == kAutoApnAuth);
    const bool legacy =
        !stored && store::readBlob(kLegacyApnRecord, raw, len) == ESP_OK && len == kApnTextBytes;
    if (stored || legacy) {
        size_t offset = 0U;
        for (Field *field : {&out.apn, &out.user, &out.pass}) {
            std::memcpy(field->data(), std::span{raw}.subspan(offset).data(), field->size());
            offset += field->size();
            if (field->back() != '\0' || !validText(field->data())) {
                offset = 0U;
                break;
            }
        }
        if (offset == kApnTextBytes) {
            out.auth = stored ? raw.back() : kAutoApnAuth;
            out.configured = true;
            return;
        }
    }
    const bool apn = readText(kApnKey, out.apn);
    const bool user = readText(kUserKey, out.user);
    const bool pass = readText(kPassKey, out.pass);
    out.configured = apn || user || pass;
}

esp_err_t saveEnable(bool enable) noexcept
{
    return store::writeValue(kEnableKey, enable ? 1U : 0U);
}

esp_err_t saveApn(const ApnConfig &cfg) noexcept
{
    std::array<uint8_t, kApnRecordBytes> raw{};
    size_t offset = 0U;
    for (const Field *field : {&cfg.apn, &cfg.user, &cfg.pass}) {
        if (field->back() != '\0' || !validText(field->data())) {
            return ESP_ERR_INVALID_ARG;
        }
        std::memcpy(std::span{raw}.subspan(offset).data(), field->data(), field->size());
        offset += field->size();
    }
    if (cfg.auth > kMaxApnAuth && cfg.auth != kAutoApnAuth) {
        return ESP_ERR_INVALID_ARG;
    }
    raw.back() = cfg.auth;
    return store::writeBlob(kApnRecord, raw);
}

} // namespace app::net_store
