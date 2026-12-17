// 4G 开关、APN 和鉴权的单记录 NVS 读写。
// 启动期读取，kLink 单写，NVS 可阻塞，均非 ISR。
#include "modules/net/NetStore.hpp"

#include <algorithm>
#include <bit>
#include <span>

#include "fw/StoreKey.hpp"
#include "modules/storage/CfgRecords.hpp"
#include "modules/storage/StoreKeys.hpp"

namespace app::net_store {
namespace {

constexpr size_t kFieldMax = cellular::LinkConfig::kFieldBytes - 1U;

constexpr uint8_t kMaxApnAuth = 3U;

struct ApnRecord {
    Field apn;
    Field user;
    Field pass;
    uint8_t auth;
    uint8_t enable;
    uint8_t configured;
};
constexpr size_t kApnRecordBytes = 99U; // 落盘布局字节数：改动即改变 NVS 记录格式。
static_assert(sizeof(ApnRecord) == kApnRecordBytes);
static_assert(sizeof(ApnRecord) == store::kNetApnRecordBytes);

constexpr fw::StoreKey kApnRecordKey{.ns = "net",
                                     .key = "apn_v3",
                                     .type = fw::StoreType::kBlob,
                                     .maxSize = sizeof(ApnRecord),
                                     .help = "4G settings"};
static_assert(fw::valid(kApnRecordKey));

/** @brief 校验文本和鉴权字节。 @param record: 4G 记录。 @retval true 合法。 @note 纯函数。 */
bool validApn(const ApnRecord &record) noexcept
{
    for (const Field *field : {&record.apn, &record.user, &record.pass}) {
        if (field->back() != '\0' || !validText(field->data())) {
            return false;
        }
    }
    return record.auth <= kMaxApnAuth || record.auth == kAutoApnAuth;
}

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

/** @brief 从指定键读取并校验 4G 记录。 @param key: NVS 记录键。 @param[out] ioError: 非空时，瞬态 NVS I/O 错误置 true。 @retval 有效配置或默认值。 @note 启动或 StorageModule，可阻塞。 */
Config loadFrom(const fw::StoreKey &key, bool *ioError = nullptr) noexcept
{
    if (ioError != nullptr) {
        *ioError = false;
    }
    std::array<uint8_t, sizeof(ApnRecord)> raw{};
    size_t len = 0U;
    const esp_err_t status = store::readBlob(key, raw, len);
    if (status != ESP_OK) {
        if (ioError != nullptr) {
            *ioError = status != ESP_ERR_NVS_NOT_FOUND && status != ESP_ERR_NVS_INVALID_LENGTH &&
                       status != ESP_ERR_NVS_TYPE_MISMATCH;
        }
        return {};
    }
    if (len != raw.size()) {
        return {};
    }
    const auto record = std::bit_cast<ApnRecord>(raw);
    if (record.enable > 1U || record.configured > 1U || !validApn(record)) {
        return {};
    }
    return {.apn = {.apn = record.apn,
                    .user = record.user,
                    .pass = record.pass,
                    .configured = record.configured != 0U,
                    .auth = record.auth},
            .enable = record.enable != 0U};
}

Config load() noexcept
{
    return loadFrom(kApnRecordKey);
}

bool loadCandidate(Config &out, bool *ioError) noexcept
{
    const auto cfg = loadFrom(store::kNetCandidateKey, ioError);
    if (!cfg.apn.configured) {
        return false;
    }
    out = cfg;
    return true;
}

bool loadEnable() noexcept
{
    return load().enable;
}

/** @brief 将完整 4G 记录写入指定键。 @param key: NVS 记录键。 @param cfg: 待保存配置。 @retval ESP_OK 或 NVS 错误。 @note 仅 StorageModule，可阻塞。 */
esp_err_t saveTo(const fw::StoreKey &key, const Config &cfg) noexcept
{
    const ApnRecord record{cfg.apn.apn,
                           cfg.apn.user,
                           cfg.apn.pass,
                           cfg.apn.auth,
                           static_cast<uint8_t>(cfg.enable),
                           static_cast<uint8_t>(cfg.apn.configured)};
    if (!validApn(record)) {
        return ESP_ERR_INVALID_ARG;
    }
    const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(record)>>(record);
    return store::writeBlob(key, bytes);
}

esp_err_t save(const Config &cfg) noexcept
{
    return saveTo(kApnRecordKey, cfg);
}

esp_err_t saveCandidate(const Config &cfg) noexcept
{
    return saveTo(store::kNetCandidateKey, cfg);
}

esp_err_t clearCandidate() noexcept
{
    return store::eraseBlob(store::kNetCandidateKey);
}

} // namespace app::net_store
