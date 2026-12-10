// 4G 开关、APN 和鉴权的单记录 NVS 读写。
// 启动期读取，kLink 单写，NVS 可阻塞，均非 ISR。
#include "modules/net/NetStore.hpp"

#include <algorithm>
#include <bit>
#include <span>

#include "fw/StoreKey.hpp"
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

Config load() noexcept
{
    std::array<uint8_t, sizeof(ApnRecord)> raw{};
    size_t len = 0U;
    if (store::readBlob(kApnRecordKey, raw, len) != ESP_OK || len != raw.size()) {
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

bool loadEnable() noexcept
{
    return load().enable;
}

esp_err_t save(const Config &cfg) noexcept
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
    return store::writeBlob(kApnRecordKey, bytes);
}

} // namespace app::net_store
